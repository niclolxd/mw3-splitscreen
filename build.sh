#!/bin/sh
# Builds mw3ss.dll (the mod) and mw3ss.exe (the launcher) with llvm-mingw (https://github.com/mstorsjo/llvm-mingw).
# LLVM_MINGW can point at the toolchain folder; default C:/Tools/llvm-mingw-*.
set -e
cd "$(dirname "$0")"
BIN=${LLVM_MINGW:-$(ls -d /c/Tools/llvm-mingw-* | head -1)}/bin
FLAGS="-std=c++20 -O2 -Wall -static -s"
OUT=build
# "sh build.sh test": extra commands for testing (wave skipping), in build/test only; never packaged
[ "$1" = test ] && OUT=build/test && FLAGS="$FLAGS -DMW3SS_TEST"
mkdir -p "$OUT"
"$BIN/x86_64-w64-mingw32-clang++" $FLAGS -shared -o "$OUT/mw3ss.dll" src/mw3ss.cpp -lhid -lsetupapi -lole32 -luuid -lwindowscodecs
"$BIN/x86_64-w64-mingw32-clang++" $FLAGS -mwindows -municode -o "$OUT/mw3ss.exe" src/launcher.cpp
ls -la "$OUT/"
