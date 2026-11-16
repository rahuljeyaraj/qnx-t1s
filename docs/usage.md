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
| `hw.lan865x.spi_hz` | `15000000` | SPI clock in Hz, at most 25 MHz |
| `hw.lan865x.irq_gpio` | `6` | GPIO number of the chip's IRQ_N pin |
| `hw.lan865x.reset_gpio` | `5` | GPIO number of the chip's RESET_N pin |
| `hw.lan865x.mac` | `02:00:00:00:00:01` | MAC address of `lan865x0`; the chip has none of its own, so give every node its own |
| `hw.lan865x.plca_id` | `255` | PLCA node ID: `0` coordinator, `1` to `254` follower, `255` PLCA off (CSMA/CD) |
| `hw.lan865x.plca_count` | `8` | PLCA node count, used by the coordinator only |
| `hw.lan865x.plca_to` | `32` | PLCA transmit opportunity timer, in bit times; the same on every node |
| `hw.lan865x.plca_burst` | `0` | Extra frames a node may send in one transmit opportunity |
| `hw.lan865x.plca_btmr` | `128` | PLCA burst timer, in bit times |
| `hw.lan865x.protected` | `0` | `1`: protected register access (each word followed by its complement) |
| `hw.lan865x.backend` | `spi` | `spi`: the chip on SPI; `sim`: the simulated chip, in a `make SIM=1` build only |
| `hw.lan865x.verbose` | `0` | `1`: log the settings at load, and the interface going up and down |

The driver also uses QNX's rpi_gpio resource manager for the two pins, so
`rpi_gpio` must be running (it is on the Raspberry Pi 4 QNX image).

## Loading the driver

Start a separate io-sock instance for the driver, so the system's main
network stack is not affected while you try it:

```sh
io-sock -o prefix=/alt,config=/path/to/lan865x.conf -d /path/to/devs-lan865x.so
```

io-sock goes to the background by itself. Tools reach the instance by
its prefix, through the `SOCK` environment variable:

```sh
SOCK=/alt ifconfig lan865x0 192.0.2.1/24 up
SOCK=/alt ping 192.0.2.2
SOCK=/alt netstat -in
```

To load the driver into an io-sock instance that is already running:

```sh
mount -T io-sock -o prefix=/alt /path/to/devs-lan865x.so
```

To unload it, which removes `lan865x0` and turns the chip's MAC off:

```sh
umount /alt/dev/io-sock/devs-lan865x.so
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
and frames lost (`Ierrs`, `Oerrs`, drops). The counters of the TC6
protocol and of the chip's status registers are sysctls:

```sh
SOCK=/alt sysctl hw.lan865x.stats
SOCK=/alt sysctl hw.lan865x.version
```

`hw.lan865x.stats` covers SPI errors, damaged headers and footers,
frames restarted or given up, receive frames lost or dropped by the
chip, buffer overflows and underflows, chip resets and internal errors.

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
io-sock -o prefix=/alt,config=/path/to/sim.conf -d /path/to/devs-lan865x.so
SOCK=/alt ifconfig lan865x0 192.0.2.1/24 up
SOCK=/alt ping -c 5 192.0.2.2
```

The pings are answered, and `SOCK=/alt netstat -in` shows the frames.
The simulator does not model timing, so it says nothing about how the
driver performs on the real chip. A `SIM=1` build still drives the real
chip with `hw.lan865x.backend="spi"`.
