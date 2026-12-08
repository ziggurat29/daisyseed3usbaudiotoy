/* The MIDI synth as a timed-event player sink (portable).
 *
 * fm_evplay.h deliberately does not know the General MIDI layer: it carries
 * FM_EV_MIDI, FM_EV_RESET and FM_EV_ALL_OFF events but hands them to a
 * caller-supplied fm_ev_sink_t rather than calling fm_synth.h itself. This is
 * the sink that closes that gap -- the one everything playing a .mid wants,
 * and the only place in the tree where the player and the synth meet. Put
 * another way: the edge fm_evplay.c used to have lives here instead, where a
 * consumer that plays only register captures (fm_dro.h) never links it, and
 * so never drags in the synth, its patches and its bank handling.
 */
#ifndef FM_EVSYNTH_H
#define FM_EVSYNTH_H

#include "fm_synth.h"
#include "fm_evplay.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A sink driving the synth s: MIDI bytes, GM reset, all-notes-off and the
 * rendering itself all go to it. Give the player &s->opl as its chip, so a
 * capture's raw FM_EV_OPL writes land on the very chip the synth plays (as
 * they did when the player called fm_synth_render directly). The returned
 * struct holds nothing but s and four function pointers, so a caller may keep
 * it on the stack for one render call or beside the synth for the song's
 * life; s must outlive whichever it chooses. */
fm_ev_sink_t fm_evsynth_sink(fm_synth_t *s);

#ifdef __cplusplus
}
#endif

#endif /* FM_EVSYNTH_H */
