// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Draws a SetupView at the display's full size, on the CPU: no shaders to compile before the first picture, and the same
// pixels on the PC, where the tests look at them. The background, the wood and the parchment are made in code; the game's
// pictures take the background's place once they are there (setup_art.hpp).
//
// Coordinates are those of a 1920x1080 picture. What stands still is drawn once for each view; a frame then costs only
// what moves.

#include "setup_art.hpp"
#include "setup_model.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace mhf::ps5 {

class SetupRenderer {
public:
    // `fonts` holds LiberationSans-Regular.ttf (for the letters the built-in fonts lack).
    SetupRenderer(int width, int height, const std::filesystem::path &fonts);
    ~SetupRenderer();
    SetupRenderer(const SetupRenderer &) = delete;
    SetupRenderer &operator=(const SetupRenderer &) = delete;

    void set_art(std::shared_ptr<const SetupArt> art);
    // The picture at `seconds` (any clock that only goes forward). Valid until the next call; RGBA, R in the low byte.
    const std::vector<std::uint32_t> &draw(const SetupView &view, double seconds);

    // Waits until the background with the game's pictures is made (it is made aside, and taken when it is there).
    void settle();

    // Texts of the last new view that did not fit where they belong (for the tests: there are none).
    [[nodiscard]] const std::vector<std::string> &overflows() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mhf::ps5
