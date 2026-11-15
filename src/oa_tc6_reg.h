/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * OPEN Alliance standard registers, memory map 0, of a 10BASE-T1x MAC-PHY
 * (TC6 9.2; OPEN Alliance 10BASE-T1x MAC-PHY Serial Interface, version
 * 1.1). Registers of one particular chip live in that chip's header.
 *
 * A register is named by its register id, OA_TC6_REGID(mms, addr), which
 * is what the core's access functions take. Fields are
 * OA_TC6_<REG>_<FIELD>; a multi-bit field has _MASK and _SHIFT for
 * OA_TC6_GET() and OA_TC6_PUT() from oa_tc6_hdr.h.
 *
 * Plain C99, so the host tests can use it.
 */

#ifndef OA_TC6_REG_H
#define OA_TC6_REG_H

#include <stdint.h>

/* Memory map selector in bits 19..16, address in bits 15..0. */
#define OA_TC6_REGID(mms, addr) \
	(((uint32_t)(mms) << 16) | ((uint32_t)(addr) & 0xffffu))
#define OA_TC6_REGID_MMS(id)  (((uint32_t)(id) >> 16) & 0xfu)
#define OA_TC6_REGID_ADDR(id) ((uint32_t)(id) & 0xffffu)
/* Bits a valid register id may have. */
#define OA_TC6_REGID_VALID 0x000fffffu

/* Identification, TC6 9.2.1. */
#define OA_TC6_IDVER		  OA_TC6_REGID(0, 0x0000)
#define OA_TC6_IDVER_MAJVER_MASK  0x000000f0u
#define OA_TC6_IDVER_MAJVER_SHIFT 4
#define OA_TC6_IDVER_MINVER_MASK  0x0000000fu
#define OA_TC6_IDVER_MINVER_SHIFT 0

/* PHY identification, TC6 9.2.2. */
#define OA_TC6_PHYID		 OA_TC6_REGID(0, 0x0001)
#define OA_TC6_PHYID_OUI_MASK	 0xfffffc00u
#define OA_TC6_PHYID_OUI_SHIFT	 10
#define OA_TC6_PHYID_MODEL_MASK	 0x000003f0u
#define OA_TC6_PHYID_MODEL_SHIFT 4
#define OA_TC6_PHYID_REV_MASK	 0x0000000fu
#define OA_TC6_PHYID_REV_SHIFT	 0

/* Standard capabilities, TC6 9.2.3. */
#define OA_TC6_STDCAP		   OA_TC6_REGID(0, 0x0002)
#define OA_TC6_STDCAP_TXFCSVC	   0x00000400u
#define OA_TC6_STDCAP_IPRAC	   0x00000200u
#define OA_TC6_STDCAP_DPRAC	   0x00000100u
#define OA_TC6_STDCAP_CTC	   0x00000080u
#define OA_TC6_STDCAP_FTSC	   0x00000040u
#define OA_TC6_STDCAP_AIDC	   0x00000020u
#define OA_TC6_STDCAP_SEQC	   0x00000010u
#define OA_TC6_STDCAP_MINCPS_MASK  0x00000007u /* 2^n bytes */
#define OA_TC6_STDCAP_MINCPS_SHIFT 0

/* Reset control and status, TC6 9.2.4. */
#define OA_TC6_RESET	     OA_TC6_REGID(0, 0x0003)
#define OA_TC6_RESET_SWRESET 0x00000001u /* self-clearing */

/*
 * Configuration 0, TC6 9.2.5. Never set CSARFE and ZARFE together: some
 * MAC-PHYs treat bits 13..12 as one field in which both set is invalid
 * (LAN8650/1 data sheet DS60001734E, 11.1.5).
 */
#define OA_TC6_CONFIG0		       OA_TC6_REGID(0, 0x0004)
#define OA_TC6_CONFIG0_SYNC	       0x00008000u /* cleared only by reset */
#define OA_TC6_CONFIG0_TXFCSVE	       0x00004000u
#define OA_TC6_CONFIG0_CSARFE	       0x00002000u
#define OA_TC6_CONFIG0_ZARFE	       0x00001000u
#define OA_TC6_CONFIG0_TXCTHRESH_MASK  0x00000c00u
#define OA_TC6_CONFIG0_TXCTHRESH_SHIFT 10
#define OA_TC6_CONFIG0_TXCTE	       0x00000200u
#define OA_TC6_CONFIG0_RXCTE	       0x00000100u
#define OA_TC6_CONFIG0_FTSE	       0x00000080u
#define OA_TC6_CONFIG0_FTSS	       0x00000040u
#define OA_TC6_CONFIG0_PROTE	       0x00000020u
#define OA_TC6_CONFIG0_SEQE	       0x00000010u
#define OA_TC6_CONFIG0_CPS_MASK	       0x00000007u /* 2^n bytes */
#define OA_TC6_CONFIG0_CPS_SHIFT       0
#define OA_TC6_CONFIG0_CPS_32	       5
#define OA_TC6_CONFIG0_CPS_64	       6

/* Status 0, TC6 9.2.8. All bits but PHYINT are write-1-to-clear. */
#define OA_TC6_STATUS0	      OA_TC6_REGID(0, 0x0008)
#define OA_TC6_STATUS0_CDPE   0x00001000u
#define OA_TC6_STATUS0_TXFCSE 0x00000800u
#define OA_TC6_STATUS0_TTSCAC 0x00000400u
#define OA_TC6_STATUS0_TTSCAB 0x00000200u
#define OA_TC6_STATUS0_TTSCAA 0x00000100u
#define OA_TC6_STATUS0_PHYINT 0x00000080u
#define OA_TC6_STATUS0_RESETC 0x00000040u
#define OA_TC6_STATUS0_HDRE   0x00000020u
#define OA_TC6_STATUS0_LOFE   0x00000010u
#define OA_TC6_STATUS0_RXBOE  0x00000008u
#define OA_TC6_STATUS0_TXBUE  0x00000004u
#define OA_TC6_STATUS0_TXBOE  0x00000002u
#define OA_TC6_STATUS0_TXPE   0x00000001u

/* Status 1, TC6 9.2.9. Vendor specific bits, write-1-to-clear. */
#define OA_TC6_STATUS1 OA_TC6_REGID(0, 0x0009)

/* Buffer status, TC6 9.2.10. */
#define OA_TC6_BUFSTS		OA_TC6_REGID(0, 0x000b)
#define OA_TC6_BUFSTS_TXC_MASK	0x0000ff00u
#define OA_TC6_BUFSTS_TXC_SHIFT 8
#define OA_TC6_BUFSTS_RCA_MASK	0x000000ffu
#define OA_TC6_BUFSTS_RCA_SHIFT 0

/*
 * Interrupt mask 0, TC6 9.2.11. A set bit stops the STATUS0 bit in the
 * same position from setting the footer's EXST. RESETC cannot be masked.
 */
#define OA_TC6_IMASK0	      OA_TC6_REGID(0, 0x000c)
#define OA_TC6_IMASK0_CDPEM   0x00001000u
#define OA_TC6_IMASK0_TXFCSEM 0x00000800u
#define OA_TC6_IMASK0_TTSCACM 0x00000400u
#define OA_TC6_IMASK0_TTSCABM 0x00000200u
#define OA_TC6_IMASK0_TTSCAAM 0x00000100u
#define OA_TC6_IMASK0_PHYINTM 0x00000080u
#define OA_TC6_IMASK0_HDREM   0x00000020u
#define OA_TC6_IMASK0_LOFEM   0x00000010u
#define OA_TC6_IMASK0_RXBOEM  0x00000008u
#define OA_TC6_IMASK0_TXBUEM  0x00000004u
#define OA_TC6_IMASK0_TXBOEM  0x00000002u
#define OA_TC6_IMASK0_TXPEM   0x00000001u

/* Interrupt mask 1, TC6 9.2.12. Vendor specific, masks STATUS1. */
#define OA_TC6_IMASK1 OA_TC6_REGID(0, 0x000d)

#endif /* OA_TC6_REG_H */
