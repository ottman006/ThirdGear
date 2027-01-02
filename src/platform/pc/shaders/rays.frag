#version 450
/* Sun rays: how much of the sky near the sun can be seen on the way from here to it. Trees and hills in between
 * leave their shadows in the air. */
#ifdef MS
#define DEPTH sampler2DMS
#define SIZE textureSize(u_depth)
#else
#define DEPTH sampler2D
#define SIZE textureSize(u_depth, 0)
#endif
layout(push_constant) uniform P {
    vec2 texel; float amount; float look; vec4 area;
    vec4 sun;                                            /* where it is on the screen, how strong its rays; w: speed blur */
    vec4 right, up, front;                               /* the camera's directions in the world; w: where it is */
} p;
layout(set = 0, binding = 0) uniform DEPTH u_depth;
layout(set = 1, binding = 0) uniform sampler2D u_tex;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
void main() {
    o = vec4(0.0);
    if (any(lessThan(v_uv, p.area.xy)) || any(greaterThan(v_uv, p.area.zw))) return;
    vec2 s = vec2(SIZE), d = p.sun.xy - v_uv, wide = vec2(s.x / s.y, 1.0);
    float j = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))), sum = 0.0, l = length(d * wide);
    d *= min(1.0, 0.9 / max(l, 0.001));
    for (int i = 0; i < 40; i++) {
        vec2 uv = v_uv + d * (float(i) + j) / 40.0;
        if (any(lessThan(uv, p.area.xy)) || any(greaterThan(uv, p.area.zw))) continue;
        if (texelFetch(u_depth, clamp(ivec2(uv * s), ivec2(0), ivec2(s) - 1), 0).r < 0.99995) continue;
        float e = length((p.sun.xy - uv) * wide);
        sum += exp(-e * e * 22.0) + 0.05 * exp(-e * 3.0);
    }
    /* there is more air before what is far away; and clouds and leaves let more through here and less there */
    float z = texelFetch(u_depth, clamp(ivec2(v_uv * s), ivec2(0), ivec2(s) - 1), 0).r, air = z > 0.99995 ? 0.60 : 1.0 - exp(-0.8 / (1.0 - z) / 22.0);
    vec2 to = normalize((v_uv - p.sun.xy) * wide + 1e-5);
    float turn = atan(to.x, to.y), comb = 0.5 + 0.22 * sin(turn * 23.0 + 1.0) + 0.17 * sin(turn * 41.0 + 4.0) + 0.11 * sin(turn * 67.0);
    comb = mix(1.0, 0.40 + 1.2 * comb, smoothstep(0.03, 0.30, l));
    vec3 sun = mix(vec3(1.0, 0.84, 0.58), texture(u_tex, clamp(p.sun.xy, p.area.xy, p.area.zw)).rgb, 0.25);
    o = vec4(sun * sum / 40.0 * p.sun.z * air * comb * (1.0 - smoothstep(0.45, 1.5, l)), 0.0);
}
