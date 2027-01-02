#version 450
/* The game's corners are already on the screen: x, y in pixels, z in 0..1, rhw = 1/w (gfx.h). */
layout(push_constant) uniform P { vec2 scale; float zoff; float aref; vec4 fog; } p;
layout(location = 0) in vec4 a_pos;
layout(location = 1) in vec4 a_col;
layout(location = 2) in vec4 a_spec;
layout(location = 3) in vec2 a_uv;
layout(location = 0) out vec4 v_col;
layout(location = 1) out vec4 v_spec;
layout(location = 2) out vec2 v_uv;
layout(location = 3) centroid out vec4 v_col_in;                 /* the same, for lights (game.frag) */
layout(location = 4) centroid out vec2 v_uv_in;
invariant gl_Position;
void main() {
    float w = a_pos.w > 0.0 ? 1.0 / a_pos.w : 1.0;
    float z = p.zoff > 0.0 ? max(a_pos.z - p.zoff, min(a_pos.z, 0.0)) : a_pos.z;
    gl_Position = vec4((a_pos.xy * p.scale - 1.0) * w, z * w, w);
    gl_PointSize = 1.0;
    v_col = a_col.zyxw; v_spec = a_spec.zyxw; v_uv = a_uv;
    v_col_in = v_col; v_uv_in = v_uv;
}
