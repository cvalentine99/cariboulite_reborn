#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <SoapySDR/Time.hpp>
#include "Cariboulite.hpp"
#include "cariboulite_config_default.h"

static bool parseBoolSetting(const std::string &value)
{
    std::string v = value;
    std::transform(v.begin(), v.end(), v.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return (v == "1" || v == "true" || v == "yes" || v == "on");
}

//========================================================
system_type_en Cariboulite::parseBoardVariant(const SoapySDR::Kwargs &args)
{
    auto it = args.find("board_variant");
    if (it == args.end()) return system_type_unknown;
    std::string v = it->second;
    std::transform(v.begin(), v.end(), v.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    if (v == "full" || v == "6g" || v == "1") return system_type_cariboulite_full;
    if (v == "ism" || v == "2.4g" || v == "2") return system_type_cariboulite_ism;
    return system_type_unknown;
}

//========================================================
void Cariboulite::validateChannel(const int direction, const size_t channel) const
{
    if (direction != SOAPY_SDR_RX && direction != SOAPY_SDR_TX)
    {
        throw std::invalid_argument("Cariboulite: invalid stream direction " + std::to_string(direction));
    }
    if (channel >= 1)
    {
        throw std::out_of_range("Cariboulite: channel " + std::to_string(channel) +
                                " out of range (each S1G/HiF Soapy device exposes 1 channel: 0)");
    }
}

/*******************************************************************
 * Constructor / Destructor
 ******************************************************************/
Cariboulite::Cariboulite(const SoapySDR::Kwargs &args)
    : radio(nullptr)
    , rx_stream(nullptr)
    , tx_stream(nullptr)
    , active_stream(nullptr)
    , dc_cancel_enabled(false)
    , iq_swap_enabled(false)
    , current_rx_rate(4000000.0)
    , current_tx_rate(4000000.0)
    , base_wall_ns(steadyNowNs())
    , base_hw_ns(0)
    , stream_start_hw_ns(0)
    , stream_time_offset_ns(0)
    , rx_sample_ticks(0)
    , rx_ticks_active(false)
    , sess(parseBoardVariant(args))
{
    if (sess.initResult == cariboulite_board_busy)
    {
        throw std::runtime_error("CaribouLite is in use by another program. Close that program and try again");
    }
    if (sess.initResult != 0)
    {
        throw std::runtime_error("CaribouLite was found but could not be started (code " +
                                 std::to_string(sess.initResult) + "). The log lines above show the cause. "
                                 "Raspberry Pi 5: check dtoverlay=spi1-3cs in config.txt. "
                                 "Older boards: check that /dev/smi exists");
    }

    SoapySDR_logf(SOAPY_SDR_INFO, "Initializing DeviceID: %s, Label: %s, ChannelType: %s",
                  args.at("device_id").c_str(),
                  args.at("label").c_str(),
                  args.at("channel").c_str());

    if (!args.at("channel").compare("HiF"))
    {
        radio = &sess.sys.radio_high;
    }
    else if (!args.at("channel").compare("S1G"))
    {
        radio = &sess.sys.radio_low;
    }
    else
    {
        throw std::runtime_error("Channel type is not specified correctly");
    }

    rx_stream = new SoapySDR::Stream(radio, cariboulite_channel_dir_rx);
    tx_stream = new SoapySDR::Stream(radio, cariboulite_channel_dir_tx);

    // the rate may still be set from an earlier use of the radio
    double initial_rate = getSampleRate(SOAPY_SDR_RX, 0);
    current_rx_rate.store(initial_rate, std::memory_order_relaxed);
    rx_stream->setFilterSampleRate(initial_rate);
    double initial_tx_rate = getSampleRate(SOAPY_SDR_TX, 0);
    current_tx_rate.store(initial_tx_rate, std::memory_order_relaxed);
    tx_stream->setFilterSampleRate(initial_tx_rate);
}

//========================================================
Cariboulite::~Cariboulite()
{
    // another device may keep the driver open, so don't leave the radio running
    stopActiveStream();
    delete rx_stream;
    delete tx_stream;
}

/*******************************************************************
 * Identification API
 ******************************************************************/
SoapySDR::Kwargs Cariboulite::getHardwareInfo() const
{
    SoapySDR::Kwargs args;
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);

    uint32_t serial_number = 0;
    int count = 0;
    cariboulite_get_serial_number((sys_st*)&sess.sys, &serial_number, &count);

    const uint32_t deviceId = (radio->type == cariboulite_channel_hif) ? 1 : 0;
    const bool is_full = (sess.sys.board_info.numeric_product_id == system_type_cariboulite_full);

    args["device_id"] = std::to_string(deviceId);
    args["channel"] = (radio->type == cariboulite_channel_hif) ? "HiF" : "S1G";
    args["serial_number"] = std::to_string(serial_number);
    args["uuid"] = sess.sys.board_info.product_uuid;
    args["board_variant"] = is_full ? "Full" : "ISM";
    args["hardware_revision"] = sess.sys.board_info.product_version;
    args["fpga_revision"] = std::to_string(sess.sys.fpga.versions.sys_ver ? (int)sess.sys.fpga.versions.sys_ver : 1);
    args["vendor_name"] = sess.sys.board_info.product_vendor;
    args["product_name"] = sess.sys.board_info.product_name;
    args["transport"] = (sess.sys.smi.rp1 != nullptr) ? "rp1-pio" : "bcm-smi";

    return args;
}

//========================================================
std::string Cariboulite::getHardwareKey() const
{
    if (sess.sys.board_info.numeric_product_id == system_type_cariboulite_ism)
    {
        return "CaribouLite-ISM";
    }
    return "CaribouLite-Full";
}

/*******************************************************************
 * Channels API
 ******************************************************************/
size_t Cariboulite::getNumChannels(const int direction) const
{
    if (direction != SOAPY_SDR_RX && direction != SOAPY_SDR_TX)
    {
        return 0;
    }
    return 1;
}

//========================================================
bool Cariboulite::getFullDuplex(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    return false;
}

/*******************************************************************
 * Antenna API
 ******************************************************************/
std::vector<std::string> Cariboulite::listAntennas(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::vector<std::string> options;
    options.push_back(getAntenna(direction, channel));
    return options;
}

//========================================================
void Cariboulite::setAntenna(const int direction, const size_t channel, const std::string &name)
{
    validateChannel(direction, channel);
    std::string expected = getAntenna(direction, channel);
    if (!name.empty() && name != expected)
    {
        throw std::runtime_error("Cariboulite::setAntenna(" + name + ") unsupported; available: " + expected);
    }
}

//========================================================
std::string Cariboulite::getAntenna(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    if (radio->type == cariboulite_channel_s1g) return "TX/RX Sub1GHz";
    if (radio->type == cariboulite_channel_hif)
    {
        if (sess.sys.board_info.numeric_product_id == system_type_cariboulite_ism)
        {
            return "TX/RX 2.4GHz";
        }
        return "TX/RX 6GHz";
    }
    return "";
}

/*******************************************************************
 * Frontend corrections API
 ******************************************************************/
bool Cariboulite::hasDCOffsetMode(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    return (direction == SOAPY_SDR_RX);
}

//========================================================
void Cariboulite::setDCOffsetMode(const int direction, const size_t channel, const bool automatic)
{
    validateChannel(direction, channel);
    if (direction != SOAPY_SDR_RX)
    {
        throw std::runtime_error("Cariboulite::setDCOffsetMode() only supported for RX");
    }
    dc_cancel_enabled.store(automatic, std::memory_order_relaxed);
}

//========================================================
bool Cariboulite::getDCOffsetMode(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    return (direction == SOAPY_SDR_RX) && dc_cancel_enabled.load(std::memory_order_relaxed);
}

/*******************************************************************
 * Gain API
 ******************************************************************/
std::vector<std::string> Cariboulite::listGains(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::vector<std::string> gains;
    if (direction == SOAPY_SDR_RX)
    {
        gains.push_back("Modem AGC");
    }
    else if (direction == SOAPY_SDR_TX)
    {
        gains.push_back("Modem PA");
    }
    return gains;
}

//========================================================
void Cariboulite::setGain(const int direction, const size_t channel, const double value)
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);

    if (direction == SOAPY_SDR_RX)
    {
        bool cur_agc_mode = radio->rx_agc_on;
        cariboulite_radio_set_rx_gain_control(radio, cur_agc_mode, (int)std::lround(value));
    }
    else if (direction == SOAPY_SDR_TX)
    {
        // base is -18 dBm output so, given a gain of 0 dB we should have -18 dBm
        cariboulite_radio_set_tx_power(radio, (int)std::lround(value - 18.0));
    }
}

//========================================================
void Cariboulite::setGain(const int direction, const size_t channel, const std::string &name, const double value)
{
    (void)name;
    Cariboulite::setGain(direction, channel, value);
}

//========================================================
double Cariboulite::getGain(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
    int value = 0;

    if (direction == SOAPY_SDR_RX)
    {
        cariboulite_radio_get_rx_gain_control((cariboulite_radio_state_st*)radio, NULL, &value);
    }
    else if (direction == SOAPY_SDR_TX)
    {
        int temp = 0;
        cariboulite_radio_get_tx_power((cariboulite_radio_state_st*)radio, &temp);
        value = temp + 18;
    }
    SoapySDR_logf(SOAPY_SDR_DEBUG, "getGain dir: %d, channel: %zu, value: %d", direction, channel, value);
    return (double)value;
}

//========================================================
double Cariboulite::getGain(const int direction, const size_t channel, const std::string &name) const
{
    (void)name;
    return getGain(direction, channel);
}

//========================================================
SoapySDR::Range Cariboulite::getGainRange(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    if (direction == SOAPY_SDR_RX)
    {
        // AT86RF215 AGC gain: 23 steps of 3 dB (0..69 dB)
        return SoapySDR::Range(0.0, 23.0 * 3.0, 3.0);
    }

    // AT86RF215 TX PA: 0..31 dB in 1 dB steps (-18..+13 dBm)
    return SoapySDR::Range(0.0, 31.0, 1.0);
}

//========================================================
SoapySDR::Range Cariboulite::getGainRange(const int direction, const size_t channel, const std::string &name) const
{
    (void)name;
    return getGainRange(direction, channel);
}

//========================================================
bool Cariboulite::hasGainMode(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    return (direction == SOAPY_SDR_RX);
}

//========================================================
void Cariboulite::setGainMode(const int direction, const size_t channel, const bool automatic)
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);

    if (direction == SOAPY_SDR_RX)
    {
        int rx_gain = radio->rx_gain_value_db;
        cariboulite_radio_set_rx_gain_control(radio, automatic, rx_gain);
    }
}

//========================================================
bool Cariboulite::getGainMode(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
    bool mode = false;

    if (direction == SOAPY_SDR_RX)
    {
        cariboulite_radio_get_rx_gain_control((cariboulite_radio_state_st*)radio, &mode, NULL);
        SoapySDR_logf(SOAPY_SDR_DEBUG, "getGainMode dir: %d, channel: %zu, auto: %d", direction, channel, mode);
        return mode;
    }

    return false;
}

/*******************************************************************
 * Sample Rate API
 ******************************************************************/
void Cariboulite::setSampleRate(const int direction, const size_t channel, const double rate)
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);

    static const struct { double rate; cariboulite_radio_sample_rate_en fs; } known[] =
    {
        { 4000000.0,     cariboulite_radio_rx_sample_rate_4000khz },
        { 2000000.0,     cariboulite_radio_rx_sample_rate_2000khz },
        { 4000000.0 / 3, cariboulite_radio_rx_sample_rate_1333khz },
        { 1000000.0,     cariboulite_radio_rx_sample_rate_1000khz },
        { 800000.0,      cariboulite_radio_rx_sample_rate_800khz },
        { 2000000.0 / 3, cariboulite_radio_rx_sample_rate_666khz },
        { 500000.0,      cariboulite_radio_rx_sample_rate_500khz },
        { 400000.0,      cariboulite_radio_rx_sample_rate_400khz },
    };

    // Snap to the nearest supported hardware sample rate
    cariboulite_radio_sample_rate_en fs = known[0].fs;
    double best_rate = known[0].rate;
    double best_diff = std::numeric_limits<double>::max();
    bool exact_match = false;

    for (const auto &k : known)
    {
        double diff = std::fabs(rate - k.rate);
        if (diff < best_diff)
        {
            best_diff = diff;
            best_rate = k.rate;
            fs = k.fs;
        }
        if (diff < k.rate * 0.002)
        {
            exact_match = true;
        }
    }

    if (!exact_match)
    {
        std::string rates;
        for (double r : listSampleRates(direction, channel)) rates += " " + std::to_string((long)std::lround(r));
        SoapySDR_logf(SOAPY_SDR_WARNING,
                      "setSampleRate: %.0f Hz is not supported, snapping to nearest %.0f Hz. Supported rates:%s",
                      rate, best_rate, rates.c_str());
    }

    if (direction == SOAPY_SDR_RX)
    {
        cariboulite_radio_set_rx_samp_cutoff((cariboulite_radio_state_st*)radio, fs, radio->rx_fcut);
        {
            std::lock_guard<std::mutex> tlock(time_mutex);
            if (rx_ticks_active)
            {
                // Preserve monotonic hardware time across mid-stream rate changes
                double old_rate = current_rx_rate.load(std::memory_order_relaxed);
                stream_start_hw_ns += stream_time_offset_ns +
                    SoapySDR::ticksToTimeNs((long long)rx_sample_ticks, old_rate);
                stream_time_offset_ns = 0;
                rx_sample_ticks = 0;
            }
            current_rx_rate.store(best_rate, std::memory_order_relaxed);
        }
        rx_stream->setFilterSampleRate(best_rate);
    }
    else if (direction == SOAPY_SDR_TX)
    {
        cariboulite_radio_set_tx_samp_cutoff((cariboulite_radio_state_st*)radio, fs, radio->tx_fcut);
        current_tx_rate.store(best_rate, std::memory_order_relaxed);
        tx_stream->setFilterSampleRate(best_rate);
    }
}

//========================================================
double Cariboulite::getSampleRate(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
    cariboulite_radio_sample_rate_en fs = cariboulite_radio_rx_sample_rate_4000khz;

    if (direction == SOAPY_SDR_RX)
    {
        cariboulite_radio_get_rx_samp_cutoff((cariboulite_radio_state_st*)radio, &fs, NULL);
    }
    else if (direction == SOAPY_SDR_TX)
    {
        cariboulite_radio_get_tx_samp_cutoff((cariboulite_radio_state_st*)radio, &fs, NULL);
    }

    switch (fs)
    {
        case cariboulite_radio_rx_sample_rate_4000khz: return 4000000.0;
        case cariboulite_radio_rx_sample_rate_2000khz: return 2000000.0;
        case cariboulite_radio_rx_sample_rate_1333khz: return 4000000.0 / 3.0;
        case cariboulite_radio_rx_sample_rate_1000khz: return 1000000.0;
        case cariboulite_radio_rx_sample_rate_800khz:  return 800000.0;
        case cariboulite_radio_rx_sample_rate_666khz:  return 2000000.0 / 3.0;
        case cariboulite_radio_rx_sample_rate_500khz:  return 500000.0;
        case cariboulite_radio_rx_sample_rate_400khz:  return 400000.0;
    }
    return 4000000.0;
}

//========================================================
std::vector<double> Cariboulite::listSampleRates(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    return {
        4000000.0,
        2000000.0,
        4000000.0 / 3.0,
        1000000.0,
        800000.0,
        2000000.0 / 3.0,
        500000.0,
        400000.0,
    };
}

//========================================================
SoapySDR::RangeList Cariboulite::getSampleRateRange(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    SoapySDR::RangeList ranges;
    for (double r : listSampleRates(direction, channel))
    {
        ranges.push_back(SoapySDR::Range(r, r));
    }
    return ranges;
}

//========================================================
static double convertRxBandwidth(cariboulite_radio_rx_bw_en bw_en)
{
    switch (bw_en)
    {
        case cariboulite_radio_rx_bw_160KHz:  return 160000.0;
        case cariboulite_radio_rx_bw_200KHz:  return 200000.0;
        case cariboulite_radio_rx_bw_250KHz:  return 250000.0;
        case cariboulite_radio_rx_bw_320KHz:  return 320000.0;
        case cariboulite_radio_rx_bw_400KHz:  return 400000.0;
        case cariboulite_radio_rx_bw_500KHz:  return 500000.0;
        case cariboulite_radio_rx_bw_630KHz:  return 630000.0;
        case cariboulite_radio_rx_bw_800KHz:  return 800000.0;
        case cariboulite_radio_rx_bw_1000KHz: return 1000000.0;
        case cariboulite_radio_rx_bw_1250KHz: return 1250000.0;
        case cariboulite_radio_rx_bw_1600KHz: return 1600000.0;
        case cariboulite_radio_rx_bw_2000KHz:
        default:                              return 2000000.0;
    }
}

//========================================================
static double convertTxBandwidth(cariboulite_radio_tx_cut_off_en bw_en)
{
    switch (bw_en)
    {
        case cariboulite_radio_tx_cut_off_80khz:   return 80000.0;
        case cariboulite_radio_tx_cut_off_100khz:  return 100000.0;
        case cariboulite_radio_tx_cut_off_125khz:  return 125000.0;
        case cariboulite_radio_tx_cut_off_160khz:  return 160000.0;
        case cariboulite_radio_tx_cut_off_200khz:  return 200000.0;
        case cariboulite_radio_tx_cut_off_250khz:  return 250000.0;
        case cariboulite_radio_tx_cut_off_315khz:  return 315000.0;
        case cariboulite_radio_tx_cut_off_400khz:  return 400000.0;
        case cariboulite_radio_tx_cut_off_500khz:  return 500000.0;
        case cariboulite_radio_tx_cut_off_625khz:  return 625000.0;
        case cariboulite_radio_tx_cut_off_800khz:  return 800000.0;
        case cariboulite_radio_tx_cut_off_1000khz:
        default:                                   return 1000000.0;
    }
}

//========================================================
void Cariboulite::setBandwidth(const int direction, const size_t channel, const double bw)
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
    double modem_bw = bw;

    if (direction == SOAPY_SDR_RX)
    {
        // 0 means automatic: no digital filter and the widest analog one (2.0 MHz max on AT86RF215)
        if (bw <= 0)
        {
            modem_bw = 2000000.0;
            rx_stream->setDigitalFilter(SoapySDR::Stream::DigitalFilter_None);
        }
        else if (modem_bw < 160000.0)
        {
            modem_bw = 160000.0;
            if (bw <= 20000.0) rx_stream->setDigitalFilter(SoapySDR::Stream::DigitalFilter_20KHz);
            else if (bw <= 50000.0) rx_stream->setDigitalFilter(SoapySDR::Stream::DigitalFilter_50KHz);
            else if (bw <= 100000.0) rx_stream->setDigitalFilter(SoapySDR::Stream::DigitalFilter_100KHz);
            else rx_stream->setDigitalFilter(SoapySDR::Stream::DigitalFilter_None);
        }
        else
        {
            if (bw > 2000000.0)
            {
                SoapySDR_logf(SOAPY_SDR_WARNING,
                              "setBandwidth(RX): %.0f Hz exceeds AT86RF215 maximum RX filter (2000000 Hz), clamping",
                              bw);
            }
            rx_stream->setDigitalFilter(SoapySDR::Stream::DigitalFilter_None);
        }

        // the filter closest to what was asked for
        cariboulite_radio_set_rx_bandwidth_flt(radio, (float)modem_bw);
    }
    else if (direction == SOAPY_SDR_TX)
    {
        if (bw <= 0)
        {
            modem_bw = 1000000.0;
        }
        else if (bw > 1000000.0)
        {
            SoapySDR_logf(SOAPY_SDR_WARNING,
                          "setBandwidth(TX): %.0f Hz exceeds AT86RF215 maximum TX cut-off (1000000 Hz), clamping",
                          bw);
            modem_bw = 1000000.0;
        }
        cariboulite_radio_set_tx_bandwidth_flt(radio, (float)modem_bw);
    }
}

//========================================================
double Cariboulite::getBandwidth(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);

    if (direction == SOAPY_SDR_RX)
    {
        cariboulite_radio_rx_bw_en bw;
        cariboulite_radio_get_rx_bandwidth((cariboulite_radio_state_st*)radio, &bw);
        auto filter_type = rx_stream->getDigitalFilter();
        if (filter_type == SoapySDR::Stream::DigitalFilter_20KHz) return 20000.0;
        else if (filter_type == SoapySDR::Stream::DigitalFilter_50KHz) return 50000.0;
        else if (filter_type == SoapySDR::Stream::DigitalFilter_100KHz) return 100000.0;
        return convertRxBandwidth(bw);
    }
    else if (direction == SOAPY_SDR_TX)
    {
        cariboulite_radio_tx_cut_off_en bw;
        cariboulite_radio_get_tx_bandwidth((cariboulite_radio_state_st*)radio, &bw);
        return convertTxBandwidth(bw);
    }
    return 0.0;
}

//========================================================
std::vector<double> Cariboulite::listBandwidths(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::vector<double> options;
    if (direction == SOAPY_SDR_RX)
    {
        options = {
            20000.0, 50000.0, 100000.0,
            160000.0, 200000.0, 250000.0, 320000.0, 400000.0, 500000.0,
            630000.0, 800000.0, 1000000.0, 1250000.0, 1600000.0, 2000000.0
        };
    }
    else
    {
        options = {
            80000.0, 100000.0, 125000.0, 160000.0, 200000.0, 250000.0,
            315000.0, 400000.0, 500000.0, 625000.0, 800000.0, 1000000.0
        };
    }
    // widest first: programs take the first one when none covers the sample rate
    std::reverse(options.begin(), options.end());
    return options;
}

//========================================================
SoapySDR::RangeList Cariboulite::getBandwidthRange(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    SoapySDR::RangeList ranges;
    for (double bw : listBandwidths(direction, channel))
    {
        ranges.push_back(SoapySDR::Range(bw, bw));
    }
    return ranges;
}

/*******************************************************************
 * Frequency API
 ******************************************************************/
void Cariboulite::setFrequency(const int direction, const size_t channel, const std::string &name,
                               const double frequency, const SoapySDR::Kwargs &args)
{
    (void)args;
    validateChannel(direction, channel);
    if (name != "RF")
    {
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
    double actual_freq = frequency;
    int err = cariboulite_radio_set_frequency(radio, true, &actual_freq);
    if (err == 0)
    {
        SoapySDR_logf(SOAPY_SDR_INFO, "setFrequency dir: %d, channel: %zu, req: %.2f, actual: %.2f",
                      direction, channel, frequency, actual_freq);
    }
    else
    {
        // Don't throw: many programs don't catch it, and the next valid frequency recovers
        std::string ranges;
        for (auto const &r : getFrequencyRange(direction, channel, name))
        {
            char range[64];
            snprintf(range, sizeof(range), " %.1f-%.1f MHz", r.minimum() / 1e6, r.maximum() / 1e6);
            ranges += range;
        }
        SoapySDR_logf(SOAPY_SDR_ERROR,
                      "setFrequency: tuning to %.6f MHz FAILED, no samples until a tune succeeds. This channel covers:%s%s",
                      frequency / 1e6, ranges.c_str(),
                      radio->type == cariboulite_channel_s1g ? ". For other frequencies open the radio with channel=HiF" : "");
    }
}

//========================================================
double Cariboulite::getFrequency(const int direction, const size_t channel, const std::string &name) const
{
    validateChannel(direction, channel);
    if (name != "RF")
    {
        return 0.0;
    }

    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
    double freq = 0.0;
    cariboulite_radio_get_frequency((cariboulite_radio_state_st*)radio, &freq, NULL, NULL);
    return freq;
}

//========================================================
SoapySDR::ArgInfoList Cariboulite::getFrequencyArgsInfo(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    return SoapySDR::ArgInfoList();
}

//========================================================
std::vector<std::string> Cariboulite::listFrequencies(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    return {"RF"};
}

//========================================================
SoapySDR::RangeList Cariboulite::getFrequencyRange(const int direction, const size_t channel, const std::string &name) const
{
    validateChannel(direction, channel);
    if (name != "RF")
    {
        throw std::runtime_error("getFrequencyRange(" + name + ") unknown name");
    }

    if (radio->type == cariboulite_channel_s1g)
    {
        SoapySDR::RangeList list;
        list.push_back(SoapySDR::Range(389.5e6, 510e6));
        list.push_back(SoapySDR::Range(779e6, 1020e6));
        return list;
    }
    else if (radio->type == cariboulite_channel_hif)
    {
        // the ISM board has no mixer
        if (sess.sys.board_info.numeric_product_id == system_type_cariboulite_ism)
        {
            return SoapySDR::RangeList(1, SoapySDR::Range(CARIBOULITE_2G4_MIN, CARIBOULITE_2G4_MAX));
        }
        return SoapySDR::RangeList(1, SoapySDR::Range(30e6, 6000e6));
    }
    throw std::runtime_error("getFrequencyRange - unknown channel");
}

/*******************************************************************
 * Settings API
 ******************************************************************/
SoapySDR::ArgInfoList Cariboulite::getSettingInfo(void) const
{
    SoapySDR::ArgInfoList list;

    {
        SoapySDR::ArgInfo info;
        info.key = "dc_cancel";
        info.name = "RX DC Offset Blocker";
        info.description = "Enable lightweight 1-pole software DC offset removal on RX samples";
        info.value = "false";
        info.type = SoapySDR::ArgInfo::BOOL;
        list.push_back(info);
    }
    {
        SoapySDR::ArgInfo info;
        info.key = "iq_swap";
        info.name = "Swap I/Q";
        info.description = "Swap I and Q components in RX stream output (mirrors spectrum)";
        info.value = "false";
        info.type = SoapySDR::ArgInfo::BOOL;
        list.push_back(info);
    }
    {
        SoapySDR::ArgInfo info;
        info.key = "fpga_led0";
        info.name = "FPGA LED 0";
        info.description = "Control CaribouLite on-board LED 0";
        info.value = "false";
        info.type = SoapySDR::ArgInfo::BOOL;
        list.push_back(info);
    }
    {
        SoapySDR::ArgInfo info;
        info.key = "fpga_led1";
        info.name = "FPGA LED 1";
        info.description = "Control CaribouLite on-board LED 1";
        info.value = "false";
        info.type = SoapySDR::ArgInfo::BOOL;
        list.push_back(info);
    }

    return list;
}

//========================================================
void Cariboulite::writeSetting(const std::string &key, const std::string &value)
{
    if (key == "dc_cancel")
    {
        dc_cancel_enabled.store(parseBoolSetting(value), std::memory_order_relaxed);
        return;
    }
    if (key == "iq_swap")
    {
        iq_swap_enabled.store(parseBoolSetting(value), std::memory_order_relaxed);
        return;
    }
    if (key == "fpga_led0" || key == "fpga_led1")
    {
        std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
        int led0 = 0, led1 = 0, btn = 0, cfg = 0;
        caribou_fpga_get_io_ctrl_dig(&sess.sys.fpga, &led0, &led1, &btn, &cfg);
        if (key == "fpga_led0") led0 = parseBoolSetting(value) ? 1 : 0;
        else led1 = parseBoolSetting(value) ? 1 : 0;
        caribou_fpga_set_io_ctrl_dig(&sess.sys.fpga, led0, led1);
        return;
    }
    throw std::runtime_error("Cariboulite::writeSetting(" + key + ") unknown setting");
}

//========================================================
std::string Cariboulite::readSetting(const std::string &key) const
{
    if (key == "dc_cancel")
    {
        return dc_cancel_enabled.load(std::memory_order_relaxed) ? "true" : "false";
    }
    if (key == "iq_swap")
    {
        return iq_swap_enabled.load(std::memory_order_relaxed) ? "true" : "false";
    }
    if (key == "fpga_led0" || key == "fpga_led1")
    {
        std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
        int led0 = 0, led1 = 0, btn = 0, cfg = 0;
        caribou_fpga_get_io_ctrl_dig((caribou_fpga_st*)&sess.sys.fpga, &led0, &led1, &btn, &cfg);
        return ((key == "fpga_led0") ? led0 : led1) ? "true" : "false";
    }
    throw std::runtime_error("Cariboulite::readSetting(" + key + ") unknown setting");
}

/*******************************************************************
 * Time API
 ******************************************************************/
int64_t Cariboulite::steadyNowNs(void)
{
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

//========================================================
void Cariboulite::anchorStreamClockLocked(void)
{
    int64_t now_wall = steadyNowNs();
    int64_t cur_hw = base_hw_ns + (now_wall - base_wall_ns);
    stream_start_hw_ns = cur_hw;
    stream_time_offset_ns = 0;
    rx_sample_ticks = 0;
    rx_ticks_active = true;
}

//========================================================
void Cariboulite::releaseStreamClockLocked(void)
{
    if (!rx_ticks_active) return;
    double rate = current_rx_rate.load(std::memory_order_relaxed);
    int64_t cur_hw = stream_start_hw_ns + stream_time_offset_ns +
                     SoapySDR::ticksToTimeNs((long long)rx_sample_ticks, rate);
    base_wall_ns = steadyNowNs();
    base_hw_ns = cur_hw;
    rx_ticks_active = false;
}

//========================================================
long long Cariboulite::advanceRxTicksAndTimestamp(size_t num_samples)
{
    std::lock_guard<std::mutex> lock(time_mutex);
    double rate = current_rx_rate.load(std::memory_order_relaxed);
    if (!rx_ticks_active)
    {
        anchorStreamClockLocked();
    }
    uint64_t start_tick = rx_sample_ticks;
    rx_sample_ticks += (uint64_t)num_samples;
    return (long long)(stream_start_hw_ns + stream_time_offset_ns +
                       SoapySDR::ticksToTimeNs((long long)start_tick, rate));
}

//========================================================
bool Cariboulite::hasHardwareTime(const std::string &what) const
{
    return what.empty();
}

//========================================================
long long Cariboulite::getHardwareTime(const std::string &what) const
{
    if (!what.empty())
    {
        throw std::runtime_error("Cariboulite::getHardwareTime(" + what + ") unknown time source");
    }
    std::lock_guard<std::mutex> lock(time_mutex);
    if (rx_ticks_active)
    {
        double rate = current_rx_rate.load(std::memory_order_relaxed);
        return (long long)(stream_start_hw_ns + stream_time_offset_ns +
                           SoapySDR::ticksToTimeNs((long long)rx_sample_ticks, rate));
    }
    int64_t now_wall = steadyNowNs();
    return (long long)(base_hw_ns + (now_wall - base_wall_ns));
}

//========================================================
void Cariboulite::setHardwareTime(const long long timeNs, const std::string &what)
{
    if (!what.empty())
    {
        throw std::runtime_error("Cariboulite::setHardwareTime(" + what + ") unknown time source");
    }
    std::lock_guard<std::mutex> lock(time_mutex);
    int64_t now_wall = steadyNowNs();
    if (rx_ticks_active)
    {
        double rate = current_rx_rate.load(std::memory_order_relaxed);
        int64_t cur_hw = stream_start_hw_ns + stream_time_offset_ns +
                         SoapySDR::ticksToTimeNs((long long)rx_sample_ticks, rate);
        stream_time_offset_ns += (int64_t)timeNs - cur_hw;
    }
    base_wall_ns = now_wall;
    base_hw_ns = (int64_t)timeNs;
}
