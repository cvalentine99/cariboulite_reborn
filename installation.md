# Installation Details
These steps go from an empty SD card to a working CaribouLite. The settings differ between the Raspberry Pi 5 and older boards, so follow the parts for your board.

| Board | System | How samples reach the Pi |
|---|---|---|
| Raspberry Pi 5 | Current 64-bit Raspberry Pi OS (Debian 13 "Trixie") with **kernel 6.18.60 or later** | PIO block of the RP1 chip, no kernel module |
| Raspberry Pi 4 and older | 64-bit Raspberry Pi OS. This version of the software **has not been tested on these boards** | SMI bus, with a kernel module that is built during the installation |

**Only fit or remove the HAT with the power unplugged.** Shutting the system down is not enough, the 40-pin header still has power.

## Fresh SDCard preparation
1. Download and install [Raspberry Pi Imager](https://www.raspberrypi.com/software/):

   ![Raspberry Pi official imager](docs/images/rpi_imager.png)

2. Insert a micro-SD card for flashing. Note - the process will override the SD's previous contents.

3. Start Raspberry Pi Imager and choose your device (your version may look different from these pictures):

   ![Choose device](docs/images/imager_choose_device.png)

4. As the operating system choose Raspberry Pi OS (64-bit). The Lite version, without a desktop, works too.

5. Select the target storage - be very careful to choose the micro-SD card that was inserted into the computer. In cases where various such devices are present in the system, verify the correct card by removing / re-inserting while monitoring the storage selection menu.

6. Edit additional settings of the system:

   ![Edit Settings](docs/images/settings.png)

   Set a username and password. To work over the network, also enable ssh, choose a host name (default 'raspberrypi') and enter your Wifi network.

7. When the imager finished the process, remove the SDCard and insert it into the Raspberry Pi.

   ![Imager progress](docs/images/progress.png)

   **Note**: do not remove the SDCard until the imager says so:

   ![Imager finished](docs/images/finished_imager_safe_remove.png)

8. Start the Raspberry Pi, still without the HAT, and open a terminal on it: on its own desktop, or with `ssh <username>@<hostname>` from another computer.

9. Update the system and restart it:
   ```
   sudo apt update && sudo apt full-upgrade
   sudo reboot
   ```
   On a Raspberry Pi 5, `uname -r` must now show 6.18.60 or later.

## Settings in config.txt
The file is `/boot/firmware/config.txt`, or `/boot/config.txt` on older systems. Edit it with `sudo nano /boot/firmware/config.txt`.

**Raspberry Pi 5**
1. Make this the very first line of the file, with nothing after the `=`. It stops the settings stored on the HAT, which are made for older boards, from taking over the SPI pins.
   ```
   dtoverlay=
   ```
2. Add this at the end of the file:
   ```
   [all]
   dtoverlay=spi1-3cs
   ```
3. CaribouLite uses the pins of SPI0, the ARM I2C and the serial port for its samples, so these must stay off. Put a `#` in front of any `dtparam=spi=on`, `dtparam=i2c_arm=on` or `dtparam=uart0=on`. The same goes for sound HATs (`dtparam=i2s=on` and overlays such as `hifiberry-...`).

**Raspberry Pi 4 and older**
1. Add this at the end of the file:
   ```
   [all]
   dtoverlay=spi1-3cs
   dtparam=i2c_vc=on
   enable_uart=0
   ```
2. Put a `#` in front of any `dtparam=spi=on` or `dtparam=i2c_arm=on`, remove any `enable_uart=1`, and remove any `console=serial0,...` from `cmdline.txt` in the same folder. CaribouLite uses these pins for its samples. The same goes for sound HATs (`dtparam=i2s=on` and overlays such as `hifiberry-...`). If you used an earlier CaribouLite version, also remove its old lines `dtoverlay=smi`, `dtoverlay=smi-dev` and `dtparam=spi_vc=on`.
3. Do **not** add the empty `dtoverlay=` line of the Raspberry Pi 5. These boards need the settings stored on the HAT.

Don't combine CaribouLite with other HATs, or with fans and cases that connect to the 40 pins. It uses all of GPIO 2 to 27. The Raspberry Pi 5's own fan connector is fine.

Then run `sudo poweroff`, unplug the power, fit the HAT on all 40 pins, and power up again.

## Software Installation
1. Get the code. `--recursive` also fetches a library it needs.
   ```
   sudo apt install git
   git clone --recursive https://github.com/cvalentine99/cariboulite_reborn.git
   cd cariboulite_reborn
   ```
2. Run the installer as your normal user, without `sudo`. It asks for your password when it needs it, and it needs an internet connection.
   ```
   ./install.sh
   ```
   It installs the packages needed, including [SoapySDR](https://github.com/pothosware/SoapySDR), builds and installs the C, C++ and SoapySDR APIs, and checks the settings above. It never changes `config.txt` itself: if it lists settings to change, change them. On a Raspberry Pi 4 or older it also builds and installs the `smi_stream_dev` kernel module.

   SoapySDR must be version 0.8 or later. To install it yourself first: `sudo apt install soapysdr-tools libsoapysdr-dev python3-soapysdr`.
3. Restart with `sudo reboot`.

On a Raspberry Pi 4 or older, run `./install.sh` again after every kernel update, because the module is built for one kernel.

No `sudo` is needed to use the radio. Your user must be in the groups `gpio` and `spi`, which is the default on Raspberry Pi OS. Other systems, such as Ubuntu, have not been tested and may give these devices to another group. Check with `groups`. To add yourself, run `sudo usermod -aG gpio,spi $USER`, then log out and in again.

## Testing
1. Is the HAT detected?
   ```
   cat /proc/device-tree/hat/product
   ```
   should print `CaribouLite RPI Hat`. If the file does not exist, unplug the power and press the HAT down evenly.

2. Is the connection to the board there?

   **Raspberry Pi 5**
   ```
   ls /dev/pio0 /dev/gpiomem0 /dev/spidev1.*
   ```
   should list five devices: `/dev/pio0`, `/dev/gpiomem0` and `/dev/spidev1.0` to `/dev/spidev1.2`. There is no `smi` module on this board.

   **Raspberry Pi 4 and older**
   ```
   ls /dev/smi /dev/spidev1.*
   lsmod | grep smi
   ```
   should list `/dev/smi`, three SPI devices, and the `smi_stream_dev` module. If `/dev/smi` is missing, check that `/proc/device-tree/hat` exists and that `config.txt` has no empty `dtoverlay=` line.

3. Does SoapySDR find the radio?
   ```
   SoapySDRUtil --find="driver=Cariboulite"
   ```
   should list two radios, `S1G` and `HiF`. To see the details of one of them:
   ```
   SoapySDRUtil --probe="driver=Cariboulite,channel=S1G"
   ```

   ![Soapy Util](docs/images/soapySDRUtils.png)

4. The installer also builds a test program, `build/cariboulite_test_app`, with menus for the parts of the board. **Its CW and synthesizer menus switch on a real transmitter.** Use a dummy load, and check what you may transmit where you live.

   ![Testing App](docs/images/test_app.png)

The [examples](examples) show how to use the radio from C, C++ and Python.
