/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * QNX platform layer: the SPI bus through io-spi, the RESET_N and IRQ_N
 * pins through the rpi_gpio resource manager, and the events a worker
 * thread waits for (the IRQ_N edge, a kick from another thread, a
 * periodic tick, a stop request).
 *
 * This header uses no QNX types, so code built with the io-sock headers
 * can include it. Only lan865x_qnx.c includes QNX OS headers.
 *
 * Every function returns 0 or a positive errno value.
 */

#ifndef LAN865X_QNX_H
#define LAN865X_QNX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oa_tc6.h"

struct lan865x_qnx;

/* What lan865x_qnx_wait() returns in *ev. */
enum lan865x_qnx_event {
	LAN865X_QNX_EV_IRQ,  /* falling edge on IRQ_N */
	LAN865X_QNX_EV_KICK, /* lan865x_qnx_kick() */
	LAN865X_QNX_EV_TICK, /* the periodic timer */
	LAN865X_QNX_EV_STOP, /* lan865x_qnx_stop() */
};

/* The SPI settings io-spi reports for the device. */
struct lan865x_qnx_spi_info {
	uint32_t mode;		  /* SPI_MODE_* bits from <hw/io-spi.h> */
	uint32_t clock_rate;	  /* clock the configuration asks for, Hz */
	uint32_t current_clkrate; /* clock the controller is set to, Hz */
};

/*
 * The bus operations for the TC6 core. Their argument is the struct
 * lan865x_qnx. xfer needs lan865x_qnx_spi_open(), reset_pin needs
 * lan865x_qnx_gpio_open().
 */
extern const struct oa_tc6_bus_ops lan865x_qnx_bus_ops;

/*
 * Allocates the platform state and creates the private channel the
 * events arrive on. Touches no hardware. Called once at attach, before
 * the worker thread exists.
 */
int lan865x_qnx_create(struct lan865x_qnx **qp);

/*
 * Releases everything lan865x_qnx_create() and the _open() functions set
 * up: closes the devices, deletes the timer, puts the pins back to the
 * functions they had before lan865x_qnx_gpio_open() and
 * lan865x_qnx_cs_open() (their pull settings stay), and frees q. Called
 * at detach after the worker thread has stopped. q may be NULL.
 */
void lan865x_qnx_destroy(struct lan865x_qnx *q);

/*
 * Opens the io-spi device at path (such as /dev/io-spi/spi0/dev1) and
 * sets SPI mode 0, 32-bit words, most significant bit first (TC6 7.1) at
 * hz. io-spi accepts settings it cannot apply without an error, so the
 * settings are read back: if the mode differs, or the controller clock
 * is 0 or above hz, the device is closed again and EIO returned. *info,
 * if not NULL, gets what io-spi reported, also on EIO, so the caller can
 * log it. Transfers may be up to max_len bytes long and must be a
 * multiple of 4 bytes. Called at attach.
 */
int lan865x_qnx_spi_open(struct lan865x_qnx *q, const char *path, uint32_t hz,
    size_t max_len, struct lan865x_qnx_spi_info *info);

/*
 * Sets and checks the mode and clock of the open device again, as
 * lan865x_qnx_spi_open() did: io-spi lets other clients change them.
 * Same errors and *info as there; the device stays open. Worker thread,
 * when the chip stopped answering.
 */
int lan865x_qnx_spi_reconfig(struct lan865x_qnx *q,
    struct lan865x_qnx_spi_info *info);

/*
 * Reads the SPI settings of an io-spi device without changing them.
 * Opens and closes path; needs no lan865x_qnx state. For diagnostics.
 */
int lan865x_qnx_spi_query(const char *path, struct lan865x_qnx_spi_info *info);

/*
 * Takes the two pins through rpi_gpio: reset_gpio becomes an output
 * driven high (RESET_N released), irq_gpio an input with the pull-up on
 * and a falling-edge event that arrives as LAN865X_QNX_EV_IRQ. rpi_gpio
 * keeps one event per pin, so EBUSY means another client has irq_gpio.
 * Called at attach.
 */
int lan865x_qnx_gpio_open(struct lan865x_qnx *q, unsigned int reset_gpio,
    unsigned int irq_gpio);

/*
 * Takes cs_gpio through rpi_gpio as an output driven high and from then
 * on drives CS_N from it around each transfer, with a set-up time before
 * the first clock edge that does not depend on how fast the SPI
 * controller starts. The pin must be the one the SPI controller's own
 * chip select would use; once it is an output, the controller's chip
 * select no longer reaches it. The pin may drive low briefly as it
 * becomes an output, so call this before resetting the chip. Needs
 * lan865x_qnx_gpio_open(). Called at attach.
 */
int lan865x_qnx_cs_open(struct lan865x_qnx *q, unsigned int cs_gpio);

/* Sets *asserted to whether IRQ_N is low now. Worker thread. */
int lan865x_qnx_irq_asserted(struct lan865x_qnx *q, bool *asserted);

/*
 * Starts a timer that sends LAN865X_QNX_EV_TICK every period_ms
 * milliseconds. Called at attach.
 */
int lan865x_qnx_tick_start(struct lan865x_qnx *q, uint32_t period_ms);

/*
 * Blocks until an event arrives and stores it in *ev, or returns
 * ETIMEDOUT after timeout_ms milliseconds (0 waits forever). Only the
 * worker thread calls it.
 */
int lan865x_qnx_wait(struct lan865x_qnx *q, uint32_t timeout_ms,
    enum lan865x_qnx_event *ev);

/*
 * Wake the worker thread with LAN865X_QNX_EV_KICK or LAN865X_QNX_EV_STOP.
 * Any thread may call them; they take no lock and do not block.
 */
int lan865x_qnx_kick(struct lan865x_qnx *q);
int lan865x_qnx_stop(struct lan865x_qnx *q);

#endif /* LAN865X_QNX_H */
