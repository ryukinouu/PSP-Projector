#pragma once

/* The app's version, shown in the About box and in the exe's properties. build-pc.sh writes this
 * file from $VERSION (the release workflow sets it from the tag, v0.3.0 -> 0.3.0); a build without
 * it says "dev". */
#define PPJ_APP_VERSION "dev"
#define PPJ_APP_VERSION_W L"dev"
#define PPJ_APP_VERSION_NUM 0,0,0,0
