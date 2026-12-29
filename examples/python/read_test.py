import numpy as np
import matplotlib.pyplot as plt
import time
import SoapySDR
from SoapySDR import SOAPY_SDR_RX, SOAPY_SDR_CS16, SOAPY_SDR_OVERFLOW

"""
 Build a dictionaly of parameters
"""
def MakeParameters():
    params = {	
            "DriverName": "Cariboulite",
            "ChannelName": "S1G",
            "RxChannel": 0,
			"NumOfComplexSample": 4*16384,
			"RxFrequencyHz": 915e6,
			"UseAGC": True,
			"Gain": 50.0,
			"RXBandwidth": 2.5e6}
    return params


"""
 Setup the RX channel
"""
def SetupReceiver(sdr, params):
    # Gain mode
    sdr.setGainMode(SOAPY_SDR_RX, params["RxChannel"], params["UseAGC"])

    # Set RX gain (if not using AGC)
    sdr.setGain(SOAPY_SDR_RX, params["RxChannel"], params["Gain"])
    
    # Rx Frequency
    sdr.setFrequency(SOAPY_SDR_RX, params["RxChannel"], params["RxFrequencyHz"])
    
    # Rx BW
    sdr.setBandwidth(SOAPY_SDR_RX, params["RxChannel"], params["RXBandwidth"])
    
    # Make the stream
    return sdr.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, [params["RxChannel"]])  # Setup data stream


# One read may return fewer samples than asked for, so read until we have them all
def read_all(sdr, stream, buff, num_samples):
    got = 0
    while got < num_samples:
        sr = sdr.readStream(stream, [buff[2*got:]], num_samples - got, timeoutUs=int(5e6))
        if sr.ret == SOAPY_SDR_OVERFLOW:    # some samples were lost before this read
            continue
        if sr.ret <= 0:
            return sr.ret
        got += sr.ret
    return got


"""
 Main
"""
if __name__ == "__main__":
    params = MakeParameters()
    
    # Memory buffers
    samples = np.empty(2 * params["NumOfComplexSample"], np.int16)
    
    #  Initialize Soapy
    sdr = SoapySDR.Device("driver=%s,channel=%s" % (params["DriverName"], params["ChannelName"]))
    rxStream = SetupReceiver(sdr, params=params)
    sdr.activateStream(rxStream)
    
    # Read samples into buffer
    for ii in range(1,10):
        rc = read_all(sdr, rxStream, samples, params["NumOfComplexSample"])
        if (rc != params["NumOfComplexSample"]):
            print("Error Reading Samples from Device (error code = %d)!" % rc)
            raise SystemExit(1)
    
    # convert to float complex
    I = samples[::2].astype(np.float32)
    Q = samples[1::2].astype(np.float32)
    complexFloatSamples = I + 1j*Q
        
    # plot samples
    fig = plt.figure()
    plt.plot(I)
    plt.plot(Q)
    plt.show()
    
    print("Goodbye")
