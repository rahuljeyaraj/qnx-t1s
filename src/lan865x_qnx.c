/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * QNX platform layer. See lan865x_qnx.h for what each function does and
 * which thread calls it.
 *
 * The SPI device is an io-spi client device (DCMD_SPI_* in
 * <hw/io-spi.h>). The pins belong to the rpi_gpio resource manager
 * (gitlab.com/qnx/projects/rpi-gpio), which takes _IO_MSG messages on
 * /dev/gpio/msg and reports pin events as pulses. Its header,
 * <sys/rpi_gpio.h>, is not part of the QNX SDP; the Makefile takes its
 * directory in RPI_GPIO_INC.
 */

#include <sys/neutrino.h>
#include <sys/rpi_gpio.h>

#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <hw/io-spi.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lan865x_qnx.h"

#define LAN865X_QNX_GPIO_PATH "/dev/gpio/msg"

/*
 * TC6 7.1: SPI mode 0 (CPOL 0, CPHA 0), most significant bit first.
 *
 * The words are 32 bits wide because spi-bcm2711, the Pi 4's io-spi
 * driver, moves data by DMA only for 32-bit words (the BCM2711 DMA engine
 * must make 32-bit accesses to the SPI FIFO); 8-bit words go through the
 * FIFO from its interrupt thread. Received frames must leave the chip as
 * fast as they arrive from the wire, or its receive buffer overflows
 * (STATUS0.RXBOE), and that needs the DMA path. The bytes still go out in
 * the order the core puts them in the buffer (each word's lowest-addressed
 * byte first), and every TC6 transfer is a whole number of 32-bit words.
 */
#define LAN865X_QNX_SPI_MODE                                          \
	(SPI_MODE_WORD_WIDTH_32 | SPI_MODE_CPOL_0 | SPI_MODE_CPHA_0 | \
	    SPI_MODE_BODER_MSB)
/* The mode bits that must read back as set; CS must be active low. */
#define LAN865X_QNX_SPI_MODE_CHECK                                      \
	(SPI_MODE_WORD_WIDTH_MASK | SPI_MODE_CPOL_1 | SPI_MODE_CPHA_1 | \
	    SPI_MODE_BODER_MSB | SPI_MODE_CSPOL_HIGH)

/*
 * Waits shorter than this spin. A sleep lasts until the next clock tick
 * at the earliest, which is far longer than the few microseconds the
 * chip asks for (such as the RESET_N pulse, data sheet 9.6.3).
 */
#define LAN865X_QNX_SPIN_MAX_US 100

/*
 * Time from CS_N low to the start of the exchange when the pin is driven
 * here (lan865x_qnx_cs_open()). The data sheet (Table 9-9) asks for far
 * less; this is a wide margin that holds however soon the SPI controller
 * starts its clock.
 */
#define LAN865X_QNX_CS_SETUP_NS 1000

/* Pulse codes on the private channel. */
enum {
	LAN865X_QNX_PULSE_IRQ = _PULSE_CODE_MINAVAIL,
	LAN865X_QNX_PULSE_KICK,
	LAN865X_QNX_PULSE_TICK,
	LAN865X_QNX_PULSE_STOP,
};

struct lan865x_qnx {
	int chid; /* private channel the pulses arrive on */
	int coid; /* our own connection to it */

	int spi_fd;
	size_t spi_max;	    /* longest transfer, bytes */
	uint32_t spi_hz;    /* clock asked for at open */
	spi_xchng_t *xchng; /* exchange buffer, spi_max data bytes */

	int gpio_fd;
	unsigned int reset_gpio;
	unsigned int irq_gpio;
	unsigned int reset_func; /* pin functions before gpio_open */
	unsigned int irq_func;
	struct sigevent irq_ev; /* registered with the kernel for rpi_gpio */
	bool cs_on; /* CS_N driven here, see lan865x_qnx_cs_open() */
	unsigned int cs_gpio;
	unsigned int cs_func;

	bool tick_on;
	timer_t tick;
};

static int lan865x_qnx_xfer(void *arg, const uint8_t *tx, uint8_t *rx,
    size_t len);
static void lan865x_qnx_delay_us(void *arg, uint32_t us);
static int lan865x_qnx_reset_pin(void *arg, bool assert);

const struct oa_tc6_bus_ops lan865x_qnx_bus_ops = {
	.xfer = lan865x_qnx_xfer,
	.delay_us = lan865x_qnx_delay_us,
	.reset_pin = lan865x_qnx_reset_pin,
};

int
lan865x_qnx_create(struct lan865x_qnx **qp)
{
	struct lan865x_qnx *q;
	int error;

	q = calloc(1, sizeof(*q));
	if (q == NULL)
		return (ENOMEM);
	q->spi_fd = -1;
	q->gpio_fd = -1;

	q->chid = ChannelCreate(_NTO_CHF_PRIVATE);
	if (q->chid == -1) {
		error = errno;
		goto out_free;
	}
	q->coid = ConnectAttach(0, 0, q->chid, _NTO_SIDE_CHANNEL, 0);
	if (q->coid == -1) {
		error = errno;
		goto out_channel;
	}
	*qp = q;
	return (0);

out_channel:
	ChannelDestroy(q->chid);
out_free:
	free(q);
	return (error);
}

static int
lan865x_qnx_gpio_msg(int fd, unsigned int subtype, unsigned int gpio,
    unsigned int value, unsigned int *reply)
{
	rpi_gpio_msg_t m;

	memset(&m, 0, sizeof(m));
	m.hdr.type = _IO_MSG;
	m.hdr.mgrid = RPI_GPIO_IOMGR;
	m.hdr.subtype = subtype;
	m.gpio = gpio;
	m.value = value;
	if (MsgSend(fd, &m, sizeof(m), &m, sizeof(m)) == -1)
		return (errno);
	if (reply != NULL)
		*reply = m.value;
	return (0);
}

static void
lan865x_qnx_gpio_close(struct lan865x_qnx *q)
{
	/* The SPI controller drives CS_N again, and leaves it high. */
	if (q->cs_on)
		(void)lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_SET_SELECT,
		    q->cs_gpio, q->cs_func, NULL);
	q->cs_on = false;
	/* Closing the connection makes rpi_gpio drop the event. */
	(void)lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_SET_SELECT, q->irq_gpio,
	    q->irq_func, NULL);
	(void)lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_SET_SELECT,
	    q->reset_gpio, q->reset_func, NULL);
	(void)MsgUnregisterEvent(&q->irq_ev);
	close(q->gpio_fd);
	q->gpio_fd = -1;
}

void
lan865x_qnx_destroy(struct lan865x_qnx *q)
{
	if (q == NULL)
		return;
	if (q->tick_on)
		timer_delete(q->tick);
	if (q->gpio_fd != -1)
		lan865x_qnx_gpio_close(q);
	if (q->spi_fd != -1)
		close(q->spi_fd);
	free(q->xchng);
	ConnectDetach(q->coid);
	ChannelDestroy(q->chid);
	free(q);
}

static int
lan865x_qnx_spi_devinfo(int fd, struct lan865x_qnx_spi_info *info)
{
	spi_devinfo_t di;
	int error;

	memset(&di, 0, sizeof(di));
	error = devctl(fd, DCMD_SPI_GET_DEVINFO, &di, sizeof(di), NULL);
	if (error != EOK)
		return (error);
	info->mode = di.cfg.mode;
	info->clock_rate = di.cfg.clock_rate;
	info->current_clkrate = di.current_clkrate;
	return (0);
}

/*
 * The system's spi.conf may configure the device for another chip, and
 * io-spi lets any client change the settings (it has no exclusive open),
 * so the mode and clock are set, then read back and checked.
 */
static int
lan865x_qnx_spi_setup(int fd, uint32_t hz, struct lan865x_qnx_spi_info *info)
{
	struct lan865x_qnx_spi_info got;
	spi_cfg_t cfg;
	int error;

	memset(&cfg, 0, sizeof(cfg));
	cfg.mode = LAN865X_QNX_SPI_MODE;
	cfg.clock_rate = hz;
	error = devctl(fd, DCMD_SPI_SET_CONFIG, &cfg, sizeof(cfg), NULL);
	if (error != EOK)
		return (error);

	memset(&got, 0, sizeof(got));
	error = lan865x_qnx_spi_devinfo(fd, &got);
	if (info != NULL)
		*info = got;
	if (error != 0)
		return (error);
	/* The controller divides its input clock and may round down. */
	if ((got.mode & LAN865X_QNX_SPI_MODE_CHECK) != LAN865X_QNX_SPI_MODE ||
	    got.current_clkrate == 0 || got.current_clkrate > hz)
		return (EIO);
	return (0);
}

int
lan865x_qnx_spi_open(struct lan865x_qnx *q, const char *path, uint32_t hz,
    size_t max_len, struct lan865x_qnx_spi_info *info)
{
	int error, fd;

	if (q->spi_fd != -1 || hz == 0 || max_len == 0 ||
	    max_len > UINT32_MAX - sizeof(spi_xchng_t))
		return (EINVAL);

	fd = open(path, O_RDWR);
	if (fd == -1)
		return (errno);
	error = lan865x_qnx_spi_setup(fd, hz, info);
	if (error != 0)
		goto out_close;

	q->xchng = malloc(sizeof(spi_xchng_t) + max_len);
	if (q->xchng == NULL) {
		error = ENOMEM;
		goto out_close;
	}
	q->spi_max = max_len;
	q->spi_hz = hz;
	q->spi_fd = fd;
	return (0);

out_close:
	close(fd);
	return (error);
}

int
lan865x_qnx_spi_reconfig(struct lan865x_qnx *q,
    struct lan865x_qnx_spi_info *info)
{
	if (q->spi_fd == -1)
		return (EINVAL);
	return (lan865x_qnx_spi_setup(q->spi_fd, q->spi_hz, info));
}

int
lan865x_qnx_spi_query(const char *path, struct lan865x_qnx_spi_info *info)
{
	int error, fd;

	fd = open(path, O_RDWR);
	if (fd == -1)
		return (errno);
	error = lan865x_qnx_spi_devinfo(fd, info);
	close(fd);
	return (error);
}

/*
 * One DCMD_SPI_DATA_XCHNG is one CS-low period. io-spi sends the buffer
 * and overwrites it with what it received. When CS_N is driven here, it
 * goes low before the exchange and high after it; the controller's own
 * chip select does not reach the pin then.
 */
static int
lan865x_qnx_xfer(void *arg, const uint8_t *tx, uint8_t *rx, size_t len)
{
	struct lan865x_qnx *q = arg;
	int error, error2;

	if (q->spi_fd == -1)
		return (ENXIO);
	if (len == 0 || len > q->spi_max)
		return (EINVAL);

	q->xchng->nbytes = (uint32_t)len;
	memcpy(q->xchng->data, tx, len);
	if (q->cs_on) {
		error = lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_WRITE,
		    q->cs_gpio, 0, NULL);
		if (error != 0)
			return (error);
		(void)nanospin_ns(LAN865X_QNX_CS_SETUP_NS);
	}
	error = devctl(q->spi_fd, DCMD_SPI_DATA_XCHNG, q->xchng,
	    sizeof(*q->xchng) + len, NULL);
	if (q->cs_on) {
		error2 = lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_WRITE,
		    q->cs_gpio, 1, NULL);
		if (error == EOK)
			error = error2;
	}
	if (error != EOK)
		return (error);
	memcpy(rx, q->xchng->data, len);
	return (0);
}

static void
lan865x_qnx_delay_us(void *arg, uint32_t us)
{
	struct timespec ts;

	(void)arg;
	if (us < LAN865X_QNX_SPIN_MAX_US) {
		(void)nanospin_ns(us * 1000ul);
		return;
	}
	ts.tv_sec = us / 1000000u;
	ts.tv_nsec = (long)(us % 1000000u) * 1000;
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
		;
}

/*
 * rpi_gpio sets the level of outputs only, and any program can change a
 * pin's function. If one has made RESET_N an input since gpio_open, every
 * reset would fail and the chip could not be configured again, so the pin
 * is made an output again before each reset. Making it an output may
 * drive the old level for a moment, before the reset itself.
 */
static int
lan865x_qnx_reset_pin(void *arg, bool assert)
{
	struct lan865x_qnx *q = arg;
	int error;

	if (q->gpio_fd == -1)
		return (ENXIO);
	if (assert) {
		error = lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_SET_SELECT,
		    q->reset_gpio, RPI_GPIO_FUNC_OUT, NULL);
		if (error != 0)
			return (error);
	}
	return (lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_WRITE, q->reset_gpio,
	    assert ? 0 : 1, NULL));
}

int
lan865x_qnx_gpio_open(struct lan865x_qnx *q, unsigned int reset_gpio,
    unsigned int irq_gpio)
{
	rpi_gpio_event_t ev;
	int error, fd;

	if (q->gpio_fd != -1 || reset_gpio >= RPI_GPIO_NUM ||
	    irq_gpio >= RPI_GPIO_NUM || reset_gpio == irq_gpio)
		return (EINVAL);

	fd = open(LAN865X_QNX_GPIO_PATH, O_RDWR);
	if (fd == -1)
		return (errno);

	/*
	 * rpi_gpio can only set the level of an output, so the pin drives
	 * whatever level the controller last held for it until the write.
	 * A short RESET_N pulse here is harmless: attach resets the chip
	 * next anyway.
	 */
	error = lan865x_qnx_gpio_msg(fd, RPI_GPIO_SET_SELECT, reset_gpio,
	    RPI_GPIO_FUNC_OUT, &q->reset_func);
	if (error != 0)
		goto out_close;
	error = lan865x_qnx_gpio_msg(fd, RPI_GPIO_WRITE, reset_gpio, 1, NULL);
	if (error != 0)
		goto out_reset_func;

	/*
	 * The LAN8650/1 data sheet (3.3, IRQ_N) says the host may need a
	 * pull-up on IRQ_N. The pin's own pull-up also keeps it high while
	 * the chip is held in reset or not fitted.
	 */
	error = lan865x_qnx_gpio_msg(fd, RPI_GPIO_SET_SELECT, irq_gpio,
	    RPI_GPIO_FUNC_IN, &q->irq_func);
	if (error != 0)
		goto out_reset_func;
	error = lan865x_qnx_gpio_msg(fd, RPI_GPIO_PUD, irq_gpio,
	    RPI_GPIO_PUD_UP, NULL);
	if (error != 0)
		goto out_irq_func;

	/*
	 * rpi_gpio delivers the event with MsgDeliverEvent(), which needs it
	 * registered, and stores the pin number in its value, which needs it
	 * updateable.
	 */
	SIGEV_PULSE_INIT(&q->irq_ev, q->coid, SIGEV_PULSE_PRIO_INHERIT,
	    LAN865X_QNX_PULSE_IRQ, 0);
	SIGEV_MAKE_UPDATEABLE(&q->irq_ev);
	if (MsgRegisterEvent(&q->irq_ev, fd) == -1) {
		error = errno;
		goto out_irq_func;
	}
	memset(&ev, 0, sizeof(ev));
	ev.hdr.type = _IO_MSG;
	ev.hdr.mgrid = RPI_GPIO_IOMGR;
	ev.hdr.subtype = RPI_GPIO_ADD_EVENT;
	ev.gpio = irq_gpio;
	ev.detect = RPI_EVENT_EDGE_FALLING;
	ev.match = 1;
	ev.event = q->irq_ev;
	if (MsgSend(fd, &ev, sizeof(ev), NULL, 0) == -1) {
		error = errno;
		goto out_unregister;
	}

	q->gpio_fd = fd;
	q->reset_gpio = reset_gpio;
	q->irq_gpio = irq_gpio;
	return (0);

out_unregister:
	(void)MsgUnregisterEvent(&q->irq_ev);
out_irq_func:
	(void)lan865x_qnx_gpio_msg(fd, RPI_GPIO_SET_SELECT, irq_gpio,
	    q->irq_func, NULL);
out_reset_func:
	(void)lan865x_qnx_gpio_msg(fd, RPI_GPIO_SET_SELECT, reset_gpio,
	    q->reset_func, NULL);
out_close:
	close(fd);
	return (error);
}

int
lan865x_qnx_cs_open(struct lan865x_qnx *q, unsigned int cs_gpio)
{
	int error;

	if (q->gpio_fd == -1)
		return (ENXIO);
	if (q->cs_on || cs_gpio >= RPI_GPIO_NUM || cs_gpio == q->reset_gpio ||
	    cs_gpio == q->irq_gpio)
		return (EINVAL);

	/* rpi_gpio sets the level of outputs only; see gpio_open. */
	error = lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_SET_SELECT, cs_gpio,
	    RPI_GPIO_FUNC_OUT, &q->cs_func);
	if (error != 0)
		return (error);
	error = lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_WRITE, cs_gpio, 1,
	    NULL);
	if (error != 0) {
		(void)lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_SET_SELECT,
		    cs_gpio, q->cs_func, NULL);
		return (error);
	}
	q->cs_gpio = cs_gpio;
	q->cs_on = true;
	return (0);
}

int
lan865x_qnx_irq_asserted(struct lan865x_qnx *q, bool *asserted)
{
	unsigned int level;
	int error;

	if (q->gpio_fd == -1)
		return (ENXIO);
	error = lan865x_qnx_gpio_msg(q->gpio_fd, RPI_GPIO_READ, q->irq_gpio, 0,
	    &level);
	if (error != 0)
		return (error);
	*asserted = level == 0;
	return (0);
}

int
lan865x_qnx_tick_start(struct lan865x_qnx *q, uint32_t period_ms)
{
	struct itimerspec its;
	struct sigevent sev;
	int error;

	if (q->tick_on || period_ms == 0)
		return (EINVAL);

	SIGEV_PULSE_INIT(&sev, q->coid, SIGEV_PULSE_PRIO_INHERIT,
	    LAN865X_QNX_PULSE_TICK, 0);
	if (timer_create(CLOCK_MONOTONIC, &sev, &q->tick) == -1)
		return (errno);
	its.it_value.tv_sec = period_ms / 1000u;
	its.it_value.tv_nsec = (long)(period_ms % 1000u) * 1000000;
	its.it_interval = its.it_value;
	if (timer_settime(q->tick, 0, &its, NULL) == -1) {
		error = errno;
		timer_delete(q->tick);
		return (error);
	}
	q->tick_on = true;
	return (0);
}

static uint64_t
lan865x_qnx_now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec);
}

int
lan865x_qnx_wait(struct lan865x_qnx *q, uint32_t timeout_ms,
    enum lan865x_qnx_event *ev)
{
	struct _pulse p;
	uint64_t deadline, left, now;

	deadline = lan865x_qnx_now_ns() + (uint64_t)timeout_ms * 1000000u;
	for (;;) {
		if (timeout_ms != 0) {
			now = lan865x_qnx_now_ns();
			if (now >= deadline)
				return (ETIMEDOUT);
			left = deadline - now;
			TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE,
			    NULL, &left, NULL);
		}
		if (MsgReceivePulse(q->chid, &p, sizeof(p), NULL) == -1) {
			if (errno == EINTR)
				continue;
			return (errno);
		}
		switch (p.code) {
		case LAN865X_QNX_PULSE_IRQ:
			*ev = LAN865X_QNX_EV_IRQ;
			return (0);
		case LAN865X_QNX_PULSE_KICK:
			*ev = LAN865X_QNX_EV_KICK;
			return (0);
		case LAN865X_QNX_PULSE_TICK:
			*ev = LAN865X_QNX_EV_TICK;
			return (0);
		case LAN865X_QNX_PULSE_STOP:
			*ev = LAN865X_QNX_EV_STOP;
			return (0);
		default:
			/* Not ours: the kernel's own pulses have codes < 0. */
			continue;
		}
	}
}

int
lan865x_qnx_kick(struct lan865x_qnx *q)
{
	if (MsgSendPulse(q->coid, -1, LAN865X_QNX_PULSE_KICK, 0) == -1)
		return (errno);
	return (0);
}

int
lan865x_qnx_stop(struct lan865x_qnx *q)
{
	if (MsgSendPulse(q->coid, -1, LAN865X_QNX_PULSE_STOP, 0) == -1)
		return (errno);
	return (0);
}
