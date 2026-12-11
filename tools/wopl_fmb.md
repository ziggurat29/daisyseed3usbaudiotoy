# wopl_fmb.py: instrument banks on the host

Python, standard library only. It does not talk to a device: it reads and
writes bank files. (`midisend.py` is what sends one to the board.)

`wopl_fmb.py` is one file to copy anywhere: our `.fmb` bank image (FMBK,
`fmmidi/fm_bank.h`), WOPL banks (OPL3BankEditor, libADLMIDI), the converter
between the two, and a lint. It began in the FM core's originating project and
is this project's own copy now. The `fmmidi/` paths here and in the file are
under `3rdpty/fw/core`.

```sh
python wopl_fmb.py to-fmb  IN.wopl OUT.fmb [--chip=opl2|opl3] [--ref=ORIG.fmb]
python wopl_fmb.py to-wopl IN.fmb OUT.wopl [--name=NAME]
python wopl_fmb.py check   IN.wopl
```

WOPL is the gateway to the banks that already exist: OPL3BankEditor converts
most other formats to it. `wopl_fmb.py`'s own help and docstring say what does
and does not survive the trip.

`--ref` matters when a bank goes `.fmb` -> `.wopl` -> `.fmb` (edited in
OPL3BankEditor, say): a WOPL file has nowhere to keep four things of ours
(the chip byte, the melodic-drums flag, a patch's pan bits, the per-entry
flags), and `--ref=ORIG.fmb` puts them back from the bank it came from. With
it the round trip is exact; without it they are guessed.

It is a module as well, for a tool that wants only a part (nothing runs on
import): `parse_fmb` / `build_fmb`, `song_paths` (the bank a song asks for by
name), `read_wopl` / `write_wopl` / `parse_wopl` / `build_wopl`, `to_fmb` /
`to_wopl`. Its docstring has the examples.

## What must follow the C code

The file restates facts the core's C sources own. Change one side and the
other has to follow; nothing checks it automatically.

- the `.fmb` constants: those of `fmmidi/fm_bank.h`, `fm_patch.h` and
  `fm_synth.h` (header and entry sizes, kind and flag bits, `FM_PERC_FIRST`,
  `FM_PERC_COUNT`, `FM_BANK_MAX`).
- `song_paths`: the rule of `fm_bank_song_path` in `fmmidi/fm_bank.c`.
- `PERC_RHYTHM`: `s_perc_map` in `fmmidi/fm_synth.c`, one for one.
