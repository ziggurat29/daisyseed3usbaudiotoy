/* MIDI synth on the OPL2 register core -- see fm_synth.h */
#include <string.h>
#include "fm_synth.h"

/* A4 = 440: Q8 Hz of notes 120..131; lower octaves shift right */
static const uint32_t s_note_top[12] = {
	2143237u, 2270680u, 2405702u, 2548752u, 2700309u, 2860878u,
	3030994u, 3211227u, 3402176u, 3604480u, 3818814u, 4045892u,
};

uint32_t fm_note_freq_q8(unsigned note)
{
	if (note > 127u)
		note = 127u;
	return s_note_top[note % 12u] >> (10u - note / 12u);
}

/* linear between semitones: under 1 cent off the exponential, finer than F-number steps */
uint32_t fm_pitch_freq_q8(int32_t pitch_q8)
{
	uint32_t f0, f1;
	unsigned n, fr;

	if (pitch_q8 < 0)
		pitch_q8 = 0;
	if (pitch_q8 > (127 << 8))
		pitch_q8 = 127 << 8;
	n = (unsigned)pitch_q8 >> 8;
	fr = (unsigned)pitch_q8 & 0xFFu;
	f0 = fm_note_freq_q8(n);
	if (!fr)
		return f0;
	f1 = fm_note_freq_q8(n + 1u);
	return f0 + (uint32_t)(((uint64_t)(f1 - f0) * fr) >> 8);
}

/* MIDI level (velocity, CC7, CC11) -> attenuation in TL steps (0.75 dB):
 * 40 log10(v / 127) dB, the usual GM curve */
static const uint8_t s_att[128] = {
	63, 63, 63, 63, 63, 63, 63, 63, 63, 61, 59, 57, 55, 53, 51, 49,
	48, 47, 45, 44, 43, 42, 41, 40, 39, 38, 37, 36, 35, 34, 33, 33,
	32, 31, 31, 30, 29, 29, 28, 27, 27, 26, 26, 25, 25, 24, 24, 23,
	23, 22, 22, 21, 21, 20, 20, 19, 19, 19, 18, 18, 17, 17, 17, 16,
	16, 16, 15, 15, 14, 14, 14, 13, 13, 13, 13, 12, 12, 12, 11, 11,
	11, 10, 10, 10, 10,  9,  9,  9,  8,  8,  8,  8,  7,  7,  7,  7,
	 6,  6,  6,  6,  6,  5,  5,  5,  5,  4,  4,  4,  4,  4,  3,  3,
	 3,  3,  3,  2,  2,  2,  2,  2,  1,  1,  1,  1,  1,  0,  0,  0,
};

/* no bank: built-in patch (g_fm_patches index) per GM family (program / 8) */
static const uint8_t s_family[16] = {
	1, 5, 2, 7, 6, 4, 4, 3,		/* piano, chrom. perc, organ, guitar, bass, strings, ensemble, brass */
	9, 8, 9, 4, 4, 7, 5, 0,		/* reed, pipe, lead, pad, synth fx, ethnic, percussive, sound fx */
};

/* GM percussion notes 35..81 -> rhythm-mode drum, and a tom pitch (MIDI note, 0 = keep) */
#define NO_DRUM 0xFFu
static const struct {
	uint8_t drum, pitch;
} s_perc_map[FM_PERC_COUNT] = {
	{ FM_DRUM_BD, 0 },	/* 35 acoustic bass drum */
	{ FM_DRUM_BD, 0 },	/* 36 bass drum 1 */
	{ FM_DRUM_SD, 0 },	/* 37 side stick */
	{ FM_DRUM_SD, 0 },	/* 38 acoustic snare */
	{ FM_DRUM_SD, 0 },	/* 39 hand clap */
	{ FM_DRUM_SD, 0 },	/* 40 electric snare */
	{ FM_DRUM_TOM, 53 },	/* 41 low floor tom */
	{ FM_DRUM_HH, 0 },	/* 42 closed hi-hat */
	{ FM_DRUM_TOM, 55 },	/* 43 high floor tom */
	{ FM_DRUM_HH, 0 },	/* 44 pedal hi-hat */
	{ FM_DRUM_TOM, 57 },	/* 45 low tom */
	{ FM_DRUM_HH, 0 },	/* 46 open hi-hat */
	{ FM_DRUM_TOM, 59 },	/* 47 low-mid tom */
	{ FM_DRUM_TOM, 60 },	/* 48 hi-mid tom */
	{ FM_DRUM_TC, 0 },	/* 49 crash cymbal 1 */
	{ FM_DRUM_TOM, 62 },	/* 50 high tom */
	{ FM_DRUM_TC, 0 },	/* 51 ride cymbal 1 */
	{ FM_DRUM_TC, 0 },	/* 52 chinese cymbal */
	{ FM_DRUM_TC, 0 },	/* 53 ride bell */
	{ FM_DRUM_HH, 0 },	/* 54 tambourine */
	{ FM_DRUM_TC, 0 },	/* 55 splash cymbal */
	{ FM_DRUM_TC, 0 },	/* 56 cowbell */
	{ FM_DRUM_TC, 0 },	/* 57 crash cymbal 2 */
	{ FM_DRUM_HH, 0 },	/* 58 vibraslap */
	{ FM_DRUM_TC, 0 },	/* 59 ride cymbal 2 */
	{ FM_DRUM_TOM, 72 },	/* 60 hi bongo */
	{ FM_DRUM_TOM, 67 },	/* 61 low bongo */
	{ FM_DRUM_TOM, 69 },	/* 62 mute hi conga */
	{ FM_DRUM_TOM, 69 },	/* 63 open hi conga */
	{ FM_DRUM_TOM, 64 },	/* 64 low conga */
	{ FM_DRUM_TOM, 67 },	/* 65 high timbale */
	{ FM_DRUM_TOM, 62 },	/* 66 low timbale */
	{ FM_DRUM_TC, 0 },	/* 67 high agogo */
	{ FM_DRUM_TC, 0 },	/* 68 low agogo */
	{ FM_DRUM_HH, 0 },	/* 69 cabasa */
	{ FM_DRUM_HH, 0 },	/* 70 maracas */
	{ NO_DRUM, 0 },		/* 71 short whistle */
	{ NO_DRUM, 0 },		/* 72 long whistle */
	{ FM_DRUM_HH, 0 },	/* 73 short guiro */
	{ FM_DRUM_HH, 0 },	/* 74 long guiro */
	{ FM_DRUM_TOM, 87 },	/* 75 claves */
	{ FM_DRUM_TOM, 84 },	/* 76 hi wood block */
	{ FM_DRUM_TOM, 79 },	/* 77 low wood block */
	{ NO_DRUM, 0 },		/* 78 mute cuica */
	{ NO_DRUM, 0 },		/* 79 open cuica */
	{ FM_DRUM_TC, 0 },	/* 80 mute triangle */
	{ FM_DRUM_TC, 0 },	/* 81 open triangle */
};

/* chip k (k < FM_SYNTH_CHIPS) */
static fm_opl_t *chip(fm_synth_t *s, unsigned k)
{
#if FM_SYNTH_CHIPS > 1
	return k ? &s->opl_more[k - 1u] : &s->opl;
#else
	(void)k;
	return &s->opl;
#endif
}

static const fm_opl_t *chip_c(const fm_synth_t *s, unsigned k)
{
	return chip((fm_synth_t *)s, k);
}

/* Voice i is channel lch(i) of chip vchip(i). A 4-op pair's two channels
 * (c, c + 3) are always on the same chip. (One chip: no division at all.) */
static unsigned lch(unsigned i)
{
#if FM_SYNTH_CHIPS > 1
	return i % FM_OPL_CHANNELS;
#else
	return i;
#endif
}

static unsigned vchip(unsigned i)
{
#if FM_SYNTH_CHIPS > 1
	return i / FM_OPL_CHANNELS;
#else
	(void)i;
	return 0u;
#endif
}

/* chip 0's register (rhythm mode, which only chip 0 plays) */
static void wr(fm_synth_t *s, unsigned reg, unsigned val)
{
	fm_opl_write(&s->opl, (uint16_t)reg, (uint8_t)val);
}

/* a register of voice i's chip, written / read */
static void vwr(fm_synth_t *s, unsigned i, unsigned reg, unsigned val)
{
	fm_opl_write(chip(s, vchip(i)), (uint16_t)reg, (uint8_t)val);
}

static uint8_t vreg(const fm_synth_t *s, unsigned i, unsigned reg)
{
	return fm_opl_reg(chip_c(s, vchip(i)), (uint16_t)reg);
}

/* voice i's channel still audible */
static bool vsounding(const fm_synth_t *s, unsigned i)
{
	return fm_opl_sounding(chip_c(s, vchip(i)), lch(i));
}

/* a channel register (base 0xA0 / 0xB0 / 0xC0) and an operator register (base
 * 0x20 .. 0xE0, k 0 modulator, 1 carrier) of voice i, in its channel's
 * register bank on its chip (write them with vwr) */
static unsigned ch_reg(unsigned base, unsigned i)
{
	unsigned c = lch(i);
	return fm_opl_chan_bank(c) + base + c % FM_OPL_CHANNELS_BANK;
}

static unsigned op_reg(unsigned base, unsigned i, unsigned k)
{
	unsigned c = lch(i);
	return fm_opl_chan_bank(c) + base + fm_opl_slot_off(c, k);
}

/* A 0xC0 byte: feedback and CNT, and on an OPL3 build the pan bits (5 right,
 * 4 left) -- the instrument's own, else the MIDI channel's CC10 in three
 * zones. Always written, so a channel set up before the chip is switched to
 * OPL3 is not left unconnected (silent) when it is. */
static unsigned c0_byte(const fm_synth_t *s, unsigned chan, unsigned fbcnt)
{
#if FM_OPL3
	unsigned pan = fbcnt & 0x30u;

	if (!pan) {
		unsigned p = s->ch[chan].pan;
		pan = p < 43u ? 0x10u : p > 84u ? 0x20u : 0x30u;
	}
	return (fbcnt & 0x0Fu) | pan;
#else
	(void)s;
	(void)chan;
	return fbcnt & 0x0Fu;
#endif
}

static bool rhythm_on(const fm_synth_t *s)
{
	return s->nvoices < FM_VOICES;
}

#if FM_OPL3
/* 0x104 bit (on its own chip) of the 4-op pair voice i can belong to, or -1 */
static int pair_bit(unsigned i)
{
	unsigned c = lch(i), cl = c % FM_OPL_CHANNELS_BANK;
	return cl >= 6u ? -1 : (int)(cl % 3u + (c >= FM_OPL_CHANNELS_BANK ? 3u : 0u));
}
#endif

/* channel c is half of a 4-op pair now */
static bool pair_on(const fm_synth_t *s, unsigned c)
{
#if FM_OPL3
	int b = pair_bit(c);
	return b >= 0 && ((vreg(s, c, FM_OPL_R_4OP) >> b) & 1u);
#else
	(void)s;
	(void)c;
	return false;
#endif
}

/* the voice channel c belongs to: itself, or the lower channel of its pair */
static unsigned owner(const fm_synth_t *s, unsigned c)
{
	return pair_on(s, c) && c % FM_OPL_CHANNELS_BANK >= 3u ? c - 3u : c;
}

/* voice c can carry a melodic voice now (a chip's second bank needs OPL3
 * on; rhythm mode has chip 0's 6-8) */
static bool chan_usable(const fm_synth_t *s, unsigned c)
{
	if (lch(c) >= FM_OPL_CHANNELS_BANK && !fm_opl_opl3(chip_c(s, vchip(c))))
		return false;
	return !(rhythm_on(s) && c >= 6u && c < FM_OPL_CHANNELS_BANK);
}

/* voice i is a melodic voice of its own (usable, and not a pair's upper half) */
static bool melodic(const fm_synth_t *s, unsigned i)
{
	return chan_usable(s, i) && owner(s, i) == i;
}

static void chan_defaults(fm_midi_chan_t *ch)
{
	memset(ch, 0, sizeof(*ch));
	ch->vol = 100;
	ch->expr = 127;
	ch->pan = 64;
	ch->bend = 8192;
	ch->bend_range = 2u << 8;
	ch->rpn = 0x3FFF;
}

void fm_synth_init(fm_synth_t *s, uint32_t fs_q8)
{
	memset(s, 0, sizeof(*s));
	for (unsigned k = 0; k < FM_SYNTH_CHIPS; k++) {
		fm_opl_init(chip(s, k), fs_q8);
		fm_opl_write(chip(s, k), 0x01, 0x20);	/* enable waveform select, as AdLib drivers do */
	}
	s->nvoices = FM_VOICES;
	s->drums = FM_DRUMS_RHYTHM;
	s->lfo_inc = (uint32_t)(((uint64_t)FM_MOD_RATE_HZ_Q8 << 32) / fs_q8);
	for (unsigned c = 0; c < FM_CHANNELS; c++)
		chan_defaults(&s->ch[c]);
}

void fm_synth_bank(fm_synth_t *s, const fm_bank_t *bank)
{
	s->bank = bank;
}

void fm_synth_unbank(fm_synth_t *s)
{
	fm_synth_silence(s);
	s->bank = NULL;
	for (unsigned i = 0; i < FM_VOICES; i++) {
		s->v[i].patch = NULL;
		s->v[i].patch34 = NULL;
	}
}

void fm_synth_drum_mode(fm_synth_t *s, unsigned mode)
{
	if (mode > FM_DRUMS_NONE)
		return;
	if (mode != FM_DRUMS_RHYTHM && s->nvoices < FM_VOICES)
		fm_synth_rhythm(s, false);
	s->drums = (uint8_t)mode;
}

void fm_synth_program(fm_synth_t *s, unsigned chan, const fm_patch_t *p)
{
	if (chan < FM_CHANNELS)
		s->ch[chan].patch = p;
}

/* bank entry not filled in (an all-zero patch could never sound: attack rate 0) */
static bool instr_empty(const fm_instr_t *ins)
{
	for (unsigned i = 0; i < FM_PATCH_BYTES; i++)
		if (ins->p.r[i])
			return false;
	return true;
}

const fm_instr_t *fm_bank_instr(const fm_bank_t *b, bool perc, unsigned n)
{
	const fm_instr_t *ins = NULL;
	const fm_bank_ix_t *ix;

	if (!b)
		return NULL;
	if (perc) {
		if (n < FM_PERC_FIRST || n >= FM_PERC_FIRST + FM_PERC_COUNT)
			return NULL;
		n -= FM_PERC_FIRST;
		ix = b->perc_ix;
		if (!ix && b->perc)
			ins = &b->perc[n];
	} else {
		if (n > 127u)
			return NULL;
		ix = b->mel_ix;
		if (!ix && b->mel)
			ins = &b->mel[n];
	}
	if (ix && ix[n])
		ins = &b->pool[ix[n] - 1u];
	return ins && !instr_empty(ins) ? ins : NULL;
}

/* bank drum standing in for GM drum notes the bank lacks, by type (FM_DRUM_*) */
static const uint8_t s_perc_stand_in[FM_DRUMS] = { 36, 38, 45, 49, 42 };

/* the bank's instrument for GM drum note `note`: its own entry (pitch: its
 * fixed note and transpose), else the bank's drum of the same type (pitch:
 * the note's tom pitch, else the stand-in's fixed note); NULL if neither */
static const fm_instr_t *perc_instr(const fm_synth_t *s, unsigned note, unsigned *fixed, int *transpose)
{
	const fm_instr_t *ins;
	unsigned d;

	*fixed = 0;
	*transpose = 0;
	if (note < FM_PERC_FIRST || note >= FM_PERC_FIRST + FM_PERC_COUNT)
		return NULL;
	ins = fm_bank_instr(s->bank, true, note);
	if (ins) {
		*fixed = ins->fixed;
		*transpose = ins->transpose;
		return ins;
	}
	d = s_perc_map[note - FM_PERC_FIRST].drum;
	if (d == NO_DRUM || !(ins = fm_bank_instr(s->bank, true, s_perc_stand_in[d])))
		return NULL;
	*fixed = s_perc_map[note - FM_PERC_FIRST].pitch ? s_perc_map[note - FM_PERC_FIRST].pitch : ins->fixed;
	return ins;
}

/* the instrument a note on this channel plays; *transpose / *fixed from the
 * bank; *p34 = operators 3-4 of a 4-op instrument, else NULL */
static const fm_patch_t *chan_patch(const fm_synth_t *s, unsigned chan, unsigned note, int *transpose,
		unsigned *fixed, unsigned *flags, const fm_patch_t **p34)
{
	const fm_midi_chan_t *ch = &s->ch[chan];
	const fm_instr_t *ins = NULL;

	*transpose = 0;
	*fixed = 0;
	*flags = 0;
	*p34 = NULL;
	if (chan == FM_DRUM_CHAN && s->drums == FM_DRUMS_MELODIC) {
		ins = perc_instr(s, note, fixed, transpose);
		if (!ins)
			return NULL;
	} else if (ch->patch) {
		return ch->patch;
	} else if (!(ins = fm_bank_instr(s->bank, false, ch->program))) {
		return &g_fm_patches[s_family[ch->program >> 3]].p;
	} else {
		*transpose = ins->transpose;
		*fixed = ins->fixed;
	}
	*flags = ins->flags & ~FM_INSTR_4OP;
#if FM_OPL3
	if (ins->flags & FM_INSTR_4OP)
		*p34 = &ins[1].p;	/* sparse bank pool: the next entry (fm_bank.h) */
#endif
	return &ins->p;
}

/* TL byte (KSL kept) with extra attenuation in 0.75 dB steps */
static unsigned tl_add(unsigned ksltl, unsigned add)
{
	unsigned tl = (ksltl & 0x3Fu) + add;
	return (ksltl & 0xC0u) | (tl > 63u ? 63u : tl);
}

/* velocity, channel volume and expression: TL steps */
static unsigned level_att(const fm_synth_t *s, unsigned chan, unsigned vel)
{
	const fm_midi_chan_t *ch = &s->ch[chan];
	return (unsigned)s_att[vel & 0x7Fu] + s_att[ch->vol] + s_att[ch->expr];
}

/* Which operators the level goes on (bit j = operator j + 1): the heard ones.
 * 2-op: the carrier, and the modulator too if additive (unless the instrument
 * asks for the carrier only). 4-op: the algorithm's outputs (as fm_opl.c's
 * s_4op_heard), whatever the flag says. */
static unsigned heard_ops(const uint8_t *r, const uint8_t *r34, unsigned flags)
{
	static const uint8_t s_heard4[4] = { 0x8u, 0xAu, 0x9u, 0xDu };

	if (r34)
		return s_heard4[((r[FM_P_FBCNT] & 1u) << 1) | (r34[FM_P_FBCNT] & 1u)];
	return ((r[FM_P_FBCNT] & 1u) && !(flags & FM_INSTR_CARRIER_LEVEL)) ? 3u : 2u;
}

/* the level registers (0x40) of voice c's operators: 2, or 4 over its pair */
static void write_tls(fm_synth_t *s, unsigned c, const uint8_t *r, const uint8_t *r34, unsigned att,
		unsigned flags)
{
	unsigned heard = heard_ops(r, r34, flags);

	for (unsigned j = 0; j < (r34 ? 4u : 2u); j++) {
		unsigned tl = (j < 2u ? r : r34)[FM_P_MKSLTL + (j & 1u)];
		vwr(s, c, op_reg(0x40, j < 2u ? c : c + 3u, j & 1u), ((heard >> j) & 1u) ? tl_add(tl, att) : tl);
	}
}

/* the 0xC0 bytes of voice c (and of its pair's upper channel: its own CNT,
 * the pan of the lower one, which is the pair's) */
static void write_c0(fm_synth_t *s, unsigned c, unsigned chan, const uint8_t *r, const uint8_t *r34)
{
	vwr(s, c, ch_reg(0xC0, c), c0_byte(s, chan, r[FM_P_FBCNT]));
	if (r34)
		vwr(s, c, ch_reg(0xC0, c + 3u), c0_byte(s, chan, (r34[FM_P_FBCNT] & 0x0Fu) | (r[FM_P_FBCNT] & 0x30u)));
}

/* patch -> voice c's operator and C0 registers (r34: a 4-op patch's operators
 * 3-4, which go to channel c + 3) */
static void write_patch(fm_synth_t *s, unsigned c, unsigned chan, const uint8_t *r, const uint8_t *r34,
		unsigned att, unsigned flags)
{
	for (unsigned j = 0; j < (r34 ? 4u : 2u); j++) {
		const uint8_t *rj = j < 2u ? r : r34;
		unsigned cj = j < 2u ? c : c + 3u, k = j & 1u;
		vwr(s, c, op_reg(0x20, cj, k), rj[FM_P_MCHAR + k]);
		vwr(s, c, op_reg(0x60, cj, k), rj[FM_P_MARDR + k]);
		vwr(s, c, op_reg(0x80, cj, k), rj[FM_P_MSLRR + k]);
		vwr(s, c, op_reg(0xE0, cj, k), rj[FM_P_MWAVE + k]);
	}
	write_tls(s, c, r, r34, att, flags);
	write_c0(s, c, chan, r, r34);
}

/* voice pitch from its key, the channel's bend and vibrato; key bit as given */
static void voice_pitch(fm_synth_t *s, unsigned i, bool key)
{
	const fm_voice_t *v = &s->v[i];
	const fm_midi_chan_t *ch = &s->ch[v->chan];
	int32_t p = ((int32_t)v->key << 8) + ch->bend_q8;
	unsigned block, fnum;

	if (ch->mod)
		p += (int32_t)s->vib_q8 * ch->mod / 127;
	fm_opl_freq_to_fnum(fm_pitch_freq_q8(p), &block, &fnum);
	vwr(s, i, ch_reg(0xA0, i), fnum & 0xFFu);
	vwr(s, i, ch_reg(0xB0, i), (key ? 0x20u : 0u) | (block << 2) | (fnum >> 8));
}

static bool key_is_on(const fm_synth_t *s, unsigned i)
{
	return (vreg(s, i, ch_reg(0xB0, i)) & 0x20u) != 0;
}

static void key_off(fm_synth_t *s, unsigned i)
{
	s->v[i].keyed = false;
	s->v[i].sustained = false;
	vwr(s, i, ch_reg(0xB0, i), vreg(s, i, ch_reg(0xB0, i)) & ~0x20u);
}

/* steal order: released voices, then pedal-held, then held; oldest first */
static unsigned rank(const fm_voice_t *v)
{
	return !v->keyed ? 0u : v->sustained ? 1u : 2u;
}

/* what taking voice i costs: 0 free, then 1 + rank */
static unsigned cost(const fm_synth_t *s, unsigned i)
{
	return vsounding(s, i) ? 1u + rank(&s->v[i]) : 0u;
}

/* How much a free channel should be kept for something else, lowest first:
 * a 2-op note takes a channel that cannot pair, then an unpaired one, then
 * breaks a pair -- except the first bank's 6-8 while channel 10 plays rhythm
 * mode, which the first drum note takes (cutting what plays there), so those
 * come after the unpaired ones. A 4-op note takes a pair already set up
 * first. Only OPL3 has a choice. */
static unsigned keep(const fm_synth_t *s, unsigned c, bool four)
{
#if FM_OPL3
	if (four)
		return pair_on(s, c) ? 0u : 1u;
	if (pair_bit(c) < 0)
		return c < FM_OPL_CHANNELS_BANK && s->drums == FM_DRUMS_RHYTHM ? 2u : 0u;
	return pair_on(s, c) ? 3u : 1u;
#else
	(void)s;
	(void)c;
	(void)four;
	return 0u;
#endif
}

/* Voice for a note: a 2-op channel, or (four) a pair's lower channel. The
 * cheapest to take (cost); among free ones the least worth keeping, among
 * sounding ones the oldest. Taking a channel sets the pairing it needs
 * (0x104), keying off what played there. */
static unsigned pick_voice(fm_synth_t *s, unsigned chan, unsigned note, bool four)
{
	unsigned i, best = FM_VOICES, bc = 0, bk = 0;
	uint32_t bage = 0;

	/* same note still sounding on this channel (mono mode: any note) as the same
	 * kind of voice: retrigger it, cutting its release as a game driver
	 * re-keying its channel does */
	for (i = 0; i < FM_VOICES; i++)
		if (melodic(s, i) && vsounding(s, i) && s->v[i].chan == chan &&
				(s->ch[chan].mono || s->v[i].note == note) && (s->v[i].patch34 != NULL) == four &&
				(best == FM_VOICES || (int32_t)(s->v[i].age - s->v[best].age) > 0))
			best = i;
	if (best != FM_VOICES)
		return best;
	for (i = 0; i < FM_VOICES; i++) {
		unsigned c, k, o = i;

		if (!chan_usable(s, i))
			continue;
		if (four) {
#if FM_OPL3
			unsigned c2;
			if (pair_bit(i) < 0 || i % FM_OPL_CHANNELS_BANK >= 3u)
				continue;
			c = cost(s, i);
			/* an unpaired upper channel is a voice of its own: both go */
			if (!pair_on(s, i) && (c2 = cost(s, i + 3u)) != 0u &&
					(c2 > c || (c2 == c && (int32_t)(s->v[i + 3u].age - s->v[i].age) > 0))) {
				c = c2;
				o = i + 3u;
			}
#else
			continue;
#endif
		} else {
			o = owner(s, i);
			c = cost(s, o);
		}
		k = keep(s, i, four);
		if (best == FM_VOICES || c < bc ||
				(c == bc && (c ? (int32_t)(s->v[o].age - bage) < 0 : k < bk))) {
			best = i;
			bc = c;
			bk = k;
			bage = s->v[o].age;
		}
	}
	if (best == FM_VOICES)
		return best;	/* (cannot happen: channel 0 is always usable) */
	if (bc)
		s->steals++;
#if FM_OPL3
	if (pair_on(s, best) != four) {
		unsigned lo = owner(s, best), b = (unsigned)pair_bit(best);
		uint8_t m = vreg(s, best, FM_OPL_R_4OP);	/* best's chip's pairs */

		if (key_is_on(s, lo))
			key_off(s, lo);
		if (four) {
			if (key_is_on(s, lo + 3u))
				key_off(s, lo + 3u);
			s->v[lo + 3u].patch = NULL;	/* it is part of this voice now */
			s->v[lo + 3u].patch34 = NULL;
			vwr(s, best, FM_OPL_R_4OP, m | (1u << b));
		} else {
			s->v[lo].patch34 = NULL;	/* what is left of it releases as 2-op */
			vwr(s, best, FM_OPL_R_4OP, m & ~(1u << b));
		}
	}
#endif
	return best;
}

static void drum_note(fm_synth_t *s, unsigned note, unsigned vel);

void fm_synth_note_on(fm_synth_t *s, unsigned chan, unsigned note, unsigned vel)
{
	const fm_patch_t *p, *p34;
	fm_voice_t *v;
	unsigned c, fixed, flags;
	int transpose, key;

	if (chan >= FM_CHANNELS || note > 127u)
		return;
	if (!vel) {
		fm_synth_note_off(s, chan, note);
		return;
	}
	if (vel > 127u)
		vel = 127u;
	if (chan == FM_DRUM_CHAN && (s->drums == FM_DRUMS_RHYTHM || (s->drums == FM_DRUMS_MELODIC &&
			!(s->bank && (s->bank->perc || s->bank->perc_ix))))) {
		drum_note(s, note, vel);
		return;
	}
	p = chan_patch(s, chan, note, &transpose, &fixed, &flags, &p34);
	if (!p)
		return;
	key = fixed ? (int)fixed : (int)note + transpose;
	if (key < 0 || key > 127)
		return;
#if FM_OPL3
	for (unsigned k = 0; k < FM_SYNTH_CHIPS; k++)
		if (!fm_opl_opl3(chip(s, k)))
			fm_opl_write(chip(s, k), FM_OPL_R_NEW, 1u);	/* second bank, 4-op, pan (see FM_VOICES) */
#endif
	c = pick_voice(s, chan, note, p34 != NULL);

	/* a sounding voice releases first, so key-on is an edge: attack from where it is */
	if (key_is_on(s, c))
		key_off(s, c);
	write_patch(s, c, chan, p->r, p34 ? p34->r : NULL, level_att(s, chan, vel), flags);
	v = &s->v[c];
	v->patch = p;
	v->patch34 = p34;
	v->chan = (uint8_t)chan;
	v->note = (uint8_t)note;
	v->key = (uint8_t)key;
	v->vel = (uint8_t)vel;
	v->flags = (uint8_t)flags;
	v->age = ++s->age;
	v->keyed = true;
	v->sustained = false;
	voice_pitch(s, c, true);
}

void fm_synth_note_off(fm_synth_t *s, unsigned chan, unsigned note)
{
	if (chan >= FM_CHANNELS)
		return;
	for (unsigned i = 0; i < FM_VOICES; i++) {
		fm_voice_t *v = &s->v[i];
		if (!melodic(s, i) || !v->keyed || v->sustained || v->chan != chan || v->note != note)
			continue;
		if (s->ch[chan].sustain)
			v->sustained = true;
		else
			key_off(s, i);
	}
}

/* ---- controllers ---- */

/* voice i is sounding for MIDI channel chan (a melodic voice of its own) */
static bool chan_voice(const fm_synth_t *s, unsigned i, unsigned chan)
{
	return melodic(s, i) && s->v[i].chan == chan && vsounding(s, i);
}

static void chan_retune(fm_synth_t *s, unsigned chan)
{
	for (unsigned i = 0; i < FM_VOICES; i++)
		if (chan_voice(s, i, chan))
			voice_pitch(s, i, key_is_on(s, i));
}

static void chan_relevel(fm_synth_t *s, unsigned chan)
{
	for (unsigned i = 0; i < FM_VOICES; i++) {
		const fm_voice_t *v = &s->v[i];
		if (chan_voice(s, i, chan) && v->patch)
			write_tls(s, i, v->patch->r, v->patch34 ? v->patch34->r : NULL, level_att(s, chan, v->vel),
					v->flags);
	}
}

/* CC10 moved: voices without a pan of their own follow it */
static void chan_repan(fm_synth_t *s, unsigned chan)
{
#if FM_OPL3
	for (unsigned i = 0; i < FM_VOICES; i++) {
		const fm_voice_t *v = &s->v[i];
		if (chan_voice(s, i, chan) && v->patch)
			write_c0(s, i, chan, v->patch->r, v->patch34 ? v->patch34->r : NULL);
	}
#else
	(void)s;
	(void)chan;
#endif
}

static void chan_release(fm_synth_t *s, unsigned chan, bool pedal_only)
{
	for (unsigned i = 0; i < FM_VOICES; i++)
		if (melodic(s, i) && s->v[i].keyed && s->v[i].chan == chan && (!pedal_only || s->v[i].sustained))
			key_off(s, i);
}

/* all sound off: key off with the fastest release (the next note rewrites the patch) */
static void chan_cut(fm_synth_t *s, unsigned chan)
{
	for (unsigned i = 0; i < FM_VOICES; i++)
		if (chan_voice(s, i, chan)) {
			key_off(s, i);
			for (unsigned j = 0; j < (s->v[i].patch34 ? 4u : 2u); j++) {
				unsigned r = op_reg(0x80, j < 2u ? i : i + 3u, j & 1u);
				vwr(s, i, r, vreg(s, i, r) | 0x0Fu);
			}
		}
}

static void set_bend_q8(fm_midi_chan_t *ch)
{
	ch->bend_q8 = (int16_t)(((int32_t)ch->bend - 8192) * ch->bend_range / 8192);
}

void fm_synth_bend(fm_synth_t *s, unsigned chan, unsigned bend14)
{
	if (chan >= FM_CHANNELS)
		return;
	s->ch[chan].bend = (uint16_t)(bend14 & 0x3FFFu);
	set_bend_q8(&s->ch[chan]);
	chan_retune(s, chan);
}

static void reset_controllers(fm_synth_t *s, unsigned chan)
{
	fm_midi_chan_t *ch = &s->ch[chan];

	ch->mod = 0;
	ch->expr = 127;
	ch->bend = 8192;
	ch->bend_q8 = 0;
	ch->rpn = 0x3FFF;
	if (ch->sustain) {
		ch->sustain = false;
		chan_release(s, chan, true);
	}
	chan_retune(s, chan);
	chan_relevel(s, chan);
}

void fm_synth_cc(fm_synth_t *s, unsigned chan, unsigned cc, unsigned val)
{
	fm_midi_chan_t *ch;

	if (chan >= FM_CHANNELS)
		return;
	ch = &s->ch[chan];
	val &= 0x7Fu;
	switch (cc) {
	case 0:   ch->bank_msb = (uint8_t)val; break;
	case 32:  ch->bank_lsb = (uint8_t)val; break;
	case 1:
		ch->mod = (uint8_t)val;
		chan_retune(s, chan);
		break;
	case 7:
	case 11:
		if (cc == 7)
			ch->vol = (uint8_t)val;
		else
			ch->expr = (uint8_t)val;
		chan_relevel(s, chan);
		break;
	case 10:
		ch->pan = (uint8_t)val;
		chan_repan(s, chan);
		break;
	case 64: {
		bool on = val >= 64u;
		if (ch->sustain && !on)
			chan_release(s, chan, true);
		ch->sustain = on;
		break;
	}
	case 101: ch->rpn = (uint16_t)((ch->rpn & 0x7Fu) | (val << 7)); break;
	case 100: ch->rpn = (uint16_t)((ch->rpn & 0x3F80u) | val); break;
	case 98:
	case 99:  ch->rpn = 0x3FFF; break;	/* NRPN selected: data entry is not ours */
	case 6:	/* data entry MSB: RPN 0 = bend range, semitones */
		if (ch->rpn == 0) {
			ch->bend_range = (uint16_t)((val > 24u ? 24u : val) << 8);
			set_bend_q8(ch);
			chan_retune(s, chan);
		}
		break;
	case 38:	/* data entry LSB: RPN 0 cents */
		if (ch->rpn == 0) {
			ch->bend_range = (uint16_t)((ch->bend_range & 0xFF00u) + (val > 99u ? 99u : val) * 256u / 100u);
			set_bend_q8(ch);
			chan_retune(s, chan);
		}
		break;
	case 120: chan_cut(s, chan); break;
	case 121: reset_controllers(s, chan); break;
	case 126:
	case 127:	/* mono / poly mode (mono: one voice whatever the value); then all notes off */
		ch->mono = cc == 126u;
		/* fall through */
	case 123:
	case 124:
	case 125:	/* all notes off (also omni changes); the pedal still holds */
		for (unsigned i = 0; i < FM_VOICES; i++)
			if (melodic(s, i) && s->v[i].keyed && !s->v[i].sustained && s->v[i].chan == chan) {
				if (ch->sustain)
					s->v[i].sustained = true;
				else
					key_off(s, i);
			}
		break;
	default:  break;
	}
}

void fm_synth_program_change(fm_synth_t *s, unsigned chan, unsigned prog)
{
	if (chan >= FM_CHANNELS)
		return;
	s->ch[chan].program = (uint8_t)(prog & 0x7Fu);
	s->ch[chan].patch = NULL;
}

void fm_synth_midi(fm_synth_t *s, uint8_t status, uint8_t d1, uint8_t d2)
{
	unsigned chan = status & 0x0Fu;

	switch (status & 0xF0u) {
	case 0x80: fm_synth_note_off(s, chan, d1 & 0x7Fu); break;
	case 0x90: fm_synth_note_on(s, chan, d1 & 0x7Fu, d2 & 0x7Fu); break;
	case 0xB0: fm_synth_cc(s, chan, d1 & 0x7Fu, d2); break;
	case 0xC0: fm_synth_program_change(s, chan, d1); break;
	case 0xE0: fm_synth_bend(s, chan, (d1 & 0x7Fu) | ((d2 & 0x7Fu) << 7)); break;
	default:   break;	/* aftertouch, system messages */
	}
}

void fm_synth_reset(fm_synth_t *s)
{
	fm_synth_silence(s);
	if (s->nvoices < FM_VOICES)
		fm_synth_rhythm(s, false);
	for (unsigned c = 0; c < FM_CHANNELS; c++)
		chan_defaults(&s->ch[c]);
}

void fm_synth_all_off(fm_synth_t *s)
{
	for (unsigned c = 0; c < FM_CHANNELS; c++)
		s->ch[c].sustain = false;
	for (unsigned i = 0; i < FM_VOICES; i++)
		if (melodic(s, i) && s->v[i].keyed)
			key_off(s, i);
	if (rhythm_on(s))
		wr(s, 0xBD, fm_opl_reg(&s->opl, 0xBD) & ~0x1Fu);
}

void fm_synth_silence(fm_synth_t *s)
{
	for (unsigned k = 0; k < FM_SYNTH_CHIPS; k++)
		fm_opl_silence(chip(s, k));
	for (unsigned c = 0; c < FM_CHANNELS; c++)
		s->ch[c].sustain = false;
	for (unsigned i = 0; i < FM_VOICES; i++) {
		s->v[i].keyed = false;
		s->v[i].sustained = false;
	}
}

unsigned fm_synth_active(const fm_synth_t *s)
{
	unsigned n = 0;
	for (unsigned i = 0; i < FM_VOICES; i++)
		n += vsounding(s, i);
	return n;
}

unsigned fm_synth_keyed(const fm_synth_t *s)
{
	unsigned n = 0;
	for (unsigned i = 0; i < FM_VOICES; i++)
		n += melodic(s, i) && s->v[i].keyed ? 1u : 0u;
	return n;
}

void fm_synth_render(fm_synth_t *s, int16_t *out, unsigned n)
{
	unsigned t;

	s->lfo += s->lfo_inc * n;
	t = s->lfo >> 22;	/* triangle, -256..255 */
	s->vib_q8 = (int16_t)(((t < 512u ? (int)t - 256 : 767 - (int)t) * FM_MOD_DEPTH_Q8) / 256);
	for (unsigned i = 0; i < FM_VOICES; i++)
		if (s->v[i].patch && s->ch[s->v[i].chan].mod && melodic(s, i) && vsounding(s, i))
			voice_pitch(s, i, key_is_on(s, i));
	fm_opl_render(&s->opl, out, n);
#if FM_SYNTH_CHIPS > 1
	/* the other chips, summed in with saturation (every chip renders the same
	 * frame layout: fm_synth_stereo sets them together) */
	unsigned m = n * fm_opl_out_ch(&s->opl);
	for (unsigned k = 1; k < FM_SYNTH_CHIPS; k++) {
		fm_opl_render(chip(s, k), s->mix, n);
		for (unsigned j = 0; j < m; j++) {
			int32_t v = (int32_t)out[j] + s->mix[j];
			out[j] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
	}
#endif
}

/* ---- the chips ---- */

fm_opl_t *fm_synth_chip(fm_synth_t *s, unsigned k)
{
	return k < FM_SYNTH_CHIPS ? chip(s, k) : NULL;
}

void fm_synth_stereo(fm_synth_t *s, bool on)
{
	for (unsigned k = 0; k < FM_SYNTH_CHIPS; k++)
		fm_opl_stereo(chip(s, k), on);
}

void fm_synth_dc_block(fm_synth_t *s, bool on)
{
	for (unsigned k = 0; k < FM_SYNTH_CHIPS; k++)
		fm_opl_dc_block(chip(s, k), on);
}

void fm_synth_chips_reset(fm_synth_t *s)
{
	bool stereo = fm_opl_stereo_on(&s->opl), dc = fm_opl_dc_block_on(&s->opl);
	uint32_t fs_q8 = s->opl.fs_q8;

	fm_synth_silence(s);	/* the bookkeeping, before the registers go */
	for (unsigned k = 0; k < FM_SYNTH_CHIPS; k++)
		fm_opl_init(chip(s, k), fs_q8);
	fm_synth_stereo(s, stereo);
	fm_synth_dc_block(s, dc);
}

/* ---- rhythm mode ---- */

/* built-in drum sounds: operator registers 0x20, 0x40, 0x60, 0x80, 0xE0 by
 * (channel, operator). Percussive (EGT 0): they decay while keyed. */
static const struct {
	uint8_t ch, op, r[5];
} s_drum_ops[] = {
	{ 6, 0, { 0x01, 0x10, 0xF9, 0x09, 0x00 } },	/* bass drum modulator: fast-fading thump */
	{ 6, 1, { 0x01, 0x00, 0xF6, 0x68, 0x00 } },	/* bass drum carrier */
	{ 7, 0, { 0x01, 0x00, 0xF9, 0x09, 0x00 } },	/* hi-hat: short */
	{ 7, 1, { 0x01, 0x00, 0xF7, 0x57, 0x00 } },	/* snare */
	{ 8, 0, { 0x01, 0x00, 0xF6, 0x46, 0x00 } },	/* tom */
	{ 8, 1, { 0x01, 0x00, 0xF5, 0x05, 0x00 } },	/* top cymbal: long */
};
/* pitch per channel (Q8 Hz): bass drum; hi-hat + snare; tom + cymbal */
static const uint32_t s_drum_hz_q8[3] = { 60u << 8, 523u << 8, 196u << 8 };

/* drum -> 0xBD bit, and the (channel, operator) whose TL takes the velocity */
static const struct {
	uint8_t bit, ch, op;
} s_drum_map[FM_DRUMS] = {
	{ FM_RHY_BD, 6, 1 }, { FM_RHY_SD, 7, 1 }, { FM_RHY_TOM, 8, 0 }, { FM_RHY_TC, 8, 1 }, { FM_RHY_HH, 7, 0 },
};

static void set_drum_pitch(fm_synth_t *s, unsigned i, uint32_t freq_q8)
{
	unsigned block, fnum;

	fm_opl_freq_to_fnum(freq_q8, &block, &fnum);
	wr(s, 0xA6 + i, fnum & 0xFFu);
	wr(s, 0xB6 + i, (block << 2) | (fnum >> 8));	/* no channel key: 0xBD keys them */
}

/* one operator slot: registers 0x20, 0x40, 0x60, 0x80, 0xE0 */
static void drum_slot(fm_synth_t *s, unsigned ch, unsigned op, const uint8_t r[5])
{
	unsigned off = fm_opl_slot_off(ch, op);

	wr(s, 0x20 + off, r[0]);
	wr(s, 0x40 + off, r[1]);
	wr(s, 0x60 + off, r[2]);
	wr(s, 0x80 + off, r[3]);
	wr(s, 0xE0 + off, r[4]);
}

/* the built-in sound of drum d (the bass drum: both slots, and its C0) */
static void drum_builtin(fm_synth_t *s, unsigned d)
{
	for (unsigned i = 0; i < sizeof(s_drum_ops) / sizeof(s_drum_ops[0]); i++)
		if (s_drum_ops[i].ch == s_drum_map[d].ch && (d == FM_DRUM_BD || s_drum_ops[i].op == s_drum_map[d].op))
			drum_slot(s, s_drum_ops[i].ch, s_drum_ops[i].op, s_drum_ops[i].r);
	/* bass drum: FM, feedback 6 */
	wr(s, 0xC0 + s_drum_map[d].ch, c0_byte(s, FM_DRUM_CHAN, d == FM_DRUM_BD ? 0x0Cu : 0x00u));
	s->drum_tl[d] = fm_opl_reg(&s->opl, 0x40 + fm_opl_slot_off(s_drum_map[d].ch, s_drum_map[d].op));
	s->drum_bank &= (uint8_t)~(1u << d);
}

/* drum d from a bank patch, as AdLib rhythm-mode drivers load one: the bass
 * drum takes both operators, the other drums (one slot each) the patch's
 * first operator (bytes 0, 2, 4, 6, 8); C0 (feedback) goes to the drum's channel */
static void drum_patch(fm_synth_t *s, unsigned d, const uint8_t *p)
{
	uint8_t r[5];

	for (unsigned k = 0; k < 2; k++) {
		if (d != FM_DRUM_BD && k)
			break;
		for (unsigned j = 0; j < 5; j++)
			r[j] = p[FM_P_MCHAR + 2u * j + k];
		drum_slot(s, s_drum_map[d].ch, d == FM_DRUM_BD ? k : s_drum_map[d].op, r);
	}
	wr(s, 0xC0 + s_drum_map[d].ch, c0_byte(s, FM_DRUM_CHAN, p[FM_P_FBCNT]));
	s->drum_tl[d] = p[d == FM_DRUM_BD ? FM_P_CKSLTL : FM_P_MKSLTL];
	s->drum_bank |= (uint8_t)(1u << d);
}

void fm_synth_rhythm(fm_synth_t *s, bool on)
{
	uint8_t bd = fm_opl_reg(&s->opl, 0xBD) & 0xC0u;	/* keep LFO depths */
	unsigned i;

	if (!on) {
		wr(s, 0xBD, bd);
		s->nvoices = FM_VOICES;
		return;
	}
	for (i = 6; i < FM_OPL_CHANNELS_BANK; i++) {
		key_off(s, i);
		s->v[i].patch = NULL;
		s->v[i].patch34 = NULL;
	}
	for (i = 0; i < FM_DRUMS; i++)
		drum_builtin(s, i);
	for (i = 0; i < 3; i++)
		set_drum_pitch(s, i, s_drum_hz_q8[i]);
	s->drum_bank_hz = 0;
	wr(s, 0xBD, bd | FM_RHY_ON);
	s->nvoices = FM_VOICES - 3u;
}

/* hit with extra attenuation (TL steps) */
static void drum_hit(fm_synth_t *s, unsigned drum, unsigned att)
{
	uint8_t bd = fm_opl_reg(&s->opl, 0xBD);
	unsigned off = fm_opl_slot_off(s_drum_map[drum].ch, s_drum_map[drum].op);

	wr(s, 0x40 + off, tl_add(s->drum_tl[drum], att));
	/* key bit off then on: a fresh hit even if still keyed */
	wr(s, 0xBD, bd & ~s_drum_map[drum].bit);
	wr(s, 0xBD, bd | s_drum_map[drum].bit);
}

void fm_synth_drum(fm_synth_t *s, unsigned drum, unsigned vel)
{
	if (drum >= FM_DRUMS || !(fm_opl_reg(&s->opl, 0xBD) & FM_RHY_ON) || !vel)
		return;
	drum_hit(s, drum, s_att[vel > 127u ? 127u : vel]);
}

/* GM drum note on channel 10 in rhythm mode (switched on by the first one).
 * A bank drum (perc_instr) loads its patch into the drum's slot(s) and, with
 * a fixed note, tunes the drum's channel (shared: hi-hat + snare, tom +
 * cymbal), as a game driver does; without one the built-in sound plays. */
static void drum_note(fm_synth_t *s, unsigned note, unsigned vel)
{
	const fm_instr_t *ins;
	unsigned d, c, fixed;
	int transpose;

	if (note < FM_PERC_FIRST || note >= FM_PERC_FIRST + FM_PERC_COUNT)
		return;
	d = s_perc_map[note - FM_PERC_FIRST].drum;
	if (d == NO_DRUM)
		return;
	ins = perc_instr(s, note, &fixed, &transpose);
	if (!(fm_opl_reg(&s->opl, 0xBD) & FM_RHY_ON))
		fm_synth_rhythm(s, true);
	c = s_drum_map[d].ch - 6u;
	if (ins) {
		drum_patch(s, d, ins->p.r);
		if (fixed) {
			int n = (int)fixed + transpose;
			set_drum_pitch(s, c, fm_note_freq_q8(n < 0 ? 0u : n > 127 ? 127u : (unsigned)n));
			s->drum_bank_hz |= (uint8_t)(1u << c);
		}
	} else {
		if (s->drum_bank & (1u << d))
			drum_builtin(s, d);
		if (s->drum_bank_hz & (1u << c)) {
			set_drum_pitch(s, c, s_drum_hz_q8[c]);
			s->drum_bank_hz &= (uint8_t)~(1u << c);
		}
		if (s_perc_map[note - FM_PERC_FIRST].pitch)	/* toms are pitched (the cymbal follows) */
			set_drum_pitch(s, 2, fm_note_freq_q8(s_perc_map[note - FM_PERC_FIRST].pitch));
	}
	drum_hit(s, d, level_att(s, FM_DRUM_CHAN, vel));
}
