/*
 * USB device function: one bulk IN pipe to the PC, one bulk OUT pipe from it.
 */
#ifndef PSPPROJECTOR_USB_H
#define PSPPROJECTOR_USB_H

/* Event bits delivered through usb_wait(). */
#define USB_EV_ATTACH   0x01    /* the host configured the device           */
#define USB_EV_DETACH   0x02    /* cable pulled, bus reset or suspend       */
#define USB_EV_RX       0x04    /* a command from the PC is ready           */
#define USB_EV_FRAME    0x08    /* raised by the capture thread             */
#define USB_EV_TX       0x10    /* internal: a send finished                */

/* Create kernel objects and register the driver. 0 on success. */
int usb_init(void);

/*
 * Start the bus and activate the function. 0 on success; safe to retry.
 * -1: the bus is in use by someone else (cheap to ask again).
 * -2: our own function was refused after the bus was started and stopped
 *     again (ask again rarely).
 */
int usb_start(void);

/* 1 while the host has the device configured. */
int usb_attached(void);

/* Increases on every attach; lets callers notice a re-plug. */
unsigned int usb_generation(void);

/* Speed value the bus driver reported on the last attach. */
int usb_speed(void);

/*
 * Wait for any of `mask` (USB_EV_*). The returned bits are cleared.
 * `timeout_us` of 0 waits forever. Returns 0 on timeout.
 */
unsigned int usb_wait(unsigned int mask, unsigned int timeout_us);

/* Raise event bits (callable from any thread). */
void usb_signal(unsigned int bits);

/*
 * Send one transfer and wait for it to finish. `data` must be 64-byte
 * aligned. 0 on success.
 *
 * If the PC stops reading, the call gives up after a timeout but the
 * transfer stays queued in the bus driver: `data` must then stay allocated
 * until usb_tx_busy() returns 0.
 */
int usb_send(void *data, int size);

/* 1 while a transfer is still queued in the bus driver. */
int usb_tx_busy(void);

/* Wait (bounded) for a queued transfer to finish. 1 if the pipe is free. */
int usb_tx_wait_idle(void);

/*
 * Take back a send the PC is not collecting, so that its buffer can be
 * freed. Bounded; tried once per transfer. 1 if the pipe is free afterwards.
 */
int usb_tx_cancel(void);

/*
 * Take back requests that were queued on a connection that has since ended.
 * Call regularly from the sender thread.
 */
void usb_reclaim(void);

/*
 * Fetch a received command, if any. Copies up to `max` bytes into `dst`
 * and returns the number of bytes, or 0 if nothing is pending. Also keeps
 * a receive request queued while attached; call it after USB_EV_ATTACH and
 * USB_EV_RX.
 */
int usb_poll_rx(void *dst, int max);

#endif
