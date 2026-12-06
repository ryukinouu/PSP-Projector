/*
 * Optional diagnostic log, switched on with "PSP-Projector.exe --log".
 * Written to %APPDATA%\PSP-Projector\log.txt (replaced at every start).
 * When it is off, log() costs one branch.
 */
#pragma once

namespace ppj {

void log_enable();
bool log_enabled();
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void log(const char* fmt, ...);

}  // namespace ppj
