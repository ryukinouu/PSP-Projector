#!/bin/sh
# Runs inside the psp-projector-pc container. /src = project (read-only), /out = dist.
# Builds the Windows-only checks that need no administrator rights: installer_check.exe.
set -e
x86_64-w64-mingw32-g++-posix -std=c++17 -O1 -static -municode -DUNICODE -D_UNICODE \
    -I/src/pc/src -I/src/protocol \
    /src/tests/installer_check.cpp /src/pc/src/installer.cpp /src/pc/src/core/util.cpp \
    -o /out/installer_check.exe
ls -la /out/installer_check.exe
