#!/bin/sh
# The shaders -> game_spv.h (kept in git, so that building needs no shader compiler).
# Needs glslangValidator (package glslang-tools).
set -eu
cd "$(dirname "$0")"
echo "/* made by shaders/make.sh */" > game_spv.h
for f in game.vert game.frag post.vert glow.frag look.frag shade.frag smooth.frag wet.frag smear.frag rays.frag lit.frag; do
    n=spv_$(echo "$f" | tr . _)
    glslangValidator -V --target-env vulkan1.0 --vn "$n" -o tmp.h "$f"; cat tmp.h >> game_spv.h; rm tmp.h
done
for n in shade wet rays; do
    glslangValidator -V --target-env vulkan1.0 -DMS=1 --vn "spv_${n}_ms_frag" -o tmp.h "$n.frag"; cat tmp.h >> game_spv.h; rm tmp.h
done
for m in "" "-DMS=1"; do
    glslangValidator -V --target-env vulkan1.2 $m --vn "spv_light${m:+_ms}_frag" -o tmp.h light.frag; cat tmp.h >> game_spv.h; rm tmp.h
done
for m in "-DSMOOTH" "-DSMOOTH -DMS=1"; do
    case "$m" in *MS*) n=spv_even_ms_frag;; *) n=spv_even_frag;; esac
    glslangValidator -V --target-env vulkan1.0 $m --vn "$n" -o tmp.h lit.frag; cat tmp.h >> game_spv.h; rm tmp.h
done
for f in show.vert show.frag; do
    glslangValidator -V --target-env vulkan1.2 --vn "spv_$(echo "$f" | tr . _)" -o tmp.h "$f"; cat tmp.h >> game_spv.h; rm tmp.h
done
