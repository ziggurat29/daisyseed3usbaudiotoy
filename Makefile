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
# edited, and it is configured only through its own documented macros. Its
# defaults are full OPL3; the one thing set here is how many chips the MIDI
# synth plays across.
FM_CORE = 3rdpty/fw/core

# OPL3 chips under the MIDI synth, 1 to 4 (FM_SYNTH_CHIPS, fm_synth.h). Each
# is 18 two-operator voices, or 6 four-operator ones: with one chip, music
# played on a four-operator bank runs out of voices and notes are cut short.
# Each extra chip costs about 5 KB of RAM and one more chip to render.
SYNTH_CHIPS ?= 2
SYNTH_DEFS = -DFM_SYNTH_CHIPS=$(SYNTH_CHIPS)

# The MIDI synth's default instrument bank: banks/default.fmb, copied into
# the image as it is by this one assembly file (.incbin). To change the
# bank, replace that file and build.
DEFAULT_BANK_S = src/default_bank.s

# What the board is on USB. libDaisy's device is one class at a time, so this
# is a build choice until it can be all of them at once:
#   midi: a General MIDI synth on a USB-MIDI port (banks and queries as SysEx)
#   cdc:  a bare OPL3 on a USB serial port (the native OPL port protocol,
#         which is also DOSBox-X's 'oplemu=opl3duoboard')
#   all:  the composite device on TinyUSB instead of libDaisy's USB (src/usb).
#         Both of the above at once, each on its own port, and a sound card,
#         all mixed.
USB ?= all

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
C_DEFS = -DOPLPORT_DEVICE=1 -DOPLPORT_CHIP=3 $(SYNTH_DEFS)
ASM_SOURCES = $(DEFAULT_BANK_S)
else ifeq ($(USB),cdc)
CPP_SOURCES = src/main.cpp
C_SOURCES += \
src/opl_dev.c \
$(FM_CORE)/oplport/opl_wire.c
else ifeq ($(USB),all)
# The composite device: two serial ports + MIDI + a sound card. Both of the
# other builds' devices are in it, each behind its own port: the bare OPL3 on
# the first serial port and the General MIDI synth on the MIDI port, mixed
# with each other and with what the host plays to the sound card.
#
# TinyUSB is built from source, straight out of its submodule: the stack
# core, the three classes used, and the port for the STM32's USB core (dwc2).
# How it is configured: src/usb/tusb_config.h.
TINYUSB = 3rdpty/tinyusb/src
CPP_SOURCES = src/main_all.cpp
C_SOURCES += \
src/opl_dev.c \
$(FM_CORE)/oplport/opl_wire.c \
src/midi_dev.c \
$(FM_CORE)/fmmidi/fm_synth.c \
$(FM_CORE)/fmmidi/fm_midi.c \
$(FM_CORE)/fmmidi/fm_bank.c \
$(FM_CORE)/fmmidi/fm_patches.c \
$(FM_CORE)/oplport/opl_sysex.c \
src/usb/usb_dev.c \
src/usb/usb_descriptors.c \
src/usb/usb_audio.c \
$(TINYUSB)/tusb.c \
$(TINYUSB)/common/tusb_fifo.c \
$(TINYUSB)/device/usbd.c \
$(TINYUSB)/class/audio/audio_device.c \
$(TINYUSB)/class/cdc/cdc_device.c \
$(TINYUSB)/class/midi/midi_device.c \
$(TINYUSB)/portable/synopsys/dwc2/dcd_dwc2.c \
$(TINYUSB)/portable/synopsys/dwc2/dwc2_common.c
C_INCLUDES += -I$(FM_CORE)/fmmidi -Isrc/usb -I$(TINYUSB)
# the two build facts the core's MIDI Identity Reply states (opl_sysex.h)
C_DEFS = -DOPLPORT_DEVICE=1 -DOPLPORT_CHIP=3 $(SYNTH_DEFS)
ASM_SOURCES = $(DEFAULT_BANK_S)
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

# The assembler reads the bank file itself, so make has to be told that the
# object depends on it.
$(BUILD_DIR)/default_bank.o: banks/default.fmb

# The chip count changes the layout of a structure the objects share, and
# make does not notice a changed -D: this stamp makes every object older
# than the new choice, so all of them are compiled again.
$(OBJECTS): $(BUILD_DIR)/chips-$(SYNTH_CHIPS).stamp
$(BUILD_DIR)/chips-$(SYNTH_CHIPS).stamp: | $(BUILD_DIR)
	rm -f $(BUILD_DIR)/chips-*.stamp
	touch $@

# The no-bootloader build: `./build.sh nobl` -> build/$(TARGET)-nobl.{elf,bin,hex}.
# The same BOOT_SRAM image as above, packed by daisypack into a self-loading
# image for the MCU's internal flash (0x08000000), with no Daisy bootloader:
# a small stub decompresses the app into AXI SRAM at reset and starts it.
# Uncompressed, the app does not fit the 128 KiB of internal flash.
#
# daisypack is NOT part of this repository. Install it yourself (daisypack.py
# with its daisy-seed-*.dpb bundle beside it) and point DAISYPACK at it; the
# default is where a machine-local copy lives. Without it, this target stops
# and says so; the bootloader build above needs nothing extra.
#
# PACK_METHOD: deflate (smaller) or lz4 (larger, faster to unpack at reset).
# Measured unpack time at reset (64 MHz HSI, DWT cycles from stub entry to
# hand-off, 2026-12-20): deflate 91 ms, lz4 14 ms with the caches on; 299 ms
# and 92 ms with them off. The profile's stub turns the I- and D-cache on for
# the load (ds_cache_enable); its hand-off cleans them and gives the app the
# reset state. A bundle older than 2026-12-20 leaves them off: add
# ds_cache_enable to PACK_STUB_ADD there.
#
# PACK_STUB_ADD: extra stub components. ds_timing measures the unpack: it
# leaves the cycle count in backup SRAM at 0x38800FF4.
DAISYPACK ?= local/bin/daisypack/daisypack.py
PACK_METHOD ?= deflate
PACK_STUB_ADD ?=

.PHONY: nobl
nobl: $(BUILD_DIR)/$(TARGET)-nobl.elf $(BUILD_DIR)/$(TARGET)-nobl.bin $(BUILD_DIR)/$(TARGET)-nobl.hex

# libDaisy's %.bin and %.hex rules make the other two from this ELF. The
# layout report goes to build/$(TARGET)-nobl.pack.txt.
$(BUILD_DIR)/$(TARGET)-nobl.elf: $(BUILD_DIR)/$(TARGET).elf Makefile
	@test "$(APP_TYPE)" = BOOT_SRAM || { echo "nobl: needs APP_TYPE=BOOT_SRAM (the whole app in RAM), not $(APP_TYPE)" >&2; exit 1; }
	@test -f "$(DAISYPACK)" || { echo "nobl: daisypack not found at '$(DAISYPACK)'. It is not part of this repository; install it and set DAISYPACK=path/to/daisypack.py" >&2; exit 1; }
	python3 "$(DAISYPACK)" pack $< --profile daisy-seed-no-bl --method $(PACK_METHOD) $(addprefix --stub-add ,$(PACK_STUB_ADD)) --map $(BUILD_DIR)/$(TARGET)-nobl.pack.txt -o $@
