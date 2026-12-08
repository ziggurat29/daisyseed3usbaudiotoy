/* Packets on the OPL port: requests, transfers, replies (opl_link.h). */
#include <string.h>
#include "opl_link.h"
#include "pkt7.h"

#if OPLPORT_LINK

#define ARGS_MAX (sizeof ((opl_link_t *)0)->args)
#define STAGE (sizeof ((opl_link_t *)0)->x.stage)

/* The link whose transfer holds the sinks (opl_link.h), NULL when none does:
 * set by a BEGIN the sink took, cleared by its END, an error, an abort, or
 * a later BEGIN on any link. Read and written under the lock only, as is
 * every sink call. */
static opl_link_t *s_owner;
static void (*s_lock)(void), (*s_unlock)(void);

static void lock(void)
{
	if (s_lock)
		s_lock();
}

static void unlock(void)
{
	if (s_unlock)
		s_unlock();
}

void opl_link_set_lock(void (*lk)(void), void (*ul)(void))
{
	s_lock = lk;
	s_unlock = ul;
}

size_t opl_link_encode(const uint8_t *body, size_t n, uint8_t *out)
{
	size_t syms = pkt7_packed_len(n);

	if (n == 0 || syms > OPL_LINK_MAX_SYMS)
		return 0;
	out[0] = (uint8_t)(0xF0u | (syms >> 6));
	out[1] = (uint8_t)((syms & 0x3Fu) << 1);
	return 2u + pkt7_pack(body, n, out + 2);
}

static void reply(opl_link_t *l, uint8_t code, const char *text, size_t tn)
{
	if (!l->ops || !l->ops->say)
		return;
	while (tn && (text[tn - 1u] == '\n' || text[tn - 1u] == '\r'))
		tn--;
	if (tn > OPL_LINK_TEXT_MAX)
		tn = OPL_LINK_TEXT_MAX;
	l->body[0] = (uint8_t)(l->type | OPL_LINK_REPLY);
	l->body[1] = l->seq;
	l->body[2] = code;
	if (tn)
		memcpy(l->body + 3, text, tn);
	size_t n = opl_link_encode(l->body, 3u + tn, l->wire);

	if (n)
		(void)l->ops->say(l->wire, n);	/* dropped if the peer is not reading */
}

/* "rc=-3": the sink's own error, for E_SINK's text */
static size_t rc_text(int rc, char *buf)
{
	char tmp[12];
	size_t n = 0, k = 0;
	unsigned v = rc < 0 ? (unsigned)-rc : (unsigned)rc;

	memcpy(buf, "rc=", 3);
	n = 3;
	if (rc < 0)
		buf[n++] = '-';
	do
		tmp[k++] = (char)('0' + v % 10u);
	while ((v /= 10u) != 0);
	while (k)
		buf[n++] = tmp[--k];
	return n;
}

static void reply_code(opl_link_t *l, uint8_t code)
{
	if (code == OPL_LINK_E_SINK) {
		char t[16];

		reply(l, code, t, rc_text(l->x.sink_rc, t));
	} else {
		reply(l, code, NULL, 0);
	}
}

/* The link lets go of the sinks, if it still holds them: aborted, so that
 * nothing half written is ever used. A link a later BEGIN took them from
 * has nothing to let go -- that BEGIN aborted its sink already. */
static void release(opl_link_t *l)
{
	lock();
	if (s_owner == l) {
		if (l->x.sink->abort)
			l->x.sink->abort();
		s_owner = NULL;
	}
	unlock();
}

static void x_close(opl_link_t *l)
{
	if (l->x.open)
		release(l);
	l->x.open = false;
	l->x.sink = NULL;
}

static void x_fail(opl_link_t *l, uint8_t err)
{
	if (!l->x.open || l->x.err)
		return;
	l->x.err = err;
	release(l);	/* nothing half used from here on */
}

static void x_flush(opl_link_t *l)
{
	if (l->x.nstage && l->x.open && !l->x.err) {
		bool mine;
		int rc = 0;

		lock();
		mine = s_owner == l;
		if (mine && l->x.sink->feed)
			rc = l->x.sink->feed(l->x.stage, l->x.nstage);
		unlock();
		if (!mine) {
			x_fail(l, OPL_LINK_E_BUSY);	/* another port's BEGIN took the sinks */
		} else if (rc) {
			l->x.sink_rc = rc;
			x_fail(l, OPL_LINK_E_SINK);
		}
	}
	l->x.nstage = 0;
}

static void x_byte(opl_link_t *l, uint8_t b)
{
	if (!l->x.open || l->x.err)
		return;
	if (l->x.got >= l->x.len) {
		x_fail(l, OPL_LINK_E_LEN);
		return;
	}
	l->x.got++;
	l->x.crc = pkt7_crc16(l->x.crc, &b, 1);
	l->x.stage[l->x.nstage++] = b;
	if (l->x.nstage == STAGE)
		x_flush(l);
}

/* the seq of a packet that belongs to the open transfer */
static void x_seq(opl_link_t *l, uint8_t seq)
{
	if (!l->x.open)
		return;
	if (seq != l->x.next)
		x_fail(l, OPL_LINK_E_SEQ);
	l->x.next = (uint8_t)(seq + 1u);
}

static void do_begin(opl_link_t *l)
{
	if (l->nargs != 5u || l->args_over) {
		reply_code(l, OPL_LINK_E_ARG);
		return;
	}
	x_close(l);		/* a BEGIN abandons whatever was open */
	const opl_link_sink_t *sink = NULL;
	uint32_t len = (uint32_t)l->args[1] | (uint32_t)l->args[2] << 8 | (uint32_t)l->args[3] << 16
			| (uint32_t)l->args[4] << 24;

	for (unsigned i = 0; l->ops && i < l->ops->nsinks; i++)
		if (l->ops->sinks[i].kind == l->args[0])
			sink = &l->ops->sinks[i];
	if (!sink) {
		reply_code(l, OPL_LINK_E_KIND);
		return;
	}
	if (len == 0) {
		reply_code(l, OPL_LINK_E_SIZE);
		return;
	}
	lock();
	/* the most recent BEGIN wins: a transfer open on another port is
	 * aborted here, and finds out at its next DATA or its END (E_BUSY) */
	if (s_owner) {
		if (s_owner->x.sink->abort)
			s_owner->x.sink->abort();
		s_owner = NULL;
	}
	int rc = sink->begin ? sink->begin(len) : OPL_LINK_OK;

	if (rc == OPL_LINK_OK)
		s_owner = l;
	unlock();
	if (rc != OPL_LINK_OK) {
		reply_code(l, (uint8_t)rc);
		return;
	}
	memset(&l->x, 0, sizeof l->x);
	l->x.sink = sink;
	l->x.open = true;
	l->x.len = len;
	l->x.crc = PKT7_CRC_INIT;
	l->x.next = (uint8_t)(l->seq + 1u);
	reply_code(l, OPL_LINK_OK);
}

static void do_end(opl_link_t *l)
{
	if (!l->x.open) {
		reply_code(l, OPL_LINK_E_STATE);
		return;
	}
	x_flush(l);
	if (l->nargs != 2u || l->args_over)
		x_fail(l, OPL_LINK_E_ARG);
	else if (l->x.got != l->x.len)
		x_fail(l, OPL_LINK_E_LEN);
	else if (l->x.crc != (uint16_t)(l->args[0] | l->args[1] << 8))
		x_fail(l, OPL_LINK_E_CRC);
	if (!l->x.err) {
		bool mine;
		int rc = 0;

		lock();
		mine = s_owner == l;
		if (mine) {
			rc = l->x.sink->end ? l->x.sink->end() : 0;
			if (!rc)
				s_owner = NULL;	/* complete: the sink keeps it, no abort */
		}
		unlock();
		if (!mine) {
			x_fail(l, OPL_LINK_E_BUSY);
		} else if (rc) {
			l->x.sink_rc = rc;
			x_fail(l, OPL_LINK_E_SINK);
		} else {
			l->x.open = false;
		}
	}
	uint8_t err = l->x.err;

	x_close(l);
	reply_code(l, err);
}

static void dispatch(opl_link_t *l)
{
	size_t n;

	switch (l->type) {
	case OPL_LINK_IDENTIFY:
	case OPL_LINK_STATUS:
	case OPL_LINK_DIAG: {
		size_t (*fn)(char *, size_t) = !l->ops ? NULL
				: l->type == OPL_LINK_IDENTIFY ? l->ops->identity
				: l->type == OPL_LINK_STATUS ? l->ops->status : l->ops->diag;

		if (l->nargs || l->args_over) {
			reply_code(l, OPL_LINK_E_ARG);
			break;
		}
		n = fn ? fn(l->text, sizeof l->text) : 0;
		reply(l, OPL_LINK_OK, l->text, n < sizeof l->text ? n : sizeof l->text - 1u);
		break;
	}
	case OPL_LINK_BEGIN:
		do_begin(l);
		break;
	case OPL_LINK_DATA:
		x_flush(l);
		if (l->nbytes == 2u)
			x_fail(l, OPL_LINK_E_ARG);	/* no data: a sender bug, not a gap */
		break;			/* never answered */
	case OPL_LINK_END:
		do_end(l);
		break;
	case OPL_LINK_ABORT:
		x_close(l);
		reply_code(l, l->nargs || l->args_over ? OPL_LINK_E_ARG : OPL_LINK_OK);
		break;
	default:
		reply_code(l, OPL_LINK_E_TYPE);
		break;
	}
}

void opl_link_init(opl_link_t *l, const opl_link_ops_t *ops)
{
	memset(l, 0, sizeof *l);
	l->ops = ops;
}

void opl_link_start(opl_link_t *l)
{
	l->in = true;
	pkt7_rx_init(&l->rx);
	l->nbytes = 0;
	l->nargs = 0;
	l->args_over = false;
}

void opl_link_sym(opl_link_t *l, uint8_t sym)
{
	uint8_t b;

	if (!l->in || !pkt7_rx_sym(&l->rx, sym, &b))
		return;
	switch (l->nbytes++) {
	case 0:
		l->type = b;
		return;
	case 1:
		l->seq = b;
		/* A transfer's packets are checked as soon as their seq is known,
		 * so that DATA can stream into the sink behind it. */
		if (l->type == OPL_LINK_DATA || l->type == OPL_LINK_END)
			x_seq(l, b);
		return;
	default:
		break;
	}
	if (l->type == OPL_LINK_DATA)
		x_byte(l, b);
	else if (l->nargs < ARGS_MAX)
		l->args[l->nargs++] = b;
	else
		l->args_over = true;
}

void opl_link_done(opl_link_t *l)
{
	if (!l->in)
		return;
	l->in = false;
	if (l->nbytes < 2u) {		/* not even a type and a seq */
		l->bad++;
		x_fail(l, OPL_LINK_E_PKT);
		return;
	}
	l->ok++;
	dispatch(l);
}

void opl_link_cut(opl_link_t *l)
{
	if (!l->in)
		return;
	l->in = false;
	l->bad++;
	x_flush(l);
	x_fail(l, OPL_LINK_E_PKT);	/* it may have been one of the transfer's */
}

void opl_link_malformed(opl_link_t *l)
{
	l->bad++;
	x_fail(l, OPL_LINK_E_PKT);
}

void opl_link_reset(opl_link_t *l)
{
	l->in = false;
	x_close(l);
}

uint32_t opl_link_ok(const opl_link_t *l) { return l->ok; }
uint32_t opl_link_bad(const opl_link_t *l) { return l->bad; }
void opl_link_zero(opl_link_t *l) { l->ok = l->bad = 0; }
#endif
