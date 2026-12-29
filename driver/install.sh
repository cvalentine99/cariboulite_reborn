#! /bin/bash

cd "$(dirname "$(readlink -f "$0")")" || exit 1
ROOT_DIR="$(pwd)"
RED='\033[0;31m'
GREEN='\033[1;32m'
CYAN='\033[0;36m'
NC='\033[0m' # No Color
ERROR="0"

BUILD_DIR="build"
USERSPACE_SMI_DIR="../software/libcariboulite/src/caribou_smi/kernel"

[ $(id -u) = 0 ] && printf "${RED}Please do not run this script as root${NC}\n" && exit 100

## FUNCTIONS
# Stop here, and name the step that failed
fail() {
    printf "\n${RED}Error: %s${NC}\n" "$1"
    exit 1
}

apt_has() {
    LC_ALL=C apt-cache policy "$1" 2>/dev/null | grep 'Candidate:' | grep -qv '(none)'
}

# The headers of the running kernel, and the package that follows kernel
# updates. The names depend on the system.
install_kernel_headers() {
    local kernel=`uname -r`
    local pkg

    if apt_has "linux-headers-${kernel}"; then
        sudo apt-get -y install "linux-headers-${kernel}"
    fi
    for pkg in "linux-headers-rpi-${kernel##*-rpi-}" raspberrypi-kernel-headers linux-headers-raspi; do
        if apt_has "$pkg"; then
            sudo apt-get -y install "$pkg"
            break
        fi
    done

    if [ ! -d "/usr/src/linux-headers-${kernel}" ]; then
        if [ "$(uname -m)" = "aarch64" ] && [ "$(dpkg --print-architecture)" != "arm64" ]; then
            printf "${RED}This is a 32-bit system with a 64-bit kernel. Please use the 64-bit Raspberry Pi OS.${NC}\n"
        else
            printf "${RED}If the kernel was just updated, reboot and try again.${NC}\n"
        fi
        fail "no kernel headers for ${kernel} (/usr/src/linux-headers-${kernel})"
    fi
}

install() {
    local mtu_mult=${1:-16}
    local dir_offs=${2:-2}
    local ch_offs=${3:-3}

    if grep -qz "brcm,bcm2712" /proc/device-tree/compatible 2>/dev/null; then
        printf "${CYAN}The Raspberry Pi 5 has no SMI and does not use this driver, nothing installed${NC}\n"
        exit 0
    fi

    printf "${GREEN}Installation started...${NC}\n"
    printf "\n[  1  ] ${GREEN}Updating kernel headers and needed software${NC}\n"
    sudo apt-get update || printf "${RED}apt-get update failed, going on with the package lists already here${NC}\n"
    sudo apt-get -y install build-essential cmake xz-utils || fail "could not install the build tools"
    install_kernel_headers

    printf "\n[  2  ] ${GREEN}Compiling module${NC}\n"
    if [ -d "$BUILD_DIR" ]; then
        echo "Subdirectory '$BUILD_DIR' exists. Deleting its contents..."
        rm -rf "$BUILD_DIR"/*
    else
        echo "Subdirectory '$BUILD_DIR' does not exist. Creating it..."
        mkdir "$BUILD_DIR"
    fi

    # enter build dir and build the ko file
    cd "${ROOT_DIR}/$BUILD_DIR" || fail "could not create the build folder"
    cmake ../ && make
    [ $? = 0 ] && [ -s smi_stream_dev.ko ] || fail "the kernel module did not build, nothing was installed"
    cd "${ROOT_DIR}"

    # copy the headers to internal software
    cp "${ROOT_DIR}/bcm2835_smi.h" ${USERSPACE_SMI_DIR}
    cp "${ROOT_DIR}/smi_stream_dev.h" ${USERSPACE_SMI_DIR}

    # find the location to install
    output_dir=$(find "/lib/modules" -type f -name "bcm2835_smi_dev*" -exec dirname {} \;)

    # Check if the output is empty
    if [ -z "$output_dir" ]; then
        printf "${RED}Error: module 'bcm2835_smi_dev' couldn't be found.${NC}\n"

        # suspicious - why doen't it exist? check of the base module bcm2835_smi exists
        exit 100
    fi

    if [[ ! $output_dir == *`uname -r`* ]]; then
        printf "${CYAN}Warning: Not installing to currently operating kernel version.${NC}\n"
    fi

    printf "\n[  3  ] ${GREEN}Installing into '${output_dir}'${NC}\n"
    xz -z "${ROOT_DIR}/$BUILD_DIR/smi_stream_dev.ko" -c > "${ROOT_DIR}/$BUILD_DIR/smi_stream_dev.ko.xz" || fail "could not compress the kernel module"

    for dir in $output_dir; do
        sudo cp "${ROOT_DIR}/$BUILD_DIR/smi_stream_dev.ko.xz" $dir/ || fail "could not copy the kernel module to $dir"
    done

    printf "\n[  4  ] ${GREEN}Updating 'depmod'${NC}\n"
    sudo depmod -a

    printf "\n[  5  ] ${GREEN}Blacklisting original bcm2835_smi_dev module${NC}\n"
    echo "# blacklist the broadcom default smi module to replace with smi_stream_dev" | sudo tee "/etc/modprobe.d/blacklist-bcm_smi.conf" > /dev/null
    echo "blacklist bcm2835_smi_dev" | sudo tee -a "/etc/modprobe.d/blacklist-bcm_smi.conf" > /dev/null

    printf "\n[  6  ] ${GREEN}Adding systemd configuration${NC}\n"
    echo "# load SMI stream driver on startup" | sudo tee "/etc/modules-load.d/smi_stream_mod.conf" > /dev/null
    echo "smi_stream_dev" | sudo tee -a "/etc/modules-load.d/smi_stream_mod.conf" > /dev/null

    printf "\n[  7  ] ${GREEN}Adding modprobe configuration ${mtu_mult}, ${dir_offs}, ${ch_offs}${NC}\n"
    echo "# SMI STREAM DEV specific options" | sudo tee "/etc/modprobe.d/smi_stream_mod_cariboulite.conf" > /dev/null
    echo "options smi_stream_dev fifo_mtu_multiplier=${mtu_mult} addr_dir_offset=${dir_offs} addr_ch_offset=${ch_offs}" | sudo tee -a "/etc/modprobe.d/smi_stream_mod_cariboulite.conf" > /dev/null

    printf "\n[  8  ] ${GREEN}Adding UDEV rules${NC}\n"
    sudo "${ROOT_DIR}/udev/install.sh" install || fail "could not install the UDEV rules"

    printf "${GREEN}Installation completed.${NC}\n"
}

uninstall() {
    printf "${GREEN}Uninstalling started...${NC}\n"

    # find the location of the older installed module
    output_dir=$(find "/lib/modules" -type f -name "smi_stream_dev*" -exec dirname {} \;)

    if [ -z "$output_dir" ]; then
        printf "${CYAN}Warning: module 'smi_stream_dev' is not installed in the system${NC}\n"
        sudo depmod -a
        exit 0
    fi

    printf "\n[  1  ] ${GREEN}Uninstalling from '${output_dir}'${NC}\n"
    for dir in $output_dir; do
        sudo rm -f "$dir/smi_stream_dev.ko.xz"
    done

    printf "\n[  2  ] ${GREEN}Updating 'depmod'${NC}\n"
    sudo depmod -a

    printf "\n[  3  ] ${GREEN}Removing the blacklist on the legacy smi device${NC}\n"
    if [ -f "/etc/modprobe.d/blacklist-bcm_smi.conf" ]; then
        sudo rm "/etc/modprobe.d/blacklist-bcm_smi.conf"
    fi

    printf "\n[  4  ] ${GREEN}Removing device driver loading on start${NC}\n"
    if [ -f "/etc/modules-load.d/smi_stream_mod.conf" ]; then
        sudo rm "/etc/modules-load.d/smi_stream_mod.conf"
    fi

    printf "\n[  5  ] ${GREEN}Removing modprobe parameters${NC}\n"
    if [ -f "/etc/modprobe.d/smi_stream_mod_cariboulite.conf" ]; then
        sudo rm "/etc/modprobe.d/smi_stream_mod_cariboulite.conf"
    fi

    printf "\n[  6  ] ${GREEN}Removing UDEV rules${NC}\n"
    sudo udev/install.sh uninstall

    printf "${GREEN}Uninstallation completed.${NC}\n"
}

## FLOW
printf "${GREEN}CaribouLite Device Driver Install / Uninstall${NC}\n"
printf "${GREEN}=============================================${NC}\n\n"

if [ "$1" == "install" ]; then
    install "$2" "$3" "$4"

    exit 0
elif [ "$1" == "uninstall" ]; then
    uninstall

    exit 0
else
    printf "${CYAN}Usage: $0 [install|uninstall] <mtu_mult dir_offs ch_offs>${NC}\n"
    exit 1
fi
