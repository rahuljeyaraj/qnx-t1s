<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Architecture

The driver is split into layers so that most of it is plain C99 that
builds and runs on any machine. Only the top layer and the bottom layer
know they are running inside QNX.

```
 io-sock (FreeBSD network stack)
   |
 io-sock glue          src/if_lan865x.c           io-sock headers only
   |
 chip layer            src/lan865x.c              plain C99
   |
 TC6 protocol core     src/oa_tc6.c               plain C99
   |
 bus operations        struct oa_tc6_bus_ops
   |                               |
 QNX platform layer            simulator
 src/lan865x_qnx.c             sim/macphy_sim.c   plain C99
 io-spi, rpi_gpio
```

## Layers

**io-sock glue** (`src/if_lan865x.c`). The module that io-sock loads. It
reads the settings, finds and configures the chip, creates the
`lan865x0` interface and connects it to the layers below. If the chip
does not answer, the load fails with a log line and io-sock carries on
without the interface. One worker thread owns the chip: it sleeps until
IRQ_N falls, a frame is queued, an interface setting changes, the
1-second tick comes or the module is unloaded, then moves data chunks
until the chip has nothing more to report, and hands received frames to
the stack after releasing its lock. One lock covers the core and the
chip layer, held across SPI transfers by the worker and by interface
requests such as `ifconfig`; a second, small lock covers the transmit
queue, so sending a frame never waits for SPI. The glue is built with
the io-sock driver headers and may not include QNX OS headers, because
the io-sock headers redefine parts of the C library.

**Interface states** (`src/lan865x_state.c`, `src/lan865x_state.h`).
The glue's state machine, kept apart as plain decisions so the host
tests can check every transition: given a state and an event, the next
state and what the glue must do. The glue carries the actions out. See
[Interface states](#interface-states) below.

**Chip layer** (`src/lan865x.c`, `src/lan865x.h`, `src/lan865x_an1760.c`,
`src/plca.c`, `src/plca.h`). Everything specific to the Microchip
LAN8650/1: a reset through the RESET_N pin, identification by the DEVID
register (silicon B0 and B1), the configuration from Microchip's
application note AN1760, the MAC with its station address and
multicast hash, PLCA as coordinator or follower with collision detection
switched to match, the interrupt masks, the extended status and the link
state. The same sequence runs again when the chip has reset itself, with
the settings changed since. It uses only the core's register functions,
and like the core it never logs. Its registers are in
`src/lan865x_reg.h`.

**TC6 protocol core** (`src/oa_tc6.c`, `src/oa_tc6.h`). The OPEN Alliance
10BASE-T1x MAC-PHY Serial Interface (TC6): building and checking the
32-bit headers and footers, register access through control
transactions, including protected mode, and Ethernet frames through
data transactions: transmit frames split into chunks within the chip's
transmit credit, received frames put back together from chunks with
their FCS checked and removed, and the error cases the specification
defines (bad parity, a header the chip rejected, loss of
configuration). One transmit frame is pending at a time; each frame
starts in a chunk of its own, so no chunk carries the end of one frame
and the start of the next. It works with any TC6 MAC-PHY that uses
64-byte chunks, holds no global state and takes no locks; the glue
serialises all calls. Functions return 0 or a positive `errno` value and
never log; the glue decides what to report. Field definitions are in
`src/oa_tc6_hdr.h`, the TC6 standard registers in `src/oa_tc6_reg.h`.

**Bus operations** (`struct oa_tc6_bus_ops` in `src/oa_tc6.h`). The only
way the core reaches the chip: one full-duplex SPI transfer with chip
select held low for its whole length, a delay, and the reset pin.

**QNX platform layer** (`src/lan865x_qnx.c`, `src/lan865x_qnx.h`). The
bus operations on real hardware: SPI transfers through io-spi, and the
RESET_N and IRQ_N pins through QNX's rpi_gpio resource manager. It also
provides what the driver's worker thread waits on: the falling edge
of IRQ_N, a kick from another thread, a periodic tick and a stop request,
all arriving as pulses on one private channel. It sets the SPI mode and
clock on every open and reads them back, because the system's `spi.conf`
may configure the device for another chip. It is the only driver code
that includes QNX OS headers; its own header uses no QNX types, so the
glue can include it.

**Simulator** (`sim/macphy_sim.c`, `sim/macphy_sim.h`). A software
LAN8650/1 behind the same bus operations, used by the host tests. It
models the register file with the chip's reset values and access types,
control transactions, header parity errors, loss of framing, resets and
fault injection, and logs every register write, so tests can check the
exact sequence the chip layer writes. Its data path checks transmit chunks as TC6 requires,
keeps a transmit buffer with credits, puts finished frames on a
simulated wire with padding and FCS, filters received frames by MAC
address, sends them to the host in chunks, and drives a model of the
IRQ_N pin. Two simulators can be wired together, so two cores can
exchange frames in the tests. It is written from the TC6 specification
and the LAN8650/1 data sheet only, never from the driver code, so that
a misreading in the driver makes a test fail instead of being repeated
in the simulator. A second node for the simulated wire (`sim/peer.c`,
`sim/peer.h`) answers ARP requests and ping at 192.0.2.2. A driver built
with `make SIM=1` contains both, so the whole driver above the bus
operations runs inside io-sock with no 10BASE-T1S hardware
(`hw.lan865x.backend="sim"`).

## Interface states

| State | Meaning |
|---|---|
| `DETACHED` | Module loaded, no chip yet |
| `DOWN` | Chip configured, MAC off, interface down |
| `UP` | MAC on, frames move |
| `REINIT` | The chip lost its configuration and is configured again |
| `RECOVERY` | The chip does not answer; it is probed on every tick |

| From | Event | To | What the glue does |
|---|---|---|---|
| `DETACHED` | chip configured at load | `DOWN` | |
| `DOWN` | interface up | `UP` | MAC on with the current address and promiscuous flag, link poll |
| `UP` | interface down | `DOWN` | link down, waiting frames dropped, MAC off |
| `UP` | tick | `UP` | link poll |
| `DOWN`, `UP` | footer SYNC = 0, STATUS0.RESETC, or a STATUS1 error that needs a reset | `REINIT` | log, link down, reset and configure the chip; the frame being sent is kept and sent again from its start |
| `DOWN`, `UP` | 3 failed transactions in a row (footer parity, control echo, SPI error) | `RECOVERY` | log, link down, waiting frames dropped and counted |
| `DOWN`, `UP` | a transaction with a good answer | same | failure count back to 0 |
| `REINIT` | configured | `UP` or `DOWN` | log; MAC on and link poll if the interface is up, MAC off if not |
| `REINIT` | configuring failed | `RECOVERY` | log (not again while in `RECOVERY`), waiting frames dropped and counted |
| `RECOVERY` | tick | `RECOVERY` | on SPI, set the SPI mode and clock again; read IDVER |
| `RECOVERY` | IDVER reads 1.1 | `REINIT` | reset and configure the chip |
| `REINIT`, `RECOVERY` | interface up or down | same | remembered for the way out; down also drops the waiting frames |

The link is reported down whenever `UP` is left, and up again only
when the link poll after a new configuration says so. Every event of
the worker (interrupt, kick, tick) moves at least one data chunk while
the chip answers, so the tick also finds data whose interrupt edge was
missed. While the chip does not answer, frames handed to the driver
are dropped and counted, so none goes out late once it is back.

## Host tests

`make check` builds the portable layers with the host compiler and runs
the tests in `tests/` against the simulator. The expected header words in
the tests were worked out from the TC6 specification separately from the
code under test. CI runs the same tests with the address and
undefined-behaviour sanitizers. See [build.md](build.md) and
[testing.md](testing.md).

## Where the code comes from

| Files | Origin |
|---|---|
| `src/oa_tc6.c`, `src/oa_tc6.h` | Ported from Apache NuttX `drivers/net/oa_tc6/oa_tc6.c` and `oa_tc6.h`, commit `10334173310f4375fff4831c039d641dfb27b167`, Apache-2.0 |
| `src/lan865x.c`, `src/lan865x_reg.h` | Ported from Apache NuttX `drivers/net/oa_tc6/oa_tc6_lan865x.c` and `oa_tc6_lan865x.h`, same commit, Apache-2.0 |
| `src/lan865x_an1760.c` | Ported from Zephyr `drivers/ethernet/phy/phy_microchip_t1s.c`, commit `c4647e2491ff956f312fe6935ef3fe98623a12eb`, Apache-2.0 (Microchip Technology Inc.) |
| `src/plca.c`, `src/plca.h` | Ported from Zephyr `drivers/ethernet/phy/phy_oa_tc14_plca.c` and `phy_oa_tc14_plca.h`, same commit, Apache-2.0 |
| All other files | Written for this project, Apache-2.0 |

Ported code arrives in two commits: the upstream files unchanged
(`import:`), then the port, so the second diff shows every change. The
ported files keep the upstream copyright and licence notice, and
[NOTICE](../NOTICE) carries the NuttX attribution.

The driver contains no code from GPL drivers or from vendor code that is
not open source. Behaviour follows the TC6 specification and the
LAN8650/1 data sheet, and comments cite their sections.
