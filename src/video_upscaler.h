// Stremio - Multi-pass GPU video upscaler and FidelityFX CAS sharpening.
// Copyright (C) 2026 Stremio PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "mpv_shader_runner.h"
#include <cstdint>
#include <string>
#include <span>

struct VideoPictureSettings {
    int brightness = 0;    // -50..+50
    int contrast = 100;    // 50..150
    int saturation = 100;  // 0..200
    int gamma = 100;       // 50..150

    bool is_default() const {
        return brightness == 0 && contrast == 100 && saturation == 100 && gamma == 100;
    }
};

class VideoUpscaler {
public:
    enum class UpscalerMode {
        Off,
        Lanczos,
        Fsr1,
        Fsrcnnx,
        A4kRestore,
        A4kRestoreFsr1,
        A4kRestoreLanczos,
        A4kAFast,
        A4kBFast,
        A4kCFast,
        A4kAAFast,
        A4kBBFast,
        A4kCAFast,
        A4kAHq,
        A4kBHq,
        A4kCHq,
        A4kAAHq,
        A4kBBHq,
        A4kCAHq
    };

    enum class DebandMode {
        Off,
        Low,
        Medium,
        High
    };

    using PictureSettings = VideoPictureSettings;

    static UpscalerMode parse_mode(const std::string& name);
    static std::vector<UpscalerMode> parse_layers(const std::string& value);
    static DebandMode parse_deband(const std::string& name);
    static bool is_anime4k(UpscalerMode mode);

    VideoUpscaler() = default;
    ~VideoUpscaler();

    VideoUpscaler(const VideoUpscaler&) = delete;
    VideoUpscaler& operator=(const VideoUpscaler&) = delete;

    void set_shader_dir(const std::string& dir);

    // Runs Stage 0 (deband), Stage 1 (spatial upscaler / neural CNN chain),
    // Stage 2 (AMD FidelityFX CAS sharpening), and Stage 3 (picture controls)
    // on src_tex. Returns src_tex directly when all stages are inactive or on
    // any GL/FBO error so playback never breaks.
    uint32_t process(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                     UpscalerMode mode, int sharpening_pct, bool hdr_pq = false,
                     DebandMode deband = DebandMode::Off,
                     PictureSettings picture = PictureSettings{});

    uint32_t process_layers(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                            std::span<const UpscalerMode> layers, int sharpening_pct, bool hdr_pq,
                            DebandMode deband, PictureSettings picture);

    uint32_t compare_layers(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                            std::span<const UpscalerMode> left, std::span<const UpscalerMode> right,
                            int sharpening_pct, float split_01, bool hdr_pq,
                            DebandMode deband, PictureSettings picture,
                            int left_sharpening_pct = -1);

    // Runs Left (with 0 sharpening) and Right (with right_sharpening_pct) and
    // composites a split-screen comparison at split_01 (0..1).
    uint32_t process_compare(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                             UpscalerMode left_mode, UpscalerMode right_mode,
                             int right_sharpening_pct, float split_01, bool hdr_pq = false,
                             DebandMode deband = DebandMode::Off,
                             PictureSettings picture = PictureSettings{});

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
    bool ensure_target(Target& t, int w, int h, uint32_t internal_format);
    void release_target(Target& t);
    void draw_pass(uint32_t program, uint32_t in_tex, Target& target, int out_w, int out_h);
    uint32_t run_pipeline(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                          std::span<const UpscalerMode> layers, int sharpening_pct, bool hdr_pq,
                          DebandMode deband, const PictureSettings& picture,
                          int& cur_w_out, int& cur_h_out);
    std::string resolve_fsrcnnx_path() const;

    uint32_t vao_ = 0;
    Target targets_[2]{};
    Target layer_input_{};
    Target deband_target_{};
    Target luma_target_{};
    Target picture_target_{};
    Target compare_left_target_{};
    Target compare_out_target_{};

    ProgramSlot prog_deband_{};
    ProgramSlot prog_luma_extract_{};
    ProgramSlot prog_luma_recombine_{};
    ProgramSlot prog_lanczos_h_{};
    ProgramSlot prog_lanczos_v_{};
    ProgramSlot prog_fsr1_{};
    ProgramSlot prog_cas_{};
    ProgramSlot prog_picture_{};
    ProgramSlot prog_copy_{};
    ProgramSlot prog_split_compare_{};

    std::string shader_dir_;
    MpvShaderRunner a4k_runner_;

    int out_w_ = 0;
    int out_h_ = 0;
    bool active_last_ = false;
};
