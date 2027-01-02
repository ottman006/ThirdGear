#version 450
/* Wet ground: what it mirrors, at half size, found by following the mirrored line of sight through the depth
 * buffer: only what is on the screen can show. rgb: that, times a: how much of it. */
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
const float F = 0.65, FAR = 110.0;
ivec2 dot_at(vec2 uv) { ivec2 s = SIZE; return clamp(ivec2(clamp(uv, p.area.xy, p.area.zw - 0.001) * vec2(s)), ivec2(0), s - 1); }
float far(ivec2 q) { return 0.8 / max(1.0 - texelFetch(u_depth, q, 0).r, 0.0008); }
vec2 mid, unit;
vec3 place(vec2 uv, float w) { return vec3((uv - mid) * unit * w, w); }          /* x right, y down, z away */
vec3 at(vec2 uv) { ivec2 q = dot_at(uv); return place((vec2(q) + 0.5) / vec2(SIZE), far(q)); }
vec2 seen(vec3 a) { return a.xy / (a.z * unit) + mid; }
float hash(vec2 a) { vec3 b = fract(vec3(a.xyx) * 0.1031); b += dot(b, b.yzx + 33.33); return fract((b.x + b.y) * b.z); }
float noise(vec2 a) {
    vec2 i = floor(a), f = fract(a); f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + 1.0), f.x), f.y);
}
void main() {
    vec2 s = vec2(SIZE), t = 1.0 / s, here = (vec2(dot_at(v_uv)) + 0.5) * t;
    float h = (p.area.w - p.area.y) * s.y, w = far(dot_at(v_uv));
    mid = (p.area.xy + p.area.zw) * 0.5; unit = s / (F * h);
    o = vec4(0.0);
    if (w > FAR || w < 1.2 || any(lessThan(v_uv, p.area.xy)) || any(greaterThan(v_uv, p.area.zw))) return;
    vec3 c = place(here, w);
    vec3 l = c - at(here - vec2(t.x, 0)), r = at(here + vec2(t.x, 0)) - c, u = c - at(here - vec2(0, t.y)), d = at(here + vec2(0, t.y)) - c;
    vec3 n = normalize(cross(abs(u.z) < abs(d.z) ? u : d, abs(l.z) < abs(r.z) ? l : r));
    if (dot(n, c) > 0.0) n = -n;
    vec3 sky = vec3(p.right.y, -p.up.y, p.front.y);      /* straight up, as the viewer sees it */
    float flat_ = smoothstep(0.955, 0.990, dot(n, sky));
    if (flat_ <= 0.0) return;
    vec3 g = vec3(p.right.w, p.up.w, p.front.w) + p.right.xyz * c.x - p.up.xyz * c.y + p.front.xyz * c.z;
    /* grass takes the water in: asphalt is the grey one, once the colour of the light is taken off (sun.xyz here) */
    vec3 m = textureLod(u_tex, here, 0.0).rgb / max(p.sun.xyz, vec3(0.02));
    float most = max(m.r, max(m.g, m.b)), tint = (most - min(m.r, min(m.g, m.b))) / max(most, 0.001);
    float road = 1.0 - 0.80 * smoothstep(0.30, 0.55, tint);
    float pool = smoothstep(0.42, 0.68, noise(g.xz * 0.22) * 0.65 + noise(g.xz * 0.9 + 17.0) * 0.35);
    vec3 up = sky, view = normalize(c);
    vec2 drop = vec2(noise(g.xz * 5.0 + p.look * 3.0), noise(g.zx * 5.0 - p.look * 2.6)) - 0.5;
    vec2 grain = vec2(hash(gl_FragCoord.xy), hash(gl_FragCoord.yx + 7.0)) - 0.5;
    vec2 bend = drop * mix(0.030, 0.012, pool) + grain * vec2(0.02, mix(0.11, 0.025, pool));
    vec3 side = normalize(cross(up, view)), on = cross(side, up);
    up = normalize(up + side * bend.x + on * bend.y);
    vec3 ray = reflect(view, up);
    float k = pow(clamp(1.0 - abs(dot(view, up)), 0.0, 1.0), 3.0);
    k = mix(0.10, 1.0, k) * mix(0.55, 1.0, pool) * p.amount * flat_ * road * (1.0 - smoothstep(0.6, 1.0, w / FAR));
    if (k < 0.01) return;
    float q = 0.12 + 0.02 * w, step_ = q * (0.7 + 0.6 * hash(gl_FragCoord.xy + 3.0));
    vec2 uv = here, last = here;
    bool hit = false;
    for (int i = 0; i < 26; i++) {
        vec3 a = c + ray * q;
        if (a.z < 0.9) break;
        uv = seen(a);
        if (any(lessThan(uv, p.area.xy)) || any(greaterThan(uv, p.area.zw))) break;
        float f = far(dot_at(uv));
        if (f < a.z - 0.03 && f > a.z - 0.5 - 0.20 * q) {
            float lo = q - step_, hi = q;                /* between the last two: nearer */
            for (int j = 0; j < 4; j++) { float e = (lo + hi) * 0.5; vec3 b = c + ray * e; if (far(dot_at(seen(b))) < b.z) hi = e; else lo = e; }
            uv = seen(c + ray * hi); hit = true;
            break;
        }
        last = uv; step_ *= 1.24; q += step_;
    }
    vec3 what;
    if (hit) what = textureLod(u_tex, uv, 0.0).rgb;
    else {                                               /* the sky, or what stands before it */
        last = clamp(last, p.area.xy + vec2(0.01, 0.16 * (p.area.w - p.area.y)), p.area.zw - 0.01);
        what = textureLod(u_tex, last, 0.0).rgb;
    }
    vec2 e = smoothstep(vec2(0.0), vec2(0.06), min(uv - p.area.xy, p.area.zw - uv));
    k *= hit ? mix(0.4, 1.0, e.x) : 0.8;
    o = vec4(min(what, vec3(1.5)) * k, k);
}
