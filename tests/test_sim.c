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
 *
 * The data tests also check the frames the simulator puts on the wire
 * and takes from it. Their FCS values were computed separately with the
 * CRC-32 of IEEE 802.3 3.2.9, so the simulator's own CRC is checked too.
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
#define RD_MMS4_003F   0x04003f00u
#define WR_MMS4_003F   0x24003f01u
#define RD_MMS4_0040   0x04004001u
#define WR_MMS4_0040   0x24004000u
#define RD_MMS4_0084   0x04008400u
#define WR_MMS4_0084   0x24008401u
#define RD_MMS4_00BB   0x0400bb00u
#define WR_MMS4_00BB   0x2400bb01u
#define RD_MMS4_00FF   0x0400ff00u
#define WR_MMS4_00FF   0x2400ff01u
#define RD_MMS4_0100   0x04010001u
#define WR_MMS4_0100   0x24010000u
#define WR_MMS4_0043_3 0x24004305u /* 0x0043 to 0x0045 */
#define RD_CDCTL0      0x04008700u
#define WR_CDCTL0      0x24008701u
#define RD_MAC_TI      0x01007700u
#define WR_MAC_TI      0x21007701u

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
static uint8_t rx[4096];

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

/*
 * The registers AN1760 Tables 1 and 2 write, MMS 4 0x0040 to 0x00BB,
 * keep their values up to the next reset; the area ends at 0x00FF.
 * CDCTL0 inside it keeps its read-only bits 11..9 (DS 11.5.51).
 */
static void
test_an_area(void)
{
	sim_init(&sim);
	write_reg(WR_MMS4_0040, 0x0002);
	write_reg(WR_MMS4_0084, 0x24e3);
	write_reg(WR_MMS4_00BB, 0x002b);
	write_reg(WR_MMS4_00FF, 0xffff);
	write_reg(WR_MMS4_003F, 0x1234);
	write_reg(WR_MMS4_0100, 0x1234);
	T_EQ_U32(read_reg(RD_MMS4_0040), 0x0002);
	T_EQ_U32(read_reg(RD_MMS4_0084), 0x24e3);
	T_EQ_U32(read_reg(RD_MMS4_00BB), 0x002b);
	T_EQ_U32(read_reg(RD_MMS4_00FF), 0xffff);
	T_EQ_U32(read_reg(RD_MMS4_003F), 0);
	T_EQ_U32(read_reg(RD_MMS4_0100), 0);
	T_EQ_U32(read_reg(RD_CDCTL0), 0x8083);
	write_reg(WR_CDCTL0, 0xffff);
	T_EQ_U32(read_reg(RD_CDCTL0), 0xf1ff);

	sim_reset_pin(&sim, true);
	sim_reset_pin(&sim, false);
	T_EQ_U32(read_reg(RD_MMS4_0084), 0);
	T_EQ_U32(read_reg(RD_CDCTL0), 0x8083);
}

/*
 * MAC_TI (MMS 1 0x0077), the TSU timer increment AN1760 Table 1 sets:
 * reset 0, bits 31..24 read-only (DS 11.2.24).
 */
static void
test_mac_ti(void)
{
	sim_init(&sim);
	T_EQ_U32(read_reg(RD_MAC_TI), 0);
	write_reg(WR_MAC_TI, 0xffffffff);
	T_EQ_U32(read_reg(RD_MAC_TI), 0x00ffffff);
	write_reg(WR_MAC_TI, 0x00000028);
	T_EQ_U32(read_reg(RD_MAC_TI), 0x00000028);
}

static bool
wlog_is(unsigned int i, unsigned int mms, unsigned int addr, uint32_t val)
{
	if (i >= sim.nwlog || i >= SIM_WLOG_LEN) {
		t_diag("write log entry %u missing", i);
		return (T_ASSERT(false));
	}
	return (T_EQ_U32(sim.wlog[i].mms, mms) &&
	    T_EQ_U32(sim.wlog[i].addr, addr) && T_EQ_U32(sim.wlog[i].val, val));
}

/*
 * The write log: one entry per register written, in order, including
 * each register of a multi-register write (TC6 7.4.1), a protected
 * write (TC6 7.4.4), unknown and read-only registers (TC6 7.4.3, which
 * the chip "ignores"), and writes across a reset. Reads, writes after
 * a bad header (TC6 7.5.1) and protected writes with a wrong complement
 * are not carried out and not logged.
 */
static void
test_wlog(void)
{
	const uint8_t multi[] = { W(WR_MMS4_0043_3), W(0x00ff), W(0xffff),
		W(0x0000), W(0) };
	const uint8_t bad_hdr[] = { W(WR_MMS4_0040 ^ 1), W(0x5555), W(0) };
	const uint8_t prot_ok[] = { W(WR_MAC_TI), W(0x00000028),
		W(~0x00000028u), W(0) };
	const uint8_t prot_bad[] = { W(WR_MAC_TI), W(0x00000029), W(0), W(0) };

	sim_init(&sim);
	T_EQ_U32(sim.nwlog, 0);
	write_reg(WR_CONFIG0, 0x00009006);
	(void)read_reg(RD_CONFIG0);
	write_reg(WR_RSVD7, 0x00000001);
	write_reg(WR_IDVER, 0x00000002);
	xfer(multi, sizeof(multi));
	xfer(bad_hdr, sizeof(bad_hdr));
	sim_reset_pin(&sim, true);
	sim_reset_pin(&sim, false);
	write_reg(WR_CONFIG0, 0x00000026);
	xfer(prot_ok, sizeof(prot_ok));
	xfer(prot_bad, sizeof(prot_bad));

	T_EQ_U32(sim.nwlog, 8);
	wlog_is(0, 0, 0x0004, 0x00009006);
	wlog_is(1, 0, 0x0007, 0x00000001);
	wlog_is(2, 0, 0x0000, 0x00000002);
	wlog_is(3, 4, 0x0043, 0x00ff);
	wlog_is(4, 4, 0x0044, 0xffff);
	wlog_is(5, 4, 0x0045, 0x0000);
	wlog_is(6, 0, 0x0004, 0x00000026);
	wlog_is(7, 1, 0x0077, 0x00000028);

	sim_wlog_clear(&sim);
	T_EQ_U32(sim.nwlog, 0);
}

/* A full log keeps counting but stops recording. */
static void
test_wlog_full(void)
{
	unsigned int i;

	sim_init(&sim);
	for (i = 0; i < SIM_WLOG_LEN + 2; i++)
		write_reg(WR_MMS4_0040, i);
	T_EQ_U32(sim.nwlog, SIM_WLOG_LEN + 2);
	wlog_is(SIM_WLOG_LEN - 1, 4, 0x0040, SIM_WLOG_LEN - 1);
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

/*
 * Data transactions with frames. Chunks have a 64-byte payload: 68 bytes
 * each way (TC6 7.3.2, 7.3.3).
 */
#define CHUNK 68

/* Transmit data headers (TC6 7.3.6). */
#define H_FRAME_60  0x80307b00u /* DV SV EV, EBO 59 */
#define H_FRAME_14  0x80304d00u /* DV SV EV, EBO 13 */
#define H_FIRST	    0x80300000u /* DV SV */
#define H_MIDDLE    0x80200001u /* DV */
#define H_LAST_1514 0x80206901u /* DV EV, EBO 41 */
#define H_LAST_128  0x80207f00u /* DV EV, EBO 63 */
#define H_END_9	    0x80204900u /* DV EV, EBO 9 */
#define H_END_3	    0x80204300u /* DV EV, EBO 3 */
#define H_CONCAT    0x80324300u /* DV EV EBO 3, then SV SWO 2 */
#define H_OVERLAP   0x80324801u /* DV EV EBO 8, then SV SWO 2 */
#define H_NORX	    0xa0000001u

/* Receive data footers, SYNC 1 and TXC 31 unless named (TC6 7.3.7). */
#define F_ONE	     0x20307f3eu /* DV SV EV, EBO 63 */
#define F_ONE_FD     0x2030ff3fu /* the same with FD */
#define F_ONE_59     0x20307b3fu /* DV SV EV, EBO 59 */
#define F_FIRST_RCA1 0x2130003eu /* DV SV, RCA 1 */
#define F_FIRST_RCA2 0x2230003eu /* DV SV, RCA 2 */
#define F_END_39     0x2020673fu /* DV EV, EBO 39 */
#define F_END_3	     0x2020433fu /* DV EV, EBO 3 */
#define F_END_3_RCA1 0x2120433eu /* DV EV, EBO 3, RCA 1 */
#define F_PACKED     0x2131433eu /* DV EV EBO 3, SV SWO 1, RCA 1 */
#define F_NORX_RCA1  0x2100003eu /* DV 0, RCA 1 */
#define F_TERMINATED 0x2020c03eu /* DV EV FD */
#define F_TXC0	     0x20000000u /* nothing, TXC 0 */
#define FTXC(f)	     (((f) >> 1) & 0x1fu)

/*
 * FCS of the test frames (IEEE 802.3 3.2.9), and the test frames: DA
 * 02:00:00:00:00:01, SA 02:00:00:00:00:02, EtherType 0x88B5, then byte
 * i = 7 i + seed.
 */
#define FCS_14_0   0xe769d919u
#define FCS_60_0   0x69f7ce36u
#define FCS_64_1   0x7879684cu
#define FCS_68_4   0xeab1cd11u
#define FCS_100_2  0x7238a16au
#define FCS_1514_3 0x35c61fbeu

/* MAC registers (TC6 7.4.1 headers; DS 11.1.8, 11.2.1, 11.2.2). */
#define WR_NCR	      0x21000001u
#define WR_NCFGR      0x21000100u
#define WR_HRT	      0x21002101u
#define WR_SAB1	      0x21002201u
#define RD_BUFSTS     0x00000b00u
#define NCR_TX_RX     0x0000000cu
#define NCFGR_DEFAULT 0x00080000u
#define STATUS0_RXBOE 0x00000008u
#define STATUS0_TXBOE 0x00000002u
#define STATUS0_TXPE  0x00000001u
#define BUFSTS_IDLE   0x00003000u /* TXC 48, RBA 0 */

static uint8_t txb[sizeof(rx)];
static struct macphy_sim peer;

static void
make_frame(uint8_t *b, size_t n, unsigned int seed)
{
	static const uint8_t mac_hdr[14] = { 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2,
		0x88, 0xb5 };
	size_t i;

	for (i = 0; i < n; i++)
		b[i] = i < sizeof(mac_hdr) ? mac_hdr[i] :
					     (uint8_t)(7 * i + seed);
}

/* As on the wire: padded to 60 bytes, then the FCS, low byte first. */
static size_t
make_wire(uint8_t *b, size_t n, unsigned int seed, uint32_t fcs)
{
	make_frame(b, n, seed);
	for (; n < 60; n++)
		b[n] = 0;
	b[n] = (uint8_t)fcs;
	b[n + 1] = (uint8_t)(fcs >> 8);
	b[n + 2] = (uint8_t)(fcs >> 16);
	b[n + 3] = (uint8_t)(fcs >> 24);
	return (n + 4);
}

/* What the simulator put on the wire. */
static uint8_t wout[4][1536];
static size_t wout_len[4];
static unsigned int nwout;

static void
wire_out(void *arg, const uint8_t *frame, size_t len)
{
	(void)arg;
	if (nwout < 4) {
		memcpy(wout[nwout], frame, len);
		wout_len[nwout] = len;
	}
	nwout++;
}

/* Configured, MAC on, specific address 1 = 02:00:00:00:00:01. */
static void
mac_on(void)
{
	synced();
	write_reg(WR_NCR, NCR_TX_RX);
	write_reg(WR_SAB1, 0x00000002);
	write_reg(WR_SAT1, 0x00000100);
	sim_set_wire(&sim, wire_out, NULL);
	nwout = 0;
}

/* Chunk i of a data transaction: the header, n payload bytes, zeros. */
static void
put_chunk(uint8_t *tx, unsigned int i, uint32_t hdr, const uint8_t *pay,
    size_t n)
{
	uint8_t *c;

	c = tx + CHUNK * i;
	c[0] = (uint8_t)(hdr >> 24);
	c[1] = (uint8_t)(hdr >> 16);
	c[2] = (uint8_t)(hdr >> 8);
	c[3] = (uint8_t)hdr;
	memset(c + 4, 0, CHUNK - 4);
	if (n > 0)
		memcpy(c + 4, pay, n);
}

/* The footer of chunk i: the last word of its 68 bytes. */
static uint32_t
rx_ftr(unsigned int i)
{
	return (word(rx, 17 * i + 16));
}

/* One chunk with no frame data; returns its footer. */
static uint32_t
poll(uint32_t hdr)
{
	uint8_t tx[CHUNK];

	put_chunk(tx, 0, hdr, NULL, 0);
	xfer(tx, CHUNK);
	return (rx_ftr(0));
}

/* 802.3 3.2.8, 3.2.9: padding to 60 bytes, FCS low byte first. */
static void
test_wire_frame(void)
{
	uint8_t f[64], w[64], want[64];

	make_frame(f, 60, 0);
	T_EQ_U32(sim_wire_frame(f, 60, w), 64);
	make_wire(want, 60, 0, FCS_60_0);
	T_EQ_BYTES(w, want, 64);
	make_frame(f, 14, 0);
	T_EQ_U32(sim_wire_frame(f, 14, f), 64);
	make_wire(want, 14, 0, FCS_14_0);
	T_EQ_BYTES(f, want, 64);
}

/*
 * A frame that fits in one chunk (TC6 7.3.6) goes to the wire padded and
 * with its FCS (DS 5.2.2). Footers show the credit (TC6 7.3.7).
 */
static void
test_tx_one_chunk(void)
{
	uint8_t tx[2 * CHUNK], f[60], want[64];

	mac_on();
	make_frame(f, 60, 0);
	put_chunk(tx, 0, H_FRAME_60, f, 60);
	make_frame(f, 14, 0);
	put_chunk(tx, 1, H_FRAME_14, f, 14);
	xfer(tx, sizeof(tx));
	T_EQ_U32(rx_ftr(0), FTR_IDLE);
	T_EQ_U32(rx_ftr(1), FTR_IDLE);
	T_EQ_U32(nwout, 2);
	T_EQ_U32(wout_len[0], 64);
	make_wire(want, 60, 0, FCS_60_0);
	T_EQ_BYTES(wout[0], want, 64);
	T_EQ_U32(wout_len[1], 64);
	make_wire(want, 14, 0, FCS_14_0);
	T_EQ_BYTES(wout[1], want, 64);
	T_EQ_U32(status0(), 0);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
}

/* A full-size frame over 24 chunks in two transactions (TC6 7.3.5). */
static void
test_tx_full_frame(void)
{
	static uint8_t f[1514], want[1518];
	unsigned int i;

	mac_on();
	make_frame(f, sizeof(f), 3);
	for (i = 0; i < 24; i++)
		put_chunk(txb, i,
		    i == 0 ? H_FIRST : (i == 23 ? H_LAST_1514 : H_MIDDLE),
		    f + 64 * i, i == 23 ? sizeof(f) - 64 * 23 : 64);
	xfer(txb, 10 * CHUNK);
	T_EQ_U32(nwout, 0);
	xfer(txb + 10 * CHUNK, 14 * CHUNK);
	/* The last chunk's slot is still in use when its footer is sent. */
	T_EQ_U32(FTXC(rx_ftr(13)), 48 - 24);
	T_EQ_U32(nwout, 1);
	T_EQ_U32(wout_len[0], sizeof(want));
	make_wire(want, sizeof(f), 3, FCS_1514_3);
	T_EQ_BYTES(wout[0], want, sizeof(want));
	T_EQ_U32(status0(), 0);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
}

/*
 * Frames held on a busy wire keep their chunk slots: TXC counts down,
 * saturating at 31 in footers (DS 11.1.8). With none left a chunk is
 * ignored and sets TXBOE (TC6 7.3.8.2).
 */
static void
test_tx_credits(void)
{
	uint8_t f[60];
	unsigned int i;

	mac_on();
	sim_wire_hold(&sim, true);
	make_frame(f, 60, 0);
	for (i = 0; i < 33; i++)
		put_chunk(txb, i, H_FRAME_60, f, 60);
	xfer(txb, 20 * CHUNK);
	T_EQ_U32(FTXC(rx_ftr(0)), 31);
	T_EQ_U32(FTXC(rx_ftr(19)), 28);
	T_EQ_U32(nwout, 0);
	T_EQ_U32(read_reg(RD_BUFSTS), 0x00001c00);
	T_EQ_U32(sim_wire_release(&sim, 5), 5);
	T_EQ_U32(nwout, 5);
	T_EQ_U32(read_reg(RD_BUFSTS), 0x00002100);
	xfer(txb, 33 * CHUNK);
	T_EQ_U32(rx_ftr(32), F_TXC0);
	T_EQ_U32(read_reg(RD_BUFSTS), 0);
	T_EQ_U32(status0(), 0);
	xfer(txb, CHUNK);
	T_EQ_U32(rx_ftr(0), F_TXC0);
	T_EQ_U32(status0(), STATUS0_TXBOE);
	sim_wire_hold(&sim, false);
	T_EQ_U32(nwout, 53);
	T_EQ_U32(sim.tx_frames, 53);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
}

/* The transmit protocol errors of TC6 7.3.8.1. */
static void
test_tx_protocol_errors(void)
{
	uint8_t f[64], want[64], a[72];

	make_frame(f, 64, 0);
	make_wire(want, 60, 0, FCS_60_0);

	/* Data valid without a start: ignored. */
	mac_on();
	put_chunk(txb, 0, H_MIDDLE, f, 64);
	xfer(txb, CHUNK);
	T_EQ_U32(status0(), STATUS0_TXPE);
	T_EQ_U32(nwout, 0);

	/* A repeated start drops the first frame and takes the second. */
	mac_on();
	make_frame(a, 68, 4);
	put_chunk(txb, 0, H_FIRST, f, 64);
	put_chunk(txb, 1, H_FIRST, a, 64);
	put_chunk(txb, 2, H_END_3, a + 64, 4);
	xfer(txb, 3 * CHUNK);
	T_EQ_U32(status0(), STATUS0_TXPE);
	T_EQ_U32(nwout, 1);
	T_EQ_U32(wout_len[0], sizeof(a));
	make_wire(a, 68, 4, FCS_68_4);
	T_EQ_BYTES(wout[0], a, sizeof(a));
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);

	/*
	 * A whole frame inside a frame is a concatenation that overlaps
	 * (EBO >= 4 * SWO): both are dropped.
	 */
	mac_on();
	put_chunk(txb, 0, H_FIRST, f, 64);
	put_chunk(txb, 1, H_FRAME_60, f, 60);
	xfer(txb, 2 * CHUNK);
	T_EQ_U32(status0(), STATUS0_TXPE);
	T_EQ_U32(nwout, 0);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);

	/*
	 * A concatenation where the new frame starts before the old one
	 * ends: nothing is taken until a start that follows an end.
	 */
	mac_on();
	put_chunk(txb, 0, H_FIRST, f, 64);
	put_chunk(txb, 1, H_OVERLAP, f, 64);
	put_chunk(txb, 2, H_FIRST, f, 64);
	put_chunk(txb, 3, H_END_9, f, 10);
	put_chunk(txb, 4, H_FRAME_60, f, 60);
	xfer(txb, 5 * CHUNK);
	T_EQ_U32(status0(), STATUS0_TXPE);
	T_EQ_U32(nwout, 1);
	T_EQ_BYTES(wout[0], want, sizeof(want));
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
}

/* The end of one frame and the start of the next in one chunk. */
static void
test_tx_concat(void)
{
	uint8_t a[72], b[64], pay[64];

	mac_on();
	make_frame(a, 68, 4);
	make_frame(b, 60, 0);
	put_chunk(txb, 0, H_FIRST, a, 64);
	memset(pay, 0, sizeof(pay));
	memcpy(pay, a + 64, 4);
	memcpy(pay + 8, b, 56);
	put_chunk(txb, 1, H_CONCAT, pay, sizeof(pay));
	put_chunk(txb, 2, H_END_3, b + 56, 4);
	xfer(txb, 3 * CHUNK);
	T_EQ_U32(status0(), 0);
	T_EQ_U32(nwout, 2);
	T_EQ_U32(wout_len[0], 72);
	make_wire(a, 68, 4, FCS_68_4);
	T_EQ_BYTES(wout[0], a, 72);
	T_EQ_U32(wout_len[1], 64);
	make_wire(b, 60, 0, FCS_60_0);
	T_EQ_BYTES(wout[1], b, 64);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
}

/* Without MAC_NCR.TXEN nothing is taken for the wire (DS 6.5.1.4). */
static void
test_tx_needs_txen(void)
{
	uint8_t f[60];

	synced();
	sim_set_wire(&sim, wire_out, NULL);
	nwout = 0;
	make_frame(f, 60, 0);
	put_chunk(txb, 0, H_FRAME_60, f, 60);
	xfer(txb, CHUNK);
	T_EQ_U32(rx_ftr(0), FTR_IDLE);
	T_EQ_U32(nwout, 0);
	T_EQ_U32(status0(), 0);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
}

/*
 * CS high inside a chunk drops the frame in progress (TC6 7.5.2); the
 * rest of it is ignored without an error, and the next frame goes out.
 */
static void
test_tx_cut(void)
{
	uint8_t f[128], want[64];

	mac_on();
	make_frame(f, 128, 0);
	put_chunk(txb, 0, H_FIRST, f, 64);
	xfer(txb, CHUNK);
	put_chunk(txb, 0, H_LAST_128, f + 64, 64);
	xfer(txb, 40);
	T_EQ_U32(status0(), STATUS0_LOFE);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
	write_reg(WR_STATUS0, STATUS0_LOFE);
	put_chunk(txb, 0, H_LAST_128, f + 64, 64);
	make_frame(f, 60, 0);
	put_chunk(txb, 1, H_FRAME_60, f, 60);
	xfer(txb, 2 * CHUNK);
	T_EQ_U32(status0(), 0);
	T_EQ_U32(nwout, 1);
	make_wire(want, 60, 0, FCS_60_0);
	T_EQ_BYTES(wout[0], want, sizeof(want));
}

/* No credit for one chunk (fault): TXBOE, and the next chunk is fine. */
static void
test_tx_no_credit_fault(void)
{
	uint8_t f[60];

	mac_on();
	make_frame(f, 60, 0);
	put_chunk(txb, 0, H_FRAME_60, f, 60);
	put_chunk(txb, 1, H_FRAME_60, f, 60);
	sim_fault_txc_zero(&sim, 1);
	xfer(txb, 2 * CHUNK);
	T_EQ_U32(rx_ftr(0), F_TXC0);
	T_EQ_U32(rx_ftr(1), FTR_IDLE);
	T_EQ_U32(status0(), STATUS0_TXBOE);
	T_EQ_U32(nwout, 1);
}

/*
 * A received frame goes to the host with its FCS (DS 11.2.2 RFCS = 0),
 * from the first word of the chunk on (TC6 7.3.7).
 */
static void
test_rx_one_chunk(void)
{
	uint8_t w[64];

	mac_on();
	make_wire(w, 60, 0, FCS_60_0);
	sim_wire_rx(&sim, w, sizeof(w));
	T_EQ_U32(sim.rx_frames, 1);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE | 1);
	T_EQ_U32(poll(DATA_POLL), F_ONE);
	T_EQ_BYTES(rx, w, sizeof(w));
	T_EQ_U32(poll(DATA_POLL), FTR_IDLE);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
}

/* RCA counts the chunks still to come (TC6 7.3.7). */
static void
test_rx_two_chunks(void)
{
	uint8_t w[104], tx[2 * CHUNK];

	mac_on();
	make_wire(w, 100, 2, FCS_100_2);
	sim_wire_rx(&sim, w, sizeof(w));
	put_chunk(tx, 0, DATA_POLL, NULL, 0);
	put_chunk(tx, 1, DATA_POLL, NULL, 0);
	xfer(tx, sizeof(tx));
	T_EQ_U32(rx_ftr(0), F_FIRST_RCA1);
	T_EQ_BYTES(rx, w, 64);
	T_EQ_U32(rx_ftr(1), F_END_39);
	T_EQ_BYTES(rx + CHUNK, w + 64, 40);
}

/* NORX: DV = 0 in this footer, the data comes in a later one (7.3.6). */
static void
test_rx_norx(void)
{
	uint8_t w[64];

	mac_on();
	make_wire(w, 60, 0, FCS_60_0);
	sim_wire_rx(&sim, w, sizeof(w));
	T_EQ_U32(poll(H_NORX), F_NORX_RCA1);
	T_EQ_U32(poll(DATA_POLL), F_ONE);
	T_EQ_BYTES(rx, w, sizeof(w));
}

/*
 * CONFIG0.RFA (DS 11.1.5): with 00 a frame may start at the word after
 * the previous one ends; with 01 (ZARFE) every frame starts a chunk.
 */
static void
test_rx_alignment(void)
{
	uint8_t a[68], b[64], tx[3 * CHUNK];
	unsigned int i;

	make_wire(a, 64, 1, FCS_64_1);
	make_wire(b, 60, 0, FCS_60_0);
	for (i = 0; i < 3; i++)
		put_chunk(tx, i, DATA_POLL, NULL, 0);

	mac_on();
	write_reg(WR_CONFIG0, 0x00008006);
	sim_wire_rx(&sim, a, sizeof(a));
	sim_wire_rx(&sim, b, sizeof(b));
	xfer(tx, sizeof(tx));
	T_EQ_U32(rx_ftr(0), F_FIRST_RCA2);
	T_EQ_BYTES(rx, a, 64);
	T_EQ_U32(rx_ftr(1), F_PACKED);
	T_EQ_BYTES(rx + CHUNK, a + 64, 4);
	T_EQ_BYTES(rx + CHUNK + 4, b, 60);
	T_EQ_U32(rx_ftr(2), F_END_3);
	T_EQ_BYTES(rx + 2 * CHUNK, b + 60, 4);

	mac_on();
	sim_wire_rx(&sim, a, sizeof(a));
	sim_wire_rx(&sim, b, sizeof(b));
	xfer(tx, sizeof(tx));
	T_EQ_U32(rx_ftr(0), F_FIRST_RCA2);
	T_EQ_U32(rx_ftr(1), F_END_3_RCA1);
	T_EQ_BYTES(rx + CHUNK, a + 64, 4);
	T_EQ_U32(rx_ftr(2), F_ONE);
	T_EQ_BYTES(rx + 2 * CHUNK, b, sizeof(b));
}

/*
 * RFCS removes the FCS (DS 11.2.2). Frames with a bad FCS, under 64 or
 * over 1518 bytes (1536 with MAXFS) are not taken (DS 5.2.2, 6.4.9).
 */
static void
test_rx_fcs_and_length(void)
{
	static uint8_t big[1519];
	uint8_t w[64];

	mac_on();
	make_wire(w, 60, 0, FCS_60_0);
	write_reg(WR_NCFGR, NCFGR_DEFAULT | 0x00020000);
	sim_wire_rx(&sim, w, sizeof(w));
	T_EQ_U32(poll(DATA_POLL), F_ONE_59);
	T_EQ_BYTES(rx, w, 60);
	write_reg(WR_NCFGR, NCFGR_DEFAULT);

	w[10] ^= 1;
	sim_wire_rx(&sim, w, sizeof(w));
	w[10] ^= 1;
	sim_wire_rx(&sim, w, sizeof(w) - 1);
	make_frame(big, 1515, 0);
	T_EQ_U32(sim_wire_frame(big, 1515, big), sizeof(big));
	sim_wire_rx(&sim, big, sizeof(big));
	T_EQ_U32(sim.rx_bad, 3);
	T_EQ_U32(sim.rx_frames, 1);
	T_EQ_U32(poll(DATA_POLL), FTR_IDLE);
	write_reg(WR_NCFGR, NCFGR_DEFAULT | 0x00000100);
	sim_wire_rx(&sim, big, sizeof(big));
	T_EQ_U32(sim.rx_frames, 2);
}

/* Builds a frame to da from sa and reports whether the MAC took it. */
static bool
taken(const uint8_t *da, const uint8_t *sa)
{
	uint8_t w[64];
	uint32_t n;

	make_frame(w, 60, 0);
	memcpy(w, da, 6);
	memcpy(w + 6, sa, 6);
	sim_wire_frame(w, 60, w);
	n = sim.rx_frames;
	sim_wire_rx(&sim, w, sizeof(w));
	return (sim.rx_frames != n);
}

/* The address filter, DS 6.4.4 to 6.4.9. */
static void
test_rx_filter(void)
{
	static const uint8_t me[6] = { 2, 0, 0, 0, 0, 1 };
	static const uint8_t other[6] = { 2, 0, 0, 0, 0, 3 };
	static const uint8_t src[6] = { 2, 0, 0, 0, 0, 2 };
	static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	/* Hash index 38, bit 6 of MAC_HRT (DS 6.4.8). */
	static const uint8_t mcast[6] = { 1, 0, 0x5e, 0, 0, 1 };

	mac_on();
	T_ASSERT(taken(me, src));
	T_ASSERT(!taken(other, src));
	T_ASSERT(taken(bcast, src));
	T_ASSERT(!taken(mcast, src));
	write_reg(WR_NCFGR, NCFGR_DEFAULT | 0x00000020); /* NBC */
	T_ASSERT(!taken(bcast, src));
	write_reg(WR_HRT, 0x00000040);
	write_reg(WR_NCFGR, NCFGR_DEFAULT | 0x00000040); /* MTIHEN */
	T_ASSERT(taken(mcast, src));
	T_ASSERT(!taken(other, src));
	/* other: hash index 50, bit 18 of MAC_HRT. */
	write_reg(WR_HRT, 0x00040000);
	write_reg(WR_NCFGR, NCFGR_DEFAULT | 0x00000080); /* UNIHEN */
	T_ASSERT(taken(other, src));
	T_ASSERT(!taken(mcast, src));
	write_reg(WR_NCFGR, NCFGR_DEFAULT | 0x00000010); /* copy all frames */
	T_ASSERT(taken(mcast, src));
	write_reg(WR_NCFGR, NCFGR_DEFAULT);
	write_reg(WR_HRT, 0);

	/* Off from the write of the bottom half to that of the top half. */
	write_reg(WR_SAB1, 0x00000002);
	T_ASSERT(!taken(me, src));
	write_reg(WR_SAT1, 0x00000100);
	T_ASSERT(taken(me, src));
	/* FLTTYP: the source address is compared. */
	write_reg(WR_SAB1, 0x00000002);
	write_reg(WR_SAT1, 0x00010200);
	T_ASSERT(taken(other, src));
	T_ASSERT(!taken(me, other));
	/* Nothing without MAC_NCR.RXEN (DS 6.5.1.5). */
	write_reg(WR_NCR, 0x00000008);
	T_ASSERT(!taken(other, src));
}

/* A frame that does not fit is lost and sets RXBOE (TC6 7.3.8.4). */
static void
test_rx_overflow(void)
{
	static uint8_t w[1518];

	mac_on();
	make_wire(w, 1514, 3, FCS_1514_3);
	sim_wire_rx(&sim, w, sizeof(w));
	sim_wire_rx(&sim, w, sizeof(w));
	sim_wire_rx(&sim, w, sizeof(w));
	T_EQ_U32(sim.rx_frames, 2);
	T_EQ_U32(sim.rx_overflow, 1);
	T_EQ_U32(status0(), STATUS0_RXBOE);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE | 48);
}

/* FD marks a frame the host must drop, in its last footer (7.3.7). */
static void
test_rx_fd(void)
{
	uint8_t w[64];

	mac_on();
	make_wire(w, 60, 0, FCS_60_0);
	sim_fault_fd(&sim);
	sim_wire_rx(&sim, w, sizeof(w));
	T_EQ_U32(poll(DATA_POLL), F_ONE_FD);
	sim_wire_rx(&sim, w, sizeof(w));
	T_EQ_U32(poll(DATA_POLL), F_ONE);
}

/*
 * A bad header ends the frame being sent to the host; the first chunk
 * after it says so with DV, EV and FD (TC6 7.5.1).
 */
static void
test_rx_bad_header(void)
{
	uint8_t w[104];

	mac_on();
	make_wire(w, 100, 2, FCS_100_2);
	sim_wire_rx(&sim, w, sizeof(w));
	T_EQ_U32(poll(DATA_POLL), F_FIRST_RCA1);
	sim_fault_hdr_bad(&sim, 1);
	T_EQ_U32(poll(DATA_POLL), HDR_BAD);
	T_EQ_U32(status0(), STATUS0_HDRE);
	T_EQ_U32(poll(DATA_POLL), F_TERMINATED);
	T_EQ_U32(poll(DATA_POLL), FTR_IDLE);
}

/* CS high inside a chunk drops the frame being received (TC6 7.5.2). */
static void
test_rx_cut(void)
{
	uint8_t w[104], tx[CHUNK];

	mac_on();
	make_wire(w, 100, 2, FCS_100_2);
	sim_wire_rx(&sim, w, sizeof(w));
	put_chunk(tx, 0, DATA_POLL, NULL, 0);
	xfer(tx, 40);
	T_EQ_U32(status0(), STATUS0_LOFE);
	write_reg(WR_STATUS0, STATUS0_LOFE);
	T_EQ_U32(poll(DATA_POLL), FTR_IDLE);
	T_EQ_U32(read_reg(RD_BUFSTS), BUFSTS_IDLE);
}

/*
 * IRQ_N: RESETC holds it (DS 4.1.2); otherwise receive data, transmit
 * credits or extended status that the last footer did not show assert
 * it, and only a data chunk deasserts it (TC6 7.7).
 */
static void
test_irq(void)
{
	uint8_t w[64], w2[104], f[60];
	unsigned int i;

	sim_init(&sim);
	T_ASSERT(sim_irq_asserted(&sim));
	T_EQ_U32(poll(DATA_POLL), FTR_UNSYNCED);
	T_ASSERT(sim_irq_asserted(&sim));
	mac_on();
	T_ASSERT(!sim_irq_asserted(&sim));

	T_EQ_U32(poll(DATA_POLL), FTR_IDLE);
	make_wire(w, 60, 0, FCS_60_0);
	sim_wire_rx(&sim, w, sizeof(w));
	T_ASSERT(sim_irq_asserted(&sim));
	read_reg(RD_IDVER);
	T_ASSERT(sim_irq_asserted(&sim));
	T_EQ_U32(poll(DATA_POLL), F_ONE);
	T_ASSERT(!sim_irq_asserted(&sim));
	/* Data the last footer announced with RCA > 0 asserts nothing. */
	make_wire(w2, 100, 2, FCS_100_2);
	sim_wire_rx(&sim, w2, sizeof(w2));
	T_ASSERT(sim_irq_asserted(&sim));
	T_EQ_U32(poll(DATA_POLL), F_FIRST_RCA1);
	T_ASSERT(!sim_irq_asserted(&sim));
	T_EQ_U32(poll(DATA_POLL), F_END_39);
	T_ASSERT(!sim_irq_asserted(&sim));

	/* TXCTHRESH 00: one chunk of credit (DS 11.1.5). */
	sim_wire_hold(&sim, true);
	make_frame(f, 60, 0);
	for (i = 0; i < 48; i++)
		put_chunk(txb, i, H_FRAME_60, f, 60);
	xfer(txb, 48 * CHUNK);
	T_EQ_U32(rx_ftr(47), F_TXC0);
	T_ASSERT(!sim_irq_asserted(&sim));
	sim_wire_release(&sim, 1);
	T_ASSERT(sim_irq_asserted(&sim));
	T_EQ_U32(FTXC(poll(DATA_POLL)), 1);
	T_ASSERT(!sim_irq_asserted(&sim));
	/* TXCTHRESH 01: four chunks. */
	write_reg(WR_CONFIG0, 0x00009406);
	sim_wire_release(&sim, 2);
	T_ASSERT(!sim_irq_asserted(&sim));
	sim_wire_release(&sim, 1);
	T_ASSERT(sim_irq_asserted(&sim));
	sim_wire_hold(&sim, false);
	T_EQ_U32(poll(DATA_POLL), FTR_IDLE);
	T_ASSERT(!sim_irq_asserted(&sim));

	/* An unmasked status bit (TC6 9.2.11). */
	write_reg(WR_IMASK0, 0);
	sim_poke(&sim, 0, 0x0008, STATUS0_LOFE);
	T_ASSERT(sim_irq_asserted(&sim));
	T_ASSERT((poll(DATA_POLL) & 0x80000000u) != 0);
	T_ASSERT(!sim_irq_asserted(&sim));

	/* Not while the chip does not answer. */
	sim_wire_rx(&sim, w, sizeof(w));
	sim_fault_mute(&sim, true);
	T_ASSERT(!sim_irq_asserted(&sim));
	sim_fault_mute(&sim, false);
	T_ASSERT(sim_irq_asserted(&sim));
}

/* A reset empties both buffers and clears SYNC (TC6 7.6, 9.2.4.2). */
static void
test_reset_drops_frames(void)
{
	uint8_t w[64], f[60];

	mac_on();
	make_wire(w, 60, 0, FCS_60_0);
	sim_wire_rx(&sim, w, sizeof(w));
	sim_wire_hold(&sim, true);
	make_frame(f, 60, 0);
	put_chunk(txb, 0, H_FRAME_60, f, 60);
	xfer(txb, CHUNK);
	sim_fault_reset(&sim);
	T_EQ_U32(sim_peek(&sim, 0, 0x000b), BUFSTS_IDLE);
	T_ASSERT(sim_irq_asserted(&sim));
	T_EQ_U32(poll(DATA_POLL), FTR_UNSYNCED);
	sim_wire_hold(&sim, false);
	T_EQ_U32(nwout, 0);
}

static void
link_up(struct macphy_sim *p)
{
	sim_poke(p, 0, 0x0008, 0);
	sim_poke(p, 0, 0x0004, 0x00009006);
	sim_poke(p, 1, 0x0000, NCR_TX_RX);
	/* Copy all frames. */
	sim_poke(p, 1, 0x0001, NCFGR_DEFAULT | 0x00000010);
}

/* Two simulators on one wire. */
static void
test_link(void)
{
	uint8_t f[60], w[64];

	sim_init(&sim);
	sim_init(&peer);
	link_up(&sim);
	link_up(&peer);
	sim_link(&sim, &peer);
	make_frame(f, 60, 0);
	make_wire(w, 60, 0, FCS_60_0);

	put_chunk(txb, 0, H_FRAME_60, f, 60);
	xfer(txb, CHUNK);
	T_EQ_U32(peer.rx_frames, 1);
	T_ASSERT(sim_irq_asserted(&peer));
	put_chunk(txb, 0, DATA_POLL, NULL, 0);
	sim_xfer(&peer, txb, rx, CHUNK);
	T_EQ_U32(rx_ftr(0), F_ONE);
	T_EQ_BYTES(rx, w, sizeof(w));

	put_chunk(txb, 0, H_FRAME_60, f, 60);
	sim_xfer(&peer, txb, rx, CHUNK);
	T_EQ_U32(sim.rx_frames, 1);
	T_EQ_U32(poll(DATA_POLL), F_ONE);
	T_EQ_BYTES(rx, w, sizeof(w));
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
	T_CASE(test_an_area),
	T_CASE(test_mac_ti),
	T_CASE(test_wlog),
	T_CASE(test_wlog_full),
	T_CASE(test_faults),
	T_CASE(test_trace),
	T_CASE(test_in_place),
	T_CASE(test_wire_frame),
	T_CASE(test_tx_one_chunk),
	T_CASE(test_tx_full_frame),
	T_CASE(test_tx_credits),
	T_CASE(test_tx_protocol_errors),
	T_CASE(test_tx_concat),
	T_CASE(test_tx_needs_txen),
	T_CASE(test_tx_cut),
	T_CASE(test_tx_no_credit_fault),
	T_CASE(test_rx_one_chunk),
	T_CASE(test_rx_two_chunks),
	T_CASE(test_rx_norx),
	T_CASE(test_rx_alignment),
	T_CASE(test_rx_fcs_and_length),
	T_CASE(test_rx_filter),
	T_CASE(test_rx_overflow),
	T_CASE(test_rx_fd),
	T_CASE(test_rx_bad_header),
	T_CASE(test_rx_cut),
	T_CASE(test_irq),
	T_CASE(test_reset_drops_frames),
	T_CASE(test_link),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
