// Stremio - Multi-pass GPU video upscaler and FidelityFX CAS sharpening.
// Copyright (C) 2026 Stremio PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_upscaler.h"
#include "gfx/gl_program.hpp"
#include "util.h"
#include <GL/glcorearb.h>
#include <algorithm>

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

// Anime4K Pass 1: Clamp Highlights + Deblur / Local Contrast Restore.
constexpr const char* kAnime4kRestoreFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform vec2 u_src_size;
uniform float u_strength;

float luma(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

void main() {
    vec2 t = 1.0 / u_src_size;
    vec3 mc = texture(u_tex, uv).rgb;
    vec3 n  = texture(u_tex, uv + vec2( 0.0, -t.y)).rgb;
    vec3 s  = texture(u_tex, uv + vec2( 0.0,  t.y)).rgb;
    vec3 w  = texture(u_tex, uv + vec2(-t.x,  0.0)).rgb;
    vec3 e  = texture(u_tex, uv + vec2( t.x,  0.0)).rgb;
    vec3 nw = texture(u_tex, uv + vec2(-t.x, -t.y)).rgb;
    vec3 ne = texture(u_tex, uv + vec2( t.x, -t.y)).rgb;
    vec3 sw = texture(u_tex, uv + vec2(-t.x,  t.y)).rgb;
    vec3 se = texture(u_tex, uv + vec2( t.x,  t.y)).rgb;

    // Clamp highlights to suppress overshoot haloing on bright anime edges.
    vec3 blur = (n + s + w + e) * 0.15 + (nw + ne + sw + se) * 0.05 + mc * 0.2;
    vec3 mn = min(min(min(n, s), min(w, e)), mc);
    vec3 mx = max(max(max(n, s), max(w, e)), mc);

    float lc = luma(mc);
    float lb = luma(blur);
    vec3 restored = mc + (mc - blur) * u_strength * (1.0 - smoothstep(0.78, 0.98, lc));
    // Push toward local min/max along strong edges for crisp deblur.
    vec3 edge_push = abs(lc - lb) > 0.04 ? mix(restored, lc < lb ? mn : mx, u_strength * 0.35) : restored;
    color = vec4(clamp(edge_push, mn * 0.95, min(mx * 1.02, vec3(1.0))), 1.0);
}
)GLSL";

// Anime4K Pass 2: Sobel Gradient Edge-Thinning & Line Sharpening.
constexpr const char* kAnime4kThinFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform vec2 u_src_size;
uniform float u_strength;

float luma(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

void main() {
    vec2 t = 1.0 / u_src_size;
    vec3 mc = texture(u_tex, uv).rgb;
    vec3 n  = texture(u_tex, uv + vec2( 0.0, -t.y)).rgb;
    vec3 s  = texture(u_tex, uv + vec2( 0.0,  t.y)).rgb;
    vec3 w  = texture(u_tex, uv + vec2(-t.x,  0.0)).rgb;
    vec3 e  = texture(u_tex, uv + vec2( t.x,  0.0)).rgb;
    vec3 nw = texture(u_tex, uv + vec2(-t.x, -t.y)).rgb;
    vec3 ne = texture(u_tex, uv + vec2( t.x, -t.y)).rgb;
    vec3 sw = texture(u_tex, uv + vec2(-t.x,  t.y)).rgb;
    vec3 se = texture(u_tex, uv + vec2( t.x,  t.y)).rgb;

    float ln = luma(n), ls = luma(s), lw = luma(w), le = luma(e);
    float lnw = luma(nw), lne = luma(ne), lsw = luma(sw), lse = luma(se);

    // Sobel gradient of luminance.
    float gx = (lne + 2.0 * le + lse) - (lnw + 2.0 * lw + lsw);
    float gy = (lsw + 2.0 * ls + lse) - (lnw + 2.0 * ln + lne);
    float grad = sqrt(gx * gx + gy * gy);

    vec2 dir = grad > 1e-4 ? vec2(gx, gy) / grad : vec2(0.0);
    // Sample along gradient to push dark anime lines thinner and sharpen transitions.
    vec3 fwd = texture(u_tex, uv + dir * t).rgb;
    vec3 bwd = texture(u_tex, uv - dir * t).rgb;
    vec3 darker = luma(fwd) < luma(bwd) ? fwd : bwd;
    vec3 lighter = luma(fwd) < luma(bwd) ? bwd : fwd;

    float edge_w = clamp(grad * u_strength, 0.0, 0.65);
    vec3 res = mix(mc, mix(darker, lighter, step(luma(mc), 0.5 * (luma(fwd) + luma(bwd)))), edge_w);
    vec3 mn = min(min(min(n, s), min(w, e)), mc);
    vec3 mx = max(max(max(n, s), max(w, e)), mc);
    color = vec4(clamp(res, mn, mx), 1.0);
}
)GLSL";

// Anime4K Pass 3: Directional Edge-Aware 2x/Target Upscale.
constexpr const char* kAnime4kUpscaleFrag = R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D u_tex;
uniform vec2 u_src_size;
uniform float u_strength;

float luma(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

void main() {
    vec2 t = 1.0 / u_src_size;
    vec2 pp = uv * u_src_size - 0.5;
    vec2 fp = floor(pp);
    vec2 f = pp - fp;
    vec2 base = (fp + 0.5) * t;

    vec3 c00 = texture(u_tex, base).rgb;
    vec3 c10 = texture(u_tex, base + vec2(t.x, 0.0)).rgb;
    vec3 c01 = texture(u_tex, base + vec2(0.0, t.y)).rgb;
    vec3 c11 = texture(u_tex, base + vec2(t.x, t.y)).rgb;

    // Diagonal edge detection on 2x2 cell.
    float d_diag1 = abs(luma(c00) - luma(c11));
    float d_diag2 = abs(luma(c10) - luma(c01));
    vec3 bil = mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);

    // Directional sharpening along the dominant edge.
    vec3 dir_sample = d_diag1 < d_diag2 ? mix(c00, c11, 0.5 * (f.x + f.y))
                                        : mix(c10, c01, 0.5 * ((1.0 - f.x) + f.y));
    float ani = clamp(abs(d_diag1 - d_diag2) * 3.5 * u_strength, 0.0, 0.75);
    vec3 res = mix(bil, dir_sample, ani);

    vec3 mn = min(min(c00, c10), min(c01, c11));
    vec3 mx = max(max(c00, c10), max(c01, c11));
    color = vec4(clamp(res, mn, mx), 1.0);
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

} // namespace

VideoUpscaler::UpscalerMode VideoUpscaler::parse_mode(const std::string& name) {
    if (name == "lanczos") return UpscalerMode::Lanczos;
    if (name == "fsr1") return UpscalerMode::Fsr1;
    if (name == "anime4k_fast") return UpscalerMode::Anime4kFast;
    if (name == "anime4k_hq") return UpscalerMode::Anime4kHq;
    return UpscalerMode::Off;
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
    release_target(targets_[0]);
    release_target(targets_[1]);
    auto del_prog = [](ProgramSlot& s) {
        if (s.id) {
            glDeleteProgram(s.id);
            s.id = 0;
        }
        s.failed = false;
    };
    del_prog(prog_lanczos_h_);
    del_prog(prog_lanczos_v_);
    del_prog(prog_fsr1_);
    del_prog(prog_a4k_restore_);
    del_prog(prog_a4k_thin_);
    del_prog(prog_a4k_upscale_);
    del_prog(prog_cas_);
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

bool VideoUpscaler::ensure_target(int index, int w, int h, uint32_t internal_format) {
    w = std::clamp(w, 1, kMaxWidth);
    h = std::clamp(h, 1, kMaxHeight);
    Target& t = targets_[index];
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

    const GLenum type = (internal_format == GL_RGB10_A2) ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE;
    glTexImage2D(GL_TEXTURE_2D, 0, GLint(internal_format), w, h, 0, GL_RGBA, type, nullptr);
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

void VideoUpscaler::draw_pass(uint32_t program, uint32_t in_tex, int target_idx, int out_w, int out_h) {
    glBindFramebuffer(GL_FRAMEBUFFER, targets_[target_idx].fbo);
    glViewport(0, 0, out_w, out_h);
    glUseProgram(program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, in_tex);
    glUniform1i(glGetUniformLocation(program, "u_tex"), 0);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

uint32_t VideoUpscaler::process(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                                UpscalerMode mode, int sharpening_pct, bool hdr_pq) {
    active_last_ = false;
    out_w_ = src_w;
    out_h_ = src_h;

    if (!src_tex || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
        return src_tex;
    }

    sharpening_pct = std::clamp(sharpening_pct, 0, 100);
    dst_w = std::clamp(dst_w, 1, kMaxWidth);
    dst_h = std::clamp(dst_h, 1, kMaxHeight);
    const int capped_src_w = std::min(src_w, kMaxWidth);
    const int capped_src_h = std::min(src_h, kMaxHeight);

    const bool need_upscale = (src_w < dst_w || src_h < dst_h);
    const bool run_stage1 = (mode == UpscalerMode::Anime4kFast || mode == UpscalerMode::Anime4kHq) ||
                            ((mode == UpscalerMode::Lanczos || mode == UpscalerMode::Fsr1) && need_upscale);
    const bool run_stage2 = sharpening_pct > 0;

    if (!run_stage1 && !run_stage2) {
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

    auto restore_state = [&]() {
        glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prev_fbo));
        glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
        glUseProgram(GLuint(prev_prog));
        glBindVertexArray(GLuint(prev_vao));
        glActiveTexture(GLenum(prev_active_tex));
        if (was_scissor) glEnable(GL_SCISSOR_TEST);
        if (was_depth) glEnable(GL_DEPTH_TEST);
        if (was_blend) glEnable(GL_BLEND);
        if (was_srgb) glEnable(GL_FRAMEBUFFER_SRGB);
    };

    const uint32_t fmt = hdr_pq ? GL_RGB10_A2 : GL_RGBA8;
    uint32_t cur_tex = src_tex;
    int cur_w = src_w;
    int cur_h = src_h;
    int next_target = 0;

    if (run_stage1) {
        if (mode == UpscalerMode::Lanczos) {
            if (ensure_program(prog_lanczos_h_, "Upscaler Lanczos H", kLanczosFrag) &&
                ensure_program(prog_lanczos_v_, "Upscaler Lanczos V", kLanczosFrag) &&
                ensure_target(0, dst_w, capped_src_h, fmt) &&
                ensure_target(1, dst_w, dst_h, fmt)) {
                glUseProgram(prog_lanczos_h_.id);
                glUniform2f(glGetUniformLocation(prog_lanczos_h_.id, "u_src_size"), float(cur_w), float(cur_h));
                glUniform2f(glGetUniformLocation(prog_lanczos_h_.id, "u_axis"), 1.0f, 0.0f);
                draw_pass(prog_lanczos_h_.id, cur_tex, 0, dst_w, capped_src_h);

                glUseProgram(prog_lanczos_v_.id);
                glUniform2f(glGetUniformLocation(prog_lanczos_v_.id, "u_src_size"), float(dst_w), float(capped_src_h));
                glUniform2f(glGetUniformLocation(prog_lanczos_v_.id, "u_axis"), 0.0f, 1.0f);
                draw_pass(prog_lanczos_v_.id, targets_[0].tex, 1, dst_w, dst_h);

                cur_tex = targets_[1].tex;
                cur_w = dst_w;
                cur_h = dst_h;
                next_target = 0;
            }
        } else if (mode == UpscalerMode::Fsr1) {
            if (ensure_program(prog_fsr1_, "Upscaler FSR1 EASU", kFsr1EasuFrag) &&
                ensure_target(0, dst_w, dst_h, fmt)) {
                glUseProgram(prog_fsr1_.id);
                glUniform2f(glGetUniformLocation(prog_fsr1_.id, "u_src_size"), float(cur_w), float(cur_h));
                draw_pass(prog_fsr1_.id, cur_tex, 0, dst_w, dst_h);

                cur_tex = targets_[0].tex;
                cur_w = dst_w;
                cur_h = dst_h;
                next_target = 1;
            }
        } else if (mode == UpscalerMode::Anime4kFast) {
            const int work_w = need_upscale ? capped_src_w : dst_w;
            const int work_h = need_upscale ? capped_src_h : dst_h;
            if (ensure_program(prog_a4k_thin_, "Upscaler Anime4K Thin", kAnime4kThinFrag) &&
                ensure_target(0, work_w, work_h, fmt)) {
                glUseProgram(prog_a4k_thin_.id);
                glUniform2f(glGetUniformLocation(prog_a4k_thin_.id, "u_src_size"), float(cur_w), float(cur_h));
                glUniform1f(glGetUniformLocation(prog_a4k_thin_.id, "u_strength"), 1.0f);
                draw_pass(prog_a4k_thin_.id, cur_tex, 0, work_w, work_h);
                cur_tex = targets_[0].tex;
                cur_w = work_w;
                cur_h = work_h;
                next_target = 1;

                if (need_upscale &&
                    ensure_program(prog_a4k_upscale_, "Upscaler Anime4K Upscale", kAnime4kUpscaleFrag) &&
                    ensure_target(1, dst_w, dst_h, fmt)) {
                    glUseProgram(prog_a4k_upscale_.id);
                    glUniform2f(glGetUniformLocation(prog_a4k_upscale_.id, "u_src_size"), float(cur_w), float(cur_h));
                    glUniform1f(glGetUniformLocation(prog_a4k_upscale_.id, "u_strength"), 1.0f);
                    draw_pass(prog_a4k_upscale_.id, cur_tex, 1, dst_w, dst_h);
                    cur_tex = targets_[1].tex;
                    cur_w = dst_w;
                    cur_h = dst_h;
                    next_target = 0;
                }
            }
        } else if (mode == UpscalerMode::Anime4kHq) {
            const int work_w = need_upscale ? capped_src_w : dst_w;
            const int work_h = need_upscale ? capped_src_h : dst_h;
            if (ensure_program(prog_a4k_restore_, "Upscaler Anime4K Restore", kAnime4kRestoreFrag) &&
                ensure_program(prog_a4k_thin_, "Upscaler Anime4K Thin", kAnime4kThinFrag) &&
                ensure_target(0, work_w, work_h, fmt) &&
                ensure_target(1, work_w, work_h, fmt)) {
                glUseProgram(prog_a4k_restore_.id);
                glUniform2f(glGetUniformLocation(prog_a4k_restore_.id, "u_src_size"), float(cur_w), float(cur_h));
                glUniform1f(glGetUniformLocation(prog_a4k_restore_.id, "u_strength"), 0.85f);
                draw_pass(prog_a4k_restore_.id, cur_tex, 0, work_w, work_h);

                glUseProgram(prog_a4k_thin_.id);
                glUniform2f(glGetUniformLocation(prog_a4k_thin_.id, "u_src_size"), float(work_w), float(work_h));
                glUniform1f(glGetUniformLocation(prog_a4k_thin_.id, "u_strength"), 1.35f);
                draw_pass(prog_a4k_thin_.id, targets_[0].tex, 1, work_w, work_h);

                cur_tex = targets_[1].tex;
                cur_w = work_w;
                cur_h = work_h;
                next_target = 0;

                if (need_upscale &&
                    ensure_program(prog_a4k_upscale_, "Upscaler Anime4K Upscale", kAnime4kUpscaleFrag) &&
                    ensure_target(0, dst_w, dst_h, fmt)) {
                    glUseProgram(prog_a4k_upscale_.id);
                    glUniform2f(glGetUniformLocation(prog_a4k_upscale_.id, "u_src_size"), float(cur_w), float(cur_h));
                    glUniform1f(glGetUniformLocation(prog_a4k_upscale_.id, "u_strength"), 1.25f);
                    draw_pass(prog_a4k_upscale_.id, cur_tex, 0, dst_w, dst_h);
                    cur_tex = targets_[0].tex;
                    cur_w = dst_w;
                    cur_h = dst_h;
                    next_target = 1;
                }
            }
        }
    }

    if (run_stage2) {
        const int cas_w = std::clamp(cur_w, 1, kMaxWidth);
        const int cas_h = std::clamp(cur_h, 1, kMaxHeight);
        if (ensure_program(prog_cas_, "Upscaler FidelityFX CAS", kCasFrag) &&
            ensure_target(next_target, cas_w, cas_h, fmt)) {
            glUseProgram(prog_cas_.id);
            glUniform2f(glGetUniformLocation(prog_cas_.id, "u_src_size"), float(cur_w), float(cur_h));
            glUniform1f(glGetUniformLocation(prog_cas_.id, "u_sharpness"), float(sharpening_pct) / 100.0f);
            draw_pass(prog_cas_.id, cur_tex, next_target, cas_w, cas_h);
            cur_tex = targets_[next_target].tex;
            cur_w = cas_w;
            cur_h = cas_h;
        }
    }

    restore_state();
    out_w_ = cur_w;
    out_h_ = cur_h;
    active_last_ = (cur_tex != src_tex);
    return cur_tex;
}
