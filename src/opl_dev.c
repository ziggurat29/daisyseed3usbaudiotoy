/* The OPL device (opl_dev.h): the port's policy and the chip's owner. */
#include "opl_dev.h"

#include <string.h>

#include "fm_opl.h"
#include "opl_link.h"
#include "opl_wire.h"

/* ---- the rings ----
 *
 * Single producer, single consumer. The indices run free and are masked on
 * use, so full and empty are told apart without a spare slot; each index is
 * written by one side only, and a 32-bit load or store is atomic here, so
 * neither side needs to mask interrupts. */
#define RX_MASK (OPL_DEV_RX_BYTES - 1u)
#define TX_MASK (OPL_DEV_TX_BYTES - 1u)

#if (OPL_DEV_RX_BYTES & RX_MASK) || (OPL_DEV_TX_BYTES & TX_MASK)
#error "OPL_DEV_RX_BYTES and OPL_DEV_TX_BYTES must be powers of two"
#endif

static uint8_t s_rx[OPL_DEV_RX_BYTES];
static volatile uint32_t s_rx_head;	/* the receiver's */
static volatile uint32_t s_rx_tail;	/* the renderer's */

static uint8_t s_tx[OPL_DEV_TX_BYTES];
static volatile uint32_t s_tx_head;	/* the renderer's */
static volatile uint32_t s_tx_tail;	/* the main loop's */

/* ---- the renderer's state ---- */
static fm_opl_t s_opl;
static opl_wire_t s_wire;
static opl_link_t s_link;
static uint32_t s_fs_q8;
static uint32_t s_guard_frames;		/* OPL_DEV_GUARD_MS, in frames */
static uint32_t s_quiet_frames;		/* since the last byte, saturating */
static uint32_t s_gain_q15 = 32768u;	/* OPL_CMD_VOLUME; 32768 is 0 dB */

static volatile bool s_hush;		/* main loop -> renderer */

/* counters: the receiver's two, then the renderer's */
static volatile uint32_t s_n_rx, s_n_lost;
static volatile uint32_t s_n_writes, s_n_cmds, s_n_ignored, s_n_tx_dropped;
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

/* ---- the link's owner: what this port answers ---- */

/* An encoded reply, whole or not at all: half a packet would desynchronise
 * the peer's decoder, and a peer that has stopped reading must not be able to
 * hold anything up. */
static bool say(const void *buf, size_t n)
{
	const uint8_t *p = (const uint8_t *)buf;
	uint32_t head = s_tx_head;

	if (n > OPL_DEV_TX_BYTES - (head - s_tx_tail)) {
		s_n_tx_dropped = s_n_tx_dropped + 1u;
		return false;
	}
	for (size_t i = 0; i < n; i++)
		s_tx[(head + i) & TX_MASK] = p[i];
	s_tx_head = head + (uint32_t)n;
	return true;
}

/* 'identify': what a host tool may ask of this port before it sends anything.
 * One line of keys, any of which a client may ignore. */
static size_t identity(char *buf, size_t cap)
{
	txt_t t = { buf, cap, 0 };

	txt_s(&t, "fmsynth p=");
	txt_u(&t, OPL_LINK_PROTO);
	txt_s(&t, " kind=device chip=");
	txt_s(&t, FM_OPL3 ? "opl3" : "opl2");
	txt_kv(&t, " regs=", FM_OPL_REGS);
	txt_kv(&t, " fs=", s_fs_q8 >> 8);
	txt_s(&t, " vol=");
	txt_i(&t, OPL_DEV_VOL_MIN);
	txt_s(&t, "..");
	txt_i(&t, OPL_DEV_VOL_MAX);
	txt_s(&t, "\r\n");
	return txt_end(&t);
}

/* 'status': the session's counters and how the build is keeping up. */
static size_t status(char *buf, size_t cap)
{
	txt_t t = { buf, cap, 0 };
	uint32_t blocks = s_n_blocks;

	txt_s(&t, "fmsynth status");
	txt_kv(&t, " w=", s_n_writes);
	txt_kv(&t, " lost=", s_n_lost);
	txt_kv(&t, " ign=", s_n_ignored);
	txt_kv(&t, " cmd=", s_n_cmds);
	txt_kv(&t, " desync=", opl_wire_desync(&s_wire));
	txt_kv(&t, " stale=", opl_wire_stale(&s_wire));
	txt_kv(&t, " pkt=", opl_link_ok(&s_link));
	txt_kv(&t, "/", opl_link_bad(&s_link));
	txt_kv(&t, " cyc=", blocks ? (uint32_t)(s_cost_sum / blocks) : 0u);
	txt_kv(&t, "/", s_cost_max);
	txt_kv(&t, "/", s_budget);
	txt_kv(&t, " und=", s_n_underruns);
	txt_s(&t, "\r\n");
	return txt_end(&t);
}

static const opl_link_ops_t k_ops = {
	say, identity, status,
	NULL, 0,	/* no transfer sinks yet: a BEGIN is answered E_KIND */
	NULL,		/* no 'diag' */
};

/* ---- the wire's sink: where decoded writes go ---- */

/* OPL_CMD_VOLUME: dB to a Q15 gain, without libm. 6 dB is taken as a factor
 * of two (it is 6.02), so the table covers one octave in 1 dB steps and the
 * rest is a shift: 0.25 dB out at the bottom of the range, where it cannot
 * be heard. */
static void set_volume(int db)
{
	static const uint16_t k_q15[6] = { 32768u, 29205u, 26029u, 23198u, 20675u, 18427u };
	unsigned att;

	if (db < OPL_DEV_VOL_MIN)
		db = OPL_DEV_VOL_MIN;
	if (db > OPL_DEV_VOL_MAX)
		db = OPL_DEV_VOL_MAX;
	if (db == OPL_DEV_VOL_MIN) {
		s_gain_q15 = 0;		/* the bottom of the range is mute */
		return;
	}
	att = (unsigned)(6 - db);	/* dB below +6: 0..79 */
	s_gain_q15 = ((uint32_t)k_q15[att % 6u] << 1) >> (att / 6u);
}

/* One command off the port's own register page (opl_wire.h). This runs in the
 * context that owns the chip, so a command simply acts. */
static void apply_cmd(uint16_t reg, uint8_t val)
{
	switch (reg) {
	case OPL_CMD_SILENCE:
		fm_opl_silence(&s_opl);
		break;
	case OPL_CMD_RESET: {
		/* a fresh chip; stereo and volume are the port's, and stay */
		bool stereo = fm_opl_stereo_on(&s_opl);

		fm_opl_init(&s_opl, s_fs_q8);
		fm_opl_stereo(&s_opl, stereo);
		break;
	}
	case OPL_CMD_STEREO:
		fm_opl_stereo(&s_opl, val != 0);
		/* an OPL2-only build cannot: reading back is how that shows */
		if (fm_opl_stereo_on(&s_opl) != (val != 0)) {
			s_n_ignored = s_n_ignored + 1u;
			return;
		}
		break;
	case OPL_CMD_VOLUME:
		set_volume((int8_t)val);
		break;
	default:
		/* Unknown, or OPL_CMD_PARK: there is no console on this port to
		 * give it back to, so the stream never ends here. */
		s_n_ignored = s_n_ignored + 1u;
		return;
	}
	s_n_cmds = s_n_cmds + 1u;
}

static bool wrote(void *ctx, uint16_t reg, uint8_t val)
{
	(void)ctx;
	if (reg >= OPL_CMD_PAGE) {
		if (reg < OPL_CMD_END)
			apply_cmd(reg, val);
		else
			s_n_ignored = s_n_ignored + 1u;
	} else if (reg >= FM_OPL_REGS) {
		/* reserved space, or a bank this build has no chip for */
		s_n_ignored = s_n_ignored + 1u;
	} else {
		fm_opl_write(&s_opl, reg, val);
		s_n_writes = s_n_writes + 1u;
	}
	return false;	/* never stop: every byte on this port is the stream's */
}

static const opl_wire_sink_t k_sink = { NULL, wrote };

/* ---- the three contexts ---- */

void opl_dev_init(uint32_t fs_q8)
{
	s_fs_q8 = fs_q8;
	s_guard_frames = (uint32_t)(((uint64_t)(fs_q8 >> 8) * OPL_DEV_GUARD_MS) / 1000u);
	s_quiet_frames = s_guard_frames;

	fm_opl_init(&s_opl, fs_q8);
	fm_opl_stereo(&s_opl, true);
	set_volume(0);

	opl_link_init(&s_link, &k_ops);
	opl_wire_zero(&s_wire);
	opl_wire_init(&s_wire, OPL_PROTO_NATIVE, &k_sink, &s_link);
}

void opl_dev_rx(const uint8_t *p, size_t n)
{
	uint32_t head = s_rx_head;
	uint32_t room = OPL_DEV_RX_BYTES - (head - s_rx_tail);

	s_n_rx = s_n_rx + (uint32_t)n;
	if (n > room) {
		/* The framed protocol resynchronises on the next start byte, so
		 * what a full ring costs is the writes dropped, not the stream. */
		s_n_lost = s_n_lost + (uint32_t)(n - room);
		n = room;
	}
	for (size_t i = 0; i < n; i++)
		s_rx[(head + i) & RX_MASK] = p[i];
	s_rx_head = head + (uint32_t)n;
}

/* Everything received since the last block, into the decoder -- and through
 * it into the chip, the command page and the link. */
static void drain(void)
{
	uint32_t tail = s_rx_tail;
	uint32_t avail = s_rx_head - tail;

	if (!avail)
		return;
	/* The frame guard, applied as the next byte arrives rather than on a
	 * timer: a part write can only do harm by consuming a byte. */
	if (s_quiet_frames >= s_guard_frames)
		opl_wire_gap(&s_wire);
	s_quiet_frames = 0;

	while (avail) {
		uint32_t at = tail & RX_MASK;
		uint32_t run = OPL_DEV_RX_BYTES - at;

		if (run > avail)
			run = avail;
		opl_wire_feed(&s_wire, &s_rx[at], run);
		tail += run;
		avail -= run;
	}
	s_rx_tail = tail;
}

void opl_dev_render(int16_t *out, unsigned n)
{
	if (s_hush) {
		/* the peer went away: what it left sounding stops, and what it
		 * left half-said is forgotten */
		s_hush = false;
		fm_opl_silence(&s_opl);
		opl_wire_reset(&s_wire);
	}

	drain();
	if (s_quiet_frames < s_guard_frames)
		s_quiet_frames += n;

	fm_opl_render(&s_opl, out, n);
	if (fm_opl_out_ch(&s_opl) == 1u) {
		/* mono, n samples: spread to pairs, back to front */
		for (unsigned i = n; i-- > 0;)
			out[2u * i] = out[2u * i + 1u] = out[i];
	}

	if (s_gain_q15 != 32768u) {
		uint32_t g = s_gain_q15;

		for (unsigned i = 0; i < 2u * n; i++) {
			int32_t v = (int32_t)(((int64_t)out[i] * (int64_t)g) >> 15);

			out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
	}
}

void opl_dev_load(uint32_t cost, uint32_t budget)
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

size_t opl_dev_tx(uint8_t *buf, size_t cap)
{
	uint32_t tail = s_tx_tail;
	uint32_t avail = s_tx_head - tail;
	size_t n = avail < cap ? avail : cap;

	for (size_t i = 0; i < n; i++)
		buf[i] = s_tx[(tail + i) & TX_MASK];
	s_tx_tail = tail + (uint32_t)n;
	return n;
}

void opl_dev_hush(void)
{
	s_tx_tail = s_tx_head;	/* nobody is left to read them */
	s_hush = true;
}

void opl_dev_stats(opl_dev_stats_t *st)
{
	st->rx = s_n_rx;
	st->lost = s_n_lost;
	st->writes = s_n_writes;
	st->cmds = s_n_cmds;
	st->ignored = s_n_ignored;
	st->desync = opl_wire_desync(&s_wire);
	st->stale = opl_wire_stale(&s_wire);
	st->pkt_ok = opl_link_ok(&s_link);
	st->pkt_bad = opl_link_bad(&s_link);
	st->tx_dropped = s_n_tx_dropped;
	st->blocks = s_n_blocks;
	st->cost_last = s_cost_last;
	st->cost_max = s_cost_max;
	st->budget = s_budget;
	st->underruns = s_n_underruns;
}
