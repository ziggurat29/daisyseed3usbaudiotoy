# fmmidi -- the General MIDI layer

Everything that turns MIDI into OPL register writes. A General-MIDI-style synth
front end (16 channels, programs, controllers, pitch bend, voice stealing, OPL
rhythm mode for channel 10), a byte-stream parser for live MIDI, a Standard
MIDI File player, and a small binary instrument-bank format so banks load at
run time instead of being compiled in.

This is the largest group and the one with the most parts, because General MIDI
is the part of the problem with the most convention in it. It sits on `fmopl`
for the chip and -- for the file player only -- on `fmplay`.

## Files

| file | purpose |
| --- | --- |
| `fm_synth.[ch]` | the synth: channel state, voice allocation and stealing, note-to-register translation, rhythm mode, vibrato, pan; also `fm_bank_t` and `fm_bank_instr()` |
| `fm_midi.[ch]` | MIDI byte-stream parser: running status, realtime bytes anywhere, SysEx (a GM System On resets the synth), and USB-MIDI 1.0 event packets |
| `fm_smf.[ch]` | Standard MIDI File player: formats 0, 1 and 2, tempo changes, PPQ and SMPTE division, optional looping (CC111 / EMIDI CC116-117) |
| `fm_bank.[ch]` | the `"FMBK"` bank file format: whole-image load, incremental load for a bank arriving in pieces, and the "which bank does this song want" path rule |
| `fm_patch.h` | the 11-byte OPL 2-operator patch in SBI register order (`fm_patch_t`), and the built-in patch table's declaration (`fm_instr_t` itself is in `fm_synth.h`) |
| `fm_patches.c` | 10 built-in test patches, hand-made for this project (no third-party data) |
| `fm_evsynth.[ch]` | the synth packaged as an `fm_ev_sink_t` for `fmplay`'s player: the one place in the tree where the player and the synth meet |

## Why `fm_patch.h` and `fm_patches.c` are here and not in `fmopl`

This is the placement that surprises people, so here is the measurement rather
than the argument.

A patch looks like chip data: eleven bytes, each one an OPL register value. But
the OPL core is driven at the register level and never reads a patch --
`fm_opl.c` does not include `fm_patch.h`. The only files that include it are
`fm_synth.h` (and so, transitively, `fm_bank.h` and `fm_midi.h`) and
`fm_patches.c` itself. A patch is not something the chip understands; it is
something the *MIDI* layer uses to decide which registers to write when a
note-on arrives. The notion of "an instrument" belongs to General MIDI, not to
a YM3812.

Put them in `fmopl` and every consumer of the chip core -- including one that
only replays register captures -- pays for the patch table and for whatever
grows around it. Which is not hypothetical: `fm_evplay.c` used to call
`fm_synth_*` unconditionally, so a DRO-only build linked this whole group at a
measured cost of **+11833 bytes of text and +240 bytes of data**, all dead. The
240 bytes of data are `fm_patches.c`'s table exactly. `fmplay`'s
`fm_ev_sink_t` is what removed that edge, and keeping the patch types on this
side of the boundary is what keeps it removed.

## Depends on exactly this

- `<stdint.h>`, `<stdbool.h>`, `<string.h>` (`memset`, `memcpy`, `memcmp`, and
  `strlen` in `fm_bank_song_path()`, which works on paths). No `stdio`, no
  `malloc`, no floating point.
- `fmopl`, for every file in the group.
- `fmplay`, for **two files only**: `fm_smf.c` (byte sources and the event
  player) and `fm_evsynth.c` (the sink type). Measured: with only
  `-I fw/core/fmmidi -I fw/core/fmopl`, `fm_synth.c`, `fm_bank.c`, `fm_midi.c`
  and `fm_patches.c` all compile, and `fm_smf.c` and `fm_evsynth.c` are the
  only two that fail (on `fm_src.h` and `fm_evplay.h`).
- No `fmdro`. The two players do not know about each other.
- No HAL, no RTOS, no board header, no file system.

So a consumer that wants live MIDI and nothing else can take `fm_patches.c`,
`fm_synth.c`, `fm_midi.c` and `fm_bank.c` on top of `fmopl`, and skip `fmplay`,
`fm_smf` and `fm_evsynth` entirely. `fm_bank.c` is on the live side because a
bank arrives over a port or a console command as much as from a file; drop it
too and the remaining three still link (measured). That subset is the gated
probe `tests/modules/p_fmmidi.c`, built with no `fmplay` include path at all,
so it stays true.

Build-time configuration:

| macro | default | effect |
| --- | --- | --- |
| `FM_SMF_MAX_TRACKS` | 16 | tracks `fm_smf.c` will merge. It costs a `fm_smf_trk_t` **and** an `FM_WIN_SIZE` window each, so this is the main lever on `fm_smf_t`'s size. A file with more tracks is refused (`FM_SMF_E_TRACKS`) rather than truncated |
| `FM_MOD_DEPTH_Q8` | 128 | vibrato depth at CC1 = 127, in Q8 semitones (so +/- 0.5 semitone) |
| `FM_MOD_RATE_HZ_Q8` | 1408 | vibrato rate in Q8 Hz (5.5 Hz) |

`FM_VOICES` is `FM_OPL_CHANNELS` and follows `FM_OPL3`: it is not an
independent knob. `FM_CHANNELS` (16), `FM_DRUM_CHAN` (9), `FM_PERC_FIRST` (35)
and `FM_PERC_COUNT` (47) are General MIDI facts, not configuration.

## Integration contract

All structs are the caller's. Nothing here allocates, registers a callback with
anything, or starts a thread.

**Live MIDI** (a serial or USB-MIDI stream), the smallest useful integration:

```c
fm_synth_t s;
fm_midi_in_t in;

fm_synth_init(&s, fs_q8);        /* sample rate in Q8 Hz: Hz * 256 */
fm_midi_in_init(&in);

/* on the task that owns the synth: */
fm_midi_in_byte(&in, &s, b);     /* or fm_midi_in_usb(&in, &s, pkt) */
fm_synth_render(&s, buf, n);     /* n <= FM_BLOCK_MAX frames */
```

Messages that arrive whole (USB-MIDI, SMF events) can skip the parser and go
straight to `fm_synth_midi(&s, status, d1, d2)`.

**A `.mid` file**:

```c
fm_synth_t s;
fm_smf_t m;

fm_synth_init(&s, fs_q8);
rc = fm_smf_open(&m, image, image_len, fs_q8);   /* or fm_smf_open_src() */
fm_smf_loop(&m, -1);                             /* optional: loop forever */
while (!fm_smf_done(&m))
        fm_smf_render(&m, &s, buf, n);           /* n frames, any count */
```

`fm_smf_render()` is `fm_evplay_render()` with `fm_evsynth_sink(&s)` and
`&s->opl` -- the chip the synth plays (its first, if it has several), so a
capture's raw register writes and the synth's own land on the same chip. If
you drive `fm_evplay_render()` yourself, do the same.

**More than one chip**: `-DFM_SYNTH_CHIPS=2` (for the whole build, like
`FM_BANK_SLOTS_MAX`: `fm_synth_t`'s layout depends on it) plays MIDI across
two chips, twice the voices (12 4-op or 36 2-op on OPL3). A note takes a free
voice on any chip before anything is stolen; a steal picks across all of
them. `s->opl` stays chip 0 (register streams, rhythm mode); the others are
the synth's alone, reached with `fm_synth_chip(&s, k)`. Their outputs are
summed with saturation, so dense music clips sooner than on one chip. Set
what all chips must agree on through the synth, not `s->opl`:

```c
fm_synth_stereo(&s, true);          /* not fm_opl_stereo(&s->opl, ...) */
fm_synth_dc_block(&s, true);
if (fm_synth_out_ch(&s) == 2) ...   /* what fm_synth_render() produces */
fm_synth_chips_reset(&s);           /* every chip fresh, not fm_opl_init(&s->opl) */
```

These work the same with one chip, so code written this way builds either
way.

**A bank**, if you want real instruments rather than the built-in test patches:

```c
static fm_bank_store_t st;
static fm_instr_t pool[FM_BANK_SLOTS_MAX];

rc = fm_bank_load(&st, pool, FM_BANK_SLOTS_MAX, bank_image, bank_len);
fm_bank_apply(&st, &s);          /* fm_synth_bank() + the drum mode its flags ask for */
```

`fm_bank_begin()` / `fm_bank_feed()` / `fm_bank_end()` are the same load with
the image arriving in pieces of any size, so nothing needs room for the whole
file; `fm_bank_load()` is literally that path fed in one piece, so the two can
never disagree. Between `begin` and a successful `end` the store is half-built:
call `fm_synth_bank(&s, NULL)` first. To let go of a bank whose memory is about
to be rewritten, `fm_synth_unbank()` -- detaching alone is not enough, because
a sounding voice keeps reading its patch.

Rules that hold across the group:

- **The caller supplies the clock by asking for frames.** No timers, no
  callbacks into the caller, no threads. `fm_synth_render()` takes up to
  `FM_BLOCK_MAX`; `fm_smf_render()` takes any count and chops it up itself.
- **Output is `int16_t`**, `n` mono samples or `2n` interleaved left/right
  frames once `fm_synth_stereo()` is on (OPL3 builds).
- **Bytes arrive through `fm_src_t`** for `fm_smf`: an in-memory image, or a
  `read(off, buf, n)` callback plus one `fm_win_t` per track.
  `fw/core/vfs/vfs_src.c` is the adapter to copy. A source handed to
  `fm_smf_open_src()` must stay valid while the song plays.
- **Timing is frames and remainders.** `fm_smf_t` carries the
  microsecond-per-tick and tick-to-frame remainders as 64-bit values, so tempo
  changes and long songs do not drift.
- **Not thread safe, by design.** One task owns the synth; queue events to it
  from anywhere else.

Reference integrations, all worth reading before inventing your own:
`host/mid_render.c` (open a `.mid`, optionally load its bank, render to WAV),
`host/render_patches.c` (the built-in patches, no file involved),
`fw/app/synth_task.c` (live MIDI, the file player and a bank arriving over a
port, all on one FreeRTOS task).

## Measured code size

Host x86-64, gcc 13.3, `-Os`, per translation unit (`size`, text in bytes).
Indicative of relative weight, not ARM truth; there is no `make` target for
them -- `fw/core/README.md` gives the command.

| translation unit | `FM_OPL3=1` | `FM_OPL3=0` |
| --- | --- | --- |
| `fm_synth.c` | 9773 | 8105 |
| `fm_smf.c` | 3275 | 3275 |
| `fm_bank.c` | 1841 | 1841 |
| `fm_midi.c` | 582 | 582 |
| `fm_evsynth.c` | 261 | 261 |
| `fm_patches.c` | 94 (+240 data) | 94 (+240 data) |
| total | 15826 (+240 data) | 14158 (+240 data) |

Every other unit has zero data and zero bss; `fm_patches.c`'s 240 bytes of
data are the built-in patch table, and are the figure to watch if you are
checking whether a build is dragging this group in by accident.

RAM, host figures: `fm_synth_t` 5456 bytes with OPL3 (3024 without), of which
the embedded `fm_opl_t` is most; with `FM_SYNTH_CHIPS=2`, 10872 (6000): a
second `fm_opl_t`, its voices, and a block buffer to sum it from; `fm_smf_t` 2848 bytes, dominated by
`FM_SMF_MAX_TRACKS` windows; `fm_bank_store_t` 400 bytes with OPL3 (224
without) plus a caller-sized pool of 14-byte `fm_instr_t` entries, up to
`FM_BANK_SLOTS_MAX`.

`FM_BANK_SLOTS_MAX` (a `-D` for the whole build: `fm_bank_t`'s layout
depends on it) is the most pool entries a load uses. A bank has at most
`FM_BANK_MAX` = 175 instruments, and a 4-op one takes two entries, so the
default is 350 with OPL3 (any bank fits, 4,900 bytes of pool) and 175
without (no 4-op entries). Set to 255 or less, the bank's index is one byte
per instrument rather than two: `-DFM_BANK_SLOTS_MAX=175` on an OPL3 build
keeps the smaller index and a 2,450-byte pool, which fits every 2-op bank but
only half of one that is 4-op throughout (`FM_BANK_E_FULL`).

## Building it standalone

```sh
gcc -Os -I fw/core/fmmidi -I fw/core/fmopl -I fw/core/fmplay \
    -c fw/core/fmmidi/*.c
```

`tests/modules/` holds **two** link probes for this group, because the group
has two consumers that should not pay for each other:

- `p_fmmidi.c` -- the live side (`fm_patches.c`, `fm_synth.c`, `fm_midi.c`,
  `fm_bank.c`) over `fmopl` alone, with no `fmplay` include path. This is what
  keeps "you can have the synth without the file player" from being an
  aspiration.
- `p_fmsmf.c` -- the file player (`fm_patches.c`, `fm_synth.c`,
  `fm_evsynth.c`, `fm_smf.c`) over `fmplay` and `fmopl`, with no `fm_midi.c`
  and no `fmdro`. A song arrives as events already parsed out of the file, not
  as bytes off a cable, so the wire parser is not needed.

`make -C host modules` builds both. They are link probes: built, never run, and
no coverage of behaviour -- `tests/test_synth.c` is that.
