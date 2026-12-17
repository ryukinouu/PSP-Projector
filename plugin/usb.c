/*
 * USB device function for PSP-Projector.
 *
 * The descriptor layout (one vendor interface, bulk IN 0x81, bulk OUT 0x02
 * and 0x03) is the one PSPLink's usbhostfs and RemoteJoyLite use, because it
 * is known to work with the PSP bus driver and with the "PSP Type B" driver
 * binding on the PC. Endpoint 3 is declared but never used.
 *
 * Rules this file follows so it cannot corrupt the bus driver's queues:
 *   - a request structure is never reused before its completion callback ran;
 *     a request the host will not complete is cancelled through the bus
 *     driver and still only counts as free once that callback has run
 *   - every wait has a timeout
 *   - nothing here patches or hooks anything
 */
#include <pspkernel.h>
#include <pspsdk.h>
#include <pspusb.h>
#include <pspusbbus.h>
#include <string.h>
#include "usb.h"

#define DRIVER_NAME         "PSPProjectorDriver"
#define DRIVER_PID          0x1C9

#define SEND_TIMEOUT_US     1000000     /* the PC stopped reading           */
#define RX_SIZE             512
#define RX_RETRY_US         100000      /* pause after a failed receive     */
#define CANCEL_WAIT_US      200000      /* for the answer to a cancel       */

/* In the SDK's import library (NID 0xCC57EC9D) but not in its header. */
int sceUsbbdReqCancel(struct UsbdDeviceReq *req);

#define UNCACHED(p)         ((void *)((u32)(p) | 0x20000000))

/* ---- descriptors -------------------------------------------------------- */

static const struct DeviceDescriptor devdesc_hi = {
    .bLength = 18, .bDescriptorType = 0x01, .bcdUSB = 0x200,
    .bDeviceClass = 0, .bDeviceSubClass = 0, .bDeviceProtocol = 0,
    .bMaxPacketSize = 64, .idVendor = 0, .idProduct = 0, .bcdDevice = 0x100,
    .iManufacturer = 0, .iProduct = 0, .iSerialNumber = 0,
    .bNumConfigurations = 1
};

static const struct ConfigDescriptor confdesc = {
    .bLength = 9, .bDescriptorType = 2, .wTotalLength = (9 + 9 + (3 * 7)),
    .bNumInterfaces = 1, .bConfigurationValue = 1, .iConfiguration = 0,
    .bmAttributes = 0xC0, .bMaxPower = 0
};

static const struct InterfaceDescriptor interdesc = {
    .bLength = 9, .bDescriptorType = 4, .bInterfaceNumber = 0,
    .bAlternateSetting = 0, .bNumEndpoints = 3, .bInterfaceClass = 0xFF,
    .bInterfaceSubClass = 0x1, .bInterfaceProtocol = 0xFF, .iInterface = 1
};

static const struct EndpointDescriptor endpdesc_hi[3] = {
    { .bLength = 7, .bDescriptorType = 5, .bEndpointAddress = 0x81,
      .bmAttributes = 2, .wMaxPacketSize = 512, .bInterval = 0 },
    { .bLength = 7, .bDescriptorType = 5, .bEndpointAddress = 0x02,
      .bmAttributes = 2, .wMaxPacketSize = 512, .bInterval = 0 },
    { .bLength = 7, .bDescriptorType = 5, .bEndpointAddress = 0x03,
      .bmAttributes = 2, .wMaxPacketSize = 512, .bInterval = 0 },
};

static const struct EndpointDescriptor endpdesc_full[3] = {
    { .bLength = 7, .bDescriptorType = 5, .bEndpointAddress = 0x81,
      .bmAttributes = 2, .wMaxPacketSize = 64, .bInterval = 0 },
    { .bLength = 7, .bDescriptorType = 5, .bEndpointAddress = 0x02,
      .bmAttributes = 2, .wMaxPacketSize = 64, .bInterval = 0 },
    { .bLength = 7, .bDescriptorType = 5, .bEndpointAddress = 0x03,
      .bmAttributes = 2, .wMaxPacketSize = 64, .bInterval = 0 },
};

static struct StringDescriptor g_strdesc = { 0x8, 0x3, { '<', '>', 0 } };

static struct UsbEndpoint g_endp[4] = {
    { 0, 0, 0 }, { 1, 0, 0 }, { 2, 0, 0 }, { 3, 0, 0 }
};
static struct UsbInterface g_intf = { 0xFFFFFFFF, 0, 1 };
static struct UsbData g_usbdata[2];

/* ---- state -------------------------------------------------------------- */

static SceUID g_ev = -1;
static int g_registered;
static int g_bus_started;
static int g_drv_started;
static int g_activated;

static volatile int g_attached;
static volatile unsigned int g_generation;
static volatile int g_speed;

static struct UsbdDeviceReq g_txreq;
static volatile int g_tx_busy;
static unsigned int g_tx_gen;       /* connection the send was queued on    */
static int g_tx_cancelled;          /* cancel already tried for this send   */

static struct UsbdDeviceReq g_rxreq;
static volatile int g_rx_busy;
static volatile int g_rx_done;
static unsigned int g_rx_gen;
static int g_rx_cancelled;
static int g_rx_backoff;
static u32 g_rx_retry_at;
static u8 g_rxbuf[RX_SIZE] __attribute__((aligned(64)));

/* ---- bus driver callbacks ----------------------------------------------- */

static int cb_request(int arg1, int arg2, struct DeviceRequest *req)
{
    (void)arg1; (void)arg2; (void)req;
    return 0;
}

static int cb_unknown(int arg1, int arg2, int arg3)
{
    (void)arg1; (void)arg2; (void)arg3;
    return 0;
}

static int cb_attach(int speed, void *arg2, void *arg3)
{
    (void)arg2; (void)arg3;
    g_speed = speed;
    g_generation++;
    g_attached = 1;
    sceKernelSetEventFlag(g_ev, USB_EV_ATTACH);
    return 0;
}

static int cb_detach(int arg1, int arg2, int arg3)
{
    (void)arg1; (void)arg2; (void)arg3;
    g_attached = 0;
    sceKernelSetEventFlag(g_ev, USB_EV_DETACH);
    return 0;
}

static void fill_usbdata(struct UsbData *d, const struct EndpointDescriptor *ep)
{
    memset(d, 0, sizeof(*d));
    memcpy(d->devdesc, &devdesc_hi, sizeof(devdesc_hi));
    d->config.pconfdesc = &d->confdesc;
    d->config.pinterfaces = &d->interfaces;
    d->config.pinterdesc = &d->interdesc;
    d->config.pendp = &d->endp[0];
    memcpy(d->confdesc.desc, &confdesc, sizeof(confdesc));
    d->confdesc.pinterfaces = &d->interfaces;
    d->interfaces.pinterdesc[0] = &d->interdesc;
    d->interfaces.intcount = 1;
    memcpy(d->interdesc.desc, &interdesc, sizeof(interdesc));
    d->interdesc.pendp = &d->endp[0];
    memcpy(d->endp[0].desc, &ep[0], sizeof(ep[0]));
    memcpy(d->endp[1].desc, &ep[1], sizeof(ep[1]));
    memcpy(d->endp[2].desc, &ep[2], sizeof(ep[2]));
}

static int cb_start(int size, void *args)
{
    (void)size; (void)args;
    fill_usbdata(&g_usbdata[0], endpdesc_hi);
    fill_usbdata(&g_usbdata[1], endpdesc_full);
    return 0;
}

static int cb_stop(int size, void *args)
{
    (void)size; (void)args;
    g_attached = 0;
    return 0;
}

static struct UsbDriver g_driver = {
    DRIVER_NAME,
    4,
    g_endp,
    &g_intf,
    &g_usbdata[0].devdesc[0],
    &g_usbdata[0].config,
    &g_usbdata[1].devdesc[0],
    &g_usbdata[1].config,
    &g_strdesc,
    cb_request,
    cb_unknown,
    cb_attach,
    cb_detach,
    0,
    cb_start,
    cb_stop,
    NULL
};

/* ---- request completion (interrupt context) ----------------------------- */

static int cb_tx_done(struct UsbdDeviceReq *req, int arg2, int arg3)
{
    (void)req; (void)arg2; (void)arg3;
    g_tx_busy = 0;
    sceKernelSetEventFlag(g_ev, USB_EV_TX);
    return 0;
}

static int cb_rx_done(struct UsbdDeviceReq *req, int arg2, int arg3)
{
    (void)req; (void)arg2; (void)arg3;
    g_rx_done = 1;
    g_rx_busy = 0;
    sceKernelSetEventFlag(g_ev, USB_EV_RX);
    return 0;
}

/* ---- public ------------------------------------------------------------- */

int usb_init(void)
{
    if (g_ev < 0) {
        g_ev = sceKernelCreateEventFlag("PSPProjectorUsb", 0, 0, NULL);
        if (g_ev < 0)
            return -1;
    }
    if (!g_registered) {
        int ret;

        ret = sceUsbbdRegister(&g_driver);
        if (ret < 0)
            return -1;
        g_registered = 1;
    }
    return 0;
}

int usb_start(void)
{
    int ret;

    if (!g_registered)
        return -1;
    if (g_activated)
        return 0;

    if (!g_bus_started) {
        ret = sceUsbStart(PSP_USBBUS_DRIVERNAME, 0, 0);
        if (ret != 0)
            return -1;      /* someone else owns USB; the caller retries    */
        g_bus_started = 1;
    }
    if (!g_drv_started) {
        ret = sceUsbStart(DRIVER_NAME, 0, 0);
        if (ret != 0) {
            sceUsbStop(PSP_USBBUS_DRIVERNAME, 0, 0);
            g_bus_started = 0;
            return -2;
        }
        g_drv_started = 1;
    }
    ret = sceUsbActivate(DRIVER_PID);
    if (ret != 0) {
        sceUsbStop(DRIVER_NAME, 0, 0);
        g_drv_started = 0;
        sceUsbStop(PSP_USBBUS_DRIVERNAME, 0, 0);
        g_bus_started = 0;
        return -2;
    }
    g_activated = 1;
    return 0;
}

int usb_attached(void)
{
    return g_attached;
}

unsigned int usb_generation(void)
{
    return g_generation;
}

int usb_speed(void)
{
    return g_speed;
}

unsigned int usb_wait(unsigned int mask, unsigned int timeout_us)
{
    u32 bits = 0;
    SceUInt to = timeout_us;
    int ret;

    ret = sceKernelWaitEventFlag(g_ev, mask,
                                 PSP_EVENT_WAITOR | PSP_EVENT_WAITCLEAR,
                                 &bits, timeout_us ? &to : NULL);
    if (ret < 0)
        return 0;
    return bits & mask;
}

void usb_signal(unsigned int bits)
{
    sceKernelSetEventFlag(g_ev, bits);
}

/* Wait until no send is queued. Returns 1 if the pipe is free. */
int usb_tx_wait_idle(void)
{
    u32 bits;
    SceUInt to = SEND_TIMEOUT_US;

    if (g_tx_busy)
        sceKernelWaitEventFlag(g_ev, USB_EV_TX,
                               PSP_EVENT_WAITOR | PSP_EVENT_WAITCLEAR,
                               &bits, &to);
    return !g_tx_busy;
}

int usb_tx_busy(void)
{
    return g_tx_busy;
}

/*
 * The bus driver answers a cancelled request through its completion callback
 * like any other (with an error code), and only that callback marks the
 * request free. If the driver never answers, the request simply stays
 * reserved, as it would have without the cancel; it is not asked twice.
 */
int usb_tx_cancel(void)
{
    u32 bits;
    SceUInt to = CANCEL_WAIT_US;

    if (g_tx_busy && !g_tx_cancelled) {
        g_tx_cancelled = 1;
        sceUsbbdReqCancel(&g_txreq);
        if (g_tx_busy)
            sceKernelWaitEventFlag(g_ev, USB_EV_TX,
                                   PSP_EVENT_WAITOR | PSP_EVENT_WAITCLEAR,
                                   &bits, &to);
    }
    return !g_tx_busy;
}

/* 1 if a request queued on connection `gen` can no longer be completed. */
static int stale(unsigned int gen)
{
    return !g_attached || gen != g_generation;
}

void usb_reclaim(void)
{
    if (g_tx_busy && stale(g_tx_gen))
        usb_tx_cancel();
    /*
     * The answer to a cancelled receive arrives as an ordinary (failed)
     * completion, which usb_poll_rx() handles; nothing to wait for here.
     */
    if (g_rx_busy && !g_rx_cancelled && stale(g_rx_gen)) {
        g_rx_cancelled = 1;
        sceUsbbdReqCancel(&g_rxreq);
    }
}

int usb_send(void *data, int size)
{
    if (!g_attached)
        return -1;
    /*
     * A transfer from an earlier, abandoned stream may still be queued
     * because the PC was not reading. It completes as soon as the PC reads
     * again; the request structure must not be touched before that.
     */
    if (!usb_tx_wait_idle())
        return -2;
    if (!g_attached)
        return -1;

    sceKernelDcacheWritebackRange(data, size);

    memset(&g_txreq, 0, sizeof(g_txreq));
    g_txreq.endp = &g_endp[1];
    g_txreq.data = data;
    g_txreq.size = size;
    g_txreq.func = cb_tx_done;

    sceKernelClearEventFlag(g_ev, ~USB_EV_TX);
    g_tx_gen = g_generation;
    g_tx_cancelled = 0;
    g_tx_busy = 1;
    if (sceUsbbdReqSend(&g_txreq) < 0) {
        g_tx_busy = 0;
        return -3;
    }
    if (!usb_tx_wait_idle())
        return -4;          /* still queued: `data` must stay allocated     */
    if (g_txreq.retcode != 0 || g_txreq.recvsize != size)
        return -5;
    return 0;
}

/*
 * A receive that fails must not be retried at once: if the bus driver kept
 * failing it, this high-priority thread would spin and starve the game.
 */
static void rx_failed(void)
{
    g_rx_backoff = 1;
    g_rx_retry_at = sceKernelGetSystemTimeLow() + RX_RETRY_US;
}

int usb_poll_rx(void *dst, int max)
{
    int n = 0;

    if (g_rx_done) {
        g_rx_done = 0;
        if (g_rxreq.retcode == 0 && g_rxreq.recvsize > 0) {
            n = g_rxreq.recvsize;
            if (n > RX_SIZE)
                n = RX_SIZE;
            if (n > max)
                n = max;
            memcpy(dst, UNCACHED(g_rxbuf), n);
        } else if (!g_rx_cancelled) {
            rx_failed();        /* (a receive we cancelled ourselves is not
                                   a fault: queue the next one at once)     */
        }
    }

    if (g_rx_backoff) {
        if ((int)(sceKernelGetSystemTimeLow() - g_rx_retry_at) < 0)
            return n;
        g_rx_backoff = 0;
    }

    if (g_attached && !g_rx_busy && !g_rx_done) {
        sceKernelDcacheInvalidateRange(g_rxbuf, RX_SIZE);
        memset(&g_rxreq, 0, sizeof(g_rxreq));
        g_rxreq.endp = &g_endp[2];
        g_rxreq.data = g_rxbuf;
        g_rxreq.size = RX_SIZE;
        g_rxreq.func = cb_rx_done;
        g_rx_gen = g_generation;
        g_rx_cancelled = 0;
        g_rx_busy = 1;
        if (sceUsbbdReqRecv(&g_rxreq) < 0) {
            g_rx_busy = 0;
            rx_failed();
        }
    }
    return n;
}
