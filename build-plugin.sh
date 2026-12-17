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

# The plugin that reports the game (plugin 1.2, PPJ_GAME_REPORT) is not the one that is shipped
# yet, but it has to keep building.
rm -rf /tmp/b2
mkdir -p /tmp/b2
cp -r /src/plugin /src/protocol /tmp/b2/
make -C /tmp/b2/plugin GAME_REPORT=1 > /dev/null
echo "The plugin with the game report builds too:"
psp-size /tmp/b2/plugin/psp-projector.elf
