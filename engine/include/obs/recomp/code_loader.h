// POSIX/Android ELF shared-object loader for LLD-emitted translated batches (adapted from OpenWSE2).

#pragma once

#include <cerrno>
#include <cstring>
#include <string>

#ifndef _WIN32
#include <dlfcn.h>
#include <sys/stat.h>
#endif

namespace obs::recomp {

class LoadedCode {
public:
    LoadedCode() = default;
    LoadedCode(const LoadedCode&) = delete;
    LoadedCode& operator=(const LoadedCode&) = delete;

    LoadedCode(LoadedCode&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }
    LoadedCode& operator=(LoadedCode&& other) noexcept {
        if (this != &other) {
            unload();
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }

    ~LoadedCode() { unload(); }

    bool load_file(const std::string& path, std::string* error = nullptr) {
        unload();
#ifndef _WIN32
        (void)::chmod(path.c_str(), 0555);
        handle_ = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle_ == nullptr) {
            if (error != nullptr) {
                const char* e = ::dlerror();
                *error = std::string("dlopen failed for ") + path + ": " + (e != nullptr ? e : "unknown");
            }
            return false;
        }
        return true;
#else
        if (error != nullptr) *error = "dlopen unsupported on Win32 host for " + path;
        return false;
#endif
    }

    void unload() noexcept {
#ifndef _WIN32
        if (handle_ != nullptr) {
            ::dlclose(handle_);
            handle_ = nullptr;
        }
#endif
    }

    [[nodiscard]] void* symbol(const char* name) const noexcept {
#ifndef _WIN32
        return handle_ != nullptr ? ::dlsym(handle_, name) : nullptr;
#else
        (void)name;
        return nullptr;
#endif
    }

    [[nodiscard]] bool is_loaded() const noexcept { return handle_ != nullptr; }

private:
    void* handle_ = nullptr;
};

}  // namespace obs::recomp
