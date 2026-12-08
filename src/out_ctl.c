/* Whole-output settings (out_ctl.h). */
#include "out_ctl.h"

#include "opl_link.h"

static int s_db;			/* 0 dB */
static uint32_t s_gain_q15 = 32768u;	/* what s_db comes to; 32768 is 0 dB */
static bool s_mono, s_swap;

/* a transfer's pairs, held until it has passed its check */
#define PAIRS_MAX 8u
static uint8_t s_stage[2u * PAIRS_MAX];
static uint32_t s_nstage;

/* dB to a Q15 gain, without libm. 6 dB is taken as a factor of two (it is
 * 6.02), so the table covers one octave in 1 dB steps and the rest is a
 * shift: 0.25 dB out at the bottom of the range, where it cannot be heard. */
void out_ctl_set_volume(int db)
{
	static const uint16_t k_q15[6] = { 32768u, 29205u, 26029u, 23198u, 20675u, 18427u };
	unsigned att;

	if (db < OUT_CTL_VOL_MIN)
		db = OUT_CTL_VOL_MIN;
	if (db > OUT_CTL_VOL_MAX)
		db = OUT_CTL_VOL_MAX;
	s_db = db;
	if (db == OUT_CTL_VOL_MIN) {
		s_gain_q15 = 0;		/* the bottom of the range is mute */
		return;
	}
	att = (unsigned)(6 - db);	/* dB below +6: 0..79 */
	s_gain_q15 = ((uint32_t)k_q15[att % 6u] << 1) >> (att / 6u);
}

int out_ctl_volume(void)
{
	return s_db;
}

bool out_ctl_mono(void)
{
	return s_mono;
}

bool out_ctl_swap(void)
{
	return s_swap;
}

uint32_t out_ctl_gain_q15(void)
{
	return s_gain_q15;
}

void out_ctl_apply(int16_t *out, unsigned n)
{
	if (s_mono) {
		for (unsigned i = 0; i < n; i++) {
			int32_t m = ((int32_t)out[2u * i] + out[2u * i + 1u]) / 2;

			out[2u * i] = out[2u * i + 1u] = (int16_t)m;
		}
	} else if (s_swap) {
		for (unsigned i = 0; i < n; i++) {
			int16_t l = out[2u * i];

			out[2u * i] = out[2u * i + 1u];
			out[2u * i + 1u] = l;
		}
	}
}

/* ---- the transfer ---- */

int out_ctl_begin(uint32_t len)
{
	if (len == 0u || len > sizeof s_stage || (len & 1u))
		return OPL_LINK_E_SIZE;
	s_nstage = 0;
	return OPL_LINK_OK;
}

int out_ctl_feed(const uint8_t *p, uint32_t n)
{
	if (n > sizeof s_stage - s_nstage)
		return -1;
	for (uint32_t i = 0; i < n; i++)
		s_stage[s_nstage++] = p[i];
	return 0;
}

int out_ctl_end(void)
{
	uint32_t n = s_nstage;

	s_nstage = 0;
	/* all of it or none: look before touching anything */
	for (uint32_t i = 0; i + 1u < n; i += 2u) {
		uint8_t v = s_stage[i + 1u];

		switch (s_stage[i]) {
		case OUT_CTL_VOLUME:
			break;
		case OUT_CTL_MONO:
		case OUT_CTL_SWAP:
			if (v > 1u)
				return -3;	/* a value out of range */
			break;
		default:
			return -2;		/* a setting this build has not */
		}
	}
	for (uint32_t i = 0; i + 1u < n; i += 2u) {
		uint8_t v = s_stage[i + 1u];

		switch (s_stage[i]) {
		case OUT_CTL_VOLUME: out_ctl_set_volume((int8_t)v); break;
		case OUT_CTL_MONO:   s_mono = v != 0u; break;
		default:             s_swap = v != 0u; break;
		}
	}
	return 0;
}

void out_ctl_abort(void)
{
	s_nstage = 0;
}
