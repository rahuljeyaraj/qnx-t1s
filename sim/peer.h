/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * A remote node on the simulated MAC-PHY's wire: MAC 02:00:00:00:00:02,
 * IPv4 address 192.0.2.2. It answers ARP requests for its address (RFC
 * 826) and ICMP echo requests to it (RFC 792), and ignores every other
 * frame. With it, the driver built with the simulator can be pinged
 * without any 10BASE-T1S hardware.
 *
 * Written from the RFCs only, like the simulator: RFC 826 (ARP), RFC
 * 791 (IPv4), RFC 792 (ICMP), RFC 1071 (the Internet checksum).
 *
 * Plain C99, test code. The caller owns the memory. Not thread-safe:
 * the caller serialises all calls with those on the simulator.
 */

#ifndef SIM_PEER_H
#define SIM_PEER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "macphy_sim.h"

/* Replies the peer holds until sim_peer_run() delivers them. */
#define SIM_PEER_QLEN 4

struct sim_peer {
	struct macphy_sim *sim;
	uint8_t mac[6];
	uint8_t ip[4];

	/* Replies waiting for the wire, padded and with their FCS. */
	uint8_t q[SIM_PEER_QLEN][SIM_WIRE_MAX];
	size_t qlen[SIM_PEER_QLEN];
	unsigned int qhead;
	unsigned int qcount;

	/* Counters for the tests, since sim_peer_init(). */
	uint32_t arp_replies;  /* ARP replies built */
	uint32_t echo_replies; /* ICMP echo replies built */
	uint32_t ignored;      /* frames not answered */
	uint32_t dropped;      /* replies lost: the queue was full */
};

/*
 * Sets the peer up with its address and attaches it to s's wire, which
 * replaces any other wire callback (sim_set_wire()).
 */
void sim_peer_init(struct sim_peer *p, struct macphy_sim *s);

/*
 * The answer to one frame as it comes off the wire, FCS included: an ARP
 * reply or an ICMP echo reply, padded and with its FCS, in out (at least
 * SIM_WIRE_MAX bytes). Returns its length, or 0 if the frame gets no
 * answer. Updates the counters only.
 */
size_t sim_peer_answer(struct sim_peer *p, const uint8_t *frame, size_t len,
    uint8_t *out);

/*
 * Puts the queued replies on the simulator's wire (sim_wire_rx()). The
 * simulator calls the peer from inside sim_xfer() and must not be fed
 * a frame from there, so the caller runs this after each sim_xfer().
 */
void sim_peer_run(struct sim_peer *p);

#endif /* SIM_PEER_H */
