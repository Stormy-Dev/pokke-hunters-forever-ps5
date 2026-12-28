#include "zip_archive.hpp"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG // its decompressor is what is used
#define STBI_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <system_error>
#include <utility>
#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace mhf::psp::textures {

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint64_t kLargestFile = 512ull << 20;       // one file of an archive: far beyond any image
constexpr std::uint64_t kLargestDirectory = 64ull << 20; // half a million files
constexpr std::size_t kEnd = 1024; // of the archive, to know it again

// The archives that are open, for the paths into them.
std::mutex open_mutex;
std::vector<std::weak_ptr<const ZipArchive>> open_archives;
std::atomic<bool> any_archive{false}; // there has been one: without, a path costs nothing more than before

std::string text(const fs::path &path) {
    const std::u8string t = path.generic_u8string();
    return {t.begin(), t.end()};
}

std::uint64_t le(const Bytes &b, std::size_t at, std::size_t bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes; ++i) value |= std::uint64_t{b[at + i]} << (8 * i);
    return value;
}

// A name inside the archive, in UTF-8: none that leads out of it, or that only another alphabet could spell.
bool usable(const std::string &name) {
    if (name.front() == '/' || (name.size() > 1 && name[1] == ':')) return false;
    for (std::size_t at = 0; at <= name.size();) {
        const std::size_t end = std::min(name.find('/', at), name.size());
        if (name.compare(at, end - at, "..") == 0) return false;
        at = end + 1;
    }
    for (std::size_t i = 0; i < name.size();) {
        const auto c = static_cast<unsigned char>(name[i++]);
        if (c == 0) return false;
        int more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
        if (more < 0) return false;
        for (; more > 0; --more) {
            if (i >= name.size() || (static_cast<unsigned char>(name[i++]) & 0xC0) != 0x80) return false;
        }
    }
    return true;
}

// Eight bytes at a time: an image of some MB takes a millisecond or two.
std::uint32_t crc32(const Bytes &bytes) {
    static const std::array<std::array<std::uint32_t, 256>, 8> table = [] {
        std::array<std::array<std::uint32_t, 256>, 8> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[0][i] = c;
        }
        for (std::size_t k = 1; k < t.size(); ++k) {
            for (std::size_t i = 0; i < 256; ++i) t[k][i] = t[0][t[k - 1][i] & 0xFF] ^ (t[k - 1][i] >> 8);
        }
        return t;
    }();
    const std::uint8_t *p = bytes.data();
    std::size_t left = bytes.size();
    std::uint32_t c = 0xFFFFFFFFu;
    for (; left >= 8; left -= 8, p += 8) {
        c ^= std::uint32_t{p[0]} | std::uint32_t{p[1]} << 8 | std::uint32_t{p[2]} << 16 | std::uint32_t{p[3]} << 24;
        c = table[7][c & 0xFF] ^ table[6][c >> 8 & 0xFF] ^ table[5][c >> 16 & 0xFF] ^ table[4][c >> 24] ^ table[3][p[4]] ^ table[2][p[5]] ^
            table[1][p[6]] ^ table[0][p[7]];
    }
    for (; left > 0; --left, ++p) c = table[0][(c ^ *p) & 0xFF] ^ (c >> 8);
    return ~c;
}

} // namespace

// An open file that several threads read at once.
class ZipArchive::File {
public:
    static std::shared_ptr<const File> open(const fs::path &path) {
        std::shared_ptr<File> file(new File);
#ifdef _WIN32
        file->in_.open(path, std::ios::binary);
        if (!file->in_) return nullptr;
#else
        do file->fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        while (file->fd_ < 0 && errno == EINTR);
        if (file->fd_ < 0) return nullptr;
#endif
        return file;
    }
    File(const File &) = delete;
    File &operator=(const File &) = delete;

#ifdef _WIN32
    ~File() = default;
    bool read(std::uint64_t at, std::size_t bytes, Bytes &out) const {
        out.resize(bytes);
        const std::lock_guard lock(mutex_);
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(at));
        in_.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(bytes));
        return static_cast<std::size_t>(in_.gcount()) == bytes;
    }

private:
    mutable std::mutex mutex_;
    mutable std::ifstream in_;
#else
    ~File() {
        if (fd_ >= 0) ::close(fd_);
    }
    bool read(std::uint64_t at, std::size_t bytes, Bytes &out) const {
        out.resize(bytes);
        for (std::size_t done = 0; done < bytes;) {
            const ::ssize_t n = ::pread(fd_, out.data() + done, bytes - done, static_cast<::off_t>(at + done));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            done += static_cast<std::size_t>(n);
        }
        return true;
    }

private:
    int fd_ = -1;
#endif
    File() = default;
};

bool ZipArchive::read_at(std::uint64_t at, std::size_t bytes, Bytes &out) const {
    if (at > size_ || bytes > size_ - at) return false; // damaged, not gone
    std::shared_ptr<const File> in;
    {
        const std::lock_guard lock(mutex_);
        in = in_;
    }
    if (in && in->read(at, bytes, out)) return true;
    const std::lock_guard lock(mutex_);
    if (in_ == in) { // else another thread has opened it again meanwhile
        in_ = nullptr;
        std::error_code ec;
        if (fs::file_size(file_, ec) != size_ || ec) return false;
        const auto again = File::open(file_);
        Bytes end;
        if (!again || !again->read(size_ - end_.size(), end_.size(), end) || end != end_) return false;
        in_ = again;
    }
    return in_ && in_->read(at, bytes, out);
}

std::shared_ptr<const ZipArchive> ZipArchive::open(const fs::path &file, std::string *error) {
    std::error_code ec;
    const std::uint64_t size = fs::file_size(file, ec);
    if (ec) {
        if (error != nullptr) *error = "Cannot open " + text(file);
        return nullptr;
    }
    const std::lock_guard lock(open_mutex);
    std::erase_if(open_archives, [](const auto &a) { return a.expired(); });
    for (const auto &a : open_archives) {
        const auto there = a.lock();
        if (there && there->file_ == file && there->size_ == size) return there;
    }
    const std::shared_ptr<ZipArchive> zip(new ZipArchive);
    zip->file_ = file;
    zip->text_ = text(file);
    zip->size_ = size;
    if (!zip->load()) {
        if (error != nullptr) *error = text(file.filename()) + " is damaged or not completely copied: it cannot be read as a ZIP file";
        return nullptr;
    }
    open_archives.push_back(zip);
    any_archive.store(true, std::memory_order_release);
    return zip;
}

const ZipArchive::Entry *ZipArchive::find(const std::string &name) const {
    const auto it = by_name_.find(name);
    return it == by_name_.end() ? nullptr : &entries_[it->second];
}

bool ZipArchive::load() {
    in_ = File::open(file_);
    if (!in_) return false;
    const auto read_open = [this](std::uint64_t at, std::uint64_t bytes, Bytes &out) {
        return at <= size_ && bytes <= size_ - at && in_->read(at, static_cast<std::size_t>(bytes), out);
    };
    // The directory at the end: its record is the last thing in the file but for a comment of up to 64 KB.
    Bytes tail;
    const auto tail_size = static_cast<std::size_t>(std::min<std::uint64_t>(size_, 22 + 65535 + 20));
    if (tail_size < 22 || !read_open(size_ - tail_size, tail_size, tail)) return false;
    end_.assign(tail.end() - static_cast<std::ptrdiff_t>(std::min(kEnd, tail_size)), tail.end());
    std::size_t end = tail_size - 22;
    while (le(tail, end, 4) != 0x06054B50u) {
        if (end-- == 0) return false;
    }
    std::uint64_t count = le(tail, end + 10, 2), directory_size = le(tail, end + 12, 4), directory = le(tail, end + 16, 4);
    if (count == 0xFFFF || directory_size == 0xFFFFFFFFu || directory == 0xFFFFFFFFu) {
        Bytes large; // ZIP64: a locator just before, which says where the larger record is
        if (end >= 20 && le(tail, end - 20, 4) == 0x07064B50u) {
            if (!read_open(le(tail, end - 20 + 8, 8), 56, large) || le(large, 0, 4) != 0x06064B50u) return false;
            count = le(large, 32, 8);
            directory_size = le(large, 40, 8);
            directory = le(large, 48, 8);
        }
    }
    Bytes list;
    if (directory_size > kLargestDirectory || count > directory_size / 46 ||
        !read_open(directory, directory_size, list)) {
        return false;
    }
    entries_.reserve(static_cast<std::size_t>(count));
    for (std::size_t at = 0; count != 0; --count) {
        if (list.size() - at < 46 || le(list, at, 4) != 0x02014B50u) return false;
        Entry e;
        e.flags = static_cast<std::uint32_t>(le(list, at + 8, 2));
        e.method = static_cast<std::uint32_t>(le(list, at + 10, 2));
        e.crc = static_cast<std::uint32_t>(le(list, at + 16, 4));
        e.packed = le(list, at + 20, 4);
        e.size = le(list, at + 24, 4);
        e.local = le(list, at + 42, 4);
        const std::size_t name_size = static_cast<std::size_t>(le(list, at + 28, 2)), extra_size = static_cast<std::size_t>(le(list, at + 30, 2));
        const std::size_t extra = at + 46 + name_size, next = extra + extra_size + static_cast<std::size_t>(le(list, at + 32, 2));
        if (next > list.size()) return false;
        e.name.assign(reinterpret_cast<const char *>(list.data()) + at + 46, name_size);
        std::replace(e.name.begin(), e.name.end(), '\\', '/');
        // The large numbers of ZIP64, in this order, those that did not fit above.
        for (std::size_t x = extra; x + 4 <= extra + extra_size;) {
            const std::size_t id = static_cast<std::size_t>(le(list, x, 2)), length = static_cast<std::size_t>(le(list, x + 2, 2));
            const std::size_t stop = std::min(x + 4 + length, extra + extra_size);
            if (id == 1) {
                std::size_t p = x + 4;
                for (std::uint64_t *value : {&e.size, &e.packed, &e.local}) {
                    if (*value != 0xFFFFFFFFu) continue;
                    if (p + 8 > stop) return false;
                    *value = le(list, p, 8);
                    p += 8;
                }
            }
            x += 4 + length;
        }
        at = next;
        if (!e.name.empty() && e.name.back() != '/' && usable(e.name)) entries_.push_back(std::move(e));
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) by_name_.try_emplace(entries_[i].name, i);
    return true;
}

bool ZipArchive::read(const Entry &entry, Bytes &out) const {
    if (!entry.readable() || entry.size > kLargestFile || entry.packed > kLargestFile) return false;
    if (entry.method == 0 ? entry.packed != entry.size : entry.size > entry.packed * 1032 + 64) return false; // no deflate gives more
    // Its header, whose length only the header itself says, and the data in one read: it is nearly always as long as this.
    constexpr std::uint64_t kHeader = 30, kExtra = 64;
    if (entry.local > size_) return false;
    Bytes raw;
    const std::uint64_t guess = kHeader + entry.name.size() + kExtra + entry.packed;
    if (!read_at(entry.local, static_cast<std::size_t>(std::min(guess, size_ - entry.local)), raw)) return false;
    if (raw.size() < kHeader || le(raw, 0, 4) != 0x04034B50u) return false;
    std::size_t start = static_cast<std::size_t>(kHeader + le(raw, 26, 2) + le(raw, 28, 2));
    if (start + entry.packed > raw.size()) {
        if (!read_at(entry.local + start, static_cast<std::size_t>(entry.packed), raw)) return false;
        start = 0;
    }
    const auto data = raw.begin() + static_cast<std::ptrdiff_t>(start);
    if (entry.method == 0) {
        out.assign(data, data + static_cast<std::ptrdiff_t>(entry.size));
    } else {
        out.resize(static_cast<std::size_t>(entry.size));
        char none = 0;
        const int n = stbi_zlib_decode_noheader_buffer(out.empty() ? &none : reinterpret_cast<char *>(out.data()), static_cast<int>(entry.size),
                                                       reinterpret_cast<const char *>(raw.data()) + start, static_cast<int>(entry.packed));
        if (n != static_cast<int>(entry.size)) return false;
    }
    return crc32(out) == entry.crc;
}

std::shared_ptr<const ZipArchive> archive_of(const fs::path &path, std::string &inside) {
    inside.clear();
    if (!any_archive.load(std::memory_order_acquire)) return nullptr;
    const std::string name = text(path);
    const std::lock_guard lock(open_mutex);
    for (const auto &a : open_archives) {
        auto zip = a.lock();
        if (!zip || !name.starts_with(zip->text_)) continue;
        if (name.size() > zip->text_.size()) {
            if (name[zip->text_.size()] != '/') continue;
            inside = name.substr(zip->text_.size() + 1);
        }
        return zip;
    }
    return nullptr;
}

bool file_there(const fs::path &path, std::uint64_t *size) {
    std::error_code ec;
    std::string inside;
    if (const auto zip = archive_of(path, inside)) {
        const ZipArchive::Entry *entry = zip->find(inside);
        if (entry == nullptr) return false;
        if (size != nullptr) *size = entry->size;
        return true;
    }
    const std::uint64_t n = fs::file_size(path, ec);
    if (ec) return false;
    if (size != nullptr) *size = n;
    return true;
}

bool read_file(const fs::path &path, Bytes &data, std::string &error) {
    std::string inside;
    if (const auto zip = archive_of(path, inside)) {
        const ZipArchive::Entry *entry = zip->find(inside);
        if (entry == nullptr) error = "cannot open " + text(path);
        else if (entry->encrypted()) error = "it needs a password: " + text(path);
        else if (!entry->readable()) error = "compressed in a way that is not supported: " + text(path);
        else if (!zip->read(*entry, data)) error = "damaged, or its drive is gone: " + text(path);
        else return true;
        return false;
    }
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        error = "cannot open " + text(path);
        return false;
    }
    const std::streamsize n = in.tellg();
    if (n <= 0 || n > (std::streamsize(1) << 30)) {
        error = "unexpected size of " + text(path);
        return false;
    }
    data.resize(static_cast<std::size_t>(n));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char *>(data.data()), n)) {
        error = "cannot read " + text(path);
        return false;
    }
    return true;
}

} // namespace mhf::psp::textures
