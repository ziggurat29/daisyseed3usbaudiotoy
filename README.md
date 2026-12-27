# Daisy Seed 3 USB Audio Toy

This is a test app for the Daisy Seed 3 using libDaisy and the Daisy
bootloader, providing FM synthesis, MIDI, DRO streaming, and PCM audio.

It's primary goal was to explore developing an app compatible with the Daisy
Bootloader, and also composite USB support using TinyUSB. (The libDaisy does
not support composite devices out-of-box.)

In thinking it might be of use to others as a reference implementation, the
code is written in a pedagogical style to see more clearly what is being done
and why.  Because a bare-bones demonstration of bootloader and usb capability
is pretty boring, I did try to inject some interest fun (and practical
demonstration) by realizing a multi functional audio device.

This presents an old-school FM synthesizer (Yamaha YM3812 and YMF262) using a
synth lib I elsewhere created for embedded applications, and also PCM audio
playback and recording.  Hence why I call this embodiment a 'toy'.

The app currently presents 4 USB devices:
*  USB CDC (a serial port) for DRO streaming (direct YMF262 register writes)
*  a second USB CDC for console (diagnostics)
*  USB MIDI.  You stream midi to it.  SysEx is used to load banks, up to 350 instruments
*  USB Audio.  PCM to the codec.  Line out and Line in with level controls.  The PCM out is mixed with the synth out, so you can do both.

There are some tools in the ironically named tools/ directory for sending midi
and opl (as a .dro file) to the attached device.  These are written in python 3
if you want to use them to kick the tires.

The MIDI has a baked-in General MIDI bank derived from the well-known
'fatman-4op' and which is freely licensed.  It should be good enough for midi
authored to GM and it will give you the Windows 95 vibes.

You can also load custom banks (over SysEx).  The app uses a custom bank format
`*.fmb`.  I really did not want to make yet another bank format, but I found
the others incomplete and awkward to extend transparently for the missing
bits.

The synth core has a tool `wopl_fmb.py` (in
`3rdpty/z29fmsynthcore001/tools`) to convert to/from `*.wopl` format native to
the well-known 'OPL3 Bank Editor' program.  That program can in turn convert
to/from pretty much everything else, so it's the Rosetta Stone to anything you
might have on-hand.  Additionally it can edit banks, and you can audition the
patches.  And... because the wire format I use here supersets the
"Nuke.YKT OPL3" format, you can live audition those patches within the
'OPL3 Bank Editor' to a Daisy running this app.  (You set it up through
Settings, Hardware OPL, Protocol.)  Then tweak as you like saving to `*.wopl`
and convert back to `*.fmb` with `wopl_fmb.py`.

`midisend.py` without a `--bank` option will use whatever bank is loaded.
The special bank of 'auto' will make the tool look for a `*.fmb` with the same
base name as the `*.mid` you are playing, and failing that will look for a
`default.fmb`, and use those.  So you can sidecar a custom bank to a midi
and save some rigmarole.

`oplsend.py` is doing direct register writes to the chip, so there is no
concept of banks or patches -- that format is complete with all acoustic
nuance.

## Reflections

The Daisy Seed 3 is over-provisioned for this app and you can run it on the
1 MiB version with oceans of RAM/ROM to spare, and a decent bit of CPU as well.

The app runs from RAM rather than QSPI.  Naively implemented, running from
QSPI takes a hit in some places and you can have dropouts.  It will be the
subject of further experiments to find the hot path and make most run in
QSPI with the hot path in RAM.

There's a couple more USB endpoints such that additionally providing USB MSC
should be doable for things like persistent banks, media, whatnot.

The console is undeveloped.  Mostly it was to see if I could expose two CDC
interfaces in a composite device.  But it could become a fully interactive
console for doing... stuff.

At certain point it's best to make a new project to explore other things rather
than cram them in here.


## Clone

This project uses libDaisy as a submodule (presently my fork, on its
`integration` branch, which has some fixes for which there are PRs not yet
merged), and libDaisy in turn has six submodules of its own (ST HAL, CMSIS,
CMSIS-DSP, CMSIS-Device, ST USB device library, googletest). TinyUSB is a
second submodule (`3rdpty/tinyusb`, at release 0.21.0), and the FM synth core
a third (`3rdpty/z29fmsynthcore001`). You need all of them:

```sh
git clone --recursive <this repo>
```

Already cloned without `--recursive`, or pulled a version that added a
submodule? Then its directory is empty and nothing builds. Fix with:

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

The FM core in `3rdpty/z29fmsynthcore001` is compiled as it stands, with its default
configuration (full OPL3); the `Makefile` lists the files it uses.

The application is built for the Daisy bootloader as `APP_TYPE = BOOT_SRAM`:
the bootloader copies it from QSPI flash into RAM and runs it there. Pass
`APP_TYPE=BOOT_QSPI` to `build.sh` to execute in place from QSPI instead.

### Optional: no bootloader

`./build.sh nobl` also makes `build/ds3usbaudiotoy-nobl.{elf,bin,hex}`: the
same image for the MCU's internal flash at `0x08000000`, with no Daisy
bootloader at all. At 146 KB the app does not fit the 128 KB internal flash
as it is, so the build packs it with **daisypack**: the image is stored
compressed (about 99 KB) and a small stub unpacks it into RAM at reset. The
app itself is unchanged.

daisypack is **not part of this repository**, and nothing else needs it: the
bootloader build above is the normal one. If you have it, put `daisypack.py`
with its `daisy-seed-*.dpb` bundle beside it in `local/bin/daisypack/`, or pass
`DAISYPACK=path/to/daisypack.py`. Without it, `./build.sh nobl` stops and says
so. The layout report is written to `build/ds3usbaudiotoy-nobl.pack.txt`.

Unpacking happens at reset, before the app sets the clocks (64 MHz). Measured
on the board, from the stub's first instruction to the app's:

| `PACK_METHOD` | image | unpack |
|---|---|---|
| `deflate` (the default) | 99,561 B | 91 ms |
| `lz4` | about 112.5 KB | 14 ms |

Both are with the L1 caches on during the load, which daisypack's stub does by
default. Without them (a daisypack bundle from before 2026-12-20), the times
are 299 ms and 92 ms; see `PACK_STUB_ADD` in the `Makefile`.

## Use

What the board is on USB is a build choice:

| | |
|---|---|
| `./build.sh` | [the composite device](#the-composite-device-the-default-build), on TinyUSB: both of the below at once |
| `./build.sh USB=midi` | the MIDI synth alone, on libDaisy's USB |
| `./build.sh USB=cdc` | the serial OPL3 device alone, on libDaisy's USB |

libDaisy's USB device is one class at a time, which is why the last two are
separate builds. They are described first, because the composite device is
the two of them together. All come out of the line outputs in stereo, and in
all the user LED blinks slowly while a host is connected and quickly while it
is sending.

### USB MIDI (`USB=midi`)

The board enumerates as a USB-MIDI device ("Daisy Seed Built In") and is a
General MIDI synth: it plays what arrives with its default instrument bank, or
with a bank (`.fmb`) sent to it over the same port. A sent bank is held in
RAM, so it lasts until it is replaced, released, or the power goes; then the
default is back. The default is built into the firmware from
`banks/default.fmb` (The Fat Man's four-operator set; see
[`banks/README.md`](banks/README.md) for its source and licence, and for how
to change it).
The bank format is bespoke; details are in the header comment of
`3rdpty/z29fmsynthcore001/fmmidi/fm_bank.h`. The core's
`tools/wopl_fmb.py` converts to and from WOPL banks, and `dump` shows what is in
one (see [its README](3rdpty/z29fmsynthcore001/tools/README.md)):

```sh
python 3rdpty/z29fmsynthcore001/tools/wopl_fmb.py to-fmb song.wopl song.fmb
python 3rdpty/z29fmsynthcore001/tools/wopl_fmb.py dump song.fmb
```

`tools/midisend.py` is a host-side test tool for it (it needs `mido`,
`python-rtmidi` and `pyserial`; `pip install -r tools/requirements.txt` gets
what all the tools need):

```sh
python tools/midisend.py identify
python tools/midisend.py status
python tools/midisend.py bank song.fmb
python tools/midisend.py play song.mid
python tools/midisend.py play --bank auto song.mid   # song.fmb beside it, if any
python tools/midisend.py release                     # back to the default bank
python tools/midisend.py set volume=-6 mono=0 swap=1 # output settings, below
```

`set` changes the board's whole-output settings: `volume` in dB (-74, which is
mute, to 6), `mono` (both outputs carry the mix) and `swap` (left and right
exchanged). Name any of them. They belong to the board, not to a song: they
stay through plays, banks and resets until power-off, and `status` shows them.
`tools/oplsend.py COM23 set ...` does the same on the serial build.

The synth plays across two OPL3 chips, for 36 two-operator voices or 12
four-operator ones; with a single chip, music on a four-operator bank runs out
of voices. `./build.sh SYNTH_CHIPS=1` (1 to 4) changes that.

Any other MIDI sender can play the board too; only banks and the two queries
need the tool, since they travel as System Exclusive messages of the FM core's
own (`3rdpty/z29fmsynthcore001/oplport`).

### USB serial (`USB=cdc`)

The board's USB-C port enumerates as a USB
serial (CDC) device, and the board is an OPL3 chip listening on it: register
writes arrive in the FM core's native OPL port protocol and come out of the
line outputs.

`tools/oplsend.py` is a host-side test tool for the port (it needs `pyserial`,
which is in `tools/requirements.txt`):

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

### The composite device (the default build)

`./build.sh` (or `./build.sh USB=all`) replaces libDaisy's USB device with
[TinyUSB](https://github.com/hathach/tinyusb), which can be several classes at
once. The host sees one device with

| Function | Interfaces | For |
|---|---|---|
| serial port 1 | 0, 1 | the OPL port: the OPL3 of the `USB=cdc` build |
| serial port 2 | 2, 3 | a console: a status line about the sound card |
| MIDI in/out | 4, 5 | the General MIDI synth of the `USB=midi` build |
| sound card | 6, 7, 8 | a loudspeaker: what the host plays comes out of the board; and a line input: the host records what goes into the board |

Both of the builds above are in it, unchanged and at the same time: the
OPL3 chip behind the serial port and the synth behind the MIDI port (with its
own chips) are separate, and are added together at the output, along with
what the host plays through the sound card. Everything said above about
either holds here, and the same tools drive them:

```sh
python tools/oplsend.py auto play song.dro     # or the OPL port's name, COM24
python tools/midisend.py play song.mid         # while that is still playing
```

`auto` finds the OPL port of this device for you (by its USB ID and interface
number) and prints which one it is.

What differs from the single builds:

- The MIDI port is called "Daisy Seed 3 USB Audio Toy", not "Daisy Seed
  Built In".
- The output settings (`set volume=...`) are the board's, so there is one set
  of them, whichever port it is set or read through.
- `status` on either port reports the cost of the whole audio block, the
  OPL port's chip and the synth's together (`cyc=`).
- A System Exclusive message can be any length. (libDaisy's MIDI receiver
  keeps the first 128 bytes, which is why `midisend.py` sends a bank in small
  pieces; it still does, so that it works with both builds.)
- Closing the serial port silences the OPL chip. The host drops the DTR line
  when the program that had the port closes it, and the board takes that to
  mean nobody is playing any more.

The LED blinks slowly once the host has configured the device and quickly
while either port is receiving.

On Windows the two serial ports are both called "USB Serial Device (COMn)" and
the COM numbers say nothing about which is which (here the console got the
lower one). The interface number does: in Device Manager the port's "Device
instance path" contains `MI_00` (OPL port) or `MI_02` (console), and pyserial
reports it as the last number of the port's `location` (`...:x.0`, `...:x.2`).
Or just ask: `oplsend.py COMn identify` is answered by the OPL port and times
out on the console.

**The sound card.** The host sees a loudspeaker called "Daisy Seed 3 USB
Audio Toy": 48 kHz, stereo, 16 bit, USB Audio Class 1, so it needs no driver.
Select it as the output device and whatever plays is mixed with the two
synths. The host's volume control and mute for the device are followed by the
board (0 to -60 dB); the board's own output settings (`set volume=...`) apply
on top, as they do to the synths.

The board's audio clock and the host's are two clocks, and they differ (here
by about 0.03 %). The board tells the host how fast to send (the "feedback"
endpoint of an asynchronous device), and keeps 4 ms of sound in hand to
absorb the unevenness; that is the latency it adds.

Any key sent to the console (serial port 2) is answered with one line, and
the same line is sent unasked when the host opens or closes the stream or
changes the volume or mute:

```
pcm: stream=1 play=1 fifo=768 lo=576 hi=776 starts=1 und=0 target=768 size=1568 missed=0 vol=0dB mute=0
```

`fifo`, `lo` and `hi` are how much sound is in hand, in bytes, now and at
least and at most since the last line; `und` counts the times it ran out
while the host was playing (a dropout), and `missed` the packets seen not to
arrive. Both should stay 0, or as good as: an hour of games in DOSBox-X here
ended with `missed=2 und=1`, both from the moment DOSBox-X was started.

If they climb while something is playing, look at what the board is plugged
into. On a port of the PC itself nothing was lost here in mid-stream, and
through a hub usually nothing either;
but one hub, with a low-speed device on another of its ports, lost packets in
bursts every few seconds (the same hub without that device was fine, and so
was another hub with it). The firmware cannot make that good;
`src/usb/usb_dev.c` says what was measured.

The other direction is a recording device, on Windows "Line (Daisy Seed 3 USB
Audio Toy)", in the same format: what goes into the board's audio input, as
it comes, with nothing of the synths or of playback mixed in. It has no
controls on the board (Windows gives it a level slider of its own). The two
directions are independent. The console's second line is about it:

```
rec: stream=1 fifo=596 lo=192 hi=780 over=0 empty=6 size=1568 peak=1079
```

`fifo`, `lo` and `hi` as above; `over` counts blocks dropped because the host
was not taking them, `empty` packets sent with nothing in them (two at every
start of a stream; more than that in mid-stream is a gap in the recording),
and `peak` is the largest sample sent since the last line, 32767 being full
scale. With the board's output cabled to its input, a tone played to the
loudspeaker came back on the line input a little under 1 dB down, the right
way up and on the right channels, and unbroken over a minute.

**How it is put together.** The USB side is all in `src/usb`, written to be
read; `src/main_all.cpp` is where the ports meet the two synths:

| File | |
|---|---|
| `tusb_config.h` | how TinyUSB is compiled: which classes, how many, buffer sizes |
| `usb_descriptors.c` | what the device tells the host: the interface and endpoint table, IDs, names |
| `usb_dev.c` | the board: pins, clock, interrupt, start-up |
| `usb_audio.c` | the sound card: the host's requests (volume, mute, start, stop) and the samples for the audio interrupt |

The `Makefile` compiles TinyUSB's sources (eight files) into the application;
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

**Once per board:** `./flash.sh boot` writes the Daisy bootloader to the MCU's
internal flash: `3rdpty/bootloader/daisyboot2-intdfu-2000ms.hex`, a
reimplementation meant to behave the same as the stock one.
`./flash.sh boot v6_4` writes
`3rdpty/bootloader/dsy_bootloader_v6_4-intdfu-2000ms.hex` instead: the stock
bootloader plus some stability fixes, and the one to use when you want fewer
variables while debugging. See `3rdpty/bootloader/README.md`. The stock one that libDaisy ships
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

**The no-bootloader image** (`./build.sh nobl`, above) goes to internal flash
at `0x08000000`, where it **replaces the Daisy bootloader**. After that, the two
routes above write QSPI but nothing starts what they write. `./flash.sh boot`
puts the bootloader back.

- `./flash.sh nobl` -- over SWD. Internal flash needs no external loader.
- `./flash.sh nobl dfu` -- over USB-C, through the STM32's own ROM DFU
  bootloader, which is always there. Enter it by hand: hold BOOT, tap RESET,
  release BOOT, then run this (it waits up to 30 s). No ST-LINK needed. dfu-util
reports an error when the board leaves DFU after the write; that is expected,
and the script ignores it once the download itself succeeded. The ROM
  DFU has the same USB ID as the Daisy bootloader; the script checks for the
  ROM's "Option Bytes" alt setting so that it never aims this write at the
  Daisy bootloader.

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
| `banks/` | the MIDI synth's default instrument bank, built into the firmware |
| `Makefile` | thin wrapper over `3rdpty/libDaisy/core/Makefile` |
| `build.sh` | build in the `ds3-arm` Docker image |
| `flash.sh` | flash the bootloader or the application from the host |
| `debug/openocd.cfg` | OpenOCD configuration for Seed 3 over ST-LINK SWD |
| `tools/docker/` | toolchain image definition |
| `3rdpty/libDaisy` | submodule, pinned |
| `3rdpty/tinyusb` | submodule, pinned to release 0.21.0 |
| `3rdpty/bootloader/` | the Daisy bootloader build that `./flash.sh boot` writes |
| `3rdpty/z29fmsynthcore001` | submodule, pinned: the FM synth core (OPL2/OPL3 chip, DRO and MIDI players, OPL port protocol) and its bank tool |
| `tools/oplsend.py` | host-side test tool for the OPL port: play, set, query |
| `tools/midisend.py` | host-side test tool for the MIDI port: play, send banks, query |
| `tools/board.py` | what those two add to the core's tools of the same names: this board's output settings |
| `local/` | machine-local, gitignored: host tool binaries, datasheets, notes |

## License

MIT; see `LICENSE`. The libDaisy submodule and its own submodules carry their
own licenses.
