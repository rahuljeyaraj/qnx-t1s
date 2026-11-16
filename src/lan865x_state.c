/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Interface state machine of the io-sock glue; see lan865x_state.h.
 *
 * The rules behind the table:
 * - The link goes down whenever UP is left, and comes back only through
 *   the link poll after the chip is configured again.
 * - A chip that reset itself has lost only its configuration, so the
 *   frame being sent is kept and sent again from its start (TC6 7.5.1
 *   allows it). A chip that stopped answering may have lost anything,
 *   so the waiting frames are dropped and counted.
 * - The probes of RECOVERY and the attempts they lead to are logged
 *   once, when RECOVERY is entered, and again when the chip is back.
 */

#include <stdbool.h>
#include <stddef.h>

#include "lan865x_state.h"

void
lan865x_sm_init(struct lan865x_sm *sm)
{
	sm->state = LAN865X_ST_DETACHED;
	sm->want_up = false;
	sm->quiet = false;
	sm->fails = 0;
}

/* The chip answers and is configured: DOWN and UP. */
static unsigned int
lan865x_sm_running_event(struct lan865x_sm *sm, enum lan865x_event ev)
{
	bool up;

	up = sm->state == LAN865X_ST_UP;
	switch (ev) {
	case LAN865X_EV_IF_UP:
		sm->want_up = true;
		if (up)
			return (0);
		sm->state = LAN865X_ST_UP;
		return (LAN865X_ACT_MAC_ON | LAN865X_ACT_LINK_POLL);
	case LAN865X_EV_IF_DOWN:
		sm->want_up = false;
		if (!up)
			return (LAN865X_ACT_FLUSH);
		sm->state = LAN865X_ST_DOWN;
		return (LAN865X_ACT_LINK_DOWN | LAN865X_ACT_FLUSH |
		    LAN865X_ACT_MAC_OFF);
	case LAN865X_EV_CHIP_RESET:
		sm->state = LAN865X_ST_REINIT;
		sm->quiet = false;
		return (LAN865X_ACT_LOG | LAN865X_ACT_LINK_DOWN |
		    LAN865X_ACT_REINIT);
	case LAN865X_EV_XFER_OK:
		sm->fails = 0;
		return (0);
	case LAN865X_EV_XFER_FAIL:
		if (++sm->fails < LAN865X_SM_FAILS)
			return (0);
		sm->state = LAN865X_ST_RECOVERY;
		sm->quiet = true;
		return (
		    LAN865X_ACT_LOG | LAN865X_ACT_LINK_DOWN | LAN865X_ACT_DROP);
	case LAN865X_EV_TICK:
		return (up ? LAN865X_ACT_LINK_POLL : 0);
	default:
		return (0);
	}
}

unsigned int
lan865x_sm_event(struct lan865x_sm *sm, enum lan865x_event ev)
{
	unsigned int act;

	switch (sm->state) {
	case LAN865X_ST_DETACHED:
		if (ev != LAN865X_EV_ATTACHED)
			return (0);
		sm->state = LAN865X_ST_DOWN;
		sm->fails = 0;
		return (0);
	case LAN865X_ST_DOWN:
	case LAN865X_ST_UP:
		return (lan865x_sm_running_event(sm, ev));
	case LAN865X_ST_REINIT:
	case LAN865X_ST_RECOVERY:
		break;
	}

	/* REINIT and RECOVERY: the chip cannot be used. */
	switch (ev) {
	case LAN865X_EV_IF_UP:
		sm->want_up = true;
		return (0);
	case LAN865X_EV_IF_DOWN:
		sm->want_up = false;
		return (LAN865X_ACT_FLUSH);
	case LAN865X_EV_TICK:
		return (sm->state == LAN865X_ST_RECOVERY ? LAN865X_ACT_PROBE :
							   LAN865X_ACT_REINIT);
	case LAN865X_EV_PROBE_OK:
		if (sm->state != LAN865X_ST_RECOVERY)
			return (0);
		sm->state = LAN865X_ST_REINIT;
		return (LAN865X_ACT_REINIT);
	case LAN865X_EV_REINIT_OK:
		if (sm->state != LAN865X_ST_REINIT)
			return (0);
		sm->quiet = false;
		sm->fails = 0;
		if (sm->want_up) {
			sm->state = LAN865X_ST_UP;
			act = LAN865X_ACT_MAC_ON | LAN865X_ACT_LINK_POLL;
		} else {
			sm->state = LAN865X_ST_DOWN;
			act = LAN865X_ACT_MAC_OFF;
		}
		return (LAN865X_ACT_LOG | act);
	case LAN865X_EV_REINIT_FAIL:
		if (sm->state != LAN865X_ST_REINIT)
			return (0);
		sm->state = LAN865X_ST_RECOVERY;
		act = sm->quiet ? 0 : LAN865X_ACT_LOG;
		sm->quiet = true;
		return (act | LAN865X_ACT_DROP);
	default:
		return (0);
	}
}

bool
lan865x_sm_running(const struct lan865x_sm *sm)
{
	return (sm->state == LAN865X_ST_DOWN || sm->state == LAN865X_ST_UP);
}

const char *
lan865x_state_name(enum lan865x_state st)
{
	switch (st) {
	case LAN865X_ST_DETACHED:
		return ("DETACHED");
	case LAN865X_ST_DOWN:
		return ("DOWN");
	case LAN865X_ST_UP:
		return ("UP");
	case LAN865X_ST_REINIT:
		return ("REINIT");
	case LAN865X_ST_RECOVERY:
		return ("RECOVERY");
	}
	return ("?");
}

const char *
lan865x_event_text(enum lan865x_event ev)
{
	switch (ev) {
	case LAN865X_EV_ATTACHED:
		return ("chip configured");
	case LAN865X_EV_IF_UP:
		return ("interface up");
	case LAN865X_EV_IF_DOWN:
		return ("interface down");
	case LAN865X_EV_CHIP_RESET:
		return ("chip reset itself or asked for a reset");
	case LAN865X_EV_XFER_OK:
		return ("transfer answered");
	case LAN865X_EV_XFER_FAIL:
		return ("transfers failed");
	case LAN865X_EV_TICK:
		return ("tick");
	case LAN865X_EV_PROBE_OK:
		return ("chip answers again");
	case LAN865X_EV_PROBE_FAIL:
		return ("chip not answering");
	case LAN865X_EV_REINIT_OK:
		return ("chip configured again");
	case LAN865X_EV_REINIT_FAIL:
		return ("configuring the chip failed");
	}
	return ("?");
}
