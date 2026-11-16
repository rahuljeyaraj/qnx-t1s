/*
 * SPDX-FileCopyrightText: The Apache Software Foundation
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 *
 * Ported from Apache NuttX drivers/net/oa_tc6/oa_tc6_lan865x.h (commit
 * 10334173310f). Changed for QNX io-sock; see git history for details.
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 */

/*
 * Registers of the Microchip LAN8650/1 that the chip layer uses, beyond
 * the OPEN Alliance standard ones in oa_tc6_reg.h. Section numbers refer
 * to the LAN8650/1 data sheet, DS60001734E, unless another document is
 * named.
 *
 * Names are LAN865X_<REG> for a register id (OA_TC6_REGID(mms, addr))
 * and LAN865X_<REG>_<FIELD> for its fields; a multi-bit field has _MASK
 * and _SHIFT for OA_TC6_GET() and OA_TC6_PUT().
 *
 * Plain C99, so the host tests can use it.
 */

#ifndef LAN865X_REG_H
#define LAN865X_REG_H

#include "oa_tc6_reg.h"

/*
 * OA_CONFIG0 receive frame alignment, 11.1.5. TC6 9.2.5 calls bits 13
 * and 12 two flags, CSARFE and ZARFE; on this chip they are one field,
 * RFA[1:0], in which 3 is invalid and gives undefined operation.
 */
#define LAN865X_CONFIG0_RFA_MASK   0x00003000u
#define LAN865X_CONFIG0_RFA_SHIFT  12
#define LAN865X_CONFIG0_RFA_ANY	   0 /* frames start at any word */
#define LAN865X_CONFIG0_RFA_ZARFE  1 /* frames start at word 0 */
#define LAN865X_CONFIG0_RFA_CSARFE 2 /* ... of the first chunk after CS */

/* OA_STATUS1, vendor specific status, 11.1.7. All W1C but SEV. */
#define LAN865X_STATUS1_SEV	0x10000000u
#define LAN865X_STATUS1_TTSCM	0x07000000u /* timestamp capture missed */
#define LAN865X_STATUS1_TTSCOF	0x00e00000u /* timestamp capture overflow */
#define LAN865X_STATUS1_BUSER	0x00100000u /* needs a reset */
#define LAN865X_STATUS1_UV18	0x00080000u
#define LAN865X_STATUS1_ECC	0x00040000u
#define LAN865X_STATUS1_FSMSTER 0x00020000u /* needs a reset */
#define LAN865X_STATUS1_TXNER	0x00000002u /* needs a reset */
#define LAN865X_STATUS1_RXNER	0x00000001u /* needs a reset */

/* OA_IMASK1, masks for OA_STATUS1 in the same bit positions, 11.1.10. */
#define LAN865X_IMASK1_SEVM	0x10000000u
#define LAN865X_IMASK1_TTSCMM	0x07000000u
#define LAN865X_IMASK1_TTSCOFM	0x00e00000u
#define LAN865X_IMASK1_BUSERM	0x00100000u
#define LAN865X_IMASK1_UV18M	0x00080000u
#define LAN865X_IMASK1_ECCM	0x00040000u
#define LAN865X_IMASK1_FSMSTERM 0x00020000u
#define LAN865X_IMASK1_TXNERM	0x00000002u
#define LAN865X_IMASK1_RXNERM	0x00000001u
#define LAN865X_IMASK1_WRITABLE 0x3ffe0003u /* the R/W bits */

/*
 * MAC network control, MMS 1, 11.2.1. Every other bit resets to 0 and
 * must be written with that value.
 */
#define LAN865X_MAC_NCR	     OA_TC6_REGID(1, 0x0000)
#define LAN865X_MAC_NCR_TXEN 0x00000008u
#define LAN865X_MAC_NCR_RXEN 0x00000004u
#define LAN865X_MAC_NCR_LBL  0x00000002u /* local loopback */

/*
 * MAC network configuration, 11.2.2. Reset 0x00080000; bit 19 is
 * reserved and stays 1, so the register is only changed with a
 * read-modify-write.
 */
#define LAN865X_MAC_NCFGR	 OA_TC6_REGID(1, 0x0001)
#define LAN865X_MAC_NCFGR_RXBP	 0x20000000u
#define LAN865X_MAC_NCFGR_IRXFCS 0x04000000u
#define LAN865X_MAC_NCFGR_EFRHD	 0x02000000u
#define LAN865X_MAC_NCFGR_RFCS	 0x00020000u /* remove FCS: kept at 0 */
#define LAN865X_MAC_NCFGR_LFERD	 0x00010000u
#define LAN865X_MAC_NCFGR_MAXFS	 0x00000100u
#define LAN865X_MAC_NCFGR_UNIHEN 0x00000080u /* unicast hash */
#define LAN865X_MAC_NCFGR_MTIHEN 0x00000040u /* multicast hash */
#define LAN865X_MAC_NCFGR_NBC	 0x00000020u /* no broadcast */
#define LAN865X_MAC_NCFGR_CAF	 0x00000010u /* copy all frames */
#define LAN865X_MAC_NCFGR_DNVLAN 0x00000004u

/* MAC hash, 64 bits: bottom then top, 11.2.3, 11.2.4. */
#define LAN865X_MAC_HRB OA_TC6_REGID(1, 0x0020)
#define LAN865X_MAC_HRT OA_TC6_REGID(1, 0x0021)

/*
 * Specific address n, 1 to 4, 11.2.5-11.2.12: bottom = destination
 * address bytes 0-3 with byte 0 lowest, top = bytes 4-5. A slot stops
 * matching when its bottom half is written and matches again once its
 * top half is (6.5.1.2).
 */
#define LAN865X_MAC_SA_SLOTS	  4
#define LAN865X_MAC_SAB(n)	  OA_TC6_REGID(1, 0x0022 + 2 * ((n) - 1))
#define LAN865X_MAC_SAT(n)	  OA_TC6_REGID(1, 0x0023 + 2 * ((n) - 1))
#define LAN865X_MAC_SAT_FLTTYP	  0x00010000u /* match the source address */
#define LAN865X_MAC_SAT_ADDR_MASK 0x0000ffffu

/*
 * TSU timer increment, 11.2.24: nanoseconds added per cycle of the 25 MHz
 * clock. AN1760 sets it to 40.
 */
#define LAN865X_MAC_TI		 OA_TC6_REGID(1, 0x0077)
#define LAN865X_MAC_TI_CNS_MASK	 0x000000ffu
#define LAN865X_MAC_TI_CNS_SHIFT 0

/*
 * The indirect read of AN1760 (LAN8650/1 Configuration Application Note,
 * DS60001760G, "Indirect Read Pseudocode"), MMS 4: write the address to
 * CFGPARAM_ADDR, write READ to CFGPARAM_CTRL, read CFGPARAM_DATA.
 */
#define LAN865X_CFGPARAM_ADDR	   OA_TC6_REGID(4, 0x00d8)
#define LAN865X_CFGPARAM_DATA	   OA_TC6_REGID(4, 0x00d9)
#define LAN865X_CFGPARAM_CTRL	   OA_TC6_REGID(4, 0x00da)
#define LAN865X_CFGPARAM_CTRL_READ 0x0002u

/*
 * Collision detector control 0, MMS 4, 11.5.51. Reset 0x8083; written
 * only with a read-modify-write, which the data sheet asks for.
 */
#define LAN865X_CDCTL0	    OA_TC6_REGID(4, 0x0087)
#define LAN865X_CDCTL0_CDEN 0x8000u

/*
 * PLCA, the OPEN Alliance 10BASE-T1S PLCA management registers in MMS 4,
 * 11.5.57-11.5.62.
 */
#define LAN865X_MIDVER		      OA_TC6_REGID(4, 0xca00)
#define LAN865X_MIDVER_IDM_MASK	      0xff00u
#define LAN865X_MIDVER_IDM_SHIFT      8
#define LAN865X_MIDVER_IDM_OA	      0x0a /* OPEN Alliance register map */
#define LAN865X_MIDVER_VER_MASK	      0x00ffu
#define LAN865X_MIDVER_VER_SHIFT      0

#define LAN865X_PLCA_CTRL0	      OA_TC6_REGID(4, 0xca01)
#define LAN865X_PLCA_CTRL0_EN	      0x8000u
#define LAN865X_PLCA_CTRL0_RST	      0x4000u /* self-clearing; write alone */

#define LAN865X_PLCA_CTRL1	      OA_TC6_REGID(4, 0xca02)
#define LAN865X_PLCA_CTRL1_NCNT_MASK  0xff00u /* coordinator only */
#define LAN865X_PLCA_CTRL1_NCNT_SHIFT 8
#define LAN865X_PLCA_CTRL1_ID_MASK    0x00ffu
#define LAN865X_PLCA_CTRL1_ID_SHIFT   0
#define LAN865X_PLCA_ID_COORDINATOR   0
#define LAN865X_PLCA_ID_OFF	      0xff

#define LAN865X_PLCA_STS	      OA_TC6_REGID(4, 0xca03)
#define LAN865X_PLCA_STS_PST	      0x8000u /* BEACONs seen regularly */

/* Transmit opportunity timer, in units of 100 ns; reset 32. */
#define LAN865X_PLCA_TOTMR	     OA_TC6_REGID(4, 0xca04)
#define LAN865X_PLCA_TOTMR_TOT_MASK  0x00ffu
#define LAN865X_PLCA_TOTMR_TOT_SHIFT 0

/* Burst mode: extra frames per opportunity, timer in 100 ns; 0x0080. */
#define LAN865X_PLCA_BURST	       OA_TC6_REGID(4, 0xca05)
#define LAN865X_PLCA_BURST_MAXBC_MASK  0xff00u
#define LAN865X_PLCA_BURST_MAXBC_SHIFT 8
#define LAN865X_PLCA_BURST_BTMR_MASK   0x00ffu
#define LAN865X_PLCA_BURST_BTMR_SHIFT  0

/* Device identification, MMS 10, 11.6.6. */
#define LAN865X_DEVID		  OA_TC6_REGID(10, 0x0094)
#define LAN865X_DEVID_MODEL_MASK  0x000ffff0u
#define LAN865X_DEVID_MODEL_SHIFT 4
#define LAN865X_DEVID_REV_MASK	  0x0000000fu
#define LAN865X_DEVID_REV_SHIFT	  0
#define LAN865X_DEVID_MODEL_8650  0x8650
#define LAN865X_DEVID_MODEL_8651  0x8651
#define LAN865X_DEVID_REV_B0	  1 /* silicon revisions, AN1760 */
#define LAN865X_DEVID_REV_B1	  2

#endif /* LAN865X_REG_H */
