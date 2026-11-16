/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 *
 * Ported from Zephyr drivers/ethernet/phy/phy_oa_tc14_plca.h (commit
 * c4647e2491ff). Changed for QNX io-sock; see git history for details.
 */

/*
 * PLCA (physical layer collision avoidance, IEEE 802.3 clause 148) on
 * the LAN8650/1, through the OPEN Alliance PLCA registers in MMS 4
 * (LAN8650/1 data sheet DS60001734E, 11.5.57-11.5.62), and the collision
 * detection that goes with it (11.5.51; AN1760, DS60001760G, "PLCA
 * Configuration Process").
 *
 * For the chip layer: no locks, returns 0 or a positive errno value.
 * Plain C99 with no OS headers.
 */

#ifndef PLCA_H
#define PLCA_H

#include <stdbool.h>
#include <stdint.h>

#include "oa_tc6.h"

/* PLCA settings, as in the PLCA registers. */
struct lan865x_plca {
	uint8_t id;    /* 0 coordinator, 1..254 follower, 255 PLCA off */
	uint8_t count; /* nodes on the segment; used by the coordinator */
	uint8_t burst; /* extra frames per transmit opportunity */
	uint8_t btmr;  /* burst timer, in units of 100 ns */
	uint8_t totmr; /* transmit opportunity timer, in units of 100 ns */
};

/*
 * Sets PLCA up as plca says, or turns it off for CSMA/CD, and collision
 * detection with it: off while PLCA runs, on without PLCA. EINVAL for a
 * coordinator with a count of 0; plca is not checked otherwise.
 */
int lan865x_plca_config(struct oa_tc6 *tc, const struct lan865x_plca *plca);

/*
 * Reads the PLCA settings back, and the register map version (BCD).
 * ENODEV if the chip does not have the OPEN Alliance register map.
 */
int lan865x_plca_get(struct oa_tc6 *tc, struct lan865x_plca *plca,
    unsigned int *version);

/* PLCA_STS.PST: true while BEACONs are seen regularly. */
int lan865x_plca_status(struct oa_tc6 *tc, bool *active);

/* Collision detection (CDCTL0.CDEN) on or off, read-modify-write. */
int lan865x_cd_enable(struct oa_tc6 *tc, bool on);

#endif /* PLCA_H */
