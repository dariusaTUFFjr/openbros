// Measures where the game's threads spend their time, for phones that do not let `simpleperf` near an app.
// Every 2 ms another thread interrupts them and notes where they are, also while they wait.
// Only runs if `<dir>` exists. Writes `<dir>/samples.bin` (records of `Sample`) and `<dir>/maps.txt`.
#pragma once

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__ANDROID__) && defined(__aarch64__)
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <ucontext.h>
#include <unistd.h>
#endif

namespace obs::platform {

class ThreadSampler {
public:
    struct Sample {
        std::uint64_t ms = 0U;  // wall clock, with the thread's id in the upper 16 bits
        std::uint64_t pc = 0U;
        std::uint64_t lr = 0U;  // return address
        std::uint64_t up = 0U;  // the one of the frame above, if the code keeps a frame pointer
    };

#if defined(__ANDROID__) && defined(__aarch64__)
    // Another thread of the game starts (`running`) or ends. Does nothing while no sampler runs.
    static void on_thread(bool running) {
        ThreadSampler* self = active_.load(std::memory_order_acquire);
        if (self == nullptr) return;
        const std::lock_guard<std::mutex> lock(self->mu_);
        if (running) {
            self->tids_.push_back(::gettid());
        } else {
            std::erase(self->tids_, ::gettid());
        }
    }

    // Samples the calling thread until the returned object is destroyed. Null if there is no `dir`.
    static std::unique_ptr<ThreadSampler> start_if_wanted(const std::string& dir) {
        struct stat st {};
        if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return nullptr;
        return std::unique_ptr<ThreadSampler>(new ThreadSampler(dir));
    }

    ~ThreadSampler() {
        stop_.store(true, std::memory_order_release);
        thread_.join();
        active_.store(nullptr, std::memory_order_release);
    }
    ThreadSampler(const ThreadSampler&) = delete;
    ThreadSampler& operator=(const ThreadSampler&) = delete;

private:
    static constexpr std::size_t kRing = 65536U;

    explicit ThreadSampler(std::string dir)
        : dir_(std::move(dir)), ring_(kRing), pid_(::getpid()), tids_{::gettid()} {
        active_.store(this, std::memory_order_release);
        struct sigaction sa {};
        sa.sa_sigaction = &ThreadSampler::on_signal;
        sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
        (void)sigaction(SIGPROF, &sa, nullptr);
        thread_ = std::thread([this] { run(); });
    }

    static void on_signal(int, siginfo_t*, void* context) {
        ThreadSampler* self = active_.load(std::memory_order_acquire);
        if (self == nullptr) return;
        const auto& m = static_cast<const ucontext_t*>(context)->uc_mcontext;
        // Read through the kernel: not every function uses x29 as a frame pointer.
        std::uint64_t up = 0U;
        iovec to{&up, sizeof(up)};
        iovec from{reinterpret_cast<void*>(m.regs[29] + 8U), sizeof(up)};
        const int saved_errno = errno;
        if (::process_vm_readv(self->pid_, &to, 1U, &from, 1U, 0U) != static_cast<ssize_t>(sizeof(up))) up = 0U;
        const std::uint64_t tid = static_cast<std::uint64_t>(::gettid()) << 48U;
        errno = saved_errno;
        const std::size_t n = self->written_.fetch_add(1U, std::memory_order_acq_rel);
        self->ring_[n % kRing] = {self->now_.load(std::memory_order_relaxed) | tid, m.pc, m.regs[30], up};
    }

    void run() {
        std::FILE* out = std::fopen((dir_ + "/samples.bin").c_str(), "wb");
        std::size_t saved = 0U;
        for (std::uint32_t tick = 0U; !stop_.load(std::memory_order_acquire); ++tick) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            now_.store(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                      std::chrono::system_clock::now().time_since_epoch())
                                                      .count()),
                       std::memory_order_relaxed);
            {
                const std::lock_guard<std::mutex> lock(mu_);
                for (const int tid : tids_) (void)::syscall(SYS_tgkill, pid_, tid, SIGPROF);
            }
            if (tick % 500U != 499U || out == nullptr) continue;
            for (const std::size_t end = written_.load(std::memory_order_acquire); saved < end; ++saved) {
                (void)std::fwrite(&ring_[saved % kRing], sizeof(Sample), 1U, out);
            }
            (void)std::fflush(out);
            if (tick % 5000U == 4999U) save_maps();
        }
        if (out != nullptr) (void)std::fclose(out);
    }

    void save_maps() const {
        std::FILE* in = std::fopen("/proc/self/maps", "r");
        std::FILE* out = std::fopen((dir_ + "/maps.txt").c_str(), "w");
        char line[1024];
        while (in != nullptr && out != nullptr && std::fgets(line, sizeof(line), in) != nullptr) (void)std::fputs(line, out);
        if (in != nullptr) (void)std::fclose(in);
        if (out != nullptr) (void)std::fclose(out);
    }

    static inline std::atomic<ThreadSampler*> active_{nullptr};
    std::string dir_;
    std::vector<Sample> ring_;
    std::atomic<std::size_t> written_{0U};
    std::atomic<std::uint64_t> now_{0U};
    std::atomic<bool> stop_{false};
    int pid_;
    std::mutex mu_;
    std::vector<int> tids_;
    std::thread thread_;
#else
    static void on_thread(bool) {}
    static std::unique_ptr<ThreadSampler> start_if_wanted(const std::string&) { return nullptr; }
#endif
};

}  // namespace obs::platform
