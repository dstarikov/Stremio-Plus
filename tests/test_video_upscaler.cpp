// Host OpenGL verification of VideoUpscaler shader compilation and multi-pass rendering.
#include "video_upscaler.h"
#include "gfx/gl_program.hpp"
#include <GL/glcorearb.h>
#include <SDL.h>
#include <cassert>
#include <cstdio>
#include <vector>

static void check(bool ok, const char* msg) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

int main() {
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

    {
        VideoUpscaler up;
        // 1. Bypass when Off + 0%
        uint32_t out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Off, 0);
        check(out == src_tex && !up.active_last_frame(), "Off + 0% bypasses with zero passes");

        // 2. Standalone CAS when Off + 50%
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Off, 50);
        check(out != src_tex && up.active_last_frame() && up.output_width() == src_w, "Off + 50% runs standalone CAS");

        // 3. Lanczos-2 + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Lanczos, 30);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h, "Lanczos-2 + CAS");

        // 4. FSR 1.0 EASU + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Fsr1, 40);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h, "FSR 1.0 EASU + CAS");

        // 5. Anime4K Fast + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Anime4kFast, 20);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h, "Anime4K Fast + CAS");

        // 6. Anime4K HQ + CAS
        out = up.process(src_tex, src_w, src_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Anime4kHq, 50);
        check(out != src_tex && up.active_last_frame() && up.output_width() == dst_w && up.output_height() == dst_h, "Anime4K HQ + CAS");

        // 7. Source >= Target smart bypass for Lanczos/FSR1 with 0% sharpening
        out = up.process(src_tex, dst_w, dst_h, dst_w, dst_h, VideoUpscaler::UpscalerMode::Fsr1, 0);
        check(out == src_tex && !up.active_last_frame(), "FSR1 skips spatial upscale when src >= dst and sharp == 0");

        // 8. 4K cap
        out = up.process(src_tex, src_w, src_h, 7680, 4320, VideoUpscaler::UpscalerMode::Fsr1, 0);
        check(up.output_width() == 3840 && up.output_height() == 2160, "target dimensions cap at 3840x2160");

        up.release();
    }

    glDeleteTextures(1, &src_tex);
    SDL_GL_DeleteContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    std::printf("UPSCALER_GPU_TESTS_OK checks=8\n");
    return 0;
}
