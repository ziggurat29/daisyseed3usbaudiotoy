/* Standard MIDI File player -- see fm_smf.h */
#include <string.h>
#include "fm_smf.h"
#include "fm_evsynth.h"	/* the GM sink the player applies our events through */

#define DEFAULT_TEMPO 500000u	/* us per quarter note (120 bpm) */
#define FRAME_DEN 256000000u	/* us * fs_q8 per frame */

static uint32_t be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint32_t be32(const uint8_t *p) { return (be16(p) << 16) | be16(p + 2); }

/* the track's next byte; -1 at its end or on a read error */
static int rb(fm_smf_t *m, fm_smf_trk_t *t)
{
	int b;

	if (t->pos >= t->end)
		return -1;
	b = fm_src_byte(m->src, &m->win[t - m->st.trk], t->pos);
	if (b < 0) {
		m->read_errs++;
		t->end = t->pos;	/* the track ends here */
		return -1;
	}
	t->pos++;
	return b;
}

static bool vlq(fm_smf_t *m, fm_smf_trk_t *t, uint32_t *v)
{
	uint32_t x = 0;

	for (unsigned i = 0; i < 4u; i++) {
		int b = rb(m, t);
		if (b < 0)
			return false;
		x = (x << 7) | ((uint32_t)b & 0x7Fu);
		if (!(b & 0x80)) {
			*v = x;
			return true;
		}
	}
	return false;
}

/* read the delta time before the track's next event */
static void trk_next(fm_smf_t *m, fm_smf_trk_t *t)
{
	uint32_t d;

	if (!vlq(m, t, &d))
		t->done = 1;
	else
		t->tick += d;
}

/* skip n bytes of the track; false if it ends first */
static bool skip(fm_smf_trk_t *t, uint32_t n)
{
	if (n > t->end - t->pos) {
		t->done = 1;
		return false;
	}
	t->pos += n;
	return true;
}

/* find the track chunks; state at the start of the song */
static int init_tracks(fm_smf_t *m)
{
	uint32_t len = m->src->len, off = 8u + m->hdr_len;
	unsigned n = 0;

	memset(&m->st, 0, sizeof(m->st));
	m->st.tempo = DEFAULT_TEMPO;
	while (off + 8u <= len && n < m->ntrk) {
		uint8_t h[8];
		uint32_t clen, start, end;

		if (fm_src_read(m->src, off, h, 8))
			return FM_SMF_E_SHORT;
		clen = be32(h + 4);
		start = off + 8u;
		end = (clen > len - start) ? len : start + clen;	/* truncated: play what is there */
		if (!memcmp(h, "MTrk", 4)) {
			if (n >= FM_SMF_MAX_TRACKS)
				return FM_SMF_E_TRACKS;
			m->st.trk[n].pos = start;
			m->st.trk[n].end = end;
			trk_next(m, &m->st.trk[n]);
			n++;
		}
		if (end >= len)
			break;
		off = end;
	}
	if (!n)
		return FM_SMF_E_SHORT;
	m->ntrk = (uint16_t)n;
	return FM_SMF_OK;
}

/* frames for dt ticks from now */
static uint32_t frames(fm_smf_t *m, uint32_t dt)
{
	uint64_t us = (uint64_t)dt * (m->smpte ? m->tick_num : m->st.tempo) + m->us_frac;
	uint64_t whole = us / m->tick_den, f, w;

	m->us_frac = us % m->tick_den;
	f = whole * m->fs_q8 + m->fr_frac;
	w = f / FRAME_DEN;
	m->fr_frac = f % FRAME_DEN;
	if (w)
		m->moved = true;
	return w > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)w;
}

/* track with the next event; NULL at the end of the song */
static fm_smf_trk_t *pick(fm_smf_t *m)
{
	fm_smf_trk_t *best = NULL;

	if (m->format == 2u) {
		while (m->st.cur < m->ntrk && m->st.trk[m->st.cur].done) {
			m->st.cur++;
			m->st.tick = 0;		/* each track keeps its own time from 0 */
		}
		return m->st.cur < m->ntrk ? &m->st.trk[m->st.cur] : NULL;
	}
	for (unsigned i = 0; i < m->ntrk; i++) {
		fm_smf_trk_t *t = &m->st.trk[i];
		if (!t->done && (!best || t->tick < best->tick))
			best = t;
	}
	return best;
}

/* back to the loop point; false if the song ends instead */
static bool jump(fm_smf_t *m)
{
	if (!m->moved) {			/* the loop holds no time: stop rather than spin */
		m->ended = true;
		return false;
	}
	m->moved = false;
	if (m->loops > 0)
		m->loops--;
	if (m->have_loop)
		m->st = m->loop_st;
	else
		(void)init_tracks(m);
	return true;
}

static bool is_reset(const uint8_t *d, uint32_t len)
{
	return (len == 5u && d[0] == 0x7Eu && d[2] == 0x09u && d[3] == 0x01u) ||	/* GM System On */
		(len == 10u && d[0] == 0x41u && d[2] == 0x42u && d[3] == 0x12u && d[4] == 0x40u &&
		 d[5] == 0x00u && d[6] == 0x7Fu);					/* GS Reset */
}

/* one event of track t (at the current tick); true if it gave *ev */
static bool event(fm_smf_t *m, fm_smf_trk_t *t, fm_ev_t *ev)
{
	int b = rb(m, t);
	uint8_t st;
	uint32_t len;
	bool out = false, mark = false;

	if (b < 0) {
		t->done = 1;
		return false;
	}
	if (b & 0x80)
		st = (uint8_t)b;
	else if (t->rs) {
		st = t->rs;
		t->pos--;		/* that was the first data byte */
	} else {			/* data with no status: corrupt track */
		t->done = 1;
		m->skipped++;
		return false;
	}

	if (st == 0xFFu) {		/* meta */
		int type = rb(m, t);
		if (type < 0 || !vlq(m, t, &len) || len > t->end - t->pos) {
			t->done = 1;
			return false;
		}
		if (type == 0x2F) {	/* end of track */
			t->done = 1;
			return false;
		}
		if (type == 0x51 && len >= 3u) {
			int a = rb(m, t), b1 = rb(m, t), c = rb(m, t);
			uint32_t tempo = ((uint32_t)a << 16) | ((uint32_t)b1 << 8) | (uint32_t)c;
			if (a < 0 || b1 < 0 || c < 0) {
				t->done = 1;
				return false;
			}
			m->st.tempo = tempo ? tempo : 1u;
			len -= 3u;
		}
		if (!skip(t, len))
			return false;
	} else if (st == 0xF0u || st == 0xF7u) {	/* SysEx (data excludes the F0) */
		uint8_t d[10];
		if (!vlq(m, t, &len) || len > t->end - t->pos) {
			t->done = 1;
			return false;
		}
		if (st == 0xF0u && len <= sizeof(d)) {
			for (uint32_t i = 0; i < len; i++) {
				int x = rb(m, t);
				if (x < 0) {
					t->done = 1;
					return false;
				}
				d[i] = (uint8_t)x;
			}
			if (is_reset(d, len)) {
				ev->type = FM_EV_RESET;
				out = true;
			} else
				m->skipped++;
		} else {
			m->skipped++;
			if (!skip(t, len))
				return false;
		}
	} else if (st > 0xF0u) {	/* not valid in a file */
		t->done = 1;
		m->skipped++;
		return false;
	} else {			/* channel message */
		unsigned n = ((st & 0xE0u) == 0xC0u) ? 1u : 2u;
		int d1, d2 = 0;
		if (t->end - t->pos < n) {
			t->done = 1;
			return false;
		}
		t->rs = st;
		d1 = rb(m, t);
		if (n > 1u)
			d2 = rb(m, t);
		if (d1 < 0 || d2 < 0) {
			t->done = 1;
			return false;
		}
		if ((st & 0xF0u) == 0xB0u) {
			mark = (d1 == 111 || d1 == 116) && !m->have_loop;
			if (d1 == 117 && m->have_loop && m->loops)
				m->jump_pending = true;
		}
		ev->type = FM_EV_MIDI;
		ev->a = st;
		ev->b = (uint8_t)d1;
		ev->c = (uint8_t)d2;
		out = true;
	}
	trk_next(m, t);
	if (mark) {
		m->have_loop = true;
		m->loop_st = m->st;
	}
	return out;
}

void fm_smf_next(fm_smf_t *m, fm_ev_t *ev)
{
	uint32_t wait = 0;

	for (;;) {
		fm_smf_trk_t *t;

		if (m->jump_pending) {
			m->jump_pending = false;
			if (jump(m)) {
				ev->type = FM_EV_ALL_OFF;
				break;
			}
		}
		if (m->ended) {
			ev->type = FM_EV_END;
			break;
		}
		t = pick(m);
		if (!t) {
			if (m->loops)
				m->jump_pending = true;
			else
				m->ended = true;
		} else if (t->tick > m->st.tick) {
			uint32_t f = frames(m, t->tick - m->st.tick);
			wait = f > 0xFFFFFFFFu - wait ? 0xFFFFFFFFu : wait + f;
			m->st.tick = t->tick;
		} else if (event(m, t, ev))
			break;
	}
	ev->wait = wait;
}

bool fm_smf_pop(void *ctx, fm_ev_t *ev)
{
	fm_smf_next(ctx, ev);
	return true;
}

static void restart(fm_smf_t *m)
{
	(void)init_tracks(m);
	m->have_loop = false;
	m->us_frac = 0;
	m->fr_frac = 0;
	m->ended = false;
	m->jump_pending = false;
	m->skipped = 0;
	m->moved = false;
	fm_evplay_init(&m->play);
	m->notes = 0;
}

static int open_common(fm_smf_t *m, uint32_t fs_q8)
{
	uint8_t h[14];
	uint32_t div, ms = 0;
	int rc;

	for (unsigned i = 0; i < FM_SMF_MAX_TRACKS; i++)
		fm_win_reset(&m->win[i]);
	if (m->src->len < 14u || fm_src_read(m->src, 0, h, 14) || memcmp(h, "MThd", 4) || be32(h + 4) < 6u)
		return FM_SMF_E_MAGIC;
	m->hdr_len = be32(h + 4);
	if (m->hdr_len > m->src->len - 8u)
		return FM_SMF_E_SHORT;
	m->format = (uint16_t)be16(h + 8);
	m->ntrk = (uint16_t)be16(h + 10);
	div = be16(h + 12);
	if (m->format > 2u || !m->ntrk)
		return FM_SMF_E_FORMAT;
	if (div & 0x8000u) {		/* SMPTE: -frames per second, ticks per frame */
		unsigned fps = 256u - (div >> 8), tpf = div & 0xFFu;
		m->smpte = true;
		m->tick_num = fps == 29u ? 1001000u : 1000000u;	/* 29 = 29.97 drop frame */
		m->tick_den = (fps == 29u ? 30u : fps) * tpf;
	} else
		m->tick_den = div;
	if (!m->tick_den)
		return FM_SMF_E_FORMAT;
	rc = init_tracks(m);
	if (rc)
		return rc;

	/* length: a dry pass at 1000 "Hz" (frames = ms), then back to the start */
	m->fs_q8 = 1000u << 8;
	for (;;) {
		fm_ev_t ev;
		fm_smf_next(m, &ev);
		ms = ev.wait > 0xFFFFFFFFu - ms ? 0xFFFFFFFFu : ms + ev.wait;
		if (ev.type == FM_EV_END)
			break;
	}
	m->length_ms = ms;
	m->fs_q8 = fs_q8;
	restart(m);
	return FM_SMF_OK;
}

int fm_smf_open_src(fm_smf_t *m, fm_src_t *src, uint32_t fs_q8)
{
	memset(m, 0, sizeof(*m));
	m->src = src;
	return open_common(m, fs_q8);
}

int fm_smf_open(fm_smf_t *m, const uint8_t *img, uint32_t len, uint32_t fs_q8)
{
	memset(m, 0, sizeof(*m));
	fm_src_mem(&m->own, img, len);
	m->src = &m->own;
	return open_common(m, fs_q8);
}

void fm_smf_loop(fm_smf_t *m, int count)
{
	m->loops = m->loops_set = count;
}

void fm_smf_rewind(fm_smf_t *m)
{
	restart(m);
	m->loops = m->loops_set;
}

void fm_smf_render(fm_smf_t *m, fm_synth_t *s, int16_t *out, unsigned n)
{
	fm_ev_sink_t sink = fm_evsynth_sink(s);

	fm_evplay_render(&m->play, &s->opl, &sink, fm_smf_pop, m, out, n);
	m->notes = m->play.notes;
}

uint32_t fm_smf_pos_ms(const fm_smf_t *m)
{
	return (uint32_t)((uint64_t)m->play.frames * 256000u / m->fs_q8);
}
