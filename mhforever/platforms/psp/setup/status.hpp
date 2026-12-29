#pragma once

// What setting the game up from the player's own disc image tells whoever shows it: the step it is in, how far it is, and
// what went wrong with what to do about it. The one definition for all that take part (finding the disc, recompiling it,
// the screen); this header needs nothing else. The work runs on a thread of its own; a screen only reads the last report.

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

namespace mhf::psp::setup {

// The lists are macros so that a test can go through all of them: every step and every code needs its text.
#define MHF_SETUP_STEPS(X) \
    X(find_disc)       /* looking for a disc image */ \
    X(find_textures)   /* looking for a texture pack */ \
    X(copy_files)      /* an image from a USB drive to the console */ \
    X(unpack_textures) /* reserved: archives are read where they are */ \
    X(check_disc) \
    X(decrypt)         /* the game's program */ \
    X(extract)         /* the code overlays */ \
    X(analyse) \
    X(translate) \
    X(write) \
    X(sharpen)         /* a texture pack made from the disc's own textures */ \
    X(done)

#define MHF_SETUP_ERRORS(X) \
    X(stopped)            /* by the player: nothing to show */ \
    X(disc_gone)          /* the file or its drive went away */ \
    X(disc_unreadable)    /* the drive gives errors, or this is no PSP disc image */ \
    X(disc_incomplete)    /* shorter than its own table of contents says: half a copy */ \
    X(disc_compressed)    /* CSO, ZSO, DAX, CHD */ \
    X(disc_archived)      /* a ZIP around the image */ \
    X(disc_changed)       /* the game's code is not the disc's: modded, patched or damaged */ \
    X(other_game)         /* a PSP disc, but none this app can play */ \
    X(other_version)      /* the right disc number, another revision */ \
    X(decrypt_failed) \
    X(translate_failed) \
    X(pack_unreadable)    /* a texture pack that is damaged or gone */ \
    X(pack_archived)      /* reserved: a texture pack in a ZIP is read where it is */ \
    X(pack_unsafe)        /* reserved: such names in an archive are left out */ \
    X(textures_failed)    /* the graphics processor could not make the disc's textures larger */ \
    X(pack_unsupported)   /* a password, or a compression that is not read */ \
    X(drives_not_visible) /* the console shows this app no drives */ \
    X(search_cut_short)   /* the search's limits ended it before it had looked at everything */ \
    X(no_space) \
    X(write_failed)

#define MHF_SETUP_ENTRY(name) name,
enum class SetupStep { MHF_SETUP_STEPS(MHF_SETUP_ENTRY) };
enum class SetupErrorCode { none, MHF_SETUP_ERRORS(MHF_SETUP_ENTRY) };
#undef MHF_SETUP_ENTRY

#define MHF_SETUP_ENTRY(name) SetupStep::name,
inline constexpr SetupStep kSetupSteps[] = {MHF_SETUP_STEPS(MHF_SETUP_ENTRY)};
#undef MHF_SETUP_ENTRY
#define MHF_SETUP_ENTRY(name) SetupErrorCode::name,
inline constexpr SetupErrorCode kSetupErrorCodes[] = {MHF_SETUP_ERRORS(MHF_SETUP_ENTRY)}; // all but none
#undef MHF_SETUP_ENTRY

// For logs and tests: "disc_gone".
[[nodiscard]] constexpr const char *name_of(SetupStep step) {
    switch (step) {
#define MHF_SETUP_ENTRY(name) \
    case SetupStep::name: return #name;
        MHF_SETUP_STEPS(MHF_SETUP_ENTRY)
#undef MHF_SETUP_ENTRY
    }
    return "";
}
[[nodiscard]] constexpr const char *name_of(SetupErrorCode code) {
    switch (code) {
    case SetupErrorCode::none: return "none";
#define MHF_SETUP_ENTRY(name) \
    case SetupErrorCode::name: return #name;
        MHF_SETUP_ERRORS(MHF_SETUP_ENTRY)
#undef MHF_SETUP_ENTRY
    }
    return "";
}

struct SetupProgress {
    SetupStep step = SetupStep::find_disc;
    std::uint64_t done = 0, total = 0; // bytes or things, as the step counts; total 0: not known
    std::string detail;                // what is being worked on, for a small line under the bar
};

struct SetupError {
    SetupErrorCode code = SetupErrorCode::none;
    std::string what; // what is wrong, in plain English; a screen may have words of its own for the code
    std::string todo; // what to do next, for someone who has never done this
    explicit operator bool() const { return code != SetupErrorCode::none; }
};

// How the work reports and is told to end. Both may be left out. The report comes from the working thread.
struct Control {
    std::function<void(const SetupProgress &)> report;
    const std::atomic<bool> *stop = nullptr;

    [[nodiscard]] bool stopped() const { return stop != nullptr && stop->load(std::memory_order_relaxed); }
    void tell(SetupStep step, std::uint64_t done, std::uint64_t total, std::string detail = {}) const {
        if (report) report({step, done, total, std::move(detail)});
    }
};

[[nodiscard]] inline SetupError stopped_error() { return {SetupErrorCode::stopped, "Stopped.", {}}; }

} // namespace mhf::psp::setup
