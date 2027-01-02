#version 450
/* As gfx_gl.c's, with what does not change inside a draw fixed when the pipeline is made: a draw without
 * an alpha test has no discard in it, so the GPU can test depth before it shades. */
layout(push_constant) uniform P { vec2 scale; float zoff; float aref; vec4 fog; } p;
layout(constant_id = 0) const int TEXTURED = 1;
layout(constant_id = 1) const int TEXOP = 0;
layout(constant_id = 2) const int SPEC = 0;
layout(constant_id = 3) const int ATEST = 0;
layout(constant_id = 4) const int AFUNC = 7;
layout(constant_id = 5) const int FOG = 0;              /* 1 as the corners say, 2 worked out here */
layout(constant_id = 6) const int BEAM = 0;             /* a headlight's light on a surface: 1 times the surface, 2 added but weaker */
/* A light on a surface. Its corners' w are the lamp's and differ a lot, so at an edge that covers only a part of a dot
 * (edge smoothing), what is worked out for the dot's middle, outside of the surface, can be far too bright: dots of
 * light along edges. So lights take it from the covered part (centroid). */
layout(constant_id = 7) const int LIGHT = 0;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(location = 0) in vec4 v_col;
layout(location = 1) in vec4 v_spec;
layout(location = 2) in vec2 v_uv;
layout(location = 3) centroid in vec4 v_col_in;
layout(location = 4) centroid in vec2 v_uv_in;
layout(location = 0) out vec4 o;
void main() {
    vec4 c = LIGHT == 1 ? v_col_in : v_col;
    if (TEXTURED == 1) {
        vec4 t = texture(u_tex, LIGHT == 1 ? v_uv_in : v_uv);
        if (TEXOP == 0) c = t * c;
        else if (TEXOP == 1) c = t;
        else if (TEXOP == 2) c = vec4(t.rgb + c.rgb, t.a * c.a);
        else if (TEXOP == 3) c = vec4(t.rgb * c.rgb * 2.0, t.a * c.a);
        else c = vec4(t.rgb * c.rgb * 4.0, t.a * c.a);
    }
    if (SPEC == 1) c.rgb += v_spec.rgb;
    if (ATEST == 1) {
        float a = floor(c.a * 255.0 + 0.5);
        bool pass = AFUNC == 0 ? false : AFUNC == 1 ? a < p.aref : AFUNC == 2 ? a == p.aref :
                    AFUNC == 3 ? a <= p.aref : AFUNC == 4 ? a > p.aref : AFUNC == 5 ? a != p.aref :
                    AFUNC == 6 ? a >= p.aref : true;
        if (!pass) discard;
    }
    if (FOG == 1) c.rgb = mix(p.fog.rgb, c.rgb, v_spec.a);
    else if (FOG == 2) c.rgb = mix(p.fog.rgb, c.rgb, exp(-p.fog.a / gl_FragCoord.w));     /* fog.a: how dense; 1 / w is how far */
    o = clamp(c, 0.0, 1.0);
    if (BEAM == 1) o = vec4(o.rgb * o.a * v_spec.a * p.fog.rgb, 0.0);                     /* fog: how strong, in each colour */
    if (BEAM == 2) o.rgb *= p.fog.a;
}
