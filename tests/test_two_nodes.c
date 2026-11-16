/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Two TC6 cores, each with its own simulated MAC-PHY, the two simulators
 * wired to each other. Both nodes send at the same time; every frame
 * must arrive in order and byte for byte. Then the same with random bit
 * errors on MISO: frames may be lost, which the counters show, but none
 * may arrive damaged.
 */

#include <stdint.h>
#include <string.h>

#include "macphy_sim.h"
#include "oa_tc6.h"
#include "t.h"

#define CHUNK	68
#define NFRAMES 1000
#define ETYPE	0x88b5 /* IEEE 802 local experimental EtherType */

struct node {
	const char *name;
	struct macphy_sim sim;
	struct oa_tc6 tc;
	struct node *peer;
	uint8_t mac[6];
	unsigned int flip_one_in; /* chunks per MISO bit flip; 0 for none */
	unsigned int flips;
	unsigned int sent; /* frames queued */
	unsigned int got;  /* frames received */
	unsigned int bad;  /* frames received wrong */
	long last_seq;	   /* sequence number of the last one */
	unsigned int gaps; /* frames missing between two received */
};

static struct node na, nb;
static uint32_t rnd_state;

/* xorshift32: the same sequence on every host. */
static uint32_t
rnd(void)
{
	rnd_state ^= rnd_state << 13;
	rnd_state ^= rnd_state >> 17;
	rnd_state ^= rnd_state << 5;
	return (rnd_state);
}

/* A hash for frame contents that does not depend on the order of calls. */
static uint32_t
mix(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return (x);
}

/*
 * Frame seq from node src: to the peer, from src, EtherType, the
 * sequence number, then bytes derived from both. Lengths run from 18
 * bytes (a sequence number and no more) to 1514, short ones more often.
 */
static size_t
frame_len(const struct node *src, uint32_t seq)
{
	uint32_t h;

	h = mix(seq * 2 + (src == &nb));
	if (h % 4 == 0)
		return (18 + h / 4 % (60 - 18));
	return (18 + h / 4 % (OA_TC6_TX_FRAME_MAX - 18 + 1));
}

static size_t
make_frame(uint8_t *b, const struct node *src, uint32_t seq)
{
	size_t i, n;

	n = frame_len(src, seq);
	memcpy(b, src->peer->mac, 6);
	memcpy(b + 6, src->mac, 6);
	b[12] = ETYPE >> 8;
	b[13] = ETYPE & 0xff;
	b[14] = (uint8_t)(seq >> 24);
	b[15] = (uint8_t)(seq >> 16);
	b[16] = (uint8_t)(seq >> 8);
	b[17] = (uint8_t)seq;
	for (i = 18; i < n; i++)
		b[i] = (uint8_t)mix(
		    seq * 4099 + (uint32_t)i + (src == &nb ? 0x10000 : 0));
	return (n);
}

static int
bus_xfer(void *arg, const uint8_t *tx, uint8_t *rx, size_t len)
{
	struct node *n;
	size_t c;
	uint32_t r;

	n = arg;
	(void)sim_xfer(&n->sim, tx, rx, len);
	if (n->flip_one_in == 0)
		return (0);
	for (c = 0; c + CHUNK <= len; c += CHUNK) {
		if (rnd() % n->flip_one_in != 0)
			continue;
		r = rnd();
		rx[c + r % CHUNK] ^= (uint8_t)(1u << (r >> 8) % 8);
		n->flips++;
	}
	return (0);
}

static void
bus_delay_us(void *arg, uint32_t us)
{
	sim_delay_us(&((struct node *)arg)->sim, us);
}

static const struct oa_tc6_bus_ops bus = {
	.xfer = bus_xfer,
	.delay_us = bus_delay_us,
	.reset_pin = NULL,
};

/*
 * A frame from the peer. A frame shorter than 60 bytes was padded with
 * zeros by the sending MAC (IEEE 802.3 3.2.8).
 */
static void
frame_rx(void *arg, const uint8_t *buf, size_t len)
{
	static uint8_t want[OA_TC6_TX_FRAME_MAX];
	struct node *n;
	uint32_t seq;
	size_t wl;

	n = arg;
	n->got++;
	if (len < 18) {
		n->bad++;
		return;
	}
	seq = (uint32_t)buf[14] << 24 | (uint32_t)buf[15] << 16 |
	    (uint32_t)buf[16] << 8 | buf[17];
	memset(want, 0, 60);
	wl = make_frame(want, n->peer, seq);
	if (wl < 60)
		wl = 60;
	if (len != wl || memcmp(buf, want, len) != 0 ||
	    (long)seq <= n->last_seq) {
		n->bad++;
		return;
	}
	n->gaps += (unsigned int)((long)seq - n->last_seq - 1);
	n->last_seq = (long)seq;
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

/*
 * As the driver configures the chip: CONFIG0 = SYNC, ZARFE, 64-byte
 * chunks; MAC on; specific address 1 = the node's own (LAN8650/1 data
 * sheet 11.1.5, 11.2.1, 6.4.4).
 */
static void
node_up(struct node *n, const char *name, struct node *peer, uint8_t last)
{
	static const uint8_t base[6] = { 2, 0, 0, 0, 0, 0 };
	const uint8_t *m;

	memset(n, 0, sizeof(*n));
	n->name = name;
	n->peer = peer;
	n->last_seq = -1;
	memcpy(n->mac, base, 6);
	n->mac[5] = last;
	m = n->mac;
	sim_init(&n->sim);
	T_ASSERT(oa_tc6_init(&n->tc, &bus, n, &fops, n) == 0);
	T_ASSERT(
	    oa_tc6_write(&n->tc, OA_TC6_STATUS0, OA_TC6_STATUS0_RESETC) == 0);
	T_ASSERT(oa_tc6_write(&n->tc, OA_TC6_CONFIG0, 0x00009006) == 0);
	T_ASSERT(oa_tc6_write(&n->tc, OA_TC6_REGID(1, 0x0000), 0x0c) == 0);
	T_ASSERT(oa_tc6_write(&n->tc, OA_TC6_REGID(1, 0x0022),
		     (uint32_t)m[0] | (uint32_t)m[1] << 8 |
			 (uint32_t)m[2] << 16 | (uint32_t)m[3] << 24) == 0);
	T_ASSERT(oa_tc6_write(&n->tc, OA_TC6_REGID(1, 0x0023),
		     (uint32_t)m[4] | (uint32_t)m[5] << 8) == 0);
}

/* Queues the node's next frame if it has none pending. */
static void
feed(struct node *n)
{
	static uint8_t f[OA_TC6_TX_FRAME_MAX];
	size_t len;

	if (n->sent == NFRAMES || oa_tc6_tx_pending(&n->tc))
		return;
	len = make_frame(f, n, n->sent);
	if (T_ASSERT(oa_tc6_tx_frame(&n->tc, f, len) == 0))
		n->sent++;
}

/* All sent, and nothing left in the simulator for the host. */
static bool
idle(const struct node *n)
{
	return (n->sent == NFRAMES && !oa_tc6_tx_pending(&n->tc) &&
	    n->sim.rxq_count == 0 && !n->sim.rx_fd_pending);
}

/*
 * Both nodes send all their frames, serviced in turn as a driver would
 * after each interrupt. Returns false if the traffic did not finish.
 * Bit errors on MISO alone never make a service call fail: a damaged
 * footer fails its parity check, and a bad-header footer needs MOSI
 * errors.
 */
static bool
traffic(unsigned int flip_one_in)
{
	unsigned int i;

	node_up(&na, "A", &nb, 1);
	node_up(&nb, "B", &na, 2);
	na.flip_one_in = flip_one_in;
	nb.flip_one_in = flip_one_in;
	sim_link(&na.sim, &nb.sim);
	rnd_state = 0x2545f491u;
	for (i = 0; i < 100 * NFRAMES; i++) {
		feed(&na);
		feed(&nb);
		if (!T_ASSERT(
			oa_tc6_service(&na.tc, OA_TC6_MAX_BURST, NULL) == 0) ||
		    !T_ASSERT(
			oa_tc6_service(&nb.tc, OA_TC6_MAX_BURST, NULL) == 0))
			return (false);
		if (idle(&na) && idle(&nb))
			return (true);
	}
	return (false);
}

static void
report(const struct node *n)
{
	struct oa_tc6_counters c;

	oa_tc6_get_counters(&n->tc, &c);
	t_diag("%s: sent %u, received %u, missing %u, %u MISO flips", n->name,
	    n->sent, n->got,
	    n->gaps + (NFRAMES - 1 - (unsigned int)n->last_seq), n->flips);
	t_diag("%s: footer parity %u, rx incomplete %u, fcs %u, len %u, "
	       "fd %u, tx restarts %u, sim rx overflow %u",
	    n->name, c.ftr_parity, c.rx_incomplete, c.rx_fcs_err, c.rx_len_err,
	    c.rx_fd, c.tx_restarts, n->sim.rx_overflow);
}

/* Both ways at once, no errors: everything arrives, in order. */
static void
test_both_ways(void)
{
	struct oa_tc6_counters c;

	T_ASSERT(traffic(0));
	T_EQ_U32(na.got, NFRAMES);
	T_EQ_U32(nb.got, NFRAMES);
	T_EQ_U32(na.bad, 0);
	T_EQ_U32(nb.bad, 0);
	T_EQ_U32(na.gaps, 0);
	T_EQ_U32(nb.gaps, 0);
	T_EQ_U32(na.sim.tx_frames, NFRAMES);
	T_EQ_U32(nb.sim.tx_frames, NFRAMES);
	T_EQ_U32(na.sim.rx_overflow + nb.sim.rx_overflow, 0);
	oa_tc6_get_counters(&na.tc, &c);
	T_EQ_U32(c.rx_frames, NFRAMES);
	T_EQ_U32(c.tx_frames, NFRAMES);
	T_EQ_U32(c.ftr_parity + c.rx_incomplete + c.rx_fcs_err, 0);
}

/*
 * One MISO bit in 200 chunks flipped, each way: frames are lost, but no
 * damaged frame is passed up and the order holds.
 */
static void
test_miso_flips(void)
{
	struct oa_tc6_counters c;

	T_ASSERT(traffic(200));
	report(&na);
	report(&nb);
	T_EQ_U32(na.bad, 0);
	T_EQ_U32(nb.bad, 0);
	T_ASSERT(na.flips > 0 && nb.flips > 0);
	oa_tc6_get_counters(&na.tc, &c);
	T_ASSERT(c.ftr_parity > 0);
	T_ASSERT(c.rx_fcs_err > 0);
	/* Losses stay rare: most frames still arrive. */
	T_ASSERT(na.got > NFRAMES * 9 / 10);
	T_ASSERT(nb.got > NFRAMES * 9 / 10);
}

static const struct t_case cases[] = {
	T_CASE(test_both_ways),
	T_CASE(test_miso_flips),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
