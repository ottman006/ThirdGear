#version 460
#extension GL_EXT_ray_query : require
/* Light and shadow by following rays through the whole track and the cars (gfx_rt.h). rgb: how much light the lamps
 * add to what is here; a: how much of the sun gets here. */
#ifdef MS
#define DEPTH sampler2DMS
#define SIZE textureSize(u_depth)
#else
#define DEPTH sampler2D
#define SIZE textureSize(u_depth, 0)
#endif
layout(push_constant) uniform P {
    vec2 texel; float amount; float look; vec4 area;
    vec4 sun;                                            /* towards it; w: how much of its light shadows take, 0 none */
    vec4 right, up, front;
} p;
struct Light { vec3 pos; float range; vec3 color; float spot; vec3 dir; float wide; vec3 side; float size; };
layout(set = 0, binding = 0) uniform DEPTH u_depth;
layout(set = 1, binding = 0) uniform accelerationStructureEXT u_world;
layout(set = 1, binding = 1, std430) readonly buffer A { uvec4 attr[]; };
layout(set = 1, binding = 2, std430) readonly buffer M { uint mask[]; };
layout(set = 1, binding = 3, std430) readonly buffer L { uint nlight; uint holes; uint pad0, pad1; Light light[]; };
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
const float F = 2.0 / 3.0;
vec2 mid, unit;
ivec2 dot_at(vec2 uv) { ivec2 s = SIZE; return clamp(ivec2(uv * vec2(s)), ivec2(0), s - 1); }
float far(ivec2 q) { return 0.8 / max(1.0 - texelFetch(u_depth, q, 0).r, 0.0004); }
vec3 at(ivec2 q) { float w = far(q); return vec3(((vec2(q) + 0.5) / vec2(SIZE) - mid) * unit * w, w); }
/* who: 1 the track, 2 cars, 3 both. What is in the way: 0 nothing, else the same */
uint blocked(vec3 from, vec3 dir, float len, uint who) {
    rayQueryEXT r;
    rayQueryInitializeEXT(r, u_world, gl_RayFlagsTerminateOnFirstHitEXT, who, from, 0.0, dir, len);
    while (rayQueryProceedEXT(r)) {                      /* leaves, fences: is it solid there? */
        uvec4 a = attr[holes + rayQueryGetIntersectionPrimitiveIndexEXT(r, false)];
        vec2 b = rayQueryGetIntersectionBarycentricsEXT(r, false);
        vec2 uv = unpackUnorm2x16(a.x) * (1.0 - b.x - b.y) + unpackUnorm2x16(a.y) * b.x + unpackUnorm2x16(a.z) * b.y;
        uvec2 t = min(uvec2(uv * 64.0), uvec2(63u));
        if ((mask[a.w * 128u + t.y * 2u + t.x / 32u] >> (t.x & 31u) & 1u) != 0u) rayQueryConfirmIntersectionEXT(r);
    }
    if (rayQueryGetIntersectionTypeEXT(r, true) == gl_RayQueryCommittedIntersectionNoneEXT) return 0u;
    return rayQueryGetIntersectionInstanceCustomIndexEXT(r, true) == 0 ? 1u : 2u;
}
void main() {
    o = vec4(0.0, 0.0, 0.0, 1.0);
    if (any(lessThan(v_uv, p.area.xy)) || any(greaterThan(v_uv, p.area.zw))) return;
    vec2 s = vec2(SIZE);
    ivec2 q = dot_at(v_uv);
    mid = (p.area.xy + p.area.zw) * 0.5; unit = s / (F * s.y);               /* in split screen too */
    vec3 c = at(q);
    if (c.z > 400.0) return;
    vec3 l = c - at(q - ivec2(1, 0)), r = at(q + ivec2(1, 0)) - c, u = c - at(q - ivec2(0, 1)), d = at(q + ivec2(0, 1)) - c;
    vec3 n = normalize(cross(abs(u.z) < abs(d.z) ? u : d, abs(l.z) < abs(r.z) ? l : r));
    if (dot(n, c) > 0.0) n = -n;
    vec3 g = vec3(p.right.w, p.up.w, p.front.w) + p.right.xyz * c.x - p.up.xyz * c.y + p.front.xyz * c.z;
    vec3 N = normalize(p.right.xyz * n.x - p.up.xyz * n.y + p.front.xyz * n.z);
    vec3 from = g + N * (0.07 + 0.0025 * c.z) - normalize(g - vec3(p.right.w, p.up.w, p.front.w)) * (0.01 + 0.0006 * c.z);
    /* the sun and lamps are not points: rays go to different places on them, other ones at each dot, and what comes of it
     * is evened out afterwards. So shadows are sharp where they start and soft far from what throws them. */
    float turn = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 6.2831853;
    if (p.sun.w > 0.0) {
        float k = dot(N, p.sun.xyz);
        if (k > 0.0) {
            vec3 a = normalize(cross(p.sun.xyz, vec3(0.31, 0.11, 0.94))), b = cross(p.sun.xyz, a);
            float lit = 0.0;
            for (int j = 0; j < 4; j++) {
                float t = turn + float(j) * 2.3999632, d = sqrt((float(j) + 0.5) / 4.0) * 0.022;
                lit += blocked(from, normalize(p.sun.xyz + (a * cos(t) + b * sin(t)) * d), 400.0, 3u) == 0u ? 0.25 : 0.0;
            }
            o.a = mix(1.0, lit, smoothstep(0.0, 0.12, k));
        }
    }
    vec3 sum = vec3(0.0);
    for (uint i = 0u; i < nlight; i++) {
        vec3 to = light[i].pos - from;
        float e = length(to);
        bool spot = light[i].spot > 0.0;
        if (e > light[i].range) continue;
        to /= max(e, 0.001);
        float k = clamp(dot(N, to), 0.0, 1.0);
        if (spot) {
            vec3 D = normalize(light[i].dir);
            k = k / (k + 0.05) * pow(smoothstep(light[i].wide, 1.0, -dot(D, to)), 1.3);
            k *= 3.1 * (1.0 - 0.6 * clamp(dot(N, to), 0.0, 1.0)) * smoothstep(0.5, 16.0, e);       /* roads, seen at a low angle, throw it back more than it seems */
            k *= mix(1.0, 0.12, smoothstep(0.0, 0.13, -to.y - D.y));       /* lamps are made to light the road, not the trees and the roof over it */
        } else k = (k * 0.85 + 0.15) * 1.8;
        float z = e / light[i].range;
        k *= (1.0 - z * z) * (1.0 - z * z) / (1.0 + e * e * (spot ? 0.0016 : 0.035));
        if (k * max(light[i].color.r, max(light[i].color.g, light[i].color.b)) < 0.004) continue;
        int n = k > 0.15 ? 4 : 2;
        float lit = 0.0;
        for (int j = 0; j < n; j++) {
            float t = turn + float(j) * 2.3999632;
            vec3 q = light[i].pos + light[i].side * ((j & 1) == 0 ? 1.0 : -1.0) + vec3(cos(t), sin(t * 1.7), sin(t)) * light[i].size - from;
            float l = length(q);
            q /= l; l = max(l - 0.25, 0.01);
            uint w = blocked(from, q, l, 3u);
            if (w == 2u && blocked(from, q, l, 1u) == 1u) w = 1u;
            lit += w == 0u ? 1.0 : w == 2u ? 0.45 : 0.06;                  /* light finds its way around a car; the night is never as black as a shadow would be */
        }
        sum += light[i].color * k * lit / float(n);
    }
    o.rgb = sum;
}
