#version 450
/* The car in the menu, as the game draws it (game.vert), with the way its surface faces (gfx_rt.h). */
layout(push_constant) uniform P { vec4 area; vec4 floor_; vec4 mid; } p;     /* area: how large the picture is; floor_: up, and how high the floor; mid: the car's middle, w: what this draws */
layout(location = 0) in vec4 a_pos;
layout(location = 1) in vec4 a_col;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec3 a_n;
layout(location = 0) out vec4 v_col;
layout(location = 1) out vec2 v_uv;
layout(location = 2) out vec3 v_n;
void main() {
    float w = a_pos.w > 0.0 ? 1.0 / a_pos.w : 1.0;
    gl_Position = vec4((a_pos.xy * 2.0 / p.area.xy - 1.0) * w, max(a_pos.z - 0.00002, 0.0) * w, w);
    v_col = a_col.zyxw; v_uv = a_uv; v_n = a_n;
}
