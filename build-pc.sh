#!/bin/sh
# Runs inside the psp-projector-pc container. /src = project (read-only), /out = dist.
# Needs dist/psp-projector.prx (run the plugin build first): it is embedded in the exe.
set -e
rm -rf /tmp/b
mkdir -p /tmp/b
cp -r /src/pc /src/protocol /tmp/b/
cp /out/psp-projector.prx /tmp/b/pc/res/psp-projector.prx
cd /tmp/b/pc
make -j4
cp PSP-Projector.exe /out/PSP-Projector.exe
ls -la /out/PSP-Projector.exe
