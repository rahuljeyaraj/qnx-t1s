<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Hardware setup

The driver talks to the LAN8651 over SPI and uses two GPIO pins: RESET_N
to reset the chip and IRQ_N for its interrupt. This page describes how
to wire a MikroElektronika Two-Wire ETH Click (MIKROE-5543) to a
Raspberry Pi 4 Model B, the 10BASE-T1S bus, a self-test with two jumper
wires that checks the Pi side before the MAC-PHY is connected, and the
check tool, `t1s-spi-check`.

## Wiring

The MAC-PHY sits on SPI0 with chip select CE1, which io-spi presents as
`/dev/io-spi/spi0/dev1`. The SPI controller drives CE1 (GPIO7); see
[SPI driver](#spi-driver) for the chip select set-up time the MAC-PHY
needs.

| Signal | Click pin | Pi header pin | GPIO |
|---|---|---|---|
| SCLK | SCK | 23 | GPIO11 |
| MOSI | SDI | 19 | GPIO10 |
| MISO | SDO | 21 | GPIO9 |
| CS (CE1) | CS | 26 | GPIO7 |
| IRQ_N (active low) | INT | 31 | GPIO6 |
| RESET_N (active low) | RST | 29 | GPIO5 |
| 3V3 | 3V3 | 1 | |
| GND | GND | 6 | |

Turn the Pi off before changing any wires.

Notes on the Click (schematic v1.02):

- It runs entirely from the 3V3 pin and has no voltage jumper. Leave its
  5V pin unconnected.
- The pin marked INH (mikroBUS AN) is the chip's inhibit output, not its
  interrupt. IRQ_N is the INT pin.
- RST also selects where CS goes: while RST is low, CS reaches the
  board's ID chip instead of the LAN8651. SPI therefore reaches the
  MAC-PHY only while RST is high, which is the case whenever the driver
  is not resetting the chip.
- INT and RST have pull-up resistors on the board.

## The 10BASE-T1S bus

All nodes share one pair of wires. Connect the Click's two bus
terminals to the same two lines on every other node, without crossing
them. A twisted pair, such as one pair from a network cable, is the
right cable; for a short test bus on the bench two plain wires also
work.

The bus needs a terminator at each of its two ends. On the Click, the
two jumpers marked TERM (J1 and J2) together form the terminator. Fit
both on the two nodes at the ends of the bus and remove both on any
node in between. Never fit only one of them.

With PLCA (`hw.lan865x.plca_id` below 255), exactly one node on the bus
is the coordinator, ID 0, and every other node has its own ID from 1
up; see [usage.md](usage.md#settings). A follower reports its link down
until the coordinator runs. With PLCA off the nodes share the bus with
CSMA/CD; make the same choice on every node.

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
device, so the mode and clock in `spi.conf` for `dev1` do not matter.
io-spi keeps
those settings after the device is closed, so other programs that use
`dev1` afterwards see them.

They take GPIO5 as an output, driven high, and GPIO6 as an input with
its pull-up on. When they finish they put back the pin functions they
found; the pull-up stays on.

### SPI driver

With 32-bit words, spi-bcm2711 moves the data by DMA. The MAC-PHY needs
a set-up time from CS_N going low to the first SCLK edge (LAN8650/1 data
sheet, SPI timing). Without enough of it, the chip can miss that edge
and read the first data header of a transfer as damaged. The driver
counts these in `hw.lan865x.stats.data_hdr_bad` and recovers, but a
frame being received at that moment is lost. `t1s-spi-check stress`
(below) shows whether a setup has the problem.

Give the chip its set-up time in one of two ways:

- An spi-bcm2711 with the `cs_delay` device option, in nanoseconds: it
  asserts chip select, waits that long, then starts the clock. Add
  `cs_delay=1000` to the `[dev]` section of `dev1` in its configuration
  file.
- `hw.lan865x.cs_gpio="7"` ([usage.md](usage.md)): the driver drives
  CE1 as a GPIO itself. Use it only when the MAC-PHY is the only device
  on SPI0. io-spi does not hold the bus while the driver holds CS_N
  low. A transfer to another device on SPI0, such as a CAN controller
  on CE0, then also reaches the MAC-PHY. The chip reads it as its own
  and can reset itself.

Without a set-up time, `t1s-spi-check stress` can fail with damaged
headers in chunk 0 or with LOFE. With either of the two, it passes, also
with `-k seq -p 0xff`.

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
t1s-spi-check [-d device] [-f hz] [-r gpio] [-i gpio] [-n bytes] [-C gpio]
              [-c chunks] [-x count] [-g us] [-k headers] [-p payload]
              [-s] command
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
| `stress` | the MAC-PHY | Resets the chip and sends 50 000 transfers of 24 empty data chunks: the chip reports no damaged header (HDRB), no loss of framing (STATUS0.LOFE) and no protocol error, and no footer comes back with bad parity. Lists where in a transfer each damaged chunk was, and prints the footers and STATUS0 of the first transfers that report an error. The options below change what it sends |

| Option | Default | Meaning |
|---|---|---|
| `-d` | `/dev/io-spi/spi0/dev1` | io-spi device |
| `-f` | `15000000` | Highest SPI clock in Hz. The clock set can be lower; `mode` prints it, and a clock above this one is an error |
| `-r` | `5` | RESET_N GPIO |
| `-i` | `6` | IRQ_N GPIO |
| `-n` | | One more length for `loopback`, in bytes, a multiple of 4 |
| `-C` | `-1` | CS_N GPIO for `regs`, `timing` and `stress`: chip select is driven from this pin, as the driver does with `hw.lan865x.cs_gpio`. `-1`: the SPI controller drives chip select |
| `-c` | `24` | `stress`: chunks per transfer, 1 to 48 |
| `-x` | `50000` | `stress`: number of transfers |
| `-g` | `0` | `stress`: wait after each transfer, in µs (spins below 100 µs, sleeps from 100 µs) |
| `-k` | `empty` | `stress`: data headers. `empty`: no frame data, as the driver sends when idle; `seq`: the same with the SEQ bit set; `frame`: 1518-byte frames to an address no node has, as the driver sends them |
| `-p` | `0x00` | `stress`: payload bytes, `0x00`, `0xff`, `0xa5`, `counter` or `random`. The chip ignores the payload of chunks without frame data, so this only changes the bits on MOSI |
| `-s` | | `stress`: read STATUS0 after every transfer, as the driver often does |

With `-k seq -p 0xff`, a header the chip reads one bit early or late
still has good parity, so a lost or extra clock edge at the start of a
transfer shows as LOFE instead of HDRB.

`regs` passes when IDVER reports TC6 version 1.1, DEVID names a LAN8650
or LAN8651, and STATUS0 shows the reset as completed (RESETC). It cannot
pass with the jumper wires in place.

## First contact with the Click

With the Click wired as above and the jumper wires removed, run
`t1s-spi-check regs`. A Two-Wire ETH Click with LAN8651 silicon B1 gives
these values:

```
pass: IDVER 0x00000011: TC6 version 1.1
pass: PHYID 0x0007c1b4
pass: DEVID 0x00086512: model 0x8651, revision 2
pass: STATUS0 0x00000040: RESETC set
```

DEVID revision 2 is silicon B1; the driver logs the revision when it
loads. If IRQ_N never arrives after the reset, check the INT wire (not
INH). If a register read fails or gives other values, check 3V3, CS on
CE1 and that MOSI and MISO are not swapped, and try again with
`-f 1000000`.

Then load the driver ([usage.md](usage.md)) and run the checks in
[testing.md](testing.md#on-hardware) with a second node on the bus.
