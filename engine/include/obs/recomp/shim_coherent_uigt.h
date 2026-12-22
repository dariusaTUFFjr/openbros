// 32-bit Guest `CoherentUIGT.dll` v1.11.0.0 C++ ABI Shim -> Android Transparent WebView (M4).
//
// Verified against Battle Brothers v1.5.2.3 disassembly (`0x56b720..0x570540`):
//   - All 34 `CoherentUIGT.dll` IAT imports (InitializeUIGTSystem, URLParse, ViewListener,
//     ResourceHandler, ILogHandler, IEventHandler::operator new/delete).
//   - Guest 32-bit MSVC C++ vtables for `UISystem`, `View`, and `Binder` at verified byte offsets:
//       UISystem +0x04  CreateView(info, url, listener)
//       View     +0xBC  BindCall(name, IEventHandler*)
//       View     +0x100 GetBinder()
//       Binder   +0x14  Bind(const char*)
//       Binder   +0x1C  Bind(float)
//       Binder   +0x3C  Bind(int32)
//       Binder   +0x40  Bind(bool)
//       Binder   +0x74  BeginEvent(name, argc)
//       Binder   +0x78  EndEvent()
//       Binder   +0x94  BindNull()
//       Binder   +0x9C  ArrayBegin(size)
//       Binder   +0xA0  ArrayEnd()
//   - Bridges Battle Brothers' 6 `engine.call` hooks (`registerScreen`, `registrationFinished`,
//     `logText`, `asyncCallSQ`, `callSQ`, `openURL`) and 4 `engine.on` events (`callFromSQ`,
//     `callFromSQNoArgs`, `preloadImage`, `setUIScale`) via JSON for Android WebView JNI.

#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::shim {

struct CoherentBoundHandler {
    std::string name;
    GuestAddr handler_va = 0U;  // Guest `Coherent::UIGT::IEventHandler*`
};

struct CoherentTriggeredEvent {
    std::string name;
    std::string json_args;  // JSON array of serialized arguments
};

// Minimal RFC 8259 JSON string escaper for Binder -> WebView JS bridge.
inline std::string coherent_json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2U);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20U) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

class CoherentUigtShim {
public:
    static constexpr std::uint32_t kMaxVtableSlots = 72U;  // Covers up to +0x11C (View+0x100)

    CoherentUigtShim(Runtime& rt, GuestHeap& heap)
        : rt_(rt), arena_(rt.arena()), heap_(heap) {}

    // Host/Android WebView hooks:
    std::function<void(const std::string& url)> on_load_url;
    std::function<void(const std::string& event_name, const std::string& json_args)> on_trigger_event;
    std::function<void(const std::string& name, GuestAddr handler_va)> on_bind_call;
    std::function<void(std::uint32_t w, std::uint32_t h)> on_resize_view;
    std::function<void(int call_id, const std::string& result_json)> on_resolve_call;

    // Thread-safe entry point for Android WebView `window.OpenBrosNative.call(id, name, argsJson)`.
    // Queued calls are drained on the guest game thread during `UISystem::Advance()` (+0x18).
    void enqueue_js_call(int call_id, std::string name, std::string args_json) {
        std::lock_guard<std::mutex> lock(call_queue_mu_);
        pending_js_calls_.push_back({call_id, std::move(name), std::move(args_json)});
    }

    // Parses a top-level JSON array string (`["MainMenuScreen", 42, true]`) into element tokens
    // with unescaped string values so `Binder::Read` (+0x44) can hand exact strings/values to C++.
    struct ParsedJsonArg {
        enum class Kind { null_v, bool_v, number_v, string_v, raw_json };
        Kind kind = Kind::null_v;
        std::string str;
        double num = 0.0;
        bool boolean = false;
    };

    [[nodiscard]] static std::vector<ParsedJsonArg> parse_json_args(const std::string& json) {
        std::vector<ParsedJsonArg> out;
        std::size_t i = 0U;
        const std::size_t n = json.size();
        auto skip_ws = [&]() {
            while (i < n && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) ++i;
        };
        skip_ws();
        if (i >= n || json[i] != '[') return out;
        ++i;
        while (i < n) {
            skip_ws();
            if (i >= n || json[i] == ']') break;
            if (json[i] == ',') { ++i; continue; }
            ParsedJsonArg arg{};
            if (json[i] == '"') {
                arg.kind = ParsedJsonArg::Kind::string_v;
                ++i;
                while (i < n && json[i] != '"') {
                    if (json[i] == '\\' && i + 1U < n) {
                        ++i;
                        switch (json[i]) {
                            case '"':  arg.str.push_back('"'); break;
                            case '\\': arg.str.push_back('\\'); break;
                            case '/':  arg.str.push_back('/'); break;
                            case 'n':  arg.str.push_back('\n'); break;
                            case 'r':  arg.str.push_back('\r'); break;
                            case 't':  arg.str.push_back('\t'); break;
                            default:   arg.str.push_back(json[i]); break;
                        }
                    } else {
                        arg.str.push_back(json[i]);
                    }
                    ++i;
                }
                if (i < n && json[i] == '"') ++i;
            } else if (json[i] == '{' || json[i] == '[') {
                arg.kind = ParsedJsonArg::Kind::raw_json;
                const std::size_t start = i;
                int depth = 0;
                bool in_str = false;
                while (i < n) {
                    if (json[i] == '"' && (i == 0U || json[i - 1U] != '\\')) in_str = !in_str;
                    else if (!in_str) {
                        if (json[i] == '{' || json[i] == '[') ++depth;
                        else if (json[i] == '}' || json[i] == ']') {
                            --depth;
                            if (depth == 0) { ++i; break; }
                        }
                    }
                    ++i;
                }
                arg.str = json.substr(start, i - start);
            } else if (json.compare(i, 4U, "true") == 0) {
                arg.kind = ParsedJsonArg::Kind::bool_v;
                arg.boolean = true;
                arg.str = "true";
                i += 4U;
            } else if (json.compare(i, 5U, "false") == 0) {
                arg.kind = ParsedJsonArg::Kind::bool_v;
                arg.boolean = false;
                arg.str = "false";
                i += 5U;
            } else if (json.compare(i, 4U, "null") == 0) {
                arg.kind = ParsedJsonArg::Kind::null_v;
                arg.str.clear();
                i += 4U;
            } else {
                const std::size_t start = i;
                while (i < n && json[i] != ',' && json[i] != ']' &&
                       json[i] != ' ' && json[i] != '\t' && json[i] != '\r' && json[i] != '\n') {
                    ++i;
                }
                arg.kind = ParsedJsonArg::Kind::number_v;
                arg.str = json.substr(start, i - start);
                arg.num = std::strtod(arg.str.c_str(), nullptr);
            }
            out.push_back(std::move(arg));
        }
        return out;
    }

    // Dispatches a single JS `engine.call(name, args_json)` into the registered guest
    // `IEventHandler::Invoke(ArgumentsBinder*)` (+0x04) on the guest thread.
    std::string dispatch_js_call(CpuState& caller, const std::string& name, const std::string& args_json) {
        const GuestAddr h_va = find_bound_handler(name);
        if (h_va == 0U) return "null";
        const GuestAddr vtbl = arena_.read<std::uint32_t>(h_va);
        if (vtbl == 0U) return "null";
        const GuestAddr invoke_fn = arena_.read<std::uint32_t>(vtbl + 0x04U);

        // A handler may trigger events or be called while an event is being built: keep that state.
        struct Saved {
            std::vector<ParsedJsonArg> args;
            std::size_t index;
            bool capturing;
            std::string result;
            decltype(binder_stack_) stack;
            std::string json;
            std::string event;
            std::vector<GuestAddr> temps;
        };
        Saved saved{std::move(active_call_args_), active_arg_index_,        capturing_call_result_,
                    std::move(call_result_json_), std::move(binder_stack_), binder_json_,
                    pending_event_name_,          std::move(temp_arg_allocs_)};
        temp_arg_allocs_.clear();
        active_call_args_ = parse_json_args(args_json);
        active_arg_index_ = 0U;
        capturing_call_result_ = true;
        call_result_json_.clear();
        binder_stack_.clear();
        binder_stack_.push_back({ContainerKind::event_root, 0U, false});

        const GuestAddr ab_va = ensure_arguments_binder();
        (void)invoke_guest_thiscall(caller, h_va, invoke_fn, {ab_va});

        for (const GuestAddr tmp : temp_arg_allocs_) heap_.free(tmp);
        std::string result = call_result_json_.empty() ? "null" : std::move(call_result_json_);
        active_call_args_ = std::move(saved.args);
        active_arg_index_ = saved.index;
        capturing_call_result_ = saved.capturing;
        call_result_json_ = std::move(saved.result);
        binder_stack_ = std::move(saved.stack);
        binder_json_ = std::move(saved.json);
        pending_event_name_ = std::move(saved.event);
        temp_arg_allocs_ = std::move(saved.temps);
        return result;
    }

    // When true (headless/smoke mode without a JS engine), automatically invokes the bound
    // `registrationFinished` guest IEventHandler right after `ViewListener::OnReadyForBindings()`
    // so Battle Brothers transitions out of UI-registration wait into live gameplay/menu rendering.
    bool auto_fire_registration_finished = false;

    // Binds any of the 34 `CoherentUIGT.dll` IAT imports at `slot_va`.
    bool bind_iat(std::uint32_t slot_va, const std::string& name) {
        if (name == "InitializeUIGTSystem") {
            // cdecl: UISystem* InitializeUIGTSystem(license, settings, logSev, logHandler, allocator)
            rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
                s.gpr[0] = ensure_ui_system();
                rt_.return_from_import(s, 0U);
            });
            return true;
        }
        if (name.find("URLParse@UIGT@Coherent") != std::string::npos) {
            // cdecl: bool URLParse(const char* url, URLComponent* scheme, URLComponent* host, URLComponent* path)
            // URLComponent layout: { int32 begin; int32 len; }
            rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
                const std::string url = arena_.read_cstr(rt_.stack_arg32(s, 0U));
                const GuestAddr scheme_va = rt_.stack_arg32(s, 1U);
                const GuestAddr host_va = rt_.stack_arg32(s, 2U);
                const GuestAddr path_va = rt_.stack_arg32(s, 3U);
                const std::size_t sep = url.find("://");
                if (sep == std::string::npos) {
                    s.gpr[0] = 0U;
                } else {
                    if (scheme_va != 0U) {
                        arena_.write<std::int32_t>(scheme_va + 0U, 0);
                        arena_.write<std::int32_t>(scheme_va + 4U, static_cast<std::int32_t>(sep));
                    }
                    const std::size_t host_beg = sep + 3U;
                    const std::size_t slash = url.find('/', host_beg);
                    const std::size_t host_end = (slash == std::string::npos) ? url.size() : slash;
                    if (host_va != 0U) {
                        arena_.write<std::int32_t>(host_va + 0U, static_cast<std::int32_t>(host_beg));
                        arena_.write<std::int32_t>(host_va + 4U, static_cast<std::int32_t>(host_end - host_beg));
                    }
                    if (path_va != 0U) {
                        const std::size_t p_beg = (slash == std::string::npos) ? url.size() : slash;
                        arena_.write<std::int32_t>(path_va + 0U, static_cast<std::int32_t>(p_beg));
                        arena_.write<std::int32_t>(path_va + 4U, static_cast<std::int32_t>(url.size() - p_beg));
                    }
                    s.gpr[0] = 1U;
                }
                rt_.return_from_import(s, 0U);
            });
            return true;
        }
        if (name.find("??2IEventHandler") != std::string::npos) {
            // static cdecl operator new(size_t)
            rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
                s.gpr[0] = heap_.alloc(rt_.stack_arg32(s, 0U), true);
                rt_.return_from_import(s, 0U);
            });
            return true;
        }
        if (name.find("??3IEventHandler") != std::string::npos) {
            // static cdecl operator delete(void*)
            rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
                heap_.free(rt_.stack_arg32(s, 0U));
                rt_.return_from_import(s, 0U);
            });
            return true;
        }

        // Remaining symbols are MSVC `thiscall` ctors/dtors/default virtual callbacks on
        // `ViewListener`, `ResourceHandler`, and `ILogHandler`. Compute exact callee stack cleanup
        // directly from the MSVC decorated name!
        const std::uint32_t clean_bytes = msvc_thiscall_clean_bytes(name);
        const bool is_ctor = (name.rfind("??0", 0) == 0);
        rt_.register_import(slot_va, [this, clean_bytes, is_ctor](CpuState& s, GuestArena&) {
            s.gpr[0] = is_ctor ? s.gpr[1] : 0U;  // ctors return `this` (`ecx`)
            rt_.return_from_import(s, clean_bytes);
        });
        return true;
    }

    // Emits a `setUIScale` event directly into the WebView bridge (`ui/screens.js`).
    void set_ui_scale(float scale) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "[%.3f]", static_cast<double>(scale));
        emit_event("setUIScale", buf);
    }

    // Looks up a guest `IEventHandler*` registered via `View::BindCall(name, handler)`.
    [[nodiscard]] GuestAddr find_bound_handler(const std::string& name) const {
        const auto it = bound_handlers_.find(name);
        return it != bound_handlers_.end() ? it->second.handler_va : 0U;
    }

    [[nodiscard]] const std::unordered_map<std::string, CoherentBoundHandler>& bound_handlers() const noexcept {
        return bound_handlers_;
    }
    [[nodiscard]] const std::vector<CoherentTriggeredEvent>& triggered_events() const noexcept {
        return triggered_events_;
    }
    [[nodiscard]] const std::string& current_url() const noexcept { return current_url_; }
    [[nodiscard]] GuestAddr ui_system_va() const noexcept { return ui_system_va_; }
    [[nodiscard]] GuestAddr view_va() const noexcept { return view_va_; }
    [[nodiscard]] GuestAddr binder_va() const noexcept { return binder_va_; }

private:
    enum class ContainerKind { event_root, array, object };
    struct ContainerFrame {
        ContainerKind kind = ContainerKind::array;
        std::size_t count = 0U;
        bool expect_key = false;
    };

    static float u32_to_f32(std::uint32_t u) noexcept {
        float f = 0.0f;
        std::memcpy(&f, &u, sizeof(f));
        return f;
    }

    // Exact 32-bit MSVC `thiscall` stack-cleanup byte counts for the 30 ViewListener /
    // ResourceHandler / ILogHandler member imports in `BattleBrothers.exe`.
    static std::uint32_t msvc_thiscall_clean_bytes(const std::string& sym) {
        if (sym.find("XZ") != std::string::npos && sym.find("@@") != std::string::npos) return 0U;
        if (sym.find("OnAudioDataReceived") != std::string::npos) return 20U;      // (int,int,float**,int) + 1 int -> 5 args
        if (sym.find("OnAudioStreamCreated") != std::string::npos) return 16U;     // (int,int,int,float)
        if (sym.find("OnCaretRectChanged") != std::string::npos) return 16U;       // (int,int,uint,uint)
        if (sym.find("OnCertificateError") != std::string::npos) return 16U;       // (resp*,cstr,cstr,bool)
        if (sym.find("OnFailLoad") != std::string::npos) return 12U;               // (cstr,cstr,bool)
        if (sym.find("OnLiveViewSizeRequest") != std::string::npos) return 12U;    // (cstr,int&,int&)
        if (sym.find("OnBindingModelCreated") != std::string::npos) return 8U;     // (cstr,ModelHandle&)
        if (sym.find("OnShouldLoadResourceRequest") != std::string::npos) return 8U;
        if (sym.find("OnFinishLoad") != std::string::npos ||
            sym.find("OnStartLoading") != std::string::npos ||
            sym.find("OnNavigateTo") != std::string::npos ||
            sym.find("OnCallback") != std::string::npos ||
            sym.find("OnLiveViewActivate") != std::string::npos) return 8U;
        if (sym.find("OnModifyHeaders") != std::string::npos ||
            sym.find("OnAudioStreamClosed") != std::string::npos ||
            sym.find("OnAudioStreamPlay") != std::string::npos ||
            sym.find("OnAudioStreamPause") != std::string::npos ||
            sym.find("OnAudioStreamEnded") != std::string::npos ||
            sym.find("OnTextInputTypeChanged") != std::string::npos ||
            sym.find("OnCursorChanged") != std::string::npos ||
            sym.find("OnPerformanceAudit") != std::string::npos) return 4U;
        return 0U;
    }

    // Allocates a guest 32-bit C++ object (`{ vtable_ptr }`) with `kMaxVtableSlots` initialized
    // to a safe default no-op thiscall stub, then overrides verified active slots.
    GuestAddr alloc_vtable_object(const char* class_name,
                                  const std::unordered_map<std::uint32_t, Runtime::ImportShim>& slot_handlers) {
        const GuestAddr vtbl_va = heap_.alloc(kMaxVtableSlots * 4U, true);
        const GuestAddr obj_va = heap_.alloc(16U, true);
        if (vtbl_va == 0U || obj_va == 0U) return 0U;

        const bool trace = (std::getenv("OBS_TRACE_VTABLE") != nullptr);
        for (std::uint32_t i = 0; i < kMaxVtableSlots; ++i) {
            const std::uint32_t off = i * 4U;
            const std::uint32_t stub = rt_.register_stub([this, class_name, off, trace](CpuState& s, GuestArena&) {
                if (trace) {
                    const std::uint32_t ret = arena_.read<std::uint32_t>(s.gpr[4]);
                    std::fprintf(stderr, "[vtable] %s+0x%02x ret=0x%08x\n", class_name, off, ret);
                }
                s.gpr[0] = 0U;
                rt_.return_from_import(s, 0U);
            });
            arena_.write<std::uint32_t>(vtbl_va + off, stub);
        }
        for (const auto& [byte_off, fn] : slot_handlers) {
            const std::uint32_t slot = byte_off / 4U;
            if (slot < kMaxVtableSlots) {
                const std::uint32_t stub = rt_.register_stub(fn);
                arena_.write<std::uint32_t>(vtbl_va + slot * 4U, stub);
            }
        }
        arena_.write<std::uint32_t>(obj_va, vtbl_va);
        return obj_va;
    }

    // Invokes a translated 32-bit guest `thiscall` method safely from inside a host shim,
    // preserving the caller's register state and stack pointer.
    bool invoke_guest_thiscall(CpuState& caller, GuestAddr this_va, GuestAddr fn_va,
                               std::initializer_list<std::uint32_t> args) {
        if (this_va == 0U || fn_va == 0U) return false;
        if (rt_.find(fn_va) == nullptr) return false;
        CpuState sub = caller;
        sub.gpr[4] -= 16U;  // Guard gap below caller's current stack frame
        for (auto it = args.end(); it != args.begin();) {
            --it;
            sub.gpr[4] -= 4U;
            arena_.write<std::uint32_t>(sub.gpr[4], *it);
        }
        sub.gpr[4] -= 4U;
        arena_.write<std::uint32_t>(sub.gpr[4], 0x0040DEADU);
        sub.gpr[1] = this_va;  // ECX = this
        sub.eip = fn_va;
        if (!rt_.run_guest(sub, fn_va, 0x0040DEADU)) {
            Runtime::adopt_transfer(caller, sub);
            return false;
        }
        return true;
    }

    // Triggers a guest `IEventHandler::Invoke(ArgumentsBinder*)` (+0x04) previously registered via BindCall.
    bool invoke_bound_handler(CpuState& caller, const std::string& name, const std::string& args_json = "[]") {
        const GuestAddr h_va = find_bound_handler(name);
        if (h_va == 0U) return false;
        (void)dispatch_js_call(caller, name, args_json);
        return true;
    }

    GuestAddr ensure_arguments_binder() {
        if (arguments_binder_va_ != 0U) return arguments_binder_va_;
        std::unordered_map<std::uint32_t, Runtime::ImportShim> slots;
        // ArgumentsBinder +0x04 (verified at 0x56e96e & 0x56eabe): Binder* GetArgument(unsigned idx) — 1 arg (4B)
        slots[0x04U] = [this](CpuState& s, GuestArena&) {
            active_arg_index_ = rt_.stack_arg32(s, 0U);
            s.gpr[0] = ensure_binder();
            rt_.return_from_import(s, 4U);
        };
        // ArgumentsBinder +0x08: unsigned GetArgumentsCount() (0 args)
        slots[0x08U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = static_cast<std::uint32_t>(active_call_args_.size());
            rt_.return_from_import(s, 0U);
        };
        // ArgumentsBinder +0x0C: Binder* ResultBegin() (0 args)
        slots[0x0CU] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = ensure_binder();
            rt_.return_from_import(s, 0U);
        };
        // ArgumentsBinder +0x10 (verified at 0x56ea07 & 0x56eb09): void ResultEnd() (0 args)
        slots[0x10U] = [this](CpuState& s, GuestArena&) {
            rt_.return_from_import(s, 0U);
        };
        // ArgumentsBinder +0x14 (verified at 0x56e9ed & 0x56eaf3): bool HasError() -> false (0 args)
        slots[0x14U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = 0U;
            rt_.return_from_import(s, 0U);
        };
        arguments_binder_va_ = alloc_vtable_object("ArgumentsBinder", slots);
        return arguments_binder_va_;
    }

    GuestAddr ensure_ui_system() {
        if (ui_system_va_ != 0U) return ui_system_va_;
        std::unordered_map<std::uint32_t, Runtime::ImportShim> slots;

        // UISystem +0x04 (verified at 0x56c311): View* CreateView(const ViewInfo& info, const char* url, void* unused)
        // ViewInfo layout: +0x00 width, +0x04 height, +0x0C ResourceHandler*, +0x10 ViewListener*
        slots[0x04U] = [this](CpuState& s, GuestArena&) {
            const GuestAddr info_va = rt_.stack_arg32(s, 0U);
            const GuestAddr url_va = rt_.stack_arg32(s, 1U);
            GuestAddr listener_va = rt_.stack_arg32(s, 2U);
            if (listener_va == 0U && info_va != 0U && arena_.is_committed(info_va + 0x10U, 4U)) {
                listener_va = arena_.read<std::uint32_t>(info_va + 0x10U);
            }
            view_listener_va_ = listener_va;
            ready_for_bindings_fired_ = false;
            if (url_va != 0U) {
                current_url_ = arena_.read_cstr(url_va);
                if (on_load_url) on_load_url(current_url_);
            }
            s.gpr[0] = ensure_view();
            rt_.return_from_import(s, 12U);
        };
        // UISystem +0x08 (verified at 0x57940f): UISystemRenderer* CreateRenderer(RendererBackend*)
        slots[0x08U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = ensure_system_renderer();
            rt_.return_from_import(s, 4U);
        };
        // UISystem +0x0C: Advance()
        slots[0x0CU] = [this](CpuState& s, GuestArena&) { rt_.return_from_import(s, 0U); };
        // UISystem +0x10: Uninitialize()
        slots[0x10U] = [this](CpuState& s, GuestArena&) { rt_.return_from_import(s, 0U); };
        // UISystem +0x18 (verified at 0x5705a1): Advance() per-frame tick -> fires ViewListener::OnReadyForBindings (+0x1C)
        // and drains incoming WebView `engine.call` requests on the guest game thread.
        slots[0x18U] = [this](CpuState& s, GuestArena&) {
            if (!ready_for_bindings_fired_ && view_listener_va_ != 0U && arena_.is_committed(view_listener_va_, 4U)) {
                ready_for_bindings_fired_ = true;
                const GuestAddr vl_vtbl = arena_.read<std::uint32_t>(view_listener_va_);
                if (vl_vtbl != 0U && arena_.is_committed(vl_vtbl + 0x1CU, 4U)) {
                    const GuestAddr on_ready_fn = arena_.read<std::uint32_t>(vl_vtbl + 0x1CU);
                    (void)invoke_guest_thiscall(s, view_listener_va_, on_ready_fn, {});
                }
                if (auto_fire_registration_finished) {
                    (void)invoke_bound_handler(s, "registrationFinished");
                }
            }
            // Drain any pending JS -> C++ `engine.call` invocations safely on the game thread.
            std::deque<PendingJsCall> batch;
            {
                std::lock_guard<std::mutex> lock(call_queue_mu_);
                batch.swap(pending_js_calls_);
            }
            for (const auto& call : batch) {
                if (s.unwind_esp != 0U) break;
                const std::string res = dispatch_js_call(s, call.name, call.args_json);
                if (on_resolve_call) on_resolve_call(call.call_id, res);
            }
            rt_.return_from_import(s, 0U);
        };

        ui_system_va_ = alloc_vtable_object("UISystem", slots);
        return ui_system_va_;
    }

    GuestAddr ensure_system_renderer() {
        if (system_renderer_va_ != 0U) return system_renderer_va_;
        std::unordered_map<std::uint32_t, Runtime::ImportShim> slots;
        // UISystemRenderer +0x04 (verified at 0x57983c):
        //   ViewRenderer* CreateViewRenderer(View*, tex, depth, w, h, samples) — 6 args (24B)
        slots[0x04U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = ensure_view_renderer();
            rt_.return_from_import(s, 24U);
        };
        system_renderer_va_ = alloc_vtable_object("UISystemRenderer", slots);
        return system_renderer_va_;
    }

    GuestAddr ensure_view_renderer() {
        if (view_renderer_va_ != 0U) return view_renderer_va_;
        std::unordered_map<std::uint32_t, Runtime::ImportShim> slots;
        // ViewRenderer +0x04 (verified at 0x579575): Paint() (0 args)
        slots[0x04U] = [this](CpuState& s, GuestArena&) { rt_.return_from_import(s, 0U); };
        view_renderer_va_ = alloc_vtable_object("ViewRenderer", slots);
        return view_renderer_va_;
    }

    GuestAddr ensure_view() {
        if (view_va_ != 0U) return view_va_;
        std::unordered_map<std::uint32_t, Runtime::ImportShim> slots;

        // View +0x10: LoadURL(const char* url)
        slots[0x10U] = [this](CpuState& s, GuestArena&) {
            const GuestAddr url_va = rt_.stack_arg32(s, 0U);
            if (url_va != 0U) {
                current_url_ = arena_.read_cstr(url_va);
                if (on_load_url) on_load_url(current_url_);
            }
            rt_.return_from_import(s, 4U);
        };
        // View +0x20: Resize(unsigned width, unsigned height)
        slots[0x20U] = [this](CpuState& s, GuestArena&) {
            const std::uint32_t w = rt_.stack_arg32(s, 0U);
            const std::uint32_t h = rt_.stack_arg32(s, 1U);
            if (on_resize_view) on_resize_view(w, h);
            rt_.return_from_import(s, 8U);
        };
        // View +0x30 (verified at 0x5705b4): Layout/Advance() (0 args)
        slots[0x30U] = [this](CpuState& s, GuestArena&) { rt_.return_from_import(s, 0U); };
        // View +0xBC (slot 47 — verified at 0x56c667): BindCall(const char* name, IEventHandler* handler)
        slots[0xBCU] = [this](CpuState& s, GuestArena&) {
            const std::string name = arena_.read_cstr(rt_.stack_arg32(s, 0U));
            const GuestAddr handler = rt_.stack_arg32(s, 1U);
            if (!name.empty()) {
                bound_handlers_[name] = {name, handler};
                if (on_bind_call) on_bind_call(name, handler);
            }
            s.gpr[0] = handler;
            rt_.return_from_import(s, 8U);
        };
        // View +0xE4 (verified at 0x49a52e): SetZoomLevel/ContinuousRepaint(bool, float) — 2 args (8B)
        slots[0xE4U] = [this](CpuState& s, GuestArena&) {
            rt_.return_from_import(s, 8U);
        };
        // View +0x100 (slot 64 — verified at 0x56bf36): Binder* GetBinder()
        slots[0x100U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = ensure_binder();
            rt_.return_from_import(s, 0U);
        };

        view_va_ = alloc_vtable_object("View", slots);
        return view_va_;
    }

    void append_json_value(const std::string& json_token) {
        std::string& dst = capturing_call_result_ ? call_result_json_ : binder_json_;
        if (binder_stack_.empty()) {
            if (capturing_call_result_) dst = json_token;
            return;
        }
        auto& top = binder_stack_.back();
        if (top.kind == ContainerKind::object) {
            if (top.expect_key) {
                if (top.count > 0U) dst.push_back(',');
                dst += json_token;
                dst.push_back(':');
                top.expect_key = false;
            } else {
                dst += json_token;
                top.expect_key = true;
                ++top.count;
            }
        } else {
            if (top.count > 0U) dst.push_back(',');
            dst += json_token;
            ++top.count;
        }
    }

    void emit_event(const std::string& name, const std::string& json_args) {
        // Diagnostic history only: bounded, a campaign triggers events for hours.
        if (triggered_events_.size() >= 256U) triggered_events_.erase(triggered_events_.begin(), triggered_events_.begin() + 128);
        triggered_events_.push_back({name, json_args});
        if (on_trigger_event) on_trigger_event(name, json_args);
    }

    GuestAddr ensure_binder() {
        if (binder_va_ != 0U) return binder_va_;
        std::unordered_map<std::uint32_t, Runtime::ImportShim> slots;

        // Binder +0x14 (slot 5 — verified at 0x56bf60 & 0x56b8fa): Bind(const char* str)
        slots[0x14U] = [this](CpuState& s, GuestArena&) {
            const GuestAddr p = rt_.stack_arg32(s, 0U);
            append_json_value(p != 0U ? coherent_json_escape(arena_.read_cstr(p)) : "null");
            rt_.return_from_import(s, 4U);
        };
        // Binder +0x1C (slot 7 — verified at 0x56b857): Bind(float val)
        slots[0x1CU] = [this](CpuState& s, GuestArena&) {
            const float f = u32_to_f32(rt_.stack_arg32(s, 0U));
            char buf[64];
            if (std::isfinite(f)) std::snprintf(buf, sizeof(buf), "%.7g", static_cast<double>(f));
            else std::snprintf(buf, sizeof(buf), "0");
            append_json_value(buf);
            rt_.return_from_import(s, 4U);
        };
        // Binder +0x3C (slot 15 — verified at 0x56bf92 & 0x56b818): Bind(int32 val)
        slots[0x3CU] = [this](CpuState& s, GuestArena&) {
            const std::int32_t v = static_cast<std::int32_t>(rt_.stack_arg32(s, 0U));
            append_json_value(std::to_string(v));
            rt_.return_from_import(s, 4U);
        };
        // Binder +0x40 (slot 16 — verified at 0x56b82f): Bind(bool val)
        slots[0x40U] = [this](CpuState& s, GuestArena&) {
            const bool b = (rt_.stack_arg32(s, 0U) & 0xFFU) != 0U;
            append_json_value(b ? "true" : "false");
            rt_.return_from_import(s, 4U);
        };
        // Binder +0x44 (slot 17 — verified at 0x56e98b & 0x56eadb):
        //   void Read(const char** out_str, size_t* out_len) — 2 args (8B)
        slots[0x44U] = [this](CpuState& s, GuestArena&) {
            const GuestAddr out_ptr_va = rt_.stack_arg32(s, 0U);
            const GuestAddr out_len_va = rt_.stack_arg32(s, 1U);
            std::string val;
            if (active_arg_index_ < active_call_args_.size()) {
                val = active_call_args_[active_arg_index_].str;
            }
            const GuestAddr str_va = heap_.alloc_cstr(val);
            if (str_va != 0U) temp_arg_allocs_.push_back(str_va);
            if (out_ptr_va != 0U) arena_.write<std::uint32_t>(out_ptr_va, str_va);
            if (out_len_va != 0U) arena_.write<std::uint32_t>(out_len_va, static_cast<std::uint32_t>(val.size()));
            rt_.return_from_import(s, 8U);
        };
        // Binder +0x74 (slot 29 — verified at 0x56bf4d): BeginEvent(const char* name, unsigned argCount)
        slots[0x74U] = [this](CpuState& s, GuestArena&) {
            // An event triggered from inside a call handler must not end up in the call's result, nor
            // in another event that is still being built.
            event_outer_.push_back({capturing_call_result_, std::move(binder_stack_), std::move(binder_json_),
                                    std::move(pending_event_name_)});
            pending_event_name_ = arena_.read_cstr(rt_.stack_arg32(s, 0U));
            capturing_call_result_ = false;
            binder_json_ = "[";
            binder_stack_.clear();
            binder_stack_.push_back({ContainerKind::event_root, 0U, false});
            rt_.return_from_import(s, 8U);
        };
        // Binder +0x78 (slot 30 — verified at 0x56bf99): EndEvent()
        slots[0x78U] = [this](CpuState& s, GuestArena&) {
            while (binder_stack_.size() > 1U) {
                binder_json_.push_back(binder_stack_.back().kind == ContainerKind::object ? '}' : ']');
                binder_stack_.pop_back();
            }
            binder_json_.push_back(']');
            binder_stack_.clear();
            const std::string name = std::move(pending_event_name_);
            const std::string json = std::move(binder_json_);
            pending_event_name_.clear();
            if (!event_outer_.empty()) {
                capturing_call_result_ = event_outer_.back().capturing;
                binder_stack_ = std::move(event_outer_.back().stack);
                binder_json_ = std::move(event_outer_.back().json);
                pending_event_name_ = std::move(event_outer_.back().name);
                event_outer_.pop_back();
            }
            if (!name.empty()) emit_event(name, json);
            rt_.return_from_import(s, 0U);
        };
        // Binder +0x94 (slot 37 — verified at 0x56b83b): BindNull()
        slots[0x94U] = [this](CpuState& s, GuestArena&) {
            append_json_value("null");
            rt_.return_from_import(s, 0U);
        };
        // Binder +0x9C (slot 39 — verified at 0x56b72d): ArrayBegin(unsigned size)
        slots[0x9CU] = [this](CpuState& s, GuestArena&) {
            std::string& dst = capturing_call_result_ ? call_result_json_ : binder_json_;
            if (!binder_stack_.empty()) {
                auto& parent = binder_stack_.back();
                if (parent.kind == ContainerKind::object && !parent.expect_key) {
                    parent.expect_key = true;
                    ++parent.count;
                } else {
                    if (parent.count > 0U) dst.push_back(',');
                    ++parent.count;
                }
            }
            dst.push_back('[');
            binder_stack_.push_back({ContainerKind::array, 0U, false});
            rt_.return_from_import(s, 4U);
        };
        // Binder +0xA0 (slot 40 — verified at 0x56b798): ArrayEnd()
        slots[0xA0U] = [this](CpuState& s, GuestArena&) {
            std::string& dst = capturing_call_result_ ? call_result_json_ : binder_json_;
            if (binder_stack_.size() > 1U) {
                dst.push_back(']');
                binder_stack_.pop_back();
            }
            rt_.return_from_import(s, 0U);
        };
        // Binder +0xA4: MapBegin(unsigned size) & +0xA8: MapEnd()
        slots[0xA4U] = [this](CpuState& s, GuestArena&) {
            std::string& dst = capturing_call_result_ ? call_result_json_ : binder_json_;
            if (!binder_stack_.empty()) {
                auto& parent = binder_stack_.back();
                if (parent.kind == ContainerKind::object && !parent.expect_key) {
                    parent.expect_key = true;
                    ++parent.count;
                } else {
                    if (parent.count > 0U) dst.push_back(',');
                    ++parent.count;
                }
            }
            dst.push_back('{');
            binder_stack_.push_back({ContainerKind::object, 0U, true});
            rt_.return_from_import(s, 4U);
        };
        slots[0xA8U] = [this](CpuState& s, GuestArena&) {
            std::string& dst = capturing_call_result_ ? call_result_json_ : binder_json_;
            if (binder_stack_.size() > 1U) {
                dst.push_back('}');
                binder_stack_.pop_back();
            }
            rt_.return_from_import(s, 0U);
        };

        binder_va_ = alloc_vtable_object("Binder", slots);
        return binder_va_;
    }

    struct PendingJsCall {
        int call_id = 0;
        std::string name;
        std::string args_json;
    };

    Runtime& rt_;
    GuestArena& arena_;
    GuestHeap& heap_;
    GuestAddr ui_system_va_ = 0U;
    GuestAddr system_renderer_va_ = 0U;
    GuestAddr view_va_ = 0U;
    GuestAddr view_renderer_va_ = 0U;
    GuestAddr binder_va_ = 0U;
    GuestAddr arguments_binder_va_ = 0U;
    GuestAddr view_listener_va_ = 0U;
    bool ready_for_bindings_fired_ = false;
    std::string current_url_;
    std::string pending_event_name_;
    std::string binder_json_;
    bool capturing_call_result_ = false;
    std::string call_result_json_;
    std::vector<ContainerFrame> binder_stack_;
    struct OuterEvent {
        bool capturing;
        std::vector<ContainerFrame> stack;
        std::string json;
        std::string name;
    };
    std::vector<OuterEvent> event_outer_;
    std::vector<ParsedJsonArg> active_call_args_;
    std::uint32_t active_arg_index_ = 0U;
    std::vector<GuestAddr> temp_arg_allocs_;
    std::mutex call_queue_mu_;
    std::deque<PendingJsCall> pending_js_calls_;
    std::unordered_map<std::string, CoherentBoundHandler> bound_handlers_;
    std::vector<CoherentTriggeredEvent> triggered_events_;
};

}  // namespace obs::recomp::shim
