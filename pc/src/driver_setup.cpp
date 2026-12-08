#include "driver_setup.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <shellapi.h>

#include <cwchar>
#include <cwctype>
#include <vector>

#include "log.h"
#include "sysdll.h"

namespace ppj {

const wchar_t kPspInterfaceGuid[] = L"{49D89562-EFF4-4CE7-8B19-5002D9D91B00}";

namespace {

/* Device setup class of winusb.inf, "Universal Serial Bus devices". */
const GUID kUsbDeviceClass = { 0x88bae032, 0x5a81, 0x49f0, { 0xbc, 0x3d, 0xa4, 0xff, 0x13, 0x82, 0x16, 0xd6 } };
const wchar_t kUsbDeviceClassText[] = L"{88BAE032-5A81-49F0-BC3D-A4FF138216D6}";

const wchar_t kStreamHwId[] = L"usb\\vid_054c&pid_01c9";
/* The PSP next to PSP-Connect: one device, PSP-Connect's product ID, an interface each. */
const wchar_t kSharedHwId[] = L"usb\\vid_054c&pid_c0e0";

typedef BOOL(WINAPI* DiInstallDeviceFn)(HWND, HDEVINFO, PSP_DEVINFO_DATA, PSP_DRVINFO_DATA_W, DWORD, PBOOL);
typedef DWORD(WINAPI* WaitNoPendingFn)(DWORD);

class DevSet {
public:
    explicit DevSet(HDEVINFO h) : h_(h) {}
    ~DevSet()
    {
        if (h_ != INVALID_HANDLE_VALUE)
            SetupDiDestroyDeviceInfoList(h_);
    }
    DevSet(const DevSet&) = delete;
    DevSet& operator=(const DevSet&) = delete;
    bool ok() const { return h_ != INVALID_HANDLE_VALUE; }
    operator HDEVINFO() const { return h_; }

private:
    HDEVINFO h_;
};

std::wstring lower(std::wstring s)
{
    for (wchar_t& c : s)
        c = (wchar_t)std::towlower(c);
    return s;
}

/* The failing step's error code, logged. Never returns kDriverOk. */
DWORD fail(const char* step)
{
    DWORD e = GetLastError();
    if (e == 0)
        e = ERROR_GEN_FAILURE;
    log("driver setup: %s failed, error 0x%08lX", step, (unsigned long)e);
    return e;
}

/* A string or multi-string device property, as a list. */
std::vector<std::wstring> property_list(HDEVINFO set, SP_DEVINFO_DATA* dev, DWORD prop)
{
    std::vector<std::wstring> out;
    std::vector<wchar_t> buf(2048, 0);
    DWORD type = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, dev, prop, &type, (BYTE*)buf.data(),
                                           (DWORD)((buf.size() - 2) * sizeof(wchar_t)), nullptr))
        return out;
    for (size_t i = 0; i < buf.size() && buf[i] != 0;) {
        std::wstring s = &buf[i];
        i += s.size() + 1;
        out.push_back(s);
        if (type != REG_MULTI_SZ)
            break;
    }
    return out;
}

std::wstring property_text(HDEVINFO set, SP_DEVINFO_DATA* dev, DWORD prop)
{
    std::vector<std::wstring> v = property_list(set, dev, prop);
    return v.empty() ? std::wstring() : v[0];
}

bool is_stream_device(HDEVINFO set, SP_DEVINFO_DATA* dev)
{
    const std::wstring base = kStreamHwId;
    for (const std::wstring& id : property_list(set, dev, SPDRP_HARDWAREID)) {
        std::wstring l = lower(id);
        if (l == base || l.compare(0, base.size() + 5, base + L"&rev_") == 0)
            return true;
        /* Our interface of the device shared with PSP-Connect (subclass 1, protocol FF). */
        if (l.compare(0, wcslen(kSharedHwId), kSharedHwId) == 0 && l.find(L"&mi_") != std::wstring::npos) {
            for (const std::wstring& c : property_list(set, dev, SPDRP_COMPATIBLEIDS))
                if (lower(c).find(L"subclass_01&prot_ff") != std::wstring::npos)
                    return true;
        }
    }
    return false;
}

std::wstring winusb_inf()
{
    wchar_t dir[MAX_PATH];
    UINT n = GetSystemWindowsDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return L"";
    std::wstring path = std::wstring(dir) + L"\\INF\\winusb.inf";
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
        return L"";
    return path;
}

/* DeviceInterfaceGUIDs in the device's hardware key ("Device Parameters"):
   WinUSB reads it when the device starts and registers that interface. */
bool write_interface_guid(HDEVINFO set, SP_DEVINFO_DATA* dev)
{
    HKEY key = SetupDiCreateDevRegKeyW(set, dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, nullptr, nullptr);
    if (key == INVALID_HANDLE_VALUE)
        return false;
    wchar_t value[64] = {};     /* multi-string: the GUID, then two zeros */
    wcscpy(value, kPspInterfaceGuid);
    DWORD bytes = (DWORD)((wcslen(kPspInterfaceGuid) + 2) * sizeof(wchar_t));
    LONG r = RegSetValueExW(key, L"DeviceInterfaceGUIDs", 0, REG_MULTI_SZ, (const BYTE*)value, bytes);
    RegCloseKey(key);
    SetLastError((DWORD)r);
    return r == ERROR_SUCCESS;
}

bool has_interface_guid(HDEVINFO set, SP_DEVINFO_DATA* dev)
{
    HKEY key = SetupDiOpenDevRegKey(set, dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE)
        return false;
    wchar_t buf[128] = {};
    DWORD type = 0, size = sizeof(buf) - 2 * sizeof(wchar_t);
    bool ok = RegQueryValueExW(key, L"DeviceInterfaceGUIDs", nullptr, &type, (BYTE*)buf, &size) == ERROR_SUCCESS &&
              type == REG_MULTI_SZ && _wcsicmp(buf, kPspInterfaceGuid) == 0;
    RegCloseKey(key);
    return ok;
}

/* Stop and start the device so its driver reads its settings again. */
bool restart_device(HDEVINFO set, SP_DEVINFO_DATA* dev)
{
    SP_PROPCHANGE_PARAMS p = {};
    p.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    p.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    p.StateChange = DICS_PROPCHANGE;
    p.Scope = DICS_FLAG_GLOBAL;
    return SetupDiSetClassInstallParamsW(set, dev, &p.ClassInstallHeader, sizeof(p)) &&
           SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, dev);
}

/* Is this entry of the driver list winusb.inf's "WinUsb Device"? */
bool is_winusb_entry(HDEVINFO set, SP_DEVINFO_DATA* dev, SP_DRVINFO_DATA_W* drv)
{
    std::vector<BYTE> buf(sizeof(SP_DRVINFO_DETAIL_DATA_W) + 4096);
    auto* d = reinterpret_cast<SP_DRVINFO_DETAIL_DATA_W*>(buf.data());
    d->cbSize = sizeof(SP_DRVINFO_DETAIL_DATA_W);
    /* A too-small buffer still gets the fixed part, which is all we need. */
    if (!SetupDiGetDriverInfoDetailW(set, dev, drv, d, (DWORD)buf.size(), nullptr) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return false;
    std::wstring inf = lower(d->InfFileName);
    const std::wstring name = L"\\winusb.inf";
    bool from_winusb_inf = inf.size() >= name.size() && inf.compare(inf.size() - name.size(), name.size(), name) == 0;
    return from_winusb_inf && _wcsicmp(d->SectionName, L"WINUSB") == 0;
}

/* Instance IDs of the plugged-in PSP stream devices that have no driver. */
std::vector<std::wstring> driverless_psps()
{
    std::vector<std::wstring> out;
    DevSet set(SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES));
    if (!set.ok())
        return out;
    SP_DEVINFO_DATA dev;
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); i++) {
        if (!is_stream_device(set, &dev))
            continue;
        wchar_t id[MAX_DEVICE_ID_LEN + 1] = {};
        if (!SetupDiGetDeviceInstanceIdW(set, &dev, id, MAX_DEVICE_ID_LEN, nullptr))
            continue;
        std::wstring service = property_text(set, &dev, SPDRP_SERVICE);
        log("driver setup: found %ls, driver \"%ls\"", id, service.c_str());
        if (service.empty())
            out.push_back(id);
    }
    return out;
}

}  // namespace

DWORD install_winusb(const std::wstring& instance_id, bool* reboot)
{
    *reboot = false;
    std::wstring inf = winusb_inf();
    if (inf.empty()) {
        log("driver setup: %%WINDIR%%\\INF\\winusb.inf not found");
        return kDriverNoInf;
    }
    auto di_install_device = system_fn<DiInstallDeviceFn>(L"newdev.dll", "DiInstallDevice");
    if (di_install_device == nullptr)
        return fail("loading DiInstallDevice");

    DevSet set(SetupDiCreateDeviceInfoList(nullptr, nullptr));
    if (!set.ok())
        return fail("SetupDiCreateDeviceInfoList");
    SP_DEVINFO_DATA dev;
    dev.cbSize = sizeof(dev);
    if (!SetupDiOpenDeviceInfoW(set, instance_id.c_str(), nullptr, 0, &dev))
        return fail("opening the device");

    /* Before the install, so the driver's first start already registers it. */
    if (!write_interface_guid(set, &dev))
        return fail("writing DeviceInterfaceGUIDs");

    /* Only drivers of the device's own setup class are offered for it. */
    if (!IsEqualGUID(dev.ClassGuid, kUsbDeviceClass) &&
        !SetupDiSetDeviceRegistryPropertyW(set, &dev, SPDRP_CLASSGUID, (const BYTE*)kUsbDeviceClassText,
                                           sizeof(kUsbDeviceClassText)))
        return fail("setting the device class");

    /* The driver list comes from winusb.inf alone. */
    SP_DEVINSTALL_PARAMS_W params = {};
    params.cbSize = sizeof(params);
    if (!SetupDiGetDeviceInstallParamsW(set, &dev, &params))
        return fail("SetupDiGetDeviceInstallParams");
    wcsncpy(params.DriverPath, inf.c_str(), MAX_PATH - 1);
    params.DriverPath[MAX_PATH - 1] = 0;
    params.Flags |= DI_ENUMSINGLEINF;
    params.FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
    if (!SetupDiSetDeviceInstallParamsW(set, &dev, &params))
        return fail("SetupDiSetDeviceInstallParams");
    if (!SetupDiBuildDriverInfoList(set, &dev, SPDIT_CLASSDRIVER))
        return fail("SetupDiBuildDriverInfoList");

    SP_DRVINFO_DATA_W drv;
    bool found = false;
    for (DWORD i = 0; !found; i++) {
        drv = SP_DRVINFO_DATA_W();
        drv.cbSize = sizeof(drv);
        if (!SetupDiEnumDriverInfoW(set, &dev, SPDIT_CLASSDRIVER, i, &drv))
            break;
        found = is_winusb_entry(set, &dev, &drv);
    }
    if (!found) {
        log("driver setup: winusb.inf offers no \"WinUsb Device\" for this device");
        return kDriverNoEntry;
    }
    if (!SetupDiSetSelectedDriverW(set, &dev, &drv))
        return fail("SetupDiSetSelectedDriver");

    BOOL need_reboot = FALSE;
    if (!di_install_device(nullptr, set, &dev, &drv, 0, &need_reboot))
        return fail("DiInstallDevice");
    *reboot = need_reboot != FALSE;

    std::wstring service = property_text(set, &dev, SPDRP_SERVICE);
    log("driver setup: %ls now uses \"%ls\"%s", instance_id.c_str(), service.c_str(),
        *reboot ? ", restart needed" : "");
    if (lower(service) != L"winusb")
        return kDriverNotBound;

    /* Normally still there; if the install dropped it, put it back. */
    if (!has_interface_guid(set, &dev)) {
        log("driver setup: DeviceInterfaceGUIDs missing after install, writing it again");
        if (!write_interface_guid(set, &dev))
            return fail("writing DeviceInterfaceGUIDs again");
        if (!restart_device(set, &dev))
            *reboot = true;
    }
    return kDriverOk;
}

DWORD driver_setup_main()
{
    /* This process runs as administrator: from here on, DLLs only come from
       System32, never from the folder the exe was started from. */
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    log("driver setup: started");

    /* If Windows is still busy setting up a device it just saw, wait for it,
       then look at what is left without a driver. */
    if (auto wait = system_fn<WaitNoPendingFn>(L"cfgmgr32.dll", "CMP_WaitNoPendingInstallEvents"))
        wait(60000);

    std::vector<std::wstring> todo = driverless_psps();
    if (todo.empty()) {
        log("driver setup: no PSP without a driver");
        return kDriverNoDevice;
    }
    DWORD result = kDriverOk;
    bool reboot = false;
    for (const std::wstring& id : todo) {
        bool r = false;
        DWORD e = install_winusb(id, &r);
        if (e != kDriverOk)
            result = e;
        reboot = reboot || r;
    }
    if (result == kDriverOk && reboot)
        result = kDriverReboot;
    log("driver setup: done, result 0x%08lX", (unsigned long)result);
    return result;
}

HANDLE driver_setup_start(HWND owner, DWORD* error)
{
    *error = 0;
    wchar_t exe[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH * 4);
    if (n == 0 || n >= MAX_PATH * 4) {
        *error = n == 0 ? GetLastError() : ERROR_FILENAME_EXCED_RANGE;
        return nullptr;
    }
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.hwnd = owner;
    sei.lpVerb = L"runas";          /* Windows asks for administrator rights */
    sei.lpFile = exe;
    sei.lpParameters = log_enabled() ? L"--install-winusb --log" : L"--install-winusb";
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || sei.hProcess == nullptr) {
        *error = GetLastError();
        if (*error == 0)
            *error = ERROR_GEN_FAILURE;
        return nullptr;
    }
    return sei.hProcess;
}

std::wstring driver_setup_message(DWORD code)
{
    const wchar_t* by_hand =
        L"\n\nYou can also set up the driver by hand with the free tool Zadig (zadig.akeo.ie): "
        L"choose Options \x2192 List All Devices, pick \x201CPSP Type B\x201D, select WinUSB and "
        L"press Install Driver.";
    wchar_t num[32];
    switch (code) {
    case kDriverNoDevice:
        return L"The PSP was not found without a driver any more. It may have been unplugged, "
               L"or Windows set it up in the meantime.\n\n"
               L"If the picture does not appear, unplug the PSP, plug it in again and start a game.";
    case kDriverReboot:
        return L"The driver is set up, but Windows needs a restart before it can use it.\n\n"
               L"Restart Windows, then start PSP-Projector again.";
    case kDriverNoInf:
    case kDriverNoEntry:
        return std::wstring(L"This copy of Windows does not include the WinUSB driver "
                            L"(%WINDIR%\\INF\\winusb.inf), so PSP-Projector cannot set it up.") + by_hand;
    case kDriverNotBound:
        return std::wstring(L"Windows finished, but the PSP still does not use the WinUSB driver.") + by_hand;
    case ERROR_ACCESS_DENIED:
        return std::wstring(L"Windows did not allow the driver to be installed (access denied). "
                            L"Setting up a driver needs an administrator account.") + by_hand;
    default:
        _snwprintf(num, 31, L"0x%08lX", (unsigned long)code);
        num[31] = 0;
        return std::wstring(L"Windows could not set up the driver (error ") + num + L")." + by_hand;
    }
}

}  // namespace ppj
