#include "pro.h"

#include <windows.h>
#include <shlobj.h>

#include <ctime>
#include <string>

#include "core/entitlement.h"
#include "log.h"

namespace ppj {

namespace {

/* The licence service's public key (Ed25519). Only the service can sign. */
const uint8_t kPublicKey[32] = {
    0x51, 0x98, 0x72, 0x08, 0xfe, 0x22, 0x04, 0xcf, 0x9e, 0x38, 0xab, 0x04, 0xa2, 0xed, 0xda, 0x24,
    0xd7, 0xe1, 0xdf, 0x63, 0xea, 0x1e, 0x1c, 0x25, 0x4e, 0x83, 0x72, 0x7a, 0x27, 0x28, 0xef, 0xfe,
};

const char kUpscaling[] = "project.upscaling";
const char kFrameGeneration[] = "project.frame-generation";

/* The whole file, if it is there and small. */
bool read_file(const std::wstring& path, std::string* out)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    char buf[16384];
    DWORD got = 0;
    bool ok = ReadFile(f, buf, sizeof(buf), &got, nullptr) && got < sizeof(buf);
    CloseHandle(f);
    if (ok)
        out->assign(buf, got);
    return ok;
}

/* What Windows calls this installation; the hub names the PC by it. */
std::string machine_guid()
{
    wchar_t wide[128];
    DWORD bytes = sizeof(wide);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid", RRF_RT_REG_SZ,
                     nullptr, wide, &bytes) != ERROR_SUCCESS)
        return "";
    std::string out;
    for (const wchar_t* p = wide; *p != 0 && out.size() < 100; p++)
        out += (*p < 128) ? (char)*p : '?';
    return out;
}

}  // namespace

bool pro_unlocked_build()
{
#ifdef PPJ_PRO_UNLOCKED
    return true;
#else
    return false;
#endif
}

Pro pro_check()
{
    Pro pro;

    if (pro_unlocked_build()) {
        pro.upscaling = pro.frame_generation = pro.found = true;
        return pro;
    }
    wchar_t dir[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, dir)))
        return pro;
    std::string text, guid = machine_guid();
    if (guid.empty() || !read_file(std::wstring(dir) + L"\\Raven Suite\\entitlement.json", &text))
        return pro;
    pro.found = true;
    Entitlement e = check_entitlement(text, device_id(guid), (int64_t)std::time(nullptr), kPublicKey);
    pro.expired = e.why == Entitlement::Why::Expired;
    pro.upscaling = e.has(kUpscaling);
    pro.frame_generation = e.has(kFrameGeneration);
    log("pro: entitlement %s (%d); upscaling %d, frame generation %d", e.valid() ? "good" : "not good",
        (int)e.why, (int)pro.upscaling, (int)pro.frame_generation);
    return pro;
}

}  // namespace ppj
