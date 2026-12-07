/*
 * Windows-only check of the WinUSB setup (pc/src/driver_setup.cpp) on a
 * made-up device, so no PSP is needed. Needs administrator rights.
 *
 *   driver_check.exe
 *
 * Creates a root-enumerated device ROOT\PPJ_DRIVER_CHECK\nnnn with no driver,
 * runs install_winusb() on it, checks the result, and removes the device
 * again. Windows starts the device after the install; WinUSB cannot run it,
 * as there is no USB hardware behind it, and leaves it with problem code 10
 * until it is removed a moment later. The setup's own log is
 * %APPDATA%\PSP-Projector\driver-check-log.txt; Windows' side of it is in
 * C:\Windows\INF\setupapi.dev.log.
 *
 * Build (inside the psp-projector-pc container):
 *   x86_64-w64-mingw32-g++-posix -std=c++17 -O1 -static -municode -DUNICODE -D_UNICODE -I/src/pc/src \
 *       /src/tests/driver_check.cpp /src/pc/src/driver_setup.cpp /src/pc/src/log.cpp \
 *       -lsetupapi -lole32 -lshell32 -luuid -o driver_check.exe
 */
#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>

#include <cstdio>
#include <string>

#include "driver_setup.h"
#include "log.h"

namespace {

const GUID kUsbDeviceClass = { 0x88bae032, 0x5a81, 0x49f0, { 0xbc, 0x3d, 0xa4, 0xff, 0x13, 0x82, 0x16, 0xd6 } };

bool check(bool ok, const char* what)
{
    std::printf("  %-48s %s\n", what, ok ? "ok" : "FAILED");
    return ok;
}

bool open_device(HDEVINFO set, const std::wstring& id, SP_DEVINFO_DATA* dev)
{
    dev->cbSize = sizeof(*dev);
    return SetupDiOpenDeviceInfoW(set, id.c_str(), nullptr, 0, dev) != FALSE;
}

std::wstring text_property(HDEVINFO set, SP_DEVINFO_DATA* dev, DWORD prop)
{
    wchar_t buf[512] = {};
    if (!SetupDiGetDeviceRegistryPropertyW(set, dev, prop, nullptr, (BYTE*)buf, sizeof(buf) - 2, nullptr))
        return L"";
    return buf;
}

std::wstring interface_guids(HDEVINFO set, SP_DEVINFO_DATA* dev)
{
    HKEY key = SetupDiOpenDevRegKey(set, dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE)
        return L"";
    wchar_t buf[128] = {};
    DWORD size = sizeof(buf) - 4;
    RegQueryValueExW(key, L"DeviceInterfaceGUIDs", nullptr, nullptr, (BYTE*)buf, &size);
    RegCloseKey(key);
    return buf;
}

void print_log()
{
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return;
    std::wstring path = std::wstring(base) + L"\\PSP-Projector\\driver-check-log.txt";
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (f == nullptr)
        return;
    std::printf("log:\n");
    char line[1024];
    while (std::fgets(line, sizeof(line), f) != nullptr)
        std::printf("  %s", line);
    std::fclose(f);
}

}  // namespace

int wmain()
{
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    ppj::log_enable(L"driver-check-log.txt");

    /* 1. A device with no driver. */
    HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    SP_DEVINFO_DATA dev;
    dev.cbSize = sizeof(dev);
    GUID none = {};
    if (set == INVALID_HANDLE_VALUE ||
        !SetupDiCreateDeviceInfoW(set, L"PPJ_DRIVER_CHECK", &none, L"PSP-Projector driver check", nullptr,
                                  DICD_GENERATE_ID, &dev)) {
        std::printf("cannot create the test device, error 0x%08lX\n", GetLastError());
        return 2;
    }
    const wchar_t hwid[] = L"PPJ_DRIVER_CHECK\0";     /* multi-string */
    bool made = SetupDiSetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, (const BYTE*)hwid, sizeof(hwid)) &&
                SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &dev);
    wchar_t id[MAX_DEVICE_ID_LEN + 1] = {};
    SetupDiGetDeviceInstanceIdW(set, &dev, id, MAX_DEVICE_ID_LEN, nullptr);
    SetupDiDestroyDeviceInfoList(set);
    if (!made) {
        std::printf("cannot register the test device, error 0x%08lX\n", GetLastError());
        return 2;
    }
    std::printf("test device %ls\n", id);

    bool pass = true;
    {
        HDEVINFO s = SetupDiCreateDeviceInfoList(nullptr, nullptr);
        SP_DEVINFO_DATA d;
        pass = check(open_device(s, id, &d), "device exists") && pass;
        pass = check(text_property(s, &d, SPDRP_SERVICE).empty(), "has no driver") && pass;
        SetupDiDestroyDeviceInfoList(s);
    }

    /* 2. The setup the app runs. */
    bool reboot = false;
    DWORD r = pass ? ppj::install_winusb(id, &reboot) : 1;
    std::printf("install_winusb: 0x%08lX%s\n", r, reboot ? " (restart requested)" : "");
    pass = check(r == ppj::kDriverOk, "install_winusb succeeded") && pass;

    /* 3. What Windows now has for the device. */
    {
        HDEVINFO s = SetupDiCreateDeviceInfoList(nullptr, nullptr);
        SP_DEVINFO_DATA d;
        if (open_device(s, id, &d)) {
            std::wstring service = text_property(s, &d, SPDRP_SERVICE);
            std::wstring cls = text_property(s, &d, SPDRP_CLASS);
            std::wstring guids = interface_guids(s, &d);
            std::printf("  service \"%ls\", class \"%ls\", DeviceInterfaceGUIDs \"%ls\"\n",
                        service.c_str(), cls.c_str(), guids.c_str());
            pass = check(_wcsicmp(service.c_str(), L"WinUSB") == 0, "driver is WinUSB") && pass;
            pass = check(IsEqualGUID(d.ClassGuid, kUsbDeviceClass) != FALSE, "class is USBDevice") && pass;
            pass = check(_wcsicmp(guids.c_str(), ppj::kPspInterfaceGuid) == 0, "interface GUID is the app's") && pass;
        } else {
            pass = check(false, "device still there") && pass;
        }
        SetupDiDestroyDeviceInfoList(s);
    }

    /* 4. Remove the test device. */
    {
        HDEVINFO s = SetupDiCreateDeviceInfoList(nullptr, nullptr);
        SP_DEVINFO_DATA d;
        bool removed = open_device(s, id, &d) && SetupDiCallClassInstaller(DIF_REMOVE, s, &d);
        if (!removed)
            std::printf("  remove error 0x%08lX\n", GetLastError());
        check(removed, "test device removed");
        SetupDiDestroyDeviceInfoList(s);
    }

    print_log();
    std::printf("%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
