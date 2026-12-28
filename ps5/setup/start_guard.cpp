// SPDX-License-Identifier: GPL-3.0-or-later
#include "start_guard.hpp"

#include "files.hpp"

#include <algorithm>
#include <fstream>
#include <string>
#include <system_error>

namespace mhf::ps5 {
namespace {
std::filesystem::path file_in(const std::filesystem::path &folder) { return folder / "starts.txt"; }
} // namespace

int failed_starts(const std::filesystem::path &folder) {
    int count = 0;
    std::ifstream(file_in(folder)) >> count; // 0 when there is none, or something else is in it
    return std::clamp(count, 0, 99);
}

void start_begins(const std::filesystem::path &folder) {
    const std::string text = std::to_string(failed_starts(folder) + 1) + "\n";
    // Without it a start is only not counted.
    static_cast<void>(psp::setup::write_whole(file_in(folder), {reinterpret_cast<const std::uint8_t *>(text.data()), text.size()}));
}

void start_is_good(const std::filesystem::path &folder) {
    std::error_code ec;
    std::filesystem::remove(file_in(folder), ec);
}

} // namespace mhf::ps5
