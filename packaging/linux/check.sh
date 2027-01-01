#!/bin/sh
# Checks a built ThirdGear.AppImage without the game: it is whole, its kit works, its first screen
# shows, and nothing of a game is in it.   packaging/linux/check.sh ThirdGear.AppImage [version]
set -eu
here=$(cd "$(dirname "$0")" && pwd); app=$(readlink -f "$1"); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cd "$T"; "$app" --appimage-extract > /dev/null; R=$T/squashfs-root
fail() { echo "FAILED: $*"; exit 1; }

echo "1. nothing of a game"
bad=$(find "$R" -type f \( -iname 'nfs3.exe' -o -iname '*.mus' -o -iname '*.viv' -o -iname '*.fsh' -o -iname '*.qfs' -o -iname 'gamelib.so' -o -name 'nfs3_lifted.h' -o -name 'nfs3_[0-9]*.c' \))
[ -z "$bad" ] || fail "$bad"

echo "2. version and needed libraries"
v=$("$R/usr/bin/thirdgear" --version); echo "   $v"
[ -z "${2:-}" ] || [ "$v" = "ThirdGear $2" ] || fail "expected version $2"
for f in nfs3 thirdgear; do
    x=$(objdump -p "$R/usr/bin/$f" | awk '/NEEDED/{print $2}' | grep -vE '^(libc|libm|libdl|libpthread|librt|ld-linux-x86-64)\.so' || true)
    [ -z "$x" ] || fail "$f needs $x on the player's PC"
done
g=$(objdump -T "$R/usr/bin/nfs3" "$R/usr/bin/thirdgear" | grep -oE 'GLIBC_2\.[0-9]+' | sort -Vu | tail -1)
[ "$(printf '%s\nGLIBC_2.38\n' "$g" | sort -V | tail -1)" = GLIBC_2.38 ] || fail "needs $g"
echo "   needs $g"

echo "3. the kit: translator, compiler, linker"
K=$R/usr/kit; "$K/translate/translate" --help > /dev/null
echo '#include "x86.h"
int tg_check(int a) { return a + 1; }' > t.c
"$K/zig" clang $(cat "$K/flags.txt") -isystem "$K/inc" -include "$K/x86/x86_trace.h" -I "$K/x86" t.c -o t.o
"$K/zig" ld.lld -shared -s -z lazy --hash-style=gnu -o t.so t.o
python3 -c "import ctypes; assert ctypes.CDLL('$T/t.so').tg_check(41) == 42"

echo "4. the launcher's first screen"
mkdir -p "$T/data" "$T/rt"; chmod 700 "$T/rt"
XDG_RUNTIME_DIR=$T/rt SDL_VIDEO_DRIVER=x11 SDL_AUDIO_DRIVER=dummy TG_DATA=$T/data TG_TEST="w1500 s$T/first.png q" timeout 90 xvfb-run -a -s "-screen 0 1280x720x24" "$R/AppRun"
[ "$(stat -c %s "$T/first.png")" -gt 300000 ] || fail "the first screen is empty"
[ -z "${TG_SHOT:-}" ] || cp "$T/first.png" "$TG_SHOT"
echo "all good"
