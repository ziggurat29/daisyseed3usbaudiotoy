/* 8-bit bytes over a 7-bit channel, and the CRC that checks them (portable).
 *
 * A channel whose bytes may not have bit 7 set -- because bit 7 marks the
 * start of a frame, as on our OPL port, or because it is MIDI SysEx -- carries
 * 8-bit data in the MIDI way: bytes in groups of up to 7, each group sent as
 * one "MSB symbol" holding the groups' top bits, then the group's bytes with
 * bit 7 cleared. Bit k of the MSB symbol is bit 7 of the group's byte k.
 *
 *	k bytes (1..7)  ->  k + 1 symbols
 *
 * so a count of symbols says exactly how many bytes it carries -- there are no
 * trailing bits and no padding -- and a count that leaves a lone MSB symbol at
 * the end (n % 8 == 1) cannot happen.
 *
 *	[01 00]          -> 00 01 00
 *	[80 FF 7F]       -> 03 00 7F 7F
 *	[80 81 .. 87]    -> 7F 00 01 02 03 04 05 06  01 07
 *
 * The unpacker is incremental, a symbol at a time, so a receiver never needs
 * room for a whole packet: each byte comes out as soon as its symbol arrives.
 *
 * The CRC is CRC-16/CCITT-FALSE: polynomial 0x1021, initial 0xFFFF, no
 * reflection, no final xor. "123456789" checks to 0x29B1. */
#ifndef PKT7_H
#define PKT7_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PKT7_CRC_INIT 0xFFFFu

uint16_t pkt7_crc16(uint16_t crc, const uint8_t *p, size_t n);

/* symbols needed for n bytes */
static inline size_t pkt7_packed_len(size_t n)
{
	return n / 7u * 8u + (n % 7u ? n % 7u + 1u : 0u);
}

/* bytes carried by n symbols; meaningful only when pkt7_len_ok(n) */
static inline size_t pkt7_unpacked_len(size_t n)
{
	return n / 8u * 7u + (n % 8u ? n % 8u - 1u : 0u);
}

/* a symbol count a packer could have produced */
static inline bool pkt7_len_ok(size_t n)
{
	return n % 8u != 1u;
}

/* Pack n bytes into out (room for pkt7_packed_len(n)); returns the symbols written. */
size_t pkt7_pack(const uint8_t *in, size_t n, uint8_t *out);

/* The unpacker's state between symbols. */
typedef struct {
	uint8_t msb;	/* the group's MSB symbol */
	uint8_t k;	/* 0: next symbol is an MSB symbol; else the next byte is the group's k-th (1-based) */
} pkt7_rx_t;

static inline void pkt7_rx_init(pkt7_rx_t *u)
{
	u->msb = 0;
	u->k = 0;
}

/* One symbol (bit 7 clear). True, with *byte set, when it completes a byte;
 * false when it was an MSB symbol. */
bool pkt7_rx_sym(pkt7_rx_t *u, uint8_t sym, uint8_t *byte);

#ifdef __cplusplus
}
#endif

#endif /* PKT7_H */
