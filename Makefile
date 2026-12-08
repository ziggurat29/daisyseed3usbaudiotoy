# ds3opl3: OPL3 FM synth testbed for the Daisy Seed 3 (libDaisy + Daisy bootloader).
#
# Run inside the ds3-arm container -- ./build.sh does that for you.
# libDaisy itself is built separately: ./build.sh libdaisy

TARGET = ds3opl3

# The Daisy bootloader loads the image from QSPI (0x90040000).
#   BOOT_SRAM: copied to AXI SRAM and run from there (480 KiB limit)
#   BOOT_QSPI: executed in place from QSPI
APP_TYPE ?= BOOT_SRAM

# The FM core, used exactly as it is in 3rdpty/fw/core: no file there is
# edited, and it is configured only through its own documented macros (none
# set here: the defaults are full OPL3).
FM_CORE = 3rdpty/fw/core

CPP_SOURCES = \
src/main.cpp

C_SOURCES = \
src/dro_blob.c \
$(FM_CORE)/fmopl/fm_opl.c \
$(FM_CORE)/fmopl/fm_env.c \
$(FM_CORE)/fmopl/fm_op.c \
$(FM_CORE)/fmopl/fm_tables.c \
$(FM_CORE)/fmplay/fm_evplay.c \
$(FM_CORE)/fmplay/fm_src.c \
$(FM_CORE)/fmdro/fm_dro.c

C_INCLUDES = \
-Isrc \
-I$(FM_CORE)/fmopl \
-I$(FM_CORE)/fmplay \
-I$(FM_CORE)/fmdro

LIBDAISY_DIR = 3rdpty/libDaisy
SYSTEM_FILES_DIR = $(LIBDAISY_DIR)/core
include $(SYSTEM_FILES_DIR)/Makefile

# .incbin is invisible to gcc's dependency output
$(BUILD_DIR)/dro_blob.o: assets/dune_sekence_opl3.dro
