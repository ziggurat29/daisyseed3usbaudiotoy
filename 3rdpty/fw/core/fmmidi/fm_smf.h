/* Standard MIDI File (.mid) player on the MIDI synth (portable).
 *
 * Reads an SMF from a byte source (fm_src.h: in memory, or streamed from
 * storage through one small window per track): format 0 and 1 (tracks merged
 * by time) and 2 (tracks played one after another). Tempo changes, PPQ and
 * SMPTE time division.
 *
 * fm_smf_next() turns the song into timed events (fm_evplay.h), with the
 * tick -> frame remainder carried so long songs don't drift: channel
 * messages, a reset for a GM System On or GS Reset SysEx (other SysEx and
 * meta events are skipped). fm_smf_render() plays them on a synth directly.
 * Optional looping: back to the first loop-start marker (CC111, or EMIDI
 * CC116), else to the start; an EMIDI loop end (CC117) jumps back at once.
 * A loop jump releases all notes.
 */
#ifndef FM_SMF_H
#define FM_SMF_H

#include <stdint.h>
#include <stdbool.h>
#include "fm_synth.h"
#include "fm_src.h"
#include "fm_evplay.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef FM_SMF_MAX_TRACKS
#define FM_SMF_MAX_TRACKS 16
#endif

enum {
	FM_SMF_OK = 0,
	FM_SMF_E_MAGIC = -1,	/* not an SMF */
	FM_SMF_E_FORMAT = -2,	/* format > 2, or no tracks */
	FM_SMF_E_TRACKS = -3,	/* more than FM_SMF_MAX_TRACKS */
	FM_SMF_E_SHORT = -4,	/* truncated header or track chunk, or unreadable */
};

typedef struct {
	uint32_t pos, end;	/* offsets in the file: next event (its status), track end */
	uint32_t tick;		/* absolute tick of the next event */
	uint8_t rs;		/* running status */
	uint8_t done;
} fm_smf_trk_t;

typedef struct {
	fm_smf_trk_t trk[FM_SMF_MAX_TRACKS];
	uint32_t tick;		/* now */
	uint32_t tempo;		/* us per quarter note */
	uint8_t cur;		/* format 2: track playing */
} fm_smf_state_t;

typedef struct {
	fm_src_t *src;
	fm_src_t own;		/* fm_smf_open: the image in memory */
	uint32_t hdr_len;	/* MThd chunk length */
	uint32_t fs_q8;
	uint16_t format, ntrk;
	uint32_t tick_num, tick_den;	/* us per tick = tick_num / tick_den (tempo for PPQ) */
	bool smpte;
	fm_smf_state_t st;
	fm_smf_state_t loop_st;	/* at the loop-start marker */
	bool have_loop;
	int loops;		/* loops left: -1 forever, 0 none */
	int loops_set;		/* as fm_smf_loop set it (fm_smf_rewind) */
	uint64_t us_frac;	/* remainders: us * tick_den, frames * 256e6 */
	uint64_t fr_frac;
	uint32_t length_ms;	/* one pass, from open */
	uint32_t skipped;	/* events not used */
	uint32_t read_errs;	/* source reads that failed (that track ended there) */
	bool ended;		/* FM_EV_END given */
	bool jump_pending;	/* loop back before the next event */
	bool moved;		/* time passed since the last loop jump (guards empty loops) */
	fm_win_t win[FM_SMF_MAX_TRACKS];	/* per track (unused for a memory source) */
	/* fm_smf_render */
	fm_evplay_t play;
	uint32_t notes;		/* note-ons played */
} fm_smf_t;

/* Parse the header and track chunks of an SMF from a source (which must stay
 * valid while it plays); FM_SMF_OK or FM_SMF_E_*. Scans the song once for its
 * length. */
int fm_smf_open_src(fm_smf_t *m, fm_src_t *src, uint32_t fs_q8);

/* the same for an image in memory */
int fm_smf_open(fm_smf_t *m, const uint8_t *img, uint32_t len, uint32_t fs_q8);

/* loop count after the first pass: -1 forever, 0 (default) play once */
void fm_smf_loop(fm_smf_t *m, int count);

/* Back to the start of the song, loops as fm_smf_loop set them (to seek
 * backwards: rewind, then skip forward). The caller resets the synth. */
void fm_smf_rewind(fm_smf_t *m);

/* The next event (FM_EV_END, repeatedly, at the end). */
void fm_smf_next(fm_smf_t *m, fm_ev_t *ev);

/* fm_ev_pop_t for fm_evplay_render: ctx = the fm_smf_t */
bool fm_smf_pop(void *ctx, fm_ev_t *ev);

/* ---- playing on a synth directly (fm_smf_next + fm_evplay) ---- */
static inline bool fm_smf_done(const fm_smf_t *m)
{
	return m->play.ended;
}

/* Apply due events and render n (any count) frames
 * (mono, or stereo pairs: fm_opl_stereo). After the end it keeps rendering
 * the synth (release tails). */
void fm_smf_render(fm_smf_t *m, fm_synth_t *s, int16_t *out, unsigned n);

/* position in ms (from the start, loops included) */
uint32_t fm_smf_pos_ms(const fm_smf_t *m);

#ifdef __cplusplus
}
#endif

#endif /* FM_SMF_H */
