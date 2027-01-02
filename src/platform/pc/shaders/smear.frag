#version 450
/* wet.frag's picture, drawn out downwards as on asphalt, and without its grain;
 * OVER: that, laid over the scene, where the ground is darker for being wet */
layout(constant_id = 0) const int OVER = 0;
layout(push_constant) uniform P { vec2 texel; float amount; float look; vec4 area; } p;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
void main() {
    if (OVER == 1) {
        o = texture(u_tex, v_uv);
        o.a = 1.0 - (1.0 - o.a) * (1.0 - 0.30 * min(o.a * 2.5, 1.0));
        return;
    }
    ivec2 c = ivec2(gl_FragCoord.xy), m = textureSize(u_tex, 0) - 1;
    vec4 mid = texelFetch(u_tex, c, 0), sum = vec4(0.0);
    float n = 0.0;
    if (mid.a <= 0.0) { o = vec4(0.0); return; }
    for (int y = -5; y <= 5; y++)
        for (int x = -1; x <= 1; x++) {
            vec4 t = texelFetch(u_tex, clamp(c + ivec2(x, y), ivec2(0), m), 0);
            float k = t.a > 0.0 ? exp(-float(y * y) * 0.07 - float(x * x) * 0.6) * (1.0 - min(abs(t.a - mid.a) * 3.0, 0.95)) : 0.0;
            sum += t * k; n += k;
        }
    o = sum / max(n, 0.001);
}
