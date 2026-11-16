# SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
# SPDX-License-Identifier: Apache-2.0
#
# Builds the io-sock driver devs-lan865x.so for QNX SDP 8.0 (aarch64le)
# with qcc, and runs the host unit tests. One plain Makefile, in the style
# of QNX's ure sample driver. See docs/build.md.
#
#   make          build build/aarch64le/devs-lan865x.so and the Pi check
#                 tool t1s-spi-check (needs the SDP environment,
#                 source <sdp>/qnxsdp-env.sh, and RPI_GPIO_INC)
#   make SIM=1    the same with the simulated MAC-PHY built in, in
#                 build/aarch64le-sim
#   make check    build and run the host tests (gcc, no SDP needed)
#   make clean    remove build/

NAME	= devs-lan865x.so

# Directory holding sys/rpi_gpio.h from QNX's rpi-gpio project
# (<checkout>/resmgr/public). Required: the header is not in the SDP and
# not in this repository.
RPI_GPIO_INC ?=
RPI_GPIO_URL = https://gitlab.com/qnx/projects/rpi-gpio
# 1 builds the simulated MAC-PHY and the node on its wire into the
# driver, for hw.lan865x.backend="sim". Its objects go to a directory of
# their own, because the glue is compiled differently.
SIM ?= 0
ifeq ($(SIM),0)
OUT	= build/aarch64le
SIM_SRCS =
else ifeq ($(SIM),1)
OUT	= build/aarch64le-sim
SIM_SRCS = sim/macphy_sim.c sim/peer.c
else
$(error SIM must be 0 or 1)
endif
TARGET	= $(OUT)/$(NAME)
TOOL	= $(OUT)/t1s-spi-check

QCC	= qcc -Vgcc_ntoaarch64le
NM	= ntoaarch64-nm

# Each source file is built with one of three flag sets:
#   DEVS  io-sock glue; io-sock (FreeBSD kernel) headers only
#   QNX   QNX platform code and tools; QNX OS headers only
#   PORT  portable C99; no OS headers, also built by the host tests
DEVS_SRCS = src/if_lan865x.c
QNX_SRCS = src/lan865x_qnx.c
PORT_SRCS = src/oa_tc6.c src/lan865x.c src/lan865x_an1760.c src/plca.c \
	    src/lan865x_state.c

# The io-sock driver flags, as set by the SDP's devs.mk and opt_global.mk.
DEVS_INC = $(QNX_TARGET)/usr/include/devs
DEVS_CFLAGS = \
	-D__FreeBSD__ -D_KERNEL -DHAVE_KERNEL_OPTION_HEADERS -D__EXT \
	-std=iso9899:1999 -fno-builtin-log -fno-strict-aliasing \
	-Wno-pointer-sign -Wno-unused-but-set-variable -Wpointer-arith \
	-Wmissing-prototypes -Wall -Werror -fwrapv \
	-DSMP -DEARLY_AP_STARTUP -DVIMAGE -DALTQ -DDEV_NETMAP \
	-D_STRINGS_H_INCLUDED -D_UNISTD_H_INCLUDED \
	-I$(DEVS_INC) -I$(DEVS_INC)/contrib/ck/include \
	-I$(DEVS_INC)/include_aarch64 -I$(DEVS_INC)/qnx \
	-I$(DEVS_INC)/qnx-gen -I$(DEVS_INC)/sys-nto \
	-Wextra $(if $(SIM_SRCS),-DLAN865X_SIM -Isim)
QNX_CFLAGS = -std=gnu11 -Wall -Wextra -Werror -I$(RPI_GPIO_INC)
PORT_CFLAGS = -std=c99 -Wall -Wextra -Werror

# Only iosock_module_version and the linker sets io-sock reads
# (__start_set_* / __stop_set_*) need to be visible outside the module.
COMMON_CFLAGS = -O2 -g -fPIC -fvisibility=hidden $(DEPFLAGS)
# Header dependencies. qcc ignores a bare -MMD, so pass it to the
# preprocessor directly, which also needs the object name (-MT).
DEPFLAGS = -Wp,-MMD,$(@:.o=.d),-MP,-MT,$@
LDFLAGS = -shared -Wl,-h$(NAME) -Wl,-Bsymbolic

DEVS_OBJS = $(DEVS_SRCS:src/%.c=$(OUT)/%.o)
QNX_OBJS = $(QNX_SRCS:src/%.c=$(OUT)/%.o)
PORT_OBJS = $(PORT_SRCS:src/%.c=$(OUT)/%.o)
SIM_OBJS = $(SIM_SRCS:sim/%.c=$(OUT)/%.o)
OBJS = $(DEVS_OBJS) $(QNX_OBJS) $(PORT_OBJS) $(SIM_OBJS)
# The tool links the platform layer and the core of the driver build.
TOOL_OBJS = $(OUT)/t1s-spi-check.o $(QNX_OBJS) $(PORT_OBJS)

.DEFAULT_GOAL = all
.PHONY: all check clean help
# qcc can leave a partial object behind when the compiler fails.
.DELETE_ON_ERROR:

# Goals that run qcc. check, clean and help work without the SDP.
QCC_GOALS = $(filter-out check clean help,$(or $(MAKECMDGOALS),all))

ifneq ($(QCC_GOALS),)
ifeq ($(QNX_TARGET),)
$(error QNX_TARGET is not set. Run "source <sdp>/qnxsdp-env.sh" first; see docs/build.md)
endif
ifeq ($(RPI_GPIO_INC),)
$(error RPI_GPIO_INC is not set. Clone $(RPI_GPIO_URL) and pass RPI_GPIO_INC=<checkout>/resmgr/public; see docs/build.md)
endif
ifeq ($(wildcard $(RPI_GPIO_INC)/sys/rpi_gpio.h),)
$(error $(RPI_GPIO_INC)/sys/rpi_gpio.h not found. RPI_GPIO_INC must name <checkout>/resmgr/public of $(RPI_GPIO_URL))
endif
endif

all: $(TARGET) $(TOOL)

$(TARGET): $(OBJS)
	$(QCC) $(LDFLAGS) -o $@ $(OBJS)
	@$(NM) -D --defined-only $@ | grep -qw iosock_module_version || \
	    { echo "$@: iosock_module_version is not exported" >&2; \
	      rm -f $@; exit 1; }

$(TOOL): $(TOOL_OBJS)
	$(QCC) -o $@ $(TOOL_OBJS)

$(DEVS_OBJS): $(OUT)/%.o: src/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(DEVS_CFLAGS) -c -o $@ $<

$(QNX_OBJS): $(OUT)/%.o: src/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(QNX_CFLAGS) -c -o $@ $<

$(OUT)/t1s-spi-check.o: tools/t1s-spi-check.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(QNX_CFLAGS) -Isrc -c -o $@ $<

$(PORT_OBJS): $(OUT)/%.o: src/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(PORT_CFLAGS) -c -o $@ $<

$(SIM_OBJS): $(OUT)/%.o: sim/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(PORT_CFLAGS) -c -o $@ $<

$(OUT):
	mkdir -p $@

check:
	$(MAKE) -C tests check

clean:
	rm -rf build

help:
	@echo "Targets:"
	@echo "  all    build $(TARGET) and $(TOOL)"
	@echo "         (default; needs the QNX SDP and RPI_GPIO_INC;"
	@echo "         SIM=1 adds the simulated MAC-PHY)"
	@echo "  check  build and run the host tests (needs gcc)"
	@echo "  clean  remove build/"

# Header dependencies from the last qcc build. Read only for qcc goals: on
# Windows they hold drive-letter paths that other hosts' make rejects.
ifneq ($(QCC_GOALS),)
-include $(OBJS:.o=.d) $(OUT)/t1s-spi-check.d
endif
