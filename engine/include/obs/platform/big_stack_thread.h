// A joinable thread with a chosen stack size.
//
// Translated guest functions nest on the host stack as deeply as the original program did on its
// own. Linux gives a new thread 8 MiB, Android only about 1 MiB, which `std::thread` cannot change.
#pragma once

#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <system_error>
#include <thread>
#include <utility>

#if !defined(_WIN32)
#include <pthread.h>
#endif

namespace obs::platform {

class BigStackThread {
public:
    static constexpr std::size_t kDefaultStack = 16U * 1024U * 1024U;

    BigStackThread() = default;

    // Throws std::system_error when the thread cannot be created, like std::thread.
    explicit BigStackThread(std::function<void()> body, std::size_t stack_bytes = kDefaultStack) {
#if defined(_WIN32)
        (void)stack_bytes;
        thread_ = std::thread(std::move(body));
#else
        auto owned = std::make_unique<std::function<void()>>(std::move(body));
        pthread_attr_t attr;
        int rc = pthread_attr_init(&attr);
        if (rc == 0) {
            rc = pthread_attr_setstacksize(&attr, stack_bytes);
            if (rc == 0) rc = pthread_create(&thread_, &attr, &BigStackThread::entry, owned.get());
            (void)pthread_attr_destroy(&attr);
        }
        if (rc != 0) throw std::system_error(rc, std::generic_category(), "pthread_create");
        (void)owned.release();  // now belongs to the thread
        joinable_ = true;
#endif
    }

    BigStackThread(const BigStackThread&) = delete;
    BigStackThread& operator=(const BigStackThread&) = delete;

    BigStackThread(BigStackThread&& o) noexcept { swap(o); }
    BigStackThread& operator=(BigStackThread&& o) noexcept {
        if (joinable()) std::terminate();
        swap(o);
        return *this;
    }
    ~BigStackThread() {
        if (joinable()) std::terminate();
    }

    [[nodiscard]] bool joinable() const noexcept {
#if defined(_WIN32)
        return thread_.joinable();
#else
        return joinable_;
#endif
    }

    void join() {
#if defined(_WIN32)
        thread_.join();
#else
        (void)pthread_join(thread_, nullptr);
        joinable_ = false;
#endif
    }

private:
    void swap(BigStackThread& o) noexcept {
        std::swap(thread_, o.thread_);
#if !defined(_WIN32)
        std::swap(joinable_, o.joinable_);
#endif
    }

#if defined(_WIN32)
    std::thread thread_;
#else
    static void* entry(void* arg) {
        const std::unique_ptr<std::function<void()>> body(static_cast<std::function<void()>*>(arg));
        (*body)();
        return nullptr;
    }

    pthread_t thread_{};
    bool joinable_ = false;
#endif
};

}  // namespace obs::platform
