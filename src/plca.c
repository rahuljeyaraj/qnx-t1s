/*
 * SPDX-FileCopyrightText: 2024 Microchip Technology Inc.
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 *
 * Ported from Zephyr drivers/ethernet/phy/phy_oa_tc14_plca.c (commit
 * c4647e2491ff). Changed for QNX io-sock; see git history for details.
 */

/*
 * PLCA set-up; see plca.h. "DS" is the LAN8650/1 data sheet,
 * DS60001734E; "AN1760" the LAN8650/1 Configuration Application Note,
 * DS60001760G (revision F).
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include "lan865x_reg.h"
#include "oa_tc6.h"
#include "plca.h"

/*
 * AN1760 Table 3 and Table 4. To turn PLCA on, the node ID (with the
 * node count on the coordinator) goes into PLCA_CTRL1, then PLCA_CTRL0.EN
 * is set, then collision detection is turned off: with PLCA no physical
 * collisions happen, and noise could be taken for one (DS 11.5.51). To
 * turn it off, collision detection comes back first, then EN is cleared.
 *
 * PLCA is turned off before its settings change, so that it never runs
 * on half of them; the burst and transmit opportunity timers, which
 * AN1760 leaves at their defaults, are written while it is off. A
 * follower writes only its ID: followers ignore the node count (DS
 * 11.5.59), and AN1760 writes 0 there.
 */
int
lan865x_plca_config(struct oa_tc6 *tc, const struct lan865x_plca *plca)
{
	uint32_t ctrl1;
	int error;

	if (plca->id == LAN865X_PLCA_ID_OFF) {
		error = lan865x_cd_enable(tc, true);
		if (error != 0)
			return (error);
		return (oa_tc6_write(tc, LAN865X_PLCA_CTRL0, 0));
	}
	if (plca->id == LAN865X_PLCA_ID_COORDINATOR && plca->count == 0)
		return (EINVAL);

	if (plca->id == LAN865X_PLCA_ID_COORDINATOR)
		ctrl1 = OA_TC6_PUT(plca->count, LAN865X_PLCA_CTRL1_NCNT);
	else
		ctrl1 = OA_TC6_PUT(plca->id, LAN865X_PLCA_CTRL1_ID);
	error = oa_tc6_write(tc, LAN865X_PLCA_CTRL0, 0);
	if (error == 0)
		error = oa_tc6_write(tc, LAN865X_PLCA_CTRL1, ctrl1);
	if (error == 0)
		error = oa_tc6_write(tc, LAN865X_PLCA_BURST,
		    OA_TC6_PUT(plca->burst, LAN865X_PLCA_BURST_MAXBC) |
			OA_TC6_PUT(plca->btmr, LAN865X_PLCA_BURST_BTMR));
	if (error == 0)
		error = oa_tc6_write(tc, LAN865X_PLCA_TOTMR,
		    OA_TC6_PUT(plca->totmr, LAN865X_PLCA_TOTMR_TOT));
	if (error == 0)
		error = oa_tc6_write(tc, LAN865X_PLCA_CTRL0,
		    LAN865X_PLCA_CTRL0_EN);
	if (error != 0)
		return (error);
	return (lan865x_cd_enable(tc, false));
}

/* MIDVER.IDM tells the OPEN Alliance register map from others (DS 11.5.57). */
int
lan865x_plca_get(struct oa_tc6 *tc, struct lan865x_plca *plca,
    unsigned int *version)
{
	uint32_t v;
	int error;

	error = oa_tc6_read(tc, LAN865X_MIDVER, &v);
	if (error != 0)
		return (error);
	if (OA_TC6_GET(v, LAN865X_MIDVER_IDM) != LAN865X_MIDVER_IDM_OA)
		return (ENODEV);
	*version = OA_TC6_GET(v, LAN865X_MIDVER_VER);

	error = oa_tc6_read(tc, LAN865X_PLCA_CTRL0, &v);
	if (error != 0)
		return (error);
	if ((v & LAN865X_PLCA_CTRL0_EN) == 0) {
		plca->id = LAN865X_PLCA_ID_OFF;
		plca->count = 0;
	} else {
		error = oa_tc6_read(tc, LAN865X_PLCA_CTRL1, &v);
		if (error != 0)
			return (error);
		plca->id = (uint8_t)OA_TC6_GET(v, LAN865X_PLCA_CTRL1_ID);
		plca->count = (uint8_t)OA_TC6_GET(v, LAN865X_PLCA_CTRL1_NCNT);
	}

	error = oa_tc6_read(tc, LAN865X_PLCA_BURST, &v);
	if (error != 0)
		return (error);
	plca->burst = (uint8_t)OA_TC6_GET(v, LAN865X_PLCA_BURST_MAXBC);
	plca->btmr = (uint8_t)OA_TC6_GET(v, LAN865X_PLCA_BURST_BTMR);

	error = oa_tc6_read(tc, LAN865X_PLCA_TOTMR, &v);
	if (error != 0)
		return (error);
	plca->totmr = (uint8_t)OA_TC6_GET(v, LAN865X_PLCA_TOTMR_TOT);
	return (0);
}

int
lan865x_plca_status(struct oa_tc6 *tc, bool *active)
{
	uint32_t v;
	int error;

	error = oa_tc6_read(tc, LAN865X_PLCA_STS, &v);
	if (error != 0)
		return (error);
	*active = (v & LAN865X_PLCA_STS_PST) != 0;
	return (0);
}

/*
 * The data sheet asks for a read-modify-write of CDCTL0, which keeps
 * its other bits (DS 11.5.51; AN1760 Tables 3 and 4).
 */
int
lan865x_cd_enable(struct oa_tc6 *tc, bool on)
{
	return (oa_tc6_rmw(tc, LAN865X_CDCTL0, LAN865X_CDCTL0_CDEN,
	    on ? LAN865X_CDCTL0_CDEN : 0));
}
