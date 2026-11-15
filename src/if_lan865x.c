/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * io-sock glue for the Microchip LAN8650/1 10BASE-T1S MAC-PHY.
 *
 * Loading the module creates one Ethernet interface, lan865x0; unloading
 * removes it. Settings are io-sock tunables (hw.lan865x.*) from the file
 * given to io-sock with -o config=; config/lan865x.conf.example lists them.
 *
 * This build has no chip access: the interface exists but never runs, and
 * any frame handed to it is dropped and counted as an output error.
 *
 * Built with the io-sock (FreeBSD kernel) headers. QNX OS headers must not
 * be included here: the io-sock headers redefine malloc() and friends.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
/* An inline function in the SDP's sys/mbuf.h fails -Wsign-compare. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include <sys/mbuf.h>
#pragma GCC diagnostic pop
#include <sys/module.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>

#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_types.h>
#include <net/if_var.h>

#include <qnx/qnx_modload.h>

#include "version.h"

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

/* Settings, one per hw.lan865x.<name> tunable. */
struct lan865x_conf {
	char spi[128];	/* io-spi device path */
	int spi_hz;	/* SPI clock */
	int irq_gpio;	/* GPIO number of IRQ_N */
	int reset_gpio; /* GPIO number of RESET_N */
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
 * 11.5.59, 11.5.61, 11.5.62). 15 MHz is the lowest SPI clock every TC6
 * MAC-PHY must support (TC6 6.2). The MAC address is a locally
 * administered one, because the chip has no factory address.
 */
static const struct lan865x_conf lan865x_conf_default = {
	.spi = "/dev/io-spi/spi0/dev1",
	.spi_hz = 15000000,
	.irq_gpio = 6,
	.reset_gpio = 5,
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
};

/* One chip per io-sock instance. */
static struct lan865x_softc *lan865x_sc;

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
	if (ETHER_IS_MULTICAST(mac) || ETHER_IS_ZERO(mac))
		return (EINVAL);
	return (0);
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

	*conf = lan865x_conf_default;
	TUNABLE_STR_FETCH("hw.lan865x.spi", conf->spi, sizeof(conf->spi));
	TUNABLE_INT_FETCH("hw.lan865x.spi_hz", &conf->spi_hz);
	TUNABLE_INT_FETCH("hw.lan865x.irq_gpio", &conf->irq_gpio);
	TUNABLE_INT_FETCH("hw.lan865x.reset_gpio", &conf->reset_gpio);
	TUNABLE_INT_FETCH("hw.lan865x.plca_id", &conf->plca_id);
	TUNABLE_INT_FETCH("hw.lan865x.plca_count", &conf->plca_count);
	TUNABLE_INT_FETCH("hw.lan865x.plca_to", &conf->plca_to);
	TUNABLE_INT_FETCH("hw.lan865x.plca_burst", &conf->plca_burst);
	TUNABLE_INT_FETCH("hw.lan865x.plca_btmr", &conf->plca_btmr);
	TUNABLE_INT_FETCH("hw.lan865x.protected", &conf->protected_rw);
	TUNABLE_STR_FETCH("hw.lan865x.backend", conf->backend,
	    sizeof(conf->backend));
	TUNABLE_INT_FETCH("hw.lan865x.verbose", &conf->verbose);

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
	if_printf(ifp, "spi %s at %d Hz, irq_gpio %d, reset_gpio %d\n",
	    conf->spi, conf->spi_hz, conf->irq_gpio, conf->reset_gpio);
	if_printf(ifp,
	    "plca id %d count %d to %d burst %d btmr %d, protected %d, "
	    "backend %s\n",
	    conf->plca_id, conf->plca_count, conf->plca_to, conf->plca_burst,
	    conf->plca_btmr, conf->protected_rw, conf->backend);
}

/* if_init: called by io-sock when the interface is configured or set up. */
static void
lan865x_init(void *arg __unused)
{
	/* Without chip access there is nothing to start. */
}

/*
 * if_transmit: called by io-sock with one frame, which this function owns
 * from then on. Only reachable if something bypasses the stack's "not
 * running" check, since lan865x_init never sets IFF_DRV_RUNNING.
 */
static int
lan865x_transmit(if_t ifp, struct mbuf *m)
{
	m_freem(m);
	if_inc_counter(ifp, IFCOUNTER_OERRORS, 1);
	return (ENXIO);
}

/* if_qflush: the driver keeps no queue of its own. */
static void
lan865x_qflush(if_t ifp __unused)
{
}

/* if_ioctl: called by io-sock for interface requests (ifconfig). */
static int
lan865x_ioctl(if_t ifp, u_long cmd, caddr_t data)
{
	switch (cmd) {
	case SIOCSIFFLAGS:
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		/* No chip to program: accept the change. */
		return (0);
	default:
		return (ether_ioctl(ifp, cmd, data));
	}
}

/* Creates lan865x0. Called from the module handler at load. */
static int
lan865x_attach(void)
{
	struct lan865x_softc *sc;
	if_t ifp;
	int error;

	sc = malloc(sizeof(*sc), M_DEVBUF, M_WAITOK | M_ZERO);
	error = lan865x_read_conf(&sc->sc_conf);
	if (error != 0)
		goto out_free_sc;

	ifp = if_alloc(IFT_ETHER);
	sc->sc_ifp = ifp;
	if_setsoftc(ifp, sc);
	if_initname(ifp, "lan865x", 0);
	if_setflags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST);
	if_setinitfn(ifp, lan865x_init);
	if_settransmitfn(ifp, lan865x_transmit);
	if_setqflushfn(ifp, lan865x_qflush);
	if_setioctlfn(ifp, lan865x_ioctl);
	ether_ifattach(ifp, sc->sc_conf.mac);

	if_printf(ifp, "LAN865x driver %s\n", LAN865X_VERSION);
	if (sc->sc_conf.verbose != 0)
		lan865x_print_conf(ifp, &sc->sc_conf);
	lan865x_sc = sc;
	return (0);

out_free_sc:
	free(sc, M_DEVBUF);
	return (error);
}

/* Removes lan865x0. Called from the module handler at unload. */
static void
lan865x_detach(void)
{
	struct lan865x_softc *sc;

	sc = lan865x_sc;
	if (sc == NULL)
		return;
	lan865x_sc = NULL;
	ether_ifdetach(sc->sc_ifp);
	if_free(sc->sc_ifp);
	free(sc, M_DEVBUF);
}

/* Module event handler, called by io-sock at load and unload. */
static int
lan865x_modevent(module_t mod __unused, int type, void *data __unused)
{
	switch (type) {
	case MOD_LOAD:
		return (lan865x_attach());
	case MOD_UNLOAD:
		lan865x_detach();
		return (0);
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
