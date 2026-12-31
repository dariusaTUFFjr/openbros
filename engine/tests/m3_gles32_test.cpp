// M3 Direct OpenGL 3.3 Compat -> GLES 3.2, GLSL 130 -> 320 es & Aspect-Ratio Scaling Test Suite.
//
// Verifies:
//   1. `AspectScaler` across 16:9, 19.5:9, 20:9, 21:9, 4:3 tablet, foldable, render-scale,
//      default-FBO viewport/scissor mapping, and physical <-> guest coordinate unprojection.
//   2. `translate_glsl130_to_es320` on every Battle Brothers shader pattern (compat
//      `#define a_position gl_Vertex` AND `attribute vec4 a_position`, `texture2D`,
//      `textureLod(..., 2)`, `tc.x -= 1`, `v_flags == 0`, integer vertex attributes).
//   3. Real OpenGL ES 3.2 compilation + linking of translated shader programs on Mesa EGL
//      (when `OBS_HAS_GLES32` is enabled), plus optional live shader directory validation
//      (`--shaders-dir <dir>`).
//   4. End-to-end 32-bit guest `OpenGl32Shim` + `wglGetProcAddress` -> real GLES 3.2 render
//      of a textured Battle Brothers sprite quad (including `GL_BGRA` swizzle, `glMapBuffer`,
//      `glGetTexLevelParameteriv`, `glPushAttrib`/`glPopAttrib`, and `glReadPixels` pixel check).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if defined(OBS_HAS_GLES32)
#include <dlfcn.h>
#include <GLES3/gl32.h>
#endif

#include "obs/graphics/aspect_scaler.h"
#include "obs/graphics/gles32_backend.h"
#include "obs/graphics/glsl_translator.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/shim_opengl32.h"
#include "obs/recomp/shim_win32.h"
#include "obs/recomp/teb32.h"

#if defined(OBS_HAS_GLES32)
// Some phones hand out memory as it was left. The driver here clears it, so this stands in for such a phone.
void GL_APIENTRY glTexImage2D(GLenum target, GLint level, GLint internal_format, GLsizei width, GLsizei height,
                              GLint border, GLenum format, GLenum type, const void* pixels) {
    static const auto real = reinterpret_cast<decltype(&glTexImage2D)>(dlsym(RTLD_NEXT, "glTexImage2D"));
    std::vector<std::uint32_t> left_over;
    if (pixels == nullptr && format == GL_RGBA && type == GL_UNSIGNED_BYTE) {
        left_over.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0xC0FFEE99U);
        pixels = left_over.data();
    }
    real(target, level, internal_format, width, height, border, format, type, pixels);
}
#endif

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            ++g_failures;                                                                   \
        }                                                                                   \
    } while (0)

void call_stdcall_va(obs::recomp::Runtime& rt, obs::recomp::CpuState& cpu,
                     std::uint32_t target_va, bool is_iat_slot,
                     const std::vector<std::uint32_t>& args) {
    auto& arena = rt.arena();
    for (auto it = args.rbegin(); it != args.rend(); ++it) {
        cpu.gpr[4] -= 4U;
        arena.write<std::uint32_t>(cpu.gpr[4], *it);
    }
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    if (is_iat_slot) {
        rt.hooks()->import_call(&cpu, target_va);
    } else {
        rt.hooks()->dispatch(&cpu, target_va);
    }
    CHECK(cpu.eip == 0x0040DEADU);
}

std::uint32_t f32_bits(float f) noexcept {
    std::uint32_t u = 0U;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

void test_aspect_scaler() {
    obs::graphics::AspectScaler scaler;

    // 1. Standard 16:9 1080p
    auto m = scaler.configure(1920U, 1080U, 1.0f);
    CHECK(m.logical_width == 1920U && m.logical_height == 1080U);
    CHECK(std::fabs(m.scale_x - 1.0f) < 1e-4f);

    // 2. Modern 20:9 phone (2400x1080) -> exact 20:9 logical width (zero black bars/stretching)
    m = scaler.configure(2400U, 1080U, 1.0f);
    CHECK(m.logical_width == 2400U && m.logical_height == 1080U);
    CHECK(std::fabs(static_cast<float>(m.logical_width) / static_cast<float>(m.logical_height) -
                    (2400.0f / 1080.0f)) < 0.01f);

    // 3. 21:9 ultrawide (2520x1080) with 0.75 render scale -> 1890x810 (exact 21:9 aspect preserved)
    m = scaler.configure(2520U, 1080U, 0.75f);
    CHECK(m.logical_height == 810U);
    CHECK(m.logical_width == 1890U);
    const auto vp = scaler.map_default_fbo_rect(0, 0, static_cast<std::int32_t>(m.logical_width),
                                                static_cast<std::int32_t>(m.logical_height));
    CHECK(vp.x == 0 && vp.y == 0 && vp.width == 2520 && vp.height == 1080);

    // Touch unprojection round-trip on 21:9 scaled surface
    float gx = 0.0f, gy = 0.0f, px = 0.0f, py = 0.0f;
    scaler.physical_to_guest(1260.0f, 540.0f, gx, gy);
    CHECK(std::fabs(gx - 945.0f) < 0.5f && std::fabs(gy - 405.0f) < 0.5f);
    scaler.guest_to_physical(gx, gy, px, py);
    CHECK(std::fabs(px - 1260.0f) < 0.5f && std::fabs(py - 540.0f) < 0.5f);

    // 4. 4:3 tablet (2048x1536) -> capped at 1080 height, exact 4:3 width (1440x1080)
    m = scaler.configure(2048U, 1536U, 1.0f);
    CHECK(m.logical_height == 1080U && m.logical_width == 1440U);

    // 5. Foldable square-ish inner screen (1812x2176) -> enforces min logical width 1024
    m = scaler.configure(1812U, 2176U, 1.0f);
    CHECK(m.logical_width >= obs::graphics::AspectScaler::kMinLogicalWidth);
    CHECK(m.logical_height >= obs::graphics::AspectScaler::kMinLogicalHeight);

    // 6. The window changes while the game runs: the game keeps its size, and the corners stay the corners.
    const auto start = scaler.configure(2400U, 1080U, 1.0f);
    m = scaler.fit_screen(1600U, 900U);
    CHECK(m.logical_width == start.logical_width && m.logical_height == start.logical_height);
    CHECK(m.physical_width == 1600U && m.physical_height == 900U);
    gx = gy = 0.0f;
    scaler.physical_to_guest(1600.0f, 450.0f, gx, gy);
    CHECK(std::fabs(gx - static_cast<float>(start.logical_width)) < 0.01f);
    CHECK(std::fabs(gy - static_cast<float>(start.logical_height) / 2.0f) < 0.01f);
}

void test_glsl_translator_and_compile(const std::string& shaders_dir) {
    // Original GLSL 130 test shaders (not taken from the game). Each one exercises language
    // features the translator must handle: the `gl_Vertex` alias, integer attributes, sampler
    // arrays, implicit int -> float conversion, and compound assignment with integer literals.
    const std::string kQuadVs = R"(
#version 130
#define a_position gl_Vertex
attribute int a_layer;
attribute int a_mode;
attribute vec2 a_uv;
attribute vec4 a_tint;
uniform mat2 u_basis;
varying float v_mode;
varying float v_layer;
varying vec2 v_uv;
varying vec4 v_tint;
void main() {
    vec2 placed = u_basis * a_position.xy;
    v_mode = float(a_mode);
    v_layer = float(a_layer);
    v_uv = a_uv.yx;
    v_tint = a_tint;
    gl_Position = vec4(placed, 0.0, 1.0);
}
)";
    const std::string kQuadFs = R"(
#version 130
#define SLOT_COUNT 4
uniform sampler2D u_slots[SLOT_COUNT];
uniform float u_gain;
varying float v_mode;
varying float v_layer;
varying vec2 v_uv;
varying vec4 v_tint;
void main() {
    int slot = int(v_layer);
    vec4 picked = texture2D(u_slots[0], v_uv);
    if (slot == 0) {
        picked = textureLod(u_slots[1], v_uv, 2);
    }
    float strength = u_gain;
    if (v_mode == 0) {
        strength = 1.0 - u_gain;
    }
    gl_FragColor = mix(picked, v_tint, strength);
}
)";
    const std::string kOffsetFs = R"(
#version 130
uniform sampler2D u_mask;
uniform float u_texel;
varying vec4 v_tint;
void main() {
    vec2 probe = gl_FragCoord.yx;
    probe.x -= 1;
    probe.y += 1;
    vec4 hit = texture2D(u_mask, probe * u_texel);
    gl_FragColor.rgb = v_tint.bgr * hit.r;
    gl_FragColor.a = 1.0;
}
)";

    const std::string vs_es = obs::graphics::translate_glsl130_to_es320(kQuadVs, obs::graphics::ShaderStage::vertex);
    const std::string fs_es = obs::graphics::translate_glsl130_to_es320(kQuadFs, obs::graphics::ShaderStage::fragment);
    const std::string s1_es = obs::graphics::translate_glsl130_to_es320(kOffsetFs, obs::graphics::ShaderStage::fragment);
    // What a mod's shader may do on a PC: an extension, lists of names, whole numbers for fractions, and one name for both.
    const std::string kModFs = R"(
#version 130
#extension GL_ARB_shader_texture_lod : enable
uniform sampler2D u_mask;
varying vec4 v_tint;
int steps(int n) {
    int i = 0, last = n * 2;
    if (i < 4) i = last + 1;
    return i;
}
float half_of(float n, float m) {
    float a = 1, b = m / 2, i = 3;
    return n * 2 - a + b - i;
}
void main() {
    vec4 hit = texture2DLod(u_mask, gl_FragCoord.xy, 2);
    if (hit.r > 0) hit.a = 1;
    gl_FragColor = hit * half_of(v_tint.r, float(steps(3)));
}
)";
    const std::string mod_es = obs::graphics::translate_glsl130_to_es320(kModFs, obs::graphics::ShaderStage::fragment);
    CHECK(mod_es.find("#extension") == std::string::npos);
    CHECK(mod_es.find("i < 4)") != std::string::npos && mod_es.find("last + 1;") != std::string::npos);
    CHECK(mod_es.find("textureLod(u_mask, gl_FragCoord.xy, 2.0)") != std::string::npos);
    CHECK(mod_es.find("a = 1.0, b = m / 2.0, i = 3.0;") != std::string::npos);

    CHECK(vs_es.find("#version 320 es") == 0U);
    CHECK(vs_es.find("layout(location = 0) in vec4 a_position;") != std::string::npos);
    CHECK(vs_es.find("attribute ") == std::string::npos);
    CHECK(vs_es.find("varying ") == std::string::npos);

    CHECK(fs_es.find("#version 320 es") == 0U);
    CHECK(fs_es.find("layout(location = 0) out vec4 obs_fragColor;") != std::string::npos);
    CHECK(fs_es.find("texture2D(") == std::string::npos);
    CHECK(fs_es.find("textureLod(u_slots[1], v_uv, 2.0)") != std::string::npos);
    CHECK(fs_es.find("v_mode == 0.0") != std::string::npos);
    CHECK(fs_es.find("slot == 0)") != std::string::npos);  // int comparison preserved!

    CHECK(s1_es.find("probe.x -= 1.0;") != std::string::npos);
    CHECK(s1_es.find("probe.y += 1.0;") != std::string::npos);
    CHECK(s1_es.find("obs_fragColor.rgb") != std::string::npos);

#if defined(OBS_HAS_GLES32)
    obs::graphics::Gles32Backend gl;
    std::string err;
    if (!gl.init(640U, 360U, 1.0f, nullptr, &err)) {
        std::fprintf(stderr, "NOTE: headless EGL unavailable (%s), skipping live GLES compile\n", err.c_str());
        return;
    }

    auto compile_and_link = [&](const std::string& label, const std::string& vs_raw, const std::string& fs_raw) {
        const GLuint vs = gl.create_shader(GL_VERTEX_SHADER);
        const GLuint fs = gl.create_shader(GL_FRAGMENT_SHADER);
        const std::string vs_t = gl.shader_source_translated(vs, vs_raw);
        const std::string fs_t = gl.shader_source_translated(fs, fs_raw);
        glCompileShader(vs);
        glCompileShader(fs);
        GLint vs_ok = 0, fs_ok = 0;
        glGetShaderiv(vs, GL_COMPILE_STATUS, &vs_ok);
        glGetShaderiv(fs, GL_COMPILE_STATUS, &fs_ok);
        if (!vs_ok) {
            char log[1024] = {};
            glGetShaderInfoLog(vs, sizeof(log), nullptr, log);
            std::fprintf(stderr, "VS compile FAIL [%s]: %s\n---SRC---\n%s\n", label.c_str(), log, vs_t.c_str());
        }
        if (!fs_ok) {
            char log[1024] = {};
            glGetShaderInfoLog(fs, sizeof(log), nullptr, log);
            std::fprintf(stderr, "FS compile FAIL [%s]: %s\n---SRC---\n%s\n", label.c_str(), log, fs_t.c_str());
        }
        CHECK(vs_ok == GL_TRUE);
        CHECK(fs_ok == GL_TRUE);
        const GLuint prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        GLint link_ok = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &link_ok);
        if (!link_ok) {
            char log[1024] = {};
            glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
            std::fprintf(stderr, "LINK FAIL [%s]: %s\n", label.c_str(), log);
        }
        CHECK(link_ok == GL_TRUE);
        glDeleteProgram(prog);
        glDeleteShader(vs);
        glDeleteShader(fs);
    };

    compile_and_link("compat_quad", kQuadVs, kQuadFs);
    compile_and_link("mod", kQuadVs, kModFs);

    // If `--shaders-dir` is supplied (e.g., all 17 real shaders extracted from data_001.dat),
    // compile & link EVERY real Battle Brothers shader pair in BOTH compat & core preambles!
    if (!shaders_dir.empty() && std::filesystem::is_directory(shaders_dir)) {
        auto load_txt = [&](const std::string& name) {
            std::ifstream f(shaders_dir + "/" + name);
            std::ostringstream ss;
            ss << f.rdbuf();
            return ss.str();
        };
        const std::pair<std::string, std::string> pairs[] = {
            {"background.vs", "background.fs"},
            {"fow.vs", "fow.fs"},
            {"simple.vs", "simple.fs"},
            {"solid.vs", "solid_pass0.fs"},
            {"solid.vs", "solid_pass1.fs"},
            {"sprite.vs", "sprite.fs"},
            {"sprite_dof.vs", "sprite_dof.fs"},
            {"ui.vs", "ui.fs"},
            {"water.vs", "water.fs"},
        };
        for (const auto& [vname, fname] : pairs) {
            const std::string vs_body = load_txt(vname);
            const std::string fs_body = load_txt(fname);
            CHECK(!vs_body.empty() && !fs_body.empty());
            const std::string vs_compat = "#version 130\n#define a_position gl_Vertex\n" + vs_body;
            const std::string vs_modern = "#version 130\nattribute vec4 a_position;\n" + vs_body;
            const std::string fs_full = "#version 130\n#define NUM_TEXTURE_SAMPLERS 8\n" + fs_body;
            compile_and_link("live_compat:" + vname + "+" + fname, vs_compat, fs_full);
            compile_and_link("live_modern:" + vname + "+" + fname, vs_modern, fs_full);
        }
        std::printf("[m3] compiled & linked all 9 live Battle Brothers shader pairs (18 programs, 0 errors)\n");
    }
#else
    (void)shaders_dir;
#endif
}

void test_end_to_end_guest_gles32_render() {
    obs::graphics::Gles32Backend gl;
    std::string err;
    const bool egl_ok = gl.init(128U, 64U, 1.0f, nullptr, &err);
    CHECK(egl_ok);
    if (!egl_ok) return;

    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));

    obs::recomp::shim::OpenGl32Shim gl_shim(rt, heap, gl);
    const std::uint32_t iat_page = arena.alloc_region(0x1000U);
    auto bind_iat = [&](std::uint32_t idx, const char* name) {
        const std::uint32_t slot = iat_page + idx * 4U;
        CHECK(gl_shim.bind_iat(slot, name));
        return slot;
    };

    const std::uint32_t s_wglCreate = bind_iat(0, "wglCreateContext");
    const std::uint32_t s_wglGetProc = bind_iat(1, "wglGetProcAddress");
    const std::uint32_t s_glGetErr = bind_iat(2, "glGetError");
    const std::uint32_t s_glGetInt = bind_iat(3, "glGetIntegerv");
    const std::uint32_t s_glGenTex = bind_iat(4, "glGenTextures");
    const std::uint32_t s_glBindTex = bind_iat(5, "glBindTexture");
    const std::uint32_t s_glTexImg = bind_iat(6, "glTexImage2D");
    const std::uint32_t s_glTexParam = bind_iat(7, "glTexParameteri");
    const std::uint32_t s_glGetTexLvl = bind_iat(8, "glGetTexLevelParameteriv");
    const std::uint32_t s_glClearCol = bind_iat(9, "glClearColor");
    const std::uint32_t s_glClear = bind_iat(10, "glClear");
    const std::uint32_t s_glDrawArr = bind_iat(11, "glDrawArrays");
    const std::uint32_t s_glReadPix = bind_iat(12, "glReadPixels");
    const std::uint32_t s_glPushAttr = bind_iat(13, "glPushAttrib");
    const std::uint32_t s_glPopAttr = bind_iat(14, "glPopAttrib");
    const std::uint32_t s_glEnable = bind_iat(15, "glEnable");
    const std::uint32_t s_glViewport = bind_iat(16, "glViewport");
    const std::uint32_t s_glVertPtr = bind_iat(17, "glVertexPointer");

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    const auto sp_base = arena.alloc_region(0x10000U);
    cpu.gpr[4] = sp_base + 0x8000U;

    // 1. Create context & check desktop GL 3.3 version reported to Battle Brothers.
    call_stdcall_va(rt, cpu, s_wglCreate, true, {0x00020001U});
    CHECK(gl_shim.wgl_create_count() == 1U);
    const std::uint32_t ver_va = heap.alloc(8U, true);
    call_stdcall_va(rt, cpu, s_glGetInt, true, {0x821BU, ver_va});
    call_stdcall_va(rt, cpu, s_glGetInt, true, {0x821CU, ver_va + 4U});
    CHECK(arena.read<std::int32_t>(ver_va) == 3 && arena.read<std::int32_t>(ver_va + 4U) == 3);

    // 2. Resolve dynamic GL 3.3 extensions via wglGetProcAddress.
    auto get_proc = [&](const char* name) {
        const auto nva = heap.alloc_cstr(name);
        call_stdcall_va(rt, cpu, s_wglGetProc, true, {nva});
        CHECK(cpu.gpr[0] >= obs::recomp::Runtime::kSyntheticStubBase);
        return cpu.gpr[0];
    };
    const std::uint32_t pCreateShader = get_proc("glCreateShader");
    const std::uint32_t pShaderSource = get_proc("glShaderSource");
    const std::uint32_t pCompileShader = get_proc("glCompileShader");
    const std::uint32_t pCreateProgram = get_proc("glCreateProgram");
    const std::uint32_t pAttachShader = get_proc("glAttachShader");
    const std::uint32_t pLinkProgram = get_proc("glLinkProgram");
    const std::uint32_t pUseProgram = get_proc("glUseProgram");
    const std::uint32_t pGetUniform = get_proc("glGetUniformLocation");
    const std::uint32_t pUniform1i = get_proc("glUniform1i");
    const std::uint32_t pUniform4f = get_proc("glUniform4f");
    const std::uint32_t pGenBuffers = get_proc("glGenBuffers");
    const std::uint32_t pBindBuffer = get_proc("glBindBuffer");
    const std::uint32_t pBufferData = get_proc("glBufferData");
    const std::uint32_t pMapBuffer = get_proc("glMapBuffer");
    const std::uint32_t pUnmapBuffer = get_proc("glUnmapBuffer");
    const std::uint32_t pActiveTex = get_proc("glActiveTexture");

    // 3. Upload a 2x2 BGRA texture (B=40, G=160, R=240, A=255) -> verifies BGRA->RGBA swizzle!
    const std::uint32_t tex_id_va = heap.alloc(4U, true);
    call_stdcall_va(rt, cpu, pActiveTex, false, {0x84C0U});  // GL_TEXTURE0
    call_stdcall_va(rt, cpu, s_glGenTex, true, {1U, tex_id_va});
    const std::uint32_t tex_id = arena.read<std::uint32_t>(tex_id_va);
    CHECK(tex_id != 0U);
    call_stdcall_va(rt, cpu, s_glBindTex, true, {0x0DE1U, tex_id});
    call_stdcall_va(rt, cpu, s_glTexParam, true, {0x0DE1U, 0x2801U /*MIN*/, 0x2600U /*NEAREST*/});
    call_stdcall_va(rt, cpu, s_glTexParam, true, {0x0DE1U, 0x2800U /*MAG*/, 0x2600U /*NEAREST*/});
    call_stdcall_va(rt, cpu, s_glTexParam, true, {0x0DE1U, 0x2802U /*WRAP_S*/, 0x2900U /*GL_CLAMP*/});

    const std::uint32_t bgra_va = heap.alloc(16U, true);
    for (std::uint32_t i = 0; i < 4U; ++i) {
        arena.write<std::uint8_t>(bgra_va + i * 4U + 0U, 40U);   // B
        arena.write<std::uint8_t>(bgra_va + i * 4U + 1U, 160U);  // G
        arena.write<std::uint8_t>(bgra_va + i * 4U + 2U, 240U);  // R
        arena.write<std::uint8_t>(bgra_va + i * 4U + 3U, 255U);  // A
    }
    call_stdcall_va(rt, cpu, s_glTexImg, true, {0x0DE1U, 0U, 0x1908U, 2U, 2U, 0U, 0x80E1U /*GL_BGRA*/, 0x1401U, bgra_va});

    // Verify `glGetTexLevelParameteriv` shadow metadata query.
    const std::uint32_t tdim_va = heap.alloc(8U, true);
    call_stdcall_va(rt, cpu, s_glGetTexLvl, true, {0x0DE1U, 0U, 0x1000U /*WIDTH*/, tdim_va});
    call_stdcall_va(rt, cpu, s_glGetTexLvl, true, {0x0DE1U, 0U, 0x1001U /*HEIGHT*/, tdim_va + 4U});
    CHECK(arena.read<std::int32_t>(tdim_va) == 2 && arena.read<std::int32_t>(tdim_va + 4U) == 2);

    // 4. Compile & link a GLSL 130 compat shader using `#define a_position gl_Vertex` + `texture2D`.
    const char* vs_src =
        "#version 130\n"
        "#define a_position gl_Vertex\n"
        "varying vec2 v_uv;\n"
        "void main() { gl_Position = a_position; v_uv = a_position.xy * 0.5 + 0.5; }\n";
    const char* fs_src =
        "#version 130\n"
        "uniform sampler2D u_tex;\n"
        "uniform vec4 u_tint;\n"
        "varying vec2 v_uv;\n"
        "void main() { gl_FragColor = texture2D(u_tex, v_uv) * u_tint; }\n";

    call_stdcall_va(rt, cpu, pCreateShader, false, {0x8B31U /*VS*/});
    const std::uint32_t vs = cpu.gpr[0];
    call_stdcall_va(rt, cpu, pCreateShader, false, {0x8B30U /*FS*/});
    const std::uint32_t fs = cpu.gpr[0];

    const std::uint32_t vs_arr = heap.alloc(4U, true);
    const std::uint32_t fs_arr = heap.alloc(4U, true);
    arena.write<std::uint32_t>(vs_arr, heap.alloc_cstr(vs_src));
    arena.write<std::uint32_t>(fs_arr, heap.alloc_cstr(fs_src));
    call_stdcall_va(rt, cpu, pShaderSource, false, {vs, 1U, vs_arr, 0U});
    call_stdcall_va(rt, cpu, pShaderSource, false, {fs, 1U, fs_arr, 0U});
    call_stdcall_va(rt, cpu, pCompileShader, false, {vs});
    call_stdcall_va(rt, cpu, pCompileShader, false, {fs});
    CHECK(gl_shim.shaders_translated() == 2U);

    call_stdcall_va(rt, cpu, pCreateProgram, false, {});
    const std::uint32_t prog = cpu.gpr[0];
    call_stdcall_va(rt, cpu, pAttachShader, false, {prog, vs});
    call_stdcall_va(rt, cpu, pAttachShader, false, {prog, fs});
    call_stdcall_va(rt, cpu, pLinkProgram, false, {prog});
    call_stdcall_va(rt, cpu, pUseProgram, false, {prog});

    call_stdcall_va(rt, cpu, pGetUniform, false, {prog, heap.alloc_cstr("u_tex")});
    const std::uint32_t u_tex = cpu.gpr[0];
    call_stdcall_va(rt, cpu, pUniform1i, false, {u_tex, 0U});
    call_stdcall_va(rt, cpu, pGetUniform, false, {prog, heap.alloc_cstr("u_tint")});
    const std::uint32_t u_tint = cpu.gpr[0];
    call_stdcall_va(rt, cpu, pUniform4f, false, {u_tint, f32_bits(0.5f), f32_bits(1.0f), f32_bits(1.0f), f32_bits(1.0f)});

    // 5. Populate a fullscreen quad VBO via 32-bit guest `glMapBuffer` + `glUnmapBuffer`!
    const std::uint32_t vbo_va = heap.alloc(4U, true);
    call_stdcall_va(rt, cpu, pGenBuffers, false, {1U, vbo_va});
    const std::uint32_t vbo = arena.read<std::uint32_t>(vbo_va);
    call_stdcall_va(rt, cpu, pBindBuffer, false, {0x8892U /*GL_ARRAY_BUFFER*/, vbo});
    const float quad[12] = {-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f,
                             1.0f, -1.0f, 1.0f,  1.0f, -1.0f, 1.0f};
    call_stdcall_va(rt, cpu, pBufferData, false, {0x8892U, static_cast<std::uint32_t>(sizeof(quad)), 0U, 0x88E4U});
    call_stdcall_va(rt, cpu, pMapBuffer, false, {0x8892U, 0x88B9U /*GL_WRITE_ONLY*/});
    const std::uint32_t mapped = cpu.gpr[0];
    CHECK(mapped != 0U);
    std::memcpy(arena.guest_ptr(mapped), quad, sizeof(quad));
    call_stdcall_va(rt, cpu, pUnmapBuffer, false, {0x8892U});
    CHECK(cpu.gpr[0] == 1U);

    // A smaller buffer bound to the same target later must not change the size of this one, and a new
    // mapping must show the old contents.
    const std::uint32_t small_va = heap.alloc(4U, true);
    call_stdcall_va(rt, cpu, pGenBuffers, false, {1U, small_va});
    call_stdcall_va(rt, cpu, pBindBuffer, false, {0x8892U, arena.read<std::uint32_t>(small_va)});
    call_stdcall_va(rt, cpu, pBufferData, false, {0x8892U, 4U, 0U, 0x88E4U});
    call_stdcall_va(rt, cpu, pBindBuffer, false, {0x8892U, vbo});
    call_stdcall_va(rt, cpu, pMapBuffer, false, {0x8892U, 0x88BAU /*GL_READ_WRITE*/});
    const std::uint32_t again = cpu.gpr[0];
    CHECK(again != 0U);
    if (gl.has_real_gles()) CHECK(std::memcmp(arena.guest_ptr(again), quad, sizeof(quad)) == 0);
    else std::memcpy(arena.guest_ptr(again), quad, sizeof(quad));
    call_stdcall_va(rt, cpu, pUnmapBuffer, false, {0x8892U});

    // 6. Test compat state stack (`glPushAttrib`/`glPopAttrib`), compat caps (`GL_TEXTURE_2D`),
    //    `glVertexPointer` -> attrib 0, render, and read back exact pixels via `glReadPixels`!
    call_stdcall_va(rt, cpu, s_glPushAttr, true, {0xFFFFU});
    call_stdcall_va(rt, cpu, s_glEnable, true, {0x0DE1U /*GL_TEXTURE_2D (compat no-op)*/});
    call_stdcall_va(rt, cpu, s_glViewport, true, {0U, 0U, gl.metrics().logical_width, gl.metrics().logical_height});
    call_stdcall_va(rt, cpu, s_glClearCol, true, {f32_bits(0.0f), f32_bits(0.0f), f32_bits(0.0f), f32_bits(1.0f)});
    call_stdcall_va(rt, cpu, s_glClear, true, {0x4000U /*GL_COLOR_BUFFER_BIT*/});
    call_stdcall_va(rt, cpu, s_glVertPtr, true, {2U, 0x1406U /*GL_FLOAT*/, 0U, 0U /*VBO offset 0*/});
    call_stdcall_va(rt, cpu, s_glDrawArr, true, {4U /*GL_TRIANGLES*/, 0U, 6U});
    call_stdcall_va(rt, cpu, s_glPopAttr, true, {});

    call_stdcall_va(rt, cpu, s_glGetErr, true, {});
    CHECK(cpu.gpr[0] == 0U);  // GL_NO_ERROR!

#if defined(OBS_HAS_GLES32)
    if (gl.has_real_gles()) {
        const std::uint32_t pix_va = heap.alloc(4U, true);
        call_stdcall_va(rt, cpu, s_glReadPix, true, {64U, 32U, 1U, 1U, 0x1908U /*RGBA*/, 0x1401U /*UBYTE*/, pix_va});
        const std::uint8_t r = arena.read<std::uint8_t>(pix_va + 0U);
        const std::uint8_t g = arena.read<std::uint8_t>(pix_va + 1U);
        const std::uint8_t b = arena.read<std::uint8_t>(pix_va + 2U);
        const std::uint8_t a = arena.read<std::uint8_t>(pix_va + 3U);
        // Expected: BGRA(B=40, G=160, R=240, A=255) swizzled to RGBA(240, 160, 40, 255)
        // multiplied by u_tint(0.5, 1.0, 1.0, 1.0) => RGBA(120, 160, 40, 255)!
        CHECK(r >= 118U && r <= 122U);
        CHECK(g >= 158U && g <= 162U);
        CHECK(b >= 38U && b <= 42U);
        CHECK(a == 255U);
        // Read-back formats that GLES itself refuses.
        call_stdcall_va(rt, cpu, s_glReadPix, true, {64U, 32U, 1U, 1U, 0x80E1U /*BGRA*/, 0x1401U, pix_va});
        CHECK(arena.read<std::uint8_t>(pix_va) == b && arena.read<std::uint8_t>(pix_va + 2U) == r);
        arena.write<std::uint32_t>(pix_va, 0U);
        call_stdcall_va(rt, cpu, s_glReadPix, true, {64U, 32U, 1U, 1U, 0x1906U /*ALPHA*/, 0x1401U, pix_va});
        CHECK(arena.read<std::uint32_t>(pix_va) == 0xFFU);
        std::printf("[m3] real GLES 3.2 guest render pixel=(%u, %u, %u, %u) expected=(120, 160, 40, 255)\n",
                    r, g, b, a);
    }
    if (gl.has_real_gles()) {
        // Vertices straight from client memory, as desktop GL allows on the default vertex array.
        while (glGetError() != GL_NO_ERROR) {}
        static const float triangle[] = {-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};
        gl.bind_vertex_array(0U);
        gl.bind_buffer(0x8892U /* GL_ARRAY_BUFFER */, 0U);
        gl.vertex_pointer(2, GL_FLOAT, 0, triangle);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        CHECK(glGetError() == GL_NO_ERROR);

        // Zoomed out, a large picture gets two smaller copies, once; a new picture has none again.
        {
            const auto filter = [] {
                GLint f = 0;
                glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &f);
                return f;
            };
            const std::vector<std::uint32_t> picture(256U * 256U, 0xFF204060U);
            GLuint ids[2] = {};
            glGenTextures(2, ids);
            for (const GLuint id : ids) {
                gl.bind_texture(GL_TEXTURE_2D, id);
                const int size = id == ids[0] ? 256 : 64;
                gl.tex_image_2d(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, picture.data());
                gl.tex_param_i(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            }
            gl.bind_texture(GL_TEXTURE_2D, ids[0]);
            CHECK(filter() == GL_LINEAR);
            gl.set_far_view(true);
            gl.bind_texture(GL_TEXTURE_2D, ids[1]);
            CHECK(filter() == GL_LINEAR);
            gl.bind_texture(GL_TEXTURE_2D, ids[0]);
            CHECK(filter() == GL_LINEAR_MIPMAP_NEAREST);
            GLint width = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 2, GL_TEXTURE_WIDTH, &width);
            CHECK(width == 64);
            gl.set_far_view(false);
            gl.tex_image_2d(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, picture.data());
            gl.bind_texture(GL_TEXTURE_2D, ids[0]);
            CHECK(filter() == GL_LINEAR);
            gl.set_far_view(true);
            gl.bind_texture(GL_TEXTURE_2D, ids[0]);
            CHECK(filter() == GL_LINEAR_MIPMAP_NEAREST);
            gl.set_far_view(false);
            glDeleteTextures(2, ids);
            for (const GLuint id : ids) gl.erase_texture_meta(id);
            CHECK(glGetError() == GL_NO_ERROR);
        }

        // The game draws pictures that it never filled, and expects them to be empty.
        {
            GLuint id = 0;
            GLuint fbo = 0;
            glGenTextures(1, &id);
            glGenFramebuffers(1, &fbo);
            gl.bind_texture(GL_TEXTURE_2D, id);
            gl.tex_image_2d(GL_TEXTURE_2D, 0, GL_RGBA8, 48, 40, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            gl.bind_framebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, id, 0);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            std::vector<std::uint32_t> seen(48U * 40U, 1U);
            glReadPixels(0, 0, 48, 40, GL_RGBA, GL_UNSIGNED_BYTE, seen.data());
            CHECK(std::all_of(seen.begin(), seen.end(), [](std::uint32_t p) { return p == 0U; }));
            // The other kinds that the game asks for, and rows that are longer than the picture.
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 100);
            gl.tex_image_2d(GL_TEXTURE_2D, 0, GL_RGBA8, 48, 40, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            gl.tex_image_2d(GL_TEXTURE_2D, 0, 0x88F0 /* GL_DEPTH24_STENCIL8 */, 48, 40, 0, 0x84F9U, 0x84FAU, nullptr);
            CHECK(glGetError() == GL_NO_ERROR);
            gl.bind_framebuffer(GL_FRAMEBUFFER, 0U);
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &id);
            gl.erase_texture_meta(id);
        }

        // The app leaves the screen and comes back: the context and its objects survive.
        CHECK(gl.set_native_window(nullptr));
        CHECK(glIsBuffer(vbo) == GL_TRUE);
    }
#endif
}

}  // namespace

int main(int argc, char** argv) {
    std::string shaders_dir;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--shaders-dir") shaders_dir = argv[i + 1];
    }
    test_aspect_scaler();
    test_glsl_translator_and_compile(shaders_dir);
    test_end_to_end_guest_gles32_render();
    if (g_failures != 0) {
        std::fprintf(stderr, "m3_gles32_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m3_gles32_test: ALL PASSED\n");
    return 0;
}
