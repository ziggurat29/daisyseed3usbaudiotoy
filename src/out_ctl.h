/* Whole-output settings, common to both builds: volume, mono, left-right
 * swap. They are the board's, not a song's: nothing a player does (a reset,
 * a bank, the host going away) changes them, and they last until power-off.
 *
 * A host sets them with a transfer of kind OUT_CTL_KIND, the first of the
 * link's application-defined kinds (opl_link.h); 'identify' says
 * app=ds3usbaudiotoy so that a tool can tell whose numbering it is talking
 * to (tools/oplsend.py's APP must say the same). The payload is
 * (setting, value) byte pairs, any of them, in any order:
 *
 *   OUT_CTL_VOLUME  dB as a signed byte, OUT_CTL_VOL_MIN (mute) .. _MAX
 *   OUT_CTL_MONO    0 or 1: both outputs carry (left + right) / 2
 *   OUT_CTL_SWAP    0 or 1: left and right exchanged
 *
 * Nothing is applied until the whole transfer has passed its check, and none
 * of it is if any pair is not understood. 'status' reads them back.
 *
 * Everything here runs in the renderer's context (the audio interrupt), as
 * the link does. */
#ifndef OUT_CTL_H
#define OUT_CTL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OUT_CTL_APP "ds3usbaudiotoy"	/* identify's app= */
#define OUT_CTL_KIND 128u	/* OPL_LINK_KIND_APP + 0 */

enum {
	OUT_CTL_VOLUME = 1,
	OUT_CTL_MONO = 2,
	OUT_CTL_SWAP = 3,
};

/* The range volume is clamped to, dB. The low end is mute. */
#define OUT_CTL_VOL_MIN (-74)
#define OUT_CTL_VOL_MAX 6

void out_ctl_set_volume(int db);
int out_ctl_volume(void);
bool out_ctl_mono(void);
bool out_ctl_swap(void);

/* Mono and swap: n stereo frames, in place. */
void out_ctl_apply(int16_t *out, unsigned n);

/* Volume, as a gain in Q15 (32768 is 0 dB, 0 is mute, 65536 the +6 dB top).
 * It is not applied by out_ctl_apply: 16-bit samples turned down lose their
 * low bits, so whoever widens them for the converter multiplies by this
 * there, where nothing is lost -- and clips, since above 0 dB it can
 * overshoot. */
uint32_t out_ctl_gain_q15(void);

/* the transfer, as an opl_link_sink_t's four functions */
int out_ctl_begin(uint32_t len);
int out_ctl_feed(const uint8_t *p, uint32_t n);
int out_ctl_end(void);
void out_ctl_abort(void);

#define OUT_CTL_SINK { OUT_CTL_KIND, out_ctl_begin, out_ctl_feed, out_ctl_end, out_ctl_abort }

#ifdef __cplusplus
}
#endif

#endif /* OUT_CTL_H */
