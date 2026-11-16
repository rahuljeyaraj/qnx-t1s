/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests for the TC6 core's control transactions, run against the
 * simulated MAC-PHY. Expected header words were computed from TC6 7.4.1
 * and 8.5.2 separately from the code under test; expected register
 * values come from the LAN8650/1 data sheet.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "macphy_sim.h"
#include "oa_tc6.h"
#include "t.h"

static struct macphy_sim sim;
static struct oa_tc6 tc;
static int bus_fail; /* errno the next transfers return, if not 0 */

static int
bus_xfer(void *arg, const uint8_t *tx, uint8_t *rx, size_t len)
{
	if (bus_fail != 0)
		return (bus_fail);
	return (sim_xfer(arg, tx, rx, len));
}

static void
bus_delay_us(void *arg, uint32_t us)
{
	sim_delay_us(arg, us);
}

/* When RESET_N was last asserted and released, in simulated time. */
static uint64_t pin_on_us, pin_off_us;
static int pin_fail; /* errno reset_pin returns, if not 0 */

static int
bus_reset_pin(void *arg, bool assert)
{
	if (pin_fail != 0)
		return (pin_fail);
	sim_reset_pin(arg, assert);
	if (assert)
		pin_on_us = sim.now_us;
	else
		pin_off_us = sim.now_us;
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

/* Register access needs no frame ops. */
static void
setup(void)
{
	bus_fail = 0;
	pin_fail = 0;
	sim_init(&sim);
	T_ASSERT(oa_tc6_init(&tc, &bus, &sim, NULL, NULL) == 0);
}

static uint32_t
be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	    (uint32_t)p[2] << 8 | p[3]);
}

/* The header word and the length of the last transfer. */
static uint32_t
last_hdr(void)
{
	const struct sim_xfer_rec *r;

	r = sim_trace(&sim, 0);
	return (r == NULL ? 0 : be32(r->mosi));
}

static size_t
last_len(void)
{
	const struct sim_xfer_rec *r;

	r = sim_trace(&sim, 0);
	return (r == NULL ? 0 : r->len);
}

static struct oa_tc6_counters
counters(void)
{
	struct oa_tc6_counters c;

	oa_tc6_get_counters(&tc, &c);
	return (c);
}

/* Shorthand for registers that have no name in oa_tc6_reg.h. */
#define MMS1(a)	 OA_TC6_REGID(1, (a))
#define MMS4(a)	 OA_TC6_REGID(4, (a))
#define MMS10(a) OA_TC6_REGID(10, (a))

struct golden {
	const char *name;
	bool write;
	uint32_t regid;
	uint32_t hdr;
};

/*
 * Every single-register access the driver makes: the core itself, and
 * the LAN8650/1 setup (reset, identification, AN1760 configuration, MAC,
 * PLCA, interrupt masks).
 */
static const struct golden golden[] = {
	{ "read IDVER", false, OA_TC6_IDVER, 0x00000001 },
	{ "read PHYID", false, OA_TC6_PHYID, 0x00000100 },
	{ "read STDCAP", false, OA_TC6_STDCAP, 0x00000200 },
	{ "write RESET", true, OA_TC6_RESET, 0x20000300 },
	{ "read RESET", false, OA_TC6_RESET, 0x00000301 },
	{ "read CONFIG0", false, OA_TC6_CONFIG0, 0x00000400 },
	{ "write CONFIG0", true, OA_TC6_CONFIG0, 0x20000401 },
	{ "read STATUS0", false, OA_TC6_STATUS0, 0x00000800 },
	{ "write STATUS0", true, OA_TC6_STATUS0, 0x20000801 },
	{ "read STATUS1", false, OA_TC6_STATUS1, 0x00000901 },
	{ "write STATUS1", true, OA_TC6_STATUS1, 0x20000900 },
	{ "read BUFSTS", false, OA_TC6_BUFSTS, 0x00000b00 },
	{ "read IMASK0", false, OA_TC6_IMASK0, 0x00000c01 },
	{ "write IMASK0", true, OA_TC6_IMASK0, 0x20000c00 },
	{ "read IMASK1", false, OA_TC6_IMASK1, 0x00000d00 },
	{ "write IMASK1", true, OA_TC6_IMASK1, 0x20000d01 },
	{ "read MAC_NCR", false, MMS1(0x0000), 0x01000000 },
	{ "write MAC_NCR", true, MMS1(0x0000), 0x21000001 },
	{ "read MAC_NCFGR", false, MMS1(0x0001), 0x01000101 },
	{ "write MAC_NCFGR", true, MMS1(0x0001), 0x21000100 },
	{ "write MAC_HRB", true, MMS1(0x0020), 0x21002000 },
	{ "write MAC_HRT", true, MMS1(0x0021), 0x21002101 },
	{ "write MAC_SAB1", true, MMS1(0x0022), 0x21002201 },
	{ "write MAC_SAT1", true, MMS1(0x0023), 0x21002300 },
	{ "write MMS1 0x0077", true, MMS1(0x0077), 0x21007701 },
	{ "read CDCTL0", false, MMS4(0x0087), 0x04008700 },
	{ "write CDCTL0", true, MMS4(0x0087), 0x24008701 },
	{ "write MMS4 0x00D8", true, MMS4(0x00d8), 0x2400d801 },
	{ "write MMS4 0x00DA", true, MMS4(0x00da), 0x2400da00 },
	{ "read MMS4 0x00D9", false, MMS4(0x00d9), 0x0400d901 },
	{ "read MIDVER", false, MMS4(0xca00), 0x04ca0000 },
	{ "write PLCA_CTRL0", true, MMS4(0xca01), 0x24ca0100 },
	{ "write PLCA_CTRL1", true, MMS4(0xca02), 0x24ca0200 },
	{ "read PLCA_STS", false, MMS4(0xca03), 0x04ca0300 },
	{ "write PLCA_TOTMR", true, MMS4(0xca04), 0x24ca0400 },
	{ "write PLCA_BURST", true, MMS4(0xca05), 0x24ca0501 },
	{ "read DEVID", false, MMS10(0x0094), 0x0a009400 },
	/* AN1760 configuration table, in the order it is written. */
	{ "write MMS4 0x00D0", true, MMS4(0x00d0), 0x2400d000 },
	{ "write MMS4 0x00E0", true, MMS4(0x00e0), 0x2400e000 },
	{ "write MMS4 0x0084", true, MMS4(0x0084), 0x24008401 },
	{ "write MMS4 0x008A", true, MMS4(0x008a), 0x24008a00 },
	{ "write MMS4 0x00E9", true, MMS4(0x00e9), 0x2400e900 },
	{ "write MMS4 0x00F5", true, MMS4(0x00f5), 0x2400f501 },
	{ "write MMS4 0x00F4", true, MMS4(0x00f4), 0x2400f400 },
	{ "write MMS4 0x00F8", true, MMS4(0x00f8), 0x2400f800 },
	{ "write MMS4 0x00F9", true, MMS4(0x00f9), 0x2400f901 },
	{ "write MMS4 0x0081", true, MMS4(0x0081), 0x24008101 },
	{ "write MMS4 0x0091", true, MMS4(0x0091), 0x24009100 },
	{ "write MMS4 0x0043", true, MMS4(0x0043), 0x24004300 },
	{ "write MMS4 0x0044", true, MMS4(0x0044), 0x24004401 },
	{ "write MMS4 0x0045", true, MMS4(0x0045), 0x24004500 },
	{ "write MMS4 0x0053", true, MMS4(0x0053), 0x24005301 },
	{ "write MMS4 0x0054", true, MMS4(0x0054), 0x24005400 },
	{ "write MMS4 0x0055", true, MMS4(0x0055), 0x24005501 },
	{ "write MMS4 0x0040", true, MMS4(0x0040), 0x24004000 },
	{ "write MMS4 0x0050", true, MMS4(0x0050), 0x24005001 },
	{ "write MMS4 0x00AD", true, MMS4(0x00ad), 0x2400ad00 },
	{ "write MMS4 0x00AE", true, MMS4(0x00ae), 0x2400ae00 },
	{ "write MMS4 0x00AF", true, MMS4(0x00af), 0x2400af01 },
	{ "write MMS4 0x00B0", true, MMS4(0x00b0), 0x2400b000 },
	{ "write MMS4 0x00B1", true, MMS4(0x00b1), 0x2400b101 },
	{ "write MMS4 0x00B2", true, MMS4(0x00b2), 0x2400b201 },
	{ "write MMS4 0x00B3", true, MMS4(0x00b3), 0x2400b300 },
	{ "write MMS4 0x00B4", true, MMS4(0x00b4), 0x2400b401 },
	{ "write MMS4 0x00B5", true, MMS4(0x00b5), 0x2400b500 },
	{ "write MMS4 0x00B6", true, MMS4(0x00b6), 0x2400b600 },
	{ "write MMS4 0x00B7", true, MMS4(0x00b7), 0x2400b701 },
	{ "write MMS4 0x00B8", true, MMS4(0x00b8), 0x2400b801 },
	{ "write MMS4 0x00B9", true, MMS4(0x00b9), 0x2400b900 },
	{ "write MMS4 0x00BA", true, MMS4(0x00ba), 0x2400ba00 },
	{ "write MMS4 0x00BB", true, MMS4(0x00bb), 0x2400bb01 },
};

static void
test_golden_headers(void)
{
	uint32_t v;
	size_t i;
	int error;

	setup();
	for (i = 0; i < sizeof(golden) / sizeof(golden[0]); i++) {
		if (golden[i].write)
			error = oa_tc6_write(&tc, golden[i].regid, 0);
		else
			error = oa_tc6_read(&tc, golden[i].regid, &v);
		if (!T_ASSERT(error == 0) ||
		    !T_EQ_U32(last_hdr(), golden[i].hdr) ||
		    !T_ASSERT(last_len() == 12))
			t_diag("%s", golden[i].name);
	}
}

/* Headers of multi-register commands: LEN = count - 1 (TC6 7.4.1). */
static void
test_golden_headers_n(void)
{
	uint32_t v[128];

	setup();
	memset(v, 0, sizeof(v));
	T_ASSERT(oa_tc6_read_n(&tc, OA_TC6_IDVER, v, 4) == 0);
	T_EQ_U32(last_hdr(), 0x00000007);
	T_ASSERT(oa_tc6_read_n(&tc, OA_TC6_IDVER, v, 128) == 0);
	T_EQ_U32(last_hdr(), 0x000000fe);
	T_ASSERT(oa_tc6_write_n(&tc, MMS1(0x0020), v, 128) == 0);
	T_EQ_U32(last_hdr(), 0x210020ff);
	T_ASSERT(oa_tc6_read_n(&tc, MMS1(0x0022), v, 8) == 0);
	T_EQ_U32(last_hdr(), 0x0100220f);
	T_ASSERT(oa_tc6_write_n(&tc, MMS1(0x0022), v, 8) == 0);
	T_EQ_U32(last_hdr(), 0x2100220e);
	T_ASSERT(oa_tc6_write_n(&tc, MMS4(0x00d0), v, 3) == 0);
	T_EQ_U32(last_hdr(), 0x2400d005);
}

/* Identification values from the data sheet (11.1.1, 11.1.2, 11.6.6). */
static void
test_read_ids(void)
{
	const uint8_t mosi[] = { 0x00, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0,
		0 };
	const struct sim_xfer_rec *r;
	uint32_t v;

	setup();
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == 0);
	T_EQ_U32(v, 0x00000011);
	r = sim_trace(&sim, 0);
	if (T_ASSERT(r != NULL && r->len == sizeof(mosi)))
		T_EQ_BYTES(r->mosi, mosi, sizeof(mosi));
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_PHYID, &v) == 0);
	T_EQ_U32(v, 0x0007c1b3);
	T_ASSERT(oa_tc6_read(&tc, MMS10(0x0094), &v) == 0);
	T_EQ_U32(v, 0x00086512);
}

static void
test_write_read_back(void)
{
	const uint8_t mosi[] = { 0x20, 0x00, 0x04, 0x01, 0x00, 0x00, 0x90, 0x06,
		0, 0, 0, 0 };
	const struct sim_xfer_rec *r;
	uint32_t v;

	setup();
	T_ASSERT(oa_tc6_write(&tc, OA_TC6_CONFIG0, 0x00009006) == 0);
	r = sim_trace(&sim, 0);
	if (T_ASSERT(r != NULL && r->len == sizeof(mosi)))
		T_EQ_BYTES(r->mosi, mosi, sizeof(mosi));
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_CONFIG0, &v) == 0);
	T_EQ_U32(v, 0x00009006);
	T_ASSERT(oa_tc6_write(&tc, MMS1(0x0020), 0xa5a55a5a) == 0);
	T_ASSERT(oa_tc6_read(&tc, MMS1(0x0020), &v) == 0);
	T_EQ_U32(v, 0xa5a55a5a);
}

/* Read-only registers ignore writes; the echo still matches (TC6 7.4.3). */
static void
test_read_only(void)
{
	uint32_t v;

	setup();
	T_ASSERT(oa_tc6_write(&tc, OA_TC6_IDVER, 0) == 0);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == 0);
	T_EQ_U32(v, 0x00000011);
}

/* STATUS0 bits clear when 1 is written to them (TC6 9.2.8). */
static void
test_w1c(void)
{
	uint32_t v;

	setup();
	sim_poke(&sim, 0, 0x0008,
	    OA_TC6_STATUS0_RESETC | OA_TC6_STATUS0_LOFE | OA_TC6_STATUS0_TXPE);
	T_ASSERT(oa_tc6_write(&tc, OA_TC6_STATUS0, OA_TC6_STATUS0_RESETC) == 0);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_STATUS0, &v) == 0);
	T_EQ_U32(v, OA_TC6_STATUS0_LOFE | OA_TC6_STATUS0_TXPE);
}

static void
test_rmw(void)
{
	uint32_t v;

	setup();
	/* CDCTL0 resets to 0x8083 (DS 11.5.51); clear CDEN, set bit 2. */
	T_ASSERT(oa_tc6_rmw(&tc, MMS4(0x0087), 0x8000, 0x0004) == 0);
	T_ASSERT(oa_tc6_read(&tc, MMS4(0x0087), &v) == 0);
	T_EQ_U32(v, 0x00000087);
}

/*
 * SWRESET: defaults back, SYNC = 0, RESETC seen and cleared. The core
 * must wait between polls: here the reset takes 2.5 ms of simulated
 * time, which only passes in the core's delays.
 */
static void
test_sw_reset(void)
{
	uint32_t v;

	setup();
	sim_set_reset_time(&sim, 2500);
	T_ASSERT(oa_tc6_write(&tc, OA_TC6_CONFIG0, 0x00009006) == 0);
	T_ASSERT(oa_tc6_write(&tc, OA_TC6_STATUS0, OA_TC6_STATUS0_RESETC) == 0);
	T_ASSERT(oa_tc6_set_protected(&tc, true) == 0);
	T_ASSERT(oa_tc6_sw_reset(&tc) == 0);
	T_ASSERT(sim.now_us >= 2500);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
	/* Protection is off again: a plain 12-byte read works. */
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_CONFIG0, &v) == 0);
	T_EQ_U32(v, 0x00000006);
	T_ASSERT(last_len() == 12);
}

/* A reset that never ends is reported, not waited for forever. */
static void
test_sw_reset_timeout(void)
{
	setup();
	sim_set_reset_time(&sim, 1000000);
	T_ASSERT(oa_tc6_sw_reset(&tc) == ETIMEDOUT);
}

/*
 * Reset through RESET_N: held for at least the time asked, then the
 * same end as a software reset (TC6 9.2.4, 9.2.8.8): every register at
 * its default, RESETC cleared, protection off.
 */
static void
test_pin_reset(void)
{
	uint32_t v;

	setup();
	sim_set_reset_time(&sim, 2500);
	T_ASSERT(oa_tc6_write(&tc, OA_TC6_CONFIG0, 0x00009006) == 0);
	T_ASSERT(oa_tc6_write(&tc, OA_TC6_STATUS0, OA_TC6_STATUS0_RESETC) == 0);
	T_ASSERT(oa_tc6_set_protected(&tc, true) == 0);
	T_ASSERT(oa_tc6_pin_reset(&tc, 10) == 0);
	T_ASSERT(pin_off_us >= pin_on_us + 10);
	T_ASSERT(sim.now_us >= pin_off_us + 2500);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_CONFIG0, &v) == 0);
	T_EQ_U32(v, 0x00000006);
	T_ASSERT(last_len() == 12);
}

/* No reset pin, a failing pin, a chip that never comes back. */
static void
test_pin_reset_bad(void)
{
	static const struct oa_tc6_bus_ops nopin = { bus_xfer, bus_delay_us,
		NULL };

	T_ASSERT(oa_tc6_init(&tc, &nopin, &sim, NULL, NULL) == 0);
	T_ASSERT(oa_tc6_pin_reset(&tc, 10) == EINVAL);
	setup();
	pin_fail = ENXIO;
	T_ASSERT(oa_tc6_pin_reset(&tc, 10) == ENXIO);
	pin_fail = 0;
	sim_set_reset_time(&sim, 1000000);
	T_ASSERT(oa_tc6_pin_reset(&tc, 10) == ETIMEDOUT);
}

/*
 * read_n and write_n with LEN 0, 1, 3 and 127: MAC registers from
 * MAC_HRB on (DS 11.2.3-11.2.12); addresses past MAC_SAT4 are not
 * implemented and read 0, except MAC_TI at 0x0077 (DS 11.2.24).
 */
static void
test_n(void)
{
	static const unsigned int ns[] = { 1, 2, 4, 128 };
	uint32_t w[128], r[128], want;
	unsigned int i, k, n;

	for (k = 0; k < sizeof(ns) / sizeof(ns[0]); k++) {
		n = ns[k];
		setup();
		for (i = 0; i < n; i++)
			w[i] = 0x01010101u * (i + 1);
		T_ASSERT(oa_tc6_write_n(&tc, MMS1(0x0020), w, n) == 0);
		T_ASSERT(last_len() == 4 * (n + 2));
		memset(r, 0xee, sizeof(r));
		T_ASSERT(oa_tc6_read_n(&tc, MMS1(0x0020), r, n) == 0);
		T_ASSERT(last_len() == 4 * (n + 2));
		for (i = 0; i < n; i++) {
			if (i == 0x0077 - 0x0020)
				want = w[i] & 0x00ffffff; /* MAC_TI */
			else if (i >= 10)
				want = 0;
			else if (i % 2 == 1 && i >= 3)
				want = w[i] & 0x0001ffff; /* MAC_SATn */
			else
				want = w[i];
			if (!T_EQ_U32(r[i], want))
				t_diag("n %u, register %u", n, i);
		}
	}
}

static void
test_n_bad(void)
{
	uint32_t v[129];

	setup();
	memset(v, 0, sizeof(v));
	T_ASSERT(oa_tc6_read_n(&tc, OA_TC6_IDVER, v, 0) == EINVAL);
	T_ASSERT(oa_tc6_read_n(&tc, OA_TC6_IDVER, v, 129) == EINVAL);
	T_ASSERT(oa_tc6_write_n(&tc, OA_TC6_IDVER, v, 129) == EINVAL);
	T_ASSERT(oa_tc6_read_n(&tc, OA_TC6_IDVER, NULL, 1) == EINVAL);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_REGID(16, 0), v) == EINVAL);
	T_ASSERT(sim.nxfers == 0);
}

/*
 * Protected mode: every data word followed by its complement, so
 * transfers grow to 4 * (2n + 2) bytes (TC6 7.4.4).
 */
static void
test_protected(void)
{
	uint32_t w[4] = { 1, 2, 3, 4 }, r[128], v;

	setup();
	T_ASSERT(oa_tc6_set_protected(&tc, true) == 0);
	/* The write that sets PROTE is itself unprotected (DS 11.1.5). */
	T_ASSERT(last_len() == 12);
	T_EQ_U32(sim_peek(&sim, 0, 0x0004), 0x00000026);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == 0);
	T_EQ_U32(v, 0x00000011);
	T_ASSERT(last_len() == 16);
	T_ASSERT(oa_tc6_write_n(&tc, MMS1(0x0020), w, 4) == 0);
	T_ASSERT(last_len() == 40);
	T_EQ_U32(sim_peek(&sim, 1, 0x0023), 4);
	T_ASSERT(oa_tc6_read_n(&tc, OA_TC6_IDVER, r, 128) == 0);
	T_ASSERT(last_len() == 1032);
	T_EQ_U32(r[1], 0x0007c1b3);
	T_ASSERT(oa_tc6_set_protected(&tc, false) == 0);
	T_ASSERT(last_len() == 16);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == 0);
	T_ASSERT(last_len() == 12);
}

/*
 * A bit flipped on MISO: unprotected, a read cannot tell; protected,
 * value and complement disagree and the read fails.
 */
static void
test_protected_flip(void)
{
	uint32_t v;

	setup();
	/* Byte 11 is the low byte of the value word. */
	sim_fault_miso_flip(&sim, 11, 0x01);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == 0);
	T_EQ_U32(v, 0x00000010);

	T_ASSERT(oa_tc6_set_protected(&tc, true) == 0);
	v = 0x12345678;
	sim_fault_miso_flip(&sim, 11, 0x01);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == EIO);
	T_EQ_U32(v, 0x12345678);
	/* Byte 15 is the low byte of the complement. */
	sim_fault_miso_flip(&sim, 15, 0x01);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == EIO);
	T_EQ_U32(counters().ctrl_prot_err, 2);

	/* A bit flipped on its way to the chip: CDPE, no write, EIO. */
	sim_fault_mosi_flip(&sim, 7, 0x01);
	T_ASSERT(oa_tc6_write(&tc, MMS1(0x0020), 0x0000ffff) == EIO);
	T_EQ_U32(sim_peek(&sim, 1, 0x0020), 0);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008) & OA_TC6_STATUS0_CDPE,
	    OA_TC6_STATUS0_CDPE);
}

/* The chip reports a bad header: retry once (TC6 7.5.1). */
static void
test_hdr_bad(void)
{
	uint32_t n0, v;

	setup();
	n0 = sim.nxfers;
	sim_fault_hdr_bad(&sim, 1);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == 0);
	T_EQ_U32(v, 0x00000011);
	T_EQ_U32(sim.nxfers - n0, 2);
	T_EQ_U32(counters().ctrl_hdr_bad, 1);

	n0 = sim.nxfers;
	sim_fault_hdr_bad(&sim, 1);
	T_ASSERT(oa_tc6_write(&tc, MMS1(0x0020), 0x00c0ffee) == 0);
	T_EQ_U32(sim.nxfers - n0, 2);
	T_EQ_U32(sim_peek(&sim, 1, 0x0020), 0x00c0ffee);

	n0 = sim.nxfers;
	sim_fault_hdr_bad(&sim, 2);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == EIO);
	T_EQ_U32(sim.nxfers - n0, 2);
	T_EQ_U32(counters().ctrl_hdr_bad, 4);
}

/* A write whose echo differs did not reach the register: EIO. */
static void
test_echo_mismatch(void)
{
	uint32_t n0, v;

	setup();
	/* Byte 9 is in the echoed data word. */
	sim_fault_miso_flip(&sim, 9, 0x10);
	T_ASSERT(oa_tc6_write(&tc, MMS1(0x0020), 1) == EIO);
	T_EQ_U32(counters().ctrl_echo_err, 1);
	/* Byte 5 is in the echoed header; not retried. */
	n0 = sim.nxfers;
	sim_fault_miso_flip(&sim, 5, 0x01);
	T_ASSERT(oa_tc6_write(&tc, MMS1(0x0020), 1) == EIO);
	T_EQ_U32(sim.nxfers - n0, 1);
	sim_fault_miso_flip(&sim, 5, 0x01);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == EIO);
	T_EQ_U32(counters().ctrl_echo_err, 3);
}

/* No answer at all (MISO all ones): EIO, never a value. */
static void
test_not_answering(void)
{
	uint32_t v;

	setup();
	sim_fault_mute(&sim, true);
	v = 7;
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == EIO);
	T_EQ_U32(v, 7);
	T_ASSERT(oa_tc6_write(&tc, OA_TC6_CONFIG0, 0x00009006) == EIO);
}

/*
 * The probe reads IDVER in the mode in use. A protected core finds a
 * chip that reset itself, which has protection off (TC6 9.2.4.2), with
 * a second, unprotected read and stays unprotected; a silent chip fails
 * both reads and the mode stays.
 */
static void
test_probe(void)
{
	uint32_t v;

	setup();
	T_ASSERT(oa_tc6_probe(&tc, &v) == 0);
	T_EQ_U32(v, 0x00000011);
	T_ASSERT(last_len() == 12);

	T_ASSERT(oa_tc6_set_protected(&tc, true) == 0);
	T_ASSERT(oa_tc6_probe(&tc, &v) == 0);
	T_ASSERT(last_len() == 16);

	sim_fault_mute(&sim, true);
	T_ASSERT(oa_tc6_probe(&tc, &v) == EIO);
	sim_fault_mute(&sim, false);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == 0);
	T_ASSERT(last_len() == 16);

	sim_fault_reset(&sim);
	v = 0;
	T_ASSERT(oa_tc6_probe(&tc, &v) == 0);
	T_EQ_U32(v, 0x00000011);
	T_ASSERT(last_len() == 12);
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == 0);
	T_ASSERT(last_len() == 12);

	bus_fail = ENXIO;
	T_ASSERT(oa_tc6_probe(&tc, &v) == ENXIO);
	bus_fail = 0;
}

/* A failing bus: its errno comes back unchanged. */
static void
test_bus_error(void)
{
	uint32_t v;

	setup();
	bus_fail = ENXIO;
	T_ASSERT(oa_tc6_read(&tc, OA_TC6_IDVER, &v) == ENXIO);
	T_ASSERT(oa_tc6_sw_reset(&tc) == ENXIO);
	T_EQ_U32(counters().bus_errors, 2);
	bus_fail = 0;
}

static void
test_init_bad(void)
{
	struct oa_tc6_bus_ops nodelay = { bus_xfer, NULL, NULL };
	struct oa_tc6_bus_ops noxfer = { NULL, bus_delay_us, NULL };
	struct oa_tc6_frame_ops norx = { NULL, frame_tx_done };
	struct oa_tc6_frame_ops notx = { frame_rx, NULL };
	uint8_t f[OA_TC6_TX_FRAME_MIN];

	T_ASSERT(oa_tc6_init(&tc, NULL, &sim, NULL, NULL) == EINVAL);
	T_ASSERT(oa_tc6_init(&tc, &nodelay, &sim, NULL, NULL) == EINVAL);
	T_ASSERT(oa_tc6_init(&tc, &noxfer, &sim, NULL, NULL) == EINVAL);
	T_ASSERT(oa_tc6_init(&tc, &bus, &sim, &norx, NULL) == EINVAL);
	T_ASSERT(oa_tc6_init(&tc, &bus, &sim, &notx, NULL) == EINVAL);

	/* Without frame ops only register access works. */
	setup();
	memset(f, 0, sizeof(f));
	T_ASSERT(oa_tc6_tx_frame(&tc, f, sizeof(f)) == EINVAL);
	T_ASSERT(oa_tc6_service(&tc, 1, NULL) == EINVAL);
}

static const struct t_case cases[] = {
	T_CASE(test_golden_headers),
	T_CASE(test_golden_headers_n),
	T_CASE(test_read_ids),
	T_CASE(test_write_read_back),
	T_CASE(test_read_only),
	T_CASE(test_w1c),
	T_CASE(test_rmw),
	T_CASE(test_sw_reset),
	T_CASE(test_sw_reset_timeout),
	T_CASE(test_pin_reset),
	T_CASE(test_pin_reset_bad),
	T_CASE(test_n),
	T_CASE(test_n_bad),
	T_CASE(test_protected),
	T_CASE(test_protected_flip),
	T_CASE(test_hdr_bad),
	T_CASE(test_echo_mismatch),
	T_CASE(test_not_answering),
	T_CASE(test_probe),
	T_CASE(test_bus_error),
	T_CASE(test_init_bad),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
