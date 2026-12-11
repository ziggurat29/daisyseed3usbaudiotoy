/* The MIDI device: this board's owner of the synth when it is a USB-MIDI
 * instrument.
 *
 * The FM core supplies the synth (fm_synth: General MIDI on an OPL3), the MIDI
 * parser (fm_midi), the bank loader (fm_bank) and the link's packets as MIDI
 * System Exclusive (opl_sysex); this is the policy around them. The board
 * plays what arrives on its USB-MIDI port, with its default bank or with an
 * instrument bank sent to it over the same port, and answers 'identify'
 * and 'status' there.
 *
 * Nothing in here knows about the board or about libDaisy. Everything crosses
 * as USB-MIDI event packets (four bytes: a code index, then up to three MIDI
 * bytes), because that is the form the core's SysEx half takes and gives. Two
 * contexts are involved, and each function belongs to exactly one:
 *
 *	the main loop	midi_dev_in(), midi_dev_out(), midi_dev_hush()
 *	the renderer	midi_dev_render(), midi_dev_load()	(the audio interrupt)
 *
 * The renderer owns the synth, the parser, the link and the bank, and nothing
 * else touches them. The main loop reaches it only through two
 * single-producer / single-consumer rings and a flag, so neither waits for
 * the other. */
#ifndef MIDI_DEV_H
#define MIDI_DEV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Event packets the main loop may run ahead of the renderer by. The renderer
 * empties the ring once a block. A power of two. */
#ifndef MIDI_DEV_RX_PKTS
#define MIDI_DEV_RX_PKTS 1024u
#endif

/* Reply packets waiting for the main loop to send. The longest reply is about
 * 80 packets; one that does not fit yet waits in the core and goes on as room
 * appears, so this need not hold a whole one. A power of two. */
#ifndef MIDI_DEV_TX_PKTS
#define MIDI_DEV_TX_PKTS 128u
#endif

/* The default bank: an .fmb image (fm_bank.h) from here up to
 * midi_dev_bank_end, which whoever builds the firmware supplies -- here
 * banks/default.fmb, put into the image by src/default_bank.s. It is what
 * the synth plays until a host sends a bank, and again once the host lets
 * that one go. Nothing between the two symbols means no default bank. */
extern const uint8_t midi_dev_bank[];
extern const uint8_t midi_dev_bank_end[];

/* Before anything else, with the output rate in Q8 Hz (Hz * 256). A fresh
 * synth, stereo, the default bank. */
void midi_dev_init(uint32_t fs_q8);

/* The main loop: one USB-MIDI event packet from the host. Never blocks;
 * false, and counted (midi_dev_stats_t.lost), when the ring is full. */
bool midi_dev_in(const uint8_t pkt[4]);

/* The renderer: apply everything received so far, then render n frames
 * (n <= FM_BLOCK_MAX) as n interleaved left/right pairs. */
void midi_dev_render(int16_t *out, unsigned n);

/* The renderer's report of what the block just rendered cost, in whatever
 * unit the caller counts (CPU cycles here), and what one block may cost
 * before the output underruns: the 'cyc=' and 'und=' of a status reply. */
void midi_dev_load(uint32_t cost, uint32_t budget);

/* The main loop: the next event packet to send to the host; false when there
 * is none. */
bool midi_dev_out(uint8_t pkt[4]);

/* The main loop: the host has gone (the bus suspended or unconfigured).
 * Whatever was sounding is cut at the next block, a half-received SysEx is
 * dropped, and replies not yet sent are discarded. A bank stays. */
void midi_dev_hush(void);

/* The main loop's own count of SysEx messages it could not pass on because
 * the receiver ahead of this module may have cut them short: shown as 'sxcut='
 * in a status reply. */
void midi_dev_note_cut(void);

typedef struct {
	uint32_t rx;		/* event packets received */
	uint32_t lost;		/* ...and dropped: the ring was full */
	uint32_t chan;		/* channel messages played */
	uint32_t pkt_ok, pkt_bad;	/* the link's (opl_link.h) */
	uint32_t banks;		/* banks taken whole */
	uint32_t bank_entries;	/* entries in the bank in use, 0 = the core's test patches */
	uint32_t sx_cut;	/* midi_dev_note_cut() */
	uint32_t blocks;	/* blocks rendered */
	uint32_t cost_last, cost_max, budget;
	uint32_t underruns;	/* blocks that cost more than the budget */
} midi_dev_stats_t;

/* A snapshot, from any context. Each counter is written by one context only,
 * so a reader can at worst see one of them a block old. */
void midi_dev_stats(midi_dev_stats_t *st);

#ifdef __cplusplus
}
#endif

#endif /* MIDI_DEV_H */
