/* Byte sources for the file players (portable): an image in memory, or any
 * storage behind a read callback (a file on a drive, streamed).
 *
 * Players read through small windows (fm_win_t): a byte outside the window
 * refills it from the source. A memory source needs no window (bytes are
 * read in place).
 */
#ifndef FM_SRC_H
#define FM_SRC_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef FM_WIN_SIZE
#define FM_WIN_SIZE 128u	/* bytes per window */
#endif

typedef struct fm_src fm_src_t;

struct fm_src {
	uint32_t len;
	const uint8_t *mem;	/* the whole image in memory (read unused), or NULL */
	/* n bytes at off (off + n <= len) into buf; 0 = ok */
	int (*read)(fm_src_t *s, uint32_t off, void *buf, uint32_t n);
};

typedef struct {
	uint32_t off, n;	/* source bytes [off, off + n) are in buf */
	uint8_t buf[FM_WIN_SIZE];
} fm_win_t;

static inline void fm_src_mem(fm_src_t *s, const uint8_t *p, uint32_t len)
{
	s->len = len;
	s->mem = p;
	s->read = 0;
}

static inline void fm_win_reset(fm_win_t *w)
{
	w->n = 0;
}

/* byte at off through window w; -1 past the end or on a read error */
int fm_src_byte(fm_src_t *s, fm_win_t *w, uint32_t off);

/* n bytes at off into buf (no window); 0 = ok, -1 past the end or error */
int fm_src_read(fm_src_t *s, uint32_t off, void *buf, uint32_t n);

#ifdef __cplusplus
}
#endif

#endif /* FM_SRC_H */
