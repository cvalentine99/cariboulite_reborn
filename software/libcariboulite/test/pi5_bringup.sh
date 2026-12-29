#!/bin/bash
# Builds pi5_bringup in the current folder. Needs gcc and libpio-dev.
set -e
S="$(cd "$(dirname "$0")/../src" && pwd)"
PIO="${PIOLIB_INCLUDE_DIR:-/usr/include/piolib}"
cc -O2 -w -DCARIBOU_SMI_HAVE_PIOLIB -I"$S" -I"$PIO" -o pi5_bringup \
	"$S"/../test/pi5_bringup.c \
	"$S"/cariboulite_setup.c "$S"/cariboulite_events.c "$S"/cariboulite_radio.c \
	"$S"/caribou_smi/caribou_smi.c "$S"/caribou_smi/caribou_smi_rp1.c "$S"/caribou_smi/smi_utils.c \
	$(ls "$S"/caribou_fpga/*.c "$S"/caribou_programming/*.c "$S"/at86rf215/*.c "$S"/rffc507x/*.c \
		"$S"/hat/*.c "$S"/io_utils/*.c | grep -vE '/(test_[^/]*|main)\.c$') \
	"$S"/io_utils/rpi/rpi.c "$S"/io_utils/rpi/rp1_gpio.c "$S"/io_utils/spidev/spi.c "$S"/zf_log/zf_log.c \
	${PIOLIB_LIBDIR:+-L"$PIOLIB_LIBDIR"} -lpio -lm -lrt -lpthread
echo "built $PWD/pi5_bringup"
