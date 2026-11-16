/*
 * SPDX-FileCopyrightText: The Apache Software Foundation
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 *
 * Ported from Apache NuttX drivers/net/oa_tc6/oa_tc6.h (commit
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
 * Protocol core for an OPEN Alliance 10BASE-T1x MAC-PHY on SPI (TC6:
 * OPEN Alliance 10BASE-T1x MAC-PHY Serial Interface, version 1.1):
 * register access through control transactions, and Ethernet frames
 * through data transactions.
 *
 * The core talks to the chip only through struct oa_tc6_bus_ops, so the
 * same code runs against the real SPI bus and against the simulator in
 * the host tests. It takes no locks and keeps no global state: the caller
 * serialises every call on one struct oa_tc6, and all calls may block
 * for as long as their SPI transfers take.
 *
 * Every function returns 0 or a positive errno value: EINVAL for bad
 * arguments, EIO when the chip's answer fails a TC6 check, ETIMEDOUT when
 * the chip does not finish a reset, or whatever the bus returned.
 *
 * Plain C99 with no OS headers, so the host tests can build it.
 */

#ifndef OA_TC6_H
#define OA_TC6_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oa_tc6_hdr.h"
#include "oa_tc6_reg.h"

/* The longest control transaction: 128 registers, protected (TC6 7.4). */
#define OA_TC6_CTRL_XFER_MAX (4 * (2 * OA_TC6_CTRL_MAX_REGS + 2))

/*
 * Data chunks carry 64 bytes, the size every MAC-PHY supports (TC6
 * 7.3.4); the chip must be left at that size (CONFIG0.CPS). A data
 * transaction is at most OA_TC6_MAX_BURST chunks.
 */
#define OA_TC6_CHUNK_PAYLOAD 64
#define OA_TC6_CHUNK_SIZE    (4 + OA_TC6_CHUNK_PAYLOAD)
#define OA_TC6_MAX_BURST     16
#define OA_TC6_DATA_XFER_MAX (OA_TC6_MAX_BURST * OA_TC6_CHUNK_SIZE)

/* The longest transfer the core asks of the bus. */
#define OA_TC6_XFER_MAX                                                       \
	(OA_TC6_DATA_XFER_MAX > OA_TC6_CTRL_XFER_MAX ? OA_TC6_DATA_XFER_MAX : \
						       OA_TC6_CTRL_XFER_MAX)

/*
 * Frame sizes. The host sends frames without padding or FCS, which the
 * MAC adds (TC6 7.3); received frames keep their FCS, which the core
 * checks and removes. 1518 bytes with the FCS is the longest untagged
 * frame and 64 the shortest (IEEE 802.3 4.4.2).
 */
#define OA_TC6_TX_FRAME_MIN 14
#define OA_TC6_TX_FRAME_MAX 1514
#define OA_TC6_RX_FRAME_MIN 64
#define OA_TC6_RX_FRAME_MAX 1518
#define OA_TC6_FCS_LEN	    4

/* How the core reaches the chip. */
struct oa_tc6_bus_ops {
	/*
	 * Full-duplex transfer of len bytes with CS held low for all of it
	 * and high again afterwards. tx and rx may be the same buffer.
	 * Returns 0 or an errno value.
	 */
	int (*xfer)(void *arg, const uint8_t *tx, uint8_t *rx, size_t len);
	/* Waits at least us microseconds. */
	void (*delay_us)(void *arg, uint32_t us);
	/* Drives RESET_N; true asserts it (low). Returns 0 or errno. */
	int (*reset_pin)(void *arg, bool assert);
};

/*
 * Where frames go. Both are called from inside oa_tc6_service(), and may
 * call oa_tc6_tx_frame() and oa_tc6_tx_pending() but no other core
 * function.
 */
struct oa_tc6_frame_ops {
	/*
	 * A received frame, FCS checked and removed. buf is valid only
	 * during the call.
	 */
	void (*rx_frame)(void *arg, const uint8_t *buf, size_t len);
	/*
	 * The pending transmit frame is no longer pending: error 0 if the
	 * MAC-PHY has all of it, EIO if the core gave it up.
	 */
	void (*tx_done)(void *arg, int error);
};

/*
 * Events and errors, counted since oa_tc6_init(). They include the
 * polls made while a reset is still in progress.
 */
struct oa_tc6_counters {
	uint32_t bus_errors;	/* xfer() failed */
	uint32_t ctrl_hdr_bad;	/* the chip saw a bad control header */
	uint32_t ctrl_echo_err; /* echoed header or write data differed */
	uint32_t ctrl_prot_err; /* protected read: complement wrong */
	uint32_t ftr_parity;	/* data footer with a parity error */
	uint32_t data_hdr_bad;	/* the chip saw a bad data header */
	uint32_t data_unsynced; /* data footer with SYNC = 0 */
	uint32_t tx_frames;	/* frames the MAC-PHY took */
	uint32_t tx_restarts;	/* frames sent again from their start */
	uint32_t tx_dropped;	/* frames given up */
	uint32_t rx_frames;	/* frames passed to rx_frame */
	uint32_t rx_incomplete; /* frames lost before their end */
	uint32_t rx_fd;		/* frames the MAC-PHY marked to drop */
	uint32_t rx_len_err;	/* frames too short or too long */
	uint32_t rx_fcs_err;	/* frames damaged on the way to the host */
};

/* What the data transactions of one oa_tc6_service() call found. */
struct oa_tc6_status {
	bool sync;	  /* the last footer had SYNC = 1 */
	bool exst;	  /* a footer had EXST = 1: read STATUS0 */
	bool hdrb;	  /* the chip saw a bad data header */
	bool ftr_ok;	  /* the last footer was good: parity right, no HDRB */
	unsigned int rca; /* the last footer's RCA, or 0 if unknown */
	unsigned int txc; /* the last footer's TXC, or 0 if unknown */
};

/*
 * One MAC-PHY. The definition is here so that the caller can embed it;
 * only the core touches the fields.
 */
struct oa_tc6 {
	const struct oa_tc6_bus_ops *bus;
	void *bus_arg;
	const struct oa_tc6_frame_ops *frame;
	void *frame_arg;
	bool prot; /* control data protection on (CONFIG0.PROTE) */
	struct oa_tc6_counters cnt;

	/* The last data footer, unless none was read or it was bad. */
	bool ftr_known;
	bool sync;
	unsigned int txc;
	unsigned int rca;

	/* The frame to send and how much of it the chip has. */
	bool tx_pending;
	size_t tx_len;
	size_t tx_off;
	unsigned int tx_restarts;
	/* Per chunk of the last transaction: tx_off once the chip has it. */
	uint16_t tx_end[OA_TC6_MAX_BURST];

	/* The frame being received. */
	bool rx_active;
	size_t rx_len;

	uint8_t tx_frame[OA_TC6_TX_FRAME_MAX];
	uint8_t rx_frame[OA_TC6_RX_FRAME_MAX];
	uint8_t tx[OA_TC6_XFER_MAX];
	uint8_t rx[OA_TC6_XFER_MAX];
};

/*
 * Sets up tc to reach a chip through bus, which must provide xfer and
 * delay_us. frame may be NULL for register access only; otherwise it
 * must provide both functions. Touches no hardware. The core starts with
 * protection off, which is how the chip comes out of reset (TC6 9.2.5).
 */
int oa_tc6_init(struct oa_tc6 *tc, const struct oa_tc6_bus_ops *bus,
    void *bus_arg, const struct oa_tc6_frame_ops *frame, void *frame_arg);

/*
 * Register access. A register id is OA_TC6_REGID(mms, addr). The _n
 * forms access n consecutive registers (1 to OA_TC6_CTRL_MAX_REGS) in one
 * control command. Writes check the chip's echo of every word.
 */
int oa_tc6_read(struct oa_tc6 *tc, uint32_t regid, uint32_t *val);
int oa_tc6_write(struct oa_tc6 *tc, uint32_t regid, uint32_t val);
int oa_tc6_read_n(struct oa_tc6 *tc, uint32_t regid, uint32_t *vals,
    unsigned int n);
int oa_tc6_write_n(struct oa_tc6 *tc, uint32_t regid, const uint32_t *vals,
    unsigned int n);

/*
 * Read-modify-write: clears the bits in clear, then sets those in set.
 * Not for registers with write-1-to-clear bits, which the write-back
 * would clear.
 */
int oa_tc6_rmw(struct oa_tc6 *tc, uint32_t regid, uint32_t clear, uint32_t set);

/*
 * Turns control data protection (TC6 7.4.4) on or off with a
 * read-modify-write of CONFIG0.PROTE, made in the mode in use until then.
 * On failure the mode is left as it was.
 */
int oa_tc6_set_protected(struct oa_tc6 *tc, bool on);

/*
 * Reads OA_IDVER into *idver, to learn whether the chip answers at all.
 * With protection on, a failed read is made once more without it, since
 * a chip that reset itself has protection off (TC6 9.2.4.2); the core
 * then stays unprotected. Meant for a chip that stopped answering and is
 * configured from scratch once it answers again.
 */
int oa_tc6_probe(struct oa_tc6 *tc, uint32_t *idver);

/*
 * Software reset (TC6 9.2.4): sets SWRESET, waits for STATUS0.RESETC and
 * clears it. The chip comes back with every register at its default,
 * SYNC = 0 and protection off. The core then treats the chip's buffers
 * as empty: a frame being received is dropped, and the pending frame
 * stays pending, to be sent again from its start.
 */
int oa_tc6_sw_reset(struct oa_tc6 *tc);

/*
 * Hardware reset: asserts RESET_N through the bus's reset_pin for at
 * least assert_us microseconds (the chip's data sheet gives the
 * minimum), releases it, then finishes as oa_tc6_sw_reset() does.
 * EINVAL if the bus has no reset_pin; ETIMEDOUT if RESETC never comes.
 */
int oa_tc6_pin_reset(struct oa_tc6 *tc, uint32_t assert_us);

/*
 * Queues one frame of OA_TC6_TX_FRAME_MIN to OA_TC6_TX_FRAME_MAX bytes,
 * without FCS, for the next oa_tc6_service() calls. The frame is copied.
 * EBUSY while another frame is pending, EINVAL without frame ops.
 */
int oa_tc6_tx_frame(struct oa_tc6 *tc, const uint8_t *buf, size_t len);
bool oa_tc6_tx_pending(const struct oa_tc6 *tc);

/*
 * Drops the pending frame, without calling tx_done, and the frame being
 * received, and forgets the last footer, so the next oa_tc6_service()
 * starts with one chunk and sends no frame data before a fresh footer.
 * For a caller that stops the data path or gives up on the chip. Returns
 * whether a frame was pending; the caller counts it.
 */
bool oa_tc6_data_reset(struct oa_tc6 *tc);

/*
 * Runs data transactions (TC6 7.3): always at least one chunk, which
 * gives a fresh footer, as an interrupt needs (TC6 7.7); then more while
 * the last footer shows receive data or the pending frame has credit,
 * until max_chunks chunks have been moved. Received frames go to
 * rx_frame and a finished transmit frame to tx_done before it returns.
 *
 * Fills st, if not NULL, and returns 0; ENXIO when a footer had SYNC = 0
 * and the chip must be configured again (TC6 7.6), after which a partly
 * sent frame is sent again from its start; EIO when the chip saw a bad
 * header twice in a row; or the bus error.
 */
int oa_tc6_service(struct oa_tc6 *tc, unsigned int max_chunks,
    struct oa_tc6_status *st);

/* Copies the counters. */
void oa_tc6_get_counters(const struct oa_tc6 *tc, struct oa_tc6_counters *cnt);

#endif /* OA_TC6_H */
