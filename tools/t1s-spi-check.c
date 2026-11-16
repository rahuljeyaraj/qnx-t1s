/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * t1s-spi-check: checks the SPI bus and the two GPIO pins the driver
 * uses, through the driver's own QNX platform layer, before and after
 * the MAC-PHY is wired. See docs/hardware-setup.md.
 *
 * Every check prints one "pass:" or "FAIL:" line. The exit status is 0
 * only if every check passed, 1 if one failed and 2 for a usage error.
 */

#include <errno.h>
#include <hw/io-spi.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lan865x_qnx.h"
#include "oa_tc6.h"
#include "version.h"

#define DEFAULT_DEV	  "/dev/io-spi/spi0/dev1"
#define DEFAULT_HZ	  15000000u
#define DEFAULT_RESET_PIN 5u
#define DEFAULT_IRQ_PIN	  6u

/* The loopback lengths: control and data transfer sizes, and a few more. */
static const size_t loop_lens[] = { 1, 4, 12, 68, 272, 1088, 4096 };
#define LOOP_MAX 4096

/* Falling edges the gpio check makes. */
#define GPIO_EDGES 10

/*
 * Longest wait for an event that should come at once, and how long to
 * watch for one that should not come at all. Generous, since they only
 * bound the wait.
 */
#define EVENT_WAIT_MS 100
#define QUIET_WAIT_MS 20

/* RESET_N must be low for at least 5 us (LAN8650/1 data sheet 9.6.3). */
#define RESET_PULSE_US 10
/*
 * The chip asserts IRQ_N when it is ready after a reset (data sheet
 * 4.1.2); neither TC6 nor the data sheet says how long that takes.
 */
#define RESET_WAIT_MS 50

/* LAN8650/1 device identification, MMS 10 (data sheet 11.6.6). */
#define DEVID		  OA_TC6_REGID(10, 0x0094)
#define DEVID_MODEL_MASK  0x000ffff0u
#define DEVID_MODEL_SHIFT 4
#define DEVID_REV_MASK	  0x0000000fu
#define DEVID_REV_SHIFT	  0

struct opts {
	const char *dev;
	uint32_t hz;
	unsigned int reset_pin;
	unsigned int irq_pin;
	size_t extra_len; /* one more loopback length, 0 for none */
};

static int failures;

static void check(bool ok, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void
check(bool ok, const char *fmt, ...)
{
	va_list ap;

	printf("%s: ", ok ? "pass" : "FAIL");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	if (!ok)
		failures++;
}

static void
print_spi_info(const char *what, const struct lan865x_qnx_spi_info *si)
{
	printf("%s: mode 0x%x (%u-bit, CPOL %u, CPHA %u, %s first), "
	       "clock %u Hz configured, %u Hz set\n",
	    what, si->mode, si->mode & SPI_MODE_WORD_WIDTH_MASK,
	    (si->mode & SPI_MODE_CPOL_1) != 0,
	    (si->mode & SPI_MODE_CPHA_1) != 0,
	    (si->mode & SPI_MODE_BODER_MSB) != 0 ? "MSB" : "LSB",
	    si->clock_rate, si->current_clkrate);
}

static struct lan865x_qnx *
create(void)
{
	struct lan865x_qnx *q;
	int error;

	error = lan865x_qnx_create(&q);
	if (error != 0) {
		fprintf(stderr, "t1s-spi-check: %s\n", strerror(error));
		exit(1);
	}
	return (q);
}

static bool
spi_open(struct lan865x_qnx *q, const struct opts *o, size_t max_len)
{
	struct lan865x_qnx_spi_info si;
	int error;

	memset(&si, 0, sizeof(si));
	error = lan865x_qnx_spi_open(q, o->dev, o->hz, max_len, &si);
	if (error == 0 || error == EIO)
		print_spi_info(o->dev, &si);
	check(error == 0, "open %s for mode 0, 8-bit, MSB first, %u Hz: %s",
	    o->dev, o->hz, error == 0 ? "ok" : strerror(error));
	return (error == 0);
}

static bool
gpio_open(struct lan865x_qnx *q, const struct opts *o)
{
	int error;

	error = lan865x_qnx_gpio_open(q, o->reset_pin, o->irq_pin);
	check(error == 0, "take GPIO%u (RESET_N) and GPIO%u (IRQ_N): %s",
	    o->reset_pin, o->irq_pin, error == 0 ? "ok" : strerror(error));
	return (error == 0);
}

/* Throws away events left from setting up the pins. */
static void
drain(struct lan865x_qnx *q)
{
	enum lan865x_qnx_event ev;

	while (lan865x_qnx_wait(q, QUIET_WAIT_MS, &ev) == 0)
		;
}

static int
cmd_info(const struct opts *o)
{
	struct lan865x_qnx_spi_info si;
	int error;

	error = lan865x_qnx_spi_query(o->dev, &si);
	if (error == 0)
		print_spi_info(o->dev, &si);
	check(error == 0, "read settings of %s: %s", o->dev,
	    error == 0 ? "ok" : strerror(error));
	return (0);
}

static int
cmd_mode(const struct opts *o)
{
	struct lan865x_qnx *q;

	q = create();
	(void)spi_open(q, o, 4);
	lan865x_qnx_destroy(q);
	return (0);
}

static uint32_t
xorshift32(uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return (*s);
}

enum pattern { PAT_ZERO, PAT_ONES, PAT_A5, PAT_COUNT, PAT_RANDOM, PAT_N };
static const char *const pat_names[PAT_N] = { "0x00", "0xff", "0xa5", "counter",
	"random" };

static void
fill(uint8_t *buf, size_t len, enum pattern pat)
{
	uint32_t seed = 0x2545f491u ^ (uint32_t)len;
	size_t i;

	for (i = 0; i < len; i++) {
		switch (pat) {
		case PAT_ZERO:
			buf[i] = 0x00;
			break;
		case PAT_ONES:
			buf[i] = 0xff;
			break;
		case PAT_A5:
			buf[i] = 0xa5;
			break;
		case PAT_COUNT:
			buf[i] = (uint8_t)i;
			break;
		default:
			buf[i] = (uint8_t)xorshift32(&seed);
			break;
		}
	}
}

static void
loop_one(struct lan865x_qnx *q, uint8_t *tx, uint8_t *rx, size_t len,
    enum pattern pat)
{
	size_t i;
	int error;

	fill(tx, len, pat);
	memset(rx, 0x5a, len);
	error = lan865x_qnx_bus_ops.xfer(q, tx, rx, len);
	if (error != 0) {
		check(false, "loopback %zu bytes %s: %s", len, pat_names[pat],
		    strerror(error));
		return;
	}
	for (i = 0; i < len && rx[i] == tx[i]; i++)
		;
	if (i == len)
		check(true, "loopback %zu bytes %s", len, pat_names[pat]);
	else
		check(false,
		    "loopback %zu bytes %s: byte %zu sent 0x%02x, "
		    "received 0x%02x",
		    len, pat_names[pat], i, tx[i], rx[i]);
}

static int
cmd_loopback(const struct opts *o)
{
	struct lan865x_qnx *q;
	size_t i, max;
	uint8_t *rx, *tx;
	int p;

	max = o->extra_len > LOOP_MAX ? o->extra_len : LOOP_MAX;
	tx = malloc(max);
	rx = malloc(max);
	if (tx == NULL || rx == NULL) {
		fprintf(stderr, "t1s-spi-check: out of memory\n");
		exit(1);
	}
	q = create();
	if (spi_open(q, o, max)) {
		for (i = 0; i < sizeof(loop_lens) / sizeof(loop_lens[0]); i++)
			for (p = 0; p < PAT_N; p++)
				loop_one(q, tx, rx, loop_lens[i],
				    (enum pattern)p);
		if (o->extra_len != 0)
			for (p = 0; p < PAT_N; p++)
				loop_one(q, tx, rx, o->extra_len,
				    (enum pattern)p);
	}
	lan865x_qnx_destroy(q);
	free(tx);
	free(rx);
	return (0);
}

static int
cmd_gpio(const struct opts *o)
{
	enum lan865x_qnx_event ev;
	struct lan865x_qnx *q;
	unsigned int edges, levels, spurious;
	bool low, high;
	int error, i;

	q = create();
	if (!gpio_open(q, o))
		goto out;
	drain(q);

	edges = levels = spurious = 0;
	for (i = 0; i < GPIO_EDGES; i++) {
		error = lan865x_qnx_bus_ops.reset_pin(q, true);
		if (error != 0)
			break;
		if (lan865x_qnx_wait(q, EVENT_WAIT_MS, &ev) == 0 &&
		    ev == LAN865X_QNX_EV_IRQ)
			edges++;
		if (lan865x_qnx_irq_asserted(q, &low) != 0)
			low = false;

		error = lan865x_qnx_bus_ops.reset_pin(q, false);
		if (error != 0)
			break;
		/* The event is for falling edges only. */
		if (lan865x_qnx_wait(q, QUIET_WAIT_MS, &ev) == 0)
			spurious++;
		if (lan865x_qnx_irq_asserted(q, &high) != 0)
			high = true;
		if (low && !high)
			levels++;
	}
	check(error == 0, "drive GPIO%u: %s", o->reset_pin,
	    error == 0 ? "ok" : strerror(error));
	check(edges == GPIO_EDGES, "GPIO%u falling edges seen: %u of %u",
	    o->irq_pin, edges, GPIO_EDGES);
	check(levels == GPIO_EDGES, "GPIO%u read low then high: %u of %u",
	    o->irq_pin, levels, GPIO_EDGES);
	check(spurious == 0, "events on rising edges: %u", spurious);
out:
	lan865x_qnx_destroy(q);
	return (0);
}

static void
expect_event(struct lan865x_qnx *q, enum lan865x_qnx_event want,
    const char *name)
{
	enum lan865x_qnx_event ev;
	int error;

	error = lan865x_qnx_wait(q, EVENT_WAIT_MS, &ev);
	check(error == 0 && ev == want, "%s event: %s", name,
	    error != 0	   ? strerror(error) :
		ev == want ? "ok" :
			     "wrong event");
}

static int
cmd_events(const struct opts *o)
{
	enum lan865x_qnx_event ev;
	struct lan865x_qnx *q;
	int error;

	(void)o;
	q = create();
	error = lan865x_qnx_wait(q, QUIET_WAIT_MS, &ev);
	check(error == ETIMEDOUT, "wait with nothing sent: %s",
	    error == 0 ? "got an event" : strerror(error));

	error = lan865x_qnx_kick(q);
	check(error == 0, "send kick: %s", error == 0 ? "ok" : strerror(error));
	expect_event(q, LAN865X_QNX_EV_KICK, "kick");
	error = lan865x_qnx_stop(q);
	check(error == 0, "send stop: %s", error == 0 ? "ok" : strerror(error));
	expect_event(q, LAN865X_QNX_EV_STOP, "stop");

	error = lan865x_qnx_tick_start(q, 10);
	check(error == 0, "start tick timer: %s",
	    error == 0 ? "ok" : strerror(error));
	expect_event(q, LAN865X_QNX_EV_TICK, "first tick");
	expect_event(q, LAN865X_QNX_EV_TICK, "second tick");
	lan865x_qnx_destroy(q);
	return (0);
}

static bool
read_reg(struct oa_tc6 *tc, uint32_t regid, const char *name, uint32_t *val)
{
	int error;

	error = oa_tc6_read(tc, regid, val);
	if (error != 0)
		check(false, "read %s: %s", name, strerror(error));
	return (error == 0);
}

static int
cmd_regs(const struct opts *o)
{
	struct lan865x_qnx *q;
	struct oa_tc6 *tc;
	uint32_t devid, idver, phyid, status0;
	int error;

	tc = malloc(sizeof(*tc));
	if (tc == NULL) {
		fprintf(stderr, "t1s-spi-check: out of memory\n");
		exit(1);
	}
	q = create();
	if (!gpio_open(q, o) || !spi_open(q, o, OA_TC6_CTRL_XFER_MAX))
		goto out;
	drain(q);

	error = lan865x_qnx_bus_ops.reset_pin(q, true);
	if (error == 0) {
		lan865x_qnx_bus_ops.delay_us(q, RESET_PULSE_US);
		error = lan865x_qnx_bus_ops.reset_pin(q, false);
	}
	check(error == 0, "pulse RESET_N: %s",
	    error == 0 ? "ok" : strerror(error));
	if (error != 0)
		goto out;
	expect_event(q, LAN865X_QNX_EV_IRQ, "IRQ_N after reset");

	(void)oa_tc6_init(tc, &lan865x_qnx_bus_ops, q, NULL, NULL);
	if (read_reg(tc, OA_TC6_IDVER, "IDVER", &idver))
		check(OA_TC6_GET(idver, OA_TC6_IDVER_MAJVER) == 1 &&
			OA_TC6_GET(idver, OA_TC6_IDVER_MINVER) == 1,
		    "IDVER 0x%08x: TC6 version %u.%u", idver,
		    OA_TC6_GET(idver, OA_TC6_IDVER_MAJVER),
		    OA_TC6_GET(idver, OA_TC6_IDVER_MINVER));
	if (read_reg(tc, OA_TC6_PHYID, "PHYID", &phyid))
		check(true, "PHYID 0x%08x", phyid);
	if (read_reg(tc, DEVID, "DEVID", &devid))
		check(OA_TC6_GET(devid, DEVID_MODEL) == 0x8650 ||
			OA_TC6_GET(devid, DEVID_MODEL) == 0x8651,
		    "DEVID 0x%08x: model 0x%04x, revision %u", devid,
		    OA_TC6_GET(devid, DEVID_MODEL),
		    OA_TC6_GET(devid, DEVID_REV));
	if (read_reg(tc, OA_TC6_STATUS0, "STATUS0", &status0))
		check((status0 & OA_TC6_STATUS0_RESETC) != 0,
		    "STATUS0 0x%08x: RESETC %s", status0,
		    (status0 & OA_TC6_STATUS0_RESETC) != 0 ? "set" : "clear");
out:
	lan865x_qnx_destroy(q);
	free(tc);
	return (0);
}

static const struct {
	const char *name;
	int (*fn)(const struct opts *);
	const char *help;
} cmds[] = {
	{ "info", cmd_info, "show the device's SPI settings, change nothing" },
	{ "mode", cmd_mode, "set mode 0, 8-bit, MSB first and read it back" },
	{ "loopback", cmd_loopback, "MOSI wired to MISO: data comes back" },
	{ "gpio", cmd_gpio, "RESET_N pin wired to IRQ_N pin: edges arrive" },
	{ "events", cmd_events, "kick, stop and tick events arrive" },
	{ "regs", cmd_regs, "MAC-PHY wired: reset it and read its IDs" },
};
#define NCMDS (sizeof(cmds) / sizeof(cmds[0]))

static _Noreturn void
usage(void)
{
	size_t i;

	fprintf(stderr,
	    "t1s-spi-check %s\n"
	    "usage: t1s-spi-check [-d device] [-f hz] [-r gpio] [-i gpio] "
	    "[-n bytes] command\n"
	    "  -d device  io-spi device (default " DEFAULT_DEV ")\n"
	    "  -f hz      SPI clock (default %u)\n"
	    "  -r gpio    RESET_N pin (default %u)\n"
	    "  -i gpio    IRQ_N pin (default %u)\n"
	    "  -n bytes   loopback also tests this length\n"
	    "commands:\n",
	    LAN865X_VERSION, DEFAULT_HZ, DEFAULT_RESET_PIN, DEFAULT_IRQ_PIN);
	for (i = 0; i < NCMDS; i++)
		fprintf(stderr, "  %-9s  %s\n", cmds[i].name, cmds[i].help);
	exit(2);
}

static unsigned long
number(const char *s, unsigned long max)
{
	unsigned long v;
	char *end;

	errno = 0;
	v = strtoul(s, &end, 0);
	if (errno != 0 || end == s || *end != '\0' || v > max)
		usage();
	return (v);
}

int
main(int argc, char **argv)
{
	struct opts o;
	size_t i;
	int c;

	o.dev = DEFAULT_DEV;
	o.hz = DEFAULT_HZ;
	o.reset_pin = DEFAULT_RESET_PIN;
	o.irq_pin = DEFAULT_IRQ_PIN;
	o.extra_len = 0;
	while ((c = getopt(argc, argv, "d:f:r:i:n:")) != -1) {
		switch (c) {
		case 'd':
			o.dev = optarg;
			break;
		case 'f':
			o.hz = (uint32_t)number(optarg, UINT32_MAX);
			break;
		case 'r':
			o.reset_pin = (unsigned int)number(optarg, UINT32_MAX);
			break;
		case 'i':
			o.irq_pin = (unsigned int)number(optarg, UINT32_MAX);
			break;
		case 'n':
			o.extra_len = number(optarg, UINT32_MAX);
			break;
		default:
			usage();
		}
	}
	if (optind != argc - 1)
		usage();

	setvbuf(stdout, NULL, _IOLBF, 0);
	for (i = 0; i < NCMDS; i++) {
		if (strcmp(argv[optind], cmds[i].name) == 0) {
			cmds[i].fn(&o);
			return (failures == 0 ? 0 : 1);
		}
	}
	usage();
}
