/*
 * Puts the plugin on a PSP memory stick that Windows has mounted (PSP in
 * "USB Connection" mode) and enables it in the custom firmware's plugin list.
 *
 * Only two files on the memory stick are ever written:
 *   <drive>\SEPLUGINS\psp-projector.prx
 *   <drive>\SEPLUGINS\PLUGINS.TXT   (the previous version is kept as
 *                                    PLUGINS.TXT.psp-projector-backup)
 */
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace ppj {

struct PspDrive {
    std::wstring root;          /* e.g. L"E:\\"                             */
    bool plugin_present = false;/* some version of the plugin is there      */
    bool plugin_current = false;/* it is exactly this app's version         */
    bool enabled = false;       /* PLUGINS.TXT loads it for games           */

    bool ready() const { return plugin_current && enabled; }
};

/* Removable drives that look like a PSP memory stick. */
std::vector<PspDrive> find_psp_drives(const void* prx, size_t prx_size);

/* Install or update. On failure returns false and explains in *error. */
bool install_plugin(const PspDrive& drive, const void* prx, size_t prx_size, std::wstring* error);

}  // namespace ppj
