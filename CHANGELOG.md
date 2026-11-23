<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Build system and an empty driver module: `devs-lan865x.so` loads into
  io-sock and creates the `lan865x0` interface, with its MAC address
  taken from an io-sock configuration file.
- Host unit tests for the TC6 header and footer encoding (`make check`).
- TC6 register access through control transactions, with protected
  mode, tested on the host against a simulated LAN8650/1.
- QNX platform layer: SPI through io-spi, and the reset and interrupt
  pins through QNX's rpi_gpio resource manager. Building now needs
  `sys/rpi_gpio.h` from QNX's rpi-gpio project (`make RPI_GPIO_INC=...`).
- `t1s-spi-check`, a tool for the Raspberry Pi that checks the SPI bus
  and the two GPIO pins with two jumper wires before the MAC-PHY is
  connected, and reads the MAC-PHY's identification registers once it
  is. See `docs/hardware-setup.md`.
- TC6 data transactions: Ethernet frames sent and received in chunks,
  with transmit credits and the FCS of received frames checked. Tested
  on the host against the simulator, including two simulated nodes
  exchanging frames.
- LAN8650/1 chip layer: reset through RESET_N, identification of
  silicon B0 and B1, the AN1760 configuration, the MAC address filter,
  PLCA coordinator or follower with collision detection, interrupt
  masks, extended status and link state. Tested on the host against the
  simulator, register write by register write.
- The io-sock interface: loading the driver now resets, identifies and
  configures the LAN8650/1 and creates `lan865x0`, which sends and
  receives frames. A worker thread services the chip on its interrupt.
  `hw.lan865x.stats.*` sysctls show the protocol and chip error
  counters. If no chip answers, the load fails with a log line and
  io-sock keeps running.
- `make SIM=1` builds the driver with the simulated LAN8650/1 and a
  second node on its wire that answers ARP and ping, selected with
  `hw.lan865x.backend="sim"`, to try the driver without hardware.
- Recovery: when the chip resets itself the driver configures it again
  and brings the link back; when it stops answering, the link goes down
  and the driver probes it every second, then configures it again. A
  driver built with `make SIM=1` has `hw.lan865x.sim.*` sysctls that
  make the simulated chip reset, fall silent, flip bits on MISO, receive
  a burst of frames or lose an interrupt.
- Error events the chip reports in its extended status are logged: the
  first of each kind always, later ones at most a few per second.
  Frames lost to a full receive buffer in the chip count as input queue
  drops.
- `hw.lan865x.cs_gpio` lets the driver drive the chip select pin itself
  as a GPIO, with a set-up time before the first clock edge, for SPI
  drivers that cannot give the chip one. The default, `-1`, leaves chip
  select to the SPI controller.
- The SPI clock, `hw.lan865x.spi_hz`, defaults to 20 MHz. Faster clocks
  up to the chip's 25 MHz leave the host less time to sample MISO than
  the chip's output delay allows (LAN8650/1 data sheet, Table 9-9).
- `docs/testing.md`: the host tests, the simulator's fault switches and
  the checks to run on the target. `docs/usage.md` describes running the
  driver under plms, which restarts its io-sock instance if it dies.
- `docs/hardware-setup.md` describes wiring the Two-Wire ETH Click to the
  Raspberry Pi 4, terminating the 10BASE-T1S bus, and the values
  `t1s-spi-check regs` reads from a LAN8651 B1. `docs/testing.md` adds
  the chip reset and bus wire checks on hardware.

[unreleased]: https://github.com/rahuljeyaraj/qnx-t1s/commits/main
