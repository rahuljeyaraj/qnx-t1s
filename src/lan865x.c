/*
 * SPDX-FileCopyrightText: The Apache Software Foundation
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 *
 * Ported from Apache NuttX drivers/net/oa_tc6/oa_tc6_lan865x.c (commit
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
 * LAN8650/1 chip layer; see lan865x.h for the rules every function
 * follows. "DS" is the LAN8650/1 data sheet, DS60001734E; "TC6" the OPEN
 * Alliance 10BASE-T1x MAC-PHY Serial Interface, version 1.1; "AN1760"
 * the LAN8650/1 Configuration Application Note, DS60001760G.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lan865x.h"
#include "lan865x_reg.h"
#include "oa_tc6.h"
#include "plca.h"

/* RESET_N is held low for at least 5 us (DS 9.6.3, Table 9-8); twice that. */
#define LAN865X_RESET_ASSERT_US 10

/* The chip implements TC6 version 1.1 (DS 11.1.1). */
#define LAN865X_IDVER_MAJ 1
#define LAN865X_IDVER_MIN 1

/*
 * OA_CONFIG0 as the chip runs: configured (SYNC), receive frames start at
 * word 0 of a chunk (ZARFE; also the workaround for silicon erratum s3 of
 * B0), 64-byte chunks, which the core needs, no cut-through, no timestamps,
 * transmit FCS added by the MAC (DS 11.1.5). PROTE is added when control
 * data is protected.
 */
#define LAN865X_CONFIG0                                                  \
	(OA_TC6_CONFIG0_SYNC |                                           \
	    OA_TC6_PUT(LAN865X_CONFIG0_RFA_ZARFE, LAN865X_CONFIG0_RFA) | \
	    OA_TC6_PUT(OA_TC6_CONFIG0_CPS_64, OA_TC6_CONFIG0_CPS))

/*
 * Extended status (TC6 7.7, 9.2.11; DS 11.1.9): every error the transmit
 * and receive paths can report raises EXST, so it is counted and the
 * frames lost with it are accounted for. Masked: the timestamp captures
 * and the transmit FCS check, which are not used; the PHY interrupt,
 * since the PLCA status it would report is polled (lan865x_link_up(),
 * which AN1760 allows); and the control data protection error unless
 * protection is on. RESETC cannot be masked.
 */
#define LAN865X_IMASK0                                                         \
	(OA_TC6_IMASK0_CDPEM | OA_TC6_IMASK0_TXFCSEM | OA_TC6_IMASK0_TTSCACM | \
	    OA_TC6_IMASK0_TTSCABM | OA_TC6_IMASK0_TTSCAAM |                    \
	    OA_TC6_IMASK0_PHYINTM)

/*
 * OA_STATUS1 (DS 11.1.7, 11.1.10): unmasked are the internal errors after
 * which the data sheet asks for a reset, the 1.8 V under-voltage and SRAM
 * ECC errors. The timestamp and synchronisation events stay masked, and
 * so do the two unnamed writable bits, at their reset value of 1.
 */
#define LAN865X_STATUS1_NEEDS_RESET                        \
	(LAN865X_STATUS1_BUSER | LAN865X_STATUS1_FSMSTER | \
	    LAN865X_STATUS1_TXNER | LAN865X_STATUS1_RXNER)
/* The OA_STATUS0 events after which the chip is reset and set up again. */
#define LAN865X_STATUS0_NEEDS_RESET \
	(OA_TC6_STATUS0_RESETC | OA_TC6_STATUS0_TXBUE)
#define LAN865X_IMASK1                                          \
	(LAN865X_IMASK1_WRITABLE &                              \
	    ~(LAN865X_IMASK1_BUSERM | LAN865X_IMASK1_FSMSTERM | \
		LAN865X_IMASK1_TXNERM | LAN865X_IMASK1_RXNERM | \
		LAN865X_IMASK1_UV18M | LAN865X_IMASK1_ECCM))

/*
 * MAC_NCFGR bits this layer decides; the others keep their value (DS
 * 11.2.2). The receive FCS stays with the frame (RFCS = 0): the core
 * checks it. Broadcasts are taken (NBC = 0) and every multicast frame
 * passes the hash (MTIHEN with the hash all ones), as IPv6 needs.
 */
#define LAN865X_NCFGR_CLEAR                                  \
	(LAN865X_MAC_NCFGR_RFCS | LAN865X_MAC_NCFGR_UNIHEN | \
	    LAN865X_MAC_NCFGR_NBC | LAN865X_MAC_NCFGR_CAF)
#define LAN865X_NCFGR_SET LAN865X_MAC_NCFGR_MTIHEN

/* The station address lives in specific address slot 1 (DS 6.5.1.2). */
#define LAN865X_MAC_SLOT 1

/* DS 11.5.59: a coordinator needs a node count of 1 to 255. */
static bool
lan865x_plca_ok(const struct lan865x_plca *plca)
{
	return (plca->id != LAN865X_PLCA_ID_COORDINATOR || plca->count != 0);
}

/*
 * Only a chip AN1760 has a configuration for is used: a LAN8650 or
 * LAN8651, silicon B0 or B1, by DEVID. OA_PHYID cannot tell them apart
 * (silicon erratum s1).
 */
static int
lan865x_identify(struct lan865x *sc)
{
	uint32_t v, model, rev;
	int error;

	error = oa_tc6_read(sc->tc, OA_TC6_IDVER, &v);
	if (error != 0)
		return (error);
	if (OA_TC6_GET(v, OA_TC6_IDVER_MAJVER) != LAN865X_IDVER_MAJ ||
	    OA_TC6_GET(v, OA_TC6_IDVER_MINVER) != LAN865X_IDVER_MIN)
		return (ENODEV);

	error = oa_tc6_read(sc->tc, LAN865X_DEVID, &v);
	if (error != 0)
		return (error);
	sc->devid = v;
	model = OA_TC6_GET(v, LAN865X_DEVID_MODEL);
	rev = OA_TC6_GET(v, LAN865X_DEVID_REV);
	if (model != LAN865X_DEVID_MODEL_8650 &&
	    model != LAN865X_DEVID_MODEL_8651)
		return (ENODEV);
	if (rev != LAN865X_DEVID_REV_B0 && rev != LAN865X_DEVID_REV_B1)
		return (ENODEV);
	return (0);
}

/*
 * Bottom half first: it turns the slot off, and writing the top half
 * turns it on again with the new address (DS 6.5.1.2).
 */
static int
lan865x_write_slot(struct lan865x *sc, unsigned int slot,
    const uint8_t mac[LAN865X_MAC_LEN])
{
	uint32_t sab, sat;
	int error;

	sab = (uint32_t)mac[3] << 24 | (uint32_t)mac[2] << 16 |
	    (uint32_t)mac[1] << 8 | mac[0];
	sat = (uint32_t)mac[5] << 8 | mac[4];
	error = oa_tc6_write(sc->tc, LAN865X_MAC_SAB(slot), sab);
	if (error != 0)
		return (error);
	return (oa_tc6_write(sc->tc, LAN865X_MAC_SAT(slot), sat));
}

static int
lan865x_ncfgr(struct lan865x *sc, bool promisc)
{
	return (oa_tc6_rmw(sc->tc, LAN865X_MAC_NCFGR, LAN865X_NCFGR_CLEAR,
	    LAN865X_NCFGR_SET | (promisc ? LAN865X_MAC_NCFGR_CAF : 0)));
}

/*
 * The MAC is configured with transmit and receive off (DS 6.5.1.1), then
 * the address filter is set.
 */
static int
lan865x_mac_setup(struct lan865x *sc)
{
	int error;

	error = oa_tc6_write(sc->tc, LAN865X_MAC_NCR, 0);
	if (error == 0)
		error = lan865x_ncfgr(sc, sc->cfg.promisc);
	if (error == 0)
		error = oa_tc6_write(sc->tc, LAN865X_MAC_HRB, 0xffffffffu);
	if (error == 0)
		error = oa_tc6_write(sc->tc, LAN865X_MAC_HRT, 0xffffffffu);
	if (error == 0)
		error = lan865x_write_slot(sc, LAN865X_MAC_SLOT, sc->cfg.mac);
	return (error);
}

static int
lan865x_ncr(struct lan865x *sc, bool on)
{
	return (oa_tc6_write(sc->tc, LAN865X_MAC_NCR,
	    on ? LAN865X_MAC_NCR_TXEN | LAN865X_MAC_NCR_RXEN : 0));
}

/*
 * The start-up of DS 4.1.2: reset, then everything the host configures
 * before it sets SYNC. AN1760 asks for its writes right after the reset;
 * only the two identification reads, which choose the configuration, and
 * turning protection on come first. With SYNC set the chip takes and
 * sends frames once the MAC is on (DS 6.5.1.4, 6.5.1.5).
 */
int
lan865x_reinit(struct lan865x *sc)
{
	struct oa_tc6 *tc;
	int error;

	tc = sc->tc;
	error = oa_tc6_pin_reset(tc, LAN865X_RESET_ASSERT_US);
	if (error != 0)
		return (error);
	error = lan865x_identify(sc);
	if (error != 0)
		return (error);
	if (sc->cfg.protect) {
		error = oa_tc6_set_protected(tc, true);
		if (error != 0)
			return (error);
	}
	error = lan865x_an1760(tc);
	if (error == 0)
		error = lan865x_mac_setup(sc);
	if (error == 0)
		error = lan865x_plca_config(tc, &sc->cfg.plca);
	if (error != 0)
		return (error);
	sc->cd_on = sc->cfg.plca.id == LAN865X_PLCA_ID_OFF;

	error = oa_tc6_write(tc, OA_TC6_IMASK0,
	    LAN865X_IMASK0 & ~(sc->cfg.protect ? OA_TC6_IMASK0_CDPEM : 0));
	if (error == 0)
		error = oa_tc6_write(tc, OA_TC6_IMASK1, LAN865X_IMASK1);
	if (error == 0)
		error = oa_tc6_write(tc, OA_TC6_CONFIG0,
		    LAN865X_CONFIG0 |
			(sc->cfg.protect ? OA_TC6_CONFIG0_PROTE : 0));
	if (error == 0 && sc->enabled)
		error = lan865x_ncr(sc, true);
	return (error);
}

int
lan865x_attach(struct lan865x *sc, struct oa_tc6 *tc,
    const struct lan865x_cfg *cfg)
{
	if (sc == NULL || tc == NULL || cfg == NULL ||
	    !lan865x_plca_ok(&cfg->plca))
		return (EINVAL);
	memset(sc, 0, sizeof(*sc));
	sc->tc = tc;
	sc->cfg = *cfg;
	return (lan865x_reinit(sc));
}

int
lan865x_probe(struct lan865x *sc)
{
	uint32_t v;
	int error;

	error = oa_tc6_probe(sc->tc, &v);
	if (error != 0)
		return (error);
	if (OA_TC6_GET(v, OA_TC6_IDVER_MAJVER) != LAN865X_IDVER_MAJ ||
	    OA_TC6_GET(v, OA_TC6_IDVER_MINVER) != LAN865X_IDVER_MIN)
		return (ENODEV);
	return (0);
}

int
lan865x_enable(struct lan865x *sc, bool on)
{
	int error;

	error = lan865x_ncr(sc, on);
	if (error == 0)
		sc->enabled = on;
	return (error);
}

int
lan865x_set_mac(struct lan865x *sc, const uint8_t mac[LAN865X_MAC_LEN])
{
	int error;

	error = lan865x_write_slot(sc, LAN865X_MAC_SLOT, mac);
	if (error == 0)
		memcpy(sc->cfg.mac, mac, LAN865X_MAC_LEN);
	return (error);
}

/* MAC_NCFGR changes only while transmit and receive are off (DS 6.5.1.1). */
int
lan865x_set_promisc(struct lan865x *sc, bool on)
{
	int error;

	error = 0;
	if (sc->enabled)
		error = lan865x_ncr(sc, false);
	if (error == 0)
		error = lan865x_ncfgr(sc, on);
	if (error == 0)
		sc->cfg.promisc = on;
	if (sc->enabled) {
		if (error == 0)
			error = lan865x_ncr(sc, true);
		else
			(void)lan865x_ncr(sc, true);
	}
	return (error);
}

int
lan865x_set_plca(struct lan865x *sc, const struct lan865x_plca *plca)
{
	int error;

	if (!lan865x_plca_ok(plca))
		return (EINVAL);
	error = lan865x_plca_config(sc->tc, plca);
	if (error != 0)
		return (error);
	sc->cfg.plca = *plca;
	sc->cd_on = plca->id == LAN865X_PLCA_ID_OFF;
	return (0);
}

/*
 * OA_STATUS0 and OA_STATUS1 are read together and written back with the
 * bits that were set, which clears exactly those (W1C, DS 11.1.6, 11.1.7);
 * a bit set in between stays for the next EXST. PHYINT and SEV are
 * read-only and ignore the write.
 *
 * A reset is asked for when the chip reset itself, after an internal
 * error the data sheet asks a reset for, and after a transmit buffer
 * underflow. TXBUE can only happen with transmit cut-through (TC6
 * 7.3.8.3, DS 5.2.4.2), which the driver does not use. On a CSMA/CD bus
 * filled close to its 10 Mbit/s, a LAN8651 B1 reports it with TXNER, and
 * also alone, after which it reports it again for frame after frame,
 * thousands of times a second, until it is reset.
 */
int
lan865x_handle_exst(struct lan865x *sc, bool *reinit)
{
	struct lan865x_counters *c;
	uint32_t st[2];
	int error;

	*reinit = false;
	error = oa_tc6_read_n(sc->tc, OA_TC6_STATUS0, st, 2);
	if (error != 0)
		return (error);
	if (st[0] == 0 && st[1] == 0)
		return (0);
	error = oa_tc6_write_n(sc->tc, OA_TC6_STATUS0, st, 2);
	if (error != 0)
		return (error);

	c = &sc->cnt;
	c->txpe += (st[0] & OA_TC6_STATUS0_TXPE) != 0;
	c->txboe += (st[0] & OA_TC6_STATUS0_TXBOE) != 0;
	c->txbue += (st[0] & OA_TC6_STATUS0_TXBUE) != 0;
	c->rxboe += (st[0] & OA_TC6_STATUS0_RXBOE) != 0;
	c->lofe += (st[0] & OA_TC6_STATUS0_LOFE) != 0;
	c->hdre += (st[0] & OA_TC6_STATUS0_HDRE) != 0;
	c->cdpe += (st[0] & OA_TC6_STATUS0_CDPE) != 0;
	c->txfcse += (st[0] & OA_TC6_STATUS0_TXFCSE) != 0;
	c->resets += (st[0] & OA_TC6_STATUS0_RESETC) != 0;
	c->fatal += (st[1] & LAN865X_STATUS1_NEEDS_RESET) != 0;
	c->uv18 += (st[1] & LAN865X_STATUS1_UV18) != 0;
	c->ecc += (st[1] & LAN865X_STATUS1_ECC) != 0;
	*reinit = (st[0] & LAN865X_STATUS0_NEEDS_RESET) != 0 ||
	    (st[1] & LAN865X_STATUS1_NEEDS_RESET) != 0;
	return (0);
}

/*
 * AN1760, "Managing Collision Detection": a node that stops seeing
 * BEACONs falls back to CSMA/CD and needs collision detection again; it
 * goes off again once PLCA runs (PLCA_STS.PST, DS 11.5.60).
 */
int
lan865x_link_up(struct lan865x *sc, bool *up)
{
	uint32_t v;
	bool active;
	int error;

	if (sc->cfg.plca.id == LAN865X_PLCA_ID_OFF) {
		error = oa_tc6_read(sc->tc, OA_TC6_CONFIG0, &v);
		if (error != 0)
			return (error);
		*up = (v & OA_TC6_CONFIG0_SYNC) != 0;
		return (0);
	}
	error = lan865x_plca_status(sc->tc, &active);
	if (error != 0)
		return (error);
	if (sc->cd_on == active) {
		error = lan865x_cd_enable(sc->tc, !active);
		if (error != 0)
			return (error);
		sc->cd_on = !active;
		sc->cnt.plca_cd++;
	}
	*up = active;
	return (0);
}

void
lan865x_get_counters(const struct lan865x *sc, struct lan865x_counters *cnt)
{
	*cnt = sc->cnt;
}
