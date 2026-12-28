#pragma once

// A game's recompiled code as a file of its own (docs/24-game-module.md). The program is built without any of it and loads
// the module at start: for a system whose packages must not carry code made from a disc, the player makes the module from
// their own copy. The usual build links the code into the program and uses nothing of this.

#include "module_info.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mhf::psp::module {

// The file ends with this after the ELF (seal_module.py): a copy cut short or changed on its way is told from a good one.
struct Seal {
    char magic[8]; // kSealMagic
    std::uint32_t size;
    std::uint32_t crc32;
};
inline constexpr char kSealMagic[8] = {'M', 'H', 'F', 'S', 'E', 'A', 'L', '1'};
[[nodiscard]] std::uint32_t crc32(std::span<const char> bytes) noexcept;

enum class Problem { None, Missing, Damaged, OtherVersion, OtherDisc, OtherExecutable, System };

struct Result {
    Problem problem = Problem::None;
    std::string message{}; // for the player, one line
    std::string versions{}; // of an OtherVersion, for a host with words of its own: "of format 1 (1a2b3c4d), this version needs ..."
    explicit operator bool() const noexcept { return problem == Problem::None; }
};

// What the program expects of the module.
struct Expected {
    std::string_view abi;
    std::string_view disc;
    // SHA-256 of the executable.elf the program is about to run, as sha256_file writes it. Another edition of the same disc has
    // the same number and the same entry point, but the module's code would be wrong for it. Without it no module is loaded.
    std::string_view executable;
    std::uint32_t format = 0; // the number of `abi`, for messages (Info::format)
};

// The address of what a module may import, by its symbol name; null for anything else.
[[nodiscard]] void *import_address(std::string_view name) noexcept;

// A module in memory: read and write while it is loaded, then each page as its segment says and never both writable and
// executable. Everything read from the file is checked against its bounds first.
class Image {
public:
    Image() = default;
    ~Image();
    Image(const Image &) = delete;
    Image &operator=(const Image &) = delete;

    // `unwind`: exceptions pass through the module's functions (its .eh_frame is registered).
    [[nodiscard]] Result load(const std::filesystem::path &path, const Expected &expected, bool unwind = true);
    [[nodiscard]] Result load(std::span<const char> file, const Expected &expected, bool unwind = true);
    [[nodiscard]] const Info *info() const noexcept { return info_; }
    [[nodiscard]] const void *base() const noexcept { return memory_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
    char *memory_ = nullptr;
    std::size_t size_ = 0;
    const Info *info_ = nullptr;
    const char *frames_ = nullptr;
};

// The process's game module: loaded once and kept until the process ends, as guest threads may be in it at any time.
[[nodiscard]] Result load_game(const std::filesystem::path &path, const Expected &expected);
// For code of another kind (../direct/image.hpp), kept as long: it becomes the process's, unless there is one already.
void set_game_programs(std::span<const Program *const> programs) noexcept;
// Its programs, the main one first; empty before load_game.
[[nodiscard]] std::span<const Program *const> game_programs() noexcept;

} // namespace mhf::psp::module
