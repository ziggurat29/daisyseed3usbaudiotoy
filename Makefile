# ds3usbaudiotoy: the Daisy Seed 3 USB Audio Toy (libDaisy + Daisy bootloader).
#
# Run inside the ds3-arm container -- ./build.sh does that for you.
# libDaisy itself is built separately: ./build.sh libdaisy

TARGET = ds3usbaudiotoy

# The Daisy bootloader loads the image from QSPI (0x90040000).
#   BOOT_SRAM: copied to AXI SRAM and run from there (480 KiB limit)
#   BOOT_QSPI: executed in place from QSPI
APP_TYPE ?= BOOT_SRAM

# The FM core, used exactly as it is in 3rdpty/fw/core: no file there is
# edited, and it is configured only through its own documented macros (none
# set here: the defaults are full OPL3).
FM_CORE = 3rdpty/fw/core

# What the board is on USB. libDaisy's device is one class at a time, so this
# is a build choice until it can be all of them at once:
#   midi: a General MIDI synth on a USB-MIDI port (banks and queries as SysEx)
#   cdc:  a bare OPL3 on a USB serial port (the native OPL port protocol,
#         which is also DOSBox-X's 'oplemu=opl3duoboard')
#   all:  the composite device on TinyUSB instead of libDaisy's USB (src/usb).
#         In progress: it enumerates, the synth is not connected yet.
USB ?= midi

# the chip, the link and the output settings, common to both
C_SOURCES = \
$(FM_CORE)/fmopl/fm_opl.c \
$(FM_CORE)/fmopl/fm_env.c \
$(FM_CORE)/fmopl/fm_op.c \
$(FM_CORE)/fmopl/fm_tables.c \
$(FM_CORE)/oplport/opl_link.c \
$(FM_CORE)/stream/pkt7.c \
src/out_ctl.c

C_INCLUDES = \
-Isrc \
-I$(FM_CORE)/fmopl \
-I$(FM_CORE)/oplport \
-I$(FM_CORE)/stream

ifeq ($(USB),midi)
CPP_SOURCES = src/main_midi.cpp
C_SOURCES += \
src/midi_dev.c \
$(FM_CORE)/fmmidi/fm_synth.c \
$(FM_CORE)/fmmidi/fm_midi.c \
$(FM_CORE)/fmmidi/fm_bank.c \
$(FM_CORE)/fmmidi/fm_patches.c \
$(FM_CORE)/oplport/opl_sysex.c
C_INCLUDES += -I$(FM_CORE)/fmmidi
# the two build facts the core's MIDI Identity Reply states (opl_sysex.h)
C_DEFS = -DOPLPORT_DEVICE=1 -DOPLPORT_CHIP=3
else ifeq ($(USB),cdc)
CPP_SOURCES = src/main.cpp
C_SOURCES += \
src/opl_dev.c \
$(FM_CORE)/oplport/opl_wire.c
else ifeq ($(USB),all)
# Composite slice 1: the device enumerates (two serial ports + MIDI) with
# nothing behind the ports yet. The synth sources above are compiled but not
# referenced, so the linker drops them.
#
# TinyUSB is built from source, straight out of its submodule: the stack
# core, the two classes used, and the port for the STM32's USB core (dwc2).
# How it is configured: src/usb/tusb_config.h.
TINYUSB = 3rdpty/tinyusb/src
CPP_SOURCES = src/main_all.cpp
C_SOURCES += \
src/usb/usb_dev.c \
src/usb/usb_descriptors.c \
$(TINYUSB)/tusb.c \
$(TINYUSB)/common/tusb_fifo.c \
$(TINYUSB)/device/usbd.c \
$(TINYUSB)/class/cdc/cdc_device.c \
$(TINYUSB)/class/midi/midi_device.c \
$(TINYUSB)/portable/synopsys/dwc2/dcd_dwc2.c \
$(TINYUSB)/portable/synopsys/dwc2/dwc2_common.c
C_INCLUDES += -Isrc/usb -I$(TINYUSB)
else
$(error USB must be midi, cdc or all, not '$(USB)')
endif

LIBDAISY_DIR = 3rdpty/libDaisy
SYSTEM_FILES_DIR = $(LIBDAISY_DIR)/core
include $(SYSTEM_FILES_DIR)/Makefile

# Both builds make build/$(TARGET).*, from different sources. Going back to
# the other one leaves every object older than the image, so nothing would
# relink: this stamp is what says the choice changed.
$(BUILD_DIR)/$(TARGET).elf: $(BUILD_DIR)/usb-$(USB).stamp
$(BUILD_DIR)/usb-$(USB).stamp: | $(BUILD_DIR)
	rm -f $(BUILD_DIR)/usb-*.stamp
	touch $@
