#version 450
/* The finished road scene with its glow and its colours, before the gauges are drawn over it. */
layout(push_constant) uniform P {
    vec2 texel; float amount; float look; vec4 area;
    vec4 sun;                                            /* where it is on the screen, how strong its rays; w: speed blur */
    vec4 right, up, front;                               /* the camera's directions in the world; w: where it is */
} p;
layout(constant_id = 0) const int LOOK = 0;             /* 0 original, 1 vivid, 2 warm sunset */
layout(constant_id = 1) const int GLOW = 0;
layout(constant_id = 2) const int SHADE = 0;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(set = 1, binding = 0) uniform sampler2D u_glow;
layout(set = 2, binding = 0) uniform sampler2D u_shade;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
float grey(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
    vec3 c = texelFetch(u_tex, ivec2(gl_FragCoord.xy), 0).rgb;
    if (p.sun.w > 0.0) {                                 /* speed: the picture runs outwards, more towards its edges */
        vec2 s = vec2(textureSize(u_tex, 0)), d = v_uv - vec2((p.area.x + p.area.z) * 0.5, mix(p.area.y, p.area.w, 0.47));
        float k = p.sun.w * smoothstep(0.24, 0.95, length(d * vec2(1.0, (p.area.w - p.area.y) * s.y / s.x) * 1.9));
        if (k > 0.0005) {
            float j = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
            vec3 m = vec3(0.0);
            for (int i = 0; i < 10; i++) m += texture(u_tex, v_uv - d * k * (float(i) + j) / 10.0).rgb;
            c = m / 10.0;
        }
    }
    if (p.look > 0.5) {                                 /* smooth light goes over what a screen shows: eased in, colour kept */
        float m = max(c.r, max(c.g, c.b));
        if (m > 0.65) c *= (0.65 + 0.35 * (1.0 - exp((0.65 - m) / 0.35))) / m;
    }
    c = min(c, vec3(1.0));
    if (SHADE == 1) c *= mix(texture(u_shade, v_uv).r, 1.0, 0.45 * grey(c));      /* light evens it out */
    if (GLOW == 1) {
        vec3 g = texture(u_glow, v_uv).rgb * p.amount;
        g /= 1.0 + max(g.r, max(g.g, g.b));             /* a strong red light stays red, and does not turn white */
        c = 1.0 - (1.0 - c) * (1.0 - g);                /* bright things get brighter, never flat white at once */
    }
    if (LOOK == 1) {
        c = mix(c, c * c * (3.0 - 2.0 * c), 0.35);      /* more contrast */
        c = mix(vec3(grey(c)), c, 1.30);
    } else if (LOOK == 2) {
        float l = grey(c);
        vec3 warm = mix(vec3(1.02, 0.94, 0.94), vec3(1.15, 0.94, 0.76), smoothstep(0.0, 0.7, l));
        c = mix(c * warm, l * vec3(1.24, 0.90, 0.68), 0.38);        /* part of the colour goes, or a blue sky turns green */
        c += vec3(0.020, 0.0, 0.014) * (1.0 - l);
        c = mix(vec3(grey(c)), c, 1.25);
        c = clamp(c, 0.0, 1.0);
        c = mix(c, c * c * (3.0 - 2.0 * c), 0.20);
    }
    o = vec4(clamp(c, 0.0, 1.0), 0.0);
}
