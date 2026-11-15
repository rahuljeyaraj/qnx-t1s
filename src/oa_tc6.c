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
 * TC6 protocol core: control transactions. See oa_tc6.h for the rules
 * every function follows. Section numbers refer to the OPEN Alliance
 * 10BASE-T1x MAC-PHY Serial Interface specification, version 1.1.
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

int
oa_tc6_init(struct oa_tc6 *tc, const struct oa_tc6_bus_ops *bus, void *bus_arg)
{
	if (tc == NULL || bus == NULL || bus->xfer == NULL ||
	    bus->delay_us == NULL)
		return (EINVAL);
	memset(tc, 0, sizeof(*tc));
	tc->bus = bus;
	tc->bus_arg = bus_arg;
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
 * The chip resets when CS goes high after the write (9.2.4.2), so the
 * write's echo is still valid. A reset sets every register to its
 * default (9.2.4.2), which turns protection off.
 */
int
oa_tc6_sw_reset(struct oa_tc6 *tc)
{
	int error;

	error = oa_tc6_write(tc, OA_TC6_RESET, OA_TC6_RESET_SWRESET);
	if (error != 0)
		return (error);
	tc->prot = false;
	error = oa_tc6_wait_resetc(tc);
	if (error != 0)
		return (error);
	return (oa_tc6_write(tc, OA_TC6_STATUS0, OA_TC6_STATUS0_RESETC));
}

void
oa_tc6_get_counters(const struct oa_tc6 *tc, struct oa_tc6_counters *cnt)
{
	*cnt = tc->cnt;
}
