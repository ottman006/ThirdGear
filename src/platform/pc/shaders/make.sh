#!/bin/sh
# game.vert and game.frag -> game_spv.h (kept in git, so that building needs no shader compiler).
# Needs glslangValidator (package glslang-tools).
set -eu
cd "$(dirname "$0")"
glslangValidator -V --target-env vulkan1.0 --vn spv_vert -o game_vert.h game.vert
glslangValidator -V --target-env vulkan1.0 --vn spv_frag -o game_frag.h game.frag
{ echo "/* made by shaders/make.sh from game.vert and game.frag */"; cat game_vert.h game_frag.h; } > game_spv.h
rm game_vert.h game_frag.h
