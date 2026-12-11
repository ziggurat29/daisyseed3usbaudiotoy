# Daisy Seed 3 USB Audio Toy

This is a test app for the Daisy Seed 3 using libDaisy and the Daisy
bootloader, providing FM synthesis (OPL3), MIDI, DRO streaming, and PCM audio.

It uses my existing simple FM synth core (simple == OPL3) that is really
intended more for nifty bleeps and bloops in deeply embedded applications.

It's a demo toy, and is also meant to show how one can do multi-class USB
using TinyUSB on the Daisy Seed 3.

**Status:** what works today is described under [Use](#use): the FM synth
behind USB MIDI or behind a USB serial port, one at a time, on libDaisy's own
USB. The multi-class TinyUSB device (serial, MIDI and PCM audio at once) is
in progress: `./build.sh USB=all` builds a device that enumerates as two
serial ports and a MIDI port at once, with the synth not yet connected to
them. See [The composite device](#the-composite-device-usball-in-progress).

## Clone

This project uses libDaisy as a submodule (presently my fork, on its
`integration` branch, which has some fixes for which there are PRs not yet
merged), and libDaisy in turn has six submodules of its own (ST HAL, CMSIS,
CMSIS-DSP, CMSIS-Device, ST USB device library, googletest). TinyUSB is a
second submodule (`3rdpty/tinyusb`, at release 0.21.0). You need all of
them:

```sh
git clone --recursive <this repo>
```

Already cloned without `--recursive`? Then `3rdpty/libDaisy` is empty and
nothing builds. Fix with:

```sh
git submodule update --init --recursive
```

## Build

libDaisy's static library is a separate build from the application, and is
needed first. Everything else -- compiler flags, defines, include paths,
startup code and the linker script -- comes from
`3rdpty/libDaisy/core/Makefile`, which this project's `Makefile` simply
includes.

The build runs in the Docker image defined in `tools/docker`, so no toolchain
has to be installed. `build.sh` runs `make` in that image and passes its
arguments through:

```sh
docker build -t ds3-arm tools/docker
./build.sh libdaisy        # once, and again whenever the submodule moves
./build.sh                 # -> build/ds3usbaudiotoy.{elf,hex,bin}
./build.sh clean
```

The image has `arm-none-eabi-gcc` 14.2.1 (Debian `gcc-arm-none-eabi`), which is
the only compiler this has been built with. Without Docker the same two steps
are `make -C 3rdpty/libDaisy` and `make`, with `arm-none-eabi-gcc` on your
`PATH`; that route has not been tried here.

The FM core in `3rdpty/fw/core` is compiled as it stands, with its default
configuration (full OPL3); the `Makefile` lists the files it uses.

The application is built for the Daisy bootloader as `APP_TYPE = BOOT_SRAM`:
the bootloader copies it from QSPI flash into RAM and runs it there. Pass
`APP_TYPE=BOOT_QSPI` to `build.sh` to execute in place from QSPI instead.

## Use

libDaisy's USB device is one class at a time, so what the board is on USB is
a build choice: `./build.sh` builds the MIDI synth, `./build.sh USB=cdc` the
serial OPL3 device. Both come out of the line outputs in stereo, and in both
the user LED blinks slowly while a host is connected and quickly while it is
sending.

### USB MIDI (the default build)

The board enumerates as a USB-MIDI device ("Daisy Seed Built In") and is a
General MIDI synth: it plays what arrives with its built-in patches, or with
an instrument bank (`.fmb`) sent to it over the same port. A bank is held in
RAM, so it lasts until it is replaced, released, or the power goes.
The bank format is bespoke; details are in the header comment of
`3rdpty/fw/core/fmmidi/fm_bank.h`, and `3rdpty/fw/core/tools/wopl_fmb.py`
converts to and from WOPL banks.

`tools/midisend.py` is a host-side test tool for it (it needs `mido` and
`python-rtmidi`):

```sh
python tools/midisend.py identify
python tools/midisend.py status
python tools/midisend.py bank song.fmb
python tools/midisend.py play song.mid
python tools/midisend.py play --bank auto song.mid   # song.fmb beside it, if any
python tools/midisend.py release                     # back to the built-in patches
python tools/midisend.py set volume=-6 mono=0 swap=1 # output settings, below
```

`set` changes the board's whole-output settings: `volume` in dB (-74, which is
mute, to 6), `mono` (both outputs carry the mix) and `swap` (left and right
exchanged). Name any of them. They belong to the board, not to a song: they
stay through plays, banks and resets until power-off, and `status` shows them.
`tools/oplsend.py COM23 set ...` does the same on the serial build.

Any other MIDI sender can play the board too; only banks and the two queries
need the tool, since they travel as System Exclusive messages of the FM core's
own (`3rdpty/fw/core/oplport`).

### USB serial (`USB=cdc`)

The board's USB-C port enumerates as a USB
serial (CDC) device, and the board is an OPL3 chip listening on it: register
writes arrive in the FM core's native OPL port protocol and come out of the
line outputs.

`tools/oplsend.py` is a host-side test tool for the port (it needs `pyserial`):

```sh
python tools/oplsend.py COM23 identify
python tools/oplsend.py COM23 status
python tools/oplsend.py COM23 play song.dro     # a DOSBox DRO v2.0 capture
python tools/oplsend.py COM23 set volume=-6     # output settings, as above
```

The native protocol is a superset of the serial protocol DOSBox-X calls
`opl3duoboard`: the register frames are byte-for-byte the same, and the native
protocol adds a command page (reset, silence, stereo, volume) and packets that
are answered (identify, status) in address space those senders never use. That
protocol is not DOSBox-X's alone (e.g. Nuke.YKT), so anything else that speaks
it can drive the board as well (e.g. OPL3 Bank Editor).

With DOSBox-X, set `oplemu=opl3duoboard` and point it at the board's COM port.

### The composite device (`USB=all`, in progress)

`./build.sh USB=all` replaces libDaisy's USB device with
[TinyUSB](https://github.com/hathach/tinyusb), which can be several classes at
once. So far it only enumerates: the host sees one device with

| Function | Interfaces | For |
|---|---|---|
| serial port 1 | 0, 1 | the OPL port (nothing listens yet) |
| serial port 2 | 2, 3 | a console: prints one line when opened |
| MIDI in/out | 4, 5 | the MIDI synth (nothing listens yet) |

Everything sent to it is accepted and discarded; the LED blinks slowly once
the host has configured the device and quickly while bytes arrive.

On Windows the two serial ports are both called "USB Serial Device (COMn)" and
the COM numbers say nothing about which is which (here the console got the
lower one). The interface number does: in Device Manager the port's "Device
instance path" contains `MI_00` (OPL port) or `MI_02` (console), and pyserial
reports it as the last number of the port's `location` (`...:x.0`, `...:x.2`).

**How it is put together.** All of it is in `src/usb`, written to be read:

| File | |
|---|---|
| `tusb_config.h` | how TinyUSB is compiled: which classes, how many, buffer sizes |
| `usb_descriptors.c` | what the device tells the host: the interface and endpoint table, IDs, names |
| `usb_dev.c` | the board: pins, clock, interrupt, start-up |

The `Makefile` compiles TinyUSB's sources (seven files) into the application;
there is no separate library build.

**Where it meets libDaisy.** The application still uses libDaisy for
everything else, and three things have to be kept straight (the details are
in the comments of `usb_dev.c`):

- Do not call `hw.usb_handle.Init()`, nor use what calls it for you
  (`hw.PrintLine()` and the other USB logging, `MidiUsbHandler`). libDaisy's
  USB device and TinyUSB both define the USB interrupt handler,
  `OTG_FS_IRQHandler`; as long as nothing refers to libDaisy's USB code the
  linker leaves it out, and if something does, the link fails with a
  duplicate symbol.
- The 48 MHz USB clock is the one libDaisy's `System::Init` sets up; TinyUSB
  just uses it.
- The pins (PA11/PA12, and PA9 to sense the cable's 5 V) and the interrupt
  priority are set in `usb_dev.c`, since the libDaisy code that would do it
  is not run.

**The USB ID is a test ID.** The device identifies as `1209:000C`, one of the
[pid.codes](https://pid.codes/1209/000C/) test IDs. It is shared by everyone
who tests with it, is for private testing only, and must not be used on
anything distributed, sold or manufactured.

**After changing the descriptors** (adding a function, renaming one), Windows
may keep using the layout it remembers for this ID and serial number.
Uninstall the device first: Device Manager > View > Devices by connection,
find "USB Composite Device" with the ports under it, Uninstall device, then
re-plug.

## Flash

Flashing runs on the host, not in the container: Docker Desktop on Windows
cannot pass USB devices through. `flash.sh` drives the host tools, which are
*not* part of this repository:

| | Needs |
|---|---|
| `./flash.sh boot` | STM32CubeProgrammer, ST-LINK |
| `./flash.sh` | STM32CubeProgrammer, ST-LINK, and a Seed 3 external loader |
| `./flash.sh dfu` | `dfu-util`; an ST-LINK only to reset the board for you |

**Once per board:** `./flash.sh boot` writes the Daisy bootloader
(`3rdpty/bootloader/dsy_bootloader_v6_4-intdfu-2000ms.hex`) to the MCU's
internal flash. That is the stock bootloader plus some stability fixes; see
`3rdpty/bootloader/README.md`. The stock one that libDaisy ships
(`3rdpty/libDaisy/core/dsy_bootloader_v6_4-intdfu-2000ms.bin`, written at
`0x08000000`) works too.

**The application** goes to QSPI flash at `0x90040000`, where the bootloader
looks for it, by either route:

- `./flash.sh` -- over SWD. Reaching the QSPI flash this way needs an external
  loader (`.stldr`) for the Seed 3; the script expects
  `IS25LP064A_DaisySeed3.stldr` in STM32CubeProgrammer's `ExternalLoader`
  directory. It connects under reset: with the bootloader running, a hot-plug
  connection could not erase.
  I have a separate project
  https://github.com/ziggurat29/daisyseed3-stldr-is25lp064a
  which builds that (there is a binary in the 'releases' if you don't want to
  bother building). The loader extension binary runs on the target so it's not
  host platform dependent.
- `./flash.sh dfu` -- over USB-C, through the Daisy bootloader. The bootloader
  listens for only about 2 s after reset, so the script resets the board through
  the ST-LINK and catches that window. With no ST-LINK, use
  `./flash.sh dfu noreset` and reset the board by hand. STM32CubeProgrammer's
  own DFU mode connects to the Daisy bootloader but fails to erase, which is why
  this uses `dfu-util`.

`flash.sh` looks for STM32CubeProgrammer in its default install directory and
for `dfu-util` under `local/bin/dfu-util/`; set `CUBEPROG_DIR` or `DFU_UTIL` to
point elsewhere.

## Debug

`debug/openocd.cfg` configures a host OpenOCD for the Seed 3 over ST-LINK SWD.
There is no wrapper script yet; start it by hand from an OpenOCD install placed
at `local/bin/openocd/<version>/` (`local/` is machine-local and gitignored):

```sh
local/bin/openocd/<version>/bin/openocd.exe \
    -s local/bin/openocd/<version>/openocd/scripts -f debug/openocd.cfg
```

The image carries `gdb` (as `arm-none-eabi-gdb`), which is meant to reach that
OpenOCD over TCP. `debug/openocd.cfg` keeps the gdb port bound to `127.0.0.1`,
which is sufficient for the container to reach it: Docker Desktop's
`host.docker.internal` gateway proxies into the host's loopback, so the port is
never exposed to the network.

## Layout

| Path | |
|---|---|
| `src/` | application code |
| `src/usb/` | the composite USB device on TinyUSB (`USB=all`) |
| `Makefile` | thin wrapper over `3rdpty/libDaisy/core/Makefile` |
| `build.sh` | build in the `ds3-arm` Docker image |
| `flash.sh` | flash the bootloader or the application from the host |
| `debug/openocd.cfg` | OpenOCD configuration for Seed 3 over ST-LINK SWD |
| `tools/docker/` | toolchain image definition |
| `3rdpty/libDaisy` | submodule, pinned |
| `3rdpty/tinyusb` | submodule, pinned to release 0.21.0 |
| `3rdpty/bootloader/` | the Daisy bootloader build that `./flash.sh boot` writes |
| `3rdpty/fw/core` | the FM synth core: OPL2/OPL3 chip, DRO and MIDI players, OPL port protocol |
| `3rdpty/fw/core/tools/` | the core's host tools: `.fmb` banks to and from WOPL (`wopl_fmb.py`) |
| `tools/oplsend.py` | host-side test tool for the OPL port (`USB=cdc`) |
| `tools/midisend.py` | host-side test tool for the MIDI port: play, send banks, query |
| `local/` | machine-local, gitignored: host tool binaries, datasheets, notes |

## License

MIT; see `LICENSE`. The libDaisy submodule and its own submodules carry their
own licenses.
