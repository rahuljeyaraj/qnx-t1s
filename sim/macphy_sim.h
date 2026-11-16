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
 *   802.3  IEEE 802.3 (frame padding and FCS)
 *
 * Modelled: the registers the driver uses, with their reset values and
 * access types; control transactions with any number of commands per
 * transaction, protected mode and address increment disable; header
 * parity errors; loss of framing; software and pin reset; the AN1760
 * indirect read and the registers AN1760 writes, kept as plain storage
 * since the documents give no behaviour for most of them. A log of
 * register writes lets tests check what the host wrote, and in which
 * order.
 *
 * Data transactions carry frames both ways. Transmit chunks are checked
 * as TC6 7.3.8 describes and collected in a buffer of 48 chunks; a
 * complete frame goes to the wire, padded and with its FCS, through a
 * callback (sim_set_wire(), sim_link()). Frames from the wire
 * (sim_wire_rx()) pass the MAC address filter into a receive buffer and
 * go to the host in receive chunks, aligned as CONFIG0.RFA selects (00
 * and 01; 10 is treated as 01), with the FCS kept unless MAC_NCFGR.RFCS
 * is set. Footers carry RCA, TXC, EXST and SYNC, and the IRQ_N pin
 * follows TC6 7.7. Not modelled: sequence bits, timestamps, cut-through,
 * the type ID filter, collisions and timing on the wire.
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
#define SIM_NREGS 31

/*
 * The area AN1760 writes, MMS 4 0x0040 to 0x00FF: plain 16-bit storage,
 * 0 after reset. Registers of the register file inside it (CDCTL0) keep
 * their own reset values and access types.
 */
#define SIM_AN_FIRST 0x0040
#define SIM_AN_COUNT 192

/* Register writes kept in the write log. */
#define SIM_WLOG_LEN 256

/* Transfers kept in the trace, and bytes kept of each one. */
#define SIM_TRACE_LEN	8
#define SIM_TRACE_BYTES 1088

/* LAN8651 silicon revisions B1 and B0 as DEVID reads them (DS 11.6.6). */
#define SIM_DEVID_LAN8651_B1 0x00086512u
#define SIM_DEVID_LAN8651_B0 0x00086511u

/* Largest chunk payload, in bytes (DS 11.1.5: 32 or 64). */
#define SIM_CHUNK_MAX 64

/* Transmit buffer in chunks: BUFSTS.TXC after reset (DS 11.1.8). */
#define SIM_TX_CHUNKS 48

/*
 * Receive buffer: bytes of frames waiting for the host, and frames. The
 * data sheet gives no size; this is enough for two full-size frames.
 */
#define SIM_RX_BYTES  4096
#define SIM_RX_FRAMES 64

/*
 * Frames on the wire, FCS included: at least 64 bytes, at most 1518, or
 * 1536 with MAC_NCFGR.MAXFS (IEEE 802.3 4.4.2; DS 11.2.2).
 */
#define SIM_WIRE_MIN 64
#define SIM_WIRE_MAX 1536

/* One SPI transfer (one CS-low period) as the bus saw it. */
struct sim_xfer_rec {
	size_t len; /* bytes transferred; mosi/miso hold the first ones */
	uint8_t mosi[SIM_TRACE_BYTES];
	uint8_t miso[SIM_TRACE_BYTES];
};

/* One register write the chip carried out, as the host sent it. */
struct sim_wr {
	uint8_t mms;
	uint16_t addr;
	uint32_t val;
};

/* A one-shot bit flip in the next transfer. */
struct sim_flip {
	bool armed;
	size_t byte; /* offset in the transfer */
	uint8_t mask;
};

/* A frame in the transmit or receive buffer. */
struct sim_frame {
	uint16_t start; /* offset in the buffer */
	uint16_t len;	/* bytes */
	uint8_t chunks; /* transmit: chunk slots the frame holds */
	bool fd;	/* receive: report Frame Drop at its end */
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
	bool sa_active[4];	   /* MAC_SABn/SATn pair in use (DS 6.4.4) */

	/* Transmit side: a byte ring of frames, in arrival order. */
	uint8_t tx_buf[(SIM_TX_CHUNKS + 1) * SIM_CHUNK_MAX];
	size_t tx_head; /* first byte of the oldest frame */
	size_t tx_used; /* bytes of complete frames */
	struct sim_frame txq[SIM_TX_CHUNKS]; /* complete frames */
	unsigned int txq_head;
	unsigned int txq_count;
	unsigned int tx_slots; /* chunk slots in use */
	int tx_state;	       /* where the frame from the host stands */
	size_t tx_cur_len;     /* bytes of the frame being received */
	unsigned int tx_cur_chunks;
	bool wire_hold; /* keep complete frames off the wire */
	void (*wire_fn)(void *arg, const uint8_t *frame, size_t len);
	void *wire_arg;

	/* Receive side: a byte ring of frames, in arrival order. */
	uint8_t rx_buf[SIM_RX_BYTES];
	size_t rx_head;
	size_t rx_used;
	struct sim_frame rxq[SIM_RX_FRAMES];
	unsigned int rxq_head;
	unsigned int rxq_count;
	size_t rx_off;	    /* bytes of the oldest frame already sent */
	bool rx_fd_pending; /* TC6 7.5.1: report a terminated frame */

	/* IRQ_N (TC6 7.7) depends on the last data footer sent. */
	uint32_t last_ftr;

	bool fault_fd;		 /* next frame from the wire gets FD */
	unsigned int fault_txc0; /* data chunks left with no credit */

	/* Counters for the tests, since sim_init(). */
	uint32_t nxfers;      /* transfers */
	uint32_t mixed;	      /* transfers mixing data and control */
	uint32_t tx_frames;   /* frames sent to the wire */
	uint32_t tx_dropped;  /* complete frames too long to send */
	uint32_t rx_frames;   /* frames taken into the receive buffer */
	uint32_t rx_ignored;  /* RX off, SYNC 0, or filtered out */
	uint32_t rx_bad;      /* wrong length or FCS on the wire */
	uint32_t rx_overflow; /* no room: RXBOE */

	/*
	 * Every register write the chip carried out, in order, whether or
	 * not the register exists: wlog[i] for i below SIM_WLOG_LEN and
	 * nwlog. Survives resets; sim_wlog_clear() empties it.
	 */
	struct sim_wr wlog[SIM_WLOG_LEN];
	unsigned int nwlog;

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

/*
 * True while IRQ_N is asserted (low): from a reset until STATUS0.RESETC
 * is cleared (DS 4.1.2), and for the TC6 7.7 events: receive data, transmit
 * credits or extended status that the last data footer did not show. A
 * data chunk deasserts it; a control transaction does not.
 */
bool sim_irq_asserted(const struct macphy_sim *s);

/* DEVID value from the next reset on, and now. */
void sim_set_devid(struct macphy_sim *s, uint32_t devid);

/* How long the chip ignores SPI after a reset. */
void sim_set_reset_time(struct macphy_sim *s, uint32_t us);

/* Value the AN1760 indirect read returns for addr. */
void sim_set_trim(struct macphy_sim *s, uint8_t addr, uint16_t val);

/*
 * Reads or sets a register directly, ignoring access types and side
 * effects. Unknown registers read 0 and ignore pokes.
 */
uint32_t sim_peek(const struct macphy_sim *s, unsigned int mms,
    unsigned int addr);
void sim_poke(struct macphy_sim *s, unsigned int mms, unsigned int addr,
    uint32_t val);

/*
 * The wire. Frames the MAC sends go to fn(arg, frame, len), FCS included;
 * with no fn they are counted and dropped. sim_link() wires two
 * simulators to each other.
 */
void sim_set_wire(struct macphy_sim *s,
    void (*fn)(void *arg, const uint8_t *frame, size_t len), void *arg);
void sim_link(struct macphy_sim *a, struct macphy_sim *b);

/*
 * A frame arrives from the wire: len bytes, FCS included. The MAC takes
 * it if SYNC = 1 and MAC_NCR.RXEN = 1, its length and FCS are right and
 * the address filter passes it (DS 6.4, 6.5.1.5).
 */
void sim_wire_rx(struct macphy_sim *s, const uint8_t *frame, size_t len);

/*
 * While held, complete frames stay in the transmit buffer and hold their
 * credits, as on a busy medium. sim_wire_release() sends up to n held
 * frames and returns how many it sent; ending the hold sends them all.
 */
void sim_wire_hold(struct macphy_sim *s, bool on);
unsigned int sim_wire_release(struct macphy_sim *s, unsigned int n);

/*
 * The frame the MAC puts on the wire for a frame from the host: padded
 * with zeros to 60 bytes, then the FCS (802.3 3.2.8, 3.2.9). out must
 * hold len + 4 bytes and at least 64. Returns the length on the wire.
 */
size_t sim_wire_frame(const uint8_t *frame, size_t len, uint8_t *out);

/* Faults for the next transfer, or the next n transfers. */
void sim_fault_miso_flip(struct macphy_sim *s, size_t byte, uint8_t mask);
void sim_fault_mosi_flip(struct macphy_sim *s, size_t byte, uint8_t mask);
void sim_fault_hdr_bad(struct macphy_sim *s, unsigned int n);
/* While on, MISO is all ones and MOSI is ignored. */
void sim_fault_mute(struct macphy_sim *s, bool on);
/* The next frame taken from the wire ends with FD = 1 (TC6 7.3.7). */
void sim_fault_fd(struct macphy_sim *s);
/* The next n data chunks find no transmit credit and report TXC = 0. */
void sim_fault_txc_zero(struct macphy_sim *s, unsigned int n);
/* The chip resets itself now: SYNC = 0, RESETC = 1 (TC6 7.6). */
void sim_fault_reset(struct macphy_sim *s);

/* Empties the write log. */
void sim_wlog_clear(struct macphy_sim *s);

/*
 * A recent transfer: back 0 is the last one, 1 the one before. NULL if
 * the trace holds fewer.
 */
const struct sim_xfer_rec *sim_trace(const struct macphy_sim *s,
    unsigned int back);

#endif /* MACPHY_SIM_H */
