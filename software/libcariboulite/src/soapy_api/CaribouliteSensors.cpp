#include "Cariboulite.hpp"
#include <iomanip>
#include <sstream>

//========================================================
// Device-level Sensors API
//========================================================
std::vector<std::string> Cariboulite::listSensors(void) const
{
    return {"CPU_GOVERNOR", "RX_DROPPED_CHUNKS", "TX_UNDERRUN_CHUNKS", "TRANSPORT"};
}

//========================================================
SoapySDR::ArgInfo Cariboulite::getSensorInfo(const std::string &key) const
{
    SoapySDR::ArgInfo info;
    if (key == "CPU_GOVERNOR")
    {
        info.key = "CPU_GOVERNOR";
        info.name = "CPU Frequency Governor";
        info.type = SoapySDR::ArgInfo::STRING;
        info.description = "Linux CPU scaling governor on cpu0 (performance recommended for 4 MSPS)";
        return info;
    }
    if (key == "RX_DROPPED_CHUNKS")
    {
        info.key = "RX_DROPPED_CHUNKS";
        info.name = "RX Dropped Chunks";
        info.type = SoapySDR::ArgInfo::INT;
        info.units = "chunks";
        info.description = "Cumulative RX chunks dropped due to host/FIFO overflow since session start";
        return info;
    }
    if (key == "TX_UNDERRUN_CHUNKS")
    {
        info.key = "TX_UNDERRUN_CHUNKS";
        info.name = "TX Underrun Chunks";
        info.type = SoapySDR::ArgInfo::INT;
        info.units = "chunks";
        info.description = "Cumulative TX chunks where host ran dry mid-burst since session start";
        return info;
    }
    if (key == "TRANSPORT")
    {
        info.key = "TRANSPORT";
        info.name = "Sample Bus Transport";
        info.type = SoapySDR::ArgInfo::STRING;
        info.description = "Active high-speed sample bus backend (rp1-pio on Pi 5/CM5, bcm-smi on Pi 0-4)";
        return info;
    }
    throw std::runtime_error("Cariboulite::getSensorInfo(" + key + ") unknown sensor");
}

//========================================================
std::string Cariboulite::readSensor(const std::string &key) const
{
    if (key == "CPU_GOVERNOR")
    {
        return SoapyCaribouliteSession::readCpuGovernor();
    }
    if (key == "RX_DROPPED_CHUNKS")
    {
        return std::to_string(SoapyCaribouliteSession::rxDroppedTotal.load(std::memory_order_relaxed));
    }
    if (key == "TX_UNDERRUN_CHUNKS")
    {
        return std::to_string(SoapyCaribouliteSession::txUnderrunTotal.load(std::memory_order_relaxed));
    }
    if (key == "TRANSPORT")
    {
        return (sess.sys.smi.rp1 != nullptr) ? "rp1-pio" : "bcm-smi";
    }
    throw std::runtime_error("Cariboulite::readSensor(" + key + ") unknown sensor");
}

//========================================================
// Channel-level Sensors API
//========================================================
static bool hasMixerOnChannel(const cariboulite_radio_state_st *radio, const sys_st &sys)
{
    return (radio->type == cariboulite_channel_hif &&
            sys.board_info.numeric_product_id == system_type_cariboulite_full);
}

//========================================================
std::vector<std::string> Cariboulite::listSensors(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::vector<std::string> lst;

    if (direction == SOAPY_SDR_RX)
    {
        lst.push_back("RSSI");
        lst.push_back("ENERGY");
    }
    lst.push_back("PLL_LOCK_MODEM");
    if (hasMixerOnChannel(radio, sess.sys))
    {
        lst.push_back("PLL_LOCK_MIXER");
    }

    return lst;
}

//========================================================
SoapySDR::ArgInfo Cariboulite::getSensorInfo(const int direction, const size_t channel, const std::string &key) const
{
    validateChannel(direction, channel);
    SoapySDR::ArgInfo info;
    if (direction == SOAPY_SDR_RX)
    {
        if (key == "RSSI")
        {
            info.name = "RX RSSI";
            info.key = "RSSI";
            info.type = SoapySDR::ArgInfo::FLOAT;
            info.units = "dBm";
            info.description = "Modem level RSSI measurement";
            info.range = SoapySDR::Range(-127.0, 4.0);
            return info;
        }
        if (key == "ENERGY")
        {
            info.name = "RX ENERGY";
            info.key = "ENERGY";
            info.type = SoapySDR::ArgInfo::FLOAT;
            info.units = "dBm";
            info.description = "Modem level energy detection (EDC) measurement";
            info.range = SoapySDR::Range(-127.0, 4.0);
            return info;
        }
    }

    if (key == "PLL_LOCK_MODEM")
    {
        info.name = "PLL Lock Modem";
        info.key = "PLL_LOCK_MODEM";
        info.type = SoapySDR::ArgInfo::BOOL;
        info.description = "Modem PLL lock indication";
        return info;
    }

    if (hasMixerOnChannel(radio, sess.sys) && key == "PLL_LOCK_MIXER")
    {
        info.name = "PLL Lock Mixer";
        info.key = "PLL_LOCK_MIXER";
        info.type = SoapySDR::ArgInfo::BOOL;
        info.description = "RFFC5072 mixer LO PLL lock indication (false in 2.4 GHz bypass mode)";
        return info;
    }

    throw std::runtime_error("Cariboulite::getSensorInfo(" + key + ") unknown channel sensor");
}

//========================================================
std::string Cariboulite::readSensor(const int direction, const size_t channel, const std::string &key) const
{
    validateChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);

    if (direction == SOAPY_SDR_RX)
    {
        if (key == "RSSI")
        {
            float rssi = 0.0f;
            cariboulite_radio_get_rssi((cariboulite_radio_state_st*)radio, &rssi);
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(1) << rssi;
            return oss.str();
        }
        if (key == "ENERGY")
        {
            float energy = 0.0f;
            cariboulite_radio_get_energy_det((cariboulite_radio_state_st*)radio, &energy);
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(1) << energy;
            return oss.str();
        }
    }

    if (key == "PLL_LOCK_MODEM")
    {
        bool locked = radio->modem_pll_locked;
        if (radio->active)
        {
            at86rf215_radio_pll_ctrl_st cfg = {};
            at86rf215_radio_get_pll_ctrl((at86rf215_st*)&sess.sys.modem,
                                         radio->type == cariboulite_channel_s1g ? at86rf215_rf_channel_900mhz : at86rf215_rf_channel_2400mhz,
                                         &cfg);
            locked = (cfg.pll_locked != 0);
            ((cariboulite_radio_state_st*)radio)->modem_pll_locked = locked;
        }
        return locked ? "true" : "false";
    }

    if (hasMixerOnChannel(radio, sess.sys) && key == "PLL_LOCK_MIXER")
    {
        if (radio->lo_frequency <= CARIBOULITE_MIN_LO)
        {
            // Mixer is powered down in 2.4 GHz bypass region
            return "false";
        }
        bool locked = radio->lo_pll_locked;
        if (radio->active)
        {
            rffc507x_device_status_st stat = {};
            rffc507x_readback_status((rffc507x_st*)&sess.sys.mixer, nullptr, &stat);
            locked = (stat.pll_lock != 0);
            ((cariboulite_radio_state_st*)radio)->lo_pll_locked = locked;
        }
        return locked ? "true" : "false";
    }

    throw std::runtime_error("Cariboulite::readSensor(" + key + ") unknown channel sensor");
}
