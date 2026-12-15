# Bundled third-party software

- **Clang, LLD and LLVM**: Apache License 2.0 with LLVM Exceptions. https://llvm.org
- **GNU C++ Library headers**: GPL 3 with the GCC Runtime Library Exception. https://gcc.gnu.org
- **GNU C Library headers**: LGPL 2.1 or later. https://www.gnu.org/software/libc/
- **SDL 2**: zlib license. https://libsdl.org
- **Dear ImGui**: MIT license. https://github.com/ocornut/imgui
- **FFmpeg** (libavcodec, libavformat, libavutil, libswscale, libswresample): LGPL 2.1 or later, as separate
  shared libraries that can be replaced; built from the unmodified FFmpeg 7.1.1 source
  (https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz) by `packaging/ffmpeg/build.sh` in Ocean Crab's repository,
  which lists the exact configuration. https://ffmpeg.org
- **stb_image**: public domain (or MIT). https://github.com/nothings/stb
- **Roboto** (font): Apache License 2.0.
- Libraries the compiler needs (zlib, zstd, libxml2, libedit, ncurses and others): their own permissive licenses.

Nothing from the game is included.
