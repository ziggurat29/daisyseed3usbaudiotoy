/* Instrument bank files ("FMBK", portable).
 *
 * A small binary format for fm_bank_t contents, so banks load at run time
 * (host tools, the board's file store) instead of being compiled in:
 *
 *   header v1  8 bytes: "FMBK", u8 version (1), u8 flags, u16 LE entry count
 *   header v2 12 bytes: the same with version 2, then u8 chip (FM_BANK_CHIP_*)
 *                       and 3 reserved bytes (0)
 *   entry  16 bytes: u8 kind (0 melodic, 1 percussion), u8 index (GM program
 *                    0..127, or GM drum note 35..81), 11 patch bytes (SBI
 *                    order, fm_patch.h), s8 transpose, u8 fixed note,
 *                    u8 flags (FM_INSTR_*; 0 in older files)
 *   4-op entry 27 bytes (v2, OPL3 banks only): kind 2 (melodic) or 3
 *                    (percussion), u8 index, 11 patch bytes for operators 1-2
 *                    and 11 for operators 3-4 (each with its own 0xC0 byte:
 *                    CNT of the first and of the second channel of the pair
 *                    pick the algorithm, the first's FB is operator 1's
 *                    feedback), s8 transpose, u8 fixed note, u8 flags
 *
 * In an OPL3 bank the 0xC0 byte keeps its pan bits (5 right, 4 left): 0 means
 * the instrument has no pan of its own and the MIDI channel's CC10 places it.
 * A v1 or OPL2 bank's 0xC0 bytes are masked to FB and CNT. A build without
 * OPL3 (FM_OPL3 0) refuses an OPL3 bank (FM_BANK_E_CHIP).
 *
 * flags bit 0: play channel 10 with the bank's percussion (FM_DRUMS_MELODIC).
 * Without it channel 10 plays OPL rhythm mode, and a percussion entry is a
 * rhythm-mode drum patch for its note's drum type: the bass drum uses both
 * operators, the snare / hi-hat / tom / cymbal (one slot each) the first
 * operator's bytes; a fixed note tunes the drum's OPL channel (shared by
 * hi-hat + snare and by tom + cymbal), as game drivers do.
 * Programs a bank leaves out play the built-in patch for their GM family;
 * drum notes it leaves out borrow its bass drum / snare / hi-hat / cymbal /
 * tom (by GM drum type), and in rhythm mode, failing that, the built-in drum.
 */
#ifndef FM_BANK_H
#define FM_BANK_H

#include <stdint.h>
#include "fm_synth.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FM_BANK_HDR 8u		/* v1 header */
#define FM_BANK_HDR2 12u	/* v2 header */
#define FM_BANK_ENTRY 16u	/* 2-op entry */
#define FM_BANK_ENTRY4 27u	/* 4-op entry */
#define FM_BANK_F_MELODIC_DRUMS 0x01u

/* entry kind bits */
#define FM_BANK_K_PERC 0x01u
#define FM_BANK_K_4OP 0x02u

/* header chip byte (the DRO v2 hardware codes) */
#define FM_BANK_CHIP_OPL2 0u
#define FM_BANK_CHIP_OPL3 2u

enum {
	FM_BANK_OK = 0,
	FM_BANK_E_MAGIC = -1,	/* not a bank file / unknown version */
	FM_BANK_E_SHORT = -2,	/* fewer bytes than the entry count says */
	FM_BANK_E_ENTRY = -3,	/* bad kind or index */
	FM_BANK_E_FULL = -4,	/* more entries than the pool given has room for */
	FM_BANK_E_CHIP = -5,	/* for a chip this build cannot play (or an unknown one) */
};

/* most instruments a bank can have: every program and drum note. A 4-op one
 * takes two pool entries, so a pool holding any bank needs up to twice this:
 * FM_BANK_SLOTS_MAX (fm_synth.h), the most a load will use. */
#define FM_BANK_MAX (128u + FM_PERC_COUNT)

/* A bank file's header, read. */
typedef struct {
	uint8_t version, flags, chip;
	uint8_t len;		/* header bytes: entries start here */
	uint16_t count;		/* entries */
} fm_bank_hdr_t;

/* Read a bank image's header: FM_BANK_OK, or FM_BANK_E_MAGIC (not a bank, or
 * a version this code does not know). Says nothing about the build's chip. */
int fm_bank_header(const uint8_t *img, uint32_t len, fm_bank_hdr_t *h);

/* An entry's size in bytes from its kind byte, in a bank of this header;
 * 0 = not a kind such a bank can have. */
unsigned fm_bank_entry_len(const fm_bank_hdr_t *h, uint8_t kind);

/* A loaded bank: its index here (an fm_bank_ix_t per instrument, so 175 or
 * 350 bytes by FM_BANK_SLOTS_MAX; b is the sparse fm_bank_t), its entries in
 * a pool the caller gives (14 bytes each; a 4-op entry takes two in a row,
 * the first flagged FM_INSTR_4OP, the second holding operators 3-4), so
 * banks can share one pool sized for what they hold rather than
 * FM_BANK_SLOTS_MAX entries each. */
typedef struct {
	fm_bank_ix_t mel_ix[128];
	fm_bank_ix_t perc_ix[FM_PERC_COUNT];
	fm_bank_t b;
	uint8_t flags;
	uint8_t chip;		/* FM_BANK_CHIP_* */
	uint16_t nmel, nperc;	/* entries loaded */
	uint16_t used;		/* pool entries used (a 4-op entry takes two) */
} fm_bank_store_t;

/* Load a bank image, its entries into pool[0..cap) (cap up to
 * FM_BANK_SLOTS_MAX, a larger one used only that far; a repeated program /
 * drum note replaces the earlier one). FM_BANK_OK or FM_BANK_E_* (the store
 * is then empty). */
int fm_bank_load(fm_bank_store_t *st, fm_instr_t *pool, unsigned cap, const uint8_t *img, uint32_t len);

/* The same load with the image arriving in pieces of any size (from a port,
 * say), holding no more than one entry at a time -- so nothing needs room for
 * the whole image. fm_bank_load is this, fed the image in one piece, so the
 * two can never disagree.
 *
 * Entries go into the store as each one completes, so between begin and a
 * successful end the store is half-built: keep it out of a synth's hands
 * (fm_synth_bank(s, NULL) first -- which also means no voice is left holding a
 * patch in the pool being rewritten). Bytes after the header's entry count
 * are ignored, so a sender may pad. */
typedef struct {
	fm_bank_store_t *st;
	fm_instr_t *pool;
	uint16_t cap;
	uint16_t left;		/* entries still to come (header read) */
	fm_bank_hdr_t h;
	uint8_t buf[FM_BANK_ENTRY4];	/* the header, or the entry, so far */
	uint8_t have, need;	/* bytes in buf; bytes the piece in hand takes */
	int8_t rc;		/* the first error, which sticks; FM_BANK_OK */
	bool hdr;		/* header read */
} fm_bank_rx_t;

/* Start a load into st / pool[0..cap) (the store is emptied now). */
void fm_bank_begin(fm_bank_rx_t *rx, fm_bank_store_t *st, fm_instr_t *pool, unsigned cap);
/* Take n more bytes: FM_BANK_OK so far, or the error that ended it (the store
 * is then empty and later bytes are ignored). */
int fm_bank_feed(fm_bank_rx_t *rx, const uint8_t *p, uint32_t n);
/* No more bytes: FM_BANK_OK and the bank is ready, or FM_BANK_E_* as
 * fm_bank_load returns them (an image cut short: E_MAGIC in the header,
 * E_SHORT after it), the store then empty. */
int fm_bank_end(fm_bank_rx_t *rx);

/* Use a loaded bank: fm_synth_bank, and the drum mode its flags ask for. */
void fm_bank_apply(const fm_bank_store_t *st, fm_synth_t *s);

/* ---- which bank a song asks for, by name ---- */

#define FM_BANK_EXT ".fmb"
#define FM_BANK_DEFAULT_NAME "default.fmb"
#define FM_BANK_WANT_SIDECAR 0u	/* "dir/song.mid" -> "dir/song.fmb" */
#define FM_BANK_WANT_DEFAULT 1u	/* "dir/song.mid" -> "dir/default.fmb" */

/* The path of the bank a song would play with, from its name alone: nothing is
 * opened and no file system is involved, so the board's player and the host
 * renderer can agree on the question before either goes looking. Only a .mid
 * extension is replaced -- any other name keeps all of itself and gains ".fmb"
 * -- and a name with no directory in it yields a bare name.
 *
 * Returns the length it wants, the NUL not counted; writes nothing at all if
 * that is n or more, so a caller checks the return before using out. One rule
 * for fw/app/midi_cmds.c and host/mid_render.c (tools/midi_send.py and
 * tools/render_game.py keep their own copy of it, held to the same table by
 * tests/test_synth.c and tests/test_midi_send.py). */
unsigned fm_bank_song_path(const char *song, unsigned which, char *out, unsigned n);

#ifdef __cplusplus
}
#endif

#endif /* FM_BANK_H */
