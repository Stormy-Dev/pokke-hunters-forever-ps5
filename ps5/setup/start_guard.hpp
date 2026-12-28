// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Counts the starts of a game that did not get far (starts.txt beside its code), so that code which crashes can be offered to
// be made again. It knows nothing of saves and touches none.

#include <filesystem>

namespace mhf::ps5 {

inline constexpr int kFailedStarts = 2; // from here on the setup asks

[[nodiscard]] int failed_starts(const std::filesystem::path &folder);
void start_begins(const std::filesystem::path &folder); // counts as failed until start_is_good()
void start_is_good(const std::filesystem::path &folder);

} // namespace mhf::ps5
