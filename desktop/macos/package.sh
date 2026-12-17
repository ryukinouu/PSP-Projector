#!/bin/sh
# Makes PSP-Projector.app for Apple silicon and Intel Macs in one, and zips it:
#
#   desktop/macos/package.sh OUT      ->  OUT/PSP-Projector-macos.zip (and OUT/PSP-Projector.app)
#
# Runs on a Mac with Xcode's command line tools, Rust with both Apple targets
# (rustup target add aarch64-apple-darwin x86_64-apple-darwin) and python3. Needs the plugin
# (dist/psp-projector.prx, or the file PPJ_PLUGIN names): it is built into the program.
# VERSION (0.5.0) is the version the About message shows; default "dev".
set -eu
# The Pro version is built where its folder (pro/) is in the tree; RAVEN_BASE=1 builds the
# base version there.
features=""
if [ -d "$(dirname "$0")/../../pro/desktop/src" ] && [ "${RAVEN_BASE:-}" != 1 ]; then features="--features pro"; fi

here="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$1"
out="$(cd "$1" && pwd)"
# The number macOS shows for the app: the one in Cargo.toml (build.rs checks a release against it).
number="$(sed -n 's/^version = "\(.*\)"$/\1/p' "$here/Cargo.toml" | head -1)"

cd "$here"
export MACOSX_DEPLOYMENT_TARGET=10.15
for target in aarch64-apple-darwin x86_64-apple-darwin; do
  cargo build --release --locked --target "$target" $features
done
built="${CARGO_TARGET_DIR:-$here/target}"

app="$out/PSP-Projector.app"
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
lipo -create -output "$app/Contents/MacOS/PSP-Projector" \
  "$built/aarch64-apple-darwin/release/PSP-Projector" "$built/x86_64-apple-darwin/release/PSP-Projector"
sed "s/@VERSION@/$number/g" "$here/macos/Info.plist" > "$app/Contents/Info.plist"

# The icon: the app's tile in Raven Suite (tools/make_icon.py draws it), with the room around
# it that icons have on a Mac, in the sizes macOS wants.
icons="$(mktemp -d)/PSP-Projector.iconset"
mkdir -p "$icons"
python3 - "$here/../tools" "$icons/icon_512x512@2x.png" <<'PY'
import sys
sys.dont_write_bytecode = True
sys.path.insert(0, sys.argv[1])
import make_icon
accent, glyph = make_icon.APPS[make_icon.APP]
with open(sys.argv[2], "wb") as f:
    f.write(make_icon.png(1024, make_icon.tile(1024, accent, glyph, margin=100 / 1024)))
PY
for size in 16 32 128 256 512; do
  sips -z "$size" "$size" "$icons/icon_512x512@2x.png" --out "$icons/icon_${size}x${size}.png" > /dev/null
  if [ "$size" != 512 ]; then
    sips -z "$((size * 2))" "$((size * 2))" "$icons/icon_512x512@2x.png" --out "$icons/icon_${size}x${size}@2x.png" > /dev/null
  fi
done
iconutil -c icns -o "$app/Contents/Resources/PSP-Projector.icns" "$icons"

# Signed without a certificate ("ad hoc"): Apple silicon runs nothing unsigned, and with it
# macOS offers "Open Anyway" for an app from outside the App Store.
codesign --force --deep --sign - "$app"
codesign --verify --deep --strict "$app"
rm -f "$out/PSP-Projector-macos.zip"
ditto -c -k --keepParent "$app" "$out/PSP-Projector-macos.zip"
ls -l "$out/PSP-Projector-macos.zip"
