<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# qnx-t1s

A 10BASE-T1S network driver for QNX 8.0. It drives the Microchip LAN8651
MAC-PHY over SPI, using the OPEN Alliance 10BASE-T1x MAC-PHY Serial
Interface (TC6), and plugs into the io-sock network stack as the module
`devs-lan865x.so`. Loading it resets and configures the chip and creates
one Ethernet interface, `lan865x0`, that works with the usual tools
(`ifconfig`, `ping`, sockets). PLCA can be on, as coordinator or
follower, or off (CSMA/CD). The driver recovers by itself when the chip
resets or stops answering, and its io-sock instance can run under
`plms`, which starts it again if it dies.

A build with the simulated LAN8650/1 built in runs the same driver
inside io-sock with no 10BASE-T1S hardware, to try it out and to test
its recovery.

## Status

0.1.0 is the first release. The protocol core, the chip layer and the
interface state machine are tested on the build machine against a
simulated LAN8650/1, and the whole driver has run inside io-sock on the
Raspberry Pi 4, both with the simulated chip and with a LAN8651 on a
10BASE-T1S bus (see "Tested with" below).

The versions follow [Semantic Versioning](https://semver.org/). What
they cover: the settings in the io-sock configuration file
(`hw.lan865x.*`, listed in [docs/usage.md](docs/usage.md#settings)), the
interface name `lan865x0`, the sysctl names (`hw.lan865x.version`,
`hw.lan865x.stats.*`, and `hw.lan865x.sim.*` in simulator builds), and
the supported SDP and board. Until 1.0 these may still change between
minor versions; [CHANGELOG.md](CHANGELOG.md) says what changed.

## Supported hardware

| Part | Supported |
|---|---|
| Board | Raspberry Pi 4 Model B: SPI0 with chip select CE1, and two GPIO pins for RESET_N and IRQ_N |
| OS | QNX Software Development Platform (SDP) 8.0 with io-sock |
| MAC-PHY | Microchip LAN8651 (or LAN8650), silicon B0 or B1, on SPI |
| Module | MikroElektronika Two-Wire ETH Click (MIKROE-5543) |

Tested with: QNX SDP 8.0 and the QNX SDP 8.0 Quick Start Target Image
for the Raspberry Pi 4, on a Raspberry Pi 4 Model B, with a Two-Wire ETH
Click carrying a LAN8651 silicon B1 (DEVID revision 2). On a two-node
bus with a Microchip EVB-LAN8670-USB as the other node, with PLCA off.
On a three-node bus with the EVB-LAN8670-USB and an ESP32-S3 with a
second Two-Wire ETH Click, with PLCA on and the Pi once as the PLCA
coordinator and once as a follower. And with the simulated chip, every
check in [docs/testing.md](docs/testing.md). Wiring and bus set-up:
[docs/hardware-setup.md](docs/hardware-setup.md).

## Quick start

Wire the Click as in [docs/hardware-setup.md](docs/hardware-setup.md),
build as in [docs/build.md](docs/build.md), and copy
`build/aarch64le/devs-lan865x.so` and
[config/lan865x.conf.example](config/lan865x.conf.example) (as
`lan865x.conf`, with a MAC address of its own for this node) to the Pi.
Then, as root, start a separate io-sock instance for the driver, so the
system's network stack is not affected:

```sh
io-sock -o prefix=/t1s,config=/path/to/lan865x.conf -d /path/to/devs-lan865x.so
SOCK=/t1s ifconfig lan865x0 192.0.2.1/24 up
SOCK=/t1s ping 192.0.2.2
```

`slog2info` shows the driver's load line, such as
`lan865x0: LAN8651 silicon B1 on /dev/io-spi/spi0/dev1, driver 0.1.0`.
With no hardware, build with `make SIM=1` and set
`hw.lan865x.backend="sim"`: a simulated node at 192.0.2.2 then answers
the ping ([docs/usage.md](docs/usage.md#trying-it-without-hardware)).

## Building

See [docs/build.md](docs/build.md). You need your own QNX SDP 8.0
installation and a checkout of QNX's
[rpi-gpio](https://gitlab.com/qnx/projects/rpi-gpio) project for its
header: this repository contains no QNX SDP files, and releases are
source only. `make check` runs the host tests, which need no SDP.

## Usage

[docs/usage.md](docs/usage.md) describes the configuration file and
every setting, loading and unloading the driver, the log and the
counters, what happens when the chip resets or stops answering, running
under `plms`, and trying the driver without hardware. The other
documents:

- [docs/hardware-setup.md](docs/hardware-setup.md): wiring, the bus and
  its termination, what the Pi must run, the SPI driver's chip select
  timing, and the check tool `t1s-spi-check`.
- [docs/architecture.md](docs/architecture.md): the layers, the threads
  and locks, and the interface state machine.
- [docs/porting.md](docs/porting.md): which code is ported from Apache
  NuttX and Zephyr, at which upstream commits, and what changed.
- [docs/testing.md](docs/testing.md): the host tests, the simulator's
  fault switches and the checks on hardware, each with what passes.

## Known limitations

- On hardware the driver has run with one LAN8651 silicon B1, on buses
  of two and three nodes, with PLCA off, as the PLCA coordinator and as
  a follower. There `plms` has also started its io-sock instance again
  after a kill. Not yet run on hardware: protected register access
  (`hw.lan865x.protected="1"`) and silicon B0; these are tested with the
  simulated chip only.
- One chip per io-sock instance: the driver always creates `lan865x0`
  and reads its settings from `hw.lan865x.*`.
- Raspberry Pi 4 Model B only: the pins go through QNX's `rpi_gpio`
  resource manager, and the defaults are the Pi's SPI0 CE1, GPIO5 and
  GPIO6.
- Building needs a local checkout of QNX's rpi-gpio project for
  `sys/rpi_gpio.h`, which is neither in the SDP nor in this repository.
- 64-byte chunks only. No cut-through, no frame timestamps and no
  sequence numbers (SEQ) in data headers.
- The chip has no MAC address of its own and the driver does not read
  the one stored on the Click, so give every node its own
  `hw.lan865x.mac`; the default is the same on every node.
- The multicast filter is not set per group: every multicast frame is
  received.
- Settings are read once, at load. To change one, such as the PLCA
  node ID, unload the driver and load it again.
- A new io-sock instance starts without addresses, so after the
  driver's instance restarts the address must be set again; the `plms`
  configuration in [docs/usage.md](docs/usage.md#running-under-plms)
  does it. Programs must open new sockets.
- The chip needs a set-up time from chip select low to the first clock
  edge that the SPI controller's own chip select may not give.
  [docs/hardware-setup.md](docs/hardware-setup.md#spi-driver) describes
  how to give it and how to check for it.
- On the LAN8651, `hw.lan865x.stats.ctrl_echo_err` shows a small count
  right after every load. It does not grow afterwards, and no other
  counter moves with it.
- A chip that answers but cannot be configured, for example a different
  chip on the bus, is probed and configured again once a second without
  end; the log says so once.

## Licence and provenance

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Every
file states its copyright and licence in SPDX form or in
[REUSE.toml](REUSE.toml), checked with [REUSE](https://reuse.software/).

The TC6 protocol core and the LAN8650/1 chip identification and MAC
set-up are ported from [Apache NuttX](https://github.com/apache/nuttx),
and the AN1760 configuration and the PLCA set-up from
[Zephyr](https://github.com/zephyrproject-rtos/zephyr), both Apache-2.0.
The ported files keep their upstream copyright and licence notices, and
NOTICE carries the NuttX attribution. Each port arrived as the upstream
files unchanged, then the port as a separate commit;
[docs/porting.md](docs/porting.md) lists the upstream commits and what
changed. Everything else is written for this project: the io-sock glue,
the QNX platform layer, the interface state machine, the simulator, the
tests and the check tool. The simulator in `sim/` is written from the
TC6 specification and the LAN8650/1 data sheet only, not from driver
code.

The driver contains no code from GPL drivers or from vendor code that is
not open source, and no files from the QNX SDP: it only includes the
SDP's headers when it is built.

## Contributing

Bug reports, questions and patches are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security problems
privately as described in [SECURITY.md](SECURITY.md). Everyone taking
part follows the [Code of Conduct](CODE_OF_CONDUCT.md).
