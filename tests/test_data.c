/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests for the TC6 core's data transactions, run against the simulated
 * MAC-PHY: transmit chunking, credits, receive reassembly, bursts and
 * the error paths. Expected header words were computed from TC6 7.3.6
 * and 8.5.2 separately from the code under test.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "macphy_sim.h"
#include "oa_tc6.h"
#include "t.h"

#define CHUNK	 68	     /* 64-byte payload and a header or footer */
#define H_MIDDLE 0x80200001u /* DV only (TC6 7.3.6) */
#define LOG_MAX	 256

static struct macphy_sim sim;
static struct oa_tc6 tc;
static int bus_fail; /* errno the next transfers return, if not 0 */

/* Every data chunk on the bus: header and payload sent, footer read. */
struct chunk_rec {
	uint32_t hdr;
	uint32_t ftr;
	uint8_t pay[64];
};
static struct chunk_rec clog[LOG_MAX];
static unsigned int nlog;
static unsigned int burst_max; /* most chunks in one transaction */

/* Frames the core passed up, and transmit completions. */
static uint8_t got[4][OA_TC6_RX_FRAME_MAX];
static size_t got_len[4];
static unsigned int ngot;
static unsigned int ntx_done;
static int tx_error;

/* Frames the simulator put on the wire. */
static uint8_t wout[4][SIM_WIRE_MAX];
static size_t wout_len[4];
static unsigned int nwout;

static uint32_t
be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	    (uint32_t)p[2] << 8 | p[3]);
}

static int
bus_xfer(void *arg, const uint8_t *tx, uint8_t *rx, size_t len)
{
	size_t i, n;
	int error;

	if (bus_fail != 0)
		return (bus_fail);
	error = sim_xfer(arg, tx, rx, len);
	if ((tx[0] & 0x80) == 0 || len % CHUNK != 0)
		return (error);
	n = len / CHUNK;
	if (n > burst_max)
		burst_max = (unsigned int)n;
	for (i = 0; i < n && nlog < LOG_MAX; i++, nlog++) {
		clog[nlog].hdr = be32(tx + CHUNK * i);
		clog[nlog].ftr = be32(rx + CHUNK * i + 64);
		memcpy(clog[nlog].pay, tx + CHUNK * i + 4, 64);
	}
	return (error);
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
	if (ngot < 4) {
		memcpy(got[ngot], buf, len);
		got_len[ngot] = len;
	}
	ngot++;
}

static void
frame_tx_done(void *arg, int error)
{
	(void)arg;
	ntx_done++;
	tx_error = error;
}

static const struct oa_tc6_frame_ops fops = {
	.rx_frame = frame_rx,
	.tx_done = frame_tx_done,
};

static void
wire_out(void *arg, const uint8_t *frame, size_t len)
{
	(void)arg;
	if (nwout < 4) {
		memcpy(wout[nwout], frame, len);
		wout_len[nwout] = len;
	}
	nwout++;
}

static void
write_ok(uint32_t regid, uint32_t val)
{
	T_ASSERT(oa_tc6_write(&tc, regid, val) == 0);
}

/*
 * The chip set up as the driver will: RESETC cleared; CONFIG0 = SYNC,
 * RFA = 01 (ZARFE), 64-byte chunks (0x9006); MAC transmit and receive
 * on; specific address 1 = 02:00:00:00:00:01 (LAN8650/1 data sheet
 * 11.1.5, 11.2.1, 6.4.4).
 */
static void
configure(void)
{
	write_ok(OA_TC6_STATUS0, OA_TC6_STATUS0_RESETC);
	write_ok(OA_TC6_CONFIG0, 0x00009006);
	write_ok(OA_TC6_REGID(1, 0x0000), 0x0000000c);
	write_ok(OA_TC6_REGID(1, 0x0022), 0x00000002);
	write_ok(OA_TC6_REGID(1, 0x0023), 0x00000100);
}

static void
setup(void)
{
	bus_fail = 0;
	nlog = 0;
	burst_max = 0;
	ngot = 0;
	ntx_done = 0;
	tx_error = -1;
	nwout = 0;
	sim_init(&sim);
	sim_set_wire(&sim, wire_out, NULL);
	T_ASSERT(oa_tc6_init(&tc, &bus, &sim, &fops, NULL) == 0);
	configure();
}

static struct oa_tc6_counters
counters(void)
{
	struct oa_tc6_counters c;

	oa_tc6_get_counters(&tc, &c);
	return (c);
}

/*
 * Test frame: DA 02:00:00:00:00:01, SA 02:00:00:00:00:02, EtherType
 * 0x88B5, then byte i = 7 i + seed.
 */
static void
make_frame(uint8_t *b, size_t n, unsigned int seed)
{
	static const uint8_t mac_hdr[14] = { 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2,
		0x88, 0xb5 };
	size_t i;

	for (i = 0; i < n; i++)
		b[i] = i < sizeof(mac_hdr) ? mac_hdr[i] :
					     (uint8_t)(7 * i + seed);
}

/* Puts a frame on the simulator's wire, padded and with its FCS. */
static void
rx_from_wire(size_t n, unsigned int seed)
{
	static uint8_t w[SIM_WIRE_MAX];

	make_frame(w, n, seed);
	sim_wire_rx(&sim, w, sim_wire_frame(w, n, w));
}

/*
 * Services until nothing is pending and the last footer shows nothing to
 * receive, at most 200 calls. Returns the first error.
 */
static int
run(unsigned int budget)
{
	struct oa_tc6_status st;
	int error, i;

	for (i = 0; i < 200; i++) {
		error = oa_tc6_service(&tc, budget, &st);
		if (error != 0)
			return (error);
		if (!oa_tc6_tx_pending(&tc) && st.rca == 0)
			return (0);
	}
	return (ETIMEDOUT);
}

/* Data chunks in the log with DV = 1 in their header, from index from. */
static unsigned int
tx_chunks(unsigned int from)
{
	unsigned int i, n;

	for (n = 0, i = from; i < nlog; i++)
		n += (clog[i].hdr & 0x00200000u) != 0;
	return (n);
}

struct tx_case {
	size_t len;
	unsigned int chunks;
	uint32_t first; /* header of the first chunk */
	uint32_t last;	/* and of the last */
};

/*
 * TC6 7.3.6: SV and SWO 0 in the first chunk, EV and the offset of the
 * last byte in the last one, DV alone between them.
 */
static const struct tx_case tx_cases[] = {
	{ 14, 1, 0x80304d00, 0x80304d00 },
	{ 15, 1, 0x80304e00, 0x80304e00 },
	{ 60, 1, 0x80307b00, 0x80307b00 },
	{ 63, 1, 0x80307e00, 0x80307e00 },
	{ 64, 1, 0x80307f01, 0x80307f01 },
	{ 65, 2, 0x80300000, 0x80204000 },
	{ 127, 2, 0x80300000, 0x80207e01 },
	{ 128, 2, 0x80300000, 0x80207f00 },
	{ 129, 3, 0x80300000, 0x80204000 },
	{ 1500, 24, 0x80300000, 0x80205b00 },
	{ 1514, 24, 0x80300000, 0x80206901 },
};

/*
 * Each frame size gives the right headers, the frame's bytes in order,
 * and the frame on the wire padded to 60 bytes plus FCS (TC6 7.3).
 */
static void
test_tx_framing(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX], out[OA_TC6_TX_FRAME_MAX];
	const struct tx_case *c;
	unsigned int i, k, n;
	size_t off, wl;

	for (i = 0; i < T_NCASES(tx_cases); i++) {
		c = &tx_cases[i];
		setup();
		make_frame(f, c->len, i);
		T_ASSERT(oa_tc6_tx_frame(&tc, f, c->len) == 0);
		T_ASSERT(oa_tc6_tx_pending(&tc));
		T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
		T_ASSERT(!oa_tc6_tx_pending(&tc));
		if (!T_EQ_U32(tx_chunks(0), c->chunks))
			t_diag("frame of %u bytes", (unsigned int)c->len);
		for (n = 0, k = 0, off = 0; k < nlog; k++) {
			if ((clog[k].hdr & 0x00200000u) == 0)
				continue;
			if (n == 0)
				T_EQ_U32(clog[k].hdr, c->first);
			else if (n == c->chunks - 1)
				T_EQ_U32(clog[k].hdr, c->last);
			else
				T_EQ_U32(clog[k].hdr, H_MIDDLE);
			memcpy(out + off, clog[k].pay,
			    c->len - off < 64 ? c->len - off : 64);
			off += 64;
			n++;
		}
		T_EQ_BYTES(out, f, c->len);
		T_EQ_U32(ntx_done, 1);
		T_EQ_U32(tx_error, 0);
		T_EQ_U32(counters().tx_frames, 1);
		T_EQ_U32(nwout, 1);
		wl = (c->len < 60 ? 60 : c->len) + 4;
		T_EQ_U32(wout_len[0], wl);
		T_EQ_BYTES(wout[0], f, c->len);
		for (off = c->len; off < 60; off++)
			T_EQ_U32(wout[0][off], 0);
		T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
	}
}

/* Frames of the wrong size, and a second frame while one is pending. */
static void
test_tx_args(void)
{
	uint8_t f[OA_TC6_TX_FRAME_MAX + 1];

	setup();
	memset(f, 0, sizeof(f));
	T_ASSERT(oa_tc6_tx_frame(&tc, f, OA_TC6_TX_FRAME_MIN - 1) == EINVAL);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, sizeof(f)) == EINVAL);
	T_ASSERT(oa_tc6_tx_frame(&tc, NULL, 60) == EINVAL);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 60) == 0);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 60) == EBUSY);
	T_ASSERT(oa_tc6_service(&tc, 0, NULL) == EINVAL);
}

/*
 * No chunk with frame data goes out while the last footer shows no
 * credit, so the chip never overflows (TC6 7.3.7, 7.3.8.2); sending
 * resumes when credit returns.
 */
static void
test_tx_credits(void)
{
	struct oa_tc6_status st;
	uint8_t f[60];
	unsigned int i, before;

	setup();
	sim_wire_hold(&sim, true);
	make_frame(f, sizeof(f), 0);
	for (i = 0; i < 48; i++) {
		T_ASSERT(oa_tc6_tx_frame(&tc, f, sizeof(f)) == 0);
		T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	}
	T_EQ_U32(ntx_done, 48);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, sizeof(f)) == 0);
	before = tx_chunks(0);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == 0);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == 0);
	T_EQ_U32(tx_chunks(0), before);
	T_EQ_U32(st.txc, 0);
	T_ASSERT(oa_tc6_tx_pending(&tc));

	sim_wire_release(&sim, 1);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == 0);
	T_ASSERT(!oa_tc6_tx_pending(&tc));
	T_EQ_U32(tx_chunks(0), before + 1);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008) & 0x2, 0); /* no TXBOE */
	sim_wire_hold(&sim, false);
	T_EQ_U32(nwout, 49);

	/* A footer claiming no credit holds the frame back too. */
	sim_fault_txc_zero(&sim, 1);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, sizeof(f)) == 0);
	before = tx_chunks(0);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == 0);
	T_EQ_U32(tx_chunks(0), before);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(nwout, 50);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
}

/*
 * Received frames of every size reach rx_frame whole, without the FCS
 * the chip leaves on them (TC6 7.3.7; LAN8650/1 data sheet 11.2.2).
 */
static void
test_rx_sizes(void)
{
	static const size_t sizes[] = { 60, 61, 63, 64, 65, 100, 127, 128, 129,
		500, 1499, 1500, 1513, 1514 };
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	unsigned int i;

	for (i = 0; i < T_NCASES(sizes); i++) {
		setup();
		rx_from_wire(sizes[i], i);
		T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
		if (!T_EQ_U32(ngot, 1))
			t_diag("frame of %u bytes", (unsigned int)sizes[i]);
		T_EQ_U32(got_len[0], sizes[i]);
		make_frame(f, sizes[i], i);
		T_EQ_BYTES(got[0], f, sizes[i]);
		T_EQ_U32(counters().rx_frames, 1);
	}
}

/* A short frame arrives padded to 60 bytes, as the sending MAC sent it. */
static void
test_rx_padded(void)
{
	uint8_t f[60];

	setup();
	rx_from_wire(20, 1);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 1);
	T_EQ_U32(got_len[0], 60);
	make_frame(f, 20, 1);
	memset(f + 20, 0, 40);
	T_EQ_BYTES(got[0], f, 60);
}

/*
 * Transmit and receive share the chunks of a transaction (TC6 7.2): a
 * full-size frame each way takes about as many chunks as one.
 */
static void
test_mixed(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	unsigned int both, k;

	setup();
	rx_from_wire(1514, 7);
	make_frame(f, 1514, 8);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 1514) == 0);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 1);
	T_EQ_U32(nwout, 1);
	T_EQ_BYTES(wout[0], f, 1514);
	make_frame(f, 1514, 7);
	T_EQ_BYTES(got[0], f, 1514);
	for (both = 0, k = 0; k < nlog; k++)
		both += (clog[k].hdr & 0x00200000u) != 0 &&
		    (clog[k].ftr & 0x00200000u) != 0;
	T_ASSERT(both >= 20);
	T_ASSERT(nlog <= 26);
}

/*
 * The same traffic with at most 1, 2 or 16 chunks per call gives the
 * same frames, and no transaction is longer than allowed.
 */
static void
test_bursts(void)
{
	static const unsigned int budgets[] = { 1, 2, OA_TC6_MAX_BURST };
	static const size_t sizes[] = { 1514, 60, 200 };
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	unsigned int b, i, sent, calls;

	for (b = 0; b < T_NCASES(budgets); b++) {
		setup();
		for (i = 0; i < T_NCASES(sizes); i++)
			rx_from_wire(sizes[i], 10 + i);
		for (sent = 0, calls = 0; calls < 500; calls++) {
			if (!oa_tc6_tx_pending(&tc) && sent < T_NCASES(sizes)) {
				make_frame(f, sizes[sent], 20 + sent);
				T_ASSERT(
				    oa_tc6_tx_frame(&tc, f, sizes[sent]) == 0);
				sent++;
			}
			T_ASSERT(oa_tc6_service(&tc, budgets[b], NULL) == 0);
			if (sent == T_NCASES(sizes) &&
			    !oa_tc6_tx_pending(&tc) && ngot == 3)
				break;
		}
		if (!T_EQ_U32(ngot, 3) || !T_EQ_U32(nwout, 3))
			t_diag("budget %u", budgets[b]);
		T_ASSERT(burst_max <= budgets[b]);
		for (i = 0; i < 3 && i < ngot && i < nwout; i++) {
			make_frame(f, sizes[i], 10 + i);
			T_EQ_U32(got_len[i], sizes[i]);
			T_EQ_BYTES(got[i], f, sizes[i]);
			make_frame(f, sizes[i], 20 + i);
			T_EQ_BYTES(wout[i], f, sizes[i]);
		}
	}
}

/*
 * A footer with a parity error loses the receive frame in progress
 * (TC6 8.5.2); the frame after it arrives normally.
 */
static void
test_rx_footer_parity(void)
{
	uint8_t f[60];

	setup();
	rx_from_wire(1514, 1);
	rx_from_wire(60, 2);
	T_ASSERT(oa_tc6_service(&tc, 1, NULL) == 0);
	/* Byte 64 of chunk 3 is the top of its footer: RCA bit 0. */
	sim_fault_miso_flip(&sim, 3 * CHUNK + 64, 0x01);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 1);
	make_frame(f, 60, 2);
	T_EQ_BYTES(got[0], f, 60);
	T_EQ_U32(counters().ftr_parity, 1);
	T_EQ_U32(counters().rx_incomplete, 1);
	T_EQ_U32(counters().rx_frames, 1);
}

/*
 * A transfer cut short drops the frame the chip was sending (TC6 7.5.2).
 * The core learns of it from the next frame's start, and counts it.
 */
static void
test_rx_lost_end(void)
{
	uint8_t tx[CHUNK], f[60];

	setup();
	rx_from_wire(1514, 17);
	rx_from_wire(60, 18);
	T_ASSERT(oa_tc6_service(&tc, 1, NULL) == 0);
	memset(tx, 0, sizeof(tx));
	tx[0] = 0x80; /* empty data header, 0x80000000 */
	(void)sim_xfer(&sim, tx, tx, 40);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 1);
	make_frame(f, 60, 18);
	T_EQ_BYTES(got[0], f, 60);
	T_EQ_U32(counters().rx_incomplete, 1);
	T_EQ_U32(counters().ftr_parity, 0);
}

/*
 * A footer with a parity error on a chunk with transmit data: the chip
 * read MOSI fine, so the data counts as taken. Sending the chunk again
 * would put it in the frame twice.
 */
static void
test_tx_footer_parity(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];

	/* The last chunk of a transaction, in the middle of the frame. */
	setup();
	make_frame(f, 1514, 16);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 1514) == 0);
	sim_fault_miso_flip(&sim, 3 * CHUNK + 64, 0x01);
	T_ASSERT(oa_tc6_service(&tc, 4, NULL) == 0);
	T_EQ_U32(tx_chunks(0), 4);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(tx_chunks(0), 24);
	T_EQ_U32(nwout, 1);
	T_EQ_U32(wout_len[0], 1518);
	T_EQ_BYTES(wout[0], f, 1514);
	T_EQ_U32(counters().ftr_parity, 1);
	T_EQ_U32(counters().tx_restarts, 0);

	/* The chunk that ends the frame. */
	setup();
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 60) == 0);
	sim_fault_miso_flip(&sim, 64, 0x01);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, NULL) == 0);
	T_EQ_U32(ntx_done, 1);
	T_EQ_U32(tx_chunks(0), 1);
	T_EQ_U32(nwout, 1);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008), 0);
}

/* Damage to frame data on MISO fails the FCS check (TC6 7.3.1). */
static void
test_rx_fcs(void)
{
	setup();
	rx_from_wire(60, 3);
	sim_fault_miso_flip(&sim, 20, 0x10);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 0);
	T_EQ_U32(counters().rx_fcs_err, 1);
	rx_from_wire(60, 3);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 1);
}

/* FD: the chip says to drop the frame (TC6 7.3.7). */
static void
test_rx_fd(void)
{
	setup();
	sim_fault_fd(&sim);
	rx_from_wire(100, 4);
	rx_from_wire(100, 5);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 1);
	T_EQ_U32(counters().rx_fd, 1);
}

/*
 * A frame longer than 1518 bytes with its FCS is dropped. The chip sends
 * one only with MAC_NCFGR.MAXFS set (LAN8650/1 data sheet 11.2.2).
 */
static void
test_rx_oversize(void)
{
	setup();
	write_ok(OA_TC6_REGID(1, 0x0001), 0x00080100);
	rx_from_wire(1532, 6);
	rx_from_wire(64, 7);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 1);
	T_EQ_U32(got_len[0], 64);
	T_EQ_U32(counters().rx_len_err, 1);
}

/*
 * With CONFIG0.RFA = 00 a frame may start in the chunk where the last
 * one ended, at SWO > 0 (TC6 7.3.7; LAN8650/1 data sheet 11.1.5). The
 * core takes both frames apart correctly.
 */
static void
test_rx_unaligned(void)
{
	static const size_t sizes[] = { 64, 100, 61, 1514, 70, 1500 };
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	unsigned int i, k, packed;

	setup();
	write_ok(OA_TC6_CONFIG0, 0x00008006);
	for (i = 0; i < T_NCASES(sizes); i++)
		rx_from_wire(sizes[i], 30 + i);
	ngot = 0;
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, T_NCASES(sizes));
	T_EQ_U32(counters().rx_frames, T_NCASES(sizes));
	for (packed = 0, k = 0; k < nlog; k++)
		packed += (clog[k].ftr & 0x00104000u) == 0x00104000u &&
		    (clog[k].ftr & 0x000f0000u) != 0;
	T_ASSERT(packed > 0);
	for (i = 0; i < 4; i++) {
		make_frame(f, sizes[i], 30 + i);
		T_EQ_U32(got_len[i], sizes[i]);
		T_EQ_BYTES(got[i], f, sizes[i]);
	}
}

/*
 * The chip saw a bad header (TC6 7.5.1): the transaction is repeated,
 * and a frame cut off by it is sent again from its start. Twice in a row
 * is an error.
 */
static void
test_hdr_bad(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	struct oa_tc6_status st;

	setup();
	make_frame(f, 128, 9);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 128) == 0);
	sim_fault_hdr_bad(&sim, 1);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == 0);
	T_ASSERT(st.hdrb);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(nwout, 1);
	T_EQ_BYTES(wout[0], f, 128);
	T_EQ_U32(counters().data_hdr_bad, 1);
	T_EQ_U32(counters().tx_restarts, 0);

	/* In the middle of a frame. */
	setup();
	make_frame(f, 1514, 10);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 1514) == 0);
	T_ASSERT(oa_tc6_service(&tc, 4, NULL) == 0);
	T_EQ_U32(tx_chunks(0), 4);
	sim_fault_hdr_bad(&sim, 1);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(nwout, 1);
	T_EQ_U32(wout_len[0], 1518);
	T_EQ_BYTES(wout[0], f, 1514);
	T_EQ_U32(counters().tx_restarts, 1);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008) & 0x1, 0); /* no TXPE */

	/* Twice in a row. */
	sim_fault_hdr_bad(&sim, 2);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, NULL) == EIO);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, NULL) == 0);
	T_EQ_U32(counters().data_hdr_bad, 3);
}

/*
 * A frame cut off again and again is given up, and tx_done says so.
 */
static void
test_tx_give_up(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	unsigned int i;

	setup();
	make_frame(f, 1514, 11);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 1514) == 0);
	for (i = 0; i < 4; i++) {
		T_ASSERT(oa_tc6_service(&tc, 2, NULL) == 0);
		sim_fault_hdr_bad(&sim, 1);
		T_ASSERT(oa_tc6_service(&tc, 1, NULL) == 0);
	}
	T_ASSERT(!oa_tc6_tx_pending(&tc));
	T_EQ_U32(ntx_done, 1);
	T_EQ_U32(tx_error, EIO);
	T_EQ_U32(counters().tx_dropped, 1);
	T_EQ_U32(counters().tx_restarts, 4);
	T_EQ_U32(nwout, 0);
}

/*
 * SYNC = 0 (TC6 7.6): the chip was reset. The core reports it, passes no
 * frames up and sends a partly sent frame again once the chip is set up.
 */
static void
test_sync_lost(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	struct oa_tc6_status st;
	unsigned int before;

	setup();
	make_frame(f, 1514, 12);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 1514) == 0);
	T_ASSERT(oa_tc6_service(&tc, 4, NULL) == 0);
	rx_from_wire(100, 13);
	sim_fault_reset(&sim);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == ENXIO);
	T_ASSERT(!st.sync);
	T_ASSERT(st.exst);
	T_ASSERT(oa_tc6_tx_pending(&tc));
	/* Until a footer shows SYNC = 1 again, no frame data is sent. */
	before = tx_chunks(0);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == ENXIO);
	T_EQ_U32(tx_chunks(0), before);
	T_EQ_U32(ngot, 0);
	T_EQ_U32(counters().tx_restarts, 1);
	T_ASSERT(counters().data_unsynced >= 2);

	configure();
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(nwout, 1);
	T_EQ_BYTES(wout[0], f, 1514);
	T_EQ_U32(ntx_done, 1);
	T_EQ_U32(tx_error, 0);
}

/*
 * A reset while a frame is half sent each way empties the chip's buffers
 * (TC6 9.2.4.2): the frame being received is lost; the one being sent
 * stays pending, no frame data goes out before a fresh footer shows the
 * chip configured (TC6 7.6), and then the frame goes again from its
 * start and arrives whole, once.
 */
static void
test_reset_mid_frame(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	unsigned int before;

	setup();
	make_frame(f, 1514, 15);
	rx_from_wire(1000, 16);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 1514) == 0);
	T_ASSERT(oa_tc6_service(&tc, 4, NULL) == 0);
	T_EQ_U32(counters().rx_incomplete, 0);
	T_ASSERT(oa_tc6_pin_reset(&tc, 10) == 0);
	T_ASSERT(oa_tc6_tx_pending(&tc));
	T_EQ_U32(ntx_done, 0);
	T_EQ_U32(counters().tx_restarts, 1);
	T_EQ_U32(counters().rx_incomplete, 1);

	before = tx_chunks(0);
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, NULL) == ENXIO);
	T_EQ_U32(tx_chunks(0), before);
	T_EQ_U32(counters().tx_restarts, 1);

	configure();
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(nwout, 1);
	T_EQ_BYTES(wout[0], f, 1514);
	T_EQ_U32(ntx_done, 1);
	T_EQ_U32(tx_error, 0);
	T_EQ_U32(sim_peek(&sim, 0, 0x0008) & OA_TC6_STATUS0_TXPE, 0);
}

/* A failed transfer: its error is returned and the frame starts over. */
static void
test_bus_error(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];

	setup();
	make_frame(f, 1514, 14);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 1514) == 0);
	T_ASSERT(oa_tc6_service(&tc, 4, NULL) == 0);
	bus_fail = ENXIO;
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, NULL) == ENXIO);
	bus_fail = 0;
	T_EQ_U32(counters().bus_errors, 1);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(nwout, 1);
	T_EQ_BYTES(wout[0], f, 1514);
	T_EQ_U32(counters().tx_restarts, 1);
}

/*
 * A data reset drops a frame half sent each way without tx_done, and
 * the next transaction carries no frame data until a fresh footer. A
 * frame queued after it goes out whole.
 */
static void
test_data_reset(void)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	unsigned int before;

	setup();
	T_ASSERT(!oa_tc6_data_reset(&tc));
	make_frame(f, 1514, 21);
	rx_from_wire(1000, 22);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 1514) == 0);
	T_ASSERT(oa_tc6_service(&tc, 4, NULL) == 0);
	T_ASSERT(oa_tc6_data_reset(&tc));
	T_ASSERT(!oa_tc6_tx_pending(&tc));
	T_EQ_U32(ntx_done, 0);
	T_EQ_U32(counters().rx_incomplete, 1);
	T_ASSERT(!oa_tc6_data_reset(&tc));

	make_frame(f, 100, 23);
	T_ASSERT(oa_tc6_tx_frame(&tc, f, 100) == 0);
	before = nlog;
	T_ASSERT(oa_tc6_service(&tc, 1, NULL) == 0);
	T_EQ_U32(nlog - before, 1);
	T_EQ_U32(tx_chunks(before), 0);
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_EQ_U32(ngot, 0);
	T_EQ_U32(ntx_done, 1);
	T_EQ_U32(tx_error, 0);
	T_ASSERT(nwout >= 1);
	T_EQ_U32(wout_len[nwout - 1], 104);
	T_EQ_BYTES(wout[nwout - 1], f, 100);
	T_EQ_U32(counters().tx_dropped, 0);
}

/*
 * ftr_ok tells a call that read a good footer from one that did not: a
 * silent chip (MISO all ones fails the parity check, TC6 8.5.2) or a
 * damaged last footer.
 */
static void
test_ftr_ok(void)
{
	struct oa_tc6_status st;

	setup();
	T_ASSERT(oa_tc6_service(&tc, 1, &st) == 0);
	T_ASSERT(st.ftr_ok);
	sim_fault_mute(&sim, true);
	T_ASSERT(oa_tc6_service(&tc, 1, &st) == 0);
	T_ASSERT(!st.ftr_ok);
	T_EQ_U32(st.rca, 0);
	T_EQ_U32(st.txc, 0);
	sim_fault_mute(&sim, false);
	T_ASSERT(oa_tc6_service(&tc, 1, &st) == 0);
	T_ASSERT(st.ftr_ok);
	/* Byte 64 is the top of the only footer. */
	sim_fault_miso_flip(&sim, 64, 0x01);
	T_ASSERT(oa_tc6_service(&tc, 1, &st) == 0);
	T_ASSERT(!st.ftr_ok);
	T_ASSERT(oa_tc6_service(&tc, 1, &st) == 0);
	T_ASSERT(st.ftr_ok);
}

/*
 * IRQ_N (TC6 7.7): after a transaction that ended with RCA = 0, a frame
 * from the wire asserts it, and the next data chunk deasserts it.
 */
static void
test_irq(void)
{
	setup();
	T_ASSERT(run(OA_TC6_MAX_BURST) == 0);
	T_ASSERT(!sim_irq_asserted(&sim));
	rx_from_wire(60, 15);
	T_ASSERT(sim_irq_asserted(&sim));
	T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, NULL) == 0);
	T_ASSERT(!sim_irq_asserted(&sim));
	T_EQ_U32(ngot, 1);
}

static const struct t_case cases[] = {
	T_CASE(test_tx_framing),
	T_CASE(test_tx_args),
	T_CASE(test_tx_credits),
	T_CASE(test_rx_sizes),
	T_CASE(test_rx_padded),
	T_CASE(test_mixed),
	T_CASE(test_bursts),
	T_CASE(test_rx_footer_parity),
	T_CASE(test_rx_lost_end),
	T_CASE(test_tx_footer_parity),
	T_CASE(test_rx_fcs),
	T_CASE(test_rx_fd),
	T_CASE(test_rx_oversize),
	T_CASE(test_rx_unaligned),
	T_CASE(test_hdr_bad),
	T_CASE(test_tx_give_up),
	T_CASE(test_sync_lost),
	T_CASE(test_reset_mid_frame),
	T_CASE(test_bus_error),
	T_CASE(test_data_reset),
	T_CASE(test_ftr_ok),
	T_CASE(test_irq),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
