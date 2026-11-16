<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Building

The driver is an io-sock module, `devs-lan865x.so`, built with `qcc` from
your own QNX Software Development Platform (SDP) 8.0 installation. This
repository contains no SDP files.

## What you need

- QNX SDP 8.0 with its io-sock headers (`target/qnx/usr/include/devs`).
- A checkout of QNX's [rpi-gpio](https://gitlab.com/qnx/projects/rpi-gpio)
  project, for its header `sys/rpi_gpio.h`. It is not part of the SDP
  and not included here.
- A shell to run the SDP's environment script and `make`: Git Bash on
  Windows, or a shell on Linux.
- For the host tests only: gcc and GNU make on Linux, or in WSL on
  Windows. The host tests need no SDP.

Keep the SDP and the checkout in paths without spaces.

## Build the driver

```sh
git clone https://gitlab.com/qnx/projects/rpi-gpio.git <rpi-gpio>
source <sdp>/qnxsdp-env.sh
make RPI_GPIO_INC=<rpi-gpio>/resmgr/public
```

`qnxsdp-env.sh` sets `QNX_HOST` and `QNX_TARGET` and puts `qcc` and the
SDP's `make` on the `PATH`. `RPI_GPIO_INC` names the directory that holds
`sys/rpi_gpio.h`. Without either, `make` stops and says what is missing.

The result is `build/aarch64le/devs-lan865x.so`, and the check tool
`build/aarch64le/t1s-spi-check` for the Pi (see
[hardware-setup.md](hardware-setup.md)). `make clean` removes `build/`.

`make SIM=1 RPI_GPIO_INC=...` builds the same driver with a simulated
LAN8650/1 built in, in `build/aarch64le-sim/`, to try the driver without
hardware (see [usage.md](usage.md)).

## Run the host tests

The protocol code is plain C99 and is tested on the build machine,
against a simulated LAN8650/1 (`sim/`), so the tests need no hardware:

```sh
make check
```

On Windows, run it in WSL:

```sh
wsl make -C /mnt/c/<path>/qnx-t1s check
```

CI runs the same tests with sanitizers:

```sh
make -C tests check CC=gcc CFLAGS="-Wall -Wextra -Werror -fsanitize=address,undefined -g"
```

## Try the module

Copy `devs-lan865x.so` and a configuration file to the target and load
it into a separate io-sock instance; [usage.md](usage.md) describes the
settings, loading and unloading, and the simulator build.
