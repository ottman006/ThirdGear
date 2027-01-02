#version 450
/* takes the grain out of shade.frag's picture: the 4 x 4 places around that are about as far away */
layout(push_constant) uniform P { vec2 texel; float amount; float look; vec4 area; } p;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
void main() {
    ivec2 c = ivec2(gl_FragCoord.xy), m = textureSize(u_tex, 0) - 1;
    float w = texelFetch(u_tex, c, 0).g, sum = 0.0, n = 0.0;
    for (int y = -2; y < 2; y++)
        for (int x = -2; x < 2; x++) {
            vec2 t = texelFetch(u_tex, clamp(c + ivec2(x, y), ivec2(0), m), 0).rg;
            float k = max(1.0 - abs(t.g - w) / (0.03 * w + 0.05), 0.0) + 0.001;
            sum += t.r * k; n += k;
        }
    o = vec4(sum / n, w, 0.0, 1.0);
}
