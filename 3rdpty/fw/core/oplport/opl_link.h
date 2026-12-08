/* Packets on the OPL port: the half of our protocol that is a conversation.
 *
 * The port's register frames -- chip writes and the command page -- are
 * write-only: fire and forget, applied in order with the music (opl_wire.h).
 * Anything that wants an answer is a PACKET instead, and packets are the only
 * thing the port ever sends back, so both directions speak one framing.
 *
 * On the wire a packet is a frame in the address range 0x1C00-0x1FFF whose
 * low 10 address bits are a length (opl_wire.c decodes it):
 *
 *	b0 = 0xF0 | (N >> 6)	b1 = (N & 0x3F) << 1 | 0	then N symbols, bit 7 clear
 *
 * The N symbols are the body, packed 8-to-7 (pkt7.h). The body is
 *
 *	u8 type, u8 seq, payload
 *
 * Requests (host to device):
 *	IDENTIFY, STATUS	no payload; answered with one line of text
 *	DIAG	no payload; one line of text: memory, every stack and buffer
 *		at its high-water mark, for tuning their sizes
 *	BEGIN	u8 kind, u32 LE length	open a transfer of that many bytes
 *	DATA	1+ bytes		the next part of it (no reply)
 *	END	u16 LE CRC-16 (pkt7.h) over every DATA byte, in order
 *	ABORT	no payload
 *
 * Every request but DATA gets exactly one reply: type | 0x80, the request's
 * seq, a code (OPL_LINK_OK or OPL_LINK_E_*), then any text. An unknown type
 * is answered with E_TYPE, so a newer host degrades rather than hangs.
 *
 * A transfer is BEGIN at seq s, DATA at s+1, s+2, ..., END at the next (mod
 * 256). Its first error sticks: later DATA is ignored and the END (or ABORT)
 * answers that error. There is no retransmission -- the host starts again
 * from BEGIN. DATA goes to the sink a byte at a time as it is unpacked, so
 * nothing buffers a packet: the sequence catches a packet lost, the length a
 * transfer cut short, the CRC anything else.
 *
 * A link is one port's conversation: the packet in hand, the transfer it has
 * open, its counts. The OPL port has one (its owner's), USB-MIDI SysEx
 * another (opl_sysex.h), the same packets wrapped differently. Each link runs
 * on the task that feeds it and on that alone; a sink that must hand off to
 * another task does so itself.
 *
 * The sinks are the device's, not a port's, so a transfer holds them for its
 * link: one transfer at a time, device-wide, and the most recent BEGIN wins.
 * A BEGIN on one port while a transfer is open on another aborts that one
 * (through its sink), and its next DATA or its END finds it so: E_BUSY. So an
 * abandoned transfer on one port can never lock the other out. Links on two
 * tasks take the sinks under opl_link_set_lock's lock. */
#ifndef OPL_LINK_H
#define OPL_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pkt7.h"

#ifdef __cplusplus
extern "C" {
#endif

/* OPLPORT_LINK=0 compiles opl_link.c to nothing, for a build with no OPL port
 * at all; the declarations stay, as opl_wire.h's do. The switch is this
 * group's own on purpose -- an integrator may drive it from a build knob of
 * its own, but a project dropping this directory in needs none to get a
 * working port. */
#ifndef OPLPORT_LINK
#define OPLPORT_LINK 1
#endif

#define OPL_LINK_PROTO		4u	/* 'identify' p=, and the MIDI identity reply's */
#define OPL_LINK_MAX_SYMS	1023u	/* N is 10 bits */
#define OPL_LINK_REPLY_MAX	200u	/* reply body bytes: 2 + 229 wire bytes fit a 256 B CDC FIFO */
#define OPL_LINK_TEXT_MAX	(OPL_LINK_REPLY_MAX - 3u)

enum {	/* request types; a reply is the type | OPL_LINK_REPLY */
	OPL_LINK_IDENTIFY = 0x01,
	OPL_LINK_STATUS = 0x02,
	OPL_LINK_DIAG = 0x03,
	OPL_LINK_BEGIN = 0x10,
	OPL_LINK_DATA = 0x11,
	OPL_LINK_END = 0x12,
	OPL_LINK_ABORT = 0x13,
	OPL_LINK_REPLY = 0x80,
};

enum {	/* reply codes */
	OPL_LINK_OK = 0,
	OPL_LINK_E_TYPE = 1,	/* unknown request type */
	OPL_LINK_E_KIND = 2,	/* no sink for that transfer kind */
	OPL_LINK_E_SIZE = 3,	/* transfer too big for the sink, or empty */
	OPL_LINK_E_STATE = 4,	/* END with no transfer open */
	OPL_LINK_E_SEQ = 5,	/* a packet missing from the transfer */
	OPL_LINK_E_LEN = 6,	/* more or fewer bytes than BEGIN declared */
	OPL_LINK_E_CRC = 7,
	OPL_LINK_E_SINK = 8,	/* the sink refused the data (text: why) */
	OPL_LINK_E_BUSY = 9,	/* the sink cannot take a transfer now */
	OPL_LINK_E_PKT = 10,	/* a truncated or malformed packet during the transfer */
	OPL_LINK_E_ARG = 11,	/* request payload the wrong size */
};

enum {	/* transfer kinds */
	OPL_LINK_KIND_BANK = 1,	/* an FMBK image (fm_bank.h), used once it is complete */

	/* 1-127 are this protocol's, named here; 128-255 belong to whichever
	 * application is carrying the protocol, to number as it pleases. The
	 * split matters more here than it does for request types, because the
	 * two degrade differently: an unknown TYPE always draws E_TYPE, but an
	 * unknown KIND draws E_KIND only when no sink claims it. Two projects
	 * numbering different payloads alike would therefore NOT be refused --
	 * the bytes would reach a sink that goes on to parse them as something
	 * else. A host tool tells the dialects apart by identify's 'app=' key
	 * before it sends anything from the application range.
	 *
	 * Nothing in opl_link.c needs to know where the line is: it routes by
	 * looking kinds up in the sink table its owner supplies, so an
	 * application kind is served by registering a sink for it and the core
	 * stays ignorant of the payload. This constant is the reservation, not
	 * a mechanism. */
	OPL_LINK_KIND_APP = 128,	/* first application-defined kind */
};

/* Where one kind of transfer goes. begin returns OPL_LINK_OK or a code
 * (E_SIZE, E_BUSY); feed and end return 0 or the sink's own negative error
 * (reported as E_SINK with it in the text). abort may be called at any time
 * after begin, more than once, and must leave nothing half used. */
typedef struct {
	uint8_t kind;
	int (*begin)(uint32_t len);
	int (*feed)(const uint8_t *p, uint32_t n);
	int (*end)(void);
	void (*abort)(void);
} opl_link_sink_t;

/* What the owner of the port provides. identity, status and diag write one
 * line of text (a trailing CR/LF is dropped); say sends the encoded reply,
 * never waiting (usb_cdc_say). Any may be NULL: a request with no answer
 * gets an empty line. */
typedef struct {
	bool (*say)(const void *buf, size_t n);
	size_t (*identity)(char *buf, size_t cap);
	size_t (*status)(char *buf, size_t cap);
	const opl_link_sink_t *sinks;
	unsigned nsinks;
	size_t (*diag)(char *buf, size_t cap);
} opl_link_ops_t;

/* One port's link (above). Its members are opl_link.c's; it is here so that
 * an owner can allocate one statically. */
typedef struct opl_link {
	const opl_link_ops_t *ops;
	uint32_t ok, bad;	/* packets decoded whole, and bad ones */
	/* the packet in hand */
	bool in;
	pkt7_rx_t rx;
	uint16_t nbytes;	/* body bytes so far */
	uint8_t type, seq;
	uint8_t args[8];	/* the longest non-DATA payload is BEGIN's 5 */
	uint8_t nargs;
	bool args_over;
	/* the transfer, if one is open (it holds the sinks while open and
	 * error-free: see opl_link.c's owner) */
	struct {
		const opl_link_sink_t *sink;
		bool open;
		uint8_t err;		/* first error, sticky; OPL_LINK_OK */
		int sink_rc;		/* the sink's own error behind E_SINK */
		uint8_t next;		/* seq the next packet must have */
		uint32_t len, got;
		uint16_t crc;
		uint8_t stage[16];	/* DATA bytes collected before a sink feed */
		uint8_t nstage;
	} x;
	/* a reply being built */
	char text[OPL_LINK_TEXT_MAX + 1u];
	uint8_t body[OPL_LINK_REPLY_MAX];
	uint8_t wire[2u + (OPL_LINK_REPLY_MAX / 7u + 1u) * 8u];
} opl_link_t;

/* Before the link is first fed. ops must outlive it. */
void opl_link_init(opl_link_t *l, const opl_link_ops_t *ops);

/* Where links run on more than one task: the lock around the sinks (a
 * mutex; NULL, the default, for none). Set before any link is fed. */
void opl_link_set_lock(void (*lock)(void), void (*unlock)(void));

/* The decoder's side (opl_wire.c, opl_sysex.c), the link's task only. */
void opl_link_start(opl_link_t *l);	/* a header was read: a body of symbols follows */
void opl_link_sym(opl_link_t *l, uint8_t sym);	/* the next body symbol */
void opl_link_done(opl_link_t *l);	/* the last of the body came */
void opl_link_cut(opl_link_t *l);	/* the packet ended early (a start byte, the frame guard) */
void opl_link_malformed(opl_link_t *l);	/* a header no sender could have written */
void opl_link_reset(opl_link_t *l);	/* arming: drop the packet in hand, abort a transfer */

/* packets decoded whole, and bad ones (cut, malformed); zeroed by arming */
uint32_t opl_link_ok(const opl_link_t *l);
uint32_t opl_link_bad(const opl_link_t *l);
void opl_link_zero(opl_link_t *l);

/* Encode a whole packet (header + packed body) into out (room for
 * 2 + pkt7_packed_len(n)); returns its length, 0 if the body is too long. */
size_t opl_link_encode(const uint8_t *body, size_t n, uint8_t *out);

#ifdef __cplusplus
}
#endif

#endif /* OPL_LINK_H */
