#include "Cariboulite.hpp"
#include <Iir.h>
#include <SoapySDR/Errors.h>
#include <SoapySDR/Time.hpp>
#include <chrono>
#include <cstdlib>

static constexpr size_t CACHE_LINE_BYTES = 64;
static constexpr size_t DEFAULT_DBA_BUFFERS = 16;
static constexpr size_t MIN_DBA_BUFFERS = 4;
static constexpr size_t MAX_DBA_BUFFERS = 64;
static constexpr size_t MIN_MTU_ELEMS = 512;
static constexpr size_t MAX_MTU_ELEMS = 65536;
static constexpr size_t MAX_STATUS_EVENTS = 64;

//=================================================================
static void *allocAligned64(size_t bytes)
{
    if (bytes < CACHE_LINE_BYTES) bytes = CACHE_LINE_BYTES;
    // posix_memalign requires alignment to be power of two and multiple of sizeof(void*)
    void *ptr = nullptr;
    if (posix_memalign(&ptr, CACHE_LINE_BYTES, bytes) != 0 || ptr == nullptr)
    {
        throw std::bad_alloc();
    }
    std::memset(ptr, 0, bytes);
    return ptr;
}

//=================================================================
size_t SoapySDR::Stream::defaultMtuForSampleRate(double sample_rate_hz)
{
    // Target ~4 ms latency per transfer; every value is an exact multiple of
    // RP1 PIO DMA_CHUNK (8192 bytes = 2048 samples) for zero partial-chunk stalls.
    if (sample_rate_hz >= 3000000.0) return 16384;  // 4.096 ms @ 4.0 MSPS
    if (sample_rate_hz >= 1500000.0) return 8192;   // 4.096 ms @ 2.0 MSPS
    if (sample_rate_hz >= 900000.0)  return 4096;   // 3.07-4.10 ms @ 1.33/1.0 MSPS
    return 2048;                                    // 2.56-5.12 ms @ 0.8-0.4 MSPS
}

//=================================================================
SoapySDR::Stream::Stream(cariboulite_radio_state_st *radio_handle, cariboulite_channel_dir_en dir)
    : radio(radio_handle)
    , native_dir(dir)
    , format(CARIBOULITE_FORMAT_INT16)
    , raw13bit(false)
    , cw_output(false)
    , mtu_size(defaultMtuForSampleRate(4000000.0))
    , configured_buffers(DEFAULT_DBA_BUFFERS)
    , user_custom_mtu(false)
    , stream_active(false)
    , configured(false)
    , next_slot_hint(0)
    , native_scratch(nullptr)
    , native_scratch_elems(0)
    , rem_active(false)
    , rem_handle(0)
    , rem_ptr(nullptr)
    , rem_offset(0)
    , rem_remaining(0)
    , rem_timeNs(0)
    , rem_flags(0)
    , finite_burst(false)
    , burst_remaining(0)
    , filterType(DigitalFilter_None)
    , filter_sample_rate(4000000.0)
    , filter_i(nullptr)
    , filter_q(nullptr)
{
    // Buffers are allocated lazily in configure() / setupStream() so probing
    // the device allocates zero stream buffers and emits zero log noise.
    setFilterSampleRate(4000000.0);
}

//=================================================================
SoapySDR::Stream::~Stream()
{
    filterType.store(DigitalFilter_None, std::memory_order_relaxed);
    filter_i = nullptr;
    filter_q = nullptr;
    stream_active.store(false, std::memory_order_release);
    releaseBuffers();
}

//=================================================================
size_t SoapySDR::Stream::getMTUSizeElements(void) const
{
    if (mtu_size > 0) return mtu_size;
    return cariboulite_radio_get_native_mtu_size_samples(radio);
}

//=================================================================
size_t SoapySDR::Stream::bytesPerElement(void) const
{
    switch (format)
    {
        case CARIBOULITE_FORMAT_FLOAT32: return 8;
        case CARIBOULITE_FORMAT_FLOAT64: return 16;
        case CARIBOULITE_FORMAT_INT16:   return 4;
        case CARIBOULITE_FORMAT_INT12:   return 3;
        case CARIBOULITE_FORMAT_INT8:    return 2;
        default:                         return 4;
    }
}

//=================================================================
int SoapySDR::Stream::setFormat(const std::string &fmt)
{
    if (fmt == SOAPY_SDR_CS16)      format = CARIBOULITE_FORMAT_INT16;
    else if (fmt == SOAPY_SDR_CS12) format = CARIBOULITE_FORMAT_INT12;
    else if (fmt == SOAPY_SDR_CS8)  format = CARIBOULITE_FORMAT_INT8;
    else if (fmt == SOAPY_SDR_CF32) format = CARIBOULITE_FORMAT_FLOAT32;
    else if (fmt == SOAPY_SDR_CF64) format = CARIBOULITE_FORMAT_FLOAT64;
    else return -1;
    return 0;
}

//=================================================================
void SoapySDR::Stream::configure(const std::string &fmt,
                                 double sample_rate_hz,
                                 size_t requested_bufflen,
                                 size_t requested_buffers,
                                 bool use_raw13bit)
{
    if (setFormat(fmt) != 0)
    {
        throw std::runtime_error("setupStream invalid format " + fmt);
    }

    releaseBuffers();

    raw13bit = use_raw13bit;

    if (requested_bufflen > 0)
    {
        size_t clamped = requested_bufflen;
        if (clamped < MIN_MTU_ELEMS) clamped = MIN_MTU_ELEMS;
        if (clamped > MAX_MTU_ELEMS) clamped = MAX_MTU_ELEMS;
        // Round to multiple of 4 elements for clean SIMD & DMA alignment
        clamped = (clamped + 3u) & ~size_t(3u);
        mtu_size = clamped;
        user_custom_mtu = true;
    }
    else
    {
        mtu_size = defaultMtuForSampleRate(sample_rate_hz);
        user_custom_mtu = false;
    }

    size_t nbufs = (requested_buffers > 0) ? requested_buffers : DEFAULT_DBA_BUFFERS;
    if (nbufs < MIN_DBA_BUFFERS) nbufs = MIN_DBA_BUFFERS;
    if (nbufs > MAX_DBA_BUFFERS) nbufs = MAX_DBA_BUFFERS;
    configured_buffers = nbufs;

    const size_t out_bytes = mtu_size * bytesPerElement();
    const size_t scratch_bytes = mtu_size * sizeof(cariboulite_sample_complex_int16);

    try
    {
        std::lock_guard<std::mutex> lk(slot_mutex);
        ring_buffers.reserve(nbufs);
        slot_in_use.assign(nbufs, 0);
        next_slot_hint = 0;

        for (size_t i = 0; i < nbufs; ++i)
        {
            ring_buffers.push_back(allocAligned64(out_bytes));
        }

        native_scratch = static_cast<cariboulite_sample_complex_int16 *>(allocAligned64(scratch_bytes));
        native_scratch_elems = mtu_size;
    }
    catch (...)
    {
        releaseBuffers();
        throw;
    }

    dc_blocker.reset();
    clearStatusEvents();
    configured.store(true, std::memory_order_release);

    SoapySDR_logf(SOAPY_SDR_DEBUG,
                  "Configured %s stream: fmt=%s mtu=%zu elems (%zu bytes) buffers=%zu raw13bit=%d",
                  native_dir == cariboulite_channel_dir_rx ? "RX" : "TX",
                  fmt.c_str(), mtu_size, out_bytes, nbufs, raw13bit ? 1 : 0);
}

//=================================================================
void SoapySDR::Stream::releaseBuffers(void)
{
    resetRemainder();
    std::lock_guard<std::mutex> lk(slot_mutex);
    for (void *p : ring_buffers)
    {
        std::free(p);
    }
    ring_buffers.clear();
    slot_in_use.clear();
    next_slot_hint = 0;

    if (native_scratch != nullptr)
    {
        std::free(native_scratch);
        native_scratch = nullptr;
        native_scratch_elems = 0;
    }
    configured.store(false, std::memory_order_release);
}

//=================================================================
void *SoapySDR::Stream::getBufferAddr(size_t handle) const
{
    if (handle >= ring_buffers.size()) return nullptr;
    return ring_buffers[handle];
}

//=================================================================
int SoapySDR::Stream::acquireSlot(size_t &handle)
{
    std::lock_guard<std::mutex> lk(slot_mutex);
    const size_t n = slot_in_use.size();
    if (n == 0) return SOAPY_SDR_STREAM_ERROR;

    for (size_t i = 0; i < n; ++i)
    {
        size_t idx = (next_slot_hint + i) % n;
        if (slot_in_use[idx] == 0)
        {
            slot_in_use[idx] = 1;
            next_slot_hint = (idx + 1) % n;
            handle = idx;
            return 0;
        }
    }
    return SOAPY_SDR_OVERFLOW;
}

//=================================================================
void SoapySDR::Stream::releaseSlot(size_t handle)
{
    std::lock_guard<std::mutex> lk(slot_mutex);
    if (handle < slot_in_use.size())
    {
        slot_in_use[handle] = 0;
    }
}

//=================================================================
void SoapySDR::Stream::resetRemainder(void)
{
    if (rem_active)
    {
        releaseSlot(rem_handle);
        rem_active = false;
        rem_handle = 0;
        rem_ptr = nullptr;
        rem_offset = 0;
        rem_remaining = 0;
        rem_timeNs = 0;
        rem_flags = 0;
    }
}

//=================================================================
void SoapySDR::Stream::pushStatusEvent(int code, long long timeNs)
{
    std::lock_guard<std::mutex> lk(status_mutex);
    if (status_queue.size() >= MAX_STATUS_EVENTS)
    {
        status_queue.pop_front();
    }
    status_queue.push_back({code, timeNs});
    status_cv.notify_one();
}

//=================================================================
int SoapySDR::Stream::popStatusEvent(size_t &chanMask, int &flags, long long &timeNs, long timeout_us)
{
    std::unique_lock<std::mutex> lk(status_mutex);
    if (status_queue.empty())
    {
        if (timeout_us <= 0) return SOAPY_SDR_TIMEOUT;
        auto wait_dur = std::chrono::microseconds(timeout_us);
        if (!status_cv.wait_for(lk, wait_dur, [this]() { return !status_queue.empty(); }))
        {
            return SOAPY_SDR_TIMEOUT;
        }
    }
    StatusEvent ev = status_queue.front();
    status_queue.pop_front();
    chanMask = (1u << 0);
    flags = SOAPY_SDR_HAS_TIME;
    timeNs = ev.timeNs;
    return ev.code;
}

//=================================================================
void SoapySDR::Stream::clearStatusEvents(void)
{
    std::lock_guard<std::mutex> lk(status_mutex);
    status_queue.clear();
}

//=================================================================
// The filters depend on the sample rate, call this whenever it changes
void SoapySDR::Stream::setFilterSampleRate(double sample_rate)
{
    std::lock_guard<std::mutex> lock(filter_mutex);
    filter_sample_rate = sample_rate;
    filt20_i.setup(sample_rate, 20e3 / 2);
    filt50_i.setup(sample_rate, 50e3 / 2);
    filt100_i.setup(sample_rate, 100e3 / 2);

    filt20_q.setup(sample_rate, 20e3 / 2);
    filt50_q.setup(sample_rate, 50e3 / 2);
    filt100_q.setup(sample_rate, 100e3 / 2);

    if (!user_custom_mtu && !configured.load(std::memory_order_acquire))
    {
        mtu_size = defaultMtuForSampleRate(sample_rate);
    }
}

//=================================================================
void SoapySDR::Stream::setDigitalFilter(DigitalFilterType type)
{
    std::lock_guard<std::mutex> lock(filter_mutex);
    switch (type)
    {
        case DigitalFilter_20KHz:  filter_i = &filt20_i;  filter_q = &filt20_q;  break;
        case DigitalFilter_50KHz:  filter_i = &filt50_i;  filter_q = &filt50_q;  break;
        case DigitalFilter_100KHz: filter_i = &filt100_i; filter_q = &filt100_q; break;
        case DigitalFilter_None:
        default:
            filter_i = nullptr;
            filter_q = nullptr;
            break;
    }
    filterType.store(type, std::memory_order_relaxed);
}

//=================================================================
// Wait out a read timeout, in steps of at most 100 ms
void SoapySDR::Stream::WaitTimeout(long timeout_us)
{
    if (timeout_us > 100000) timeout_us = 100000;
    if (timeout_us > 0) std::this_thread::sleep_for(std::chrono::microseconds(timeout_us));
}

//=================================================================
int SoapySDR::Stream::ReadNative(cariboulite_sample_complex_int16 *buffer,
                                 size_t num_samples,
                                 long timeout_us,
                                 bool &overflowed)
{
    overflowed = false;
    int dropped = cariboulite_radio_get_rx_dropped(radio);
    if (dropped > 0)
    {
        SoapyCaribouliteSession::rxDroppedTotal.fetch_add((uint64_t)dropped, std::memory_order_relaxed);
        overflowed = true;
        return SOAPY_SDR_OVERFLOW;
    }

    int timeout_ms = 0;
    if (timeout_us > 0)
    {
        long ms = (timeout_us + 999) / 1000;
        if (ms > 30000) ms = 30000;
        timeout_ms = (int)ms;
    }

    auto start = std::chrono::steady_clock::now();
    int ret = cariboulite_radio_read_samples_timeout(radio, buffer, nullptr, num_samples, timeout_ms);
    if (ret == -1)
    {
        return SOAPY_SDR_STREAM_ERROR;
    }
    else if (ret == -3)
    {
        return SOAPY_SDR_CORRUPTION;
    }
    else if (ret < 0)
    {
        // -2 reserved for debug modes
        return 0;
    }
    else if (ret == 0)
    {
        // Driver can return early if a failed tune stopped the stream; avoid spinning
        long waited_us = (long)std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - start).count();
        if (timeout_us > waited_us)
        {
            WaitTimeout(timeout_us - waited_us);
        }
        return SOAPY_SDR_TIMEOUT;
    }
    return ret;
}

//=================================================================
void SoapySDR::Stream::ApplyRxDsp(cariboulite_sample_complex_int16 *buf,
                                  size_t num_elements,
                                  bool dc_cancel,
                                  bool iq_swap)
{
    // 1. Optional narrowband Butterworth digital lowpass filter (<= 100 kHz BW)
    if (filterType.load(std::memory_order_relaxed) != DigitalFilter_None)
    {
        std::lock_guard<std::mutex> lock(filter_mutex);
        if (filter_i != nullptr && filter_q != nullptr)
        {
            for (size_t i = 0; i < num_elements; ++i)
            {
                buf[i].i = cariboulite_conv::clamp13((int32_t)std::lrintf(filter_i->filter((float)buf[i].i)));
                buf[i].q = cariboulite_conv::clamp13((int32_t)std::lrintf(filter_q->filter((float)buf[i].q)));
            }
        }
    }

    // 2. Optional 1-pole software DC offset removal
    if (dc_cancel)
    {
        dc_blocker.process(buf, num_elements);
    }

    // 3. Optional user software I/Q swap
    if (iq_swap)
    {
        cariboulite_conv::apply_iq_swap(buf, num_elements);
    }
}

//=================================================================
int SoapySDR::Stream::ConvertNativeToOutput(const cariboulite_sample_complex_int16 *src,
                                            void *dst,
                                            size_t num_elements)
{
    switch (format)
    {
        case CARIBOULITE_FORMAT_INT16:
            if (raw13bit)
                cariboulite_conv::raw13_to_cs16_raw(src, static_cast<int16_t *>(dst), num_elements);
            else
                cariboulite_conv::raw13_to_cs16_msb(src, static_cast<int16_t *>(dst), num_elements);
            break;

        case CARIBOULITE_FORMAT_INT12:
            cariboulite_conv::raw13_to_cs12(src, static_cast<uint8_t *>(dst), num_elements);
            break;

        case CARIBOULITE_FORMAT_INT8:
            cariboulite_conv::raw13_to_cs8(src, static_cast<int8_t *>(dst), num_elements);
            break;

        case CARIBOULITE_FORMAT_FLOAT32:
            cariboulite_conv::raw13_to_cf32(src, static_cast<float *>(dst), num_elements);
            break;

        case CARIBOULITE_FORMAT_FLOAT64:
            cariboulite_conv::raw13_to_cf64(src, static_cast<double *>(dst), num_elements);
            break;

        default:
            return SOAPY_SDR_STREAM_ERROR;
    }
    return (int)num_elements;
}

//=================================================================
int SoapySDR::Stream::WriteSamplesGen(const void *buffer, size_t num_elements, long timeout_us,
                                      bool end_burst, bool &underflowed)
{
    underflowed = false;
    if (native_scratch == nullptr || native_scratch_elems == 0)
    {
        return SOAPY_SDR_STREAM_ERROR;
    }

    int underruns = cariboulite_radio_get_tx_underruns(radio);
    if (underruns > 0)
    {
        SoapyCaribouliteSession::txUnderrunTotal.fetch_add((uint64_t)underruns, std::memory_order_relaxed);
        underflowed = true;
    }

    if (num_elements == 0)
    {
        if (end_burst)
        {
            uint32_t drain_ms = (timeout_us > 0) ? (uint32_t)((timeout_us + 999) / 1000) : 0u;
            cariboulite_radio_end_tx_burst(radio, drain_ms);
        }
        return 0;
    }

    size_t n = (num_elements > native_scratch_elems) ? native_scratch_elems : num_elements;

    switch (format)
    {
        case CARIBOULITE_FORMAT_FLOAT32:
            cariboulite_conv::cf32_to_raw13(static_cast<const float *>(buffer), native_scratch, n);
            break;
        case CARIBOULITE_FORMAT_FLOAT64:
            cariboulite_conv::cf64_to_raw13(static_cast<const double *>(buffer), native_scratch, n);
            break;
        case CARIBOULITE_FORMAT_INT16:
            if (raw13bit)
                std::memcpy(native_scratch, buffer, n * sizeof(cariboulite_sample_complex_int16));
            else
                cariboulite_conv::cs16_msb_to_raw13(static_cast<const int16_t *>(buffer), native_scratch, n);
            break;
        case CARIBOULITE_FORMAT_INT12:
            cariboulite_conv::cs12_to_raw13(static_cast<const uint8_t *>(buffer), native_scratch, n);
            break;
        case CARIBOULITE_FORMAT_INT8:
            cariboulite_conv::cs8_to_raw13(static_cast<const int8_t *>(buffer), native_scratch, n);
            break;
        default:
            return SOAPY_SDR_STREAM_ERROR;
    }

    int timeout_ms = 0;
    if (timeout_us > 0)
    {
        long ms = (timeout_us + 999) / 1000;
        if (ms > 30000) ms = 30000;
        timeout_ms = (int)ms;
    }

    int ret = cariboulite_radio_write_samples_timeout(radio, native_scratch, n, timeout_ms);
    if (ret == CARIBOULITE_RADIO_ERR_NOT_SUPPORTED)
    {
        return SOAPY_SDR_NOT_SUPPORTED;
    }
    if (ret < 0)
    {
        return SOAPY_SDR_STREAM_ERROR;
    }
    if (ret == 0)
    {
        return SOAPY_SDR_TIMEOUT;
    }

    // If the caller marked END_BURST and we accepted the final chunk, signal PA ramp-down
    if (end_burst && static_cast<size_t>(ret) == num_elements)
    {
        cariboulite_radio_end_tx_burst(radio, 0);
    }

    return ret;
}
