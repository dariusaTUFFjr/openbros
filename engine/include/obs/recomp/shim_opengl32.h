// 32-bit Guest `OPENGL32.dll` + `wglGetProcAddress` -> Native OpenGL ES 3.2 Shim (M3).
//
// Translates Battle Brothers' 48 static `OPENGL32.dll` imports and 100+ dynamically resolved
// OpenGL 2.0/3.0/3.3/ARB/EXT/WGL functions directly onto `obs::graphics::Gles32Backend` (native
// Android OpenGL ES 3.2 or headless Linux Mesa EGL), including:
//   - Automatic GLSL 130 -> 320 es shader translation inside `glShaderSource`.
//   - Automatic aspect-ratio / widescreen viewport & scissor scaling on FBO 0.
//   - Safe 32-bit guest pointer vs VBO offset handling (`glVertexAttribPointer`, `glDrawElements`).
//   - 32-bit guest staging buffers for `glMapBuffer` / `glMapBufferRange` / `glUnmapBuffer`.

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "obs/graphics/gles32_backend.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::shim {

class OpenGl32Shim {
public:
    OpenGl32Shim(Runtime& rt, GuestHeap& heap, obs::graphics::Gles32Backend& gl)
        : rt_(rt), arena_(rt.arena()), heap_(heap), gl_(gl) {}

    // Callback fired on `wglCreateContext` (optional milestone hook).
    std::function<void()> on_wgl_create_context;

    // Binds any of the 48 `OPENGL32.dll` IAT imports at `slot_va`.
    bool bind_iat(std::uint32_t slot_va, const std::string& name) {
        auto handler = build_handler(name);
        if (!handler) return false;
        rt_.register_import(slot_va, std::move(handler));
        return true;
    }

    // Resolves a dynamic OpenGL/WGL extension proc (`wglGetProcAddress`) into a cached 32-bit
    // synthetic stub VA (`0x7F000000+`) dispatched by `Runtime::hook_dispatch`.
    std::uint32_t resolve_proc(const std::string& raw_name) {
        if (const auto it = proc_cache_.find(raw_name); it != proc_cache_.end()) {
            return it->second;
        }
        // Normalize ARB/EXT/OES aliases to core GLES 3.2 handlers.
        std::string canonical = strip_gl_suffix(raw_name);
        auto handler = build_handler(raw_name);
        if (!handler && canonical != raw_name) {
            handler = build_handler(canonical);
        }
        if (!handler) {
            return 0U;
        }
        const std::uint32_t stub_va = rt_.register_stub(std::move(handler));
        proc_cache_[raw_name] = stub_va;
        return stub_va;
    }

    [[nodiscard]] std::size_t wgl_create_count() const noexcept { return wgl_create_count_; }
    [[nodiscard]] std::size_t shaders_translated() const noexcept { return shaders_translated_; }
    [[nodiscard]] std::size_t draw_call_count() const noexcept { return draw_call_count_; }

private:
#if defined(OBS_HAS_GLES32)
    // GLES only reads back RGBA; desktop GL also hands out single channels, RGB and BGRA.
    static void read_pixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type,
                            std::uint8_t* out) {
        std::array<std::uint8_t, 4> channel{};
        std::size_t channels = 0U;
        switch (format) {
            case 0x1903U /* GL_RED */: channel = {0U}; channels = 1U; break;
            case 0x1904U /* GL_GREEN */: channel = {1U}; channels = 1U; break;
            case 0x1905U /* GL_BLUE */: channel = {2U}; channels = 1U; break;
            case 0x1906U /* GL_ALPHA */: channel = {3U}; channels = 1U; break;
            case 0x1907U /* GL_RGB */: channel = {0U, 1U, 2U}; channels = 3U; break;
            case 0x80E0U /* GL_BGR */: channel = {2U, 1U, 0U}; channels = 3U; break;
            case 0x80E1U /* GL_BGRA */: channel = {2U, 1U, 0U, 3U}; channels = 4U; break;
            default: break;
        }
        const bool bytes = type == GL_UNSIGNED_BYTE || type == 0x8035U || type == 0x8367U;
        if (channels == 0U || !bytes || w <= 0 || h <= 0) {
            glReadPixels(x, y, w, h, format, type, out);
            return;
        }
        GLint align = 4, row_length = 0;
        glGetIntegerv(GL_PACK_ALIGNMENT, &align);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
        const std::size_t width = static_cast<std::size_t>(w);
        std::vector<std::uint8_t> rgba(width * static_cast<std::size_t>(h) * 4U);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
        glPixelStorei(GL_PACK_ALIGNMENT, align);

        const std::size_t a = static_cast<std::size_t>(align);
        const std::size_t row = (row_length > 0 ? static_cast<std::size_t>(row_length) : width) * channels;
        const std::size_t stride = (row + a - 1U) / a * a;
        for (std::size_t r = 0U; r < static_cast<std::size_t>(h); ++r) {
            for (std::size_t c = 0U; c < width; ++c) {
                for (std::size_t k = 0U; k < channels; ++k) {
                    out[r * stride + c * channels + k] = rgba[(r * width + c) * 4U + channel[k]];
                }
            }
        }
    }
#endif

    struct MappedBuffer {
        GuestAddr guest_buf = 0U;
        std::intptr_t offset = 0;
        std::size_t length = 0U;
        bool write_back = true;
    };

    static std::string strip_gl_suffix(const std::string& s) {
        if (s == "glCreateShaderObjectARB") return "glCreateShader";
        if (s == "glCreateProgramObjectARB") return "glCreateProgram";
        if (s == "glShaderSourceARB") return "glShaderSource";
        if (s == "glCompileShaderARB") return "glCompileShader";
        if (s == "glAttachObjectARB") return "glAttachShader";
        if (s == "glDetachObjectARB") return "glDetachShader";
        if (s == "glLinkProgramARB") return "glLinkProgram";
        if (s == "glUseProgramObjectARB") return "glUseProgram";
        if (s == "glDeleteObjectARB") return "glDeleteProgram";
        if (s == "glGetObjectParameterivARB") return "glGetProgramiv";
        if (s == "glGetInfoLogARB") return "glGetProgramInfoLog";
        for (const char* suf : {"ARB", "EXT", "OES", "NV"}) {
            const std::size_t slen = std::strlen(suf);
            if (s.size() > slen + 2U && s.compare(s.size() - slen, slen, suf) == 0 &&
                s.rfind("wgl", 0) != 0) {
                return s.substr(0, s.size() - slen);
            }
        }
        return s;
    }

    static float u32_to_f32(std::uint32_t u) noexcept {
        float f = 0.0f;
        std::memcpy(&f, &u, sizeof(f));
        return f;
    }

    Runtime::ImportShim make_std(std::uint32_t argc, std::function<std::uint32_t(CpuState&)> fn) {
        return [this, argc, fn = std::move(fn)](CpuState& s, GuestArena&) {
            s.gpr[0] = fn(s);
            rt_.return_from_import(s, argc * 4U);
        };
    }

    Runtime::ImportShim make_void_std(std::uint32_t argc, std::function<void(CpuState&)> fn) {
        return [this, argc, fn = std::move(fn)](CpuState& s, GuestArena&) {
            fn(s);
            rt_.return_from_import(s, argc * 4U);
        };
    }

    // Translates a 32-bit guest pointer or VBO byte offset depending on whether a VBO is bound.
    const void* guest_ptr_or_offset(std::uint32_t va, bool vbo_bound) const noexcept {
        if (vbo_bound) {
            return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(va));
        }
        return va != 0U ? arena_.guest_ptr(va) : nullptr;
    }

    Runtime::ImportShim build_handler(const std::string& name) {
        // --- WGL ---
        if (name == "wglCreateContext") {
            return make_std(1, [this](CpuState&) {
                ++wgl_create_count_;
                if (on_wgl_create_context) on_wgl_create_context();
                return 0x00030001U;
            });
        }
        if (name == "wglCreateContextAttribsARB") {
            return make_std(3, [this](CpuState&) {
                ++wgl_create_count_;
                if (on_wgl_create_context) on_wgl_create_context();
                return 0x00030001U;
            });
        }
        if (name == "wglMakeCurrent" || name == "wglShareLists") return make_std(2, [](CpuState&) { return 1U; });
        if (name == "wglDeleteContext") return make_std(1, [](CpuState&) { return 1U; });
        if (name == "wglGetCurrentContext" || name == "wglGetCurrentDC") return make_std(0, [](CpuState&) { return 0x00030001U; });
        if (name == "wglGetProcAddress") {
            return make_std(1, [this](CpuState& s) {
                return resolve_proc(arena_.read_cstr(rt_.stack_arg32(s, 0U)));
            });
        }
        if (name == "wglSwapIntervalEXT") {
            return make_std(1, [this](CpuState& s) {
                return gl_.set_swap_interval(static_cast<std::int32_t>(rt_.stack_arg32(s, 0U))) ? 1U : 0U;
            });
        }
        if (name == "wglGetSwapIntervalEXT") return make_std(0, [](CpuState&) { return 1U; });
        if (name == "wglGetExtensionsStringARB" || name == "wglGetExtensionsStringEXT") {
            return make_std(name == "wglGetExtensionsStringARB" ? 1U : 0U, [this](CpuState&) {
                return cached_cstr("WGL_ARB_create_context WGL_ARB_pixel_format WGL_EXT_swap_control WGL_ARB_extensions_string");
            });
        }
        if (name == "wglChoosePixelFormatARB") {
            return make_std(6, [this](CpuState& s) {
                const GuestAddr out_fmt = rt_.stack_arg32(s, 4U);
                const GuestAddr out_num = rt_.stack_arg32(s, 5U);
                if (out_fmt != 0U) arena_.write<std::int32_t>(out_fmt, 1);
                if (out_num != 0U) arena_.write<std::uint32_t>(out_num, 1U);
                return 1U;
            });
        }

        // --- Core state / queries ---
        if (name == "glGetError") {
            return make_std(0, [this](CpuState&) -> std::uint32_t {
#if defined(OBS_HAS_GLES32)
                return gl_.has_real_gles() ? static_cast<std::uint32_t>(glGetError()) : 0U;
#else
                (void)gl_;
                return 0U;
#endif
            });
        }
        if (name == "glGetString") {
            return make_std(1, [this](CpuState& s) -> std::uint32_t {
                const std::uint32_t pname = rt_.stack_arg32(s, 0U);
                if (pname == 0x1F00U) return cached_cstr("OpenBros");
                if (pname == 0x1F01U) return cached_cstr("OpenBros Native GLES 3.2");
                if (pname == 0x1F02U) return cached_cstr("3.3.0 OpenBros-GLES32");
                if (pname == 0x8B8CU) return cached_cstr("3.30 OpenBros-GLES32");
                if (pname == 0x1F03U) {
                    return cached_cstr(
                        "GL_ARB_vertex_array_object GL_ARB_framebuffer_object "
                        "GL_ARB_shader_objects GL_ARB_vertex_shader GL_ARB_fragment_shader "
                        "GL_ARB_vertex_buffer_object GL_ARB_texture_non_power_of_two "
                        "GL_EXT_framebuffer_object GL_EXT_framebuffer_blit "
                        "GL_EXT_packed_depth_stencil GL_ARB_map_buffer_range");
                }
                return cached_cstr("");
            });
        }
        if (name == "glGetStringi") {
            return make_std(2, [this](CpuState& s) -> std::uint32_t {
                const std::uint32_t pname = rt_.stack_arg32(s, 0U);
                const std::uint32_t idx = rt_.stack_arg32(s, 1U);
                static const char* kExts[] = {
                    "GL_ARB_vertex_array_object", "GL_ARB_framebuffer_object",
                    "GL_ARB_shader_objects", "GL_ARB_vertex_buffer_object",
                    "GL_EXT_framebuffer_object", "GL_ARB_map_buffer_range",
                };
                if (pname == 0x1F03U && idx < 6U) return cached_cstr(kExts[idx]);
                return 0U;
            });
        }
        if (name == "glGetIntegerv") {
            return make_void_std(2, [this](CpuState& s) {
                const std::uint32_t pname = rt_.stack_arg32(s, 0U);
                const GuestAddr out = rt_.stack_arg32(s, 1U);
                if (out == 0U) return;
                if (pname == 0x821BU) { arena_.write<std::int32_t>(out, 3); return; }      // GL_MAJOR_VERSION
                if (pname == 0x821CU) { arena_.write<std::int32_t>(out, 3); return; }      // GL_MINOR_VERSION
                if (pname == 0x821DU) { arena_.write<std::int32_t>(out, 6); return; }      // GL_NUM_EXTENSIONS
                if (pname == 0x9126U) { arena_.write<std::int32_t>(out, 2); return; }      // GL_CONTEXT_PROFILE_MASK (COMPAT)
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    std::array<std::int32_t, 64> vals{};  // more than any of them has
                    const bool box = pname == GL_VIEWPORT || pname == GL_SCISSOR_BOX;
                    if (box) {  // in the game's pixels, not the screen's
                        const auto& known = pname == GL_VIEWPORT ? gl_.guest_viewport() : gl_.guest_scissor();
                        std::copy(known.begin(), known.end(), vals.begin());
                    } else {
                        glGetIntegerv(pname, vals.data());
                    }
                    const std::uint32_t cnt = box ? 4U : 1U;
                    for (std::uint32_t i = 0; i < cnt; ++i) arena_.write<std::int32_t>(out + i * 4U, vals[i]);
                    return;
                }
#endif
                if (pname == 0x0D33U) arena_.write<std::int32_t>(out, 4096);
                else if (pname == 0x8872U || pname == 0x8B4DU || pname == 0x8869U) arena_.write<std::int32_t>(out, 16);
                else arena_.write<std::int32_t>(out, 0);
            });
        }
        if (name == "glEnable") return make_void_std(1, [this](CpuState& s) { gl_.set_cap(rt_.stack_arg32(s, 0U), true); });
        if (name == "glDisable") return make_void_std(1, [this](CpuState& s) { gl_.set_cap(rt_.stack_arg32(s, 0U), false); });
        if (name == "glViewport") {
            return make_void_std(4, [this](CpuState& s) {
                gl_.apply_viewport(static_cast<std::int32_t>(rt_.stack_arg32(s, 0U)),
                                   static_cast<std::int32_t>(rt_.stack_arg32(s, 1U)),
                                   static_cast<std::int32_t>(rt_.stack_arg32(s, 2U)),
                                   static_cast<std::int32_t>(rt_.stack_arg32(s, 3U)));
            });
        }
        if (name == "glScissor") {
            return make_void_std(4, [this](CpuState& s) {
                gl_.apply_scissor(static_cast<std::int32_t>(rt_.stack_arg32(s, 0U)),
                                  static_cast<std::int32_t>(rt_.stack_arg32(s, 1U)),
                                  static_cast<std::int32_t>(rt_.stack_arg32(s, 2U)),
                                  static_cast<std::int32_t>(rt_.stack_arg32(s, 3U)));
            });
        }
        if (name == "glClearColor") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glClearColor(u32_to_f32(rt_.stack_arg32(s, 0U)), u32_to_f32(rt_.stack_arg32(s, 1U)),
                                 u32_to_f32(rt_.stack_arg32(s, 2U)), u32_to_f32(rt_.stack_arg32(s, 3U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glClear") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glClear(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glClearStencil") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glClearStencil(static_cast<GLint>(rt_.stack_arg32(s, 0U)));
#else
                (void)s;
#endif
            });
        }
        if (name == "glColorMask") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glColorMask(rt_.stack_arg32(s, 0U) != 0U, rt_.stack_arg32(s, 1U) != 0U,
                                rt_.stack_arg32(s, 2U) != 0U, rt_.stack_arg32(s, 3U) != 0U);
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glDepthMask") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDepthMask(rt_.stack_arg32(s, 0U) != 0U ? GL_TRUE : GL_FALSE);
#else
                (void)s;
#endif
            });
        }
        if (name == "glDepthFunc") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDepthFunc(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glFrontFace") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glFrontFace(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glCullFace") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glCullFace(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glBlendFunc") {
            return make_void_std(2, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glBlendFunc(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glBlendFuncSeparate") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glBlendFuncSeparate(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                        rt_.stack_arg32(s, 2U), rt_.stack_arg32(s, 3U));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glBlendEquation") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glBlendEquation(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glBlendEquationSeparate") {
            return make_void_std(2, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glBlendEquationSeparate(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glBlendColor") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glBlendColor(u32_to_f32(rt_.stack_arg32(s, 0U)), u32_to_f32(rt_.stack_arg32(s, 1U)),
                                 u32_to_f32(rt_.stack_arg32(s, 2U)), u32_to_f32(rt_.stack_arg32(s, 3U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glStencilMask") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glStencilMask(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glStencilFunc") {
            return make_void_std(3, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glStencilFunc(rt_.stack_arg32(s, 0U), static_cast<GLint>(rt_.stack_arg32(s, 1U)),
                                  rt_.stack_arg32(s, 2U));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glStencilOp") {
            return make_void_std(3, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glStencilOp(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U), rt_.stack_arg32(s, 2U));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glPixelStorei") {
            return make_void_std(2, [this](CpuState& s) {
                const std::uint32_t pname = rt_.stack_arg32(s, 0U);
                const std::int32_t param = static_cast<std::int32_t>(rt_.stack_arg32(s, 1U));
                if (pname == 0x0CF5U /* GL_UNPACK_ALIGNMENT */ || pname == 0x0D05U /* GL_PACK_ALIGNMENT */ ||
                    pname == 0x0CF2U /* GL_UNPACK_ROW_LENGTH */ || pname == 0x0D02U /* GL_PACK_ROW_LENGTH */) {
#if defined(OBS_HAS_GLES32)
                    if (gl_.has_real_gles()) glPixelStorei(pname, param);
#else
                    (void)param;
#endif
                }
            });
        }
        if (name == "glReadBuffer") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    GLenum mode = rt_.stack_arg32(s, 0U);
                    if (mode == 0x0404U /* GL_FRONT */) mode = GL_BACK;
                    glReadBuffer(mode);
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glReadPixels") {
            return make_void_std(7, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 6U);
                if (out == 0U) return;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    read_pixels(static_cast<GLint>(rt_.stack_arg32(s, 0U)),
                                static_cast<GLint>(rt_.stack_arg32(s, 1U)),
                                static_cast<GLsizei>(rt_.stack_arg32(s, 2U)),
                                static_cast<GLsizei>(rt_.stack_arg32(s, 3U)),
                                rt_.stack_arg32(s, 4U), rt_.stack_arg32(s, 5U),
                                static_cast<std::uint8_t*>(arena_.guest_ptr(out)));
                }
#endif
            });
        }

        // --- Compat fixed-function / attrib stack ---
        if (name == "glPushAttrib") return make_void_std(1, [this](CpuState&) { gl_.push_attrib(); });
        if (name == "glPopAttrib") return make_void_std(0, [this](CpuState&) { gl_.pop_attrib(); });
        if (name == "glPushClientAttrib") return make_void_std(1, [](CpuState&) {});
        if (name == "glPopClientAttrib") return make_void_std(0, [](CpuState&) {});
        if (name == "glEnableClientState") return make_void_std(1, [this](CpuState& s) { gl_.enable_client_state(rt_.stack_arg32(s, 0U), true); });
        if (name == "glDisableClientState") return make_void_std(1, [this](CpuState& s) { gl_.enable_client_state(rt_.stack_arg32(s, 0U), false); });
        if (name == "glVertexPointer") {
            return make_void_std(4, [this](CpuState& s) {
                const void* ptr = guest_ptr_or_offset(rt_.stack_arg32(s, 3U), gl_.bound_array_buffer() != 0U);
                gl_.vertex_pointer(static_cast<std::int32_t>(rt_.stack_arg32(s, 0U)),
                                   rt_.stack_arg32(s, 1U),
                                   static_cast<std::int32_t>(rt_.stack_arg32(s, 2U)), ptr);
            });
        }
        if (name == "glAlphaFunc" || name == "glHint") return make_void_std(2, [](CpuState&) {});
        if (name == "glTexEnvi") return make_void_std(3, [](CpuState&) {});
        if (name == "glColor4f") return make_void_std(4, [](CpuState&) {});
        if (name == "glFlush" || name == "glFinish") {
            return make_void_std(0, [this, name](CpuState&) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    if (name == "glFinish") glFinish(); else glFlush();
                }
#endif
            });
        }

        // --- Textures ---
        if (name == "glGenTextures") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr out = rt_.stack_arg32(s, 1U);
                if (n <= 0 || out == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n), 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGenTextures(n, ids.data());
                else for (auto& id : ids) id = next_fake_id_++;
#else
                for (auto& id : ids) id = next_fake_id_++;
#endif
                std::memcpy(arena_.guest_ptr(out), ids.data(), ids.size() * 4U);
            });
        }
        if (name == "glDeleteTextures") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr in = rt_.stack_arg32(s, 1U);
                if (n <= 0 || in == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n));
                std::memcpy(ids.data(), arena_.guest_ptr(in), ids.size() * 4U);
                for (auto id : ids) gl_.erase_texture_meta(id);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDeleteTextures(n, ids.data());
#endif
            });
        }
        if (name == "glActiveTexture") return make_void_std(1, [this](CpuState& s) { gl_.active_texture(rt_.stack_arg32(s, 0U)); });
        if (name == "glBindTexture") return make_void_std(2, [this](CpuState& s) { gl_.bind_texture(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U)); });
        if (name == "glTexParameteri") {
            return make_void_std(3, [this](CpuState& s) {
                gl_.tex_param_i(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                static_cast<std::int32_t>(rt_.stack_arg32(s, 2U)));
            });
        }
        if (name == "glTexParameterf") {
            return make_void_std(3, [this](CpuState& s) {
                gl_.tex_param_i(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                static_cast<std::int32_t>(std::lround(u32_to_f32(rt_.stack_arg32(s, 2U)))));
            });
        }
        if (name == "glTexImage2D") {
            return make_void_std(9, [this](CpuState& s) {
                const GuestAddr pva = rt_.stack_arg32(s, 8U);
                gl_.tex_image_2d(rt_.stack_arg32(s, 0U),
                                 static_cast<std::int32_t>(rt_.stack_arg32(s, 1U)),
                                 static_cast<std::int32_t>(rt_.stack_arg32(s, 2U)),
                                 static_cast<std::int32_t>(rt_.stack_arg32(s, 3U)),
                                 static_cast<std::int32_t>(rt_.stack_arg32(s, 4U)),
                                 static_cast<std::int32_t>(rt_.stack_arg32(s, 5U)),
                                 rt_.stack_arg32(s, 6U), rt_.stack_arg32(s, 7U),
                                 pva != 0U ? arena_.guest_ptr(pva) : nullptr);
            });
        }
        if (name == "glTexSubImage2D") {
            return make_void_std(9, [this](CpuState& s) {
                const GuestAddr pva = rt_.stack_arg32(s, 8U);
                gl_.tex_sub_image_2d(rt_.stack_arg32(s, 0U),
                                     static_cast<std::int32_t>(rt_.stack_arg32(s, 1U)),
                                     static_cast<std::int32_t>(rt_.stack_arg32(s, 2U)),
                                     static_cast<std::int32_t>(rt_.stack_arg32(s, 3U)),
                                     static_cast<std::int32_t>(rt_.stack_arg32(s, 4U)),
                                     static_cast<std::int32_t>(rt_.stack_arg32(s, 5U)),
                                     rt_.stack_arg32(s, 6U), rt_.stack_arg32(s, 7U),
                                     pva != 0U ? arena_.guest_ptr(pva) : nullptr);
            });
        }
        if (name == "glGetTexLevelParameteriv") {
            return make_void_std(4, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 3U);
                std::int32_t v = 0;
                (void)gl_.get_tex_level_param_iv(rt_.stack_arg32(s, 0U),
                                                 static_cast<std::int32_t>(rt_.stack_arg32(s, 1U)),
                                                 rt_.stack_arg32(s, 2U), &v);
                if (out != 0U) arena_.write<std::int32_t>(out, v);
            });
        }
        if (name == "glGenerateMipmap") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGenerateMipmap(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }

        // --- Buffers & VAOs ---
        if (name == "glGenBuffers") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr out = rt_.stack_arg32(s, 1U);
                if (n <= 0 || out == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n), 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGenBuffers(n, ids.data());
                else for (auto& id : ids) id = next_fake_id_++;
#else
                for (auto& id : ids) id = next_fake_id_++;
#endif
                std::memcpy(arena_.guest_ptr(out), ids.data(), ids.size() * 4U);
            });
        }
        if (name == "glDeleteBuffers") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr in = rt_.stack_arg32(s, 1U);
                if (n <= 0 || in == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n));
                std::memcpy(ids.data(), arena_.guest_ptr(in), ids.size() * 4U);
                for (const std::uint32_t id : ids) buffers_.erase(id);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDeleteBuffers(n, ids.data());
#endif
            });
        }
        if (name == "glBindBuffer") return make_void_std(2, [this](CpuState& s) { gl_.bind_buffer(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U)); });
        if (name == "glBufferData") {
            return make_void_std(4, [this](CpuState& s) {
                const std::uint32_t target = rt_.stack_arg32(s, 0U);
                const std::int32_t size = static_cast<std::int32_t>(rt_.stack_arg32(s, 1U));
                const GuestAddr data_va = rt_.stack_arg32(s, 2U);
                const std::uint32_t usage = rt_.stack_arg32(s, 3U);
                buffers_[buffer_key(target)] = {static_cast<std::size_t>(std::max<std::int32_t>(0, size)), data_va == 0U};
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glBufferData(target, size, data_va != 0U ? arena_.guest_ptr(data_va) : nullptr, usage);
                }
#else
                (void)data_va; (void)usage;
#endif
            });
        }
        if (name == "glBufferSubData") {
            return make_void_std(4, [this](CpuState& s) {
                const GuestAddr data_va = rt_.stack_arg32(s, 3U);
                buffers_[buffer_key(rt_.stack_arg32(s, 0U))].undefined = false;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles() && data_va != 0U) {
                    glBufferSubData(rt_.stack_arg32(s, 0U),
                                    static_cast<GLintptr>(rt_.stack_arg32(s, 1U)),
                                    static_cast<GLsizeiptr>(rt_.stack_arg32(s, 2U)),
                                    arena_.guest_ptr(data_va));
                }
#else
                (void)data_va;
#endif
            });
        }
        if (name == "glMapBuffer" || name == "glMapBufferRange") {
            return make_std(name == "glMapBuffer" ? 2U : 4U, [this, name](CpuState& s) -> std::uint32_t {
                const std::uint32_t target = rt_.stack_arg32(s, 0U);
                const std::intptr_t offset = (name == "glMapBufferRange") ? static_cast<std::intptr_t>(rt_.stack_arg32(s, 1U)) : 0;
                const std::size_t len = (name == "glMapBufferRange")
                                            ? static_cast<std::size_t>(rt_.stack_arg32(s, 2U))
                                            : buffers_[buffer_key(target)].size;
                // Access: a bit field for glMapBufferRange, an enum for glMapBuffer.
                const std::uint32_t access = rt_.stack_arg32(s, name == "glMapBufferRange" ? 3U : 1U);
                const bool writes = name == "glMapBufferRange" ? (access & 0x2U) != 0U : access != 0x88B8U;
                const bool invalidates = name == "glMapBufferRange" && (access & 0xCU) != 0U;
                if (len == 0U) return 0U;
                const GuestAddr staging = heap_.alloc(static_cast<std::uint32_t>(len), false);
                if (staging == 0U) return 0U;
                // The guest may read the mapping or write only part of it: start from the contents.
                auto& info = buffers_[buffer_key(target)];
                void* const host = arena_.guest_ptr(staging);
                bool filled = false;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles() && !invalidates && !info.undefined) {
                    if (const void* src = glMapBufferRange(target, offset, static_cast<GLsizeiptr>(len), GL_MAP_READ_BIT)) {
                        std::memcpy(host, src, len);
                        glUnmapBuffer(target);
                        filled = true;
                    }
                }
#else
                (void)invalidates;
#endif
                if (!filled) std::memset(host, 0, len);
                if (writes) info.undefined = false;
                mapped_buffers_[target] = {staging, offset, len, writes};
                return staging;
            });
        }
        if (name == "glUnmapBuffer") {
            return make_std(1, [this](CpuState& s) -> std::uint32_t {
                const std::uint32_t target = rt_.stack_arg32(s, 0U);
                const auto it = mapped_buffers_.find(target);
                if (it != mapped_buffers_.end()) {
#if defined(OBS_HAS_GLES32)
                    if (gl_.has_real_gles() && it->second.write_back && it->second.guest_buf != 0U) {
                        glBufferSubData(target, it->second.offset, static_cast<GLsizeiptr>(it->second.length),
                                        arena_.guest_ptr(it->second.guest_buf));
                    }
#endif
                    heap_.free(it->second.guest_buf);
                    mapped_buffers_.erase(it);
                }
                return 1U;
            });
        }
        if (name == "glGenVertexArrays") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr out = rt_.stack_arg32(s, 1U);
                if (n <= 0 || out == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n), 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGenVertexArrays(n, ids.data());
                else for (auto& id : ids) id = next_fake_id_++;
#else
                for (auto& id : ids) id = next_fake_id_++;
#endif
                std::memcpy(arena_.guest_ptr(out), ids.data(), ids.size() * 4U);
            });
        }
        if (name == "glDeleteVertexArrays") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr in = rt_.stack_arg32(s, 1U);
                if (n <= 0 || in == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n));
                std::memcpy(ids.data(), arena_.guest_ptr(in), ids.size() * 4U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDeleteVertexArrays(n, ids.data());
#endif
            });
        }
        if (name == "glBindVertexArray") return make_void_std(1, [this](CpuState& s) { gl_.bind_vertex_array(rt_.stack_arg32(s, 0U)); });

        // --- Vertex attributes & Draw ---
        if (name == "glEnableVertexAttribArray") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glEnableVertexAttribArray(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glDisableVertexAttribArray") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDisableVertexAttribArray(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glVertexAttribPointer") {
            return make_void_std(6, [this](CpuState& s) {
                const void* ptr = guest_ptr_or_offset(rt_.stack_arg32(s, 5U), gl_.bound_array_buffer() != 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glVertexAttribPointer(rt_.stack_arg32(s, 0U),
                                          static_cast<GLint>(rt_.stack_arg32(s, 1U)),
                                          rt_.stack_arg32(s, 2U),
                                          rt_.stack_arg32(s, 3U) != 0U ? GL_TRUE : GL_FALSE,
                                          static_cast<GLsizei>(rt_.stack_arg32(s, 4U)), ptr);
                }
#else
                (void)ptr;
#endif
            });
        }
        if (name == "glVertexAttribIPointer") {
            return make_void_std(5, [this](CpuState& s) {
                const void* ptr = guest_ptr_or_offset(rt_.stack_arg32(s, 4U), gl_.bound_array_buffer() != 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glVertexAttribIPointer(rt_.stack_arg32(s, 0U),
                                           static_cast<GLint>(rt_.stack_arg32(s, 1U)),
                                           rt_.stack_arg32(s, 2U),
                                           static_cast<GLsizei>(rt_.stack_arg32(s, 3U)), ptr);
                }
#else
                (void)ptr;
#endif
            });
        }
        if (name == "glDrawArrays") {
            return make_void_std(3, [this](CpuState& s) {
                ++draw_call_count_;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glDrawArrays(rt_.stack_arg32(s, 0U),
                                 static_cast<GLint>(rt_.stack_arg32(s, 1U)),
                                 static_cast<GLsizei>(rt_.stack_arg32(s, 2U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glDrawElements") {
            return make_void_std(4, [this](CpuState& s) {
                ++draw_call_count_;
                const void* idx = guest_ptr_or_offset(rt_.stack_arg32(s, 3U), gl_.bound_element_buffer() != 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glDrawElements(rt_.stack_arg32(s, 0U),
                                   static_cast<GLsizei>(rt_.stack_arg32(s, 1U)),
                                   rt_.stack_arg32(s, 2U), idx);
                }
#else
                (void)idx;
#endif
            });
        }

        // --- Shaders & Programs (automatic GLSL 130 -> 320 es translation) ---
        if (name == "glCreateShader") return make_std(1, [this](CpuState& s) { return gl_.create_shader(rt_.stack_arg32(s, 0U)); });
        if (name == "glShaderSource") {
            return make_void_std(4, [this](CpuState& s) {
                const std::uint32_t shader = rt_.stack_arg32(s, 0U);
                const std::int32_t count = static_cast<std::int32_t>(rt_.stack_arg32(s, 1U));
                const GuestAddr arr_va = rt_.stack_arg32(s, 2U);
                const GuestAddr len_va = rt_.stack_arg32(s, 3U);
                std::string combined;
                for (std::int32_t i = 0; i < count && arr_va != 0U; ++i) {
                    const GuestAddr str_va = arena_.read<std::uint32_t>(arr_va + static_cast<std::uint32_t>(i) * 4U);
                    if (str_va == 0U) continue;
                    const std::int32_t len = (len_va != 0U)
                                                 ? arena_.read<std::int32_t>(len_va + static_cast<std::uint32_t>(i) * 4U)
                                                 : -1;
                    if (len < 0) {
                        combined += arena_.read_cstr(str_va);
                    } else if (len > 0) {
                        combined.append(arena_.guest_ptr<const char>(str_va), static_cast<std::size_t>(len));
                    }
                }
                ++shaders_translated_;
                (void)gl_.shader_source_translated(shader, combined);
            });
        }
        if (name == "glCompileShader") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glCompileShader(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glGetShaderiv") {
            return make_void_std(3, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 2U);
                if (out == 0U) return;
                std::int32_t v = 1;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGetShaderiv(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U), &v);
#endif
                arena_.write<std::int32_t>(out, v);
            });
        }
        if (name == "glGetShaderInfoLog") {
            return make_void_std(4, [this](CpuState& s) {
                const std::int32_t cap = static_cast<std::int32_t>(rt_.stack_arg32(s, 1U));
                const GuestAddr len_out = rt_.stack_arg32(s, 2U);
                const GuestAddr buf_va = rt_.stack_arg32(s, 3U);
                std::int32_t actual = 0;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles() && buf_va != 0U && cap > 0) {
                    glGetShaderInfoLog(rt_.stack_arg32(s, 0U), cap, &actual, arena_.guest_ptr<char>(buf_va));
                }
#else
                if (buf_va != 0U && cap > 0) arena_.write<char>(buf_va, '\0');
#endif
                if (len_out != 0U) arena_.write<std::int32_t>(len_out, actual);
            });
        }
        if (name == "glDeleteShader") {
            return make_void_std(1, [this](CpuState& s) {
                const std::uint32_t sh = rt_.stack_arg32(s, 0U);
                gl_.erase_shader_stage(sh);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDeleteShader(sh);
#endif
            });
        }
        if (name == "glCreateProgram") {
            return make_std(0, [this](CpuState&) -> std::uint32_t {
#if defined(OBS_HAS_GLES32)
                return gl_.has_real_gles() ? glCreateProgram() : next_fake_id_++;
#else
                return next_fake_id_++;
#endif
            });
        }
        if (name == "glAttachShader") {
            return make_void_std(2, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glAttachShader(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glDetachShader") {
            return make_void_std(2, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDetachShader(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glBindAttribLocation") {
            return make_void_std(3, [this](CpuState& s) {
                const std::string attr = arena_.read_cstr(rt_.stack_arg32(s, 2U));
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glBindAttribLocation(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U), attr.c_str());
#else
                (void)attr;
#endif
            });
        }
        if (name == "glGetAttribLocation") {
            return make_std(2, [this](CpuState& s) -> std::uint32_t {
                const std::string attr = arena_.read_cstr(rt_.stack_arg32(s, 1U));
#if defined(OBS_HAS_GLES32)
                return gl_.has_real_gles()
                           ? static_cast<std::uint32_t>(glGetAttribLocation(rt_.stack_arg32(s, 0U), attr.c_str()))
                           : 0U;
#else
                (void)attr;
                return 0U;
#endif
            });
        }
        if (name == "glLinkProgram") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glLinkProgram(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glGetProgramiv") {
            return make_void_std(3, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 2U);
                if (out == 0U) return;
                std::int32_t v = 1;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGetProgramiv(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U), &v);
#endif
                arena_.write<std::int32_t>(out, v);
            });
        }
        if (name == "glGetProgramInfoLog") {
            return make_void_std(4, [this](CpuState& s) {
                const std::int32_t cap = static_cast<std::int32_t>(rt_.stack_arg32(s, 1U));
                const GuestAddr len_out = rt_.stack_arg32(s, 2U);
                const GuestAddr buf_va = rt_.stack_arg32(s, 3U);
                std::int32_t actual = 0;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles() && buf_va != 0U && cap > 0) {
                    glGetProgramInfoLog(rt_.stack_arg32(s, 0U), cap, &actual, arena_.guest_ptr<char>(buf_va));
                }
#else
                if (buf_va != 0U && cap > 0) arena_.write<char>(buf_va, '\0');
#endif
                if (len_out != 0U) arena_.write<std::int32_t>(len_out, actual);
            });
        }
        if (name == "glUseProgram") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glUseProgram(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glDeleteProgram") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDeleteProgram(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glGetUniformLocation") {
            return make_std(2, [this](CpuState& s) -> std::uint32_t {
                const std::string uname = arena_.read_cstr(rt_.stack_arg32(s, 1U));
#if defined(OBS_HAS_GLES32)
                return gl_.has_real_gles()
                           ? static_cast<std::uint32_t>(glGetUniformLocation(rt_.stack_arg32(s, 0U), uname.c_str()))
                           : 0U;
#else
                (void)uname;
                return 0U;
#endif
            });
        }

        // --- Uniforms ---
        if (name == "glUniform1i") {
            return make_void_std(2, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glUniform1i(static_cast<GLint>(rt_.stack_arg32(s, 0U)), static_cast<GLint>(rt_.stack_arg32(s, 1U)));
#else
                (void)s;
#endif
            });
        }
        if (name == "glUniform1f") {
            return make_void_std(2, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glUniform1f(static_cast<GLint>(rt_.stack_arg32(s, 0U)), u32_to_f32(rt_.stack_arg32(s, 1U)));
#else
                (void)s;
#endif
            });
        }
        if (name == "glUniform2f") {
            return make_void_std(3, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glUniform2f(static_cast<GLint>(rt_.stack_arg32(s, 0U)),
                                u32_to_f32(rt_.stack_arg32(s, 1U)), u32_to_f32(rt_.stack_arg32(s, 2U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glUniform3f") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glUniform3f(static_cast<GLint>(rt_.stack_arg32(s, 0U)),
                                u32_to_f32(rt_.stack_arg32(s, 1U)), u32_to_f32(rt_.stack_arg32(s, 2U)),
                                u32_to_f32(rt_.stack_arg32(s, 3U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glUniform4f") {
            return make_void_std(5, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glUniform4f(static_cast<GLint>(rt_.stack_arg32(s, 0U)),
                                u32_to_f32(rt_.stack_arg32(s, 1U)), u32_to_f32(rt_.stack_arg32(s, 2U)),
                                u32_to_f32(rt_.stack_arg32(s, 3U)), u32_to_f32(rt_.stack_arg32(s, 4U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glUniform1iv" || name == "glUniform1fv" || name == "glUniform2fv" ||
            name == "glUniform3fv" || name == "glUniform4fv") {
            return make_void_std(3, [this, name](CpuState& s) {
                const GuestAddr pva = rt_.stack_arg32(s, 2U);
                if (pva == 0U) return;
#if defined(OBS_HAS_GLES32)
                if (!gl_.has_real_gles()) return;
                const GLint loc = static_cast<GLint>(rt_.stack_arg32(s, 0U));
                const GLsizei cnt = static_cast<GLsizei>(rt_.stack_arg32(s, 1U));
                if (name == "glUniform1iv") glUniform1iv(loc, cnt, arena_.guest_ptr<const GLint>(pva));
                else if (name == "glUniform1fv") glUniform1fv(loc, cnt, arena_.guest_ptr<const GLfloat>(pva));
                else if (name == "glUniform2fv") glUniform2fv(loc, cnt, arena_.guest_ptr<const GLfloat>(pva));
                else if (name == "glUniform3fv") glUniform3fv(loc, cnt, arena_.guest_ptr<const GLfloat>(pva));
                else glUniform4fv(loc, cnt, arena_.guest_ptr<const GLfloat>(pva));
#endif
            });
        }
        if (name == "glUniformMatrix3fv" || name == "glUniformMatrix4fv") {
            return make_void_std(4, [this, name](CpuState& s) {
                const GuestAddr pva = rt_.stack_arg32(s, 3U);
                if (pva == 0U) return;
#if defined(OBS_HAS_GLES32)
                if (!gl_.has_real_gles()) return;
                const GLint loc = static_cast<GLint>(rt_.stack_arg32(s, 0U));
                const GLsizei cnt = static_cast<GLsizei>(rt_.stack_arg32(s, 1U));
                const GLboolean tr = rt_.stack_arg32(s, 2U) != 0U ? GL_TRUE : GL_FALSE;
                if (name == "glUniformMatrix3fv") glUniformMatrix3fv(loc, cnt, tr, arena_.guest_ptr<const GLfloat>(pva));
                else glUniformMatrix4fv(loc, cnt, tr, arena_.guest_ptr<const GLfloat>(pva));
#endif
            });
        }

        // --- Framebuffers & Renderbuffers ---
        if (name == "glGenFramebuffers") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr out = rt_.stack_arg32(s, 1U);
                if (n <= 0 || out == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n), 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGenFramebuffers(n, ids.data());
                else for (auto& id : ids) id = next_fake_id_++;
#else
                for (auto& id : ids) id = next_fake_id_++;
#endif
                std::memcpy(arena_.guest_ptr(out), ids.data(), ids.size() * 4U);
            });
        }
        if (name == "glDeleteFramebuffers") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr in = rt_.stack_arg32(s, 1U);
                if (n <= 0 || in == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n));
                std::memcpy(ids.data(), arena_.guest_ptr(in), ids.size() * 4U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDeleteFramebuffers(n, ids.data());
#endif
            });
        }
        if (name == "glBindFramebuffer") return make_void_std(2, [this](CpuState& s) { gl_.bind_framebuffer(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U)); });
        if (name == "glFramebufferTexture2D") {
            return make_void_std(5, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glFramebufferTexture2D(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                           rt_.stack_arg32(s, 2U), rt_.stack_arg32(s, 3U),
                                           static_cast<GLint>(rt_.stack_arg32(s, 4U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glCheckFramebufferStatus") {
            return make_std(1, [this](CpuState& s) -> std::uint32_t {
#if defined(OBS_HAS_GLES32)
                if (!gl_.has_real_gles()) return 0x8CD5U;
                const GLenum st = glCheckFramebufferStatus(rt_.stack_arg32(s, 0U));
                if (st != GL_FRAMEBUFFER_COMPLETE) {
                    std::fprintf(stderr, "[gl] CheckFramebufferStatus(target=0x%x) = 0x%x (err=0x%x)\n",
                                 rt_.stack_arg32(s, 0U), st, glGetError());
                }
                return st;
#else
                (void)s;
                return 0x8CD5U;  // GL_FRAMEBUFFER_COMPLETE
#endif
            });
        }
        if (name == "glGenRenderbuffers") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr out = rt_.stack_arg32(s, 1U);
                if (n <= 0 || out == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n), 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGenRenderbuffers(n, ids.data());
                else for (auto& id : ids) id = next_fake_id_++;
#else
                for (auto& id : ids) id = next_fake_id_++;
#endif
                std::memcpy(arena_.guest_ptr(out), ids.data(), ids.size() * 4U);
            });
        }
        if (name == "glDeleteRenderbuffers") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr in = rt_.stack_arg32(s, 1U);
                if (n <= 0 || in == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n));
                std::memcpy(ids.data(), arena_.guest_ptr(in), ids.size() * 4U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDeleteRenderbuffers(n, ids.data());
#endif
            });
        }
        if (name == "glBindRenderbuffer") {
            return make_void_std(2, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glBindRenderbuffer(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glRenderbufferStorage") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    GLenum fmt = rt_.stack_arg32(s, 1U);
                    if (fmt == 0x84F9U) fmt = GL_DEPTH24_STENCIL8;
                    else if (fmt == 0x1902U) fmt = GL_DEPTH_COMPONENT24;
                    else if (fmt == 0x1901U) fmt = GL_STENCIL_INDEX8;
                    else if (fmt == 0x1908U) fmt = GL_RGBA8;
                    else if (fmt == 0x1907U) fmt = GL_RGB8;
                    glRenderbufferStorage(rt_.stack_arg32(s, 0U), fmt,
                                          static_cast<GLsizei>(rt_.stack_arg32(s, 2U)),
                                          static_cast<GLsizei>(rt_.stack_arg32(s, 3U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glFramebufferRenderbuffer") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glFramebufferRenderbuffer(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                              rt_.stack_arg32(s, 2U), rt_.stack_arg32(s, 3U));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glBlitFramebuffer") {
            return make_void_std(10, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    const auto arg = [&](std::uint32_t i) { return static_cast<std::int32_t>(rt_.stack_arg32(s, i)); };
                    gl_.blit_framebuffer({arg(0U), arg(1U), arg(2U), arg(3U)}, {arg(4U), arg(5U), arg(6U), arg(7U)},
                                         rt_.stack_arg32(s, 8U), rt_.stack_arg32(s, 9U));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glDrawBuffers") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr in = rt_.stack_arg32(s, 1U);
                if (n <= 0 || in == 0U) return;
                std::vector<std::uint32_t> bufs(static_cast<std::size_t>(n));
                std::memcpy(bufs.data(), arena_.guest_ptr(in), bufs.size() * 4U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glDrawBuffers(n, bufs.data());
#endif
            });
        }

        // --- UBO, Multisample, Queries, Compressed Textures & Separate Stencil (GLES 3.2 core) ---
        if (name == "glGetUniformBlockIndex") {
            return make_std(2, [this](CpuState& s) -> std::uint32_t {
                const std::uint32_t prog = rt_.stack_arg32(s, 0U);
                const std::string uname = arena_.read_cstr(rt_.stack_arg32(s, 1U));
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) return glGetUniformBlockIndex(prog, uname.c_str());
#else
                (void)prog; (void)uname;
#endif
                return 0U;
            });
        }
        if (name == "glUniformBlockBinding") {
            return make_void_std(3, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glUniformBlockBinding(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                          rt_.stack_arg32(s, 2U));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glBindBufferBase") {
            return make_void_std(3, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glBindBufferBase(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                     rt_.stack_arg32(s, 2U));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glBindBufferRange") {
            return make_void_std(5, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glBindBufferRange(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                      rt_.stack_arg32(s, 2U),
                                      static_cast<GLintptr>(rt_.stack_arg32(s, 3U)),
                                      static_cast<GLsizeiptr>(rt_.stack_arg32(s, 4U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glGetIntegeri_v") {
            return make_void_std(3, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 2U);
                if (out == 0U) return;
                std::int32_t val = 0;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glGetIntegeri_v(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U), &val);
                }
#endif
                arena_.write<std::int32_t>(out, val);
            });
        }
        if (name == "glRenderbufferStorageMultisample") {
            return make_void_std(5, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    std::uint32_t fmt = rt_.stack_arg32(s, 2U);
                    if (fmt == 0x1908U) fmt = 0x8058U;
                    glRenderbufferStorageMultisample(
                        rt_.stack_arg32(s, 0U), static_cast<GLsizei>(rt_.stack_arg32(s, 1U)),
                        fmt, static_cast<GLsizei>(rt_.stack_arg32(s, 3U)),
                        static_cast<GLsizei>(rt_.stack_arg32(s, 4U)));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glTexImage2DMultisample") {
            return make_void_std(6, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    std::uint32_t fmt = rt_.stack_arg32(s, 2U);
                    if (fmt == 0x1908U) fmt = 0x8058U;
                    glTexStorage2DMultisample(
                        rt_.stack_arg32(s, 0U), static_cast<GLsizei>(rt_.stack_arg32(s, 1U)),
                        fmt, static_cast<GLsizei>(rt_.stack_arg32(s, 3U)),
                        static_cast<GLsizei>(rt_.stack_arg32(s, 4U)),
                        rt_.stack_arg32(s, 5U) != 0U ? GL_TRUE : GL_FALSE);
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glCompressedTexImage2D") {
            return make_void_std(8, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    const GuestAddr data_va = rt_.stack_arg32(s, 7U);
                    glCompressedTexImage2D(
                        rt_.stack_arg32(s, 0U), static_cast<GLint>(rt_.stack_arg32(s, 1U)),
                        rt_.stack_arg32(s, 2U), static_cast<GLsizei>(rt_.stack_arg32(s, 3U)),
                        static_cast<GLsizei>(rt_.stack_arg32(s, 4U)),
                        static_cast<GLint>(rt_.stack_arg32(s, 5U)),
                        static_cast<GLsizei>(rt_.stack_arg32(s, 6U)),
                        data_va != 0U ? arena_.guest_ptr(data_va) : nullptr);
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glGenQueries") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr out = rt_.stack_arg32(s, 1U);
                if (n <= 0 || out == 0U) return;
                std::vector<std::uint32_t> ids(static_cast<std::size_t>(n), 0U);
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glGenQueries(n, ids.data());
                else
#endif
                    for (int i = 0; i < n; ++i) ids[static_cast<std::size_t>(i)] = static_cast<std::uint32_t>(i + 1);
                std::memcpy(arena_.guest_ptr(out), ids.data(), ids.size() * 4U);
            });
        }
        if (name == "glDeleteQueries") {
            return make_void_std(2, [this](CpuState& s) {
                const std::int32_t n = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
                const GuestAddr in = rt_.stack_arg32(s, 1U);
                if (n <= 0 || in == 0U) return;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    std::vector<std::uint32_t> ids(static_cast<std::size_t>(n));
                    std::memcpy(ids.data(), arena_.guest_ptr(in), ids.size() * 4U);
                    glDeleteQueries(n, ids.data());
                }
#endif
            });
        }
        if (name == "glBeginQuery") {
            return make_void_std(2, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glBeginQuery(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glEndQuery") {
            return make_void_std(1, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) glEndQuery(rt_.stack_arg32(s, 0U));
#else
                (void)s;
#endif
            });
        }
        if (name == "glGetQueryObjectuiv") {
            return make_void_std(3, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 2U);
                if (out == 0U) return;
                std::uint32_t val = 1U;
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glGetQueryObjectuiv(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U), &val);
                }
#endif
                arena_.write<std::uint32_t>(out, val);
            });
        }
        if (name == "glStencilOpSeparate") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glStencilOpSeparate(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                        rt_.stack_arg32(s, 2U), rt_.stack_arg32(s, 3U));
                }
#else
                (void)s;
#endif
            });
        }
        if (name == "glStencilFuncSeparate") {
            return make_void_std(4, [this](CpuState& s) {
#if defined(OBS_HAS_GLES32)
                if (gl_.has_real_gles()) {
                    glStencilFuncSeparate(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                          static_cast<GLint>(rt_.stack_arg32(s, 2U)),
                                          rt_.stack_arg32(s, 3U));
                }
#else
                (void)s;
#endif
            });
        }

        return {};
    }

    GuestAddr cached_cstr(const std::string& s) {
        if (const auto it = cstr_cache_.find(s); it != cstr_cache_.end()) return it->second;
        const GuestAddr va = heap_.alloc_cstr(s);
        cstr_cache_[s] = va;
        return va;
    }

    Runtime& rt_;
    GuestArena& arena_;
    GuestHeap& heap_;
    obs::graphics::Gles32Backend& gl_;
    std::unordered_map<std::string, std::uint32_t> proc_cache_;
    std::unordered_map<std::string, GuestAddr> cstr_cache_;
    struct BufferInfo {
        std::size_t size = 0U;
        bool undefined = true;  // allocated without data and not written since
    };

    // Sizes belong to the buffer object bound to `target`, not to the target.
    [[nodiscard]] std::uint32_t buffer_key(std::uint32_t target) const noexcept {
        if (target == 0x8892U) return gl_.bound_array_buffer();
        if (target == 0x8893U) return gl_.bound_element_buffer();
        return 0x80000000U | target;
    }

    std::unordered_map<std::uint32_t, BufferInfo> buffers_;
    std::unordered_map<std::uint32_t, MappedBuffer> mapped_buffers_;
    std::uint32_t next_fake_id_ = 1U;
    std::size_t wgl_create_count_ = 0U;
    std::size_t shaders_translated_ = 0U;
    std::size_t draw_call_count_ = 0U;
};

}  // namespace obs::recomp::shim
