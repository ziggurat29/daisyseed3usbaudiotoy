/* The MIDI synth as an event sink -- see fm_evsynth.h */
#include "fm_evsynth.h"

/* The sink's callbacks take void *ctx, the synth takes fm_synth_t *: these
 * four thunks are the whole of the translation. */
static void ev_midi(void *ctx, uint8_t status, uint8_t d1, uint8_t d2)
{
	fm_synth_midi((fm_synth_t *)ctx, status, d1, d2);
}

static void ev_reset(void *ctx)
{
	fm_synth_reset((fm_synth_t *)ctx);
}

static void ev_all_off(void *ctx)
{
	fm_synth_all_off((fm_synth_t *)ctx);
}

static void ev_render(void *ctx, int16_t *out, unsigned n)
{
	fm_synth_render((fm_synth_t *)ctx, out, n);
}

fm_ev_sink_t fm_evsynth_sink(fm_synth_t *s)
{
	fm_ev_sink_t sink;

	sink.ctx = s;
	sink.midi = ev_midi;
	sink.reset = ev_reset;
	sink.all_off = ev_all_off;
	sink.render = ev_render;
	return sink;
}
