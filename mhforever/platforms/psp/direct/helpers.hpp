#pragma once

// What direct code calls (format.hpp, Helper), and what it finds there.

#include "image.hpp"

#include "psprecomp/decoder.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <vector>

namespace mhf::psp::direct {

// One program of an image: TableHead::image of its table.
struct Loaded {
    Code code; // its numbers and names; not the bytes
    // Looked up when first asked for, as generated C++ does.
    struct Named {
        std::atomic<bool> known{false};
        std::atomic<HookFunction> hook{nullptr};
        std::atomic<bool> enabled{false};
    };
    std::vector<psprecomp::DecodedInstruction> instructions;
    std::unique_ptr<Named[]> hooks, patches; // by the number of the name
    std::vector<ImportEntry> imports;
    std::vector<FunctionEntry> functions;
    std::vector<CallPatchEntry> call_patches;
    std::vector<FunctionReach> reach;
    std::unique_ptr<Program> program;
    const std::uint8_t *start{}, *end{}; // of its code
};

void fill_helpers(const void **table) noexcept; // Helper::Count addresses
[[nodiscard]] bool watches_writes() noexcept;   // GuestMemory reports stores (a developer's switch): none may pass it by

} // namespace mhf::psp::direct
