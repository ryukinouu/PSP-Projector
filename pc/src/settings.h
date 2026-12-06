/*
 * User settings, kept in %APPDATA%\PSP-Projector\settings.ini.
 */
#pragma once

#include <windows.h>

#include <string>

#include "session.h"

namespace ppj {

struct Settings {
    StreamOptions stream;
    int volume = 100;               /* 0..100                               */
    bool muted = false;
    bool sharp = true;              /* crisp pixels instead of smooth blur  */
    bool whole_number = false;      /* only enlarge by whole factors        */
    bool always_on_top = false;
    bool show_stats = false;
    int audio_delay_ms = 40;
    int win_x = CW_USEDEFAULT, win_y = CW_USEDEFAULT;
    int win_w = 0, win_h = 0;       /* client size; 0 = default             */

    void load();
    void save() const;

private:
    static std::wstring path();
};

}  // namespace ppj
