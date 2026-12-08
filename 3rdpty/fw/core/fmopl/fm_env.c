/* OPL2-style envelope generator -- see fm_env.h */
#include "fm_env.h"

/* YM3812 manual, times for effective rates 4..7 (R = 1, fine steps 0..3);
 * each further R halves the time. Attack: 0 -> 100 %, decay: 0 -> -96 dB. */
static const uint32_t s_attack_us[4] = { 2826240u, 2260990u, 1884160u, 1615360u };
static const uint32_t s_decay_us[4]  = { 39280640u, 31424510u, 26186430u, 22446080u };

static uint32_t rate_us(const uint32_t *tab, unsigned r)
{
	return tab[r & 3u] >> ((r >> 2) - 1u);
}

/* Q16 level increase per sample to cover 512 levels in t_us */
static uint32_t linear_step(uint32_t t_us, uint32_t fs_q8)
{
	/* samples = t_us * fs_q8 / 256e6; step = (512 << 16) / samples */
	uint64_t den = (uint64_t)t_us * fs_q8;
	return (uint32_t)((((uint64_t)FM_EG_MAX + 1u) << 16) * 256000000ull / den);
}

/* Q16 attack coefficient: (511 + 8) / 8 = e^4.17, so coef = 4.17 / samples */
static uint32_t attack_coef(uint32_t t_us, uint32_t fs_q8)
{
	uint64_t den = (uint64_t)t_us * fs_q8;
	uint64_t c = 273330ull * 256000000ull / den;	/* 4.17 * 65536 = 273330 */
	return c > 65536u ? 65536u : (uint32_t)c;
}

/* per-sample step for the current stage (no stage transitions) */
static void set_step(fm_env_t *e)
{
	unsigned r;

	switch (e->stage) {
	case FM_EG_ATTACK:
		r = e->ar;
		e->step = r < 4u ? 0 : attack_coef(rate_us(s_attack_us, r >= 60u ? 59u : r), e->fs_q8);
		break;
	case FM_EG_DECAY:
	case FM_EG_RELEASE:
		r = e->stage == FM_EG_DECAY ? e->dr : e->rr;
		if (r >= 60u)
			r = 60u;	/* 60..63 share the fastest time */
		e->step = r < 4u ? 0 : linear_step(rate_us(s_decay_us, r), e->fs_q8);
		break;
	default:
		e->step = 0;
		break;
	}
}

void fm_env_enter(fm_env_t *e, unsigned stage)
{
	e->stage = (uint8_t)stage;
	if (stage == FM_EG_ATTACK && e->ar >= 60u) {	/* instant */
		e->level = 0;
		e->stage = FM_EG_DECAY;
	}
	if (e->stage == FM_EG_DECAY && e->level >= ((uint32_t)e->sl << 16))
		e->stage = (uint8_t)(e->hold ? FM_EG_SUSTAIN : FM_EG_RELEASE);
	set_step(e);
}

void fm_env_retune(fm_env_t *e)
{
	set_step(e);
}

void fm_env_setup(fm_env_t *e, uint32_t fs_q8, uint8_t ar, uint8_t dr, uint8_t rr,
		unsigned sl4, bool hold)
{
	e->fs_q8 = fs_q8;
	e->ar = ar;
	e->dr = dr;
	e->rr = rr;
	/* SL: 3 dB steps = 16 units; 15 means -93 dB */
	e->sl = (uint16_t)((sl4 & 15u) == 15u ? 31u * 16u : (sl4 & 15u) * 16u);
	e->hold = hold;
}

void fm_env_key_on(fm_env_t *e)
{
	/* like OPL2: attack starts from the current level (no click to silence) */
	fm_env_enter(e, FM_EG_ATTACK);
}

void fm_env_key_off(fm_env_t *e)
{
	if (e->stage != FM_EG_OFF)
		fm_env_enter(e, FM_EG_RELEASE);
}
