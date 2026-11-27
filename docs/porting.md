<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Ported code

Part of the driver is ported from two Apache-2.0 projects: the TC6
protocol core and the chip layer's identification and MAC set-up from
Apache NuttX, the AN1760 configuration and the PLCA set-up from Zephyr.
This page says which files, at which upstream commits, and what the port
changed. Everything not listed here is written for this project.

## Files and commits

| Files | Upstream | Import | Port |
|---|---|---|---|
| `src/oa_tc6.c`, `src/oa_tc6.h` | Apache NuttX `drivers/net/oa_tc6/oa_tc6.c`, `oa_tc6.h` | `7d7d9a4` | `d1cbd29` (register access), `814bea0` (data path) |
| `src/lan865x.c`, `src/lan865x_reg.h` | Apache NuttX `drivers/net/oa_tc6/oa_tc6_lan865x.c`, `oa_tc6_lan865x.h` | `a183f23` | `ea63899` |
| `src/lan865x_an1760.c` | Zephyr `drivers/ethernet/phy/phy_microchip_t1s.c` | `c8c77fd` | `de3bcc3` |
| `src/plca.c`, `src/plca.h` | Zephyr `drivers/ethernet/phy/phy_oa_tc14_plca.c`, `phy_oa_tc14_plca.h` | `c8c77fd` | `cde3798` |

Upstream commits:

- Apache NuttX, <https://github.com/apache/nuttx>, commit
  `10334173310f4375fff4831c039d641dfb27b167`.
- Zephyr, <https://github.com/zephyrproject-rtos/zephyr>, commit
  `c4647e2491ff956f312fe6935ef3fe98623a12eb`.

Each port arrived in two commits. The import commit adds the upstream
files byte for byte, with the origin, licence, URL and commit in its
message; the port commit that follows changes them, so its diff shows
every change. `git log --follow <file>` shows the later changes.

The ported files keep the upstream copyright lines (the NuttX files also
the Apache Software Foundation's licence paragraph), add ours, and name
the file and commit they came from. [NOTICE](../NOTICE) carries the
NuttX attribution; Zephyr has no NOTICE file.

## What the port changed

All ported code now runs on a small set of bus operations (one SPI
transfer with chip select held low, a delay, the reset pin) instead of
the upstream OS's drivers, takes no locks, keeps no global state,
returns 0 or a positive `errno` value, and never logs. The upstream
network device glue, work queues, interrupt handling, MDIO access and
PHY frameworks were left out; the io-sock glue, the QNX platform layer
and the interface state machine are written for this project.

Where the upstream code and the specification or the data sheet
disagree, the port follows the documents. The changes that alter what
the chip sees:

| Upstream | Port | Reference |
|---|---|---|
| NuttX writes CONFIG0 with both CSARFE and ZARFE set, which the LAN8650/1 defines as RFA = 11, "invalid" | RFA = 01 (ZARFE) | LAN8650/1 data sheet 11.1.5 |
| NuttX identifies the chip by OA_PHYID | DEVID: LAN8650 or LAN8651, silicon B0 or B1. OA_PHYID cannot tell the products and revisions apart | Data sheet 11.6.6; silicon errata, erratum s1 |
| NuttX waits for the end of a software reset by polling five times with no delay | Polls STATUS0.RESETC with a delay between polls and a timeout; a reset through RESET_N added | TC6 9.2.8.8 |
| NuttX register writes compare only the echoed header | Echoed header and data both checked | TC6 7.4.2 |
| NuttX sends one chunk per data transaction | Bursts of several chunks within the transmit credit; each frame starts in a chunk of its own and its last chunk holds nothing else | TC6 7.3; silicon errata, erratum s4 |
| NuttX passes received frames on without checking the FCS | FCS checked, then removed; damaged frames dropped and counted | TC6 7.3.1 |
| Not in NuttX | Protected register access, AN1760, PLCA, extended status and interrupt masks | TC6 7.4.4; AN1760 |
| Zephyr writes MMS 1 0x0077 (MAC_TI) from its MAC driver, not with the AN1760 table | Written as part of the table, after 0x0091 | AN1760 revision F, Table 1 |
| Zephyr's `genphy_get_plca_cfg()` takes the PLCA register map version from a return code, so it reports 0 | Read from PLCA_MIDVER | Data sheet 11.5.57 |
| Zephyr's PLCA set-up writes the node count on followers too, and switches collision detection after disabling PLCA | A follower writes only its ID; collision detection goes off after PLCA is enabled and back on before it is disabled, and follows the PLCA status while PLCA is on | AN1760 revision F, "PLCA Configuration Process" and "Managing Collision Detection" |

The commit messages of the port commits list every change in more
detail.

## What is not ported

The simulator in `sim/` is written from the TC6 specification and the
LAN8650/1 data sheet only, not from upstream or driver code, so that a
misreading in the driver makes a test fail instead of being repeated in
the simulator.

No code comes from GPL drivers, such as the Linux `lan865x` and
`oa_tc6` drivers, or from vendor code that is not open source. No files
come from the QNX SDP: the driver includes the SDP's headers when it is
built, and `sys/rpi_gpio.h` comes from a checkout of QNX's rpi-gpio
project (see [build.md](build.md)).
