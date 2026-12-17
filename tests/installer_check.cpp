/*
 * Windows-only check of the plugin installer against a folder that stands in
 * for a memory stick. It never looks for real drives.
 *
 *   installer_check.exe <folder\> <psp-projector.prx>
 *
 * Build (inside the psp-projector-pc container):
 *   x86_64-w64-mingw32-g++-posix -std=c++17 -O1 -static -municode -I/src/pc/src -I/src/protocol \
 *       /src/tests/installer_check.cpp /src/pc/src/installer.cpp /src/pc/src/core/util.cpp -o installer_check.exe
 */
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "installer.h"

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3) {
        std::fwprintf(stderr, L"usage: installer_check <folder> <prx>\n");
        return 2;
    }
    std::vector<char> prx;
    HANDLE f = CreateFileW(argv[2], GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return 2;
    prx.resize(GetFileSize(f, nullptr));
    DWORD got = 0;
    ReadFile(f, prx.data(), (DWORD)prx.size(), &got, nullptr);
    CloseHandle(f);
    if (got != prx.size() || prx.empty())
        return 2;

    ppj::PspDrive d;
    d.root = argv[1];
    std::wstring err;
    bool ok = ppj::install_plugin(d, prx.data(), prx.size(), &err);
    std::wprintf(L"%ls%ls\n", ok ? L"OK" : L"FAILED: ", err.c_str());
    return ok ? 0 : 1;
}
