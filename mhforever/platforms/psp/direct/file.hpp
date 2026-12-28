#pragma once

// The file of direct code: a header, the programs one after the other, and a seal. Little-endian, like both systems.

#include "translate.hpp"

#include <filesystem>
#include <span>
#include <optional>
#include <string>
#include <vector>

namespace mhf::psp::direct {

// The last character is the number of the layout (this file, Helper and TableHead): change it with them.
inline constexpr char kFileMagic[8] = {'M', 'H', 'F', 'C', 'O', 'D', 'E', '2'};

struct FileHeader {
    char magic[8];
    char version[65];
    char disc[24];
    char executable[65];
    char overlays[65]; // SHA-256 over all overlays, their data too; empty when the game has none
    char system[14]; // "ps5", "linux"
    std::uint32_t context_size;
};

// Empty when a text of the identity is too long.
[[nodiscard]] std::vector<char> write_file(std::span<const Code> programs, const Identity &identity);

struct FileContents {
    FileHeader header{};
    std::vector<Code> programs;
};
// Checks the seal, every length and every number in it; throws std::runtime_error, with what is wrong. What a seal cannot tell
// (another disc, another version) is in the header, for the caller to compare before it uses the code: an empty version is a
// file of another layout or system, of which nothing else was read.
[[nodiscard]] FileContents read_file(std::span<const char> file);

// All of a file in one read; std::nullopt when it does not begin as one of direct code, or cannot be opened.
[[nodiscard]] std::optional<std::vector<char>> read_bytes(const std::filesystem::path &path);

} // namespace mhf::psp::direct
