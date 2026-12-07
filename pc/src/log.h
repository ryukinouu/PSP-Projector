/*
 * Optional diagnostic log, switched on with "PSP-Projector.exe --log".
 * Written to %APPDATA%\PSP-Projector\log.txt (replaced at every start); the
 * driver setup helper writes driver-setup-log.txt next to it.
 * When it is off, log() costs one branch.
 */
#pragma once

namespace ppj {

void log_enable(const wchar_t* file_name = L"log.txt");
bool log_enabled();
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void log(const char* fmt, ...);

}  // namespace ppj
