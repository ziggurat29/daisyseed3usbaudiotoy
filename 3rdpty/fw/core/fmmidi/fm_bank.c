/* Instrument bank files -- see fm_bank.h */
#include <string.h>
#include "fm_bank.h"

static void empty(fm_bank_store_t *st, fm_instr_t *pool)
{
	memset(st, 0, sizeof(*st));
	st->b.mel_ix = st->mel_ix;
	st->b.perc_ix = st->perc_ix;
	st->b.pool = pool;
}

int fm_bank_header(const uint8_t *img, uint32_t len, fm_bank_hdr_t *h)
{
	if (len < FM_BANK_HDR || memcmp(img, "FMBK", 4))
		return FM_BANK_E_MAGIC;
	h->version = img[4];
	h->flags = img[5];
	h->count = (uint16_t)(img[6] | (img[7] << 8));
	if (h->version == 1u) {
		h->chip = FM_BANK_CHIP_OPL2;
		h->len = FM_BANK_HDR;
	} else if (h->version == 2u && len >= FM_BANK_HDR2) {
		h->chip = img[8];
		h->len = FM_BANK_HDR2;
	} else {
		return FM_BANK_E_MAGIC;
	}
	return FM_BANK_OK;
}

unsigned fm_bank_entry_len(const fm_bank_hdr_t *h, uint8_t kind)
{
	if (kind & (uint8_t)~(FM_BANK_K_PERC | FM_BANK_K_4OP))
		return 0;
	if (kind & FM_BANK_K_4OP)
		return h->chip == FM_BANK_CHIP_OPL3 ? FM_BANK_ENTRY4 : 0u;
	return FM_BANK_ENTRY;
}

/* one 11-byte patch; an OPL2 bank loses what only OPL3 has: the 0xC0 pan
 * bits and waveforms 4-7 (an OPL2 ignores those bits; the synth runs the chip
 * as an OPL3, which would not) */
static void put_patch(fm_patch_t *p, const uint8_t *src, bool opl3)
{
	memcpy(p->r, src, FM_PATCH_BYTES);
	if (!opl3) {
		p->r[FM_P_FBCNT] &= 0x0Fu;
		p->r[FM_P_MWAVE] &= 0x03u;
		p->r[FM_P_CWAVE] &= 0x03u;
	}
}

/* one whole entry e (elen bytes, kind byte first) into the store */
static int put_entry(fm_bank_store_t *st, fm_instr_t *pool, unsigned cap, const fm_bank_hdr_t *h,
		const uint8_t *e, unsigned elen)
{
	unsigned need;
	fm_bank_ix_t *ix;
	fm_instr_t *ins;

	if (!(e[0] & FM_BANK_K_PERC) && e[1] < 128u)
		ix = &st->mel_ix[e[1]];
	else if ((e[0] & FM_BANK_K_PERC) && e[1] >= FM_PERC_FIRST && e[1] < FM_PERC_FIRST + FM_PERC_COUNT)
		ix = &st->perc_ix[e[1] - FM_PERC_FIRST];
	else
		return FM_BANK_E_ENTRY;
	need = (e[0] & FM_BANK_K_4OP) ? 2u : 1u;
	/* a repeat of the same size takes the earlier one's place; of another
	 * size it moves to fresh entries (the old ones stay unused) */
	if (!*ix || (pool[*ix - 1u].flags & FM_INSTR_4OP ? 2u : 1u) != need) {
		if (cap - st->used < need)
			return FM_BANK_E_FULL;
		if (!*ix) {
			if (e[0] & FM_BANK_K_PERC)
				st->nperc++;
			else
				st->nmel++;
		}
		*ix = (fm_bank_ix_t)(st->used + 1u);	/* <= cap <= FM_BANK_SLOTS_MAX: fits */
		st->used = (uint16_t)(st->used + need);
	}
	ins = &pool[*ix - 1u];
	put_patch(&ins->p, e + 2, h->chip == FM_BANK_CHIP_OPL3);
	ins->transpose = (int8_t)e[elen - 3u];
	ins->fixed = e[elen - 2u] & 0x7Fu;
	ins->flags = (uint8_t)(e[elen - 1u] & ~FM_INSTR_4OP);
	if (need == 2u) {
		ins->flags |= FM_INSTR_4OP;
		put_patch(&ins[1].p, e + 2 + FM_PATCH_BYTES, true);
		ins[1].transpose = ins->transpose;
		ins[1].fixed = ins->fixed;
		ins[1].flags = 0;
	}
	return FM_BANK_OK;
}

void fm_bank_begin(fm_bank_rx_t *rx, fm_bank_store_t *st, fm_instr_t *pool, unsigned cap)
{
	memset(rx, 0, sizeof(*rx));
	rx->st = st;
	rx->pool = pool;
	rx->cap = (uint16_t)(cap > FM_BANK_SLOTS_MAX ? FM_BANK_SLOTS_MAX : cap);
	rx->need = FM_BANK_HDR;
	empty(st, pool);
}

static void fail(fm_bank_rx_t *rx, int rc)
{
	rx->rc = (int8_t)rc;
	empty(rx->st, rx->pool);
}

/* rx->buf holds rx->need bytes: the header (or its first 8), or one entry */
static void take(fm_bank_rx_t *rx)
{
	if (!rx->hdr) {
		if (memcmp(rx->buf, "FMBK", 4) || (rx->buf[4] != 1u && rx->buf[4] != 2u)) {
			fail(rx, FM_BANK_E_MAGIC);
			return;
		}
		if (rx->buf[4] == 2u && rx->have < FM_BANK_HDR2) {
			rx->need = FM_BANK_HDR2;	/* the rest of a v2 header */
			return;
		}
		(void)fm_bank_header(rx->buf, rx->have, &rx->h);
		if (rx->h.chip != FM_BANK_CHIP_OPL2 && (rx->h.chip != FM_BANK_CHIP_OPL3 || !FM_OPL3)) {
			fail(rx, FM_BANK_E_CHIP);
			return;
		}
		rx->hdr = true;
		rx->left = rx->h.count;
	} else if (rx->need == 1u) {	/* an entry's kind byte: now its length is known */
		unsigned elen = fm_bank_entry_len(&rx->h, rx->buf[0]);

		if (!elen) {
			fail(rx, FM_BANK_E_ENTRY);
			return;
		}
		rx->need = (uint8_t)elen;
		return;
	} else {
		int rc = put_entry(rx->st, rx->pool, rx->cap, &rx->h, rx->buf, rx->need);

		if (rc != FM_BANK_OK) {
			fail(rx, rc);
			return;
		}
		rx->left--;
	}
	rx->have = 0;
	rx->need = 1u;			/* the next entry's kind byte */
}

int fm_bank_feed(fm_bank_rx_t *rx, const uint8_t *p, uint32_t n)
{
	while (n && rx->rc == FM_BANK_OK && !(rx->hdr && !rx->left)) {
		uint32_t k = (uint32_t)(rx->need - rx->have);

		if (k > n)
			k = n;
		memcpy(rx->buf + rx->have, p, k);
		rx->have = (uint8_t)(rx->have + k);
		p += k;
		n -= k;
		if (rx->have == rx->need)
			take(rx);
	}
	return rx->rc;
}

int fm_bank_end(fm_bank_rx_t *rx)
{
	if (rx->rc == FM_BANK_OK && !rx->hdr)
		fail(rx, FM_BANK_E_MAGIC);	/* not even a whole header */
	else if (rx->rc == FM_BANK_OK && rx->left)
		fail(rx, FM_BANK_E_SHORT);
	if (rx->rc == FM_BANK_OK) {
		rx->st->flags = rx->h.flags;
		rx->st->chip = rx->h.chip;
	}
	return rx->rc;
}

int fm_bank_load(fm_bank_store_t *st, fm_instr_t *pool, unsigned cap, const uint8_t *img, uint32_t len)
{
	fm_bank_rx_t rx;

	fm_bank_begin(&rx, st, pool, cap);
	(void)fm_bank_feed(&rx, img, len);
	return fm_bank_end(&rx);
}

void fm_bank_apply(const fm_bank_store_t *st, fm_synth_t *s)
{
	fm_synth_bank(s, &st->b);
	fm_synth_drum_mode(s, (st->flags & FM_BANK_F_MELODIC_DRUMS) && st->nperc ? FM_DRUMS_MELODIC
			: FM_DRUMS_RHYTHM);
}

unsigned fm_bank_song_path(const char *song, unsigned which, char *out, unsigned n)
{
	const char *name = song, *p;
	unsigned d, k, want;

	/* where the name starts: neither separator can occur inside a FAT name,
	 * so taking both lets a host path through as well as a board one */
	for (p = song; *p; p++)
		if (*p == '/' || *p == '\\')
			name = p + 1;
	d = (unsigned)(name - song);
	if (which == FM_BANK_WANT_DEFAULT) {
		want = d + (unsigned)(sizeof FM_BANK_DEFAULT_NAME - 1u);
		if (want < n) {
			memcpy(out, song, d);
			memcpy(out + d, FM_BANK_DEFAULT_NAME, sizeof FM_BANK_DEFAULT_NAME);
		}
		return want;
	}
	k = (unsigned)strlen(name);
	/* only a .mid extension gives way; any other name keeps all of itself and
	 * just gains the suffix, so "song.midi" asks for "song.midi.fmb" */
	if (k > 4u && name[k - 4] == '.' && (name[k - 3] | 0x20) == 'm' && (name[k - 2] | 0x20) == 'i'
			&& (name[k - 1] | 0x20) == 'd')
		k -= 4u;
	want = d + k + (unsigned)(sizeof FM_BANK_EXT - 1u);
	if (want < n) {
		memcpy(out, song, d + k);
		memcpy(out + d + k, FM_BANK_EXT, sizeof FM_BANK_EXT);
	}
	return want;
}
