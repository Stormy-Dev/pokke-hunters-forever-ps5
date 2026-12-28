#pragma once

// Files written so that half of one is never taken for the whole: under a name of their own first (.part), then renamed.

#include "status.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>

namespace mhf::psp::setup {

[[nodiscard]] std::string shown(const std::filesystem::path &path); // UTF-8

// Room for `bytes` more in `folder` (or the nearest folder above it that exists)? An error when there is not; none when the
// system does not say. Only a first look: the system's number may be wrong (a PS5 says the same for every drive), so a drive
// that turns out to be full while it is written to is the same error.
[[nodiscard]] SetupError check_space(const std::filesystem::path &folder, std::uint64_t bytes);

// What to say when a write failed with this errno.
[[nodiscard]] SetupError write_error(int code, const std::filesystem::path &file);

// These two write only to the file named, for which the app has a folder of its own: a console may let it read a drive
// (M.2) and not write there. When they fail nothing of the new file is left and one that was there stays.
[[nodiscard]] SetupError write_whole(const std::filesystem::path &file, std::span<const std::uint8_t> data);

// Copies a file (a disc image from a USB drive) to `to`, whose folder is made. The original is only read.
[[nodiscard]] SetupError copy_whole(const std::filesystem::path &from, const std::filesystem::path &to, const Control &control);

} // namespace mhf::psp::setup
