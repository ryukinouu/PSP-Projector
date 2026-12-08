#include "usb_link.h"

#include <windows.h>
#include <setupapi.h>
#include <winusb.h>

#include <cwchar>
#include <cwctype>
#include <vector>

#include "pspprojector_proto.h"
#include "sysdll.h"

namespace ppj {

namespace {

const wchar_t kStreamId[] = L"vid_054c&pid_01c9";
/*
 * Next to PSP-Connect, the PSP is one composite device with PSP-Connect's
 * product ID and two interfaces; ours is the one with subclass 1, protocol FF.
 */
const wchar_t kSharedId[] = L"vid_054c&pid_c0e0&mi_";
const wchar_t kOurInterface[] = L"subclass_01&prot_ff";
/* PSP in "USB Connection" mode: older models report 01C8, newer 02D2. */
const wchar_t* const kStorageIds[] = { L"vid_054c&pid_01c8", L"vid_054c&pid_02d2" };

std::wstring lower(std::wstring s)
{
    for (wchar_t& c : s)
        c = (wchar_t)std::towlower(c);
    return s;
}

/* ---- device discovery (SetupAPI) ------------------------------------------ */

struct Found {
    bool present = false;
    std::wstring service;
    std::wstring interface_guid;    /* DeviceInterfaceGUID(s) of the node    */
};

std::wstring reg_property(HDEVINFO set, SP_DEVINFO_DATA* dev, DWORD prop)
{
    wchar_t buf[1024];
    DWORD type = 0, size = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, dev, prop, &type, (BYTE*)buf, sizeof(buf) - 2 * sizeof(wchar_t), &size))
        return L"";
    size_t n = size / sizeof(wchar_t);
    buf[n] = buf[n + 1] = 0;
    /* REG_MULTI_SZ: join the strings so a substring search covers them all. */
    if (type == REG_MULTI_SZ) {
        for (size_t i = 0; i + 1 < n; i++)
            if (buf[i] == 0 && buf[i + 1] != 0) buf[i] = L'\n';
    }
    return buf;
}

std::wstring device_interface_guid(HDEVINFO set, SP_DEVINFO_DATA* dev)
{
    std::wstring out;
    HKEY key = SetupDiOpenDevRegKey(set, dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE)
        return out;
    const wchar_t* names[] = { L"DeviceInterfaceGUIDs", L"DeviceInterfaceGUID" };
    for (const wchar_t* name : names) {
        wchar_t buf[256];
        DWORD size = sizeof(buf) - 2 * sizeof(wchar_t), type = 0;
        if (RegQueryValueExW(key, name, nullptr, &type, (BYTE*)buf, &size) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_MULTI_SZ)) {
            buf[size / sizeof(wchar_t)] = 0;
            out = buf;              /* first string of a multi-string       */
            if (!out.empty())
                break;
        }
    }
    RegCloseKey(key);
    return out;
}

/* Our device: the PSP on its own (01C9), or our interface of the shared device. */
bool is_stream_node(HDEVINFO set, SP_DEVINFO_DATA* dev, const std::wstring& ids)
{
    if (ids.find(kSharedId) != std::wstring::npos)
        return lower(reg_property(set, dev, SPDRP_COMPATIBLEIDS)).find(kOurInterface) != std::wstring::npos;
    return ids.find(kStreamId) != std::wstring::npos;
}

/* Scan the present USB devices for the stream device and for storage mode. */
void scan(Found* stream, bool* storage)
{
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE)
        return;
    SP_DEVINFO_DATA dev;
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); i++) {
        std::wstring ids = lower(reg_property(set, &dev, SPDRP_HARDWAREID));
        if (is_stream_node(set, &dev, ids)) {
            if (stream && !stream->present) {
                stream->present = true;
                stream->service = reg_property(set, &dev, SPDRP_SERVICE);
                stream->interface_guid = device_interface_guid(set, &dev);
            }
            continue;
        }
        if (storage) {
            for (const wchar_t* id : kStorageIds)
                if (ids.find(id) != std::wstring::npos)
                    *storage = true;
        }
    }
    SetupDiDestroyDeviceInfoList(set);
}

/* ---- libusb-win32 --------------------------------------------------------- */

#pragma pack(push, 1)
struct lusb_device_descriptor {
    uint8_t bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
};
struct lusb_bus;
struct lusb_device {
    lusb_device *next, *prev;
    char filename[512];
    lusb_bus* bus;
    lusb_device_descriptor descriptor;
    void* config;
    void* dev;
    unsigned char devnum;
    unsigned char num_children;
    lusb_device** children;
};
struct lusb_bus {
    lusb_bus *next, *prev;
    char dirname[512];
    lusb_device* devices;
    unsigned long location;
    lusb_device* root_dev;
};
#pragma pack(pop)

const int kLusbTimeout = -116;      /* -ETRANSFER_TIMEDOUT in libusb-win32   */

struct Libusb0Api {
    HMODULE dll = nullptr;
    void (*usb_init)(void) = nullptr;
    int (*usb_find_busses)(void) = nullptr;
    int (*usb_find_devices)(void) = nullptr;
    lusb_bus* (*usb_get_busses)(void) = nullptr;
    void* (*usb_open)(lusb_device*) = nullptr;
    int (*usb_close)(void*) = nullptr;
    int (*usb_set_configuration)(void*, int) = nullptr;
    int (*usb_claim_interface)(void*, int) = nullptr;
    int (*usb_release_interface)(void*, int) = nullptr;
    int (*usb_bulk_write)(void*, int, char*, int, int) = nullptr;
    int (*usb_bulk_setup_async)(void*, void**, unsigned char) = nullptr;
    int (*usb_submit_async)(void*, char*, int) = nullptr;
    int (*usb_reap_async_nocancel)(void*, int) = nullptr;
    int (*usb_cancel_async)(void*) = nullptr;
    int (*usb_free_async)(void**) = nullptr;
    bool ok = false;

    bool load()
    {
        if (ok)
            return true;
        if (dll == nullptr)
            dll = LoadLibraryExW(L"libusb0.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (dll == nullptr)
            return false;
#define PPJ_SYM(name) \
        name = reinterpret_cast<decltype(name)>(reinterpret_cast<void*>(GetProcAddress(dll, #name))); \
        if (name == nullptr) return false;
        PPJ_SYM(usb_init)
        PPJ_SYM(usb_find_busses)
        PPJ_SYM(usb_find_devices)
        PPJ_SYM(usb_get_busses)
        PPJ_SYM(usb_open)
        PPJ_SYM(usb_close)
        PPJ_SYM(usb_set_configuration)
        PPJ_SYM(usb_claim_interface)
        PPJ_SYM(usb_release_interface)
        PPJ_SYM(usb_bulk_write)
        PPJ_SYM(usb_bulk_setup_async)
        PPJ_SYM(usb_submit_async)
        PPJ_SYM(usb_reap_async_nocancel)
        PPJ_SYM(usb_cancel_async)
        PPJ_SYM(usb_free_async)
#undef PPJ_SYM
        usb_init();
        ok = true;
        return true;
    }
};

Libusb0Api g_lusb;

class Libusb0Link : public UsbLink {
public:
    static std::unique_ptr<UsbLink> open()
    {
        Libusb0Api& u = g_lusb;
        if (!u.load())
            return nullptr;
        u.usb_find_busses();
        u.usb_find_devices();
        for (lusb_bus* bus = u.usb_get_busses(); bus != nullptr; bus = bus->next) {
            for (lusb_device* d = bus->devices; d != nullptr; d = d->next) {
                if (d->descriptor.idVendor != PPJ_USB_VID || d->descriptor.idProduct != PPJ_USB_PID)
                    continue;
                void* h = u.usb_open(d);
                if (h == nullptr)
                    continue;
                if (u.usb_set_configuration(h, 1) < 0 || u.usb_claim_interface(h, 0) < 0) {
                    u.usb_close(h);
                    continue;
                }
                std::unique_ptr<Libusb0Link> link(new Libusb0Link(h));
                if (!link->setup())
                    return nullptr;
                return link;
            }
        }
        return nullptr;
    }

    ~Libusb0Link() override
    {
        Libusb0Api& u = g_lusb;
        /* Cancelling one read aborts the whole endpoint; then every request
           must be seen to finish before its memory can be released. */
        bool any = false;
        for (int i = 0; i < kQueue; i++)
            any = any || pending_[i];
        if (any) {
            for (int i = 0; i < kQueue; i++) {
                if (pending_[i]) {
                    u.usb_cancel_async(ctx_[i]);
                    break;
                }
            }
        }
        for (int i = 0; i < kQueue; i++) {
            bool finished = true;
            if (pending_[i])
                finished = (u.usb_reap_async_nocancel(ctx_[i], 2000) != kLusbTimeout);
            if (finished) {
                if (ctx_[i] != nullptr)
                    u.usb_free_async(&ctx_[i]);
                delete[] buf_[i];
            }
            /* else: the driver still owns the buffer; leak it rather than
               let a late completion write into freed memory. */
        }
        u.usb_release_interface(dev_, 0);
        u.usb_close(dev_);
    }

    bool write(const void* data, int len, int timeout_ms) override
    {
        /* libusb0 wants a non-const buffer. */
        char tmp[64];
        if (len <= 0 || len > (int)sizeof(tmp))
            return false;
        memcpy(tmp, data, (size_t)len);
        return g_lusb.usb_bulk_write(dev_, PPJ_EP_OUT, tmp, len, timeout_ms) == len;
    }

    int read(const uint8_t** data, int timeout_ms) override
    {
        Libusb0Api& u = g_lusb;
        /* Keep several reads queued so the PSP never waits for the PC. */
        for (int k = 0; k < kQueue; k++) {
            int i = (head_ + k) % kQueue;
            if (!pending_[i]) {
                int e = u.usb_submit_async(ctx_[i], buf_[i], kReadSize);
                if (e < 0)
                    return e;               /* the driver's error code, for the log */
                pending_[i] = true;
            }
        }
        int ret = u.usb_reap_async_nocancel(ctx_[head_], timeout_ms);
        if (ret == kLusbTimeout)
            return 0;
        pending_[head_] = false;
        if (ret < 0)
            return ret;
        *data = reinterpret_cast<const uint8_t*>(buf_[head_]);
        head_ = (head_ + 1) % kQueue;
        return ret;
    }

    const char* backend() const override { return "libusb-win32"; }

private:
    static constexpr int kQueue = 4;

    explicit Libusb0Link(void* dev) : dev_(dev) {}

    bool setup()
    {
        for (int i = 0; i < kQueue; i++) {
            buf_[i] = new char[kReadSize];
            if (g_lusb.usb_bulk_setup_async(dev_, &ctx_[i], PPJ_EP_IN) < 0) {
                ctx_[i] = nullptr;
                return false;
            }
        }
        return true;
    }

    void* dev_;
    void* ctx_[kQueue] = {};
    char* buf_[kQueue] = {};
    bool pending_[kQueue] = {};
    int head_ = 0;
};

/* ---- WinUSB --------------------------------------------------------------- */

/* winusb.dll, from System32 only (see sysdll.h). */
struct WinUsbApi {
    decltype(&::WinUsb_Initialize) Initialize = nullptr;
    decltype(&::WinUsb_Free) Free = nullptr;
    decltype(&::WinUsb_AbortPipe) AbortPipe = nullptr;
    decltype(&::WinUsb_ReadPipe) ReadPipe = nullptr;
    decltype(&::WinUsb_WritePipe) WritePipe = nullptr;
    decltype(&::WinUsb_GetOverlappedResult) GetOverlappedResult = nullptr;
    decltype(&::WinUsb_QueryInterfaceSettings) QueryInterfaceSettings = nullptr;
    decltype(&::WinUsb_QueryPipe) QueryPipe = nullptr;
    bool ok = false;

    bool load()
    {
        if (ok)
            return true;
#define PPJ_SYM(name) \
        name = system_fn<decltype(name)>(L"winusb.dll", "WinUsb_" #name); \
        if (name == nullptr) return false;
        PPJ_SYM(Initialize)
        PPJ_SYM(Free)
        PPJ_SYM(AbortPipe)
        PPJ_SYM(ReadPipe)
        PPJ_SYM(WritePipe)
        PPJ_SYM(GetOverlappedResult)
        PPJ_SYM(QueryInterfaceSettings)
        PPJ_SYM(QueryPipe)
#undef PPJ_SYM
        ok = true;
        return true;
    }
};

WinUsbApi g_winusb;

/*
 * The interface's bulk IN and first bulk OUT endpoint. Next to PSP-Connect the
 * PSP numbers the endpoints itself, so they may differ from PPJ_EP_IN/OUT.
 */
void find_pipes(WINUSB_INTERFACE_HANDLE usb, UCHAR* in, UCHAR* out)
{
    USB_INTERFACE_DESCRIPTOR desc = {};
    if (!g_winusb.QueryInterfaceSettings(usb, 0, &desc))
        return;
    bool have_in = false, have_out = false;
    for (UCHAR i = 0; i < desc.bNumEndpoints; i++) {
        WINUSB_PIPE_INFORMATION pipe = {};
        if (!g_winusb.QueryPipe(usb, 0, i, &pipe) || pipe.PipeType != UsbdPipeTypeBulk)
            continue;
        if ((pipe.PipeId & 0x80) && !have_in) {
            *in = pipe.PipeId;
            have_in = true;
        } else if (!(pipe.PipeId & 0x80) && !have_out) {
            *out = pipe.PipeId;
            have_out = true;
        }
    }
}

std::wstring winusb_device_path(const std::wstring& guid_text)
{
    std::wstring path;
    GUID guid;
    if (guid_text.empty() || CLSIDFromString(guid_text.c_str(), &guid) != NOERROR)
        return path;
    HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
        return path;
    SP_DEVICE_INTERFACE_DATA ifc;
    ifc.cbSize = sizeof(ifc);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &ifc); i++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifc, nullptr, 0, &need, nullptr);
        if (need == 0)
            continue;
        std::vector<BYTE> mem(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(mem.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifc, detail, need, nullptr, nullptr))
            continue;
        std::wstring p = detail->DevicePath;
        /* Only our interface registers our GUID, so either form is ours. */
        if (lower(p).find(kStreamId) != std::wstring::npos || lower(p).find(kSharedId) != std::wstring::npos) {
            path = p;
            break;
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return path;
}

class WinUsbLink : public UsbLink {
public:
    static std::unique_ptr<UsbLink> open(const std::wstring& guid_text)
    {
        if (!g_winusb.load())
            return nullptr;
        std::wstring path = winusb_device_path(guid_text);
        if (path.empty())
            return nullptr;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return nullptr;
        WINUSB_INTERFACE_HANDLE usb = nullptr;
        if (!g_winusb.Initialize(file, &usb)) {
            CloseHandle(file);
            return nullptr;
        }
        std::unique_ptr<WinUsbLink> link(new WinUsbLink(file, usb));
        find_pipes(usb, &link->ep_in_, &link->ep_out_);
        for (int i = 0; i < kQueue; i++) {
            link->ev_[i] = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            link->buf_[i] = new uint8_t[kReadSize];
            if (link->ev_[i] == nullptr)
                return nullptr;
        }
        link->wev_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (link->wev_ == nullptr)
            return nullptr;
        return link;
    }

    ~WinUsbLink() override
    {
        g_winusb.AbortPipe(usb_, ep_in_);
        g_winusb.AbortPipe(usb_, ep_out_);
        for (int i = 0; i < kQueue; i++) {
            bool finished = true;
            if (pending_[i]) {
                DWORD got = 0;
                finished = WaitForSingleObject(ev_[i], 2000) == WAIT_OBJECT_0;
                if (finished)
                    g_winusb.GetOverlappedResult(usb_, &ol_[i], &got, FALSE);
            }
            if (finished) {
                delete[] buf_[i];
                if (ev_[i] != nullptr)
                    CloseHandle(ev_[i]);
            }
        }
        if (wev_ != nullptr)
            CloseHandle(wev_);
        g_winusb.Free(usb_);
        CloseHandle(file_);
    }

    bool write(const void* data, int len, int timeout_ms) override
    {
        OVERLAPPED ol = {};
        ol.hEvent = wev_;
        ResetEvent(wev_);
        DWORD sent = 0;
        if (!g_winusb.WritePipe(usb_, ep_out_, (PUCHAR)data, (ULONG)len, nullptr, &ol)) {
            if (GetLastError() != ERROR_IO_PENDING)
                return false;
            if (WaitForSingleObject(wev_, (DWORD)timeout_ms) != WAIT_OBJECT_0) {
                /* Give up, and wait until the cancelled request has really
                   finished: `ol` lives on this stack frame. */
                g_winusb.AbortPipe(usb_, ep_out_);
                WaitForSingleObject(wev_, INFINITE);
                return false;
            }
        }
        if (!g_winusb.GetOverlappedResult(usb_, &ol, &sent, FALSE))
            return false;
        return (int)sent == len;
    }

    int read(const uint8_t** data, int timeout_ms) override
    {
        for (int k = 0; k < kQueue; k++) {
            int i = (head_ + k) % kQueue;
            if (!pending_[i]) {
                ol_[i] = OVERLAPPED();
                ol_[i].hEvent = ev_[i];
                ResetEvent(ev_[i]);
                if (!g_winusb.ReadPipe(usb_, ep_in_, buf_[i], kReadSize, nullptr, &ol_[i]) &&
                    GetLastError() != ERROR_IO_PENDING)
                    return -1;
                pending_[i] = true;
            }
        }
        if (WaitForSingleObject(ev_[head_], (DWORD)timeout_ms) != WAIT_OBJECT_0)
            return 0;
        DWORD got = 0;
        BOOL ok = g_winusb.GetOverlappedResult(usb_, &ol_[head_], &got, FALSE);
        pending_[head_] = false;
        if (!ok)
            return -1;
        *data = buf_[head_];
        head_ = (head_ + 1) % kQueue;
        return (int)got;
    }

    const char* backend() const override { return "WinUSB"; }

private:
    static constexpr int kQueue = 4;

    WinUsbLink(HANDLE file, WINUSB_INTERFACE_HANDLE usb) : file_(file), usb_(usb) {}

    HANDLE file_;
    WINUSB_INTERFACE_HANDLE usb_;
    UCHAR ep_in_ = PPJ_EP_IN;
    UCHAR ep_out_ = PPJ_EP_OUT;
    OVERLAPPED ol_[kQueue] = {};
    HANDLE ev_[kQueue] = {};
    uint8_t* buf_[kQueue] = {};
    bool pending_[kQueue] = {};
    HANDLE wev_ = nullptr;
    int head_ = 0;
};

}  // namespace

UsbProbe usb_probe()
{
    UsbProbe p;
    if (usb_demo()) {
        p.stream_device = true;
        p.driver = L"demo";
        return p;
    }
    Found f;
    scan(&f, &p.storage_mode);
    p.stream_device = f.present;
    p.driver = f.service;
    /*
     * WinUSB that Windows chose by itself (the PSP shared with PSP-Connect)
     * may come without our interface GUID, and cannot be opened without it:
     * report no driver, so the app offers its setup, which writes the GUID.
     */
    if (lower(f.service) == L"winusb" && f.interface_guid.empty())
        p.driver.clear();
    return p;
}

std::unique_ptr<UsbLink> usb_open()
{
    if (usb_demo())
        return usb_open_demo();
    Found f;
    scan(&f, nullptr);
    if (!f.present)
        return nullptr;

    std::wstring service = lower(f.service);
    if (service == L"winusb")
        return WinUsbLink::open(f.interface_guid);
    if (service.find(L"libusb") != std::wstring::npos)
        return Libusb0Link::open();

    /* Unknown driver name: try both. */
    std::unique_ptr<UsbLink> link = Libusb0Link::open();
    if (!link)
        link = WinUsbLink::open(f.interface_guid);
    return link;
}

}  // namespace ppj
