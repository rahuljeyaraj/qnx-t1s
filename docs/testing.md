<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Testing

Three levels, from the cheapest: host tests of the portable code, the
whole driver with the simulated chip inside io-sock, and the driver on
real hardware. Each check below has a pass condition; none measures
speed or timing.

## Host tests

The TC6 core, the chip layer, the interface state machine and the
simulator are plain C99 and build with any host compiler:

```sh
make check
make check CC=gcc CFLAGS="-Wall -Wextra -Werror -fsanitize=address,undefined -g"
```

The second line is what CI runs. Each test program prints TAP output
(`ok` or `not ok` per test, `#` lines explaining a failure) and exits
non-zero if any test failed.

| Program | What it tests |
|---|---|
| `test_hdr` | Header and footer encoding and parity (TC6 7.3, 7.4, 8.5) |
| `test_sim` | The simulated LAN8650/1 itself, against the TC6 specification and the data sheet |
| `test_ctrl` | Register access: control transactions, protected mode, resets, the probe of a silent chip |
| `test_data` | Data transactions: chunking, credits, reassembly, damaged footers and frames, resets mid-frame |
| `test_two_nodes` | Two cores exchanging frames over two linked simulators, with bit errors on SPI |
| `test_chip` | The chip layer's register writes, one by one, against the AN1760 tables |
| `test_peer` | The simulated ARP and ping responder |
| `test_recovery` | Every transition of the interface state machine, the error counters, and recovery from a reset and from a silent chip against the simulator |

Pass: every line is `ok`, and with the sanitizers no `runtime error` or
`AddressSanitizer` report.

## The driver with the simulated chip

`make SIM=1` builds a driver that contains the simulated chip and a
second node at 192.0.2.2 that answers ARP and ping
([usage.md](usage.md#trying-it-without-hardware)). It runs inside a
real io-sock instance, with the real worker thread, interface and
recovery code, and needs no SPI or GPIO.

Start it in its own instance, so the system's network stack is not
affected:

```sh
io-sock -o prefix=/t1s,config=/path/to/sim.conf -d /path/to/devs-lan865x.so
SOCK=/t1s ifconfig lan865x0 192.0.2.1/24 up
SOCK=/t1s ping -c 5 192.0.2.2
```

### Fault switches

The simulated chip can be made to misbehave while the driver runs.
The switches are sysctls of the `SIM=1` build only; the driver looks at
them once a second at the latest.

| Switch | Effect |
|---|---|
| `hw.lan865x.sim.reset=1` | The chip resets itself: it loses its configuration (TC6 7.6) |
| `hw.lan865x.sim.mute=<n>` | The chip stops answering for `n` seconds (MISO stays high); the value counts down |
| `hw.lan865x.sim.flip=<n>` | One bit on MISO is flipped in one SPI transfer out of `n`; `0` turns it off |
| `hw.lan865x.sim.rx_burst=<n>` | `n` full-size frames arrive from the wire at once, more than the chip's receive buffer holds |
| `hw.lan865x.sim.irq_lose=<n>` | The next `n` times the chip asserts IRQ_N, the driver misses it |

Set them with `SOCK=/t1s sysctl -w hw.lan865x.sim.reset=1`. The driver
logs each fault it applies (`simulator: ...`), and its own reaction;
read them with `slog2info`.

### Checks

Run a ping during each one (`SOCK=/t1s ping -c 20 192.0.2.2`).

| Check | Pass |
|---|---|
| `reset=1` | The log shows `UP -> REINIT` and `REINIT -> UP`; the link goes down and up; all or nearly all pings are answered |
| `mute=10` | `UP -> RECOVERY` in the log; `ifconfig lan865x0` shows `no carrier` meanwhile; afterwards `REINIT -> UP` without anything done by hand, `status: active`, and pings answered again. Pings sent meanwhile are lost, none answered late |
| `flip=10` with `ping -s 1000` | Every reply that arrives is valid (ping reports no wrong data); `Ierrs` and `hw.lan865x.stats.rx_fcs_err` or `ftr_parity` grow; the link stays up |
| `rx_burst=10` | `chip reported a receive buffer overflow` in the log; `Idrop` and `hw.lan865x.stats.rxboe` grow; pings still answered |
| `irq_lose=1` | Every ping is answered; one reply is late, picked up by the driver's one-second tick |
| Unload during traffic: `umount /t1s/dev/io-sock/devs-lan865x.so` during `ping -i 0.002`, with switches on | `umount` returns 0 and io-sock keeps running; `mount -T io-sock -o prefix=/t1s <path>` loads it again and pings work. Repeat a few times |
| Kill during traffic: `kill <pid>` of the `/t1s` instance | The instance ends; the system's io-sock, its interfaces and remote logins are unaffected |
| Restart under plms ([usage.md](usage.md#running-under-plms)): `kill -SEGV <pid>` of the `/t1s` instance during a ping | plms starts a new instance with a new pid, `lan865x0` has its address again, and a new ping is answered. The system's network stack is unaffected throughout |

Find the instance's pid as root with `pidin -f an`; io-sock started
from a shell goes to the background, so `$!` is not its pid.

## On hardware

[hardware-setup.md](hardware-setup.md) checks the SPI bus and the two
pins with jumper wires before the chip is connected, and reads the
chip's identification registers once it is. With the chip on the bus,
load the normal build (`make`, `hw.lan865x.backend="spi"`) as in
[usage.md](usage.md).

| Check | Pass |
|---|---|
| Load | The log names the chip and its silicon revision |
| Load with nothing on SPI | The load fails with a log line naming the device; io-sock keeps running |
| Ping another node on the bus, with PLCA off, and with PLCA on with the driver once as the coordinator (`hw.lan865x.plca_id="0"`) and once as a follower | Replies arrive; `netstat -in` shows no errors |
| With the driver as the coordinator, stop its io-sock instance and hold the chip in reset (as root, `echo off > /dev/gpio/5`), then release it (`echo on > /dev/gpio/5`) and load the driver again | While the chip is held, the other nodes see no BEACONs; once the driver runs again, they see BEACONs and answer pings |
| Receive a long TCP stream: a second node sends tens of MiB to `nc -l` in the driver's instance | The data arrives intact (the same SHA-256 on both ends) and `hw.lan865x.stats.rxboe` stays 0 |
| Reset the chip during a ping (`ping -i 0.5`): as root, `echo off > /dev/gpio/5; echo on > /dev/gpio/5` pulses RESET_N | The log shows `UP -> REINIT` and `REINIT -> UP` without anything done by hand, and pings go on being answered |
| Disconnect one bus wire at the Click for a few seconds during a ping, then connect it again | The link goes down and comes back up by itself (with PLCA on, once the coordinator is heard again); pings sent meanwhile are lost, the ones after are answered |
