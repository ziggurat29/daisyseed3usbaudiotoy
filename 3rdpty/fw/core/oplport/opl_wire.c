/* The OPL port's register wire format, decoded (opl_wire.h). */
#include "opl_wire.h"
#include "opl_link.h"
#include "pkt7.h"

#if OPLPORT_WIRE

/* The packet half is optional twice over: a build may not have linked
 * opl_link.c at all (OPLPORT_LINK=0), and a wire may have been given no link
 * (link == NULL) -- either way a consumer that wants register writes and
 * nothing else. A packet header is still read and its symbols still consumed
 * by the length it declared, because the register stream after them has to
 * stay in step; the body is just dropped. */
#if OPLPORT_LINK
static void pkt_start(opl_wire_t *w) { if (w->link) opl_link_start(w->link); }
static void pkt_sym(opl_wire_t *w, uint8_t sym) { if (w->link) opl_link_sym(w->link, sym); }
static void pkt_done(opl_wire_t *w) { if (w->link) opl_link_done(w->link); }
static void pkt_cut(opl_wire_t *w) { if (w->link) opl_link_cut(w->link); }
static void pkt_bad(opl_wire_t *w) { if (w->link) opl_link_malformed(w->link); }
static void pkt_reset(opl_wire_t *w) { if (w->link) opl_link_reset(w->link); }
#else
static void pkt_start(opl_wire_t *w) { (void)w; }
static void pkt_sym(opl_wire_t *w, uint8_t sym) { (void)w; (void)sym; }
static void pkt_done(opl_wire_t *w) { (void)w; }
static void pkt_cut(opl_wire_t *w) { (void)w; }
static void pkt_bad(opl_wire_t *w) { (void)w; }
static void pkt_reset(opl_wire_t *w) { (void)w; }
#endif

/* The opl2board protocol: register byte then value byte, nothing else on the
 * wire. There is no framing at all, so synchronisation rests entirely on not
 * losing a byte and on this state surviving between calls (opl_wire.h).
 *
 * A sink that stops is honoured here as well as in the framed decoder below,
 * which is a deliberate change from the code this was lifted from: that one
 * threw the answer away here, saying "8-bit addresses: never 'park'". They
 * cannot -- this form's addresses stop at 0xFF and the write that ends a feed
 * on our port is 0x1880 -- so the two are the same stream either way, and one
 * rule for both decoders is one thing fewer for a new sink to have to know. */
static size_t decode_pairs(opl_wire_t *w, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (!w->nfr) {
			w->frame[0] = p[i];
			w->nfr = 1;
			continue;
		}
		w->nfr = 0;
		if (w->sink->write(w->sink->ctx, w->frame[0], p[i]))
			return i + 1;	/* stopped: the rest is not the stream's */
	}
	return n;
}

/* The framed protocols -- ours and opl3duoboard, which are the same bytes:
 * three of them carrying a 13-bit address and an 8-bit value,
 *
 *	b0 = (reg >> 6) | 0x80		bit 7 set
 *	b1 = ((reg & 0x3F) << 1) | (val >> 7)
 *	b2 = val & 0x7F			bit 7 clear in both
 *
 * so bit 7 marks the first byte and nothing else. That makes the stream
 * self-synchronising, unlike opl2board: a frame that loses a byte is rejected
 * and the next b0 starts afresh, rather than inverting the rest of the
 * session. Those rejects are counted (opl_wire_desync).
 *
 * The protocols differ only in what is in reach: the command page, a question
 * about an address asked where addresses are applied, and packets (ours only),
 * which are told apart right here, by their first byte, once the second has
 * given the length:
 *
 *	b0 = 0xF0 | (N >> 6)	b1 = (N & 0x3F) << 1	then N symbols
 *
 * A packet's symbols go to the link as they come. A start byte before the
 * last of them means the packet was cut short, and the link is told so. */
static size_t decode_framed(opl_wire_t *w, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		uint8_t b = p[i];

		if (b & 0x80u) {		/* always the start of a frame */
			if (w->nfr)
				w->desync++;	/* the one in hand was truncated */
			if (w->pkt_left) {
				w->pkt_left = 0;
				pkt_cut(w);		/* ...a packet, counted there */
			}
			w->frame[0] = b;
			w->nfr = 1;
			continue;
		}
		if (w->pkt_left) {
			pkt_sym(w, b);
			if (--w->pkt_left == 0)
				pkt_done(w);
			continue;
		}
		if (!w->nfr) {
			w->desync++;		/* continuation with no frame: skip it */
			continue;
		}
		if (w->nfr == 1) {
			if (w->frame[0] >= OPL_PKT_B0 && opl_proto_has_cmds(w->proto)) {
				uint16_t len = (uint16_t)(((w->frame[0] & 0x0Fu) << 6) | (b >> 1));

				w->nfr = 0;
				/* no sender writes these: its symbols are then desync */
				if ((b & 1u) || len == 0 || !pkt7_len_ok(len)) {
					pkt_bad(w);
					continue;
				}
				w->pkt_left = len;
				pkt_start(w);
				continue;
			}
			w->frame[1] = b;
			w->nfr = 2;
			continue;
		}
		w->nfr = 0;
		if (w->sink->write(w->sink->ctx,
				(uint16_t)(((uint16_t)(w->frame[0] & 0x7Fu) << 6) | (w->frame[1] >> 1u)),
				(uint8_t)(((w->frame[1] & 1u) << 7) | b)))
			return i + 1;	/* stopped: the rest is not the stream's */
	}
	return n;
}

void opl_wire_init(opl_wire_t *w, opl_proto_t proto, const opl_wire_sink_t *sink,
		struct opl_link *link)
{
	w->sink = sink;
	w->link = link;
	w->proto = proto;
	opl_wire_reset(w);	/* the counts are the caller's record: see opl_wire.h */
}

void opl_wire_reset(opl_wire_t *w)
{
	w->nfr = 0;
	w->pkt_left = 0;
	pkt_reset(w);		/* a part packet, and any transfer it had open */
}

void opl_wire_gap(opl_wire_t *w)
{
	if (!w->nfr && !w->pkt_left)
		return;		/* the line was quiet with nothing owed */
	w->nfr = 0;
	if (w->pkt_left) {
		w->pkt_left = 0;
		pkt_cut(w);
	}
	w->stale++;
}

size_t opl_wire_feed(opl_wire_t *w, const uint8_t *p, size_t n)
{
	return opl_proto_framed(w->proto) ? decode_framed(w, p, n) : decode_pairs(w, p, n);
}

uint32_t opl_wire_desync(const opl_wire_t *w) { return w->desync; }
uint32_t opl_wire_stale(const opl_wire_t *w) { return w->stale; }
void opl_wire_zero(opl_wire_t *w) { w->desync = w->stale = 0; }

#endif
