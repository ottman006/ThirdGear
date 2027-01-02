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
# the menus' (menu.frag): for Vulkan, and as text for OpenGL 2.1
{ cat <<'H'
#version 450
layout(push_constant) uniform P { vec2 size; float keep; float look; } p_;
#define u_size p_.size
#define u_keep p_.keep
layout(set = 0, binding = 0) uniform sampler2D u_now;
layout(set = 1, binding = 0) uniform sampler2D u_was;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_;
#define T(t, c) texelFetch(t, ivec2(c), 0).rgb
#define OUT o_
H
cat menu.frag; } > menu_vk.frag
glslangValidator -V --target-env vulkan1.0 --vn spv_menu_frag -o tmp.h menu_vk.frag; cat tmp.h >> game_spv.h; rm tmp.h menu_vk.frag
{ cat <<'H'
#version 120
uniform vec2 u_size;
uniform float u_keep;
uniform sampler2D u_now, u_was;
varying vec2 v_uv;
#define T(t, c) texture2D(t, ((c) + 0.5) / u_size).rgb
#define OUT gl_FragColor
H
cat menu.frag; } > menu_gl.frag
glslangValidator menu_gl.frag
{ echo "/* made by shaders/make.sh from menu.frag */"; echo "static const char glsl_menu_frag[] ="; sed 's/\\/\\\\/g; s/"/\\"/g; s/.*/"&\\n"/' menu_gl.frag; echo ";"; } > menu_gl.h
rm menu_gl.frag
