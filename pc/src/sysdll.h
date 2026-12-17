/*
 * Functions from Windows DLLs that are not "known DLLs" (d2d1, dwrite, dwmapi,
 * winusb, newdev, cfgmgr32) are looked up at run time, from System32 only.
 *
 * Linked normally, Windows would look for those DLLs next to PSP-Projector.exe
 * first, often the Downloads folder. That matters most when the app runs with
 * administrator rights to set up the USB driver (driver_setup.h).
 */
#pragma once

#include <windows.h>

namespace ppj {

inline FARPROC system_proc(const wchar_t* dll, const char* name)
{
    HMODULE m = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m != nullptr ? GetProcAddress(m, name) : nullptr;
}

/* The function, or null if the DLL or the function is missing. */
template <typename F>
F system_fn(const wchar_t* dll, const char* name)
{
    return reinterpret_cast<F>(reinterpret_cast<void*>(system_proc(dll, name)));
}

}  // namespace ppj
