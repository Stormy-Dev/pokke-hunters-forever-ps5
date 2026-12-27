// The file the Vulkan pipeline cache is kept in between runs (MHF_VK_PIPELINE_CACHE): the driver's data behind a line of
// ours with its size and a checksum. Drivers check that the data is theirs, not that it is whole: shaders from a file
// damaged on the disk (the power went while it was written) could hang the GPU, at every start again.

#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace mhf::psp::vk {

struct PipelineCacheFileHeader {
    char magic[8];
    std::uint64_t size;
    std::uint64_t sum;
    std::uint64_t none; // 0: the data behind lies as aligned as it did alone
};
static_assert(sizeof(PipelineCacheFileHeader) == 32);

inline constexpr char kPipelineCacheMagic[8] = {'M', 'H', 'F', 'P', 'I', 'P', 'E', '1'};

// FNV-1a over 64 bits: each byte changes every later step, so a changed byte always changes the sum.
[[nodiscard]] inline std::uint64_t pipeline_cache_sum(std::span<const char> data) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const char c : data) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001B3ull;
    return h;
}

// What goes into the file for the driver's `data`.
[[nodiscard]] inline std::vector<char> pack_pipeline_cache(std::span<const char> data) {
    PipelineCacheFileHeader header{};
    std::memcpy(header.magic, kPipelineCacheMagic, sizeof header.magic);
    header.size = data.size();
    header.sum = pipeline_cache_sum(data);
    std::vector<char> file(sizeof header + data.size());
    std::memcpy(file.data(), &header, sizeof header);
    if (!data.empty()) std::memcpy(file.data() + sizeof header, data.data(), data.size());
    return file;
}

// The driver's data in a file's bytes; empty when it is damaged or not such a file (one from before there was a header).
[[nodiscard]] inline std::span<const char> unpack_pipeline_cache(std::span<const char> file) {
    PipelineCacheFileHeader header;
    if (file.size() < sizeof header) return {};
    std::memcpy(&header, file.data(), sizeof header);
    const std::span<const char> data = file.subspan(sizeof header);
    if (std::memcmp(header.magic, kPipelineCacheMagic, sizeof header.magic) != 0 || header.size != data.size() ||
        header.none != 0 || header.sum != pipeline_cache_sum(data)) {
        return {};
    }
    return data;
}

// Writes the file on a thread of its own: the drawing thread asks for it in the middle of the game, and a disk that takes
// its time would stop the picture. Nothing is written while the file already holds the same data. Used by one thread at a
// time (Context::save_pipeline_cache holds its lock).
class PipelineCacheWriter {
public:
    PipelineCacheWriter() = default;
    ~PipelineCacheWriter() { finish(); }
    PipelineCacheWriter(const PipelineCacheWriter &) = delete;
    PipelineCacheWriter &operator=(const PipelineCacheWriter &) = delete;

    // What the file holds already (it was just read).
    void holds(std::span<const char> data) { data_.assign(data.begin(), data.end()); }
    [[nodiscard]] bool busy() const { return busy_.load(std::memory_order_acquire); }
    // Waits for the last write.
    void finish() {
        if (thread_.joinable()) thread_.join();
    }
    // Starts writing `data` to `path` (after the last write, if that still runs: ask busy() first). False when the file
    // holds it already.
    bool write(const std::string &path, std::vector<char> data) {
        finish();
        if (!failed_ && data == data_) return false;
        data_ = std::move(data);
        failed_ = false;
        busy_.store(true, std::memory_order_relaxed);
        thread_ = std::thread([this, path] {
            const auto started = std::chrono::steady_clock::now();
            failed_ = !replace_file(path, pack_pipeline_cache(data_));
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
            if (failed_) std::fprintf(stderr, "[vulkan] pipeline cache: could not write %s\n", path.c_str());
            else if (ms > 20.0) std::fprintf(stderr, "[vulkan] pipeline cache: %zu bytes written in %.0f ms (in the background)\n", data_.size(), ms);
            busy_.store(false, std::memory_order_release);
        });
        return true;
    }

private:
    static bool replace_file(const std::string &path, const std::vector<char> &file) {
        const std::string temp = path + ".tmp";
        std::FILE *f = std::fopen(temp.c_str(), "wb");
        if (f == nullptr) return false;
        const bool whole = std::fwrite(file.data(), 1, file.size(), f) == file.size();
        std::error_code error;
        if (std::fclose(f) == 0 && whole) {
            std::filesystem::rename(temp, path, error); // replaces the old file, also on Windows
            if (!error) return true;
        }
        std::remove(temp.c_str());
        return false;
    }

    std::thread thread_;
    std::atomic<bool> busy_{};
    // The thread's while busy_, else the caller's.
    std::vector<char> data_;
    bool failed_{};
};

} // namespace mhf::psp::vk
