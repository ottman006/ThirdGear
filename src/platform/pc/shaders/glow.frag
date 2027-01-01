#version 450
/* The glow: what the lights' sprites left in the picture's alpha (gfx_vk.c), made smaller step by step and then
 * added up again step by step, which blurs it wide without many samples. */
layout(push_constant) uniform P { vec2 texel; float amount; float look; vec4 area; } p;
layout(constant_id = 0) const int STEP = 0;             /* 0 take the lights out, 1 smaller, 2 larger */
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
vec3 lit(vec2 d) {
    vec2 u = v_uv + d * p.texel;
    if (any(lessThan(u, p.area.xy)) || any(greaterThan(u, p.area.zw))) return vec3(0.0);
    vec4 c = texture(u_tex, u);
    return c.rgb * min(c.a, 1.0);
}
vec3 at(float x, float y) { return texture(u_tex, v_uv + vec2(x, y) * p.texel).rgb; }
void main() {
    vec3 c;
    if (STEP == 0) c = (lit(vec2(-0.5, -0.5)) + lit(vec2(0.5, -0.5)) + lit(vec2(-0.5, 0.5)) + lit(vec2(0.5, 0.5))) * 0.25;
    else if (STEP == 1) {
        c = at(0, 0) * 0.125 + (at(-2, -2) + at(2, -2) + at(-2, 2) + at(2, 2)) * 0.03125
          + (at(0, -2) + at(-2, 0) + at(2, 0) + at(0, 2)) * 0.0625 + (at(-1, -1) + at(1, -1) + at(-1, 1) + at(1, 1)) * 0.125;
    } else {
        c = (at(0, 0) * 4.0 + (at(0, -1) + at(-1, 0) + at(1, 0) + at(0, 1)) * 2.0 + at(-1, -1) + at(1, -1) + at(-1, 1) + at(1, 1)) / 16.0 * 1.45;          /* the wide part counts for more than the narrow one */
    }
    o = vec4(c, 1.0);
}
