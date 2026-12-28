#include "disc.hpp"

#include "files.hpp"
#include "hash.hpp"
#include "param_sfo.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <fstream>
#include <span>
#include <sstream>
#include <system_error>
#include <utility>

namespace mhf::psp::setup {

namespace fs = std::filesystem;
namespace install = launcher::install;

namespace {

constexpr std::uint32_t kLargestExecutable = 64u << 20;
constexpr const char *kCopyAgain = "Copy the .iso again and wait until the copy has finished.";

std::string quoted(const fs::path &file) { return "\"" + shown(file.filename()) + "\""; }

SetupError gone(const fs::path &file) {
    return {SetupErrorCode::disc_gone, quoted(file) + " can no longer be read.",
            "If it is on a USB drive, connect the drive again. Otherwise copy the .iso again."};
}
SetupError changed(const fs::path &file) {
    return {SetupErrorCode::disc_changed, "The game in " + quoted(file) + " is not the one on the disc: it is patched, modded or damaged.",
            "Use an unchanged .iso of your own disc. If it is unchanged, copy it again."};
}

// The files "63-76 5542-5808" lists.
std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges_of(const std::string &text) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    std::istringstream in(text);
    for (std::string part; in >> part;) {
        const std::size_t dash = part.find('-');
        const auto first = static_cast<std::uint32_t>(std::stoul(part));
        out.emplace_back(first, dash == std::string::npos ? first : static_cast<std::uint32_t>(std::stoul(part.substr(dash + 1))));
    }
    return out;
}

} // namespace

std::uint64_t needed_size(const IsoImage &image) {
    std::uint64_t needed = 0;
    for (const auto &e : image.entries()) {
        if (e.is_directory || e.size == 0 || e.path.starts_with("/PSP_GAME/SYSDIR/UPDATE/")) continue;
        needed = std::max(needed, std::uint64_t{e.lba} * IsoImage::kSectorSize + e.size);
    }
    return needed;
}

SetupError prepare_disc(const fs::path &file, PreparedDisc &out, const Control &control) {
    out = {};
    control.tell(SetupStep::check_disc, 0, 1, shown(file.filename()));
    Search look;
    DiscHit hit;
    if (!look.disc_at(file, hit)) {
        std::error_code ec;
        if (!fs::exists(file, ec)) return gone(file);
        hit.file = file;
        hit.state = DiscState::unreadable;
    }
    if (hit.state == DiscState::copying && hit.needed > hit.size) hit.state = DiscState::incomplete;
    if (SetupError error = explain(hit)) return error;
    if (hit.release == nullptr) return {SetupErrorCode::disc_incomplete, quoted(file) + " is not complete.", kCopyAgain};
    if (control.stopped()) return stopped_error();

    install::Bytes encrypted;
    try {
        IsoImage image(file);
        const auto exe = image.find("/PSP_GAME/SYSDIR/EBOOT.BIN");
        if (!exe || exe->is_directory || exe->size > kLargestExecutable || !image.find("/PSP_GAME/USRDIR/DATA.BIN")) return changed(file);
        encrypted = image.read_file(*exe, 0, exe->size);
    } catch (const std::exception &) {
        return gone(file);
    }
    control.tell(SetupStep::check_disc, 1, 1, hit.disc_id);
    if (control.stopped()) return stopped_error();

    control.tell(SetupStep::decrypt, 0, 1);
    install::PrepareResult prepared = install::prepare_executable(encrypted, hit.release->executable, install::builtin_decryptor());
    switch (prepared.status) {
    case install::PrepareStatus::Ok: break;
    case install::PrepareStatus::UnknownRelease:
    case install::PrepareStatus::EncryptedMismatch: return changed(file);
    case install::PrepareStatus::DecryptorUnavailable:
    case install::PrepareStatus::DecryptFailed:
    case install::PrepareStatus::ResultMismatch:
        return {SetupErrorCode::decrypt_failed, "The game's program in " + quoted(file) + " could not be prepared.",
                "Copy the .iso again. If it happens again, please report it."};
    }
    out.release = hit.release;
    out.executable = std::move(prepared.executable);
    control.tell(SetupStep::decrypt, 1, 1);
    return {};
}

SetupError keep_executable(const PreparedDisc &disc, const fs::path &file) {
    std::error_code ec;
    if (fs::file_size(file, ec) == disc.executable.size() && !ec) {
        std::ifstream in(file, std::ios::binary);
        std::vector<std::uint8_t> there(disc.executable.size());
        in.read(reinterpret_cast<char *>(there.data()), static_cast<std::streamsize>(there.size()));
        if (in && there == disc.executable) return {};
    }
    return write_whole(file, disc.executable);
}

SetupError extract_disc(const fs::path &file, const PreparedDisc &disc, const std::function<bool(mhfu::ExtractedOverlay &&)> &sink,
                        const Control &control) {
    if (disc.release == nullptr) return changed(file);
    // The code is checked as region.toml records it: header and text of each overlay, in the order of the files.
    launcher::Sha1 sha;
    const auto ranges = ranges_of(disc.release->overlay_files);
    std::string name;
    const auto check = [&](mhfu::ExtractedOverlay &&overlay) {
        const bool counted = std::any_of(ranges.begin(), ranges.end(),
                                         [&](const auto &r) { return overlay.file_id >= r.first && overlay.file_id <= r.second; });
        if (counted) sha.update(overlay.bytes.data(), mhfu::OverlayHeader::kSize + overlay.header.text_size);
        name = overlay.header.name;
        return sink(std::move(overlay));
    };
    mhfu::ExtractOptions options;
    options.stop = control.stop;
    options.progress = [&](std::size_t done, std::size_t total) { control.tell(SetupStep::extract, done, total, name); };
    try {
        IsoImage image(file);
        const auto result = mhfu::extract_overlays(image, disc.executable, check, options);
        switch (result.status) {
        case mhfu::ExtractStatus::Ok: break;
        case mhfu::ExtractStatus::Stopped: return stopped_error();
        case mhfu::ExtractStatus::SinkFailed:
            return {SetupErrorCode::write_failed, "The game's code could not be kept.", "Check the free space, then try again."};
        case mhfu::ExtractStatus::NoArchive:
        case mhfu::ExtractStatus::EncryptedExecutable:
        case mhfu::ExtractStatus::WrongExecutable: return changed(file);
        }
    } catch (const std::exception &) {
        return gone(file);
    }
    const auto digest = sha.finish();
    if (launcher::to_hex(digest.data(), digest.size()) != disc.release->overlays_sha1) return changed(file);
    return {};
}

SetupError verify_disc(const fs::path &file, PreparedDisc &out, const Control &control) {
    if (SetupError error = prepare_disc(file, out, control)) return error;
    return extract_disc(file, out, [](mhfu::ExtractedOverlay &&) { return true; }, control);
}

namespace {

std::string time_of(const fs::path &file, std::error_code &ec) {
    const auto written = fs::last_write_time(file, ec);
    return ec ? std::string() : std::to_string(static_cast<long long>(written.time_since_epoch().count()));
}

} // namespace

bool remember_disc(Remembered &to, const fs::path &file, const std::string &disc_id) {
    std::error_code ec;
    const std::uint64_t size = fs::file_size(file, ec);
    if (ec) return false;
    const std::string written = time_of(file, ec);
    if (ec) return false;
    to.values["disc.path"] = shown(file);
    to.values["disc.id"] = disc_id;
    to.values["disc.size"] = std::to_string(size);
    to.values["disc.time"] = written;
    return true;
}

KnownDisc known_disc(const Remembered &from) {
    const auto value = [&](const char *key) {
        const auto it = from.values.find(key);
        return it == from.values.end() ? std::string() : it->second;
    };
    KnownDisc disc;
    const std::string path = value("disc.path");
    if (path.empty()) return disc;
    disc.file = fs::path(std::u8string(path.begin(), path.end()));
    disc.disc_id = value("disc.id");
    std::error_code ec;
    const std::uint64_t size = fs::file_size(disc.file, ec);
    if (ec) disc.state = KnownDisc::State::gone;
    else disc.state = std::to_string(size) == value("disc.size") && time_of(disc.file, ec) == value("disc.time") ? KnownDisc::State::same
                                                                                                              : KnownDisc::State::changed;
    return disc;
}

} // namespace mhf::psp::setup
