#pragma once

// Reads a game's code overlays from its disc image (docs/04-recompiler.md §4): the tool mhfu_extract_overlays writes them
// to files, a console that recompiles the player's own disc keeps them (platforms/psp/setup). Never holds more than one.

#include "data_bin.hpp"
#include "iso9660.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace mhf::mhfu {

struct ExtractedOverlay {
    OverlayHeader header;
    std::uint32_t file_id{};         // its number in DATA.BIN
    std::vector<std::uint8_t> bytes; // the header, the code and the data
};

enum class ExtractStatus {
    Ok,
    NoArchive,           // the image has no DATA.BIN
    EncryptedExecutable, // the executable given is not the plain one
    WrongExecutable,     // DATA.BIN cannot be read with it
    SinkFailed,          // the caller could not keep an overlay
    Stopped,
};

struct ExtractResult {
    ExtractStatus status{ExtractStatus::Ok};
    std::size_t files{};      // in DATA.BIN
    std::size_t overlays{};   // handed over
    std::size_t candidates{}; // tables tried (WrongExecutable)
    std::vector<std::string> warnings;
};

struct ExtractOptions {
    std::function<void(std::size_t file, std::size_t files)> progress; // after each file of DATA.BIN
    const std::atomic<bool>* stop{};                                   // looked at before each file
};

// Hands every overlay to `sink`, in the order of DATA.BIN; false from it ends the run. Throws std::runtime_error when the
// image cannot be read.
ExtractResult extract_overlays(psp::IsoImage& iso, std::span<const std::uint8_t> executable,
                               const std::function<bool(ExtractedOverlay&&)>& sink, const ExtractOptions& options = {});

} // namespace mhf::mhfu
