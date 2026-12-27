# Instrument banks

`default.fmb` is the MIDI synth's default bank. The build copies it into the
firmware as it is (`src/default_bank.s`), and the synth plays it from power-on
until a host sends another bank, and again when the host releases that one.

To change the default, replace `default.fmb` and build. Any `.fmb` the synth
can load will do; try one first without rebuilding:

```sh
python tools/midisend.py play --bank other.fmb song.mid
```

## Where `default.fmb` comes from

It is The Fat Man's four-operator General MIDI set for the OPL3, by
K. Weston Phelan and George Alistair Sanger, under the MIT licence: see
`LICENSE-TheFatMan.txt`, which must stay with the bank.

The file was taken from [libADLMIDI](https://github.com/Wohlstand/libADLMIDI)
(`fm_banks/wopl_files/fatman-4op.wopl`, as of commit `117a2d7506ec`) and
converted with the FM core's tool (the core has the same file, as
`banks/fatman-4op.fmb`, and a smaller two-operator set beside it):

```sh
python 3rdpty/z29fmsynthcore001/tools/wopl_fmb.py to-fmb fatman-4op.wopl default.fmb
```

That is 175 instruments (128 programs and 47 drum notes), 174 of them
four-operator. Nothing audible is lost in the conversion; the tool's `check`
lists what the synth does not honour (key-on and key-off delays, here).

A `.wopl` file is what [OPL3 Bank Editor](https://github.com/Wohlstand/OPL3BankEditor)
edits, and `wopl_fmb.py to-wopl` goes the other way, so a bank can be taken
out, edited, auditioned and put back.
