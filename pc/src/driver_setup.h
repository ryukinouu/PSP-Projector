/*
 * Sets up a driver for the PSP's stream device ("PSP Type B",
 * USB\VID_054C&PID_01C9) on a PC that has none, so that users do not need a
 * tool like Zadig.
 *
 * The driver is WinUSB, which is part of every Windows 10 and 11
 * (winusb.sys and %WINDIR%\INF\winusb.inf, signed by Microsoft), so nothing
 * is downloaded. That INF only lists devices that announce themselves as
 * WinUSB devices, which the PSP does not, so the driver is chosen for the
 * device explicitly. Device Manager does the same after "Let me pick from a
 * list" -> "Universal Serial Bus devices" -> "WinUsb Device". The device
 * interface the app opens is registered under kPspInterfaceGuid.
 *
 * The choice belongs to one device instance. Windows makes a new instance
 * when the PSP is plugged into another USB port; the app then offers the
 * setup again.
 *
 * Installing a driver needs administrator rights, so the window starts a
 * second copy of the app with "--install-winusb" through Windows' permission
 * prompt (UAC). That copy does the work without a window and reports through
 * its exit code.
 */
#pragma once

#include <windows.h>

#include <string>

namespace ppj {

/* Exit codes of "PSP-Projector.exe --install-winusb". Any other value is the
   Windows error code of the step that failed. */
const DWORD kDriverOk = 0;
const DWORD kDriverNoDevice = 0x20000001;   /* no PSP without a driver is plugged in */
const DWORD kDriverReboot = 0x20000002;     /* installed; Windows wants a restart    */
const DWORD kDriverNoInf = 0x20000003;      /* this Windows has no winusb.inf        */
const DWORD kDriverNoEntry = 0x20000004;    /* winusb.inf lacks "WinUsb Device"      */
const DWORD kDriverNotBound = 0x20000005;   /* Windows reported success, but the
                                               device does not use WinUSB           */

/* Device interface under which WinUSB registers the PSP for the app. */
extern const wchar_t kPspInterfaceGuid[];

/* ---- window side ---- */

/* Starts the elevated helper and returns its process handle. Returns null
   with *error = ERROR_CANCELLED if the user declined Windows' prompt. */
HANDLE driver_setup_start(HWND owner, DWORD* error);

/* What to tell the user about a helper exit code (not used for kDriverOk). */
std::wstring driver_setup_message(DWORD code);

/* ---- elevated side ---- */

/* "--install-winusb": sets up WinUSB for every plugged-in PSP stream device
   that has no driver. Returns the exit code. */
DWORD driver_setup_main();

/* Installs WinUSB on one device instance, whatever its hardware ID.
   Returns kDriverOk or an error. Used by driver_setup_main and by the test
   tool tests/driver_check.cpp. */
DWORD install_winusb(const std::wstring& instance_id, bool* reboot);

}  // namespace ppj
