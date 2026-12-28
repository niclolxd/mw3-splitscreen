#!/bin/sh
# package.sh VERSION: builds the mod and makes build/release/mw3-splitscreen-VERSION.zip, one download with everything
# needed in the game folder. IW-Pad (controller support for player 1, GPLv3, by GalvarinoDev) is included unmodified as
# a separate program, with its licence and a link to its source. Stops when test commands or private paths are inside.
set -e
VER=${1:?usage: package.sh VERSION}
IWPAD_VER=v0.1.3
IWPAD_SHA=85c420909d11e1ab0e1863eaa49b3e3f0b98e35376e1b34929fcd1431b28877e
cd "$(dirname "$0")/.."
sh build.sh
V=work/vendor/iw-pad-$IWPAD_VER
if [ ! -f "$V/iw-pad.zip" ]; then
  mkdir -p "$V"
  curl -sSfL -o "$V/iw-pad.zip" "https://github.com/GalvarinoDev/IW-Pad/releases/download/$IWPAD_VER/iw-pad.zip"
fi
echo "$IWPAD_SHA  $V/iw-pad.zip" | sha256sum -c -
rm -rf "$V/x" && mkdir -p "$V/x" && (cd "$V/x" && unzip -q ../iw-pad.zip iw-pad.dll)
R=build/release/mw3-splitscreen-$VER
rm -rf "$R" "$R.zip" && mkdir -p "$R/third-party"
cp build/mw3ss.exe build/mw3ss.dll "$V/x/iw-pad.dll" "$R/"
cp packaging/README.txt "$R/README.txt"
cp packaging/IW-Pad-LICENSE.txt "$R/third-party/IW-Pad-LICENSE.txt"
cat > "$R/third-party/IW-Pad.txt" <<EOF
iw-pad.dll is IW-Pad $IWPAD_VER by GalvarinoDev, included unmodified so player 1 can use a controller.
Licence: GNU GPL v3 (IW-Pad-LICENSE.txt in this folder).
Source code: https://github.com/GalvarinoDev/IW-Pad/tree/$IWPAD_VER
Release used: https://github.com/GalvarinoDev/IW-Pad/releases/tag/$IWPAD_VER (iw-pad.zip, sha256 $IWPAD_SHA)
EOF
(cd "$R" && /c/Windows/System32/tar.exe -a -c -f "../mw3-splitscreen-$VER.zip" *)
ls -la "$R.zip"

# The same as one setup program, everything inside.
BIN=${LLVM_MINGW:-$(ls -d /c/Tools/llvm-mingw-* | head -1)}/bin
S=build/setup
rm -rf "$S" && mkdir -p "$S"
cp "$R/mw3ss.exe" "$R/mw3ss.dll" "$R/iw-pad.dll" "$R/README.txt" "$R/third-party/IW-Pad.txt" \
   "$R/third-party/IW-Pad-LICENSE.txt" packaging/setup/setup.manifest packaging/setup/setup.rc "$S/"
(cd "$S" && "$BIN/x86_64-w64-mingw32-windres.exe" setup.rc -o setup.o)
"$BIN/x86_64-w64-mingw32-clang++" -std=c++20 -O2 -Wall -static -s -mwindows -municode "-DSETUP_VERSION=L\"$VER\"" \
  -o "build/release/mw3-splitscreen-setup-$VER.exe" src/setup.cpp "$S/setup.o" -lcomctl32 -lshell32 -lole32 -luuid -ladvapi32
for f in "$R/mw3ss.dll" "$R/mw3ss.exe" "build/release/mw3-splitscreen-setup-$VER.exe"; do
  if tr -d '\000' < "$f" | grep -aqE 'mw3ss_cmd|!pad|!start|!god|[Uu]sers[/\\]'; then echo "NOT FOR RELEASE: $f"; exit 1; fi
done
echo "checked: no test commands, no private paths"
ls -la build/release/

# The same for Linux: one script with the files at its end.
L=build/release/mw3-splitscreen-linux-installer-$VER.sh
tar -C "$R" --sort=name --mtime='2026-01-01 00:00' --owner=0 --group=0 --numeric-owner -cf - mw3ss.exe mw3ss.dll iw-pad.dll README.txt third-party | gzip -n9 > build/release/linux.tar.gz
sed -e "s/^VERSION=.*/VERSION=$VER/" -e "s/^SUM=\@SUM\@/SUM=$(sha256sum build/release/linux.tar.gz | cut -d' ' -f1)/" packaging/linux-installer.sh > "$L"
base64 -w 120 build/release/linux.tar.gz >> "$L"
rm build/release/linux.tar.gz
bash -n "$L"
