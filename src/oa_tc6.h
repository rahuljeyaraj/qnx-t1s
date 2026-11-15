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
 * register access through control transactions.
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
 * Things that went wrong, counted since oa_tc6_init(). They include the
 * polls made while a reset is still in progress.
 */
struct oa_tc6_counters {
	uint32_t bus_errors;	/* xfer() failed */
	uint32_t ctrl_hdr_bad;	/* the chip saw a bad control header */
	uint32_t ctrl_echo_err; /* echoed header or write data differed */
	uint32_t ctrl_prot_err; /* protected read: complement wrong */
};

/*
 * One MAC-PHY. The definition is here so that the caller can embed it;
 * only the core touches the fields.
 */
struct oa_tc6 {
	const struct oa_tc6_bus_ops *bus;
	void *bus_arg;
	bool prot; /* control data protection on (CONFIG0.PROTE) */
	struct oa_tc6_counters cnt;
	uint8_t tx[OA_TC6_CTRL_XFER_MAX];
	uint8_t rx[OA_TC6_CTRL_XFER_MAX];
};

/*
 * Sets up tc to reach a chip through bus, which must provide xfer and
 * delay_us. Touches no hardware. The core starts with protection off,
 * which is how the chip comes out of reset (TC6 9.2.5).
 */
int oa_tc6_init(struct oa_tc6 *tc, const struct oa_tc6_bus_ops *bus,
    void *bus_arg);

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
 * Software reset (TC6 9.2.4): sets SWRESET, waits for STATUS0.RESETC and
 * clears it. The chip comes back with every register at its default,
 * SYNC = 0 and protection off.
 */
int oa_tc6_sw_reset(struct oa_tc6 *tc);

/* Copies the counters. */
void oa_tc6_get_counters(const struct oa_tc6 *tc, struct oa_tc6_counters *cnt);

#endif /* OA_TC6_H */
