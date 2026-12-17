/*
 * Raven Suite's own folder, where the hub and the apps leave each other
 * notes (the note of the running game is one: core/presence.h).
 */
#pragma once

#include <string>

namespace ppj {

/* %APPDATA%\Raven Suite, whether it is there or not; empty if Windows does
   not say where it would be. */
std::wstring hub_dir();

}  // namespace ppj
