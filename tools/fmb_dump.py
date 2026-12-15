"""Dump an .fmb instrument bank (FMBK, fw/core/fmmidi/fm_bank.h) as text.

    python fmb_dump.py BANK.fmb [--brief] [--raw]
                       [-p|--program LIST] [-d|--drum LIST]

The header first: version, chip, the melodic-drums flag (what channel 10
plays), the entry counts, and the pool entries the bank takes as the loader
counts them (a 4-op instrument takes two) against the pools the boards build
(FM_BANK_SLOTS_MAX: 350 on the F411, 175 on the F401 / F103). Then every
instrument with each operator's fields decoded, then the warnings: what the
loader or the synth will mask, ignore or refuse.

    --brief       one line per instrument instead of the operator tables
    --raw         also the patch bytes in hex, as they sit in the file
    -p LIST       only these programs (0..127, the program-change value; the
                  GM number printed beside each is that + 1)
    -d LIST       only these drum notes (35..81)
    LIST          numbers and ranges, e.g. 0-7,30,32; or 'all'

-p and -d narrow the listing only: the header and warnings cover the whole
bank. Given -p alone no drums are listed, and the other way round.

What it says is the loader's and the synth's view, not just the bytes: a
repeated program or drum note is shown as the one that wins (the later entry,
fm_bank.c put_entry), an OPL2 bank's pan bits and waveforms 4-7 as the loader
masks them, the 4-op algorithm and its carriers as fm_opl.c plays them, and
in a rhythm-mode bank each drum note's rhythm drum and the operators it uses
(fm_synth.c drum_patch).

Self-contained: the stdlib and the handful of constants the firmware headers
fix, nothing else. Reading and loading are one pass, as fm_bank_load is.
"""
import argparse
import os
import struct
import sys
from typing import NamedTuple

# ---- the file format (fm_bank.h) ----
FMB_MAGIC = b'FMBK'
FMB_HDR = 8			# v1 header
FMB_HDR2 = 12			# v2 header
FMB_ENTRY = 16			# 2-op entry
FMB_ENTRY4 = 27			# 4-op entry
F_MELODIC_DRUMS = 0x01		# header flags: channel 10 plays bank percussion
K_PERC, K_4OP = 0x01, 0x02	# entry kind bits
CHIP_OPL2, CHIP_OPL3 = 0, 2	# header chip byte

# ---- patches and instruments (fm_patch.h, fm_synth.h) ----
PATCH_BYTES = 11		# one 2-op patch, SBI order
FM_P_FBCNT = 10			# feedback / connection / pan byte within it
PAN_BITS = 0x30
FM_INSTR_CARRIER_LEVEL = 0x01	# level on the carrier alone, as game drivers do
FM_INSTR_4OP = 0x02		# the loader sets this one itself, from the entry kind
FLAG_NAMES = ((FM_INSTR_CARRIER_LEVEL, 'carrier-level'), (FM_INSTR_4OP, '4op(ignored)'))
PERC_FIRST = 35			# the GM drum-note window
PERC_COUNT = 47
FM_BANK_MAX = 128 + PERC_COUNT	# instruments in a bank, at most
# the boards' entry pools (FM_BANK_SLOTS_MAX, fw/boards/*/board.mk): the core's
# OPL3 default holds any bank, the RAM-short boards hold FM_BANK_MAX
BOARD_POOLS = (('F411', 2 * FM_BANK_MAX), ('F401 / F103', FM_BANK_MAX))

# rhythm-mode drum types, in the order of the chip's 0xBD bits
RM_NONE, RM_BASS_DRUM, RM_SNARE, RM_TOM_TOM, RM_CYMBAL, RM_HI_HAT = range(6)
RHYTHM = (None, 'bass drum', 'snare', 'tom', 'cymbal', 'hi-hat')
# GM percussion notes 35..81 -> rhythm-mode drum type, mirroring s_perc_map in
# fw/core/fmmidi/fm_synth.c one for one (its FM_DRUM_BD / SD / TOM / TC / HH
# and NO_DRUM, lettered N B S T C H below, in RM_* order). The tom pitches C
# carries are not here: an .fmb entry's fixed note serves instead. Note names
# are GM_DRUMS below, same window, same order.
PERC_RHYTHM = tuple('NBSTCH'.index(c) for c in (
    'BBSSSSTH'		# 35 bass drum .. 42 closed hi-hat
    'THTHTTCT'		# 43 high floor tom .. 50 high tom
    'CCCHCCCH'		# 51 ride cymbal 1 .. 58 vibraslap
    'CTTTTTTT'		# 59 ride cymbal 2 .. 66 low timbale
    'CCHHNNHH'		# 67 high agogo .. 74 long guiro
    'TTTNNCC'))		# 75 claves .. 81 open triangle
assert len(PERC_RHYTHM) == PERC_COUNT

# 0x20 bits 3:0 -> frequency multiplier (OPL2/OPL3 data sheet)
MULT = ('0.5', '1', '2', '3', '4', '5', '6', '7', '8', '9', '10', '10', '12', '12', '15', '15')
# 0x40 bits 7:6 -> key-scale level, dB per octave (1 and 2 are not in order:
# fm_opl.c s_ksl_shift)
KSL = ('0', '3', '1.5', '6')
# 0xE0 -> waveform (4-7 OPL3 only)
WAVE = ('sine', 'half-sine', 'abs-sine', 'pulse-sine', 'alt-sine', 'camel-sine', 'square',
        'log-saw')
# 4-op algorithm = (first channel's CNT << 1) | second's; which of op 1..4
# reach the output (bit 0 = op 1), as fm_opl.c s_4op_heard
ALG4 = (('FM-FM', '1>2>3>4', 0x8), ('FM-AM', '(1>2) + (3>4)', 0xA),
        ('AM-FM', '1 + (2>3>4)', 0x9), ('AM-AM', '1 + (2>3) + 4', 0xD))

GM_PROGRAMS = (
    'Acoustic Grand Piano', 'Bright Acoustic Piano', 'Electric Grand Piano', 'Honky-tonk Piano',
    'Electric Piano 1', 'Electric Piano 2', 'Harpsichord', 'Clavinet',
    'Celesta', 'Glockenspiel', 'Music Box', 'Vibraphone',
    'Marimba', 'Xylophone', 'Tubular Bells', 'Dulcimer',
    'Drawbar Organ', 'Percussive Organ', 'Rock Organ', 'Church Organ',
    'Reed Organ', 'Accordion', 'Harmonica', 'Tango Accordion',
    'Acoustic Guitar (nylon)', 'Acoustic Guitar (steel)', 'Electric Guitar (jazz)',
    'Electric Guitar (clean)', 'Electric Guitar (muted)', 'Overdriven Guitar',
    'Distortion Guitar', 'Guitar Harmonics',
    'Acoustic Bass', 'Electric Bass (finger)', 'Electric Bass (pick)', 'Fretless Bass',
    'Slap Bass 1', 'Slap Bass 2', 'Synth Bass 1', 'Synth Bass 2',
    'Violin', 'Viola', 'Cello', 'Contrabass',
    'Tremolo Strings', 'Pizzicato Strings', 'Orchestral Harp', 'Timpani',
    'String Ensemble 1', 'String Ensemble 2', 'Synth Strings 1', 'Synth Strings 2',
    'Choir Aahs', 'Voice Oohs', 'Synth Voice', 'Orchestra Hit',
    'Trumpet', 'Trombone', 'Tuba', 'Muted Trumpet',
    'French Horn', 'Brass Section', 'Synth Brass 1', 'Synth Brass 2',
    'Soprano Sax', 'Alto Sax', 'Tenor Sax', 'Baritone Sax',
    'Oboe', 'English Horn', 'Bassoon', 'Clarinet',
    'Piccolo', 'Flute', 'Recorder', 'Pan Flute',
    'Blown Bottle', 'Shakuhachi', 'Whistle', 'Ocarina',
    'Lead 1 (square)', 'Lead 2 (sawtooth)', 'Lead 3 (calliope)', 'Lead 4 (chiff)',
    'Lead 5 (charang)', 'Lead 6 (voice)', 'Lead 7 (fifths)', 'Lead 8 (bass + lead)',
    'Pad 1 (new age)', 'Pad 2 (warm)', 'Pad 3 (polysynth)', 'Pad 4 (choir)',
    'Pad 5 (bowed)', 'Pad 6 (metallic)', 'Pad 7 (halo)', 'Pad 8 (sweep)',
    'FX 1 (rain)', 'FX 2 (soundtrack)', 'FX 3 (crystal)', 'FX 4 (atmosphere)',
    'FX 5 (brightness)', 'FX 6 (goblins)', 'FX 7 (echoes)', 'FX 8 (sci-fi)',
    'Sitar', 'Banjo', 'Shamisen', 'Koto',
    'Kalimba', 'Bagpipe', 'Fiddle', 'Shanai',
    'Tinkle Bell', 'Agogo', 'Steel Drums', 'Woodblock',
    'Taiko Drum', 'Melodic Tom', 'Synth Drum', 'Reverse Cymbal',
    'Guitar Fret Noise', 'Breath Noise', 'Seashore', 'Bird Tweet',
    'Telephone Ring', 'Helicopter', 'Applause', 'Gunshot',
)
GM_DRUMS = (	# notes 35..81
    'Acoustic Bass Drum', 'Bass Drum 1', 'Side Stick', 'Acoustic Snare',
    'Hand Clap', 'Electric Snare', 'Low Floor Tom', 'Closed Hi-Hat',
    'High Floor Tom', 'Pedal Hi-Hat', 'Low Tom', 'Open Hi-Hat',
    'Low-Mid Tom', 'Hi-Mid Tom', 'Crash Cymbal 1', 'High Tom',
    'Ride Cymbal 1', 'Chinese Cymbal', 'Ride Bell', 'Tambourine',
    'Splash Cymbal', 'Cowbell', 'Crash Cymbal 2', 'Vibraslap',
    'Ride Cymbal 2', 'Hi Bongo', 'Low Bongo', 'Mute Hi Conga',
    'Open Hi Conga', 'Low Conga', 'High Timbale', 'Low Timbale',
    'High Agogo', 'Low Agogo', 'Cabasa', 'Maracas',
    'Short Whistle', 'Long Whistle', 'Short Guiro', 'Long Guiro',
    'Claves', 'Hi Wood Block', 'Low Wood Block', 'Mute Cuica',
    'Open Cuica', 'Mute Triangle', 'Open Triangle',
)
assert len(GM_PROGRAMS) == 128 and len(GM_DRUMS) == PERC_COUNT

NOTE_NAMES = ('C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B')


class Entry(NamedTuple):
    """one instrument as the loader holds it: the patch and fixed note already
    masked as fm_bank.c put_entry stores them, the file's own bytes beside"""
    perc: bool			# channel-10 percussion, so index is a drum note
    index: int			# GM program (melodic) or GM drum note (percussion)
    patch: bytes		# 11 bytes, or 22 for a 4-op pair (ops 1-2 then 3-4)
    transpose: int		# semitones, signed
    fixed: int			# fixed note, or 0 for none
    flags: int			# FM_INSTR_*
    raw: bytes			# patch as it sits in the file, before masking
    pos: int			# which entry of the file this was


class Bank(NamedTuple):
    """a whole bank as the loader sees it"""
    version: int
    flags: int			# header flags, F_MELODIC_DRUMS
    chip: int			# CHIP_OPL2 / CHIP_OPL3
    nbytes: int			# bytes the entries actually take
    live: dict			# {(perc, index): Entry}, the entries that won
    pool: int			# pool entries used, a 4-op instrument taking two
    warn: list			# what the loader or synth will mask, ignore, refuse


def note_name(n):
    """MIDI note -> e.g. 'C4' (60), the octave numbering where middle C is 4"""
    return f'{NOTE_NAMES[n % 12]}{n // 12 - 1}'


def perc_rhythm(note):
    """the rhythm drum type a GM drum note plays, RM_NONE outside the window"""
    if PERC_FIRST <= note < PERC_FIRST + PERC_COUNT:
        return PERC_RHYTHM[note - PERC_FIRST]
    return RM_NONE


def instr_name(perc, index):
    if perc:
        k = index - PERC_FIRST
        return GM_DRUMS[k] if 0 <= k < PERC_COUNT else '(not a GM drum note)'
    return GM_PROGRAMS[index] if index < 128 else '(not a GM program)'


def instr_label(perc, index):
    if perc:
        return f'drum {index:3d} {instr_name(perc, index)}'
    return f'prog {index:3d} (GM {index + 1:3d}) {instr_name(perc, index)}'


def parse_list(s, lo, hi):
    """'0-7,30' -> {0..7, 30}; 'all' -> lo..hi; ValueError on anything outside"""
    if s == 'all':
        return set(range(lo, hi + 1))
    out = set()
    for part in s.split(','):
        a, _, b = part.strip().partition('-')
        a = int(a)
        b = int(b) if b else a
        if not (lo <= a <= b <= hi):
            raise ValueError(f'{part!r} is not within {lo}..{hi}')
        out.update(range(a, b + 1))
    return out


def load(data):
    """an .fmb image -> the Bank the loader would build from it. Raises
    ValueError for what fm_bank_load refuses outright; anything it merely
    masks, ignores or plays oddly comes back as a warning."""
    if len(data) < FMB_HDR or data[:4] != FMB_MAGIC:
        raise ValueError('not an .fmb bank (bad magic)')
    version, flags = data[4], data[5]
    count = struct.unpack_from('<H', data, 6)[0]
    if version == 1:
        chip, at = CHIP_OPL2, FMB_HDR
    elif version == 2 and len(data) >= FMB_HDR2:
        chip, at = data[8], FMB_HDR2
    else:
        raise ValueError(f'.fmb version {version}: this code knows 1 and 2')
    if chip not in (CHIP_OPL2, CHIP_OPL3):
        raise ValueError(f'chip byte {chip} unknown (FM_BANK_E_CHIP)')
    opl3 = chip == CHIP_OPL3
    warn = []
    live, size, used = {}, {}, 0
    for pos in range(count):
        if at >= len(data):
            raise ValueError('.fmb truncated: fewer entries than the header says')
        kind = data[at]
        if kind & ~(K_PERC | K_4OP):
            raise ValueError(f'.fmb entry kind {kind:#04x} unknown')
        four = bool(kind & K_4OP)
        elen = FMB_ENTRY4 if four else FMB_ENTRY
        if len(data) - at < elen:
            raise ValueError('.fmb truncated inside an entry')
        e, at = data[at:at + elen], at + elen
        perc, index = bool(kind & K_PERC), e[1]
        r = bytes(e[2:elen - 3])
        transpose = struct.unpack_from('b', e, elen - 3)[0]
        fixed, eflags = e[elen - 2], e[elen - 1]
        label = instr_label(perc, index)

        if four and not opl3:	# fm_bank_entry_len: no 4-op entry in an OPL2 bank
            raise ValueError(f'entry {pos}: a 4-op entry in an OPL2 bank (FM_BANK_E_ENTRY)')
        if (perc and not PERC_FIRST <= index < PERC_FIRST + PERC_COUNT) or \
                (not perc and index >= 128):
            raise ValueError(f'entry {pos}: {"drum note" if perc else "program"} {index} '
                             'is out of range (FM_BANK_E_ENTRY)')
        key = (perc, index)
        need = 2 if four else 1
        if key in live:
            warn.append(f'{label}: entry {pos} replaces entry {live[key].pos}'
                        + ('' if size[key] == need else
                           f' at another size: its {size[key]} pool entr'
                           f'{"y stays" if size[key] == 1 else "ies stay"} allocated, unused'))
        # put_entry: a repeat of the same size reuses its slots, else fresh ones
        if key not in live or size[key] != need:
            used += need
        size[key] = need
        m = bytearray(r)
        if not opl3:	# put_patch: an OPL2 bank loses what only OPL3 has
            for i in range(0, len(m), PATCH_BYTES):
                m[i + FM_P_FBCNT] &= 0x0F
                m[i + 8] &= 0x03
                m[i + 9] &= 0x03
            if bytes(m) != r:
                warn.append(f'{label}: OPL2 bank, the loader masks its '
                            'OPL3-only bits (pan, waveforms 4-7)')
        if fixed & 0x80:
            warn.append(f'{label}: fixed note byte {fixed:#04x}, bit 7 '
                        f'masked off on load -> {fixed & 0x7F}')
        if eflags & ~(FM_INSTR_CARRIER_LEVEL | FM_INSTR_4OP):
            warn.append(f'{label}: entry flags {eflags:#04x} has bits nothing reads')
        if four:
            fb34 = r[PATCH_BYTES + FM_P_FBCNT]
            if fb34 & PAN_BITS:
                warn.append(f'{label}: operators 3-4 carry pan bits; '
                            'a 4-op pair takes its pan from operators 1-2 only')
            if fb34 & 0x0E:
                warn.append(f'{label}: operators 3-4 carry feedback '
                            f'{(fb34 >> 1) & 7}; 4-op feedback is operator 1\'s only')
        live[key] = Entry(perc, index, bytes(m), transpose, fixed & 0x7F, eflags, r, pos)
    if at < len(data):
        warn.append(f'{len(data) - at} byte(s) after the last entry, ignored')
    if not flags & F_MELODIC_DRUMS:
        for (perc, index) in sorted(live):
            if perc and perc_rhythm(index) == RM_NONE:
                warn.append(f'{instr_label(perc, index)}: rhythm-mode bank, and this note has '
                            'no rhythm drum: it plays nothing')
    if flags & ~F_MELODIC_DRUMS:
        warn.append(f'header flags {flags:#04x} has bits nothing reads')
    return Bank(version, flags, chip, at, live, used, warn)


def pan_text(fbcnt):
    return {0: 'CC10', 0x10: 'left', 0x20: 'right', 0x30: 'centre'}[fbcnt & PAN_BITS]


def rhythm_of(flags, e):
    """the rhythm drum an entry plays in a rhythm-mode bank, or None"""
    if not e.perc or flags & F_MELODIC_DRUMS:
        return None
    return perc_rhythm(e.index)


def describe(chip, flags, e):
    """(headline facts, [(operator number, role, its offset in the patch)])"""
    four = len(e.patch) > PATCH_BYTES
    facts = []
    if four:
        a = ((e.patch[FM_P_FBCNT] & 1) << 1) | (e.patch[PATCH_BYTES + FM_P_FBCNT] & 1)
        name, shape, heard = ALG4[a]
        facts.append(f'4-op {name} {shape}')
        roles = ['car' if heard >> j & 1 else 'mod' for j in range(4)]
    else:
        add = e.patch[FM_P_FBCNT] & 1
        facts.append('2-op ' + ('AM 1 + 2' if add else 'FM 1>2'))
        roles = ['car' if add else 'mod', 'car']
    rd = rhythm_of(flags, e)
    if rd is not None:
        if rd == RM_NONE:
            facts.append('rhythm mode: no drum, silent')
            roles = ['-'] * len(roles)
        elif rd == RM_BASS_DRUM:
            facts.append('rhythm mode: bass drum, operators 1-2')
            roles = roles[:2] + ['-'] * (len(roles) - 2)
        else:
            facts.append(f'rhythm mode: {RHYTHM[rd]}, operator 1 only')
            roles = ['slot'] + ['-'] * (len(roles) - 1)
    facts.append(f'feedback {(e.patch[FM_P_FBCNT] >> 1) & 7}')
    if chip == CHIP_OPL3:
        facts.append(f'pan {pan_text(e.patch[FM_P_FBCNT])}')
    facts.append(f'transpose {e.transpose:+d}')
    facts.append(f'fixed {note_name(e.fixed)} ({e.fixed})' if e.fixed else 'fixed -')
    fl = [n for b, n in FLAG_NAMES if e.flags & b]
    if fl:
        facts.append(' '.join(fl))
    # operator j sits at (j // 2) whole patches in, then even / odd within it
    ops = [(j + 1, roles[j], (j // 2) * PATCH_BYTES + (j & 1)) for j in range(len(roles))]
    return facts, ops


def op_row(patch, at, role):
    """one operator's line: its five bytes are 2 apart from `at` (SBI order)"""
    char, ksltl, ardr, slrr, wave = (patch[at + i] for i in (0, 2, 4, 6, 8))
    tl = ksltl & 0x3F
    bits = ''.join(c if char & b else '.'
                   for c, b in (('T', 0x80), ('V', 0x40), ('S', 0x20), ('K', 0x10)))
    w = wave & 7
    return (f'{role:>4} {MULT[char & 15]:>4} {ardr >> 4:3d} {ardr & 15:3d} {slrr >> 4:3d} '
            f'{slrr & 15:3d}  {tl:2d} {tl * 0.75:6.2f}  {KSL[ksltl >> 6]:>3}  '
            f'{w} {WAVE[w]:<10}  {bits}')


OP_HEAD = ('  op role mult  AR  DR  SL  RR  TL  -dB    KSL  wave          TVSK')
OP_KEY = ('  TVSK: tremolo (AM), vibrato, sustain (EG type), key-scale rate; KSL in dB/oct;'
          '\n  role: car = heard, mod = modulates the next, slot = the rhythm drum\'s one'
          ' operator, - = unused')


def hexed(r):
    """patch bytes as hex, the 4-op pair's two halves split by a bar"""
    return ' | '.join(' '.join(f'{b:02x}' for b in r[i:i + PATCH_BYTES])
                      for i in range(0, len(r), PATCH_BYTES))


def dump(path, data, brief=False, raw=False, progs=None, drums=None, out=print):
    b = load(data)
    opl3 = b.chip == CHIP_OPL3
    n4 = sum(len(e.patch) > PATCH_BYTES for e in b.live.values())
    nmel = sum(not perc for perc, _ in b.live)
    out(f'{path}: FMBK v{b.version}, {"OPL3" if opl3 else "OPL2"} bank, {len(data)} bytes')
    out('  channel 10: ' + ('the bank\'s percussion on melodic voices (melodic-drums flag)'
                            if b.flags & F_MELODIC_DRUMS else
                            'OPL rhythm mode (percussion entries are rhythm-mode drum patches)'))
    out(f'  {nmel} programs, {len(b.live) - nmel} drum notes; '
        f'{n4} 4-op, {len(b.live) - n4} 2-op')
    fits = ', '.join(f'{"fits" if b.pool <= cap else "REFUSED"} on the {name} ({cap})'
                     for name, cap in BOARD_POOLS)
    out(f'  pool: {b.pool} entries -- {fits}')
    if opl3:
        out('  an OPL2-only build (FM_OPL3=0) refuses it: it is an OPL3 bank')

    def wanted(key):
        """no filter: everything; else only what a filter names (-p alone lists no drums)"""
        if progs is None and drums is None:
            return True
        sel = drums if key[0] else progs
        return sel is not None and key[1] in sel

    keys = [k for k in sorted(b.live) if wanted(k)]
    if not brief and keys:
        out('')
        out(OP_KEY)
    for k in keys:
        e = b.live[k]
        facts, ops = describe(b.chip, b.flags, e)
        label = instr_label(e.perc, e.index)
        if brief:
            out(f'{label:<52} ' + ', '.join(facts))
            continue
        out('')
        out(label)
        out('  ' + ', '.join(facts))
        if raw:
            out('  raw: ' + hexed(e.raw))
        out(OP_HEAD)
        for n, role, at in ops:
            out(f'  {n:2d} ' + op_row(e.patch, at, role))
    if b.warn:
        out('')
        out(f'{len(b.warn)} warning(s):')
        for w in b.warn:
            out('  ' + w)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('bank', metavar='BANK.fmb')
    ap.add_argument('--brief', action='store_true', help='one line per instrument')
    ap.add_argument('--raw', action='store_true', help='also the patch bytes in hex')
    ap.add_argument('-p', '--program', metavar='LIST', help='only these programs (0..127)')
    ap.add_argument('-d', '--drum', metavar='LIST', help='only these drum notes (35..81)')
    a = ap.parse_args(argv)
    try:
        progs = parse_list(a.program, 0, 127) if a.program else None
        drums = (parse_list(a.drum, PERC_FIRST, PERC_FIRST + PERC_COUNT - 1)
                 if a.drum else None)
        with open(a.bank, 'rb') as f:
            data = f.read()
        dump(os.path.basename(a.bank), data, a.brief, a.raw, progs, drums)
    except (OSError, ValueError) as e:
        sys.exit(f'{a.bank}: {e}')


if __name__ == '__main__':
    main()
