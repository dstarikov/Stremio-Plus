// Stremio - mpv .glsl hook shader parser and multi-pass GL runner.
// Copyright (C) 2026 Stremio PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class MpvShaderRunner {
public:
    MpvShaderRunner() = default;
    ~MpvShaderRunner();

    MpvShaderRunner(const MpvShaderRunner&) = delete;
    MpvShaderRunner& operator=(const MpvShaderRunner&) = delete;

    struct Result {
        uint32_t tex = 0;
        int w = 0;
        int h = 0;
        bool ok = false;
    };

    // Executes an ordered list of mpv .glsl shader files starting from src_tex.
    // Caller must have a valid GL context, bound/restorable state, and a VAO
    // suitable for glDrawArrays(GL_TRIANGLES, 0, 3).
    // Returns Result{src_tex, src_w, src_h, false} if any shader fails to load/compile.
    Result run_chain(uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
                     const std::vector<std::string>& shader_paths, uint32_t vao);

    void release();

private:
    struct Pass {
        std::string desc;
        std::string hook = "MAIN";
        std::vector<std::string> binds;
        std::string save;
        std::string width_expr;
        std::string height_expr;
        std::string when_expr;
        int components = 4;
        float offset_x = 0.0f;
        float offset_y = 0.0f;
        bool has_offset = false;
        std::string glsl_body;

        uint32_t program = 0;
        bool compile_failed = false;
    };

    struct ShaderFile {
        std::vector<Pass> passes;
        bool load_failed = false;
    };

    struct Target {
        uint32_t fbo = 0;
        uint32_t tex = 0;
        int w = 0;
        int h = 0;
        uint32_t internal_format = 0;
    };

    struct TargetPair {
        Target buf[2]{};
        int active = 0;
    };

    const ShaderFile* get_or_load(const std::string& path);
    bool ensure_program(Pass& pass);
    bool ensure_target(Target& t, int w, int h, int components);
    void release_target(Target& t);

    std::unordered_map<std::string, ShaderFile> shaders_;
    std::unordered_map<std::string, TargetPair> named_targets_;
    Target main_targets_[2]{};
    int main_active_ = 0;
};
