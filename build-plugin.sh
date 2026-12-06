#!/bin/sh
# Runs inside the pspdev/pspdev container. /src = project (read-only), /out = dist.
set -e
rm -rf /tmp/b
mkdir -p /tmp/b
cp -r /src/plugin /src/protocol /tmp/b/
cd /tmp/b/plugin
make
psp-size psp-projector.elf
cp psp-projector.prx /out/psp-projector.prx
cp psp-projector.elf /out/psp-projector.elf
