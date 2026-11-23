<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Hardware setup

The driver talks to the LAN8651 over SPI and uses two GPIO pins: RESET_N
to reset the chip and IRQ_N for its interrupt. This page describes the
Raspberry Pi 4 Model B wiring, a self-test with two jumper wires that
checks the Pi side before the MAC-PHY is connected, and the check tool,
`t1s-spi-check`.

## Wiring

The MAC-PHY sits on SPI0 with chip select CE1, which io-spi presents as
`/dev/io-spi/spi0/dev1`.

| Signal | Pi header pin | GPIO |
|---|---|---|
| SCLK | 23 | GPIO11 |
| MOSI | 19 | GPIO10 |
| MISO | 21 | GPIO9 |
| CS (CE1) | 26 | GPIO7 |
| IRQ_N (active low) | 31 | GPIO6 |
| RESET_N (active low) | 29 | GPIO5 |
| 3V3 | 1 | |
| GND | 6 | |

Turn the Pi off before changing any wires.

## What the Pi must run

- `spi-bcm2711`, the io-spi driver, providing `/dev/io-spi/spi0`.
- `rpi_gpio`, the GPIO resource manager from QNX's
  [rpi-gpio](https://gitlab.com/qnx/projects/rpi-gpio) project, providing
  `/dev/gpio/msg`.
- A user in the groups that own those devices (`spi` and `gpio` on the
  QNX Quick Start Target Image for the Pi 4, where both programs start
  at boot).

The tool and the driver set the SPI mode (mode 0, 32-bit words, most
significant bit first) and the clock themselves each time they open the
device, so the `spi.conf` settings for `dev1` do not matter. io-spi keeps
those settings after the device is closed, so other programs that use
`dev1` afterwards see them.

They take GPIO5 as an output, driven high, and GPIO6 as an input with
its pull-up on. When they finish they put back the pin functions they
found; the pull-up stays on.

## Self-test with two jumper wires

Before the MAC-PHY is connected, two wires on the Pi header check the
SPI controller and both GPIO pins:

| Wire | Pins | Checks |
|---|---|---|
| MOSI to MISO | 19 to 21 | every byte sent comes back (`loopback`) |
| RESET_N to IRQ_N | 29 to 31 | each low pulse on GPIO5 arrives as an interrupt event from GPIO6 (`gpio`) |

Copy `build/aarch64le/t1s-spi-check` to the Pi and run, as the user
above:

```sh
t1s-spi-check mode
t1s-spi-check loopback
t1s-spi-check gpio
t1s-spi-check events
```

Each check prints one line that starts with `pass:` or `FAIL:`. The exit
status is 0 only if every check passed.

Remove both wires before connecting the MAC-PHY.

## The check tool

```
t1s-spi-check [-d device] [-f hz] [-r gpio] [-i gpio] [-n bytes] command
```

| Command | Needs | What it checks |
|---|---|---|
| `info` | | Prints the device's current SPI settings and changes nothing |
| `mode` | | Sets mode 0, 32-bit, MSB first and the clock, and reads them back |
| `loopback` | pins 19 to 21 | Sends fixed and pseudo-random patterns of 4 to 4096 bytes and compares what comes back |
| `gpio` | pins 29 to 31 | Pulls GPIO5 low ten times: ten falling-edge events arrive from GPIO6, the levels read back, and rising edges send no event |
| `events` | | The kick, stop and timer events the driver's worker thread waits for arrive |
| `regs` | the MAC-PHY | Resets the chip with RESET_N, waits for IRQ_N, and reads IDVER, PHYID, DEVID and STATUS0 through the TC6 core |
| `timing` | the MAC-PHY | Resets the chip, then times data transfers of 1 to 48 empty chunks, IRQ_N level reads, register reads, and the interrupt that a data header with bad parity causes; checks that writing STATUS0 back clears the bit. Prints the times it measured |
| `stress` | the MAC-PHY | Resets the chip and sends 50 000 transfers of 24 empty data chunks: the chip reports no damaged header (HDRB) and no footer comes back with bad parity. Lists where in a transfer each damaged chunk was |

| Option | Default | Meaning |
|---|---|---|
| `-d` | `/dev/io-spi/spi0/dev1` | io-spi device |
| `-f` | `15000000` | Highest SPI clock in Hz. The clock set can be lower; `mode` prints it, and a clock above this one is an error |
| `-r` | `5` | RESET_N GPIO |
| `-i` | `6` | IRQ_N GPIO |
| `-n` | | One more length for `loopback`, in bytes, a multiple of 4 |

`regs` passes when IDVER reports TC6 version 1.1, DEVID names a LAN8650
or LAN8651, and STATUS0 shows the reset as completed (RESETC). It cannot
pass with the jumper wires in place.
