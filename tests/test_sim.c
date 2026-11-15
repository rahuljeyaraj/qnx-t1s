/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Self-tests for the simulated MAC-PHY, independent of the driver: each
 * test builds the MOSI bytes by hand, runs one transfer and compares the
 * MISO bytes with what TC6 and the LAN8650/1 data sheet say the chip
 * sends. Header words come from facts worked out separately from the
 * spec (TC6 7.3.6, 7.3.7, 7.4.1, 8.5.2), not from the driver's builders.
 */

#include <stdint.h>
#include <string.h>

#include "macphy_sim.h"
#include "t.h"

/* A 32-bit word as four bytes, most significant first (TC6 7.1). */
#define W(x)                                                            \
	(uint8_t)((uint32_t)(x) >> 24), (uint8_t)((uint32_t)(x) >> 16), \
	    (uint8_t)((uint32_t)(x) >> 8), (uint8_t)(x)

/* Control headers: WNR, MMS, ADDR, LEN, parity (TC6 7.4.1). */
#define RD_IDVER       0x00000001u
#define RD_PHYID       0x00000100u
#define RD_STDCAP      0x00000200u
#define WR_RESET       0x20000300u
#define RD_RESET       0x00000301u
#define RD_CONFIG0     0x00000400u
#define WR_CONFIG0     0x20000401u
#define RD_STATUS0     0x00000800u
#define WR_STATUS0     0x20000801u
#define WR_IMASK0      0x20000c00u
#define WR_IDVER       0x20000000u
#define RD_RSVD7       0x00000700u
#define WR_RSVD7       0x20000701u
#define WR_HRB	       0x21002000u
#define RD_SAT1	       0x01002301u
#define WR_SAT1	       0x21002300u
#define RD_MIDVER      0x04ca0000u
#define RD_DEVID       0x0a009400u
#define RD_IDVER_4     0x00000007u /* 4 registers from IDVER */
#define RD_IDVER_2_AID 0x10000003u /* IDVER twice, AID set */
#define WR_IR_ADDR     0x2400d801u
#define WR_IR_CTRL     0x2400da00u
#define RD_IR_DATA     0x0400d901u

/* Data headers and footers (TC6 7.3.6, 7.3.7, 7.5.1). */
#define DATA_POLL    0x80000000u
#define FTR_IDLE     0x2000003fu /* SYNC, TXC 31 */
#define FTR_UNSYNCED 0x8000003fu /* EXST, SYNC 0, TXC 31 */
#define HDR_BAD	     0xc0000001u

/* Register values from the data sheet. */
#define STATUS0_RESETC 0x00000040u
#define STATUS0_HDRE   0x00000020u
#define STATUS0_LOFE   0x00000010u
#define STATUS0_CDPE   0x00001000u

static struct macphy_sim sim;
static uint8_t rx[512];

static uint32_t
word(const uint8_t *b, size_t i)
{
	return ((uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 |
	    (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3]);
}

static uint32_t
status0(void)
{
	return (sim_peek(&sim, 0, 0x0008));
}

/* One transfer. rx is filled with a pattern first, so stale bytes show. */
static void
xfer(const uint8_t *tx, size_t len)
{
	memset(rx, 0x5a, sizeof(rx));
	sim_xfer(&sim, tx, rx, len);
}

/* Reads one register with a single-command transaction. */
static uint32_t
read_reg(uint32_t hdr)
{
	uint8_t tx[] = { W(hdr), W(0), W(0) };

	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 1), hdr);
	return (word(rx, 2));
}

/* Writes one register; checks the echo (TC6 7.4.2). */
static void
write_reg(uint32_t hdr, uint32_t val)
{
	uint8_t tx[] = { W(hdr), W(val), W(0) };
	const uint8_t want[] = { W(hdr), W(val) };

	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx + 4, want, sizeof(want));
}

/* Out of reset: SYNC set, RESETC cleared, as after configuration. */
static void
synced(void)
{
	sim_init(&sim);
	write_reg(WR_STATUS0, STATUS0_RESETC);
	write_reg(WR_CONFIG0, 0x00009006);
}

/* TC6 7.4.3: echoed header, then the value; DS 11.1.1. */
static void
test_read_idver(void)
{
	const uint8_t tx[] = { W(RD_IDVER), W(0), W(0) };
	const uint8_t want[] = { W(RD_IDVER), W(0x00000011) };

	sim_init(&sim);
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx + 4, want, sizeof(want));
	T_EQ_U32(status0(), STATUS0_RESETC);
}

/* Identification registers, DS 11.1.2, 11.1.3, 11.5.57, 11.6.6. */
static void
test_read_ids(void)
{
	sim_init(&sim);
	T_EQ_U32(read_reg(RD_PHYID), 0x0007c1b3);
	T_EQ_U32(read_reg(RD_STDCAP), 0x000005e5);
	T_EQ_U32(read_reg(RD_MIDVER), 0x00000a10);
	T_EQ_U32(read_reg(RD_DEVID), 0x00086512);
	sim_set_devid(&sim, SIM_DEVID_LAN8651_B0);
	T_EQ_U32(read_reg(RD_DEVID), 0x00086511);
}

/* LEN = 3 reads four consecutive registers (TC6 7.4.1, 7.4.3). */
static void
test_read_n(void)
{
	const uint8_t tx[] = { W(RD_IDVER_4), W(0), W(0), W(0), W(0), W(0) };
	const uint8_t want[] = { W(RD_IDVER_4), W(0x00000011), W(0x0007c1b3),
		W(0x000005e5), W(0) };

	sim_init(&sim);
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx + 4, want, sizeof(want));
}

/* AID set: the address does not advance (TC6 7.4.1; DS 11.1.3 AIDC). */
static void
test_read_aid(void)
{
	const uint8_t tx[] = { W(RD_IDVER_2_AID), W(0), W(0), W(0) };
	const uint8_t want[] = { W(RD_IDVER_2_AID), W(0x11), W(0x11) };

	sim_init(&sim);
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx + 4, want, sizeof(want));
}

/* TC6 7.4.2: the write and its data are echoed one word later. */
static void
test_write_echo(void)
{
	const uint8_t tx[] = { W(WR_CONFIG0), W(0x00009006), W(0) };
	const uint8_t want[] = { W(WR_CONFIG0), W(0x00009006) };

	sim_init(&sim);
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx + 4, want, sizeof(want));
	T_EQ_U32(read_reg(RD_CONFIG0), 0x00009006);
	T_EQ_U32(status0() & STATUS0_LOFE, 0);
}

/* TC6 7.4.3: read-only and unknown registers ignore writes. */
static void
test_ro_and_unknown(void)
{
	sim_init(&sim);
	write_reg(WR_IDVER, 0);
	T_EQ_U32(read_reg(RD_IDVER), 0x00000011);
	write_reg(WR_RSVD7, 0xffffffff);
	T_EQ_U32(read_reg(RD_RSVD7), 0);
}

/* Read-only bits inside writable registers (DS 11.1.5, 11.2.6). */
static void
test_rw_masks(void)
{
	sim_init(&sim);
	write_reg(WR_CONFIG0, 0xffffffff);
	T_EQ_U32(read_reg(RD_CONFIG0), 0x0000ffe7);
	write_reg(WR_SAT1, 0xffffffff);
	T_EQ_U32(read_reg(RD_SAT1), 0x0001ffff);
}

/* SYNC: once 1, only a reset clears it (TC6 9.2.5.2, DS 11.1.5). */
static void
test_sync_sticky(void)
{
	sim_init(&sim);
	write_reg(WR_CONFIG0, 0x00008006);
	write_reg(WR_CONFIG0, 0x00000006);
	T_EQ_U32(read_reg(RD_CONFIG0), 0x00008006);
}

/* STATUS0 bits are write-1-to-clear; PHYINT is read-only (DS 11.1.6). */
static void
test_w1c(void)
{
	sim_init(&sim);
	sim_poke(&sim, 0, 0x0008, 0x000000d1); /* PHYINT RESETC LOFE TXPE */
	write_reg(WR_STATUS0, STATUS0_RESETC);
	T_EQ_U32(read_reg(RD_STATUS0), 0x00000091);
	write_reg(WR_STATUS0, 0x00000091);
	T_EQ_U32(read_reg(RD_STATUS0), 0x00000080);
}

/*
 * Several commands in one transaction: each header follows the last
 * word of the previous command (TC6 7.4.2, 7.4.3).
 */
static void
test_back_to_back(void)
{
	const uint8_t tx[] = { W(WR_CONFIG0), W(0x00008006), W(0),
		W(RD_CONFIG0), W(0), W(0) };

	sim_init(&sim);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 1), WR_CONFIG0);
	T_EQ_U32(word(rx, 2), 0x00008006);
	T_EQ_U32(word(rx, 4), RD_CONFIG0);
	T_EQ_U32(word(rx, 5), 0x00008006);
	T_EQ_U32(status0() & STATUS0_LOFE, 0);
}

/*
 * SWRESET takes effect when CS goes high, so a read later in the same
 * transaction still sees the old state (TC6 9.2.4.2, DS 11.1.4). After
 * it, SYNC = 0 and RESETC = 1 (TC6 7.6).
 */
static void
test_swreset(void)
{
	const uint8_t tx[] = { W(WR_RESET), W(1), W(0), W(RD_CONFIG0), W(0),
		W(0) };

	synced();
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 5), 0x00009006);
	T_EQ_U32(read_reg(RD_CONFIG0), 0x00000006);
	T_EQ_U32(read_reg(RD_STATUS0), STATUS0_RESETC);
	T_EQ_U32(read_reg(RD_RESET), 0);
}

/* A reset in progress: no answer (all ones) until it ends. */
static void
test_reset_time(void)
{
	const uint8_t tx[] = { W(RD_IDVER), W(0), W(0) };
	const uint8_t ones[] = { W(0xffffffff), W(0xffffffff), W(0xffffffff) };

	sim_init(&sim);
	sim_set_reset_time(&sim, 1000);
	write_reg(WR_RESET, 1);
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx, ones, sizeof(ones));
	sim_delay_us(&sim, 999);
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx, ones, sizeof(ones));
	sim_delay_us(&sim, 1);
	T_EQ_U32(read_reg(RD_IDVER), 0x00000011);
}

/* RESET_N low resets the chip and holds it (DS 4.1.1.2). */
static void
test_reset_pin(void)
{
	const uint8_t tx[] = { W(RD_IDVER), W(0), W(0) };

	synced();
	sim_reset_pin(&sim, true);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 1), 0xffffffff);
	T_EQ_U32(word(rx, 2), 0xffffffff);
	sim_reset_pin(&sim, false);
	T_EQ_U32(read_reg(RD_CONFIG0), 0x00000006);
	T_EQ_U32(read_reg(RD_STATUS0), STATUS0_RESETC);
}

/* Protected read: each value followed by its complement (TC6 7.4.4). */
static void
test_protected_read(void)
{
	const uint8_t tx[] = { W(RD_IDVER), W(0), W(0), W(0) };
	const uint8_t want[] = { W(RD_IDVER), W(0x00000011), W(0xffffffee) };

	sim_init(&sim);
	/* PROTE is first set with an unprotected write (DS 11.1.5). */
	write_reg(WR_CONFIG0, 0x00000026);
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx + 4, want, sizeof(want));
}

/*
 * Protected write: a value whose complement does not match is not
 * written and sets CDPE; the echo shows what arrived (TC6 7.4.4, 9.2.8.2).
 */
static void
test_protected_write(void)
{
	const uint8_t good[] = { W(WR_HRB), W(0x12345678), W(0xedcba987),
		W(0) };
	/* The complement's bit 0 is wrong. */
	const uint8_t bad[] = { W(WR_HRB), W(0x0000aaaa), W(0xffff5554), W(0) };

	sim_init(&sim);
	write_reg(WR_CONFIG0, 0x00000026);
	xfer(good, sizeof(good));
	T_EQ_BYTES(rx + 4, good, 12);
	T_EQ_U32(sim_peek(&sim, 1, 0x0020), 0x12345678);
	T_EQ_U32(status0() & STATUS0_CDPE, 0);
	xfer(bad, sizeof(bad));
	T_EQ_BYTES(rx + 4, bad, 12);
	T_EQ_U32(sim_peek(&sim, 1, 0x0020), 0x12345678);
	T_EQ_U32(status0() & STATUS0_CDPE, STATUS0_CDPE);
}

/*
 * A header with bad parity: HDRE, then 0xC0000001 from the second word
 * to CS high, and the rest of MOSI is ignored (TC6 7.5.1).
 */
static void
test_hdr_parity(void)
{
	const uint8_t tx[] = { W(RD_IDVER ^ 1), W(0), W(0), W(WR_CONFIG0),
		W(0x00008006), W(0) };
	const uint8_t want[] = { W(HDR_BAD), W(HDR_BAD), W(HDR_BAD), W(HDR_BAD),
		W(HDR_BAD) };

	sim_init(&sim);
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx + 4, want, sizeof(want));
	T_EQ_U32(status0() & STATUS0_HDRE, STATUS0_HDRE);
	T_EQ_U32(sim_peek(&sim, 0, 0x0004), 0x00000006);
}

/* Commands before the bad header are still performed (TC6 7.5.1). */
static void
test_hdr_parity_second(void)
{
	const uint8_t tx[] = { W(WR_CONFIG0), W(0x00008006), W(0),
		W(RD_IDVER ^ 1), W(0), W(0) };

	sim_init(&sim);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 1), WR_CONFIG0);
	T_EQ_U32(word(rx, 2), 0x00008006);
	T_EQ_U32(word(rx, 4), HDR_BAD);
	T_EQ_U32(word(rx, 5), HDR_BAD);
	T_EQ_U32(sim_peek(&sim, 0, 0x0004), 0x00008006);
}

/* CS high before the end of a command: LOFE (TC6 7.5.2). */
static void
test_lofe(void)
{
	const uint8_t no_tail[] = { W(WR_CONFIG0), W(0x00008006) };
	const uint8_t part[] = { W(RD_IDVER), 0, 0 };

	sim_init(&sim);
	xfer(no_tail, sizeof(no_tail));
	T_EQ_U32(status0() & STATUS0_LOFE, STATUS0_LOFE);
	sim_init(&sim);
	xfer(part, sizeof(part));
	T_EQ_U32(status0() & STATUS0_LOFE, STATUS0_LOFE);
}

/*
 * SYNC = 0: footers from the second word on, whatever the chunk size
 * (TC6 7.6); EXST because RESETC is set (TC6 9.2.8.8).
 */
static void
test_data_unsynced(void)
{
	uint8_t tx[68];
	size_t i;

	sim_init(&sim);
	memset(tx, 0, sizeof(tx));
	tx[0] = 0x80;
	xfer(tx, sizeof(tx));
	for (i = 1; i < 17; i++)
		T_EQ_U32(word(rx, i), FTR_UNSYNCED);
}

/*
 * SYNC = 1, nothing to receive: an empty 64-byte payload then the footer,
 * chunk after chunk (TC6 7.2, 7.3.3, 7.3.7).
 */
static void
test_data_synced(void)
{
	uint8_t tx[2 * 68], zero[64];

	synced();
	memset(tx, 0, sizeof(tx));
	memset(zero, 0, sizeof(zero));
	tx[0] = 0x80;
	tx[68] = 0x80;
	xfer(tx, sizeof(tx));
	T_EQ_BYTES(rx, zero, 64);
	T_EQ_U32(word(rx, 16), FTR_IDLE);
	T_EQ_BYTES(rx + 68, zero, 64);
	T_EQ_U32(word(rx, 33), FTR_IDLE);
	T_EQ_U32(status0() & STATUS0_LOFE, 0);
}

/* CONFIG0.BPS = 101: 32-byte payloads (DS 11.1.5). */
static void
test_data_32(void)
{
	uint8_t tx[36];

	sim_init(&sim);
	write_reg(WR_STATUS0, STATUS0_RESETC);
	write_reg(WR_CONFIG0, 0x00009005);
	memset(tx, 0, sizeof(tx));
	tx[0] = 0x80;
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 8), FTR_IDLE);
	T_EQ_U32(status0() & STATUS0_LOFE, 0);
}

/* EXST follows unmasked STATUS0 bits (TC6 7.3.7, 9.2.11). */
static void
test_exst(void)
{
	const uint8_t tx[] = { W(DATA_POLL), W(0), W(0), W(0), W(0), W(0), W(0),
		W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0) };

	synced();
	sim_poke(&sim, 0, 0x0008, STATUS0_LOFE);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 16), FTR_IDLE);
	write_reg(WR_IMASK0, 0);
	xfer(tx, sizeof(tx));
	T_ASSERT((word(rx, 16) & 0x80000000u) != 0);
}

/* A data header inside a control transaction is counted, not run. */
static void
test_mixed(void)
{
	const uint8_t tx[] = { W(RD_IDVER), W(0), W(0), W(DATA_POLL), W(0),
		W(0) };

	synced();
	xfer(tx, sizeof(tx));
	T_EQ_U32(sim.mixed, 1);
}

/* AN "Indirect Read": write 0x00D8 and 0x00DA, then read 0x00D9. */
static void
test_indirect_read(void)
{
	const uint8_t tx[] = { W(WR_IR_ADDR), W(0x0004), W(0), W(WR_IR_CTRL),
		W(0x0002), W(0), W(RD_IR_DATA), W(0), W(0) };

	sim_init(&sim);
	sim_set_trim(&sim, 0x04, 0x001d);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 7), RD_IR_DATA);
	T_EQ_U32(word(rx, 8), 0x0000001d);
}

/* Faults last for the transfers asked for, no longer. */
static void
test_faults(void)
{
	const uint8_t tx[] = { W(RD_IDVER), W(0), W(0) };

	sim_init(&sim);
	sim_fault_mute(&sim, true);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 1), 0xffffffff);
	T_EQ_U32(word(rx, 2), 0xffffffff);
	sim_fault_mute(&sim, false);
	T_EQ_U32(read_reg(RD_IDVER), 0x00000011);

	sim_fault_hdr_bad(&sim, 1);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 1), HDR_BAD);
	T_EQ_U32(read_reg(RD_IDVER), 0x00000011);

	sim_fault_miso_flip(&sim, 11, 0x01);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 2), 0x00000010);
	T_EQ_U32(read_reg(RD_IDVER), 0x00000011);

	/* A flipped MOSI header bit is a parity error to the chip. */
	sim_fault_mosi_flip(&sim, 2, 0x80);
	xfer(tx, sizeof(tx));
	T_EQ_U32(word(rx, 1), HDR_BAD);
}

/* The trace keeps MOSI as sent and MISO as received. */
static void
test_trace(void)
{
	const uint8_t a[] = { W(RD_IDVER), W(0), W(0) };
	const uint8_t b[] = { W(RD_PHYID), W(0), W(0) };
	const struct sim_xfer_rec *r;

	sim_init(&sim);
	T_ASSERT(sim_trace(&sim, 0) == NULL);
	xfer(a, sizeof(a));
	xfer(b, sizeof(b));
	r = sim_trace(&sim, 0);
	if (!T_ASSERT(r != NULL))
		return;
	T_ASSERT(r->len == sizeof(b));
	T_EQ_BYTES(r->mosi, b, sizeof(b));
	T_EQ_BYTES(r->miso, rx, sizeof(b));
	r = sim_trace(&sim, 1);
	if (!T_ASSERT(r != NULL))
		return;
	T_EQ_BYTES(r->mosi, a, sizeof(a));
	T_ASSERT(sim_trace(&sim, 2) == NULL);
	T_EQ_U32(sim.nxfers, 2);
}

/* MOSI and MISO in the same buffer. */
static void
test_in_place(void)
{
	uint8_t buf[] = { W(RD_IDVER), W(0), W(0) };
	const uint8_t want[] = { W(RD_IDVER), W(0x00000011) };

	sim_init(&sim);
	sim_xfer(&sim, buf, buf, sizeof(buf));
	T_EQ_BYTES(buf + 4, want, sizeof(want));
}

static const struct t_case cases[] = {
	T_CASE(test_read_idver),
	T_CASE(test_read_ids),
	T_CASE(test_read_n),
	T_CASE(test_read_aid),
	T_CASE(test_write_echo),
	T_CASE(test_ro_and_unknown),
	T_CASE(test_rw_masks),
	T_CASE(test_sync_sticky),
	T_CASE(test_w1c),
	T_CASE(test_back_to_back),
	T_CASE(test_swreset),
	T_CASE(test_reset_time),
	T_CASE(test_reset_pin),
	T_CASE(test_protected_read),
	T_CASE(test_protected_write),
	T_CASE(test_hdr_parity),
	T_CASE(test_hdr_parity_second),
	T_CASE(test_lofe),
	T_CASE(test_data_unsynced),
	T_CASE(test_data_synced),
	T_CASE(test_data_32),
	T_CASE(test_exst),
	T_CASE(test_mixed),
	T_CASE(test_indirect_read),
	T_CASE(test_faults),
	T_CASE(test_trace),
	T_CASE(test_in_place),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
