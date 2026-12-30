#! /bin/bash

## --------------------------------------------------------------------
## Variables
## --------------------------------------------------------------------
cd "$(dirname "$(readlink -f "$0")")" || exit 1
ROOT_DIR="$(pwd)"
SOAPY_UTILS_EXE=SoapySDRUtil
RED='\033[0;31m'
GREEN='\033[1;32m'
CYAN='\033[0;36m'
NC='\033[0m' # No Color
SETTINGS=()  # what the user still has to change, one entry per setting

[ "$(id -u)" = 0 ] && echo "Please do not run this script as root" && exit 100

# Raspberry Pi 5 / CM5: samples come through the RP1 PIO, there is no SMI
PI5="0"
if grep -qz "brcm,bcm2712" /proc/device-tree/compatible 2>/dev/null; then
    PI5="1"
fi

## --------------------------------------------------------------------
## Functions
## --------------------------------------------------------------------
# Stop here, and name the step that failed
fail() {
    printf "\n${RED}Installation stopped: %s${NC}\n" "$1"
    printf "${RED}The reason is in the messages above. Fix it and run ./install.sh again.${NC}\n\n"
    exit 1
}

apt_candidate() {
    LC_ALL=C apt-cache policy "$1" 2>/dev/null | awk '/Candidate:/ && $2 != "(none)" {print $2}'
}

# Install those of the given packages that this system has
apt_install_available() {
    local pkg found=()
    for pkg in "$@"; do
        [ -n "$(apt_candidate "$pkg")" ] && found+=("$pkg")
    done
    [ ${#found[@]} = 0 ] || sudo apt-get -y install "${found[@]}"
}

# Configure, build and install the source folder $1 in the build folder $2
build_and_install() {
    mkdir -p "$2" && cd "$2" && cmake "${@:3}" "$1" && make && sudo make install && sudo ldconfig
}

# The lines of config.txt that count on this board: no comments, and no
# sections for other models
board_config() {
    local other='^[[](none|pi5.*|cm5.*)[]]'
    if [ "$PI5" = "1" ]; then
        other='^[[](none|pi[0-4].*|cm[0-4].*)[]]'
    fi
    sed -E 's/\r$//; s/^[[:space:]]+//; s/[[:space:]]+$//; /^#/d; /^$/d' "${CONFIG_TXT_PATH}" |
        awk -v other="$other" '/^[[]/ {skip = ($0 ~ other); next} !skip'
}

# Is the dtparam $1 switched on? The last line in the file wins.
param_on() {
    local value
    value=$(board_config | sed -n 's/^dtparam=//p' | tr ',' '\n' | grep -E "^($1)(=|$)" | tail -n 1)
    case "$value" in
        ""|*=off|*=no|*=false|*=0) return 1 ;;
    esac
}

overlay_on() {
    board_config | grep -Eq "^dtoverlay=($1)([,:]|$)"
}

check_ok() {
    printf "${CYAN}OK :)${NC}\n"
}

# $1: what is wrong, $2: what to do about it
check_failed() {
    printf "${RED}To be changed${NC}\n   %s\n" "$1"
    SETTINGS+=("$2")
}

## --------------------------------------------------------------------
## update the git repo to include sub-modules
## --------------------------------------------------------------------
PULL_REPO="0"
for arg in "$@"; do
    case "$arg" in
        --pull) PULL_REPO="1" ;;
    esac
done

printf "\n[  1  ] ${GREEN}CaribouLite Git Repo${NC}\n"
if [ "$PULL_REPO" = "1" ]; then
    if ! git pull; then
        printf "${RED}git pull failed, building the code you already have.${NC}\n"
        printf "If git complains about local changes in files that an older installer rewrote, run:\n"
        printf "   git checkout -- software/utils/generate_bin_blob software/libcariboulite/src/caribou_smi/kernel/smi_stream_dev_gen.h\n"
    fi
else
    printf "${CYAN}Building local checkout (pass --pull to run 'git pull' first).${NC}\n"
fi
if [ ! -f "$ROOT_DIR/software/libcariboulite/src/iir/CMakeLists.txt" ]; then
    git submodule update --init || fail "could not fetch the iir submodule (git submodule update --init)"
fi

## --------------------------------------------------------------------
## dependencies
## --------------------------------------------------------------------
printf "\n[  2  ] ${GREEN}Updating system and installing dependencies...${NC}\n"
sudo apt-get update || printf "${RED}apt-get update failed, going on with the package lists already here${NC}\n"
sudo apt-get -y install build-essential pkg-config cmake git || fail "could not install the build tools"
apt_install_available libncurses-dev libzmq3-dev || fail "could not install the libraries needed"
if [ "$PI5" = "1" ]; then
    # sample bus on Pi 5 / CM5
    apt_install_available libpio-dev || fail "could not install libpio-dev"
fi

# In ubuntu we need to grant access to gpiomem
if grep -iq "NAME=\"Ubuntu\"" /etc/os-release; then
    apt_install_available rpi.gpio-common
    echo "Adding user $(id -un) to the dialout group"
    sudo usermod -aG dialout "$(id -un)"
    if [ "$PI5" = "1" ]; then
        printf "${CYAN}Note: Ubuntu on a Raspberry Pi 5 has not been tested${NC}\n"
    fi
fi

## --------------------------------------------------------------------
## SoapySDR
## --------------------------------------------------------------------
printf "\n[  3  ] ${GREEN}Checking Soapy SDR installation ($SOAPY_UTILS_EXE)...${NC}\n"

SOAPY_UTIL_PATH="$(command -v $SOAPY_UTILS_EXE)"
SOAPY_CANDIDATE="$(apt_candidate libsoapysdr-dev)"

if [ -n "${SOAPY_UTIL_PATH}" ] && "${SOAPY_UTIL_PATH}" --help > /dev/null 2>&1; then
    printf "${CYAN}Found SoapySDRUtil at ${SOAPY_UTIL_PATH}${NC}\n"
    if [ "${SOAPY_UTIL_PATH}" = "/usr/bin/SoapySDRUtil" ]; then
        # it came from apt, where the development files are a separate package
        apt_install_available libsoapysdr-dev python3-soapysdr || fail "could not install libsoapysdr-dev"
        if dpkg --compare-versions "$SOAPY_CANDIDATE" lt 0.8; then
            printf "${RED}This SoapySDR is older than 0.8 and may not work with CaribouLite${NC}\n"
        fi
    fi
elif [ -n "$SOAPY_CANDIDATE" ] && dpkg --compare-versions "$SOAPY_CANDIDATE" ge 0.8; then
    printf "${CYAN}Installing SoapySDR ${SOAPY_CANDIDATE} from apt${NC}\n"
    sudo apt-get -y install soapysdr-tools libsoapysdr-dev python3-soapysdr || fail "could not install SoapySDR"
    apt_install_available soapysdr-module-remote || printf "${RED}SoapyRemote was not installed, going on without it${NC}\n"
else
    printf "${RED}Did not find SoapySDRUtil${NC}, and apt has no SoapySDR 0.8 or newer. Do you want to clone and install? [Y/n]: "
    REPLY=""
    read -r -s -n1
    if [[ "$REPLY" == [Nn] ]]; then
        printf "N\n"
        fail "SoapySDR is needed"
    fi
    printf "Y\n"

    # swig and libpython3-dev: without them SoapySDR leaves out its python module
    apt_install_available swig libpython3-dev avahi-daemon libavahi-client-dev || fail "could not install what SoapySDR needs"
    mkdir -p "$ROOT_DIR/installations"

    # Soapy SDR -- the SDR abstraction library
    printf "==> ${GREEN}Cloning SoapySDR, and compiling...${NC}\n"
    cd "$ROOT_DIR/installations" && rm -rf SoapySDR
    git clone --branch soapy-sdr-0.8.1 https://github.com/pothosware/SoapySDR.git || fail "could not clone SoapySDR"
    build_and_install "$ROOT_DIR/installations/SoapySDR" "$ROOT_DIR/installations/SoapySDR/build" \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 || fail "could not build SoapySDR"

    # Soapy Server -- Use any Soapy SDR remotely
    printf "==> ${GREEN}Cloning SoapyRemote, and compiling...${NC}\n"
    cd "$ROOT_DIR/installations" && rm -rf SoapyRemote
    { git clone --branch soapy-remote-0.5.2 https://github.com/pothosware/SoapyRemote.git &&
        build_and_install "$ROOT_DIR/installations/SoapyRemote" "$ROOT_DIR/installations/SoapyRemote/build" \
            -DCMAKE_POLICY_VERSION_MINIMUM=3.5
    } || printf "${RED}SoapyRemote was not installed, going on without it${NC}\n"
fi

printf "\n[  4  ] ${GREEN}Checking the installed Soapy utilities...${NC}\n"
hash -r
SOAPY_UTIL_PATH="$(command -v $SOAPY_UTILS_EXE)"
"${SOAPY_UTIL_PATH:-false}" --help > /dev/null 2>&1 || fail "SoapySDRUtil is still missing or doesn't start"
printf "${CYAN}Found SoapySDRUtil at ${SOAPY_UTIL_PATH}${NC}\n"

## --------------------------------------------------------------------
## Main Software
## --------------------------------------------------------------------
printf "\n[  5  ] ${GREEN}Compiling main source...${NC}\n"
printf "${CYAN}1. libIIR ${NC}\n"
build_and_install "$ROOT_DIR/software/libcariboulite/src/iir" "$ROOT_DIR/software/libcariboulite/src/iir/build" \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 || fail "could not build libIIR"

if [ "$PI5" = "1" ]; then
    printf "${CYAN}2. Raspberry Pi 5: no SMI kernel module needed${NC}\n"
else
    printf "${CYAN}2. SMI kernel module & udev...${NC}\n"
    cd "$ROOT_DIR/driver" || fail "the driver folder is missing"
    kernel_memory=$(grep "MemAvailable:" /proc/meminfo | awk '{print $2}')
    kernel_memory_mb=$((kernel_memory / 1024))
    printf "${CYAN}   Detected memory ${kernel_memory_mb} MB...${NC}\n"
    if (( kernel_memory_mb > 512 )); then
        printf "${CYAN}   Installing with Fifo size multiplier of 6xMTU...${NC}\n"
        ./install.sh install 6 2 3 || fail "could not install the SMI kernel module"
    else
        printf "${CYAN}   Installing with Fifo size multiplier of 2xMTU...${NC}\n"
        ./install.sh install 2 2 3 || fail "could not install the SMI kernel module"
    fi
fi

printf "${CYAN}3. Main software...${NC}\n"
mkdir -p "$ROOT_DIR/build" && cd "$ROOT_DIR/build" || fail "could not create the build folder"
cmake "$ROOT_DIR/software/libcariboulite/" || fail "could not configure the main software (cmake)"
# cmake goes on without these two, but then the radio would not work
if grep -q '^SoapySDR_DIR:.*NOTFOUND' CMakeCache.txt; then
    fail "the SoapySDR development files are missing (libsoapysdr-dev)"
fi
if [ "$PI5" = "1" ] && ! grep -q '^CARIBOU_SMI_PIOLIB_USABLE:INTERNAL=1' CMakeCache.txt; then
    fail "libpio-dev is missing or too old for a Raspberry Pi 5, update the system (sudo apt full-upgrade)"
fi
make || fail "could not build the main software (make)"
sudo make install || fail "could not install the main software (make install)"
sudo ldconfig

## --------------------------------------------------------------------
## Configuration File - RPI /boot/config.txt
## --------------------------------------------------------------------
CONFIG_TXT_PATH="/boot/config.txt"
if [ -f "/boot/firmware/config.txt" ]; then
    CONFIG_TXT_PATH="/boot/firmware/config.txt"
fi
CMDLINE_TXT_PATH="$(dirname "${CONFIG_TXT_PATH}")/cmdline.txt"

printf "\n[  6  ] ${GREEN}Environmental Settings...${NC}\n"
[ -r "${CONFIG_TXT_PATH}" ] || fail "the software is installed, but ${CONFIG_TXT_PATH} can't be read to check the settings"

printf "${GREEN}1. SPI configuration...  "
if param_on "spi"; then
    check_failed "SPI0 is on, and shares its pins with the CaribouLite data bus" \
        "In ${CONFIG_TXT_PATH}, switch SPI0 off by changing its line to:
      #dtparam=spi=on"
else
    check_ok
fi

printf "${GREEN}2. ARM I2C Configuration...  "
if param_on "i2c_arm|i2c|i2c1"; then
    check_failed "The ARM I2C is on, and shares its pins with the CaribouLite board" \
        "In ${CONFIG_TXT_PATH}, switch the ARM I2C off by changing its line to:
      #dtparam=i2c_arm=on"
else
    check_ok
fi

printf "${GREEN}3. SPI1-3CS Configuration...  "
if overlay_on "spi1-3cs"; then
    check_ok
else
    check_failed "SPI1 with 3 chip selects is needed to reach the CaribouLite modem, FPGA, etc." \
        "At the end of ${CONFIG_TXT_PATH}, add:
      [all]
      dtoverlay=spi1-3cs"
fi

if [ "$PI5" = "1" ]; then
    I2S_STEP=9
    # The overlay in the board's EEPROM is made for SMI and takes the SPI1
    # pins. An empty overlay before all others keeps it from being loaded.
    # Not for older boards: they get /dev/smi from that overlay.
    printf "${GREEN}4. EEPROM overlay...  "
    if [ "$(board_config | grep '^dtoverlay=' | head -n 1)" = "dtoverlay=" ]; then
        check_ok
    else
        check_failed "The overlay in the CaribouLite EEPROM is for older boards and must not be loaded" \
            "In ${CONFIG_TXT_PATH}, add this as the very first line, with nothing after the '=':
      dtoverlay="
    fi

    # The serial console of the Pi 5 has its own connector, only UART0 is
    # on GPIO 14/15
    printf "${GREEN}5. Serial port (GPIO 14/15) Configuration...  "
    if param_on "uart0|uart0_console" || overlay_on "uart0|uart0-pi5"; then
        check_failed "UART0 is on, and shares GPIO 14/15 with the CaribouLite data bus" \
            "In ${CONFIG_TXT_PATH}, switch UART0 off by putting a '#' in front of:
$(board_config | grep -E '^(dtparam=(.*,)?uart0|dtoverlay=uart0)' | sed 's/^/      /')"
    else
        check_ok
    fi

    printf "${GREEN}6. Kernel version...  "
    if dpkg --compare-versions "$(uname -r | cut -d- -f1 | cut -d+ -f1)" ge 6.18.60; then
        check_ok
    else
        check_failed "Kernel 6.18.60 or later is needed, this is $(uname -r)" \
            "Update the system to kernel 6.18.60 or later, and restart:
      sudo apt update && sudo apt full-upgrade"
    fi

    printf "${GREEN}7. PIO device...  "
    if [ -e /dev/pio0 ]; then
        check_ok
    else
        check_failed "/dev/pio0 is missing" \
            "Update the system and the boot firmware to get /dev/pio0, and restart:
      sudo apt update && sudo apt full-upgrade
      sudo rpi-eeprom-update -a"
    fi

    printf "${GREEN}8. User groups...  "
    if [[ " $(id -nG "$(id -un)") " == *" gpio "* && " $(id -nG "$(id -un)") " == *" spi "* ]]; then
        check_ok
    else
        check_failed "User $(id -un) has to be in the groups gpio and spi" \
            "Add yourself to the groups gpio and spi:
      sudo usermod -aG gpio,spi $(id -un)"
    fi
else
    I2S_STEP=8
    printf "${GREEN}4. I2C-VC Configuration...  "
    if param_on "i2c_vc|i2c0"; then
        check_ok
    else
        check_failed "I2C-VC is needed to reach the CaribouLite EEPROM" \
            "At the end of ${CONFIG_TXT_PATH}, add:
      [all]
      dtparam=i2c_vc=on"
    fi

    # The SMI data bus uses GPIO 14 and 15, which are also the serial port (UART)
    # pins. If the serial port or a serial console is enabled, the kernel cannot
    # give those pins to SMI and /dev/smi never appears.
    printf "${GREEN}5. Serial port (GPIO 14/15) Configuration...  "
    UART_CONFLICT="0"
    if board_config | grep -Eq '^enable_uart[[:space:]]*=[[:space:]]*1'; then
        UART_CONFLICT="1"
    fi
    if [ -f "${CMDLINE_TXT_PATH}" ] && grep -Eq 'console=(serial0|ttyAMA0|ttyS0)' "${CMDLINE_TXT_PATH}"; then
        UART_CONFLICT="1"
    fi
    if [ "$UART_CONFLICT" = "1" ]; then
        check_failed "The serial port is on, and shares GPIO 14/15 with the CaribouLite data bus" \
            "Switch the serial port off: remove any 'console=serial0,...' entry from ${CMDLINE_TXT_PATH},
     remove any 'enable_uart=1' from ${CONFIG_TXT_PATH}, and add at its end:
      [all]
      enable_uart=0"
    else
        check_ok
    fi

    printf "${GREEN}6. EEPROM overlay...  "
    if [ "$(board_config | grep '^dtoverlay=' | head -n 1)" = "dtoverlay=" ]; then
        check_failed "An empty 'dtoverlay=' line keeps the settings in the CaribouLite EEPROM from being loaded" \
            "In ${CONFIG_TXT_PATH}, remove the empty line below. It is for the Raspberry Pi 5 only:
      dtoverlay="
    else
        check_ok
    fi

    # From older guides. The HAT brings its own SMI settings.
    printf "${GREEN}7. Old SMI and SPI settings...  "
    if overlay_on "smi|smi-dev" || param_on "spi_vc"; then
        check_failed "Settings from an older guide take pins that the CaribouLite board needs" \
            "In ${CONFIG_TXT_PATH}, put a '#' in front of:
$(board_config | grep -E '^(dtoverlay=(smi|smi-dev)([,:]|$)|dtparam=(.*,)?spi_vc)' | sed 's/^/      /')"
    else
        check_ok
    fi
fi

# I2S sound uses GPIO 18-21, the same pins as SPI1
printf "${GREEN}${I2S_STEP}. I2S sound...  "
I2S_OVERLAYS="i2s-.*|hifiberry-.*|iqaudio-.*|googlevoicehat-soundcard|max98357a"
if param_on "i2s" || overlay_on "$I2S_OVERLAYS"; then
    check_failed "I2S sound is on, and shares GPIO 18-21 with the CaribouLite modem, FPGA, etc." \
        "In ${CONFIG_TXT_PATH}, switch I2S off by putting a '#' in front of:
$(board_config | grep -E "^(dtparam=(.*,)?i2s|dtoverlay=(${I2S_OVERLAYS})([,:]|$))" | sed 's/^/      /')"
else
    check_ok
fi

if [ ${#SETTINGS[@]} = 0 ]; then
    printf "\n[  7  ] ${GREEN}All went well. Please reboot the system to finalize installation...${NC}\n\n\n"
else
    printf "\n[  7  ] ${GREEN}The software is installed.${NC} Now change these settings, then reboot:\n\n"
    printf "   * %s\n\n" "${SETTINGS[@]}"
fi
