#include "installer.h"

#include <windows.h>

#include <cstring>

#include "core/util.h"

namespace ppj {

namespace {

bool dir_exists(const std::wstring& p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool file_exists(const std::wstring& p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* Read a whole (small) file. False if it cannot be read or is too large. */
bool read_file(const std::wstring& p, std::string* out)
{
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart <= 4 * 1024 * 1024;
    if (ok) {
        out->resize((size_t)size.QuadPart);
        DWORD got = 0;
        ok = out->empty() ||
             (ReadFile(f, &(*out)[0], (DWORD)out->size(), &got, nullptr) && got == out->size());
    }
    CloseHandle(f);
    return ok;
}

/* Write via a temporary file so a failure never leaves half a file behind. */
bool write_file(const std::wstring& p, const void* data, size_t size)
{
    std::wstring tmp = p + L".psp-projector-tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    DWORD put = 0;
    bool ok = WriteFile(f, data, (DWORD)size, &put, nullptr) && put == size && FlushFileBuffers(f);
    CloseHandle(f);
    if (ok)
        ok = MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok)
        DeleteFileW(tmp.c_str());
    return ok;
}

std::wstring plugin_dir(const std::wstring& root) { return root + L"SEPLUGINS"; }
std::wstring plugin_path(const std::wstring& root) { return root + L"SEPLUGINS\\psp-projector.prx"; }
std::wstring list_path(const std::wstring& root) { return root + L"SEPLUGINS\\PLUGINS.TXT"; }

}  // namespace

std::vector<PspDrive> find_psp_drives(const void* prx, size_t prx_size)
{
    std::vector<PspDrive> out;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(mask & (1u << i)))
            continue;
        std::wstring root;
        root += (wchar_t)(L'A' + i);
        root += L":\\";
        if (GetDriveTypeW(root.c_str()) != DRIVE_REMOVABLE)
            continue;
        /* Every PSP memory stick has a PSP folder at its top level. */
        UINT old = SetErrorMode(SEM_FAILCRITICALERRORS);
        bool is_psp = dir_exists(root + L"PSP");
        SetErrorMode(old);
        if (!is_psp)
            continue;

        PspDrive d;
        d.root = root;
        std::string have;
        if (file_exists(plugin_path(root))) {
            d.plugin_present = true;
            d.plugin_current = read_file(plugin_path(root), &have) && have.size() == prx_size &&
                               std::memcmp(have.data(), prx, prx_size) == 0;
        }
        std::string list;
        if (read_file(list_path(root), &list))
            d.enabled = plugins_txt_is_enabled(list);
        out.push_back(d);
    }
    return out;
}

bool install_plugin(const PspDrive& drive, const void* prx, size_t prx_size, std::wstring* error)
{
    const std::wstring& root = drive.root;

    if (prx == nullptr || prx_size == 0) {
        *error = L"This copy of PSP-Projector does not contain the plugin file.";
        return false;
    }
    if (!dir_exists(root + L"PSP")) {
        *error = L"The memory stick is no longer available.";
        return false;
    }
    if (!dir_exists(plugin_dir(root)) && !CreateDirectoryW(plugin_dir(root).c_str(), nullptr)) {
        *error = L"Could not create the SEPLUGINS folder on the memory stick.";
        return false;
    }

    if (!write_file(plugin_path(root), prx, prx_size)) {
        *error = L"Could not copy the plugin to the memory stick. Is it full or write-protected?";
        return false;
    }
    std::string check;
    if (!read_file(plugin_path(root), &check) || check.size() != prx_size ||
        std::memcmp(check.data(), prx, prx_size) != 0) {
        *error = L"The plugin was copied but does not read back correctly. The memory stick may be faulty.";
        return false;
    }

    std::string list;
    bool had_list = file_exists(list_path(root));
    if (had_list && !read_file(list_path(root), &list)) {
        *error = L"Could not read PLUGINS.TXT on the memory stick.";
        return false;
    }
    std::string updated = plugins_txt_enable(list);
    if (updated != list) {
        if (had_list) {
            std::wstring backup = list_path(root) + L".psp-projector-backup";
            if (!file_exists(backup) && !write_file(backup, list.data(), list.size())) {
                *error = L"Could not back up PLUGINS.TXT, so it was left unchanged.";
                return false;
            }
        }
        if (!write_file(list_path(root), updated.data(), updated.size())) {
            *error = L"Could not update PLUGINS.TXT on the memory stick.";
            return false;
        }
    }
    return true;
}

}  // namespace ppj
