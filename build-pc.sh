#!/bin/sh
# Runs inside the psp-projector-pc container. /src = project (read-only), /out = dist.
# Needs dist/psp-projector.prx (run the plugin build first): it is embedded in the exe.
# VERSION (e.g. 0.3.0) is stamped into the About box and the exe's properties; default "dev".
set -e
VERSION="${VERSION:-dev}"
case "$VERSION" in
  *[!0-9A-Za-z.+\ -]*) echo "build-pc.sh: unusable VERSION: $VERSION" >&2; exit 2 ;;
esac
NUM=$(echo "$VERSION" | sed -n 's/^\([0-9]\{1,5\}\)\.\([0-9]\{1,5\}\)\.\([0-9]\{1,5\}\).*/\1,\2,\3,0/p')
rm -rf /tmp/b
mkdir -p /tmp/b
cp -r /src/pc /src/protocol /tmp/b/
cp /out/psp-projector.prx /tmp/b/pc/res/psp-projector.prx
cat > /tmp/b/pc/src/version.h <<VERSION_H
#pragma once
#define PPJ_APP_VERSION "$VERSION"
#define PPJ_APP_VERSION_W L"$VERSION"
#define PPJ_APP_VERSION_NUM ${NUM:-0,0,0,0}
VERSION_H
cd /tmp/b/pc
make -j4
cp PSP-Projector.exe /out/PSP-Projector.exe
ls -la /out/PSP-Projector.exe
