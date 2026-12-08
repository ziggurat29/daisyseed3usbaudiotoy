/* The OPL device: this board's owner of the OPL port and of the chip.
 *
 * The FM core supplies the chip (fm_opl), the port's wire format (opl_wire)
 * and its packet conversation (opl_link); what it leaves to the integrator is
 * the policy around them, and this is ours. It is small because the board is
 * a bare OPL device: the port is always listening, in the native protocol,
 * and there is no console to share it with.
 *
 * Nothing in here knows about the board or about libDaisy: bytes come in from
 * whatever received them, frames go out to whatever plays them, and replies
 * are collected by whatever can send them. Three contexts are involved, and
 * each function belongs to exactly one:
 *
 *	the receiver	opl_dev_rx()			(the USB interrupt)
 *	the renderer	opl_dev_render(), opl_dev_load()	(the audio interrupt)
 *	the main loop	opl_dev_tx(), opl_dev_hush(), and the counters
 *
 * The renderer owns the chip, the decoder and the link, and nothing else
 * touches them. The other two reach it only through single-producer /
 * single-consumer rings and a flag, so no context ever waits for another. */
#ifndef OPL_DEV_H
#define OPL_DEV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "out_ctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes the receiver may run ahead of the renderer by. The renderer empties
 * the ring once a block, so this is a block's worth of the fastest sender plus
 * slack: full-speed USB cannot deliver more than about 1200 bytes a
 * millisecond. A power of two. */
#ifndef OPL_DEV_RX_BYTES
#define OPL_DEV_RX_BYTES 4096u
#endif

/* Reply bytes waiting for the main loop to send. The longest reply is 234
 * bytes on the wire (opl_link.h), so this holds two. A power of two. */
#ifndef OPL_DEV_TX_BYTES
#define OPL_DEV_TX_BYTES 512u
#endif

/* The frame guard: a part-built write is abandoned once the line has been
 * quiet this long, so that the byte which eventually arrives is not taken for
 * its missing half (opl_wire_gap). */
#ifndef OPL_DEV_GUARD_MS
#define OPL_DEV_GUARD_MS 250u
#endif

/* The range OPL_CMD_VOLUME is clamped to, dB. The low end is mute. It is
 * the board's one volume (out_ctl.h), which this command also sets. */
#define OPL_DEV_VOL_MIN OUT_CTL_VOL_MIN
#define OPL_DEV_VOL_MAX OUT_CTL_VOL_MAX

/* Before anything else, with the output rate in Q8 Hz (Hz * 256). A fresh
 * chip, stereo, 0 dB. */
void opl_dev_init(uint32_t fs_q8);

/* The receiver: n bytes as they arrived on the port. Never blocks; what does
 * not fit is dropped and counted (opl_dev_stats_t.lost). */
void opl_dev_rx(const uint8_t *p, size_t n);

/* The renderer: apply everything received so far, then render n frames
 * (n <= FM_BLOCK_MAX) as n interleaved left/right pairs -- always pairs, a
 * chip switched to mono is written to both sides. */
void opl_dev_render(int16_t *out, unsigned n);

/* The renderer's report of what the block just rendered cost, in whatever
 * unit the caller counts (CPU cycles here), and what one block may cost
 * before the output underruns. It is the 'cyc=' and 'und=' of a status
 * reply. */
void opl_dev_load(uint32_t cost, uint32_t budget);

/* The main loop: up to cap bytes of reply to send to the peer, oldest first;
 * 0 when there is nothing to send. */
size_t opl_dev_tx(uint8_t *buf, size_t cap);

/* The main loop: the peer has gone (the bus suspended or unconfigured).
 * Whatever was sounding is silenced at the next block, any half-received
 * write or packet is dropped, and replies not yet sent are discarded. */
void opl_dev_hush(void);

typedef struct {
	uint32_t rx;		/* bytes received */
	uint32_t lost;		/* ...and dropped: the receive ring was full */
	uint32_t writes;	/* register writes applied to the chip */
	uint32_t cmds;		/* command-page writes obeyed */
	uint32_t ignored;	/* writes to an address with nothing behind it */
	uint32_t desync, stale;	/* the decoder's (opl_wire.h) */
	uint32_t pkt_ok, pkt_bad;	/* the link's (opl_link.h) */
	uint32_t tx_dropped;	/* replies dropped: the send ring was full */
	uint32_t blocks;	/* blocks rendered */
	uint32_t cost_last, cost_max, budget;
	uint32_t underruns;	/* blocks that cost more than the budget */
} opl_dev_stats_t;

/* A snapshot, from any context. Each counter is written by one context only,
 * so a reader can at worst see one of them a block old. */
void opl_dev_stats(opl_dev_stats_t *st);

#ifdef __cplusplus
}
#endif

#endif /* OPL_DEV_H */
