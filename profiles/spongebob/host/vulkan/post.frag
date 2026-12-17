#version 450
// Post-processing of the game's frame at the internal resolution, before it is
// scaled to the window (Settings > Graphics > Post-processing).
//   stage 0: anti-aliasing (FXAA) and sharpening of the new frame, then motion
//            blur: a blend with the previous result (u_history).
//   stage 1: bloom (from the mip chain of stage 0's result), chromatic
//            aberration, color grading, vignette, scanlines and film grain.
layout(set = 0, binding = 0) uniform sampler2D u_frame;
layout(set = 0, binding = 1) uniform sampler2D u_history;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(push_constant) uniform Post {
    vec2 texel;        // 1 / frame size
    float motion_blur; // 0..0.95: weight of the history
    float bloom;       // 0..2
    float bloom_threshold;
    float vignette;    // 0..1
    float saturation;  // 1 = unchanged
    float contrast;    // 1 = unchanged
    float brightness;  // 0 = unchanged (-0.5..0.5)
    float gamma;       // 1 = unchanged
    float sharpen;     // 0..1
    float grain;       // 0..1
    float scanlines;   // 0..1
    float chromatic;   // 0..1
    float time;        // seconds, for the grain
    float bloom_lod;   // mip level the bloom reads
    int stage;
    int fxaa;
    int history_valid;
    float warmth;      // -1 (cool) .. 1 (warm)
    float tint_r, tint_g, tint_b;  // a color the picture is washed in
    float tint;        // 0..1
    float warp;        // 0..1: the picture wobbles, as if under water or in a fever
    float pulse;       // 0..1: the corners darken with a heartbeat
    int color_filter;  // accessibility: 0 off, 1 protanopia, 2 deuteranopia, 3 tritanopia
    float color_filter_strength;  // 0..1
    float high_contrast;          // 0..1: stronger colors and dark outlines
} pc;

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

// FXAA 3.11-style, quality kept low: the frame is small.
vec3 fxaa(vec2 uv) {
    vec3 rgbM = texture(u_frame, uv).rgb;
    vec3 rgbNW = texture(u_frame, uv + vec2(-1.0, -1.0) * pc.texel).rgb;
    vec3 rgbNE = texture(u_frame, uv + vec2(1.0, -1.0) * pc.texel).rgb;
    vec3 rgbSW = texture(u_frame, uv + vec2(-1.0, 1.0) * pc.texel).rgb;
    vec3 rgbSE = texture(u_frame, uv + vec2(1.0, 1.0) * pc.texel).rgb;
    float lM = luma(rgbM), lNW = luma(rgbNW), lNE = luma(rgbNE), lSW = luma(rgbSW), lSE = luma(rgbSE);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if (lMax - lMin < max(0.0312, lMax * 0.125)) return rgbM;
    vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * 0.25 * 0.125, 1.0 / 128.0);
    float scale = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * scale, vec2(-8.0), vec2(8.0)) * pc.texel;
    vec3 a = 0.5 * (texture(u_frame, uv + dir * (1.0 / 3.0 - 0.5)).rgb + texture(u_frame, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(u_frame, uv - dir * 0.5).rgb + texture(u_frame, uv + dir * 0.5).rgb);
    float lB = luma(b);
    return (lB < lMin || lB > lMax) ? a : b;
}

float hash(vec2 p) {
    p = fract(p * vec2(443.897, 441.423));
    p += dot(p, p.yx + 19.19);
    return fract((p.x + p.y) * p.x);
}

// Daltonization: simulate how the viewer sees the color (Machado et al. 2009,
// severity 1, linear RGB), then move what they lose into channels they see.
vec3 to_linear(vec3 c) { return pow(c, vec3(2.2)); }
vec3 to_srgb(vec3 c) { return pow(max(c, 0.0), vec3(1.0 / 2.2)); }

vec3 daltonize(vec3 color, int kind, float strength) {
    mat3 sim;
    if (kind == 1)
        sim = mat3(0.152286, 0.114503, -0.003882, 1.052583, 0.786281, -0.048116, -0.204868, 0.099216, 1.051998);
    else if (kind == 2)
        sim = mat3(0.367322, 0.280085, -0.011820, 0.860646, 0.672501, 0.042940, -0.227968, 0.047413, 0.968881);
    else
        sim = mat3(1.255528, -0.078411, 0.004733, -0.076749, 0.930809, 0.691367, -0.178779, 0.147602, 0.303900);
    vec3 lin = to_linear(color);
    vec3 error = lin - sim * lin;
    // Red/green loss goes to blue and brightness; blue loss goes to red and green.
    vec3 shift = kind == 3 ? vec3(error.b * 0.7, error.b * 0.7, 0.0)
                           : vec3(0.0, error.r * 0.7, error.r + error.g * 0.7);
    return clamp(to_srgb(lin + shift * strength), 0.0, 1.0);
}

// High contrast: dark outlines where the brightness changes sharply (Sobel), and
// stronger colors.
vec3 high_contrast(vec3 color, vec2 uv, float amount) {
    // Sampled two texels apart with bilinear filtering: the fine grain of
    // textures (carpets, sand) blurs away and only shapes keep an outline.
    vec2 o = pc.texel * 1.5;
    float tl = luma(texture(u_frame, uv + vec2(-o.x, -o.y)).rgb);
    float t = luma(texture(u_frame, uv + vec2(0.0, -o.y)).rgb);
    float tr = luma(texture(u_frame, uv + vec2(o.x, -o.y)).rgb);
    float l = luma(texture(u_frame, uv + vec2(-o.x, 0.0)).rgb);
    float r = luma(texture(u_frame, uv + vec2(o.x, 0.0)).rgb);
    float bl = luma(texture(u_frame, uv + vec2(-o.x, o.y)).rgb);
    float b = luma(texture(u_frame, uv + vec2(0.0, o.y)).rgb);
    float br = luma(texture(u_frame, uv + vec2(o.x, o.y)).rgb);
    float gx = (tr + 2.0 * r + br) - (tl + 2.0 * l + bl);
    float gy = (bl + 2.0 * b + br) - (tl + 2.0 * t + tr);
    float edge = smoothstep(0.45, 1.0, sqrt(gx * gx + gy * gy));
    color = (color - 0.5) * (1.0 + 0.35 * amount) + 0.5;
    color = mix(vec3(luma(color)), color, 1.0 + 0.25 * amount);
    return clamp(color, 0.0, 1.0) * (1.0 - edge * amount * 0.8);
}

void main() {
    if (pc.stage == 0) {
        vec3 color = pc.fxaa != 0 ? fxaa(v_uv) : texture(u_frame, v_uv).rgb;
        if (pc.sharpen > 0.0) {
            // Contrast-adaptive: sharpen less where the neighborhood already contrasts.
            vec3 n = texture(u_frame, v_uv + vec2(0.0, -pc.texel.y)).rgb;
            vec3 s = texture(u_frame, v_uv + vec2(0.0, pc.texel.y)).rgb;
            vec3 e = texture(u_frame, v_uv + vec2(pc.texel.x, 0.0)).rgb;
            vec3 w = texture(u_frame, v_uv + vec2(-pc.texel.x, 0.0)).rgb;
            vec3 lo = min(color, min(min(n, s), min(e, w)));
            vec3 hi = max(color, max(max(n, s), max(e, w)));
            vec3 amount = sqrt(clamp(min(lo, 1.0 - hi) / max(hi, vec3(1e-4)), 0.0, 1.0)) * (-0.125 - 0.075 * pc.sharpen);
            color = clamp((color + (n + s + e + w) * amount) / (1.0 + 4.0 * amount), 0.0, 1.0);
        }
        if (pc.history_valid != 0 && pc.motion_blur > 0.0)
            color = mix(color, texture(u_history, v_uv).rgb, pc.motion_blur);
        o_color = vec4(color, 1.0);
        return;
    }

    vec2 uv = v_uv;
    if (pc.warp > 0.0) {
        // Slow waves that grow toward the edges, plus a breathing zoom.
        vec2 d = uv - 0.5;
        float edge = 0.35 + dot(d, d) * 2.6;
        uv += pc.warp * edge * 0.006 * vec2(sin(uv.y * 23.0 + pc.time * 1.7) + 0.5 * sin(uv.y * 57.0 - pc.time * 2.9),
                                            cos(uv.x * 19.0 + pc.time * 1.3));
        uv = 0.5 + (uv - 0.5) * (1.0 - pc.warp * 0.012 * (1.0 + sin(pc.time * 0.9)));
    }
    vec3 color;
    if (pc.chromatic > 0.0) {
        vec2 offset = (uv - 0.5) * pc.chromatic * 0.012;
        color = vec3(texture(u_frame, uv + offset).r, texture(u_frame, uv).g, texture(u_frame, uv - offset).b);
    } else {
        color = texture(u_frame, uv).rgb;
    }
    if (pc.bloom > 0.0) {
        vec3 glow = textureLod(u_frame, uv, pc.bloom_lod).rgb * 0.5 +
                    textureLod(u_frame, uv, pc.bloom_lod + 1.0).rgb * 0.3 +
                    textureLod(u_frame, uv, pc.bloom_lod + 2.0).rgb * 0.2;
        float bright = luma(glow);
        glow *= smoothstep(pc.bloom_threshold, min(pc.bloom_threshold + 0.35, 1.0), bright);
        color += glow * pc.bloom;
    }
    color += pc.brightness;
    color = (color - 0.5) * pc.contrast + 0.5;
    color = mix(vec3(luma(color)), color, pc.saturation);
    color *= vec3(1.0 + 0.08 * pc.warmth, 1.0, 1.0 - 0.08 * pc.warmth);
    color = pow(clamp(color, 0.0, 1.0), vec3(1.0 / pc.gamma));
    if (pc.tint > 0.0) {
        // Keep the light and dark of the picture, take the hue of the tint.
        vec3 tint = vec3(pc.tint_r, pc.tint_g, pc.tint_b);
        float l = luma(color);
        vec3 washed = l < 0.5 ? 2.0 * l * tint : 1.0 - 2.0 * (1.0 - l) * (1.0 - tint);
        color = mix(color, washed, pc.tint);
    }
    float vignette = pc.vignette;
    if (pc.pulse > 0.0) {
        // Lub-dub, about 70 beats a minute.
        float beat = fract(pc.time * 1.15);
        float thump = exp(-beat * 18.0) + 0.6 * exp(-max(beat - 0.18, 0.0) * 18.0) * step(0.18, beat);
        vignette = clamp(vignette + pc.pulse * (0.25 + 0.45 * thump), 0.0, 1.0);
    }
    if (vignette > 0.0) {
        vec2 d = v_uv - 0.5;
        color *= 1.0 - vignette * smoothstep(0.25, 0.75, dot(d, d) * 2.0);
    }
    if (pc.scanlines > 0.0) {
        float line = 0.5 + 0.5 * cos(v_uv.y * 272.0 * 6.2831853);
        color *= 1.0 - pc.scanlines * 0.45 * line;
    }
    if (pc.high_contrast > 0.0) color = high_contrast(clamp(color, 0.0, 1.0), uv, pc.high_contrast);
    if (pc.color_filter != 0 && pc.color_filter_strength > 0.0)
        color = daltonize(clamp(color, 0.0, 1.0), pc.color_filter, pc.color_filter_strength);
    if (pc.grain > 0.0)
        color += (hash(v_uv / pc.texel + fract(pc.time) * 1000.0) - 0.5) * pc.grain * 0.12;
    o_color = vec4(clamp(color, 0.0, 1.0), 1.0);
}
