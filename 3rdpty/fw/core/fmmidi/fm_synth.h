/* MIDI synth on the OPL2 register core (portable, integer only, single-threaded).
 *
 * A General MIDI style front end: 16 channels with program, volume (CC7),
 * expression (CC11), pitch bend (range by RPN 0), modulation (CC1, vibrato),
 * sustain pedal (CC64), mono / poly mode (CC126 / CC127) and pan (CC10, OPL3
 * builds: left below 43, right above 84, else both -- OPL3 can only route a
 * channel, not place it; an instrument with its own pan, from an OPL3 bank,
 * keeps it). Notes go to the OPL channels (FM_VOICES) with stealing, played by writing OPL
 * registers the way a period AdLib driver would. Channel 10 (index 9) plays
 * drums: by default through OPL rhythm mode (5 drum sounds, leaving 6
 * melodic voices), switched on by the first drum note; a bank's percussion
 * entries replace the built-in drum sounds there (fm_bank.h). Raw register access
 * stays available (s->opl, the first chip) for register-dump playback.
 *
 * Instruments come from a bank (fm_bank_t); without one, each GM program
 * family gets one of the built-in test patches.
 *
 * Not thread safe: call everything from the audio task (queue events to it).
 */
#ifndef FM_SYNTH_H
#define FM_SYNTH_H

#include <stdint.h>
#include <stdbool.h>
#include "fm_opl.h"
#include "fm_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

/* OPL chips the synth plays across (a build setting, default 1). Each adds
 * FM_OPL_CHANNELS voices, one more fm_opl_t, and a chip rendered per block
 * (summed with saturation, as a board with two chips sums their outputs, so
 * a dense passage clips sooner than on one). Chip 0 is s->opl, the chip
 * register-dump playback and rhythm mode use; the others are the synth's
 * alone. Set it for the whole build (a -D), never per file: fm_synth_t's
 * layout depends on it. */
#ifndef FM_SYNTH_CHIPS
#define FM_SYNTH_CHIPS 1
#endif
#if FM_SYNTH_CHIPS < 1 || FM_SYNTH_CHIPS > 4
#error "FM_SYNTH_CHIPS: 1..4"
#endif

/* One voice per OPL channel of every chip: 9 a chip, or on an OPL3 build 18;
 * voice i is channel i % FM_OPL_CHANNELS of chip i / FM_OPL_CHANNELS. A note
 * takes a free voice on any chip before anything is stolen, and a steal picks
 * across all chips. On an OPL3 build the synth switches every chip to OPL3
 * (NEW) at its first note -- not at init, because a register capture played
 * through chip 0 must find it an OPL2 -- and a 4-op instrument takes a
 * channel pair of one chip (0+3, 1+4, 2+5, 9+12, 10+13, 11+14: the voice is
 * the lower channel, the upper one is part of it). 2-op notes prefer the
 * channels that cannot pair (6-8, 15-17, on every chip) to leave pairs free. */
#define FM_VOICES (FM_SYNTH_CHIPS * FM_OPL_CHANNELS)
#define FM_CHANNELS 16
#define FM_DRUM_CHAN 9		/* MIDI channel 10 */

#define FM_PERC_FIRST 35	/* GM percussion notes 35 (bass drum) .. 81 (open triangle) */
#define FM_PERC_COUNT 47

/* Pool entries a loaded bank (fm_bank.h) can use: its 128 + FM_PERC_COUNT
 * instruments (FM_BANK_MAX) take one entry each, a 4-op one two. The default
 * holds any one bank: twice the instruments with OPL3, just the instruments
 * without (no 4-op entries). A build that wants the index smaller sets it
 * lower: at 255 or less, fm_bank_ix_t is one byte, above it two. Set it for
 * the whole build (a -D), never per file: fm_bank_t's layout depends on it. */
#ifndef FM_BANK_SLOTS_MAX
#define FM_BANK_SLOTS_MAX (FM_OPL3 ? 2u * (128u + FM_PERC_COUNT) : 128u + FM_PERC_COUNT)
#endif
#if FM_BANK_SLOTS_MAX < 1 || FM_BANK_SLOTS_MAX > 65535
#error "FM_BANK_SLOTS_MAX: 1..65535"
#elif FM_BANK_SLOTS_MAX > 255
typedef uint16_t fm_bank_ix_t;	/* a sparse bank's index entry: 0, or 1 + a pool entry */
#else
typedef uint8_t fm_bank_ix_t;
#endif

#ifndef FM_MOD_DEPTH_Q8
#define FM_MOD_DEPTH_Q8 128	/* vibrato at CC1 = 127: +-0.5 semitone (Q8 semitones) */
#endif
#ifndef FM_MOD_RATE_HZ_Q8
#define FM_MOD_RATE_HZ_Q8 1408	/* vibrato rate 5.5 Hz */
#endif

/* rhythm-mode sounds (fm_synth_drum) */
enum { FM_DRUM_BD, FM_DRUM_SD, FM_DRUM_TOM, FM_DRUM_TC, FM_DRUM_HH, FM_DRUMS };

/* how channel 10 plays (fm_synth_drum_mode) */
enum {
	FM_DRUMS_RHYTHM,	/* OPL rhythm mode: 6 melodic voices + 5 drums (default) */
	FM_DRUMS_MELODIC,	/* bank percussion instruments on the 9 voices (needs bank->perc) */
	FM_DRUMS_NONE,		/* channel 10 is an ordinary melodic channel */
};

/* fm_instr_t flags */
#define FM_INSTR_CARRIER_LEVEL 0x01u	/* level (velocity, CC7, CC11) on the carrier only,
					 * additive too, as many game drivers do */
#define FM_INSTR_4OP 0x02u		/* 4-operator (OPL3): this entry is operators 1-2, the
					 * next one in the same array operators 3-4. Banks
					 * loaded by fm_bank.h only (sparse pool) */

/* an instrument: patch, plus how the note maps to pitch */
typedef struct {
	fm_patch_t p;
	int8_t transpose;	/* semitones added to the note */
	uint8_t fixed;		/* != 0: always play this note (percussion) */
	uint8_t flags;		/* FM_INSTR_* */
} fm_instr_t;

/* An instrument bank, dense (mel / perc: full tables, e.g. compiled in) or
 * sparse (mel_ix / perc_ix set: 0 = not in the bank, else 1 + the entry's
 * index in pool; fm_bank.h loads them so, for a few KB less RAM). Entries
 * with an all-zero patch are not in the bank either: a missing program plays
 * the built-in patch for its GM family, a missing drum note borrows the
 * bank's drum of the same type (bass drum 36, snare 38, tom 45 at the note's
 * pitch, cymbal 49, hi-hat 42), else stays silent. */
typedef struct fm_bank {	/* tagged: synth.h forward-declares it */
	const fm_instr_t *mel;	/* [128] GM programs, or NULL */
	const fm_instr_t *perc;	/* [FM_PERC_COUNT] GM drum notes from FM_PERC_FIRST, or NULL */
	const fm_bank_ix_t *mel_ix;	/* sparse: [128] */
	const fm_bank_ix_t *perc_ix;	/* sparse: [FM_PERC_COUNT] */
	const fm_instr_t *pool;	/* sparse: the entries */
} fm_bank_t;

/* the bank's instrument for GM program n (perc false) or GM drum note n; NULL = not in it */
const fm_instr_t *fm_bank_instr(const fm_bank_t *b, bool perc, unsigned n);

typedef struct {
	uint32_t age;		/* note-on order, for stealing */
	const fm_patch_t *patch;
	const fm_patch_t *patch34;	/* 4-op: operators 3-4 (the paired channel); else NULL */
	uint8_t chan, note;	/* MIDI channel and note that started it */
	uint8_t key;		/* note actually played (transpose / fixed note applied) */
	uint8_t vel;
	uint8_t flags;		/* the instrument's FM_INSTR_* */
	bool keyed;		/* OPL key on (held by the key or by the sustain pedal) */
	bool sustained;		/* note off seen; the pedal holds it */
} fm_voice_t;

typedef struct {
	const fm_patch_t *patch;	/* fm_synth_program(); NULL = from the bank / program */
	uint8_t program;
	uint8_t vol, expr, pan, mod;	/* CC7, CC11, CC10, CC1 */
	uint8_t bank_msb, bank_lsb;	/* CC0, CC32 (kept, not used) */
	bool sustain;			/* CC64 >= 64 */
	bool mono;			/* mono mode (CC126; CC127 = poly): one voice, each note takes it over */
	uint16_t bend;			/* 0..16383, 8192 = centre */
	uint16_t bend_range;		/* Q8 semitones (RPN 0), default 2 */
	uint16_t rpn;			/* selected RPN, 0x3FFF = none */
	int16_t bend_q8;		/* bend now, Q8 semitones */
} fm_midi_chan_t;

typedef struct {
	fm_opl_t opl;		/* chip 0 */
#if FM_SYNTH_CHIPS > 1
	fm_opl_t opl_more[FM_SYNTH_CHIPS - 1];	/* chips 1..: fm_synth_chip() */
	int16_t mix[2 * FM_BLOCK_MAX];	/* a further chip's block, before it is summed in */
#endif
	fm_voice_t v[FM_VOICES];
	fm_midi_chan_t ch[FM_CHANNELS];
	const fm_bank_t *bank;
	uint32_t age;
	uint32_t lfo, lfo_inc;	/* vibrato phase, per sample */
	int16_t vib_q8;		/* vibrato now at full depth, Q8 semitones */
	uint16_t steals;
	uint8_t nvoices;	/* FM_VOICES, or 3 fewer in rhythm mode (chip 0's channels 6-8 drum) */
	uint8_t drums;		/* FM_DRUMS_* */
	uint8_t drum_tl[FM_DRUMS];	/* rhythm mode: each drum's TL byte before velocity */
	uint8_t drum_bank;	/* rhythm mode: drums (bit FM_DRUM_*) now playing a bank patch */
	uint8_t drum_bank_hz;	/* rhythm mode: channels 6..8 (bits 0..2) tuned by a bank drum */
} fm_synth_t;

void fm_synth_init(fm_synth_t *s, uint32_t fs_q8);

/* instrument bank (NULL = built-in patches by GM family); applies from the next note */
void fm_synth_bank(fm_synth_t *s, const fm_bank_t *bank);
/* Let go of the bank entirely, so its memory may be rewritten: every voice cut
 * now (fm_synth_silence), the bank detached, and every patch a voice still
 * pointed into it forgotten -- a sounding voice keeps reading its patch (a
 * CC7 rewrites its levels from it), so detaching alone would not do. */
void fm_synth_unbank(fm_synth_t *s);
void fm_synth_drum_mode(fm_synth_t *s, unsigned mode);

/* channel patch, overriding the program; NULL = back to the program */
void fm_synth_program(fm_synth_t *s, unsigned chan, const fm_patch_t *p);

/* ---- MIDI ---- */

/* one channel message: status 0x80..0xEF (channel in the low nibble), data bytes */
void fm_synth_midi(fm_synth_t *s, uint8_t status, uint8_t d1, uint8_t d2);

/* note 0..127 (60 = middle C), velocity 1..127 (0 = note off) */
void fm_synth_note_on(fm_synth_t *s, unsigned chan, unsigned note, unsigned vel);
void fm_synth_note_off(fm_synth_t *s, unsigned chan, unsigned note);
void fm_synth_cc(fm_synth_t *s, unsigned chan, unsigned cc, unsigned val);
void fm_synth_program_change(fm_synth_t *s, unsigned chan, unsigned prog);
void fm_synth_bend(fm_synth_t *s, unsigned chan, unsigned bend14);

/* GM reset: sound off, controllers and programs to defaults, rhythm mode off */
void fm_synth_reset(fm_synth_t *s);

void fm_synth_all_off(fm_synth_t *s);	/* release everything (the pedal too) */
void fm_synth_silence(fm_synth_t *s);	/* cut everything now */

/* ---- rhythm mode ---- */

/* Rhythm mode on: chip 0's OPL channels 6-8 become the 5 drums (built-in
 * sounds), 3 voices fewer (on one OPL2 chip, 6 melodic voices left; the
 * other chips keep all theirs). Off: back to FM_VOICES. */
void fm_synth_rhythm(fm_synth_t *s, bool on);
/* hit a drum (FM_DRUM_*), velocity 1..127; no-op unless rhythm mode is on */
void fm_synth_drum(fm_synth_t *s, unsigned drum, unsigned vel);

/* Voices whose envelopes are not silent, so still being rendered. Note that a
 * patch with a release rate of 0 (bell, among the built-ins) leaves its voice
 * here for good once keyed off: that is what the chip does, and the level it
 * holds is the patch's sustain level -- inaudible for bell, audible for a
 * drone. For "is a note being held", ask fm_synth_keyed(). */
unsigned fm_synth_active(const fm_synth_t *s);
/* Voices keyed on now (by a key or the sustain pedal). */
unsigned fm_synth_keyed(const fm_synth_t *s);

/* Render n (<= FM_BLOCK_MAX) frames, mono or stereo as fm_opl_render
 * (vibrato is updated once per call): every chip, summed. */
void fm_synth_render(fm_synth_t *s, int16_t *out, unsigned n);

/* ---- the chips ---- */

/* Chip k (0 = s->opl) for raw register access, or NULL past the last. */
fm_opl_t *fm_synth_chip(fm_synth_t *s, unsigned k);
/* Stereo output and the DC blocker (fm_opl_stereo / fm_opl_dc_block), on
 * every chip: set them here, not on s->opl, or the chips disagree. */
void fm_synth_stereo(fm_synth_t *s, bool on);
void fm_synth_dc_block(fm_synth_t *s, bool on);
/* samples per frame fm_synth_render produces: 1 mono, 2 stereo */
static inline unsigned fm_synth_out_ch(const fm_synth_t *s)
{
	return fm_opl_out_ch(&s->opl);
}
/* Every chip's registers back to a fresh chip's (fm_opl_init: all zero, OPL2
 * mode), keeping the rate, stereo and the DC blocker; the voice bookkeeping
 * is cleared first (fm_synth_silence). For a register stream that must find
 * a fresh chip 0: re-initialising s->opl alone would leave the others. */
void fm_synth_chips_reset(fm_synth_t *s);

/* Q8 Hz of a MIDI note (equal temperament, A4 = 440) */
uint32_t fm_note_freq_q8(unsigned note);
/* Q8 Hz of a pitch in Q8 semitones (60 << 8 = middle C), clamped to notes 0..127 */
uint32_t fm_pitch_freq_q8(int32_t pitch_q8);

#ifdef __cplusplus
}
#endif

#endif /* FM_SYNTH_H */
