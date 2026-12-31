#!/bin/bash
# build.sh: builds the program -> out/rimworld-nx.nro. Everything but the game goes into it.
#   NVK              folder with libvulkan.a, libexpat.a and libzstd.a: Mesa NVK for the Switch
#   RIMWORLD_ARM64   the game's Linux ARM64 build, only to compile against (deps/rimworld-arm64)
#   ICON             a 256x256 JPEG (default: the picture of the game in your own Steam library, or libnx's icon)
set -e
cd "$(dirname "$0")/.."; export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}; export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
NVK=$(realpath "${NVK:?the folder with libvulkan.a}"); B=$PWD/runtime/build; F=$B/romfs; X=aarch64-linux-gnu; [ -f "$NVK/libvulkan.a" ]
rm -rf "$F"; mkdir -p "$F"/{lib,nx,game} out
for l in ld-linux-aarch64.so.1 libc.so.6 libm.so.6 libdl.so.2 libpthread.so.0 librt.so.1 libgcc_s.so.1 libstdc++.so.6; do
  $X-strip --strip-unneeded -o "$F/lib/$l" "$(realpath "$($X-gcc -print-file-name=$l)")"; done
$X-gcc -O2 -Wall -s -o "$F/game/clrhost" guest/clrhost.c   # the game looks for its files beside the program
$X-gcc -O2 -Wall -s -shared -fPIC -Wl,-soname,libvulkan.so.1 -o "$F/lib/libvulkan.so.1" guest/vulkan-stub.c
$X-gcc -O2 -Wall -s -shared -fPIC -Wl,-soname,libjack.so.0 -o "$F/lib/libjack.so.0" guest/jack-stub.c
$X-gcc -O2 -Wall -s -shared -fPIC -march=armv8-a+crypto -o "$F/game/libSystem.Security.Cryptography.Native.OpenSsl.so" guest/cryptostub.c   # in place of the game's, which wants OpenSSL
cp guest/nx/* "$F/nx/"; guest/build-input.sh "$F/nx"
[ -n "$ICON" ] || { tools/make-icon.sh "$B/icon.jpg" && ICON=$B/icon.jpg; } || ICON=$DEVKITPRO/libnx/default_icon.jpg
rm -rf "$B/rimworld"   # the settings below are compiled in
make -C runtime NAME=rimworld ROOT=sdmc:/switch/rimworld-nx APP=src/rimworld.c TITLE=RimWorld AUTHOR=etonedemid VERSION="${VERSION:-0.1.0}" ICON="$(realpath "$ICON")" ROMFS="$F" NVK="$NVK" -j8 \
  | grep -vE '^(aarch64-none-elf|make)' || true
cp "$B/rimworld/rimworld.nro" out/rimworld-nx.nro; ls -l out/rimworld-nx.nro
