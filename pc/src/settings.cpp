#include "settings.h"

#include <shlobj.h>

#include <algorithm>

namespace ppj {

namespace {

const wchar_t kSection[] = L"PSP-Projector";

int clampi(int v, int lo, int hi) { return std::max(lo, std::min(hi, v)); }

}  // namespace

std::wstring Settings::path()
{
    wchar_t dir[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA | CSIDL_FLAG_CREATE, nullptr, SHGFP_TYPE_CURRENT, dir)))
        return L"";
    std::wstring p = std::wstring(dir) + L"\\PSP-Projector";
    CreateDirectoryW(p.c_str(), nullptr);
    return p + L"\\settings.ini";
}

void Settings::load()
{
    std::wstring p = path();
    if (p.empty())
        return;
    auto get = [&](const wchar_t* key, int def) {
        return (int)GetPrivateProfileIntW(kSection, key, def, p.c_str());
    };
    /* Every value is range-checked: the file may be hand-edited or stale. */
    stream.fps_div = clampi(get(L"FpsDivisor", stream.fps_div), 1, 4);
    stream.full_color = get(L"FullColor", stream.full_color) != 0;
    stream.priority = clampi(get(L"Priority", stream.priority), 0, 3);
    stream.use_game_memory = get(L"UseGameMemory", stream.use_game_memory) != 0;
    volume = clampi(get(L"Volume", volume), 0, 100);
    muted = get(L"Muted", muted) != 0;
    sharp = get(L"Sharp", sharp) != 0;
    whole_number = get(L"WholeNumber", whole_number) != 0;
    upscale = clampi(get(L"Upscale", upscale), 0, 2);
    frame_gen = get(L"FrameGeneration", frame_gen) != 0;
    always_on_top = get(L"AlwaysOnTop", always_on_top) != 0;
    show_stats = get(L"ShowStats", show_stats) != 0;
    audio_delay_ms = clampi(get(L"AudioDelayMs", audio_delay_ms), 10, 300);
    win_x = get(L"WindowX", win_x);
    win_y = get(L"WindowY", win_y);
    win_w = clampi(get(L"WindowW", win_w), 0, 16384);
    win_h = clampi(get(L"WindowH", win_h), 0, 16384);
}

void Settings::save() const
{
    std::wstring p = path();
    if (p.empty())
        return;
    auto put = [&](const wchar_t* key, int v) {
        WritePrivateProfileStringW(kSection, key, std::to_wstring(v).c_str(), p.c_str());
    };
    put(L"FpsDivisor", stream.fps_div);
    put(L"FullColor", stream.full_color);
    put(L"Priority", stream.priority);
    put(L"UseGameMemory", stream.use_game_memory);
    put(L"Volume", volume);
    put(L"Muted", muted);
    put(L"Sharp", sharp);
    put(L"WholeNumber", whole_number);
    put(L"Upscale", upscale);
    put(L"FrameGeneration", frame_gen);
    put(L"AlwaysOnTop", always_on_top);
    put(L"ShowStats", show_stats);
    put(L"AudioDelayMs", audio_delay_ms);
    put(L"WindowX", win_x);
    put(L"WindowY", win_y);
    put(L"WindowW", win_w);
    put(L"WindowH", win_h);
}

}  // namespace ppj
