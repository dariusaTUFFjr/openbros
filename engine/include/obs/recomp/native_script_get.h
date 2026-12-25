// Native version of `SQVM::Get` (0x58F110) for tables: how scripts read a value by its name, and with it the hottest
// lookup of the script engine. A table that does not have the name asks its parents, one after the other. The original
// calls itself for each of them and lets every one that does not have it either write an error text, which nobody
// reads when a later step finds the name. This walks through the parents at once and writes the text only at the end.
// Handlers that a script gives a table (`_get`) still run as the original runs them, and whatever is no table is left
// to the original. Only packages prepared with translator version 10 or later call it: older ones keep their own.

#pragma once

#include <atomic>
#include <cstdint>
#include <initializer_list>

#include "obs/recomp/game_versions.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/native_sprite_quad.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::native_script_get {

namespace detail {

using native_sprite_quad::detail::Memory;

inline constexpr GuestAddr kGet = kScriptGet;           // GOG 1.5.2.3; `install` looks whether it is there
inline constexpr GuestAddr kAskParents = 0x0058F430U;   // `FallBackGet`: parents, then the handler of the table
inline constexpr GuestAddr kNoSuchName = 0x00589240U;   // `Raise_IdxError`
inline constexpr GuestAddr kTableMethods = 0x0062EBC4U;
inline constexpr GuestAddr kInAskParents = 0x0058F4B6U;  // where `kAskParents` goes on after asking a parent

inline constexpr std::uint32_t kNull = 0x01000001U;
inline constexpr std::uint32_t kBool = 0x01000008U;
inline constexpr std::uint32_t kInteger = 0x05000002U;
inline constexpr std::uint32_t kFloat = 0x05000004U;
inline constexpr std::uint32_t kString = 0x08000010U;
inline constexpr std::uint32_t kWeakReference = 0x08010000U;
inline constexpr std::uint32_t kTable = 0x0A000020U;
inline constexpr std::uint32_t kCounted = 0x08000000U;  // values of these types count their users

// An `SQObjectPtr`. In a table each is followed by its name and the next entry with the same place.
struct Value {
    std::uint32_t type;
    std::uint32_t data;
};

struct Name {
    Value value;
    std::uint32_t hash;
};

inline std::atomic<GuestFn> g_original{nullptr};
inline std::atomic<GuestFn> g_ask_parents{nullptr};
inline std::atomic<GuestFn> g_no_such_name{nullptr};

[[nodiscard]] inline Name name_of(const Memory& m, Value v) {
    if (v.type == kString) return {v, m.get(v.data + 0x18U)};
    if (v.type == kInteger || v.type == kBool) return {v, v.data};
    return {v, static_cast<std::uint32_t>(static_cast<std::int32_t>(v.data) >> 3)};
}

// The entry of `name` in this table alone, or 0. An `SQTable` has its entries at +0x20 and their number, a power of
// two, at +0x24.
[[nodiscard]] inline GuestAddr find(const Memory& m, GuestAddr table, const Name& name) {
    GuestAddr entry = m.get(table + 0x20U) + ((m.get(table + 0x24U) - 1U) & name.hash) * 20U;
    do {
        if (m.get(entry + 0x0CU) == name.value.data && m.get(entry + 8U) == name.value.type) return entry;
        entry = m.get(entry + 0x10U);
    } while (entry != 0U);
    return 0U;
}

// Calls guest code, which removes its arguments. False if control went elsewhere: then return at once.
inline bool call(CpuState* s, const Memory& m, GuestFn fn, GuestAddr self, GuestAddr back,
                 std::initializer_list<std::uint32_t> arguments) {
    for (auto it = arguments.end(); it != arguments.begin();) m.put(s->gpr[4] -= 4U, *--it);
    m.put(s->gpr[4] -= 4U, back);
    s->gpr[1] = self;
    const GuestAddr slot = s->gpr[4];
    fn(s);
    return s->eip == back || s->hooks->bad_return(s, back, slot) != 0U;
}

inline void finish(CpuState* s, const Memory& m, bool found) {
    s->gpr[0] = found ? 1U : 0U;
    s->eip = m.get(s->gpr[4]);
    s->gpr[4] += 0x18U;
}

// Ends the call with the value of `entry` in `to`.
inline void finish_with(CpuState* s, const Memory& m, GuestAddr entry, GuestAddr to) {
    Value v = m.get<Value>(entry);
    if (v.type == kWeakReference) v = m.get<Value>(v.data + 0x0CU);
    const Value old = m.get<Value>(to);
    m.put(to, v);
    if ((v.type & kCounted) != 0U) m.put(v.data + 4U, m.get(v.data + 4U) + 1U);
    if ((old.type & kCounted) != 0U) {
        const std::uint32_t users = m.get(old.data + 4U) - 1U;
        m.put(old.data + 4U, users);
        if (users == 0U) {
            constexpr GuestAddr kBack = 0x00595A83U;
            m.put(s->gpr[4] -= 4U, kBack);
            s->gpr[1] = old.data;
            const GuestAddr slot = s->gpr[4];
            s->hooks->dispatch(s, m.get(m.get(old.data) + 4U));
            if (s->eip != kBack && s->hooks->bad_return(s, kBack, slot) == 0U) return;
        }
    }
    finish(s, m, true);
}

// bool SQVM::Get(const SQObjectPtr& self, const SQObjectPtr& key, SQObjectPtr& to, bool raw, int self_index), `this`
// in ecx. A `self_index` of 0 stands for "the name was written alone": then the root table is asked too.
inline void get(CpuState* s) {
    const Memory m(*s);
    const GuestAddr esp = s->gpr[4];
    const GuestAddr vm = s->gpr[1];
    const GuestAddr self = m.get(esp + 4U);
    const GuestAddr key = m.get(esp + 8U);
    const GuestAddr to = m.get(esp + 0x0CU);
    const Value object = m.get<Value>(self);
    const Value asked = m.get<Value>(key);
    if (object.type != kTable || asked.type == kNull || asked.type == kFloat || m.get<std::uint8_t>(esp + 0x10U) != 0U ||
        m.get(object.data) != kTableMethods) {
        g_original.load(std::memory_order_relaxed)(s);
        return;
    }
    m.prefetch(object.data + 0x18U);
    const Name name = name_of(m, asked);
    const GuestAddr first_parent = m.get(object.data + 0x18U);
    if (first_parent != 0U) m.prefetch(first_parent + 0x18U);
    for (GuestAddr table = object.data; table != 0U; table = m.get(table + 0x18U)) {
        if (const GuestAddr entry = find(m, table, name); entry != 0U) return finish_with(s, m, entry, to);
    }

    const GuestAddr shared = m.get(vm + 0x8CU);
    if (first_parent != 0U) {
        // The handlers' names lie in a list, where number 7 is `_get`.
        const Name handler = name_of(m, m.get<Value>(m.get(m.get(shared)) + 7U * 8U));
        GuestAddr parent = first_parent;
        while (parent != 0U && find(m, parent, handler) == 0U) parent = m.get(parent + 0x18U);
        if (parent != 0U) {
            if (!call(s, m, g_ask_parents.load(std::memory_order_relaxed), vm, 0x0058F23FU, {self, key, to})) return;
            if (s->gpr[0] == 0U) return finish(s, m, true);
            if (s->gpr[0] == 2U) return finish(s, m, false);
        }
    }
    // What every table can do, like `len`.
    if (const GuestAddr entry = find(m, m.get(shared + 0x54U), name); entry != 0U) return finish_with(s, m, entry, to);
    if (m.get(esp + 0x14U) == 0U) {
        if (const GuestAddr entry = find(m, m.get(vm + 0x34U), name); entry != 0U) return finish_with(s, m, entry, to);
    }
    // `kAskParents` goes on to ask others, and whoever finds nothing at the end writes the text.
    if (m.get(esp) != kInAskParents &&
        !call(s, m, g_no_such_name.load(std::memory_order_relaxed), vm, 0x0058F286U, {key})) {
        return;
    }
    finish(s, m, false);
}

}  // namespace detail

// Call after the translated code is loaded. Does nothing if other code is at the functions' places.
inline bool install(Runtime& rt, GuestArena& arena) {
    using namespace detail;
    struct Part {
        GuestAddr begin, end;
        std::uint64_t hash;
    };
    static constexpr Part kParts[] = {
        {kGet, 0x0058F425U, 0xB6D6D30F1E98AAD2ULL},           // with `InvokeDefaultDelegate`
        {kAskParents, 0x0058F600U, 0xB4C84333608F0D2FULL},
        {kNoSuchName, 0x005892C0U, 0xE7390FCB0A9C2376ULL},
        {0x005916B0U, 0x005916E0U, 0x49F7802F1B74078DULL},    // `SQDelegable::GetMetaMethod`
        {0x005959B0U, 0x00595A8DU, 0x8AB504B874A0B2FAULL},    // `SQTable::Get`
    };
    for (const Part& part : kParts) {
        if (!arena.is_committed(part.begin, part.end - part.begin) ||
            native_sprite_quad::detail::code_hash(arena, part.begin, part.end) != part.hash) {
            return false;
        }
    }
    const GuestFn original = rt.find(kGet);
    const GuestFn ask_parents = rt.find(kAskParents);
    const GuestFn no_such_name = rt.find(kNoSuchName);
    if (original == nullptr || ask_parents == nullptr || no_such_name == nullptr) return false;
    if (original == &get) return true;
    g_original.store(original, std::memory_order_release);
    g_ask_parents.store(ask_parents, std::memory_order_release);
    g_no_such_name.store(no_such_name, std::memory_order_release);
    rt.replace(kGet, &get);
    return true;
}

}  // namespace obs::recomp::native_script_get
