<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Usage

`devs-lan865x.so` is an io-sock driver module. Loading it resets the
LAN8650/1, identifies it, configures it and creates one Ethernet
interface, `lan865x0`. All settings come from an io-sock configuration
file; the driver takes no options after `-d`.

Build it first: see [build.md](build.md).

## Configuration file

io-sock reads tunables from the file named with `-o config=`. The format
is set by io-sock and is strict: one `name="value"` per line, no spaces,
double quotes around numbers too, and comment lines starting with `#`.
io-sock refuses to start on a line it cannot read.

```
hw.lan865x.mac="02:00:00:00:00:01"
hw.lan865x.plca_id="255"
```

[config/lan865x.conf.example](../config/lan865x.conf.example) lists every
setting with its default. Settings are read once, when the driver loads;
to change one, unload the driver and load it again.

## Settings

| Tunable | Default | Meaning |
|---|---|---|
| `hw.lan865x.spi` | `/dev/io-spi/spi0/dev1` | io-spi device the chip is on |
| `hw.lan865x.spi_hz` | `20000000` | SPI clock in Hz, at most 25 MHz |
| `hw.lan865x.irq_gpio` | `6` | GPIO number of the chip's IRQ_N pin |
| `hw.lan865x.reset_gpio` | `5` | GPIO number of the chip's RESET_N pin |
| `hw.lan865x.cs_gpio` | `-1` | `-1`: the SPI controller drives chip select. For an SPI driver that cannot give the chip a set-up time from CS_N low to the first clock edge (see [hardware-setup.md](hardware-setup.md#spi-driver)), the GPIO number of the chip select pin of `hw.lan865x.spi` (CE1 is GPIO7, CE0 GPIO8): the driver then drives CS_N from it itself. Use it only when the MAC-PHY is the only device on its SPI bus. io-spi does not hold the bus while the driver holds CS_N low, so a transfer to another device on the bus can run then, and the MAC-PHY reads it as its own. The pin gets its previous function back when the driver detaches; io-sock stopped by a signal does not detach it, so the pin then stays an output held high (chip not selected) until the driver takes it again |
| `hw.lan865x.mac` | `02:00:00:00:00:01` | MAC address of `lan865x0`; the chip has none of its own, so give every node its own |
| `hw.lan865x.plca_id` | `255` | PLCA node ID: `0` coordinator, `1` to `254` follower, `255` PLCA off (CSMA/CD) |
| `hw.lan865x.plca_count` | `8` | PLCA node count, used by the coordinator only |
| `hw.lan865x.plca_to` | `32` | PLCA transmit opportunity timer, in bit times; the same on every node |
| `hw.lan865x.plca_burst` | `0` | Extra frames a node may send in one transmit opportunity |
| `hw.lan865x.plca_btmr` | `128` | PLCA burst timer, in bit times |
| `hw.lan865x.protected` | `0` | `1`: protected register access (each word followed by its complement) |
| `hw.lan865x.backend` | `spi` | `spi`: the chip on SPI; `sim`: the simulated chip, in a `make SIM=1` build only |
| `hw.lan865x.verbose` | `0` | `1`: log the settings at load, and the interface going up and down |

The driver also uses QNX's rpi_gpio resource manager for the pins, so
`rpi_gpio` must be running (it is on the Raspberry Pi 4 QNX image).

## Loading the driver

Start a separate io-sock instance for the driver, so the system's main
network stack is not affected while you try it:

```sh
io-sock -o prefix=/t1s,config=/path/to/lan865x.conf -d /path/to/devs-lan865x.so
```

io-sock goes to the background by itself. Tools reach the instance by
its prefix, through the `SOCK` environment variable:

```sh
SOCK=/t1s ifconfig lan865x0 192.0.2.1/24 up
SOCK=/t1s ping 192.0.2.2
SOCK=/t1s netstat -in
```

To load the driver into an io-sock instance that is already running:

```sh
mount -T io-sock -o prefix=/t1s /path/to/devs-lan865x.so
```

To unload it, which removes `lan865x0` and turns the chip's MAC off:

```sh
umount /t1s/dev/io-sock/devs-lan865x.so
```

Stopping the io-sock instance removes the driver as well.

If the chip does not answer, or the settings are wrong, the driver does
not load: io-sock logs why and keeps running without `lan865x0`.

## Log and counters

The driver logs through io-sock: `slog2info` shows its lines, tagged with
the io-sock instance (`io_sock.<pid>`). At load it names the chip and its
silicon revision; errors are logged with their `errno` value, at most a
few lines per second.

The interface counters (`netstat -in`) count frames sent and received,
and frames lost:

| Counter | Counts |
|---|---|
| `Ierrs` | Received frames damaged or cut short: lost before their end, marked by the chip to drop, of a wrong length, or with a bad FCS |
| `Idrop` | Receive buffer overflows in the chip (at least one frame each), and frames the stack had no room for |
| `Oerrs` | Frames the chip refused (transmit protocol errors, transmit buffer overflows), frames given up after repeated SPI errors, and the frame being sent when the chip stopped answering |

Frames dropped from the driver's transmit queue while the chip does not
answer are counted as output queue drops. The first error of each kind
the chip reports is logged, later ones at most a few times per second.

The counters of the TC6 protocol and of the chip's status registers are
sysctls:

```sh
SOCK=/t1s sysctl hw.lan865x.stats
SOCK=/t1s sysctl hw.lan865x.version
```

`hw.lan865x.stats` covers SPI errors, damaged headers and footers,
frames restarted or given up, receive frames lost or dropped by the
chip, buffer overflows and underflows, chip resets and internal errors.

## When the chip resets or stops answering

The driver keeps the interface and recovers by itself; each step is one
log line, such as `lan865x0: UP -> REINIT: chip reset itself or asked
for a reset`.

- **The chip reset itself**, or reports an internal error after which
  it needs a reset, or a transmit buffer underflow: the link goes
  down, the driver resets and configures the chip again with the
  current settings (address, promiscuous mode, PLCA), and the link
  comes back. The frame being sent is sent again.
- **The chip stops answering** (three failed transfers in a row): the
  link goes down and frames waiting to be sent are dropped. Every second
  the driver sets the SPI mode again, in case another program changed
  it, and reads the chip's version register; once the chip answers, it
  is reset and configured again, and the link comes back.

The driver resets the chip through RESET_N. Before each reset it makes
that pin an output again, in case another program changed the pin's
function since the driver loaded.

The interface can be set down or up meanwhile; the driver applies it
when the chip is back. [architecture.md](architecture.md#interface-states)
has the full state table.

## Running under plms

A crash inside the driver takes its io-sock instance down, but not the
system's main network stack, if the driver runs in its own instance.
QNX's process launcher and monitor, `plms`, can start that instance and
start it again when it dies. A new io-sock instance has no addresses, so
the component sets the address after each start:

```
component "t1s_sock" {
    task "main" {
        command = "/system/bin/io-sock"
        args = "-o prefix=/t1s,config=/path/to/lan865x.conf -d /path/to/devs-lan865x.so"
        exec()
    }
    task "addr" {
        command = "/system/bin/ifconfig"
        args = "lan865x0 192.0.2.1/24 up"
        env = ["SOCK=/t1s"]
        waitfor_pathname("/t1s/dev/socket", 100, 5000)
        exec_expect_exit(0, 5000)
    }
    task "recovery" {
        repair = "RESTART"
        max_tries = 5
        wait_time = 500
    }
    start_sequence = ["main", "addr"]
}
```

```sh
plms -s t1s_sock /path/to/t1s.plms
```

Under plms, io-sock stays in the foreground, so plms watches the right
process. When the instance dies, plms starts it again and runs `addr`
again. Programs that had sockets in the old instance get errors on them
(`Bad file descriptor`) and must open new ones. `plms` and its library
`libplms.so.1` are part of the QNX SDP; copy them to the target if its
image does not have them.

## Running with a security policy

A QNX security policy gives a process a type, and its rules say what a
process of that type may do.
[config/secpol.txt.example](../config/secpol.txt.example) has the rules
for an io-sock instance `/t1s` that runs this driver, with the type
`io_sock_t1s_t` and a comment for each right. Put them in your own policy
and compile that with `secpolcompile`.

With the policy in force, the instance needs no root. Start it with its
type and as io-sock's own user, 33 on the Raspberry Pi image, with the
groups of the GPIO and SPI devices. Under `plms`:

```
        command = "/system/bin/io-sock"
        stype = "io_sock_t1s_t"
        user = "33:33"
        groups = [<gpio gid>, <spi gid>]
```

Without a policy `plms` ignores `stype`, and io-sock then has to start as
root.

Once the driver is loaded and the address is set, take away the rights
that the instance needed only to start:

```sh
SOCK=/t1s sysctl qnx.sec.transition=1
```

io-sock then changes to the type `io_sock_t1s_t__run`, which
`pidin -f an_` shows. The driver needs no right to the hardware, because
it reaches the chip through the SPI driver and `rpi_gpio`.

## Trying it without hardware

A driver built with `make SIM=1` contains the simulated LAN8650/1 that
the host tests use, with a second node on its simulated wire at
192.0.2.2 (MAC `02:00:00:00:00:02`) that answers ARP requests and ping.
Everything above the bus is the same driver code, so the interface, the
worker thread, loading and unloading can be tried on any target that
runs io-sock, with no 10BASE-T1S hardware and no SPI or GPIO access.

```sh
make SIM=1 RPI_GPIO_INC=<rpi-gpio>/resmgr/public
```

The module is `build/aarch64le-sim/devs-lan865x.so`. Use a configuration
file that selects the simulator:

```
hw.lan865x.backend="sim"
hw.lan865x.mac="02:00:00:00:00:01"
```

Then on the target:

```sh
io-sock -o prefix=/t1s,config=/path/to/sim.conf -d /path/to/devs-lan865x.so
SOCK=/t1s ifconfig lan865x0 192.0.2.1/24 up
SOCK=/t1s ping -c 5 192.0.2.2
```

The pings are answered, and `SOCK=/t1s netstat -in` shows the frames.
The simulator does not model timing, so it says nothing about how the
driver performs on the real chip. A `SIM=1` build still drives the real
chip with `hw.lan865x.backend="spi"`. Its fault switches, which make the
simulated chip reset itself or stop answering, are described in
[testing.md](testing.md).
