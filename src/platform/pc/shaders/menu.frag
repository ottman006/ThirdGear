/* Sharp menus: the game's 640x480 picture at the screen's size. Edges stay where they are and get narrower, so
 * letters and buttons look drawn and not stretched. Two steps: where the picture bends (from 16 dots around) says how
 * far to step away from an edge, and there 12 dots give the colour, along the edge and not across it (after EASU of
 * AMD's FidelityFX Super Resolution 1, MIT licence, see THIRD_PARTY_NOTICES.md).
 * With a second picture, the same as it was when the car had been drawn: only what has changed since is drawn, and the
 * car, which is there at full size already, stays. make.sh makes this for both engines. */
vec3 at(vec2 c) { return T(u_now, clamp(c, vec2(0.0), u_size - 1.0)); }
float lum(vec3 c) { return c.g + 0.5 * (c.r + c.b); }
bool other(vec2 c) { c = clamp(c, vec2(0.0), u_size - 1.0); vec3 d = abs(T(u_now, c) - T(u_was, c)); return max(d.r, max(d.g, d.b)) > 0.002; }
vec2 dir; float len;
void edge(float w, float a, float b, float c, float d, float e) {
    vec2 g = vec2(d - b, e - a), m = max(vec2(abs(d - c), abs(e - c)), vec2(abs(c - b), abs(c - a)));
    vec2 l = clamp(abs(g) / max(m, vec2(0.00001)), 0.0, 1.0);
    dir += g * w; len += dot(l, l) * w;
}
vec3 sum; float tot; vec2 len2; float lob, clp;
void tap(vec2 o, vec3 c) {
    vec2 v = vec2(dot(o, dir), dot(o, vec2(-dir.y, dir.x))) * len2;
    float d = min(dot(v, v), clp), b = 0.4 * d - 1.0, a = lob * d - 1.0, w = (1.5625 * b * b - 0.5625) * a * a;
    sum += c * w; tot += w;
}
void main() {
    vec2 p = v_uv * u_size - 0.5, i = floor(p), f = p - i;
    if (u_keep > 0.5 && !(other(i) || other(i + vec2(1.0, 0.0)) || other(i + vec2(0.0, 1.0)) || other(i + vec2(1.0, 1.0)))) discard;
    vec2 r = 1.0 - f, f2 = f * f;
    vec2 b0 = r * r * r / 6.0, b1 = (3.0 * f2 * f - 6.0 * f2 + 4.0) / 6.0, b3 = f2 * f / 6.0, b2 = 1.0 - b0 - b1 - b3;
    vec2 d0 = -0.5 * r * r, d1 = 1.5 * f2 - 2.0 * f, d3 = 0.5 * f2, d2 = -d0 - d1 - d3;
    vec4 bx = vec4(b0.x, b1.x, b2.x, b3.x), dx = vec4(d0.x, d1.x, d2.x, d3.x), ex = vec4(r.x, 3.0 * f.x - 2.0, 1.0 - 3.0 * f.x, f.x);
    vec2 g = vec2(0.0); vec3 h = vec3(0.0);
    for (int k = 0; k < 4; k++) {
        float y = float(k) - 1.0;
        float by = k == 0 ? b0.y : k == 1 ? b1.y : k == 2 ? b2.y : b3.y, dy = k == 0 ? d0.y : k == 1 ? d1.y : k == 2 ? d2.y : d3.y;
        float ey = k == 0 ? r.y : k == 1 ? 3.0 * f.y - 2.0 : k == 2 ? 1.0 - 3.0 * f.y : f.y;
        vec4 l = 0.5 * vec4(lum(at(i + vec2(-1.0, y))), lum(at(i + vec2(0.0, y))), lum(at(i + vec2(1.0, y))), lum(at(i + vec2(2.0, y))));
        float lb = dot(l, bx), ld = dot(l, dx);
        g += vec2(ld * by, lb * dy); h += vec3(dot(l, ex) * by, ld * dy, lb * ey);
    }
    float s = length(g);
    vec2 n = g / max(s, 0.000001);
    p += n * clamp(-0.35 * (n.x * n.x * h.x + 2.0 * n.x * n.y * h.y + n.y * n.y * h.z) * s / (s * s + 0.0009), -0.5, 0.5);
    i = floor(p); f = p - i; r = 1.0 - f;
    vec3 B = at(i + vec2(0.0, -1.0)), C = at(i + vec2(1.0, -1.0)), E = at(i + vec2(-1.0, 0.0)), F = at(i), G = at(i + vec2(1.0, 0.0)), H = at(i + vec2(2.0, 0.0));
    vec3 I = at(i + vec2(-1.0, 1.0)), J = at(i + vec2(0.0, 1.0)), K = at(i + vec2(1.0, 1.0)), L = at(i + vec2(2.0, 1.0)), N = at(i + vec2(0.0, 2.0)), O = at(i + vec2(1.0, 2.0));
    float lf = lum(F), lg = lum(G), lj = lum(J), lk = lum(K);
    dir = vec2(0.0); len = 0.0;
    edge(r.x * r.y, lum(B), lum(E), lf, lg, lj); edge(f.x * r.y, lum(C), lf, lg, lum(H), lk);
    edge(r.x * f.y, lf, lum(I), lj, lk, lum(N)); edge(f.x * f.y, lg, lj, lk, lum(L), lum(O));
    float q = dot(dir, dir);
    dir = q < 1.0 / 32768.0 ? vec2(1.0, 0.0) : dir / sqrt(q);
    len *= 0.5; len *= len;
    len2 = vec2(1.0 + (1.0 / max(abs(dir.x), abs(dir.y)) - 1.0) * len, 1.0 - 0.5 * len); lob = 0.5 - 0.29 * len; clp = 1.0 / lob;
    sum = vec3(0.0); tot = 0.0;
    tap(vec2(0.0, -1.0) - f, B); tap(vec2(1.0, -1.0) - f, C); tap(vec2(-1.0, 0.0) - f, E); tap(-f, F); tap(vec2(1.0, 0.0) - f, G); tap(vec2(2.0, 0.0) - f, H);
    tap(vec2(-1.0, 1.0) - f, I); tap(vec2(0.0, 1.0) - f, J); tap(vec2(1.0, 1.0) - f, K); tap(vec2(2.0, 1.0) - f, L); tap(vec2(0.0, 2.0) - f, N); tap(vec2(1.0, 2.0) - f, O);
    OUT = vec4(clamp(sum / tot, min(min(F, G), min(J, K)), max(max(F, G), max(J, K))), 1.0);
}
