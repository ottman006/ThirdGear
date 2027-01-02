#version 450
/* Contact shading: how much of its surroundings each place is hemmed in by, from the depth buffer, at half size.
 * r: what light is left, g: how far. The game's projection: depth = 1 - 0.8 / w, and about 0.65 of the view's
 * height for one unit at a distance of one. */
#ifdef MS
#define DEPTH sampler2DMS
#define SIZE textureSize(u_depth)
#else
#define DEPTH sampler2D
#define SIZE textureSize(u_depth, 0)
#endif
layout(push_constant) uniform P { vec2 texel; float amount; float look; vec4 area; } p;
layout(set = 0, binding = 0) uniform DEPTH u_depth;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
const float F = 0.65, R = 1.1, FAR = 70.0;
float far(ivec2 q) { return 0.8 / max(1.0 - texelFetch(u_depth, q, 0).r, 0.0008); }
ivec2 dot_at(vec2 uv) { ivec2 s = SIZE; return clamp(ivec2(clamp(uv, p.area.xy, p.area.zw - 0.001) * vec2(s)), ivec2(0), s - 1); }
vec2 mid, unit;
vec3 place(vec2 uv, float w) { return vec3((uv - mid) * unit * w, w); }
vec3 at(vec2 uv) { ivec2 q = dot_at(uv); return place((vec2(q) + 0.5) / vec2(SIZE), far(q)); }       /* the place of that very dot, or slopes shade themselves */
void main() {
    vec2 s = vec2(SIZE);
    float h = (p.area.w - p.area.y) * s.y, w = far(dot_at(v_uv));
    mid = (p.area.xy + p.area.zw) * 0.5;
    unit = s / (F * h);
    o = vec4(1.0, w, 0.0, 1.0);
    if (w > FAR || w < 0.9 || any(lessThan(v_uv, p.area.xy)) || any(greaterThan(v_uv, p.area.zw))) return;
    vec2 t = 1.0 / s, here = (vec2(dot_at(v_uv)) + 0.5) * t;
    vec3 c = place(here, w);
    /* the surface's direction, from the nearer neighbour on each side, so that edges do not bend it */
    vec3 l = c - at(here - vec2(t.x, 0)), r = at(here + vec2(t.x, 0)) - c, u = c - at(here - vec2(0, t.y)), d = at(here + vec2(0, t.y)) - c;
    vec3 n = normalize(cross(abs(u.z) < abs(d.z) ? u : d, abs(l.z) < abs(r.z) ? l : r));
    if (dot(n, c) > 0.0) n = -n;
    float px = min(R * F * h / w, 0.14 * h), sum = 0.0;
    if (px < 1.5) return;
    ivec2 g = ivec2(gl_FragCoord.xy) & 3;
    float turn = float((g.x * 5 + g.y * 11) & 15) / 16.0, q = fract(turn * 7.0 + 0.5);
    for (int i = 0; i < 14; i++) {
        float a = (float(i) + turn) * 2.39996, k = sqrt((float(i) + 0.3 + 0.6 * q) / 14.0);
        vec3 v = at(here + vec2(cos(a), sin(a)) * k * px / s) - c;
        float e = length(v);
        /* what stands out by less than that is paint on the road, or a mark */
        sum += max((dot(n, v) - 0.07 - 0.006 * w) / max(e, 0.001) - 0.05, 0.0) * max(1.0 - e * e / (R * R), 0.0);
    }
    float left = clamp(1.0 - p.amount * sum / 14.0, 0.0, 1.0);
    o.r = mix(left, 1.0, smoothstep(0.55, 1.0, w / FAR));
}
