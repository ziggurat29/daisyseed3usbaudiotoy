/* Byte sources -- see fm_src.h */
#include <string.h>
#include "fm_src.h"

int fm_src_read(fm_src_t *s, uint32_t off, void *buf, uint32_t n)
{
	if (off > s->len || n > s->len - off)
		return -1;
	if (s->mem) {
		memcpy(buf, s->mem + off, n);
		return 0;
	}
	return n && s->read(s, off, buf, n) ? -1 : 0;
}

int fm_src_byte(fm_src_t *s, fm_win_t *w, uint32_t off)
{
	uint32_t n;

	if (off >= s->len)
		return -1;
	if (s->mem)
		return s->mem[off];
	if (off - w->off < w->n)
		return w->buf[off - w->off];
	n = s->len - off < FM_WIN_SIZE ? s->len - off : FM_WIN_SIZE;
	if (s->read(s, off, w->buf, n)) {
		w->n = 0;
		return -1;
	}
	w->off = off;
	w->n = n;
	return w->buf[0];
}
