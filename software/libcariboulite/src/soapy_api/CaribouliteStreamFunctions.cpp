#include "Cariboulite.hpp"
#include "cariboulite_config_default.h"
#include <SoapySDR/Errors.h>
#include <SoapySDR/Time.hpp>
#include <algorithm>
#include <cctype>
#include <cstdlib>

static bool parseStreamBool(const SoapySDR::Kwargs &args, const std::string &key, bool default_val)
{
    auto it = args.find(key);
    if (it == args.end()) return default_val;
    std::string v = it->second;
    std::transform(v.begin(), v.end(), v.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return (v == "1" || v == "true" || v == "yes" || v == "on");
}

static size_t parseStreamSize(const SoapySDR::Kwargs &args, const std::string &key, size_t default_val)
{
    auto it = args.find(key);
    if (it == args.end() || it->second.empty()) return default_val;
    try
    {
        long long parsed = std::stoll(it->second);
        if (parsed <= 0) return default_val;
        return static_cast<size_t>(parsed);
    }
    catch (...)
    {
        throw std::invalid_argument("Cariboulite::setupStream: invalid integer argument " +
                                    key + "=" + it->second);
    }
}

//========================================================
std::vector<std::string> Cariboulite::getStreamFormats(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    return {
        SOAPY_SDR_CS16,
        SOAPY_SDR_CS12,
        SOAPY_SDR_CS8,
        SOAPY_SDR_CF32,
        SOAPY_SDR_CF64,
    };
}

//========================================================
std::string Cariboulite::getNativeStreamFormat(const int direction, const size_t channel, double &fullScale) const
{
    validateChannel(direction, channel);
    // Native CS16 samples are MSB-aligned (raw 13-bit << 3) to match standard
    // SoapySDR full-scale converters ([-32768, 32760]). Pass stream arg
    // raw13bit=true to receive legacy right-aligned 13-bit integers ([-4096, 4095]).
    fullScale = 32768.0;
    return SOAPY_SDR_CS16;
}

//========================================================
SoapySDR::ArgInfoList Cariboulite::getStreamArgsInfo(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    SoapySDR::ArgInfoList streamArgs;
    if (direction == SOAPY_SDR_RX)
    {
        {
            SoapySDR::ArgInfo info;
            info.key = "bufflen";
            info.value = "0";
            info.name = "Buffer Length";
            info.description = "Stream MTU in complex samples (0 = automatic rate-scaled 2048..16384; valid 512..65536)";
            info.units = "samples";
            info.type = SoapySDR::ArgInfo::INT;
            info.range = SoapySDR::Range(512, 65536, 4);
            streamArgs.push_back(info);
        }
        {
            SoapySDR::ArgInfo info;
            info.key = "buffers";
            info.value = "16";
            info.name = "Direct Access Buffers";
            info.description = "Number of 64-byte aligned Direct Buffer Access ring buffers (4..64)";
            info.type = SoapySDR::ArgInfo::INT;
            info.range = SoapySDR::Range(4, 64, 1);
            streamArgs.push_back(info);
        }
        {
            SoapySDR::ArgInfo info;
            info.key = "raw13bit";
            info.value = "false";
            info.name = "Raw 13-bit CS16";
            info.description = "Deliver legacy right-aligned 13-bit CS16 samples ([-4096, 4095]) instead of MSB-aligned";
            info.type = SoapySDR::ArgInfo::BOOL;
            streamArgs.push_back(info);
        }
    }
    else if (direction == SOAPY_SDR_TX)
    {
        {
            SoapySDR::ArgInfo info;
            info.key = "bufflen";
            info.value = "0";
            info.name = "Buffer Length";
            info.description = "Stream MTU in complex samples (0 = automatic rate-scaled 2048..16384; valid 512..65536)";
            info.units = "samples";
            info.type = SoapySDR::ArgInfo::INT;
            info.range = SoapySDR::Range(512, 65536, 4);
            streamArgs.push_back(info);
        }
        {
            SoapySDR::ArgInfo info;
            info.key = "raw13bit";
            info.value = "false";
            info.name = "Raw 13-bit CS16";
            info.description = "Accept legacy right-aligned 13-bit CS16 samples ([-4096, 4095]) instead of MSB-aligned";
            info.type = SoapySDR::ArgInfo::BOOL;
            streamArgs.push_back(info);
        }
        {
            SoapySDR::ArgInfo cw;
            cw.key = "CW";
            cw.value = "0";
            cw.name = "CW output";
            if (cariboulite_radio_tx_iq_supported((cariboulite_radio_state_st*)radio))
            {
                cw.description = "1 = transmit a plain CW carrier; 0 = transmit live I/Q samples (RP1 PIO + FPGA v2+)";
            }
            else
            {
                cw.description = "1 = transmit a plain carrier (I/Q TX requires Raspberry Pi 5 with FPGA v2+)";
            }
            cw.type = SoapySDR::ArgInfo::STRING;
            cw.options = {"0", "1"};
            streamArgs.push_back(cw);
        }
    }
    return streamArgs;
}

//========================================================
SoapySDR::Stream *Cariboulite::setupStream(const int direction,
                                           const std::string &format,
                                           const std::vector<size_t> &channels,
                                           const SoapySDR::Kwargs &args)
{
    if (direction != SOAPY_SDR_RX && direction != SOAPY_SDR_TX)
    {
        throw std::invalid_argument("Cariboulite::setupStream: invalid direction");
    }
    if (channels.size() > 1)
    {
        throw std::out_of_range("Cariboulite::setupStream: only 1 channel (0) supported per S1G/HiF device");
    }
    for (size_t ch : channels)
    {
        validateChannel(direction, ch);
    }

    // The stream wrappers are pre-created (one for RX and one for TX);
    // their DBA buffers are allocated here so probing costs zero memory.
    SoapySDR::Stream *stream = (direction == SOAPY_SDR_TX) ? tx_stream : rx_stream;
    SoapySDR_logf(SOAPY_SDR_INFO, "setupStream: dir= %s, format= %s",
                  direction == SOAPY_SDR_TX ? "TX" : "RX",
                  format.c_str());

    if (stream == active_stream.load(std::memory_order_acquire))
    {
        throw std::runtime_error("Cariboulite::setupStream: stream is currently active; deactivate first");
    }

    bool use_cw = false;
    if (direction == SOAPY_SDR_TX)
    {
        use_cw = parseStreamBool(args, "CW", false);
        if (!use_cw && !cariboulite_radio_tx_iq_supported(radio))
        {
            throw std::runtime_error("CaribouLite: I/Q sample TX requires Raspberry Pi 5 (RP1 PIO) with FPGA gateware v2+. "
                                     "Use CW=1 for a plain carrier on older boards");
        }
    }

    size_t req_bufflen = parseStreamSize(args, "bufflen", 0);
    size_t req_buffers = parseStreamSize(args, "buffers", 0);
    bool use_raw13 = parseStreamBool(args, "raw13bit", false);
    double rate_hz = (direction == SOAPY_SDR_TX)
                         ? current_tx_rate.load(std::memory_order_relaxed)
                         : current_rx_rate.load(std::memory_order_relaxed);

    stream->configure(format, rate_hz, req_bufflen, req_buffers, use_raw13);

    // only the TX stream can ever have this set, activateStream applies it
    stream->cw_output = (direction == SOAPY_SDR_TX) && use_cw;
    return stream;
}

//========================================================
void Cariboulite::closeStream(SoapySDR::Stream *stream)
{
    if (stream == nullptr) return;
    if (stream == active_stream.load(std::memory_order_acquire))
    {
        stopActiveStream();
    }
    stream->releaseBuffers();
}

//========================================================
// Switch the radio off if one of our streams is active
int Cariboulite::stopActiveStream(void)
{
    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
    SoapySDR::Stream *stream = active_stream.exchange(nullptr, std::memory_order_acq_rel);

    // at program exit the driver may already be released
    if (stream == nullptr) return 0;

    stream->activateStream(0);
    stream->resetRemainder();

    {
        std::lock_guard<std::mutex> tlock(time_mutex);
        releaseStreamClockLocked();
    }

    if (sess.sys.system_status == sys_status_unintialized) return 0;

    int ret = cariboulite_radio_activate_channel(radio, stream->getInnerStreamType(), false);
    cariboulite_radio_set_cw_outputs(radio, false, false);
    return ret == 0 ? 0 : SOAPY_SDR_STREAM_ERROR;
}

//========================================================
size_t Cariboulite::getStreamMTU(SoapySDR::Stream *stream) const
{
    if (stream != nullptr)
    {
        size_t m = stream->getConfiguredMTU();
        if (m > 0) return m;
    }
    return cariboulite_radio_get_native_mtu_size_samples((cariboulite_radio_state_st*)radio);
}

//========================================================
int Cariboulite::activateStream(SoapySDR::Stream *stream,
                                const int flags,
                                const long long timeNs,
                                const size_t numElems)
{
    (void)timeNs;
    if (stream == nullptr) return SOAPY_SDR_STREAM_ERROR;

    // Hardware trigger wait is not supported on CaribouLite
    if (flags & SOAPY_SDR_WAIT_TRIGGER)
    {
        SoapySDR_logf(SOAPY_SDR_WARNING, "activateStream: SOAPY_SDR_WAIT_TRIGGER is not supported");
        return SOAPY_SDR_NOT_SUPPORTED;
    }

    std::lock_guard<std::recursive_mutex> lock(SoapyCaribouliteSession::controlMutex);
    const char *dir = stream->getInnerStreamType() == cariboulite_channel_dir_tx ? "TX" : "RX";

    // RX and TX share one radio
    if (stream != active_stream.load(std::memory_order_acquire))
    {
        stopActiveStream();
    }

    stream->resetRemainder();
    stream->clearStatusEvents();
    stream->dc_blocker.reset();

    if ((flags & SOAPY_SDR_END_BURST) && numElems > 0)
    {
        stream->finite_burst = true;
        stream->burst_remaining = numElems;
    }
    else
    {
        stream->finite_burst = false;
        stream->burst_remaining = 0;
    }

    cariboulite_radio_set_cw_outputs(radio, false, stream->cw_output);
    int ret = cariboulite_radio_activate_channel(radio, stream->getInnerStreamType(), true);
    if (ret != 0)
    {
        cariboulite_radio_set_cw_outputs(radio, false, false);
        // The raw code can't be passed on, -1 is SOAPY_SDR_TIMEOUT
        if (ret == CARIBOULITE_RADIO_ERR_BUSY)
        {
            SoapySDR_logf(SOAPY_SDR_ERROR, "activateStream %s: the other channel is streaming, only one can at a time", dir);
            return SOAPY_SDR_NOT_SUPPORTED;
        }
        if (ret == CARIBOULITE_RADIO_ERR_NOT_SUPPORTED)
        {
            SoapySDR_logf(SOAPY_SDR_ERROR, "activateStream %s: I/Q TX requires RP1 PIO transport and FPGA v2+; only CW=1 is supported here", dir);
            return SOAPY_SDR_NOT_SUPPORTED;
        }
        SoapySDR_logf(SOAPY_SDR_ERROR, "activateStream %s: the radio could not be started (%d)", dir, ret);
        return SOAPY_SDR_STREAM_ERROR;
    }

    if (stream->getInnerStreamType() == cariboulite_channel_dir_rx)
    {
        std::lock_guard<std::mutex> tlock(time_mutex);
        anchorStreamClockLocked();
    }

    stream->activateStream(1);
    active_stream.store(stream, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return 0;
}

//========================================================
int Cariboulite::deactivateStream(SoapySDR::Stream *stream, const int flags, const long long timeNs)
{
    (void)flags;
    (void)timeNs;
    if (stream == nullptr) return 0;
    // the other stream may be running, leave it alone
    if (stream != active_stream.load(std::memory_order_acquire)) return 0;
    return stopActiveStream();
}

//========================================================
// Direct Buffer Access (DBA) API
//========================================================
size_t Cariboulite::getNumDirectAccessBuffers(SoapySDR::Stream *stream)
{
    if (stream == nullptr) return 0;
    return stream->getNumBuffers();
}

//========================================================
int Cariboulite::getDirectAccessBufferAddrs(SoapySDR::Stream *stream, const size_t handle, void **buffs)
{
    if (stream == nullptr || buffs == nullptr) return SOAPY_SDR_STREAM_ERROR;
    void *addr = stream->getBufferAddr(handle);
    if (addr == nullptr) return SOAPY_SDR_STREAM_ERROR;
    buffs[0] = addr;
    return 0;
}

//========================================================
int Cariboulite::acquireReadBuffer(SoapySDR::Stream *stream,
                                   size_t &handle,
                                   const void **buffs,
                                   int &flags,
                                   long long &timeNs,
                                   const long timeoutUs)
{
    flags = 0;
    timeNs = 0;

    if (stream == nullptr || buffs == nullptr)
    {
        return SOAPY_SDR_STREAM_ERROR;
    }
    if (stream->getInnerStreamType() != cariboulite_channel_dir_rx)
    {
        return SOAPY_SDR_NOT_SUPPORTED;
    }
    if (stream != active_stream.load(std::memory_order_acquire) || !stream->isStreamActive())
    {
        SoapySDR::Stream::WaitTimeout(timeoutUs);
        return SOAPY_SDR_TIMEOUT;
    }
    if (stream->finite_burst && stream->burst_remaining == 0)
    {
        SoapySDR::Stream::WaitTimeout(timeoutUs);
        return SOAPY_SDR_TIMEOUT;
    }

    size_t slot = 0;
    int slot_rc = stream->acquireSlot(slot);
    if (slot_rc != 0)
    {
        if (slot_rc == SOAPY_SDR_OVERFLOW)
        {
            SoapySDR_log(SOAPY_SDR_SSI, "O");
            stream->pushStatusEvent(SOAPY_SDR_OVERFLOW, getHardwareTime(""));
        }
        return slot_rc;
    }

    size_t want_elems = stream->getConfiguredMTU();
    if (stream->finite_burst && stream->burst_remaining < want_elems)
    {
        want_elems = stream->burst_remaining;
    }

    bool overflowed = false;
    int got = stream->ReadNative(stream->native_scratch, want_elems, timeoutUs, overflowed);
    if (got <= 0)
    {
        stream->releaseSlot(slot);
        if (got == SOAPY_SDR_OVERFLOW)
        {
            SoapySDR_log(SOAPY_SDR_SSI, "O");
            stream->pushStatusEvent(SOAPY_SDR_OVERFLOW, getHardwareTime(""));
        }
        else if (got == SOAPY_SDR_CORRUPTION)
        {
            stream->pushStatusEvent(SOAPY_SDR_CORRUPTION, getHardwareTime(""));
        }
        return got;
    }

    stream->ApplyRxDsp(stream->native_scratch,
                       static_cast<size_t>(got),
                       dc_cancel_enabled.load(std::memory_order_relaxed),
                       iq_swap_enabled.load(std::memory_order_relaxed));

    void *out_ptr = stream->getBufferAddr(slot);
    int conv = stream->ConvertNativeToOutput(stream->native_scratch, out_ptr, static_cast<size_t>(got));
    if (conv < 0)
    {
        stream->releaseSlot(slot);
        return conv;
    }

    timeNs = advanceRxTicksAndTimestamp(static_cast<size_t>(got));
    flags = SOAPY_SDR_HAS_TIME;

    if (stream->finite_burst)
    {
        if (static_cast<size_t>(got) >= stream->burst_remaining)
        {
            stream->burst_remaining = 0;
            flags |= SOAPY_SDR_END_BURST;
        }
        else
        {
            stream->burst_remaining -= static_cast<size_t>(got);
        }
    }

    handle = slot;
    buffs[0] = out_ptr;
    return got;
}

//========================================================
void Cariboulite::releaseReadBuffer(SoapySDR::Stream *stream, const size_t handle)
{
    if (stream == nullptr) return;
    stream->releaseSlot(handle);
}

//========================================================
int Cariboulite::readStream(SoapySDR::Stream *stream,
                            void * const *buffs,
                            const size_t numElems,
                            int &flags,
                            long long &timeNs,
                            const long timeoutUs)
{
    flags = 0;
    timeNs = 0;

    if (stream == nullptr || buffs == nullptr || buffs[0] == nullptr)
    {
        return SOAPY_SDR_STREAM_ERROR;
    }
    if (stream->getInnerStreamType() != cariboulite_channel_dir_rx)
    {
        return SOAPY_SDR_NOT_SUPPORTED;
    }
    if (numElems == 0)
    {
        timeNs = getHardwareTime("");
        return 0;
    }

    const size_t bpe = stream->bytesPerElement();

    // Serve any remaining samples from a previously acquired DBA buffer first
    if (stream->rem_active)
    {
        if (stream != active_stream.load(std::memory_order_acquire))
        {
            stream->resetRemainder();
            SoapySDR::Stream::WaitTimeout(timeoutUs);
            return SOAPY_SDR_TIMEOUT;
        }

        const size_t to_copy = std::min(numElems, stream->rem_remaining);
        std::memcpy(buffs[0], stream->rem_ptr + stream->rem_offset * bpe, to_copy * bpe);

        double rate = current_rx_rate.load(std::memory_order_relaxed);
        timeNs = stream->rem_timeNs + SoapySDR::ticksToTimeNs(static_cast<long long>(stream->rem_offset), rate);

        stream->rem_offset += to_copy;
        stream->rem_remaining -= to_copy;

        if (stream->rem_remaining > 0)
        {
            flags = (stream->rem_flags & ~SOAPY_SDR_END_BURST) | SOAPY_SDR_MORE_FRAGMENTS;
        }
        else
        {
            flags = stream->rem_flags & ~SOAPY_SDR_MORE_FRAGMENTS;
            size_t done_handle = stream->rem_handle;
            stream->rem_active = false;
            stream->rem_handle = 0;
            stream->rem_ptr = nullptr;
            stream->rem_offset = 0;
            releaseReadBuffer(stream, done_handle);
        }
        return static_cast<int>(to_copy);
    }

    // Acquire a fresh DBA buffer
    size_t handle = 0;
    const void *dba_buffs[1] = {nullptr};
    int acq_flags = 0;
    long long acq_timeNs = 0;

    int got = acquireReadBuffer(stream, handle, dba_buffs, acq_flags, acq_timeNs, timeoutUs);
    if (got <= 0)
    {
        return got;
    }

    const size_t got_elems = static_cast<size_t>(got);
    const size_t to_copy = std::min(numElems, got_elems);
    std::memcpy(buffs[0], dba_buffs[0], to_copy * bpe);
    timeNs = acq_timeNs;

    if (got_elems > to_copy)
    {
        stream->rem_active = true;
        stream->rem_handle = handle;
        stream->rem_ptr = static_cast<const uint8_t *>(dba_buffs[0]);
        stream->rem_offset = to_copy;
        stream->rem_remaining = got_elems - to_copy;
        stream->rem_timeNs = acq_timeNs;
        stream->rem_flags = acq_flags;
        flags = (acq_flags & ~SOAPY_SDR_END_BURST) | SOAPY_SDR_MORE_FRAGMENTS;
    }
    else
    {
        flags = acq_flags & ~SOAPY_SDR_MORE_FRAGMENTS;
        releaseReadBuffer(stream, handle);
    }

    return static_cast<int>(to_copy);
}

//========================================================
int Cariboulite::readStreamStatus(SoapySDR::Stream *stream,
                                  size_t &chanMask,
                                  int &flags,
                                  long long &timeNs,
                                  const long timeoutUs)
{
    chanMask = 0;
    flags = 0;
    timeNs = 0;
    if (stream == nullptr) return SOAPY_SDR_STREAM_ERROR;
    return stream->popStatusEvent(chanMask, flags, timeNs, timeoutUs);
}

//========================================================
int Cariboulite::writeStream(SoapySDR::Stream *stream,
                             const void * const *buffs,
                             const size_t numElems,
                             int &flags,
                             const long long timeNs,
                             const long timeoutUs)
{
    (void)timeNs;
    if (stream == nullptr || (numElems > 0 && (buffs == nullptr || buffs[0] == nullptr)))
    {
        return SOAPY_SDR_STREAM_ERROR;
    }
    if (stream->getInnerStreamType() != cariboulite_channel_dir_tx)
    {
        return SOAPY_SDR_NOT_SUPPORTED;
    }
    if (stream->cw_output)
    {
        return SOAPY_SDR_NOT_SUPPORTED;
    }
    if (stream != active_stream.load(std::memory_order_acquire) || !stream->isStreamActive())
    {
        SoapySDR::Stream::WaitTimeout(timeoutUs);
        return SOAPY_SDR_TIMEOUT;
    }

    const bool end_burst = (flags & SOAPY_SDR_END_BURST) != 0;
    bool underflowed = false;
    int ret = stream->WriteSamplesGen((numElems > 0) ? buffs[0] : nullptr,
                                      numElems, timeoutUs, end_burst, underflowed);
    if (underflowed)
    {
        SoapySDR_log(SOAPY_SDR_SSI, "U");
        stream->pushStatusEvent(SOAPY_SDR_UNDERFLOW, getHardwareTime(""));
    }
    flags &= ~SOAPY_SDR_MORE_FRAGMENTS;
    return ret;
}
