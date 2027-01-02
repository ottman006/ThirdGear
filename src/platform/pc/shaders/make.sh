#!/bin/sh
# The shaders -> game_spv.h (kept in git, so that building needs no shader compiler).
# Needs glslangValidator (package glslang-tools).
set -eu
cd "$(dirname "$0")"
echo "/* made by shaders/make.sh */" > game_spv.h
for f in game.vert game.frag post.vert glow.frag look.frag shade.frag smooth.frag wet.frag smear.frag rays.frag; do
    n=spv_$(echo "$f" | tr . _)
    glslangValidator -V --target-env vulkan1.0 --vn "$n" -o tmp.h "$f"; cat tmp.h >> game_spv.h; rm tmp.h
done
for n in shade wet rays; do
    glslangValidator -V --target-env vulkan1.0 -DMS=1 --vn "spv_${n}_ms_frag" -o tmp.h "$n.frag"; cat tmp.h >> game_spv.h; rm tmp.h
done
