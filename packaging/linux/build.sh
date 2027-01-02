#!/bin/sh
# Builds ThirdGear.AppImage. It needs no game and holds nothing of one: the player's own copy is
# translated and compiled on the player's PC, by the kit in here.
#   packaging/linux/build.sh
# Needs: gcc, cmake, ninja, meson, git, curl, rsvg-convert, python3 with pip (capstone, pefile,
# pyinstaller), and the Vulkan headers, and the X11, Wayland, PulseAudio, PipeWire, ALSA, udev and D-Bus development packages.
# GitHub runs it too: .github/workflows/build.yml has the whole list of packages for Ubuntu 24.04.
# TG_VERSION=1.2 puts another version in the launcher. Set TG_DEPS to a folder with lib/libSDL3.a, lib/libepoxy.a and include/ to use those.
set -eu
cd "$(dirname "$0")/../.."
H=$PWD/packaging/linux W=$PWD/_work; D=$W/linux-deps; P=${TG_DEPS:-$D/prefix3}
mkdir -p "$D"
get() {   # url file sha256: everything downloaded is a fixed version, checked
    [ -f "$2" ] || curl -fsSL --retry 4 -o "$2" "$1"
    echo "$3  $2" | sha256sum -c --quiet - || { rm -f "$2"; echo "$2: not the expected file"; exit 1; }
}
repo() {  # url tag commit folder
    [ -d "$4" ] || git clone -q --depth 1 -b "$2" "$1" "$4"
    [ "$(git -C "$4" rev-parse HEAD)" = "$3" ] || { echo "$1 $2: not the expected commit"; exit 1; }
}
if [ ! -f "$P/lib/libSDL3.a" ]; then
    repo https://github.com/libsdl-org/SDL.git release-3.4.22 4efb4a0d95e8187a77f2574d197e6843e483c5bf "$D/SDL3"
    cmake -S "$D/SDL3" -B "$D/sdl3-build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=OFF -DSDL_STATIC=ON \
        -DSDL_TEST_LIBRARY=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$P" -DCMAKE_INSTALL_LIBDIR=lib
    cmake --build "$D/sdl3-build" --target install
fi
if [ ! -f "$P/lib/libepoxy.a" ]; then
    repo https://github.com/anholt/libepoxy.git 1.5.10 c84bc9459357a40e46e2fec0408d04fbdde2c973 "$D/epoxy"
    meson setup "$D/epoxy-build" "$D/epoxy" --prefix="$P" --libdir=lib -Ddefault_library=static -Dtests=false -Dbuildtype=release
    ninja -C "$D/epoxy-build" install
fi
if [ ! -x "$D/zig/ziglang/zig" ]; then
    python3 -m pip download -q --no-deps --only-binary=:all: --platform manylinux2014_x86_64 -d "$D/whl" ziglang==0.13.0
    echo "3ce0c9f16547e5d61b32e0d226926e9a2552ef4b91fccf7ab5ea1a623a77824b  $(ls "$D"/whl/ziglang-0.13.0*.whl)" | sha256sum -c --quiet -
    python3 -m zipfile -e "$D"/whl/ziglang-0.13.0*.whl "$D/zig"; chmod +x "$D/zig/ziglang/zig"
fi
python3 -I tools/fetch_deps.py

# the program and the launcher
cmake -S . -B "$W/build-tg" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNFS3_GAMELIB=ON ${TG_VERSION:+-DTG_VERSION="$TG_VERSION"} \
    -DCMAKE_C_FLAGS="-I$P/include -ffile-prefix-map=$PWD=." -DCMAKE_EXE_LINKER_FLAGS="-L$P/lib"
cmake --build "$W/build-tg" --target nfs3 thirdgear

# the translator, as a program of its own
python3 -m PyInstaller --noconfirm --log-level ERROR --onedir --name translate --distpath "$W/lift-dist" --workpath "$W/lift-work" \
    --specpath "$W/lift-work" --paths tools/lifter --hidden-import preserve --collect-all capstone \
    --exclude-module tkinter --exclude-module numpy --exclude-module PIL --exclude-module setuptools --exclude-module pkg_resources \
    tools/lifter/lift.py

A=$W/AppDir; rm -rf "$A"; mkdir -p "$A/usr/bin" "$A/usr/kit/x86" "$A/usr/share/thirdgear" "$A/usr/share/icons/hicolor/256x256/apps" "$A/usr/share/icons/hicolor/scalable/apps" "$A/usr/share/doc/thirdgear"
install -s -m 755 "$W/build-tg/nfs3" "$W/build-tg/thirdgear" "$A/usr/bin/"
K=$A/usr/kit; L=$D/zig/ziglang/lib/include
cp -r "$H/kit/flags.txt" "$H/kit/inc" "$K/"; cp "$L/stdint.h" "$L/stddef.h" "$L"/__stddef_*.h "$K/inc/"
cp src/x86/x86.h src/x86/x86_module.h src/x86/x86_trace.h "$K/x86/"
install -m 755 "$D/zig/ziglang/zig" "$K/zig"; cp -r "$W/lift-dist/translate" "$K/translate"
rm -f "$K"/translate/_internal/stops-python-without-memory.so
# what a set-up is made from: another one here means the game is set up again
(cat "$K/flags.txt" "$K"/x86/* "$K"/inc/* src/runtime/gamelib.h; cat tools/lifter/analysis.py tools/lifter/emit.py tools/lifter/lift.py tools/lifter/preserve.py) | sha256sum | cut -c1-32 > "$K/id.txt"
cp launcher-linux/assets/* "$A/usr/share/thirdgear/"
cp LICENSE THIRD_PARTY_NOTICES.md docs/release/README-Linux.txt CHANGELOG-Linux.txt "$A/usr/share/doc/thirdgear/"; cp -r "$H/licenses" "$A/usr/share/doc/thirdgear/"
cp "$H/AppRun" "$H/thirdgear.desktop" recomplauncher.json "$A/"; chmod +x "$A/AppRun"
rsvg-convert -w 256 "$H/thirdgear.svg" -o "$A/thirdgear.png"; cp "$A/thirdgear.png" "$A/usr/share/icons/hicolor/256x256/apps/"; cp "$H/thirdgear.svg" "$A/usr/share/icons/hicolor/scalable/apps/"
ln -sf thirdgear.png "$A/.DirIcon"
get https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage "$D/appimagetool-1.9.1" ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
get https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 "$D/runtime-20251108" 2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
chmod +x "$D/appimagetool-1.9.1"
ARCH=x86_64 "$D/appimagetool-1.9.1" --appimage-extract-and-run --no-appstream --runtime-file "$D/runtime-20251108" "$A" "$W/ThirdGear.AppImage"
echo "done: $W/ThirdGear.AppImage"
