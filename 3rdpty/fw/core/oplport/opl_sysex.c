/* Our packets as MIDI SysEx on the USB-MIDI port (opl_sysex.h). */
#include <string.h>
#include "opl_sysex.h"
#include "pkt7.h"

#if OPLPORT_SYSEX

/* USB-MIDI 1.0 code index number -> MIDI bytes the packet carries */
static const uint8_t k_cin_len[16] = { 0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1 };
enum {
	CIN_SX = 0x4u,		/* SysEx starts or continues: 3 bytes */
	CIN_SX_END1 = 0x5u,	/* SysEx ends with 1, 2, 3 bytes */
	CIN_SX_END3 = 0x7u,
	CIN_BYTE = 0xFu,	/* a single byte: realtime, mostly */
};
static const uint8_t k_id[3] = { OPL_SYSEX_ID0, OPL_SYSEX_ID1, OPL_SYSEX_ID2 };

enum {
	SX_OFF,		/* not in an F0 7D SysEx */
	SX_ID,		/* in one, matching the rest of k_id */
	SX_BODY,	/* ours: symbols to the link */
	SX_SKIP,	/* someone else's, or ours gone bad: swallowed to its end */
};

static opl_link_t s_sx_link;
static opl_link_ops_t s_sx_ops;
static bool (*s_sx_put)(const uint8_t pkt[4]);
static uint8_t s_sx_st, s_sx_k;
static uint16_t s_sx_nsym;

/* a reply on its way: F0, the ID, the body's symbols, F7 */
static uint8_t s_sx_tx[1u + sizeof k_id + sizeof s_sx_link.wire - 2u + 1u];
static uint16_t s_sx_tx_n, s_sx_tx_pos;

/* an F0 7E being watched for an Identity Request: its bytes after the F0
 * (7E, id, 06, 01 for one), or UV_OFF when not in one */
#define UV_OFF 0xFFu
static uint8_t s_uv[4], s_uv_n = UV_OFF;

static bool say(const void *buf, size_t n);
static bool tx_queue(const uint8_t *p, size_t n);

void opl_sysex_init(const opl_link_ops_t *ops, bool (*put)(const uint8_t pkt[4]))
{
	s_sx_ops = *ops;
	s_sx_ops.say = say;
	s_sx_put = put;
	opl_link_init(&s_sx_link, &s_sx_ops);
	opl_sysex_drop();
}

opl_link_t *opl_sysex_link(void)
{
	return &s_sx_link;
}

/* the SysEx ended (F7): ours is a whole packet, if its length could be one */
static void sx_end(void)
{
	if (s_sx_st == SX_BODY) {
		if (s_sx_nsym == 0 || !pkt7_len_ok(s_sx_nsym))
			opl_link_cut(&s_sx_link);	/* no packer writes that: counted bad */
		else
			opl_link_done(&s_sx_link);
	}
	s_sx_st = SX_OFF;
}

/* the SysEx stopped without its F7: a packet cut short */
static void sx_abandon(void)
{
	if (s_sx_st == SX_BODY)
		opl_link_cut(&s_sx_link);
	s_sx_st = SX_OFF;
}

static void sx_byte(uint8_t b)
{
	if (b == 0xF7u) {
		sx_end();
		return;
	}
	if (b & 0x80u) {		/* a status byte inside: a broken SysEx */
		sx_abandon();
		return;
	}
	switch (s_sx_st) {
	case SX_ID:
		if (b != k_id[s_sx_k]) {
			s_sx_st = SX_SKIP;		/* someone else's 7D */
			return;
		}
		if (++s_sx_k == sizeof k_id) {
			s_sx_st = SX_BODY;
			s_sx_nsym = 0;
			opl_link_start(&s_sx_link);
		}
		return;
	case SX_BODY:
		if (++s_sx_nsym > OPL_LINK_MAX_SYMS) {
			opl_link_cut(&s_sx_link);	/* longer than any packet */
			s_sx_st = SX_SKIP;
			return;
		}
		opl_link_sym(&s_sx_link, b);
		return;
	default:
		return;
	}
}

/* MIDI's Identity Reply (opl_sysex.h): what this build is */
static void identity_reply(uint8_t id)
{
	const uint8_t r[] = { 0xF0u, 0x7Eu, id, 0x06u, 0x02u, OPL_SYSEX_ID0, OPL_SYSEX_ID1, OPL_SYSEX_ID2,
			OPLPORT_DEVICE ? OPL_SYSEX_MEMBER_DEVICE : OPL_SYSEX_MEMBER_FULL, (uint8_t)OPLPORT_CHIP,
			(uint8_t)OPL_LINK_PROTO, 0, 0, 0, 0xF7u };

	(void)tx_queue(r, sizeof r);	/* dropped if a reply still waits */
}

static void uv_byte(uint8_t b)
{
	if (s_uv_n == UV_OFF)
		return;
	if (b == 0xF7u) {
		if (s_uv_n == 4u && s_uv[0] == 0x7Eu && s_uv[2] == 0x06u && s_uv[3] == 0x01u)
			identity_reply(s_uv[1]);
		s_uv_n = UV_OFF;
	} else if (b & 0x80u) {
		s_uv_n = UV_OFF;		/* a status byte: no request after all */
	} else if (s_uv_n < sizeof s_uv) {
		s_uv[s_uv_n++] = b;
	} else {
		s_uv_n = sizeof s_uv + 1u;	/* longer than a request: just wait for its end */
	}
}

/* Every packet is watched for an Identity Request, whoever it goes to */
static void uv_watch(const uint8_t pkt[4], unsigned cin, unsigned n, bool sx)
{
	if (cin == CIN_BYTE && pkt[1] >= 0xF8u)
		return;				/* realtime, between SysEx bytes */
	if (!sx) {
		s_uv_n = UV_OFF;
		return;
	}
	unsigned i = 1;

	if (pkt[1] == 0xF0u) {
		s_uv_n = 0;
		i = 2;
	}
	for (; i <= n && s_uv_n != UV_OFF; i++)
		uv_byte(pkt[i]);
	if (cin != CIN_SX)
		s_uv_n = UV_OFF;		/* ended, F7 or not */
}

bool opl_sysex_usb(const uint8_t pkt[4])
{
	unsigned cin = pkt[0] & 0x0Fu, n = k_cin_len[cin];
	bool sx = cin >= CIN_SX && cin <= CIN_SX_END3;

	uv_watch(pkt, cin, n, sx);

	/* a SysEx starting while ours is open: ours was cut short */
	if (s_sx_st != SX_OFF && sx && pkt[1] == 0xF0u)
		sx_abandon();
	if (s_sx_st == SX_OFF) {
		if (!(sx && n >= 2u && pkt[1] == 0xF0u && pkt[2] == k_id[0]))
			return false;		/* not an F0 7D: the synth's */
		s_sx_st = SX_ID;
		s_sx_k = 1;
		for (unsigned i = 3; i <= n; i++)
			sx_byte(pkt[i]);
		if (cin != CIN_SX && s_sx_st != SX_OFF)
			sx_abandon();		/* an end packet with no F7 */
		return true;
	}
	if (cin == CIN_BYTE && pkt[1] >= 0xF8u)
		return false;			/* realtime, between SysEx bytes */
	if (!sx) {
		sx_abandon();			/* another message: ours ended unfinished */
		return false;
	}
	for (unsigned i = 1; i <= n && s_sx_st != SX_OFF; i++)
		sx_byte(pkt[i]);
	if (cin != CIN_SX && s_sx_st != SX_OFF)
		sx_abandon();
	return true;
}

/* the link's reply, a whole packet as the OPL port would send it: its
 * 2-byte header gives way to the SysEx wrapper */
static bool say(const void *buf, size_t n)
{
	const uint8_t *w = buf;
	size_t syms = n - 2u;

	if (s_sx_tx_pos < s_sx_tx_n || n < 3u || 1u + sizeof k_id + syms + 1u > sizeof s_sx_tx)
		return false;		/* one still waiting: this one is dropped */
	s_sx_tx[0] = 0xF0u;
	memcpy(s_sx_tx + 1, k_id, sizeof k_id);
	memcpy(s_sx_tx + 1 + sizeof k_id, w + 2, syms);
	s_sx_tx[1u + sizeof k_id + syms] = 0xF7u;
	s_sx_tx_n = (uint16_t)(1u + sizeof k_id + syms + 1u);
	s_sx_tx_pos = 0;
	opl_sysex_pump();
	return true;
}

/* a whole SysEx of our own making, F0 to F7, to go as a reply does */
static bool tx_queue(const uint8_t *p, size_t n)
{
	if (s_sx_tx_pos < s_sx_tx_n || n > sizeof s_sx_tx)
		return false;
	memcpy(s_sx_tx, p, n);
	s_sx_tx_n = (uint16_t)n;
	s_sx_tx_pos = 0;
	opl_sysex_pump();
	return true;
}

void opl_sysex_pump(void)
{
	while (s_sx_put && s_sx_tx_pos < s_sx_tx_n) {
		unsigned left = (unsigned)(s_sx_tx_n - s_sx_tx_pos);
		unsigned k = left > 3u ? 3u : left;
		uint8_t p[4] = { (uint8_t)(left > 3u ? CIN_SX : CIN_SX_END1 + k - 1u), 0, 0, 0 };

		memcpy(p + 1, s_sx_tx + s_sx_tx_pos, k);
		if (!s_sx_put(p))
			return;		/* the rest when there is room */
		s_sx_tx_pos = (uint16_t)(s_sx_tx_pos + k);
	}
}

bool opl_sysex_pending(void)
{
	return s_sx_tx_pos < s_sx_tx_n;
}

void opl_sysex_drop(void)
{
	sx_abandon();
	s_uv_n = UV_OFF;
	s_sx_tx_n = s_sx_tx_pos = 0;
}
#endif
