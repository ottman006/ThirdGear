#version 450
/* The scene with light.frag's light. With SMOOTH: that light's own smoothing, along surfaces only. */
#ifdef MS
#define DEPTH sampler2DMS
#else
#define DEPTH sampler2D
#endif
layout(push_constant) uniform P { vec2 texel; float amount; float look; vec4 area; vec4 sun; } p;     /* sun: how bright it is here without lamps; w: how deep shadows are */
layout(set = 0, binding = 0) uniform sampler2D u_light;
#ifdef SMOOTH
layout(set = 1, binding = 0) uniform DEPTH u_depth;
#else
layout(set = 1, binding = 0) uniform sampler2D u_tex;
#endif
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
#ifdef SMOOTH
float far(ivec2 q) { return 0.8 / max(1.0 - texelFetch(u_depth, q, 0).r, 0.0004); }
#endif
void main() {
    ivec2 c = ivec2(gl_FragCoord.xy), m = textureSize(u_light, 0) - 1;
#ifdef SMOOTH
    {
        int s = int(p.look);             /* how far apart the dots are that it looks at: 1, 2, 4 in turn */
        float w = far(min(c, m)), n = 0.0, dx = (far(min(c + ivec2(1, 0), m)) - far(max(c - ivec2(1, 0), ivec2(0)))) * 0.5, dy = (far(min(c + ivec2(0, 1), m)) - far(max(c - ivec2(0, 1), ivec2(0)))) * 0.5;
        vec4 sum = vec4(0.0);
        for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) {
            ivec2 q = clamp(c + ivec2(x, y) * s, ivec2(0), m);
            float k = exp(-0.5 * float(x * x + y * y)) * (abs(far(q) - w - (dx * float(x) + dy * float(y)) * float(s)) < 0.05 + 0.01 * w || (x == 0 && y == 0) ? 1.0 : 0.0);
            sum += texelFetch(u_light, q, 0) * k; n += k;
        }
        o = sum / n;
    }
#else
    vec4 was = texelFetch(u_tex, c, 0);                                        /* its alpha: what glows */
    vec3 t = was.rgb;
    vec4 l = texture(u_light, v_uv);
    t *= mix(vec3(1.0), mix(vec3(0.42, 0.47, 0.58), vec3(1.0), l.a), p.sun.w);
    float g = dot(p.sun.rgb, vec3(0.3, 0.59, 0.11));
    vec3 a = t / max(mix(vec3(g), p.sun.rgb, 0.5), vec3(0.03));                                   /* what it is like in white light */
    a = a / max(1.0, max(a.r, max(a.g, a.b)) / 0.9) + 0.012;
    a = mix(a, vec3(dot(a, vec3(0.3, 0.59, 0.11))), 0.6);                     /* the night tints more than its colour says */
    vec3 add = a * l.rgb;
    add /= 1.0 + 2.5 * max(dot(t, vec3(0.3, 0.59, 0.11)) / max(g, 0.03) - 1.1, 0.0);     /* the game has lit it already: cars with lamps behind them */
    t += add / (1.0 + max(add.r, max(add.g, add.b)) * 0.75);
    o = vec4(t, was.a);
#endif
}
