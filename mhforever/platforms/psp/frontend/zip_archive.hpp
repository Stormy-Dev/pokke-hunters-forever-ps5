#pragma once

// Reads files straight from a ZIP archive, so that a texture pack need not be unpacked: stored or deflated ones, ZIP64 too.
// The list of its files is read once; a file is read when it is asked for, by any thread, several at a time. When a read
// fails (a USB drive that was unplugged, or mounted anew after rest mode) the archive is opened again, and read on if it is
// still the same one.
//
// A file in an archive has a path like any other: "/usb/pack.zip/ui/a.png". read_file() reads both kinds.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace mhf::psp::textures {

class ZipArchive {
public:
    struct Entry {
        std::string name; // UTF-8, with '/' for '\'; folders, and names leading out of the archive, are left out
        std::uint32_t flags = 0, method = 0, crc = 0;
        std::uint64_t packed = 0, size = 0, local = 0;
        [[nodiscard]] bool encrypted() const { return (flags & 1u) != 0; }
        [[nodiscard]] bool readable() const { return !encrypted() && (method == 0 || method == 8); }
    };

    // nullptr when the file is no ZIP, or its end is missing (a copy not finished); `error` then says so, for the player. One
    // that is open already is shared.
    static std::shared_ptr<const ZipArchive> open(const std::filesystem::path &file, std::string *error = nullptr);

    [[nodiscard]] const std::filesystem::path &file() const noexcept { return file_; }
    [[nodiscard]] const std::vector<Entry> &entries() const noexcept { return entries_; }
    [[nodiscard]] const Entry *find(const std::string &name) const;
    // The file's bytes, checked against its checksum. False when they are damaged or cannot be read.
    [[nodiscard]] bool read(const Entry &entry, std::vector<std::uint8_t> &out) const;

private:
    class File;
    ZipArchive() = default;
    bool load();
    [[nodiscard]] bool read_at(std::uint64_t at, std::size_t bytes, std::vector<std::uint8_t> &out) const;

    std::filesystem::path file_;
    std::string text_; // the same, as the paths into it begin
    mutable std::mutex mutex_;
    mutable std::shared_ptr<const File> in_; // under mutex_; nullptr while it cannot be opened
    std::uint64_t size_ = 0;
    std::vector<std::uint8_t> end_; // the archive's last bytes: the same after opening it again, or it is another one
    std::vector<Entry> entries_;
    std::unordered_map<std::string, std::size_t> by_name_;

    friend std::shared_ptr<const ZipArchive> archive_of(const std::filesystem::path &path, std::string &inside);
};

// The archive `path` leads into, of those that are open (a pack keeps its own open), and the rest of the path inside it (""
// for the archive itself); nullptr for a path of the file system.
std::shared_ptr<const ZipArchive> archive_of(const std::filesystem::path &path, std::string &inside);

// The whole file at `path`, in an archive that is open or in a folder.
[[nodiscard]] bool read_file(const std::filesystem::path &path, std::vector<std::uint8_t> &data, std::string &error);
// Whether there is a file at `path`, in either.
[[nodiscard]] bool file_there(const std::filesystem::path &path, std::uint64_t *size = nullptr);

} // namespace mhf::psp::textures
