/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests for the interface state machine and the counter mapping of
 * src/lan865x_state.c: every transition of the state table in
 * docs/architecture.md, events no state expects, whole recovery
 * sequences, and which counters feed which interface counter.
 *
 * The last tests run the state machine against the simulated MAC-PHY
 * with the real core and chip layer, carrying out the actions the way
 * the glue does: a chip that resets itself, one that stops answering
 * for a while, and one that also loses its protected mode meanwhile.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "lan865x.h"
#include "lan865x_reg.h"
#include "lan865x_state.h"
#include "macphy_sim.h"
#include "oa_tc6.h"
#include "t.h"

#define L	LAN865X_ACT_LOG
#define LD	LAN865X_ACT_LINK_DOWN
#define F	LAN865X_ACT_FLUSH
#define D	LAN865X_ACT_DROP
#define MOFF	LAN865X_ACT_MAC_OFF
#define P	LAN865X_ACT_PROBE
#define R	LAN865X_ACT_REINIT
#define MON	LAN865X_ACT_MAC_ON
#define LP	LAN865X_ACT_LINK_POLL

#define S(x)	LAN865X_ST_##x
#define E(x)	LAN865X_EV_##x

#define NSTATES 5
#define NEVENTS 11

/* One transition: the machine before, the event, the machine after. */
struct row {
	enum lan865x_state from;
	bool up, quiet;
	unsigned int fails;
	enum lan865x_event ev;
	enum lan865x_state to;
	bool up_after, quiet_after;
	unsigned int fails_after;
	unsigned int act;
};

/*
 * The state table of docs/architecture.md, row by row, with the flags
 * each row depends on.
 */
static const struct row rows[] = {
	/* Load. */
	{ S(DETACHED), 0, 0, 0, E(ATTACHED), S(DOWN), 0, 0, 0, 0 },
	/* Interface up and down. */
	{ S(DOWN), 0, 0, 0, E(IF_UP), S(UP), 1, 0, 0, MON | LP },
	{ S(DOWN), 0, 0, 0, E(IF_DOWN), S(DOWN), 0, 0, 0, F },
	{ S(UP), 1, 0, 0, E(IF_DOWN), S(DOWN), 0, 0, 0, LD | F | MOFF },
	{ S(UP), 1, 0, 0, E(IF_UP), S(UP), 1, 0, 0, 0 },
	/* Tick. */
	{ S(UP), 1, 0, 0, E(TICK), S(UP), 1, 0, 0, LP },
	{ S(DOWN), 0, 0, 0, E(TICK), S(DOWN), 0, 0, 0, 0 },
	/* The chip reset itself. */
	{ S(DOWN), 0, 0, 0, E(CHIP_RESET), S(REINIT), 0, 0, 0, L | LD | R },
	{ S(UP), 1, 0, 1, E(CHIP_RESET), S(REINIT), 1, 0, 1, L | LD | R },
	/* Failed transactions: the third in a row means no answer. */
	{ S(UP), 1, 0, 0, E(XFER_FAIL), S(UP), 1, 0, 1, 0 },
	{ S(UP), 1, 0, 1, E(XFER_FAIL), S(UP), 1, 0, 2, 0 },
	{ S(UP), 1, 0, 2, E(XFER_FAIL), S(RECOVERY), 1, 1, 3, L | LD | D },
	{ S(DOWN), 0, 0, 2, E(XFER_FAIL), S(RECOVERY), 0, 1, 3, L | LD | D },
	{ S(UP), 1, 0, 2, E(XFER_OK), S(UP), 1, 0, 0, 0 },
	{ S(DOWN), 0, 0, 2, E(XFER_OK), S(DOWN), 0, 0, 0, 0 },
	/* Configuring again. */
	{ S(REINIT), 1, 0, 0, E(REINIT_OK), S(UP), 1, 0, 0, L | MON | LP },
	{ S(REINIT), 0, 0, 0, E(REINIT_OK), S(DOWN), 0, 0, 0, L | MOFF },
	{ S(REINIT), 1, 1, 3, E(REINIT_OK), S(UP), 1, 0, 0, L | MON | LP },
	{ S(REINIT), 1, 0, 0, E(REINIT_FAIL), S(RECOVERY), 1, 1, 0, L | D },
	{ S(REINIT), 1, 1, 3, E(REINIT_FAIL), S(RECOVERY), 1, 1, 3, D },
	{ S(REINIT), 1, 0, 0, E(TICK), S(REINIT), 1, 0, 0, R },
	/* No answer: probe on every tick. */
	{ S(RECOVERY), 1, 1, 3, E(TICK), S(RECOVERY), 1, 1, 3, P },
	{ S(RECOVERY), 1, 1, 3, E(PROBE_OK), S(REINIT), 1, 1, 3, R },
	{ S(RECOVERY), 1, 1, 3, E(PROBE_FAIL), S(RECOVERY), 1, 1, 3, 0 },
	/* The interface set up or down while the chip is out. */
	{ S(RECOVERY), 0, 1, 3, E(IF_UP), S(RECOVERY), 1, 1, 3, 0 },
	{ S(RECOVERY), 1, 1, 3, E(IF_DOWN), S(RECOVERY), 0, 1, 3, F },
	{ S(REINIT), 0, 0, 0, E(IF_UP), S(REINIT), 1, 0, 0, 0 },
	{ S(REINIT), 1, 0, 0, E(IF_DOWN), S(REINIT), 0, 0, 0, F },
};

static struct lan865x_sm
machine(enum lan865x_state st, bool up, bool quiet, unsigned int fails)
{
	struct lan865x_sm sm;

	lan865x_sm_init(&sm);
	sm.state = st;
	sm.want_up = up;
	sm.quiet = quiet;
	sm.fails = fails;
	return (sm);
}

/* Each row gives its next state, flags and actions. */
static void
test_rows(void)
{
	const struct row *r;
	struct lan865x_sm sm;
	unsigned int act, i;

	for (i = 0; i < T_NCASES(rows); i++) {
		r = &rows[i];
		sm = machine(r->from, r->up, r->quiet, r->fails);
		act = lan865x_sm_event(&sm, r->ev);
		if (!T_EQ_U32(sm.state, r->to) | !T_EQ_U32(act, r->act) |
		    !T_ASSERT(sm.want_up == r->up_after) |
		    !T_ASSERT(sm.quiet == r->quiet_after) |
		    !T_EQ_U32(sm.fails, r->fails_after))
			t_diag("row %u: %s, %s", i, lan865x_state_name(r->from),
			    lan865x_event_text(r->ev));
	}
}

/*
 * Every state and event pair the table has no row for leaves the state
 * as it is and asks for nothing.
 */
static void
test_unexpected(void)
{
	bool covered[NSTATES][NEVENTS];
	struct lan865x_sm sm;
	unsigned int act, i, s, e;

	memset(covered, 0, sizeof(covered));
	for (i = 0; i < T_NCASES(rows); i++)
		covered[rows[i].from][rows[i].ev] = true;
	for (s = 0; s < NSTATES; s++) {
		for (e = 0; e < NEVENTS; e++) {
			if (covered[s][e])
				continue;
			sm = machine(s, s == S(UP), s == S(RECOVERY), 0);
			act = lan865x_sm_event(&sm, e);
			if (!T_EQ_U32(sm.state, s) | !T_EQ_U32(act, 0))
				t_diag("%s, %s", lan865x_state_name(s),
				    lan865x_event_text(e));
		}
	}
}

/* Init: DETACHED, interface down, nothing failed. */
static void
test_init(void)
{
	struct lan865x_sm sm;

	memset(&sm, 0xa5, sizeof(sm));
	lan865x_sm_init(&sm);
	T_EQ_U32(sm.state, S(DETACHED));
	T_ASSERT(!sm.want_up);
	T_ASSERT(!sm.quiet);
	T_EQ_U32(sm.fails, 0);
	T_ASSERT(!lan865x_sm_running(&sm));
}

static void
test_running(void)
{
	static const bool want[NSTATES] = { false, true, true, false, false };
	struct lan865x_sm sm;
	unsigned int s;

	for (s = 0; s < NSTATES; s++) {
		sm = machine(s, false, false, 0);
		if (!T_ASSERT(lan865x_sm_running(&sm) == want[s]))
			t_diag("%s", lan865x_state_name(s));
	}
}

/* A good answer between failures starts the count again. */
static void
test_fails_in_a_row(void)
{
	struct lan865x_sm sm;

	sm = machine(S(UP), true, false, 0);
	T_EQ_U32(lan865x_sm_event(&sm, E(XFER_FAIL)), 0);
	T_EQ_U32(lan865x_sm_event(&sm, E(XFER_FAIL)), 0);
	T_EQ_U32(lan865x_sm_event(&sm, E(XFER_OK)), 0);
	T_EQ_U32(lan865x_sm_event(&sm, E(XFER_FAIL)), 0);
	T_EQ_U32(lan865x_sm_event(&sm, E(XFER_FAIL)), 0);
	T_EQ_U32(sm.state, S(UP));
	T_EQ_U32(lan865x_sm_event(&sm, E(XFER_FAIL)), L | LD | D);
	T_EQ_U32(sm.state, S(RECOVERY));
}

/*
 * A long outage logs twice: on the way into RECOVERY and on the way
 * back. The interface was set down and up meanwhile; it ends UP.
 */
static void
test_recovery_sequence(void)
{
	struct lan865x_sm sm;
	unsigned int logs, i;

	lan865x_sm_init(&sm);
	T_EQ_U32(lan865x_sm_event(&sm, E(ATTACHED)), 0);
	T_EQ_U32(lan865x_sm_event(&sm, E(IF_UP)), MON | LP);
	logs = 0;
	for (i = 0; i < LAN865X_SM_FAILS; i++)
		logs += (lan865x_sm_event(&sm, E(XFER_FAIL)) & L) != 0;
	T_EQ_U32(sm.state, S(RECOVERY));
	T_EQ_U32(lan865x_sm_event(&sm, E(IF_DOWN)), F);
	T_EQ_U32(lan865x_sm_event(&sm, E(IF_UP)), 0);
	for (i = 0; i < 5; i++) {
		T_EQ_U32(lan865x_sm_event(&sm, E(TICK)), P);
		logs += (lan865x_sm_event(&sm, E(PROBE_FAIL)) & L) != 0;
	}
	/* It answers, but the configuration fails once. */
	T_EQ_U32(lan865x_sm_event(&sm, E(TICK)), P);
	T_EQ_U32(lan865x_sm_event(&sm, E(PROBE_OK)), R);
	logs += (lan865x_sm_event(&sm, E(REINIT_FAIL)) & L) != 0;
	T_EQ_U32(sm.state, S(RECOVERY));
	T_EQ_U32(lan865x_sm_event(&sm, E(TICK)), P);
	T_EQ_U32(lan865x_sm_event(&sm, E(PROBE_OK)), R);
	T_EQ_U32(lan865x_sm_event(&sm, E(REINIT_OK)), L | MON | LP);
	logs++;
	T_EQ_U32(sm.state, S(UP));
	T_EQ_U32(logs, 2);
	T_EQ_U32(sm.fails, 0);
	T_ASSERT(!sm.quiet);
}

/*
 * A reset while down: configured again and back to DOWN; a later reset
 * whose configuration fails is logged, unlike the retries after it.
 */
static void
test_reset_sequence(void)
{
	struct lan865x_sm sm;

	sm = machine(S(DOWN), false, false, 0);
	T_EQ_U32(lan865x_sm_event(&sm, E(CHIP_RESET)), L | LD | R);
	T_EQ_U32(lan865x_sm_event(&sm, E(REINIT_OK)), L | MOFF);
	T_EQ_U32(sm.state, S(DOWN));
	T_EQ_U32(lan865x_sm_event(&sm, E(CHIP_RESET)), L | LD | R);
	T_EQ_U32(lan865x_sm_event(&sm, E(REINIT_FAIL)), L | D);
	T_EQ_U32(lan865x_sm_event(&sm, E(TICK)), P);
	T_EQ_U32(lan865x_sm_event(&sm, E(PROBE_OK)), R);
	T_EQ_U32(lan865x_sm_event(&sm, E(REINIT_FAIL)), D);
}

/* Names for every state and event, all different; "?" out of range. */
static void
test_names(void)
{
	unsigned int i, j;

	for (i = 0; i < NSTATES; i++) {
		T_ASSERT(strcmp(lan865x_state_name(i), "?") != 0);
		for (j = 0; j < i; j++)
			T_ASSERT(strcmp(lan865x_state_name(i),
				     lan865x_state_name(j)) != 0);
	}
	for (i = 0; i < NEVENTS; i++) {
		T_ASSERT(strcmp(lan865x_event_text(i), "?") != 0);
		for (j = 0; j < i; j++)
			T_ASSERT(strcmp(lan865x_event_text(i),
				     lan865x_event_text(j)) != 0);
	}
	T_ASSERT(strcmp(lan865x_state_name(NSTATES), "?") == 0);
	T_ASSERT(strcmp(lan865x_event_text(NEVENTS), "?") == 0);
}

/*
 * The interface counters: damaged or cut-short frames are input errors,
 * a full receive buffer (RXBOE) input queue drops, and frames the chip
 * dropped on the way out (TXPE, TXBOE) output errors. Nothing else
 * feeds them.
 */
static void
test_if_errors(void)
{
	struct oa_tc6_counters tc;
	struct lan865x_counters c;
	struct lan865x_if_errors e;

	memset(&tc, 0, sizeof(tc));
	memset(&c, 0, sizeof(c));
	tc.rx_incomplete = 1;
	tc.rx_fd = 2;
	tc.rx_len_err = 4;
	tc.rx_fcs_err = 8;
	c.rxboe = 16;
	c.txpe = 32;
	c.txboe = 64;
	lan865x_if_errors(&tc, &c, &e);
	T_EQ_U32(e.ierrors, 15);
	T_EQ_U32(e.iqdrops, 16);
	T_EQ_U32(e.oerrors, 96);

	/* Events that lose no frame, or whose loss is counted elsewhere. */
	memset(&tc, 0, sizeof(tc));
	memset(&c, 0, sizeof(c));
	tc.bus_errors = tc.ftr_parity = tc.data_hdr_bad = tc.tx_dropped = 5;
	tc.ctrl_hdr_bad = tc.ctrl_echo_err = tc.ctrl_prot_err = 5;
	tc.data_unsynced = tc.tx_restarts = 5;
	c.txbue = c.lofe = c.hdre = c.cdpe = c.txfcse = c.resets = 5;
	c.fatal = c.uv18 = c.ecc = c.plca_cd = 5;
	lan865x_if_errors(&tc, &c, &e);
	T_EQ_U32(e.ierrors, 0);
	T_EQ_U32(e.iqdrops, 0);
	T_EQ_U32(e.oerrors, 0);
}

/* Each chip counter, its event bit and its text, written down here. */
static uint32_t *
chip_field(struct lan865x_counters *c, unsigned int i)
{
	uint32_t *f[LAN865X_CHIP_EVENTS] = { &c->txpe, &c->txboe, &c->txbue,
		&c->rxboe, &c->lofe, &c->hdre, &c->cdpe, &c->txfcse, &c->fatal,
		&c->uv18, &c->ecc };

	return (f[i]);
}

static const char *const chip_text[LAN865X_CHIP_EVENTS] = {
	"a transmit protocol error",
	"a transmit buffer overflow",
	"a transmit buffer underflow",
	"a receive buffer overflow",
	"a loss of framing on SPI",
	"a header parity error",
	"a protected control data error",
	"a transmit FCS error",
	"an internal error",
	"a 1.8 V under-voltage",
	"a memory ECC error",
};

/*
 * Every extended status error has its event; a reset and a change of
 * collision detection have none.
 */
static void
test_chip_events(void)
{
	struct lan865x_counters old, cur;
	unsigned int i;

	memset(&old, 0, sizeof(old));
	for (i = 0; i < LAN865X_CHIP_EVENTS; i++) {
		cur = old;
		*chip_field(&cur, i) = 3;
		if (!T_EQ_U32(lan865x_chip_events(&old, &cur), 1u << i) |
		    !T_EQ_U32(lan865x_chip_event_count(&cur, i), 3) |
		    !T_ASSERT(
			strcmp(lan865x_chip_event_text(i), chip_text[i]) == 0))
			t_diag("event %u", i);
	}
	cur = old;
	cur.resets = 1;
	cur.plca_cd = 1;
	T_EQ_U32(lan865x_chip_events(&old, &cur), 0);
	T_EQ_U32(lan865x_chip_events(&cur, &cur), 0);
	T_EQ_U32(lan865x_chip_event_count(&cur, LAN865X_CHIP_EVENTS), 0);
	T_ASSERT(
	    strcmp(lan865x_chip_event_text(LAN865X_CHIP_EVENTS), "?") == 0);
}

/*
 * The machine against the simulated chip. The actions are carried out
 * as the glue does, without the stack: the link and the dropped frames
 * are only recorded.
 */
static struct macphy_sim sim;
static struct oa_tc6 tc;
static struct lan865x chip;
static struct lan865x_sm sm;
static bool link_up;
static unsigned int ndropped, nlogs, nwire;

static int
bus_xfer(void *arg, const uint8_t *tx, uint8_t *rx, size_t len)
{
	return (sim_xfer(arg, tx, rx, len));
}

static void
bus_delay_us(void *arg, uint32_t us)
{
	sim_delay_us(arg, us);
}

static int
bus_reset_pin(void *arg, bool assert)
{
	sim_reset_pin(arg, assert);
	return (0);
}

static const struct oa_tc6_bus_ops bus = {
	.xfer = bus_xfer,
	.delay_us = bus_delay_us,
	.reset_pin = bus_reset_pin,
};

static void
frame_rx(void *arg, const uint8_t *buf, size_t len)
{
	(void)arg;
	(void)buf;
	(void)len;
}

static void
frame_tx_done(void *arg, int error)
{
	(void)arg;
	(void)error;
}

static const struct oa_tc6_frame_ops fops = {
	.rx_frame = frame_rx,
	.tx_done = frame_tx_done,
};

static void
wire_out(void *arg, const uint8_t *frame, size_t len)
{
	(void)arg;
	(void)frame;
	(void)len;
	nwire++;
}

/* The first data chunk after configuration must show SYNC (TC6 7.6). */
static int
first_chunk(void)
{
	struct oa_tc6_status st;
	int error;

	error = oa_tc6_service(&tc, 1, &st);
	if (error == 0 && !st.sync)
		error = ENXIO;
	return (error);
}

static int
reconfigure(void)
{
	int error;

	error = lan865x_reinit(&chip);
	if (error == 0)
		error = first_chunk();
	return (error);
}

static void
event(enum lan865x_event ev)
{
	unsigned int act;

	for (;;) {
		act = lan865x_sm_event(&sm, ev);
		nlogs += (act & L) != 0;
		if ((act & LD) != 0)
			link_up = false;
		if ((act & (F | D)) != 0 && oa_tc6_data_reset(&tc) &&
		    (act & D) != 0)
			ndropped++;
		if ((act & MOFF) != 0 && lan865x_enable(&chip, false) != 0) {
			ev = E(XFER_FAIL);
			continue;
		}
		if ((act & P) != 0) {
			ev = lan865x_probe(&chip) == 0 ? E(PROBE_OK) :
							 E(PROBE_FAIL);
			continue;
		}
		if ((act & R) != 0) {
			ev = reconfigure() == 0 ? E(REINIT_OK) : E(REINIT_FAIL);
			continue;
		}
		if ((act & MON) != 0 && lan865x_enable(&chip, true) != 0) {
			ev = E(XFER_FAIL);
			continue;
		}
		if ((act & LP) != 0 && lan865x_link_up(&chip, &link_up) != 0) {
			ev = E(XFER_FAIL);
			continue;
		}
		return;
	}
}

/* One worker pass: data transactions, reported as the glue reports them. */
static void
service(void)
{
	struct oa_tc6_status st;
	bool reinit;
	int error;

	if (!lan865x_sm_running(&sm))
		return;
	error = oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st);
	if (error == ENXIO) {
		event(E(CHIP_RESET));
		return;
	}
	if (error != 0 || !st.ftr_ok) {
		event(E(XFER_FAIL));
		return;
	}
	event(E(XFER_OK));
	if (st.exst) {
		if (lan865x_handle_exst(&chip, &reinit) != 0)
			event(E(XFER_FAIL));
		else if (reinit)
			event(E(CHIP_RESET));
	}
}

static void
attach(bool protect)
{
	struct lan865x_cfg cfg;

	sim_init(&sim);
	sim_set_wire(&sim, wire_out, NULL);
	T_ASSERT(oa_tc6_init(&tc, &bus, &sim, &fops, NULL) == 0);
	memset(&cfg, 0, sizeof(cfg));
	cfg.mac[0] = 0x02;
	cfg.mac[5] = 0x01;
	cfg.protect = protect;
	cfg.plca.id = LAN865X_PLCA_ID_OFF;
	T_ASSERT(lan865x_attach(&chip, &tc, &cfg) == 0);
	T_ASSERT(first_chunk() == 0);
	link_up = false;
	ndropped = nlogs = nwire = 0;
	lan865x_sm_init(&sm);
	event(E(ATTACHED));
	event(E(IF_UP));
	T_EQ_U32(sm.state, S(UP));
	T_ASSERT(link_up);
}

/* A frame of 100 bytes to 02:00:00:00:00:02. */
static void
queue_frame(void)
{
	uint8_t f[100];

	memset(f, 0, sizeof(f));
	f[0] = 0x02;
	f[5] = 0x02;
	f[6] = 0x02;
	f[11] = 0x01;
	f[12] = 0x88;
	f[13] = 0xb5;
	T_ASSERT(oa_tc6_tx_frame(&tc, f, sizeof(f)) == 0);
}

/* MAC_NCR with transmit and receive on, and CONFIG0.SYNC (DS 11.2.1). */
static bool
chip_running(void)
{
	return (sim_peek(&sim, 1, 0x0000) == 0x0000000c &&
	    (sim_peek(&sim, 0, 0x0004) & OA_TC6_CONFIG0_SYNC) != 0);
}

/*
 * The probe of RECOVERY: IDVER must read 1.1 (TC6 9.2.1); a chip that
 * does not answer fails it.
 */
static void
test_sim_probe(void)
{
	attach(false);
	T_ASSERT(lan865x_probe(&chip) == 0);
	sim_poke(&sim, 0, 0x0000, 0x00000012);
	T_ASSERT(lan865x_probe(&chip) == ENODEV);
	sim_poke(&sim, 0, 0x0000, 0x00000021);
	T_ASSERT(lan865x_probe(&chip) == ENODEV);
	sim_poke(&sim, 0, 0x0000, 0x00000011);
	sim_fault_mute(&sim, true);
	T_ASSERT(lan865x_probe(&chip) == EIO);
	sim_fault_mute(&sim, false);
	T_ASSERT(lan865x_probe(&chip) == 0);
}

/*
 * The chip resets itself while a frame waits: configured again, link
 * up, and the frame goes out afterwards.
 */
static void
test_sim_chip_reset(void)
{
	attach(false);
	sim_fault_reset(&sim);
	queue_frame();
	service();
	T_EQ_U32(sm.state, S(UP));
	T_ASSERT(link_up);
	T_EQ_U32(nlogs, 2);
	T_ASSERT(chip_running());
	T_ASSERT(oa_tc6_tx_pending(&tc));
	service();
	T_ASSERT(!oa_tc6_tx_pending(&tc));
	T_EQ_U32(nwire, 1);
	T_EQ_U32(ndropped, 0);
}

/*
 * The chip stops answering: three passes without a good footer lead to
 * RECOVERY, and the frame that waits for a footer with credit is
 * dropped. Probes fail while the chip is silent; once it answers, it is
 * configured again and the interface is UP with the MAC on.
 */
static void
test_sim_silent(void)
{
	unsigned int i;

	attach(false);
	sim_fault_mute(&sim, true);
	service();
	queue_frame();
	for (i = 1; i < LAN865X_SM_FAILS; i++)
		service();
	T_EQ_U32(sm.state, S(RECOVERY));
	T_ASSERT(!link_up);
	T_EQ_U32(ndropped, 1);
	T_ASSERT(!oa_tc6_tx_pending(&tc));
	service();
	for (i = 0; i < 3; i++) {
		event(E(TICK));
		T_EQ_U32(sm.state, S(RECOVERY));
	}
	sim_fault_mute(&sim, false);
	event(E(TICK));
	T_EQ_U32(sm.state, S(UP));
	T_ASSERT(link_up);
	T_ASSERT(chip_running());
	T_EQ_U32(nlogs, 2);
	T_EQ_U32(nwire, 0);
	queue_frame();
	service();
	T_EQ_U32(nwire, 1);
}

/*
 * Protected mode, and the chip resets itself while silent, so it comes
 * back unprotected: the probe still finds it (TC6 9.2.4.2), and it is
 * configured again with protection on.
 */
static void
test_sim_silent_protected(void)
{
	unsigned int i;

	attach(true);
	T_ASSERT((sim_peek(&sim, 0, 0x0004) & OA_TC6_CONFIG0_PROTE) != 0);
	sim_fault_mute(&sim, true);
	for (i = 0; i < LAN865X_SM_FAILS; i++)
		service();
	T_EQ_U32(sm.state, S(RECOVERY));
	sim_fault_reset(&sim);
	event(E(TICK));
	T_EQ_U32(sm.state, S(RECOVERY));
	sim_fault_mute(&sim, false);
	event(E(TICK));
	T_EQ_U32(sm.state, S(UP));
	T_ASSERT(chip_running());
	T_ASSERT((sim_peek(&sim, 0, 0x0004) & OA_TC6_CONFIG0_PROTE) != 0);
}

/* Down during RECOVERY: back to DOWN, with the MAC off. */
static void
test_sim_down_meanwhile(void)
{
	unsigned int i;

	attach(false);
	sim_fault_mute(&sim, true);
	for (i = 0; i < LAN865X_SM_FAILS; i++)
		service();
	event(E(IF_DOWN));
	sim_fault_mute(&sim, false);
	event(E(TICK));
	T_EQ_U32(sm.state, S(DOWN));
	T_EQ_U32(sim_peek(&sim, 1, 0x0000), 0);
	T_ASSERT(!link_up);
}

static const struct t_case cases[] = {
	T_CASE(test_rows),
	T_CASE(test_unexpected),
	T_CASE(test_init),
	T_CASE(test_running),
	T_CASE(test_fails_in_a_row),
	T_CASE(test_recovery_sequence),
	T_CASE(test_reset_sequence),
	T_CASE(test_names),
	T_CASE(test_if_errors),
	T_CASE(test_chip_events),
	T_CASE(test_sim_probe),
	T_CASE(test_sim_chip_reset),
	T_CASE(test_sim_silent),
	T_CASE(test_sim_silent_protected),
	T_CASE(test_sim_down_meanwhile),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
