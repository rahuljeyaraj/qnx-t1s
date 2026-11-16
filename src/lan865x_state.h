/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The interface state machine of the io-sock glue, as plain decisions:
 * given the state and an event, the next state and the actions the glue
 * carries out. The glue (if_lan865x.c) owns the chip, the frames and the
 * link report; this file owns only the choice, so that the host tests
 * can check every transition.
 *
 *   DETACHED  module loaded, no chip yet
 *   DOWN      chip configured, MAC off, interface down
 *   UP        MAC on, frames move
 *   REINIT    the chip lost its configuration: configure it again
 *   RECOVERY  the chip does not answer: probe it on every tick
 *
 * The interface can be set up or down in any state; REINIT and RECOVERY
 * remember it and end in UP or DOWN accordingly.
 *
 * Plain C99 with no OS headers, so the host tests can build it. Not
 * thread-safe: the glue calls it under its lock.
 */

#ifndef LAN865X_STATE_H
#define LAN865X_STATE_H

#include <stdbool.h>

enum lan865x_state {
	LAN865X_ST_DETACHED,
	LAN865X_ST_DOWN,
	LAN865X_ST_UP,
	LAN865X_ST_REINIT,
	LAN865X_ST_RECOVERY,
};

enum lan865x_event {
	LAN865X_EV_ATTACHED,	/* the chip is configured at load */
	LAN865X_EV_IF_UP,	/* the interface was set up */
	LAN865X_EV_IF_DOWN,	/* the interface was set down */
	LAN865X_EV_CHIP_RESET,	/* SYNC = 0, RESETC, or a reset asked for */
	LAN865X_EV_XFER_OK,	/* a transaction got a good answer */
	LAN865X_EV_XFER_FAIL,	/* bad footer parity or echo, bus error */
	LAN865X_EV_TICK,	/* the periodic tick */
	LAN865X_EV_PROBE_OK,	/* the chip answers again */
	LAN865X_EV_PROBE_FAIL,	/* it still does not */
	LAN865X_EV_REINIT_OK,	/* the chip is configured again */
	LAN865X_EV_REINIT_FAIL, /* configuring it failed */
};

/*
 * Failed transactions in a row after which the chip counts as not
 * answering.
 */
#define LAN865X_SM_FAILS 3

/*
 * Actions, carried out in this order. PROBE and REINIT end in an event
 * of their own (PROBE_OK or _FAIL, REINIT_OK or _FAIL), and MAC_ON or
 * LINK_POLL in XFER_FAIL if the chip does not take them.
 */
#define LAN865X_ACT_LOG	      0x0001 /* one line naming the change */
#define LAN865X_ACT_LINK_DOWN 0x0002 /* report the link down */
#define LAN865X_ACT_FLUSH     0x0004 /* drop waiting frames, not counted */
#define LAN865X_ACT_DROP      0x0008 /* drop waiting frames, counted */
#define LAN865X_ACT_MAC_OFF   0x0010 /* MAC transmit and receive off */
#define LAN865X_ACT_PROBE     0x0020 /* see whether the chip answers */
#define LAN865X_ACT_REINIT    0x0040 /* reset and configure the chip */
#define LAN865X_ACT_MAC_ON    0x0080 /* MAC on, with address and filter */
#define LAN865X_ACT_LINK_POLL 0x0100 /* read the link state */

struct lan865x_sm {
	enum lan865x_state state;
	bool want_up;	    /* the interface is set up */
	bool quiet;	    /* in RECOVERY: retries are not logged */
	unsigned int fails; /* failed transactions in a row */
};

/* Starts in DETACHED with the interface down. */
void lan865x_sm_init(struct lan865x_sm *sm);

/*
 * Moves sm on by one event and returns the actions (LAN865X_ACT_*) the
 * caller must carry out. An event a state does not expect changes
 * nothing and returns 0.
 */
unsigned int lan865x_sm_event(struct lan865x_sm *sm, enum lan865x_event ev);

/*
 * Whether the data path runs: the chip is configured and answers (DOWN
 * or UP), so data transactions may be made.
 */
bool lan865x_sm_running(const struct lan865x_sm *sm);

/* Names for log lines: "UP", and "chip configured again". */
const char *lan865x_state_name(enum lan865x_state st);
const char *lan865x_event_text(enum lan865x_event ev);

#endif /* LAN865X_STATE_H */
