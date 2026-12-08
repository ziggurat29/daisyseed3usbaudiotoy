# fmopl -- the OPL chip core

A register-level software OPL2 (YM3812) and, build-gated, OPL3 (YMF262). You
write chip registers into it exactly as a period AdLib driver would, and ask it
for signed 16-bit frames at your own sample rate; it renders directly at that
rate rather than at the chip's 49716 Hz. The result is "OPL-like" rather than
bit-exact: pitches, envelope times and LFO rates follow the chip, and the
behaviour was checked against the YM3812 manual and Nuked-OPL3 (used as a
reference only -- no code taken).

This is the bottom of the stack. It knows nothing about MIDI, nothing about
files, nothing about instruments. Everything else in this tree that makes sound
makes it through this.

## Files

| file | purpose |
| --- | --- |
| `fm_opl.[ch]` | the chip: 512-byte register file, 9 or 18 two-operator channels, rhythm mode, OPL3 4-operator pairs and panning, the per-sample render loop, the optional output DC blocker |
| `fm_env.[ch]` | one operator's envelope generator: OPL rate and level units, key on/off, key-scaled rates, with the per-sample advance inline in the header |
| `fm_op.[ch]` | the shared pieces: the phase accumulator and sine lookup constants `fm_opl.c` uses, plus a self-contained single-operator API (`fm_op_t`, `fm_op_step`, `fm_phase_inc`) that the chip core does not itself use |
| `fm_tables.[ch]` | the sine and exponent tables, and the `FM_OPT_*` switches that choose their layout |

`fm_tables.c` is **generated** (by `gen_tables.py`, which is not in this tree) --
do not edit it by hand.

`fm_op.[ch]` is the smallest thing here that makes a tone, and that is what it
is for: driving a single operator
through it is the cheapest way to see whether the fixed-point phase and
attenuation maths are right before any of the chip's register decoding is
involved.

## Depends on exactly this

- `<stdint.h>`, `<stdbool.h>`, `<string.h>` (`memset` in `fm_opl.c`). Nothing
  else from the C library -- no `malloc`, no floating point, no `stdio`.
- No other group in this repo. `fmopl` is the leaf.
- No HAL, no RTOS, no board header. The caller owns the `fm_opl_t`, the sample
  rate and the output buffer.

Build-time configuration, all `#define`s with defaults in the headers, all
overridable from the build:

| macro | default | effect |
| --- | --- | --- |
| `FM_OPL3` | 1 | second register bank (`0x100`-`0x1FF`), 18 channels, waveforms 4-7, 4-operator pairs, panning, stereo output. `0` is bit-for-bit the OPL2-only core |
| `FM_DC_BLOCK` | 1 | compile in the output DC blocker (still off at run time until `fm_opl_dc_block()` switches it on). `0` leaves it out of the image |
| `FM_OPT_REGS` | 1 | the per-sample loop's low-register-pressure table layout. Bit-identical output; about -6% cycles measured on the F103, no flash cost |
| `FM_OPT_LIN` | 1 | linear amplitude path (linear sine times an interpolated gain) in place of the log-domain add and exp lookup. **Not** bit-identical -- the rounding differs -- but about -7% cycles on the F103. Requires `FM_OPT_REGS=1` |
| `FM_BLOCK_MAX` | 128 | largest block `fm_opl_render()` accepts; it also sizes two `int32_t` scratch arrays inside `fm_opl_t` |
| `FM_EG_SUB` | 8 | samples between envelope updates (interpolated across the sub-block) |
| `FM_MIX_SHIFT` | 2 | mix headroom: one full-level channel lands at -12 dBFS |
| `FM_SAW_SLOPE` | 6 | waveform 7's attenuation ramp, in 1/256-octave units per phase step |

`FM_OPT_REGS` and `FM_OPT_LIN` also appear in `fm_tables.h`, because they
change which tables are generated; change them and regenerate `fm_tables.c`.

## Integration contract

1. The caller owns an `fm_opl_t`. It is a plain struct -- no allocation, no
   init hook, nothing registered anywhere. Put it in static storage or on a
   task's stack as you like.
2. `fm_opl_init(&o, fs_q8)` with the sample rate in Q8 Hz (`Hz * 256`, so
   `32000u << 8`, or `9000000` for the F103's 35156.25 Hz PWM rate). Sample
   rate is a run-time value the board supplies; nothing here assumes one.
3. Write registers with `fm_opl_write(&o, reg, val)`. The address is 9 bits:
   `0x000`-`0x0FF` is the first bank, `0x100`-`0x1FF` the second. An address
   this build has no bank for is ignored rather than refused.
4. The caller supplies the clock by asking for frames:
   `fm_opl_render(&o, buf, n)` with `n <= FM_BLOCK_MAX` writes `n` mono
   `int16_t` samples, or `2n` interleaved left/right samples once
   `fm_opl_stereo(&o, true)` is set (OPL3 builds only). There is no internal
   timer, no callback, no thread. Time advances exactly as fast as you ask for
   frames.
5. Not thread safe, and single-threaded by design: one task writes registers
   and renders. If events arrive on another task, queue them.

Everything else is query or housekeeping on the same struct:
`fm_opl_reg()` reads back the last value written, `fm_opl_sounding()` says
whether a channel is still audible, `fm_opl_silence()` and
`fm_opl_cut_released()` cut envelopes, `fm_opl_freq_to_fnum()` converts a Q8 Hz
frequency into a block and F-number.

## Measured code size

Host x86-64, gcc 13.3, `-Os`, `-DFM_OPT_REGS=1 -DFM_OPT_LIN=1`, per
translation unit (`size`, text in bytes; data and bss are 0 for every unit
here). These are indicative of relative weight, not ARM truth.

| translation unit | `FM_OPL3=1` | `FM_OPL3=0` |
| --- | --- | --- |
| `fm_opl.c` | 16802 | 6258 |
| `fm_tables.c` | 1056 | 1056 |
| `fm_env.c` | 553 | 553 |
| `fm_op.c` | 103 | 103 |
| total | 18514 | 7970 |

`fm_tables.c` is almost entirely table: 1024 bytes of `const` arrays, the same
on any target. The OPL3 build of `fm_opl.c` costs roughly 10 KiB over OPL2,
which is why `FM_OPL3` is a gate and not simply always on.

RAM is one `fm_opl_t` per chip. On the host that is 4328 bytes with OPL3 and
2180 without; on a 32-bit target it is smaller, but the dominant part is
architecture-independent -- `reg[512]`, and the `FM_BLOCK_MAX`-sized `int32_t`
scratch arrays (two of them, plus two more for OPL3 panning). Lowering
`FM_BLOCK_MAX` is the lever if that matters.

## Building it standalone

One `-I` path, four `.c` files, nothing else:

```sh
gcc -Os -I fmopl -c fmopl/*.c
```
