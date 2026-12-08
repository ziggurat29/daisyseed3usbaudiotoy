# fmdro -- the DOSBox register-capture player

A player for DOSBox `.DRO` v2.0 files. A DRO is a log of every OPL register
write a DOS game made, with millisecond timing; replaying it reproduces exactly
what the game told the chip, with no interpretation in between. That makes it
the most direct thing you can feed `fmopl`, and the best way to check the core
against a known-good rendering (DOSBox's own WAV capture).

One file, one struct, no instruments and no General MIDI: a DRO contains
register writes and delays and nothing else.

## Files

| file | purpose |
| --- | --- |
| `fm_dro.[ch]` | parse a DRO v2 header, turn the `(code, value)` pair stream into timed `FM_EV_OPL` events, and the `fm_dro_render()` wrapper that plays them on a chip |

That is the whole group. It is one translation unit because there is one thing
to do.

## Depends on exactly this

- `<stdint.h>`, `<stdbool.h>`, `<string.h>` (`memset`, `memcmp`).
- `fmplay` -- `fm_src_t` / `fm_win_t` to read the file, and `fm_evplay` for the
  timing and the render loop.
- `fmopl`, for the chip the events land on.
- Nothing else in this repo. In particular it does **not** depend on `fmmidi`,
  which is the reason the group exists separately (see below).
- No HAL, no RTOS, no board header, no file system, no `stdio`, no `malloc`.

Build-time configuration: none of its own. It inherits `FM_WIN_SIZE` from
`fmplay` (one `fm_win_t` lives in `fm_dro_t`, unused for a memory source) and
`FM_OPL3` / `FM_BLOCK_MAX` from `fmopl`.

## Why it never links the General MIDI layer

A DRO is register writes. It has no note-ons, no program changes, no GM reset
-- nothing that a General MIDI synth would be needed to interpret. So a build
that plays only DROs should not contain one.

It used to anyway, because `fm_evplay.c` called `fm_synth_*` unconditionally
for the event types a DRO never produces. Measured, that pulled **+11833 bytes
of text and +240 bytes of data** of pure dead code into a DRO-only build. The
fix was `fm_ev_sink_t` in `fmplay`: the player hands non-register events to a
caller-supplied sink instead of naming the synth.

`fm_dro_render()` therefore passes **no sink at all**. Events other than
`FM_EV_OPL` are ignored, which is not a compromise -- a capture contains none
of them. The whole `fmmidi` directory stays out of the link.

## Integration contract

The caller owns an `fm_dro_t` and an `fm_opl_t`; both are plain structs, no
allocation anywhere.

```c
fm_opl_t o;
fm_dro_t d;

fm_opl_init(&o, fs_q8);
rc = fm_dro_open(&d, image, image_len, fs_q8);   /* image in memory */
/* or: fm_dro_open_src(&d, &my_src, fs_q8);  -- any fm_src_t, streamed */
if (rc != FM_DRO_OK) ...                         /* FM_DRO_E_* */

while (!fm_dro_done(&d)) {
        fm_dro_render(&d, &o, buf, n);           /* n frames, any count */
        /* hand buf to the board / write it to a file */
}
```

- The sample rate is a run-time Q8 Hz value (`Hz * 256`) the caller supplies.
  DRO delays are in milliseconds; `fm_dro_t` carries the millisecond-to-frame
  remainder, so a long capture does not drift.
- `fm_dro_render()` takes any frame count and writes `n` mono `int16_t`
  samples, or `2n` interleaved if `fm_opl_stereo()` is on. The caller supplies
  the clock by asking for frames; there is no timer inside.
- A source passed to `fm_dro_open_src()` must stay valid for as long as the DRO
  plays. `fm_dro_open()` keeps its own `fm_src_t` (the `own` member) pointing at
  the caller's image, which must likewise stay put.
- After the end it keeps rendering the chip, so release tails are not cut off.
  `fm_dro_rewind()` goes back to the start; it does not reset the chip, so call
  `fm_opl_init()` too.
- `fm_dro_next()` / `fm_dro_pop()` are available if you want the event stream
  rather than the rendering -- for instance to forward it somewhere else, or to
  drive `fm_evplay_render()` yourself with a sink of your own.
- Single-threaded, like everything under it. One task opens, renders and
  rewinds.

Two things the caller should report rather than ignore:

- `fm_dro_chip_full(&d)` is false when the capture may write registers this
  build cannot play (an OPL3 capture on an `FM_OPL3=0` build). It still plays;
  second-bank writes are dropped and counted in `d.skipped`. `fm_dro_chip_name()`
  gives the capture's chip a name for the message.
- Dual-OPL2 captures (hardware byte 1) are **refused** with `FM_DRO_E_CHIP`.
  Their second chip is hard-panned and has neither NEW nor 4-operator mode, so
  playing one as an OPL3 would be wrong rather than approximate. OPL3 captures
  always open, because many never touch the second bank at all.

## Measured code size

Host x86-64, gcc 13.3, `-Os` (`size`, text in bytes; data and bss are 0).
Indicative of relative weight, not ARM truth.

| translation unit | `FM_OPL3=1` | `FM_OPL3=0` |
| --- | --- | --- |
| `fm_dro.c` | 1147 | 1142 |

RAM is one `fm_dro_t`: 360 bytes on the host, of which 128 are the format's
code-to-register map and 136 the `fm_win_t` (used only for a streamed source).
Plus the `fm_opl_t` underneath it, which dominates.

## Building it standalone

```sh
gcc -Os -I fmdro -I fmplay -I fmopl -c fmdro/fm_dro.c
```
