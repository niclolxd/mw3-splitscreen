#!/bin/sh
# Builds mw3ss.dll (the mod) and mw3ss.exe (the launcher) with llvm-mingw (https://github.com/mstorsjo/llvm-mingw).
# LLVM_MINGW can point at the toolchain folder; default C:/Tools/llvm-mingw-*.
set -e
cd "$(dirname "$0")"
BIN=${LLVM_MINGW:-$(ls -d /c/Tools/llvm-mingw-* | head -1)}/bin
FLAGS="-std=c++20 -O2 -Wall -static -s"
mkdir -p build
"$BIN/x86_64-w64-mingw32-clang++" $FLAGS -shared -o build/mw3ss.dll src/mw3ss.cpp -lhid -lsetupapi
"$BIN/x86_64-w64-mingw32-clang++" $FLAGS -mwindows -municode -o build/mw3ss.exe src/launcher.cpp
ls -la build/
