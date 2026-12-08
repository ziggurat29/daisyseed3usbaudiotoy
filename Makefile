# ds3opl3: OPL3 FM synth testbed for the Daisy Seed 3 (libDaisy + Daisy bootloader).
#
# Run inside the ds3-arm container -- ./build.sh does that for you.
# libDaisy itself is built separately: ./build.sh libdaisy

TARGET = ds3opl3

# The Daisy bootloader loads the image from QSPI (0x90040000).
#   BOOT_SRAM: copied to AXI SRAM and run from there (480 KiB limit)
#   BOOT_QSPI: executed in place from QSPI
APP_TYPE ?= BOOT_SRAM

CPP_SOURCES = \
src/main.cpp

LIBDAISY_DIR = 3rdpty/libDaisy
SYSTEM_FILES_DIR = $(LIBDAISY_DIR)/core
include $(SYSTEM_FILES_DIR)/Makefile
