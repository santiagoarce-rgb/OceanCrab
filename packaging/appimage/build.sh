#!/bin/bash
# Packs the launcher as an AppImage: packaging/appimage/build.sh <output folder>
#
# The AppImage carries the engine, the translator (psp_recomp) and a C++ compiler
# (clang + lld + standard headers), and nothing from the game. Run it on the oldest
# distribution to support: the result needs that glibc or a newer one.
#
#   CLANG, LLD      the compiler to bundle (default: clang++ and ld.lld on the PATH)
#   SDL2_LIBRARY    a libSDL2 to bundle (default: the player's system one)
#   APPIMAGETOOL    appimagetool (default: on the PATH; without it, only the AppDir)
#   FFMPEG          a folder with a small FFmpeg (default: packaging/ffmpeg/build.sh makes one)
set -euo pipefail

source_dir=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$1"
out=$(cd "$1" && pwd)
app="$out/OceanCrab.AppDir"
usr="$app/usr"
CLANG=$(readlink -f "$(command -v "${CLANG:-clang++}")")
LLD=$(readlink -f "$(command -v "${LLD:-ld.lld}")")

# The launcher's media (the disc's XMB animation and music, the movie player):
# our own small FFmpeg, not the system's, which needs a long list of libraries.
ffmpeg=${FFMPEG:-$out/ffmpeg}
[ -f "$ffmpeg/lib/pkgconfig/libavcodec.pc" ] || "$source_dir/packaging/ffmpeg/build.sh" "$ffmpeg"
export PKG_CONFIG_PATH="$ffmpeg/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"

cmake -S "$source_dir" -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSPRECOMP_PROFILE=spongebob \
    -DSPONGEBOB_LAUNCHER=ON -DPSPRECOMP_BUILD_TESTS=OFF -DCMAKE_INSTALL_PREFIX=/usr -DOCEANCRAB_FFMPEG=ON
cmake --build "$out/build"
rm -rf "$app"
DESTDIR="$app" cmake --install "$out/build" --strip

# --- the compiler ---
tools="$usr/toolchain"
mkdir -p "$tools/bin" "$tools/lib" "$usr/lib"
install -m755 "$CLANG" "$tools/bin/clang"
ln -s clang "$tools/bin/clang++"
install -m755 "$LLD" "$tools/bin/lld"
ln -s lld "$tools/bin/ld.lld"
# Their libraries, but the ones every system has: an older libc would not start.
for library in $(ldd "$CLANG" "$LLD" | awk '/=> \// { print $3 }' | sort -u); do
    case $(basename "$library") in
        libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|librt.so.*|ld-linux*|libstdc++.so.*|libgcc_s.so.*) ;;
        *) cp -L "$library" "$tools/lib/" ;;
    esac
done
strip "$tools/bin/clang" "$tools/bin/lld" 2>/dev/null || true
strip --strip-unneeded "$tools"/lib/*.so* 2>/dev/null || true

# Standard headers: only the ones the generated code reads, under their own paths.
resources=$("$CLANG" -print-resource-dir)
resource_copy="$tools/lib/clang/$(basename "$resources")/include"
mkdir -p "$(dirname "$resource_copy")"
cp -rL "$resources/include" "$resource_copy"
stub="$out/stub.cpp"
printf '#include <%s>\n' psprecomp/runtime.hpp psprecomp/guest_memory.hpp bit cmath cstdint limits > "$stub"
# Some headers are only read when optimizing, or for newer processors.
for flags in "" "-O1 -DNDEBUG -fPIC" "-O1 -DNDEBUG -fPIC -march=x86-64-v2" "-O1 -DNDEBUG -fPIC -march=x86-64-v4"; do
    "$CLANG" -std=c++20 $flags -I"$source_dir/include" -M "$stub"
done | tr -d '\\' | tr ' ' '\n' | sort -u | while read -r header; do
    [ -f "$header" ] || continue
    path=$(realpath -s "$header")
    folder=$(realpath "$(dirname "$header")")
    case $folder in "$source_dir"/*|"$out"*|"$(realpath "$resources")"/*) continue ;; esac
    mkdir -p "$tools/headers$folder"
    cp -L "$path" "$tools/headers$folder/"
done
{
    echo -nostdinc
    "$CLANG" -std=c++20 -v -E -x c++ /dev/null 2>&1 >/dev/null |
        sed -n '/#include <...>/,/End of search/p' | grep '^ ' | while read -r folder; do
        folder=$(realpath "$folder")
        if [ "$folder" = "$(realpath "$resources/include")" ]; then
            printf -- '-isystem\n@TOOLCHAIN@/lib/clang/%s/include\n' "$(basename "$resources")"
        elif [ -d "$tools/headers$folder" ]; then
            printf -- '-isystem\n@TOOLCHAIN@/headers%s\n' "$folder"
        fi
    done
} > "$tools/flags.txt"

# --- the rest of the AppImage ---
if [ -n "${SDL2_LIBRARY:-}" ]; then cp -L "$SDL2_LIBRARY" "$usr/lib/libSDL2-2.0.so.0"; fi
for library in libavcodec libavformat libavutil libswscale libswresample; do
    soname=$(objdump -p "$ffmpeg/lib/$library.so" | awk '/SONAME/ { print $2 }')
    cp -L "$ffmpeg/lib/$library.so" "$usr/lib/$soname"
done
strip --strip-unneeded "$usr"/lib/lib{av,sw}*.so* 2>/dev/null || true
mkdir -p "$usr/share/licenses/oceancrab"
cp "$source_dir/LICENSE" "$usr/share/licenses/oceancrab/"
cp "$source_dir/packaging/appimage/THIRD_PARTY.md" "$usr/share/licenses/oceancrab/"
cp "${ffmpeg}.src"/ffmpeg-*/COPYING.LGPLv2.1 "$usr/share/licenses/oceancrab/ffmpeg.txt" 2>/dev/null || true
cp "$source_dir/packaging/appimage/oceancrab.desktop" "$source_dir/packaging/appimage/oceancrab.png" "$app/"
ln -s oceancrab.png "$app/.DirIcon"
ln -s usr/bin/OceanCrab "$app/AppRun"

# The bundled compiler must be able to read the headers it came with.
LD_LIBRARY_PATH="$tools/lib" "$tools/bin/clang++" $(sed "s|@TOOLCHAIN@|$tools|" "$tools/flags.txt") -std=c++20 -O1 -DNDEBUG -fPIC -march=native \
    -I"$source_dir/include" -fsyntax-only "$stub"

appimagetool=${APPIMAGETOOL:-$(command -v appimagetool || true)}
if [ -z "$appimagetool" ]; then
    echo "AppDir ready: $app (no appimagetool: not packed)"
    exit 0
fi
ARCH=x86_64 "$appimagetool" --comp zstd "$app" "$out/OceanCrab-x86_64.AppImage"
