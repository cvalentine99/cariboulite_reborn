# Caribou-SMI
This folder moves the samples between the board and the program.

| File | Used on |
|---|---|
| `caribou_smi.c` | Raspberry Pi 4 and older. Reads `/dev/smi`, which belongs to the `smi_stream_dev` kernel module in the [driver](../../../../driver) folder. On a Raspberry Pi 5 it hands over to the file below |
| `caribou_smi_rp1.c` | Raspberry Pi 5. Reads the same pins with the PIO block of the RP1 chip, no kernel module |

On a Raspberry Pi 4 or older, `./install.sh` builds and installs the kernel module. This should list `smi_stream_dev`:
```
lsmod | grep smi
```
If it doesn't, run `./install.sh` again (needed after every kernel update) and reboot. The original `bcm2835_smi_dev` module is switched off on purpose, `smi_stream_dev` replaces it.

The functions are described in `caribou_smi.h`. Programs should use the library's own functions (`cariboulite_radio.h`) or SoapySDR instead.

For the hardware side of the SMI bus, see [here](../../../../docs/smi/README.md).
