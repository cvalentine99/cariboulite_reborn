# SMI Stream Driver
**Raspberry Pi 4 and older only. The Raspberry Pi 5 does not use this driver, skip this folder.**

SMI streaming async module. Previously located under the userspace driver 'caribou_smi' and was integrated into it. Currently an autonomous driver to be loaded by the kernel in runtime.
The driver replaces the legacy broadcom SMI driver.

# Installation
The `install.sh` in the main folder of the repository also installs this driver. To install only the driver, run `./install.sh install` in this folder, then reboot. It needs an internet connection and the 64-bit Raspberry Pi OS. It will:
1. Install the headers of the running kernel. The driver only fits the kernel it was built for, so run this again after each kernel update (and reboot into the new kernel first).
2. Build the kernel module in the `build` folder.
3. Install the ko.xz file into `/lib/modules`, and run `depmod`.
4. Blacklist the original `bcm2835_smi_dev` module, and load this one at startup.
5. Install the UDEV rules from the `udev` folder.

To remove the driver, run `./install.sh uninstall` in this folder.
