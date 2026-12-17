/*
 * Small pure helpers: PNG encoding for screenshots and editing of the
 * custom firmware's plugin list.
 *
 * No Windows dependencies: this file is also built for the unit tests.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ppj {

/*
 * Encode 0xFFRRGGBB pixels as a PNG file image (24-bit RGB, no compression:
 * a PSP frame is small and this keeps the encoder trivially correct).
 */
std::vector<uint8_t> png_encode(const uint32_t* pixels, int width, int height);

/* The line this app adds to ARK-4's PLUGINS.TXT. */
extern const char kPluginLine[];
/* File name of the plugin on the memory stick. */
extern const char kPluginLineHomebrew[];
extern const char kPluginFile[];

/*
 * Return `text` (the contents of PLUGINS.TXT, possibly empty) with the
 * PSP-Projector plugin enabled for retail games and for homebrew. Every other
 * line is kept exactly as it was. An existing PSP-Projector line is switched on
 * rather than duplicated.
 */
std::string plugins_txt_enable(const std::string& text);

/* True if `text` already has the plugin enabled for games and homebrew. */
bool plugins_txt_is_enabled(const std::string& text);

}  // namespace ppj
