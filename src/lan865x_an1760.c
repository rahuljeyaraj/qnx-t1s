/*
 * SPDX-FileCopyrightText: 2024 Microchip Technology Inc.
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 *
 * Ported from Zephyr drivers/ethernet/phy/phy_microchip_t1s.c (commit
 * c4647e2491ff). Changed for QNX io-sock; see git history for details.
 */

/*
 * The start-up configuration of the LAN8650/1 silicon revisions B0 and
 * B1, from AN1760, LAN8650/1 Configuration Application Note, revision F
 * (DS60001760G, June 2024). Its writes must follow a reset at once and
 * in the order given ("Accessing Configuration Registers"). The values
 * are Microchip's; the application note does not say what most of the
 * registers do.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include "lan865x.h"
#include "lan865x_reg.h"
#include "oa_tc6.h"

/* One register write of an AN1760 table. */
struct lan865x_an1760_wr {
	uint8_t mms;
	uint16_t addr;
	uint16_t val;
};

/*
 * Where cfgparam1 to cfgparam5 go: the table entries with these
 * addresses hold 0 and are filled in from the trim values.
 */
#define AN1760_CFGPARAM1 0x0084
#define AN1760_CFGPARAM2 0x008a
#define AN1760_CFGPARAM3 0x00ad
#define AN1760_CFGPARAM4 0x00ae
#define AN1760_CFGPARAM5 0x00af

/* Indirect addresses of the two trim values ("Calculation of ..."). */
#define AN1760_VALUE1_ADDR 0x04
#define AN1760_VALUE2_ADDR 0x08
#define AN1760_VALUE_MASK  0x1f /* signed 5-bit */
#define AN1760_VALUE_SIGN  0x10

/*
 * Table 1, "Configuration Register Writes", then Table 2, "SQI
 * Configuration Register Writes". Table 2 is optional; it is written so
 * that the signal quality indicator works. Table 1 includes the MMS 1
 * write that sets the TSU timer increment (MAC_TI) to 40 ns for the
 * 25 MHz clock.
 */
static const struct lan865x_an1760_wr lan865x_an1760_tab[] = {
	/* Table 1 */
	{ 4, 0x00d0, 0x3f31 },
	{ 4, 0x00e0, 0xc000 },
	{ 4, AN1760_CFGPARAM1, 0 },
	{ 4, AN1760_CFGPARAM2, 0 },
	{ 4, 0x00e9, 0x9e50 },
	{ 4, 0x00f5, 0x1cf8 },
	{ 4, 0x00f4, 0xc020 },
	{ 4, 0x00f8, 0xb900 },
	{ 4, 0x00f9, 0x4e53 },
	{ 4, 0x0081, 0x0080 },
	{ 4, 0x0091, 0x9660 },
	{ 1, 0x0077, 0x0028 },
	{ 4, 0x0043, 0x00ff },
	{ 4, 0x0044, 0xffff },
	{ 4, 0x0045, 0x0000 },
	{ 4, 0x0053, 0x00ff },
	{ 4, 0x0054, 0xffff },
	{ 4, 0x0055, 0x0000 },
	{ 4, 0x0040, 0x0002 },
	{ 4, 0x0050, 0x0002 },
	/* Table 2 */
	{ 4, AN1760_CFGPARAM3, 0 },
	{ 4, AN1760_CFGPARAM4, 0 },
	{ 4, AN1760_CFGPARAM5, 0 },
	{ 4, 0x00b0, 0x0103 },
	{ 4, 0x00b1, 0x0910 },
	{ 4, 0x00b2, 0x1d26 },
	{ 4, 0x00b3, 0x002a },
	{ 4, 0x00b4, 0x0103 },
	{ 4, 0x00b5, 0x070d },
	{ 4, 0x00b6, 0x1720 },
	{ 4, 0x00b7, 0x0027 },
	{ 4, 0x00b8, 0x0509 },
	{ 4, 0x00b9, 0x0e13 },
	{ 4, 0x00ba, 0x1c25 },
	{ 4, 0x00bb, 0x002b },
};

#define AN1760_NWR (sizeof(lan865x_an1760_tab) / sizeof(lan865x_an1760_tab[0]))

/*
 * "Indirect Read Pseudocode": a proprietary access, not the clause 22
 * access to clause 45 registers.
 */
static int
lan865x_an1760_indirect_read(struct oa_tc6 *tc, uint8_t addr, uint32_t *val)
{
	int error;

	error = oa_tc6_write(tc, LAN865X_CFGPARAM_ADDR, addr);
	if (error == 0)
		error = oa_tc6_write(tc, LAN865X_CFGPARAM_CTRL,
		    LAN865X_CFGPARAM_CTRL_READ);
	if (error == 0)
		error = oa_tc6_read(tc, LAN865X_CFGPARAM_DATA, val);
	return (error);
}

/* A trim value: 5 bits, signed, two's complement. */
static int
lan865x_an1760_offset(struct oa_tc6 *tc, uint8_t addr, int *offset)
{
	uint32_t v;
	int error;

	error = lan865x_an1760_indirect_read(tc, addr, &v);
	if (error != 0)
		return (error);
	v &= AN1760_VALUE_MASK;
	*offset = (v & AN1760_VALUE_SIGN) != 0 ?
	    (int)v - 2 * AN1760_VALUE_SIGN :
	    (int)v;
	return (0);
}

/* The 6-bit fields of the cfgparam formulas. */
static uint16_t
lan865x_an1760_f(int base, int offset)
{
	return ((uint16_t)((base + offset) & 0x3f));
}

int
lan865x_an1760(struct oa_tc6 *tc)
{
	uint16_t cfg[5], val;
	size_t i;
	int o1, o2, error;

	error = lan865x_an1760_offset(tc, AN1760_VALUE1_ADDR, &o1);
	if (error == 0)
		error = lan865x_an1760_offset(tc, AN1760_VALUE2_ADDR, &o2);
	if (error != 0)
		return (error);

	/* "Calculation of configuration parameters", and the SQI ones. */
	cfg[0] = (uint16_t)(lan865x_an1760_f(9, o1) << 10 |
	    lan865x_an1760_f(14, o1) << 4 | 0x03);
	cfg[1] = (uint16_t)(lan865x_an1760_f(40, o2) << 10);
	cfg[2] = (uint16_t)(lan865x_an1760_f(5, o1) << 8 |
	    lan865x_an1760_f(9, o1));
	cfg[3] = (uint16_t)(lan865x_an1760_f(9, o1) << 8 |
	    lan865x_an1760_f(14, o1));
	cfg[4] = (uint16_t)(lan865x_an1760_f(17, o1) << 8 |
	    lan865x_an1760_f(22, o1));

	for (i = 0; i < AN1760_NWR; i++) {
		switch (lan865x_an1760_tab[i].addr) {
		case AN1760_CFGPARAM1:
			val = cfg[0];
			break;
		case AN1760_CFGPARAM2:
			val = cfg[1];
			break;
		case AN1760_CFGPARAM3:
			val = cfg[2];
			break;
		case AN1760_CFGPARAM4:
			val = cfg[3];
			break;
		case AN1760_CFGPARAM5:
			val = cfg[4];
			break;
		default:
			val = lan865x_an1760_tab[i].val;
			break;
		}
		error = oa_tc6_write(tc,
		    OA_TC6_REGID(lan865x_an1760_tab[i].mms,
			lan865x_an1760_tab[i].addr),
		    val);
		if (error != 0)
			return (error);
	}
	return (0);
}
