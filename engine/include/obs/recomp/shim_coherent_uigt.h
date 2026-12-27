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

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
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

// A picture that the game draws itself (`coui://procedural/...`), requested by the page.
class ResourceRequest {
public:
    explicit ResourceRequest(std::string u) : url(std::move(u)) {}

    void finish(bool ok, std::vector<std::uint8_t> data) {
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (done_) return;
            done_ = true;
            ok_ = ok;
            data_ = std::move(data);
        }
        cv_.notify_all();
    }

    // Any thread but the game's. False if the game failed, ended or did not answer in time.
    [[nodiscard]] bool wait(std::chrono::milliseconds timeout, std::vector<std::uint8_t>& out) {
        std::unique_lock<std::mutex> lock(mu_);
        if (!cv_.wait_for(lock, timeout, [this] { return done_; }) || !ok_) return false;
        out = std::move(data_);
        return true;
    }

    const std::string url;

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool done_ = false;
    bool ok_ = false;
    std::vector<std::uint8_t> data_;
};

class CoherentUigtShim {
public:
    static constexpr std::uint32_t kMaxVtableSlots = 72U;  // Covers up to +0x11C (View+0x100)

    CoherentUigtShim(Runtime& rt, GuestHeap& heap)
        : rt_(rt), arena_(rt.arena()), heap_(heap) {}

    ~CoherentUigtShim() {
        for (const auto& r : pending_resources_) r->finish(false, {});
    }
    CoherentUigtShim(const CoherentUigtShim&) = delete;
    CoherentUigtShim& operator=(const CoherentUigtShim&) = delete;

    // Host/Android WebView hooks:
    std::function<void(const std::string& url)> on_load_url;
    std::function<void()> on_advance;  // game thread, once per frame
    std::function<void(const std::string& event_name, const std::string& json_args)> on_trigger_event;
    std::function<void(const std::string& name, GuestAddr handler_va)> on_bind_call;
    std::function<void(std::uint32_t w, std::uint32_t h)> on_resize_view;
    std::function<void(int call_id, const std::string& result_json)> on_resolve_call;

    // Thread-safe entry point for Android WebView `window.OpenBrosNative.call(id, name, argsJson)`.
    // Queued calls are drained on the guest game thread during `UISystem::Advance()` (+0x18).
    void enqueue_js_call(int call_id, std::string name, std::string args_json) {
        {
            const std::lock_guard<std::mutex> lock(call_queue_mu_);
            pending_js_calls_.push_back({call_id, std::move(name), std::move(args_json)});
        }
        page_asked_.notify_all();
    }

    // Any thread. The game answers during its next frame.
    std::shared_ptr<ResourceRequest> request_resource(std::string url) {
        auto request = std::make_shared<ResourceRequest>(std::move(url));
        {
            const std::lock_guard<std::mutex> lock(call_queue_mu_);
            pending_resources_.push_back(request);
        }
        page_asked_.notify_all();
        return request;
    }

    // One value of the JSON arguments of `engine.call`. The numbers are Coherent's own type codes
    // (`Binder::GetType`, +0xDC): the game switches on them at 0x56a837.
    struct JsonValue {
        enum class Type : std::uint32_t { null_v = 0, bool_v = 1, number_v = 2, string_v = 3, object_v = 4, array_v = 5 };
        Type type = Type::null_v;
        std::string str;  // the text of a string, or of a number or boolean as written
        double num = 0.0;
        bool boolean = false;
        std::vector<JsonValue> items;   // elements of an array, member values of an object
        std::vector<std::string> keys;  // member names, parallel to `items`
    };

    [[nodiscard]] static std::vector<JsonValue> parse_json_args(const std::string& json) {
        std::size_t i = 0U;
        JsonValue root = parse_json_value(json, i, 0U);
        return root.type == JsonValue::Type::array_v ? std::move(root.items) : std::vector<JsonValue>{};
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
            std::vector<JsonValue> args;
            Reader reader;
            bool capturing;
            std::string result;
            decltype(binder_stack_) stack;
            std::string json;
            std::string event;
            std::vector<GuestAddr> temps;
        };
        Saved saved{std::move(active_call_args_), std::move(reader_),       capturing_call_result_,
                    std::move(call_result_json_), std::move(binder_stack_), binder_json_,
                    pending_event_name_,          std::move(temp_arg_allocs_)};
        temp_arg_allocs_.clear();
        active_call_args_ = parse_json_args(args_json);
        reader_ = {};
        capturing_call_result_ = true;
        call_result_json_.clear();
        binder_stack_.clear();
        binder_stack_.push_back({ContainerKind::event_root, 0U, false});

        const GuestAddr ab_va = ensure_arguments_binder();
        (void)invoke_guest_thiscall(caller, h_va, invoke_fn, {ab_va});

        for (const GuestAddr tmp : temp_arg_allocs_) heap_.free(tmp);
        std::string result = call_result_json_.empty() ? "null" : std::move(call_result_json_);
        active_call_args_ = std::move(saved.args);
        reader_ = std::move(saved.reader);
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
    // See `wait_for_main_menu`. `page_runs`: false while the page cannot answer, such as in the background; that time
    // does not count. `on_no_main_menu` stops the game: to go on could cost the player a save.
    std::chrono::milliseconds main_menu_patience{60'000};
    std::function<bool()> page_runs;
    std::function<void()> on_no_main_menu;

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
            // cdecl: bool URLParse(const char* url, URLComponent* scheme, URLComponent* path, URLComponent* query)
            // URLComponent layout: { const char* begin; int32 len; }, pointing into `url`. As in the DLL
            // (0x10091330): "coui://", then host and path up to '?' or '#', then the rest.
            rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
                const GuestAddr url_va = rt_.stack_arg32(s, 0U);
                const std::string url = url_va != 0U ? arena_.read_cstr(url_va) : std::string{};
                const std::size_t sep = url.find("://");
                s.gpr[0] = sep != std::string::npos ? 1U : 0U;
                if (sep != std::string::npos) {
                    const std::size_t path = sep + 3U;
                    const std::size_t query = std::min(url.find_first_of("?#", path), url.size());
                    const auto put = [&](std::uint32_t arg, std::size_t begin, std::size_t end) {
                        const GuestAddr out = rt_.stack_arg32(s, arg);
                        if (out == 0U) return;
                        arena_.write<std::uint32_t>(out + 0U, url_va + static_cast<std::uint32_t>(begin));
                        arena_.write<std::uint32_t>(out + 4U, static_cast<std::uint32_t>(end - begin));
                    };
                    put(1U, 0U, path);
                    put(2U, path, query);
                    put(3U, query, url.size());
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
    // Where the game is in the arguments it is reading. The pointers go into `active_call_args_`.
    struct Reader {
        const JsonValue* value = nullptr;
        struct Level { const JsonValue* container; std::size_t next_member; };
        std::vector<Level> levels;
        bool at_key = false;  // the next string read is a member name; its value follows
    };

    [[nodiscard]] const JsonValue& read_value() const {
        static const JsonValue none;
        return reader_.value != nullptr ? *reader_.value : none;
    }

    // Enters the array or object at the reader and returns its size.
    std::uint32_t enter_container(JsonValue::Type type) {
        const JsonValue& v = read_value();
        reader_.levels.push_back({&v, 0U});
        reader_.at_key = false;
        return v.type == type ? static_cast<std::uint32_t>(v.items.size()) : 0U;
    }

    void leave_container() {
        if (reader_.levels.empty()) return;
        reader_.value = reader_.levels.back().container;
        reader_.levels.pop_back();
        reader_.at_key = false;
    }

    // The text at the reader. After `MapReadKey` that is the member's name, once.
    std::string read_string() {
        if (reader_.at_key && !reader_.levels.empty()) {
            reader_.at_key = false;
            const auto& level = reader_.levels.back();
            const std::size_t i = level.next_member - 1U;
            return i < level.container->keys.size() ? level.container->keys[i] : std::string{};
        }
        return read_value().str;
    }

    static JsonValue parse_json_value(const std::string& j, std::size_t& i, std::uint32_t depth) {
        using Type = JsonValue::Type;
        const std::size_t n = j.size();
        const auto skip = [&](bool commas) {
            while (i < n && (j[i] == ' ' || j[i] == '\t' || j[i] == '\r' || j[i] == '\n' || (commas && j[i] == ','))) ++i;
        };
        JsonValue v;
        skip(false);
        if (i >= n || depth > 64U) {
            i = n;
            return v;
        }
        if (j[i] == '"') {
            v.type = Type::string_v;
            v.str = parse_json_string(j, i);
        } else if (j[i] == '[' || j[i] == '{') {
            const bool object = j[i] == '{';
            const char close = object ? '}' : ']';
            v.type = object ? Type::object_v : Type::array_v;
            ++i;
            for (skip(true); i < n && j[i] != close; skip(true)) {
                if (object) {
                    if (j[i] != '"') { i = n; break; }
                    std::string key = parse_json_string(j, i);
                    skip(false);
                    if (i >= n || j[i] != ':') { i = n; break; }
                    ++i;
                    v.keys.push_back(std::move(key));
                }
                v.items.push_back(parse_json_value(j, i, depth + 1U));
            }
            if (i < n) ++i;
        } else {
            const std::size_t start = i;
            while (i < n && std::strchr(",]} \t\r\n", j[i]) == nullptr) ++i;
            if (i == start) ++i;  // a stray character: always make progress
            v.str = j.substr(start, i - start);
            if (v.str == "true" || v.str == "false") {
                v.type = Type::bool_v;
                v.boolean = v.str == "true";
                v.num = v.boolean ? 1.0 : 0.0;
            } else if (v.str == "null") {
                v.str.clear();
            } else {
                v.type = Type::number_v;
                v.num = std::strtod(v.str.c_str(), nullptr);
            }
        }
        return v;
    }

    static std::string parse_json_string(const std::string& j, std::size_t& i) {
        std::string out;
        const std::size_t n = j.size();
        const auto hex4 = [&](std::size_t at) -> std::uint32_t {
            return at + 4U <= n ? static_cast<std::uint32_t>(std::strtoul(j.substr(at, 4U).c_str(), nullptr, 16)) : 0xFFFDU;
        };
        for (++i; i < n && j[i] != '"'; ++i) {
            if (j[i] != '\\' || i + 1U >= n) {
                out.push_back(j[i]);
                continue;
            }
            switch (j[++i]) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u': {
                    std::uint32_t cp = hex4(i + 1U);
                    i += 4U;
                    if (cp >= 0xD800U && cp < 0xDC00U && i + 2U < n && j[i + 1U] == '\\' && j[i + 2U] == 'u') {
                        cp = 0x10000U + ((cp - 0xD800U) << 10U) + ((hex4(i + 3U) - 0xDC00U) & 0x3FFU);
                        i += 6U;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: out.push_back(j[i]); break;
            }
        }
        if (i < n) ++i;
        return out;
    }

    static void append_utf8(std::string& out, std::uint32_t cp) {
        if (cp < 0x80U) {
            out.push_back(static_cast<char>(cp));
            return;
        }
        const std::uint32_t tail = cp < 0x800U ? 1U : cp < 0x10000U ? 2U : 3U;
        out.push_back(static_cast<char>((tail == 1U ? 0xC0U : tail == 2U ? 0xE0U : 0xF0U) | (cp >> (6U * tail))));
        for (std::uint32_t k = tail; k-- > 0U;) out.push_back(static_cast<char>(0x80U | ((cp >> (6U * k)) & 0x3FU)));
    }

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
    // to a no-op that pops `arg_bytes[slot]` (0 if not given), then overrides verified active slots.
    GuestAddr alloc_vtable_object(const char* class_name,
                                  const std::unordered_map<std::uint32_t, Runtime::ImportShim>& slot_handlers,
                                  std::initializer_list<std::uint8_t> arg_bytes = {}) {
        const GuestAddr vtbl_va = heap_.alloc(kMaxVtableSlots * 4U, true);
        const GuestAddr obj_va = heap_.alloc(16U, true);
        if (vtbl_va == 0U || obj_va == 0U) return 0U;

        const bool trace = (std::getenv("OBS_TRACE_VTABLE") != nullptr);
        for (std::uint32_t i = 0; i < kMaxVtableSlots; ++i) {
            const std::uint32_t off = i * 4U;
            const std::uint32_t pops = i < arg_bytes.size() ? *(arg_bytes.begin() + i) : 0U;
            const std::uint32_t stub = rt_.register_stub([this, class_name, off, trace, pops](CpuState& s, GuestArena&) {
                if (trace) {
                    const std::uint32_t ret = arena_.read<std::uint32_t>(s.gpr[4]);
                    std::fprintf(stderr, "[vtable] %s+0x%02x ret=0x%08x\n", class_name, off, ret);
                }
                s.gpr[0] = 0U;
                rt_.return_from_import(s, pops);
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
            const std::uint32_t i = rt_.stack_arg32(s, 0U);
            reader_ = {};
            if (i < active_call_args_.size()) reader_.value = &active_call_args_[i];
            s.gpr[0] = ensure_binder();
            rt_.return_from_import(s, 4U);
        };
        // ArgumentsBinder +0x08 (0x56a9e1, 0x56ae17): Binder* ResultBegin() (0 args). The game also asks
        // this binder for the number of arguments (+0xE0). Null would mean that no result is wanted.
        slots[0x08U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = ensure_binder();
            rt_.return_from_import(s, 0U);
        };
        // ArgumentsBinder +0x0C (0x56aba3, 0x56ae2b): void ResultEnd() (0 args)
        slots[0x0CU] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = 0U;
            rt_.return_from_import(s, 0U);
        };
        // ArgumentsBinder +0x10 (verified at 0x56ea07 & 0x56eb09): the call has no result (0 args)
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
            if (info_va != 0U && arena_.is_committed(info_va + 0x0CU, 4U)) {
                resource_handler_va_ = arena_.read<std::uint32_t>(info_va + 0x0CU);
            }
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
        // UISystem +0x14 (0x570469, at shutdown): 1 arg
        slots[0x14U] = [this](CpuState& s, GuestArena&) { rt_.return_from_import(s, 4U); };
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
            if (on_advance) on_advance();
            main_menu_opening_ = false;
            in_advance_ = true;
            answer_page(s);
            wait_for_main_menu(s);
            in_advance_ = false;
            rt_.return_from_import(s, 0U);
        };

        ui_system_va_ = alloc_vtable_object("UISystem", slots);
        return ui_system_va_;
    }

    // Game thread: everything the page has asked for so far.
    void answer_page(CpuState& s) {
        std::deque<PendingJsCall> batch;
        std::deque<std::shared_ptr<ResourceRequest>> resources;
        {
            const std::lock_guard<std::mutex> lock(call_queue_mu_);
            batch.swap(pending_js_calls_);
            resources.swap(pending_resources_);
        }
        for (const auto& call : batch) {
            if (s.unwind_esp != 0U) break;
            if (call.args_json.starts_with("[" + main_menu_id_) && call.args_json.find("\"onScreenShown\"") != std::string::npos) {
                ++main_menus_shown_;
            }
            const std::string res = dispatch_js_call(s, call.name, call.args_json);
            if (on_resolve_call) on_resolve_call(call.call_id, res);
        }
        for (const auto& request : resources) {
            if (s.unwind_esp == 0U) serve_resource(s, *request);
            request->finish(false, {});  // no-op if it was answered
        }
    }

    // In the original the page runs inside the game: `MainMenuScreen.show` answers "onScreenShown" before
    // `TriggerEvent` returns, and that answer ends the campaign's world. Here the page answers some frames later. The
    // main menu has already emptied the company by then, so the old world's next update would see a company with no
    // men, declare the campaign lost and, in Ironman, delete the save that "Save & Quit" has just written.
    // So a campaign that is left for the main menu goes no further until the page has answered.
    void wait_for_main_menu(CpuState& s) {
        if (!main_menu_opening_) return;
        const bool left_campaign = main_menus_shown_ != 0U;  // the first one of a game has none before it
        auto give_up = std::chrono::steady_clock::now() + main_menu_patience;
        while (main_menus_shown_ == shown_before_main_menu_ && s.unwind_esp == 0U && !rt_.stopping()) {
            {
                std::unique_lock<std::mutex> lock(call_queue_mu_);
                // Short waits: a stop of the game does not wake this one.
                page_asked_.wait_for(lock, std::chrono::milliseconds(50),
                                     [this] { return !pending_js_calls_.empty() || !pending_resources_.empty(); });
            }
            answer_page(s);
            const auto now = std::chrono::steady_clock::now();
            if (page_runs && !page_runs()) {
                give_up = now + main_menu_patience;
            } else if (now >= give_up && main_menus_shown_ == shown_before_main_menu_) {
                std::fprintf(stderr, "[coherent] the page did not show the main menu in time\n");
                if (left_campaign && on_no_main_menu) on_no_main_menu();
                break;
            }
        }
        main_menu_opening_ = false;
    }

    // `ResourceHandler::OnResourceRequest(const ResourceRequestUIGT*, ResourceResponseUIGT*)` (+0x04,
    // 0x54c370). It answers before it returns.
    void serve_resource(CpuState& s, ResourceRequest& request) {
        if (resource_handler_va_ == 0U || !arena_.is_committed(resource_handler_va_, 4U)) return;
        const GuestAddr vtbl = arena_.read<std::uint32_t>(resource_handler_va_);
        if (!arena_.is_committed(vtbl, 8U)) return;
        ensure_resource_objects();
        resource_url_va_ = heap_.alloc_cstr(request.url);
        resource_data_.clear();
        resource_ok_ = false;
        (void)invoke_guest_thiscall(s, resource_handler_va_, arena_.read<std::uint32_t>(vtbl + 4U),
                                    {resource_request_va_, resource_response_va_});
        heap_.free(resource_url_va_);
        resource_url_va_ = 0U;
        request.finish(resource_ok_ && !resource_data_.empty(), std::move(resource_data_));
        resource_data_ = {};
    }

    void ensure_resource_objects() {
        if (resource_request_va_ != 0U) return;
        std::unordered_map<std::uint32_t, Runtime::ImportShim> request;
        // Request +0x00 (0x54c3f3): const char* GetURL()
        request[0x00U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = resource_url_va_;
            rt_.return_from_import(s, 0U);
        };
        resource_request_va_ = alloc_vtable_object("ResourceRequest", request);

        std::unordered_map<std::uint32_t, Runtime::ImportShim> response;
        // Response +0x14 (0x54c678): ReceiveData(const void* data, uint64 size)
        response[0x14U] = [this](CpuState& s, GuestArena&) {
            const GuestAddr data = rt_.stack_arg32(s, 0U);
            const std::uint32_t size = rt_.stack_arg32(s, 1U);
            if (size != 0U && arena_.is_committed(data, size)) {
                const auto* bytes = static_cast<const std::uint8_t*>(arena_.guest_ptr(data));
                resource_data_.insert(resource_data_.end(), bytes, bytes + size);
            }
            rt_.return_from_import(s, 12U);
        };
        // Response +0x1C (0x54c67f): SignalSuccess()
        response[0x1CU] = [this](CpuState& s, GuestArena&) {
            resource_ok_ = true;
            rt_.return_from_import(s, 0U);
        };
        // +0x04 SetStatus(int), +0x08 SetExpectedLength(uint64), +0x10 SetMimeType(const char*),
        // +0x20 SignalFailure(), +0x24 Release()
        resource_response_va_ = alloc_vtable_object("ResourceResponse", response, {0, 4, 8, 0, 4, 12, 0, 0, 0, 0});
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
        // +0x14 (0x5794e7, at shutdown): 5 args
        slots[0x14U] = [this](CpuState& s, GuestArena&) { rt_.return_from_import(s, 20U); };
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
        // View +0x18 (verified at 0x5705e7): Resize(unsigned width, unsigned height)
        slots[0x18U] = [this](CpuState& s, GuestArena&) {
            const std::uint32_t w = rt_.stack_arg32(s, 0U);
            const std::uint32_t h = rt_.stack_arg32(s, 1U);
            if (on_resize_view) on_resize_view(w, h);
            rt_.return_from_import(s, 8U);
        };
        // View +0x1C (0x56cc4b): KeyEvent(const KeyEventData&), +0x20 (0x56cb95): MouseEvent(const
        // MouseEventData&). The page gets its input from Android, but the argument must be removed: else
        // the game's listener returns with shifted registers.
        slots[0x1CU] = [this](CpuState& s, GuestArena&) { rt_.return_from_import(s, 4U); };
        slots[0x20U] = [this](CpuState& s, GuestArena&) { rt_.return_from_import(s, 4U); };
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
                // `{-1:0}` is no JavaScript, and with it the whole message would be lost.
                dst += json_token.starts_with('"') ? json_token : '"' + json_token + '"';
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
        constexpr std::string_view kMainMenuIs = R"(["MainMenuScreen","","onConnection",)";
        if (name == "callFromSQ" && json_args.starts_with(kMainMenuIs)) {
            main_menu_id_ = json_args.substr(kMainMenuIs.size());
            if (!main_menu_id_.empty()) main_menu_id_.back() = ',';  // as its answers begin
        } else if (name == "callFromSQ" && json_args.starts_with(R"(["MainMenuScreen","","show")")) {
            if (in_advance_) {
                main_menu_opening_ = true;
                shown_before_main_menu_ = main_menus_shown_;
            } else {
                std::fprintf(stderr, "[coherent] the main menu opens outside the page's own frame\n");
            }
        }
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
            const std::string val = read_string();
            const GuestAddr str_va = heap_.alloc_cstr(val);
            if (str_va != 0U) temp_arg_allocs_.push_back(str_va);
            if (out_ptr_va != 0U) arena_.write<std::uint32_t>(out_ptr_va, str_va);
            if (out_len_va != 0U) arena_.write<std::uint32_t>(out_len_va, static_cast<std::uint32_t>(val.size()));
            rt_.return_from_import(s, 8U);
        };
        // Binder +0x48: Read(double*), and the narrower reads that the original builds on it.
        const auto read_number = [this, &slots](std::uint32_t off, auto store) {
            slots[off] = [this, store](CpuState& s, GuestArena&) {
                store(rt_.stack_arg32(s, 0U), read_value().num);
                rt_.return_from_import(s, 4U);
            };
        };
        const auto to_int = [](double d) {  // `cvttsd2si`, without its undefined cases
            return d > -9.2e18 && d < 9.2e18 ? static_cast<std::int64_t>(d) : std::int64_t{0};
        };
        read_number(0x48U, [this](GuestAddr p, double d) { arena_.write<double>(p, d); });
        read_number(0x4CU, [this](GuestAddr p, double d) { arena_.write<float>(p, static_cast<float>(d)); });
        for (const std::uint32_t off : {0x50U, 0x54U}) {
            read_number(off, [this, to_int](GuestAddr p, double d) { arena_.write<std::uint8_t>(p, static_cast<std::uint8_t>(to_int(d))); });
        }
        for (const std::uint32_t off : {0x58U, 0x5CU}) {
            read_number(off, [this, to_int](GuestAddr p, double d) { arena_.write<std::int64_t>(p, to_int(d)); });
        }
        for (const std::uint32_t off : {0x60U, 0x64U, 0x68U, 0x6CU}) {
            read_number(off, [this, to_int](GuestAddr p, double d) { arena_.write<std::uint32_t>(p, static_cast<std::uint32_t>(to_int(d))); });
        }
        // Binder +0x70 (0x56a890): Read(bool*)
        slots[0x70U] = [this](CpuState& s, GuestArena&) {
            arena_.write<std::uint8_t>(rt_.stack_arg32(s, 0U), read_value().boolean ? 1U : 0U);
            rt_.return_from_import(s, 4U);
        };
        // Binder +0xC4 / +0xC8 / +0xCC (0x56a617 ..): unsigned ArrayBegin(), ArrayElement(i), ArrayEnd()
        slots[0xC4U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = enter_container(JsonValue::Type::array_v);
            rt_.return_from_import(s, 0U);
        };
        slots[0xC8U] = [this](CpuState& s, GuestArena&) {
            const std::uint32_t i = rt_.stack_arg32(s, 0U);
            const JsonValue* in = reader_.levels.empty() ? nullptr : reader_.levels.back().container;
            reader_.value = in != nullptr && i < in->items.size() ? &in->items[i] : nullptr;
            rt_.return_from_import(s, 4U);
        };
        // Binder +0xD0 / +0xD4 / +0xD8 (0x56a327 ..): unsigned MapBegin(), next member, MapEnd(). After
        // +0xD4 the game reads the member's name as a string and then its value.
        slots[0xD0U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = enter_container(JsonValue::Type::object_v);
            rt_.return_from_import(s, 0U);
        };
        slots[0xD4U] = [this](CpuState& s, GuestArena&) {
            if (!reader_.levels.empty()) {
                auto& level = reader_.levels.back();
                const std::size_t i = level.next_member++;
                reader_.value = i < level.container->items.size() ? &level.container->items[i] : nullptr;
                reader_.at_key = true;
            }
            rt_.return_from_import(s, 0U);
        };
        for (const std::uint32_t off : {0xCCU, 0xD8U}) {
            slots[off] = [this](CpuState& s, GuestArena&) {
                leave_container();
                rt_.return_from_import(s, 0U);
            };
        }
        // Binder +0xDC (0x56a82c): type of the next value; +0xE0 (0x56a9f0): number of arguments
        slots[0xDCU] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = static_cast<std::uint32_t>(read_value().type);
            rt_.return_from_import(s, 0U);
        };
        slots[0xE0U] = [this](CpuState& s, GuestArena&) {
            s.gpr[0] = static_cast<std::uint32_t>(active_call_args_.size());
            rt_.return_from_import(s, 0U);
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

        // Argument bytes of every slot, from the `ret N` of the methods in CoherentUIGT.dll.
        binder_va_ = alloc_vtable_object("Binder", slots, {
            4, 0, 0, 4, 4, 4, 8, 4, 4, 4, 8, 8, 4, 4, 4, 4,    // +0x00 .. +0x3C
            4, 8, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 8, 0, 0,    // +0x40 .. +0x7C
            8, 4, 8, 4, 4, 0, 16, 4, 0, 4, 0, 0, 0, 0, 0, 0,   // +0x80 .. +0xBC
            4, 0, 4, 0, 0, 0, 0, 0, 0, 8, 0, 0});              // +0xC0 .. +0xEC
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
    GuestAddr resource_handler_va_ = 0U;
    GuestAddr resource_request_va_ = 0U;
    GuestAddr resource_response_va_ = 0U;
    GuestAddr resource_url_va_ = 0U;
    std::vector<std::uint8_t> resource_data_;
    bool resource_ok_ = false;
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
    std::vector<JsonValue> active_call_args_;
    Reader reader_;
    std::vector<GuestAddr> temp_arg_allocs_;
    std::mutex call_queue_mu_;
    std::condition_variable page_asked_;
    // Game thread only, see `wait_for_main_menu`.
    bool in_advance_ = false;
    bool main_menu_opening_ = false;
    std::string main_menu_id_;  // how the page names it in its answers, with a comma; any screen while it is empty
    std::uint32_t main_menus_shown_ = 0U;
    std::uint32_t shown_before_main_menu_ = 0U;
    std::deque<PendingJsCall> pending_js_calls_;
    std::deque<std::shared_ptr<ResourceRequest>> pending_resources_;
    std::unordered_map<std::string, CoherentBoundHandler> bound_handlers_;
    std::vector<CoherentTriggeredEvent> triggered_events_;
};

}  // namespace obs::recomp::shim
