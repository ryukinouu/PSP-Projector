/*
 * USB connection to the PSP ("PSP Type B", VID 054C PID 01C9).
 *
 * Two Windows drivers are supported, whichever is installed for the device:
 *   - libusb-win32 (libusb0.sys + libusb0.dll), the classic RemoteJoy setup
 *   - WinUSB (Microsoft's generic driver)
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace ppj {

class UsbLink {
public:
    /* Larger than any transfer the plugin sends, so that one read always
       returns exactly one transfer. */
    static constexpr int kReadSize = 128 * 1024;

    virtual ~UsbLink() = default;

    /* Send a command to the PSP. False on failure or timeout. */
    virtual bool write(const void* data, int len, int timeout_ms) = 0;

    /*
     * Wait for the next transfer from the PSP. Returns its size (> 0) and
     * points *data at it (valid until the next call); 0 if nothing arrived
     * within the timeout; < 0 if the connection is lost.
     */
    virtual int read(const uint8_t** data, int timeout_ms) = 0;

    /* Name of the driver in use, for the statistics display. */
    virtual const char* backend() const = 0;
};

/* What Windows currently sees on the USB bus. */
struct UsbProbe {
    bool stream_device = false;     /* the plugin's USB device is present   */
    std::wstring driver;            /* its driver service name, "" if none  */
    bool storage_mode = false;      /* a PSP in "USB Connection" mode       */
};
UsbProbe usb_probe();

/* Open the PSP. Returns null if it is absent or cannot be opened. */
std::unique_ptr<UsbLink> usb_open();

/*
 * Demo mode ("PSP-Projector.exe --demo"): instead of a PSP, a built-in source
 * delivers a test picture and tone through the same packet path.
 */
void usb_set_demo(bool on);
bool usb_demo();
std::unique_ptr<UsbLink> usb_open_demo();

}  // namespace ppj
