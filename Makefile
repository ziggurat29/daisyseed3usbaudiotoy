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
# is a build choice until it can be both:
#   midi: a General MIDI synth on a USB-MIDI port (banks and queries as SysEx)
#   cdc:  a bare OPL3 on a USB serial port (the native OPL port protocol,
#         which is also DOSBox-X's 'oplemu=opl3duoboard')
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
else
$(error USB must be midi or cdc, not '$(USB)')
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
