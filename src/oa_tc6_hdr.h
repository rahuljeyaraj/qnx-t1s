/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The 32-bit words that frame every SPI transfer to an OPEN Alliance
 * 10BASE-T1x MAC-PHY: the control command header, the transmit data header
 * and the receive data footer, with their parity bit. References are to
 * the OPEN Alliance 10BASE-T1x MAC-PHY Serial Interface specification
 * (TC6), version 1.1.
 *
 * Values here are host-order integers. On the wire every word is sent most
 * significant byte first (TC6 7.1).
 *
 * Plain C99, so the host tests can use it.
 */

#ifndef OA_TC6_HDR_H
#define OA_TC6_HDR_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Read or build a multi-bit field, for example
 * OA_TC6_GET(ftr, OA_TC6_FTR_TXC). Values too wide for the field are cut
 * to its width, so they never spill into the next field.
 */
#define OA_TC6_GET(word, field) \
	(((uint32_t)(word) & field##_MASK) >> field##_SHIFT)
#define OA_TC6_PUT(val, field) \
	(((uint32_t)(val) << field##_SHIFT) & field##_MASK)

/* Bit 31 tells a data header from a control header (TC6 7.3.6, 7.4.1). */
#define OA_TC6_DNC 0x80000000u
/* Every header and footer ends in an odd parity bit (TC6 8.5.2). */
#define OA_TC6_P 0x00000001u

/* Control command header, TC6 7.4.1. */
#define OA_TC6_CTRL_HDRB       0x40000000u /* set by the MAC-PHY only */
#define OA_TC6_CTRL_WNR	       0x20000000u /* 1 = write, 0 = read */
#define OA_TC6_CTRL_AID	       0x10000000u /* address increment disable */
#define OA_TC6_CTRL_MMS_MASK   0x0f000000u
#define OA_TC6_CTRL_MMS_SHIFT  24
#define OA_TC6_CTRL_ADDR_MASK  0x00ffff00u
#define OA_TC6_CTRL_ADDR_SHIFT 8
#define OA_TC6_CTRL_LEN_MASK   0x000000feu /* register count - 1 */
#define OA_TC6_CTRL_LEN_SHIFT  1
#define OA_TC6_CTRL_MAX_REGS   128

/* Transmit data header (MOSI), TC6 7.3.6. */
#define OA_TC6_HDR_SEQ	     0x40000000u
#define OA_TC6_HDR_NORX	     0x20000000u /* host will not take RX data now */
#define OA_TC6_HDR_VS_MASK   0x00c00000u
#define OA_TC6_HDR_VS_SHIFT  22
#define OA_TC6_HDR_DV	     0x00200000u /* payload carries frame data */
#define OA_TC6_HDR_SV	     0x00100000u /* a frame starts in this chunk */
#define OA_TC6_HDR_SWO_MASK  0x000f0000u /* start, in 32-bit words */
#define OA_TC6_HDR_SWO_SHIFT 16
#define OA_TC6_HDR_EV	     0x00004000u /* a frame ends in this chunk */
#define OA_TC6_HDR_EBO_MASK  0x00003f00u /* offset of the last byte */
#define OA_TC6_HDR_EBO_SHIFT 8
#define OA_TC6_HDR_TSC_MASK  0x000000c0u
#define OA_TC6_HDR_TSC_SHIFT 6

/* Receive data footer (MISO), TC6 7.3.7. */
#define OA_TC6_FTR_EXST	     0x80000000u /* unmasked bit in STATUS0/1 */
#define OA_TC6_FTR_HDRB	     0x40000000u /* our header had bad parity */
#define OA_TC6_FTR_SYNC	     0x20000000u /* copy of CONFIG0.SYNC */
#define OA_TC6_FTR_RCA_MASK  0x1f000000u /* RX chunks waiting after this */
#define OA_TC6_FTR_RCA_SHIFT 24
#define OA_TC6_FTR_VS_MASK   0x00c00000u
#define OA_TC6_FTR_VS_SHIFT  22
#define OA_TC6_FTR_DV	     0x00200000u
#define OA_TC6_FTR_SV	     0x00100000u
#define OA_TC6_FTR_SWO_MASK  0x000f0000u
#define OA_TC6_FTR_SWO_SHIFT 16
#define OA_TC6_FTR_FD	     0x00008000u /* drop the frame that ends here */
#define OA_TC6_FTR_EV	     0x00004000u
#define OA_TC6_FTR_EBO_MASK  0x00003f00u
#define OA_TC6_FTR_EBO_SHIFT 8
#define OA_TC6_FTR_RTSA	     0x00000080u
#define OA_TC6_FTR_RTSP	     0x00000040u
#define OA_TC6_FTR_TXC_MASK  0x0000003eu /* free TX chunk slots */
#define OA_TC6_FTR_TXC_SHIFT 1

/*
 * After a header with bad parity the MAC-PHY sends this word from the
 * second word until CS goes high: EXST, HDRB and P set (TC6 7.5.1).
 */
#define OA_TC6_HDR_BAD_WORD 0xc0000001u

/* Returns 1 if w has an odd number of bits set, else 0. */
static inline uint32_t
oa_tc6_odd_ones(uint32_t w)
{
	w ^= w >> 16;
	w ^= w >> 8;
	w ^= w >> 4;
	w ^= w >> 2;
	w ^= w >> 1;
	return (w & 1);
}

/*
 * True if the word, parity bit included, has an odd number of ones, as
 * TC6 8.5.2 requires of every header and footer.
 */
static inline bool
oa_tc6_parity_ok(uint32_t w)
{
	return (oa_tc6_odd_ones(w) == 1);
}

/* Returns w with bit 0 set to the TC6 8.5.2 parity of bits 31..1. */
static inline uint32_t
oa_tc6_set_parity(uint32_t w)
{
	w &= ~OA_TC6_P;
	return (w | (oa_tc6_odd_ones(w) ^ 1));
}

/*
 * Control command header (TC6 7.4.1) for count registers starting at addr
 * in memory map mms. count must be 1 to OA_TC6_CTRL_MAX_REGS; the header
 * carries count - 1. Address auto-increment stays on (AID = 0).
 */
static inline uint32_t
oa_tc6_ctrl_hdr(bool wnr, unsigned int mms, unsigned int addr,
    unsigned int count)
{
	uint32_t h;

	h = OA_TC6_PUT(mms, OA_TC6_CTRL_MMS) |
	    OA_TC6_PUT(addr, OA_TC6_CTRL_ADDR) |
	    OA_TC6_PUT(count - 1, OA_TC6_CTRL_LEN);
	if (wnr)
		h |= OA_TC6_CTRL_WNR;
	return (oa_tc6_set_parity(h));
}

/*
 * Transmit data header (TC6 7.3.6). flags is any mix of OA_TC6_HDR_NORX,
 * OA_TC6_HDR_DV, OA_TC6_HDR_SV and OA_TC6_HDR_EV; other bits are ignored.
 * swo counts 32-bit words and ebo bytes. TC6 requires SWO = 0 when SV is
 * clear and EBO = 0 when EV is clear, so they are dropped in those cases.
 * SEQ, VS and TSC stay 0: the driver uses no chunk sequence bit, no vendor
 * bits and no timestamps.
 */
static inline uint32_t
oa_tc6_data_hdr(uint32_t flags, unsigned int swo, unsigned int ebo)
{
	uint32_t h;

	h = OA_TC6_DNC |
	    (flags &
		(OA_TC6_HDR_NORX | OA_TC6_HDR_DV | OA_TC6_HDR_SV |
		    OA_TC6_HDR_EV));
	if ((flags & OA_TC6_HDR_SV) != 0)
		h |= OA_TC6_PUT(swo, OA_TC6_HDR_SWO);
	if ((flags & OA_TC6_HDR_EV) != 0)
		h |= OA_TC6_PUT(ebo, OA_TC6_HDR_EBO);
	return (oa_tc6_set_parity(h));
}

#endif /* OA_TC6_HDR_H */
