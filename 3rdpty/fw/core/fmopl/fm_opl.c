/* OPL2 register-level FM core -- see fm_opl.h */
#include <string.h>
#include "fm_op.h"
#include "fm_opl.h"

/* MULT register -> multiple * 2 */
static const uint8_t s_mul2[16] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };

/* KSL: attenuation by F-number top 4 bits, 0.75 dB units as if block were 8;
 * each block lower is 6 dB less (YM3812 manual table). */
static const uint8_t s_ksl_rom[16] = { 0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64 };
/* KSL register 1..3 = 3, 1.5, 6 dB/octave: shift of the 6 dB/octave value */
static const uint8_t s_ksl_shift[4] = { 0, 1, 2, 0 };

/* phase increment per output sample for F-number, block and MULT */
static uint32_t calc_inc(const fm_opl_t *o, unsigned fnum, unsigned block, unsigned mul2)
{
	return (uint32_t)(((uint64_t)((uint32_t)fnum << block) * mul2 * o->k_inc) >> 16);
}

void fm_opl_freq_to_fnum(uint32_t freq_q8, unsigned *block, unsigned *fnum)
{
	const uint64_t den = (uint64_t)FM_OPL_CLOCK_HZ * 256u;
	unsigned b = 0;
	uint64_t f;

	for (;;) {
		/* fnum = f * 2^(20 - b) / 49716, rounded */
		f = (((uint64_t)freq_q8 << (20u - b)) + den / 2u) / den;
		if (f < 1024u || b == 7u)
			break;
		b++;
	}
	*block = b;
	*fnum = f > 1023u ? 1023u : (unsigned)f;
}

/* recompute a slot from its registers and its channel's frequency */
static void slot_update(fm_opl_t *o, unsigned c, unsigned k)
{
	fm_chan_t *ch = &o->ch[c];
	fm_slot_t *s = &ch->op[k];
	unsigned off = fm_opl_chan_bank(c) + fm_opl_slot_off(c, k);
	uint8_t r20 = o->reg[0x20 + off], r40 = o->reg[0x40 + off];
	uint8_t r60 = o->reg[0x60 + off], r80 = o->reg[0x80 + off];
	unsigned keycode = ch->block * 2u + ((ch->fnum >> ((o->reg[0x08] & 0x40u) ? 8u : 9u)) & 1u);
	unsigned ks = (r20 & 0x10u) ? keycode : keycode >> 2;
	unsigned att = (r40 & 0x3Fu) * 4u;	/* TL: 0.75 dB = 4 units */
	unsigned ksl = r40 >> 6;
	/* Waveform select is 2 bits behind WSE on an OPL2; with NEW set it is 3
	 * bits and WSE no longer gates it. */
#if FM_OPL3
	unsigned wave = fm_opl_opl3(o) ? o->reg[0xE0 + off] & 7u
			: ((o->reg[0x01] & 0x20u) ? o->reg[0xE0 + off] & 3u : 0u);
#else
	unsigned wave = (o->reg[0x01] & 0x20u) ? o->reg[0xE0 + off] & 3u : 0u;
#endif
	uint8_t ar = fm_env_rate(r60 >> 4, ks), dr = fm_env_rate(r60 & 15u, ks), rr = fm_env_rate(r80 & 15u, ks);
	bool hold = (r20 & 0x20u) != 0;
	fm_env_t *e = &s->env;

	s->inc = calc_inc(o, ch->fnum, ch->block, s_mul2[r20 & 15u]);

	if (ksl) {
		int kv = (int)s_ksl_rom[ch->fnum >> 6] * 4 - (8 - (int)ch->block) * 32;
		if (kv > 0)
			att += (unsigned)kv >> s_ksl_shift[ksl];
	}
	s->atten = (uint16_t)att;

	/* Waves as masks on the 10-bit phase: zero, mirror (quarter), sign.
	 * 0 sine, 1 half (zero 2nd half), 2 abs (no sign), 3 quarter (zero odd
	 * quarters, no mirror). OPL3 adds 4 and 5, which are 0 and 2 read at
	 * double speed and silent through the second half, and 6 and 7, whose
	 * magnitude does not come from the sine table at all.
	 * mmask is 0x100 for every wave that reads the sine table, except wave 3,
	 * where 0 is unobservable: its zmask is 0x100, so any phase with that bit
	 * set returns 0 before the mirror is looked at. FM_OPT_REGS=1 relies on
	 * that and mirrors on the constant 0x100 (op_out); keep it exact. */
	s->dsh = 0;
	s->wmode = FM_W_SIN;
	switch (wave) {
	case 1:  s->zmask = 0x200u; s->mmask = 0x100u; s->smask = 0;      break;
	case 2:  s->zmask = 0;      s->mmask = 0x100u; s->smask = 0;      break;
	case 3:  s->zmask = 0x100u; s->mmask = 0;      s->smask = 0;      break;
#if FM_OPL3
#if FM_OPT_REGS
	case 4:  s->zmask = 0x200u; s->mmask = 0x100u; s->smask = 0x200u;
		 s->wmode = FM_W_SIN2; break;
	case 5:  s->zmask = 0x200u; s->mmask = 0x100u; s->smask = 0;
		 s->wmode = FM_W_SIN2; break;
#else
	case 4:  s->zmask = 0x200u; s->mmask = 0x100u; s->smask = 0x200u;
		 s->dsh = 1; break;
	case 5:  s->zmask = 0x200u; s->mmask = 0x100u; s->smask = 0;
		 s->dsh = 1; break;
#endif
	case 6:  s->zmask = 0;      s->mmask = 0;      s->smask = 0x200u;
		 s->wmode = FM_W_FLAT; break;
	case 7:  s->zmask = 0;      s->mmask = 0;      s->smask = 0x200u;
		 s->wmode = FM_W_SAW; break;
#endif
	default: s->zmask = 0;      s->mmask = 0x100u; s->smask = 0x200u; break;
	}

	if (e->fs_q8 != o->fs_q8 || e->ar != ar || e->dr != dr || e->rr != rr || e->hold != hold
			|| e->sl != ((r80 >> 4) == 15u ? 31u * 16u : (r80 >> 4) * 16u)) {
		fm_env_setup(e, o->fs_q8, ar, dr, rr, r80 >> 4, hold);
		if (e->stage == FM_EG_SUSTAIN && !hold)
			e->stage = FM_EG_RELEASE;	/* EGT cleared: decay on at RR */
		fm_env_retune(e);
	}
}

#if FM_OPL3
/* ---- 4-operator mode (0x104) ----
 *
 * Bit b of 0x104 welds channel n to n+3, where n = b for b < 3 and n = b + 6
 * for b >= 3: ch0+3, ch1+4, ch2+5, ch9+12, ch10+13, ch11+14. Six pairs at
 * most; channels 6/7/8 of either bank are never eligible (in the first bank
 * they are also the rhythm channels). A pair's operators are numbered
 * op1 = first channel's modulator, op2 its carrier, op3 = partner's
 * modulator, op4 its carrier. The partner has no voice of its own while
 * paired: its key bit and its pitch registers go latent and come back when
 * the pair is broken. See `mem:design/opl3_plan` for the verified table. */

/* 0x104 bit for the pair a channel belongs to, or -1 if it cannot be 4-op */
static int pair_bit(unsigned c)
{
	unsigned cl = c % FM_OPL_CHANNELS_BANK;

	return cl >= 6u ? -1 : (int)(cl % 3u + (c >= FM_OPL_CHANNELS_BANK ? 3u : 0u));
}

static bool pair_on(const fm_opl_t *o, unsigned c)
{
	int b = pair_bit(c);

	/* the mask means nothing until NEW is set: the chip is an OPL2 until then */
	return b >= 0 && fm_opl_opl3(o) && ((o->reg[FM_OPL_R_4OP] >> b) & 1u);
}

/* the lower channel of an active pair drives it; the upper one goes quiet */
static bool is_4op_first(const fm_opl_t *o, unsigned c)
{
	return pair_on(o, c) && (c % FM_OPL_CHANNELS_BANK) < 3u;
}

static bool is_4op_second(const fm_opl_t *o, unsigned c)
{
	return pair_on(o, c) && (c % FM_OPL_CHANNELS_BANK) >= 3u;
}

/* which of op1..op4 reach the output, per algorithm (bit 0 = op1) */
static const uint8_t s_4op_heard[4] = { 0x8u, 0xAu, 0x9u, 0xDu };

/* algorithm = both CNT bits: the first channel's, then the partner's */
static unsigned pair_alg(const fm_opl_t *o, unsigned c)
{
	return (unsigned)((o->ch[c].cnt << 1) | o->ch[c + 3u].cnt);
}

/* a 4-op voice is audible while any operator that reaches the output is */
static bool pair_sounding(const fm_opl_t *o, unsigned c)
{
	unsigned heard = s_4op_heard[pair_alg(o, c)];

	for (unsigned j = 0; j < 4; j++)
		if (((heard >> j) & 1u)
				&& o->ch[c + (j < 2u ? 0u : 3u)].op[j & 1u].env.stage != FM_EG_OFF)
			return true;
	return false;
}
#endif /* FM_OPL3 */

/* a channel's own registers (0xA0/0xB0/0xC0) live at its bank + its index there */
static unsigned chan_reg(unsigned c)
{
#if FM_OPL3
	return fm_opl_chan_bank(c) + c % FM_OPL_CHANNELS_BANK;
#else
	return c;
#endif
}

static void chan_update(fm_opl_t *o, unsigned c)
{
	fm_chan_t *ch = &o->ch[c];
	unsigned r = chan_reg(c);

	ch->fnum = (uint16_t)(o->reg[0xA0 + r] | ((o->reg[0xB0 + r] & 3u) << 8));
	ch->block = (uint8_t)((o->reg[0xB0 + r] >> 2) & 7u);
#if FM_OPL3
	/* All four operators of a 4-op voice run at the FIRST channel's pitch;
	 * the partner's own 0xA0/0xB0 stay latent (still in reg[], so breaking
	 * the pair brings them back) and each operator still applies its MULT. */
	if (is_4op_second(o, c)) {
		ch->fnum = o->ch[c - 3u].fnum;
		ch->block = o->ch[c - 3u].block;
	}
#endif
	slot_update(o, c, 0);
	slot_update(o, c, 1);
}

/* key bit on/off; the slot is keyed while any bit is set. Key-on restarts the
 * phase and attacks from the current level, like the chip. */
static void slot_key(fm_slot_t *s, uint8_t bit, bool on)
{
	uint8_t old = s->key;

	s->key = (uint8_t)(on ? old | bit : old & ~bit);
	if (!old && s->key) {
		s->phase = 0;
		fm_env_key_on(&s->env);
	} else if (old && !s->key)
		fm_env_key_off(&s->env);
}

static void rhythm_keys(fm_opl_t *o, uint8_t v)
{
	bool on = (v & FM_RHY_ON) != 0;

	slot_key(&o->ch[7].op[0], 2, on && (v & FM_RHY_HH));
	slot_key(&o->ch[8].op[1], 2, on && (v & FM_RHY_TC));
	slot_key(&o->ch[8].op[0], 2, on && (v & FM_RHY_TOM));
	slot_key(&o->ch[7].op[1], 2, on && (v & FM_RHY_SD));
	slot_key(&o->ch[6].op[0], 2, on && (v & FM_RHY_BD));
	slot_key(&o->ch[6].op[1], 2, on && (v & FM_RHY_BD));
}

void fm_opl_init(fm_opl_t *o, uint32_t fs_q8)
{
	memset(o, 0, sizeof(*o));
	o->fs_q8 = fs_q8;
	o->k_inc = (uint32_t)(((uint64_t)FM_OPL_CLOCK_HZ << 35) / fs_q8);
	o->clk_q16 = (uint32_t)(((uint64_t)FM_OPL_CLOCK_HZ << 24) / fs_q8);
	o->noise = 1;
#if FM_DC_BLOCK
	/* DC blocker corner fc = fs / (2 pi 2^k): k is the power of two nearest
	 * (in log terms) to fs / 32, i.e. fc ~5 Hz (32 kHz: k 10, 4.97 Hz; 44.1
	 * kHz: k 10, 6.9 Hz; 48 kHz: k 11, 3.7 Hz) */
	{
		uint32_t r = (fs_q8 >> 8) / 32u;
		uint32_t t = r + ((r * 53u) >> 7);	/* r * sqrt 2 */

		while ((2u << o->dc_k) <= t && o->dc_k < 16u)
			o->dc_k++;
	}
#endif
	for (unsigned c = 0; c < FM_OPL_CHANNELS; c++)
		for (unsigned k = 0; k < 2; k++) {
			o->ch[c].op[k].env.level = FM_EG_MAX << 16;
			slot_update(o, c, k);
		}
}

void fm_opl_write(fm_opl_t *o, uint16_t reg, uint8_t val)
{
	unsigned lo = reg & 0xFFu;	/* register within its bank */
	unsigned first;			/* first channel of that bank */
	uint8_t old;
	unsigned c;

	if (reg >= FM_OPL_REGS)
		return;			/* no such bank in this build */
	old = o->reg[reg];
	o->reg[reg] = val;
	first = (reg & FM_OPL_BANK1) ? FM_OPL_CHANNELS_BANK : 0u;
	switch (lo & 0xE0u) {
	case 0x20:
	case 0x40:
	case 0x60:
	case 0x80:
	case 0xE0: {
		unsigned off = lo & 0x1Fu;
		if (off < 0x16u && (off & 7u) < 6u)
			slot_update(o, first + (off >> 3) * 3u + (off & 7u) % 3u, (off & 7u) / 3u);
		break;
	}
	case 0xA0:
		/* rhythm lives in the first bank only (there is one drum section) */
		if (lo == 0xBD) {
			if (!first)
				rhythm_keys(o, val);
			break;
		}
		c = lo & 0x0Fu;
		if (c >= FM_OPL_CHANNELS_BANK)
			break;
		c += first;
#if FM_OPL3
		/* the upper half of a pair ignores its own pitch and key while
		 * welded; the value stays in reg[] for when the pair breaks */
		if (is_4op_second(o, c))
			break;
#endif
		chan_update(o, c);
#if FM_OPL3
		if (is_4op_first(o, c))
			chan_update(o, c + 3u);		/* partner follows this pitch */
#endif
		if (lo & 0x10u) {	/* 0xB0: key */
			bool on = (val & 0x20u) != 0;

			slot_key(&o->ch[c].op[0], 1, on);
			slot_key(&o->ch[c].op[1], 1, on);
#if FM_OPL3
			if (is_4op_first(o, c)) {	/* keys all four operators */
				slot_key(&o->ch[c + 3u].op[0], 1, on);
				slot_key(&o->ch[c + 3u].op[1], 1, on);
			}
#endif
		}
		break;
	case 0xC0:
		c = lo & 0x1Fu;
		if (c < FM_OPL_CHANNELS_BANK) {
			c += first;
			o->ch[c].fb = (uint8_t)((val >> 1) & 7u);
			o->ch[c].cnt = (uint8_t)(val & 1u);
		}
		break;
	default:
		/* WSE (0x01 bit 5) or NTS (0x08 bit 6) changed: every slot. NEW
		 * (0x105 bit 0) brings the second bank's channels in or out, and
		 * they may have been programmed while it was off. Re-pairing
		 * (0x104) moves which pitch each channel follows, so it needs the
		 * same sweep; channels are re-derived in order and a partner is
		 * always above its first channel, so it sees the new pitch.
		 * Envelopes and phases are untouched, as on the chip. */
		if ((!first && ((lo == 0x01 && ((old ^ val) & 0x20u))
				|| (lo == 0x08 && ((old ^ val) & 0x40u))))
				|| (reg == FM_OPL_R_NEW && ((old ^ val) & 1u))
				|| (reg == FM_OPL_R_4OP && ((old ^ val) & 0x3Fu)))
			for (c = 0; c < FM_OPL_CHANNELS; c++)
				chan_update(o, c);
		break;
	}
}

void fm_opl_silence(fm_opl_t *o)
{
	for (unsigned c = 0; c < FM_OPL_CHANNELS; c++) {
		o->reg[0xB0 + chan_reg(c)] &= (uint8_t)~0x20u;
		for (unsigned k = 0; k < 2; k++) {
			fm_slot_t *s = &o->ch[c].op[k];
			s->key = 0;
			s->env.stage = FM_EG_OFF;
			s->env.level = FM_EG_MAX << 16;
			s->env.step = 0;
		}
	}
	o->reg[0xBD] &= (uint8_t)~0x1Fu;
}

void fm_opl_cut_released(fm_opl_t *o)
{
	for (unsigned c = 0; c < FM_OPL_CHANNELS; c++)
		for (unsigned k = 0; k < 2; k++) {
			fm_slot_t *s = &o->ch[c].op[k];
			if (!s->key) {
				s->env.stage = FM_EG_OFF;
				s->env.level = FM_EG_MAX << 16;
				s->env.step = 0;
			}
		}
}

static bool rhythm_on(const fm_opl_t *o)
{
	return (o->reg[0xBD] & FM_RHY_ON) != 0;
}

bool fm_opl_sounding(const fm_opl_t *o, unsigned c)
{
	const fm_chan_t *ch;
	bool mod, car;

	if (c >= fm_opl_channels(o))
		return false;		/* no such channel, or NEW is off */
#if FM_OPL3
	if (is_4op_second(o, c))
		return false;		/* no voice of its own while paired */
	if (is_4op_first(o, c))
		return pair_sounding(o, c);
#endif
	ch = &o->ch[c];
	mod = ch->op[0].env.stage != FM_EG_OFF;
	car = ch->op[1].env.stage != FM_EG_OFF;
	if (rhythm_on(o) && c >= 6u && c < FM_OPL_CHANNELS_BANK)
		return c == 6u ? car : mod || car;
	return car || (ch->cnt && mod);
}

/* ---- rendering ---- */

/* FM_NOINLINE keeps a function out of line where that was measured to matter.
 * MSVC spells it differently and takes it in the same place; a compiler with
 * neither spelling still compiles, it just may inline where we asked it not
 * to, which costs flash rather than correctness. (This file is built with
 * MSVC too, where an unguarded __attribute__ stops the build dead.) */
#if defined(__GNUC__)
#define FM_INLINE static inline __attribute__((always_inline))
#define FM_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define FM_INLINE static inline
#define FM_NOINLINE __declspec(noinline)
#else
#define FM_INLINE static inline
#define FM_NOINLINE
#endif

/* smask as op_out takes it: FM_OPT_REGS=1 packs it above bit 15 so that it
 * can share a register with zmask (every caller ORs the two or passes both) */
#if FM_OPT_REGS
#define OP_SM(smask) ((uint32_t)(smask) << 16)
#else
#define OP_SM(smask) ((uint32_t)(smask))
#endif

#if FM_OPT_LIN
/* Linear gain, Q17 (0..131072), of an attenuation in 1/256 octave; 0 when
 * silent. Once per sub-block and end point, not per sample. */
/* Out of line on purpose: it runs once per sub-block, and inlined it was
 * copied into every op_pass instance and unswitched loop copy (~1 KB flash on
 * the F103, MEASURED). */
static FM_NOINLINE uint32_t lin_gain(uint32_t a)
{
	return a >= FM_ATTEN_SILENT ? 0u : (uint32_t)(g_fm_exp[a & 0xFFu] >> (a >> 8)) << 6;
}
#endif

/* one operator sample: 10-bit phase, wave masks, and the attenuation in 1/256
 * octave (FM_OPT_LIN=1: the linear gain, lin_gain) */
FM_INLINE int32_t op_out(uint32_t p, uint32_t att, uint32_t zm, uint32_t mm, uint32_t sm,
		unsigned dsh, unsigned wmode)
{
	uint32_t q, a;
	int32_t mag;

	if (p & zm)		/* silent part of the cycle (waves 1, 3, 4, 5) */
		return 0;
#if FM_OPL3 && FM_OPT_REGS
	(void)dsh;		/* the doubling is a wave mode: the FM_W_SIN loops carry no shift */
	if (wmode == FM_W_SIN2)
		p <<= 1;	/* waves 4 and 5 read the phase at double speed */
#elif FM_OPL3
	p <<= dsh;		/* waves 4 and 5 read the phase at double speed */
#else
	(void)dsh;
	(void)wmode;		/* an OPL2 build keeps the plain sine path */
#endif
	q = p & 0xFFu;
#if FM_OPT_REGS
	/* Every wave that reads the sine table mirrors on bit 0x100 (mmask is
	 * 0x100 for waves 0, 1, 2, 4, 5; wave 3's 0 is unobservable, its zmask
	 * 0x100 having returned above; FLAT and SAW never use q), so the loop
	 * tests an immediate and mm is not live. */
	(void)mm;
	if (p & 0x100u)
		q ^= 0xFFu;
#else
	if (p & mm)
		q ^= 0xFFu;
#endif
#if FM_OPT_LIN
	/* Same three loop-invariant tests as below. S is Q14 magnitude, g Q17
	 * gain: S * g < 2^31, and >> 20 leaves the 0..2048 of the log path. */
#if FM_OPL3
	if (wmode <= FM_W_SIN2)
		a = g_fm_sin[q];
	else {
		a = (p & 0x1FFu) * ((unsigned)(wmode - FM_W_FLAT) * FM_SAW_SLOPE);
		a = (uint32_t)(g_fm_exp[a & 0xFFu] >> (a >> 8)) << 3;
	}
#else
	a = g_fm_sin[q];
#endif
	mag = (int32_t)((a * att) >> 20);
#else
#if FM_OPL3 && FM_OPT_REGS
	/* Three loop-invariant tests in all (fb, SIN2, this one), as without
	 * FM_OPT_REGS: GCC 12 -O3 unswitches op_pass on at most three, and
	 * with a fourth it left wmode tests inside the sine loops (MEASURED).
	 * So FLAT and SAW share one branch: the ramp times 0 (wave 6) or
	 * FM_SAW_SLOPE (wave 7), a hoisted constant in their loop copy only. */
	a = (wmode <= FM_W_SIN2 ? g_fm_logsin[q]
			: (p & 0x1FFu) * ((unsigned)(wmode - FM_W_FLAT) * FM_SAW_SLOPE)) + att;
#elif FM_OPL3
	a = (wmode == FM_W_SIN ? g_fm_logsin[q]
			: wmode == FM_W_FLAT ? 0u
			: (p & 0x1FFu) * FM_SAW_SLOPE) + att;
#else
	a = g_fm_logsin[q] + att;
#endif
	if (a >= FM_ATTEN_SILENT)
		return 0;
	mag = (int32_t)(g_fm_exp[a & 0xFFu] >> (a >> 8));
#endif
#if FM_OPT_REGS
	/* sm is OP_SM-packed above bit 15, so op_pass can hand the same word as
	 * zm and sm: one live value for the two masks (the zero test above is
	 * unchanged: p is 10 bits, the packed sm has no bits there). */
	return ((p << 16) & sm) ? -mag : mag;
#else
	return (p & sm) ? -mag : mag;
#endif
}

/* One operator over n samples, one pass (few live values: stays in registers).
 *   fb_use: phase modulation comes from this channel's own feedback (ch->fb)
 *           rather than pm[], and the feedback history is kept
 *   add:    add into out[] (heard) instead of overwriting it (feeds the next
 *           stage)
 * pm[] is the previous stage's output, NULL for none. A 4-op chain may pass the
 * SAME buffer as pm and out: pm[i] is read before out[i] is written, so that is
 * safe, which is why no second scratch buffer is needed.
 *
 * 2-op uses (fb_use, add) = (true, false) for the modulator and (false, true)
 * for the carrier; 4-op also needs (true, true) and (false, false). */
FM_INLINE void op_pass(fm_chan_t *ch, fm_slot_t *o, uint32_t inc, uint32_t att,
		const int32_t *pm, int32_t *out, unsigned n, const bool fb_use, const bool add)
{
#if FM_OPT_REGS
	/* sm packed above zm: one register for both (see op_out) */
	uint32_t ph = o->phase, zm = o->zmask | OP_SM(o->smask), mm = o->mmask;
	uint32_t sm = zm;
#else
	uint32_t ph = o->phase, zm = o->zmask, mm = o->mmask, sm = o->smask;
#endif
	unsigned dsh = o->dsh, wmode = o->wmode;
	unsigned sh = ch->fb ? 8u - ch->fb : 0u;
	bool fb = fb_use && ch->fb;
	int32_t f1 = ch->fb1, f2 = ch->fb2;

#if FM_OPT_LIN
	/* each sub-block's end gain is the next one's start: looked up once */
	uint32_t g = lin_gain((o->env.level >> 13) + att);
#endif
	for (unsigned i = 0; i < n;) {
		unsigned k = n - i < FM_EG_SUB ? n - i : FM_EG_SUB;
		/* envelope at control rate, linear in between; Q16 level >> 13 = 1/256 oct */
#if FM_OPT_LIN
		/* gain at both ends of the sub-block, stepped linearly between */
		uint32_t l1 = fm_env_advance(&o->env, k);
		uint32_t g1 = lin_gain((l1 >> 13) + att);
		int32_t dg = ((int32_t)g1 - (int32_t)g) / (int32_t)k;
#else
		int32_t l = (int32_t)o->env.level;
		int32_t d = ((int32_t)fm_env_advance(&o->env, k) - l) / (int32_t)k;
#endif
#if FM_OPT_LIN
#elif FM_OPT_REGS
		/* att folded into the ramp: (l + (att << 13)) >> 13 == (l >> 13) + att
		 * exactly, as l stays between two non-negative levels (<= FM_EG_MAX
		 * << 16 < 2^25) and att < 2^13, so the sum never carries past bit 31;
		 * one shift per sample, and att is not live in the loop. */
		uint32_t lu = (uint32_t)l + (att << 13);
#endif

		for (unsigned e = i + k; i < e; i++) {
			uint32_t p = ph >> 22;
			int32_t x;
			if (fb)
				p += (uint32_t)((f1 + f2) >> sh);
			else if (pm)
				p += (uint32_t)(pm[i] * 2);
#if FM_OPT_LIN
			x = op_out(p & 0x3FFu, g, zm, mm, sm, dsh, wmode);
#elif FM_OPT_REGS
			x = op_out(p & 0x3FFu, lu >> 13, zm, mm, sm, dsh, wmode);
#else
			x = op_out(p & 0x3FFu, ((uint32_t)l >> 13) + att, zm, mm, sm, dsh, wmode);
#endif
			if (fb_use) {
				f2 = f1;
				f1 = x;
			}
			if (add)
				out[i] += x;
			else
				out[i] = x;
			ph += inc;
#if FM_OPT_LIN
			g = (uint32_t)((int32_t)g + dg);
#elif FM_OPT_REGS
			lu += (uint32_t)d;
#else
			l += d;
#endif
		}
#if FM_OPT_LIN
		g = g1;		/* exact end value, no truncation drift */
#endif
	}
	o->phase = ph;
	if (fb_use) {
		ch->fb1 = f1;
		ch->fb2 = f2;
	}
}

typedef struct {
	uint32_t am;		/* tremolo, 0.1875 dB units */
	unsigned vpos;		/* vibrato step 0..7 */
	unsigned vsh;		/* vibrato depth shift: 0 deep (14 cents), 1 shallow (7 cents) */
} lfo_t;

/* slot increment and attenuation (1/256 octave) with the LFOs applied */
static void slot_mod(const fm_opl_t *o, const fm_chan_t *ch, const fm_slot_t *s, uint8_t r20,
		const lfo_t *lfo, uint32_t *inc, uint32_t *att)
{
	*inc = s->inc;
	if ((r20 & 0x40u) && (lfo->vpos & 3u)) {
		/* vibrato: F-number +- (fnum >> 7) in 8 steps (0, 1/2, 1, 1/2, 0, -1/2, ...) */
		unsigned r = ((ch->fnum >> 7) & 7u) >> ((lfo->vpos & 1u) + lfo->vsh);
		if (r) {
			unsigned f = (lfo->vpos & 4u) ? ch->fnum - r : ch->fnum + r;
			*inc = calc_inc(o, f, ch->block, s_mul2[r20 & 15u]);
		}
	}
	*att = ((uint32_t)s->atten + ((r20 & 0x80u) ? lfo->am : 0u)) << 3;
}

/* OPL3 panning, 0xC0 bit 4 left, bit 5 right: 3 both sides (and always, for
 * OPL2), 1 left only, 2 right only, 0 not connected at all. */
static unsigned pan_bits(const fm_opl_t *o, unsigned c)
{
#if FM_OPL3
	if (fm_opl_opl3(o))
		return (o->reg[0xC0 + chan_reg(c)] >> 4) & 3u;
#else
	(void)o;
	(void)c;
#endif
	return 3u;
}

/* Extra attenuation for a channel's heard operators: a channel routed to
 * neither side is not connected and must be silent; otherwise none. */
static uint32_t pan_atten(const fm_opl_t *o, unsigned c)
{
	return pan_bits(o, c) ? 0u : FM_ATTEN_SILENT;
}

/* Where a channel's heard operators add: mix for both sides, or one side's
 * accumulator, which the output stage puts in that channel only (stereo) or
 * at half level (mono: (L + R) / 2). (Measured on the Dune AGD capture: a
 * quarter of the reference's amplitude is hard-panned, so ignoring panning
 * made us too loud through the midrange.) */
static int32_t *pan_dst(fm_opl_t *o, unsigned c)
{
#if FM_OPL3
	unsigned lr = pan_bits(o, c);

	if (lr == 1u || lr == 2u) {
		o->sides = 1u;
		return o->side[lr - 1u];
	}
#else
	(void)c;
#endif
	return o->mix;
}

/* a channel that is not heard: keep envelopes and phases moving */
static void chan_idle(fm_chan_t *ch, unsigned n)
{
	for (unsigned k = 0; k < 2; k++) {
		fm_slot_t *s = &ch->op[k];
		if (s->env.stage != FM_EG_OFF)
			(void)fm_env_advance(&s->env, n);
		s->phase += s->inc * n;
	}
}

/* 2-op channel into dst (pan_dst); bd: rhythm-mode bass drum (only the
 * carrier is heard) */
static void render_chan(fm_opl_t *o, unsigned c, unsigned n, const lfo_t *lfo, bool bd,
		int32_t *dst)
{
	fm_chan_t *ch = &o->ch[c];
	fm_slot_t *m = &ch->op[0], *s = &ch->op[1];
	uint32_t minc, matt, cinc, catt;

	slot_mod(o, ch, m, o->reg[0x20 + fm_opl_chan_bank(c) + fm_opl_slot_off(c, 0)], lfo,
			&minc, &matt);
	slot_mod(o, ch, s, o->reg[0x20 + fm_opl_chan_bank(c) + fm_opl_slot_off(c, 1)], lfo,
			&cinc, &catt);

	/* only the operators that reach the output are silenced when unconnected */
	catt += pan_atten(o, c);
	if (ch->cnt)
		matt += pan_atten(o, c);

	op_pass(ch, m, minc, matt, NULL, o->modbuf, n, true, false);
	if (ch->cnt) {
		/* additive: both operators are heard (bass drum: carrier only) */
		if (!bd)
			for (unsigned i = 0; i < n; i++)
				dst[i] += o->modbuf[i];
		op_pass(ch, s, cinc, catt, NULL, dst, n, false, true);
	} else
		op_pass(ch, s, cinc, catt, o->modbuf, dst, n, false, true);
}

#if FM_OPL3
/* FM_4OP_OPT (Makefile FM_OPT_4OP, e.g. "O2"): render_4op's own optimization
 * level. Its four algorithms inline op_pass sixteen times, which -O3 grows to
 * ~23 KB; a board short of flash builds just this one smaller while the 2-op
 * path keeps the file's level. noinline: else -O2 folds it back into
 * render_group at the caller's level, and the attribute is lost. */
#if defined(FM_4OP_OPT) && defined(__GNUC__)
#define FM_4OP_ATTR __attribute__((optimize(FM_4OP_OPT), noinline))
#else
#define FM_4OP_ATTR
#endif

/* FM_4OP_SHARED: render_4op calls op_pass through op4_pass, one out-of-line
 * function holding the six shapes the algorithms use, rather than inlining it
 * sixteen times. The per-sample loops are the same code; what is added is a
 * call and a branch per operator per block. */
#ifndef FM_4OP_SHARED
#define FM_4OP_SHARED 0
#endif
#if FM_4OP_SHARED
#if defined(__GNUC__)
__attribute__((noinline, noclone))
#endif
static void op4_pass(fm_chan_t *ch, fm_slot_t *s, uint32_t inc, uint32_t att,
		const int32_t *pm, int32_t *out, unsigned n, bool fb_use, bool add)
{
	if (fb_use) {		/* op1 only: no pm */
		if (add)
			op_pass(ch, s, inc, att, NULL, out, n, true, true);
		else
			op_pass(ch, s, inc, att, NULL, out, n, true, false);
	} else if (!pm) {
		if (add)
			op_pass(ch, s, inc, att, NULL, out, n, false, true);
		else
			op_pass(ch, s, inc, att, NULL, out, n, false, false);
	} else {
		if (add)
			op_pass(ch, s, inc, att, pm, out, n, false, true);
		else
			op_pass(ch, s, inc, att, pm, out, n, false, false);
	}
}
#define OP4_PASS op4_pass
#else
#define OP4_PASS op_pass
#endif

/* One 4-op voice into o->mix, using o->modbuf to pass each stage on.
 * Feedback applies to op1 only, from the first channel's FB; both channels'
 * operators run at the first channel's pitch (see chan_update). */
FM_4OP_ATTR static void render_4op(fm_opl_t *o, unsigned c, unsigned n, const lfo_t *lfo)
{
	fm_chan_t *c1 = &o->ch[c], *c2 = &o->ch[c + 3u];
	fm_slot_t *op[4] = { &c1->op[0], &c1->op[1], &c2->op[0], &c2->op[1] };
	uint32_t inc[4], att[4];
	int32_t *dst;

	for (unsigned j = 0; j < 4; j++) {
		unsigned cj = c + (j < 2u ? 0u : 3u);
		fm_chan_t *cc = j < 2u ? c1 : c2;

		slot_mod(o, cc, op[j], o->reg[0x20 + fm_opl_chan_bank(cj)
				+ fm_opl_slot_off(cj, j & 1u)], lfo, &inc[j], &att[j]);
	}
	/* the pair's panning comes from its FIRST channel: it picks where the
	 * heard operators add, and silences them when unconnected */
	{
		uint32_t pan = pan_atten(o, c);
		unsigned heard = s_4op_heard[pair_alg(o, c)];

		for (unsigned j = 0; j < 4; j++)
			if ((heard >> j) & 1u)
				att[j] += pan;
	}
	dst = pan_dst(o, c);

	switch (pair_alg(o, c)) {
	case 0:		/* 1 -> 2 -> 3 -> 4, op4 heard */
		OP4_PASS(c1, op[0], inc[0], att[0], NULL, o->modbuf, n, true, false);
		OP4_PASS(c1, op[1], inc[1], att[1], o->modbuf, o->modbuf, n, false, false);
		OP4_PASS(c2, op[2], inc[2], att[2], o->modbuf, o->modbuf, n, false, false);
		OP4_PASS(c2, op[3], inc[3], att[3], o->modbuf, dst, n, false, true);
		break;
	case 1:		/* (1 -> 2) + (3 -> 4) */
		OP4_PASS(c1, op[0], inc[0], att[0], NULL, o->modbuf, n, true, false);
		OP4_PASS(c1, op[1], inc[1], att[1], o->modbuf, dst, n, false, true);
		OP4_PASS(c2, op[2], inc[2], att[2], NULL, o->modbuf, n, false, false);
		OP4_PASS(c2, op[3], inc[3], att[3], o->modbuf, dst, n, false, true);
		break;
	case 2:		/* 1 + (2 -> 3 -> 4) */
		OP4_PASS(c1, op[0], inc[0], att[0], NULL, dst, n, true, true);
		OP4_PASS(c1, op[1], inc[1], att[1], NULL, o->modbuf, n, false, false);
		OP4_PASS(c2, op[2], inc[2], att[2], o->modbuf, o->modbuf, n, false, false);
		OP4_PASS(c2, op[3], inc[3], att[3], o->modbuf, dst, n, false, true);
		break;
	default:	/* 3: 1 + (2 -> 3) + 4 */
		OP4_PASS(c1, op[0], inc[0], att[0], NULL, dst, n, true, true);
		OP4_PASS(c1, op[1], inc[1], att[1], NULL, o->modbuf, n, false, false);
		OP4_PASS(c2, op[2], inc[2], att[2], o->modbuf, dst, n, false, true);
		OP4_PASS(c2, op[3], inc[3], att[3], NULL, dst, n, false, true);
		break;
	}
}
#endif /* FM_OPL3 */

/* One channel of the render loop: a 2-op channel, or a whole 4-op pair when
 * this is the pair's first channel (its partner is then skipped). */
static void render_group(fm_opl_t *o, unsigned c, unsigned n, const lfo_t *lfo)
{
#if FM_OPL3
	if (is_4op_second(o, c))
		return;			/* its pair rendered both halves */
	if (is_4op_first(o, c)) {
		if (pair_sounding(o, c))
			render_4op(o, c, n, lfo);
		else {
			chan_idle(&o->ch[c], n);
			chan_idle(&o->ch[c + 3u], n);
		}
		return;
	}
#endif
	if (fm_opl_sounding(o, c))
		render_chan(o, c, n, lfo, false, pan_dst(o, c));
	else
		chan_idle(&o->ch[c], n);
}

/* rhythm mode: hi-hat, snare (channel 7), tom, top cymbal (channel 8).
 * HH and TC phases mix bits of the HH (ch 7 mod) and TC (ch 8 car) phase
 * counters; HH and SD add the noise LFSR. Each is heard at double level. */
#if FM_OPT_LIN
#define RHY_A(j) g[j]
#else
#define RHY_A(j) (((uint32_t)lv[j] >> 13) + att[j])
#endif
static void render_rhythm(fm_opl_t *o, unsigned n, const lfo_t *lfo)
{
	fm_slot_t *sl[4] = { &o->ch[7].op[0], &o->ch[7].op[1], &o->ch[8].op[0], &o->ch[8].op[1] };
	const fm_chan_t *chs[4] = { &o->ch[7], &o->ch[7], &o->ch[8], &o->ch[8] };
	uint32_t inc[4], att[4], ph[4], noise = o->noise;
#if FM_OPT_LIN
	uint32_t g[4], g1[4];
	int32_t dg[4];
#else
	int32_t lv[4], dl[4];
#endif
	unsigned j;
#if FM_OPL3
	/* each drum is panned by the channel it lives on: hi-hat and snare follow
	 * channel 7, tom and top cymbal channel 8 -- possibly different sides */
	int32_t *d7 = pan_dst(o, 7), *d8 = pan_dst(o, 8);
#endif

	for (j = 0; j < 4; j++) {
		unsigned c = 7u + (j >> 1);
		slot_mod(o, chs[j], sl[j], o->reg[0x20 + fm_opl_slot_off(c, j & 1u)], lfo, &inc[j], &att[j]);
		att[j] += pan_atten(o, c);	/* unconnected: silent */
		ph[j] = sl[j]->phase;
	}
	if (sl[0]->env.stage == FM_EG_OFF && sl[1]->env.stage == FM_EG_OFF
			&& sl[2]->env.stage == FM_EG_OFF && sl[3]->env.stage == FM_EG_OFF) {
		for (j = 0; j < 4; j++)
			sl[j]->phase = ph[j] + inc[j] * n;
		return;
	}

#if FM_OPT_LIN
	for (j = 0; j < 4; j++)
		g[j] = lin_gain((sl[j]->env.level >> 13) + att[j]);
#endif
	for (unsigned i = 0; i < n;) {
		unsigned k = n - i < FM_EG_SUB ? n - i : FM_EG_SUB;
		for (j = 0; j < 4; j++) {
#if FM_OPT_LIN
			uint32_t l1 = fm_env_advance(&sl[j]->env, k);

			g1[j] = lin_gain((l1 >> 13) + att[j]);
			dg[j] = ((int32_t)g1[j] - (int32_t)g[j]) / (int32_t)k;
#else
			lv[j] = (int32_t)sl[j]->env.level;
			dl[j] = ((int32_t)fm_env_advance(&sl[j]->env, k) - lv[j]) / (int32_t)k;
#endif
		}
		for (unsigned e = i + k; i < e; i++) {
			uint32_t hh = ph[0] >> 22, tc = ph[3] >> 22, nb = noise & 1u;
			uint32_t rx = (((hh >> 2) ^ (hh >> 7)) | ((hh >> 3) ^ (tc >> 5)) | ((tc >> 3) ^ (tc >> 5))) & 1u;
			uint32_t b8 = (hh >> 8) & 1u;
			int32_t x;

			x = op_out((rx << 9) | ((rx ^ nb) ? 0xD0u : 0x34u), RHY_A(0),
					sl[0]->zmask, sl[0]->mmask, OP_SM(sl[0]->smask), sl[0]->dsh, sl[0]->wmode);
			x += op_out((b8 << 9) | ((b8 ^ nb) << 8), RHY_A(1),
					sl[1]->zmask, sl[1]->mmask, OP_SM(sl[1]->smask), sl[1]->dsh, sl[1]->wmode);
#if FM_OPL3
			d7[i] += 2 * x;		/* channel 7: hi-hat + snare */
			x = 0;
#endif
			x += op_out(ph[2] >> 22, RHY_A(2),
					sl[2]->zmask, sl[2]->mmask, OP_SM(sl[2]->smask), sl[2]->dsh, sl[2]->wmode);
			x += op_out((rx << 9) | 0x80u, RHY_A(3),
					sl[3]->zmask, sl[3]->mmask, OP_SM(sl[3]->smask), sl[3]->dsh, sl[3]->wmode);
#if FM_OPL3
			d8[i] += 2 * x;		/* channel 8: tom + top cymbal */
#else
			o->mix[i] += 2 * x;
#endif

			for (j = 0; j < 4; j++) {
				ph[j] += inc[j];
#if FM_OPT_LIN
				g[j] = (uint32_t)((int32_t)g[j] + dg[j]);
#else
				lv[j] += dl[j];
#endif
			}
			/* 23-bit LFSR, taps 0 and 14 */
			noise = (noise >> 1) | ((((noise >> 14) ^ noise) & 1u) << 22);
		}
#if FM_OPT_LIN
		for (j = 0; j < 4; j++)
			g[j] = g1[j];	/* exact end value */
#endif
	}
	for (j = 0; j < 4; j++)
		sl[j]->phase = ph[j];
	o->noise = noise;
}

static inline int16_t sat16(int32_t x)
{
	return (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
}

/* One output sample of side s (0 mono/left, 1 right) from the scaled mix,
 * through the DC blocker when it is on (fm_opl_dc_block): the side's running
 * mean, Q10, tracks x with time constant 2^dc_k samples and is subtracted
 * before saturating. Q10 leaves at most 2^(dc_k - 10) LSB (1-2) of DC
 * standing; x is at most a few 100k, so x * 1024 stays well inside int32. */
static inline int16_t emit(fm_opl_t *o, unsigned s, int32_t x)
{
#if FM_DC_BLOCK
	if (o->dc_on) {
		o->dc[s] += (x * 1024 - o->dc[s]) >> o->dc_k;
		x -= o->dc[s] >> 10;
	}
#else
	(void)o;
	(void)s;
#endif
	return sat16(x);
}

void fm_opl_render(fm_opl_t *o, int16_t *out, unsigned n)
{
	uint8_t bd = o->reg[0xBD];
	unsigned c, pos, d;
	lfo_t lfo;

	if (n > FM_BLOCK_MAX)
		n = FM_BLOCK_MAX;
	memset(o->mix, 0, n * sizeof(o->mix[0]));

	/* LFOs from the chip-sample counters, once per block:
	 * tremolo: triangle over 210 steps of 64 chip samples (3.7 Hz), 4.8 / 1 dB deep
	 * vibrato: 8 steps of 1024 chip samples (6.1 Hz) */
	pos = o->trem_cnt >> 6;
	lfo.am = (pos < 105u ? pos : 210u - pos) >> ((bd & 0x80u) ? 2u : 4u);
	lfo.vpos = o->vib_cnt >> 10;
	lfo.vsh = (bd & 0x40u) ? 0u : 1u;
	o->clk_frac += o->clk_q16 * n;
	d = o->clk_frac >> 16;
	o->clk_frac &= 0xFFFFu;
	o->trem_cnt = (uint16_t)((o->trem_cnt + d) % (210u * 64u));
	o->vib_cnt = (uint16_t)((o->vib_cnt + d) & 8191u);

	if (bd & FM_RHY_ON) {
		/* bass drum first, alone in its accumulator, so it can be doubled */
		if (fm_opl_sounding(o, 6)) {
			int32_t *dst = pan_dst(o, 6);

			render_chan(o, 6, n, &lfo, true, dst);
			for (unsigned i = 0; i < n; i++)
				dst[i] *= 2;
		} else
			chan_idle(&o->ch[6], n);
		render_rhythm(o, n, &lfo);
	}
	for (c = 0; c < ((bd & FM_RHY_ON) ? 6u : FM_OPL_CHANNELS_BANK); c++)
		render_group(o, c, n, &lfo);
	/* the second bank's channels, once NEW is set (nothing on an OPL2 build) */
	for (c = FM_OPL_CHANNELS_BANK; c < fm_opl_channels(o); c++)
		render_group(o, c, n, &lfo);

	/* One mix level for OPL2 and OPL3 mode alike, as on the chips: an OPL3
	 * song is not quieter than its OPL2 twin. (OPL3 mode was once halved for
	 * headroom, because 18 channels CAN sum twice as high; measured with 4-op
	 * and panning in place, Dune's OPL3 set clips no more than its OPL2 set --
	 * worst 0.037%, and that is Sekence on OPL2 -- while the halving cost every
	 * OPL3 song 6 dB. DOSBox's own recordings of the two measure within 1 dB.) */
#if FM_OPL3
	if (o->sides) {
		/* something panned to one side: L = both + left-only, R = both +
		 * right-only; mono folds them as (L + R) / 2 */
		const int32_t *l = o->side[0], *r = o->side[1];

		if (o->stereo)
			for (unsigned i = 0; i < n; i++) {
				out[2 * i] = emit(o, 0, (o->mix[i] + l[i]) << FM_MIX_SHIFT);
				out[2 * i + 1] = emit(o, 1, (o->mix[i] + r[i]) << FM_MIX_SHIFT);
			}
		else
			for (unsigned i = 0; i < n; i++)
				out[i] = emit(o, 0, ((2 * o->mix[i] + l[i] + r[i]) << FM_MIX_SHIFT) >> 1);
		/* left zero for the next call (only what this block wrote): a
		 * later, longer block must not read stale samples */
		memset(o->side[0], 0, n * sizeof(o->side[0][0]));
		memset(o->side[1], 0, n * sizeof(o->side[1][0]));
		o->sides = 0;
		return;
	}
	if (o->stereo) {
		for (unsigned i = 0; i < n; i++) {
			out[2 * i] = emit(o, 0, o->mix[i] << FM_MIX_SHIFT);
			out[2 * i + 1] = emit(o, 1, o->mix[i] << FM_MIX_SHIFT);
		}
		return;
	}
#endif
	for (unsigned i = 0; i < n; i++)
		out[i] = emit(o, 0, o->mix[i] << FM_MIX_SHIFT);
}
