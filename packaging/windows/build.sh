#!/bin/bash
# Packs the launcher for Windows, from Linux: packaging/windows/build.sh <output folder>
#
# Cross-compiles with llvm-mingw, and carries the Windows build of that same
# compiler so that players can compile their own copy of the game. Nothing from
# the game is included. Makes OceanCrab-windows.zip and, when makensis is on the
# PATH, OceanCrab-Setup.exe.
set -euo pipefail

source_dir=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$1"
out=$(cd "$1" && pwd)
tools="$out/tools"
app="$out/OceanCrab"
mkdir -p "$tools"

LLVM=20261202
LLVM_URL=https://github.com/mstorsjo/llvm-mingw/releases/download/$LLVM
SDL=2.32.10
SDL_URL=https://github.com/libsdl-org/SDL/releases/download/release-$SDL

fetch() {  # <url> <sha256>
    local file
    file="$tools/$(basename "$1")"
    [ -f "$file" ] || curl -fsSL -o "$file" "$1"
    echo "$2  $file" | sha256sum -c --quiet
}
fetch $LLVM_URL/llvm-mingw-$LLVM-ucrt-ubuntu-22.04-x86_64.tar.xz a6e2251b0e80035795726afe6b8f5be7c095826ff28434188ce18c4b82f0802b
fetch $LLVM_URL/llvm-mingw-$LLVM-ucrt-x86_64.zip 89853ceeae5863c9e69b13576d0da910b586aff5b250a3a4c2951cd71b497158
fetch $SDL_URL/SDL2-devel-$SDL-mingw.tar.gz 83a5d74012311edc3c0d40ea6faecbe57ad692aa033fa5dc273cc937e3938ff2

host="$tools/llvm-mingw-$LLVM-ucrt-ubuntu-22.04-x86_64"
guest="$tools/llvm-mingw-$LLVM-ucrt-x86_64"
sdl="$tools/SDL2-$SDL"
[ -d "$host" ] || tar -C "$tools" -xf "$host.tar.xz"
[ -d "$guest" ] || python3 -I -m zipfile -e "$guest.zip" "$tools"
[ -d "$sdl" ] || tar -C "$tools" -xf "$tools/SDL2-devel-$SDL-mingw.tar.gz"

# The launcher's media (the disc's XMB animation and music, the movie player).
ffmpeg="$tools/ffmpeg"
[ -f "$ffmpeg/lib/pkgconfig/libavcodec.pc" ] || "$source_dir/packaging/ffmpeg/build.sh" "$ffmpeg" mingw "$host"
export PKG_CONFIG_LIBDIR="$ffmpeg/lib/pkgconfig" PKG_CONFIG_PATH=

cmake -S "$source_dir" -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$source_dir/packaging/windows/llvm-mingw.cmake" -DLLVM_MINGW="$host" -DSDL2_MINGW="$sdl" \
    -DFFMPEG_MINGW="$ffmpeg" -DSDL2_DIR="$sdl/x86_64-w64-mingw32/lib/cmake/SDL2" -DOCEANCRAB_FFMPEG=ON \
    -DPSPRECOMP_PROFILE=spongebob -DSPONGEBOB_LAUNCHER=ON -DPSPRECOMP_BUILD_TESTS=OFF
cmake --build "$out/build"
rm -rf "$app"
cmake --install "$out/build" --prefix "$app"
"$host"/bin/x86_64-w64-mingw32-strip "$app/OceanCrab.exe" "$app/engine/"*.exe
cp "$host"/x86_64-w64-mingw32/bin/{libc++,libunwind}.dll "$app/engine/"
cp "$ffmpeg"/bin/{avcodec,avformat,avutil,swscale,swresample}-*.dll "$app/"

# --- the compiler ---
kit="$app/toolchain"
mkdir -p "$kit/bin" "$kit/lib/clang" "$kit/x86_64-w64-mingw32"
# bin/clang++.exe is a wrapper there: take the compiler itself.
clang=$(find "$guest/bin" -regex '.*/clang-[0-9]+\.exe' | head -1)
cp "$clang" "$kit/bin/clang++.exe"
cp "$guest/bin/ld.lld.exe" "$kit/bin/"
for library in "$guest"/bin/*.dll; do
    case $(basename "$library") in
        libpython*|liblldb*|libclang_rt*|libomp*|libclang.dll) ;;
        *) cp "$library" "$kit/bin/" ;;
    esac
done
version=$(basename "$(find "$guest/lib/clang" -mindepth 1 -maxdepth 1 -type d)")
mkdir -p "$kit/lib/clang/$version/lib/windows"
cp -r "$guest/lib/clang/$version/include" "$kit/lib/clang/$version/"
cp "$guest/lib/clang/$version/lib/windows/libclang_rt.builtins-x86_64.a" "$kit/lib/clang/$version/lib/windows/"
cp -r "$guest/include" "$kit/"
cp -r "$guest/x86_64-w64-mingw32/lib" "$kit/x86_64-w64-mingw32/"
[ ! -e "$guest/x86_64-w64-mingw32/include" ] || cp -r "$guest/x86_64-w64-mingw32/include" "$kit/x86_64-w64-mingw32/"

mkdir -p "$app/licenses"
cp "$source_dir/LICENSE" "$source_dir/packaging/windows/THIRD_PARTY.md" "$app/licenses/"
[ ! -f "$guest/LICENSE.TXT" ] || cp "$guest/LICENSE.TXT" "$app/licenses/llvm-mingw.txt"
cp "$ffmpeg.src"/ffmpeg-*/COPYING.LGPLv2.1 "$app/licenses/ffmpeg.txt"

(cd "$out" && rm -f OceanCrab-windows.zip && cmake -E tar cf OceanCrab-windows.zip --format=zip OceanCrab)
if command -v makensis >/dev/null; then
    version=$(sed -n 's/^set(OCEANCRAB_VERSION "\(.*\)")/\1/p' "$source_dir/profiles/spongebob/CMakeLists.txt")
    makensis -V2 -DVERSION="$version" -DAPP="$app" -DOUT="$out/OceanCrab-Setup.exe" "$source_dir/packaging/windows/installer.nsi"
else
    echo "No makensis: the installer was not made."
fi
