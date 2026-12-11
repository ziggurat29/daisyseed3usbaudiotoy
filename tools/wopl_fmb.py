"""WOPL banks (OPL3BankEditor / libADLMIDI) and our own .fmb banks (FMBK,
fmmidi/fm_bank.h), both ways, plus a lint of what the synth will
honour.

    python wopl_fmb.py to-fmb IN.wopl OUT.fmb [--chip=opl2|opl3]
                       [--ref=ORIG.fmb] [--melodic-bank=N] [--perc-bank=N]
    python wopl_fmb.py to-wopl IN.fmb OUT.wopl [--name=NAME]
    python wopl_fmb.py check IN.wopl

to-fmb takes one melodic and one percussion WOPL bank (0 by default: a WOPL
file can hold many, the synth plays one) and writes the .fmb the synth loads.
Blank instruments (WOPL mode bit 0x04) are left out, so are percussion slots
outside GM 35..81 (FM_PERC_FIRST / FM_PERC_COUNT), which dense banks fill
right across the keyboard. A true 4-op instrument becomes a 27-byte 4-op
entry; a pseudo-4op one (two detuned 2-op voices in unison) loses its second
voice, which we have no way to play, and becomes a plain 2-op entry of voice
1. The .fmb's melodic-drums flag is derived unless --ref gives it: channel 10
plays the bank's percussion instruments unless some percussion instrument
asks for an OPL rhythm-mode drum (a bank with no percussion leaves the flag
clear). The chip byte comes from --chip, else from --ref, else from
whether any patch needs an OPL3 at all (fmb.needs_opl3); an OPL2 bank
has no 4-op entry to put a 4-op instrument in (fm_bank_entry_len), so
--chip=opl2 on a bank that has one is refused rather than quietly flattened.

Four things of ours have nowhere to live in a WOPL file, and without --ref
each is a guess:

  * the header chip byte -- inferred from the patches (above)
  * the header melodic-drums flag -- derived from the rhythm drums the
    percussion instruments ask for (below), which cannot tell a rhythm-mode
    bank whose drum notes have no rhythm drum of their own from a
    melodic-drums one
  * the 0x30 pan bits of a patch's 0xC0 byte -- WOPL has no pan field of its
    own, so they only survive while nothing rewrites that byte
  * the per-entry FM_INSTR_* flags byte -- left 0; FM_INSTR_CARRIER_LEVEL is
    the one that matters, the banks learned from game captures use it to put
    velocity on the carrier alone

--ref=ORIG.fmb puts all four back from an .fmb this bank came from (the two
header bytes as they stand, the per-entry ones matched by kind and index), so
.fmb -> .wopl -> .fmb (round-tripping a bank through OPL3BankEditor) is
exact. FM_INSTR_4OP is masked out of the flags byte it restores: the loader
derives that one from the entry kind itself.

to-wopl goes the other way: a 1-melodic-bank, 1-percussion-bank WOPL v3 file,
programs and drum notes the .fmb leaves out marked blank. In rhythm mode (the
.fmb's melodic-drums flag clear) each percussion instrument is marked with the
rhythm drum its GM note plays, by the same note-to-drum table the firmware
uses (s_perc_map in fmmidi/fm_synth.c, mirrored below).

check is a census: the shapes and the features a bank uses, as 'key: value'
lines, then the warnings for what the synth will not honour.

This file is the command line above, and a module too, for a tool that wants
only a part of it (nothing runs on import):

    import wopl_fmb
    version, flags, chip, entries = wopl_fmb.parse_fmb(open('b.fmb', 'rb').read())
    open('c.fmb', 'wb').write(wopl_fmb.build_fmb(flags, chip, entries))
    side, dflt = wopl_fmb.song_paths('dir/song.mid')    # the banks a song asks for
    b = wopl_fmb.read_wopl('bank.wopl')                 # also parse_wopl(bytes)
    wopl_fmb.write_wopl('copy.wopl', b)                 # also build_wopl(bank)
    image, counts, chip, why = wopl_fmb.to_fmb(b)
    b, counts = wopl_fmb.to_wopl(wopl_fmb.parse_fmb(image), name='x')

It has three parts, in this order: the WOPL format, the .fmb format, and the
converter between them with its command line.
"""
import argparse
import collections
import os
import struct
import sys
from dataclasses import dataclass, field


# ==========================================================================
# WOPL
# ==========================================================================
#
# WOPL instrument banks (Wohlstand's OPL3 bank, as written by OPL3BankEditor
# and read by libADLMIDI): parse and serialise, byte for byte -- read_wopl and
# write_wopl give the same bytes back, v1 / v2 / v3 alike.
#
# The format (this is the one place that spells it out; note the
# mixed endianness -- the version is little-endian and every other multi-byte
# field in the whole format is big-endian):
#
#     header, 19 bytes:  magic "WOPL3-BANK" + a NUL (11 bytes), u16 LE version,
#                        u16 BE melodic bank count, u16 BE percussion bank
#                        count, u8 global flags (G_*), u8 volume model
#     version >= 2:      one 34-byte bank-meta record per bank -- a 32-byte
#                        NUL-padded name, u8 bank LSB, u8 bank MSB -- all the
#                        melodic banks first, then the percussion ones
#     instruments:       128 per bank, all the melodic banks' first, then the
#                        percussion banks'; 62 bytes in version 1 and 2, 66
#                        from version 3 (the two extra fields are the delays)
#
#     instrument:  32-byte NUL-padded name, s16 BE note offset of voice 1,
#                  s16 BE note offset of voice 2, s8 velocity offset, s8
#                  second-voice detune, u8 percussion key number, u8 mode
#                  (M_*), u8 feedback/connection of voice 1 (the channel's 0xC0
#                  register byte), u8 of voice 2, four 5-byte operators (0x20
#                  AVEKM, 0x40 KSL/TL, 0x60 AR/DR, 0x80 SL/RR, 0xE0 waveform),
#                  and from version 3 u16 BE key-on and u16 BE key-off delay,
#                  both in ms.
#
# The operator order is the surprise: the carrier of a voice comes before its
# modulator (OP_CARRIER1, OP_MODULATOR1, OP_CARRIER2, OP_MODULATOR2), where
# SBI / .fmb patches (fm_patch.h) interleave modulator first. Checked against
# OPL3BankEditor's own Bank_Examples: d3dtimbr.tmb (Apogee TMB, plain SBI
# order) against d3dtimbr-modded.wopl for voice 1, and for voice 2 against the
# level operator 4 carries (it is the only operator the output hears) in the
# true 4-op instruments of the example banks.
#
# Names are kept as raw 32-byte fields, not str, so whatever follows the NUL
# round-trips; pad_name() builds one. Anything past the last instrument is
# kept in Bank.tail, so serialise() is exact even for a file with a surprise
# in it.

WOPL_MAGIC = b'WOPL3-BANK\x00'
WOPL_HDR = 19
WOPL_META = 34
WOPL_INSTR = 62			# version 1 and 2
WOPL_INSTR3 = 66			# version 3: two key delays on the end
BANK_INSTRS = 128
WOPL_NAME = 32
WOPL_MAX_VERSION = 3

# header global flags
G_DEEP_TREMOLO = 0x01
G_DEEP_VIBRATO = 0x02

# instrument mode byte
M_4OP = 0x01			# 4-operator (with M_PSEUDO4OP: two 2-op voices instead)
M_PSEUDO4OP = 0x02		# a second, detuned 2-op voice in unison (needs M_4OP too)
M_BLANK = 0x04			# an empty slot, not an instrument
M_RHYTHM = 0x38			# rhythm-mode drum type: RM_* << 3

# rhythm-mode drum type, (mode & M_RHYTHM) >> 3
RM_NONE, RM_BASS_DRUM, RM_SNARE, RM_TOM_TOM, RM_CYMBAL, RM_HI_HAT = range(6)

# operator slots, in file order
OP_CARRIER1, OP_MODULATOR1, OP_CARRIER2, OP_MODULATOR2 = range(4)

_OPS_AT = 42			# an instrument's first operator byte
_INSTR_FIELDS = struct.Struct('>hhbbBBBB')	# note offsets .. fbconn2
_DELAYS = struct.Struct('>HH')


def instr_len(version):
    """an instrument record's size in bytes in a file of this version"""
    return WOPL_INSTR3 if version >= 3 else WOPL_INSTR


def pad_name(text):
    """a 32-byte NUL-padded name field from a str or bytes"""
    b = text.encode('utf-8') if isinstance(text, str) else bytes(text)
    return b[:WOPL_NAME].ljust(WOPL_NAME, b'\x00')


def name_text(field_bytes):
    """a name field as str, up to the first NUL"""
    return bytes(field_bytes).split(b'\x00', 1)[0].decode('utf-8', 'replace')


@dataclass
class Operator:
    """one operator's five register bytes"""
    avekm: int = 0		# 0x20: AM, VIB, EGT, KSR, MULT
    ksltl: int = 0		# 0x40: KSL, TL
    ardr: int = 0		# 0x60: AR, DR
    slrr: int = 0		# 0x80: SL, RR
    wave: int = 0		# 0xE0: waveform

    def pack(self):
        return bytes((self.avekm, self.ksltl, self.ardr, self.slrr, self.wave))

    @classmethod
    def unpack(cls, d, at):
        return cls(*d[at:at + 5])


@dataclass
class Instrument:
    name: bytes = b'\x00' * WOPL_NAME
    note_offset1: int = 0		# semitones, voice 1
    note_offset2: int = 0		# semitones, voice 2 (pseudo-4op)
    velocity_offset: int = 0
    detune: int = 0			# voice 2's fine detune (pseudo-4op)
    perc_key: int = 0			# percussion key number: the fixed note
    mode: int = 0			# M_*
    fbconn1: int = 0			# voice 1's 0xC0 register byte
    fbconn2: int = 0			# voice 2's
    ops: list = field(default_factory=lambda: [Operator() for _ in range(4)])
    delay_on: int = 0			# ms, version >= 3
    delay_off: int = 0

    @property
    def blank(self):
        return bool(self.mode & M_BLANK)

    @property
    def four_op(self):
        """a true 4-operator instrument (one 4-op voice)"""
        return bool(self.mode & M_4OP) and not self.mode & M_PSEUDO4OP

    @property
    def pseudo_four_op(self):
        """two 2-operator voices in unison, the second detuned"""
        return self.mode & (M_4OP | M_PSEUDO4OP) == M_4OP | M_PSEUDO4OP

    @property
    def rhythm(self):
        """RM_*: the rhythm-mode drum this instrument is, or RM_NONE"""
        return (self.mode & M_RHYTHM) >> 3

    @property
    def text(self):
        return name_text(self.name)

    def pack(self, version):
        d = (pad_name(self.name)
             + _INSTR_FIELDS.pack(self.note_offset1, self.note_offset2, self.velocity_offset,
                                  self.detune, self.perc_key, self.mode, self.fbconn1, self.fbconn2)
             + b''.join(op.pack() for op in self.ops))
        if version >= 3:
            d += _DELAYS.pack(self.delay_on, self.delay_off)
        return d

    @classmethod
    def unpack(cls, d, at, version):
        n1, n2, vo, dt, pk, mode, fb1, fb2 = _INSTR_FIELDS.unpack_from(d, at + WOPL_NAME)
        ops = [Operator.unpack(d, at + _OPS_AT + 5 * k) for k in range(4)]
        on, off = _DELAYS.unpack_from(d, at + WOPL_INSTR) if version >= 3 else (0, 0)
        return cls(bytes(d[at:at + WOPL_NAME]), n1, n2, vo, dt, pk, mode, fb1, fb2, ops, on, off)


@dataclass
class BankMeta:
    """one bank's name and MIDI bank select (CC0 / CC32); version >= 2 only"""
    name: bytes = b'\x00' * WOPL_NAME
    lsb: int = 0
    msb: int = 0

    @property
    def text(self):
        return name_text(self.name)

    def pack(self):
        return pad_name(self.name) + bytes((self.lsb, self.msb))

    @classmethod
    def unpack(cls, d, at):
        return cls(bytes(d[at:at + WOPL_NAME]), d[at + WOPL_NAME], d[at + WOPL_NAME + 1])


@dataclass
class Bank:
    version: int = WOPL_MAX_VERSION
    global_flags: int = 0		# G_*
    volume_model: int = 0
    melodic_meta: list = field(default_factory=list)	# [BankMeta] per melodic bank
    percussion_meta: list = field(default_factory=list)
    melodic: list = field(default_factory=list)		# [[Instrument] * 128] per melodic bank
    percussion: list = field(default_factory=list)
    tail: bytes = b''			# anything past the last instrument

    def all_instruments(self):
        """(percussion?, bank number, slot 0..127, instrument) over the whole file"""
        for perc, banks in ((False, self.melodic), (True, self.percussion)):
            for n, b in enumerate(banks):
                for i, ins in enumerate(b):
                    yield perc, n, i, ins


def new_bank(version=WOPL_MAX_VERSION, melodic=1, percussion=1):
    """a bank of empty (all-zero, not M_BLANK) instruments"""
    return Bank(version=version,
                melodic_meta=[BankMeta() for _ in range(melodic)],
                percussion_meta=[BankMeta() for _ in range(percussion)],
                melodic=[[Instrument() for _ in range(BANK_INSTRS)] for _ in range(melodic)],
                percussion=[[Instrument() for _ in range(BANK_INSTRS)] for _ in range(percussion)])


def parse_wopl(data):
    """a .wopl image -> Bank; ValueError on anything this code cannot put back"""
    if len(data) < WOPL_HDR or data[:len(WOPL_MAGIC)] != WOPL_MAGIC:
        raise ValueError('not a WOPL bank (bad magic)')
    version = struct.unpack_from('<H', data, len(WOPL_MAGIC))[0]	# the one little-endian field
    nmel, nperc = struct.unpack_from('>HH', data, 13)
    if not 1 <= version <= WOPL_MAX_VERSION:
        raise ValueError(f'WOPL version {version}: this code knows 1..{WOPL_MAX_VERSION}')
    b = Bank(version=version, global_flags=data[17], volume_model=data[18])
    at = WOPL_HDR
    if version >= 2:
        if len(data) < at + WOPL_META * (nmel + nperc):
            raise ValueError('WOPL bank truncated in the bank-meta records')
        for metas, n in ((b.melodic_meta, nmel), (b.percussion_meta, nperc)):
            for _ in range(n):
                metas.append(BankMeta.unpack(data, at))
                at += WOPL_META
    else:
        b.melodic_meta = [BankMeta() for _ in range(nmel)]
        b.percussion_meta = [BankMeta() for _ in range(nperc)]
    isz = instr_len(version)
    end = at + isz * BANK_INSTRS * (nmel + nperc)
    if len(data) < end:
        raise ValueError(f'WOPL bank truncated: {len(data)} bytes, {end} for '
                         f'{nmel} melodic + {nperc} percussion bank(s)')
    for banks, n in ((b.melodic, nmel), (b.percussion, nperc)):
        for _ in range(n):
            banks.append([Instrument.unpack(data, at + isz * i, version) for i in range(BANK_INSTRS)])
            at += isz * BANK_INSTRS
    b.tail = bytes(data[end:])
    return b


def build_wopl(b):
    """Bank -> a .wopl image (the same bytes parse() was given)"""
    nmel, nperc = len(b.melodic), len(b.percussion)
    if b.version >= 2 and (len(b.melodic_meta) != nmel or len(b.percussion_meta) != nperc):
        raise ValueError('one bank-meta record per bank is needed from version 2')
    for banks in (b.melodic, b.percussion):
        if any(len(x) != BANK_INSTRS for x in banks):
            raise ValueError(f'every bank holds exactly {BANK_INSTRS} instruments')
    out = [WOPL_MAGIC, struct.pack('<H', b.version), struct.pack('>HH', nmel, nperc),
           bytes((b.global_flags, b.volume_model))]
    if b.version >= 2:
        out += [m.pack() for m in b.melodic_meta + b.percussion_meta]
    out += [ins.pack(b.version) for bank in b.melodic + b.percussion for ins in bank]
    out.append(b.tail)
    return b''.join(out)


def read_wopl(path):
    with open(path, 'rb') as f:
        return parse_wopl(f.read())


def write_wopl(path, bank):
    with open(path, 'wb') as f:
        f.write(build_wopl(bank))


# ==========================================================================
# .fmb
# ==========================================================================
#
# Our own .fmb instrument banks (FMBK, fmmidi/fm_bank.h) as bytes:
# the constants the firmware headers fix, the one reader (parse_fmb) and the
# one writer (build_fmb).
#
# An entry is a tuple (percussion?, index, patch bytes, transpose, fixed note,
# entry flags). The patch bytes are 11 in SBI order (fm_patch.h), or 22 for a
# 4-op entry (operators 1-2 then 3-4); index is the GM program for a melodic
# entry and the GM drum note for a percussion one; the entry flags byte holds
# FM_INSTR_*. build_fmb takes a 5-tuple too, with the flags byte 0.
#
# build_fmb writes the fixed note byte as it is given. fm_bank.c masks bit 7 off
# on load, so a caller whose fixed note can run past 0x7F (a WOPL percussion key
# is a whole byte) masks it itself and says so -- as to_fmb below does.
#
# This part knows nothing of patch contents beyond needs_opl3, and nothing of
# WOPL: the converter below goes through it.

# fm_bank.h
FMB_MAGIC = b'FMBK'
FMB_HDR = 8			# v1 header
FMB_HDR2 = 12			# v2 header
FMB_ENTRY = 16			# 2-op entry
FMB_ENTRY4 = 27			# 4-op entry
F_MELODIC_DRUMS = 0x01		# header flags: channel 10 plays bank percussion
K_PERC, K_4OP = 0x01, 0x02	# entry kind bits
CHIP_OPL2 = 0			# header chip byte
CHIP_OPL3 = 2
# fm_patch.h / fm_synth.h
PATCH_BYTES = 11
FM_P_FBCNT = 10
PAN_BITS = 0x30
FM_INSTR_CARRIER_LEVEL = 0x01	# level on the carrier alone, as game drivers do
FM_INSTR_4OP = 0x02		# the loader sets this one itself, from the entry kind
PERC_FIRST = 35
PERC_COUNT = 47
FM_BANK_MAX = 128 + PERC_COUNT		# the most instruments a bank has; each takes one pool
					# entry, a 4-op one two (FM_BANK_SLOTS_MAX, fm_synth.h)
EXT = '.fmb'
DEFAULT_NAME = 'default.fmb'


def song_paths(song):
    """The two banks a song asks for, in the order a player tries them: its
    own beside it, then its folder's default.

    The rule is fm_bank_song_path's (fmmidi/fm_bank.c), so that a host tool
    and a player built on the core agree: only a .mid extension gives way, and any
    other name keeps all of itself and just gains the suffix, so 'Song.midi'
    asks for 'Song.midi.fmb'. Separators are counted either way and the
    original one is kept, since neither can occur inside a FAT name.

    Pure string work: it says what to look for, not what is there."""
    d = max(song.rfind('/'), song.rfind('\\')) + 1
    name = song[d:]
    k = len(name) - 4 if len(name) > 4 and name[-4:].lower() == '.mid' else len(name)
    return song[:d + k] + EXT, song[:d] + DEFAULT_NAME


def needs_opl3(r):
    """patch bytes only an OPL3 plays: 4-op, waveforms 4-7, pan bits"""
    return len(r) > PATCH_BYTES or r[8] > 3 or r[9] > 3 or r[FM_P_FBCNT] & PAN_BITS


def parse_fmb(data):
    """an .fmb image -> (version, flags, chip, [(perc, index, patch bytes (11,
    or 22 for a 4-op entry), transpose, fixed note, entry flags)])"""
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
    es = []
    for _ in range(count):
        if at >= len(data):
            raise ValueError('.fmb truncated: fewer entries than the header says')
        kind = data[at]
        if kind & ~(K_PERC | K_4OP):
            raise ValueError(f'.fmb entry kind {kind:#04x} unknown')
        elen = FMB_ENTRY4 if kind & K_4OP else FMB_ENTRY
        if len(data) - at < elen:
            raise ValueError('.fmb truncated inside an entry')
        e = data[at:at + elen]
        at += elen
        r = bytes(e[2:elen - 3])
        es.append((bool(kind & K_PERC), e[1],
                   r, struct.unpack_from('b', e, elen - 3)[0], e[elen - 2], e[elen - 1]))
    return version, flags, chip, es


def build_fmb(flags, chip, entries):
    """[(perc, index, patch bytes, transpose, fixed[, entry flags])] -> an .fmb
    image: v1 for an OPL2 bank, v2 with the chip byte for an OPL3 one, entries
    melodic first then percussion, by index"""
    es = sorted(entries, key=lambda e: (e[0], e[1]))
    out = [FMB_MAGIC, bytes((2 if chip != CHIP_OPL2 else 1, flags)), struct.pack('<H', len(es))]
    if chip != CHIP_OPL2:
        out.append(bytes((chip, 0, 0, 0)))
    for e in es:
        perc, idx, r, tr, fixed = e[:5]
        eflags = e[5] if len(e) > 5 else 0
        kind = (K_PERC if perc else 0) | (K_4OP if len(r) > PATCH_BYTES else 0)
        out.append(bytes((kind, idx)) + r + struct.pack('<bBB', tr, fixed, eflags))
    return b''.join(out)


# ==========================================================================
# the converter
# ==========================================================================

# GM percussion notes 35..81 -> the WOPL rhythm-mode drum type, mirroring
# s_perc_map in fmmidi/fm_synth.c one for one (its FM_DRUM_BD / SD /
# TOM / TC / HH are WOPL's RM_BASS_DRUM / SNARE / TOM_TOM / CYMBAL / HI_HAT,
# the same order as the chip's 0xBD bits; its NO_DRUM is RM_NONE). The tom
# pitches the C table carries are the .fmb entry's fixed note instead.
PERC_RHYTHM = (
    RM_BASS_DRUM,		# 35 acoustic bass drum
    RM_BASS_DRUM,		# 36 bass drum 1
    RM_SNARE,		# 37 side stick
    RM_SNARE,		# 38 acoustic snare
    RM_SNARE,		# 39 hand clap
    RM_SNARE,		# 40 electric snare
    RM_TOM_TOM,		# 41 low floor tom
    RM_HI_HAT,		# 42 closed hi-hat
    RM_TOM_TOM,		# 43 high floor tom
    RM_HI_HAT,		# 44 pedal hi-hat
    RM_TOM_TOM,		# 45 low tom
    RM_HI_HAT,		# 46 open hi-hat
    RM_TOM_TOM,		# 47 low-mid tom
    RM_TOM_TOM,		# 48 hi-mid tom
    RM_CYMBAL,		# 49 crash cymbal 1
    RM_TOM_TOM,		# 50 high tom
    RM_CYMBAL,		# 51 ride cymbal 1
    RM_CYMBAL,		# 52 chinese cymbal
    RM_CYMBAL,		# 53 ride bell
    RM_HI_HAT,		# 54 tambourine
    RM_CYMBAL,		# 55 splash cymbal
    RM_CYMBAL,		# 56 cowbell
    RM_CYMBAL,		# 57 crash cymbal 2
    RM_HI_HAT,		# 58 vibraslap
    RM_CYMBAL,		# 59 ride cymbal 2
    RM_TOM_TOM,		# 60 hi bongo
    RM_TOM_TOM,		# 61 low bongo
    RM_TOM_TOM,		# 62 mute hi conga
    RM_TOM_TOM,		# 63 open hi conga
    RM_TOM_TOM,		# 64 low conga
    RM_TOM_TOM,		# 65 high timbale
    RM_TOM_TOM,		# 66 low timbale
    RM_CYMBAL,		# 67 high agogo
    RM_CYMBAL,		# 68 low agogo
    RM_HI_HAT,		# 69 cabasa
    RM_HI_HAT,		# 70 maracas
    RM_NONE,		# 71 short whistle
    RM_NONE,		# 72 long whistle
    RM_HI_HAT,		# 73 short guiro
    RM_HI_HAT,		# 74 long guiro
    RM_TOM_TOM,		# 75 claves
    RM_TOM_TOM,		# 76 hi wood block
    RM_TOM_TOM,		# 77 low wood block
    RM_NONE,		# 78 mute cuica
    RM_NONE,		# 79 open cuica
    RM_CYMBAL,		# 80 mute triangle
    RM_CYMBAL,		# 81 open triangle
)
assert len(PERC_RHYTHM) == PERC_COUNT


def perc_rhythm(note):
    """the WOPL rhythm drum type GM drum note plays, RM_NONE outside the window"""
    if PERC_FIRST <= note < PERC_FIRST + PERC_COUNT:
        return PERC_RHYTHM[note - PERC_FIRST]
    return RM_NONE


def in_window(note):
    return PERC_FIRST <= note < PERC_FIRST + PERC_COUNT


# ------------------------------------------------------- WOPL <-> .fmb patch

def patch_of(ins, voice):
    """one 11-byte SBI-order patch (fm_patch.h) from a WOPL instrument's voice:
    0 = operators 1-2 with fbconn1, 1 = operators 3-4 with fbconn2"""
    if voice:
        mod, car, fb = ins.ops[OP_MODULATOR2], ins.ops[OP_CARRIER2], ins.fbconn2
    else:
        mod, car, fb = ins.ops[OP_MODULATOR1], ins.ops[OP_CARRIER1], ins.fbconn1
    return bytes((mod.avekm, car.avekm, mod.ksltl, car.ksltl, mod.ardr, car.ardr,
                  mod.slrr, car.slrr, mod.wave, car.wave, fb))


def put_patch(ins, voice, r):
    """an 11-byte SBI-order patch into a WOPL instrument's voice"""
    if voice:
        mod, car = ins.ops[OP_MODULATOR2], ins.ops[OP_CARRIER2]
        ins.fbconn2 = r[FM_P_FBCNT]
    else:
        mod, car = ins.ops[OP_MODULATOR1], ins.ops[OP_CARRIER1]
        ins.fbconn1 = r[FM_P_FBCNT]
    mod.avekm, car.avekm = r[0], r[1]
    mod.ksltl, car.ksltl = r[2], r[3]
    mod.ardr, car.ardr = r[4], r[5]
    mod.slrr, car.slrr = r[6], r[7]
    mod.wave, car.wave = r[8], r[9]


def patch_bytes(ins):
    """the patch bytes an .fmb entry for this instrument holds: 22 for a true
    4-op one (operators 1-2 then 3-4), else 11 for voice 1 alone"""
    if ins.four_op:
        return patch_of(ins, 0) + patch_of(ins, 1)
    return patch_of(ins, 0)


# ----------------------------------------------------------------- to-fmb

def to_fmb(bank, melodic_bank=0, perc_bank=0, chip=None, ref=None):
    """-> (image bytes, counts, chip byte, why that chip). ref: a parsed .fmb
    (version, flags, chip, entries) whose chip byte, melodic-drums flag, patch
    pan bits and per-entry flags byte come back (what WOPL cannot carry)"""
    n = collections.Counter()
    if melodic_bank >= len(bank.melodic):
        raise ValueError(f'no melodic bank {melodic_bank} ({len(bank.melodic)} in the file)')
    if bank.percussion and perc_bank >= len(bank.percussion):
        raise ValueError(f'no percussion bank {perc_bank} ({len(bank.percussion)} in the file)')
    chosen = [(False, i, ins) for i, ins in enumerate(bank.melodic[melodic_bank]) if not ins.blank]
    n['blank'] = BANK_INSTRS - len(chosen)
    if bank.percussion:
        for i, ins in enumerate(bank.percussion[perc_bank]):
            if ins.blank:
                n['blank'] += 1
            elif not in_window(i):
                n['outside_window'] += 1
            else:
                chosen.append((True, i, ins))

    entries = []
    for perc, idx, ins in chosen:
        r = patch_bytes(ins)
        if ins.pseudo_four_op:
            n['pseudo_4op'] += 1
        elif ins.four_op:
            n['four_op'] += 1
        else:
            n['two_op'] += 1
        tr = ins.note_offset1
        if not -128 <= tr <= 127:
            n['clamped'] += 1
            tr = max(-128, min(127, tr))
        fixed = ins.perc_key if perc else 0
        if fixed > 0x7F:		# ours is a 7-bit field (fm_bank.c masks bit 7)
            n['fixed_masked'] += 1
            fixed &= 0x7F
        # the entry flags byte is 0: nothing in WOPL maps to FM_INSTR_* (--ref
        # brings the original one back)
        entries.append([perc, idx, r, tr, fixed, 0])

    # The melodic-drums flag is not stored in WOPL either, so without --ref it
    # is a guess: channel 10 plays the bank's percussion instruments unless one
    # of them asks for a drum of the chip's rhythm mode, and a bank with no
    # percussion at all leaves the flag clear (there is nothing for it to ask
    # for, and fm_bank_apply wants nperc as well).
    # The guess is wrong for a bank whose percussion notes all have no rhythm
    # drum of their own (35..81 outside s_perc_map's drums: 71, 72, 78, 79):
    # WOPL cannot mark them, so this reads back as melodic drums where the
    # original said rhythm mode, and with nperc > 0 that really does move
    # channel 10 off rhythm mode. Only --ref can tell.
    n['perc'] = sum(1 for perc, _, _ in chosen if perc)
    n['rhythm'] = sum(1 for perc, _, ins in chosen if perc and ins.rhythm != RM_NONE)
    flags = F_MELODIC_DRUMS if n['perc'] and not n['rhythm'] else 0

    if chip is not None:
        why = 'from --chip'
    elif ref is not None:
        chip = ref[2]
        why = 'from --ref'
    else:
        hard = sum(1 for e in entries if needs_opl3(e[2]))
        chip = CHIP_OPL3 if hard else CHIP_OPL2
        why = (f'{hard} patch(es) need one: 4-op, waveform 4-7 or pan bits' if hard
               else 'no patch needs an OPL3')
    if chip == CHIP_OPL2 and any(len(e[2]) > PATCH_BYTES for e in entries):
        raise ValueError(f'{n["four_op"]} true 4-op instrument(s): an OPL2 bank cannot hold 4-op '
                         'entries (fm_bank_entry_len), use --chip=opl3 or a bank without them')

    if ref is not None:
        if ref[1] != flags:
            n['header_flags_restored'] += 1
        flags = ref[1]
        have = {(e[0], e[1]): e for e in ref[3]}
        for e in entries:
            was = have.get((e[0], e[1]))
            if was is None:
                continue
            # the flags byte is ours alone, WOPL keeps nothing of it
            eflags = was[5] & ~FM_INSTR_4OP
            if eflags != e[5]:
                n['flags_restored'] += 1
            e[5] = eflags
            r0 = was[2]
            r = bytearray(e[2])
            for at in range(FM_P_FBCNT, len(r), PATCH_BYTES):
                if at >= len(r0):
                    break		# the reference entry holds fewer voices than this one
                pan = r0[at] & PAN_BITS
                if pan != (r[at] & PAN_BITS):
                    n['pan_restored'] += 1
                r[at] = (r[at] & ~PAN_BITS) | pan
            e[2] = bytes(r)
    return build_fmb(flags, chip, entries), n, chip, why


def cmd_to_fmb(a):
    bank = read_wopl(a.src)
    ref = None
    if a.ref:
        with open(a.ref, 'rb') as f:
            ref = parse_fmb(f.read())
    chip = {'opl2': CHIP_OPL2, 'opl3': CHIP_OPL3}.get(a.chip)
    img, n, chip, why = to_fmb(bank, a.melodic_bank, a.perc_bank, chip, ref)
    with open(a.dst, 'wb') as f:
        f.write(img)
    mel = bank.melodic_meta[a.melodic_bank].text if bank.melodic_meta else ''
    print(f'{a.src} -> {a.dst}')
    print(f'melodic bank {a.melodic_bank}' + (f' "{mel}"' if mel else '')
          + (f', percussion bank {a.perc_bank}' if bank.percussion else ', no percussion bank'))
    print(f'chip: {"opl3" if chip == CHIP_OPL3 else "opl2"} ({why})')
    print(f'drums: {"rhythm mode" if n["rhythm"] else "melodic (bank percussion instruments)"}'
          f' ({n["rhythm"]} rhythm-mode instrument(s))')
    for key, text in (('blank', 'blank slot(s) left out'),
                      ('outside_window', f'percussion slot(s) outside GM {PERC_FIRST}..'
                                         f'{PERC_FIRST + PERC_COUNT - 1} left out'),
                      ('pseudo_4op', 'pseudo-4op instrument(s) kept as plain 2-op (voice 1)'),
                      ('clamped', 'note offset(s) clamped to a signed byte'),
                      ('fixed_masked', 'fixed note(s) masked to 7 bits'),
                      ('pan_restored', 'patch(es) given back their pan bits from --ref'),
                      ('flags_restored', 'entry flags byte(s) given back from --ref'),
                      ('header_flags_restored', 'header flags byte given back from --ref')):
        if n[key]:
            print(f'{n[key]} {text}')
    print(f'wrote {a.dst}: {n["two_op"] + n["four_op"] + n["pseudo_4op"]} entries, '
          f'{n["four_op"]} of them 4-op')


# ----------------------------------------------------------------- to-wopl

def to_wopl(fmb, name=''):
    """a parsed .fmb (version, flags, chip, entries) -> a Bank of one melodic
    and one percussion bank; programs and drum notes it leaves out are blank.
    The two header bytes (chip, melodic-drums flag) and each entry's
    FM_INSTR_* flags byte have nowhere to go in a WOPL file: keep the .fmb and
    hand it back to to-fmb as --ref"""
    _version, flags, _chip, entries = fmb
    b = new_bank(version=3, melodic=1, percussion=1)
    b.melodic_meta[0].name = b.percussion_meta[0].name = pad_name(name)
    for _perc, _n, _i, ins in b.all_instruments():
        ins.mode = M_BLANK
    rhythm = not flags & F_MELODIC_DRUMS
    n = collections.Counter()
    for perc, idx, r, tr, fixed, _eflags in entries:
        ins = (b.percussion if perc else b.melodic)[0][idx]
        ins.mode = 0
        ins.name = pad_name(f'{"drum" if perc else "prog"} {idx:03d}')
        ins.note_offset1 = tr
        ins.perc_key = fixed
        put_patch(ins, 0, r)
        if len(r) > PATCH_BYTES:
            ins.mode |= M_4OP
            put_patch(ins, 1, r[PATCH_BYTES:])
            n['four_op'] += 1
        else:
            n['two_op'] += 1
        if perc:
            n['perc'] += 1
            if rhythm:
                ins.mode |= perc_rhythm(idx) << 3
                if perc_rhythm(idx) != RM_NONE:
                    n['rhythm'] += 1
    return b, n


def cmd_to_wopl(a):
    with open(a.src, 'rb') as f:
        data = f.read()
    try:
        fmb = parse_fmb(data)
    except ValueError as e:
        sys.exit(f'{a.src}: {e}')
    name = a.name if a.name is not None else os.path.splitext(os.path.basename(a.src))[0]
    bank, n = to_wopl(fmb, name)
    write_wopl(a.dst, bank)
    print(f'{a.src} -> {a.dst}')
    print(f'.fmb v{fmb[0]}, chip {"opl3" if fmb[2] == CHIP_OPL3 else fmb[2]}, '
          f'{len(fmb[3])} entries, flags {fmb[1]:#04x}')
    print(f'wrote {a.dst}: WOPL v{bank.version} "{name}", '
          f'{len(fmb[3]) - n["perc"]} program(s) + {n["perc"]} drum note(s), '
          f'{n["four_op"]} 4-op; {n["rhythm"]} rhythm-mode drum type(s) marked')


# ------------------------------------------------------------------- check

def census(bank):
    """counts over every instrument of every bank in the file; the shape and
    feature counts are of the instruments that are not blank, since a blank
    slot is not an instrument and to-fmb drops it"""
    n = collections.Counter()
    n['instruments'] = sum(1 for _ in bank.all_instruments())
    for perc, _bno, idx, ins in bank.all_instruments():
        if ins.blank:
            n['blank'] += 1
            continue
        if ins.pseudo_four_op:
            n['pseudo_four_op'] += 1
        elif ins.four_op:
            n['four_op'] += 1
        else:
            n['two_op'] += 1
        if ins.rhythm != RM_NONE:
            n['rhythm_mode'] += 1
        n['waves_4_7'] += sum(1 for op in ins.ops[:4 if ins.mode & M_4OP else 2] if op.wave > 3)
        if ins.velocity_offset:
            n['velocity_offset'] += 1
        if ins.delay_on or ins.delay_off:
            n['key_delays'] += 1
        if ins.detune:
            n['detune'] += 1
        if not -128 <= ins.note_offset1 <= 127 or not -128 <= ins.note_offset2 <= 127:
            n['note_offset_out_of_range'] += 1
        if perc and not in_window(idx):
            n['percussion_outside_window'] += 1
        if needs_opl3(patch_bytes(ins)):
            n['opl3_only'] += 1
    # what to-fmb would write from bank 0 of each kind, and the entry-pool
    # slots the synth would need for it (a 4-op entry takes two)
    for perc, bno, idx, ins in bank.all_instruments():
        if bno or ins.blank or (perc and not in_window(idx)):
            continue
        n['fmb_entries'] += 1
        n['fmb_pool_entries'] += 2 if ins.four_op else 1
    return n


CENSUS_KEYS = ('instruments', 'blank', 'two_op', 'four_op', 'pseudo_four_op', 'rhythm_mode',
               'waves_4_7', 'opl3_only', 'velocity_offset', 'key_delays', 'detune',
               'note_offset_out_of_range', 'percussion_outside_window',
               'fmb_entries', 'fmb_pool_entries')


def check_lines(path, bank):
    """the 'key: value' census, then 'warning:' / 'note:' lines, in a fixed
    order so the output can be diffed and parsed"""
    n = census(bank)
    out = [f'file: {os.path.basename(path)}',
           f'version: {bank.version}',
           f'melodic_banks: {len(bank.melodic)}',
           f'percussion_banks: {len(bank.percussion)}',
           f'volume_model: {bank.volume_model}',
           f'deep_tremolo: {1 if bank.global_flags & G_DEEP_TREMOLO else 0}',
           f'deep_vibrato: {1 if bank.global_flags & G_DEEP_VIBRATO else 0}']
    out += [f'{k}: {n[k]}' for k in CENSUS_KEYS]
    out.append(f'chip: {"opl3" if n["opl3_only"] else "opl2"}')

    warn = []
    if len(bank.melodic) > 1 or len(bank.percussion) > 1:
        warn.append(f'{len(bank.melodic)} melodic + {len(bank.percussion)} percussion bank(s): '
                    'the synth plays one of each (--melodic-bank / --perc-bank)')
    if n['pseudo_four_op']:
        warn.append(f'{n["pseudo_four_op"]} pseudo-4op instrument(s): the second, detuned voice '
                    'is dropped, they play as plain 2-op')
    if n['velocity_offset']:
        warn.append(f'{n["velocity_offset"]} instrument(s) with a velocity offset: ignored')
    if n['key_delays']:
        warn.append(f'{n["key_delays"]} instrument(s) with a key-on / key-off delay: ignored')
    if n['detune']:
        warn.append(f'{n["detune"]} instrument(s) with a second-voice detune: ignored (no second voice)')
    if n['note_offset_out_of_range']:
        warn.append(f'{n["note_offset_out_of_range"]} note offset(s) outside a signed byte: clamped')
    out.append(f'warnings: {len(warn)}')
    out += [f'warning: {w}' for w in warn]

    if n['fmb_pool_entries'] > FM_BANK_MAX:
        out.append(f'note: {n["fmb_pool_entries"]} pool entries needed (a 4-op instrument takes two); '
                   f'a build with FM_BANK_SLOTS_MAX below that (its default without OPL3 is {FM_BANK_MAX}, '
                   f'with OPL3 {2 * FM_BANK_MAX}) refuses the bank with FM_BANK_E_FULL')

    if n['opl3_only']:
        out.append(f'note: {n["opl3_only"]} patch(es) need an OPL3 (4-op, waveform 4-7 or pan bits); '
                   'a build without OPL3 refuses the bank')
    if n['percussion_outside_window']:
        out.append(f'note: {n["percussion_outside_window"]} percussion slot(s) outside GM {PERC_FIRST}..'
                   f'{PERC_FIRST + PERC_COUNT - 1} are left out of an .fmb')
    if n['rhythm_mode']:
        out.append(f'note: {n["rhythm_mode"]} instrument(s) ask for an OPL rhythm-mode drum, so '
                   'channel 10 plays rhythm mode, not the bank percussion')
    return out


def cmd_check(a):
    for ln in check_lines(a.src, read_wopl(a.src)):
        print(ln)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)

    p = sub.add_parser('to-fmb', help='WOPL bank -> .fmb for the synth')
    p.add_argument('src', metavar='IN.wopl')
    p.add_argument('dst', metavar='OUT.fmb')
    p.add_argument('--chip', choices=('opl2', 'opl3'), help='the .fmb chip byte (default: from '
                   '--ref, else whether any patch needs an OPL3)')
    p.add_argument('--ref', metavar='ORIG.fmb', help='an .fmb this bank came from: its chip byte, '
                   'melodic-drums flag, patch pan bits and per-entry FM_INSTR_* flags all come back')
    p.add_argument('--melodic-bank', type=int, default=0, metavar='N', help='which melodic bank (default 0)')
    p.add_argument('--perc-bank', type=int, default=0, metavar='N', help='which percussion bank (default 0)')
    p.set_defaults(fn=cmd_to_fmb)

    p = sub.add_parser('to-wopl', help='.fmb -> WOPL bank to edit in OPL3BankEditor')
    p.add_argument('src', metavar='IN.fmb')
    p.add_argument('dst', metavar='OUT.wopl')
    p.add_argument('--name', help='bank name (default: the input file name)')
    p.set_defaults(fn=cmd_to_wopl)

    p = sub.add_parser('check', help='census of a WOPL bank and what the synth will not honour')
    p.add_argument('src', metavar='IN.wopl')
    p.set_defaults(fn=cmd_check)

    a = ap.parse_args(argv)
    try:
        a.fn(a)
    except (OSError, ValueError) as e:
        sys.exit(f'{a.src}: {e}')


if __name__ == '__main__':
    main()
