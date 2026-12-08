/* The OPL port's register wire format: the write-only half of the protocol.
 *
 * The port is a byte pipe that a PC writes OPL register writes to -- DOSBox-X
 * pointed at it with 'oplemu=opl2board' or 'oplemu=opl3duoboard', or one of
 * our own tools. Those writes are fire and forget, applied in order with the
 * music. Anything that wants an answer is a PACKET instead (opl_link.h), and
 * the two share this one framing, told apart by the address a frame carries.
 *
 * What is here is the decoder for those bytes and nothing else. It keeps no
 * clock, no capture, no queue and no state of its own at file scope: the
 * caller hands it bytes as they arrive and takes decoded register writes back
 * through a sink, and everything the decode remembers between calls lives in
 * a struct the caller owns. Whose port it is, how it came to be armed, how
 * long a part-built write may wait, and where the writes then go are all the
 * caller's; the README's "What is still not here" lists what such a port has
 * to decide.
 *
 * On the wire there are two forms -- two raw bytes, or three framed ones --
 * and three protocols over them; opl_wire.c has the byte layouts. */
#ifndef OPL_WIRE_H
#define OPL_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* OPLPORT_WIRE=0 compiles opl_wire.c to nothing, for a build with no OPL port
 * at all. The declarations below stay visible whatever it is, as opl_link.h's
 * do: a header costs nothing, and a caller gated on its own switch reads
 * better than one gated on ours. */
#ifndef OPLPORT_WIRE
#define OPLPORT_WIRE 1
#endif

struct opl_link;

/* Which protocol is on the port.
 *
 * Ours is the framed form plus the command page (OPL_CMD_PAGE below). On the
 * wire it is one start byte with bit 7 set and continuation bytes without,
 * which is the construction UTF-8 and MIDI's variable-length numbers also use,
 * and about the only shape that self-synchronises for one spent bit a byte.
 *
 * Which one is on the port is settled when the caller opens the session
 * (arming, on our port), never by sniffing: the opl2board form has no framing
 * to recognise, and either framed form decoded as the other is noise. The
 * reset burst DOSBox-X's backends open with is just register writes, and no
 * part of any of the three. */
typedef enum {
	OPL_PROTO_NATIVE,	/* ours: 3 framed bytes, 13-bit address, command page */
	OPL_PROTO_OPL3DUOBOARD,	/* the same frames, strictly: no command page */
	OPL_PROTO_OPL2BOARD,	/* 2 raw bytes, register then value: bank 0 only */
} opl_proto_t;

/* The two questions the decoder and the chip's owner really ask of it: is
 * there framing to find, and is the command page in reach. Asking by property
 * rather than by name is what keeps a fourth protocol from having to touch
 * either of them. */
static inline bool opl_proto_framed(opl_proto_t p)
{
	return p != OPL_PROTO_OPL2BOARD;
}
static inline bool opl_proto_has_cmds(opl_proto_t p)
{
	return p == OPL_PROTO_NATIVE;
}

/* The address space, and our own corner of it.
 *
 * The framed form carries a 13-bit register address -- 7 bits in the first
 * byte, 6 in the second -- of which one OPL3 uses 9 and a real OPL3 Duo (two
 * YMF262s) would use 10. Carrying an address wider than a byte is why the
 * framing exists at all. The spare top of that space is ours:
 *
 *	0x000-0x1FF	the chip: bank 0 and bank 1, as fm_opl_write takes it
 *	0x200-0x3FF	reserved -- a second chip's two banks (a real Duo's)
 *	0x400-0x17FF	reserved, unused
 *	0x1800-0x19FF	ours: the command page (write-only, like the chip)
 *	0x1A00-0x1BFF	the application's half of that page: reserved for
 *			whoever integrates this group, never defined here
 *	0x1C00-0x1FFF	ours: packet headers -- the low 10 address bits are a
 *			length, and that many 7-bit symbols follow (opl_link.h)
 *
 * The rule between the last two: a frame is a WRITE, fire and forget, applied
 * in order with the chip's; anything that wants an answer is a packet, and
 * packets are all the port ever sends back.
 *
 * Commands are addresses, not flags in spare address bits. That buys room to
 * grow (a page of 1024, each taking a value byte, against the 4 booleans the
 * spare bits would have been) and costs nothing on the wire: a command rides
 * in a byte-identical frame, so there is no mode bit, no escape byte and no
 * second parser in the decoder -- only a range check in the consumer. A
 * command wanting several arguments sets registers before a trigger, exactly
 * as the chip does.
 *
 * Two properties make that safe, and both follow from keeping our page at the
 * top while chip-ish space grows upward from 0x200, so the two can never meet:
 *
 *  - A client that leaves the high address bits zero cannot reach a command.
 *    Raw register writes stay raw, and a sender that has never heard of this
 *    page cannot trip one by accident.
 *  - Our frames begin with a byte in 0xE0-0xFF, while any chip write --
 *    even a Duo's 0x3FF -- begins with 0x80-0x8F. Those ranges are disjoint,
 *    and in a legal frame only the first byte has bit 7 set at all, so no chip
 *    stream contains a byte that could start a command frame. Not even a
 *    desynchronised sender can reach the page, which is why commands need no
 *    magic value to guard them.
 *
 * Unknown addresses are ignored and counted, never guessed at, so a newer
 * sender meeting older firmware degrades instead of misfiring. The 2-byte form
 * cannot reach the page at all, its addresses stopping at 0xFF, and a port
 * armed for opl3duoboard declines it by name: the page is ours.
 *
 * The page belongs to the PORT, not to the chip: it is applied by whoever owns
 * the port before anything reaches fm_opl_write,
 * because the chip core is meant to drop into other projects and knows nothing
 * of our protocol. The decoder below hands a command on like any other write;
 * only its address tells it apart. */
#define OPL_CMD_PAGE	0x1800u		/* first address that is ours, not a chip's */
#define OPL_CMD_APP	0x1A00u		/* ...and from here the application's, not ours */
#define OPL_CMD_END	0x1C00u		/* past the page: packet headers from here */
#define OPL_PKT_B0	0xF0u		/* ...so a first byte this or above starts a packet */

/* The page has two halves, and the line between them is a promise to whoever
 * drops this group into another project.
 *
 *	0x1800-0x19FF	PROTOCOL-DEFINED: the things the chip should have had and
 *			did not -- reset, silence, a master volume -- so that any
 *			implementation of this protocol can be asked for them and
 *			a host tool can count on the answer. Defined here, and
 *			only here.
 *	0x1A00-0x1BFF	APPLICATION-DEFINED: the integrator's, for what is
 *			specific to one board or one product -- a status lamp's
 *			cadence, which output part a board has fitted -- none of
 *			which belongs in a reusable OPL port. This group never
 *			defines, reads or reserves an address in it.
 *
 * Which half an idea belongs in is settled by "would another board, built for
 * another purpose, want this in these same words?", not by how useful it is.
 * Both halves are dispatched by the port's owner,
 * which is the only place that can answer for the second; an address nobody
 * implements is ignored and counted like any other unknown, so a sender that
 * reaches for an application register costs nothing where there is none.
 *
 * The same line runs through the other namespaces this protocol numbers:
 * transfer kinds keep 128-255 for the application (OPL_LINK_KIND_APP,
 * opl_link.h). Request types are NOT split yet, and an application cannot add
 * one until opl_link.c grows a hook to dispatch what it does not know. */

/* What the page holds so far. A trigger acts on arrival and its value byte
 * carries nothing; a setting takes one. By convention triggers live at 0x180x
 * and settings at 0x181x, with 0x1880 and up kept for transport or mode
 * control -- of which 'park' is the first. 0x1800 and 0x1803 were 'identify'
 * and 'status', which want answers and so are packets now (opl_link.h). */
#define OPL_CMD_SILENCE	0x1801u		/* trigger: cut every envelope now. Patch
					 * registers keep their values; key-on
					 * (0xB0-0xB8 bit 5) and the rhythm keys do
					 * not, so what reads back agrees with the
					 * silence. */
#define OPL_CMD_RESET	0x1802u		/* trigger: every register to zero, as a
					 * fresh chip -- one frame in place of the
					 * 433 writes a DOSBox-X backend opens with.
					 * The chip only: stereo and volume are the
					 * port's settings, not the chip's, so a
					 * sender clearing registers does not
					 * silently change how the board outputs. */
#define OPL_CMD_STEREO	0x1810u		/* setting: 0 folds to mono, else stereo.
					 * A build with no OPL3 half is mono and
					 * cannot honour 1, and counts it ignored. */
#define OPL_CMD_VOLUME	0x1811u		/* setting: output level in dB as a SIGNED
					 * byte (0x00 = 0 dB, 0xB6 = -74 = mute),
					 * clamped as 'synth vol' clamps it. The
					 * board's own level, which no chip register
					 * can reach; a board without a volume
					 * control counts it ignored. */
#define OPL_CMD_PARK	0x1880u		/* trigger: give the port back to its
					 * console, still armed. The port's own
					 * business, not the chip's, and the one
					 * write that ends a feed where it stands
					 * (opl_wire_feed below). */

/* ---- the decoder ----
 *
 * Where decoded writes go: one call per write, in wire order, from inside
 * opl_wire_feed(). ctx is the caller's and is never read here, so two ports
 * can share one sink function and tell themselves apart by it.
 *
 * The return value says STOP: true and the feed ends on that write, with the
 * bytes after it in the buffer never having been the stream's at all. On our
 * port that is OPL_CMD_PARK handing the line back to a console; a sink that
 * never wants the stream to end simply always returns false. Whether a given
 * address means that is the sink's policy and not the wire's, which is why
 * the decoder only passes the answer on. */
typedef struct opl_wire_sink {
	void *ctx;
	bool (*write)(void *ctx, uint16_t reg, uint8_t val);
} opl_wire_sink_t;

/* One port's decode, and all of it: the part-built write, the packet still
 * coming in, and the two counts of what had to be thrown away. The caller
 * allocates it (24 bytes or so), and the task that feeds it is the only one
 * that may touch it.
 *
 * It is kept ACROSS calls rather than rebuilt per buffer: a burst off a USB
 * port can be a single byte, so a write is routinely split over two or three
 * of them, and a decoder that parsed each buffer on its own would
 * desynchronise. The members are opl_wire.c's; they are here so that a caller
 * can allocate one statically. */
typedef struct opl_wire {
	const opl_wire_sink_t *sink;
	struct opl_link *link;	/* NULL: a packet's symbols are consumed and dropped */
	opl_proto_t proto;
	uint8_t frame[2];	/* bytes of the write in hand so far */
	uint8_t nfr;
	uint16_t pkt_left;	/* body symbols still to come; 0: not in a packet */
	uint32_t desync, stale;
} opl_wire_t;

/* Before the first feed, and again for every fresh session: the protocol is
 * settled by arming, and a port is armed over and over, each time possibly for
 * another protocol, while the wire itself is allocated once. Any part-built
 * write or part-received packet is dropped, and the link is reset.
 *
 * The two counts are deliberately NOT cleared here -- they are the session's
 * record, which a caller may want to keep across a re-arm (ours keeps them
 * across a parked port's 'resume'); opl_wire_zero does those. Which also
 * means a wire in automatic storage wants zeroing (or an opl_wire_zero)
 * before its first init, where one in static storage already is zero.
 *
 * sink must outlive the wire. link may be NULL: a packet header is then still
 * read and its symbols still consumed by the length it declared, because the
 * register stream has to stay in step, and the body is simply dropped -- so a
 * consumer wanting register writes and nothing else need not take the packet
 * layer with it (and with OPLPORT_LINK=0 need not link it either). */
void opl_wire_init(opl_wire_t *w, opl_proto_t proto, const opl_wire_sink_t *sink,
		struct opl_link *link);

/* Drop the write and the packet in hand without ending the session, as a port
 * handed back and then taken again must: the byte that would have finished
 * either cannot belong to what comes next. No count is touched -- nothing the
 * sender finished was lost. */
void opl_wire_reset(opl_wire_t *w);

/* The caller's frame guard has fired: the same drop as a reset, counted
 * 'stale'. There is no clock in here on purpose -- how long a part write may
 * wait depends on the link, the sender and the caller's own timekeeping, so
 * the caller times the quiet and calls this once it has gone on too long
 * (250 ms is one such answer). Nothing in
 * hand: nothing lost, and nothing counted. */
void opl_wire_gap(opl_wire_t *w);

/* n bytes as they arrived, decoded to register writes through the sink.
 * Returns how many of them were the stream's: all of them, unless the sink
 * stopped on a write, after which the rest belong to whatever else shares the
 * port. Never blocks and allocates nothing; what it could not finish it keeps
 * for the next call. */
size_t opl_wire_feed(opl_wire_t *w, const uint8_t *p, size_t n);

/* Resynchronisations, one count each: a frame truncated by the next start
 * byte, or a continuation byte with no frame to belong to. A framed protocol
 * recovers by itself, so this is mostly a clean count of what it threw away --
 * listening for the wrong protocol says so here instead of just sounding bad.
 * The 2-byte form has no framing to recover by, and so can count none. */
uint32_t opl_wire_desync(const opl_wire_t *w);
/* part writes and part packets dropped by the caller's frame guard */
uint32_t opl_wire_stale(const opl_wire_t *w);
/* Both counts to zero; what the decoder holds stands. For a caller taking a
 * fresh baseline mid-session (opl_wire_init keeps them, deliberately). */
void opl_wire_zero(opl_wire_t *w);

#ifdef __cplusplus
}
#endif

#endif /* OPL_WIRE_H */
