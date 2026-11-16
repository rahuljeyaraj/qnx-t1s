/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Chip layer for the Microchip LAN8650/1 10BASE-T1S MAC-PHY: reset and
 * identification, the configuration of Microchip's application note
 * AN1760, the MAC and its address filter, PLCA, interrupt masks, the
 * extended status and the link state. It reaches the chip only through
 * the register functions of the TC6 core (oa_tc6.h).
 *
 * Like the core it takes no locks, keeps no global state and never
 * logs: the caller serialises every call on one struct lan865x and the
 * struct oa_tc6 it uses, and reports what it needs to. Every function
 * returns 0 or a positive errno value; besides the core's errors,
 * EINVAL for a bad setting and ENODEV for a chip this layer has no
 * configuration for.
 *
 * Plain C99 with no OS headers, so the host tests can build it.
 */

#ifndef LAN865X_H
#define LAN865X_H

#include <stdbool.h>
#include <stdint.h>

#include "oa_tc6.h"
#include "plca.h"

#define LAN865X_MAC_LEN 6

/* What the chip is set up with; the io-sock tunables of the same names. */
struct lan865x_cfg {
	uint8_t mac[LAN865X_MAC_LEN]; /* the chip has none of its own */
	bool promisc;		      /* take every frame */
	bool protect;		      /* protected control transactions */
	struct lan865x_plca plca;
};

/* Extended status events, counted since lan865x_attach(). */
struct lan865x_counters {
	uint32_t txpe;	  /* transmit protocol error: a driver bug */
	uint32_t txboe;	  /* transmit buffer overflow: frame lost */
	uint32_t txbue;	  /* transmit buffer underflow */
	uint32_t rxboe;	  /* receive buffer overflow: frames lost */
	uint32_t lofe;	  /* loss of framing on SPI */
	uint32_t hdre;	  /* header parity error seen by the chip */
	uint32_t cdpe;	  /* protected control data damaged */
	uint32_t txfcse;  /* transmit FCS error */
	uint32_t resets;  /* the chip reset itself (RESETC) */
	uint32_t fatal;	  /* internal error that needs a reset */
	uint32_t uv18;	  /* 1.8 V under-voltage */
	uint32_t ecc;	  /* SRAM ECC error */
	uint32_t plca_cd; /* collision detection switched for PLCA status */
};

/*
 * One LAN8650/1. Only the chip layer touches the fields; the definition
 * is here so that the caller can embed it.
 */
struct lan865x {
	struct oa_tc6 *tc;
	struct lan865x_cfg cfg;
	uint32_t devid; /* DEVID as read at the last (re)initialisation */
	bool enabled;	/* MAC transmit and receive on */
	bool cd_on;	/* collision detection on (CDCTL0.CDEN) */
	struct lan865x_counters cnt;
};

/*
 * Takes the chip into use: resets it through RESET_N, identifies it and
 * configures it from cfg (see lan865x_reinit()). The MAC stays off until
 * lan865x_enable(). tc must be set up with oa_tc6_init() and a bus with
 * reset_pin. ENODEV if the chip is not a LAN8650/1 of a silicon revision
 * AN1760 covers (B0, B1); EINVAL for bad settings.
 */
int lan865x_attach(struct lan865x *sc, struct oa_tc6 *tc,
    const struct lan865x_cfg *cfg);

/*
 * Configures the chip from scratch with the current settings, as after
 * attach, and turns the MAC back on if it was on: the recovery after
 * the chip reset itself (footer SYNC = 0, or RESETC) or stopped
 * answering. A frame being sent is sent again from its start.
 */
int lan865x_reinit(struct lan865x *sc);

/*
 * Whether a chip that stopped answering answers again: OA_IDVER reads
 * as a LAN8650/1's (oa_tc6_probe()). ENODEV for another value. Changes
 * nothing on the chip; lan865x_reinit() follows.
 */
int lan865x_probe(struct lan865x *sc);

/* Turns MAC transmit and receive on or off (data sheet 6.5.1.4, 6.5.1.5). */
int lan865x_enable(struct lan865x *sc, bool on);

/*
 * Changes the station address: specific address 1 of the MAC filter. The
 * caller makes sure it is a unicast address.
 */
int lan865x_set_mac(struct lan865x *sc, const uint8_t mac[LAN865X_MAC_LEN]);

/* Promiscuous mode on or off: the MAC's copy-all-frames bit. */
int lan865x_set_promisc(struct lan865x *sc, bool on);

/* Changes the PLCA settings, and with them collision detection. */
int lan865x_set_plca(struct lan865x *sc, const struct lan865x_plca *plca);

/*
 * Handles a footer with EXST = 1 (TC6 7.7): reads OA_STATUS0 and
 * OA_STATUS1, clears what was set, and counts it. Sets *reinit when the
 * chip reset itself or reports an internal error the data sheet says
 * needs a reset; the caller then calls lan865x_reinit().
 */
int lan865x_handle_exst(struct lan865x *sc, bool *reinit);

/*
 * The link state, for a poll about once a second. With PLCA on, the link
 * is up while PLCA_STS.PST is set; as AN1760 asks, collision detection
 * is switched off while PLCA runs and back on when the chip falls back
 * to CSMA/CD. With PLCA off, the link is up once the chip is
 * configured (OA_CONFIG0.SYNC): 10BASE-T1S has no link pulses.
 */
int lan865x_link_up(struct lan865x *sc, bool *up);

/* Copies the counters. */
void lan865x_get_counters(const struct lan865x *sc,
    struct lan865x_counters *cnt);

/*
 * The configuration of AN1760 (LAN8650/1 Configuration Application Note,
 * DS60001760G) for silicon B0 and B1, in lan865x_an1760.c: reads the
 * chip's trim values and writes the AN1760 tables. For the chip layer
 * itself, right after a reset.
 */
int lan865x_an1760(struct oa_tc6 *tc);

#endif /* LAN865X_H */
