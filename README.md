# CaribouLite
CaribouLite is an affordable, educational, open-source SDR evaluation platform and a HAT for the Raspberry-Pi family of boards (40-pin versions only). It is built for makers, hackers, and researchers and was designed to complement the current SDR (Software Defined Radio) eco-systems offering with a scalable, standalone dual-channel software-defined radio.

<table>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/oshwa.png" alt="Open source hardware association certificate"></td>
    <td>This project has been certified by OSHWA</td>
  </tr>
</table>

<table>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/DSC_1151.jpg" alt="CaribouLite R2" height="200"></td>
  </tr>
  <tr>
    <td>CaribouLite R2.5 SDR mounted on a RPI-Zero</td>
  </tr>
</table>

## Raspberry Pi 5: it receives and transmits
This is a modified version of [CaribouLabs' CaribouLite](https://github.com/cariboulabs/cariboulite) that **receives and transmits full I/Q baseband samples on the Raspberry Pi 5**. The Pi 5 has no SMI bus, which is what CaribouLite used to move its samples. Here the PIO block in the Pi 5's RP1 chip drives and reads the same bus pins over cyclic DMA, paired with an updated timing-closed `v2` iCE40LP1K FPGA bitstream, with no kernel module and no `sudo`.

| | Raspberry Pi 5 |
|---|---|
| Receive, both channels, up to 4 MSPS | Works, tested on a Pi 5 with the full (6 GHz) board |
| Transmit I/Q samples, both channels, up to 4 MSPS | **Works (`CW=0`, default on Pi 5 + FPGA v2+)** — tested on `S1G` (915 MHz) and `HiF` (915 MHz & 2440 MHz) across `CF32`, `CS16`, `CS12`, `CS8`, `CF64`, `raw13bit=true`, and `SOAPY_SDR_END_BURST` PA ramp-down |
| Sending a plain carrier (`CW=1`, or CW/synthesizer menus) | **Works — switches on a real transmitter**, verified on Pi 5 |
| Both channels at the same time | No, half-duplex / one channel at a time (on every Pi) |
| Receive above 2495 MHz | Not proven with this software. The one board we have hears nothing up there, probably a hardware fault on that board: others have received up to 6 GHz on their boards, with other software |
| Compute Module 5, 2.4 GHz-only (ISM) board | Not tested |
| Raspberry Pi 4 and older | Still in the code (RX & `CW=1` preserved; I/Q TX requires RP1 PIO / FPGA v2), not yet tested on Pi 4 and older |

### Verified Raspberry Pi 5 Performance (`v2.0.0`)
- **FPGA `v2` Timing Closure (iCE40LP1K-QN84):** `75.09 MHz` (`nextpnr-ice40`) / `75.19 MHz` (`icetime`, `13.30 ns`) vs `64.00 MHz` requirement (`974/1280` LCs, `14/16` EBRs, zero `--timing-allow-fail`).
- **Sustained RX (`HiF` & `S1G`):** `4.0000 MSPS` with `0` dropped chunks and `100%` hardware timestamps; `12/12` SoapySDR driver hardening oracle pass; `0` leaked dynamic symbols in `libSoapyCariboulite.so`.
- **Zero-RF TX Hardware Loopback (`test_tx_loopback`, `AT86RF215 EXTLB=1`, `EEC=0`):** `100.000%` bit-exact round-trip (`SYNC=1, SF=0, U=0`) across `4.0`, `2.0`, `1.0`, and `0.4 MSPS`.
- **Live Over-the-Air RF TX (measured by GPSDO-disciplined LimeSDR XTRX, offset-LO `-400 kHz`):** `13/13` pass across `S1G` (915 MHz) and `HiF` (915 MHz mixed + `2440 MHz` bypass), all 5 sample formats (`CF32`, `CS16`, `raw13bit`, `CS12`, `CS8`, `CF64`), `0` underruns, `28.0–32.7 dB` image rejection (IRR), `18.2–31.4 dB` carrier suppression, `-1.24..-1.34 ppm` frequency tracking, and `29.9 dB` automatic PA ramp-down on `SOAPY_SDR_END_BURST`.

Found something that works or doesn't on a board we don't have? Please open an issue.

# Getting Started on a Raspberry Pi 5
**Only fit or remove the HAT with the power unplugged.**

1. Install the current 64-bit Raspberry Pi OS (Debian 13 "Trixie"; Lite is fine) and update it. `uname -r` must show **6.18.60 or later**.
    ```
    sudo apt update && sudo apt full-upgrade
    ```
2. Edit `/boot/firmware/config.txt`:
   - Make this the **very first line**, with nothing after the `=`. It stops the settings stored on the HAT from taking over the SPI pins.
      ```
      dtoverlay=
      ```
   - Put this at the **end** of the file:
      ```
      [all]
      dtoverlay=spi1-3cs
      ```
   - Leave `dtparam=spi=on` and `dtparam=i2c_arm=on` switched off (commented out). CaribouLite uses those pins for its samples.
3. Shut down, unplug the power, fit the HAT, and power up again. This should now list three devices:
    ```
    ls /dev/spidev1.*
    ```
4. Get the code and run the installer as your normal user, without `sudo`. It asks for your password when it needs it, checks the settings above, and never edits `config.txt` itself.
    ```
    sudo apt install git
    git clone --recursive https://github.com/cvalentine99/cariboulite_reborn.git
    cd cariboulite_reborn
    ./install.sh
    ```
5. See if the radio is there:
    ```
    SoapySDRUtil --find="driver=Cariboulite"
    ```
    It should list two radios, `S1G` and `HiF`. Any SoapySDR program can now use them.

To test the board without SoapySDR, build the receive-only check in `software/libcariboulite/test` with `./pi5_bringup.sh`, then run `./pi5_bringup`.

## Good to know
- **Sample rates**: 4000, 2000, 1333, 1000, 800, 667, 500 and 400 kSPS. Any other rate snaps to the nearest supported rate, with a warning in the log. Tell programs that expect something else, for example `rtl_433 -d driver=Cariboulite -s 1000k`.
- **Stream formats & scaling**: `CS16` (native, MSB-aligned full-scale `32768`, matching standard SoapySDR converters; pass stream arg `raw13bit=true` for legacy right-aligned 13-bit values), `CS12` (3 bytes/sample — 12 MB/s at 4 MSPS), `CS8`, `CF32`, and `CF64`. Stream MTU scales automatically with sample rate (`2048`–`16384` samples) and can be overridden with `bufflen=<elems>` and `buffers=<count>` (Direct Buffer Access ring buffers).
- **Pick the channel.** `driver=Cariboulite` alone opens `S1G`, which only covers 377-530 and 779-1020 MHz. For everything else use `driver=Cariboulite,channel=HiF`. For boards with a blank HAT EEPROM, pass `board_variant=full` or `board_variant=ism`.
- **One program at a time.** A second one is refused while the first is running. `SoapySDRUtil --find` still lists the radios then, but they can't be opened.
- **Gain**: the automatic gain is on until you switch it off. To set the gain yourself (0 to 69 dB in steps of 3), call `setGainMode(..., false)` first.
- **Tuning & DC offset**: there can be a spike in the middle of the spectrum, so tune some tens of kHz beside the signal you want, or enable the built-in software DC blocker (`dc_cancel=true` setting / SoapySDR RX DC offset mode). On `HiF` expect to be off by a few hundred Hz, plus the error of the board's crystal. For narrow signals measure it once and correct it in your program.
- **Sensors & settings**: Device sensors expose `CPU_GOVERNOR`, `RX_DROPPED_CHUNKS`, `TX_UNDERRUN_CHUNKS`, and `TRANSPORT` (`rp1-pio` / `bcm-smi`). Channel sensors expose `RSSI`, `ENERGY`, `PLL_LOCK_MODEM`, and (on full `HiF`) `PLL_LOCK_MIXER`. Device settings expose `dc_cancel`, `iq_swap`, `fpga_led0`, and `fpga_led1`.
- **`HiF` below 30 MHz** can be tuned, but it is outside the specification of the board.
- **Lost samples** are reported to your program as an overflow (`SOAPY_SDR_OVERFLOW` on `readStream`, `readStreamStatus`, and `RX_DROPPED_CHUNKS`) or TX underrun (`SOAPY_SDR_UNDERFLOW` on `writeStream`, `readStreamStatus`, and `TX_UNDERRUN_CHUNKS`). Samples lost inside the FPGA can't be counted, so for long gaps in reading the count can be too low.
- **Transmitting**: check what is allowed where you live, and use a dummy load. On Pi 5 with FPGA `v2` (loaded automatically on startup), `setupStream(SOAPY_SDR_TX, ...)` defaults to full I/Q sample streaming (`CW=0`) and supports `SOAPY_SDR_END_BURST` for automatic PA ramp-down while keeping the stream active; pass `CW=1` for a plain unmodulated carrier. If a transmitting program is killed with `kill -9`, its carrier can stay on. Run `SoapySDRUtil --probe="driver=Cariboulite"` once to reset the radio, or remove the power.
- **HiF RX/TX switching**: activating a TX or RX stream automatically switches the `HiF` RF front-end path (TX low-pass / high-pass / 2.4 GHz bypass) without needing to re-tune after `setFrequency()`.
- **Zero-RF TX verification**: to verify bit-exact Pi 5 TX through the RP1 PIO, FPGA `v2`, and AT86RF215 LVDS bus without radiating any RF, build `software/libcariboulite` and run `./test_tx_loopback` (uses AT86RF215 digital `EXTLB=1` with `EEC=0` across 4.0, 2.0, 1.0, and 0.4 MSPS).
- **Installer updates**: `./install.sh` builds the local checkout without mutating it; pass `./install.sh --pull` to pull upstream changes first.

## If it doesn't work
| What you see | What to do |
|---|---|
| No CaribouLite HAT found | Unplug the power, press the HAT down evenly on all 40 pins, start again |
| Can't open `/dev/spidev1.0` | Check both `dtoverlay` lines above and reboot. `groups` must list `spi` |
| Couldn't open the PIO, or `/dev/gpiomem0` | `groups` must list `gpio`. Add yourself with `sudo usermod -aG gpio,spi $USER`, then log out and in |
| Kernel 6.18.60 or later is needed | Update as in step 1 and reboot. Earlier 6.18 kernels lack the DMA mode this needs, or have an unfinished version of it |
| Built without PIO support | `sudo apt install libpio-dev`, then run `./install.sh` again |
| Another program is using the CaribouLite | Close the other program. `fuser -v /dev/spidev1.0` shows which one it is (for another user's program, use `sudo`) |
| The modem doesn't answer | Unplug the power, press the HAT down evenly and start again. Then check both `dtoverlay` lines above |
| Tuning fails, or there are no samples | The frequency is outside the channel's range, see "Pick the channel" |
| Python says "no match" for `SoapySDR.Device(dict(...))` | Use a string: `SoapySDR.Device("driver=Cariboulite,channel=HiF")`. The SoapySDR package of Debian 13 doesn't take a dictionary |
| `dmesg` says "requested source burst length 8 exceeds supported burst length 7 - data may be lost" | Ignore it. It is a false alarm in some kernels (6.18.65 for one), [already fixed](https://github.com/raspberrypi/linux/commit/ad827f9fe71a185e6e0ac34b14a91a38c99a9ca3) for later ones. We numbered every sample to check, and none were lost |
| `dmesg` says "Undervoltage detected!" | The Pi isn't getting enough power. Use a 5 V 5 A supply made for the Pi 5, plugged straight into the Pi |

## Listening from another computer
The Pi can pass the radio on over the network with [SoapyRemote](https://github.com/pothosware/SoapyRemote).

**Don't just install the `soapyremote-server` package.** It starts a server at once and at every boot, as root and without a password, and anyone who can reach it can switch on the transmitter. Set it up as described in [software/soapyremote](software/soapyremote/README.md) instead: without root, and only for the computers you list. To switch the server off: `sudo systemctl disable --now soapyremote-server`.

On the other computer, install `soapysdr-module-remote` and use this as the device:
```
driver=remote,remote=tcp://<address of the Pi>:55132,remote:driver=Cariboulite,remote:channel=HiF
```
Type the whole line without any spaces. Gqrx needs `soapy=0,` in front of it, and a space anywhere, also at the end, gives `output 1 is not connected internally`.

The samples are not encrypted and there is no login, so never open that port to the internet. 4 MSPS is 128 Mbit/s in `CS16` (96 Mbit/s in `CS12`): use a cable, `CS12`, or a lower sample rate.

# Raspberry Pi 4 and older
These use the SMI bus and a kernel module. Follow [installation.md](installation.md). Two differences from the Pi 5: do **not** add the empty `dtoverlay=` line, because these boards need the settings stored on the HAT, and run `./install.sh` again after every kernel update, because the module is built for one kernel.

To build the library by hand on any Pi, see [its README](software/libcariboulite/README.md).

# SMI Interface

Unlike many other HAT projects, CaribouLite utilizes the **SMI** (Secondary Memory Interface) present on the 40-pin RPI versions up to the Pi 4. (The Pi 5 has no SMI; there this software uses the PIO block of the RP1 chip.) This interface is not thoroughly documented by both Raspberry-Pi documentation and Broadcomm's reference manuals. An amazing work done by [Lean2](https://iosoft.blog/2020/07/16/raspberry-pi-smi/) (code in [git repo](https://github.com/jbentham/rpi)) in hacking this interface has contributed to CaribouLite's technical feasibility. A deeper overview of the interface is provided by G.J. Van Loo, 2017 "Secondary Memory Interface". The SMI interface allows exchanging up to ~500 Mbit/s (depending on the FPGA, data-bus width, etc.) between the RPI and the HAT, and yet, the results vary between the different versions of RPI. The results further depend on the specific RPI version's DMA speeds.

The SMI interface can be accessed from the user space Linux applications as shown in [Lean2](https://iosoft.blog/2020/07/16/raspberry-pi-smi/), but Broadcomm also provided a neat minimal charachter device interface in the `/dev` directory using the `open`, `close`, `write`, `read`, and `ioctl` system calls. This device driver needs to be loaded using `modprobe`.

More information on this interface can be found [here (HW side)](docs/smi/README.md) and [here (SW side)](software/libcariboulite/src/caribou_smi/README.md).


<table>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/DSC_1102.jpg" alt="Top View"></td>
  </tr>
  <tr>
    <td>Cariboulite /w RPI Zero, two channels occupied</td>
  </tr>
</table>

# Hardware Revisions
The board first prototyping (**Red**) revision (REV1) has been produced and tested to meet our vision on the board's capabilities. This revision was used to test its RF parts, the digital parts, and to develop its firmware and software support over the RPI.


<table>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev1/DSC_1044.jpg" alt="CaribouLite R1" width="500"></td>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/Rev2.5/front_rfi.png" alt="CaribouLite Connectors" width="500"></td>
  </tr>
  <tr>
    <td>CaribouLite Rev1 - the prototype version</td>
    <td>CaribouLite Rev2.5 - Production Revision</td>
  </tr>
</table>

The second revision ([REV2](hardware/rev2)) - **White** - was then designed to further refine the design as described below:
1. Image rejection filtering improvement - U10 and U12 (HPF & LPF) - have been replaced by integrated LTCC filters by MiniCircuits with much better out-of-band rejection than the former ones.
2. Removing FPGA flash - redundant given the fact that the the RPI configures the FPGA in <1sec over SPI. Even if we have a whole library of custom made FPGA firmware files, switching between them is as simple and fast as a single linux command.
3. Board layout improvements and overlays (silkscreen) beautification (including logo).
4. A single system level 3.3V power (while the FPGA still receives 2.5V and 1.2V for its core). A linear regulator (rather than a switching DC-DC) was used to reduce conducted (power and ground) noise levels.
5. Top and bottom EMI sheilding option - the EMI/RFI shield design models are provided in CaribouLabs' [hardware repository](https://github.com/cariboulabs/cariboulite_hw)
6. More detailed changes in the schematics in the same repository.

In summary, in CaribouLite-Rev2.5 PCB design has been thoroughly re-thought to meet its educational needs with performance in mind. The RF path has been annotated with icons to ease the orientation in the schematics sheets, friendly silk writing was added describing system's components by their functionality rather than logical descriptors, and more.

<table>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/DSC_1127.jpg" alt="Top View"></td>
  </tr>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/DSC_1132.jpg" alt="Top View"></td>
  </tr>
  <tr>
    <td>Top and Bottom views of CaribouLite <b>Rev2.4</b> (pre-production)</td>
  </tr>
</table>

<table>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/Rev2.5/front_exposed.png" alt="Top View"></td>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/Rev2.5/front_rfi.png" alt="Top View"></td>
  </tr>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/Rev2.5/back_exposed.png" alt="Top View"></td>
  <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev2/pictures/Rev2.5/back_rfi.png" alt="Top View"></td>
  </tr>
  <tr>
    <td>Top and Bottom views of CaribouLite <b>Rev2.5</b></td>
    <td>Top and Bottom views of CaribouLite <b>Rev2.5</b> with EMI/RFI shields</td>
  </tr>
</table>

# Specifications

<B>RF Channels:</B>
- Sub-1GHz: 389.5-510 MHz / 779-1020 MHz
- Wide tuning channel: 30 MHz - 6 GHz (excluding 2398.5-2400 MHz and 2483.5-2485 MHz)

<table>
  <tr>
    <td><img src="https://github.com/cariboulabs/cariboulite_hw/blob/main/hardware/rev1/frequencies.png" alt="spectra"></td>
  </tr>
  <tr>
    <td style="text-align:center">Applicable spectra, S1G - sub-1GHz, WB - Wide tuning channel</td>
  </tr>
</table>
<B>Note</B>:
The gaps are defined by the design constraints of the system and may not exist in real-life hardware. Actual modem synthesizer outputs test show wider margins at room temperature than those written in the datatsheet, but, as noted by Microchip, performance may suffer.


<B>FPGA specifications:</B>
- 160 LABs / CLBs
- 1280 Logic Elements / Cells
- 65536 Total RAM bits
- 67 I/Os, Temp: -40-100 degC

<B>Applicable RPI models</B>: RPI_1(B+/A+), RPI_2B, RPI_Zero(Zero/W/WH), RPI_3(B/A+/B+), RPI_4B, RPI_5 (RX + I/Q TX, see above)

Parameter                  |  Sub-1GHz                    | Wide Tuning Channel
---------------------------|------------------------------|------------------------------------------------------------------
Frequency tuner range      | 389.5-510 MHz / 779-1020 MHz | 30 MHz - 6 GHz (excluding 2398.5-2400 MHz and 2483.5-2485 MHz)
Sample rate (ADC / DAC)    | 4 MSPS                       | 4 MSPS
Analog bandwidth (Rx / Tx) | 2 MHz                        | 2 MHz
Max Transmit power         | 14 dBm                       | >10 dBm @ 30-2400 MHz, >5 dBm @ 2400-6000 MHz (unverified)
Receive noise figure       | <5 dB                      | <6 dB @ 30-3500 MHz, <8 dB @ 3500-6000 MHz (unverified)

<B>Note</B>:
(1) Feature comparison table with other SDR devices will be published shortly
(2) Some of the above specifications are simulated rather than tested
(3) Analog bandwidth controlled by the modem
(4) The ISM version of the board doesn't contain the wide-range of frequencies (30-6000 MHz) and contains the native capabilities of the Modem IC.

# Hardware limits
**Software can't protect the antenna connectors.** No setting, gain or driver stops a signal that is too strong, also when no program is running. Use attenuators, and a DC block where there can be DC.

Limit | Sub-1GHz (`S1G`) | Wide tuning (`HiF`, full board) | Source
------|------------------|---------------------------------|-------
Input power, absolute maximum | +10 dBm | **+4 dBm** | [1]
DC on the connector, absolute maximum | ±2 V | ±2 V | [1]
Input 1 dB compression point | -28 dBm (calculated) | -5 dBm | [1]
Output power | 10 to 15.5 dBm | Not specified ("TBD") | [1]
Widest receive filter | 2 MHz | 2 MHz | [2]
Sample rates | 4, 2, 4/3, 1, 0.8, 2/3, 0.5, 0.4 MSPS | the same | [2]

At an absolute maximum the board can already be damaged. Stay well below it.

What the parts on the full board are listed for [3] [4]:
- **`HiF`, amplifiers** (MAAM-011229): 50 MHz to 4 GHz. **Switches** (SKY13373): from 100 MHz. The board tunes from 30 MHz to 6 GHz, but outside these ranges its performance is not backed by the parts.
- **`HiF`, mixer** (RFFC5072): 30 MHz to 6 GHz, with its oscillator from 85 MHz to 4.2 GHz. At most +15 dBm into the mixer.
- **`S1G`, balun** (0896BM15E0025E): 863 to 928 MHz. The modem also covers 389.5-510 MHz, but expect it to work less well there.

The `HiF` output power and noise figures in the table under [Specifications](#specifications) come from the original project, and the board's datasheet does not confirm them. Nobody has measured them for this version. Measure before you rely on them.

To write the EEPROM of the HAT, hold the USER button during the whole write. It is write protected otherwise [1].

Sources: [1] [CaribouLite datasheet R1.0](docs/datasheet/CaribouLite_DS_R1.0.pdf), table 2 and section 7.5. [2] AT86RF215 datasheet, Atmel-42415E, registers `RFn_RXDFE` and `RFn_RXBWC`. [3] [Parts list of the full board](hardware/rev2/assembly/full_bom/cariboulite_bom.xlsx). [4] RFFC5071/5072 datasheet, DS140110.

# Disclaimer
CaribouLite is a test equipment for RF systems. You are responsible for using your CaribouLite legally.

Definitions: THE SUBJECT CONTENT: all files, software, instructions, information, ideas and knowledge located in this git repository.

No Warranty: THE SUBJECT CONTENTS ARE PROVIDED "AS IS" WITHOUT ANY WARRANTY OF ANY KIND, EITHER EXPRESSED, IMPLIED, OR STATUTORY, INCLUDING, BUT NOT LIMITED TO, ANY WARRANTY THAT THE SUBJECT CONTENTS WILL CONFORM TO SPECIFICATIONS, ANY IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, OR FREEDOM FROM INFRINGEMENT, ANY WARRANTY THAT THE SUBJECT CONTENTS WILL BE ERROR FREE, OR ANY WARRANTY THAT DOCUMENTATION, IF PROVIDED, WILL CONFORM TO THE SUBJECT CONTENTS. FURTHER, THE REPOSITORY OWNERS AND CONTRIBUTORS DISCLAIM ALL WARRANTIES AND LIABILITIES REGARDING THIRD-PARTY SOFTWARE, IF PRESENT IN THE ORIGINAL SOFTWARE, AND DISTRIBUTE IT "AS IS."

Waiver and Indemnity: RECIPIENT AGREES TO WAIVE ANY AND ALL CLAIMS AGAINST THE REPOSITORY OWNERS AND CONTRIBUTORS, THEIR CONTRACTORS AND SUBCONTRACTORS, AS WELL AS ANY PRIOR RECIPIENT. IF RECIPIENT'S USE OF THE SUBJECT CONTENTS RESULTS IN ANY LIABILITIES, DEMANDS, DAMAGES, EXPENSES OR LOSSES ARISING FROM SUCH USE, INCLUDING ANY DAMAGES FROM PRODUCTS BASED ON, OR RESULTING FROM, RECIPIENT'S USE OF THE SUBJECT CONTENTS, RECIPIENT SHALL INDEMNIFY AND HOLD HARMLESS THE REPOSITORY OWNERS AND CONTRIBUTORS, THEIR CONTRACTORS AND SUBCONTRACTORS, AS WELL AS ANY PRIOR RECIPIENT, TO THE EXTENT PERMITTED BY LAW.

# License and origin
CaribouLite was created by CaribouLabs Ltd. (David Michaeli and contributors): https://github.com/cariboulabs/cariboulite. This is a modified version. It adds Raspberry Pi 5 RP1 PIO receive and I/Q transmit support, timing-closed `v2` FPGA gateware, and fixes to the library, driver, and installer; the git history lists every change. CaribouLabs is not involved in it and does not endorse it.

Some files carry their own license at the top of the file (for example the RFFC507x driver, `io_utils/rpi/rpi.c`, the kernel module and `gr-caribouLite`, which use the GPL). Those terms apply to those files.

<a rel="license" href="http://creativecommons.org/licenses/by-sa/4.0/"><img alt="Creative Commons License" style="border-width:0" src="https://i.creativecommons.org/l/by-sa/4.0/88x31.png" /></a><br />This work is licensed under a <a rel="license" href="http://creativecommons.org/licenses/by-sa/4.0/">Creative Commons Attribution-ShareAlike 4.0 International License</a>.
