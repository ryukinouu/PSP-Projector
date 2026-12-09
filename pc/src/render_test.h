/*
 * "PSP-Projector.exe --render-test FOLDER": the Direct3D picture tried
 * without a window or a PSP (render_test.cpp).
 */
#pragma once

namespace ppj {

/* Returns the process's exit code: 0 when everything could be drawn. */
int render_test_main(const wchar_t* command_line);

}  // namespace ppj
