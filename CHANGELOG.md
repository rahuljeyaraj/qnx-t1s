<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2026-12-12

The first release.

### Added

- `devs-lan865x.so`, an io-sock driver module for one Microchip LAN8650
  or LAN8651 10BASE-T1S MAC-PHY on SPI, through io-spi, with its RESET_N
  and IRQ_N pins through QNX's `rpi_gpio` resource manager. Loading it
  resets the chip through RESET_N, identifies it (silicon B0 or B1),
  applies the configuration from Microchip's application note AN1760
  and creates the Ethernet interface `lan865x0`. If no chip answers,
  the load fails with a log line and io-sock keeps running.
- The OPEN Alliance TC6 protocol: register access through control
  transactions, with protected mode as an option, and Ethernet frames
  through data transactions of 64-byte chunks, within the chip's
  transmit credit, with the FCS of received frames checked.
- PLCA as coordinator or follower, with collision detection switched to
  match, or PLCA off (CSMA/CD). The link follows the PLCA status.
- The station MAC address, promiscuous mode and the MTU through
  `ifconfig`; every multicast frame is received.
- Settings in the io-sock configuration file (`hw.lan865x.*`): SPI
  device and clock (20 MHz by default), the GPIO pins, the MAC address,
  the PLCA node ID, node count and timers, protected mode and logging.
  `config/lan865x.conf.example` lists them all with their defaults.
- `hw.lan865x.cs_gpio` lets the driver drive the chip select pin itself
  as a GPIO, with a set-up time before the first clock edge, for SPI
  drivers that cannot give the chip one. By default the SPI controller
  drives chip select. Use it only when the MAC-PHY is the only device
  on its SPI bus. io-spi does not hold the bus while the driver holds
  CS_N low, so a transfer to another device can reach the chip.
- Recovery without help: when the chip resets itself or reports an
  error that needs a reset, or a transmit buffer underflow, which a
  LAN8651 B1 reports on a CSMA/CD bus filled close to 10 Mbit/s and
  then again for every frame until it is reset, the driver configures
  it again with the current settings and brings the link back; when it
  stops answering, the link goes down, waiting frames are dropped, and
  the driver probes it every second until it answers, then configures
  it again. Before each reset it makes RESET_N an output again, in case
  another program changed the pin.
- `hw.lan865x.stats.*` sysctls with the protocol and chip error
  counters, `hw.lan865x.version`, and the interface counters
  (`netstat -in`). Error events the chip reports are logged: the first
  of each kind always, later ones at most a few times a second.
- `make SIM=1` builds the driver with a simulated LAN8650/1 and a second
  node on its wire that answers ARP and ping, selected with
  `hw.lan865x.backend="sim"`, to try the driver without hardware. Its
  `hw.lan865x.sim.*` sysctls make the simulated chip reset, fall
  silent, flip bits on MISO, receive a burst of frames or lose an
  interrupt.
- `t1s-spi-check`, a tool for the Raspberry Pi that checks the SPI bus
  and the two GPIO pins with jumper wires before the MAC-PHY is
  connected, reads its identification registers once it is, and checks
  that data transfers reach the chip undamaged.
- Host tests of the TC6 core, the chip layer, the interface state
  machine and the simulator (`make check`), which need no SDP.
- Documents in `docs/` on building, wiring the Two-Wire ETH Click and the
  bus, usage, running under `plms`, the architecture, the code ported
  from Apache NuttX and Zephyr, and testing.
- `config/secpol.txt.example`, the rules for an io-sock instance with this
  driver in a QNX security policy, and how to run the instance without
  root.

[unreleased]: https://github.com/rahuljeyaraj/qnx-t1s/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/rahuljeyaraj/qnx-t1s/releases/tag/v0.1.0
