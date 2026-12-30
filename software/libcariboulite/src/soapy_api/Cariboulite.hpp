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
#include <string>
#include <cstring>
#include <algorithm>
#include <vector>

#define ZF_LOG_LEVEL ZF_LOG_VERBOSE

#include "CaribouliteStream.hpp"
#include "cariboulite_setup.h"
#include "cariboulite_radio.h"


class SoapyCaribouliteSession
{
public:
        explicit SoapyCaribouliteSession(system_type_en forced_type = system_type_unknown);
        ~SoapyCaribouliteSession(void);

        static std::string readCpuGovernor(void);

public:
        static sys_st sys;
        static std::mutex sessionMutex;
        static std::recursive_mutex controlMutex;
        static size_t sessionCount;
        static int initResult;          // what cariboulite_init_driver returned
        static std::atomic<uint64_t> rxDroppedTotal;
        static std::atomic<uint64_t> txUnderrunTotal;
};

/***********************************************************************
 * Device interface
 **********************************************************************/
class Cariboulite : public SoapySDR::Device
{
public:
        /*******************************************************************
         * Constructor / Destructor
         ******************************************************************/
        Cariboulite(const SoapySDR::Kwargs &args);
        virtual ~Cariboulite(void);

        /*******************************************************************
         * Identification API
         ******************************************************************/
        std::string getDriverKey(void) const { return "Cariboulite"; }
        std::string getHardwareKey(void) const;
        SoapySDR::Kwargs getHardwareInfo(void) const;

        /*******************************************************************
         * Channels API
         ******************************************************************/
        size_t getNumChannels(const int direction) const;
        bool getFullDuplex(const int direction, const size_t channel) const;

        /*******************************************************************
         * Stream API
         ******************************************************************/
        std::vector<std::string> getStreamFormats(const int direction, const size_t channel) const;
        std::string getNativeStreamFormat(const int direction, const size_t channel, double &fullScale) const;
        SoapySDR::ArgInfoList getStreamArgsInfo(const int direction, const size_t channel) const;
        SoapySDR::Stream *setupStream(  const int direction,
                                        const std::string &format,
                                        const std::vector<size_t> &channels = std::vector<size_t>(),
                                        const SoapySDR::Kwargs &args = SoapySDR::Kwargs());
        void closeStream(SoapySDR::Stream *stream);
        size_t getStreamMTU(SoapySDR::Stream *stream) const;
        int activateStream(     SoapySDR::Stream *stream,
                                const int flags = 0,
                                const long long timeNs = 0,
                                const size_t numElems = 0);
        int deactivateStream(SoapySDR::Stream *stream, const int flags = 0, const long long timeNs = 0);

        int readStream( SoapySDR::Stream *stream,
                        void * const *buffs,
                        const size_t numElems,
                        int &flags,
                        long long &timeNs,
                        const long timeoutUs = 100000) override;

        // writeStream signature is different from readStream!!
        int writeStream(SoapySDR::Stream *stream,
                        const void * const *buffs, // const first!
                        const size_t numElems,
                        int &flags,
                        const long long timeNs = 0, // const first, don't pass as reference !
                        const long timeoutUs = 100000) override;

        int readStreamStatus(SoapySDR::Stream *stream,
                             size_t &chanMask,
                             int &flags,
                             long long &timeNs,
                             const long timeoutUs = 100000) override;

        /*******************************************************************
         * Direct buffer access API
         ******************************************************************/
        size_t getNumDirectAccessBuffers(SoapySDR::Stream *stream) override;
        int getDirectAccessBufferAddrs(SoapySDR::Stream *stream, const size_t handle, void **buffs) override;
        int acquireReadBuffer(SoapySDR::Stream *stream,
                              size_t &handle,
                              const void **buffs,
                              int &flags,
                              long long &timeNs,
                              const long timeoutUs = 100000) override;
        void releaseReadBuffer(SoapySDR::Stream *stream, const size_t handle) override;

        /*******************************************************************
         * Time API
         ******************************************************************/
        bool hasHardwareTime(const std::string &what = "") const override;
        long long getHardwareTime(const std::string &what = "") const override;
        void setHardwareTime(const long long timeNs, const std::string &what = "") override;

        /*******************************************************************
         * Antenna API
         ******************************************************************/
        std::vector<std::string> listAntennas( const int direction, const size_t channel ) const;
        void setAntenna( const int direction, const size_t channel, const std::string &name );
        std::string getAntenna( const int direction, const size_t channel ) const;

        /*******************************************************************
         * Frontend corrections API
         ******************************************************************/
        bool hasDCOffsetMode( const int direction, const size_t channel ) const;
        void setDCOffsetMode( const int direction, const size_t channel, const bool automatic );
        bool getDCOffsetMode( const int direction, const size_t channel ) const;

        /*******************************************************************
         * Gain API
         ******************************************************************/
        std::vector<std::string> listGains(const int direction, const size_t channel) const;
        void setGain(const int direction, const size_t channel, const double value);
        void setGain(const int direction, const size_t channel, const std::string &name, const double value);
        double getGain(const int direction, const size_t channel) const;
        double getGain(const int direction, const size_t channel, const std::string &name) const;
        SoapySDR::Range getGainRange(const int direction, const size_t channel) const;
        SoapySDR::Range getGainRange(const int direction, const size_t channel, const std::string &name) const;
        void setGainMode( const int direction, const size_t channel, const bool automatic );
        bool hasGainMode(const int direction, const size_t channel) const;
        bool getGainMode( const int direction, const size_t channel ) const;

        /*******************************************************************
         * Frequency API
         ******************************************************************/
        using SoapySDR::Device::setFrequency;
        using SoapySDR::Device::getFrequency;
        using SoapySDR::Device::getFrequencyRange;
        void setFrequency( const int direction, const size_t channel, const std::string &name, const double frequency, const SoapySDR::Kwargs &args = SoapySDR::Kwargs() );
        double getFrequency( const int direction, const size_t channel, const std::string &name ) const;
        SoapySDR::ArgInfoList getFrequencyArgsInfo(const int direction, const size_t channel) const;
        std::vector<std::string> listFrequencies( const int direction, const size_t channel ) const;
        SoapySDR::RangeList getFrequencyRange( const int direction, const size_t channel, const std::string &name ) const;

        /*******************************************************************
         * Sample Rate & Bandwidth API
         ******************************************************************/
        void setSampleRate( const int direction, const size_t channel, const double rate );
        double getSampleRate( const int direction, const size_t channel ) const;
        std::vector<double> listSampleRates( const int direction, const size_t channel ) const;
        SoapySDR::RangeList getSampleRateRange( const int direction, const size_t channel ) const;
        void setBandwidth( const int direction, const size_t channel, const double bw );
        double getBandwidth( const int direction, const size_t channel ) const;
        std::vector<double> listBandwidths( const int direction, const size_t channel ) const;
        SoapySDR::RangeList getBandwidthRange( const int direction, const size_t channel ) const;

        /*******************************************************************
         * Settings API
         ******************************************************************/
        SoapySDR::ArgInfoList getSettingInfo(void) const;
        void writeSetting(const std::string &key, const std::string &value);
        std::string readSetting(const std::string &key) const;

        /*******************************************************************
         * Sensors API
         ******************************************************************/
        using SoapySDR::Device::readSensor;
        std::vector<std::string> listSensors(void) const;
        SoapySDR::ArgInfo getSensorInfo(const std::string &key) const;
        std::string readSensor(const std::string &key) const;

        std::vector<std::string> listSensors(const int direction, const size_t channel) const;
        SoapySDR::ArgInfo getSensorInfo(const int direction, const size_t channel, const std::string &key) const;
        std::string readSensor(const int direction, const size_t channel, const std::string &key) const;

public:
        cariboulite_radio_state_st *radio;

        // One stream object per direction. Only the active one may touch the radio.
        SoapySDR::Stream *rx_stream;
        SoapySDR::Stream *tx_stream;
        std::atomic<SoapySDR::Stream*> active_stream;

        std::atomic<bool> dc_cancel_enabled;
        std::atomic<bool> iq_swap_enabled;
        std::atomic<double> current_rx_rate;
        std::atomic<double> current_tx_rate;

        // Hardware time & sample-tick clock (monotonic, anchored at stream activate/setHardwareTime)
        mutable std::mutex time_mutex;
        int64_t base_wall_ns;
        int64_t base_hw_ns;
        int64_t stream_start_hw_ns;
        int64_t stream_time_offset_ns;
        uint64_t rx_sample_ticks;
        bool rx_ticks_active;

        // Static load time initializations
        // Takes the radio when the first device is opened, lets go when the last one is closed.
        // Not before: every SoapySDR program loads this module, also those for other radios
        SoapyCaribouliteSession sess;

private:
        static int64_t steadyNowNs(void);
        static system_type_en parseBoardVariant(const SoapySDR::Kwargs &args);
        void validateChannel(const int direction, const size_t channel) const;
        void anchorStreamClockLocked(void);
        void releaseStreamClockLocked(void);
        long long advanceRxTicksAndTimestamp(size_t num_samples);
        int stopActiveStream(void);
};
