#include "hub.h"

#include <windows.h>
#include <shlobj.h>

namespace ppj {

std::wstring hub_dir()
{
    wchar_t dir[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, dir)))
        return L"";
    return std::wstring(dir) + L"\\Raven Suite";
}

}  // namespace ppj
