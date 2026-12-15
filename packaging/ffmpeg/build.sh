#!/bin/bash
# A small FFmpeg for the launcher's media (the XMB animation and music, and the
# movie player): packaging/ffmpeg/build.sh <prefix> [mingw <llvm-mingw folder>]
#
# Only what the game's files need: H.264 in MPEG-PS (ICON1.PMF), ATRAC3+ in WAV
# (SND0.AT3) and Bink (the movies), plus swscale and swresample. Shared
# libraries, LGPL 2.1 (no --enable-gpl, no --enable-nonfree), no external
# libraries. The source is kept next to the prefix, in <prefix>.src. nasm, if
# installed, adds the assembly optimizations.
set -euo pipefail

VERSION=7.1.1
SHA256=733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1

mkdir -p "$1"
prefix=$(cd "$1" && pwd)
source="$prefix.src"
mkdir -p "$source"
tarball="$source/ffmpeg-$VERSION.tar.xz"
[ -f "$tarball" ] || curl -fsSL -o "$tarball" "https://ffmpeg.org/releases/ffmpeg-$VERSION.tar.xz"
echo "$SHA256  $tarball" | sha256sum -c --quiet
[ -d "$source/ffmpeg-$VERSION" ] || tar -C "$source" -xf "$tarball"

cross=()
# Without nasm, no assembly: the files are small, plain C is fast enough.
command -v nasm >/dev/null || cross+=(--disable-x86asm)
if [ "${2:-}" = mingw ]; then
    mingw=$(cd "$3" && pwd)
    export PATH="$mingw/bin:$PATH"
    cross+=(--enable-cross-compile --target-os=mingw32 --arch=x86_64 --cross-prefix=x86_64-w64-mingw32-
           --cc=x86_64-w64-mingw32-clang --cxx=x86_64-w64-mingw32-clang++)
fi

build="$source/build-${2:-native}"
mkdir -p "$build"
cd "$build"
"$source/ffmpeg-$VERSION/configure" --prefix="$prefix" "${cross[@]}" \
    --enable-shared --disable-static --disable-programs --disable-doc --disable-network --disable-autodetect \
    --disable-everything --disable-avdevice --disable-avfilter --disable-postproc \
    --enable-avcodec --enable-avformat --enable-swscale --enable-swresample \
    --enable-protocol=file \
    --enable-demuxer=mpegps,wav,bink --enable-parser=h264,hevc \
    --enable-decoder=h264,atrac3p,bink,binkaudio_dct,binkaudio_rdft
# hevc parser: 7.1.1's H.264 SEI code needs aom_film_grain.o, which only HEVC builds.
make -j"$(nproc)"
make install
echo "FFmpeg $VERSION in $prefix"
