<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# qnx-t1s

A 10BASE-T1S network driver for QNX 8.0. It drives the Microchip LAN8651
MAC-PHY over SPI, using the OPEN Alliance 10BASE-T1x MAC-PHY Serial
Interface (TC6), and plugs into the io-sock network stack. The first
target board is the Raspberry Pi 4 Model B.

## Status

Early development. The driver runs inside io-sock and passes traffic
on a 10BASE-T1S bus with a LAN8651, with PLCA on and off, and recovers
by itself when the chip resets or a bus wire is disconnected. There is
no release yet. Options, interface names and the source layout will
change without notice until the first release.

## Supported hardware

| Part | Supported |
|---|---|
| Board | Raspberry Pi 4 Model B |
| OS | QNX Software Development Platform (SDP) 8.0 with io-sock |
| MAC-PHY | Microchip LAN8651 on SPI |
| Module | MikroElektronika Two-Wire ETH Click (MIKROE-5543) |

Tested with: SDP 8.0, Raspberry Pi 4 BSP build 837, LAN8651 silicon B1
(DEVID revision 2). Wiring and bus set-up:
[docs/hardware-setup.md](docs/hardware-setup.md).

## Building

See [docs/build.md](docs/build.md). You need your own QNX SDP 8.0
installation: this repository contains no QNX SDP files, and releases are
source only.

## Usage

See [docs/usage.md](docs/usage.md): the configuration file, loading the
driver into io-sock, running it under plms, and trying it without
hardware. [docs/testing.md](docs/testing.md) describes the host tests,
the simulator's fault switches and the checks on the target.

## Licence

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Every
file states its copyright and licence in SPDX form, checked with
[REUSE](https://reuse.software/).

## Contributing

Bug reports, questions and patches are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security problems
privately as described in [SECURITY.md](SECURITY.md). Everyone taking
part follows the [Code of Conduct](CODE_OF_CONDUCT.md).
