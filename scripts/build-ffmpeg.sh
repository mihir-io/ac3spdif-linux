#!/bin/bash
# Optional native libavcodec build, kept separate from distribution libraries.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
build=${BUILD_DIR:-"$root/build-hd"}
mkdir -p "$build"
build=$(cd "$build" && pwd)
prefix="$build/ffmpeg"
version=8.1.4
archive=${FFMPEG_ARCHIVE:-"$build/ffmpeg-$version.tar.xz"}
sha256=8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac

if [[ ! -f "$archive" ]]; then
    curl -fL "https://ffmpeg.org/releases/ffmpeg-$version.tar.xz" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
printf '%s  %s\n' "$sha256" "$archive" | sha256sum -c -
tar -xJf "$archive" -C "$build"
cd "$build/ffmpeg-$version"
cp "$root"/ffmpeg/dtshdma{.h,.c,enc.c} libavcodec/
sed -i '/^extern const FFCodec ff_dca_encoder;/a extern const FFCodec ff_dtshdma_encoder;' libavcodec/allcodecs.c
echo 'OBJS-$(CONFIG_DTSHDMA_ENCODER) += dtshdma.o dtshdmaenc.o' >> libavcodec/Makefile

./configure --prefix="$prefix" --disable-autodetect --disable-static --enable-shared \
    --disable-programs --disable-doc --disable-network --disable-everything \
    --disable-avdevice --disable-avfilter --disable-swscale \
    --enable-encoder=ac3,eac3,truehd,dca,dtshdma --enable-decoder=ac3,eac3,truehd,dca \
    --enable-muxer=spdif --extra-ldflags="-Wl,-rpath,$prefix/lib"
grep -q '^#define CONFIG_DTSHDMA_ENCODER 1' config_components.h
make -j"${JOBS:-$(nproc)}"
make install

export PKG_CONFIG_PATH="$prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake -S "$root" -B "$build" -G Ninja -DBUILD_APP="${BUILD_APP:-ON}" \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE:-Release}" -DCMAKE_INSTALL_PREFIX="${PREFIX:-$HOME/.local}" \
    -DCMAKE_INSTALL_RPATH="$prefix/lib" -DREQUIRE_NATIVE_DTSHDMA=ON
cmake --build "$build" -j"${JOBS:-$(nproc)}"
ctest --test-dir "$build" --output-on-failure
