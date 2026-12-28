#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mhf::psp {

// The drive gives an error or the image is gone, as opposed to an image with something wrong in it.
class ImageReadError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Minimal read-only ISO9660 reader for PSP UMD images (2048-byte sectors, no Joliet/UDF).
class IsoImage {
public:
    struct Entry {
        std::string path;   // absolute, with original casing, without ";1" (e.g. "/PSP_GAME/USRDIR/DATA.BIN")
        std::uint32_t lba{};
        std::uint32_t size{};
        bool is_directory{};
    };

    static constexpr std::uint32_t kSectorSize = 2048;

    // Opens the image and indexes every file. Throws std::runtime_error on malformed images.
    explicit IsoImage(const std::filesystem::path& path);

    [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }

    // How far the files reach into the image, and its size: an image cut short (a copy that stopped) is smaller.
    [[nodiscard]] std::uint64_t needed_size() const noexcept { return needed_size_; }
    [[nodiscard]] std::uint64_t image_size() const noexcept { return image_size_; }

    // The image's size in bytes.
    [[nodiscard]] std::uint64_t size() const noexcept { return image_size_; }

    // Case-insensitive lookup of a file by absolute path.
    [[nodiscard]] std::optional<Entry> find(std::string_view path) const;

    // Reads `size` bytes starting at byte `offset` from the beginning of the image. When the file fails (a drive that was
    // taken away and is back) it is opened again if it is still the same image; else throws ImageReadError.
    [[nodiscard]] std::vector<std::uint8_t> read_bytes(std::uint64_t offset, std::size_t size);

    // Reads `size` bytes at `offset` inside a file entry. The range must be within the file.
    [[nodiscard]] std::vector<std::uint8_t> read_file(const Entry& entry, std::uint64_t offset, std::size_t size);

private:
    void walk_directory(std::uint32_t lba, std::uint32_t size, const std::string& prefix, int depth);

    bool try_read(std::uint64_t offset, std::vector<std::uint8_t>& buffer);
    bool reopen();

    std::filesystem::path path_;
    std::ifstream file_;
    std::vector<std::uint8_t> descriptor_; // the volume's, to know the image again
    std::uint64_t image_size_{}, needed_size_{};
    std::unordered_set<std::uint32_t> walked_; // the directories read, by where they are
    std::vector<Entry> entries_;
    std::unordered_map<std::string, std::size_t> entries_by_path_;
};

} // namespace mhf::psp
