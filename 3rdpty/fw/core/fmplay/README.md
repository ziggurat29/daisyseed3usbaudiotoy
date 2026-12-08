# fmplay -- byte sources and the timed-event player

Two small pieces that every file player in this tree is built on, and neither
of which knows about any particular file format.

`fm_src.h` is how bytes get in: either an image already in memory, or any
storage at all behind one `read(off, buf, n)` callback, read through a small
window. `fm_evplay.h` is the clock: a player hands it events, each carrying the
number of frames to wait before it, and it applies them sample-accurately
between rendered chunks of the OPL chip.

Nothing here parses anything. `fmdro` and `fmmidi` are the parsers; this is
what they both stand on.

## Files

| file | purpose |
| --- | --- |
| `fm_src.[ch]` | `fm_src_t`, a byte source (memory image or `read` callback), and `fm_win_t`, the small refilling window a streaming reader uses |
| `fm_evplay.[ch]` | `fm_ev_t` timed events, `fm_ev_sink_t` (where non-register events go), and `fm_evplay_render()` / `fm_evplay_skip()` |

## Depends on exactly this

- `<stdint.h>`, `<stdbool.h>`, `<string.h>` (`memcpy`/`memset`).
- `fmopl`, for `fm_opl_write()`, `fm_opl_render()`, `fm_opl_cut_released()` and
  `fm_opl_out_ch()`. That is the only in-tree dependency, and it is the whole
  of it.
- No HAL, no RTOS, no board header, no file system, no `stdio`. The caller
  owns the structs and supplies the clock.

Build-time configuration:

| macro | default | effect |
| --- | --- | --- |
| `FM_WIN_SIZE` | 128 | bytes per `fm_win_t`. A streaming player holds one window per concurrently-read region (`fm_smf_t` has one per track), so this is the lever on their RAM |

`FM_BLOCK_MAX` (from `fmopl`) also matters here: `fm_evplay_render()` accepts
any `n` and chops it into blocks of at most `FM_BLOCK_MAX` itself, so callers
are not limited by the chip's block size.

## Why `fm_ev_sink_t` exists

This is the one design decision in the group that is worth explaining, because
it looks like indirection for its own sake and is not.

`fm_evplay.c` carries `FM_EV_MIDI`, `FM_EV_RESET` and `FM_EV_ALL_OFF` events,
but it does not know what a General MIDI message means. It used to: it called
`fm_synth_*` directly. That made the General MIDI layer a link-time dependency
of the player, and therefore of anything that used the player -- including a
build that only replays raw register captures and never touches a note-on.

Measured on such a build, the General MIDI layer it could not avoid linking was
**+11833 bytes of text and +240 bytes of data, all of it dead code**. (The 240
bytes are `fm_patches.c`'s built-in patch table exactly, which is the part of
that figure easiest to check.)

So the player now takes a caller-supplied `fm_ev_sink_t`: four function
pointers and a `ctx`. With no sink, events other than `FM_EV_OPL` are simply
ignored -- which is not a degraded mode but the correct behaviour for a
register capture, since a DRO contains nothing else. A `.mid` player supplies
`fm_evsynth_sink()` from `fmmidi` and gets the synth back. The edge the player
used to have now lives in `fmmidi/fm_evsynth.c`, on the side of the boundary
that already knows about both.

One deliberate asymmetry: a sink whose `render` is NULL means "render the chip
alone" (`fm_opl_render`), because that is what a capture wants and what a sink
with no audio path of its own can leave to the player. A sink that does render
must render the very chip the player was given, or the two will disagree about
the mix.

## Integration contract

Byte sources:

```c
fm_src_t src;
fm_src_mem(&src, image, image_len);     /* an image in memory: no window needed */
```

or, for storage:

```c
static int my_read(fm_src_t *s, uint32_t off, void *buf, uint32_t n);
src.len = file_size; src.mem = NULL; src.read = my_read;
```

`read` must deliver exactly `n` bytes or fail; it is never asked for bytes past
`len`. A non-zero return is reported to the player as a read error, which is
treated as the data ending there. Because the source struct is the first thing
a caller's own struct can embed, the callback can recover its context by
casting the `fm_src_t *` back.

The player:

```c
fm_evplay_t p;
fm_evplay_init(&p);
for (;;) {
        fm_evplay_render(&p, &opl, sink_or_NULL, my_pop, my_ctx, buf, n);
        /* hand buf to the board / write it to a file */
}
```

`my_pop` is a `fm_ev_pop_t`: fill in the next `fm_ev_t` and return true, or
return false if none is ready. Returning false is not an error and is not
waited for -- the synth keeps rendering, the event arrives late, and
`p.starved` counts the chunk. That is what makes the same player usable for a
file (whose next event is always ready) and for a queue being filled by another
task (whose next event may not be).

Timing is in frames throughout: `fm_ev_t.wait` is a frame count, and
`fm_evplay_render()` shortens its render block so that an event lands on the
exact frame. The sub-frame remainders live in the file players that produce the
events (`fm_smf.c` carries a tick-to-frame remainder, `fm_dro.c` a
millisecond-to-frame one), so nothing drifts over a long song.

`fm_evplay_skip()` is the same loop with no rendering: it applies events and
counts their waits up to a target frame, at most `max` per call so a caller
with a deadline can spread a long seek over several calls. Envelopes do not
move during a skip; on landing, release tails are cut.

## Measured code size

Host x86-64, gcc 13.3, `-Os`, per translation unit (`size`, text in bytes; data
and bss are 0 for both units). Indicative of relative weight, not ARM truth.

| translation unit | `FM_OPL3=1` | `FM_OPL3=0` |
| --- | --- | --- |
| `fm_src.c` | 300 | 300 |
| `fm_evplay.c` | 981 | 975 |
| total | 1281 | 1275 |

This group is small on purpose. RAM is `fm_evplay_t` (24 bytes on the host),
plus `FM_WIN_SIZE` bytes per window the caller keeps.

## Building it standalone

```sh
gcc -Os -I fmplay -I fmopl -c fmplay/*.c
```
