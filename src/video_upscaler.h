// Stremio - Multi-pass GPU video upscaler and FidelityFX CAS sharpening.
// Copyright (C) 2026 Stremio PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>

class VideoUpscaler {
public:
    enum class UpscalerMode {
        Off,
        Lanczos,
        Fsr1,
        Anime4kFast,
        Anime4kHq
    };

    static UpscalerMode parse_mode(const std::string& name);

    VideoUpscaler() = default;
    ~VideoUpscaler();

    VideoUpscaler(const VideoUpscaler&) = delete;
    VideoUpscaler& operator=(const VideoUpscaler&) = delete;

    // Runs Stage 1 (spatial upscaler / Anime4K restore) and/or Stage 2 (AMD
    // FidelityFX CAS sharpening) on src_tex. Returns src_tex directly when both
    // stages are inactive or on any GL/FBO error so playback never breaks.
    uint32_t process(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                     UpscalerMode mode, int sharpening_pct, bool hdr_pq = false);

    void release();

    int output_width() const { return out_w_; }
    int output_height() const { return out_h_; }
    bool active_last_frame() const { return active_last_; }

private:
    struct Target {
        uint32_t fbo = 0;
        uint32_t tex = 0;
        int w = 0;
        int h = 0;
        uint32_t internal_format = 0;
    };

    struct ProgramSlot {
        uint32_t id = 0;
        bool failed = false;
    };

    bool ensure_vao();
    bool ensure_program(ProgramSlot& slot, const char* label, const char* frag_src);
    bool ensure_target(int index, int w, int h, uint32_t internal_format);
    void release_target(Target& t);
    void draw_pass(uint32_t program, uint32_t in_tex, int target_idx, int out_w, int out_h);

    uint32_t vao_ = 0;
    Target targets_[2]{};

    ProgramSlot prog_lanczos_h_{};
    ProgramSlot prog_lanczos_v_{};
    ProgramSlot prog_fsr1_{};
    ProgramSlot prog_a4k_restore_{};
    ProgramSlot prog_a4k_thin_{};
    ProgramSlot prog_a4k_upscale_{};
    ProgramSlot prog_cas_{};

    int out_w_ = 0;
    int out_h_ = 0;
    bool active_last_ = false;
};
