/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests for the LAN8650/1 chip layer, run against the simulated MAC-PHY.
 * The simulator logs every register write it carries out; the tests
 * compare that log with tables written here from the documents, not
 * from the code under test:
 *
 *   DS      LAN8650/1 data sheet, DS60001734E
 *   AN1760  LAN8650/1 Configuration Application Note, DS60001760G
 *
 * The cfgparam values were computed separately from the AN1760 formulas,
 * for each set of trim values used here.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "lan865x.h"
#include "macphy_sim.h"
#include "oa_tc6.h"
#include "t.h"

/* One register write, as in the simulator's log. */
struct wr {
	uint8_t mms;
	uint16_t addr;
	uint32_t val;
};

#define NWR(a)	(sizeof(a) / sizeof((a)[0]))
#define EXP_MAX 96

static struct macphy_sim sim;
static struct oa_tc6 tc;
static struct lan865x chip;

/* The expected log, built from the pieces below. */
static struct wr exp[EXP_MAX];
static unsigned int nexp;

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

/*
 * After the reset: RESETC cleared (DS 4.1.2), then the two trim values
 * read with the AN1760 "Indirect Read" (value1 at 0x04, value2 at 0x08).
 */
static const struct wr exp_reset[] = {
	{ 0, 0x0008, 0x00000040 },
	{ 4, 0x00d8, 0x0004 },
	{ 4, 0x00da, 0x0002 },
	{ 4, 0x00d8, 0x0008 },
	{ 4, 0x00da, 0x0002 },
};

/*
 * AN1760 Table 1 then Table 2, in order. The five cfgparam entries
 * (0x0084, 0x008A, 0x00AD, 0x00AE, 0x00AF) are filled in by exp_an1760().
 */
static const struct wr exp_an[] = {
	{ 4, 0x00d0, 0x3f31 },
	{ 4, 0x00e0, 0xc000 },
	{ 4, 0x0084, 0 },
	{ 4, 0x008a, 0 },
	{ 4, 0x00e9, 0x9e50 },
	{ 4, 0x00f5, 0x1cf8 },
	{ 4, 0x00f4, 0xc020 },
	{ 4, 0x00f8, 0xb900 },
	{ 4, 0x00f9, 0x4e53 },
	{ 4, 0x0081, 0x0080 },
	{ 4, 0x0091, 0x9660 },
	{ 1, 0x0077, 0x0028 },
	{ 4, 0x0043, 0x00ff },
	{ 4, 0x0044, 0xffff },
	{ 4, 0x0045, 0x0000 },
	{ 4, 0x0053, 0x00ff },
	{ 4, 0x0054, 0xffff },
	{ 4, 0x0055, 0x0000 },
	{ 4, 0x0040, 0x0002 },
	{ 4, 0x0050, 0x0002 },
	{ 4, 0x00ad, 0 },
	{ 4, 0x00ae, 0 },
	{ 4, 0x00af, 0 },
	{ 4, 0x00b0, 0x0103 },
	{ 4, 0x00b1, 0x0910 },
	{ 4, 0x00b2, 0x1d26 },
	{ 4, 0x00b3, 0x002a },
	{ 4, 0x00b4, 0x0103 },
	{ 4, 0x00b5, 0x070d },
	{ 4, 0x00b6, 0x1720 },
	{ 4, 0x00b7, 0x0027 },
	{ 4, 0x00b8, 0x0509 },
	{ 4, 0x00b9, 0x0e13 },
	{ 4, 0x00ba, 0x1c25 },
	{ 4, 0x00bb, 0x002b },
};

/* cfgparam1 to cfgparam5 for trim values 0 and 0. */
static const uint16_t cfg_zero[5] = { 0x24e3, 0xa000, 0x0509, 0x090e, 0x1116 };

/*
 * The MAC with transmit and receive off (DS 6.5.1.1): MAC_NCFGR from its
 * reset value 0x00080000 with MTIHEN, the hash all ones, then station
 * address 02:00:00:00:00:01 in slot 1, bottom half first (DS 6.5.1.2).
 */
static const struct wr exp_mac[] = {
	{ 1, 0x0000, 0x00000000 },
	{ 1, 0x0001, 0x00080040 },
	{ 1, 0x0020, 0xffffffff },
	{ 1, 0x0021, 0xffffffff },
	{ 1, 0x0022, 0x00000002 },
	{ 1, 0x0023, 0x00000100 },
};

/*
 * PLCA off (AN1760 Table 4): collision detection on, CDCTL0 from its
 * reset value 0x8083 (DS 11.5.51), then PLCA_CTRL0 = 0.
 */
static const struct wr exp_plca_off[] = {
	{ 4, 0x0087, 0x8083 },
	{ 4, 0xca01, 0x0000 },
};

/*
 * PLCA coordinator, 8 nodes, burst timer 128 and TO timer 32, the reset
 * values (DS 11.5.61, 11.5.62): PLCA off, CTRL1 = node count << 8 (AN1760
 * "Enabling PLCA"), the timers, EN, then collision detection off (AN1760
 * Table 3).
 */
static const struct wr exp_plca_coord[] = {
	{ 4, 0xca01, 0x0000 },
	{ 4, 0xca02, 0x0800 },
	{ 4, 0xca05, 0x0080 },
	{ 4, 0xca04, 0x0020 },
	{ 4, 0xca01, 0x8000 },
	{ 4, 0x0087, 0x0083 },
};

/* A follower writes its ID only (AN1760 "Enabling PLCA"). */
static const struct wr exp_plca_follower[] = {
	{ 4, 0xca01, 0x0000 },
	{ 4, 0xca02, 0x0001 },
	{ 4, 0xca05, 0x0080 },
	{ 4, 0xca04, 0x0020 },
	{ 4, 0xca01, 0x8000 },
	{ 4, 0x0087, 0x0083 },
};

/*
 * IMASK0 with TXPE, TXBOE, TXBUE, RXBOE, LOFE and HDRE unmasked (DS
 * 11.1.9); IMASK1 with BUSER, UV18, ECC, FSMSTER, TXNER and RXNER
 * unmasked (DS 11.1.10); CONFIG0 = SYNC, RFA 01, BPS 110 (DS 11.1.5).
 */
static const struct wr exp_end[] = {
	{ 0, 0x000c, 0x00001f80 },
	{ 0, 0x000d, 0x3fe00000 },
	{ 0, 0x0004, 0x00009006 },
};

static void
exp_clear(void)
{
	nexp = 0;
}

static void
exp_add(const struct wr *w, size_t n)
{
	size_t i;

	for (i = 0; i < n && nexp < EXP_MAX; i++)
		exp[nexp++] = w[i];
}

static void
exp_add1(uint8_t mms, uint16_t addr, uint32_t val)
{
	struct wr w = { mms, addr, val };

	exp_add(&w, 1);
}

static void
exp_an1760(const uint16_t cfg[5])
{
	unsigned int i, first;

	first = nexp;
	exp_add(exp_an, NWR(exp_an));
	for (i = first; i < nexp; i++) {
		switch (exp[i].addr) {
		case 0x0084:
			exp[i].val = cfg[0];
			break;
		case 0x008a:
			exp[i].val = cfg[1];
			break;
		case 0x00ad:
			exp[i].val = cfg[2];
			break;
		case 0x00ae:
			exp[i].val = cfg[3];
			break;
		case 0x00af:
			exp[i].val = cfg[4];
			break;
		}
	}
}

/* The whole attach with PLCA off, unprotected, trim values 0. */
static void
exp_attach_default(void)
{
	exp_clear();
	exp_add(exp_reset, NWR(exp_reset));
	exp_an1760(cfg_zero);
	exp_add(exp_mac, NWR(exp_mac));
	exp_add(exp_plca_off, NWR(exp_plca_off));
	exp_add(exp_end, NWR(exp_end));
}

/* The log from entry from on equals the expected list. */
static bool
log_is(unsigned int from)
{
	unsigned int i, n;

	n = sim.nwlog - from;
	if (!T_EQ_U32(n, nexp)) {
		t_diag("log holds %u writes from %u, expected %u", n, from,
		    nexp);
	}
	for (i = 0; i < n && i < nexp && from + i < SIM_WLOG_LEN; i++) {
		const struct sim_wr *w = &sim.wlog[from + i];

		if (w->mms != exp[i].mms || w->addr != exp[i].addr ||
		    w->val != exp[i].val) {
			t_diag("write %u: got MMS%u 0x%04x = 0x%08x, "
			       "expected MMS%u 0x%04x = 0x%08x",
			    i, w->mms, w->addr, w->val, exp[i].mms, exp[i].addr,
			    exp[i].val);
			return (T_ASSERT(false));
		}
	}
	return (n == nexp);
}

static const struct lan865x_cfg cfg_default = {
	.mac = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 },
	.plca = { .id = 255, .count = 8, .burst = 0, .btmr = 128, .totmr = 32 },
};

static void
setup(void)
{
	sim_init(&sim);
	T_ASSERT(oa_tc6_init(&tc, &bus, &sim, NULL, NULL) == 0);
}

static int
attach(const struct lan865x_cfg *cfg)
{
	sim_wlog_clear(&sim);
	return (lan865x_attach(&chip, &tc, cfg));
}

/*
 * Attach to a LAN8651 B1: the exact writes of DS 4.1.2, AN1760 and the
 * MAC set-up, in order; the chip ends configured with the MAC off.
 */
static void
test_attach_b1(void)
{
	setup();
	sim_set_reset_time(&sim, 3000);
	T_ASSERT(attach(&cfg_default) == 0);
	exp_attach_default();
	log_is(0);
	T_EQ_U32(chip.devid, 0x00086512);
	T_EQ_U32(sim_peek(&sim, 0, 0x0004), 0x00009006);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
	T_EQ_U32(sim_peek(&sim, 1, 0x0000), 0);
	T_ASSERT(!sim_irq_asserted(&sim));
}

/* AN1760 covers B0 with the same writes. */
static void
test_attach_b0(void)
{
	setup();
	sim_set_devid(&sim, SIM_DEVID_LAN8651_B0);
	T_ASSERT(attach(&cfg_default) == 0);
	exp_attach_default();
	log_is(0);
	T_EQ_U32(chip.devid, 0x00086511);
}

/* The LAN8650 (DEVID model 0x8650, DS 11.6.6) is the same chip. */
static void
test_attach_lan8650(void)
{
	setup();
	sim_set_devid(&sim, 0x00086502);
	T_ASSERT(attach(&cfg_default) == 0);
	exp_attach_default();
	log_is(0);
}

/*
 * Another revision or model: ENODEV, and nothing written after RESETC,
 * since AN1760 has no configuration for it.
 */
static void
test_attach_unknown(void)
{
	static const uint32_t devids[] = { 0x00086510, 0x00086513, 0x00086702,
		0x00000000 };
	unsigned int i;

	for (i = 0; i < NWR(devids); i++) {
		setup();
		sim_set_devid(&sim, devids[i]);
		if (!T_ASSERT(attach(&cfg_default) == ENODEV))
			t_diag("DEVID 0x%08x", devids[i]);
		exp_clear();
		exp_add1(0, 0x0008, 0x00000040);
		log_is(0);
	}
}

/* Without a reset pin the chip is not touched. */
static void
test_attach_bad(void)
{
	static const struct oa_tc6_bus_ops nopin = { bus_xfer, bus_delay_us,
		NULL };
	struct lan865x_cfg c = cfg_default;

	sim_init(&sim);
	T_ASSERT(oa_tc6_init(&tc, &nopin, &sim, NULL, NULL) == 0);
	T_ASSERT(attach(&cfg_default) == EINVAL);
	T_EQ_U32(sim.nwlog, 0);

	setup();
	c.plca.id = 0;
	c.plca.count = 0;
	T_ASSERT(attach(&c) == EINVAL);
	T_EQ_U32(sim.nwlog, 0);
	T_ASSERT(lan865x_attach(&chip, NULL, &cfg_default) == EINVAL);
}

/*
 * The cfgparam formulas of AN1760 with the trim values signed 5-bit:
 * 0, +5, -3 (0x1D), -16 (0x10, the most negative), and bits above 4
 * ignored (0xE5 is +5; value2 0x1F is -1).
 */
static void
test_cfgparam(void)
{
	static const struct {
		uint16_t v1, v2;
		uint16_t cfg[5];
	} cases[] = {
		{ 0x00, 0x00, { 0x24e3, 0xa000, 0x0509, 0x090e, 0x1116 } },
		{ 0x05, 0x05, { 0x3933, 0xb400, 0x0a0e, 0x0e13, 0x161b } },
		{ 0x1d, 0x1d, { 0x18b3, 0x9400, 0x0206, 0x060b, 0x0e13 } },
		{ 0x10, 0x10, { 0xe7e3, 0x6000, 0x3539, 0x393e, 0x0106 } },
		{ 0xe5, 0x1f, { 0x3933, 0x9c00, 0x0a0e, 0x0e13, 0x161b } },
	};
	unsigned int i;

	for (i = 0; i < NWR(cases); i++) {
		setup();
		sim_set_trim(&sim, 0x04, cases[i].v1);
		sim_set_trim(&sim, 0x08, cases[i].v2);
		T_ASSERT(attach(&cfg_default) == 0);
		exp_clear();
		exp_add(exp_reset, NWR(exp_reset));
		exp_an1760(cases[i].cfg);
		exp_add(exp_mac, NWR(exp_mac));
		exp_add(exp_plca_off, NWR(exp_plca_off));
		exp_add(exp_end, NWR(exp_end));
		if (!log_is(0))
			t_diag("trim 0x%02x 0x%02x", cases[i].v1, cases[i].v2);
	}
}

/*
 * Protected mode: PROTE set with a read-modify-write of CONFIG0 (reset
 * 0x0006) before the configuration, and every write after it protected
 * (TC6 7.4.4). CDPE is unmasked; CONFIG0 ends as 0x9026.
 */
static void
test_protected(void)
{
	struct lan865x_cfg c = cfg_default;
	const struct sim_xfer_rec *r;
	unsigned int i;

	setup();
	c.protect = true;
	T_ASSERT(attach(&c) == 0);
	exp_clear();
	exp_add(exp_reset, 1);
	exp_add1(0, 0x0004, 0x00000026);
	exp_add(exp_reset + 1, NWR(exp_reset) - 1);
	exp_an1760(cfg_zero);
	exp_add(exp_mac, NWR(exp_mac));
	exp_add(exp_plca_off, NWR(exp_plca_off));
	exp_add1(0, 0x000c, 0x00000f80);
	exp_add1(0, 0x000d, 0x3fe00000);
	exp_add1(0, 0x0004, 0x00009026);
	log_is(0);
	T_EQ_U32(sim_peek(&sim, 0, 0x0004), 0x00009026);
	/* A protected single write: header, value, complement, one more. */
	r = sim_trace(&sim, 0);
	T_ASSERT(r != NULL && r->len == 16);

	/* Unprotected, the same write is 12 bytes. */
	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	r = sim_trace(&sim, 0);
	T_ASSERT(r != NULL && r->len == 12);
	for (i = 0; i < sim.nwlog; i++)
		if (sim.wlog[i].addr == 0x0004 && sim.wlog[i].mms == 0)
			T_EQ_U32(sim.wlog[i].val, 0x00009006);
}

/*
 * Station address: slot 1, bottom half first, then the top (DS 6.5.1.2),
 * including the example address of DS 6.5.1.2 (bytes 0x21 to 0xCB).
 */
static void
test_set_mac(void)
{
	static const uint8_t mac1[6] = { 0x02, 0, 0, 0, 0, 0x01 };
	static const uint8_t ds[6] = { 0x21, 0x43, 0x65, 0x87, 0xa9, 0xcb };
	unsigned int from;

	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	from = sim.nwlog;
	T_ASSERT(lan865x_set_mac(&chip, ds) == 0);
	T_ASSERT(lan865x_set_mac(&chip, mac1) == 0);
	exp_clear();
	exp_add1(1, 0x0022, 0x87654321);
	exp_add1(1, 0x0023, 0x0000cba9);
	exp_add1(1, 0x0022, 0x00000002);
	exp_add1(1, 0x0023, 0x00000100);
	log_is(from);
	T_EQ_U32(sim_peek(&sim, 1, 0x0022), 0x00000002);
	T_EQ_U32(sim_peek(&sim, 1, 0x0023), 0x00000100);
}

/* MAC transmit and receive on and off (DS 11.2.1). */
static void
test_enable(void)
{
	unsigned int from;

	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	from = sim.nwlog;
	T_ASSERT(lan865x_enable(&chip, true) == 0);
	T_EQ_U32(sim_peek(&sim, 1, 0x0000), 0x0000000c);
	T_ASSERT(lan865x_enable(&chip, false) == 0);
	T_EQ_U32(sim_peek(&sim, 1, 0x0000), 0);
	exp_clear();
	exp_add1(1, 0x0000, 0x0000000c);
	exp_add1(1, 0x0000, 0x00000000);
	log_is(from);
}

/*
 * Promiscuous mode is the copy-all-frames bit of MAC_NCFGR, changed only
 * with transmit and receive off (DS 6.5.1.1): off, the new MAC_NCFGR, on
 * again.
 */
static void
test_promisc(void)
{
	unsigned int from;

	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	T_ASSERT(lan865x_enable(&chip, true) == 0);
	from = sim.nwlog;
	T_ASSERT(lan865x_set_promisc(&chip, true) == 0);
	T_ASSERT(lan865x_set_promisc(&chip, false) == 0);
	exp_clear();
	exp_add1(1, 0x0000, 0x00000000);
	exp_add1(1, 0x0001, 0x00080050);
	exp_add1(1, 0x0000, 0x0000000c);
	exp_add1(1, 0x0000, 0x00000000);
	exp_add1(1, 0x0001, 0x00080040);
	exp_add1(1, 0x0000, 0x0000000c);
	log_is(from);

	/* With the MAC off, only MAC_NCFGR is written. */
	T_ASSERT(lan865x_enable(&chip, false) == 0);
	from = sim.nwlog;
	T_ASSERT(lan865x_set_promisc(&chip, true) == 0);
	exp_clear();
	exp_add1(1, 0x0001, 0x00080050);
	log_is(from);
}

/* The writes between the MAC set-up and the masks are the PLCA ones. */
static bool
plca_log_is(const struct wr *w, size_t n)
{
	unsigned int first;

	first = NWR(exp_reset) + NWR(exp_an) + NWR(exp_mac);
	exp_clear();
	exp_add(exp_reset, NWR(exp_reset));
	exp_an1760(cfg_zero);
	exp_add(exp_mac, NWR(exp_mac));
	exp_add(w, n);
	exp_add(exp_end, NWR(exp_end));
	if (!T_ASSERT(sim.nwlog >= first))
		return (false);
	return (log_is(0));
}

/* PLCA off: CSMA/CD with collision detection (AN1760 Table 4). */
static void
test_plca_off(void)
{
	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	plca_log_is(exp_plca_off, NWR(exp_plca_off));
	T_EQ_U32(sim_peek(&sim, 4, 0xca01), 0);
	T_EQ_U32(sim_peek(&sim, 4, 0x0087), 0x8083);
}

/* Coordinator, ID 0, 8 nodes; follower, ID 1 (AN1760 Table 3). */
static void
test_plca_on(void)
{
	struct lan865x_cfg c = cfg_default;
	struct lan865x_plca p;
	unsigned int ver;

	setup();
	c.plca.id = 0;
	T_ASSERT(attach(&c) == 0);
	plca_log_is(exp_plca_coord, NWR(exp_plca_coord));
	T_EQ_U32(sim_peek(&sim, 4, 0xca01), 0x8000);
	T_EQ_U32(sim_peek(&sim, 4, 0xca02), 0x0800);
	T_EQ_U32(sim_peek(&sim, 4, 0x0087), 0x0083);
	T_ASSERT(lan865x_plca_get(&tc, &p, &ver) == 0);
	T_EQ_U32(p.id, 0);
	T_EQ_U32(p.count, 8);
	T_EQ_U32(p.btmr, 128);
	T_EQ_U32(p.totmr, 32);
	T_EQ_U32(ver, 0x10); /* register map version 1.0, DS 11.5.57 */

	setup();
	c.plca.id = 1;
	T_ASSERT(attach(&c) == 0);
	plca_log_is(exp_plca_follower, NWR(exp_plca_follower));
	T_ASSERT(lan865x_plca_get(&tc, &p, &ver) == 0);
	T_EQ_U32(p.id, 1);
	T_EQ_U32(p.count, 0);
}

/*
 * Changing PLCA at run time: on to off goes back to CSMA/CD with
 * collision detection first (AN1760 Table 4); a coordinator needs a
 * node count.
 */
static void
test_set_plca(void)
{
	struct lan865x_plca p = cfg_default.plca;
	struct lan865x_plca bad = cfg_default.plca;
	unsigned int from;

	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	p.id = 3;
	p.burst = 2;
	p.btmr = 40;
	p.totmr = 24;
	from = sim.nwlog;
	T_ASSERT(lan865x_set_plca(&chip, &p) == 0);
	p.id = 255;
	T_ASSERT(lan865x_set_plca(&chip, &p) == 0);
	exp_clear();
	exp_add1(4, 0xca01, 0x0000);
	exp_add1(4, 0xca02, 0x0003);
	exp_add1(4, 0xca05, 0x0228);
	exp_add1(4, 0xca04, 0x0018);
	exp_add1(4, 0xca01, 0x8000);
	exp_add1(4, 0x0087, 0x0083);
	exp_add1(4, 0x0087, 0x8083);
	exp_add1(4, 0xca01, 0x0000);
	log_is(from);

	bad.id = 0;
	bad.count = 0;
	from = sim.nwlog;
	T_ASSERT(lan865x_set_plca(&chip, &bad) == EINVAL);
	T_ASSERT(lan865x_plca_config(&tc, &bad) == EINVAL);
	T_EQ_U32(sim.nwlog, from);
}

/* Without PLCA the link is up once the chip is configured (SYNC). */
static void
test_link_csma(void)
{
	bool up;

	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	T_ASSERT(lan865x_link_up(&chip, &up) == 0);
	T_ASSERT(up);
	sim_fault_reset(&sim);
	T_ASSERT(lan865x_link_up(&chip, &up) == 0);
	T_ASSERT(!up);
}

/*
 * With PLCA the link follows PLCA_STS.PST (DS 11.5.60), and collision
 * detection is on while the chip falls back to CSMA/CD and off while
 * PLCA runs (AN1760 "Managing Collision Detection").
 */
static void
test_link_plca(void)
{
	struct lan865x_cfg c = cfg_default;
	struct lan865x_counters cnt;
	unsigned int from;
	bool up;

	setup();
	c.plca.id = 1;
	T_ASSERT(attach(&c) == 0);
	from = sim.nwlog;
	T_ASSERT(lan865x_link_up(&chip, &up) == 0);
	T_ASSERT(!up);
	T_EQ_U32(sim_peek(&sim, 4, 0x0087), 0x8083);
	T_ASSERT(lan865x_link_up(&chip, &up) == 0);
	T_ASSERT(!up);

	sim_poke(&sim, 4, 0xca03, 0x8000);
	T_ASSERT(lan865x_link_up(&chip, &up) == 0);
	T_ASSERT(up);
	T_EQ_U32(sim_peek(&sim, 4, 0x0087), 0x0083);
	T_ASSERT(lan865x_link_up(&chip, &up) == 0);
	T_ASSERT(up);

	sim_poke(&sim, 4, 0xca03, 0);
	T_ASSERT(lan865x_link_up(&chip, &up) == 0);
	T_ASSERT(!up);
	T_EQ_U32(sim_peek(&sim, 4, 0x0087), 0x8083);

	exp_clear();
	exp_add1(4, 0x0087, 0x8083);
	exp_add1(4, 0x0087, 0x0083);
	exp_add1(4, 0x0087, 0x8083);
	log_is(from);
	lan865x_get_counters(&chip, &cnt);
	T_EQ_U32(cnt.plca_cd, 3);
}

/*
 * EXST: OA_STATUS0 and OA_STATUS1 written back with the bits that were
 * set, which clears them (W1C, DS 11.1.6, 11.1.7), and counted.
 */
static void
test_exst(void)
{
	struct lan865x_counters cnt;
	unsigned int from;
	bool reinit;

	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	sim_poke(&sim, 0, 0x0008, 0x0000000a); /* TXBOE, RXBOE */
	from = sim.nwlog;
	T_ASSERT(lan865x_handle_exst(&chip, &reinit) == 0);
	T_ASSERT(!reinit);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
	exp_clear();
	exp_add1(0, 0x0008, 0x0000000a);
	exp_add1(0, 0x0009, 0x00000000);
	log_is(from);
	lan865x_get_counters(&chip, &cnt);
	T_EQ_U32(cnt.txboe, 1);
	T_EQ_U32(cnt.rxboe, 1);
	T_EQ_U32(cnt.txpe + cnt.lofe + cnt.hdre + cnt.resets + cnt.fatal, 0);

	/* Nothing set: nothing written. */
	from = sim.nwlog;
	T_ASSERT(lan865x_handle_exst(&chip, &reinit) == 0);
	T_EQ_U32(sim.nwlog, from);

	/* UV18 is counted; an internal FSM error needs a reset (DS 11.1.7). */
	sim_poke(&sim, 0, 0x0009, 0x00080000);
	T_ASSERT(lan865x_handle_exst(&chip, &reinit) == 0);
	T_ASSERT(!reinit);
	sim_poke(&sim, 0, 0x0009, 0x00020000);
	T_ASSERT(lan865x_handle_exst(&chip, &reinit) == 0);
	T_ASSERT(reinit);
	T_EQ_U32(sim_peek(&sim, 0, 0x0009), 0);
	lan865x_get_counters(&chip, &cnt);
	T_EQ_U32(cnt.uv18, 1);
	T_EQ_U32(cnt.fatal, 1);

	/*
	 * A transmit buffer underflow needs a reset too: without cut-through
	 * it means the chip's transmit path is broken.
	 */
	sim_poke(&sim, 0, 0x0008, 0x00000004); /* TXBUE */
	T_ASSERT(lan865x_handle_exst(&chip, &reinit) == 0);
	T_ASSERT(reinit);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
	lan865x_get_counters(&chip, &cnt);
	T_EQ_U32(cnt.txbue, 1);
	T_EQ_U32(cnt.fatal, 1);
}

/* The chip reset itself: RESETC asks for a re-initialisation. */
static void
test_exst_resetc(void)
{
	struct lan865x_counters cnt;
	bool reinit;

	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	sim_fault_reset(&sim);
	T_ASSERT(sim_irq_asserted(&sim));
	T_ASSERT(lan865x_handle_exst(&chip, &reinit) == 0);
	T_ASSERT(reinit);
	lan865x_get_counters(&chip, &cnt);
	T_EQ_U32(cnt.resets, 1);
}

/*
 * After a spontaneous reset, lan865x_reinit() brings back everything set
 * since attach: the station address, promiscuous mode, PLCA, the MAC on,
 * and SYNC.
 */
static void
test_reinit(void)
{
	static const uint8_t mac5[6] = { 0x02, 0, 0, 0, 0, 0x05 };
	struct lan865x_plca p = cfg_default.plca;
	unsigned int from;

	setup();
	T_ASSERT(attach(&cfg_default) == 0);
	T_ASSERT(lan865x_set_mac(&chip, mac5) == 0);
	T_ASSERT(lan865x_set_promisc(&chip, true) == 0);
	p.id = 0;
	T_ASSERT(lan865x_set_plca(&chip, &p) == 0);
	T_ASSERT(lan865x_enable(&chip, true) == 0);

	sim_fault_reset(&sim);
	T_EQ_U32(sim_peek(&sim, 0, 0x0004), 0x00000006);
	from = sim.nwlog;
	T_ASSERT(lan865x_reinit(&chip) == 0);
	T_ASSERT(sim.nwlog > from);
	T_EQ_U32(sim_peek(&sim, 0, 0x0004), 0x00009006);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
	T_EQ_U32(sim_peek(&sim, 1, 0x0000), 0x0000000c);
	T_EQ_U32(sim_peek(&sim, 1, 0x0001), 0x00080050);
	T_EQ_U32(sim_peek(&sim, 1, 0x0022), 0x00000002);
	T_EQ_U32(sim_peek(&sim, 1, 0x0023), 0x00000500);
	T_EQ_U32(sim_peek(&sim, 4, 0xca01), 0x8000);
	T_EQ_U32(sim_peek(&sim, 4, 0xca02), 0x0800);
	T_EQ_U32(sim_peek(&sim, 4, 0x0087), 0x0083);
	T_EQ_U32(sim_peek(&sim, 1, 0x0077), 0x00000028);
	/* The last write turns the MAC on, after SYNC (DS 6.5.1.4). */
	T_EQ_U32(sim.wlog[sim.nwlog - 1].addr, 0x0000);
	T_EQ_U32(sim.wlog[sim.nwlog - 1].mms, 1);
	T_EQ_U32(sim.wlog[sim.nwlog - 1].val, 0x0000000c);
}

/* A node: a core and the chip layer on a simulator of its own. */
struct node {
	struct macphy_sim sim;
	struct oa_tc6 tc;
	struct lan865x chip;
	uint8_t got[OA_TC6_RX_FRAME_MAX];
	size_t got_len;
	unsigned int ngot;
	unsigned int ndone;
};

static struct node na, nb;

static int
node_xfer(void *arg, const uint8_t *tx, uint8_t *rx, size_t len)
{
	return (sim_xfer(&((struct node *)arg)->sim, tx, rx, len));
}

static void
node_delay_us(void *arg, uint32_t us)
{
	sim_delay_us(&((struct node *)arg)->sim, us);
}

static int
node_reset_pin(void *arg, bool assert)
{
	sim_reset_pin(&((struct node *)arg)->sim, assert);
	return (0);
}

static const struct oa_tc6_bus_ops node_bus = {
	.xfer = node_xfer,
	.delay_us = node_delay_us,
	.reset_pin = node_reset_pin,
};

static void
node_rx(void *arg, const uint8_t *buf, size_t len)
{
	struct node *n = arg;

	if (len <= sizeof(n->got)) {
		memcpy(n->got, buf, len);
		n->got_len = len;
	}
	n->ngot++;
}

static void
node_tx_done(void *arg, int error)
{
	struct node *n = arg;

	if (error == 0)
		n->ndone++;
}

static const struct oa_tc6_frame_ops node_frames = {
	.rx_frame = node_rx,
	.tx_done = node_tx_done,
};

static void
node_up(struct node *n, const struct lan865x_cfg *cfg)
{
	sim_init(&n->sim);
	T_ASSERT(oa_tc6_init(&n->tc, &node_bus, n, &node_frames, n) == 0);
	T_ASSERT(lan865x_attach(&n->chip, &n->tc, cfg) == 0);
	T_ASSERT(lan865x_enable(&n->chip, true) == 0);
}

/* Services both nodes until neither has anything to do. */
static void
nodes_run(void)
{
	struct oa_tc6_status sa, sb;
	int i;

	for (i = 0; i < 50; i++) {
		T_ASSERT(oa_tc6_service(&na.tc, OA_TC6_MAX_BURST, &sa) == 0);
		T_ASSERT(oa_tc6_service(&nb.tc, OA_TC6_MAX_BURST, &sb) == 0);
		if (!oa_tc6_tx_pending(&na.tc) && !oa_tc6_tx_pending(&nb.tc) &&
		    sa.rca == 0 && sb.rca == 0 && !sim_irq_asserted(&na.sim) &&
		    !sim_irq_asserted(&nb.sim))
			return;
	}
	T_ASSERT(false);
}

/* A frame from one node's MAC to the other's, EtherType 0x88B5. */
static size_t
node_frame(uint8_t *b, const uint8_t *dst, const uint8_t *src, size_t len)
{
	size_t i;

	memcpy(b, dst, 6);
	memcpy(b + 6, src, 6);
	b[12] = 0x88;
	b[13] = 0xb5;
	for (i = 14; i < len; i++)
		b[i] = (uint8_t)(i * 3 + src[5]);
	return (len);
}

/*
 * Two nodes, each attached with the chip layer, one the PLCA coordinator
 * and the other a follower, wired together: frames pass both ways, and
 * only to the address in the receiver's filter.
 */
static void
test_two_nodes(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	static const uint8_t other[6] = { 0x02, 0, 0, 0, 0, 0x09 };
	struct lan865x_cfg ca = cfg_default, cb = cfg_default;
	size_t n;

	ca.plca.id = 0;
	cb.mac[5] = 0x02;
	cb.plca.id = 1;
	node_up(&na, &ca);
	node_up(&nb, &cb);
	sim_link(&na.sim, &nb.sim);
	nodes_run();

	n = node_frame(f, cb.mac, ca.mac, 1514);
	T_ASSERT(oa_tc6_tx_frame(&na.tc, f, n) == 0);
	nodes_run();
	T_EQ_U32(nb.ngot, 1);
	T_EQ_U32(nb.got_len, n);
	T_EQ_BYTES(nb.got, f, n);
	T_EQ_U32(na.ndone, 1);

	n = node_frame(f, ca.mac, cb.mac, 100);
	T_ASSERT(oa_tc6_tx_frame(&nb.tc, f, n) == 0);
	nodes_run();
	T_EQ_U32(na.ngot, 1);
	T_EQ_U32(na.got_len, n);
	T_EQ_BYTES(na.got, f, n);

	/* Not for B: its filter drops it. */
	n = node_frame(f, other, ca.mac, 60);
	T_ASSERT(oa_tc6_tx_frame(&na.tc, f, n) == 0);
	nodes_run();
	T_EQ_U32(nb.ngot, 1);
	T_EQ_U32(na.ndone, 2);
}

static const struct t_case cases[] = {
	T_CASE(test_attach_b1),
	T_CASE(test_attach_b0),
	T_CASE(test_attach_lan8650),
	T_CASE(test_attach_unknown),
	T_CASE(test_attach_bad),
	T_CASE(test_cfgparam),
	T_CASE(test_protected),
	T_CASE(test_set_mac),
	T_CASE(test_enable),
	T_CASE(test_promisc),
	T_CASE(test_plca_off),
	T_CASE(test_plca_on),
	T_CASE(test_set_plca),
	T_CASE(test_link_csma),
	T_CASE(test_link_plca),
	T_CASE(test_exst),
	T_CASE(test_exst_resetc),
	T_CASE(test_reinit),
	T_CASE(test_two_nodes),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
