#include "code_file.hpp"

#include "game_translation.hpp"

#include "psprecomp/sha256.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace mhf::mhfu {
namespace {

namespace fs = std::filesystem;
using psp::module::Problem;
using Clock = std::chrono::steady_clock;

long long ms_since(Clock::time_point t) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count(); }

// A file as it was when it was read.
struct Seen {
    fs::path path;
    std::uintmax_t size = 0;
    fs::file_time_type written{};
    bool operator==(const Seen &) const = default;
};
Seen seen(const fs::path &path) {
    std::error_code ec;
    Seen s{path, fs::file_size(path, ec), {}};
    if (!ec) s.written = fs::last_write_time(path, ec);
    if (ec) s.path.clear();
    return s;
}

struct Kept {
    Seen file, executable;
    std::string executable_sum;
    psp::direct::FileContents contents;
};
std::mutex g_lock;
std::unique_ptr<Kept> g_kept;

CodeFileLook look(std::string_view disc, const fs::path &file, const fs::path &executable, psp::direct::Image *image, std::uint32_t ram) {
    CodeFileLook r;
    try {
        std::unique_ptr<Kept> kept;
        {
            const std::lock_guard lock(g_lock);
            kept = std::move(g_kept);
        }
        const Seen now = seen(file), exe = seen(executable);
        if (kept == nullptr || now.path.empty() || kept->file != now) {
            kept = std::make_unique<Kept>();
            const auto start = Clock::now();
            const auto bytes = psp::direct::read_bytes(file);
            if (!bytes) return r;
            r.direct = true;
            const auto read = ms_since(start);
            const auto check = Clock::now();
            try {
                kept->contents = psp::direct::read_file(*bytes);
            } catch (const std::runtime_error &e) {
                r.result = {Problem::Damaged, "the translated game code is damaged (" + std::string(e.what()) + ")"};
                return r;
            }
            kept->file = now;
            std::fprintf(stderr, "[direct] game code: %zu KiB read in %lld ms, checked in %lld ms\n", bytes->size() >> 10u, read, ms_since(check));
        }
        r.direct = true;
        if (exe.path.empty() || kept->executable != exe) {
            kept->executable_sum.clear();
            const auto start = Clock::now();
            try {
                kept->executable_sum = psprecomp::sha256_file(executable);
                if (kept->executable_sum.size() != 64) throw std::bad_alloc(); // a stream keeps that to itself
            } catch (const std::runtime_error &) { // none to compare with: refused below, but what else is wrong is told first
            }
            kept->executable = exe;
            std::fprintf(stderr, "[direct] executable.elf checked in %lld ms\n", ms_since(start));
        }
        const psp::module::Expected expected{direct_version(disc), disc, kept->executable_sum};
        r.result = psp::direct::Image::fits(kept->contents.header, expected);
        if (!r.result) return r;
        r.overlays = kept->contents.header.overlays;
        if (image == nullptr) {
            const std::lock_guard lock(g_lock);
            g_kept = std::move(kept);
            return r;
        }
        const auto start = Clock::now();
        r.result = image->load(std::move(kept->contents), expected, ram);
        std::fprintf(stderr, "[direct] game code put in place in %lld ms\n", ms_since(start));
    } catch (const std::bad_alloc &) {
        r.direct = true;
        r.result = {Problem::System, "out of memory"}; // short enough to need none
    }
    return r;
}

} // namespace

CodeFileLook look_at_code_file(std::string_view disc, const fs::path &file, const fs::path &executable) { return look(disc, file, executable, nullptr, 0); }

CodeFileLook load_code_file(std::string_view disc, const fs::path &file, const fs::path &executable, psp::direct::Image &image, std::uint32_t ram) {
    return look(disc, file, executable, &image, ram);
}

void forget_code_file() noexcept {
    const std::lock_guard lock(g_lock);
    g_kept.reset();
}

} // namespace mhf::mhfu
