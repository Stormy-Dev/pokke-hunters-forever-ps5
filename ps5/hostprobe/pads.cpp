// SPDX-License-Identifier: GPL-3.0-or-later
// MHForever-PS5 host probe, part 1: one controller per logged-in user (the way to 4-player split screen). Lists the
// logged-in users (sceUserServiceGetLoginUserIdList, up to 4), opens a pad for each (scePadOpen(user, 0, 0)), then for
// 40 s logs every change of each pad's buttons with the user it belongs to, and re-lists the users every 5 s (a
// player who logs in later). Closes every pad before the host test starts.
#include "title_log.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>

using mhf::ps5::tlog;

extern "C" {
struct LoginUsers {
    std::int32_t user[4];
};
std::int32_t sceUserServiceInitialize(const void *params);
std::int32_t sceUserServiceGetLoginUserIdList(LoginUsers *list);
std::int32_t sceUserServiceGetUserName(std::int32_t user, char *name, std::size_t size);
std::int32_t scePadInit(void);
std::int32_t scePadOpen(std::int32_t user, std::int32_t type, std::int32_t index, const void *param);
std::int32_t scePadRead(std::int32_t handle, void *samples, std::int32_t capacity);
std::int32_t scePadClose(std::int32_t handle);
}

namespace {
struct Sample { // 120 bytes, as ps5/shell/pad.c
    std::uint32_t buttons;
    std::uint8_t lx, ly, rx, ry, l2, r2;
    std::uint8_t rest[120 - 10];
};
static_assert(sizeof(Sample) == 120);

struct Seat {
    std::int32_t user = -1;
    std::int32_t pad = -1;
    std::uint32_t buttons = 0;
    long presses = 0;
};
} // namespace

void probe_pads() {
    (void)sceUserServiceInitialize(nullptr);
    tlog("pads: scePadInit %d", scePadInit());
    Seat seats[4];
    auto scan = [&](bool say) {
        LoginUsers list{};
        const std::int32_t r = sceUserServiceGetLoginUserIdList(&list);
        if (say) tlog("pads: login list 0x%08x: %d %d %d %d", static_cast<unsigned>(r), list.user[0], list.user[1], list.user[2], list.user[3]);
        if (r < 0) return;
        for (int i = 0; i < 4; ++i) {
            const std::int32_t u = list.user[i];
            if (u == -1 || u == 0) continue;
            bool known = false;
            for (const Seat &s : seats) known |= s.user == u;
            if (known) continue;
            for (Seat &s : seats) {
                if (s.user != -1) continue;
                char name[32] = {};
                const std::int32_t nr = sceUserServiceGetUserName(u, name, sizeof name);
                s.user = u;
                s.pad = scePadOpen(u, 0, 0, nullptr);
                tlog("pads: user %d (name %s, 0x%08x): scePadOpen 0x%08x", u, nr == 0 ? "known" : "?", static_cast<unsigned>(nr),
                     static_cast<unsigned>(s.pad));
                break;
            }
        }
    };
    scan(true);
    const auto start = std::chrono::steady_clock::now();
    auto last_scan = start;
    Sample samples[16];
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(90)) {
        for (int i = 0; i < 4; ++i) {
            Seat &s = seats[i];
            if (s.user == -1) continue;
            if (s.pad < 0) { // not published yet: try again
                s.pad = scePadOpen(s.user, 0, 0, nullptr);
                if (s.pad >= 0) tlog("pads: seat %d user %d opened late: 0x%08x", i, s.user, static_cast<unsigned>(s.pad));
                continue;
            }
            const std::int32_t n = scePadRead(s.pad, samples, 16);
            if (n <= 0 || n > 16) continue;
            const std::uint32_t b = samples[n - 1].buttons;
            if (b != s.buttons) {
                if ((b & ~s.buttons) != 0) ++s.presses;
                tlog("pads: seat %d user %d buttons %08x (presses %ld)", i, s.user, b, s.presses);
                s.buttons = b;
            }
        }
        if (std::chrono::steady_clock::now() - last_scan > std::chrono::seconds(5)) {
            last_scan = std::chrono::steady_clock::now();
            scan(true);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    int open = 0;
    for (int i = 0; i < 4; ++i) {
        const Seat &s = seats[i];
        if (s.user == -1) continue;
        open += s.pad >= 0;
        tlog("pads: RESULT seat %d user %d pad 0x%08x presses %ld", i, s.user, static_cast<unsigned>(s.pad), s.presses);
        if (s.pad >= 0) scePadClose(s.pad);
    }
    tlog("pads: %d pads open", open);
    mhf::ps5::title_log_flush();
}
