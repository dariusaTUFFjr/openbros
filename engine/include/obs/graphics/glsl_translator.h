// Desktop GLSL 1.10-1.50 (`#version 130`) -> OpenGL ES 3.20 (`#version 320 es`) shader translator.
//
// Tailored and verified against all 17 Battle Brothers shaders (`data_001.dat/shaders/*`) as well
// as common mod shaders:
//   - Rewrites `#version 130` (or injects if omitted) -> `#version 320 es` + highp precision.
//   - Handles Battle Brothers' `#define a_position gl_Vertex` compat preamble by declaring
//     `layout(location = 0) in vec4 a_position;` (paired with `glVertexPointer` -> attrib 0).
//   - Converts `attribute` -> `in` (vertex), `varying` -> `out` (VS) / `in` (FS).
//   - Converts `gl_FragColor` -> `layout(location = 0) out vec4 obs_fragColor;`.
//   - Converts `texture2D` / `textureCube` -> `texture` and `texture2DLod` -> `textureLod`.
//   - Legalizes desktop GLSL implicit `int -> float` conversions rejected by GLSL ES 3.20:
//       * `textureLod(sampler, uv, 2)` -> `textureLod(sampler, uv, 2.0)`
//       * `tc.x -= 1;` / `tc.y += 1;`  -> `tc.x -= 1.0;` / `tc.y += 1.0;`
//       * `v_flags == 0` (float var)   -> `v_flags == 0.0`

#pragma once

#include <cctype>
#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

namespace obs::graphics {

enum class ShaderStage { vertex, fragment };

namespace detail {

enum class TokKind { ident, number, op, punct, directive, comment, space, newline };

struct Tok {
    TokKind kind = TokKind::space;
    std::string text;
};

inline bool is_ident_start(char c) noexcept {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
inline bool is_ident_char(char c) noexcept {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

inline std::vector<Tok> tokenize_glsl(const std::string& src) {
    std::vector<Tok> out;
    const std::size_t n = src.size();
    std::size_t i = 0;
    bool line_start = true;
    while (i < n) {
        const char c = src[i];
        if (c == '\r') {
            ++i;
            continue;
        }
        if (c == '\n') {
            out.push_back({TokKind::newline, "\n"});
            ++i;
            line_start = true;
            continue;
        }
        if (c == ' ' || c == '\t') {
            const std::size_t s = i;
            while (i < n && (src[i] == ' ' || src[i] == '\t')) ++i;
            out.push_back({TokKind::space, src.substr(s, i - s)});
            continue;
        }
        if (c == '/' && i + 1U < n && src[i + 1U] == '/') {
            const std::size_t s = i;
            while (i < n && src[i] != '\n' && src[i] != '\r') ++i;
            out.push_back({TokKind::comment, src.substr(s, i - s)});
            line_start = false;
            continue;
        }
        if (c == '/' && i + 1U < n && src[i + 1U] == '*') {
            const std::size_t s = i;
            i += 2U;
            while (i + 1U < n && !(src[i] == '*' && src[i + 1U] == '/')) ++i;
            if (i + 1U < n) i += 2U;
            out.push_back({TokKind::comment, src.substr(s, i - s)});
            line_start = false;
            continue;
        }
        if (line_start && c == '#') {
            const std::size_t s = i;
            while (i < n && src[i] != '\n' && src[i] != '\r') ++i;
            out.push_back({TokKind::directive, src.substr(s, i - s)});
            line_start = false;
            continue;
        }
        line_start = false;
        if (is_ident_start(c)) {
            const std::size_t s = i;
            while (i < n && is_ident_char(src[i])) ++i;
            out.push_back({TokKind::ident, src.substr(s, i - s)});
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && i + 1U < n && std::isdigit(static_cast<unsigned char>(src[i + 1U])))) {
            const std::size_t s = i;
            if (c == '0' && i + 1U < n && (src[i + 1U] == 'x' || src[i + 1U] == 'X')) {
                i += 2U;
                while (i < n && std::isxdigit(static_cast<unsigned char>(src[i]))) ++i;
            } else {
                while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                if (i < n && src[i] == '.') {
                    ++i;
                    while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                }
                if (i < n && (src[i] == 'e' || src[i] == 'E')) {
                    ++i;
                    if (i < n && (src[i] == '+' || src[i] == '-')) ++i;
                    while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                }
                if (i < n && (src[i] == 'f' || src[i] == 'F' || src[i] == 'u' || src[i] == 'U')) ++i;
            }
            out.push_back({TokKind::number, src.substr(s, i - s)});
            continue;
        }
        // Two-character operators.
        if (i + 1U < n) {
            const char c2 = src[i + 1U];
            if ((c == '+' || c == '-' || c == '*' || c == '/' || c == '=' || c == '!' || c == '<' || c == '>') &&
                c2 == '=') {
                out.push_back({TokKind::op, src.substr(i, 2U)});
                i += 2U;
                continue;
            }
            if ((c == '&' && c2 == '&') || (c == '|' && c2 == '|') ||
                (c == '+' && c2 == '+') || (c == '-' && c2 == '-')) {
                out.push_back({TokKind::op, src.substr(i, 2U)});
                i += 2U;
                continue;
            }
        }
        if (c == '+' || c == '-' || c == '*' || c == '/' || c == '=' || c == '<' || c == '>' || c == '!') {
            out.push_back({TokKind::op, std::string(1U, c)});
        } else {
            out.push_back({TokKind::punct, std::string(1U, c)});
        }
        ++i;
    }
    return out;
}

inline bool is_pure_decimal_int(const std::string& num) {
    if (num.empty()) return false;
    for (char c : num) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

inline std::size_t next_sig(const std::vector<Tok>& toks, std::size_t from) {
    while (from < toks.size() &&
           (toks[from].kind == TokKind::space || toks[from].kind == TokKind::newline ||
            toks[from].kind == TokKind::comment)) {
        ++from;
    }
    return from;
}

inline std::size_t prev_sig(const std::vector<Tok>& toks, std::size_t from) {
    while (from > 0U) {
        --from;
        if (toks[from].kind != TokKind::space && toks[from].kind != TokKind::newline &&
            toks[from].kind != TokKind::comment) {
            return from;
        }
    }
    return toks.size();  // sentinel: none
}

inline bool is_float_type_kw(const std::string& t) {
    return t == "float" || t == "vec2" || t == "vec3" || t == "vec4" ||
           t == "mat2" || t == "mat3" || t == "mat4";
}

}  // namespace detail

// Translates desktop GLSL 1.10-1.50 source into valid OpenGL ES 3.20 (`#version 320 es`).
[[nodiscard]] inline std::string translate_glsl130_to_es320(const std::string& source,
                                                            ShaderStage stage) {
    using namespace detail;
    std::vector<Tok> toks = tokenize_glsl(source);

    bool already_es320 = false;
    bool defines_a_position_gl_vertex = false;
    bool uses_gl_frag_color = false;
    bool uses_gl_vertex_directly = false;
    std::unordered_set<std::string> float_vars = {"gl_FragCoord", "gl_Position"};

    // Pass 1: inspect directives, declarations, and built-in usage.
    for (std::size_t i = 0; i < toks.size(); ++i) {
        const Tok& t = toks[i];
        if (t.kind == TokKind::directive) {
            if (t.text.find("#version") != std::string::npos &&
                t.text.find("320 es") != std::string::npos) {
                already_es320 = true;
            }
            if (t.text.find("#define") != std::string::npos &&
                t.text.find("a_position") != std::string::npos &&
                t.text.find("gl_Vertex") != std::string::npos) {
                defines_a_position_gl_vertex = true;
            }
        } else if (t.kind == TokKind::ident) {
            if (t.text == "gl_FragColor") uses_gl_frag_color = true;
            if (t.text == "gl_Vertex") uses_gl_vertex_directly = true;
            if (is_float_type_kw(t.text)) {
                const std::size_t n1 = next_sig(toks, i + 1U);
                if (n1 < toks.size() && toks[n1].kind == TokKind::ident) {
                    const std::size_t n2 = next_sig(toks, n1 + 1U);
                    // Exclude function declarations (`float foo(...)`).
                    if (n2 >= toks.size() || toks[n2].text != "(") {
                        float_vars.insert(toks[n1].text);
                    }
                }
            }
        }
    }

    if (already_es320) {
        return source;
    }

    // Pass 2: rewrite tokens in place.
    for (std::size_t i = 0; i < toks.size(); ++i) {
        Tok& t = toks[i];
        if (t.kind == TokKind::directive) {
            if (t.text.find("#version") != std::string::npos) {
                t.text.clear();
            } else if (defines_a_position_gl_vertex &&
                       t.text.find("#define") != std::string::npos &&
                       t.text.find("a_position") != std::string::npos &&
                       t.text.find("gl_Vertex") != std::string::npos) {
                t.text.clear();
            }
            continue;
        }
        if (t.kind == TokKind::ident) {
            if (t.text == "attribute" && stage == ShaderStage::vertex) {
                t.text = "in";
            } else if (t.text == "varying") {
                t.text = (stage == ShaderStage::vertex) ? "out" : "in";
            } else if (t.text == "gl_FragColor" && stage == ShaderStage::fragment) {
                t.text = "obs_fragColor";
            } else if (t.text == "gl_Vertex" && stage == ShaderStage::vertex) {
                t.text = "a_position";
                uses_gl_vertex_directly = true;
            } else if (t.text == "texture2D" || t.text == "textureCube" || t.text == "texture3D") {
                const std::size_t np = next_sig(toks, i + 1U);
                if (np < toks.size() && toks[np].text == "(") {
                    t.text = "texture";
                }
            } else if (t.text == "texture2DLod") {
                const std::size_t np = next_sig(toks, i + 1U);
                if (np < toks.size() && toks[np].text == "(") {
                    t.text = "textureLod";
                }
            } else if (t.text == "textureLod") {
                // Fix 3rd argument integer literal -> float literal (`textureLod(s, uv, 2)` -> `2.0`).
                const std::size_t lp = next_sig(toks, i + 1U);
                if (lp < toks.size() && toks[lp].text == "(") {
                    int depth = 1;
                    int comma_count = 0;
                    std::size_t third_start = toks.size();
                    std::size_t third_end = toks.size();
                    for (std::size_t j = lp + 1U; j < toks.size() && depth > 0; ++j) {
                        if (toks[j].text == "(") {
                            ++depth;
                        } else if (toks[j].text == ")") {
                            --depth;
                            if (depth == 0 && comma_count == 2) {
                                third_end = j;
                            }
                        } else if (toks[j].text == "," && depth == 1) {
                            ++comma_count;
                            if (comma_count == 2) third_start = j + 1U;
                        }
                    }
                    if (third_start < third_end) {
                        const std::size_t arg_idx = next_sig(toks, third_start);
                        if (arg_idx < third_end && toks[arg_idx].kind == TokKind::number &&
                            is_pure_decimal_int(toks[arg_idx].text)) {
                            const std::size_t after = next_sig(toks, arg_idx + 1U);
                            if (after >= third_end) {
                                toks[arg_idx].text += ".0";
                            }
                        }
                    }
                }
            }
            continue;
        }
        // Fix implicit int->float in compound assignments & comparisons against float variables:
        // e.g., `tc.x -= 1;`, `tc.y += 1;`, `v_flags == 0`, `v_factor != 0`.
        if (t.kind == TokKind::op &&
            (t.text == "+=" || t.text == "-=" || t.text == "*=" || t.text == "/=" ||
             t.text == "==" || t.text == "!=" || t.text == "<" || t.text == ">" ||
             t.text == "<=" || t.text == ">=")) {
            const std::size_t rhs = next_sig(toks, i + 1U);
            const std::size_t lhs = prev_sig(toks, i);
            if (rhs < toks.size() && lhs < toks.size() &&
                toks[rhs].kind == TokKind::number && is_pure_decimal_int(toks[rhs].text)) {
                // Check if LHS is a float variable or a swizzle (`var.x`) on a float variable.
                std::string lhs_var;
                if (toks[lhs].kind == TokKind::ident) {
                    const std::size_t dot = prev_sig(toks, lhs);
                    if (dot < toks.size() && toks[dot].text == ".") {
                        const std::size_t base = prev_sig(toks, dot);
                        if (base < toks.size() && toks[base].kind == TokKind::ident) {
                            lhs_var = toks[base].text;
                        }
                    } else {
                        lhs_var = toks[lhs].text;
                    }
                }
                if (!lhs_var.empty() && float_vars.count(lhs_var) != 0U) {
                    toks[rhs].text += ".0";
                }
            }
        }
    }

    // Reassemble with `#version 320 es`, precision qualifiers, and injected I/O declarations.
    std::string out;
    out.reserve(source.size() + 256U);
    out += "#version 320 es\n";
    out += "precision highp float;\n";
    out += "precision highp int;\n";
    if (stage == ShaderStage::vertex && (defines_a_position_gl_vertex || uses_gl_vertex_directly)) {
        out += "layout(location = 0) in vec4 a_position;\n";
    }
    if (stage == ShaderStage::fragment && uses_gl_frag_color) {
        out += "layout(location = 0) out vec4 obs_fragColor;\n";
    }
    for (const Tok& t : toks) {
        out += t.text;
    }
    return out;
}

}  // namespace obs::graphics
