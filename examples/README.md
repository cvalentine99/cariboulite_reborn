# CaribouLite Examples
Install CaribouLite first, see [installation.md](../installation.md). No `sudo` is needed to run these.

| Folder | What it does |
|---|---|
| `c_api` | Finds the board and prints its details |
| `cpp_api/sync_rx_api` | Receives by asking for samples |
| `cpp_api/async_rx_api` | Receives through a callback |
| `cpp_api/async_sample_process` | Receives through a callback and processes the samples in another thread |
| `cpp_api/sync_tx_api` | Shows that sending your own samples is refused. **It does not work in this version, on any board** |
| `python` | SoapySDR scripts, see below |
| `adsb_soapy` | Aircraft (ADS-B) receiver on 1090 MHz, uses SoapySDR. It starts and receives samples, but we have not seen it decode an aircraft yet |
| `gr_lora_receiver` | **Unfinished, there is no LoRa code in it.** It only receives and counts samples |

To build one of the C or C++ examples, go to its folder and run:
```
mkdir build && cd build
cmake ..
make
```

## Python
| Script | What it does | Also needs |
|---|---|---|
| `read_test.py` | Receives and plots the samples | |
| `soapy_psd.py` | Receives and plots the spectrum | |
| `capture.py` | Window that shows the samples and the spectrum | PySimpleGUI |
| `soapy_synth.py` | **Transmits** a plain carrier | PySimpleGUI |
| `soapy_rf_sweep_generator.py` | **Transmits** a carrier that sweeps over a range | PySimpleGUI |

**The last two switch on a real transmitter** when you press "Activate". Use a dummy load, and check what you may transmit where you live.

Packages for all of them:
```
sudo apt install python3-soapysdr python3-numpy python3-matplotlib python3-tk python3-venv
```
PySimpleGUI is not in apt. Install it in a virtual environment that can also see the packages above:
```
python3 -m venv --system-site-packages ~/cariboulite-venv
~/cariboulite-venv/bin/pip install PySimpleGUI
~/cariboulite-venv/bin/python capture.py
```

# License
<a rel="license" href="http://creativecommons.org/licenses/by/4.0/"><img alt="Creative Commons License" style="border-width:0" src="https://i.creativecommons.org/l/by/4.0/88x31.png" /></a><br />This work is licensed under a <a rel="license" href="http://creativecommons.org/licenses/by/4.0/">Creative Commons Attribution 4.0 International License</a>.