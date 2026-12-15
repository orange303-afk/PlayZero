#!/bin/zsh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export PATH="/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:/Applications/CMake.app/Contents/bin:$PATH"

BREW_PREFIX="${HOMEBREW_PREFIX:-/opt/homebrew}"
if [[ ! -f "$BREW_PREFIX/include/libavformat/avformat.h" ]]; then
  echo "FFmpeg development headers not found in $BREW_PREFIX/include (brew install ffmpeg)" >&2
  exit 1
fi

BUILD="$ROOT/build-mac"
DIST="$ROOT/dist"
APP="$DIST/PlayZero.app"
rm -rf "$APP"
mkdir -p "$BUILD" "$APP/Contents/MacOS" "$APP/Contents/Resources"

CXX="${CXX:-/usr/bin/clang++}"
ARCH="$(uname -m)"
MIN_OS="26.0"
echo "Building PlayZero for macOS ($ARCH)..."
"$CXX" -std=c++20 -O2 -fobjc-arc -arch "$ARCH" -mmacosx-version-min="$MIN_OS" \
  -I"$ROOT/mac" -I"$BREW_PREFIX/include" \
  "$ROOT/mac/PlayZeroMac.mm" "$ROOT/mac/AudioEngine.mm" \
  -L"$BREW_PREFIX/lib" -Wl,-rpath,"$BREW_PREFIX/lib" \
  -lavcodec -lavformat -lavutil -lswresample \
  -framework Cocoa -framework QuartzCore -framework AudioToolbox -framework AudioUnit -framework CoreAudio -framework CoreFoundation \
  -o "$APP/Contents/MacOS/PlayZero"

# Build application/document icon (.icns) from the supplied triple-play artwork.
ICONSET="$BUILD/playzero.iconset"
rm -rf "$ICONSET"
mkdir -p "$ICONSET"
MASTER="$ROOT/resources/playzero-file-master.png"
for size in 16 32 128 256 512; do
  /usr/bin/sips -z "$size" "$size" "$MASTER" --out "$ICONSET/icon_${size}x${size}.png" >/dev/null
  dbl=$((size * 2))
  /usr/bin/sips -z "$dbl" "$dbl" "$MASTER" --out "$ICONSET/icon_${size}x${size}@2x.png" >/dev/null
done
/usr/bin/iconutil -c icns "$ICONSET" -o "$APP/Contents/Resources/playzero-file.icns"

# Bundle FFmpeg and its Homebrew dependencies into Contents/Frameworks.
/usr/bin/python3 "$ROOT/mac/bundle_deps.py" "$APP"

cp "$ROOT/mac/Info.plist" "$APP/Contents/Info.plist"
echo -n "APPL????" > "$APP/Contents/PkgInfo"
if [[ -f "$ROOT/README.md" ]]; then cp "$ROOT/README.md" "$APP/Contents/Resources/README.md"; fi
if [[ -f "$ROOT/FFmpeg-LICENSE.txt" ]]; then cp "$ROOT/FFmpeg-LICENSE.txt" "$APP/Contents/Resources/FFmpeg-LICENSE.txt"; fi

# Ad-hoc sign the bundled dylibs and the app for Apple Silicon.
for f in "$APP"/Contents/Frameworks/*.dylib; do
  [[ -f "$f" ]] && codesign --force --sign - "$f" >/dev/null 2>&1 || true
done
codesign --force --sign - "$APP" >/dev/null 2>&1 || true

echo "Built: $APP"
/usr/bin/file "$APP/Contents/MacOS/PlayZero"
