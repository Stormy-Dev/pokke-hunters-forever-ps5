// MHForever-PS5 diagnosis title (T1): what MHForever's runtime needs from the console, checked one by one, then
// MHForever's own test programs run on the console. Every line goes to /data/mhforever/diag.log (the shell's log) and,
// when built with MHF_LOG_HOST, over UDP to ps5/tools/logrecv.py on the computer.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "check.hpp"
#include "fiber.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <netinet/tcp.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

extern "C" {
void ps5_log(const char *msg);
void ps5_crash_set_step(const char *step);
void ps5_crash_set_udp(int fd, const void *addr, unsigned len);
void ps5_sysinfo(char *buf, size_t len);
void ps5_heapinfo(char *buf, size_t len);
}

#define MHF_DIAG_TEST(name) extern "C++" int mhf_diag_##name##_main();
#include "diag_tests.inc"
#undef MHF_DIAG_TEST

namespace {

int g_udp = -1;
sockaddr_in g_addr{};
std::atomic<unsigned> g_seq{0};
std::mutex g_log_mutex;

void line(const char *text) {
    std::lock_guard lock(g_log_mutex);
    ps5_log(text);
    if (g_udp >= 0) {
        char buf[1200];
        int n = std::snprintf(buf, sizeof buf, "%u %s\n", g_seq++, text);
        if (n > 0) sendto(g_udp, buf, std::min<size_t>(size_t(n), sizeof buf - 1), 0, reinterpret_cast<sockaddr *>(&g_addr), sizeof g_addr);
    }
}

void logf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    line(buf);
}

int g_failures = 0;
void result(bool ok, const char *what, const char *detail = "") {
    if (!ok) ++g_failures;
    logf("%s %s%s%s", ok ? "PASS" : "FAIL", what, *detail ? ": " : "", detail);
}

// stdout and stderr (the test programs' printf) as lines of the log: both point into a pipe that a thread reads.
// (The console's libc has no funopen, and dup2 onto fd 1/2 may be refused: the FILE pointers are replaced instead.)
void read_pipe(int fd) {
    std::string pending;
    char buf[512];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\n') {
                line(("  | " + pending).c_str());
                pending.clear();
            } else {
                pending += buf[i];
            }
        }
    }
}
bool redirect_stdio() {
    int fds[2];
    if (pipe(fds) != 0) return false;
    FILE *f = fdopen(fds[1], "w");
    if (!f) return false;
    setvbuf(f, nullptr, _IOLBF, 0);
    stdout = f;
    stderr = f;
    std::thread(read_pipe, fds[0]).detach();
    return true;
}

void udp_setup() {
    const char *host = MHF_LOG_HOST;
    if (!*host) return;
    g_udp = socket(AF_INET, SOCK_DGRAM, 0);
    g_addr.sin_family = AF_INET;
    g_addr.sin_port = htons(9930);
    if (g_udp < 0 || inet_pton(AF_INET, host, &g_addr.sin_addr) != 1) {
        g_udp = -1;
        return;
    }
    ps5_crash_set_udp(g_udp, &g_addr, sizeof g_addr);
}

// ---- network: what online play through an ad hoc server needs (docs/08-multiplayer.md 1.2): a name resolved, and TCP
// to the server's control port (27312) and relay port (27313). If the C library cannot resolve, a DNS question of our
// own over UDP says whether a resolver of the program's own would do.
long tcp_connect_ms(const sockaddr_in &to, int timeout_ms, std::string &why) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { why = std::strerror(errno); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    const auto t0 = std::chrono::steady_clock::now();
    long ms = -1;
    if (connect(fd, reinterpret_cast<const sockaddr *>(&to), sizeof to) == 0) {
        ms = 0;
    } else if (errno == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        if (poll(&p, 1, timeout_ms) == 1) {
            int err = 0;
            socklen_t len = sizeof err;
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
            if (err == 0) ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
            else why = std::strerror(err);
        } else {
            why = "no answer in time";
        }
    } else {
        why = std::strerror(errno);
    }
    close(fd);
    return ms;
}

// One A-record question for `name` to `dns`:53; the first address of the answer, or 0.
std::uint32_t dns_query(const char *name, const char *dns) {
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    std::uint8_t q[512] = {0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0};
    std::size_t n = 12;
    for (const char *p = name; *p;) {
        const char *dot = std::strchr(p, '.');
        const std::size_t len = dot ? static_cast<std::size_t>(dot - p) : std::strlen(p);
        q[n++] = static_cast<std::uint8_t>(len);
        std::memcpy(q + n, p, len);
        n += len;
        p += len + (dot ? 1 : 0);
    }
    q[n++] = 0;
    q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1; // A, IN
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    inet_pton(AF_INET, dns, &to.sin_addr);
    std::uint32_t found = 0;
    if (sendto(fd, q, n, 0, reinterpret_cast<sockaddr *>(&to), sizeof to) == static_cast<ssize_t>(n)) {
        pollfd p{fd, POLLIN, 0};
        std::uint8_t r[512];
        if (poll(&p, 1, 3000) == 1) {
            const ssize_t got = recv(fd, r, sizeof r, 0);
            // Skip the question, then the first answer of type A (names compressed: 2 bytes).
            if (got > static_cast<ssize_t>(n) && r[0] == 0x12 && r[1] == 0x34 && (r[7] | r[6] << 8) > 0) {
                std::size_t i = n;
                for (int a = 0; a < (r[7] | r[6] << 8) && i + 12 <= static_cast<std::size_t>(got); ++a) {
                    if ((r[i] & 0xC0) == 0xC0) i += 2;
                    else { while (i < static_cast<std::size_t>(got) && r[i]) i += r[i] + 1; ++i; }
                    const int type = r[i] << 8 | r[i + 1];
                    const int rdlen = r[i + 8] << 8 | r[i + 9];
                    i += 10;
                    if (type == 1 && rdlen == 4 && i + 4 <= static_cast<std::size_t>(got)) { std::memcpy(&found, r + i, 4); break; }
                    i += static_cast<std::size_t>(rdlen);
                }
            }
        }
    }
    close(fd);
    return found;
}

// Whether a socket can be made non-blocking, and how: a recv on a connected TCP socket with nothing to read must come
// back at once (EAGAIN) instead of waiting. The ad hoc client relies on fcntl(O_NONBLOCK).
void check_nonblocking(const sockaddr_in &to) {
    struct Way { const char *name; int (*apply)(int); };
    static const Way ways[] = {
        {"fcntl O_NONBLOCK", [](int fd) { return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }},
        {"ioctl FIONBIO", [](int fd) { int on = 1; return ioctl(fd, FIONBIO, &on); }},
        {"setsockopt SO_NBIO (0x1200)", [](int fd) { int on = 1; return setsockopt(fd, SOL_SOCKET, 0x1200, &on, sizeof on); }},
        {"none, recv with MSG_DONTWAIT", [](int) { return 0; }},
    };
    for (const Way &w : ways) {
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) continue;
        timeval limit{3, 0}; // a blocking recv gives up after 3 s
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
        if (connect(fd, reinterpret_cast<const sockaddr *>(&to), sizeof to) != 0) {
            logf("info net: nonblocking %s: connect failed (%s)", w.name, std::strerror(errno));
            close(fd);
            continue;
        }
        const int rc = w.apply(fd);
        const int err_apply = rc == 0 ? 0 : errno;
        const int flags = fcntl(fd, F_GETFL, 0);
        char b[8];
        const auto t0 = std::chrono::steady_clock::now();
        const ssize_t got = recv(fd, b, sizeof b, std::strncmp(w.name, "none", 4) == 0 ? MSG_DONTWAIT : MSG_PEEK);
        const int err = errno;
        const long ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        char d[200];
        std::snprintf(d, sizeof d, "%s: apply rc %d (%s), F_GETFL 0x%x, recv %zd errno %d (%s) after %ld ms", w.name, rc,
                      err_apply ? std::strerror(err_apply) : "ok", flags, got, got < 0 ? err : 0, got < 0 ? std::strerror(err) : "-", ms);
        result(got < 0 && (err == EAGAIN || err == EWOULDBLOCK) && ms < 500, "net: nonblocking", d);
        close(fd);
    }
}

void check_net() {
    {
        std::ifstream resolv("/etc/resolv.conf");
        std::string first;
        std::getline(resolv, first);
        logf("info net: /etc/resolv.conf %s%s", resolv ? "read, first line: " : "not readable", first.c_str());
    }
    for (const char *host : {"socom.cc", "psp.mgn.pub"}) {
        addrinfo hints{}, *found = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        const auto t0 = std::chrono::steady_clock::now();
        const int rc = getaddrinfo(host, nullptr, &hints, &found);
        const long ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        sockaddr_in to{};
        char text[200];
        if (rc == 0 && found != nullptr) {
            to = *reinterpret_cast<sockaddr_in *>(found->ai_addr);
            char ip[32];
            inet_ntop(AF_INET, &to.sin_addr, ip, sizeof ip);
            std::snprintf(text, sizeof text, "%s -> %s (%ld ms)", host, ip, ms);
            freeaddrinfo(found);
            result(true, "net: getaddrinfo", text);
        } else {
            std::snprintf(text, sizeof text, "%s: %s (rc %d, errno %d, %ld ms)", host, gai_strerror(rc), rc, errno, ms);
            result(false, "net: getaddrinfo", text);
            for (const char *dns : {"1.1.1.1", "8.8.8.8"}) {
                const std::uint32_t a = dns_query(host, dns);
                char ip[32] = "-";
                if (a) inet_ntop(AF_INET, &a, ip, sizeof ip);
                std::snprintf(text, sizeof text, "%s via %s -> %s", host, dns, ip);
                result(a != 0, "net: own DNS question", text);
                if (a && to.sin_addr.s_addr == 0) to.sin_addr.s_addr = a;
            }
            if (to.sin_addr.s_addr == 0) continue;
        }
        to.sin_family = AF_INET;
        for (const int port : {27312, 27313}) {
            to.sin_port = htons(static_cast<std::uint16_t>(port));
            std::string why;
            const long c = tcp_connect_ms(to, 4000, why);
            std::snprintf(text, sizeof text, "%s:%d %s%ld ms%s%s", host, port, c >= 0 ? "connected in " : "", c, why.empty() ? "" : ", ", why.c_str());
            result(c >= 0, "net: TCP", text);
        }
        static bool once = false;
        if (!once) {
            once = true;
            to.sin_port = htons(27312); // the server says nothing before the login: a read must find nothing
            check_nonblocking(to);
        }
    }
}

// ---- floating point: MHForever's results must match the PSP's (docs/04-recompiler.md §9)
void check_fp() {
    ps5_crash_set_step("fp");
    std::uint32_t mxcsr = 0;
    std::uint16_t fcw = 0;
    asm volatile("stmxcsr %0" : "=m"(mxcsr));
    asm volatile("fnstcw %0" : "=m"(fcw));
    char d[96];
    std::snprintf(d, sizeof d, "mxcsr 0x%04x, x87 cw 0x%04x", mxcsr, fcw);
    result((mxcsr & 0x8040u) == 0, "fp: FTZ and DAZ off", d);
    result((mxcsr & 0x6000u) == 0, "fp: SSE rounding to nearest", d);
    volatile float tiny = 1e-40f; // a denormal
    volatile float half = tiny * 0.5f;
    result(half != 0.0f && tiny != 0.0f, "fp: denormals kept");
    volatile float a = 16777216.0f, b = 1.0f;
    result(a + b == 16777216.0f, "fp: round to nearest even (2^24 + 1)");
    volatile double x = 0.1, y = 0.2;
    // IEEE double: 0.1 + 0.2 is exactly 0.30000000000000004 (0x3FD3333333333334), not 0.3.
    result(x + y == 0.30000000000000004 && x + y != 0.3, "fp: double 0.1 + 0.2");
}

// ---- files: where MHForever keeps data, saves, the installed game
void check_files(const char *data_dir) {
    ps5_crash_set_step("files");
    namespace fs = std::filesystem;
    std::error_code ec;
    const std::string base = std::string(data_dir) + "/diag-fs";
    fs::remove_all(base, ec);
    result(fs::create_directories(base + "/a/b", ec) && !ec, "fs: create_directories", ec.message().c_str());
    {
        std::ofstream out(base + "/a/b/file.bin", std::ios::binary);
        std::vector<char> data(3 << 20, 'x');
        out.write(data.data(), std::streamsize(data.size()));
        result(bool(out), "fs: write 3 MiB with ofstream");
    }
    result(fs::file_size(base + "/a/b/file.bin", ec) == (3u << 20), "fs: file_size", ec.message().c_str());
    fs::rename(base + "/a/b/file.bin", base + "/a/moved.bin", ec);
    result(!ec, "fs: rename", ec.message().c_str());
    int entries = 0;
    for (auto it = fs::recursive_directory_iterator(base, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        ++entries;
    char d[96];
    std::snprintf(d, sizeof d, "%d entries, %s", entries, ec.message().c_str());
    result(!ec && entries == 3, "fs: recursive_directory_iterator", d);
    DIR *dir = opendir(base.c_str());
    int n = 0;
    if (dir) {
        while (readdir(dir)) ++n;
        closedir(dir);
    }
    std::snprintf(d, sizeof d, "%d entries", n);
    result(dir != nullptr && n >= 3, "fs: opendir/readdir", d);
    struct stat st{};
    result(stat((base + "/a/moved.bin").c_str(), &st) == 0 && st.st_size == (3 << 20), "fs: stat");
    std::string canon = fs::weakly_canonical(base + "/a/../a/moved.bin", ec).string();
    result(!ec && canon == base + "/a/moved.bin", "fs: weakly_canonical", (canon + " " + ec.message()).c_str());
    auto tmp = fs::temp_directory_path(ec);
    result(!ec && fs::is_directory(tmp), "fs: temp_directory_path", tmp.string().c_str());
    fs::remove_all(base, ec);
    result(!ec && !fs::exists(base), "fs: remove_all", ec.message().c_str());
    for (const char *p : {"/data", "/app0", "/mnt/usb0", "/mnt/usb1", "/mnt/ext0", "/data/homebrew"}) {
        bool exists = fs::exists(p, ec);
        logf("info fs: %s %s", p, exists ? "exists" : "missing");
    }
}

// ---- threads: MHForever runs the game, the GE, audio and workers on host threads
void check_threads() {
    ps5_crash_set_step("threads");
    unsigned hw = std::thread::hardware_concurrency();
    logf("info threads: hardware_concurrency %u", hw);
    std::atomic<int> sum{0};
    std::vector<std::thread> pool;
    for (int i = 0; i < 16; i++)
        pool.emplace_back([&sum, i] {
            volatile char deep[256 * 1024]; // a 256 KiB frame: more than the console's default 64 KiB stack would hold
            deep[0] = char(i);
            deep[sizeof deep - 1] = char(i);
            sum += deep[0] + 1;
        });
    for (auto &t : pool) t.join();
    result(sum == 136, "threads: 16 std::threads with a 256 KiB frame");

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);
    pthread_t th;
    static std::atomic<int> big{0};
    int rc = pthread_create(&th, &attr, [](void *) -> void * {
        volatile char deep[32u << 20];
        deep[0] = 1;
        deep[sizeof deep - 1] = 1;
        big = deep[0] + deep[sizeof deep - 1];
        return nullptr;
    }, nullptr);
    if (rc == 0) pthread_join(th, nullptr);
    pthread_attr_destroy(&attr);
    result(rc == 0 && big == 2, "threads: pthread with a 64 MiB stack");

    std::mutex m;
    std::condition_variable cv;
    bool ready = false;
    auto start = std::chrono::steady_clock::now();
    std::thread waker([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::lock_guard lock(m);
        ready = true;
        cv.notify_one();
    });
    {
        std::unique_lock lock(m);
        cv.wait_for(lock, std::chrono::seconds(2), [&] { return ready; });
    }
    waker.join();
    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    char d[64];
    std::snprintf(d, sizeof d, "%.2f ms", ms);
    result(ready && ms >= 19.0 && ms < 60.0, "threads: condition_variable + sleep_for(20 ms)", d);

    // sleep accuracy, which frame pacing depends on
    double worst = 0;
    for (int i = 0; i < 20; i++) {
        auto t0 = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::microseconds(2000));
        double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        if (us > worst) worst = us;
    }
    std::snprintf(d, sizeof d, "worst %.0f us for 2000 us", worst);
    result(worst < 6000, "threads: sleep_for accuracy", d);
}

// ---- memory: the PSP's 32 MiB is mapped on the host; the recompiled game, textures and caches come on top
void check_memory() {
    ps5_crash_set_step("memory");
    char d[200];
    for (std::size_t mib : {256u, 1024u, 2048u}) {
        auto *p = static_cast<unsigned char *>(std::malloc(mib << 20));
        bool ok = p != nullptr;
        if (ok) {
            for (std::size_t i = 0; i < (mib << 20); i += 4096) p[i] = static_cast<unsigned char>(i >> 12);
            for (std::size_t i = 0; i < (mib << 20); i += 4096) ok &= p[i] == static_cast<unsigned char>(i >> 12);
        }
        std::free(p);
        std::snprintf(d, sizeof d, "%zu MiB", mib);
        result(ok, "memory: malloc + touch every page", d);
    }
    ps5_heapinfo(d, sizeof d);
    logf("info %s", d);
}

// ---- C++ runtime: exceptions (MHForever throws, e.g. fiber.cpp), RTTI, thread_local
thread_local int g_tls = 7;
void check_cxx() {
    ps5_crash_set_step("c++");
    bool caught = false;
    try {
        throw std::runtime_error("diag");
    } catch (const std::exception &e) {
        caught = std::strcmp(e.what(), "diag") == 0;
    }
    result(caught, "c++: throw/catch std::runtime_error");
    int other = 0;
    std::thread([&] { other = g_tls; g_tls = 9; }).join();
    result(other == 7 && g_tls == 7, "c++: thread_local");
    struct B { virtual ~B() = default; };
    struct D : B {};
    std::unique_ptr<B> b = std::make_unique<D>();
    result(dynamic_cast<D *>(b.get()) != nullptr, "c++: dynamic_cast");
}

// ---- fibers with the hand-written switch (MHF_FIBER_ASM), MHForever's PSP threads
struct FiberRun {
    mhf::psp::Fiber *main{}, *self{};
    int steps = 0;
    std::uint32_t mxcsr_inside = 0;
};
void check_fibers() {
    ps5_crash_set_step("fibers");
    auto main = mhf::psp::Fiber::from_current_thread();
    FiberRun run;
    run.main = main.get();
    mhf::psp::Fiber f(256 * 1024, [](void *arg) {
        auto *r = static_cast<FiberRun *>(arg);
        for (;;) {
            ++r->steps;
            asm volatile("stmxcsr %0" : "=m"(r->mxcsr_inside));
            mhf::psp::Fiber::switch_to(*r->self, *r->main);
        }
    }, &run);
    run.self = &f;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 100000; i++) mhf::psp::Fiber::switch_to(*main, f);
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 200000.0;
    char d[96];
    std::snprintf(d, sizeof d, "%d steps, %.0f ns per switch, mxcsr inside 0x%04x", run.steps, ns, run.mxcsr_inside);
    result(run.steps == 100000 && (run.mxcsr_inside & 0x8040u) == 0, "fibers: 100000 round trips", d);
}

#ifdef MHF_DIAG_ONLINE
constexpr bool kOnline = true;
#else
constexpr bool kOnline = false; // nothing here talks to servers of others
#endif

void run_tests() {
    struct Test { const char *name; int (*main)(); };
    static const Test tests[] = {
#define MHF_DIAG_TEST(name) {#name, &mhf_diag_##name##_main},
#include "diag_tests.inc"
#undef MHF_DIAG_TEST
    };
    for (const Test &t : tests) {
        ps5_crash_set_step(t.name);
        mhf::test::failure_count() = 0;
        logf("---- %s", t.name);
        auto t0 = std::chrono::steady_clock::now();
        int rc = -1;
        try {
            rc = t.main();
        } catch (const std::exception &e) {
            logf("  exception: %s", e.what());
        }
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        char d[64];
        std::snprintf(d, sizeof d, "exit %d, %.0f ms", rc, ms);
        result(rc == 0, t.name, d);
    }
}

} // namespace

extern "C" int mhf_title_main(const char *data_dir, const char *title_dir) {
    udp_setup();
    logf("MHForever-PS5 diag T1, build %s", MHF_BUILD_ID);
    char info[400];
    ps5_sysinfo(info, sizeof info);
    logf("info %s", info);
    logf("info title dir %s, data dir %s", title_dir, data_dir);
    result(redirect_stdio(), "stdio: stdout/stderr into the log");

    // The tests' scratch files: a folder of our own, as the working directory and TMPDIR.
    std::string tmp = std::string(data_dir) + "/tmp";
    mkdir(tmp.c_str(), 0777);
    setenv("TMPDIR", tmp.c_str(), 1);
    {
        const int rc = chdir(tmp.c_str());
        const int why_not = errno;
        const std::string why = tmp + (rc == 0 ? "" : std::string(" (") + std::strerror(why_not) + ")");
        // The console refuses it (EPERM, on every run since 2026-12-12); the tests go by TMPDIR.
        if (rc != 0 && why_not == EPERM) logf("info fs: no chdir: %s", why.c_str());
        else result(rc == 0, "fs: chdir to the scratch folder", why.c_str());
    }

    if constexpr (kOnline) check_net(); // first: the answer comes within seconds, the rest may be skipped
    // The ad hoc library against a real server (test_adhocctl_server: three made-up players log in, meet in a hall, send
    // datagrams and a stream through the relay): the console's online play without a PSP. MGN passes it on the PC.
    if constexpr (kOnline) setenv("MHF_ADHOC_TEST_SERVER", "psp.mgn.pub", 0);
    check_fp();
    check_cxx();
    check_memory();
    check_threads();
    check_files(data_dir);
    check_fibers();
    run_tests();
    check_fp(); // nothing on the way changed the floating-point state

    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(200)); // the pipe reader logs what the tests printed last
    logf("==== diag T1 done: %d failure(s)", g_failures);
    return g_failures;
}
