#include "Cariboulite.hpp"
#include "cariboulite_config_default.h"

//========================================================
/*!
* Query a list of the available stream formats.
* \param direction the channel direction RX or TX
* \param channel an available channel on the device
* \return a list of allowed format strings. See setupStream() for the format syntax.
*/
std::vector<std::string> Cariboulite::getStreamFormats(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
    std::vector<std::string> formats;
    formats.push_back(SOAPY_SDR_CS16);
    formats.push_back(SOAPY_SDR_CS8);
    formats.push_back(SOAPY_SDR_CF32);
    formats.push_back(SOAPY_SDR_CF64);
	return formats;
}

//========================================================
/*!
* Get the hardware's native stream format for this channel.
* This is the format used by the underlying transport layer,
* and the direct buffer access API calls (when available).
* \param direction the channel direction RX or TX
* \param channel an available channel on the device
* \param [out] fullScale the maximum possible value
* \return the native stream buffer format string
*/
std::string Cariboulite::getNativeStreamFormat(const int direction, const size_t channel, double &fullScale) const
{
    validateChannel(direction, channel);
    fullScale = (double)((1<<12)-1);
    return SOAPY_SDR_CS16;
}

//========================================================
/*!
* Query the argument info description for stream args.
* \param direction the channel direction RX or TX
* \param channel an available channel on the device
* \return a list of argument info structures
*/
SoapySDR::ArgInfoList Cariboulite::getStreamArgsInfo(const int direction, const size_t channel) const
{
    validateChannel(direction, channel);
	SoapySDR::ArgInfoList streamArgs;
	if (direction == SOAPY_SDR_TX)
	{
		SoapySDR::ArgInfo cw;
		cw.key = "CW";
		cw.value = "0";
		cw.name = "CW output";
		cw.description = "1 = transmit a plain carrier. Needed for TX: sending samples does not work in this version";
		cw.type = SoapySDR::ArgInfo::STRING;
		cw.options = {"0", "1"};
		streamArgs.push_back(cw);
	}
	return streamArgs;
}

//========================================================
/*!
* Initialize a stream given a list of channels and stream arguments.
* The implementation may change switches or power-up components.
* All stream API calls should be usable with the new stream object
* after setupStream() is complete, regardless of the activity state.
*
* The API allows any number of simultaneous TX and RX streams, but many dual-channel
* devices are limited to one stream in each direction, using either one or both channels.
* This call will throw an exception if an unsupported combination is requested,
* or if a requested channel in this direction is already in use by another stream.
*
* When multiple channels are added to a stream, they are typically expected to have
* the same sample rate. See setSampleRate().
*
* \param direction the channel direction (`SOAPY_SDR_RX` or `SOAPY_SDR_TX`)
* \param format A string representing the desired buffer format in read/writeStream()
* \parblock
*
* The first character selects the number type:
*   - "C" means complex
*   - "F" means floating point
*   - "S" means signed integer
*   - "U" means unsigned integer
*
* The type character is followed by the number of bits per number (complex is 2x this size per sample)
*
*  Example format strings:
*   - "CF32" -  complex float32 (8 bytes per element)
*   - "CS16" -  complex int16 (4 bytes per element)
*   - "CS12" -  complex int12 (3 bytes per element)
*   - "CS4" -  complex int4 (1 byte per element)
*   - "S32" -  int32 (4 bytes per element)
*   - "U8" -  uint8 (1 byte per element)
*
* \endparblock
* \param channels a list of channels or empty for automatic.
* \param args stream args or empty for defaults.
* \parblock
*
*   Recommended keys to use in the args dictionary:
*    - "WIRE" - format of the samples between device and host
* \endparblock
* \return an opaque pointer to a stream handle.
* \parblock
*
* The returned stream is not required to have internal locking, and may not be used
* concurrently from multiple threads.
* \endparblock
*/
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

    // The streams are pre-allocated, one for RX and one for TX. Setting one up
    // must not touch the radio: the other one may be running.
    SoapySDR::Stream *stream = direction == SOAPY_SDR_TX ? tx_stream : rx_stream;
    SoapySDR_logf(SOAPY_SDR_INFO, "setupStream: dir= %s, format= %s", 
                                direction == SOAPY_SDR_TX ? "TX" : "RX", 
								format.c_str());

    if (direction == SOAPY_SDR_TX)
    {
        auto cw = args.find("CW");
        if (cw == args.end() || cw->second.compare("1"))
        {
            throw std::runtime_error( "CaribouLite: sending samples does not work in this version. "
                                      "Only a plain carrier does, with the stream argument CW=1" );
        }
    }

	// configure the stream
	if (stream->setFormat(format) != 0)
	{
		SoapySDR_logf(SOAPY_SDR_ERROR, "the specified format %s is not supported", format.c_str());
        throw std::runtime_error( "setupStream invalid format " + format );
	}

    // only the TX stream can ever have this set, activateStream applies it
    stream->cw_output = direction == SOAPY_SDR_TX;
    return stream;
}

//========================================================
/*!
     * Close an open stream created by setupStream
     * The implementation may change switches or power-down components.
     * \param stream the opaque pointer to a stream handle
     */
void Cariboulite::closeStream(SoapySDR::Stream *stream)
{
    if (stream == active_stream) stopActiveStream();
}

//========================================================
// Switch the radio off if one of our streams is active
int Cariboulite::stopActiveStream(void)
{
    SoapySDR::Stream *stream = active_stream.exchange(NULL);

    // at program exit the driver may already be released
    if (stream == NULL || sess.sys.system_status == sys_status_unintialized) return 0;

    stream->activateStream(0);
    int ret = cariboulite_radio_activate_channel(radio, stream->getInnerStreamType(), false);
    cariboulite_radio_set_cw_outputs(radio, false, false);
    return ret == 0 ? 0 : SOAPY_SDR_STREAM_ERROR;
}

//========================================================
/*!
     * Get the stream's maximum transmission unit (MTU) in number of elements.
     * The MTU specifies the maximum payload transfer in a stream operation.
     * This value can be used as a stream buffer allocation size that can
     * best optimize throughput given the underlying stream implementation.
     *
     * \param stream the opaque pointer to a stream handle
     * \return the MTU in number of stream elements (never zero)
     */
size_t Cariboulite::getStreamMTU(SoapySDR::Stream *stream) const
{
    return cariboulite_radio_get_native_mtu_size_samples((cariboulite_radio_state_st*)radio);
}


//========================================================
/*!
     * Activate a stream.
     * Call activate to prepare a stream before using read/write().
     * The implementation control switches or stimulate data flow.
     *
     * The timeNs is only valid when the flags have SOAPY_SDR_HAS_TIME.
     * The numElems count can be used to request a finite burst size.
     * The SOAPY_SDR_END_BURST flag can signal end on the finite burst.
     * Not all implementations will support the full range of options.
     * In this case, the implementation returns SOAPY_SDR_NOT_SUPPORTED.
     *
     * \param stream the opaque pointer to a stream handle
     * \param flags optional flag indicators about the stream
     * \param timeNs optional activation time in nanoseconds
     * \param numElems optional element count for burst control
     * \return 0 for success or error code on failure
     */
int Cariboulite::activateStream(SoapySDR::Stream *stream,
                                    const int flags,
                                    const long long timeNs,
                                    const size_t numElems)
{
    const char *dir = stream->getInnerStreamType() == cariboulite_channel_dir_tx ? "TX" : "RX";

    // RX and TX share one radio
    if (stream != active_stream) stopActiveStream();

    cariboulite_radio_set_cw_outputs(radio, false, stream->cw_output);
    int ret = cariboulite_radio_activate_channel(radio, stream->getInnerStreamType(), true);
    active_stream = stream;
    if (ret != 0)
    {
        stopActiveStream();
        // The raw code can't be passed on, -1 is SOAPY_SDR_TIMEOUT
        if (ret == CARIBOULITE_RADIO_ERR_BUSY)
        {
            SoapySDR_logf(SOAPY_SDR_ERROR, "activateStream %s: the other channel is streaming, only one can at a time", dir);
            return SOAPY_SDR_NOT_SUPPORTED;
        }
        if (ret == CARIBOULITE_RADIO_ERR_NOT_SUPPORTED)
        {
            SoapySDR_logf(SOAPY_SDR_ERROR, "activateStream %s: sending samples does not work in this version, only CW=1", dir);
            return SOAPY_SDR_NOT_SUPPORTED;
        }
        SoapySDR_logf(SOAPY_SDR_ERROR, "activateStream %s: the radio could not be started (%d)", dir, ret);
        return SOAPY_SDR_STREAM_ERROR;
    }

    stream->activateStream(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return 0;
}

//========================================================
/*!
     * Deactivate a stream.
     * Call deactivate when not using using read/write().
     * The implementation control switches or halt data flow.
     *
     * The timeNs is only valid when the flags have SOAPY_SDR_HAS_TIME.
     * Not all implementations will support the full range of options.
     * In this case, the implementation returns SOAPY_SDR_NOT_SUPPORTED.
     *
     * \param stream the opaque pointer to a stream handle
     * \param flags optional flag indicators about the stream
     * \param timeNs optional deactivation time in nanoseconds
     * \return 0 for success or error code on failure
     */
int Cariboulite::deactivateStream(SoapySDR::Stream *stream, const int flags, const long long timeNs)
{
    // the other stream may be running, leave it alone
    if (stream != active_stream) return 0;
    return stopActiveStream();
}

//========================================================
/*!
     * Read elements from a stream for reception.
     * This is a multi-channel call, and buffs should be an array of void *,
     * where each pointer will be filled with data from a different channel.
     *
     * **Client code compatibility:**
     * The readStream() call should be well defined at all times,
     * including prior to activation and after deactivation.
     * When inactive, readStream() should implement the timeout
     * specified by the caller and return SOAPY_SDR_TIMEOUT.
     *
     * \param stream the opaque pointer to a stream handle
     * \param buffs an array of void* buffers num chans in size
     * \param numElems the number of elements in each buffer 
     *                  (number of samples - for us its 4 bytes per sample)
     * \param flags optional flag indicators about the result
     * \param timeNs the buffer's timestamp in nanoseconds
     * \param timeoutUs the timeout in microseconds
     * \return the number of elements read per buffer or error code
     */
int Cariboulite::readStream(
            SoapySDR::Stream *stream,
            void * const *buffs,
            const size_t numElems,
            int &flags,
            long long &timeNs,
            const long timeoutUs)
{
	// Verify that it is an RX stream
    if (stream->getInnerStreamType() != cariboulite_channel_dir_rx)
    {
        return SOAPY_SDR_NOT_SUPPORTED;
    }

    // While inactive don't read at all: the samples could be the other channel's
    if (stream != active_stream)
    {
        SoapySDR::Stream::WaitTimeout(timeoutUs);
        return SOAPY_SDR_TIMEOUT;
    }

    return stream->ReadSamplesGen((void*)buffs[0], numElems, timeoutUs);
}

//========================================================
/*!
     * Write elements to a stream for transmission.
     * This is a multi-channel call, and buffs should be an array of void *,
     * where each pointer will be filled with data from a different channel.
     *
     * **Client code compatibility:**
     * Client code relies on writeStream() for proper back-pressure
     * he writeStream() implementation must enforce the timeout such that the 
     * call blocks until space becomes available or timeout expiration.
     *
     * \param stream the opaque pointer to a stream handle
     * \param buffs an array of void* buffers num chans in size
     * \param numElems the number of elements in each buffer 
     *                  (number of samples - for us its 4 bytes per sample)
     * \param flags optional flag indicators about the result
     * \param timeNs the buffer's timestamp in nanoseconds
     * \param timeoutUs the timeout in microseconds
     * \return the number of elements written per buffer or error
     */
int Cariboulite::writeStream(
            SoapySDR::Stream *stream,
            const void * const *buffs, // const void* !!
            const size_t numElems,
            int &flags,
            const long long timeNs, // const long long !!
            const long timeoutUs)
{
	// Verify that it is an TX stream
    if (stream->getInnerStreamType() != cariboulite_channel_dir_tx)
    {
        return SOAPY_SDR_NOT_SUPPORTED;
    }

    return stream->WriteSamplesGen((void*)buffs[0], numElems, timeoutUs);
}