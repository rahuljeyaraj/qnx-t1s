/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * io-sock glue for the Microchip LAN8650/1 10BASE-T1S MAC-PHY.
 *
 * Loading the module finds the chip, configures it and creates one
 * Ethernet interface, lan865x0; unloading removes it. Settings are
 * io-sock tunables (hw.lan865x.*) from the file given to io-sock with
 * -o config=; config/lan865x.conf.example lists them.
 *
 * One worker thread owns the chip. It sleeps until IRQ_N falls, another
 * thread kicks it (a frame to send, an interface change), the 1-second
 * tick comes or detach stops it. Then it moves data chunks until the
 * chip has nothing more to say, and hands the received frames to the
 * stack after letting go of the lock.
 *
 * The interface state machine (lan865x_state.c) decides what happens when
 * the chip resets itself or stops answering; this file carries out what
 * it asks for (lan865x_event_locked()).
 *
 * Locking: sc_mtx covers the TC6 core, the chip layer and the state
 * below it; the worker and the ioctl paths take it and may hold it
 * across SPI transfers, which can block. sc_txq_mtx covers only the
 * transmit queue, so if_transmit never waits for SPI. Lock order:
 * sc_mtx, then sc_txq_mtx. Neither is held when calling into the stack
 * (if_input, if_link_state_change).
 *
 * Built with the io-sock (FreeBSD kernel) headers. QNX OS headers must not
 * be included here: the io-sock headers redefine malloc() and friends.
 * The QNX calls are in lan865x_qnx.c.
 *
 * The layers below are built with the QNX headers, and many QNX errno
 * values differ from io-sock's (EAGAIN is 11 in QNX and 35 in io-sock,
 * ETIMEDOUT 260 and 60). This file compares their errors only with
 * values both share (EINVAL, EIO, ENXIO, ENODEV, EBUSY), logs them as
 * the QNX numbers they are, and never passes them on to io-sock.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
/* An inline function in the SDP's sys/mbuf.h fails -Wsign-compare. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include <sys/mbuf.h>
#pragma GCC diagnostic pop
#include <sys/module.h>
/* Inline functions in the SDP's sys/mutex.h fail -Wunused-parameter. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include <sys/mutex.h>
#pragma GCC diagnostic pop
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>
#include <sys/time.h>

#include <machine/atomic.h>

#include <net/bpf.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/if_var.h>

#include <qnx/qnx_modload.h>

#include "lan865x.h"
#include "lan865x_qnx.h"
#include "lan865x_reg.h"
#include "lan865x_state.h"
#include "oa_tc6.h"
#include "version.h"
#ifdef LAN865X_SIM
#include "macphy_sim.h"
#include "peer.h"
#endif

/* Frames if_transmit may queue for the worker. */
#define LAN865X_TXQ_LEN 64
/* Frames the worker may collect for if_input in one pass. */
#define LAN865X_RXQ_LEN 256
/*
 * oa_tc6_service() calls per pass before the worker lets the ioctl paths
 * in; it kicks itself to carry on.
 */
#define LAN865X_SERVICE_MAX 32
/* The tick: link poll, retry of a failed configuration, lost edges. */
#define LAN865X_TICK_MS 1000
/* Error lines per second, at most. */
#define LAN865X_ERR_PPS 5
/* The fastest SPI clock the chip takes (data sheet 9.6.4, Table 9-9). */
#define LAN865X_SPI_HZ_MAX 25000000
/* 10BASE-T1S is not in <net/if_media.h>; this is the nearest word. */
#define LAN865X_MEDIA (IFM_ETHER | IFM_10_T | IFM_HDX)

/* io-sock refuses a driver without this symbol or with the wrong version. */
__exported struct _iosock_module_version iosock_module_version =
    IOSOCK_MODULE_VER_SYM_INIT;

/*
 * qnx.driver.<name> holds the io-sock API version the driver was built
 * for, as for every io-sock driver (QNX io-sock User's Guide, "Writing
 * Network Drivers for io-sock", "Driver versioning"). The driver's own
 * version is hw.lan865x.version.
 */
static int lan865x_iosock_version = IOSOCK_VERSION_CUR;
SYSCTL_INT(_qnx_driver, OID_AUTO, lan865x, CTLFLAG_RD, &lan865x_iosock_version,
    0, "io-sock API version");

static SYSCTL_NODE(_hw, OID_AUTO, lan865x, CTLFLAG_RD | CTLFLAG_MPSAFE, 0,
    "LAN865x 10BASE-T1S MAC-PHY driver");
SYSCTL_CONST_STRING(_hw_lan865x, OID_AUTO, version, CTLFLAG_RD, LAN865X_VERSION,
    "Driver version");

/*
 * The counters of the TC6 core and the chip layer, as hw.lan865x.stats.*.
 * The worker copies them here at the end of every pass, so reading them
 * never waits for SPI. They keep their last values after detach.
 */
static struct {
	struct oa_tc6_counters tc;
	struct lan865x_counters chip;
} lan865x_stats;

static SYSCTL_NODE(_hw_lan865x, OID_AUTO, stats, CTLFLAG_RD | CTLFLAG_MPSAFE, 0,
    "Protocol and chip counters");

#define LAN865X_STAT(part, name, descr)                           \
	SYSCTL_U32(_hw_lan865x_stats, OID_AUTO, name, CTLFLAG_RD, \
	    &lan865x_stats.part.name, 0, descr)

LAN865X_STAT(tc, bus_errors, "SPI transfers that failed");
LAN865X_STAT(tc, ctrl_hdr_bad, "Control headers the chip saw as damaged");
LAN865X_STAT(tc, ctrl_echo_err, "Control echoes that did not match");
LAN865X_STAT(tc, ctrl_prot_err, "Protected reads with a wrong complement");
LAN865X_STAT(tc, ftr_parity, "Data footers with a parity error");
LAN865X_STAT(tc, data_hdr_bad, "Data headers the chip saw as damaged");
LAN865X_STAT(tc, data_unsynced, "Data footers with SYNC clear");
LAN865X_STAT(tc, tx_frames, "Frames the chip took");
LAN865X_STAT(tc, tx_restarts, "Frames sent again from their start");
LAN865X_STAT(tc, tx_dropped, "Frames given up after restarts");
LAN865X_STAT(tc, rx_frames, "Frames received");
LAN865X_STAT(tc, rx_incomplete, "Frames lost before their end");
LAN865X_STAT(tc, rx_fd, "Frames the chip marked to drop");
LAN865X_STAT(tc, rx_len_err, "Frames too short or too long");
LAN865X_STAT(tc, rx_fcs_err, "Frames damaged on SPI (FCS)");
LAN865X_STAT(chip, txpe, "Transmit protocol errors");
LAN865X_STAT(chip, txboe, "Transmit buffer overflows");
LAN865X_STAT(chip, txbue, "Transmit buffer underflows");
LAN865X_STAT(chip, rxboe, "Receive buffer overflows");
LAN865X_STAT(chip, lofe, "Losses of framing on SPI");
LAN865X_STAT(chip, hdre, "Header errors the chip reported");
LAN865X_STAT(chip, cdpe, "Protected control data errors");
LAN865X_STAT(chip, txfcse, "Transmit FCS errors");
LAN865X_STAT(chip, resets, "Resets the chip reported");
LAN865X_STAT(chip, fatal, "Internal errors that needed a reset");
LAN865X_STAT(chip, uv18, "1.8 V under-voltage events");
LAN865X_STAT(chip, ecc, "Memory ECC errors");
LAN865X_STAT(chip, plca_cd, "Collision detection switched for PLCA");

/* Settings, one per hw.lan865x.<name> tunable. */
struct lan865x_conf {
	char spi[128];	/* io-spi device path */
	int spi_hz;	/* SPI clock */
	int irq_gpio;	/* GPIO number of IRQ_N */
	int reset_gpio; /* GPIO number of RESET_N */
	int cs_gpio;	/* GPIO number of CS_N, -1: the SPI controller's */
	uint8_t mac[ETHER_ADDR_LEN];
	int plca_id;	  /* 0 coordinator, 1..254 follower, 255 off */
	int plca_count;	  /* node count, coordinator only */
	int plca_to;	  /* transmit opportunity timer, 100 ns units */
	int plca_burst;	  /* extra frames per transmit opportunity */
	int plca_btmr;	  /* burst timer, 100 ns units */
	int protected_rw; /* protected control transactions */
	char backend[8];  /* "spi", or "sim" in a simulator build */
	int verbose;
};

/*
 * The PLCA values are the chip's reset values (LAN8650/1 data sheet
 * 11.5.59, 11.5.61, 11.5.62). The SPI clock leaves the host time to
 * sample MISO: the chip drives SDO up to 21 ns after a falling SCLK
 * edge (data sheet 9.6.4, Table 9-9) and the host samples it half a
 * period later, 25 ns at 20 MHz but only 20 ns at 25 MHz. The MAC
 * address is a locally administered one, because the chip has no
 * factory address.
 */
static const struct lan865x_conf lan865x_conf_default = {
	.spi = "/dev/io-spi/spi0/dev1",
	.spi_hz = 20000000,
	.irq_gpio = 6,
	.reset_gpio = 5,
	.cs_gpio = -1,
	.mac = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 },
	.plca_id = 255,
	.plca_count = 8,
	.plca_to = 32,
	.plca_burst = 0,
	.plca_btmr = 128,
	.protected_rw = 0,
	.backend = "spi",
	.verbose = 0,
};

struct lan865x_softc {
	if_t sc_ifp;
	struct lan865x_conf sc_conf;
	struct ifmedia sc_media;

	struct mtx sc_mtx;
	struct lan865x_qnx *sc_q;
	struct thread *sc_td; /* the worker */
	const struct oa_tc6_bus_ops *sc_bus;
	void *sc_bus_arg;
	struct oa_tc6 sc_tc;
	struct lan865x sc_chip;

	/* Under sc_mtx. */
	struct lan865x_sm sc_sm;
	bool sc_link;	   /* link state to report */
	bool sc_link_lost; /* the link went down since the last report */
	bool sc_promisc;   /* what the chip is set to */
	uint8_t sc_mac[ETHER_ADDR_LEN];
	int sc_if_flags;  /* interface flags at the last SIOCSIFFLAGS */
	size_t sc_tx_len; /* the frame in the core: bytes */
	bool sc_tx_mcast; /* and whether it is multicast */
	struct timeval sc_err_last;
	int sc_err_pps;
	/* Totals already added to the interface counters, and logged. */
	struct lan865x_if_errors sc_errs_seen;
	struct lan865x_counters sc_chip_seen;
	unsigned int sc_chip_logged; /* chip events logged at least once */
	uint8_t sc_txbuf[OA_TC6_TX_FRAME_MAX];

	/* Written by the worker only. */
	bool sc_link_reported;
	struct mbufq sc_rxq; /* frames for if_input */

	struct mtx sc_txq_mtx;
	struct mbufq sc_txq; /* under sc_txq_mtx */

#ifdef LAN865X_SIM
	/* The simulated chip and the node on its wire; NULL for SPI. */
	struct macphy_sim *sc_sim;
	struct sim_peer *sc_peer;
	/* Fault injection (hw.lan865x.sim.*), worker thread only. */
	unsigned int sc_sim_xfers; /* transfers since load */
	uint32_t sc_sim_rand;	   /* state of the bit-flip generator */
	bool sc_sim_muted;	   /* sim_fault_mute() is on */
	uint8_t sc_sim_frame[SIM_WIRE_MAX];
#endif
};

/* One chip per io-sock instance. */
static struct lan865x_softc *lan865x_sc;

static void lan865x_rx_frame(void *arg, const uint8_t *buf, size_t len);
static void lan865x_tx_done(void *arg, int error);

static const struct oa_tc6_frame_ops lan865x_frame_ops = {
	.rx_frame = lan865x_rx_frame,
	.tx_done = lan865x_tx_done,
};

/* Returns the value of hex digit c, or -1. */
static int
lan865x_hexval(char c)
{
	if (c >= '0' && c <= '9')
		return (c - '0');
	if (c >= 'a' && c <= 'f')
		return (c - 'a' + 10);
	if (c >= 'A' && c <= 'F')
		return (c - 'A' + 10);
	return (-1);
}

/* A MAC address the chip may use as its own: not zero, not a group. */
static bool
lan865x_mac_ok(const uint8_t mac[ETHER_ADDR_LEN])
{
	return (!ETHER_IS_MULTICAST(mac) && !ETHER_IS_ZERO(mac));
}

/*
 * Parses a MAC address written as six colon-separated pairs of hex digits.
 * Returns 0, or EINVAL if s has any other form or the address cannot be a
 * station address (all zero, or the multicast bit set).
 */
static int
lan865x_parse_mac(const char *s, uint8_t mac[ETHER_ADDR_LEN])
{
	int hi, i, lo;

	for (i = 0; i < ETHER_ADDR_LEN; i++) {
		if (i > 0 && *s++ != ':')
			return (EINVAL);
		hi = lan865x_hexval(s[0]);
		if (hi < 0)
			return (EINVAL);
		lo = lan865x_hexval(s[1]);
		if (lo < 0)
			return (EINVAL);
		mac[i] = (uint8_t)(hi << 4 | lo);
		s += 2;
	}
	if (*s != '\0')
		return (EINVAL);
	if (!lan865x_mac_ok(mac))
		return (EINVAL);
	return (0);
}

/* EINVAL with a log line unless min <= val <= max. */
static int
lan865x_check_range(const char *name, int val, int min, int max)
{
	if (val >= min && val <= max)
		return (0);
	printf("lan865x: hw.lan865x.%s=\"%d\" is out of range (%d to %d)\n",
	    name, val, min, max);
	return (EINVAL);
}

/*
 * Fills *conf from the hw.lan865x.* tunables, keeping the default for each
 * one that is not set. Called once at module load. Returns 0 or EINVAL.
 */
static int
lan865x_read_conf(struct lan865x_conf *conf)
{
	/* Longer than a valid address, so a long value fails to parse. */
	char mac[32];
	const uint8_t *m;
	int error;

	*conf = lan865x_conf_default;
	TUNABLE_STR_FETCH("hw.lan865x.spi", conf->spi, sizeof(conf->spi));
	TUNABLE_INT_FETCH("hw.lan865x.spi_hz", &conf->spi_hz);
	TUNABLE_INT_FETCH("hw.lan865x.irq_gpio", &conf->irq_gpio);
	TUNABLE_INT_FETCH("hw.lan865x.reset_gpio", &conf->reset_gpio);
	TUNABLE_INT_FETCH("hw.lan865x.cs_gpio", &conf->cs_gpio);
	TUNABLE_INT_FETCH("hw.lan865x.plca_id", &conf->plca_id);
	TUNABLE_INT_FETCH("hw.lan865x.plca_count", &conf->plca_count);
	TUNABLE_INT_FETCH("hw.lan865x.plca_to", &conf->plca_to);
	TUNABLE_INT_FETCH("hw.lan865x.plca_burst", &conf->plca_burst);
	TUNABLE_INT_FETCH("hw.lan865x.plca_btmr", &conf->plca_btmr);
	TUNABLE_INT_FETCH("hw.lan865x.protected", &conf->protected_rw);
	TUNABLE_STR_FETCH("hw.lan865x.backend", conf->backend,
	    sizeof(conf->backend));
	TUNABLE_INT_FETCH("hw.lan865x.verbose", &conf->verbose);

	/* The PLCA registers hold 8-bit fields (data sheet 11.5.59-62). */
	error = lan865x_check_range("spi_hz", conf->spi_hz, 1,
	    LAN865X_SPI_HZ_MAX);
	if (error == 0)
		error = lan865x_check_range("cs_gpio", conf->cs_gpio, -1,
		    INT_MAX);
	if (error == 0)
		error = lan865x_check_range("plca_id", conf->plca_id, 0, 255);
	if (error == 0)
		error = lan865x_check_range("plca_count", conf->plca_count, 0,
		    255);
	if (error == 0)
		error = lan865x_check_range("plca_to", conf->plca_to, 0, 255);
	if (error == 0)
		error = lan865x_check_range("plca_burst", conf->plca_burst, 0,
		    255);
	if (error == 0)
		error = lan865x_check_range("plca_btmr", conf->plca_btmr, 0,
		    255);
	if (error != 0)
		return (error);

	if (TUNABLE_STR_FETCH("hw.lan865x.mac", mac, sizeof(mac)) == 0) {
		m = conf->mac;
		printf("lan865x: hw.lan865x.mac not set, using "
		       "%02x:%02x:%02x:%02x:%02x:%02x\n",
		    m[0], m[1], m[2], m[3], m[4], m[5]);
		return (0);
	}
	if (lan865x_parse_mac(mac, conf->mac) != 0) {
		printf("lan865x: hw.lan865x.mac=\"%s\" is not a valid "
		       "unicast MAC address\n",
		    mac);
		return (EINVAL);
	}
	return (0);
}

static void
lan865x_print_conf(if_t ifp, const struct lan865x_conf *conf)
{
	if_printf(ifp,
	    "spi %s at %d Hz, irq_gpio %d, reset_gpio %d, cs_gpio %d\n",
	    conf->spi, conf->spi_hz, conf->irq_gpio, conf->reset_gpio,
	    conf->cs_gpio);
	if_printf(ifp,
	    "plca id %d count %d to %d burst %d btmr %d, protected %d, "
	    "backend %s\n",
	    conf->plca_id, conf->plca_count, conf->plca_to, conf->plca_burst,
	    conf->plca_btmr, conf->protected_rw, conf->backend);
}

/*
 * Whether an error line may be printed now: errors on a running bus can
 * repeat on every interrupt, and the log must stay readable.
 */
static bool
lan865x_err_ok(struct lan865x_softc *sc)
{
	return (ppsratecheck(&sc->sc_err_last, &sc->sc_err_pps,
		    LAN865X_ERR_PPS) != 0);
}

#ifdef LAN865X_SIM
/*
 * Fault switches for the simulated chip, set with sysctl -w while the
 * driver runs, since tunables are read only at load. The worker looks at
 * them on every pass, so a switch takes effect within one tick:
 *
 *   reset=1       the chip resets itself (TC6 7.6)
 *   mute=<s>      the chip stops answering for s ticks; counts down
 *   flip=<n>      one MISO bit flipped in one transfer out of n; 0 is off
 *   rx_burst=<n>  n full-size frames arrive from the wire at once
 *   irq_lose=<n>  the next n times IRQ_N is asserted, the worker misses it
 *
 * They live outside the softc so that a write never touches freed
 * memory, and are read with atomics because sysctl writes them from
 * another thread.
 */
static u_int lan865x_sim_reset;
static u_int lan865x_sim_mute;
static u_int lan865x_sim_flip;
static u_int lan865x_sim_rx_burst;
static u_int lan865x_sim_irq_lose;

static SYSCTL_NODE(_hw_lan865x, OID_AUTO, sim, CTLFLAG_RD | CTLFLAG_MPSAFE, 0,
    "Fault switches of the simulated chip");
SYSCTL_UINT(_hw_lan865x_sim, OID_AUTO, reset, CTLFLAG_RW, &lan865x_sim_reset, 0,
    "1: the chip resets itself");
SYSCTL_UINT(_hw_lan865x_sim, OID_AUTO, mute, CTLFLAG_RW, &lan865x_sim_mute, 0,
    "Ticks the chip does not answer for");
SYSCTL_UINT(_hw_lan865x_sim, OID_AUTO, flip, CTLFLAG_RW, &lan865x_sim_flip, 0,
    "One MISO bit flip in every n transfers, 0 off");
SYSCTL_UINT(_hw_lan865x_sim, OID_AUTO, rx_burst, CTLFLAG_RW,
    &lan865x_sim_rx_burst, 0, "Frames to arrive from the wire at once");
SYSCTL_UINT(_hw_lan865x_sim, OID_AUTO, irq_lose, CTLFLAG_RW,
    &lan865x_sim_irq_lose, 0, "Interrupts the worker misses");

/*
 * The simulated chip (make SIM=1, hw.lan865x.backend="sim"): the MAC-PHY
 * of sim/macphy_sim.c, with the node of sim/peer.c at 192.0.2.2 on its
 * wire, behind the same bus operations as the real chip. The peer's
 * replies go to the simulator after each transfer, never during one.
 */
static int
lan865x_sim_xfer(void *arg, const uint8_t *tx, uint8_t *rx, size_t len)
{
	struct lan865x_softc *sc = arg;
	u_int n;
	uint32_t r;
	int error;

	n = atomic_load_int(&lan865x_sim_flip);
	if (n > 0 && len > 0 && ++sc->sc_sim_xfers % n == 0) {
		sc->sc_sim_rand = sc->sc_sim_rand * 1103515245u + 12345u;
		r = sc->sc_sim_rand >> 8;
		sim_fault_miso_flip(sc->sc_sim, r % len,
		    (uint8_t)(1u << (sc->sc_sim_rand >> 4 & 7)));
	}
	error = sim_xfer(sc->sc_sim, tx, rx, len);
	sim_peer_run(sc->sc_peer);
	return (error);
}

/*
 * A frame for the burst: to our address, from the peer's, with the IEEE
 * 802 local experimental EtherType 0x88b5, which the stack drops.
 */
static size_t
lan865x_sim_burst_frame(struct lan865x_softc *sc)
{
	static const uint8_t src[ETHER_ADDR_LEN] = { 0x02, 0, 0, 0, 0, 0x02 };
	uint8_t *f = sc->sc_sim_frame;
	size_t i;

	memcpy(f, sc->sc_mac, ETHER_ADDR_LEN);
	memcpy(f + ETHER_ADDR_LEN, src, ETHER_ADDR_LEN);
	f[12] = 0x88;
	f[13] = 0xb5;
	for (i = ETHER_HDR_LEN; i < OA_TC6_TX_FRAME_MAX; i++)
		f[i] = (uint8_t)i;
	return (sim_wire_frame(f, OA_TC6_TX_FRAME_MAX, f));
}

/*
 * Applies the fault switches. tick is true on the tick, which counts the
 * mute down. sc_mtx held; worker thread.
 */
static void
lan865x_sim_faults_locked(struct lan865x_softc *sc, bool tick)
{
	if_t ifp = sc->sc_ifp;
	size_t len;
	u_int i, n;

	if (sc->sc_sim == NULL)
		return;
	if (atomic_readandclear_int(&lan865x_sim_reset) != 0) {
		if_printf(ifp, "simulator: the chip resets itself\n");
		sim_fault_reset(sc->sc_sim);
	}
	n = atomic_load_int(&lan865x_sim_mute);
	if (n > 0 && tick && sc->sc_sim_muted) {
		atomic_subtract_int(&lan865x_sim_mute, 1);
		n--;
	}
	if ((n > 0) != sc->sc_sim_muted) {
		sc->sc_sim_muted = n > 0;
		sim_fault_mute(sc->sc_sim, sc->sc_sim_muted);
		if_printf(ifp, "simulator: the chip %s\n",
		    sc->sc_sim_muted ? "stops answering" : "answers again");
	}
	n = atomic_readandclear_int(&lan865x_sim_rx_burst);
	if (n > 0) {
		if_printf(ifp, "simulator: %u frames from the wire\n", n);
		len = lan865x_sim_burst_frame(sc);
		for (i = 0; i < n; i++)
			sim_wire_rx(sc->sc_sim, sc->sc_sim_frame, len);
	}
}

static void
lan865x_sim_delay_us(void *arg, uint32_t us)
{
	struct lan865x_softc *sc = arg;

	sim_delay_us(sc->sc_sim, us);
}

static int
lan865x_sim_reset_pin(void *arg, bool assert)
{
	struct lan865x_softc *sc = arg;

	sim_reset_pin(sc->sc_sim, assert);
	return (0);
}

static const struct oa_tc6_bus_ops lan865x_sim_bus_ops = {
	.xfer = lan865x_sim_xfer,
	.delay_us = lan865x_sim_delay_us,
	.reset_pin = lan865x_sim_reset_pin,
};

static void
lan865x_sim_open(struct lan865x_softc *sc)
{
	sc->sc_sim = malloc(sizeof(*sc->sc_sim), M_DEVBUF, M_WAITOK);
	sc->sc_peer = malloc(sizeof(*sc->sc_peer), M_DEVBUF, M_WAITOK);
	sim_init(sc->sc_sim);
	sim_peer_init(sc->sc_peer, sc->sc_sim);
	sc->sc_sim_rand = 1;
	sc->sc_bus = &lan865x_sim_bus_ops;
	sc->sc_bus_arg = sc;
}
#endif

/*
 * Opens the bus the conf names and sets sc_bus and sc_bus_arg. Logs
 * what failed. Returns 0, EINVAL for a bad setting or ENXIO. Called at
 * attach; lan865x_qnx_destroy() and lan865x_backend_close() close it.
 */
static int
lan865x_backend_open(struct lan865x_softc *sc)
{
	struct lan865x_conf *conf = &sc->sc_conf;
	struct lan865x_qnx_spi_info info;
	int error;

	if (strcmp(conf->backend, "sim") == 0) {
#ifdef LAN865X_SIM
		lan865x_sim_open(sc);
		return (0);
#else
		printf("lan865x: hw.lan865x.backend=\"sim\" needs a driver "
		       "built with make SIM=1\n");
		return (EINVAL);
#endif
	}
	if (strcmp(conf->backend, "spi") != 0) {
		printf("lan865x: hw.lan865x.backend=\"%s\" is not spi or sim\n",
		    conf->backend);
		return (EINVAL);
	}

	memset(&info, 0, sizeof(info));
	error = lan865x_qnx_spi_open(sc->sc_q, conf->spi,
	    (uint32_t)conf->spi_hz, OA_TC6_XFER_MAX, &info);
	if (error == EIO) {
		printf("lan865x: %s did not take SPI mode 0 at %d Hz: mode "
		       "0x%x, clock %u Hz\n",
		    conf->spi, conf->spi_hz, (unsigned int)info.mode,
		    (unsigned int)info.current_clkrate);
		return (ENXIO);
	}
	if (error != 0) {
		printf("lan865x: cannot open %s: error %d\n", conf->spi, error);
		return (ENXIO);
	}
	error = lan865x_qnx_gpio_open(sc->sc_q, (unsigned int)conf->reset_gpio,
	    (unsigned int)conf->irq_gpio);
	if (error != 0) {
		printf("lan865x: cannot take GPIO %d (RESET_N) and GPIO %d "
		       "(IRQ_N) through rpi_gpio: error %d%s\n",
		    conf->reset_gpio, conf->irq_gpio, error,
		    error == EBUSY ? " (another client has the IRQ_N event)" :
				     "");
		return (ENXIO);
	}
	/* Before the chip reset: the pin may pulse low as it is taken. */
	if (conf->cs_gpio >= 0) {
		error = lan865x_qnx_cs_open(sc->sc_q,
		    (unsigned int)conf->cs_gpio);
		if (error != 0) {
			printf("lan865x: cannot take GPIO %d (CS_N) through "
			       "rpi_gpio: error %d\n",
			    conf->cs_gpio, error);
			return (ENXIO);
		}
	}
	sc->sc_bus = &lan865x_qnx_bus_ops;
	sc->sc_bus_arg = sc->sc_q;
	return (0);
}

/* Frees the simulated chip; lan865x_qnx_destroy() closes SPI and GPIO. */
static void
lan865x_backend_close(struct lan865x_softc *sc)
{
#ifdef LAN865X_SIM
	free(sc->sc_peer, M_DEVBUF);
	free(sc->sc_sim, M_DEVBUF);
	sc->sc_peer = NULL;
	sc->sc_sim = NULL;
#else
	(void)sc;
#endif
}

/*
 * Whether IRQ_N is asserted: the pin, or the simulated chip's model of
 * it. Worker thread.
 */
static int
lan865x_irq_asserted(struct lan865x_softc *sc, bool *asserted)
{
#ifdef LAN865X_SIM
	if (sc->sc_sim != NULL) {
		*asserted = sim_irq_asserted(sc->sc_sim);
		if (*asserted && atomic_load_int(&lan865x_sim_irq_lose) > 0) {
			atomic_subtract_int(&lan865x_sim_irq_lose, 1);
			*asserted = false;
		}
		return (0);
	}
#endif
	return (lan865x_qnx_irq_asserted(sc->sc_q, asserted));
}

/*
 * The first data chunk after configuring the chip: it reads a footer,
 * which releases IRQ_N (TC6 7.7), and the footer must show SYNC, or the
 * chip did not take the configuration (TC6 7.6). Returns 0 or ENXIO.
 * sc_mtx held, or attach before the worker exists.
 */
static int
lan865x_first_chunk(struct lan865x_softc *sc)
{
	struct oa_tc6_status st;
	bool reinit;
	int error;

	error = oa_tc6_service(&sc->sc_tc, 1, &st);
	if (error != 0 || !st.sync)
		return (ENXIO);
	if (st.exst) {
		error = lan865x_handle_exst(&sc->sc_chip, &reinit);
		if (error != 0 || reinit)
			return (ENXIO);
	}
	return (0);
}

/*
 * Resets, identifies and configures the chip at attach; the MAC stays
 * off. Logs what failed and returns ENXIO for any chip problem, so that
 * the load fails the same way whatever the reason.
 */
static int
lan865x_chip_start(struct lan865x_softc *sc)
{
	const struct lan865x_conf *conf = &sc->sc_conf;
	struct lan865x_cfg cfg;
	uint32_t devid;
	int error;

	memset(&cfg, 0, sizeof(cfg));
	memcpy(cfg.mac, conf->mac, sizeof(cfg.mac));
	cfg.promisc = false;
	cfg.protect = conf->protected_rw != 0;
	cfg.plca.id = (uint8_t)conf->plca_id;
	cfg.plca.count = (uint8_t)conf->plca_count;
	cfg.plca.burst = (uint8_t)conf->plca_burst;
	cfg.plca.btmr = (uint8_t)conf->plca_btmr;
	cfg.plca.totmr = (uint8_t)conf->plca_to;

	error = lan865x_attach(&sc->sc_chip, &sc->sc_tc, &cfg);
	devid = sc->sc_chip.devid;
	if (error == ENODEV) {
		printf("lan865x: no LAN8650/1 of silicon B0 or B1 on %s "
		       "(DEVID 0x%08x)\n",
		    conf->spi, (unsigned int)devid);
		return (ENXIO);
	}
	if (error == EINVAL) {
		printf("lan865x: the chip does not take these settings "
		       "(a PLCA coordinator needs plca_count > 0)\n");
		return (ENXIO);
	}
	if (error != 0) {
		printf("lan865x: no LAN8650/1 answering on %s: error %d\n",
		    conf->spi, error);
		return (ENXIO);
	}
	error = lan865x_first_chunk(sc);
	if (error != 0) {
		printf("lan865x: the chip on %s did not start after "
		       "configuration\n",
		    conf->spi);
		return (error);
	}
	memcpy(sc->sc_mac, conf->mac, sizeof(sc->sc_mac));
	sc->sc_promisc = false;
	return (0);
}

/*
 * Resets and configures the chip again, as at attach, and reads the first
 * footer. Logs a failure, except during the retries of RECOVERY unless
 * hw.lan865x.verbose is set. Returns 0 or the error. sc_mtx held.
 */
static int
lan865x_reconfigure_locked(struct lan865x_softc *sc)
{
	int error;

	error = lan865x_reinit(&sc->sc_chip);
	if (error == 0)
		error = lan865x_first_chunk(sc);
	if (error != 0 && (!sc->sc_sm.quiet || sc->sc_conf.verbose != 0) &&
	    lan865x_err_ok(sc))
		if_printf(sc->sc_ifp, "configuring the chip failed: error %d\n",
		    error);
	return (error);
}

/*
 * Whether a chip that stopped answering answers again. On SPI the mode
 * and clock are set again first, in case another io-spi client changed
 * them. Returns 0 or an error. sc_mtx held.
 */
static int
lan865x_probe_locked(struct lan865x_softc *sc)
{
	struct lan865x_qnx_spi_info info;
	int error;

	if (sc->sc_bus == &lan865x_qnx_bus_ops) {
		memset(&info, 0, sizeof(info));
		error = lan865x_qnx_spi_reconfig(sc->sc_q, &info);
		if (error != 0) {
			if (sc->sc_conf.verbose != 0 && lan865x_err_ok(sc))
				if_printf(sc->sc_ifp,
				    "%s did not take SPI mode 0 again: error "
				    "%d, mode 0x%x, clock %u Hz\n",
				    sc->sc_conf.spi, error,
				    (unsigned int)info.mode,
				    (unsigned int)info.current_clkrate);
			return (error);
		}
	}
	return (lan865x_probe(&sc->sc_chip));
}

/*
 * Drops the frame in the core and those waiting in the transmit queue,
 * counting them as errors if count is set. sc_mtx held.
 */
static void
lan865x_drop_frames_locked(struct lan865x_softc *sc, bool count)
{
	if_t ifp = sc->sc_ifp;
	int n;

	if (oa_tc6_data_reset(&sc->sc_tc) && count)
		if_inc_counter(ifp, IFCOUNTER_OERRORS, 1);
	mtx_lock(&sc->sc_txq_mtx);
	n = mbufq_len(&sc->sc_txq);
	mbufq_drain(&sc->sc_txq);
	mtx_unlock(&sc->sc_txq_mtx);
	if (count && n > 0)
		if_inc_counter(ifp, IFCOUNTER_OQDROPS, n);
}

/*
 * Starts the MAC with the interface's current address and promiscuous
 * flag. A new address set with ifconfig arrives here: the stack takes
 * the interface down and up again for it (if_setlladdr()). Returns 0 or
 * the chip layer's error. sc_mtx held.
 */
static int
lan865x_mac_on_locked(struct lan865x_softc *sc)
{
	if_t ifp = sc->sc_ifp;
	const uint8_t *ll;
	bool promisc;
	int error;

	ll = (const uint8_t *)if_getlladdr(ifp);
	if (memcmp(ll, sc->sc_mac, ETHER_ADDR_LEN) != 0) {
		if (!lan865x_mac_ok(ll)) {
			if_printf(ifp,
			    "not a unicast address; the chip keeps the old "
			    "one\n");
		} else {
			error = lan865x_set_mac(&sc->sc_chip, ll);
			if (error != 0)
				return (error);
			memcpy(sc->sc_mac, ll, ETHER_ADDR_LEN);
		}
	}
	promisc = (if_getflags(ifp) & IFF_PROMISC) != 0;
	if (promisc != sc->sc_promisc) {
		error = lan865x_set_promisc(&sc->sc_chip, promisc);
		if (error != 0)
			return (error);
		sc->sc_promisc = promisc;
	}
	return (lan865x_enable(&sc->sc_chip, true));
}

/* Reads the link state into sc_link. Returns 0 or an error. sc_mtx held. */
static int
lan865x_link_poll_locked(struct lan865x_softc *sc)
{
	bool up;
	int error;

	error = lan865x_link_up(&sc->sc_chip, &up);
	if (error != 0) {
		if (lan865x_err_ok(sc))
			if_printf(sc->sc_ifp,
			    "reading the link state failed: error %d\n", error);
		return (error);
	}
	sc->sc_link = up;
	return (0);
}

/*
 * Feeds ev to the state machine and carries out the actions it returns,
 * which may lead to further events (a probe, a configuration, a chip
 * call that failed). The worker reports the link and kicks follow.
 * sc_mtx held; worker thread, ioctl or if_init.
 */
static void
lan865x_event_locked(struct lan865x_softc *sc, enum lan865x_event ev)
{
	if_t ifp = sc->sc_ifp;
	enum lan865x_state from;
	unsigned int act;
	int error;

	for (;;) {
		from = sc->sc_sm.state;
		act = lan865x_sm_event(&sc->sc_sm, ev);
		if ((act & LAN865X_ACT_LOG) != 0)
			if_printf(ifp, "%s -> %s: %s\n",
			    lan865x_state_name(from),
			    lan865x_state_name(sc->sc_sm.state),
			    lan865x_event_text(ev));
		if ((act & LAN865X_ACT_LINK_DOWN) != 0) {
			sc->sc_link = false;
			sc->sc_link_lost = true;
		}
		if ((act & LAN865X_ACT_FLUSH) != 0)
			lan865x_drop_frames_locked(sc, false);
		if ((act & LAN865X_ACT_DROP) != 0)
			lan865x_drop_frames_locked(sc, true);
		if ((act & LAN865X_ACT_MAC_OFF) != 0) {
			error = lan865x_enable(&sc->sc_chip, false);
			if (error != 0) {
				if (lan865x_err_ok(sc))
					if_printf(ifp,
					    "stopping the MAC failed: error "
					    "%d\n",
					    error);
				ev = LAN865X_EV_XFER_FAIL;
				continue;
			}
		}
		if ((act & LAN865X_ACT_PROBE) != 0) {
			ev = lan865x_probe_locked(sc) == 0 ?
			    LAN865X_EV_PROBE_OK :
			    LAN865X_EV_PROBE_FAIL;
			continue;
		}
		if ((act & LAN865X_ACT_REINIT) != 0) {
			error = lan865x_reconfigure_locked(sc);
			ev = error == 0 ? LAN865X_EV_REINIT_OK :
					  LAN865X_EV_REINIT_FAIL;
			if (error == 0)
				(void)lan865x_qnx_kick(sc->sc_q);
			continue;
		}
		if ((act & LAN865X_ACT_MAC_ON) != 0) {
			error = lan865x_mac_on_locked(sc);
			if (error != 0) {
				if (lan865x_err_ok(sc))
					if_printf(ifp,
					    "starting the MAC failed: error "
					    "%d\n",
					    error);
				ev = LAN865X_EV_XFER_FAIL;
				continue;
			}
			(void)lan865x_qnx_kick(sc->sc_q);
		}
		if ((act & LAN865X_ACT_LINK_POLL) != 0 &&
		    lan865x_link_poll_locked(sc) != 0) {
			ev = LAN865X_EV_XFER_FAIL;
			continue;
		}
		return;
	}
}

/*
 * Moves the next frame of the transmit queue into the core, if the core
 * has room and the interface is UP. Frames the core cannot take are
 * dropped and counted. sc_mtx held; worker thread.
 */
static void
lan865x_tx_next_locked(struct lan865x_softc *sc)
{
	if_t ifp = sc->sc_ifp;
	struct mbuf *m;
	int len;

	if (oa_tc6_tx_pending(&sc->sc_tc) || sc->sc_sm.state != LAN865X_ST_UP)
		return;
	for (;;) {
		mtx_lock(&sc->sc_txq_mtx);
		m = mbufq_dequeue(&sc->sc_txq);
		mtx_unlock(&sc->sc_txq_mtx);
		if (m == NULL)
			return;
		len = m->m_pkthdr.len;
		if (len < OA_TC6_TX_FRAME_MIN || len > OA_TC6_TX_FRAME_MAX) {
			m_freem(m);
			if_inc_counter(ifp, IFCOUNTER_OERRORS, 1);
			continue;
		}
		ETHER_BPF_MTAP(ifp, m);
		m_copydata(m, 0, len, (caddr_t)sc->sc_txbuf);
		sc->sc_tx_mcast = (m->m_flags & (M_BCAST | M_MCAST)) != 0;
		m_freem(m);
		if (oa_tc6_tx_frame(&sc->sc_tc, sc->sc_txbuf, (size_t)len) !=
		    0) {
			if_inc_counter(ifp, IFCOUNTER_OERRORS, 1);
			continue;
		}
		sc->sc_tx_len = (size_t)len;
		return;
	}
}

/* The core is done with the frame: count it, start the next one. */
static void
lan865x_tx_done(void *arg, int error)
{
	struct lan865x_softc *sc = arg;
	if_t ifp = sc->sc_ifp;

	if (error != 0) {
		if_inc_counter(ifp, IFCOUNTER_OERRORS, 1);
	} else {
		if_inc_counter(ifp, IFCOUNTER_OPACKETS, 1);
		if_inc_counter(ifp, IFCOUNTER_OBYTES, (int64_t)sc->sc_tx_len);
		if (sc->sc_tx_mcast)
			if_inc_counter(ifp, IFCOUNTER_OMCASTS, 1);
	}
	lan865x_tx_next_locked(sc);
}

/*
 * A received frame: copied into an mbuf, with the IP header aligned, and
 * kept for if_input until the worker lets go of sc_mtx.
 */
static void
lan865x_rx_frame(void *arg, const uint8_t *buf, size_t len)
{
	struct lan865x_softc *sc = arg;
	if_t ifp = sc->sc_ifp;
	struct mbuf *m;

	m = m_devget(__DECONST(char *, buf), (int)len, ETHER_ALIGN, ifp, NULL);
	if (m == NULL) {
		if_inc_counter(ifp, IFCOUNTER_IQDROPS, 1);
		return;
	}
	if (mbufq_enqueue(&sc->sc_rxq, m) != 0) {
		m_freem(m);
		if_inc_counter(ifp, IFCOUNTER_IQDROPS, 1);
		return;
	}
	if_inc_counter(ifp, IFCOUNTER_IPACKETS, 1);
}

/* Adds the growth of a total since the last pass to an interface counter. */
static void
lan865x_add_counter(if_t ifp, ift_counter cnt, uint32_t now, uint32_t *seen)
{
	if (now != *seen)
		if_inc_counter(ifp, cnt, (int64_t)(uint32_t)(now - *seen));
	*seen = now;
}

/*
 * Copies the counters for the sysctls, adds the frames the core and the
 * chip lost since the last call to the interface counters, and logs the
 * chip's error events: the first of each kind always, later ones within
 * the error line budget. sc_mtx held.
 */
static void
lan865x_update_stats_locked(struct lan865x_softc *sc)
{
	struct oa_tc6_counters *t = &lan865x_stats.tc;
	struct lan865x_counters *c = &lan865x_stats.chip;
	if_t ifp = sc->sc_ifp;
	struct lan865x_if_errors e;
	unsigned int bit, i, ev;

	oa_tc6_get_counters(&sc->sc_tc, t);
	lan865x_get_counters(&sc->sc_chip, c);
	lan865x_if_errors(t, c, &e);
	lan865x_add_counter(ifp, IFCOUNTER_IERRORS, e.ierrors,
	    &sc->sc_errs_seen.ierrors);
	lan865x_add_counter(ifp, IFCOUNTER_IQDROPS, e.iqdrops,
	    &sc->sc_errs_seen.iqdrops);
	lan865x_add_counter(ifp, IFCOUNTER_OERRORS, e.oerrors,
	    &sc->sc_errs_seen.oerrors);

	ev = lan865x_chip_events(&sc->sc_chip_seen, c);
	for (i = 0; ev != 0 && i < LAN865X_CHIP_EVENTS; i++) {
		bit = 1u << i;
		if ((ev & bit) == 0)
			continue;
		if ((sc->sc_chip_logged & bit) == 0 || lan865x_err_ok(sc))
			if_printf(ifp, "chip reported %s (%u so far)\n",
			    lan865x_chip_event_text(i),
			    (unsigned int)lan865x_chip_event_count(c, i));
		sc->sc_chip_logged |= bit;
	}
	sc->sc_chip_seen = *c;
}

/*
 * Moves data chunks until the chip has nothing more: no interrupt, no
 * receive data, no frame that has credit to go (TC6 7.3, 7.7). Handles
 * the extended status, and reports to the state machine what the
 * transactions found: a chip that reset itself or asks for a reset (TC6
 * 7.6; data sheet 11.1.7), and transactions that got a good answer or
 * none. While the chip is being configured or does not answer, nothing
 * is transferred, and in RECOVERY the waiting frames are dropped.
 * sc_mtx held; worker thread.
 */
static void
lan865x_service_locked(struct lan865x_softc *sc)
{
	struct oa_tc6_status st;
	bool irq, reinit;
	int error, i;

	for (i = 0; i < LAN865X_SERVICE_MAX; i++) {
		if (!lan865x_sm_running(&sc->sc_sm)) {
			/* Frames would only go stale while the chip is out. */
			if (sc->sc_sm.state == LAN865X_ST_RECOVERY)
				lan865x_drop_frames_locked(sc, true);
			return;
		}
		lan865x_tx_next_locked(sc);
		error = oa_tc6_service(&sc->sc_tc, OA_TC6_MAX_BURST, &st);
		if (error == ENXIO) {
			lan865x_event_locked(sc, LAN865X_EV_CHIP_RESET);
			return;
		}
		if (error != 0) {
			if (lan865x_err_ok(sc))
				if_printf(sc->sc_ifp,
				    "data transfer failed: error %d\n", error);
			lan865x_event_locked(sc, LAN865X_EV_XFER_FAIL);
			return;
		}
		/*
		 * No good footer: the next call starts with one chunk for a
		 * fresh one, without waiting for an interrupt that the chip
		 * may not send for data the footer would have shown.
		 */
		if (!st.ftr_ok) {
			lan865x_event_locked(sc, LAN865X_EV_XFER_FAIL);
			continue;
		}
		lan865x_event_locked(sc, LAN865X_EV_XFER_OK);
		if (st.exst) {
			error = lan865x_handle_exst(&sc->sc_chip, &reinit);
			if (error != 0) {
				if (lan865x_err_ok(sc))
					if_printf(sc->sc_ifp,
					    "reading the chip status failed: "
					    "error %d\n",
					    error);
				lan865x_event_locked(sc, LAN865X_EV_XFER_FAIL);
				return;
			}
			if (reinit) {
				lan865x_event_locked(sc, LAN865X_EV_CHIP_RESET);
				return;
			}
		}
		error = lan865x_irq_asserted(sc, &irq);
		if (error != 0) {
			if (lan865x_err_ok(sc))
				if_printf(sc->sc_ifp,
				    "reading IRQ_N failed: error %d\n", error);
			irq = false;
		}
		if (!irq && st.rca == 0 &&
		    !(oa_tc6_tx_pending(&sc->sc_tc) && st.txc > 0))
			return;
	}
	/* Still busy: let the ioctl paths in, then carry on. */
	(void)lan865x_qnx_kick(sc->sc_q);
}

/*
 * The worker thread: waits for an event, services the chip under sc_mtx,
 * then reports the link and hands received frames to the stack without
 * the lock. Every event leads to at least one data chunk, so the tick
 * also finds data whose interrupt edge was missed. The tick polls the
 * link, or probes a chip that stopped answering. Runs until detach sends
 * LAN865X_QNX_EV_STOP.
 */
static void
lan865x_worker(void *arg)
{
	struct lan865x_softc *sc = arg;
	if_t ifp = sc->sc_ifp;
	enum lan865x_qnx_event ev;
	struct mbuf *m;
	bool link, lost;
	int error;

	for (;;) {
		error = lan865x_qnx_wait(sc->sc_q, 0, &ev);
		if (error != 0) {
			if (lan865x_err_ok(sc))
				if_printf(ifp,
				    "waiting for events failed: error %d\n",
				    error);
			pause("lan865x", hz);
			continue;
		}
		if (ev == LAN865X_QNX_EV_STOP)
			break;

		mtx_lock(&sc->sc_mtx);
#ifdef LAN865X_SIM
		lan865x_sim_faults_locked(sc, ev == LAN865X_QNX_EV_TICK);
#endif
		if (ev == LAN865X_QNX_EV_TICK)
			lan865x_event_locked(sc, LAN865X_EV_TICK);
		lan865x_service_locked(sc);
		lan865x_update_stats_locked(sc);
		link = sc->sc_link;
		lost = sc->sc_link_lost;
		sc->sc_link_lost = false;
		mtx_unlock(&sc->sc_mtx);

		/* Configured again within one pass: the link was still lost. */
		if (lost && sc->sc_link_reported) {
			sc->sc_link_reported = false;
			if_link_state_change(ifp, LINK_STATE_DOWN);
		}
		if (link != sc->sc_link_reported) {
			sc->sc_link_reported = link;
			if_link_state_change(ifp,
			    link ? LINK_STATE_UP : LINK_STATE_DOWN);
		}
		while ((m = mbufq_dequeue(&sc->sc_rxq)) != NULL)
			if_input(ifp, m);
	}

	/*
	 * Detach sleeps on our thread pointer with sc_mtx as interlock, and
	 * kthread_exit() wakes that channel (as in FreeBSD). Taking sc_mtx
	 * first makes sure detach is already asleep, so the wakeup cannot
	 * be missed, and after it this thread runs no code of the module.
	 */
	mtx_lock(&sc->sc_mtx);
	mtx_unlock(&sc->sc_mtx);
	kthread_exit();
}

/*
 * Sets the interface up: the MAC starts now if the chip answers, or once
 * it is configured again (REINIT, RECOVERY). Frames are queued from now
 * on. sc_mtx held; ioctl or if_init.
 */
static void
lan865x_init_locked(struct lan865x_softc *sc)
{
	if_t ifp = sc->sc_ifp;

	if ((if_getdrvflags(ifp) & IFF_DRV_RUNNING) != 0)
		return;
	if_setdrvflagbits(ifp, IFF_DRV_RUNNING, IFF_DRV_OACTIVE);
	lan865x_event_locked(sc, LAN865X_EV_IF_UP);
	if (sc->sc_conf.verbose != 0)
		if_printf(ifp, "up\n");
	(void)lan865x_qnx_kick(sc->sc_q);
}

/*
 * Sets the interface down: the MAC stops and every frame waiting to be
 * sent, in the queue or in the core, is dropped. sc_mtx held.
 */
static void
lan865x_stop_locked(struct lan865x_softc *sc)
{
	if_t ifp = sc->sc_ifp;

	if_setdrvflagbits(ifp, 0, IFF_DRV_RUNNING | IFF_DRV_OACTIVE);
	lan865x_event_locked(sc, LAN865X_EV_IF_DOWN);
	if (sc->sc_conf.verbose != 0)
		if_printf(ifp, "down\n");
	/* The worker reports the link going down. */
	(void)lan865x_qnx_kick(sc->sc_q);
}

/* if_init: called by io-sock when the interface is configured or set up. */
static void
lan865x_init(void *arg)
{
	struct lan865x_softc *sc = arg;

	mtx_lock(&sc->sc_mtx);
	lan865x_init_locked(sc);
	mtx_unlock(&sc->sc_mtx);
}

/*
 * if_transmit: called by io-sock with one frame, which this function owns
 * from then on. Queues it for the worker and wakes the worker; never
 * waits for SPI. ENOBUFS when the queue is full.
 */
static int
lan865x_transmit(if_t ifp, struct mbuf *m)
{
	struct lan865x_softc *sc = if_getsoftc(ifp);
	int error;

	if ((if_getdrvflags(ifp) & IFF_DRV_RUNNING) == 0) {
		m_freem(m);
		return (ENETDOWN);
	}
	mtx_lock(&sc->sc_txq_mtx);
	error = mbufq_enqueue(&sc->sc_txq, m);
	mtx_unlock(&sc->sc_txq_mtx);
	if (error != 0) {
		m_freem(m);
		if_inc_counter(ifp, IFCOUNTER_OQDROPS, 1);
		return (ENOBUFS);
	}
	(void)lan865x_qnx_kick(sc->sc_q);
	return (0);
}

/* if_qflush: drops the frames waiting to be sent. */
static void
lan865x_qflush(if_t ifp)
{
	struct lan865x_softc *sc = if_getsoftc(ifp);

	mtx_lock(&sc->sc_txq_mtx);
	mbufq_drain(&sc->sc_txq);
	mtx_unlock(&sc->sc_txq_mtx);
}

/* There is one medium only, and nothing to change. */
static int
lan865x_media_change(if_t ifp __unused)
{
	return (0);
}

static void
lan865x_media_status(if_t ifp, struct ifmediareq *ifmr)
{
	struct lan865x_softc *sc = if_getsoftc(ifp);

	ifmr->ifm_active = LAN865X_MEDIA;
	ifmr->ifm_status = IFM_AVALID;
	if (sc->sc_link_reported)
		ifmr->ifm_status |= IFM_ACTIVE;
}

/*
 * if_ioctl: called by io-sock for interface requests (ifconfig). The chip
 * calls run under sc_mtx, synchronously.
 */
static int
lan865x_ioctl(if_t ifp, u_long cmd, caddr_t data)
{
	struct lan865x_softc *sc = if_getsoftc(ifp);
	struct ifreq *ifr = (struct ifreq *)data;
	bool promisc;
	int error, flags;

	error = 0;
	switch (cmd) {
	case SIOCSIFFLAGS:
		mtx_lock(&sc->sc_mtx);
		flags = if_getflags(ifp);
		if ((flags & IFF_UP) == 0) {
			if ((if_getdrvflags(ifp) & IFF_DRV_RUNNING) != 0)
				lan865x_stop_locked(sc);
		} else if ((if_getdrvflags(ifp) & IFF_DRV_RUNNING) == 0) {
			lan865x_init_locked(sc);
		} else if (((flags ^ sc->sc_if_flags) & IFF_PROMISC) != 0 &&
		    lan865x_sm_running(&sc->sc_sm)) {
			/* Otherwise the MAC takes it when it starts again. */
			promisc = (flags & IFF_PROMISC) != 0;
			if (lan865x_set_promisc(&sc->sc_chip, promisc) == 0) {
				sc->sc_promisc = promisc;
			} else {
				error = EIO;
				lan865x_event_locked(sc, LAN865X_EV_XFER_FAIL);
			}
		}
		sc->sc_if_flags = flags;
		mtx_unlock(&sc->sc_mtx);
		break;
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		/* The chip takes every multicast frame (lan865x.c). */
		break;
	case SIOCSIFMTU:
		/* No frames longer than 1514 bytes (MAC_NCFGR.MAXFS off). */
		if (ifr->ifr_mtu < ETHERMIN || ifr->ifr_mtu > ETHERMTU)
			error = EINVAL;
		else
			if_setmtu(ifp, ifr->ifr_mtu);
		break;
	case SIOCGIFMEDIA:
	case SIOCSIFMEDIA:
		error = ifmedia_ioctl(ifp, ifr, &sc->sc_media, cmd);
		break;
	default:
		error = ether_ioctl(ifp, cmd, data);
		break;
	}
	return (error);
}

/* Model and silicon revision for the load message. */
static void
lan865x_print_chip(struct lan865x_softc *sc)
{
	const char *where;
	unsigned int model, rev;

	model = OA_TC6_GET(sc->sc_chip.devid, LAN865X_DEVID_MODEL);
	rev = OA_TC6_GET(sc->sc_chip.devid, LAN865X_DEVID_REV);
	where = sc->sc_conf.spi;
#ifdef LAN865X_SIM
	if (sc->sc_sim != NULL)
		where = "the simulator";
#endif
	if_printf(sc->sc_ifp, "LAN%04x silicon %s on %s, driver %s\n", model,
	    rev == LAN865X_DEVID_REV_B0 ? "B0" : "B1", where, LAN865X_VERSION);
}

/*
 * Finds and configures the chip, creates lan865x0 and starts the worker.
 * Called from the module handler at load. Any failure undoes what was
 * done and returns an errno, and io-sock goes on without the interface.
 */
static int
lan865x_load(void)
{
	struct lan865x_softc *sc;
	if_t ifp;
	int error;

	if (lan865x_sc != NULL)
		return (EEXIST);
	sc = malloc(sizeof(*sc), M_DEVBUF, M_WAITOK | M_ZERO);
	error = lan865x_read_conf(&sc->sc_conf);
	if (error != 0)
		goto out_free_sc;
	mtx_init(&sc->sc_mtx, "lan865x", NULL, MTX_DEF);
	mtx_init(&sc->sc_txq_mtx, "lan865x txq", NULL, MTX_DEF);
	mbufq_init(&sc->sc_txq, LAN865X_TXQ_LEN);
	mbufq_init(&sc->sc_rxq, LAN865X_RXQ_LEN);

	error = lan865x_qnx_create(&sc->sc_q);
	if (error != 0) {
		printf("lan865x: cannot create the event channel: error %d\n",
		    error);
		error = ENXIO;
		goto out_destroy_mtx;
	}
	error = lan865x_backend_open(sc);
	if (error != 0)
		goto out_destroy_q;
	error = oa_tc6_init(&sc->sc_tc, sc->sc_bus, sc->sc_bus_arg,
	    &lan865x_frame_ops, sc);
	if (error != 0)
		goto out_close_backend;

	/* The frame callbacks use the interface, from the first chunk on. */
	ifp = if_alloc(IFT_ETHER);
	sc->sc_ifp = ifp;
	if_setsoftc(ifp, sc);
	if_initname(ifp, "lan865x", 0);
	if_setflags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST);
	if_setinitfn(ifp, lan865x_init);
	if_settransmitfn(ifp, lan865x_transmit);
	if_setqflushfn(ifp, lan865x_qflush);
	if_setioctlfn(ifp, lan865x_ioctl);
	if_setbaudrate(ifp, IF_Mbps(10));
	ifmedia_init(&sc->sc_media, 0, lan865x_media_change,
	    lan865x_media_status);
	ifmedia_add(&sc->sc_media, LAN865X_MEDIA, 0, NULL);
	ifmedia_set(&sc->sc_media, LAN865X_MEDIA);

	error = lan865x_chip_start(sc);
	if (error != 0)
		goto out_free_ifp;
	lan865x_sm_init(&sc->sc_sm);
	(void)lan865x_sm_event(&sc->sc_sm, LAN865X_EV_ATTACHED);
	error = lan865x_qnx_tick_start(sc->sc_q, LAN865X_TICK_MS);
	if (error != 0) {
		printf("lan865x: cannot start the tick timer: error %d\n",
		    error);
		error = ENXIO;
		goto out_free_ifp;
	}
	error = kthread_add(lan865x_worker, sc, NULL, &sc->sc_td, 0, 0,
	    "lan865x0");
	if (error != 0) {
		printf("lan865x: cannot start the worker thread: error %d\n",
		    error);
		goto out_free_ifp;
	}
	ether_ifattach(ifp, sc->sc_mac);
	/* The link is down until the interface is up (lan865x_init_locked). */
	if_link_state_change(ifp, LINK_STATE_DOWN);

	lan865x_print_chip(sc);
	if (sc->sc_conf.verbose != 0)
		lan865x_print_conf(ifp, &sc->sc_conf);
	lan865x_sc = sc;
	return (0);

out_free_ifp:
	ifmedia_removeall(&sc->sc_media);
	if_free(ifp);
out_close_backend:
	lan865x_backend_close(sc);
out_destroy_q:
	lan865x_qnx_destroy(sc->sc_q);
out_destroy_mtx:
	mtx_destroy(&sc->sc_txq_mtx);
	mtx_destroy(&sc->sc_mtx);
out_free_sc:
	free(sc, M_DEVBUF);
	return (error);
}

/*
 * Stops the worker, removes lan865x0, turns the MAC off and releases the
 * bus. Called from the module handler at unload. Returns EBUSY, which
 * keeps the module loaded, if the worker cannot be stopped.
 */
static int
lan865x_unload(void)
{
	struct lan865x_softc *sc;
	if_t ifp;
	int error;

	sc = lan865x_sc;
	if (sc == NULL)
		return (0);
	ifp = sc->sc_ifp;

	/* The worker's last words are explained at its end. */
	mtx_lock(&sc->sc_mtx);
	error = lan865x_qnx_stop(sc->sc_q);
	if (error == 0)
		msleep(sc->sc_td, &sc->sc_mtx, 0, "lan865x", 0);
	mtx_unlock(&sc->sc_mtx);
	if (error != 0) {
		/* Freeing what the worker uses would crash io-sock. */
		if_printf(ifp,
		    "cannot stop the worker thread: error %d; "
		    "leaving the interface in place\n",
		    error);
		return (EBUSY);
	}
	lan865x_sc = NULL;

	ether_ifdetach(ifp);
	mtx_lock(&sc->sc_mtx);
	/* A chip that does not answer is left as it is. */
	error = 0;
	if (lan865x_sm_running(&sc->sc_sm))
		error = lan865x_enable(&sc->sc_chip, false);
	mtx_unlock(&sc->sc_mtx);
	if (error != 0)
		printf("lan865x: stopping the MAC failed: error %d\n", error);
	ifmedia_removeall(&sc->sc_media);
	if_free(ifp);
	lan865x_qnx_destroy(sc->sc_q);
	lan865x_backend_close(sc);
	mbufq_drain(&sc->sc_txq);
	mbufq_drain(&sc->sc_rxq);
	mtx_destroy(&sc->sc_txq_mtx);
	mtx_destroy(&sc->sc_mtx);
	free(sc, M_DEVBUF);
	return (0);
}

/* Module event handler, called by io-sock at load and unload. */
static int
lan865x_modevent(module_t mod __unused, int type, void *data __unused)
{
	switch (type) {
	case MOD_LOAD:
		return (lan865x_load());
	case MOD_UNLOAD:
		return (lan865x_unload());
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t lan865x_mod = {
	"lan865x",
	lan865x_modevent,
	NULL,
};

DECLARE_MODULE(lan865x, lan865x_mod, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_DEPEND(lan865x, ether, 1, 1, 1);

/*
 * io-sock requires every driver to declare a SYSUNINIT (QNX io-sock User's
 * Guide, "Driver versioning"). Teardown happens in MOD_UNLOAD, so this one
 * has nothing to do; SI_SUB_DUMMY keeps it from being scheduled at all.
 */
static void
lan865x_uninit(void *arg __unused)
{
}
SYSUNINIT(lan865x_uninit, SI_SUB_DUMMY, SI_ORDER_ANY, lan865x_uninit, NULL);
