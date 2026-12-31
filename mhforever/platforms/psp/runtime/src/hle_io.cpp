// IoFileMgrForUser and StdioForUser over host folders (docs/05-runtime-hle.md).
//
// Devices: "ms0:" (memory stick) → options.memstick_root, "disc0:"/"umd0:"/"umd1:" → options.disc_root,
// "host0:" → options.host_root (closed unless a developer sets it). Asynchronous calls complete immediately; their result is kept for WaitAsync/PollAsync.

#include "code_mods.hpp"
#include "data_install.hpp"
#include "hle.hpp"
#include "kernel.hpp"

#include "iso9660.hpp"
#include "host/disc_reads.hpp"
#include "modded_archive.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace mhf::psp::hle {

namespace {

using mhf::psp::IsoImage;

constexpr std::uint32_t kOpenRead = 0x0001u;
constexpr std::uint32_t kOpenWrite = 0x0002u;
constexpr std::uint32_t kOpenAppend = 0x0100u;
constexpr std::uint32_t kOpenCreate = 0x0200u;
constexpr std::uint32_t kOpenTruncate = 0x0400u;
constexpr std::uint32_t kOpenExclusive = 0x0800u;
constexpr int kFirstFd = 3;
constexpr int kMaxFds = 64;

struct OpenFile {
    std::FILE *file{};       // host file, or null for a file inside the disc image
    std::string psp_path;
    std::int64_t async_result{};
    bool async_pending{};
    // Disc image files: byte range inside the image and the current position.
    std::uint64_t image_offset{};
    std::uint64_t image_size{};
    std::uint64_t position{};
    const DataInstall::File *installed{}; // a file of the data install: its parts in DATA.BIN, which image_offset is then
};

struct OpenDir {
    std::vector<fs::directory_entry> entries;
    std::size_t next{};
};

struct DiscDir {
    std::vector<IsoImage::Entry> entries;
    std::size_t next{};
};

struct IoState {
    std::map<int, OpenFile> files;
    std::map<int, OpenDir> dirs;
    std::map<int, DiscDir> disc_dirs;
    std::string cwd = "disc0:/PSP_GAME/USRDIR";
    std::unique_ptr<IsoImage> disc;
    bool disc_checked{};

    IoState() = default;
    IoState(const IoState &) = delete;
    IoState &operator=(const IoState &) = delete;
    ~IoState() {
        for (auto &[fd, f] : files) {
            if (f.file != nullptr) std::fclose(f.file);
        }
    }
    // DATA.BIN with the player's mods in it, in place of the disc's. The files that grew are past the image's end.
    std::optional<mhf::mhfu::ModdedArchive> archive;
    std::uint64_t archive_start{}, archive_size{}; // where the original is in the image
    std::optional<DataInstall> install; // RuntimeOptions::data_install_from_disc
    std::optional<mhf::mhfu::DataBin> install_source;
    std::uint64_t install_archive{}; // where DATA.BIN is in the image
    // Set on the game's thread, after `install`; savedata requests look at it from theirs.
    enum class Install : std::uint8_t { NotYet, Served, Unknown };
    std::atomic<Install> install_state{Install::NotYet};
    std::chrono::steady_clock::time_point install_retry{};
    std::chrono::milliseconds install_pause{};      // between tries
    std::optional<std::uint64_t> install_last_read; // a byte of DATA.BIN in the last file read from the install, not compared yet
    bool install_refused{};
};

constexpr const char *kArchivePath = "/PSP_GAME/USRDIR/DATA.BIN";

// What options.mods lists.
struct ModList {
    struct Code {
        fs::path path;
        std::optional<std::uint32_t> file;    // changes to the overlay with this number in DATA.BIN; none: to the executable
        std::optional<std::size_t> options{}; // of its mod: a place among `options`
    };
    std::map<std::uint32_t, fs::path> files; // in place of the game's, by their number in DATA.BIN
    std::vector<Code> code;
    std::vector<mhf::mhfu::ModOptions> options;
};

ModList read_mod_list(const fs::path &list) {
    ModList mods;
    // "options=<mod>\t<name>" and an "option=" line for each go before the files of a mod that has them, and "options=" after.
    std::optional<std::size_t> options;
    std::ifstream in(list, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const auto equals = line.find('=');
        if (equals == std::string::npos) continue;
        const fs::path path(std::u8string(line.begin() + static_cast<std::ptrdiff_t>(equals) + 1, line.end()));
        std::string what = line.substr(0, equals);
        if (what == "code") {
            mods.code.push_back({path, std::nullopt, options});
            continue;
        }
        if (what == "options") {
            options.reset();
            const auto tab = line.find('\t', equals);
            if (tab == std::string::npos) continue;
            options = mods.options.size();
            mods.options.push_back({line.substr(equals + 1, tab - equals - 1), line.substr(tab + 1), {}});
            continue;
        }
        if (what == "option") {
            if (!options) continue;
            auto option = mhf::mhfu::read_option_line(std::string_view(line).substr(equals + 1));
            auto &all = mods.options[*options].options;
            if (option) {
                all.push_back(std::move(*option));
            } else { // the values go by their place, so none is right without it
                all.clear();
                options.reset();
            }
            continue;
        }
        const bool patch = what.starts_with("patch ");
        if (patch) what.erase(0, 6);
        if (what.empty() || what.size() > 9 || what.find_first_not_of("0123456789") != std::string::npos) continue;
        const auto number = static_cast<std::uint32_t>(std::stoul(what));
        if (patch) mods.code.push_back({path, number, options});
        else mods.files[number] = path;
    }
    return mods;
}

std::vector<std::uint8_t> file_bytes(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void open_modded_archive(IoState &s, const RuntimeOptions &options) {
    const auto entry = s.disc->find(kArchivePath);
    if (!entry) return;
    const auto files = read_mod_list(options.mods).files;
    if (files.empty()) return;
    s.archive_start = static_cast<std::uint64_t>(entry->lba) * IsoImage::kSectorSize;
    s.archive_size = entry->size;
    std::vector<std::string> problems;
    try {
        s.archive = mhf::mhfu::ModdedArchive::open(
            [disc = s.disc.get(), start = s.archive_start](std::uint64_t offset, std::size_t size) {
                return disc->read_bytes(start + offset, size);
            },
            s.archive_size, s.disc->size() - s.archive_start,
            mhf::mhfu::find_substitution_table_candidates(file_bytes(options.executable)), files, problems);
    } catch (const std::exception &e) {
        problems.emplace_back(e.what());
    }
    for (const std::string &problem : problems) std::fprintf(stderr, "[mods] %s\n", problem.c_str());
    std::fprintf(stderr, "[mods] %zu files of the game replaced\n", s.archive ? s.archive->replaced() : std::size_t{0});
}

IoState &state(Runtime &rt) {
    auto &s = rt.state<IoState>();
    if (!s.disc_checked) {
        s.disc_checked = true;
        if (!rt.options().disc_image.empty()) {
            s.disc = std::make_unique<IsoImage>(rt.options().disc_image);
            if (!rt.options().mods.empty()) open_modded_archive(s, rt.options());
        }
    }
    return s;
}

// Bytes of the disc: the image's own, or the modded archive's where it stands in for the original.
std::vector<std::uint8_t> read_disc(IoState &s, std::uint64_t offset, std::size_t size) {
    if (!s.archive) return s.disc->read_bytes(offset, size);
    const std::uint64_t archive_end = s.archive_start + s.archive_size;
    const auto archived = [&](std::uint64_t at) { return (at >= s.archive_start && at < archive_end) || at >= s.disc->size(); };
    // One side of the archive's edges at a time.
    std::vector<std::uint8_t> out;
    out.reserve(size);
    while (out.size() < size) {
        const std::uint64_t at = offset + out.size();
        std::uint64_t part = size - out.size();
        for (const std::uint64_t edge : {s.archive_start, archive_end, s.disc->size()}) {
            if (at < edge) part = std::min(part, edge - at);
        }
        const auto bytes = archived(at) ? s.archive->read(at - s.archive_start, static_cast<std::size_t>(part))
                                        : s.disc->read_bytes(at, static_cast<std::size_t>(part));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return out;
}

// The same for the game: it cannot be told of a drive that is away, so it waits a moment for it to come back (after rest
// mode, say) and else the program ends, saying why. Only the thread that reads waits, as on a PSP: the others go on, and so do
// the window, the pad and the sound. They may close files meanwhile.
std::vector<std::uint8_t> read_disc_for_game(Runtime &rt, std::uint64_t offset, std::size_t size) {
    using Clock = std::chrono::steady_clock;
    IoState &s = state(rt);
    std::optional<Clock::time_point> until;
    while (true) {
        try {
            auto bytes = read_disc(s, offset, size);
            if (until) std::fprintf(stderr, "[disc] the disc image is back\n");
            return bytes;
        } catch (const mhf::psp::ImageReadError &) {
        }
        if (!until) {
            until = Clock::now() + hle::disc_patience;
            std::fprintf(stderr, "[disc] the disc image cannot be read; waiting for its drive\n");
        }
        if (Clock::now() >= *until) break;
        auto &kernel = rt.kernel();
        if (kernel.current() != nullptr) kernel.wait(mhf::psp::Kernel::WaitType::Delay, 0, kernel.now_us() + 100'000);
        else std::this_thread::sleep_for(std::chrono::milliseconds(100)); // in an interrupt: nothing else can run
    }
    std::fprintf(stderr, "[disc] the disc image cannot be read any more: is its drive still connected? The game ends here.\n");
    hle::finish_save(rt); // never in the middle of writing one
    rt.exit_program(mhf::psp::kExitDiscGone);
}

// A file of the disc, with the size of the modded archive when it is DATA.BIN.
std::optional<IsoImage::Entry> find_on_disc(const IoState &s, const std::string &inner) {
    auto entry = s.disc->find(inner);
    if (entry && s.archive && static_cast<std::uint64_t>(entry->lba) * IsoImage::kSectorSize == s.archive_start) {
        entry->size = static_cast<std::uint32_t>(s.archive->size());
    }
    return entry;
}

// Works out the data install the disc image stands in for (data_install.hpp), once. On the game's thread.
void prepare_data_install(Runtime &rt) {
    using Clock = std::chrono::steady_clock;
    const RuntimeOptions &options = rt.options();
    if (!options.data_install_from_disc || !options.mods.empty()) return;
    IoState &s = state(rt);
    const auto started = Clock::now();
    if (s.install_state != IoState::Install::NotYet || started < s.install_retry) return;
    try {
        if (const auto entry = s.disc ? s.disc->find(kArchivePath) : std::nullopt) {
            s.install_archive = static_cast<std::uint64_t>(entry->lba) * IsoImage::kSectorSize;
            const auto executable = file_bytes(options.executable);
            if (executable.empty()) throw std::runtime_error("the executable cannot be read");
            s.install_source = mhf::mhfu::DataBin::open(
                [&s](std::uint64_t offset, std::size_t size) { return s.disc->read_bytes(s.install_archive + offset, size); },
                entry->size, mhf::mhfu::find_substitution_table_candidates(executable));
            if (s.install_source) s.install = plan_data_install(*s.install_source, executable);
        }
    } catch (const std::exception &e) { // a drive that is away for a moment says nothing about the disc
        s.install_pause = s.install_pause.count() == 0 ? hle::data_install_retry
                                                       : std::min(s.install_pause * 2, std::chrono::milliseconds(60'000));
        std::fprintf(stderr, "[hle] data install: %s; trying again in %lld ms\n", e.what(), static_cast<long long>(s.install_pause.count()));
        s.install_retry = Clock::now() + s.install_pause;
        return;
    }
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    if (s.install) {
        std::fprintf(stderr, "[hle] data install: %zu files answered from the disc image (worked out in %.1f ms)\n",
                     s.install->files.size(), ms);
    } else {
        std::fprintf(stderr, "[hle] data install: not known for this disc, left to the memory stick (%.1f ms)\n", ms);
    }
    s.install_state = s.install ? IoState::Install::Served : IoState::Install::Unknown;
}

// Splits "device:/rest" (relative paths are resolved against the current directory).
std::pair<std::string, std::string> split_device(Runtime &rt, const std::string &psp_path) {
    std::string path = psp_path;
    if (path.find(':') == std::string::npos) {
        path = state(rt).cwd + "/" + path;
    }
    const auto colon = path.find(':');
    std::string device;
    for (const char c : path.substr(0, colon)) device.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    std::string rest = path.substr(colon + 1);
    // Collapse "//", "/./" and resolve "..".
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= rest.size()) {
        const auto slash = rest.find_first_of("/\\", start);
        const std::string part = rest.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    std::string normalized;
    for (const auto &p : parts) normalized += "/" + p;
    return {device, normalized.empty() ? "/" : normalized};
}

bool is_disc_device(const std::string &device) {
    return device == "disc0" || device == "umd0" || device == "umd1" || device == "umd";
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Maps a PSP path to a host path. Returns nothing for unknown devices or paths escaping the device root.
std::optional<fs::path> host_path(Runtime &rt, const std::string &psp_path) {
    std::string path = psp_path;
    if (path.find(':') == std::string::npos) {
        path = state(rt).cwd + "/" + path;
    }
    const auto colon = path.find(':');
    const std::string device = lower(path.substr(0, colon));
    std::string rest = path.substr(colon + 1);
    const auto &o = rt.options();
    fs::path root;
    if (device == "ms0" || device == "fatms0") root = o.memstick_root;
    else if (device == "disc0" || device == "umd0" || device == "umd1") root = o.disc_root;
    else if (device == "host0") root = o.host_root;
    else return std::nullopt;
    auto resolved = hle::resolve_under_root(root, rest);
    if (resolved && hle::hidden_by_mods(rt, *resolved)) return std::nullopt;
    return resolved;
}

int allocate_fd(IoState &s) {
    for (int fd = kFirstFd; fd < kMaxFds; ++fd) {
        if (!s.files.contains(fd) && !s.dirs.contains(fd) && !s.disc_dirs.contains(fd)) return fd;
    }
    return -1;
}

std::uint32_t open_on_disc(Runtime &, IoState &s, const std::string &path, const std::string &inner,
                           std::uint32_t flags) {
    if ((flags & kOpenWrite) != 0) return 0x8001001Eu; // read-only file system
    OpenFile f;
    f.psp_path = path;
    // Raw sector access: "/sce_lbn0x<lba>_size0x<bytes>".
    unsigned lba = 0, size = 0;
    if (std::sscanf(inner.c_str(), "/sce_lbn0x%x_size0x%x", &lba, &size) == 2 ||
        std::sscanf(inner.c_str(), "/sce_lbn%u_size%u", &lba, &size) == 2) {
        f.image_offset = static_cast<std::uint64_t>(lba) * IsoImage::kSectorSize;
        f.image_size = size;
    } else {
        const auto entry = find_on_disc(s, inner);
        if (!entry || entry->is_directory) return error::kIoFileNotFound;
        f.image_offset = static_cast<std::uint64_t>(entry->lba) * IsoImage::kSectorSize;
        f.image_size = entry->size;
    }
    const int fd = allocate_fd(s);
    if (fd < 0) return error::kIoTooManyOpen;
    s.files[fd] = std::move(f);
    return static_cast<std::uint32_t>(fd);
}

// A file of the data install, "00000000" and so on, from the disc image.
std::uint32_t open_installed(Runtime &rt, const DataInstall &install, const std::string &path, const std::string &name,
                             std::uint32_t flags) {
    if ((flags & kOpenWrite) != 0) return 0x8001001Eu; // read-only file system
    if (name.size() != 8 || name.find_first_not_of("0123456789") != std::string::npos) return error::kIoFileNotFound;
    const auto number = static_cast<std::size_t>(std::stoul(name));
    if (number >= install.files.size()) return error::kIoFileNotFound;
    auto &s = state(rt);
    const int fd = allocate_fd(s);
    if (fd < 0) return error::kIoTooManyOpen;
    OpenFile f;
    f.psp_path = path;
    f.installed = &install.files[number];
    f.image_size = f.installed->size;
    f.image_offset = s.install_archive;
    s.files[fd] = std::move(f);
    return static_cast<std::uint32_t>(fd);
}

// Where the byte at the file's position is in the disc image, and how many follow it there, up to `size`.
std::pair<std::uint64_t, std::uint32_t> image_place(const OpenFile &f, std::uint32_t size) {
    if (f.installed == nullptr) return {f.image_offset + f.position, size};
    std::uint64_t at = f.position;
    for (const auto &part : f.installed->parts) {
        if (at < part.size) {
            return {f.image_offset + part.offset + at, static_cast<std::uint32_t>(std::min<std::uint64_t>(size, part.size - at))};
        }
        at -= part.size;
    }
    throw std::runtime_error("data install: read past the end of a file"); // do_read stays inside image_size
}

std::uint32_t do_open(Runtime &rt, const std::string &path, std::uint32_t flags) {
    {
        auto &s = state(rt);
        const auto [device, inner] = split_device(rt, path);
        if (s.disc && is_disc_device(device)) {
            return open_on_disc(rt, s, path, inner, flags);
        }
    }
    const auto host = host_path(rt, path);
    if (!host) return error::kIoNoDevice;
    if (hle::data_install_at(rt, *host).here) {
        prepare_data_install(rt);
        if (const auto install = hle::data_install_at(rt, *host); install.here) {
            if (install.files == nullptr) return error::kIoFileNotFound;
            return open_installed(rt, *install.files, path, host->filename().string(), flags);
        }
    }
    std::error_code ec;
    const bool exists = fs::exists(*host, ec);
    if ((flags & kOpenExclusive) != 0 && (flags & kOpenCreate) != 0 && exists) return 0x80010011u; // EEXIST
    if (!exists && (flags & kOpenCreate) == 0) return error::kIoFileNotFound;
    if (fs::is_directory(*host, ec)) return 0x80010015u; // EISDIR
    const char *mode = "rb";
    // A mod keeps its data in its loader's folder ("ms0:/P3RDML"), which is there when the loader is.
    if (!exists && rt.code_mods() != nullptr) fs::create_directories(host->parent_path(), ec);
    if ((flags & kOpenWrite) != 0) {
        if ((flags & kOpenAppend) != 0) mode = (flags & kOpenRead) != 0 ? "a+b" : "ab";
        else if ((flags & kOpenTruncate) != 0 || !exists) mode = (flags & kOpenRead) != 0 ? "w+b" : "wb";
        else mode = "r+b";
    }
    std::FILE *f = std::fopen(host->string().c_str(), mode);
    if (f == nullptr) return error::kIoFileNotFound;
    auto &s = state(rt);
    const int fd = allocate_fd(s);
    if (fd < 0) {
        std::fclose(f);
        return error::kIoTooManyOpen;
    }
    s.files[fd] = OpenFile{f, path, 0, false};
    return static_cast<std::uint32_t>(fd);
}

OpenFile *file(Runtime &rt, int fd) {
    auto &s = state(rt);
    const auto it = s.files.find(fd);
    return it != s.files.end() ? &it->second : nullptr;
}

// Guest transfers are moved through a bounded buffer: the size comes from the game and may be huge.
constexpr std::uint32_t kIoChunk = 64u * 1024u;

std::int64_t do_read(Runtime &rt, int fd, std::uint32_t address, std::uint32_t size) {
    if (fd == 0) return 0;
    OpenFile *f = file(rt, fd);
    if (f == nullptr) return static_cast<std::int32_t>(error::kIoBadFile);
    if (size == 0) return 0;
    if (!rt.memory().contains(address, size)) {
        throw std::runtime_error("sceIoRead: buffer outside guest memory");
    }
    const gpu::LateFlips::Scope timed(gpu::LateFlips::kDisc);
    if (f->file == nullptr) {
        const std::uint64_t left = f->position < f->image_size ? f->image_size - f->position : 0;
        const auto n = static_cast<std::uint32_t>(std::min<std::uint64_t>(left, size));
        if (n != 0) mhf::host::disc_reads().note(image_place(*f, n).first, n);
        for (std::uint32_t done = 0; done < n;) {
            const auto [offset, chunk] = image_place(*f, std::min(kIoChunk, n - done));
            const auto bytes = read_disc_for_game(rt, offset, chunk);
            f = file(rt, fd); // another thread may have closed it while this one waited for the drive
            if (f == nullptr) return static_cast<std::int32_t>(error::kIoBadFile);
            if (f->installed != nullptr) state(rt).install_last_read = offset - f->image_offset;
            rt.memory().copy_in(address + done, bytes);
            f->position += chunk;
            done += chunk;
        }
        return n;
    }
    std::vector<std::uint8_t> buffer(std::min(size, kIoChunk));
    std::uint32_t total = 0;
    while (total < size) {
        const std::uint32_t want = std::min<std::uint32_t>(kIoChunk, size - total);
        const std::size_t n = std::fread(buffer.data(), 1, want, f->file);
        if (n == 0) break;
        rt.memory().copy_in(address + total, std::span(buffer.data(), n));
        total += static_cast<std::uint32_t>(n);
        if (n < want) break;
    }
    return static_cast<std::int64_t>(total);
}

std::int64_t do_write(Runtime &rt, int fd, std::uint32_t address, std::uint32_t size) {
    OpenFile *f = nullptr;
    std::FILE *out = nullptr;
    if (fd == 1 || fd == 2) {
        out = fd == 1 ? stdout : stderr;
    } else {
        f = file(rt, fd);
        if (f == nullptr) return static_cast<std::int32_t>(error::kIoBadFile);
        if (f->file == nullptr) return static_cast<std::int32_t>(0x8001001Eu);
        out = f->file;
    }
    if (size == 0) return 0;
    if (!rt.memory().contains(address, size)) {
        throw std::runtime_error("sceIoWrite: buffer outside guest memory");
    }
    if (f == nullptr && rt.options().console) { // the host takes this runtime's output itself
        std::string text(size, '\0');
        rt.memory().copy_out(address, std::span(reinterpret_cast<std::uint8_t *>(text.data()), text.size()));
        rt.options().console(fd, text);
        return static_cast<std::int64_t>(size);
    }
    std::vector<std::uint8_t> buffer(std::min(size, kIoChunk));
    std::uint32_t total = 0;
    while (total < size) {
        const std::uint32_t want = std::min<std::uint32_t>(kIoChunk, size - total);
        rt.memory().copy_out(address + total, std::span(buffer.data(), want));
        const std::size_t n = std::fwrite(buffer.data(), 1, want, out);
        total += static_cast<std::uint32_t>(n);
        if (n < want) break;
    }
    if (f == nullptr) std::fflush(out);
    return static_cast<std::int64_t>(total);
}

std::int64_t do_seek(Runtime &rt, int fd, std::int64_t offset, int whence) {
    OpenFile *f = file(rt, fd);
    if (f == nullptr) return static_cast<std::int32_t>(error::kIoBadFile);
    if (f->file == nullptr) {
        const std::int64_t base = whence == 0 ? 0 : whence == 1 ? static_cast<std::int64_t>(f->position)
                                                                : static_cast<std::int64_t>(f->image_size);
        if (base + offset < 0) return static_cast<std::int32_t>(error::kIoInvalidArgument);
        f->position = static_cast<std::uint64_t>(base + offset);
        return static_cast<std::int64_t>(f->position);
    }
    const int origin = whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END;
#if defined(_WIN32)
    if (_fseeki64(f->file, offset, origin) != 0) return static_cast<std::int32_t>(error::kIoInvalidArgument);
    return _ftelli64(f->file);
#else
    if (fseeko(f->file, offset, origin) != 0) return static_cast<std::int32_t>(error::kIoInvalidArgument);
    return ftello(f->file);
#endif
}

void write_datetime(std::vector<std::uint8_t> &out, std::size_t offset, std::time_t t) {
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    const std::uint16_t fields16[] = {static_cast<std::uint16_t>(tm.tm_year + 1900),
                                      static_cast<std::uint16_t>(tm.tm_mon + 1),
                                      static_cast<std::uint16_t>(tm.tm_mday),
                                      static_cast<std::uint16_t>(tm.tm_hour),
                                      static_cast<std::uint16_t>(tm.tm_min),
                                      static_cast<std::uint16_t>(tm.tm_sec)};
    std::memcpy(out.data() + offset, fields16, sizeof fields16);
}

// SceIoStat (0x58 bytes).
std::vector<std::uint8_t> make_stat(const fs::path &p) {
    std::vector<std::uint8_t> out(0x58, 0);
    std::error_code ec;
    const bool dir = fs::is_directory(p, ec);
    const std::uint32_t mode = dir ? 0x11FFu : 0x21FFu;
    const std::uint32_t attr = dir ? 0x10u : 0x20u;
    const std::uint64_t size = dir ? 0u : static_cast<std::uint64_t>(fs::file_size(p, ec));
    std::memcpy(out.data() + 0, &mode, 4);
    std::memcpy(out.data() + 4, &attr, 4);
    std::memcpy(out.data() + 8, &size, 8);
    const auto ftime = fs::last_write_time(p, ec);
    const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    const std::time_t t = std::chrono::system_clock::to_time_t(sys);
    write_datetime(out, 0x10, t);
    write_datetime(out, 0x20, t);
    write_datetime(out, 0x30, t);
    return out;
}

// ---------------------------------------------------------------- handlers

// The game opening its archive is the sign that it is up, for the code mods asked to run by itself.
void archive_opened(Runtime &rt, Context &ctx, const std::string &path) {
    if (rt.code_mods() != nullptr && path.ends_with("DATA.BIN")) rt.code_mods()->start(ctx);
}

void IoOpen(Runtime &rt, Context &ctx) {
    const std::string path = read_string(rt, arg(ctx, 0));
    ret(ctx, do_open(rt, path, arg(ctx, 1)));
    archive_opened(rt, ctx, path);
}

void IoOpenAsync(Runtime &rt, Context &ctx) {
    const std::string path = read_string(rt, arg(ctx, 0));
    const std::uint32_t r = do_open(rt, path, arg(ctx, 1));
    if (static_cast<std::int32_t>(r) >= 0) {
        file(rt, static_cast<int>(r))->async_result = static_cast<std::int32_t>(r);
        file(rt, static_cast<int>(r))->async_pending = true;
    }
    ret(ctx, r);
    archive_opened(rt, ctx, path);
}

void IoClose(Runtime &rt, Context &ctx) {
    auto &s = state(rt);
    const int fd = sarg(ctx, 0);
    const auto it = s.files.find(fd);
    if (it == s.files.end()) {
        ret(ctx, error::kIoBadFile);
        return;
    }
    if (it->second.file != nullptr) std::fclose(it->second.file);
    s.files.erase(it);
    ret(ctx, 0);
}

void IoCloseAsync(Runtime &rt, Context &ctx) {
    // The descriptor stays valid until WaitAsync collects the result.
    OpenFile *f = file(rt, sarg(ctx, 0));
    if (f == nullptr) {
        ret(ctx, error::kIoBadFile);
        return;
    }
    if (f->file != nullptr) std::fflush(f->file);
    f->async_result = 0;
    f->async_pending = true;
    f->psp_path = "\x01close";
    ret(ctx, 0);
}

void IoRead(Runtime &rt, Context &ctx) {
    ret(ctx, static_cast<std::uint32_t>(do_read(rt, sarg(ctx, 0), arg(ctx, 1), arg(ctx, 2))));
}

void IoReadAsync(Runtime &rt, Context &ctx) {
    OpenFile *f = file(rt, sarg(ctx, 0));
    if (f == nullptr) {
        ret(ctx, error::kIoBadFile);
        return;
    }
    f->async_result = do_read(rt, sarg(ctx, 0), arg(ctx, 1), arg(ctx, 2));
    f->async_pending = true;
    ret(ctx, 0);
}

void IoWrite(Runtime &rt, Context &ctx) {
    ret(ctx, static_cast<std::uint32_t>(do_write(rt, sarg(ctx, 0), arg(ctx, 1), arg(ctx, 2))));
}

void IoWriteAsync(Runtime &rt, Context &ctx) {
    OpenFile *f = file(rt, sarg(ctx, 0));
    if (f == nullptr) {
        ret(ctx, error::kIoBadFile);
        return;
    }
    f->async_result = do_write(rt, sarg(ctx, 0), arg(ctx, 1), arg(ctx, 2));
    f->async_pending = true;
    ret(ctx, 0);
}

// 64-bit offsets arrive in an aligned register pair: (a2, a3), whence in t0.
void IoLseek(Runtime &rt, Context &ctx) {
    const std::int64_t offset = static_cast<std::int64_t>(arg(ctx, 2) | (static_cast<std::uint64_t>(arg(ctx, 3)) << 32u));
    ret64(ctx, static_cast<std::uint64_t>(do_seek(rt, sarg(ctx, 0), offset, sarg(ctx, 4))));
}

void IoLseekAsync(Runtime &rt, Context &ctx) {
    OpenFile *f = file(rt, sarg(ctx, 0));
    if (f == nullptr) {
        ret(ctx, error::kIoBadFile);
        return;
    }
    const std::int64_t offset = static_cast<std::int64_t>(arg(ctx, 2) | (static_cast<std::uint64_t>(arg(ctx, 3)) << 32u));
    f->async_result = do_seek(rt, sarg(ctx, 0), offset, sarg(ctx, 4));
    f->async_pending = true;
    ret(ctx, 0);
}

void IoLseek32(Runtime &rt, Context &ctx) {
    ret(ctx, static_cast<std::uint32_t>(do_seek(rt, sarg(ctx, 0), sarg(ctx, 1), sarg(ctx, 2))));
}

void IoLseek32Async(Runtime &rt, Context &ctx) {
    OpenFile *f = file(rt, sarg(ctx, 0));
    if (f == nullptr) {
        ret(ctx, error::kIoBadFile);
        return;
    }
    f->async_result = do_seek(rt, sarg(ctx, 0), sarg(ctx, 1), sarg(ctx, 2));
    f->async_pending = true;
    ret(ctx, 0);
}

void finish_async(Runtime &rt, Context &ctx, bool poll) {
    const int fd = sarg(ctx, 0);
    OpenFile *f = file(rt, fd);
    if (f == nullptr) {
        ret(ctx, error::kIoBadFile);
        return;
    }
    if (!f->async_pending) {
        ret(ctx, poll ? 1u : 0x80010000u | 0x2Fu); // nothing pending
        return;
    }
    const std::uint32_t out = arg(ctx, 1);
    rt.memory().store32(out, static_cast<std::uint32_t>(f->async_result));
    rt.memory().store32(out + 4, static_cast<std::uint32_t>(static_cast<std::uint64_t>(f->async_result) >> 32u));
    f->async_pending = false;
    if (f->psp_path == "\x01close") {
        if (f->file != nullptr) std::fclose(f->file);
        state(rt).files.erase(fd);
    }
    ret(ctx, 0);
}

void IoWaitAsync(Runtime &rt, Context &ctx) { finish_async(rt, ctx, false); }
void IoPollAsync(Runtime &rt, Context &ctx) { finish_async(rt, ctx, true); }
void IoGetAsyncStat(Runtime &rt, Context &ctx) { finish_async(rt, ctx, arg(ctx, 1) != 0); }

std::vector<std::uint8_t> make_disc_stat(const IsoImage::Entry &e) {
    std::vector<std::uint8_t> out(0x58, 0);
    const std::uint32_t mode = e.is_directory ? 0x116Du : 0x216Du; // read/execute only
    const std::uint32_t attr = e.is_directory ? 0x10u : 0x20u;
    const std::uint64_t size = e.is_directory ? 0u : e.size;
    std::memcpy(out.data() + 0, &mode, 4);
    std::memcpy(out.data() + 4, &attr, 4);
    std::memcpy(out.data() + 8, &size, 8);
    std::memcpy(out.data() + 0x40, &e.lba, 4); // st_private[0]: start sector, as the PSP reports it
    return out;
}

std::optional<IsoImage::Entry> disc_entry(const IoState &s, const std::string &inner) {
    if (inner == "/") return IsoImage::Entry{"/", 0, 0, true};
    return find_on_disc(s, inner);
}

void IoGetstat(Runtime &rt, Context &ctx) {
    {
        auto &s = state(rt);
        const auto [device, inner] = split_device(rt, read_string(rt, arg(ctx, 0)));
        if (s.disc && is_disc_device(device)) {
            const auto e = disc_entry(s, inner);
            if (!e) {
                ret(ctx, error::kIoFileNotFound);
                return;
            }
            rt.memory().copy_in(arg(ctx, 1), make_disc_stat(*e));
            ret(ctx, 0);
            return;
        }
    }
    const auto host = host_path(rt, read_string(rt, arg(ctx, 0)));
    std::error_code ec;
    if (!host || !fs::exists(*host, ec)) {
        ret(ctx, error::kIoFileNotFound);
        return;
    }
    const auto st = make_stat(*host);
    rt.memory().copy_in(arg(ctx, 1), st);
    ret(ctx, 0);
}

void IoDopen(Runtime &rt, Context &ctx) {
    {
        auto &s = state(rt);
        const auto [device, inner] = split_device(rt, read_string(rt, arg(ctx, 0)));
        if (s.disc && is_disc_device(device)) {
            const auto e = disc_entry(s, inner);
            if (!e || !e->is_directory) {
                ret(ctx, error::kIoFileNotFound);
                return;
            }
            DiscDir d;
            d.entries.push_back(IsoImage::Entry{".", 0, 0, true});
            d.entries.push_back(IsoImage::Entry{"..", 0, 0, true});
            const std::string prefix = inner == "/" ? "/" : inner + "/";
            for (const auto &child : s.disc->entries()) {
                if (child.path.size() > prefix.size() && child.path.compare(0, prefix.size(), prefix) == 0 &&
                    child.path.find('/', prefix.size()) == std::string::npos) {
                    d.entries.push_back(child);
                }
            }
            const int fd = allocate_fd(s);
            if (fd < 0) {
                ret(ctx, error::kIoTooManyOpen);
                return;
            }
            s.disc_dirs[fd] = std::move(d);
            ret(ctx, static_cast<std::uint32_t>(fd));
            return;
        }
    }
    const auto host = host_path(rt, read_string(rt, arg(ctx, 0)));
    std::error_code ec;
    if (!host || !fs::is_directory(*host, ec)) {
        ret(ctx, error::kIoFileNotFound);
        return;
    }
    auto &s = state(rt);
    const int fd = allocate_fd(s);
    if (fd < 0) {
        ret(ctx, error::kIoTooManyOpen);
        return;
    }
    OpenDir d;
    // The PSP lists "." and ".." first.
    d.entries.emplace_back(*host / ".");
    d.entries.emplace_back(*host / "..");
    for (const auto &e : fs::directory_iterator(*host, ec)) d.entries.push_back(e);
    s.dirs[fd] = std::move(d);
    ret(ctx, static_cast<std::uint32_t>(fd));
}

void IoDread(Runtime &rt, Context &ctx) {
    auto &s = state(rt);
    if (const auto dd = s.disc_dirs.find(sarg(ctx, 0)); dd != s.disc_dirs.end()) {
        auto &d = dd->second;
        if (d.next >= d.entries.size()) {
            ret(ctx, 0);
            return;
        }
        const auto &e = d.entries[d.next++];
        const std::uint32_t dirent = arg(ctx, 1);
        rt.memory().copy_in(dirent, make_disc_stat(e));
        const std::string name = e.path.substr(e.path.rfind('/') + 1);
        std::vector<std::uint8_t> name_bytes(256, 0);
        std::memcpy(name_bytes.data(), name.c_str(), std::min<std::size_t>(name.size(), 255));
        rt.memory().copy_in(dirent + 0x58, name_bytes);
        ret(ctx, 1);
        return;
    }
    const auto it = s.dirs.find(sarg(ctx, 0));
    if (it == s.dirs.end()) {
        ret(ctx, error::kIoBadFile);
        return;
    }
    auto &d = it->second;
    if (d.next >= d.entries.size()) {
        ret(ctx, 0);
        return;
    }
    const auto &entry = d.entries[d.next++];
    const std::uint32_t dirent = arg(ctx, 1);
    const std::string name = entry.path().filename().string();
    auto st = make_stat(entry.path().filename() == "." || entry.path().filename() == ".." ? entry.path().parent_path()
                                                                                          : entry.path());
    rt.memory().copy_in(dirent, st);
    std::vector<std::uint8_t> name_bytes(256, 0);
    std::memcpy(name_bytes.data(), name.c_str(), std::min<std::size_t>(name.size(), 255));
    rt.memory().copy_in(dirent + 0x58, name_bytes);
    ret(ctx, 1);
}

void IoDclose(Runtime &rt, Context &ctx) {
    auto &s = state(rt);
    const bool closed = s.dirs.erase(sarg(ctx, 0)) != 0 || s.disc_dirs.erase(sarg(ctx, 0)) != 0;
    ret(ctx, closed ? 0u : error::kIoBadFile);
}

void IoChdir(Runtime &rt, Context &ctx) {
    std::string path = read_string(rt, arg(ctx, 0));
    if (path.find(':') == std::string::npos) path = state(rt).cwd + "/" + path;
    state(rt).cwd = path;
    ret(ctx, 0);
}

void IoMkdir(Runtime &rt, Context &ctx) {
    const auto host = host_path(rt, read_string(rt, arg(ctx, 0)));
    std::error_code ec;
    if (!host) {
        ret(ctx, error::kIoNoDevice);
        return;
    }
    if (fs::exists(*host, ec)) {
        ret(ctx, 0x80010011u);
        return;
    }
    ret(ctx, fs::create_directories(*host, ec) ? 0u : error::kIoFileNotFound);
}

void IoRmdir(Runtime &rt, Context &ctx) {
    const auto host = host_path(rt, read_string(rt, arg(ctx, 0)));
    std::error_code ec;
    ret(ctx, host && fs::is_directory(*host, ec) && fs::remove(*host, ec) ? 0u : error::kIoFileNotFound);
}

void IoRemove(Runtime &rt, Context &ctx) {
    const auto host = host_path(rt, read_string(rt, arg(ctx, 0)));
    std::error_code ec;
    ret(ctx, host && fs::is_regular_file(*host, ec) && fs::remove(*host, ec) ? 0u : error::kIoFileNotFound);
}

void IoRename(Runtime &rt, Context &ctx) {
    const auto from = host_path(rt, read_string(rt, arg(ctx, 0)));
    const auto to = host_path(rt, read_string(rt, arg(ctx, 1)));
    std::error_code ec;
    if (!from || !to || !fs::exists(*from, ec)) {
        ret(ctx, error::kIoFileNotFound);
        return;
    }
    fs::rename(*from, *to, ec);
    ret(ctx, ec ? error::kIoFileNotFound : 0u);
}

void IoDevctl(Runtime &rt, Context &ctx) {
    const std::uint32_t cmd = arg(ctx, 1);
    const std::uint32_t out = arg(ctx, 4);
    const std::uint32_t out_len = arg(ctx, 5);
    if (cmd == 0x02425818u && arg(ctx, 2) != 0) {
        // Memory stick free space: {max clusters, free clusters, max sectors?, sector size, sectors per cluster}.
        const std::uint32_t info = rt.memory().load32(arg(ctx, 2));
        const std::uint32_t values[] = {0x10000u, 0x8000u, 0x8000u, 512u, 64u};
        for (std::uint32_t i = 0; i < 5; ++i) rt.memory().store32(info + i * 4, values[i]);
    } else if (cmd == 0x02415821u && arg(ctx, 2) != 0) {
        // Register a memory stick insert/eject callback: the stick is always in, which the system reports at once
        // by notifying the new callback with "inserted" (1).
        const auto uid = static_cast<int>(rt.memory().load32(arg(ctx, 2)));
        if (auto it = rt.kernel().callbacks.find(uid); it != rt.kernel().callbacks.end()) {
            rt.kernel().notify_callback(it->second, 1);
        }
        std::fprintf(stderr, "[hle] memory stick callback %d registered (%s)\n", uid,
                     rt.kernel().callbacks.count(uid) ? "notified: inserted" : "unknown uid");
    } else if ((cmd == 0x02025806u || cmd == 0x02025801u) && out != 0 && out_len >= 4) {
        rt.memory().store32(out, cmd == 0x02025806u ? 1u : 4u); // stick inserted / FAT ready
    }
    ret(ctx, 0);
}

void IoIoctl(Runtime &, Context &ctx) { ret(ctx, 0); }
void IoChangeAsyncPriority(Runtime &, Context &ctx) { ret(ctx, 0); }
void IoSetAsyncCallback(Runtime &, Context &ctx) { ret(ctx, 0); }
void IoAssign(Runtime &, Context &ctx) { ret(ctx, 0); }
void IoGetDevType(Runtime &, Context &ctx) { ret(ctx, 0x20u); } // block device

void Stdin(Runtime &, Context &ctx) { ret(ctx, 0); }
void Stdout(Runtime &, Context &ctx) { ret(ctx, 1); }
void Stderr(Runtime &, Context &ctx) { ret(ctx, 2); }

const HleFunction kFunctions[] = {
    {"IoFileMgrForUser", 0x109F50BCu, "sceIoOpen", &IoOpen},
    {"IoFileMgrForUser", 0x89AA9906u, "sceIoOpenAsync", &IoOpenAsync},
    {"IoFileMgrForUser", 0x810C4BC3u, "sceIoClose", &IoClose},
    {"IoFileMgrForUser", 0xFF5940B6u, "sceIoCloseAsync", &IoCloseAsync},
    {"IoFileMgrForUser", 0x6A638D83u, "sceIoRead", &IoRead},
    {"IoFileMgrForUser", 0xA0B5A7C2u, "sceIoReadAsync", &IoReadAsync},
    {"IoFileMgrForUser", 0x42EC03ACu, "sceIoWrite", &IoWrite},
    {"IoFileMgrForUser", 0x0FACAB19u, "sceIoWriteAsync", &IoWriteAsync},
    {"IoFileMgrForUser", 0x27EB27B8u, "sceIoLseek", &IoLseek},
    {"IoFileMgrForUser", 0x71B19E77u, "sceIoLseekAsync", &IoLseekAsync},
    {"IoFileMgrForUser", 0x68963324u, "sceIoLseek32", &IoLseek32},
    {"IoFileMgrForUser", 0x1B385D8Fu, "sceIoLseek32Async", &IoLseek32Async},
    {"IoFileMgrForUser", 0xE23EEC33u, "sceIoWaitAsync", &IoWaitAsync},
    {"IoFileMgrForUser", 0x35DBD746u, "sceIoWaitAsyncCB", &IoWaitAsync},
    {"IoFileMgrForUser", 0x3251EA56u, "sceIoPollAsync", &IoPollAsync},
    {"IoFileMgrForUser", 0xCB05F8D6u, "sceIoGetAsyncStat", &IoGetAsyncStat},
    {"IoFileMgrForUser", 0xACE946E8u, "sceIoGetstat", &IoGetstat},
    {"IoFileMgrForUser", 0xB29DDF9Cu, "sceIoDopen", &IoDopen},
    {"IoFileMgrForUser", 0xE3EB004Cu, "sceIoDread", &IoDread},
    {"IoFileMgrForUser", 0xEB092469u, "sceIoDclose", &IoDclose},
    {"IoFileMgrForUser", 0x55F4717Du, "sceIoChdir", &IoChdir},
    {"IoFileMgrForUser", 0x06A70004u, "sceIoMkdir", &IoMkdir},
    {"IoFileMgrForUser", 0x1117C65Fu, "sceIoRmdir", &IoRmdir},
    {"IoFileMgrForUser", 0xF27A9C51u, "sceIoRemove", &IoRemove},
    {"IoFileMgrForUser", 0x779103A0u, "sceIoRename", &IoRename},
    {"IoFileMgrForUser", 0x54F5FB11u, "sceIoDevctl", &IoDevctl},
    {"IoFileMgrForUser", 0x63632449u, "sceIoIoctl", &IoIoctl},
    {"IoFileMgrForUser", 0xB293727Fu, "sceIoChangeAsyncPriority", &IoChangeAsyncPriority},
    {"IoFileMgrForUser", 0xA12A0514u, "sceIoSetAsyncCallback", &IoSetAsyncCallback},
    {"IoFileMgrForUser", 0xB2A628C1u, "sceIoAssign", &IoAssign},
    {"IoFileMgrForUser", 0x08BD7374u, "sceIoGetDevType", &IoGetDevType},
    {"StdioForUser", 0x172D316Eu, "sceKernelStdin", &Stdin},
    {"StdioForUser", 0xA6BAB2E9u, "sceKernelStdout", &Stdout},
    {"StdioForUser", 0xF78BA90Au, "sceKernelStderr", &Stderr},
};

} // namespace

std::optional<fs::path> resolve_under_root(const fs::path &root, const std::string &rest) {
    if (root.empty()) return std::nullopt; // a device with no folder behind it (host0: unless a developer sets one)
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= rest.size()) {
        const auto slash = rest.find_first_of("/\\", start);
        const std::string part = rest.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..") {
            if (parts.empty()) return std::nullopt;
            parts.pop_back();
        } else if (!part.empty() && part != ".") {
            // `path /= "C:"` would replace the whole path on Windows, and "a:b" names an NTFS stream.
            if (part.find_first_of(":*?\"<>|") != std::string::npos) return std::nullopt;
            parts.push_back(part);
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    fs::path result = root;
    for (const auto &p : parts) result /= p;
    return result;
}

std::unique_ptr<CodeMods> load_code_mods(Runtime &rt) {
    const ModList list = read_mod_list(rt.options().mods);
    IoState &s = state(rt); // opens the archive with the replaced files
    const bool replaced = s.archive && !s.archive->overlays().empty();
    if (list.code.empty() && !replaced) return nullptr;
    auto mods = std::make_unique<CodeMods>(rt);
    std::size_t used = 0;
    std::vector<std::optional<std::size_t>> options; // where each of the list's is in `mods`
    for (const mhf::mhfu::ModOptions &o : list.options) {
        options.push_back(o.options.empty() ? std::nullopt : mods->add_options(o));
        if (!options.back()) std::fprintf(stderr, "[mods] %s: its options are not used\n", o.mod.c_str());
    }
    const auto read = [&](const ModList::Code &code) {
        auto blocks = mhf::mhfu::read_code_mod(file_bytes(code.path));
        if (blocks) ++used;
        else std::fprintf(stderr, "[mods] %s is not a mod of the game's code\n", code.path.filename().string().c_str());
        if (blocks && code.options && options[*code.options]) mods->tell_options(*options[*code.options], *blocks);
        return blocks;
    };
    for (const ModList::Code &code : list.code) {
        if (code.file) continue;
        if (const auto blocks = read(code)) mods->add(*blocks);
    }
    if (replaced) {
        for (const auto &o : s.archive->overlays()) {
            mods->replace_overlay(static_cast<std::int32_t>(o.header.overlay_id), o.header.load_address, o.original);
        }
    }
    const bool of_files = std::any_of(list.code.begin(), list.code.end(), [](const ModList::Code &c) { return c.file.has_value(); });
    const auto entry = s.disc && of_files ? s.disc->find(kArchivePath) : std::nullopt;
    if (entry) {
        const auto start = static_cast<std::uint64_t>(entry->lba) * IsoImage::kSectorSize;
        auto archive = mhf::mhfu::DataBin::open(
            [&](std::uint64_t offset, std::size_t size) { return s.disc->read_bytes(start + offset, size); }, entry->size,
            mhf::mhfu::find_substitution_table_candidates(file_bytes(rt.options().executable)));
        for (const ModList::Code &code : list.code) {
            if (!code.file) continue;
            const std::uint32_t number = *code.file;
            std::optional<mhf::mhfu::OverlayHeader> header;
            if (archive && number < archive->files().size() && archive->files()[number].size != 0) {
                header = mhf::mhfu::parse_overlay_header(archive->read(number, mhf::mhfu::OverlayHeader::kSize));
            }
            if (!header) {
                std::fprintf(stderr, "[mods] file %u: it holds no code to change\n", number);
            } else if (auto blocks = read(code)) {
                mods->add_to_overlay(static_cast<std::int32_t>(header->overlay_id), std::move(*blocks));
            }
        }
    }
    std::fprintf(stderr, "[mods] %zu files of changes to the game's code\n", used);
    return mods;
}

namespace {
// Whether a path is a game's data install on the memory stick, "<the game's code>DAT", or in it.
bool in_data_install(const Runtime &rt, const fs::path &memstick_path) {
    const fs::path inside = memstick_path.lexically_relative(rt.options().memstick_root / "PSP" / "SAVEDATA");
    if (inside.empty() || *inside.begin() == "..") return false;
    // Nine characters and three.
    const std::string folder = lower(inside.begin()->string());
    return folder.size() == 12 && folder.ends_with("dat") &&
           std::all_of(folder.begin() + 4, folder.begin() + 9, [](unsigned char c) { return std::isdigit(c) != 0; });
}
} // namespace

bool hidden_by_mods(const Runtime &rt, const fs::path &memstick_path) {
    return !rt.options().mods.empty() && in_data_install(rt, memstick_path);
}

ServedInstall data_install_at(Runtime &rt, const fs::path &memstick_path) {
    const RuntimeOptions &options = rt.options();
    if (!options.data_install_from_disc || !options.mods.empty() || !in_data_install(rt, memstick_path)) return {};
    const IoState &s = state(rt);
    switch (s.install_state.load()) {
    case IoState::Install::Served: return {true, &*s.install};
    case IoState::Install::Unknown: return {};
    case IoState::Install::NotYet: break;
    }
    return {true, nullptr};
}

std::span<const HleFunction> io_functions() { return kFunctions; }

void set_working_directory(Runtime &rt, const std::string &psp_path) { state(rt).cwd = psp_path; }
std::string working_directory(Runtime &rt) { return state(rt).cwd; }

} // namespace mhf::psp::hle

namespace mhf::psp {
DataInstallUse data_install_use(Runtime &rt, bool option_on) {
    if (!rt.options().data_install_from_disc) return DataInstallUse::MemoryStick;
    if (!rt.options().mods.empty()) return DataInstallUse::Off;
    hle::prepare_data_install(rt);
    auto &s = hle::state(rt);
    if (s.install_state == hle::IoState::Install::Unknown) return DataInstallUse::MemoryStick;
    if (s.install_state == hle::IoState::Install::NotYet || s.install_refused) return DataInstallUse::Off;
    if (!option_on && s.install_last_read) {
        try {
            s.install_refused = !data_install_file_fits(*s.install_source, *s.install, *s.install_last_read);
        } catch (const std::exception &) {
            return DataInstallUse::Off; // the drive is away: compared the next time
        }
        s.install_last_read.reset();
        if (s.install_refused) {
            std::fprintf(stderr, "[hle] data install: the disc image has a file the game does not take from an install; off from now on\n");
            return DataInstallUse::Off;
        }
    }
    return DataInstallUse::Disc;
}
} // namespace mhf::psp
