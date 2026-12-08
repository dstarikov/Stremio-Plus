// Stremio - Multi-pass GPU video upscaler and FidelityFX CAS sharpening.
// Copyright (C) 2026 Stremio PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_upscaler.h"
#include "upscaling_layers.h"
#include "gfx/gl_program.hpp"
#include "util.h"
#include <GL/glcorearb.h>
#include <algorithm>
#include <cstring>

namespace {

constexpr int kMaxWidth = 3840;
constexpr int kMaxHeight = 2160;

constexpr const char* kVertexShader = R"GLSL(
out vec2 uv;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

// Separable Lanczos-2 (4-tap windowed sinc) horizontal and vertical passes.
constexpr const char* kLanczosFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform vec2 u_src_size;
uniform vec2 u_axis;

float lanczos2(float x) {
    x = abs(x);
    if (x < 1e-4) return 1.0;
    if (x >= 2.0) return 0.0;
    float px = 3.14159265359 * x;
    return (sin(px) / px) * (sin(px * 0.5) / (px * 0.5));
}

void main() {
    vec2 inv_src = 1.0 / u_src_size;
    float pos = dot(uv * u_src_size, u_axis) - 0.5;
    float base = floor(pos);
    float f = pos - base;

    vec3 sum = vec3(0.0);
    float wsum = 0.0;
    vec3 mn = vec3(1.0);
    vec3 mx = vec3(0.0);

    for (int i = -1; i <= 2; ++i) {
        float fi = float(i);
        float w = lanczos2(fi - f);
        vec2 coord = uv + u_axis * ((base + fi + 0.5) * inv_src - dot(uv, u_axis));
        vec3 s = texture(u_tex, clamp(coord, vec2(0.0), vec2(1.0))).rgb;
        sum += s * w;
        wsum += w;
        if (i == 0 || i == 1) {
            mn = min(mn, s);
            mx = max(mx, s);
        }
    }
    vec3 res = sum / max(wsum, 1e-5);
    color = vec4(clamp(res, mn, mx), 1.0);
}
)GLSL";

// AMD FidelityFX FSR 1.0 EASU (Edge-Adaptive Spatial Upsampling) 12-tap elliptical filter.
constexpr const char* kFsr1EasuFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform vec2 u_src_size;

float luma(vec3 c) {
    return 0.5 * c.r + c.g + 0.5 * c.b;
}

void easu_set(inout vec2 dir, inout float len, vec2 pp, bool biS, bool biT, bool biU, bool biV,
              float lA, float lB, float lC, float lD, float lE) {
    float w = 0.0;
    if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
    if (biT) w = pp.x * (1.0 - pp.y);
    if (biU) w = (1.0 - pp.x) * pp.y;
    if (biV) w = pp.x * pp.y;
    float dc = lD - lC;
    float cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = lenX > 1e-5 ? 1.0 / lenX : 0.0;
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;

    float ec = lE - lC;
    float ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = lenY > 1e-5 ? 1.0 / lenY : 0.0;
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void easu_tap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len2, float lob, float clp, vec3 c) {
    vec2 v;
    v.x = off.x * dir.x + off.y * dir.y;
    v.y = off.x * (-dir.y) + off.y * dir.x;
    v *= len2;
    float d2 = min(dot(v, v), clp);
    float wB = 0.4 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = (25.0 / 16.0) * wB - (9.0 / 16.0);
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

void main() {
    vec2 inv_src = 1.0 / u_src_size;
    vec2 pp = uv * u_src_size - 0.5;
    vec2 fp = floor(pp);
    pp -= fp;
    vec2 base = (fp + 0.5) * inv_src;

    // 12-tap cross neighborhood:
    //     b  c
    //  e  f  g  h
    //  i  j  k  l
    //     n  o
    vec3 b = texture(u_tex, base + vec2( 0.0, -1.0) * inv_src).rgb;
    vec3 c = texture(u_tex, base + vec2( 1.0, -1.0) * inv_src).rgb;
    vec3 e = texture(u_tex, base + vec2(-1.0,  0.0) * inv_src).rgb;
    vec3 f = texture(u_tex, base + vec2( 0.0,  0.0) * inv_src).rgb;
    vec3 g = texture(u_tex, base + vec2( 1.0,  0.0) * inv_src).rgb;
    vec3 h = texture(u_tex, base + vec2( 2.0,  0.0) * inv_src).rgb;
    vec3 i = texture(u_tex, base + vec2(-1.0,  1.0) * inv_src).rgb;
    vec3 j = texture(u_tex, base + vec2( 0.0,  1.0) * inv_src).rgb;
    vec3 k = texture(u_tex, base + vec2( 1.0,  1.0) * inv_src).rgb;
    vec3 l = texture(u_tex, base + vec2( 2.0,  1.0) * inv_src).rgb;
    vec3 n = texture(u_tex, base + vec2( 0.0,  2.0) * inv_src).rgb;
    vec3 o = texture(u_tex, base + vec2( 1.0,  2.0) * inv_src).rgb;

    float lB = luma(b), lC = luma(c);
    float lE = luma(e), lF = luma(f), lG = luma(g), lH = luma(h);
    float lI = luma(i), lJ = luma(j), lK = luma(k), lL = luma(l);
    float lN = luma(n), lO = luma(o);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    easu_set(dir, len, pp, true,  false, false, false, lB, lE, lF, lG, lJ);
    easu_set(dir, len, pp, false, true,  false, false, lC, lF, lG, lH, lK);
    easu_set(dir, len, pp, false, false, true,  false, lF, lI, lJ, lK, lN);
    easu_set(dir, len, pp, false, false, false, true,  lG, lJ, lK, lL, lO);

    float dirR = dot(dir, dir);
    if (dirR < 1e-6) {
        dir = vec2(1.0, 0.0);
    } else {
        dir *= inversesqrt(dirR);
    }

    len = len * 0.5;
    len *= len;
    float stretch = 1.0 / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + (1.0 / 4.0 - 0.04 - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 aC = vec3(0.0);
    float aW = 0.0;
    easu_tap(aC, aW, vec2( 0.0, -1.0) - pp, dir, len2, lob, clp, b);
    easu_tap(aC, aW, vec2( 1.0, -1.0) - pp, dir, len2, lob, clp, c);
    easu_tap(aC, aW, vec2(-1.0,  0.0) - pp, dir, len2, lob, clp, e);
    easu_tap(aC, aW, vec2( 0.0,  0.0) - pp, dir, len2, lob, clp, f);
    easu_tap(aC, aW, vec2( 1.0,  0.0) - pp, dir, len2, lob, clp, g);
    easu_tap(aC, aW, vec2( 2.0,  0.0) - pp, dir, len2, lob, clp, h);
    easu_tap(aC, aW, vec2(-1.0,  1.0) - pp, dir, len2, lob, clp, i);
    easu_tap(aC, aW, vec2( 0.0,  1.0) - pp, dir, len2, lob, clp, j);
    easu_tap(aC, aW, vec2( 1.0,  1.0) - pp, dir, len2, lob, clp, k);
    easu_tap(aC, aW, vec2( 2.0,  1.0) - pp, dir, len2, lob, clp, l);
    easu_tap(aC, aW, vec2( 0.0,  2.0) - pp, dir, len2, lob, clp, n);
    easu_tap(aC, aW, vec2( 1.0,  2.0) - pp, dir, len2, lob, clp, o);

    vec3 min4 = min(min(f, g), min(j, k));
    vec3 max4 = max(max(f, g), max(j, k));
    color = vec4(clamp(aC / max(aW, 1e-5), min4, max4), 1.0);
}
)GLSL";

// Stage 0: Fast GradFun-style multi-radius debanding + triangular ordered dither.
constexpr const char* kDebandFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform vec2 u_src_size;
uniform float u_threshold;
uniform float u_radius;
uniform float u_grain;

float ign(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main() {
    vec3 orig = texture(u_tex, uv).rgb;
    vec2 inv = 1.0 / u_src_size;
    float r1 = ign(gl_FragCoord.xy);
    float r2 = ign(gl_FragCoord.xy + vec2(17.0, 31.0));
    float ang = r1 * 6.28318530718;
    float dist = (0.25 + 0.75 * r2) * u_radius;
    vec2 d1 = vec2(cos(ang), sin(ang)) * dist * inv;
    vec2 d2 = vec2(-d1.y, d1.x);

    vec3 s1 = texture(u_tex, clamp(uv + d1, 0.0, 1.0)).rgb;
    vec3 s2 = texture(u_tex, clamp(uv - d1, 0.0, 1.0)).rgb;
    vec3 s3 = texture(u_tex, clamp(uv + d2, 0.0, 1.0)).rgb;
    vec3 s4 = texture(u_tex, clamp(uv - d2, 0.0, 1.0)).rgb;

    vec3 avg = (s1 + s2 + s3 + s4) * 0.25;
    vec3 diff = abs(orig - avg);
    vec3 max_diff = max(max(abs(orig - s1), abs(orig - s2)),
                        max(abs(orig - s3), abs(orig - s4)));
    vec3 w = clamp(max(diff, max_diff * 0.5) / max(u_threshold, 1e-5), 0.0, 1.0);
    vec3 res = mix(avg, orig, w * w);

    float tri = (r1 + r2 - 1.0) * u_grain;
    color = vec4(clamp(res + tri, 0.0, 1.0), 1.0);
}
)GLSL";

// BT.709 Luma extraction for FSRCNNX.
constexpr const char* kLumaExtractFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;

void main() {
    vec3 rgb = texture(u_tex, uv).rgb;
    float y = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
    color = vec4(y, 0.0, 0.0, 1.0);
}
)GLSL";

// BT.709 Upscaled Luma + smoothly upsampled CbCr recombination.
constexpr const char* kLumaRecombineFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform sampler2D u_luma_tex;

void main() {
    float y_up = texture(u_luma_tex, uv).r;
    vec3 rgb_orig = texture(u_tex, uv).rgb;
    float y_orig = dot(rgb_orig, vec3(0.2126, 0.7152, 0.0722));
    float cb = (rgb_orig.b - y_orig) / 1.8556;
    float cr = (rgb_orig.r - y_orig) / 1.5748;
    vec3 res = vec3(
        y_up + 1.5748 * cr,
        y_up - 0.187324 * cb - 0.468124 * cr,
        y_up + 1.8556 * cb
    );
    color = vec4(clamp(res, 0.0, 1.0), 1.0);
}
)GLSL";

// Stage 3: Picture adjustments (brightness, contrast, gamma, saturation).
constexpr const char* kPictureFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform float u_brightness;
uniform float u_contrast;
uniform float u_saturation;
uniform float u_gamma;

void main() {
    vec3 c = texture(u_tex, uv).rgb;
    c = clamp(c + u_brightness, 0.0, 1.0);
    c = clamp((c - 0.5) * u_contrast + 0.5, 0.0, 1.0);
    if (abs(u_gamma - 1.0) > 1e-4) {
        c = pow(max(c, vec3(0.0)), vec3(1.0 / max(u_gamma, 1e-3)));
    }
    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = mix(vec3(l), c, u_saturation);
    color = vec4(clamp(c, 0.0, 1.0), 1.0);
}
)GLSL";

// Simple texture copy for split-screen snapshot isolation.
constexpr const char* kCopyFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;

void main() {
    color = texture(u_tex, uv);
}
)GLSL";

// Split-screen comparison with a dark outline around the light divider.
constexpr const char* kSplitCompareFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_left_tex;
uniform sampler2D u_right_tex;
uniform float u_split;
uniform float u_divider_unit;
uniform float u_divider_white;

void main() {
    float distance_to_split = abs(uv.x - u_split);
    if (distance_to_split <= u_divider_unit) {
        color = vec4(vec3(u_divider_white), 1.0);
    } else if (distance_to_split <= 2.0 * u_divider_unit) {
        color = vec4(0.0, 0.0, 0.0, 1.0);
    } else if (uv.x < u_split) {
        color = texture(u_left_tex, uv);
    } else {
        color = texture(u_right_tex, uv);
    }
}
)GLSL";

// Stage 2: AMD FidelityFX CAS (Contrast Adaptive Sharpening).
constexpr const char* kCasFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform vec2 u_src_size;
uniform float u_sharpness;

void main() {
    vec2 t = 1.0 / u_src_size;
    vec3 a = texture(u_tex, uv + vec2(-t.x, -t.y)).rgb;
    vec3 b = texture(u_tex, uv + vec2( 0.0, -t.y)).rgb;
    vec3 c = texture(u_tex, uv + vec2( t.x, -t.y)).rgb;
    vec3 d = texture(u_tex, uv + vec2(-t.x,  0.0)).rgb;
    vec3 e = texture(u_tex, uv).rgb;
    vec3 f = texture(u_tex, uv + vec2( t.x,  0.0)).rgb;
    vec3 g = texture(u_tex, uv + vec2(-t.x,  t.y)).rgb;
    vec3 h = texture(u_tex, uv + vec2( 0.0,  t.y)).rgb;
    vec3 i = texture(u_tex, uv + vec2( t.x,  t.y)).rgb;

    vec3 mn = min(min(min(d, e), min(f, b)), h);
    vec3 mx = max(max(max(d, e), max(f, b)), h);
    mn = min(mn, min(min(a, c), min(g, i))) * 0.5 + mn * 0.5;
    mx = max(mx, max(max(a, c), max(g, i))) * 0.5 + mx * 0.5;

    vec3 rcp_mx = 1.0 / max(mx, vec3(1e-5));
    vec3 amp = clamp(min(mn, 2.0 - mx) * rcp_mx, vec3(0.0), vec3(1.0));
    amp = sqrt(amp);

    float peak = -1.0 / mix(8.0, 5.0, clamp(u_sharpness, 0.0, 1.0));
    vec3 w = amp * peak;
    vec3 rcp_w = 1.0 / (4.0 * w + 1.0);
    vec3 res = ((b + d + f + h) * w + e) * rcp_w;
    color = vec4(clamp(res, 0.0, 1.0), 1.0);
}
)GLSL";

GLenum drain_gl_errors() {
    const GLenum first = glGetError();
    if (first != GL_NO_ERROR) {
        for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {}
    }
    return first;
}

std::vector<std::string> anime4k_chain(const std::string& dir, VideoUpscaler::UpscalerMode mode) {
    using M = VideoUpscaler::UpscalerMode;
    auto p = [&](const char* file) {
        if (dir.empty()) return std::string(file);
        if (dir.back() == '/' || dir.back() == '\\') return dir + file;
        return dir + "/" + file;
    };
    const std::string clamp_hl = p("Anime4K_Clamp_Highlights.glsl");
    const std::string down_x2  = p("Anime4K_AutoDownscalePre_x2.glsl");
    const std::string down_x4  = p("Anime4K_AutoDownscalePre_x4.glsl");
    const std::string rest_s   = p("Anime4K_Restore_CNN_S.glsl");
    const std::string rest_m   = p("Anime4K_Restore_CNN_M.glsl");
    const std::string rest_vl  = p("Anime4K_Restore_CNN_VL.glsl");
    const std::string soft_s   = p("Anime4K_Restore_CNN_Soft_S.glsl");
    const std::string soft_m   = p("Anime4K_Restore_CNN_Soft_M.glsl");
    const std::string soft_vl  = p("Anime4K_Restore_CNN_Soft_VL.glsl");
    const std::string up_s     = p("Anime4K_Upscale_CNN_x2_S.glsl");
    const std::string up_m     = p("Anime4K_Upscale_CNN_x2_M.glsl");
    const std::string up_vl    = p("Anime4K_Upscale_CNN_x2_VL.glsl");
    const std::string updn_m   = p("Anime4K_Upscale_Denoise_CNN_x2_M.glsl");
    const std::string updn_vl  = p("Anime4K_Upscale_Denoise_CNN_x2_VL.glsl");

    switch (mode) {
    case M::A4kAFast:  return {clamp_hl, rest_m, up_m, down_x2, down_x4, up_s};
    case M::A4kBFast:  return {clamp_hl, soft_m, up_m, down_x2, down_x4, up_s};
    case M::A4kCFast:  return {clamp_hl, updn_m, down_x2, down_x4, up_s};
    case M::A4kAAFast: return {clamp_hl, rest_m, up_m, down_x2, down_x4, rest_s, up_s};
    case M::A4kBBFast: return {clamp_hl, soft_m, up_m, down_x2, down_x4, soft_s, up_s};
    case M::A4kCAFast: return {clamp_hl, updn_m, down_x2, down_x4, rest_s, up_s};
    case M::A4kAHq:    return {clamp_hl, rest_vl, up_vl, down_x2, down_x4, up_m};
    case M::A4kBHq:    return {clamp_hl, soft_vl, up_vl, down_x2, down_x4, up_m};
    case M::A4kCHq:    return {clamp_hl, updn_vl, down_x2, down_x4, up_m};
    case M::A4kAAHq:   return {clamp_hl, rest_vl, up_vl, down_x2, down_x4, rest_m, up_m};
    case M::A4kBBHq:   return {clamp_hl, soft_vl, up_vl, down_x2, down_x4, soft_m, up_m};
    case M::A4kCAHq:   return {clamp_hl, updn_vl, down_x2, down_x4, rest_m, up_m};
    default:           return {};
    }
}

} // namespace

VideoUpscaler::UpscalerMode VideoUpscaler::parse_mode(const std::string& name) {
    if (name == "lanczos") return UpscalerMode::Lanczos;
    if (name == "fsr1") return UpscalerMode::Fsr1;
    if (name == "fsrcnnx") return UpscalerMode::Fsrcnnx;
    if (name == "a4k_restore") return UpscalerMode::A4kRestore;
    if (name == "a4k_restore_fsr1") return UpscalerMode::A4kRestoreFsr1;
    if (name == "a4k_restore_lanczos") return UpscalerMode::A4kRestoreLanczos;
    if (name == "a4k_a_fast" || name == "anime4k_fast") return UpscalerMode::A4kAFast;
    if (name == "a4k_b_fast") return UpscalerMode::A4kBFast;
    if (name == "a4k_c_fast") return UpscalerMode::A4kCFast;
    if (name == "a4k_aa_fast") return UpscalerMode::A4kAAFast;
    if (name == "a4k_bb_fast") return UpscalerMode::A4kBBFast;
    if (name == "a4k_ca_fast") return UpscalerMode::A4kCAFast;
    if (name == "a4k_a_hq" || name == "anime4k_hq") return UpscalerMode::A4kAHq;
    if (name == "a4k_b_hq") return UpscalerMode::A4kBHq;
    if (name == "a4k_c_hq") return UpscalerMode::A4kCHq;
    if (name == "a4k_aa_hq") return UpscalerMode::A4kAAHq;
    if (name == "a4k_bb_hq") return UpscalerMode::A4kBBHq;
    if (name == "a4k_ca_hq") return UpscalerMode::A4kCAHq;
    return UpscalerMode::Off;
}

std::vector<VideoUpscaler::UpscalerMode> VideoUpscaler::parse_layers(const std::string& value) {
    std::vector<UpscalerMode> result;
    for (const auto& id : upscaling::unpack(value)) result.push_back(parse_mode(id));
    return result;
}

VideoUpscaler::DebandMode VideoUpscaler::parse_deband(const std::string& name) {
    if (name == "low") return DebandMode::Low;
    if (name == "medium") return DebandMode::Medium;
    if (name == "high") return DebandMode::High;
    return DebandMode::Off;
}

bool VideoUpscaler::is_anime4k(UpscalerMode mode) {
    return (mode >= UpscalerMode::A4kAFast && mode <= UpscalerMode::A4kCAHq) ||
           mode == UpscalerMode::A4kRestoreFsr1 || mode == UpscalerMode::A4kRestoreLanczos;
}

std::string VideoUpscaler::resolve_fsrcnnx_path() const {
    if (shader_dir_.empty()) return {};
    std::string dir = shader_dir_;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    const char* file = "FSRCNNX_x2_8-0-4-1.glsl";
    auto ends_with = [](const std::string& s, const char* suf) {
        const size_t n = std::strlen(suf);
        return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
    };
    if (ends_with(dir, "/anime4k") || ends_with(dir, "\\anime4k")) {
        const std::string sibling = dir.substr(0, dir.size() - 7) + "fsrcnnx/" + file;
        if (file_exists(sibling)) return sibling;
    }
    const std::string sub = dir + "/fsrcnnx/" + file;
    if (file_exists(sub)) return sub;
    const std::string direct = dir + "/" + file;
    if (file_exists(direct)) return direct;
    return {};
}

void VideoUpscaler::set_shader_dir(const std::string& dir) {
    shader_dir_ = dir;
}

VideoUpscaler::~VideoUpscaler() {
    release();
}

void VideoUpscaler::release_target(Target& t) {
    if (t.fbo) {
        glDeleteFramebuffers(1, &t.fbo);
        t.fbo = 0;
    }
    if (t.tex) {
        glDeleteTextures(1, &t.tex);
        t.tex = 0;
    }
    t.w = 0;
    t.h = 0;
    t.internal_format = 0;
}

void VideoUpscaler::release() {
    a4k_runner_.release();
    release_target(targets_[0]);
    release_target(targets_[1]);
    release_target(layer_input_);
    release_target(deband_target_);
    release_target(luma_target_);
    release_target(picture_target_);
    release_target(compare_left_target_);
    release_target(compare_out_target_);
    auto del_prog = [](ProgramSlot& s) {
        if (s.id) {
            glDeleteProgram(s.id);
            s.id = 0;
        }
        s.failed = false;
    };
    del_prog(prog_deband_);
    del_prog(prog_luma_extract_);
    del_prog(prog_luma_recombine_);
    del_prog(prog_lanczos_h_);
    del_prog(prog_lanczos_v_);
    del_prog(prog_fsr1_);
    del_prog(prog_cas_);
    del_prog(prog_picture_);
    del_prog(prog_copy_);
    del_prog(prog_split_compare_);
    if (vao_) {
        glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    out_w_ = 0;
    out_h_ = 0;
    active_last_ = false;
}

bool VideoUpscaler::ensure_vao() {
    if (vao_) return true;
    glGenVertexArrays(1, &vao_);
    return vao_ != 0;
}

bool VideoUpscaler::ensure_program(ProgramSlot& slot, const char* label, const char* frag_src) {
    if (slot.id) return true;
    if (slot.failed) return false;
    slot.id = hui::gfx::build_program(label, kVertexShader, frag_src);
    if (!slot.id) {
        slot.failed = true;
        dlog("upscaler: shader '%s' failed to compile; falling back", label);
        return false;
    }
    return true;
}

bool VideoUpscaler::ensure_target(Target& t, int w, int h, uint32_t internal_format) {
    w = std::clamp(w, 1, kMaxWidth);
    h = std::clamp(h, 1, kMaxHeight);
    if (t.fbo && t.tex && t.w == w && t.h == h && t.internal_format == internal_format) {
        return true;
    }
    release_target(t);
    drain_gl_errors();

    glGenTextures(1, &t.tex);
    glBindTexture(GL_TEXTURE_2D, t.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);

    GLenum upload_fmt = GL_RGBA;
    GLenum type = GL_UNSIGNED_BYTE;
    if (internal_format == GL_RGB10_A2) {
        type = GL_UNSIGNED_INT_2_10_10_10_REV;
    } else if (internal_format == GL_R16F) {
        upload_fmt = GL_RED;
        type = GL_HALF_FLOAT;
    } else if (internal_format == GL_RGBA16F) {
        upload_fmt = GL_RGBA;
        type = GL_HALF_FLOAT;
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GLint(internal_format), w, h, 0, upload_fmt, type, nullptr);
    GLenum err = drain_gl_errors();
    if (!t.tex || err != GL_NO_ERROR) {
        release_target(t);
        return false;
    }

    glGenFramebuffers(1, &t.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    err = drain_gl_errors();
    if (status != GL_FRAMEBUFFER_COMPLETE || err != GL_NO_ERROR) {
        release_target(t);
        return false;
    }

    t.w = w;
    t.h = h;
    t.internal_format = internal_format;
    return true;
}

void VideoUpscaler::draw_pass(uint32_t program, uint32_t in_tex, Target& target, int out_w, int out_h) {
    glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
    glViewport(0, 0, out_w, out_h);
    glUseProgram(program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, in_tex);
    glUniform1i(glGetUniformLocation(program, "u_tex"), 0);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

uint32_t VideoUpscaler::run_pipeline(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                                     std::span<const UpscalerMode> layers, int sharpening_pct, bool hdr_pq,
                                     DebandMode deband, const PictureSettings& picture,
                                     int& cur_w_out, int& cur_h_out) {
    sharpening_pct = std::clamp(sharpening_pct, 0, 100);
    dst_w = std::clamp(dst_w, 1, kMaxWidth);
    dst_h = std::clamp(dst_h, 1, kMaxHeight);

    const uint32_t fmt = hdr_pq ? GL_RGB10_A2 : GL_RGBA8;
    uint32_t cur_tex = src_tex;
    int cur_w = src_w;
    int cur_h = src_h;
    int next_target = 0;

    // Stage 0: Debanding + Ordered Dither (before Stage 1 so compression banding
    // is smoothed before upscaling/sharpening amplifies it).
    if (deband != DebandMode::Off) {
        float threshold = 0.015f;
        float radius = 12.0f;
        float grain = 0.003f;
        if (deband == DebandMode::Medium) {
            threshold = 0.030f;
            radius = 16.0f;
            grain = 0.005f;
        } else if (deband == DebandMode::High) {
            threshold = 0.055f;
            radius = 24.0f;
            grain = 0.008f;
        }
        const int dw = std::clamp(cur_w, 1, kMaxWidth);
        const int dh = std::clamp(cur_h, 1, kMaxHeight);
        if (ensure_program(prog_deband_, "Upscaler Deband", kDebandFrag) &&
            ensure_target(deband_target_, dw, dh, fmt)) {
            glUseProgram(prog_deband_.id);
            glUniform2f(glGetUniformLocation(prog_deband_.id, "u_src_size"), float(cur_w), float(cur_h));
            glUniform1f(glGetUniformLocation(prog_deband_.id, "u_threshold"), threshold);
            glUniform1f(glGetUniformLocation(prog_deband_.id, "u_radius"), radius);
            glUniform1f(glGetUniformLocation(prog_deband_.id, "u_grain"), grain);
            draw_pass(prog_deband_.id, cur_tex, deband_target_, dw, dh);
            cur_tex = deband_target_.tex;
            cur_w = dw;
            cur_h = dh;
        }
    }

    auto run_lanczos = [&](int in_w, int in_h) {
        const int capped_h = std::min(in_h, kMaxHeight);
        if (ensure_program(prog_lanczos_h_, "Upscaler Lanczos H", kLanczosFrag) &&
            ensure_program(prog_lanczos_v_, "Upscaler Lanczos V", kLanczosFrag) &&
            ensure_target(targets_[0], dst_w, capped_h, fmt) &&
            ensure_target(targets_[1], dst_w, dst_h, fmt)) {
            glUseProgram(prog_lanczos_h_.id);
            glUniform2f(glGetUniformLocation(prog_lanczos_h_.id, "u_src_size"), float(in_w), float(in_h));
            glUniform2f(glGetUniformLocation(prog_lanczos_h_.id, "u_axis"), 1.0f, 0.0f);
            draw_pass(prog_lanczos_h_.id, cur_tex, targets_[0], dst_w, capped_h);

            glUseProgram(prog_lanczos_v_.id);
            glUniform2f(glGetUniformLocation(prog_lanczos_v_.id, "u_src_size"), float(dst_w), float(capped_h));
            glUniform2f(glGetUniformLocation(prog_lanczos_v_.id, "u_axis"), 0.0f, 1.0f);
            draw_pass(prog_lanczos_v_.id, targets_[0].tex, targets_[1], dst_w, dst_h);

            cur_tex = targets_[1].tex;
            cur_w = dst_w;
            cur_h = dst_h;
            next_target = 0;
        }
    };

    auto run_fsr1 = [&](int in_w, int in_h) {
        if (ensure_program(prog_fsr1_, "Upscaler FSR1 EASU", kFsr1EasuFrag) &&
            ensure_target(targets_[0], dst_w, dst_h, fmt)) {
            glUseProgram(prog_fsr1_.id);
            glUniform2f(glGetUniformLocation(prog_fsr1_.id, "u_src_size"), float(in_w), float(in_h));
            draw_pass(prog_fsr1_.id, cur_tex, targets_[0], dst_w, dst_h);

            cur_tex = targets_[0].tex;
            cur_w = dst_w;
            cur_h = dst_h;
            next_target = 1;
        }
    };

    for (const auto mode : layers) {
        const bool need_upscale = cur_w < dst_w || cur_h < dst_h;
        const bool restore = mode == UpscalerMode::A4kRestore || mode == UpscalerMode::A4kRestoreFsr1 ||
                             mode == UpscalerMode::A4kRestoreLanczos;
        if (!restore && !is_anime4k(mode) &&
            (!need_upscale || mode == UpscalerMode::Off)) continue;

        // Each shader chain reuses scratch textures. Keep its input separate
        // from those textures, including when consecutive layers use one runner.
        if (cur_tex != src_tex && cur_tex != deband_target_.tex && cur_tex != layer_input_.tex) {
            if (!ensure_program(prog_copy_, "Upscaler Copy", kCopyFrag) ||
                !ensure_target(layer_input_, cur_w, cur_h, fmt)) break;
            draw_pass(prog_copy_.id, cur_tex, layer_input_, cur_w, cur_h);
            cur_tex = layer_input_.tex;
            // If this layer fails or is a no-op, the preserved input is valid.
            next_target = 0;
        }
        if (mode == UpscalerMode::Lanczos) {
            run_lanczos(cur_w, cur_h);
        } else if (mode == UpscalerMode::Fsr1) {
            run_fsr1(cur_w, cur_h);
        } else if (mode == UpscalerMode::Fsrcnnx) {
            const std::string fsrcnnx_path = resolve_fsrcnnx_path();
            if (!fsrcnnx_path.empty() &&
                ensure_program(prog_luma_extract_, "Upscaler Luma Extract", kLumaExtractFrag) &&
                ensure_program(prog_luma_recombine_, "Upscaler Luma Recombine", kLumaRecombineFrag) &&
                (ensure_target(luma_target_, cur_w, cur_h, GL_R16F) ||
                 ensure_target(luma_target_, cur_w, cur_h, GL_RGBA8))) {
                draw_pass(prog_luma_extract_.id, cur_tex, luma_target_, cur_w, cur_h);
                const auto res = a4k_runner_.run_chain(
                    luma_target_.tex, cur_w, cur_h, dst_w, dst_h, {fsrcnnx_path}, vao_);
                if (res.ok && res.tex && ensure_target(targets_[0], dst_w, dst_h, fmt)) {
                    glBindFramebuffer(GL_FRAMEBUFFER, targets_[0].fbo);
                    glViewport(0, 0, dst_w, dst_h);
                    glUseProgram(prog_luma_recombine_.id);
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, cur_tex);
                    glUniform1i(glGetUniformLocation(prog_luma_recombine_.id, "u_tex"), 0);
                    glActiveTexture(GL_TEXTURE1);
                    glBindTexture(GL_TEXTURE_2D, res.tex);
                    glUniform1i(glGetUniformLocation(prog_luma_recombine_.id, "u_luma_tex"), 1);
                    glBindVertexArray(vao_);
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                    cur_tex = targets_[0].tex;
                    cur_w = dst_w;
                    cur_h = dst_h;
                    next_target = 1;
                }
            }
        } else if (restore && !shader_dir_.empty()) {
            auto p = [&](const char* file) {
                if (shader_dir_.back() == '/' || shader_dir_.back() == '\\') return shader_dir_ + file;
                return shader_dir_ + "/" + file;
            };
            const std::vector<std::string> restore_chain{
                p("Anime4K_Clamp_Highlights.glsl"),
                p("Anime4K_Restore_CNN_M.glsl")
            };
            const auto res = a4k_runner_.run_chain(cur_tex, cur_w, cur_h, dst_w, dst_h, restore_chain, vao_);
            if (res.ok && res.tex) {
                cur_tex = res.tex;
                cur_w = res.w;
                cur_h = res.h;
                if (cur_w < dst_w || cur_h < dst_h) {
                    if (mode == UpscalerMode::A4kRestoreFsr1) run_fsr1(cur_w, cur_h);
                    else if (mode == UpscalerMode::A4kRestoreLanczos) run_lanczos(cur_w, cur_h);
                }
            }
        } else if (is_anime4k(mode) && !shader_dir_.empty()) {
            const auto chain = anime4k_chain(shader_dir_, mode);
            const auto res = a4k_runner_.run_chain(cur_tex, cur_w, cur_h, dst_w, dst_h, chain, vao_);
            if (res.ok && res.tex) {
                cur_tex = res.tex;
                cur_w = res.w;
                cur_h = res.h;
            }
        }
    }

    // Stage 2: AMD FidelityFX CAS Sharpening.
    if (sharpening_pct > 0) {
        const int cas_w = std::clamp(cur_w, 1, kMaxWidth);
        const int cas_h = std::clamp(cur_h, 1, kMaxHeight);
        if (ensure_program(prog_cas_, "Upscaler FidelityFX CAS", kCasFrag) &&
            ensure_target(targets_[next_target], cas_w, cas_h, fmt)) {
            glUseProgram(prog_cas_.id);
            glUniform2f(glGetUniformLocation(prog_cas_.id, "u_src_size"), float(cur_w), float(cur_h));
            glUniform1f(glGetUniformLocation(prog_cas_.id, "u_sharpness"), float(sharpening_pct) / 100.0f);
            draw_pass(prog_cas_.id, cur_tex, targets_[next_target], cas_w, cas_h);
            cur_tex = targets_[next_target].tex;
            cur_w = cas_w;
            cur_h = cas_h;
        }
    }

    // Stage 3: Picture Controls (skipped with zero overhead when at defaults).
    if (!picture.is_default()) {
        const int pw = std::clamp(cur_w, 1, kMaxWidth);
        const int ph = std::clamp(cur_h, 1, kMaxHeight);
        if (ensure_program(prog_picture_, "Upscaler Picture", kPictureFrag) &&
            ensure_target(picture_target_, pw, ph, fmt)) {
            glUseProgram(prog_picture_.id);
            glUniform1f(glGetUniformLocation(prog_picture_.id, "u_brightness"),
                        float(std::clamp(picture.brightness, -50, 50)) / 100.0f);
            glUniform1f(glGetUniformLocation(prog_picture_.id, "u_contrast"),
                        float(std::clamp(picture.contrast, 50, 150)) / 100.0f);
            glUniform1f(glGetUniformLocation(prog_picture_.id, "u_saturation"),
                        float(std::clamp(picture.saturation, 0, 200)) / 100.0f);
            glUniform1f(glGetUniformLocation(prog_picture_.id, "u_gamma"),
                        float(std::clamp(picture.gamma, 50, 150)) / 100.0f);
            draw_pass(prog_picture_.id, cur_tex, picture_target_, pw, ph);
            cur_tex = picture_target_.tex;
            cur_w = pw;
            cur_h = ph;
        }
    }

    cur_w_out = cur_w;
    cur_h_out = cur_h;
    return cur_tex;
}

uint32_t VideoUpscaler::process(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                                UpscalerMode mode, int sharpening_pct, bool hdr_pq,
                                DebandMode deband, PictureSettings picture) {
    return process_layers(src_tex, src_w, src_h, dst_w, dst_h, std::span(&mode, 1),
                          sharpening_pct, hdr_pq, deband, picture);
}

uint32_t VideoUpscaler::process_layers(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                                       std::span<const UpscalerMode> layers, int sharpening_pct, bool hdr_pq,
                                       DebandMode deband, PictureSettings picture) {
    active_last_ = false;
    out_w_ = src_w;
    out_h_ = src_h;

    if (!src_tex || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
        return src_tex;
    }

    sharpening_pct = std::clamp(sharpening_pct, 0, 100);
    dst_w = std::clamp(dst_w, 1, kMaxWidth);
    dst_h = std::clamp(dst_h, 1, kMaxHeight);

    const bool need_upscale = (src_w < dst_w || src_h < dst_h);
    const bool run_stage1 = std::any_of(layers.begin(), layers.end(), [need_upscale](UpscalerMode mode) {
        return is_anime4k(mode) || mode == UpscalerMode::A4kRestore ||
               (need_upscale && mode != UpscalerMode::Off);
    });
    const bool run_stage2 = sharpening_pct > 0;
    const bool run_deband = deband != DebandMode::Off;
    const bool run_picture = !picture.is_default();

    if (!run_deband && !run_stage1 && !run_stage2 && !run_picture) {
        return src_tex;
    }

    if (!ensure_vao()) {
        return src_tex;
    }

    GLint prev_fbo = 0, prev_prog = 0, prev_vao = 0, prev_active_tex = 0;
    GLint prev_vp[4]{};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active_tex);
    glGetIntegerv(GL_VIEWPORT, prev_vp);

    const GLboolean was_scissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean was_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean was_blend = glIsEnabled(GL_BLEND);
    const GLboolean was_srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_FRAMEBUFFER_SRGB);

    int cur_w = src_w, cur_h = src_h;
    uint32_t cur_tex = run_pipeline(src_tex, src_w, src_h, dst_w, dst_h,
                                    layers, sharpening_pct, hdr_pq, deband, picture, cur_w, cur_h);

    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prev_fbo));
    glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
    glUseProgram(GLuint(prev_prog));
    glBindVertexArray(GLuint(prev_vao));
    glActiveTexture(GLenum(prev_active_tex));
    if (was_scissor) glEnable(GL_SCISSOR_TEST);
    if (was_depth) glEnable(GL_DEPTH_TEST);
    if (was_blend) glEnable(GL_BLEND);
    if (was_srgb) glEnable(GL_FRAMEBUFFER_SRGB);

    out_w_ = cur_w;
    out_h_ = cur_h;
    active_last_ = (cur_tex != src_tex);
    return cur_tex;
}

uint32_t VideoUpscaler::process_compare(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                                        UpscalerMode left_mode, UpscalerMode right_mode,
                                        int right_sharpening_pct, float split_01, bool hdr_pq,
                                        DebandMode deband, PictureSettings picture) {
    return compare_layers(src_tex, src_w, src_h, dst_w, dst_h,
                          std::span(&left_mode, 1), std::span(&right_mode, 1),
                          right_sharpening_pct, split_01, hdr_pq, deband, picture, 0);
}

uint32_t VideoUpscaler::compare_layers(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                                       std::span<const UpscalerMode> left, std::span<const UpscalerMode> right,
                                       int sharpening_pct, float split_01, bool hdr_pq,
                                       DebandMode deband, PictureSettings picture, int left_sharpening_pct) {
    if (left_sharpening_pct < 0) left_sharpening_pct = sharpening_pct;
    active_last_ = false;
    out_w_ = src_w;
    out_h_ = src_h;

    if (!src_tex || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
        return src_tex;
    }

    dst_w = std::clamp(dst_w, 1, kMaxWidth);
    dst_h = std::clamp(dst_h, 1, kMaxHeight);
    split_01 = std::clamp(split_01, 0.0f, 1.0f);

    if (!ensure_vao()) {
        return src_tex;
    }

    GLint prev_fbo = 0, prev_prog = 0, prev_vao = 0, prev_active_tex = 0;
    GLint prev_vp[4]{};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active_tex);
    glGetIntegerv(GL_VIEWPORT, prev_vp);

    const GLboolean was_scissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean was_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean was_blend = glIsEnabled(GL_BLEND);
    const GLboolean was_srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_FRAMEBUFFER_SRGB);

    const uint32_t fmt = hdr_pq ? GL_RGB10_A2 : GL_RGBA8;
    uint32_t out_tex = src_tex;
    int final_w = src_w;
    int final_h = src_h;

    // Isolate the left output before processing the right side.
    int left_w = src_w, left_h = src_h;
    uint32_t left_tex = run_pipeline(src_tex, src_w, src_h, dst_w, dst_h,
                                      left, left_sharpening_pct, hdr_pq, deband, picture, left_w, left_h);
    if (left_tex != src_tex) {
        if (ensure_program(prog_copy_, "Upscaler Compare Copy", kCopyFrag) &&
            ensure_target(compare_left_target_, left_w, left_h, fmt)) {
            draw_pass(prog_copy_.id, left_tex, compare_left_target_, left_w, left_h);
            left_tex = compare_left_target_.tex;
        } else {
            left_tex = src_tex;
        }
    }

    // 2. Render right with the same shared picture controls.
    int right_w = src_w, right_h = src_h;
    uint32_t right_tex = run_pipeline(src_tex, src_w, src_h, dst_w, dst_h,
                                      right, sharpening_pct, hdr_pq, deband, picture, right_w, right_h);

    // 3. Composite Left | Right into compare_out_target_.
    if (ensure_program(prog_split_compare_, "Upscaler Split Compare", kSplitCompareFrag) &&
        ensure_target(compare_out_target_, dst_w, dst_h, fmt)) {
        glBindFramebuffer(GL_FRAMEBUFFER, compare_out_target_.fbo);
        glViewport(0, 0, dst_w, dst_h);
        glUseProgram(prog_split_compare_.id);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, left_tex);
        glUniform1i(glGetUniformLocation(prog_split_compare_.id, "u_left_tex"), 0);

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, right_tex);
        glUniform1i(glGetUniformLocation(prog_split_compare_.id, "u_right_tex"), 1);

        glUniform1f(glGetUniformLocation(prog_split_compare_.id, "u_split"), split_01);
        glUniform1f(glGetUniformLocation(prog_split_compare_.id, "u_divider_unit"),
                    std::max(1.0f / float(dst_w), 1.0f / 720.0f));
        // In PQ, 0.58 corresponds to approximately 203 nits of UI white.
        glUniform1f(glGetUniformLocation(prog_split_compare_.id, "u_divider_white"), hdr_pq ? 0.58f : 1.0f);

        glBindVertexArray(vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        out_tex = compare_out_target_.tex;
        final_w = dst_w;
        final_h = dst_h;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prev_fbo));
    glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
    glUseProgram(GLuint(prev_prog));
    glBindVertexArray(GLuint(prev_vao));
    glActiveTexture(GLenum(prev_active_tex));
    if (was_scissor) glEnable(GL_SCISSOR_TEST);
    if (was_depth) glEnable(GL_DEPTH_TEST);
    if (was_blend) glEnable(GL_BLEND);
    if (was_srgb) glEnable(GL_FRAMEBUFFER_SRGB);

    out_w_ = final_w;
    out_h_ = final_h;
    active_last_ = (out_tex != src_tex);
    return out_tex;
}
