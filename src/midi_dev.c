/* The MIDI device (midi_dev.h): the synth's owner and the port's policy. */
#include "midi_dev.h"

#include <string.h>

#include "fm_bank.h"
#include "fm_midi.h"
#include "fm_opl.h"
#include "fm_synth.h"
#include "opl_link.h"
#include "opl_sysex.h"
#include "out_ctl.h"

/* ---- the rings ----
 *
 * Single producer, single consumer, one event packet to a slot. The indices
 * run free and are masked on use, so full and empty are told apart without a
 * spare slot; each index is written by one side only, and a 32-bit load or
 * store is atomic here, so neither side needs to mask interrupts. */
#define RX_MASK (MIDI_DEV_RX_PKTS - 1u)
#define TX_MASK (MIDI_DEV_TX_PKTS - 1u)

#if (MIDI_DEV_RX_PKTS & RX_MASK) || (MIDI_DEV_TX_PKTS & TX_MASK)
#error "MIDI_DEV_RX_PKTS and MIDI_DEV_TX_PKTS must be powers of two"
#endif

static uint8_t s_rx[MIDI_DEV_RX_PKTS][4];
static volatile uint32_t s_rx_head;	/* the main loop's */
static volatile uint32_t s_rx_tail;	/* the renderer's */

static uint8_t s_tx[MIDI_DEV_TX_PKTS][4];
static volatile uint32_t s_tx_head;	/* the renderer's */
static volatile uint32_t s_tx_tail;	/* the main loop's */

/* ---- the renderer's state ---- */
static fm_synth_t s_synth;
static fm_midi_in_t s_in;
static uint32_t s_fs_q8;

/* The bank: one, in RAM, the whole pool a bank can ask for. It is the
 * synth's from a transfer's END to the next BEGIN, and the loader's between
 * the two. */
#define BANK_IMG_MAX (FM_BANK_HDR2 + FM_BANK_MAX * FM_BANK_ENTRY4)
static fm_bank_store_t s_bank;
static fm_instr_t s_pool[FM_BANK_SLOTS_MAX];
static fm_bank_rx_t s_bank_rx;
static bool s_bank_on;			/* the synth is playing s_bank */

static volatile bool s_hush;		/* main loop -> renderer */

/* counters: the main loop's three, then the renderer's */
static volatile uint32_t s_n_rx, s_n_lost, s_n_cut;
static volatile uint32_t s_n_chan, s_n_banks;
static volatile uint32_t s_n_blocks, s_n_underruns;
static volatile uint32_t s_cost_last, s_cost_max, s_budget;
static uint64_t s_cost_sum;

/* ---- text, without stdio: these lines are built in the audio interrupt ---- */
typedef struct {
	char *p;
	size_t cap, n;
} txt_t;

static void txt_c(txt_t *t, char c)
{
	if (t->n + 1u < t->cap)
		t->p[t->n++] = c;
}

static void txt_s(txt_t *t, const char *s)
{
	while (*s)
		txt_c(t, *s++);
}

static void txt_u(txt_t *t, uint32_t v)
{
	char d[10];
	unsigned k = 0;

	do {
		d[k++] = (char)('0' + v % 10u);
		v /= 10u;
	} while (v);
	while (k)
		txt_c(t, d[--k]);
}

static void txt_i(txt_t *t, int32_t v)
{
	if (v < 0) {
		txt_c(t, '-');
		txt_u(t, (uint32_t)-v);
	} else {
		txt_u(t, (uint32_t)v);
	}
}

static void txt_kv(txt_t *t, const char *key, uint32_t v)
{
	txt_s(t, key);
	txt_u(t, v);
}

static size_t txt_end(txt_t *t)
{
	t->p[t->n] = '\0';
	return t->n;
}

/* the whole-output settings (out_ctl.h), as 'status' reads them back */
static void txt_out(txt_t *t)
{
	txt_s(t, " vol=");
	txt_i(t, out_ctl_volume());
	txt_kv(t, " mono=", out_ctl_mono());
	txt_kv(t, " swap=", out_ctl_swap());
}

static uint32_t bank_entries(void)
{
	return s_bank_on ? (uint32_t)s_bank.nmel + s_bank.nperc : 0u;
}

/* ---- the link's owner: what this port answers ---- */

/* 'identify': what a host tool may ask of this port before it sends anything.
 * One line of keys, any of which a client may ignore. */
static size_t identity(char *buf, size_t cap)
{
	txt_t t = { buf, cap, 0 };

	txt_s(&t, "fmsynth p=");
	txt_u(&t, OPL_LINK_PROTO);
	txt_s(&t, " kind=device chip=");
	txt_s(&t, FM_OPL3 ? "opl3" : "opl2");
	txt_kv(&t, " fs=", s_fs_q8 >> 8);
	txt_s(&t, " midi=usb xfer=bank,out app=" OUT_CTL_APP "\r\n");
	return txt_end(&t);
}

/* 'status': the session's counters and how the build is keeping up. */
static size_t status(char *buf, size_t cap)
{
	txt_t t = { buf, cap, 0 };
	uint32_t blocks = s_n_blocks;

	txt_s(&t, "fmsynth status");
	txt_kv(&t, " midi=", s_n_chan);
	txt_kv(&t, " lost=", s_n_lost);
	txt_kv(&t, " sxcut=", s_n_cut);
	txt_kv(&t, " pkt=", opl_link_ok(opl_sysex_link()));
	txt_kv(&t, "/", opl_link_bad(opl_sysex_link()));
	txt_kv(&t, " bank=", bank_entries());
	txt_kv(&t, " banks=", s_n_banks);
	txt_kv(&t, " steals=", s_synth.steals);
	txt_kv(&t, " cyc=", blocks ? (uint32_t)(s_cost_sum / blocks) : 0u);
	txt_kv(&t, "/", s_cost_max);
	txt_kv(&t, "/", s_budget);
	txt_kv(&t, " und=", s_n_underruns);
	txt_out(&t);
	txt_s(&t, "\r\n");
	return txt_end(&t);
}

/* ---- the bank, as the link's one transfer sink ----
 *
 * The link runs in the renderer, as the synth does, so there is nobody to
 * hand the bank over to: BEGIN takes it out of the synth's hands, the DATA
 * packets rebuild it, and END gives it back. A transfer that fails, or is
 * aborted, puts the default bank back -- which is also how a host lets a
 * bank go: a BEGIN and an ABORT. */
static void bank_let_go(void)
{
	fm_synth_unbank(&s_synth);
	fm_synth_drum_mode(&s_synth, FM_DRUMS_RHYTHM);
	s_bank_on = false;
	fm_bank_begin(&s_bank_rx, &s_bank, s_pool, FM_BANK_SLOTS_MAX);
}

/* The default bank: the one built into the image (midi_dev.h), loaded into
 * the same store and pool a sent bank uses, by the same loader. If there is
 * none, or it is not a bank this build can play, the synth is left on the
 * core's few test patches. */
static void bank_default(void)
{
	uint32_t len = (uint32_t)(midi_dev_bank_end - midi_dev_bank);

	bank_let_go();
	if (fm_bank_load(&s_bank, s_pool, FM_BANK_SLOTS_MAX, midi_dev_bank, len) != FM_BANK_OK)
		return;
	fm_bank_apply(&s_bank, &s_synth);
	s_bank_on = true;
}

static int bank_begin(uint32_t len)
{
	if (len > BANK_IMG_MAX)
		return OPL_LINK_E_SIZE;
	bank_let_go();
	return OPL_LINK_OK;
}

static int bank_feed(const uint8_t *p, uint32_t n)
{
	int rc = fm_bank_feed(&s_bank_rx, p, n);

	return rc == FM_BANK_OK ? 0 : rc;
}

static int bank_end(void)
{
	int rc = fm_bank_end(&s_bank_rx);

	if (rc != FM_BANK_OK)
		return rc;	/* the link aborts it: bank_abort */
	fm_bank_apply(&s_bank, &s_synth);
	s_bank_on = true;
	s_n_banks = s_n_banks + 1u;
	return 0;
}

static void bank_abort(void)
{
	bank_default();
}

static const opl_link_sink_t k_sinks[] = {
	{ OPL_LINK_KIND_BANK, bank_begin, bank_feed, bank_end, bank_abort },
	OUT_CTL_SINK,
};

static const opl_link_ops_t k_ops = {
	NULL,		/* say: opl_sysex puts its own in, replies go through put() */
	identity, status,
	k_sinks, sizeof k_sinks / sizeof k_sinks[0],
	NULL,		/* no 'diag' */
};

/* One event packet of a reply, for the main loop to send; false when the ring
 * is full, and the core then offers it again at the next block. */
static bool put(const uint8_t pkt[4])
{
	uint32_t head = s_tx_head;

	if (head - s_tx_tail >= MIDI_DEV_TX_PKTS)
		return false;
	memcpy(s_tx[head & TX_MASK], pkt, 4);
	s_tx_head = head + 1u;
	return true;
}

/* ---- the two contexts ---- */

void midi_dev_init(uint32_t fs_q8)
{
	s_fs_q8 = fs_q8;
	fm_synth_init(&s_synth, fs_q8);
	/* stereo and the DC blocker are set on the synth, not on its chip:
	 * it may have more than one (FM_SYNTH_CHIPS) */
	fm_synth_stereo(&s_synth, true);
	/* always on: it takes the DC some OPL waveforms leave on the output
	 * out before it costs headroom, and cannot be heard (fm_opl.h) */
	fm_synth_dc_block(&s_synth, true);
	fm_midi_in_init(&s_in);
	bank_default();
	opl_sysex_init(&k_ops, put);
}

bool midi_dev_in(const uint8_t pkt[4])
{
	uint32_t head = s_rx_head;

	s_n_rx = s_n_rx + 1u;
	if (head - s_rx_tail >= MIDI_DEV_RX_PKTS) {
		s_n_lost = s_n_lost + 1u;
		return false;
	}
	memcpy(s_rx[head & RX_MASK], pkt, 4);
	s_rx_head = head + 1u;
	return true;
}

void midi_dev_note_cut(void)
{
	s_n_cut = s_n_cut + 1u;
}

void midi_dev_render(int16_t *out, unsigned n)
{
	uint32_t tail = s_rx_tail;
	uint32_t head = s_rx_head;

	if (s_hush) {
		/* the host went away: what it left sounding stops, and what it
		 * left half-said is forgotten */
		s_hush = false;
		fm_synth_silence(&s_synth);
		fm_midi_in_init(&s_in);
		opl_sysex_drop();
	}

	/* Everything received since the last block: our own SysEx to the link,
	 * the rest to the synth. */
	for (; tail != head; tail++) {
		const uint8_t *pkt = s_rx[tail & RX_MASK];

		if (opl_sysex_usb(pkt))
			continue;
		if (fm_midi_in_usb(&s_in, &s_synth, pkt))
			s_n_chan = s_n_chan + 1u;
	}
	s_rx_tail = tail;
	opl_sysex_pump();	/* what of a reply did not fit before */

	fm_synth_render(&s_synth, out, n);
	if (fm_synth_out_ch(&s_synth) == 1u) {
		/* mono, n samples: spread to pairs, back to front */
		for (unsigned i = n; i-- > 0;)
			out[2u * i] = out[2u * i + 1u] = out[i];
	}
	out_ctl_apply(out, n);
}

void midi_dev_load(uint32_t cost, uint32_t budget)
{
	s_cost_last = cost;
	s_budget = budget;
	s_cost_sum += cost;
	if (cost > s_cost_max)
		s_cost_max = cost;
	if (cost > budget)
		s_n_underruns = s_n_underruns + 1u;
	s_n_blocks = s_n_blocks + 1u;
}

bool midi_dev_out(uint8_t pkt[4])
{
	uint32_t tail = s_tx_tail;

	if (tail == s_tx_head)
		return false;
	memcpy(pkt, s_tx[tail & TX_MASK], 4);
	s_tx_tail = tail + 1u;
	return true;
}

void midi_dev_hush(void)
{
	s_tx_tail = s_tx_head;	/* nobody is left to read them */
	s_hush = true;
}

void midi_dev_stats(midi_dev_stats_t *st)
{
	st->rx = s_n_rx;
	st->lost = s_n_lost;
	st->chan = s_n_chan;
	st->pkt_ok = opl_link_ok(opl_sysex_link());
	st->pkt_bad = opl_link_bad(opl_sysex_link());
	st->banks = s_n_banks;
	st->bank_entries = bank_entries();
	st->sx_cut = s_n_cut;
	st->blocks = s_n_blocks;
	st->cost_last = s_cost_last;
	st->cost_max = s_cost_max;
	st->budget = s_budget;
	st->underruns = s_n_underruns;
}
