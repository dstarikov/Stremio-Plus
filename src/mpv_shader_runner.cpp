// Stremio - mpv .glsl hook shader parser and multi-pass GL runner.
// Copyright (C) 2026 Stremio PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mpv_shader_runner.h"
#include "gfx/gl_program.hpp"
#include "util.h"
#include <GL/glcorearb.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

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

GLenum drain_gl_errors() {
    GLenum last = GL_NO_ERROR;
    for (int i = 0; i < 16; ++i) {
        GLenum err = glGetError();
        if (err == GL_NO_ERROR) break;
        last = err;
    }
    return last;
}

struct TexDim {
    int w = 0;
    int h = 0;
};

// Evaluates mpv's RPN expressions used in //!WIDTH, //!HEIGHT, and //!WHEN.
double eval_rpn(const std::string& expr,
                const std::unordered_map<std::string, TexDim>& dims,
                TexDim hooked_dim,
                TexDim output_dim,
                bool& ok) {
    ok = true;
    std::istringstream iss(expr);
    std::string tok;
    std::vector<double> st;

    auto pop = [&](double& out) -> bool {
        if (st.empty()) { ok = false; return false; }
        out = st.back();
        st.pop_back();
        return true;
    };

    while (iss >> tok) {
        if (tok == "+") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(a + b);
        } else if (tok == "-") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(a - b);
        } else if (tok == "*") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(a * b);
        } else if (tok == "/") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(std::abs(b) > 1e-12 ? (a / b) : 0.0);
        } else if (tok == ">") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(a > b ? 1.0 : 0.0);
        } else if (tok == "<") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(a < b ? 1.0 : 0.0);
        } else if (tok == ">=") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(a >= b ? 1.0 : 0.0);
        } else if (tok == "<=") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(a <= b ? 1.0 : 0.0);
        } else if (tok == "=" || tok == "==") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(std::abs(a - b) < 1e-9 ? 1.0 : 0.0);
        } else if (tok == "!=") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(std::abs(a - b) >= 1e-9 ? 1.0 : 0.0);
        } else if (tok == "!" || tok == "not") {
            double a; if (!pop(a)) return 0.0;
            st.push_back(std::abs(a) < 1e-9 ? 1.0 : 0.0);
        } else if (tok == "and" || tok == "&&") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back((std::abs(a) >= 1e-9 && std::abs(b) >= 1e-9) ? 1.0 : 0.0);
        } else if (tok == "or" || tok == "||") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back((std::abs(a) >= 1e-9 || std::abs(b) >= 1e-9) ? 1.0 : 0.0);
        } else if (tok == "pow") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(std::pow(a, b));
        } else if (tok == "min") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(std::min(a, b));
        } else if (tok == "max") {
            double b, a; if (!pop(b) || !pop(a)) return 0.0;
            st.push_back(std::max(a, b));
        } else if (tok == "floor") {
            double a; if (!pop(a)) return 0.0;
            st.push_back(std::floor(a));
        } else if (tok == "ceil") {
            double a; if (!pop(a)) return 0.0;
            st.push_back(std::ceil(a));
        } else if (tok == "round") {
            double a; if (!pop(a)) return 0.0;
            st.push_back(std::round(a));
        } else if (tok == "abs") {
            double a; if (!pop(a)) return 0.0;
            st.push_back(std::abs(a));
        } else {
            const size_t dot = tok.rfind('.');
            if (dot != std::string::npos && dot > 0 && dot + 1 < tok.size()) {
                const std::string name = tok.substr(0, dot);
                const std::string prop = tok.substr(dot + 1);
                TexDim d{};
                bool found = false;
                if (name == "HOOKED") {
                    d = hooked_dim;
                    found = true;
                } else if (name == "OUTPUT") {
                    d = output_dim;
                    found = true;
                } else {
                    auto it = dims.find(name);
                    if (it != dims.end()) {
                        d = it->second;
                        found = true;
                    }
                }
                if (found && (prop == "w" || prop == "h")) {
                    st.push_back(double(prop == "w" ? d.w : d.h));
                    continue;
                }
            }
            char* endp = nullptr;
            double val = std::strtod(tok.c_str(), &endp);
            if (endp != tok.c_str() && *endp == '\0') {
                st.push_back(val);
            } else {
                ok = false;
                return 0.0;
            }
        }
    }
    if (st.empty()) {
        ok = false;
        return 0.0;
    }
    return st.back();
}

} // namespace

MpvShaderRunner::~MpvShaderRunner() {
    release();
}

void MpvShaderRunner::release_target(Target& t) {
    if (t.fbo) { glDeleteFramebuffers(1, &t.fbo); t.fbo = 0; }
    if (t.tex) { glDeleteTextures(1, &t.tex); t.tex = 0; }
    t.w = 0;
    t.h = 0;
    t.internal_format = 0;
}

void MpvShaderRunner::release() {
    for (auto& [path, sf] : shaders_) {
        for (auto& p : sf.passes) {
            if (p.program) {
                glDeleteProgram(p.program);
                p.program = 0;
            }
            p.compile_failed = false;
        }
    }
    for (auto& [name, pair] : named_targets_) {
        release_target(pair.buf[0]);
        release_target(pair.buf[1]);
        pair.active = 0;
    }
    named_targets_.clear();
    release_target(main_targets_[0]);
    release_target(main_targets_[1]);
    main_active_ = 0;
}

const MpvShaderRunner::ShaderFile* MpvShaderRunner::get_or_load(const std::string& path) {
    auto it = shaders_.find(path);
    if (it != shaders_.end()) {
        return it->second.load_failed ? nullptr : &it->second;
    }

    ShaderFile sf;
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        dlog("MpvShaderRunner: failed to open shader %s", path.c_str());
        sf.load_failed = true;
        shaders_[path] = std::move(sf);
        return nullptr;
    }

    Pass current;
    bool in_pass = false;
    bool seen_body = false;

    auto flush_pass = [&]() {
        if (in_pass) {
            sf.passes.push_back(std::move(current));
            current = Pass{};
            in_pass = false;
            seen_body = false;
        }
    };

    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("//!", 0) == 0) {
            if (seen_body) {
                flush_pass();
            }
            in_pass = true;
            const std::string rest = trim(line.substr(3));
            const size_t sp = rest.find_first_of(" \t");
            const std::string key = sp == std::string::npos ? rest : rest.substr(0, sp);
            const std::string val = sp == std::string::npos ? std::string{} : trim(rest.substr(sp + 1));

            if (key == "DESC") {
                if (!current.desc.empty() || !current.binds.empty() || !current.save.empty()) {
                    flush_pass();
                    in_pass = true;
                }
                current.desc = val;
            } else if (key == "HOOK") {
                current.hook = val;
            } else if (key == "BIND") {
                if (!val.empty() &&
                    std::find(current.binds.begin(), current.binds.end(), val) == current.binds.end()) {
                    current.binds.push_back(val);
                }
            } else if (key == "SAVE") {
                current.save = val;
            } else if (key == "WIDTH") {
                current.width_expr = val;
            } else if (key == "HEIGHT") {
                current.height_expr = val;
            } else if (key == "WHEN") {
                current.when_expr = val;
            } else if (key == "COMPONENTS") {
                current.components = std::clamp(std::atoi(val.c_str()), 1, 4);
            } else if (key == "OFFSET") {
                std::istringstream oiss(val);
                float ox = 0.0f, oy = 0.0f;
                if (oiss >> ox >> oy) {
                    current.offset_x = ox;
                    current.offset_y = oy;
                    current.has_offset = (ox != 0.0f || oy != 0.0f);
                } else if (val == "ALIGN") {
                    current.offset_x = 0.0f;
                    current.offset_y = 0.0f;
                    current.has_offset = false;
                }
            }
        } else {
            if (!in_pass) continue;
            if (!trim(line).empty()) seen_body = true;
            current.glsl_body += line;
            current.glsl_body += '\n';
        }
    }
    flush_pass();

    if (sf.passes.empty()) {
        dlog("MpvShaderRunner: no passes found in %s", path.c_str());
        sf.load_failed = true;
        shaders_[path] = std::move(sf);
        return nullptr;
    }

    auto [ins_it, _] = shaders_.emplace(path, std::move(sf));
    return &ins_it->second;
}

bool MpvShaderRunner::ensure_program(Pass& pass) {
    if (pass.program) return true;
    if (pass.compile_failed) return false;

    std::ostringstream frag;
    frag << "in vec2 uv;\n"
         << "out vec4 frag_color;\n"
         << "uniform float random;\n"
         << "uniform vec2 u_offset;\n";

    bool has_hooked = false;
    bool has_main = false;
    for (const auto& b : pass.binds) {
        if (b == "HOOKED") has_hooked = true;
        if (b == "MAIN") has_main = true;
        frag << "uniform sampler2D " << b << "_raw;\n"
             << "uniform vec2 " << b << "_size;\n"
             << "uniform vec2 " << b << "_pt;\n"
             << "#define " << b << "_pos (uv + u_offset * " << b << "_pt)\n"
             << "#define " << b << "_tex(pos) texture(" << b << "_raw, pos)\n"
             << "#define " << b << "_texOff(off) texture(" << b << "_raw, uv + (u_offset + (off)) * " << b << "_pt)\n";
    }
    if (has_hooked && !has_main) {
        frag << "#define MAIN_raw HOOKED_raw\n"
             << "#define MAIN_size HOOKED_size\n"
             << "#define MAIN_pt HOOKED_pt\n"
             << "#define MAIN_pos HOOKED_pos\n"
             << "#define MAIN_tex(pos) HOOKED_tex(pos)\n"
             << "#define MAIN_texOff(off) HOOKED_texOff(off)\n";
    } else if (has_main && !has_hooked) {
        frag << "#define HOOKED_raw MAIN_raw\n"
             << "#define HOOKED_size MAIN_size\n"
             << "#define HOOKED_pt MAIN_pt\n"
             << "#define HOOKED_pos MAIN_pos\n"
             << "#define HOOKED_tex(pos) MAIN_tex(pos)\n"
             << "#define HOOKED_texOff(off) MAIN_texOff(off)\n";
    }

    frag << pass.glsl_body << "\n"
         << "void main() {\n"
         << "    frag_color = hook();\n"
         << "}\n";

    const char* label = pass.desc.empty() ? "mpv hook pass" : pass.desc.c_str();
    const std::string frag_src = frag.str();
    pass.program = hui::gfx::build_program(label, kVertexShader, frag_src.c_str());
    if (!pass.program) {
        pass.compile_failed = true;
        return false;
    }
    return true;
}

bool MpvShaderRunner::ensure_target(Target& t, int w, int h, int components) {
    w = std::clamp(w, 1, kMaxWidth);
    h = std::clamp(h, 1, kMaxHeight);

    const GLuint preferred_fmt = (components == 1) ? GL_R16F :
                                 (components == 2) ? GL_RG16F : GL_RGBA16F;

    if (t.fbo && t.tex && t.w == w && t.h == h &&
        (t.internal_format == preferred_fmt || t.internal_format == GL_RGBA8)) {
        return true;
    }

    auto try_alloc = [&](GLuint fmt, GLenum upload_fmt, GLenum upload_type) -> bool {
        release_target(t);
        drain_gl_errors();

        glGenTextures(1, &t.tex);
        glBindTexture(GL_TEXTURE_2D, t.tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GLint(fmt), w, h, 0, upload_fmt, upload_type, nullptr);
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
        t.internal_format = fmt;
        return true;
    };

    const GLenum upload_fmt = (components == 1) ? GL_RED :
                              (components == 2) ? GL_RG : GL_RGBA;
    if (try_alloc(preferred_fmt, upload_fmt, GL_HALF_FLOAT)) {
        return true;
    }
    return try_alloc(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
}

MpvShaderRunner::Result MpvShaderRunner::run_chain(
    uint32_t src_tex, int src_w, int src_h, int dst_w, int dst_h,
    const std::vector<std::string>& shader_paths, uint32_t vao) {

    Result fail{src_tex, src_w, src_h, false};
    if (!src_tex || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0 || !vao || shader_paths.empty()) {
        return fail;
    }

    struct TexState {
        uint32_t tex = 0;
        int w = 0;
        int h = 0;
    };

    std::unordered_map<std::string, TexState> textures;
    std::unordered_map<std::string, TexDim> dims;

    textures["NATIVE"] = {src_tex, src_w, src_h};
    dims["NATIVE"] = {src_w, src_h};
    textures["MAIN"] = {src_tex, src_w, src_h};
    dims["MAIN"] = {src_w, src_h};
    textures["LUMA"] = {src_tex, src_w, src_h};
    dims["LUMA"] = {src_w, src_h};

    const TexDim output_dim{dst_w, dst_h};

    for (const auto& path : shader_paths) {
        const ShaderFile* sf_const = get_or_load(path);
        if (!sf_const) return fail;
        ShaderFile& sf = shaders_[path];

        for (auto& pass : sf.passes) {
            const std::string& hook_key = (!pass.hook.empty() && dims.count(pass.hook)) ? pass.hook : std::string("MAIN");
            const TexDim hooked_dim = dims[hook_key];

            if (!pass.when_expr.empty()) {
                bool ok = false;
                double cond = eval_rpn(pass.when_expr, dims, hooked_dim, output_dim, ok);
                if (!ok || std::abs(cond) < 1e-9) {
                    continue;
                }
            }

            int out_w = hooked_dim.w;
            int out_h = hooked_dim.h;
            if (!pass.width_expr.empty()) {
                bool ok = false;
                double wv = eval_rpn(pass.width_expr, dims, hooked_dim, output_dim, ok);
                if (!ok) return fail;
                out_w = int(std::lround(wv));
            }
            if (!pass.height_expr.empty()) {
                bool ok = false;
                double hv = eval_rpn(pass.height_expr, dims, hooked_dim, output_dim, ok);
                if (!ok) return fail;
                out_h = int(std::lround(hv));
            }
            out_w = std::clamp(out_w, 1, kMaxWidth);
            out_h = std::clamp(out_h, 1, kMaxHeight);

            if (!ensure_program(pass)) {
                return fail;
            }

            const std::string save_name = pass.save.empty() ? hook_key : pass.save;
            Target* out_target = nullptr;
            TargetPair* out_pair = nullptr;
            int next_slot = 0;

            if (save_name == "MAIN") {
                next_slot = 1 - main_active_;
                out_target = &main_targets_[next_slot];
            } else {
                out_pair = &named_targets_[save_name];
                next_slot = 1 - out_pair->active;
                out_target = &out_pair->buf[next_slot];
            }

            if (!ensure_target(*out_target, out_w, out_h, pass.components)) {
                return fail;
            }

            glBindFramebuffer(GL_FRAMEBUFFER, out_target->fbo);
            glViewport(0, 0, out_w, out_h);
            glUseProgram(pass.program);

            const GLint rand_loc = glGetUniformLocation(pass.program, "random");
            if (rand_loc >= 0) glUniform1f(rand_loc, 0.5f);
            const GLint off_loc = glGetUniformLocation(pass.program, "u_offset");
            if (off_loc >= 0) glUniform2f(off_loc, pass.offset_x, pass.offset_y);

            int unit = 0;
            for (const auto& b : pass.binds) {
                const std::string& lookup = (b == "HOOKED") ? hook_key : b;
                auto tex_it = textures.find(lookup);
                if (tex_it == textures.end() || !tex_it->second.tex) {
                    return fail;
                }
                const TexState& ts = tex_it->second;
                glActiveTexture(GL_TEXTURE0 + unit);
                glBindTexture(GL_TEXTURE_2D, ts.tex);

                const std::string raw_name = b + "_raw";
                const std::string size_name = b + "_size";
                const std::string pt_name = b + "_pt";

                const GLint raw_loc = glGetUniformLocation(pass.program, raw_name.c_str());
                if (raw_loc >= 0) glUniform1i(raw_loc, unit);
                const GLint size_loc = glGetUniformLocation(pass.program, size_name.c_str());
                if (size_loc >= 0) glUniform2f(size_loc, float(ts.w), float(ts.h));
                const GLint pt_loc = glGetUniformLocation(pass.program, pt_name.c_str());
                if (pt_loc >= 0) glUniform2f(pt_loc, 1.0f / float(ts.w), 1.0f / float(ts.h));
                ++unit;
            }

            glBindVertexArray(vao);
            glDrawArrays(GL_TRIANGLES, 0, 3);

            if (save_name == "MAIN") {
                main_active_ = next_slot;
            } else {
                out_pair->active = next_slot;
            }
            textures[save_name] = {out_target->tex, out_w, out_h};
            dims[save_name] = {out_w, out_h};
            if (save_name == hook_key && save_name != "MAIN") {
                textures["MAIN"] = {out_target->tex, out_w, out_h};
                dims["MAIN"] = {out_w, out_h};
            }
        }
    }

    const TexState& final_main = textures["MAIN"];
    return Result{final_main.tex, final_main.w, final_main.h, true};
}
