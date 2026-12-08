// Host OpenGL verification of VideoUpscaler shader compilation and multi-pass rendering.
#include "video_upscaler.h"
#include "gfx/gl_program.hpp"
#include <GL/glcorearb.h>
#include <SDL.h>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static void check(bool ok, const char* msg) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

static std::vector<unsigned char> read_tex_rgba8(GLuint tex, int w, int h) {
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    std::vector<unsigned char> out(size_t(w) * h * 4, 0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return out;
}

static bool has_non_black(const std::vector<unsigned char>& rgba) {
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        if (rgba[i] > 5 || rgba[i + 1] > 5 || rgba[i + 2] > 5) return true;
    }
    return false;
}

int main(int argc, char** argv) {
    const std::string shader_dir = (argc > 1 && argv[1] && argv[1][0])
                                       ? std::string(argv[1])
                                       : std::string("app/shaders/anime4k");

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SKIP: SDL_Init failed: %s\n", SDL_GetError());
        return 0;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_Window* win = SDL_CreateWindow("upscaler-test", 0, 0, 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!win) {
        std::fprintf(stderr, "SKIP: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 0;
    }
    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    check(ctx != nullptr, "create GL 3.3 core context");
    hui::gfx::set_glsl_prefix("#version 330 core\n");

    const int src_w = 160, src_h = 90;
    const int dst_w = 320, dst_h = 180;
    std::vector<unsigned char> pixels(size_t(src_w) * src_h * 4, 0);
    for (int y = 0; y < src_h; ++y) {
        for (int x = 0; x < src_w; ++x) {
            size_t i = (size_t(y) * src_w + x) * 4;
            pixels[i + 0] = (x > 60 && x < 100 && y > 30 && y < 60) ? 220 : 40;
            pixels[i + 1] = 80;
            pixels[i + 2] = 120;
            pixels[i + 3] = 255;
        }
    }
    GLuint src_tex = 0;
    glGenTextures(1, &src_tex);
    glBindTexture(GL_TEXTURE_2D, src_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, src_w, src_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

    int checks = 0;
    {
        VideoUpscaler up;
        up.set_shader_dir(shader_dir);

        // 1. Bypass when Off + 0%
        uint32_t out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Off, 0);
        check(out == src_tex && !up.active_last_frame(), "Off + 0% bypasses with zero passes");
        ++checks;

        // 2. Standalone CAS when Off + 50%
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Off, 50);
        check(out != src_tex && up.active_last_frame() && up.output_width() == src_w, "Off + 50% runs standalone CAS");
        check(glGetError() == GL_NO_ERROR, "zero GL errors after CAS");
        ++checks;

        // 3. Lanczos-2 + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Lanczos, 30);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h, "Lanczos-2 + CAS");
        check(glGetError() == GL_NO_ERROR, "zero GL errors after Lanczos-2");
        ++checks;

        // 4. FSR 1.0 EASU + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Fsr1, 40);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h, "FSR 1.0 EASU + CAS");
        check(glGetError() == GL_NO_ERROR, "zero GL errors after FSR1");
        ++checks;

        // 4b. FSRCNNX x2 (Live-Action) + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Fsrcnnx, 25);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h,
              "FSRCNNX x2 + CAS");
        {
            const auto rgba = read_tex_rgba8(out, up.output_width(), up.output_height());
            check(has_non_black(rgba), "FSRCNNX produced non-black output");
        }
        check(glGetError() == GL_NO_ERROR, "zero GL errors after FSRCNNX");
        ++checks;

        // 4c. Anime4K Restore + FSR 1.0 + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::A4kRestoreFsr1, 25);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h,
              "Anime4K Restore + FSR 1.0 + CAS");
        {
            const auto rgba = read_tex_rgba8(out, up.output_width(), up.output_height());
            check(has_non_black(rgba), "A4kRestoreFsr1 produced non-black output");
        }
        check(glGetError() == GL_NO_ERROR, "zero GL errors after A4kRestoreFsr1");
        ++checks;

        // 4d. Anime4K Restore + Lanczos-2 + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::A4kRestoreLanczos, 25);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h,
              "Anime4K Restore + Lanczos-2 + CAS");
        {
            const auto rgba = read_tex_rgba8(out, up.output_width(), up.output_height());
            check(has_non_black(rgba), "A4kRestoreLanczos produced non-black output");
        }
        check(glGetError() == GL_NO_ERROR, "zero GL errors after A4kRestoreLanczos");
        ++checks;

        // 4e. Debanding (low, medium, high) standalone and with upscaler
        for (const char* dname : {"low", "medium", "high"}) {
            const auto deb = VideoUpscaler::parse_deband(dname);
            out = up.process(src_tex, src_w, src_h, dst_w, dst_h,
                             VideoUpscaler::UpscalerMode::Off, 0, false, deb);
            check(out != src_tex && up.active_last_frame() &&
                  up.output_width() == src_w && up.output_height() == src_h, dname);
            check(glGetError() == GL_NO_ERROR, "zero GL errors after deband");
            ++checks;
        }

        // 4f. Picture controls (brightness, contrast, saturation, gamma)
        {
            VideoUpscaler::PictureSettings pic{10, 120, 130, 110};
            out = up.process(src_tex, src_w, src_h, dst_w, dst_h,
                             VideoUpscaler::UpscalerMode::Off, 0, false,
                             VideoUpscaler::DebandMode::Off, pic);
            check(out != src_tex && up.active_last_frame() &&
                  up.output_width() == src_w && up.output_height() == src_h, "picture controls");
            const auto rgba = read_tex_rgba8(out, up.output_width(), up.output_height());
            check(has_non_black(rgba), "picture controls produced non-black output");
            check(glGetError() == GL_NO_ERROR, "zero GL errors after picture controls");
            ++checks;
        }

        // 5. All 12 official Anime4K v4.0.1 presets + CAS
        const char* presets[] = {
            "a4k_a_fast", "a4k_b_fast", "a4k_c_fast",
            "a4k_aa_fast", "a4k_bb_fast", "a4k_ca_fast",
            "a4k_a_hq", "a4k_b_hq", "a4k_c_hq",
            "a4k_aa_hq", "a4k_bb_hq", "a4k_ca_hq"
        };
        for (const char* name : presets) {
            const auto mode = VideoUpscaler::parse_mode(name);
            check(VideoUpscaler::is_anime4k(mode), name);
            out = up.process(src_tex, src_w, src_h, dst_w, dst_h, mode, 25);
            check(out != src_tex && up.active_last_frame() &&
                  up.output_width() == dst_w && up.output_height() == dst_h, name);
            const auto rgba = read_tex_rgba8(out, up.output_width(), up.output_height());
            check(has_non_black(rgba), "Anime4K preset produced non-black output");
            check(glGetError() == GL_NO_ERROR, "zero GL errors after Anime4K preset");
            ++checks;
        }

        // 6. Legacy preset name mapping
        check(VideoUpscaler::parse_mode("anime4k_fast") == VideoUpscaler::UpscalerMode::A4kAFast, "legacy anime4k_fast maps to a4k_a_fast");
        check(VideoUpscaler::parse_mode("anime4k_hq") == VideoUpscaler::UpscalerMode::A4kAHq, "legacy anime4k_hq maps to a4k_a_hq");
        ++checks;

        // 7. Source >= Target smart bypass for Lanczos/FSR1 with 0% sharpening
        out = up.process(src_tex, dst_w, dst_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Fsr1, 0);
        check(out == src_tex && !up.active_last_frame(), "FSR1 skips spatial upscale when src >= dst and sharp == 0");
        ++checks;

        // 8. 4K cap
        out = up.process(src_tex, src_w, src_h, 7680, 4320, VideoUpscaler::UpscalerMode::Fsr1, 0);
        check(up.output_width() == 3840 && up.output_height() == 2160, "target dimensions cap at 3840x2160");
        ++checks;

        // 9. Split-screen compare: Off (left) vs A4kAFast + CAS (right)
        out = up.process_compare(src_tex, src_w, src_h, dst_w, dst_h,
                                 VideoUpscaler::UpscalerMode::Off,
                                 VideoUpscaler::UpscalerMode::A4kAFast, 40, 0.5f);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h,
              "process_compare renders valid split output");
        check(glGetError() == GL_NO_ERROR, "zero GL errors after process_compare");
        const auto cmp_rgba = read_tex_rgba8(out, dst_w, dst_h);
        check(has_non_black(cmp_rgba), "split compare output is non-black");
        // Verify divider line around x = dst_w / 2 is bright white
        const size_t mid_idx = (size_t(dst_h / 2) * dst_w + (dst_w / 2)) * 4;
        check(cmp_rgba[mid_idx + 0] > 240 && cmp_rgba[mid_idx + 1] > 240 && cmp_rgba[mid_idx + 2] > 240,
              "split compare draws white divider line");
        check(cmp_rgba[mid_idx + 4] < 10 && cmp_rgba[mid_idx - 8] < 10,
              "split compare outlines the white divider on both sides");
        // Verify left vs right halves differ across the bright box edge
        int diff_sum = 0;
        for (int y = 60; y < 120; ++y) {
            const size_t lx = (size_t(y) * dst_w + (dst_w / 2 - 40)) * 4;
            const size_t rx = (size_t(y) * dst_w + (dst_w / 2 + 40)) * 4;
            diff_sum += std::abs(int(cmp_rgba[lx]) - int(cmp_rgba[rx]));
        }
        check(diff_sum > 0, "split compare left half differs from right half");
        ++checks;

        using Mode = VideoUpscaler::UpscalerMode;
        using Deband = VideoUpscaler::DebandMode;
        const auto layers = VideoUpscaler::parse_layers("a4k_restore,fsr1");
        check(layers == std::vector{Mode::A4kRestore, Mode::Fsr1}, "parses ordered layers");
        out = up.process_layers(src_tex, src_w, src_h, dst_w, dst_h, layers, 0, false, Deband::Off, {});
        check(out != src_tex && up.output_width() == dst_w && up.output_height() == dst_h,
              "standalone restoration feeds the following resize layer");
        const auto layered = read_tex_rgba8(out, dst_w, dst_h);
        check(has_non_black(layered) && glGetError() == GL_NO_ERROR, "layered resize produces a valid image");
        const auto right = VideoUpscaler::parse_layers("lanczos,a4k_restore");
        out = up.compare_layers(src_tex, src_w, src_h, dst_w, dst_h, layers, right,
                                10, 0.5f, false, Deband::Off, {});
        const auto both = read_tex_rgba8(out, dst_w, dst_h);
        check(has_non_black(both) && both[mid_idx] > 240 && glGetError() == GL_NO_ERROR,
              "two independent multi-layer sides produce a valid split image");
        ++checks;

        up.release();
    }

    // 10. Clean fallback if shader directory is missing
    {
        VideoUpscaler missing;
        missing.set_shader_dir("/nonexistent/shaders");
        uint32_t out = missing.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::A4kAFast, 0);
        check(out == src_tex && !missing.active_last_frame(), "missing shader dir falls back cleanly to src_tex");
        missing.release();
        ++checks;
    }

    glDeleteTextures(1, &src_tex);
    SDL_GL_DeleteContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    std::printf("UPSCALER_GPU_TESTS_OK checks=%d\n", checks);
    return 0;
}
