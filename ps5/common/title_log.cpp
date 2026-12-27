// SPDX-License-Identifier: GPL-3.0-or-later
#include "title_log.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

extern "C" {
void ps5_log(const char *msg);
void ps5_crash_set_udp(int fd, const void *addr, unsigned len);
}

namespace mhf::ps5 {

namespace {

int g_udp = -1;
sockaddr_in g_addr{};
std::atomic<unsigned> g_seq{0};
std::mutex g_mutex;

void line(const char *text) {
    std::lock_guard lock(g_mutex);
    ps5_log(text);
    if (g_udp >= 0) {
        char buf[1200];
        const int n = std::snprintf(buf, sizeof buf, "%u %s\n", g_seq++, text);
        if (n > 0)
            sendto(g_udp, buf, std::min<size_t>(static_cast<size_t>(n), sizeof buf - 1), 0,
                   reinterpret_cast<sockaddr *>(&g_addr), sizeof g_addr);
    }
}

void read_pipe(int fd) {
    std::string pending;
    char buf[512];
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof buf);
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

} // namespace

bool title_log_init(const char *log_host) {
    if (log_host && *log_host) {
        g_udp = socket(AF_INET, SOCK_DGRAM, 0);
        g_addr.sin_family = AF_INET;
        g_addr.sin_port = htons(9930);
        if (g_udp < 0 || inet_pton(AF_INET, log_host, &g_addr.sin_addr) != 1) {
            g_udp = -1;
        } else {
            ps5_crash_set_udp(g_udp, &g_addr, sizeof g_addr);
        }
    }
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

void tlog(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    line(buf);
}

void title_log_flush() {
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
}

} // namespace mhf::ps5
