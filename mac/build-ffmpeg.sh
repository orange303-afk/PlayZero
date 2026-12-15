#!/bin/zsh
# Builds a compact audio-focused FFmpeg (shared) for macOS arm64 with
# libopenmpt (trackers) and libgme (game music) enabled, into third_party/ffmpeg-mac.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export PATH="/opt/homebrew/bin:/opt/homebrew/sbin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:$PATH"
BREW_PREFIX="${HOMEBREW_PREFIX:-/opt/homebrew}"
FFMPEG_VERSION="${FFMPEG_VERSION:-8.1.2}"
PREFIX="$ROOT/third_party/ffmpeg-mac"
BUILD="$ROOT/build-mac"
SRC="$BUILD/ffmpeg-$FFMPEG_VERSION"
TARBALL="$BUILD/ffmpeg-$FFMPEG_VERSION.tar.xz"

for pkg in libopenmpt libgme vorbis opus lame; do
  if [[ ! -f "$BREW_PREFIX/lib/pkgconfig/$pkg.pc" ]]; then
    echo "Missing Homebrew package providing $pkg.pc (brew install libopenmpt game-music-emu libvorbis opus lame)" >&2
    exit 1
  fi
done

mkdir -p "$BUILD" "$ROOT/third_party"
if [[ ! -f "$SRC/configure" ]]; then
  echo "Downloading FFmpeg $FFMPEG_VERSION..."
  curl -L --fail --retry 3 -o "$TARBALL" "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz"
  tar -xf "$TARBALL" -C "$BUILD"
fi

export PKG_CONFIG_PATH="$BREW_PREFIX/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
cd "$SRC"
echo "Configuring FFmpeg $FFMPEG_VERSION..."
./configure \
  --prefix="$PREFIX" \
  --cc=clang --cxx=clang++ \
  --enable-shared --disable-static \
  --disable-doc --disable-programs --disable-network \
  --disable-avdevice --disable-avfilter --disable-swscale \
  --disable-encoders --disable-muxers --disable-filters --disable-devices --disable-hwaccels \
  --disable-autodetect \
  --enable-zlib \
  --enable-libopenmpt --enable-libgme \
  --enable-libvorbis --enable-libopus --enable-libmp3lame \
  --extra-cflags="-I$BREW_PREFIX/include -mmacosx-version-min=13.0" \
  --extra-ldflags="-L$BREW_PREFIX/lib -mmacosx-version-min=13.0" \
  > "$BUILD/ffmpeg-configure.log" 2>&1 || { tail -40 "$BUILD/ffmpeg-configure.log"; exit 1; }

echo "Building FFmpeg (this takes a few minutes)..."
make -j"$(sysctl -n hw.ncpu)" > "$BUILD/ffmpeg-make.log" 2>&1 || { tail -40 "$BUILD/ffmpeg-make.log"; exit 1; }
make install > "$BUILD/ffmpeg-install.log" 2>&1
echo "Installed FFmpeg $FFMPEG_VERSION to $PREFIX"
ls -lh "$PREFIX/lib" | head -20
