/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The remote node of the simulated wire. See peer.h.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "macphy_sim.h"
#include "peer.h"

/* Ethernet II header (IEEE 802.3 3.2) and the frame check sequence. */
#define ETH_HDR	     14
#define ETH_FCS	     4
#define ETH_TYPE_IP  0x0800
#define ETH_TYPE_ARP 0x0806

/* ARP for IPv4 over Ethernet (RFC 826): fixed 28-byte packet. */
#define ARP_LEN		28
#define ARP_HTYPE_ETHER 1
#define ARP_OP_REQUEST	1
#define ARP_OP_REPLY	2
#define ARP_OFF_OP	6
#define ARP_OFF_SHA	8
#define ARP_OFF_SPA	14
#define ARP_OFF_THA	18
#define ARP_OFF_TPA	24

/* IPv4 header fields (RFC 791 3.1). */
#define IP_HDR_MIN     20
#define IP_OFF_LEN     2
#define IP_OFF_FRAG    6
#define IP_OFF_TTL     8
#define IP_OFF_PROTO   9
#define IP_OFF_CKSUM   10
#define IP_OFF_SRC     12
#define IP_OFF_DST     16
#define IP_FRAG_MF     0x2000 /* more fragments */
#define IP_FRAG_OFFSET 0x1fff
#define IP_PROTO_ICMP  1
/* RFC 1700 recommends 64 as the default time to live. */
#define IP_TTL_DEFAULT 64

/* ICMP echo (RFC 792): type, code, checksum, identifier, sequence. */
#define ICMP_HDR	8
#define ICMP_OFF_CKSUM	2
#define ICMP_ECHO_REPLY 0
#define ICMP_ECHO	8

static const uint8_t peer_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };
static const uint8_t peer_ip[4] = { 192, 0, 2, 2 };
static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static uint16_t
get16(const uint8_t *p)
{
	return ((uint16_t)(p[0] << 8 | p[1]));
}

static void
put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

/*
 * The Internet checksum (RFC 1071): the ones' complement of the ones'
 * complement sum of the 16-bit words, an odd last byte padded with
 * zero. Over data that holds its own correct checksum it is 0.
 */
static uint16_t
cksum(const uint8_t *p, size_t len)
{
	uint32_t sum;
	size_t i;

	sum = 0;
	for (i = 0; i + 1 < len; i += 2)
		sum += get16(p + i);
	if (len % 2 != 0)
		sum += (uint32_t)p[len - 1] << 8;
	while (sum > 0xffff)
		sum = (sum & 0xffff) + (sum >> 16);
	return ((uint16_t)~sum);
}

/* An ARP request for our address; the reply in out, without FCS. */
static size_t
peer_arp(const struct sim_peer *p, const uint8_t *f, size_t len, uint8_t *out)
{
	const uint8_t *a;
	uint8_t *r;

	if (len < ETH_HDR + ARP_LEN)
		return (0);
	a = f + ETH_HDR;
	if (get16(a) != ARP_HTYPE_ETHER || get16(a + 2) != ETH_TYPE_IP ||
	    a[4] != 6 || a[5] != 4 || get16(a + ARP_OFF_OP) != ARP_OP_REQUEST ||
	    memcmp(a + ARP_OFF_TPA, p->ip, 4) != 0)
		return (0);

	/* RFC 826, "Packet Reception": swap the sender and target fields. */
	memcpy(out, a + ARP_OFF_SHA, 6);
	memcpy(out + 6, p->mac, 6);
	put16(out + 12, ETH_TYPE_ARP);
	r = out + ETH_HDR;
	memcpy(r, a, ARP_OFF_OP);
	put16(r + ARP_OFF_OP, ARP_OP_REPLY);
	memcpy(r + ARP_OFF_SHA, p->mac, 6);
	memcpy(r + ARP_OFF_SPA, p->ip, 4);
	memcpy(r + ARP_OFF_THA, a + ARP_OFF_SHA, 6);
	memcpy(r + ARP_OFF_TPA, a + ARP_OFF_SPA, 4);
	return (ETH_HDR + ARP_LEN);
}

/* An ICMP echo request to our address; the reply in out, without FCS. */
static size_t
peer_echo(const struct sim_peer *p, const uint8_t *f, size_t len, uint8_t *out)
{
	const uint8_t *ip, *icmp;
	size_t hlen, tlen;
	uint8_t *rip, *ricmp;

	if (memcmp(f, p->mac, 6) != 0 || len < ETH_HDR + IP_HDR_MIN)
		return (0);
	ip = f + ETH_HDR;
	hlen = 4u * (ip[0] & 0x0f);
	tlen = get16(ip + IP_OFF_LEN);
	/* The frame may be longer than the packet: padding (802.3 3.2.7). */
	if ((ip[0] >> 4) != 4 || hlen < IP_HDR_MIN || tlen < hlen + ICMP_HDR ||
	    tlen > len - ETH_HDR || cksum(ip, hlen) != 0)
		return (0);
	if (memcmp(ip + IP_OFF_DST, p->ip, 4) != 0 ||
	    ip[IP_OFF_PROTO] != IP_PROTO_ICMP ||
	    (get16(ip + IP_OFF_FRAG) & (IP_FRAG_MF | IP_FRAG_OFFSET)) != 0)
		return (0);
	icmp = ip + hlen;
	if (icmp[0] != ICMP_ECHO || icmp[1] != 0 ||
	    cksum(icmp, tlen - hlen) != 0)
		return (0);

	memcpy(out, f + 6, 6);
	memcpy(out + 6, p->mac, 6);
	put16(out + 12, ETH_TYPE_IP);
	rip = out + ETH_HDR;
	memcpy(rip, ip, tlen);
	memcpy(rip + IP_OFF_SRC, p->ip, 4);
	memcpy(rip + IP_OFF_DST, ip + IP_OFF_SRC, 4);
	rip[IP_OFF_TTL] = IP_TTL_DEFAULT;
	put16(rip + IP_OFF_CKSUM, 0);
	put16(rip + IP_OFF_CKSUM, cksum(rip, hlen));
	/* RFC 792, "Echo or Echo Reply Message": same data, type 0. */
	ricmp = rip + hlen;
	ricmp[0] = ICMP_ECHO_REPLY;
	put16(ricmp + ICMP_OFF_CKSUM, 0);
	put16(ricmp + ICMP_OFF_CKSUM, cksum(ricmp, tlen - hlen));
	return (ETH_HDR + tlen);
}

size_t
sim_peer_answer(struct sim_peer *p, const uint8_t *frame, size_t len,
    uint8_t *out)
{
	size_t n;

	n = 0;
	if (len >= ETH_HDR + ETH_FCS && len <= SIM_WIRE_MAX) {
		len -= ETH_FCS;
		switch (get16(frame + 12)) {
		case ETH_TYPE_ARP:
			if (memcmp(frame, bcast, 6) == 0 ||
			    memcmp(frame, p->mac, 6) == 0)
				n = peer_arp(p, frame, len, out);
			if (n != 0)
				p->arp_replies++;
			break;
		case ETH_TYPE_IP:
			n = peer_echo(p, frame, len, out);
			if (n != 0)
				p->echo_replies++;
			break;
		default:
			break;
		}
	}
	if (n == 0) {
		p->ignored++;
		return (0);
	}
	return (sim_wire_frame(out, n, out));
}

/* The simulator's wire callback: called from inside sim_xfer(). */
static void
peer_wire(void *arg, const uint8_t *frame, size_t len)
{
	struct sim_peer *p = arg;
	uint8_t lost[SIM_WIRE_MAX];
	unsigned int slot;
	size_t n;

	if (p->qcount == SIM_PEER_QLEN) {
		if (sim_peer_answer(p, frame, len, lost) != 0)
			p->dropped++;
		return;
	}
	slot = (p->qhead + p->qcount) % SIM_PEER_QLEN;
	n = sim_peer_answer(p, frame, len, p->q[slot]);
	if (n == 0)
		return;
	p->qlen[slot] = n;
	p->qcount++;
}

void
sim_peer_init(struct sim_peer *p, struct macphy_sim *s)
{
	memset(p, 0, sizeof(*p));
	p->sim = s;
	memcpy(p->mac, peer_mac, sizeof(p->mac));
	memcpy(p->ip, peer_ip, sizeof(p->ip));
	sim_set_wire(s, peer_wire, p);
}

void
sim_peer_run(struct sim_peer *p)
{
	while (p->qcount > 0) {
		sim_wire_rx(p->sim, p->q[p->qhead], p->qlen[p->qhead]);
		p->qhead = (p->qhead + 1) % SIM_PEER_QLEN;
		p->qcount--;
	}
}
