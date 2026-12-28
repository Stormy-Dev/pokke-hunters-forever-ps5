#pragma once

// Direct code in memory, ready to run: the second kind of game module (../module/game_module.hpp is the first).

#include "file.hpp"

#include "game_module.hpp"

#include <memory>
#include <span>
#include <vector>

namespace mhf::psp::direct {

class Image {
public:
    Image();
    ~Image(); // nothing may run in it any more
    Image(const Image &) = delete;
    Image &operator=(const Image &) = delete;

    // `ram`: the size of the guest's memory in the runtimes that will run it. The code is written while its pages cannot be run,
    // and run once they cannot be written.
    [[nodiscard]] module::Result load(std::vector<Code> programs, std::uint32_t ram);
    // From a file (file.hpp), when it was made by this version, from this disc and this executable.elf.
    [[nodiscard]] module::Result load(std::span<const char> file, const module::Expected &expected, std::uint32_t ram);
    [[nodiscard]] module::Result load(FileContents file, const module::Expected &expected, std::uint32_t ram); // one that was read already
    // Only whether it was; nothing is loaded.
    [[nodiscard]] static module::Result fits(const FileHeader &file, const module::Expected &expected);

    [[nodiscard]] std::span<const Program *const> programs() const noexcept; // in the order given; empty before a load

    [[nodiscard]] std::span<const char> memory() const noexcept; // all of it: tables, code, unwind data

    struct Contents;

private:
    [[nodiscard]] module::Result place(std::vector<Code> programs, std::uint32_t ram);

    std::unique_ptr<Contents> contents_;
};

} // namespace mhf::psp::direct
