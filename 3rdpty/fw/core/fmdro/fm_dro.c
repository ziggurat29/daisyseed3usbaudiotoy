/* DOSBox .DRO v2 player -- see fm_dro.h */
#include <string.h>
#include "fm_dro.h"

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (rd16(p + 2) << 16); }

static int open_common(fm_dro_t *d, uint32_t fs_q8)
{
	uint8_t h[26];
	uint32_t hdr, len = d->src->len;

	fm_win_reset(&d->win);
	if (len < 26u || fm_src_read(d->src, 0, h, 26) || memcmp(h, "DBRAWOPL", 8))
		return FM_DRO_E_MAGIC;
	if (rd16(h + 8) != 2u || rd16(h + 10) != 0u)
		return FM_DRO_E_VERSION;
	if (h[21] != 0u || h[22] != 0u)
		return FM_DRO_E_FORMAT;
	/* dual OPL2 (1) is two chips hard-panned left/right, with no NEW bit and
	 * no 4-op: nothing we can honestly render, so refuse rather than guess.
	 * Anything above OPL3 (2) is a header we do not understand. */
	if (h[20] == 1u || h[20] > 2u)
		return FM_DRO_E_CHIP;
	d->npairs = rd32(h + 12);
	d->length_ms = rd32(h + 16);
	d->hw = h[20];
	d->short_code = h[23];
	d->long_code = h[24];
	d->codemap_len = h[25];
	hdr = 26u + d->codemap_len;
	if (d->codemap_len > 128u || len < hdr || (len - hdr) / 2u < d->npairs
			|| fm_src_read(d->src, 26, d->codemap, d->codemap_len))
		return FM_DRO_E_SHORT;
	d->pairs = hdr;
	d->fs_q8 = fs_q8;
	return FM_DRO_OK;
}

const char *fm_dro_chip_name(unsigned hw)
{
	return hw == 0u ? "OPL2" : hw == 1u ? "dual OPL2" : hw == 2u ? "OPL3" : "unknown";
}

int fm_dro_open_src(fm_dro_t *d, fm_src_t *src, uint32_t fs_q8)
{
	memset(d, 0, sizeof(*d));
	d->src = src;
	return open_common(d, fs_q8);
}

int fm_dro_open(fm_dro_t *d, const uint8_t *img, uint32_t len, uint32_t fs_q8)
{
	memset(d, 0, sizeof(*d));
	fm_src_mem(&d->own, img, len);
	d->src = &d->own;
	return open_common(d, fs_q8);
}

void fm_dro_rewind(fm_dro_t *d)
{
	d->pos = 0;
	d->frac = 0;
	d->elapsed_ms = 0;
	d->skipped = 0;
	fm_evplay_init(&d->play);
}

void fm_dro_next(fm_dro_t *d, fm_ev_t *ev)
{
	uint32_t wait = 0;

	ev->type = FM_EV_END;
	while (d->pos < d->npairs) {
		uint32_t off = d->pairs + 2u * d->pos;
		int c = fm_src_byte(d->src, &d->win, off), v = fm_src_byte(d->src, &d->win, off + 1u);
		uint32_t ms;

		if (c < 0 || v < 0) {
			d->read_errs++;
			d->pos = d->npairs;	/* the capture ends here */
			break;
		}
		d->pos++;
		if (c == d->short_code)
			ms = (uint32_t)v + 1u;
		else if (c == d->long_code)
			ms = ((uint32_t)v + 1u) << 8;
		else {
			/* Code bit 7 selects the second register bank; the low bits
			 * index the codemap. Honour the bank only where the capture
			 * says it is an OPL3 AND this build has that bank: a bit-7
			 * code in a capture headed OPL2 is not a register we can
			 * place, so it counts as dropped like any other. */
			if ((c & 0x7F) >= d->codemap_len
					|| ((c & 0x80) && !(FM_OPL3 && d->hw == 2u))) {
				d->skipped++;
				continue;
			}
			ev->type = FM_EV_OPL;
			ev->a = d->codemap[c & 0x7F];
			ev->b = (uint8_t)v;
			ev->c = (uint8_t)((c & 0x80) ? 1u : 0u);
			break;
		}
		/* ms -> frames, keeping the remainder so long songs don't drift */
		{
			uint64_t u = (uint64_t)ms * d->fs_q8 + d->frac;
			uint64_t w = wait + u / 256000u;
			wait = w > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)w;
			d->frac = (uint32_t)(u % 256000u);
		}
		d->elapsed_ms += ms;
	}
	ev->wait = wait;
}

bool fm_dro_pop(void *ctx, fm_ev_t *ev)
{
	fm_dro_next(ctx, ev);
	return true;
}

void fm_dro_render(fm_dro_t *d, fm_opl_t *o, int16_t *out, unsigned n)
{
	fm_evplay_render(&d->play, o, NULL, fm_dro_pop, d, out, n);
}
