/* DOSBox raw OPL capture (.DRO v2) player on the OPL2 core (portable).
 *
 * DOSBox records every OPL register write with millisecond timing; replaying
 * them reproduces what the game told the chip. The player reads a DRO from a
 * byte source (fm_src.h: in memory, or streamed) and turns it into timed
 * register writes (fm_evplay.h).
 *
 * Format v2.0: "DBRAWOPL", u16 major 2, u16 minor 0, u32 pairs, u32 ms,
 * u8 hardware (0 OPL2, 1 dual OPL2, 2 OPL3), u8 format (0 interleaved),
 * u8 compression (0), u8 short-delay code, u8 long-delay code, u8 codemap
 * length, codemap (code -> register); then (code, value) pairs. Short delay:
 * value + 1 ms; long: (value + 1) * 256 ms. Code bit 7 = second chip / OPL3
 * high bank: played as the second register bank where the build has one
 * (FM_OPL3), else skipped and counted in `skipped`.
 *
 * The hardware byte is checked on open: dual OPL2 (1) is refused, because its
 * second chip is hard-panned and has neither NEW nor 4-op, so playing it as an
 * OPL3 would be wrong rather than approximate. OPL3 (2) always opens -- the
 * caller sees `hw` and can say it will play degraded, which is kinder than
 * refusing a capture that may never touch the second bank at all.
 */
#ifndef FM_DRO_H
#define FM_DRO_H

#include <stdint.h>
#include <stdbool.h>
#include "fm_opl.h"
#include "fm_src.h"
#include "fm_evplay.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
	FM_DRO_OK = 0,
	FM_DRO_E_MAGIC = -1,	/* not a DRO */
	FM_DRO_E_VERSION = -2,	/* not v2.0 (v1 not supported) */
	FM_DRO_E_FORMAT = -3,	/* compressed or non-interleaved */
	FM_DRO_E_SHORT = -4,	/* truncated, or unreadable */
	FM_DRO_E_CHIP = -5,	/* for a chip we cannot play at all (dual OPL2) */
};

/* chip the capture is for, from the header byte: a name for messages */
const char *fm_dro_chip_name(unsigned hw);

typedef struct {
	fm_src_t *src;
	fm_src_t own;		/* fm_dro_open: the image in memory */
	uint32_t pairs;		/* offset of the first (code, value) pair */
	uint32_t npairs, pos;	/* pairs total, next pair */
	uint32_t length_ms;	/* from the header */
	uint32_t fs_q8;
	uint32_t frac;		/* delay remainder, ms * fs_q8 units below one frame */
	uint32_t elapsed_ms;	/* sum of delays read so far */
	uint32_t skipped;	/* writes not applied (second chip / high bank) */
	uint32_t read_errs;	/* source reads that failed (the capture ended there) */
	uint8_t hw;
	uint8_t short_code, long_code, codemap_len;
	uint8_t codemap[128];
	fm_win_t win;		/* unused for a memory source */
	fm_evplay_t play;	/* fm_dro_render */
} fm_dro_t;

/* True if this build can play every register the capture may write. False
 * means it still plays, but writes to the second bank are dropped (counted in
 * `skipped`), so the caller should say so. */
static inline bool fm_dro_chip_full(const fm_dro_t *d)
{
	return FM_OPL3 || d->hw == 0u;
}

/* Parse the header of a DRO from a source (which must stay valid while it
 * plays); FM_DRO_OK or FM_DRO_E_*. */
int fm_dro_open_src(fm_dro_t *d, fm_src_t *src, uint32_t fs_q8);

/* the same for an image of len bytes in memory */
int fm_dro_open(fm_dro_t *d, const uint8_t *img, uint32_t len, uint32_t fs_q8);

/* The next event: FM_EV_OPL writes, then FM_EV_END (repeatedly). */
void fm_dro_next(fm_dro_t *d, fm_ev_t *ev);

/* fm_ev_pop_t for fm_evplay_render: ctx = the fm_dro_t */
bool fm_dro_pop(void *ctx, fm_ev_t *ev);

/* ---- playing on a chip directly (fm_dro_next + fm_evplay) ---- */
static inline bool fm_dro_done(const fm_dro_t *d)
{
	return d->play.ended;
}

/* Apply due register writes and render n (any count) frames
 * (mono, or stereo pairs: fm_opl_stereo). After the end it renders
 * silence-tail from the chip (notes still releasing). */
void fm_dro_render(fm_dro_t *d, fm_opl_t *o, int16_t *out, unsigned n);

/* back to the start (the chip is not reset: call fm_opl_init too) */
void fm_dro_rewind(fm_dro_t *d);

#ifdef __cplusplus
}
#endif

#endif /* FM_DRO_H */
