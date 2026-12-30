#pragma once
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Logger.h>
#include <SoapySDR/Types.h>
#include <SoapySDR/Formats.hpp>
#include <stdexcept>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <string>
#include <cstring>
#include <algorithm>
#include <vector>
#include <Iir.h>

#define ZF_LOG_LEVEL ZF_LOG_VERBOSE

#include "CaribouliteConverters.hpp"
#include "cariboulite_setup.h"
#include "cariboulite_radio.h"

#define DIG_FILT_ORDER      6

// The forward declared Stream Class
class SoapySDR::Stream
{
public:
    enum CaribouliteFormat
    {
        CARIBOULITE_FORMAT_FLOAT32  = 0,
        CARIBOULITE_FORMAT_INT16    = 1,
        CARIBOULITE_FORMAT_INT8     = 2,
        CARIBOULITE_FORMAT_FLOAT64  = 3,
        CARIBOULITE_FORMAT_INT12    = 4,
    };

    enum DigitalFilterType
    {
        DigitalFilter_None = 0,
        DigitalFilter_20KHz,
        DigitalFilter_50KHz,
        DigitalFilter_100KHz,
        DigitalFilter_200KHz,
    };

    struct StatusEvent
    {
        int code;
        long long timeNs;
    };

public:
    Stream(cariboulite_radio_state_st *radio, cariboulite_channel_dir_en dir);
    ~Stream();

    static size_t defaultMtuForSampleRate(double sample_rate_hz);
    static void WaitTimeout(long timeout_us);

    int setFormat(const std::string &fmt);
    size_t bytesPerElement(void) const;

    // Configure format, MTU (0 = rate-scaled default), DBA buffer count, and raw13bit mode.
    // Allocates 64-byte aligned DBA buffers lazily.
    void configure(const std::string &fmt,
                   double sample_rate_hz,
                   size_t requested_bufflen,
                   size_t requested_buffers,
                   bool use_raw13bit);
    void releaseBuffers(void);

    // DBA slot management
    size_t getNumBuffers(void) const { return ring_buffers.size(); }
    void *getBufferAddr(size_t handle) const;
    int acquireSlot(size_t &handle);
    void releaseSlot(size_t handle);
    void resetRemainder(void);

    // Native read/write helpers
    int ReadNative(cariboulite_sample_complex_int16 *buffer, size_t num_samples, long timeout_us, bool &overflowed);
    int ConvertNativeToOutput(const cariboulite_sample_complex_int16 *src, void *dst, size_t num_elements);
    void ApplyRxDsp(cariboulite_sample_complex_int16 *buf, size_t num_elements, bool dc_cancel, bool iq_swap);
    int WriteSamplesGen(const void *buffer, size_t num_elements, long timeout_us, bool end_burst, bool &underflowed);

    // Async status queue for readStreamStatus()
    void pushStatusEvent(int code, long long timeNs);
    int popStatusEvent(size_t &chanMask, int &flags, long long &timeNs, long timeout_us);
    void clearStatusEvents(void);

    cariboulite_channel_dir_en getInnerStreamType(void) const { return native_dir; }
    void setDigitalFilter(DigitalFilterType type);
    void setFilterSampleRate(double sample_rate);
    DigitalFilterType getDigitalFilter(void) const { return filterType.load(std::memory_order_relaxed); }
    void activateStream(int active) { stream_active.store(active != 0, std::memory_order_release); }
    bool isStreamActive(void) const { return stream_active.load(std::memory_order_acquire); }
    size_t getConfiguredMTU(void) const { return mtu_size; }
    size_t getMTUSizeElements(void) const;

public:
    cariboulite_radio_state_st *radio;
    cariboulite_channel_dir_en native_dir;
    CaribouliteFormat format;
    bool raw13bit;
    bool cw_output;                 // TX only: send a plain carrier (CW=1)
    size_t mtu_size;
    size_t configured_buffers;
    bool user_custom_mtu;
    std::atomic<bool> stream_active;
    std::atomic<bool> configured;

    // 64-byte cache-aligned Direct Buffer Access ring buffers
    std::mutex slot_mutex;
    std::vector<void *> ring_buffers;
    std::vector<uint8_t> slot_in_use;
    size_t next_slot_hint;

    // 64-byte aligned native scratch buffer for RX/TX conversion
    cariboulite_sample_complex_int16 *native_scratch;
    size_t native_scratch_elems;

    // Remainder state for readStream() built over DBA
    bool rem_active;
    size_t rem_handle;
    const uint8_t *rem_ptr;
    size_t rem_offset;
    size_t rem_remaining;
    long long rem_timeNs;
    int rem_flags;

    // Burst tracking (when activateStream is passed numElems > 0 with END_BURST)
    bool finite_burst;
    size_t burst_remaining;

    // Bounded async stream status queue
    std::mutex status_mutex;
    std::condition_variable status_cv;
    std::deque<StatusEvent> status_queue;

    // RX DSP: optional Butterworth digital lowpass + 1-pole DC blocker
    std::mutex filter_mutex;
    std::atomic<DigitalFilterType> filterType;
    double filter_sample_rate;
    Iir::Butterworth::LowPass<DIG_FILT_ORDER> *filter_i;
    Iir::Butterworth::LowPass<DIG_FILT_ORDER> *filter_q;
    Iir::Butterworth::LowPass<DIG_FILT_ORDER> filt20_i;
    Iir::Butterworth::LowPass<DIG_FILT_ORDER> filt20_q;
    Iir::Butterworth::LowPass<DIG_FILT_ORDER> filt50_i;
    Iir::Butterworth::LowPass<DIG_FILT_ORDER> filt50_q;
    Iir::Butterworth::LowPass<DIG_FILT_ORDER> filt100_i;
    Iir::Butterworth::LowPass<DIG_FILT_ORDER> filt100_q;
    cariboulite_conv::DcBlocker dc_blocker;
};
