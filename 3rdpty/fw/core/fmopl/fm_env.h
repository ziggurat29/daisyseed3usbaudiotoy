/* OPL2-style envelope generator (portable, integer only).
 *
 * Level is attenuation in OPL units of 0.1875 dB: 0 = full, FM_EG_MAX = -96 dB.
 * Kept in Q16 so slow rates at high sample rates still move. The operator
 * attenuation (1/256 octave) is level << 3 (0.1875 dB = 7.97 units).
 *
 * Rates follow the YM3812 manual: effective rate r = 4 * R + key scaling
 * (0..63). Attack is exponential in dB (fast start, slow finish); decay and
 * release are linear in dB. Times scale with the runtime sample rate.
 */
#ifndef FM_ENV_H
#define FM_ENV_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FM_EG_MAX 511u
#define FM_EG_OFF_AT 0x1F8u	/* decay/release reaching this snaps to silent (as OPL) */

enum { FM_EG_OFF, FM_EG_ATTACK, FM_EG_DECAY, FM_EG_SUSTAIN, FM_EG_RELEASE };

typedef struct {
	uint32_t level;		/* Q16 attenuation */
	uint32_t step;		/* Q16 per sample (attack: Q16 coefficient) */
	uint32_t fs_q8;		/* sample rate, Hz * 256 */
	uint16_t sl;		/* sustain level, 0.1875 dB units */
	uint8_t stage;
	uint8_t ar, dr, rr;	/* effective rates 0..63 (key scaling applied) */
	bool hold;		/* EGT: hold at sustain while keyed (else keep decaying at RR) */
} fm_env_t;

/* Effective rate from a 4-bit register rate and the key-scale offset. */
static inline uint8_t fm_env_rate(unsigned r4, unsigned ksr_off)
{
	unsigned r;

	if (!r4)
		return 0;
	r = 4u * r4 + ksr_off;
	return (uint8_t)(r > 63u ? 63u : r);
}

/* Set up rates (from the patch) without changing level/stage. */
void fm_env_setup(fm_env_t *e, uint32_t fs_q8, uint8_t ar, uint8_t dr, uint8_t rr,
		unsigned sl4, bool hold);

void fm_env_key_on(fm_env_t *e);
void fm_env_key_off(fm_env_t *e);

/* internal: enter a stage (computes the per-sample step) */
void fm_env_enter(fm_env_t *e, unsigned stage);

/* rates changed (fm_env_setup) mid-note: recompute the current stage's step */
void fm_env_retune(fm_env_t *e);

/* Advance n samples at once (control rate); returns the Q16 level. */
static inline uint32_t fm_env_advance(fm_env_t *e, unsigned n)
{
	switch (e->stage) {
	case FM_EG_ATTACK: {
		/* exponential: (level + 8 levels) shrinks by (1 - coef) per sample, so it
		 * reaches 0 in ~ln(65) / coef samples; n samples = n factors (exact for any n) */
		uint32_t x = e->level + (8u << 16), f = 65536u - e->step;
		for (unsigned j = 0; j < n; j++)
			x = (uint32_t)(((uint64_t)x * f) >> 16);
		if (x <= (8u << 16)) {
			e->level = 0;
			fm_env_enter(e, FM_EG_DECAY);
		} else
			e->level = x - (8u << 16);
		break;
	}
	case FM_EG_DECAY:
		e->level += e->step * n;
		if (e->level >= ((uint32_t)e->sl << 16)) {
			e->level = (uint32_t)e->sl << 16;
			fm_env_enter(e, e->hold ? FM_EG_SUSTAIN : FM_EG_RELEASE);
		}
		break;
	case FM_EG_RELEASE:
		e->level += e->step * n;
		if (e->level >= (FM_EG_OFF_AT << 16)) {
			e->level = FM_EG_MAX << 16;
			e->stage = FM_EG_OFF;
		}
		break;
	default:	/* SUSTAIN, OFF: level holds */
		break;
	}
	return e->level;
}

/* Advance one sample; returns the level (0..FM_EG_MAX). */
static inline uint32_t fm_env_step(fm_env_t *e)
{
	return fm_env_advance(e, 1) >> 16;
}

#ifdef __cplusplus
}
#endif

#endif /* FM_ENV_H */
