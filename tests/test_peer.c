/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests for the simulated remote node: its ARP and ICMP echo replies
 * byte by byte, the frames it must ignore, and the peer answering
 * through the simulated MAC-PHY and the TC6 core. The expected frames
 * were built and their checksums and FCS computed separately from the
 * code under test (RFC 826, 791, 792, 1071; IEEE 802.3 3.2.8, 3.2.9).
 */

#include <stdint.h>
#include <string.h>

#include "macphy_sim.h"
#include "oa_tc6.h"
#include "peer.h"
#include "t.h"

/*
 * Who has 192.0.2.2, tell 192.0.2.1 (02:00:00:00:00:01), as on the wire:
 * 42 bytes, padded to 60, then the FCS.
 */
static const uint8_t arp_req[64] = {
	0xff,
	0xff,
	0xff,
	0xff,
	0xff,
	0xff,
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x01,
	0x08,
	0x06,
	0x00,
	0x01,
	0x08,
	0x00,
	0x06,
	0x04,
	0x00,
	0x01,
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x01,
	0xc0,
	0x00,
	0x02,
	0x01,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0xc0,
	0x00,
	0x02,
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x51,
	0xa7,
	0x8d,
	0x1c,
};

/* 192.0.2.2 is at 02:00:00:00:00:02. */
static const uint8_t arp_rep[64] = {
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x01,
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x02,
	0x08,
	0x06,
	0x00,
	0x01,
	0x08,
	0x00,
	0x06,
	0x04,
	0x00,
	0x02,
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x02,
	0xc0,
	0x00,
	0x02,
	0x02,
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x01,
	0xc0,
	0x00,
	0x02,
	0x01,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0xb8,
	0x35,
	0xd9,
	0x6a,
};

/*
 * Echo request 192.0.2.1 -> 192.0.2.2: IP ID 0x1234, DF, TTL 63; ICMP
 * identifier 0x0042, sequence 1, 9 bytes of data (an odd length, for
 * the checksum's last byte). 51 bytes, padded to 60, then the FCS.
 */
static const uint8_t echo_req[64] = {
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x02,
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x01,
	0x08,
	0x00,
	0x45,
	0x00,
	0x00,
	0x25,
	0x12,
	0x34,
	0x40,
	0x00,
	0x3f,
	0x01,
	0xa5,
	0xa0,
	0xc0,
	0x00,
	0x02,
	0x01,
	0xc0,
	0x00,
	0x02,
	0x02,
	0x08,
	0x00,
	0xfd,
	0x26,
	0x00,
	0x42,
	0x00,
	0x01,
	0x61,
	0x62,
	0x63,
	0x64,
	0x65,
	0x66,
	0x67,
	0x68,
	0x69,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x15,
	0x1c,
	0xe9,
	0xe2,
};

/* The reply: addresses swapped, TTL 64, ICMP type 0, new checksums. */
static const uint8_t echo_rep[64] = {
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x01,
	0x02,
	0x00,
	0x00,
	0x00,
	0x00,
	0x02,
	0x08,
	0x00,
	0x45,
	0x00,
	0x00,
	0x25,
	0x12,
	0x34,
	0x40,
	0x00,
	0x40,
	0x01,
	0xa4,
	0xa0,
	0xc0,
	0x00,
	0x02,
	0x02,
	0xc0,
	0x00,
	0x02,
	0x01,
	0x00,
	0x00,
	0x05,
	0x27,
	0x00,
	0x42,
	0x00,
	0x01,
	0x61,
	0x62,
	0x63,
	0x64,
	0x65,
	0x66,
	0x67,
	0x68,
	0x69,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x00,
	0x01,
	0xd8,
	0xf0,
	0x12,
};

/* Frame lengths as the host sends them: no padding, no FCS. */
#define ARP_REQ_LEN  42
#define ECHO_REQ_LEN 51

static struct macphy_sim sim;
static struct sim_peer peer;
static struct oa_tc6 tc;
static bool peer_runs; /* the bus runs the peer after each transfer */

static uint8_t got[8][OA_TC6_RX_FRAME_MAX];
static size_t got_len[8];
static unsigned int ngot;

static int
bus_xfer(void *arg, const uint8_t *tx, uint8_t *rx, size_t len)
{
	int error;

	error = sim_xfer(arg, tx, rx, len);
	if (peer_runs)
		sim_peer_run(&peer);
	return (error);
}

static void
bus_delay_us(void *arg, uint32_t us)
{
	sim_delay_us(arg, us);
}

static const struct oa_tc6_bus_ops bus = {
	.xfer = bus_xfer,
	.delay_us = bus_delay_us,
};

static void
frame_rx(void *arg, const uint8_t *buf, size_t len)
{
	(void)arg;
	if (ngot < 8) {
		memcpy(got[ngot], buf, len);
		got_len[ngot] = len;
	}
	ngot++;
}

static void
frame_tx_done(void *arg, int error)
{
	(void)arg;
	T_EQ_U32((uint32_t)error, 0);
}

static const struct oa_tc6_frame_ops fops = {
	.rx_frame = frame_rx,
	.tx_done = frame_tx_done,
};

/* Feeds one frame to the peer; true if it answered with want. */
static bool
answers(const uint8_t *frame, const uint8_t *want)
{
	uint8_t out[SIM_WIRE_MAX];
	size_t n;

	n = sim_peer_answer(&peer, frame, 64, out);
	if (!T_EQ_U32((uint32_t)n, 64))
		return (false);
	return (T_EQ_BYTES(out, want, 64));
}

/* Feeds one frame to the peer; true if it gave no answer. */
static bool
ignores(const uint8_t *frame)
{
	uint8_t out[SIM_WIRE_MAX];
	uint32_t before;
	bool ok;

	before = peer.ignored;
	ok = T_EQ_U32((uint32_t)sim_peer_answer(&peer, frame, 64, out), 0);
	return (T_EQ_U32(peer.ignored, before + 1) && ok);
}

static void
setup(void)
{
	sim_init(&sim);
	sim_peer_init(&peer, &sim);
	peer_runs = true;
	ngot = 0;
}

static void
test_arp(void)
{
	setup();
	answers(arp_req, arp_rep);
	T_EQ_U32(peer.arp_replies, 1);
	T_EQ_U32(peer.echo_replies, 0);
	T_EQ_U32(peer.ignored, 0);
}

/* A request sent to the peer's own address is answered too. */
static void
test_arp_unicast(void)
{
	uint8_t f[64];

	setup();
	memcpy(f, arp_req, sizeof(f));
	memcpy(f, (const uint8_t[]) { 2, 0, 0, 0, 0, 2 }, 6);
	answers(f, arp_rep);
}

static void
test_arp_ignored(void)
{
	uint8_t f[64];
	uint8_t out[SIM_WIRE_MAX];

	setup();
	/* Asks for another address. */
	memcpy(f, arp_req, sizeof(f));
	f[41] = 3;
	ignores(f);
	/* A reply, not a request. */
	memcpy(f, arp_req, sizeof(f));
	f[21] = 2;
	ignores(f);
	/* Not Ethernet hardware addresses. */
	memcpy(f, arp_req, sizeof(f));
	f[15] = 6;
	ignores(f);
	/* Not IPv4 protocol addresses. */
	memcpy(f, arp_req, sizeof(f));
	f[16] = 0x86;
	f[17] = 0xdd;
	ignores(f);
	/* Sent to another station. */
	memcpy(f, arp_req, sizeof(f));
	f[5] = 3;
	ignores(f);
	/* Another EtherType. */
	memcpy(f, arp_req, sizeof(f));
	f[13] = 0x07;
	ignores(f);
	/* Too short to hold the ARP packet and an FCS. */
	T_EQ_U32((uint32_t)sim_peer_answer(&peer, arp_req, 45, out), 0);
	T_EQ_U32(peer.arp_replies, 0);
}

static void
test_echo(void)
{
	setup();
	answers(echo_req, echo_rep);
	T_EQ_U32(peer.echo_replies, 1);
	T_EQ_U32(peer.arp_replies, 0);
	T_EQ_U32(peer.ignored, 0);
}

/*
 * Each change below keeps the IP header checksum right (adjusted by
 * hand, RFC 1071 2(4)) unless the point is a wrong checksum, so that
 * only the field under test makes the peer ignore the frame.
 */
static void
test_echo_ignored(void)
{
	uint8_t f[64];

	setup();
	/* To another station's MAC address. */
	memcpy(f, echo_req, sizeof(f));
	f[5] = 3;
	ignores(f);
	/* To another IP address: 192.0.2.3, checksum 0xa5a0 - 1. */
	memcpy(f, echo_req, sizeof(f));
	f[33] = 3;
	f[25] = 0x9f;
	ignores(f);
	/* IP header checksum wrong. */
	memcpy(f, echo_req, sizeof(f));
	f[25] ^= 1;
	ignores(f);
	/* ICMP checksum wrong: one data byte changed. */
	memcpy(f, echo_req, sizeof(f));
	f[42] ^= 1;
	ignores(f);
	/* A fragment: MF instead of DF, checksum 0xa5a0 + 0x2000. */
	memcpy(f, echo_req, sizeof(f));
	f[20] = 0x20;
	f[24] = 0xc5;
	ignores(f);
	/* UDP, not ICMP: checksum 0xa5a0 - 0x10. */
	memcpy(f, echo_req, sizeof(f));
	f[23] = 17;
	f[25] = 0x90;
	ignores(f);
	/* IP version 6 in the version field: checksum 0xa5a0 - 0x2000. */
	memcpy(f, echo_req, sizeof(f));
	f[14] = 0x65;
	f[24] = 0x85;
	ignores(f);
	/* Total length beyond the frame: 0x0100, checksum 0xa5a0 - 0xdb. */
	memcpy(f, echo_req, sizeof(f));
	f[16] = 0x01;
	f[17] = 0x00;
	f[24] = 0xa4;
	f[25] = 0xc5;
	ignores(f);
	/*
	 * An echo reply, not a request: echo_rep sent back to the peer with
	 * its IP addresses swapped, which leaves both checksums right.
	 */
	memcpy(f, echo_rep, sizeof(f));
	memcpy(f, (const uint8_t[]) { 2, 0, 0, 0, 0, 2 }, 6);
	memcpy(f + 26, (const uint8_t[]) { 192, 0, 2, 1, 192, 0, 2, 2 }, 8);
	ignores(f);
	T_EQ_U32(peer.echo_replies, 0);
}

static void
write_ok(uint32_t regid, uint32_t val)
{
	T_ASSERT(oa_tc6_write(&tc, regid, val) == 0);
}

/*
 * The chip as the driver sets it up: RESETC cleared; CONFIG0 = SYNC,
 * RFA = 01, 64-byte chunks; MAC transmit and receive on; specific
 * address 1 = 02:00:00:00:00:01 (LAN8650/1 data sheet 11.1.5, 11.2.1,
 * 6.4.4).
 */
static void
setup_core(void)
{
	setup();
	T_ASSERT(oa_tc6_init(&tc, &bus, &sim, &fops, NULL) == 0);
	write_ok(OA_TC6_STATUS0, OA_TC6_STATUS0_RESETC);
	write_ok(OA_TC6_CONFIG0, 0x00009006);
	write_ok(OA_TC6_REGID(1, 0x0000), 0x0000000c);
	write_ok(OA_TC6_REGID(1, 0x0022), 0x00000002);
	write_ok(OA_TC6_REGID(1, 0x0023), 0x00000100);
}

/* Sends one frame and services until it is gone and nothing is left. */
static void
send(const uint8_t *frame, size_t len)
{
	struct oa_tc6_status st;
	unsigned int i;

	T_ASSERT(oa_tc6_tx_frame(&tc, frame, len) == 0);
	for (i = 0; i < 8; i++) {
		T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == 0);
		if (!oa_tc6_tx_pending(&tc) && st.rca == 0 &&
		    !sim_irq_asserted(&sim))
			break;
	}
	T_ASSERT(!oa_tc6_tx_pending(&tc));
}

/*
 * ARP and ping through the core: the host's frame goes to the wire, the
 * peer's reply comes back through the receive buffer. The core removes
 * the FCS but not the padding.
 */
static void
test_through_core(void)
{
	setup_core();
	send(arp_req, ARP_REQ_LEN);
	T_EQ_U32(ngot, 1);
	T_EQ_U32((uint32_t)got_len[0], 60);
	T_EQ_BYTES(got[0], arp_rep, 60);
	send(echo_req, ECHO_REQ_LEN);
	T_EQ_U32(ngot, 2);
	T_EQ_U32((uint32_t)got_len[1], 60);
	T_EQ_BYTES(got[1], echo_rep, 60);
	T_EQ_U32(peer.arp_replies, 1);
	T_EQ_U32(peer.echo_replies, 1);
	T_EQ_U32(peer.dropped, 0);
}

/*
 * Replies wait in the peer until sim_peer_run(); a fifth one while four
 * wait is lost and counted.
 */
static void
test_queue(void)
{
	struct oa_tc6_status st;
	unsigned int i;

	setup_core();
	peer_runs = false;
	for (i = 0; i < SIM_PEER_QLEN + 1; i++)
		send(arp_req, ARP_REQ_LEN);
	T_EQ_U32(ngot, 0);
	T_EQ_U32(peer.arp_replies, SIM_PEER_QLEN + 1);
	T_EQ_U32(peer.dropped, 1);
	T_EQ_U32(peer.qcount, SIM_PEER_QLEN);
	sim_peer_run(&peer);
	T_EQ_U32(peer.qcount, 0);
	T_ASSERT(sim_irq_asserted(&sim));
	for (i = 0; i < 8 && ngot < SIM_PEER_QLEN; i++)
		T_ASSERT(oa_tc6_service(&tc, OA_TC6_MAX_BURST, &st) == 0);
	T_EQ_U32(ngot, SIM_PEER_QLEN);
	for (i = 0; i < SIM_PEER_QLEN; i++)
		T_EQ_BYTES(got[i], arp_rep, 60);
}

static const struct t_case cases[] = {
	T_CASE(test_arp),
	T_CASE(test_arp_unicast),
	T_CASE(test_arp_ignored),
	T_CASE(test_echo),
	T_CASE(test_echo_ignored),
	T_CASE(test_through_core),
	T_CASE(test_queue),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
