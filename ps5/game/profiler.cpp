// SPDX-License-Identifier: GPL-3.0-or-later
// A sampling profiler for the console, for diagnosis only (MHF_PROFILE=1 in /data/mhforever/env.txt): every
// millisecond of CPU time the process uses, SIGPROF stops the thread that used it and its instruction address is kept.
// MHF_PROFILE_FROM (seconds, default 60) and MHF_PROFILE_FOR (default 30) choose the window; then the addresses go to
// /data/mhforever/profile.txt, one "address thread" per line, with the address of mhf_profile_anchor first so the Mac
// can place them in the title's ELF (ps5/tools/profile.py).
#include "title_log.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <pthread.h>
#include <sys/time.h>
#include <thread>
#include <string>
#include <ucontext.h>
#include <ctime>
#include <sched.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

using mhf::ps5::tlog;

namespace {

constexpr std::size_t kSamples = 1u << 19;
struct Sample {
    std::uint64_t rip;
    std::uint64_t thread;
    std::uint64_t top; // the word at the top of the stack: in a leaf function (memcpy) where it returns to
};
Sample g_samples[kSamples];
std::atomic<std::size_t> g_count{0};

void on_prof(int, siginfo_t *, void *ctx) {
    const std::size_t i = g_count.fetch_add(1, std::memory_order_relaxed);
    if (i >= kSamples) return;
    const auto *uc = static_cast<const ucontext_t *>(ctx);
    g_samples[i] = {static_cast<std::uint64_t>(uc->uc_mcontext.mc_rip),
                    static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(pthread_self())),
                    *reinterpret_cast<const std::uint64_t *>(uc->uc_mcontext.mc_rsp)};
}

void set_timer(long usec) {
    itimerval t{};
    t.it_interval.tv_usec = usec;
    t.it_value.tv_usec = usec;
    setitimer(ITIMER_PROF, &t, nullptr);
}

} // namespace

extern "C" void mhf_profile_anchor() {}

namespace {

#define MHF_SYM(f) {#f, reinterpret_cast<std::uintptr_t>(&f)}
std::vector<std::pair<const char *, std::uintptr_t>> system_functions() {
    return {
        MHF_SYM(clock_gettime), MHF_SYM(gettimeofday), MHF_SYM(nanosleep), MHF_SYM(usleep), MHF_SYM(sched_yield),
        MHF_SYM(pthread_mutex_lock), MHF_SYM(pthread_mutex_unlock), MHF_SYM(pthread_mutex_trylock),
        MHF_SYM(pthread_cond_wait), MHF_SYM(pthread_cond_timedwait), MHF_SYM(pthread_cond_signal),
        MHF_SYM(pthread_cond_broadcast), MHF_SYM(pthread_self), MHF_SYM(pthread_create), MHF_SYM(pthread_join),
        MHF_SYM(pthread_getspecific), MHF_SYM(pthread_setspecific), MHF_SYM(pthread_once),
        MHF_SYM(mmap), MHF_SYM(munmap), MHF_SYM(mprotect), MHF_SYM(madvise), MHF_SYM(getpid), MHF_SYM(ioctl),
        MHF_SYM(read), MHF_SYM(write), MHF_SYM(sendto), MHF_SYM(open), MHF_SYM(close), MHF_SYM(sigprocmask),
        MHF_SYM(memcpy), MHF_SYM(memmove), MHF_SYM(memset), MHF_SYM(memcmp), MHF_SYM(strlen), MHF_SYM(malloc),
        MHF_SYM(free), MHF_SYM(calloc), MHF_SYM(realloc), MHF_SYM(posix_memalign), MHF_SYM(aligned_alloc),
        MHF_SYM(qsort), MHF_SYM(vsnprintf), MHF_SYM(sqrtf), MHF_SYM(sinf), MHF_SYM(cosf), MHF_SYM(powf),
        MHF_SYM(floorf), MHF_SYM(ceilf), MHF_SYM(lroundf), MHF_SYM(atan2f), MHF_SYM(fmodf), MHF_SYM(expf),
        MHF_SYM(logf),
    };
}
#undef MHF_SYM

} // namespace

void mhf_profile_start(const char *data_dir) {
    if (std::getenv("MHF_PROFILE") == nullptr) return;
    const double from = std::getenv("MHF_PROFILE_FROM") ? std::atof(std::getenv("MHF_PROFILE_FROM")) : 60.0;
    const double length = std::getenv("MHF_PROFILE_FOR") ? std::atof(std::getenv("MHF_PROFILE_FOR")) : 30.0;
    struct sigaction sa{};
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPROF, &sa, nullptr) != 0) {
        tlog("profile: no SIGPROF handler");
        return;
    }
    const std::string path = std::string(data_dir) + "/profile.txt";
    std::thread([from, length, path] {
        std::this_thread::sleep_for(std::chrono::duration<double>(from));
        tlog("profile: sampling for %.0f s", length);
        set_timer(1000);
        std::this_thread::sleep_for(std::chrono::duration<double>(length));
        set_timer(0);
        const std::size_t n = std::min(g_count.load(), kSamples);
        if (FILE *f = std::fopen(path.c_str(), "w")) {
            std::fprintf(f, "anchor %llx\n", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(&mhf_profile_anchor)));
            // Where the system's own functions are in this process, to name samples outside the title.
            for (const auto &[name, at] : system_functions())
                std::fprintf(f, "sym %llx %s\n", static_cast<unsigned long long>(at), name);
            for (std::size_t i = 0; i < n; ++i) {
                std::fprintf(f, "%llx %llx %llx\n", static_cast<unsigned long long>(g_samples[i].rip),
                             static_cast<unsigned long long>(g_samples[i].thread),
                             static_cast<unsigned long long>(g_samples[i].top));
            }
            std::fclose(f);
        }
        tlog("profile: %zu samples in %s", n, path.c_str());
        mhf::ps5::title_log_flush();
    }).detach();
}
