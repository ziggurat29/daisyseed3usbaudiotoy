/* Our packets (opl_link.h) as MIDI System Exclusive, on the USB-MIDI port:
 * the same requests and replies as the OPL port's, for a sender that has
 * only MIDI.
 *
 *	F0 7D 46 4D  <symbols>  F7
 *
 * 7D is MIDI's non-commercial manufacturer ID, anyone's to use, so the two
 * bytes after it ("FM") say the message is ours. The symbols are a packet's
 * body exactly as on the OPL port -- type, seq, payload, packed 8-to-7
 * (pkt7.h) -- with no header: the F7 ends it, so no length is needed. The
 * same limit holds all the same, 1..1023 symbols, never N % 8 == 1, so one
 * decoder (opl_link.c) and one sender's chunking serve both.
 *
 * Replies come back the same way, F0 7D 46 4D, the reply body, F7, on the
 * USB-MIDI port's device-to-host direction. A reply nobody
 * reads waits in this module's buffer until it can go; a reply due while
 * one waits is dropped. Nothing here ever waits for the PC.
 *
 * Every other F0 7D SysEx is swallowed (none is the synth's business); any
 * other message, and realtime bytes in the middle of ours, go on to the
 * synth as before. A SysEx cut off by another message is a packet cut short.
 *
 * MIDI's own Identity Request (Universal Non-Real Time, any device ID),
 *
 *	F0 7E <id> 06 01 F7
 *
 * is answered too, so that a generic MIDI tool can tell what is there:
 *
 *	F0 7E <id> 06 02  7D  46 4D  <kind> <chip>  <p> 00 00 00  F7
 *
 * the request's own <id> echoed; our manufacturer ID (7D); family "FM", as
 * our SysEx; member <kind> 01 the full build, 02 the device build (OPLPORT_DEVICE
 * below), <chip> OPLPORT_CHIP, 02 or 03; revision <p>, the protocol's
 * version as 'identify' gives it (OPL_LINK_PROTO), then zeros. Built facts,
 * not the session's: '--opl2-only' does not change <chip>; 'identify' over
 * our SysEx tells the rest. The request still goes on to the synth, as every
 * F0 7E does (it takes GM System On), so it is only watched here, not taken;
 * the reply waits, or is dropped, as a packet reply does.
 *
 * Runs on the USB task alone: opl_sysex_usb from the MIDI receive callback,
 * opl_sysex_pump from its loop. */
#ifndef OPL_SYSEX_H
#define OPL_SYSEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "opl_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/* OPLPORT_SYSEX=0 compiles opl_sysex.c to nothing, as OPLPORT_LINK=0 does
 * opl_link.c: this half needs a two-way USB-MIDI port to be worth anything,
 * and a build without one leaves it out.
 *
 * The other two are not switches at all but the two build facts the Identity
 * Reply above has to state, and they have no behaviour behind them. They are
 * defaulted so that the group compiles and answers something sane with no -D
 * at all; a consumer whose build is neither says so on the command line, or
 * trims the reply. */
#ifndef OPLPORT_SYSEX
#define OPLPORT_SYSEX 1
#endif
/* 1: a device build (a bare OPL board), 0: a full one */
#ifndef OPLPORT_DEVICE
#define OPLPORT_DEVICE 0
#endif
/* the chip behind the port, as the reply's <chip> byte: 2 an OPL2, 3 an OPL3 */
#ifndef OPLPORT_CHIP
#define OPLPORT_CHIP 3
#endif

#define OPL_SYSEX_ID0 0x7Du	/* non-commercial */
#define OPL_SYSEX_ID1 0x46u	/* 'F' */
#define OPL_SYSEX_ID2 0x4Du	/* 'M' */

/* the Identity Reply's member code, low byte (high byte: the chip) */
#define OPL_SYSEX_MEMBER_FULL	0x01u
#define OPL_SYSEX_MEMBER_DEVICE	0x02u

/* ops: what the link answers and takes; its say is ignored -- replies go
 * through put, one USB-MIDI event packet at a time (false: no room now). */
void opl_sysex_init(const opl_link_ops_t *ops, bool (*put)(const uint8_t pkt[4]));

/* One USB-MIDI event packet from the PC. true: it was ours (or another
 * F0 7D SysEx's) and is consumed; false: it is the synth's (an Identity
 * Request among them, answered all the same). */
bool opl_sysex_usb(const uint8_t pkt[4]);

/* Send what of a reply now fits; whether one is still waiting. */
void opl_sysex_pump(void);
bool opl_sysex_pending(void);

/* A fresh connection: a SysEx half received, and a reply never collected,
 * are both dropped. */
void opl_sysex_drop(void);

opl_link_t *opl_sysex_link(void);

#ifdef __cplusplus
}
#endif

#endif /* OPL_SYSEX_H */
