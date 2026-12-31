// Direct OpenGL 3.3 Compatibility -> Native OpenGL ES 3.2 + EGL Backend for OpenBros.
//
// Works on both Android (`ANativeWindow*` window surface) and Linux headless CI (Mesa EGL
// Pbuffer surface) without Mesa Zink or Vulkan translation overhead. When compiled without
// `OBS_HAS_GLES32` (e.g., Windows host header checks), gracefully compiles as a headless no-op.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "obs/graphics/aspect_scaler.h"
#include "obs/graphics/glsl_translator.h"

#if defined(OBS_HAS_GLES32)
#include <EGL/egl.h>
#include <GLES3/gl32.h>
#endif

namespace obs::graphics {

struct TexMeta {
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::uint32_t internal_format = 0x1908U;  // GL_RGBA
    bool picture = false;  // large, and drawn from memory rather than by the GPU
    bool shrunk = false;   // has the smaller copies of `set_far_view`
};

struct AttribSnapshot {
    bool blend = false;
    bool depth_test = false;
    bool scissor_test = false;
    bool stencil_test = false;
    bool cull_face = false;
    std::int32_t blend_src_rgb = 1;
    std::int32_t blend_dst_rgb = 0;
    std::int32_t blend_src_a = 1;
    std::int32_t blend_dst_a = 0;
    std::int32_t depth_func = 0x0201;  // GL_LESS
    std::uint8_t depth_mask = 1;
    std::array<std::uint8_t, 4> color_mask = {1, 1, 1, 1};
    std::array<std::int32_t, 4> viewport = {0, 0, 1920, 1080};
    std::array<std::int32_t, 4> scissor = {0, 0, 1920, 1080};
};

class Gles32Backend {
public:
    Gles32Backend() = default;
    ~Gles32Backend() { shutdown(); }

    Gles32Backend(const Gles32Backend&) = delete;
    Gles32Backend& operator=(const Gles32Backend&) = delete;

    // Initializes EGL + OpenGL ES 3.2 context.
    // Pass `native_window == nullptr` for a headless Pbuffer surface (Linux CI / M3 render tests),
    // or an `ANativeWindow*` on Android for direct SurfaceView presentation.
    bool init(std::uint32_t phys_w, std::uint32_t phys_h, float render_scale = 1.0f,
              void* native_window = nullptr, std::string* error = nullptr) {
        scaler_.configure(phys_w, phys_h, render_scale);
        guest_viewport_ = {0, 0, static_cast<std::int32_t>(scaler_.metrics().logical_width),
                           static_cast<std::int32_t>(scaler_.metrics().logical_height)};
        guest_scissor_ = guest_viewport_;

#if defined(OBS_HAS_GLES32)
        if (ready_) return true;
        display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display_ == EGL_NO_DISPLAY) {
            if (error) *error = "eglGetDisplay failed";
            return false;
        }
        EGLint major = 0, minor = 0;
        if (!eglInitialize(display_, &major, &minor)) {
            if (error) *error = "eglInitialize failed";
            return false;
        }
        if (!eglBindAPI(EGL_OPENGL_ES_API)) {
            if (error) *error = "eglBindAPI(EGL_OPENGL_ES_API) failed";
            return false;
        }

        // On a device also pbuffers: one keeps the context current while the window is away.
        const EGLint surface_bit =
            (native_window != nullptr) ? (EGL_WINDOW_BIT | EGL_PBUFFER_BIT) : EGL_PBUFFER_BIT;
        const EGLint cfg_attribs[] = {
            EGL_SURFACE_TYPE, surface_bit,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, 24,
            EGL_STENCIL_SIZE, 8,
            EGL_NONE,
        };
        EGLConfig cfg = nullptr;
        EGLint num_cfg = 0;
        if (!eglChooseConfig(display_, cfg_attribs, &cfg, 1, &num_cfg) || num_cfg < 1) {
            if (error) *error = "eglChooseConfig failed for GLES3";
            return false;
        }

        config_ = cfg;
        if (native_window != nullptr) {
            surface_ = eglCreateWindowSurface(
                display_, cfg, reinterpret_cast<EGLNativeWindowType>(native_window), nullptr);
        } else {
            const EGLint pb_attribs[] = {
                EGL_WIDTH, static_cast<EGLint>(scaler_.metrics().physical_width),
                EGL_HEIGHT, static_cast<EGLint>(scaler_.metrics().physical_height),
                EGL_NONE,
            };
            surface_ = eglCreatePbufferSurface(display_, cfg, pb_attribs);
        }
        if (surface_ == EGL_NO_SURFACE) {
            if (error) *error = "eglCreate*Surface failed";
            return false;
        }

        // Prefer OpenGL ES 3.2, fall back to 3.0 if a software renderer only advertises 3.0.
        const EGLint ctx_32[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2, EGL_NONE};
        context_ = eglCreateContext(display_, cfg, EGL_NO_CONTEXT, ctx_32);
        if (context_ == EGL_NO_CONTEXT) {
            const EGLint ctx_30[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
            context_ = eglCreateContext(display_, cfg, EGL_NO_CONTEXT, ctx_30);
        }
        if (context_ == EGL_NO_CONTEXT) {
            if (error) *error = "eglCreateContext(GLES 3.x) failed";
            return false;
        }
        if (!eglMakeCurrent(display_, surface_, surface_, context_)) {
            if (error) *error = "eglMakeCurrent failed";
            return false;
        }

        // Vertex array 0 stays the default: it is the only one that may read client memory in GLES.
        glViewport(0, 0, static_cast<GLsizei>(scaler_.metrics().physical_width),
                   static_cast<GLsizei>(scaler_.metrics().physical_height));
        ready_ = true;
        return true;
#else
        (void)native_window;
        (void)error;
        ready_ = true;
        return true;
#endif
    }

    // Moves the context to another window, or to a 1x1 pbuffer for `nullptr` (Android destroys the
    // window whenever the app leaves the screen). Textures and buffers survive. Call on the GL thread.
    bool set_native_window(void* native_window) {
#if defined(OBS_HAS_GLES32)
        if (!ready_ || display_ == EGL_NO_DISPLAY) return false;
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
        if (native_window != nullptr) {
            surface_ = eglCreateWindowSurface(display_, config_,
                                              reinterpret_cast<EGLNativeWindowType>(native_window), nullptr);
        } else {
            const EGLint attribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            surface_ = eglCreatePbufferSurface(display_, config_, attribs);
        }
        return surface_ != EGL_NO_SURFACE && eglMakeCurrent(display_, surface_, surface_, context_) == EGL_TRUE;
#else
        (void)native_window;
        return true;
#endif
    }

    // `glBlitFramebuffer` with the default framebuffer's rectangles scaled to physical pixels.
    void blit_framebuffer(std::array<std::int32_t, 4> src, std::array<std::int32_t, 4> dst, std::uint32_t mask,
                          std::uint32_t filter) {
        auto scale = [this](std::array<std::int32_t, 4>& r) {
            const auto& m = scaler_.metrics();
            for (std::size_t i = 0; i < 4U; ++i) {
                r[i] = static_cast<std::int32_t>(
                    std::lround(static_cast<float>(r[i]) * ((i & 1U) == 0U ? m.scale_x : m.scale_y)));
            }
        };
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        GLint samples = 0;
        glGetIntegerv(GL_SAMPLES, &samples);  // of the draw framebuffer
        if (bound_read_fbo_ != bound_draw_fbo_) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, bound_read_fbo_);
            glGetIntegerv(GL_SAMPLES, &samples);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, bound_draw_fbo_);
        }
        const bool scaled = scaler_.metrics().scale_x != 1.0f || scaler_.metrics().scale_y != 1.0f;
        // Resolving a multisampled buffer must not scale, and depth/stencil allow only GL_NEAREST.
        if (scaled && samples <= 1) {
            if (bound_read_fbo_ == 0U) scale(src);
            if (bound_draw_fbo_ == 0U) scale(dst);
            if ((bound_read_fbo_ == 0U) != (bound_draw_fbo_ == 0U) && mask == GL_COLOR_BUFFER_BIT) filter = GL_LINEAR;
        }
        glBlitFramebuffer(src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3], mask, filter);
#else
        scale(src);
        scale(dst);
        (void)mask;
        (void)filter;
#endif
    }

    void shutdown() noexcept {
#if defined(OBS_HAS_GLES32)
        if (display_ != EGL_NO_DISPLAY) {
            eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (context_ != EGL_NO_CONTEXT) eglDestroyContext(display_, context_);
            if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
            eglTerminate(display_);
            display_ = EGL_NO_DISPLAY;
            surface_ = EGL_NO_SURFACE;
            context_ = EGL_NO_CONTEXT;
        }
#endif
        ready_ = false;
        // Object names and bindings belong to the context that just went away.
        bound_draw_fbo_ = bound_read_fbo_ = bound_vao_ = 0U;
        bound_array_buffer_ = bound_element_buffer_ = active_tex_unit_ = 0U;
        bound_tex_2d_.fill(0U);
        tex_meta_.clear();
        shader_stages_.clear();
        attrib_stack_.clear();
    }

    [[nodiscard]] bool is_ready() const noexcept { return ready_; }
    [[nodiscard]] bool has_real_gles() const noexcept {
#if defined(OBS_HAS_GLES32)
        return ready_ && context_ != EGL_NO_CONTEXT;
#else
        return false;
#endif
    }

    DisplayMetrics resize(std::uint32_t phys_w, std::uint32_t phys_h, float render_scale = 1.0f) {
        const auto m = scaler_.configure(phys_w, phys_h, render_scale);
        if (bound_draw_fbo_ == 0U) {
            apply_viewport(0, 0, static_cast<std::int32_t>(m.logical_width),
                           static_cast<std::int32_t>(m.logical_height));
        }
        return m;
    }

    // The game reads its size once, when it starts: from then on its picture is scaled to the window.
    DisplayMetrics fit_screen(std::uint32_t phys_w, std::uint32_t phys_h) {
        const auto m = scaler_.fit_screen(phys_w, phys_h);
        if (bound_draw_fbo_ == 0U) {
            apply_viewport(0, 0, static_cast<std::int32_t>(m.logical_width),
                           static_cast<std::int32_t>(m.logical_height));
        }
        return m;
    }

    [[nodiscard]] const AspectScaler& scaler() const noexcept { return scaler_; }
    [[nodiscard]] const DisplayMetrics& metrics() const noexcept { return scaler_.metrics(); }

    // When the last frame was handed over. The wait for the screen that follows is no work.
    [[nodiscard]] std::chrono::steady_clock::time_point frame_done() const noexcept { return frame_done_; }

    bool swap_buffers() {
        frame_done_ = std::chrono::steady_clock::now();
#if defined(OBS_HAS_GLES32)
        if (display_ != EGL_NO_DISPLAY && surface_ != EGL_NO_SURFACE) {
            if (eglSwapBuffers(display_, surface_) == EGL_TRUE) return true;
            context_lost_ = context_lost_ || eglGetError() == EGL_CONTEXT_LOST;
            return false;
        }
#endif
        return true;
    }

    // The driver threw everything away that the game had loaded. There is no way to go on.
    [[nodiscard]] bool context_lost() const noexcept { return context_lost_; }

    bool set_swap_interval(std::int32_t interval) {
#if defined(OBS_HAS_GLES32)
        if (display_ != EGL_NO_DISPLAY) {
            return eglSwapInterval(display_, interval) == EGL_TRUE;
        }
#else
        (void)interval;
#endif
        return true;
    }

    // --- Desktop GL 3.3 Compat -> GLES 3.2 helpers ---
    void apply_viewport(std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h) {
        guest_viewport_ = {x, y, w, h};
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        if (bound_draw_fbo_ == 0U) {
            const auto r = scaler_.map_default_fbo_rect(x, y, w, h);
            glViewport(r.x, r.y, r.width, r.height);
        } else {
            glViewport(x, y, w, h);
        }
#endif
    }

    // As the game set them.
    [[nodiscard]] const std::array<std::int32_t, 4>& guest_viewport() const noexcept { return guest_viewport_; }
    [[nodiscard]] const std::array<std::int32_t, 4>& guest_scissor() const noexcept { return guest_scissor_; }

    void apply_scissor(std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h) {
        guest_scissor_ = {x, y, w, h};
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        if (bound_draw_fbo_ == 0U) {
            const auto r = scaler_.map_default_fbo_rect(x, y, w, h);
            glScissor(r.x, r.y, r.width, r.height);
        } else {
            glScissor(x, y, w, h);
        }
#endif
    }

    void set_cap(std::uint32_t cap, bool enable) {
        // Ignore desktop-compat caps that are illegal enums in GLES 3.2.
        switch (cap) {
            case 0x0DE1U:  // GL_TEXTURE_2D
            case 0x0BC0U:  // GL_ALPHA_TEST
            case 0x0B20U:  // GL_LINE_SMOOTH
            case 0x809DU:  // GL_MULTISAMPLE
            case 0x8861U:  // GL_POINT_SPRITE
            case 0x0B50U:  // GL_LIGHTING
            case 0x8642U:  // GL_PROGRAM_POINT_SIZE
                return;
            default:
                break;
        }
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        if (enable) glEnable(cap);
        else glDisable(cap);
#else
        (void)enable;
#endif
    }

    void bind_vertex_array(std::uint32_t vao) {
        bound_vao_ = vao;
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        glBindVertexArray(vao);
#endif
    }

    void bind_buffer(std::uint32_t target, std::uint32_t buffer) {
        if (target == 0x8892U) bound_array_buffer_ = buffer;          // GL_ARRAY_BUFFER
        else if (target == 0x8893U) bound_element_buffer_ = buffer;   // GL_ELEMENT_ARRAY_BUFFER
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        glBindBuffer(target, buffer);
#endif
    }

    [[nodiscard]] std::uint32_t bound_array_buffer() const noexcept { return bound_array_buffer_; }
    [[nodiscard]] std::uint32_t bound_element_buffer() const noexcept { return bound_element_buffer_; }

    void bind_framebuffer(std::uint32_t target, std::uint32_t fbo) {
        if (target == 0x8D40U || target == 0x8CA9U) bound_draw_fbo_ = fbo;  // GL_FRAMEBUFFER / GL_DRAW_FRAMEBUFFER
        if (target == 0x8D40U || target == 0x8CA8U) bound_read_fbo_ = fbo;  // GL_FRAMEBUFFER / GL_READ_FRAMEBUFFER
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        glBindFramebuffer(target, fbo);
#endif
    }

    void bind_texture(std::uint32_t target, std::uint32_t tex) {
        if (target == 0x0DE1U && active_tex_unit_ < bound_tex_2d_.size()) {
            bound_tex_2d_[active_tex_unit_] = tex;
        }
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        glBindTexture(target, tex);
        if (far_view_budget_ > 0 && target == GL_TEXTURE_2D) shrink_bound_texture();
#endif
    }

    // Call once a frame. While the map is drawn much smaller than its pictures are, every pixel of the screen reads
    // a place of a sprite sheet that is far from the last one, and a phone's GPU spends the frame on fetching them:
    // 15 fps with all of the world map in view. The pictures that are drawn then get copies of 1/2 and 1/4 of
    // their size, a few pictures a frame. At its own size a picture looks as before. No smaller copies: the sprites
    // of a sheet lie next to each other and would run into each other.
    void set_far_view(bool on) noexcept { far_view_budget_ = on ? 4 : 0; }

    void active_texture(std::uint32_t unit) {
        if (unit >= 0x84C0U && (unit - 0x84C0U) < bound_tex_2d_.size()) {
            active_tex_unit_ = unit - 0x84C0U;
        }
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        glActiveTexture(unit);
#endif
    }

    // Legalizes desktop internalFormat/format (including GL_BGRA -> GL_RGBA swizzle) and records
    // texture dimensions for `glGetTexLevelParameteriv`.
    void tex_image_2d(std::uint32_t target, std::int32_t level, std::int32_t internal_fmt,
                      std::int32_t width, std::int32_t height, std::int32_t border,
                      std::uint32_t format, std::uint32_t type, const void* pixels) {
        (void)border;
        if (target == 0x0DE1U && level == 0 && active_tex_unit_ < bound_tex_2d_.size()) {
            tex_meta_[bound_tex_2d_[active_tex_unit_]] = {width, height, static_cast<std::uint32_t>(internal_fmt)};
        }
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        if (target == GL_TEXTURE_2D && level == 0) forget_small_copies();
        std::vector<std::uint8_t> scratch;
        GLint gl_int = internal_fmt;
        GLenum gl_fmt = format;
        GLenum gl_type = type;
        const void* upload_ptr = pixels;

        // Legalize desktop pixel types (`GL_UNSIGNED_INT_8_8_8_8_REV` / `GL_UNSIGNED_INT_8_8_8_8`)
        // which are identical to `GL_UNSIGNED_BYTE` on little-endian ARM64/x86-64.
        if (gl_type == 0x8367U /* GL_UNSIGNED_INT_8_8_8_8_REV */ ||
            gl_type == 0x8035U /* GL_UNSIGNED_INT_8_8_8_8 */) {
            gl_type = GL_UNSIGNED_BYTE;
        }

        // Legalize unsized desktop internal formats & BGRA pixel uploads for strict GLES 3.2.
        if (gl_fmt == 0x80E1U /* GL_BGRA */ && gl_type == GL_UNSIGNED_BYTE) {
            gl_fmt = GL_RGBA;
            gl_int = GL_RGBA8;
            if (pixels != nullptr && width > 0 && height > 0) {
                const std::size_t n = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
                scratch.resize(n);
                const auto* src = static_cast<const std::uint8_t*>(pixels);
                for (std::size_t i = 0; i < n; i += 4U) {
                    scratch[i + 0] = src[i + 2];
                    scratch[i + 1] = src[i + 1];
                    scratch[i + 2] = src[i + 0];
                    scratch[i + 3] = src[i + 3];
                }
                upload_ptr = scratch.data();
            }
        } else {
            if (gl_int == GL_RGBA || gl_int == 4 ||
                gl_int == 0x84EE /* GL_COMPRESSED_RGBA */ ||
                gl_int == 0x83F3 /* GL_COMPRESSED_RGBA_S3TC_DXT5_EXT */ ||
                gl_int == 0x83F1 /* GL_COMPRESSED_RGBA_S3TC_DXT1_EXT */) {
                gl_int = GL_RGBA8;
            } else if (gl_int == GL_RGB || gl_int == 3 ||
                       gl_int == 0x84ED /* GL_COMPRESSED_RGB */) {
                gl_int = GL_RGB8;
            } else if (gl_int == 0x190A /* GL_LUMINANCE_ALPHA */) {
                gl_int = (gl_fmt == GL_RGBA) ? GL_RGBA8 : GL_RG8;
            } else if (gl_int == 0x1906 /* GL_ALPHA */) {
                gl_int = GL_R8;
            } else if (gl_int == 0x1909 /* GL_LUMINANCE */) {
                gl_int = GL_R8;
            } else if (gl_int == 0x84F9 /* GL_DEPTH_STENCIL */) {
                gl_int = GL_DEPTH24_STENCIL8;
            } else if (gl_int == 0x1902 /* GL_DEPTH_COMPONENT */) {
                gl_int = GL_DEPTH_COMPONENT24;
            }

            if (gl_fmt == 0x1906 || gl_fmt == 0x1909) gl_fmt = GL_RED;
            else if (gl_fmt == 0x190A) gl_fmt = GL_RG;
            if (gl_int == GL_DEPTH_COMPONENT24 && gl_type != GL_UNSIGNED_INT) gl_type = GL_UNSIGNED_INT;
            if (gl_int == GL_DEPTH24_STENCIL8 && gl_type != GL_UNSIGNED_INT_24_8) gl_type = GL_UNSIGNED_INT_24_8;
            if (gl_int == GL_RGBA8 && gl_fmt == 0x80E1U /* GL_BGRA */) gl_fmt = GL_RGBA;
        }
        const auto empty = pixels == nullptr ? empty_pixels(width, height) : nullptr;
        if (empty != nullptr) upload_ptr = empty.get();
        glTexImage2D(target, level, gl_int, width, height, 0, gl_fmt, gl_type, upload_ptr);
        if (const GLenum err = glGetError(); err != GL_NO_ERROR) {
            std::fprintf(stderr, "[gl] glTexImage2D err=0x%x target=0x%x int=0x%x %dx%d fmt=0x%x type=0x%x\n",
                         err, target, gl_int, width, height, gl_fmt, gl_type);
        } else if (target == GL_TEXTURE_2D && level == 0 && pixels != nullptr && gl_int == GL_RGBA8 &&
                   width >= 256 && height >= 256) {
            if (TexMeta* const meta = bound_meta()) meta->picture = true;
        }
#else
        (void)format; (void)type; (void)pixels;
#endif
    }

    void tex_sub_image_2d(std::uint32_t target, std::int32_t level, std::int32_t xoff, std::int32_t yoff,
                          std::int32_t width, std::int32_t height, std::uint32_t format,
                          std::uint32_t type, const void* pixels) {
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        std::vector<std::uint8_t> scratch;
        GLenum gl_fmt = format;
        GLenum gl_type = type;
        if (gl_type == 0x8367U || gl_type == 0x8035U) gl_type = GL_UNSIGNED_BYTE;
        const void* upload_ptr = pixels;
        if (gl_fmt == 0x80E1U /* GL_BGRA */ && gl_type == GL_UNSIGNED_BYTE) {
            gl_fmt = GL_RGBA;
            if (pixels != nullptr && width > 0 && height > 0) {
                const std::size_t n = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
                scratch.resize(n);
                const auto* src = static_cast<const std::uint8_t*>(pixels);
                for (std::size_t i = 0; i < n; i += 4U) {
                    scratch[i + 0] = src[i + 2];
                    scratch[i + 1] = src[i + 1];
                    scratch[i + 2] = src[i + 0];
                    scratch[i + 3] = src[i + 3];
                }
                upload_ptr = scratch.data();
            }
        } else if (gl_fmt == 0x1906 || gl_fmt == 0x1909) {
            gl_fmt = GL_RED;
        }
        glTexSubImage2D(target, level, xoff, yoff, width, height, gl_fmt, gl_type, upload_ptr);
        if (target == GL_TEXTURE_2D && level == 0) forget_small_copies();
#else
        (void)target; (void)level; (void)xoff; (void)yoff; (void)width; (void)height;
        (void)format; (void)type; (void)pixels;
#endif
    }

    void tex_param_i(std::uint32_t target, std::uint32_t pname, std::int32_t param) {
        if ((pname == 0x2802U /* GL_TEXTURE_WRAP_S */ || pname == 0x2803U /* GL_TEXTURE_WRAP_T */) &&
            (param == 0x2900 /* GL_CLAMP */ || param == 0x812D /* GL_CLAMP_TO_BORDER */)) {
            param = 0x812F;  // GL_CLAMP_TO_EDGE
        }
        if (pname == 0x84FEU /* GL_TEXTURE_MAX_ANISOTROPY_EXT */) return;
#if defined(OBS_HAS_GLES32)
        if (!ready_) return;
        glTexParameteri(target, pname, param);
#else
        (void)target;
#endif
    }

#if defined(OBS_HAS_GLES32)
    struct Free {
        void operator()(void* p) const noexcept { std::free(p); }
    };

    // The game never fills some of the pictures that it draws, among them one over the whole screen. Drivers on a PC
    // give it cleared memory; on some phones it holds what was there before, seen as coloured blocks.
    static std::unique_ptr<void, Free> empty_pixels(std::int32_t width, std::int32_t height) {
        GLint buffer = 0;
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &buffer);
        if (width <= 0 || height <= 0 || buffer != 0) return nullptr;  // with a buffer, null is a place in it
        GLint row = 0;
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
        // Enough for every format and alignment. What the driver does not read takes no memory.
        const std::size_t row_bytes = static_cast<std::size_t>(std::max(width, row)) * 16U + 8U;
        return std::unique_ptr<void, Free>(std::calloc(static_cast<std::size_t>(height), row_bytes));
    }

    TexMeta* bound_meta() {
        if (active_tex_unit_ >= bound_tex_2d_.size()) return nullptr;
        const auto it = tex_meta_.find(bound_tex_2d_[active_tex_unit_]);
        return it == tex_meta_.end() ? nullptr : &it->second;
    }

    void shrink_bound_texture() {
        TexMeta* const meta = bound_meta();
        if (meta == nullptr || !meta->picture || meta->shrunk) return;
        GLint filter = 0;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &filter);
        if (filter != GL_LINEAR) {  // the game makes copies of its own, or wants hard edges
            meta->picture = false;
            return;
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 2);
        while (glGetError() != GL_NO_ERROR) {}
        glGenerateMipmap(GL_TEXTURE_2D);
        --far_view_budget_;
        if (glGetError() != GL_NO_ERROR) {  // no memory for them: the picture alone still draws
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
            meta->picture = false;
            return;
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
        meta->shrunk = true;
    }

    // The bound texture has another picture now: its copies are of the old one.
    void forget_small_copies() {
        GLint levels = 0;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, &levels);
        if (levels != 2) return;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
        if (TexMeta* const meta = bound_meta()) meta->shrunk = false;
    }
#endif

    bool get_tex_level_param_iv(std::uint32_t target, std::int32_t level, std::uint32_t pname,
                                std::int32_t* out) const {
        (void)level;
        if (out == nullptr || target != 0x0DE1U || active_tex_unit_ >= bound_tex_2d_.size()) return false;
        const auto it = tex_meta_.find(bound_tex_2d_[active_tex_unit_]);
        if (it == tex_meta_.end()) {
            *out = 0;
            return false;
        }
        if (pname == 0x1000U /* GL_TEXTURE_WIDTH */) *out = it->second.width;
        else if (pname == 0x1001U /* GL_TEXTURE_HEIGHT */) *out = it->second.height;
        else if (pname == 0x1003U /* GL_TEXTURE_INTERNAL_FORMAT */) *out = static_cast<std::int32_t>(it->second.internal_format);
        else *out = 0;
        return true;
    }

    std::uint32_t create_shader(std::uint32_t type) {
#if defined(OBS_HAS_GLES32)
        if (!ready_) return 0U;
        const GLuint s = glCreateShader(type);
        shader_stages_[s] = (type == GL_FRAGMENT_SHADER) ? ShaderStage::fragment : ShaderStage::vertex;
        return s;
#else
        const std::uint32_t s = next_fake_obj_++;
        shader_stages_[s] = (type == 0x8B30U) ? ShaderStage::fragment : ShaderStage::vertex;
        return s;
#endif
    }

    std::string shader_source_translated(std::uint32_t shader, const std::string& raw_src) {
        const auto it = shader_stages_.find(shader);
        const ShaderStage stage = (it != shader_stages_.end()) ? it->second : ShaderStage::vertex;
        const std::string translated = translate_glsl130_to_es320(raw_src, stage);
#if defined(OBS_HAS_GLES32)
        if (ready_) {
            const char* ptr = translated.c_str();
            const GLint len = static_cast<GLint>(translated.size());
            glShaderSource(shader, 1, &ptr, &len);
        }
#endif
        return translated;
    }

    void push_attrib() {
        AttribSnapshot snap{};
#if defined(OBS_HAS_GLES32)
        if (ready_) {
            snap.blend = glIsEnabled(GL_BLEND) == GL_TRUE;
            snap.depth_test = glIsEnabled(GL_DEPTH_TEST) == GL_TRUE;
            snap.scissor_test = glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE;
            snap.stencil_test = glIsEnabled(GL_STENCIL_TEST) == GL_TRUE;
            snap.cull_face = glIsEnabled(GL_CULL_FACE) == GL_TRUE;
            glGetIntegerv(GL_BLEND_SRC_RGB, &snap.blend_src_rgb);
            glGetIntegerv(GL_BLEND_DST_RGB, &snap.blend_dst_rgb);
            glGetIntegerv(GL_BLEND_SRC_ALPHA, &snap.blend_src_a);
            glGetIntegerv(GL_BLEND_DST_ALPHA, &snap.blend_dst_a);
            glGetIntegerv(GL_DEPTH_FUNC, &snap.depth_func);
            GLboolean dm = GL_TRUE;
            glGetBooleanv(GL_DEPTH_WRITEMASK, &dm);
            snap.depth_mask = dm;
            GLboolean cm[4] = {1, 1, 1, 1};
            glGetBooleanv(GL_COLOR_WRITEMASK, cm);
            for (int i = 0; i < 4; ++i) snap.color_mask[static_cast<std::size_t>(i)] = cm[i];
        }
#endif
        snap.viewport = guest_viewport_;
        snap.scissor = guest_scissor_;
        attrib_stack_.push_back(snap);
    }

    void pop_attrib() {
        if (attrib_stack_.empty()) return;
        const AttribSnapshot snap = attrib_stack_.back();
        attrib_stack_.pop_back();
#if defined(OBS_HAS_GLES32)
        if (ready_) {
            set_cap(GL_BLEND, snap.blend);
            set_cap(GL_DEPTH_TEST, snap.depth_test);
            set_cap(GL_SCISSOR_TEST, snap.scissor_test);
            set_cap(GL_STENCIL_TEST, snap.stencil_test);
            set_cap(GL_CULL_FACE, snap.cull_face);
            glBlendFuncSeparate(static_cast<GLenum>(snap.blend_src_rgb),
                                static_cast<GLenum>(snap.blend_dst_rgb),
                                static_cast<GLenum>(snap.blend_src_a),
                                static_cast<GLenum>(snap.blend_dst_a));
            glDepthFunc(static_cast<GLenum>(snap.depth_func));
            glDepthMask(snap.depth_mask);
            glColorMask(snap.color_mask[0], snap.color_mask[1], snap.color_mask[2], snap.color_mask[3]);
        }
#endif
        apply_viewport(snap.viewport[0], snap.viewport[1], snap.viewport[2], snap.viewport[3]);
        apply_scissor(snap.scissor[0], snap.scissor[1], snap.scissor[2], snap.scissor[3]);
    }

    void enable_client_state(std::uint32_t arr, bool enable) {
        if (arr == 0x8074U /* GL_VERTEX_ARRAY */) {
#if defined(OBS_HAS_GLES32)
            if (ready_) {
                if (enable) glEnableVertexAttribArray(0);
                else glDisableVertexAttribArray(0);
            }
#else
            (void)enable;
#endif
        }
    }

    void vertex_pointer(std::int32_t size, std::uint32_t type, std::int32_t stride, const void* ptr) {
#if defined(OBS_HAS_GLES32)
        if (ready_) {
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, size, type, GL_FALSE, stride, ptr);
        }
#else
        (void)size; (void)type; (void)stride; (void)ptr;
#endif
    }

    void erase_texture_meta(std::uint32_t tex) { tex_meta_.erase(tex); }
    void erase_shader_stage(std::uint32_t shader) { shader_stages_.erase(shader); }

private:
    AspectScaler scaler_;
    bool ready_ = false;
#if defined(OBS_HAS_GLES32)
    EGLConfig config_ = nullptr;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
#endif
    std::uint32_t bound_vao_ = 0U;
    std::uint32_t bound_array_buffer_ = 0U;
    std::uint32_t bound_element_buffer_ = 0U;
    std::uint32_t bound_draw_fbo_ = 0U;
    std::uint32_t bound_read_fbo_ = 0U;
    std::uint32_t active_tex_unit_ = 0U;
    std::array<std::uint32_t, 32> bound_tex_2d_{};
    int far_view_budget_ = 0;
    bool context_lost_ = false;
    std::chrono::steady_clock::time_point frame_done_{};
    std::array<std::int32_t, 4> guest_viewport_ = {0, 0, 1920, 1080};
    std::array<std::int32_t, 4> guest_scissor_ = {0, 0, 1920, 1080};
    std::unordered_map<std::uint32_t, TexMeta> tex_meta_;
    std::unordered_map<std::uint32_t, ShaderStage> shader_stages_;
    std::vector<AttribSnapshot> attrib_stack_;
#if !defined(OBS_HAS_GLES32)
    std::uint32_t next_fake_obj_ = 1U;
#endif
};

}  // namespace obs::graphics
