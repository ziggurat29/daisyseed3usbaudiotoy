/* OPL2 (YM3812) register-level FM core (portable, integer only, single-threaded).
 *
 * Driven by OPL2 register writes, like the chip: 9 two-operator channels, or
 * 6 + 5 rhythm sounds (bass drum, snare, tom, top cymbal, hi-hat) when 0xBD
 * bit 5 is set. Rendered directly at the board's sample rate (the real chip
 * runs at 49716 Hz): pitches, envelope times and LFO rates follow the chip;
 * the output is "OPL-like", not bit-exact. Behaviour was checked against the
 * YM3812 manual and Nuked-OPL3 (used as a reference only, no code taken).
 *
 * Registers implemented: 0x01 (WSE), 0x08 (NTS), 0x20-0x35, 0x40-0x55,
 * 0x60-0x75, 0x80-0x95, 0xA0-0xA8, 0xB0-0xB8, 0xBD, 0xC0-0xC8, 0xE0-0xF5.
 * Timers (0x02-0x04) and CSM are ignored.
 *
 * With FM_OPL3=1 the second register bank (0x100-0x1FF) and its 9 channels
 * exist too, enabled by NEW (0x105 bit 0) as on a YMF262, with 4-operator
 * pairs (0x104), waveforms 4-7, and panning (0xC0 bits 4/5) rendered in stereo
 * or folded to mono (fm_opl_stereo).
 */
#ifndef FM_OPL_H
#define FM_OPL_H

#include <stdint.h>
#include <stdbool.h>
#include "fm_env.h"

#ifdef __cplusplus
extern "C" {
#endif

/* OPL3 (YMF262) support is build-gated: it doubles the channels and the
 * register file, which a board short of flash may not have room for.
 * FM_OPL3=0 is bit-for-bit the old OPL2 core. The default is the full chip,
 * as with oplport's switches: a project that drops the group in without
 * being told anything gets an OPL3 (which is also what oplport's identity
 * reply announces by default), and an OPL2-only build asks for it. */
#ifndef FM_OPL3
#define FM_OPL3 1
#endif

/* channels in one register bank; the second bank (OPL3) adds another 9 */
#define FM_OPL_CHANNELS_BANK 9u

#if FM_OPL3
#define FM_OPL_CHANNELS 18
#define FM_OPL_REGS 512u	/* two banks: reg 0x000-0x1FF */
#else
#define FM_OPL_CHANNELS 9
#define FM_OPL_REGS 256u
#endif

#define FM_OPL_CLOCK_HZ 49716u	/* chip sample rate: 3.579545 MHz / 72 */

/* OPL3 register addresses are 9-bit: bank 1 is 0x100 + the OPL2 register. */
#define FM_OPL_BANK1 0x100u
#define FM_OPL_R_4OP 0x104u	/* bank 1: 4-operator pair mask (bits 0-5) */
#define FM_OPL_R_NEW 0x105u	/* bank 1: bit 0 = NEW, enables OPL3 */

/* FM_DC_BLOCK=1 builds the output DC blocker (fm_opl_dc_block), still off
 * until switched on; 0 leaves it out entirely (for a board whose flash is full). */
#ifndef FM_DC_BLOCK
#define FM_DC_BLOCK 1
#endif

/* FM_OPT_REGS=1: per-sample loop built for fewer live registers (fm_tables.h,
 * op_out): bit-identical output, on by default (measured: about -6% average
 * cycles on the F103 and no flash cost); 0 keeps the plain layout for A/B. */
#ifndef FM_OPT_REGS
#define FM_OPT_REGS 1
#endif

/* FM_OPT_LIN=1: the per-sample amplitude path is linear (op_out, op_pass):
 * a linear sine table times a gain that is computed once per FM_EG_SUB
 * sub-block from the envelope level and interpolated across it, in place of
 * the per-sample log-domain add and exp lookup. Not bit-identical (the
 * rounding differs) but indistinguishable by ear, and about -7% cycles on
 * the F103 for no flash, so on by default; 0 keeps the log-domain path.
 * Needs FM_OPT_REGS=1. */
#ifndef FM_OPT_LIN
#define FM_OPT_LIN 1
#endif
#if FM_OPT_LIN && !FM_OPT_REGS
#error "FM_OPT_LIN=1 needs FM_OPT_REGS=1"
#endif

#ifndef FM_BLOCK_MAX
#define FM_BLOCK_MAX 128	/* largest render() block */
#endif
#ifndef FM_EG_SUB
#define FM_EG_SUB 8		/* envelopes advance every FM_EG_SUB samples, interpolated */
#endif
#ifndef FM_MIX_SHIFT
#define FM_MIX_SHIFT 2		/* one full-level channel = -12 dBFS */
#endif

/* 0xBD rhythm key bits */
enum { FM_RHY_HH = 0x01, FM_RHY_TC = 0x02, FM_RHY_TOM = 0x04, FM_RHY_SD = 0x08, FM_RHY_BD = 0x10,
	FM_RHY_ON = 0x20 };

/* Where an operator's log-domain magnitude comes from. The OPL2 waveforms are
 * all the sine table read through phase masks; OPL3 adds two that are not. */
enum {
	FM_W_SIN,	/* waves 0-5 (0-3 with FM_OPT_REGS): the sine table at the masked phase */
#if FM_OPT_REGS
	FM_W_SIN2,	/* waves 4, 5: the sine table at the masked phase doubled
			 * (FM_OPT_REGS=0 carries this as fm_slot_t.dsh instead, so
			 * the shift is not in waves 0-3's loops here). op_out relies
			 * on this order: sine modes first, then FLAT, SAW adjacent. */
#endif
	FM_W_FLAT,	/* wave 6: constant full magnitude (a square wave) */
	FM_W_SAW,	/* wave 7: attenuation ramps with phase (log sawtooth) */
};

/* Wave 7's ramp, in the operator's 1/256-octave attenuation units: silence is
 * FM_ATTEN_SILENT = 3072, reached over the 512 phase steps of each half, so
 * 3072 / 512 = 6 units per step. (Nuked-OPL3 shifts by 3 in its own, different
 * units; this is the same shape scaled to ours.) */
#ifndef FM_SAW_SLOPE
#define FM_SAW_SLOPE 6u
#endif

typedef struct {
	uint32_t phase;
	uint32_t inc;		/* from F-number, block and MULT (no vibrato) */
	fm_env_t env;
	uint16_t atten;		/* TL + KSL, 0.1875 dB units */
	uint16_t zmask, mmask, smask;	/* waveform as phase-bit masks: zero, mirror, sign */
	uint8_t key;		/* bit 0: channel key (0xB0), bit 1: rhythm key (0xBD) */
	uint8_t dsh;		/* 1 = read the phase doubled (OPL3 waves 4, 5; FM_OPT_REGS=0 only) */
	uint8_t wmode;		/* FM_W_*: these two land in existing padding */
} fm_slot_t;

typedef struct {
	fm_slot_t op[2];	/* 0 modulator, 1 carrier */
	int32_t fb1, fb2;	/* last two modulator outputs (feedback) */
	uint16_t fnum;		/* 10 bits */
	uint8_t block;		/* 3 bits */
	uint8_t fb;		/* 0..7 */
	uint8_t cnt;		/* 0 FM, 1 additive */
} fm_chan_t;

typedef struct {
	uint32_t fs_q8;		/* output sample rate, Hz * 256 */
	uint32_t k_inc;		/* phase inc = (fnum << block) * 2 * MULT * k_inc >> 16 */
	uint32_t clk_q16;	/* chip samples per output sample, Q16 */
	uint32_t clk_frac;
	uint16_t trem_cnt;	/* chip samples, 0 .. 210 * 64 - 1 */
	uint16_t vib_cnt;	/* chip samples, 0 .. 8191 */
	uint32_t noise;		/* 23-bit LFSR (rhythm mode) */
	uint8_t reg[FM_OPL_REGS];	/* last value written to each register */
	fm_chan_t ch[FM_OPL_CHANNELS];
	int32_t mix[FM_BLOCK_MAX];	/* channels heard on both sides (all of OPL2) */
	int32_t modbuf[FM_BLOCK_MAX];	/* modulator output, one channel at a time */
#if FM_DC_BLOCK
	/* DC blocker (fm_opl_dc_block): running mean of each output side, Q10 */
	int32_t dc[2];
	uint8_t dc_on;		/* blocker in the output path */
	uint8_t dc_k;		/* its time constant, 2^dc_k samples (~5 Hz corner) */
#endif
#if FM_OPL3
	/* OPL3 panning (0xC0 bits 4/5): channels heard on ONE side only add here,
	 * [0] left, [1] right, so output costs nothing extra until a song pans */
	int32_t side[2][FM_BLOCK_MAX];
	uint8_t sides;		/* side[] written this block, so it needs clearing next */
	uint8_t stereo;		/* fm_opl_stereo(): render interleaved L/R frames */
#endif
} fm_opl_t;

/* All registers 0, all channels silent. */
void fm_opl_init(fm_opl_t *o, uint32_t fs_q8);

/* Write a 9-bit register address (0x000-0x0FF first bank, 0x100-0x1FF second).
 * An address this build has no bank for is ignored. */
void fm_opl_write(fm_opl_t *o, uint16_t reg, uint8_t val);

static inline uint8_t fm_opl_reg(const fm_opl_t *o, uint16_t reg)
{
	return reg < FM_OPL_REGS ? o->reg[reg] : 0u;
}

/* OPL3 mode on? (NEW, bank 1 register 0x05 bit 0.) While it is off the chip is
 * OPL2: the second bank's channels do not play, as on real hardware. */
static inline bool fm_opl_opl3(const fm_opl_t *o)
{
#if FM_OPL3
	return (o->reg[FM_OPL_R_NEW] & 1u) != 0;
#else
	(void)o;
	return false;
#endif
}

/* channels this chip is playing now: 9, or 18 once NEW is set */
static inline unsigned fm_opl_channels(const fm_opl_t *o)
{
	return fm_opl_opl3(o) ? FM_OPL_CHANNELS : (unsigned)FM_OPL_CHANNELS_BANK;
}

/* 0x000 or 0x100: which register bank a channel's registers live in */
static inline uint16_t fm_opl_chan_bank(unsigned ch)
{
#if FM_OPL3
	return ch >= FM_OPL_CHANNELS_BANK ? FM_OPL_BANK1 : 0u;
#else
	(void)ch;
	return 0u;
#endif
}

/* Cut every envelope to silence now. The patch registers keep their values,
 * but key-on (0xB0-0xB8 bit 5) and the rhythm keys (0xBD) are cleared, so that
 * the readable register state (fm_opl_reg) agrees with the silence: leaving a
 * key bit set would report a note this chip is no longer playing. */
void fm_opl_silence(fm_opl_t *o);

/* cut the envelopes of keyed-off operators (release tails) to silence now;
 * keyed ones carry on */
void fm_opl_cut_released(fm_opl_t *o);

/* channel still audible (its output operator(s) not finished) */
bool fm_opl_sounding(const fm_opl_t *o, unsigned ch);

/* Render n (<= FM_BLOCK_MAX) frames: n mono samples, or with fm_opl_stereo()
 * on, n interleaved left/right pairs (2n samples). */
void fm_opl_render(fm_opl_t *o, int16_t *out, unsigned n);

/* Stereo output on or off (default off; fm_opl_init resets it). Stereo honours
 * OPL3 panning as the chip does: a channel routed to one side is heard there at
 * full level. Mono folds such a channel at half level, (L + R) / 2. Channels on
 * both sides -- every OPL2 channel -- are identical either way, so OPL2 material
 * renders as L = R = the mono output. An OPL2-only build (FM_OPL3=0) is always
 * mono and ignores this. */
static inline void fm_opl_stereo(fm_opl_t *o, bool on)
{
#if FM_OPL3
	o->stereo = on ? 1u : 0u;
#else
	(void)o;
	(void)on;
#endif
}

/* Is stereo output on? Always false on an OPL2-only build, which cannot do it,
 * so asking for it there and reading back says so. */
static inline bool fm_opl_stereo_on(const fm_opl_t *o)
{
#if FM_OPL3
	return o->stereo != 0;
#else
	(void)o;
	return false;
#endif
}

/* samples per rendered frame: 1 mono, 2 stereo */
static inline unsigned fm_opl_out_ch(const fm_opl_t *o)
{
#if FM_OPL3
	return o->stereo ? 2u : 1u;
#else
	(void)o;
	return 1u;
#endif
}

#if FM_OPL3
/* Output stage over a rendered stereo block of n frames, in place, after the
 * chip: FM_OUT_NORMAL leaves it, FM_OUT_SWAP trades left and right (a board
 * wired the other way round), FM_OUT_MONO folds each frame to (L + R) / 2 --
 * the chip's own mono law, but applied after its 16-bit saturation -- packed as
 * n mono samples. Returns whether buf still holds stereo frames. Only an OPL3
 * build renders stereo, so only it has this. */
enum { FM_OUT_NORMAL, FM_OUT_SWAP, FM_OUT_MONO };

static inline bool fm_out_stage(int16_t *buf, unsigned n, unsigned mode)
{
	if (mode == FM_OUT_SWAP) {
		for (unsigned i = 0; i < n; i++) {
			int16_t l = buf[2 * i];
			buf[2 * i] = buf[2 * i + 1];
			buf[2 * i + 1] = l;
		}
	} else if (mode == FM_OUT_MONO) {
		/* front to back: frame i lands at i <= 2i, which is already read */
		for (unsigned i = 0; i < n; i++)
			buf[i] = (int16_t)((buf[2 * i] + buf[2 * i + 1]) >> 1);
		return false;
	}
	return true;
}
#endif

/* DC blocker on or off (default off; fm_opl_init resets it). Waveforms 1-3
 * (half, absolute and pulse sine) never go negative, so every operator using
 * one adds a DC level to the mix; music built on them (Cryo's Dune) can sit
 * 15000+ above zero and clip on one side only. A real card loses that DC in
 * its output coupling capacitor, but only AFTER the chip's digital sum has
 * clipped; this takes it out BEFORE the 16-bit saturation, so the headroom
 * comes back too. One pole high-pass at about 5 Hz (any sample rate): a note
 * on such a waveform becomes a DC step that decays with a ~30 ms time
 * constant, as through the capacitor. Switching it on starts from zero. A
 * build without it (FM_DC_BLOCK=0) ignores this, and reads back off. */
static inline void fm_opl_dc_block(fm_opl_t *o, bool on)
{
#if FM_DC_BLOCK
	if (on && !o->dc_on)
		o->dc[0] = o->dc[1] = 0;
	o->dc_on = on ? 1u : 0u;
#else
	(void)o;
	(void)on;
#endif
}

static inline bool fm_opl_dc_block_on(const fm_opl_t *o)
{
#if FM_DC_BLOCK
	return o->dc_on != 0;
#else
	(void)o;
	return false;
#endif
}

/* Register offset of a channel's operator (0 mod, 1 car) WITHIN ITS BANK, for
 * 0x20/0x40/0x60/0x80/0xE0. Add fm_opl_chan_bank(ch) for the full address. */
static inline uint8_t fm_opl_slot_off(unsigned ch, unsigned op)
{
#if FM_OPL3
	unsigned c = ch % FM_OPL_CHANNELS_BANK;
#else
	unsigned c = ch;
#endif
	return (uint8_t)((c / 3u) * 8u + c % 3u + op * 3u);
}

/* block and F-number for a frequency (Q8 Hz), best resolution (F-number 512..1023) */
void fm_opl_freq_to_fnum(uint32_t freq_q8, unsigned *block, unsigned *fnum);

#ifdef __cplusplus
}
#endif

#endif /* FM_OPL_H */
