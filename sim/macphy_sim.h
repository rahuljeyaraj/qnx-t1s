/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * A simulated Microchip LAN8650/1 MAC-PHY on the far side of an SPI bus,
 * used by the host tests in place of the chip.
 *
 * It is written from these documents only, never from driver code, so
 * that a misreading in the driver shows up as a failed test instead of
 * being repeated here:
 *
 *   TC6  OPEN Alliance 10BASE-T1x MAC-PHY Serial Interface, version 1.1
 *   DS   LAN8650/1 data sheet, DS60001734E
 *   AN   AN1760, LAN8650/1 Configuration Application Note, DS60001760G
 *
 * Modelled: the registers the driver uses, with their reset values and
 * access types; control transactions with any number of commands per
 * transaction, protected mode and address increment disable; header
 * parity errors; loss of framing; software and pin reset; the AN1760
 * indirect read. Data chunks carry no frame data: each one is answered
 * with an empty payload and a valid footer.
 *
 * Plain C99. The caller owns the memory: declare a struct macphy_sim and
 * pass it to sim_init(). Not thread-safe.
 */

#ifndef MACPHY_SIM_H
#define MACPHY_SIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Registers in the simulated register file (see sim_regs[]). */
#define SIM_NREGS 30

/* The AN1760 configuration area, MMS 4 0x00D0 to 0x00FF. */
#define SIM_AN_FIRST 0x00d0
#define SIM_AN_COUNT 48

/* Transfers kept in the trace, and bytes kept of each one. */
#define SIM_TRACE_LEN	8
#define SIM_TRACE_BYTES 1088

/* LAN8651 silicon revisions B1 and B0 as DEVID reads them (DS 11.6.6). */
#define SIM_DEVID_LAN8651_B1 0x00086512u
#define SIM_DEVID_LAN8651_B0 0x00086511u

/* One SPI transfer (one CS-low period) as the bus saw it. */
struct sim_xfer_rec {
	size_t len; /* bytes transferred; mosi/miso hold the first ones */
	uint8_t mosi[SIM_TRACE_BYTES];
	uint8_t miso[SIM_TRACE_BYTES];
};

/* A one-shot bit flip in the next transfer. */
struct sim_flip {
	bool armed;
	size_t byte; /* offset in the transfer */
	uint8_t mask;
};

struct macphy_sim {
	uint32_t reg[SIM_NREGS];   /* values, in sim_regs[] order */
	uint16_t an[SIM_AN_COUNT]; /* AN1760 area */
	uint16_t trim[256];	   /* indirect-read space (AN) */
	uint32_t devid;		   /* DEVID after every reset */
	uint64_t now_us;	   /* simulated time */
	uint64_t ready_us;	   /* a reset ends at this time */
	uint32_t reset_us;	   /* how long a reset lasts */
	bool pin_reset;		   /* RESET_N held low */
	bool swreset_pending;	   /* SWRESET written, waiting for CS */
	bool mute;		   /* fault: not answering */
	unsigned hdr_bad;	   /* fault: transfers left to spoil */
	struct sim_flip miso_flip; /* fault: flip a bit the host reads */
	struct sim_flip mosi_flip; /* fault: flip a bit the chip reads */
	uint32_t nxfers;	   /* transfers since sim_init() */
	uint32_t mixed;		   /* transfers mixing data and control */
	unsigned trace_next;
	unsigned trace_count;
	struct sim_xfer_rec trace[SIM_TRACE_LEN];
};

/* Power-on state: LAN8651 B1, reset complete, resets take no time. */
void sim_init(struct macphy_sim *s);

/*
 * One SPI transfer of len bytes with CS low from the first byte to the
 * last: tx is MOSI, rx receives MISO. tx and rx may be the same buffer.
 * Always returns 0, like a bus that cannot fail.
 */
int sim_xfer(struct macphy_sim *s, const uint8_t *tx, uint8_t *rx, size_t len);

/* Lets simulated time pass, so that a reset in progress can finish. */
void sim_delay_us(struct macphy_sim *s, uint32_t us);

/*
 * Drives RESET_N: asserting it resets the chip and keeps it in reset;
 * releasing it starts the reset time (sim_set_reset_time()).
 */
void sim_reset_pin(struct macphy_sim *s, bool assert);

/* DEVID value from the next reset on, and now. */
void sim_set_devid(struct macphy_sim *s, uint32_t devid);

/* How long the chip ignores SPI after a reset. */
void sim_set_reset_time(struct macphy_sim *s, uint32_t us);

/* Value the AN1760 indirect read returns for addr. */
void sim_set_trim(struct macphy_sim *s, uint8_t addr, uint16_t val);

/*
 * Reads or sets a register directly, ignoring access types. Unknown
 * registers read 0 and ignore pokes.
 */
uint32_t sim_peek(const struct macphy_sim *s, unsigned int mms,
    unsigned int addr);
void sim_poke(struct macphy_sim *s, unsigned int mms, unsigned int addr,
    uint32_t val);

/* Faults for the next transfer, or the next n transfers. */
void sim_fault_miso_flip(struct macphy_sim *s, size_t byte, uint8_t mask);
void sim_fault_mosi_flip(struct macphy_sim *s, size_t byte, uint8_t mask);
void sim_fault_hdr_bad(struct macphy_sim *s, unsigned int n);
/* While on, MISO is all ones and MOSI is ignored. */
void sim_fault_mute(struct macphy_sim *s, bool on);

/*
 * A recent transfer: back 0 is the last one, 1 the one before. NULL if
 * the trace holds fewer.
 */
const struct sim_xfer_rec *sim_trace(const struct macphy_sim *s,
    unsigned int back);

#endif /* MACPHY_SIM_H */
