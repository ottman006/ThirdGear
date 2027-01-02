#version 460
#extension GL_EXT_ray_query : require
/* The showroom: light panels over the car in the menu. What is drawn is added to what is there, which a dims.
 * 0: its soft shadow on the floor, 1: the light on its body, 2: what its paint and glass mirror. */
layout(constant_id = 0) const int WHAT = 0;
layout(push_constant) uniform P { vec4 area; vec4 floor_; vec4 mid; } p;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(set = 1, binding = 0) uniform accelerationStructureEXT u_car;
layout(location = 0) in vec4 v_col;
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec3 v_n;
layout(location = 0) out vec4 o;
const float TURN = 2.3999632;
bool blocked(vec3 from, vec3 dir, float len) {
    rayQueryEXT r;
    rayQueryInitializeEXT(r, u_car, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT, 0xFF, from, 0.0, dir, len);
    while (rayQueryProceedEXT(r)) { }
    return rayQueryGetIntersectionTypeEXT(r, true) != gl_RayQueryCommittedIntersectionNoneEXT;
}
vec3 up, side, front;
/* what is seen in direction d from g: the room */
vec3 room(vec3 g, vec3 d) {
    vec3 q = vec3(dot(d, side), dot(d, up), dot(d, front)), at = g - p.mid.xyz;
    vec3 c = mix(vec3(0.03, 0.05, 0.16), vec3(0.10, 0.16, 0.42), pow(1.0 - abs(q.y), 3.0));
    if (q.y > 0.02) {                                    /* three long panels, 3 metres up */
        vec2 h = vec2(dot(at, side), dot(at, front)) + q.xz * (3.0 - dot(at, up)) / q.y;
        float s = 0.38 + 0.08 * length(q.xz / q.y);
        for (int i = -1; i <= 1; i++) {
            vec2 e = abs(h - vec2(float(i) * 2.3, 0.0)) - vec2(0.30, 3.2);
            c += vec3(1.0, 0.98, 0.94) * (i == 0 ? 1.9 : 1.4) * (1.0 - smoothstep(0.0, s, e.x)) * (1.0 - smoothstep(0.0, s * 2.0, e.y));
        }
    } else if (q.y < 0.0) c *= 0.5;                      /* the floor is dark */
    return c;
}
void main() {
    float w = 1.0 / gl_FragCoord.w;
    vec3 ray = vec3((gl_FragCoord.x - p.area.z) / p.area.w, -(gl_FragCoord.y - p.area.y * 0.5) / p.area.w, 1.0), g = ray * w;
    float spin = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 6.2831853;
    up = p.floor_.xyz; front = normalize(vec3(0.0, 0.0, 1.0) - up * up.z); side = cross(up, front);
    if (WHAT == 0) {
        float k = dot(ray, up);
        o = vec4(0.0, 0.0, 0.0, 1.0);
        if (k > -0.01) return;
        g = ray * (p.floor_.w / k);
        float far = length(g - p.mid.xyz), sum = 0.0;
        if (far > 5.5) return;
        for (int i = 0; i < 32; i++) {                   /* how much of what is over it the car hides */
            float u = (float(i) + 0.5) / 32.0, r = sqrt(u) * 0.94, t = spin + float(i) * TURN;
            sum += blocked(g + up * 0.01, side * (r * cos(t)) + front * (r * sin(t)) + up * sqrt(1.0 - r * r), 6.0) ? 1.0 : 0.0;
        }
        o.a = 1.0 - 0.94 * pow(sum / 32.0, 0.65) * (1.0 - smoothstep(3.0, 5.5, far));
        return;
    }
    vec3 N = normalize(v_n), V = normalize(g), F = normalize(cross(dFdx(g), dFdy(g)));
    if (dot(F, V) > 0.0) F = -F;
    if (dot(N, V) > -0.02) N = normalize(N - V * (dot(N, V) + 0.02));
    vec3 from = g + F * 0.012;
    if (WHAT == 1) {
        vec3 a = normalize(abs(N.y) < 0.9 ? cross(N, vec3(0.0, 1.0, 0.0)) : cross(N, vec3(1.0, 0.0, 0.0))), b = cross(N, a);
        float open = 0.0, lit = 0.0;
        for (int i = 0; i < 24; i++) {
            float u = (float(i) + 0.5) / 24.0, r = sqrt(u), t = spin + float(i) * TURN;
            open += blocked(from, normalize(a * (r * cos(t)) + b * (r * sin(t)) + N * sqrt(1.0 - u)), 1.2) ? 0.0 : 1.0 / 24.0;
        }
        for (int i = 0; i < 12; i++) {                   /* the panels' own light: points all over them */
            vec2 h = vec2(float(i % 3 - 1) * 2.3 + cos(spin + float(i)) * 0.35, (float(i / 3) - 1.5) * 1.6 + sin(spin + float(i)) * 0.6);
            vec3 to = p.mid.xyz + side * h.x + front * h.y + up * 3.0 - g;
            float e = length(to), k = max(dot(N, to / e), 0.0);
            if (k > 0.0 && !blocked(from, to / e, e)) lit += k / 12.0;
        }
        vec3 tex = texture(u_tex, v_uv).rgb, t = tex * v_col.rgb, M = reflect(V, N);
        if (dot(M, F) < 0.01) M = normalize(M + F * (0.01 - dot(M, F)));
        /* the lacquer over the paint; tyres and glass, which are black, have none here */
        float coat = smoothstep(0.10, 0.30, max(tex.r, max(tex.g, tex.b))) * (0.10 + 0.90 * pow(1.0 - clamp(-dot(N, V), 0.0, 1.0), 4.0));
        vec3 c = coat > 0.0 ? (blocked(from, M, 5.0) ? t * 0.35 : room(g, M)) * coat * 0.75 : vec3(0.0);
        o = vec4(t * vec3(1.0, 0.98, 0.95) * lit * 1.15 + c, mix(0.25, 0.80, open));
        return;
    }
    vec3 R = reflect(V, N);
    if (dot(R, F) < 0.01) R = normalize(R + F * (0.01 - dot(R, F)));
    float edge = 0.34 + 0.66 * pow(1.0 - clamp(-dot(N, V), 0.0, 1.0), 4.0);
    vec3 c = blocked(from, R, 5.0) ? vec3(0.02, 0.025, 0.045) : room(g, R);
    o = vec4(c * edge * v_col.a * 0.85, 1.0);
}
