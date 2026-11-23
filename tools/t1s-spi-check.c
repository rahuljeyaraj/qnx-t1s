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

#include <sys/neutrino.h>
#include <sys/syspage.h>

#include <errno.h>
#include <hw/io-spi.h>
#include <limits.h>
#include <pthread.h>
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
#define DEFAULT_CS_PIN	  (-1)

/*
 * The loopback lengths: control and data transfer sizes, and a few more.
 * With 32-bit words every length is a multiple of 4.
 */
static const size_t loop_lens[] = { 4, 12, 68, 272, 1088, 4096 };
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

/*
 * The timing command: data transfers of these many empty chunks (one
 * chunk, a burst, one full-size frame, two frames), and how often each
 * step is repeated.
 */
static const unsigned int timing_chunks[] = { 1, 4, 16, 24, 32, 48 };
#define TIMING_CHUNKS_MAX 48
#define TIMING_RUNS	  200
#define TIMING_WAKES	  50

/*
 * The stress command: by default this many transfers of this many chunks,
 * about as many chunk headers as a large file received over TCP takes.
 */
#define STRESS_XFERS	  50000
#define STRESS_CHUNKS	  24
#define STRESS_CHUNKS_MAX 48

/*
 * The data headers stress sends. Payload bytes of chunks without DV are
 * ignored by the chip (TC6 7.3.6), so with empty and seq the payload can
 * be anything.
 */
enum stress_hdr {
	HDR_EMPTY, /* no frame data, SEQ 0, as the driver sends when idle */
	HDR_SEQ,   /* no frame data, SEQ 1 */
	HDR_FRAME, /* frames of 1518 bytes, as the driver sends them */
	HDR_N
};
static const char *const hdr_names[HDR_N] = { "empty", "seq", "frame" };

/*
 * Length of the frames stress sends with -k frame, and their header:
 * to a locally administered address no node has, from 02:00:00:00:00:01,
 * with the local experimental EtherType.
 */
#define STRESS_FRAME_LEN 1518
static const uint8_t stress_eth_hdr[14] = {
	0x02, 0x00, 0x00, 0x00, 0x00, 0xfe, /* destination */
	0x02, 0x00, 0x00, 0x00, 0x00, 0x01, /* source */
	0x88, 0xb5,			    /* EtherType */
};

struct opts {
	const char *dev;
	uint32_t hz;
	unsigned int reset_pin;
	unsigned int irq_pin;
	size_t extra_len; /* one more loopback length, 0 for none */
	int cs_pin; /* CS_N driven from this GPIO, -1 for the controller */
	/* stress only */
	unsigned int chunks; /* chunks per transfer */
	unsigned long xfers; /* transfers */
	unsigned int gap_us; /* wait after each transfer */
	enum stress_hdr hdr; /* data headers */
	int fill;	     /* payload, an enum pattern */
	bool read_status;    /* read STATUS0 after each transfer */
};

static int failures;
/* The SPI clock io-spi set at the last open, in Hz. */
static uint32_t clock_set;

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
	clock_set = si.current_clkrate;
	check(error == 0, "open %s for mode 0, 32-bit, MSB first, %u Hz: %s",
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
	if (error != 0 || o->cs_pin < 0)
		return (error == 0);
	error = lan865x_qnx_cs_open(q, (unsigned int)o->cs_pin);
	check(error == 0, "take GPIO%d (CS_N): %s", o->cs_pin,
	    error == 0 ? "ok" : strerror(error));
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

/* Pulses RESET_N and waits for the chip to assert IRQ_N when it is ready. */
static bool
chip_reset(struct lan865x_qnx *q)
{
	int error;

	error = lan865x_qnx_bus_ops.reset_pin(q, true);
	if (error == 0) {
		lan865x_qnx_bus_ops.delay_us(q, RESET_PULSE_US);
		error = lan865x_qnx_bus_ops.reset_pin(q, false);
	}
	check(error == 0, "pulse RESET_N: %s",
	    error == 0 ? "ok" : strerror(error));
	if (error != 0)
		return (false);
	expect_event(q, LAN865X_QNX_EV_IRQ, "IRQ_N after reset");
	return (true);
}

static struct oa_tc6 *
alloc_tc(void)
{
	struct oa_tc6 *tc;

	tc = malloc(sizeof(*tc));
	if (tc == NULL) {
		fprintf(stderr, "t1s-spi-check: out of memory\n");
		exit(1);
	}
	return (tc);
}

static int
cmd_regs(const struct opts *o)
{
	struct lan865x_qnx *q;
	struct oa_tc6 *tc;
	uint32_t devid, idver, phyid, status0;

	tc = alloc_tc();
	q = create();
	if (!gpio_open(q, o) || !spi_open(q, o, OA_TC6_CTRL_XFER_MAX))
		goto out;
	drain(q);
	if (!chip_reset(q))
		goto out;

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

static int
cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;

	return (x < y ? -1 : x > y);
}

/* Prints the smallest, middle and largest of n times in clock cycles. */
static void
print_times(const char *what, uint64_t *cyc, size_t n)
{
	double us;

	us = 1e6 / (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
	qsort(cyc, n, sizeof(cyc[0]), cmp_u64);
	printf(
	    "time: %s: min %.1f us, median %.1f us, max %.1f us (%zu runs)\n",
	    what, (double)cyc[0] * us, (double)cyc[n / 2] * us,
	    (double)cyc[n - 1] * us, n);
}

static void
put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint32_t
get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	    (uint32_t)p[2] << 8 | p[3]);
}

/* n empty data chunks: valid headers, no frame data (TC6 7.3.6). */
static void
empty_chunks(uint8_t *buf, unsigned int n)
{
	uint32_t h;
	unsigned int i;

	memset(buf, 0, (size_t)n * OA_TC6_CHUNK_SIZE);
	h = oa_tc6_data_hdr(0, 0, 0);
	for (i = 0; i < n; i++)
		put_be32(&buf[i * OA_TC6_CHUNK_SIZE], h);
}

/*
 * Data transfers of empty chunks. The chip is not configured, so it
 * ignores them; they only cost the time they take.
 */
static void
time_xfers(struct lan865x_qnx *q, uint8_t *buf, uint64_t *cyc)
{
	char what[80];
	size_t i, len;
	unsigned int k;
	int error;

	for (k = 0; k < sizeof(timing_chunks) / sizeof(timing_chunks[0]); k++) {
		len = (size_t)timing_chunks[k] * OA_TC6_CHUNK_SIZE;
		error = 0;
		for (i = 0; i < TIMING_RUNS && error == 0; i++) {
			empty_chunks(buf, timing_chunks[k]);
			cyc[i] = ClockCycles();
			error = lan865x_qnx_bus_ops.xfer(q, buf, buf, len);
			cyc[i] = ClockCycles() - cyc[i];
		}
		if (error != 0) {
			check(false, "data transfer of %zu bytes: %s", len,
			    strerror(error));
			return;
		}
		snprintf(what, sizeof(what),
		    "data transfer, %u chunks (%zu bytes; %.1f us of clock)",
		    timing_chunks[k], len,
		    (double)len * 8e6 / (double)clock_set);
		print_times(what, cyc, TIMING_RUNS);
	}
	check(true, "data transfers of 1 to %u chunks", TIMING_CHUNKS_MAX);
}

static void
time_irq_reads(struct lan865x_qnx *q, uint64_t *cyc)
{
	size_t i;
	bool low;
	int error;

	error = 0;
	for (i = 0; i < TIMING_RUNS && error == 0; i++) {
		cyc[i] = ClockCycles();
		error = lan865x_qnx_irq_asserted(q, &low);
		cyc[i] = ClockCycles() - cyc[i];
	}
	check(error == 0, "read the IRQ_N level: %s",
	    error == 0 ? "ok" : strerror(error));
	if (error == 0)
		print_times("IRQ_N level read", cyc, TIMING_RUNS);
}

static void
time_reg_reads(struct oa_tc6 *tc, uint64_t *cyc)
{
	uint32_t v;
	size_t i;
	int error;

	error = 0;
	for (i = 0; i < TIMING_RUNS && error == 0; i++) {
		cyc[i] = ClockCycles();
		error = oa_tc6_read(tc, OA_TC6_STATUS0, &v);
		cyc[i] = ClockCycles() - cyc[i];
	}
	check(error == 0, "read STATUS0: %s",
	    error == 0 ? "ok" : strerror(error));
	if (error == 0)
		print_times("register read", cyc, TIMING_RUNS);
}

/*
 * A data header with bad parity makes the chip set STATUS0.HDRE (TC6
 * 7.5.1), which asserts IRQ_N once HDRE is unmasked: from the end of that
 * transfer to the IRQ event is the time the interrupt takes to arrive.
 * Writing STATUS0 back clears the bit (W1C), and one good chunk then
 * releases IRQ_N for the next round (TC6 7.7).
 */
static void
time_wakes(struct lan865x_qnx *q, struct oa_tc6 *tc, uint8_t *buf,
    uint64_t *cyc)
{
	enum lan865x_qnx_event ev;
	uint32_t st;
	size_t i, n;
	unsigned int cleared;
	int error;

	error = oa_tc6_write(tc, OA_TC6_IMASK0,
	    OA_TC6_IMASK0_CDPEM | OA_TC6_IMASK0_TXFCSEM |
		OA_TC6_IMASK0_TTSCACM | OA_TC6_IMASK0_TTSCABM |
		OA_TC6_IMASK0_TTSCAAM | OA_TC6_IMASK0_PHYINTM |
		OA_TC6_IMASK0_LOFEM | OA_TC6_IMASK0_RXBOEM |
		OA_TC6_IMASK0_TXBUEM | OA_TC6_IMASK0_TXBOEM |
		OA_TC6_IMASK0_TXPEM);
	check(error == 0, "unmask HDRE: %s",
	    error == 0 ? "ok" : strerror(error));
	/* RESETC is still set from the reset and holds IRQ_N low. */
	if (error == 0)
		error = oa_tc6_read(tc, OA_TC6_STATUS0, &st);
	if (error == 0)
		error = oa_tc6_write(tc, OA_TC6_STATUS0, st);
	if (error == 0) {
		empty_chunks(buf, 1);
		error = lan865x_qnx_bus_ops.xfer(q, buf, buf,
		    OA_TC6_CHUNK_SIZE);
	}
	if (error != 0)
		return;
	drain(q);

	n = 0;
	cleared = 0;
	for (i = 0; i < TIMING_WAKES; i++) {
		empty_chunks(buf, 1);
		buf[3] ^= 0x01;
		error = lan865x_qnx_bus_ops.xfer(q, buf, buf,
		    OA_TC6_CHUNK_SIZE);
		cyc[n] = ClockCycles();
		if (error != 0)
			break;
		if (lan865x_qnx_wait(q, EVENT_WAIT_MS, &ev) == 0 &&
		    ev == LAN865X_QNX_EV_IRQ) {
			cyc[n] = ClockCycles() - cyc[n];
			n++;
		}
		error = oa_tc6_read(tc, OA_TC6_STATUS0, &st);
		if (error == 0)
			error = oa_tc6_write(tc, OA_TC6_STATUS0, st);
		if (error == 0)
			error = oa_tc6_read(tc, OA_TC6_STATUS0, &st);
		if (error != 0)
			break;
		if ((st & OA_TC6_STATUS0_HDRE) == 0)
			cleared++;
		empty_chunks(buf, 1);
		error = lan865x_qnx_bus_ops.xfer(q, buf, buf,
		    OA_TC6_CHUNK_SIZE);
		if (error != 0)
			break;
	}
	check(error == 0, "bad-header rounds: %s",
	    error == 0 ? "ok" : strerror(error));
	check(n == TIMING_WAKES, "IRQ events after a bad header: %zu of %u", n,
	    TIMING_WAKES);
	check(cleared == TIMING_WAKES,
	    "STATUS0.HDRE clear after writing it back: %u of %u", cleared,
	    TIMING_WAKES);
	if (n > 0)
		print_times("IRQ_N edge to event", cyc, n);
}

/* Fills the payload of each of n chunks with pat; *seed carries random. */
static void
stress_fill(uint8_t *buf, unsigned int n, enum pattern pat, uint32_t *seed)
{
	uint8_t *p;
	unsigned int i, k;

	for (k = 0; k < n; k++) {
		p = &buf[k * OA_TC6_CHUNK_SIZE + 4];
		for (i = 0; i < OA_TC6_CHUNK_PAYLOAD; i++) {
			switch (pat) {
			case PAT_ZERO:
				p[i] = 0x00;
				break;
			case PAT_ONES:
				p[i] = 0xff;
				break;
			case PAT_A5:
				p[i] = 0xa5;
				break;
			case PAT_COUNT:
				p[i] = (uint8_t)i;
				break;
			default:
				p[i] = (uint8_t)xorshift32(seed);
				break;
			}
		}
	}
}

/*
 * Builds the n chunks of one stress transfer in buf. Frames continue
 * from one transfer to the next; *pos is the chunk the frame is at.
 */
static void
stress_build(const struct opts *o, uint8_t *buf, unsigned int *pos,
    uint32_t *seed)
{
	const unsigned int last = (STRESS_FRAME_LEN - 1) / OA_TC6_CHUNK_PAYLOAD;
	uint32_t flags, h;
	unsigned int k;

	stress_fill(buf, o->chunks, (enum pattern)o->fill, seed);
	for (k = 0; k < o->chunks; k++) {
		switch (o->hdr) {
		case HDR_SEQ:
			h = oa_tc6_set_parity(OA_TC6_DNC | OA_TC6_HDR_SEQ);
			break;
		case HDR_FRAME:
			flags = OA_TC6_HDR_DV;
			if (*pos == 0) {
				flags |= OA_TC6_HDR_SV;
				memcpy(&buf[k * OA_TC6_CHUNK_SIZE + 4],
				    stress_eth_hdr, sizeof(stress_eth_hdr));
			}
			if (*pos == last)
				flags |= OA_TC6_HDR_EV;
			h = oa_tc6_data_hdr(flags, 0,
			    (STRESS_FRAME_LEN - 1) % OA_TC6_CHUNK_PAYLOAD);
			*pos = *pos == last ? 0 : *pos + 1;
			break;
		default:
			h = oa_tc6_data_hdr(0, 0, 0);
			break;
		}
		put_be32(&buf[k * OA_TC6_CHUNK_SIZE], h);
	}
}

/* STATUS0 bits stress counts. */
static const struct {
	uint32_t bit;
	const char *name;
} stress_bits[] = {
	{ OA_TC6_STATUS0_HDRE, "HDRE" },
	{ OA_TC6_STATUS0_LOFE, "LOFE" },
	{ OA_TC6_STATUS0_TXPE, "TXPE" },
	{ OA_TC6_STATUS0_TXBOE, "TXBOE" },
	{ OA_TC6_STATUS0_TXBUE, "TXBUE" },
	{ OA_TC6_STATUS0_RXBOE, "RXBOE" },
};
#define STRESS_NBITS (sizeof(stress_bits) / sizeof(stress_bits[0]))
/* Transfers with EXST whose footers are printed. */
#define STRESS_SHOW 10

/*
 * Reads STATUS0, counts its error bits in cnt and clears them (W1C).
 * Returns the bits read.
 */
static int
stress_status(struct oa_tc6 *tc, unsigned long *cnt, uint32_t *st)
{
	unsigned int b;
	int error;

	error = oa_tc6_read(tc, OA_TC6_STATUS0, st);
	if (error == 0 && *st != 0)
		error = oa_tc6_write(tc, OA_TC6_STATUS0, *st);
	if (error != 0)
		return (error);
	for (b = 0; b < STRESS_NBITS; b++)
		if ((*st & stress_bits[b].bit) != 0)
			cnt[b]++;
	return (0);
}

/*
 * Many data transfers with good headers. A footer with HDRB set says the
 * chip read a damaged header on MOSI, and a footer with the wrong parity
 * was damaged on MISO (TC6 7.3.7, 7.5.1, 8.5.2). After HDRB the chip
 * ignores the rest of that transfer, so only the first damaged chunk of
 * each transfer is known.
 *
 * HDRE and LOFE are unmasked, so a footer with EXST set says one of them
 * (or another unmasked bit) is set in STATUS0: it is then read, counted
 * and cleared. LOFE says the chip saw CS_N go high in the middle of a
 * chunk, which a missed or extra clock edge at the start would cause.
 */
static int
cmd_stress(const struct opts *o)
{
	unsigned long cnt[STRESS_NBITS];
	unsigned long hdrb, parity, exst, other, i;
	unsigned long at[STRESS_CHUNKS_MAX];
	unsigned int k, pos;
	struct lan865x_qnx *q;
	struct oa_tc6 *tc;
	uint32_t ftr, seed, st;
	size_t len;
	uint8_t *buf;
	bool ev;
	int error;

	len = (size_t)o->chunks * OA_TC6_CHUNK_SIZE;
	tc = alloc_tc();
	buf = malloc(len);
	if (buf == NULL) {
		fprintf(stderr, "t1s-spi-check: out of memory\n");
		exit(1);
	}
	printf("stress: %lu transfers of %u chunks, %s headers, payload %s, "
	       "%u us between transfers, STATUS0 read after each: %s\n",
	    o->xfers, o->chunks, hdr_names[o->hdr], pat_names[o->fill],
	    o->gap_us, o->read_status ? "yes" : "no");
	q = create();
	if (!gpio_open(q, o) || !spi_open(q, o, len))
		goto out;
	drain(q);
	if (!chip_reset(q))
		goto out;
	(void)oa_tc6_init(tc, &lan865x_qnx_bus_ops, q, NULL, NULL);

	/* Clear RESETC, then unmask the two errors a bad start would cause. */
	error = oa_tc6_read(tc, OA_TC6_STATUS0, &st);
	if (error == 0)
		error = oa_tc6_write(tc, OA_TC6_STATUS0, st);
	if (error == 0)
		error = oa_tc6_write(tc, OA_TC6_IMASK0,
		    OA_TC6_IMASK0_CDPEM | OA_TC6_IMASK0_TXFCSEM |
			OA_TC6_IMASK0_TTSCACM | OA_TC6_IMASK0_TTSCABM |
			OA_TC6_IMASK0_TTSCAAM | OA_TC6_IMASK0_PHYINTM |
			OA_TC6_IMASK0_RXBOEM | OA_TC6_IMASK0_TXBUEM |
			OA_TC6_IMASK0_TXBOEM | OA_TC6_IMASK0_TXPEM);
	check(error == 0, "clear RESETC, unmask HDRE and LOFE: %s",
	    error == 0 ? "ok" : strerror(error));
	if (error != 0)
		goto out;

	memset(at, 0, sizeof(at));
	memset(cnt, 0, sizeof(cnt));
	hdrb = parity = exst = other = 0;
	pos = 0;
	seed = 0x2545f491u;
	for (i = 0; i < o->xfers && error == 0; i++) {
		stress_build(o, buf, &pos, &seed);
		error = lan865x_qnx_bus_ops.xfer(q, buf, buf, len);
		ev = false;
		for (k = 0; k < o->chunks && error == 0; k++) {
			ftr = get_be32(
			    &buf[k * OA_TC6_CHUNK_SIZE + OA_TC6_CHUNK_PAYLOAD]);
			if (!oa_tc6_parity_ok(ftr)) {
				parity++;
				continue;
			}
			if ((ftr & OA_TC6_FTR_EXST) != 0)
				ev = true;
			if ((ftr & OA_TC6_FTR_HDRB) != 0) {
				hdrb++;
				at[k]++;
				break;
			}
		}
		if (error == 0 && ev && exst < STRESS_SHOW) {
			printf("  transfer %lu footers:", i);
			for (k = 0; k < o->chunks && k < 3; k++)
				printf(" 0x%08x",
				    get_be32(&buf[k * OA_TC6_CHUNK_SIZE +
					OA_TC6_CHUNK_PAYLOAD]));
			printf(k < o->chunks ? " ... 0x%08x" : "",
			    get_be32(&buf[len - 4]));
		}
		if (error == 0 && (ev || o->read_status)) {
			if (ev)
				exst++;
			error = stress_status(tc, cnt, &st);
			if (error == 0 && ev && exst <= STRESS_SHOW)
				printf(", STATUS0 0x%08x\n", st);
			if (error == 0 && ev &&
			    (st &
				(OA_TC6_STATUS0_HDRE | OA_TC6_STATUS0_LOFE |
				    OA_TC6_STATUS0_RESETC)) == 0)
				other++;
		}
		if (error == 0 && o->gap_us != 0)
			lan865x_qnx_bus_ops.delay_us(q, o->gap_us);
	}
	check(error == 0, "%lu transfers of %u chunks: %s", i, o->chunks,
	    error == 0 ? "ok" : strerror(error));
	check(hdrb == 0, "chunks the chip read with a damaged header: %lu",
	    hdrb);
	for (k = 0; k < o->chunks; k++)
		if (at[k] != 0)
			printf("  first damaged chunk %u: %lu times\n", k,
			    at[k]);
	check(parity == 0, "footers damaged on the way back: %lu", parity);
	printf("  footers with EXST: %lu (STATUS0 without HDRE or LOFE: %lu)\n",
	    exst, other);
	printf("  STATUS0 bits seen:");
	for (k = 0; k < STRESS_NBITS; k++)
		printf(" %s %lu", stress_bits[k].name, cnt[k]);
	printf("\n");
	check(cnt[1] == 0 && cnt[2] == 0, "LOFE %lu, TXPE %lu", cnt[1], cnt[2]);
out:
	lan865x_qnx_destroy(q);
	free(buf);
	free(tc);
	return (0);
}

static int
cmd_timing(const struct opts *o)
{
	struct lan865x_qnx *q;
	struct oa_tc6 *tc;
	uint64_t *cyc;
	uint8_t *buf;
	struct sched_param sp;
	int policy;

	tc = alloc_tc();
	buf = malloc((size_t)TIMING_CHUNKS_MAX * OA_TC6_CHUNK_SIZE);
	cyc = malloc(TIMING_RUNS * sizeof(*cyc));
	if (buf == NULL || cyc == NULL) {
		fprintf(stderr, "t1s-spi-check: out of memory\n");
		exit(1);
	}
	q = create();
	if (!gpio_open(q, o) ||
	    !spi_open(q, o, (size_t)TIMING_CHUNKS_MAX * OA_TC6_CHUNK_SIZE))
		goto out;
	drain(q);
	if (!chip_reset(q))
		goto out;
	(void)oa_tc6_init(tc, &lan865x_qnx_bus_ops, q, NULL, NULL);

	if (pthread_getschedparam(pthread_self(), &policy, &sp) == 0)
		printf("time: measured at thread priority %d\n",
		    sp.sched_priority);
	time_xfers(q, buf, cyc);
	time_irq_reads(q, cyc);
	time_reg_reads(tc, cyc);
	time_wakes(q, tc, buf, cyc);
out:
	lan865x_qnx_destroy(q);
	free(cyc);
	free(buf);
	free(tc);
	return (0);
}

static const struct {
	const char *name;
	int (*fn)(const struct opts *);
	const char *help;
} cmds[] = {
	{ "info", cmd_info, "show the device's SPI settings, change nothing" },
	{ "mode", cmd_mode, "set mode 0, 32-bit, MSB first and read it back" },
	{ "loopback", cmd_loopback, "MOSI wired to MISO: data comes back" },
	{ "gpio", cmd_gpio, "RESET_N pin wired to IRQ_N pin: edges arrive" },
	{ "events", cmd_events, "kick, stop and tick events arrive" },
	{ "regs", cmd_regs, "MAC-PHY wired: reset it and read its IDs" },
	{ "timing", cmd_timing,
	    "MAC-PHY wired: time transfers, pin reads and interrupts" },
	{ "stress", cmd_stress,
	    "MAC-PHY wired: many data chunks, none damaged either way" },
};
#define NCMDS (sizeof(cmds) / sizeof(cmds[0]))

static _Noreturn void
usage(void)
{
	size_t i;

	fprintf(stderr,
	    "t1s-spi-check %s\n"
	    "usage: t1s-spi-check [-d device] [-f hz] [-r gpio] [-i gpio] "
	    "[-n bytes] [-C gpio]\n"
	    "       [-c chunks] [-x count] [-g us] [-k headers] [-p payload] "
	    "[-s] command\n"
	    "  -d device  io-spi device (default " DEFAULT_DEV ")\n"
	    "  -f hz      SPI clock (default %u)\n"
	    "  -r gpio    RESET_N pin (default %u)\n"
	    "  -i gpio    IRQ_N pin (default %u)\n"
	    "  -n bytes   loopback also tests this length\n"
	    "  -C gpio    CS_N pin for regs, timing and stress (default %d;\n"
	    "             -1: the SPI controller drives chip select)\n"
	    "stress only:\n"
	    "  -c chunks  chunks per transfer, 1 to %u (default %u)\n"
	    "  -x count   transfers (default %u)\n"
	    "  -g us      wait after each transfer (default 0)\n"
	    "  -k headers empty, seq or frame (default empty)\n"
	    "  -p payload 0x00, 0xff, 0xa5, counter or random (default 0x00)\n"
	    "  -s         read STATUS0 after each transfer\n"
	    "commands:\n",
	    LAN865X_VERSION, DEFAULT_HZ, DEFAULT_RESET_PIN, DEFAULT_IRQ_PIN,
	    DEFAULT_CS_PIN, STRESS_CHUNKS_MAX, STRESS_CHUNKS, STRESS_XFERS);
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

/* Returns the index of s in names[0..n-1]. */
static int
name_index(const char *s, const char *const *names, int n)
{
	int i;

	for (i = 0; i < n; i++)
		if (strcmp(s, names[i]) == 0)
			return (i);
	usage();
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
	o.cs_pin = DEFAULT_CS_PIN;
	o.chunks = STRESS_CHUNKS;
	o.xfers = STRESS_XFERS;
	o.gap_us = 0;
	o.hdr = HDR_EMPTY;
	o.fill = PAT_ZERO;
	o.read_status = false;
	while ((c = getopt(argc, argv, "d:f:r:i:n:C:c:x:g:k:p:s")) != -1) {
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
			if (o.extra_len % 4 != 0)
				usage();
			break;
		case 'C':
			if (strcmp(optarg, "-1") == 0)
				o.cs_pin = -1;
			else
				o.cs_pin = (int)number(optarg, INT_MAX);
			break;
		case 'c':
			o.chunks = (unsigned int)number(optarg,
			    STRESS_CHUNKS_MAX);
			if (o.chunks == 0)
				usage();
			break;
		case 'x':
			o.xfers = number(optarg, ULONG_MAX);
			break;
		case 'g':
			o.gap_us = (unsigned int)number(optarg, 1000000);
			break;
		case 'k':
			o.hdr = (enum stress_hdr)name_index(optarg, hdr_names,
			    HDR_N);
			break;
		case 'p':
			o.fill = name_index(optarg, pat_names, PAT_N);
			break;
		case 's':
			o.read_status = true;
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
