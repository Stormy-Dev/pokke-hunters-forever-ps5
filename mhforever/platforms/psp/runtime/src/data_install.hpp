#pragma once

// Freedom Unite's "Data Install" answered from the disc image (RuntimeOptions::data_install_from_disc).
//
// The game's menu can copy most of DATA.BIN to the memory stick: "<disc id>DAT/00000000", "00000001", ... of up to
// 0x370000 bytes, each holding some of the archive's files one after another, byte for byte as they are on the disc
// (whole blocks, still scrambled). Which files belong to it the game knows from a table in its executable: the SHA-1 of
// every file unscrambled, up to its exact size, and zeros for those it always reads from the disc (such as the code
// overlays).
// From the image and that table the copies' contents can be told without making them.

#include "data_bin.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace mhf::psp {

struct DataInstall {
    struct Part {
        std::uint64_t offset{}, size{}; // in DATA.BIN, in bytes
    };
    struct File {
        std::vector<Part> parts; // one after another
        std::uint64_t size{};
    };
    std::vector<File> files; // by their number, which is their name
    std::vector<std::array<std::uint8_t, 20>> digests; // the table: by the file's number in DATA.BIN
};

// The largest file the game makes.
inline constexpr std::uint64_t kDataInstallFileSize = 0x370000;

// Nothing when `executable` has no table that fits this archive: the game has no data install, or it is not known.
[[nodiscard]] std::optional<DataInstall> plan_data_install(const mhf::mhfu::DataBin &archive,
                                                           std::span<const std::uint8_t> executable);

// Whether the archive's file at this byte of DATA.BIN is the one the table wants. The game compares every file it read from
// its data install; on a disc image somebody changed, one may differ.
[[nodiscard]] bool data_install_file_fits(const mhf::mhfu::DataBin &archive, const DataInstall &install, std::uint64_t offset);

} // namespace mhf::psp
