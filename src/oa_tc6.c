/*
 * SPDX-FileCopyrightText: The Apache Software Foundation
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 *
 * Ported from Apache NuttX drivers/net/oa_tc6/oa_tc6.c (commit
 * 10334173310f). Changed for QNX io-sock; see git history for details.
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 */

/*
 * TC6 protocol core: control and data transactions. See oa_tc6.h for the
 * rules every function follows. Section numbers refer to the OPEN
 * Alliance 10BASE-T1x MAC-PHY Serial Interface specification, version
 * 1.1, unless another document is named.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "oa_tc6.h"

/* A control transaction is sent at most this often (TC6 7.5.1). */
#define OA_TC6_CTRL_TRIES 2

/*
 * Waiting for the end of a reset: poll STATUS0.RESETC this often, this
 * many times. TC6 and the LAN8650/1 data sheet give no reset time.
 */
#define OA_TC6_RESET_POLL_US 1000
#define OA_TC6_RESET_POLLS   50

/*
 * Data transactions in a row the chip may answer with a bad-header
 * footer before oa_tc6_service() gives up, and times a frame is sent
 * again from its start before it is dropped.
 */
#define OA_TC6_DATA_TRIES  2
#define OA_TC6_TX_RESTARTS 3

/* What the footers of one data transaction said, as a whole. */
enum oa_tc6_xact {
	OA_TC6_XACT_OK,
	OA_TC6_XACT_HDRB,   /* the chip saw a bad header: stopped there */
	OA_TC6_XACT_UNSYNC, /* SYNC = 0: the chip must be configured */
};

/*
 * CRC-32 of IEEE 802.3 3.2.9 in its bit-reflected form, polynomial
 * 0xEDB88320, four bits at a time.
 */
static const uint32_t oa_tc6_crc_tab[16] = { 0x00000000u, 0x1db71064u,
	0x3b6e20c8u, 0x26d930acu, 0x76dc4190u, 0x6b6b51f4u, 0x4db26158u,
	0x5005713cu, 0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
	0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu };

/* Every word on the wire is big-endian, most significant bit first (7.1). */
static void
oa_tc6_put_be32(uint8_t *p, uint32_t w)
{
	p[0] = (uint8_t)(w >> 24);
	p[1] = (uint8_t)(w >> 16);
	p[2] = (uint8_t)(w >> 8);
	p[3] = (uint8_t)w;
}

static uint32_t
oa_tc6_get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	    (uint32_t)p[2] << 8 | (uint32_t)p[3]);
}

/*
 * One control command in a transaction of its own (TC6 7.4): the header,
 * n register words (each followed by its complement when protected) and
 * one more word, during which the chip sends the last echoed or read
 * word. MISO runs one word behind MOSI, and its first word is not valid.
 *
 * A write passes wvals and a read passes rvals; the other is NULL. rvals
 * is filled only on success. A header the chip reports as bad
 * (0xC0000001 in place of the echo, 7.5.1) means the chip ignored the
 * command, so the whole transaction is sent once more.
 */
static int
oa_tc6_ctrl(struct oa_tc6 *tc, uint32_t regid, unsigned int n,
    const uint32_t *wvals, uint32_t *rvals)
{
	uint32_t hdr, echo, v;
	size_t i, nw, len;
	bool wnr;
	int error, try;

	if ((wvals == NULL) == (rvals == NULL) || n == 0 ||
	    n > OA_TC6_CTRL_MAX_REGS || (regid & ~OA_TC6_REGID_VALID) != 0)
		return (EINVAL);

	wnr = wvals != NULL;
	nw = tc->prot ? 2 * (size_t)n : n;
	len = 4 * (nw + 2);
	hdr = oa_tc6_ctrl_hdr(wnr, OA_TC6_REGID_MMS(regid),
	    OA_TC6_REGID_ADDR(regid), n);
	memset(tc->tx, 0, len);
	oa_tc6_put_be32(tc->tx, hdr);
	for (i = 0; wnr && i < n; i++) {
		if (tc->prot) {
			oa_tc6_put_be32(&tc->tx[4 * (1 + 2 * i)], wvals[i]);
			oa_tc6_put_be32(&tc->tx[4 * (2 + 2 * i)], ~wvals[i]);
		} else {
			oa_tc6_put_be32(&tc->tx[4 * (1 + i)], wvals[i]);
		}
	}

	for (try = 1;; try++) {
		error = tc->bus->xfer(tc->bus_arg, tc->tx, tc->rx, len);
		if (error != 0) {
			tc->cnt.bus_errors++;
			return (error);
		}
		echo = oa_tc6_get_be32(&tc->rx[4]);
		if (echo != OA_TC6_HDR_BAD_WORD)
			break;
		tc->cnt.ctrl_hdr_bad++;
		if (try == OA_TC6_CTRL_TRIES)
			return (EIO);
	}
	if (echo != hdr) {
		tc->cnt.ctrl_echo_err++;
		return (EIO);
	}

	/*
	 * The chip echoes write data as it received it (7.4.2, 7.4.4), so
	 * after a difference the register may not hold what was sent.
	 */
	if (wnr) {
		if (memcmp(&tc->rx[8], &tc->tx[4], 4 * nw) != 0) {
			tc->cnt.ctrl_echo_err++;
			return (EIO);
		}
		return (0);
	}

	/* A protected value must be followed by its complement (7.4.4). */
	for (i = 0; tc->prot && i < n; i++) {
		v = oa_tc6_get_be32(&tc->rx[4 * (2 + 2 * i)]);
		if ((v ^ oa_tc6_get_be32(&tc->rx[4 * (3 + 2 * i)])) !=
		    0xffffffffu) {
			tc->cnt.ctrl_prot_err++;
			return (EIO);
		}
	}
	for (i = 0; i < n; i++)
		rvals[i] = oa_tc6_get_be32(
		    &tc->rx[4 * (2 + (tc->prot ? 2 * i : i))]);
	return (0);
}

/*
 * Waits for STATUS0.RESETC (9.2.8.8). A chip still in reset may not
 * answer at all, so failed reads only mean "not yet".
 */
static int
oa_tc6_wait_resetc(struct oa_tc6 *tc)
{
	uint32_t st;
	int error, i;

	for (i = 0; i < OA_TC6_RESET_POLLS; i++) {
		tc->bus->delay_us(tc->bus_arg, OA_TC6_RESET_POLL_US);
		error = oa_tc6_read(tc, OA_TC6_STATUS0, &st);
		if (error == 0 && (st & OA_TC6_STATUS0_RESETC) != 0)
			return (0);
		if (error != 0 && error != EIO)
			return (error);
	}
	return (ETIMEDOUT);
}

static uint32_t
oa_tc6_crc32(const uint8_t *p, size_t n)
{
	uint32_t c;

	c = 0xffffffffu;
	while (n-- > 0) {
		c ^= *p++;
		c = (c >> 4) ^ oa_tc6_crc_tab[c & 0xf];
		c = (c >> 4) ^ oa_tc6_crc_tab[c & 0xf];
	}
	return (~c);
}

/* The FCS is sent least significant byte first (IEEE 802.3 3.2.9). */
static bool
oa_tc6_fcs_ok(const uint8_t *frame, size_t len)
{
	uint32_t fcs;

	fcs = oa_tc6_crc32(frame, len - OA_TC6_FCS_LEN);
	return (frame[len - 4] == (uint8_t)fcs &&
	    frame[len - 3] == (uint8_t)(fcs >> 8) &&
	    frame[len - 2] == (uint8_t)(fcs >> 16) &&
	    frame[len - 1] == (uint8_t)(fcs >> 24));
}

static unsigned int
oa_tc6_umin(unsigned int a, unsigned int b)
{
	return (a < b ? a : b);
}

/* The pending frame is done with: handed over (error 0) or given up. */
static void
oa_tc6_tx_finish(struct oa_tc6 *tc, int error)
{
	tc->tx_pending = false;
	if (error == 0)
		tc->cnt.tx_frames++;
	else
		tc->cnt.tx_dropped++;
	tc->frame->tx_done(tc->frame_arg, error);
}

/*
 * The chip dropped the frame it was receiving from us (7.5.1, 7.5.2,
 * 7.6). The frame is still here, so it is sent again from its start, as
 * 7.5.1 allows, but only a few times. Without the sequence bit (SEQ,
 * 7.3.6), which the LAN8650/1 does not have, there is no way to resume
 * it in the middle.
 */
static void
oa_tc6_tx_rewind(struct oa_tc6 *tc)
{
	if (!tc->tx_pending || tc->tx_off == 0)
		return;
	tc->tx_off = 0;
	tc->cnt.tx_restarts++;
	if (++tc->tx_restarts > OA_TC6_TX_RESTARTS)
		oa_tc6_tx_finish(tc, EIO);
}

/*
 * The chip has transmit chunk i of the last transaction. Returns true if
 * that was the end of the frame.
 */
static bool
oa_tc6_tx_taken(struct oa_tc6 *tc, unsigned int i)
{
	if (tc->tx_end[i] == 0)
		return (false);
	tc->tx_off = tc->tx_end[i];
	return (tc->tx_off == tc->tx_len);
}

/* A frame being received is lost before its end. */
static void
oa_tc6_rx_drop(struct oa_tc6 *tc)
{
	if (tc->rx_active) {
		tc->rx_active = false;
		tc->cnt.rx_incomplete++;
	}
}

/* Bytes of the frame being received; a frame too long is marked so. */
static void
oa_tc6_rx_add(struct oa_tc6 *tc, const uint8_t *p, size_t n)
{
	if (tc->rx_len + n > OA_TC6_RX_FRAME_MAX) {
		tc->rx_len = OA_TC6_RX_FRAME_MAX + 1;
		return;
	}
	memcpy(&tc->rx_frame[tc->rx_len], p, n);
	tc->rx_len += n;
}

/*
 * The end of a received frame. The MAC-PHY keeps the FCS on frames it
 * passes up (LAN8650/1 data sheet DS60001734E, 11.2.2: MAC_NCFGR.RFCS is
 * 0). Checking it catches damage on MISO, which the footer parity does
 * not cover (7.3.1); the MAC has already dropped frames that were bad on
 * the wire.
 */
static void
oa_tc6_rx_end(struct oa_tc6 *tc, bool fd)
{
	tc->rx_active = false;
	if (fd) {
		tc->cnt.rx_fd++;
		return;
	}
	if (tc->rx_len < OA_TC6_RX_FRAME_MIN ||
	    tc->rx_len > OA_TC6_RX_FRAME_MAX) {
		tc->cnt.rx_len_err++;
		return;
	}
	if (!oa_tc6_fcs_ok(tc->rx_frame, tc->rx_len)) {
		tc->cnt.rx_fcs_err++;
		return;
	}
	tc->cnt.rx_frames++;
	tc->frame->rx_frame(tc->frame_arg, tc->rx_frame,
	    tc->rx_len - OA_TC6_FCS_LEN);
}

/*
 * The receive half of one chunk with a good footer (7.3.7). A frame
 * starts at word SWO when SV = 1 and ends at byte EBO when EV = 1. With
 * both set, EBO < 4 * SWO means the end of one frame followed by the
 * start of the next; otherwise the whole frame is in this chunk. Data
 * with no frame started is skipped until the next start.
 */
static void
oa_tc6_rx_chunk(struct oa_tc6 *tc, const uint8_t *pay, uint32_t ftr)
{
	unsigned int so, eb;
	bool sv, ev, fd, ends;

	if ((ftr & OA_TC6_FTR_DV) == 0)
		return;
	sv = (ftr & OA_TC6_FTR_SV) != 0;
	ev = (ftr & OA_TC6_FTR_EV) != 0;
	fd = (ftr & OA_TC6_FTR_FD) != 0;
	so = sv ? 4 * OA_TC6_GET(ftr, OA_TC6_FTR_SWO) : 0;
	eb = OA_TC6_GET(ftr, OA_TC6_FTR_EBO);
	ends = ev && (!sv || eb < so);

	if (ends) {
		if (tc->rx_active) {
			oa_tc6_rx_add(tc, pay, eb + 1);
			oa_tc6_rx_end(tc, fd);
		}
	} else if (!sv && tc->rx_active) {
		oa_tc6_rx_add(tc, pay, OA_TC6_CHUNK_PAYLOAD);
	}
	if (!sv)
		return;
	oa_tc6_rx_drop(tc);
	tc->rx_active = true;
	tc->rx_len = 0;
	if (ev && !ends) {
		oa_tc6_rx_add(tc, pay + so, eb + 1 - so);
		oa_tc6_rx_end(tc, fd);
	} else {
		oa_tc6_rx_add(tc, pay + so, OA_TC6_CHUNK_PAYLOAD - so);
	}
}

/*
 * How many chunks the next data transaction has, and how many of them
 * carry transmit data (*ntx). Transmit data needs credit: never more
 * chunks than the last footer's TXC (7.3.7), and none while that footer
 * is unknown or showed SYNC = 0 (7.6). Receive data is read as far as
 * the last footer's RCA. first asks for at least one chunk.
 */
static unsigned int
oa_tc6_plan(const struct oa_tc6 *tc, unsigned int budget, bool first,
    unsigned int *ntx)
{
	unsigned int n, left;

	n = 0;
	*ntx = 0;
	if (tc->ftr_known && tc->sync) {
		if (tc->tx_pending) {
			left = (unsigned int)((tc->tx_len - tc->tx_off +
						  OA_TC6_CHUNK_PAYLOAD - 1) /
			    OA_TC6_CHUNK_PAYLOAD);
			*ntx = oa_tc6_umin(left, tc->txc);
		}
		n = *ntx > tc->rca ? *ntx : tc->rca;
	}
	if (first && n == 0)
		n = 1;
	n = oa_tc6_umin(n, oa_tc6_umin(budget, OA_TC6_MAX_BURST));
	*ntx = oa_tc6_umin(*ntx, n);
	return (n);
}

/*
 * Fills n chunks (7.3.2, 7.3.6). The pending frame starts at SWO 0 of a
 * fresh chunk and the chunk that ends it holds nothing else, so no chunk
 * ever carries two frames: the workaround for LAN8650/1 silicon erratum
 * s4, in which transmission can stop after a chunk that held the end of
 * one frame and the start of the next. NORX stays 0: the core always
 * has room for received data, since each frame goes up as soon as it
 * ends. There is no padding and no FCS; the MAC adds both.
 */
static size_t
oa_tc6_build(struct oa_tc6 *tc, unsigned int n, unsigned int ntx)
{
	uint8_t *c;
	uint32_t flags;
	size_t off, len;
	unsigned int i, ebo;

	off = tc->tx_off;
	for (i = 0; i < n; i++) {
		c = &tc->tx[i * OA_TC6_CHUNK_SIZE];
		memset(c + 4, 0, OA_TC6_CHUNK_PAYLOAD);
		flags = 0;
		ebo = 0;
		tc->tx_end[i] = 0;
		if (i < ntx) {
			len = tc->tx_len - off;
			if (len > OA_TC6_CHUNK_PAYLOAD)
				len = OA_TC6_CHUNK_PAYLOAD;
			flags = OA_TC6_HDR_DV;
			if (off == 0)
				flags |= OA_TC6_HDR_SV;
			if (off + len == tc->tx_len) {
				flags |= OA_TC6_HDR_EV;
				ebo = (unsigned int)len - 1;
			}
			memcpy(c + 4, &tc->tx_frame[off], len);
			off += len;
			tc->tx_end[i] = (uint16_t)off;
		}
		oa_tc6_put_be32(c, oa_tc6_data_hdr(flags, 0, ebo));
	}
	return ((size_t)n * OA_TC6_CHUNK_SIZE);
}

/*
 * Reads the footers of the n chunks just exchanged, in order.
 *
 * A footer with bad parity (8.5.2) tells nothing about its chunk: the
 * receive frame in progress is lost, and the credit and RCA are unknown
 * until the next good footer. Damage on MISO does not change what the
 * chip read on MOSI, so its transmit data counts as taken.
 *
 * HDRB set (7.5.1): the chip ignored this chunk and everything after it,
 * dropped the frame it was receiving and ended the one it was sending.
 * SYNC = 0 (7.6): the chip was reset and ignores frame data. Either way
 * the rest of the transaction is meaningless.
 *
 * *tx_done is set when the chip has the end of the pending frame.
 */
static enum oa_tc6_xact
oa_tc6_parse(struct oa_tc6 *tc, unsigned int n, struct oa_tc6_status *st,
    bool *tx_done)
{
	const uint8_t *c;
	uint32_t ftr;
	unsigned int i;

	for (i = 0; i < n; i++) {
		c = &tc->rx[i * OA_TC6_CHUNK_SIZE];
		ftr = oa_tc6_get_be32(c + OA_TC6_CHUNK_PAYLOAD);
		if (!oa_tc6_parity_ok(ftr)) {
			tc->cnt.ftr_parity++;
			tc->ftr_known = false;
			oa_tc6_rx_drop(tc);
			if (oa_tc6_tx_taken(tc, i))
				*tx_done = true;
			continue;
		}
		if ((ftr & OA_TC6_FTR_EXST) != 0)
			st->exst = true;
		if ((ftr & OA_TC6_FTR_HDRB) != 0) {
			tc->cnt.data_hdr_bad++;
			st->hdrb = true;
			tc->ftr_known = false;
			oa_tc6_rx_drop(tc);
			if (!*tx_done)
				oa_tc6_tx_rewind(tc);
			return (OA_TC6_XACT_HDRB);
		}
		tc->ftr_known = true;
		tc->txc = OA_TC6_GET(ftr, OA_TC6_FTR_TXC);
		tc->rca = OA_TC6_GET(ftr, OA_TC6_FTR_RCA);
		tc->sync = (ftr & OA_TC6_FTR_SYNC) != 0;
		if (!tc->sync) {
			tc->cnt.data_unsynced++;
			oa_tc6_rx_drop(tc);
			if (!*tx_done)
				oa_tc6_tx_rewind(tc);
			return (OA_TC6_XACT_UNSYNC);
		}
		if (oa_tc6_tx_taken(tc, i))
			*tx_done = true;
		oa_tc6_rx_chunk(tc, c, ftr);
	}
	return (OA_TC6_XACT_OK);
}

int
oa_tc6_init(struct oa_tc6 *tc, const struct oa_tc6_bus_ops *bus, void *bus_arg,
    const struct oa_tc6_frame_ops *frame, void *frame_arg)
{
	if (tc == NULL || bus == NULL || bus->xfer == NULL ||
	    bus->delay_us == NULL)
		return (EINVAL);
	if (frame != NULL &&
	    (frame->rx_frame == NULL || frame->tx_done == NULL))
		return (EINVAL);
	memset(tc, 0, sizeof(*tc));
	tc->bus = bus;
	tc->bus_arg = bus_arg;
	tc->frame = frame;
	tc->frame_arg = frame_arg;
	return (0);
}

int
oa_tc6_read(struct oa_tc6 *tc, uint32_t regid, uint32_t *val)
{
	return (oa_tc6_ctrl(tc, regid, 1, NULL, val));
}

int
oa_tc6_write(struct oa_tc6 *tc, uint32_t regid, uint32_t val)
{
	return (oa_tc6_ctrl(tc, regid, 1, &val, NULL));
}

int
oa_tc6_read_n(struct oa_tc6 *tc, uint32_t regid, uint32_t *vals, unsigned int n)
{
	return (oa_tc6_ctrl(tc, regid, n, NULL, vals));
}

int
oa_tc6_write_n(struct oa_tc6 *tc, uint32_t regid, const uint32_t *vals,
    unsigned int n)
{
	return (oa_tc6_ctrl(tc, regid, n, vals, NULL));
}

int
oa_tc6_rmw(struct oa_tc6 *tc, uint32_t regid, uint32_t clear, uint32_t set)
{
	uint32_t val;
	int error;

	error = oa_tc6_read(tc, regid, &val);
	if (error != 0)
		return (error);
	val = (val & ~clear) | set;
	return (oa_tc6_write(tc, regid, val));
}

/*
 * The write that changes PROTE is made in the old mode; the chip uses the
 * new one from the next command on. PROTE must first be set with an
 * unprotected write (LAN8650/1 data sheet DS60001734E, 11.1.5).
 */
int
oa_tc6_set_protected(struct oa_tc6 *tc, bool on)
{
	int error;

	error = oa_tc6_rmw(tc, OA_TC6_CONFIG0, OA_TC6_CONFIG0_PROTE,
	    on ? OA_TC6_CONFIG0_PROTE : 0);
	if (error == 0)
		tc->prot = on;
	return (error);
}

/*
 * A protected read of a chip that is not protected fails its complement
 * check (7.4.4), so the probe cannot tell such a chip from a silent one
 * without the second, unprotected read.
 */
int
oa_tc6_probe(struct oa_tc6 *tc, uint32_t *idver)
{
	int error;

	error = oa_tc6_read(tc, OA_TC6_IDVER, idver);
	if (error == 0 || !tc->prot)
		return (error);
	tc->prot = false;
	error = oa_tc6_read(tc, OA_TC6_IDVER, idver);
	if (error != 0)
		tc->prot = true;
	return (error);
}

/*
 * A reset sets every register to its default (9.2.4.2), which turns
 * protection off, and empties the chip's buffers: the last footer no
 * longer holds, a frame being received is lost, and the pending frame
 * must be sent again from its start. It stays pending; tx_done is only
 * called from oa_tc6_service().
 */
static void
oa_tc6_chip_was_reset(struct oa_tc6 *tc)
{
	tc->prot = false;
	tc->ftr_known = false;
	oa_tc6_rx_drop(tc);
	if (tc->tx_pending && tc->tx_off != 0) {
		tc->tx_off = 0;
		tc->cnt.tx_restarts++;
	}
}

/* After a reset: wait for STATUS0.RESETC, then clear it (9.2.8.8). */
static int
oa_tc6_reset_done(struct oa_tc6 *tc)
{
	int error;

	oa_tc6_chip_was_reset(tc);
	error = oa_tc6_wait_resetc(tc);
	if (error != 0)
		return (error);
	return (oa_tc6_write(tc, OA_TC6_STATUS0, OA_TC6_STATUS0_RESETC));
}

/*
 * The chip resets when CS goes high after the write (9.2.4.2), so the
 * write's echo is still valid.
 */
int
oa_tc6_sw_reset(struct oa_tc6 *tc)
{
	int error;

	error = oa_tc6_write(tc, OA_TC6_RESET, OA_TC6_RESET_SWRESET);
	if (error != 0)
		return (error);
	return (oa_tc6_reset_done(tc));
}

/*
 * The external reset pin is one of the reset sources of 9.2.4; while it
 * is asserted the chip does not answer, and it starts again once it is
 * released.
 */
int
oa_tc6_pin_reset(struct oa_tc6 *tc, uint32_t assert_us)
{
	int error;

	if (tc->bus->reset_pin == NULL)
		return (EINVAL);
	error = tc->bus->reset_pin(tc->bus_arg, true);
	if (error != 0)
		return (error);
	tc->bus->delay_us(tc->bus_arg, assert_us);
	error = tc->bus->reset_pin(tc->bus_arg, false);
	if (error != 0)
		return (error);
	return (oa_tc6_reset_done(tc));
}

int
oa_tc6_tx_frame(struct oa_tc6 *tc, const uint8_t *buf, size_t len)
{
	if (tc->frame == NULL || buf == NULL || len < OA_TC6_TX_FRAME_MIN ||
	    len > OA_TC6_TX_FRAME_MAX)
		return (EINVAL);
	if (tc->tx_pending)
		return (EBUSY);
	memcpy(tc->tx_frame, buf, len);
	tc->tx_len = len;
	tc->tx_off = 0;
	tc->tx_restarts = 0;
	tc->tx_pending = true;
	return (0);
}

bool
oa_tc6_tx_pending(const struct oa_tc6 *tc)
{
	return (tc->tx_pending);
}

/*
 * The chip may hold the start of the dropped frame. The next frame starts
 * with SV, which ends it: the chip takes the new frame or drops both, and
 * may report TXPE (7.3.8.1).
 */
bool
oa_tc6_data_reset(struct oa_tc6 *tc)
{
	bool pending;

	pending = tc->tx_pending;
	tc->tx_pending = false;
	tc->tx_off = 0;
	tc->ftr_known = false;
	oa_tc6_rx_drop(tc);
	return (pending);
}

/*
 * One data transaction after another, each planned from the footer
 * before it. After a bad-header footer the next transaction starts again
 * with one chunk, since the credit is unknown. A failed transfer leaves
 * the chip's state unknown too: the frame in progress each way is
 * treated as lost.
 */
int
oa_tc6_service(struct oa_tc6 *tc, unsigned int max_chunks,
    struct oa_tc6_status *st)
{
	struct oa_tc6_status s;
	enum oa_tc6_xact r;
	unsigned int n, ntx, bad;
	bool first, done;
	int error;

	if (tc->frame == NULL || max_chunks == 0)
		return (EINVAL);
	memset(&s, 0, sizeof(s));
	error = 0;
	bad = 0;
	first = true;
	while (max_chunks > 0) {
		n = oa_tc6_plan(tc, max_chunks, first, &ntx);
		if (n == 0)
			break;
		first = false;
		error = tc->bus->xfer(tc->bus_arg, tc->tx, tc->rx,
		    oa_tc6_build(tc, n, ntx));
		if (error != 0) {
			tc->cnt.bus_errors++;
			tc->ftr_known = false;
			oa_tc6_rx_drop(tc);
			oa_tc6_tx_rewind(tc);
			break;
		}
		max_chunks -= n;
		done = false;
		r = oa_tc6_parse(tc, n, &s, &done);
		if (done)
			oa_tc6_tx_finish(tc, 0);
		if (r == OA_TC6_XACT_UNSYNC) {
			error = ENXIO;
			break;
		}
		if (r == OA_TC6_XACT_HDRB) {
			if (++bad == OA_TC6_DATA_TRIES) {
				error = EIO;
				break;
			}
			first = true;
		} else {
			bad = 0;
		}
	}
	s.sync = tc->sync;
	s.ftr_ok = tc->ftr_known;
	if (tc->ftr_known) {
		s.rca = tc->rca;
		s.txc = tc->txc;
	}
	if (st != NULL)
		*st = s;
	return (error);
}

void
oa_tc6_get_counters(const struct oa_tc6 *tc, struct oa_tc6_counters *cnt)
{
	*cnt = tc->cnt;
}
