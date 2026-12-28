// Freedom Unite's data install answered from the disc image (runtime/src/data_install.hpp), over a made-up archive, disc
// image and executable (no game data). With MHF_TEST_DISC=<image.iso> and MHF_TEST_EXECUTABLE=<prepared executable> the
// player's own disc is checked instead (test psp_data_install_disc, requires_game_data).

#include "data_install.hpp"
#include "hle.hpp"
#include "iso9660.hpp"

#include "ext/libkirk/SHA1.h"

#include "check.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <numeric>
#include <random>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;
using mhf::mhfu::DataBin;
using mhf::psp::DataInstall;
using mhf::psp::DataInstallUse;
using mhf::psp::plan_data_install;
using mhf::psp::Runtime;
using mhf::psp::RuntimeOptions;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint32_t kBlock = DataBin::kBlockSize;

void put_le32(Bytes &v, std::size_t offset, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) v[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

Bytes sha1(const Bytes &bytes) {
    SHA_CTX context;
    SHAInit(&context);
    SHAUpdate(&context, bytes.data(), static_cast<int>(bytes.size()));
    Bytes out(20);
    SHAFinal(out.data(), &context);
    return out;
}

Bytes read_file(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void write_file(const fs::path &path, const Bytes &bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// What the game would read: every file of the install as the archive's bytes one after another.
Bytes content(const DataInstall::File &file, const Bytes &archive) {
    Bytes out;
    for (const auto &part : file.parts) {
        const auto from = archive.begin() + static_cast<std::ptrdiff_t>(part.offset);
        out.insert(out.end(), from, from + static_cast<std::ptrdiff_t>(part.size));
    }
    return out;
}

struct Disc {
    Bytes archive, executable;
    std::vector<Bytes> stored;       // each file as it lies in the archive
    std::vector<std::uint32_t> left; // the files that are always read from the disc
};

// 12 files; 0, 5 and 6 are not installed. Files 7 to 10 are large, so that the install has three files of its own.
Disc make_disc() {
    Disc disc;
    disc.left = {0, 5, 6};
    std::mt19937 rng{7};
    mhf::mhfu::SubstitutionTable table{};
    std::iota(table.begin(), table.end(), std::uint8_t{0});
    std::shuffle(table.begin(), table.end(), rng);
    const std::uint32_t blocks[] = {2, 1, 1, 3, 2, 4, 1, 900, 900, 1, 1700, 2};
    Bytes header(kBlock, 0), digests;
    std::uint32_t block = 1;
    disc.archive.resize(kBlock);
    for (std::uint32_t id = 0; id < std::size(blocks); ++id) {
        Bytes plain(blocks[id] * kBlock);
        for (auto &b : plain) b = static_cast<std::uint8_t>(rng());
        if (id == 2) plain = Bytes(kBlock, 1); // 2 and 9 have the same contents
        if (id == 9) plain = Bytes(kBlock, 1);
        const bool left = std::ranges::find(disc.left, id) != disc.left.end();
        // File 3 ends inside its last block: the header has its size, and the digest covers no more.
        const std::size_t size = id == 3 ? plain.size() - 1000 : plain.size();
        const Bytes digest = left ? Bytes(20, 0) : sha1(Bytes(plain.begin(), plain.begin() + static_cast<std::ptrdiff_t>(size)));
        digests.insert(digests.end(), digest.begin(), digest.end());
        mhf::mhfu::scramble(plain, table, block);
        put_le32(header, id * 4, block);
        block += blocks[id];
        disc.archive.insert(disc.archive.end(), plain.begin(), plain.end());
        disc.stored.push_back(std::move(plain));
    }
    put_le32(header, std::size(blocks) * 4, block);
    put_le32(header, std::size(blocks) * 4 + 4, 3);
    put_le32(header, std::size(blocks) * 4 + 8, 3 * kBlock - 1000);
    mhf::mhfu::scramble(header, table, 0);
    std::ranges::copy(header, disc.archive.begin());
    disc.executable.assign(1000, 0x5A);
    disc.executable.insert(disc.executable.end(), table.begin(), table.end());
    disc.executable.insert(disc.executable.end(), 64, 0);
    disc.executable.insert(disc.executable.end(), digests.begin(), digests.end());
    disc.executable.insert(disc.executable.end(), 100, 0xC3);
    return disc;
}

std::size_t put_record(std::uint8_t *p, std::uint32_t lba, std::uint32_t size, bool dir, const std::string &name) {
    const std::size_t length = (33 + name.size() + 1) & ~std::size_t{1};
    p[0] = static_cast<std::uint8_t>(length);
    for (int i = 0; i < 4; ++i) {
        p[2 + i] = p[9 - i] = static_cast<std::uint8_t>(lba >> (8 * i));
        p[10 + i] = p[17 - i] = static_cast<std::uint8_t>(size >> (8 * i));
    }
    p[25] = dir ? 0x02 : 0x00;
    p[32] = static_cast<std::uint8_t>(name.size());
    std::memcpy(p + 33, name.data(), name.size());
    return length;
}

// /PSP_GAME/USRDIR/DATA.BIN, the archive.
Bytes image_of(const Bytes &archive) {
    constexpr std::uint32_t kSector = mhf::psp::IsoImage::kSectorSize;
    Bytes image(23 * kSector, 0);
    std::uint8_t *pvd = &image[16 * kSector];
    pvd[0] = 1;
    std::memcpy(pvd + 1, "CD001", 5);
    put_record(pvd + 156, 20, kSector, true, std::string(1, '\0'));
    const auto dir = [&](std::uint32_t lba, std::uint32_t parent, const std::string &child, std::uint32_t at, std::uint32_t size, bool folder) {
        std::uint8_t *p = &image[lba * kSector];
        p += put_record(p, lba, kSector, true, std::string(1, '\0'));
        p += put_record(p, parent, kSector, true, std::string(1, '\1'));
        put_record(p, at, size, folder, child);
    };
    dir(20, 20, "PSP_GAME", 21, kSector, true);
    dir(21, 20, "USRDIR", 22, kSector, true);
    dir(22, 21, "DATA.BIN;1", 23, static_cast<std::uint32_t>(archive.size()), false);
    image.insert(image.end(), archive.begin(), archive.end());
    return image;
}

constexpr std::uint32_t kText = 0x08900000u, kParams = 0x08A00000u, kInfo = 0x08A01000u, kNormal = 0x08A10000u,
                        kSystem = 0x08A20000u, kNames = 0x08A30000u, kBuffer = 0x08B00000u;

void put_text(Runtime &rt, std::uint32_t address, const std::string &text) {
    for (std::size_t i = 0; i <= text.size(); ++i)
        rt.memory().store8(address + static_cast<std::uint32_t>(i), i < text.size() ? static_cast<std::uint8_t>(text[i]) : 0);
}

std::uint32_t call(Runtime &rt, std::uint32_t nid, std::uint32_t a0, std::uint32_t a1 = 0, std::uint32_t a2 = 0) {
    const auto *f = rt.find_hle("IoFileMgrForUser", nid);
    MHF_CHECK(f != nullptr);
    if (f == nullptr) return 0xFFFFFFFFu;
    mhf::psp::Context ctx{};
    ctx.gpr[4] = a0;
    ctx.gpr[5] = a1;
    ctx.gpr[6] = a2;
    f->handler(rt, ctx);
    return ctx.gpr[2];
}
constexpr std::uint32_t kOpen = 0x109F50BCu, kRead = 0x6A638D83u, kSeek32 = 0x68963324u, kClose = 0x810C4BC3u;

std::uint32_t open_file(Runtime &rt, const std::string &path, std::uint32_t flags = 1) {
    put_text(rt, kText, path);
    return call(rt, kOpen, kText, flags);
}

// Seeks and reads the way the game does.
Bytes read_at(Runtime &rt, std::uint32_t fd, std::uint32_t offset, std::uint32_t size) {
    MHF_CHECK(call(rt, kSeek32, fd, offset, 0) == offset);
    const std::uint32_t n = call(rt, kRead, fd, kBuffer, size);
    Bytes out(n <= size ? n : 0);
    if (!out.empty()) rt.memory().copy_out(kBuffer, out);
    return out;
}

std::uint32_t savedata(Runtime &rt, std::uint32_t mode, const std::string &game = "ULUS10391DAT", const std::string &listed = {}) {
    auto &m = rt.memory();
    m.zero(kParams, 0x600);
    m.zero(kInfo, 0x40);
    m.store32(kParams, 0x600);
    m.store32(kParams + 0x30, mode);
    put_text(rt, kParams + 0x3C, game);
    if (!listed.empty()) { // the names of a list, the only one of them
        m.zero(kNames, 40);
        put_text(rt, kNames, listed);
        m.store32(kParams + 0x60, kNames);
        m.store32(kParams + 0x5C8, 1); // the first of the list
    }
    put_text(rt, kParams + 0x64, "00000000");
    m.store32(kParams + 0x74, kBuffer);
    m.store32(kParams + 0x78, 0x1000);
    m.store32(kParams + 0x7C, 0x1000);
    m.store32(kParams + 0x5F8, kInfo);
    m.store32(kInfo + 4, 200);
    m.store32(kInfo + 8, 3);
    m.store32(kInfo + 28, kNormal);
    m.store32(kInfo + 32, kSystem);
    return mhf::psp::hle::execute_savedata(rt, kParams);
}

void made_up_disc() {
    const Disc disc = make_disc();
    const DataBin::Reader reader = [&](std::uint64_t offset, std::size_t size) {
        const auto from = disc.archive.begin() + static_cast<std::ptrdiff_t>(offset);
        return Bytes(from, from + static_cast<std::ptrdiff_t>(size));
    };
    const auto archive = DataBin::open(reader, disc.archive.size(), mhf::mhfu::find_substitution_table_candidates(disc.executable));
    MHF_CHECK(archive.has_value());
    if (!archive) return;
    const auto install = plan_data_install(*archive, disc.executable);
    MHF_CHECK(install.has_value());
    if (!install) return;

    // 1-4, 7 (907 blocks; 8 would pass 1760), then 8 and 9 (901; 10 would), then 10 and 11.
    const std::vector<std::vector<std::uint32_t>> expected = {{1, 2, 3, 4, 7}, {8, 9}, {10, 11}};
    MHF_CHECK(install->files.size() == expected.size());
    for (std::size_t i = 0; i < std::min(expected.size(), install->files.size()); ++i) {
        Bytes want;
        for (const auto id : expected[i]) want.insert(want.end(), disc.stored[id].begin(), disc.stored[id].end());
        MHF_CHECK(install->files[i].size == want.size() && content(install->files[i], disc.archive) == want);
    }
    MHF_CHECK(install->files[0].parts.size() == 2); // the files left out lie in between

    // An executable without the table, or with one of another disc: no install.
    Bytes other = disc.executable;
    other[1000 + 256 + 64 + 3 * 20] ^= 1; // the digest of file 3
    MHF_CHECK(!plan_data_install(*archive, other));
    MHF_CHECK(!plan_data_install(*archive, Bytes(4000, 0)));
    MHF_CHECK(!plan_data_install(*archive, {}));

    const fs::path folder = fs::temp_directory_path() / "mhf_test_data_install";
    fs::remove_all(folder);
    write_file(folder / "disc.iso", image_of(disc.archive));
    write_file(folder / "executable.elf", disc.executable);
    // A real install the player made, damaged: it must stay as it is.
    const fs::path stick = folder / "stick", made = stick / "PSP" / "SAVEDATA" / "ULUS10391DAT";
    write_file(made / "00000000", Bytes(10, 9));
    const std::string name = "ms0:\\.\\PSP\\SAVEDATA\\ULUS10391DAT\\";

    RuntimeOptions options;
    options.memstick_root = stick;
    options.disc_image = folder / "disc.iso";
    options.executable = folder / "executable.elf";
    { // Off, as by default: the memory stick's own files.
        Runtime rt(options);
        MHF_CHECK(data_install_use(rt, false) == DataInstallUse::MemoryStick);
        const auto fd = open_file(rt, name + "00000000");
        MHF_CHECK(read_at(rt, fd, 0, 100) == Bytes(10, 9));
        call(rt, kClose, fd);
        MHF_CHECK(static_cast<std::int32_t>(open_file(rt, name + "00000001")) < 0);
    }
    options.data_install_from_disc = true;
    for (int player = 0; player < 2; ++player) { // a second player has a memory stick without anything
        if (player == 1) options.memstick_root = folder / "stick2";
        Runtime rt(options);
        MHF_CHECK(data_install_use(rt, false) == DataInstallUse::Disc);
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto fd = open_file(rt, name + "0000000" + std::to_string(i));
            MHF_CHECK(static_cast<std::int32_t>(fd) >= 0);
            const Bytes want = content(install->files[i], disc.archive);
            const auto part = [&](std::size_t at, std::size_t size) {
                const auto from = want.begin() + static_cast<std::ptrdiff_t>(at);
                return Bytes(from, from + static_cast<std::ptrdiff_t>(std::min(size, want.size() - at)));
            };
            const auto length = static_cast<std::uint32_t>(want.size());
            MHF_CHECK(read_at(rt, fd, 0, 0x100000) == part(0, 0x100000)); // over the files left out, in pieces of 64 KB
            MHF_CHECK(read_at(rt, fd, 5 * kBlock + 7, 9 * kBlock) == part(5 * kBlock + 7, 9 * kBlock));
            MHF_CHECK(read_at(rt, fd, length - 100, 500) == part(length - 100, 500)); // up to the end
            MHF_CHECK(read_at(rt, fd, length, 10).empty());
            call(rt, kClose, fd);
            // The option off after a read, by a save say: the file is as the game wants it, so it goes on.
            MHF_CHECK(data_install_use(rt, false) == DataInstallUse::Disc);
        }
        MHF_CHECK(static_cast<std::int32_t>(open_file(rt, name + "00000003")) < 0);
        MHF_CHECK(static_cast<std::int32_t>(open_file(rt, name + "PARAM.SFO")) < 0);
        MHF_CHECK(static_cast<std::int32_t>(open_file(rt, name + "00000000", 0x602)) < 0); // never written

        // The list the game checks before it turns its option on.
        MHF_CHECK(savedata(rt, 12) == 0);
        MHF_CHECK(rt.memory().load32(kInfo + 12) == 0 && rt.memory().load32(kInfo + 16) == 3 && rt.memory().load32(kInfo + 20) == 3);
        for (std::uint32_t i = 0; i < 3; ++i) {
            MHF_CHECK(rt.memory().load32(kNormal + i * 80 + 8) == install->files[i].size && rt.memory().load32(kNormal + i * 80 + 12) == 0);
            MHF_CHECK(rt.memory().load8(kNormal + i * 80 + 64 + 7) == '0' + i);
        }
        // The game's own Data Install, and what would delete one: all well, nothing written, nothing gone.
        for (const std::uint32_t mode : {13u, 14u, 17u, 18u, 19u, 20u, 21u, 9u, 10u}) MHF_CHECK(savedata(rt, mode) == 0);
        // The list modes come to the same folder by another way; a list has nothing to delete where there is no folder.
        MHF_CHECK(savedata(rt, 5, "ULUS10391", "DAT") == 0);
        for (const std::uint32_t mode : {6u, 7u}) MHF_CHECK((savedata(rt, mode, "ULUS10391", "DAT") == 0) == (player == 0));
        if (player == 1) MHF_CHECK(!fs::exists(options.memstick_root));
    }
    options.memstick_root = stick;
    MHF_CHECK(std::distance(fs::directory_iterator(made), {}) == 1 && read_file(made / "00000000") == Bytes(10, 9));
    MHF_CHECK(std::distance(fs::directory_iterator(made.parent_path()), {}) == 1);

    { // With mods there is no data install, as without the switch.
        RuntimeOptions with_mods = options;
        with_mods.mods = folder / "mods.txt";
        write_file(with_mods.mods, {});
        Runtime rt(with_mods);
        MHF_CHECK(data_install_use(rt, true) == DataInstallUse::Off);
        MHF_CHECK(static_cast<std::int32_t>(open_file(rt, name + "00000000")) < 0);
        MHF_CHECK(savedata(rt, 12) != 0 && savedata(rt, 18) != 0);
    }
    { // A disc it does not know: the memory stick's own files count.
        RuntimeOptions unknown = options;
        write_file(folder / "other.elf", other);
        unknown.executable = folder / "other.elf";
        Runtime rt(unknown);
        MHF_CHECK(data_install_use(rt, true) == DataInstallUse::MemoryStick);
        const auto fd = open_file(rt, name + "00000000");
        MHF_CHECK(read_at(rt, fd, 0, 100) == Bytes(10, 9));
        call(rt, kClose, fd);
    }
    { // A disc image with a changed file the plan does not look at (8, a large one). The game refuses it and turns its option
      // off; from then on it stays off, whatever a save says, and still nothing touches the player's own install.
        RuntimeOptions changed = options;
        Bytes archive_bytes = disc.archive;
        archive_bytes[install->files[1].parts[0].offset + 100] ^= 1;
        changed.disc_image = folder / "changed.iso";
        write_file(changed.disc_image, image_of(archive_bytes));
        Runtime rt(changed);
        MHF_CHECK(data_install_use(rt, false) == DataInstallUse::Disc);
        auto fd = open_file(rt, name + "00000000");
        (void)read_at(rt, fd, 0, 100);
        call(rt, kClose, fd);
        MHF_CHECK(data_install_use(rt, false) == DataInstallUse::Disc);
        fd = open_file(rt, name + "00000001");
        const auto last = static_cast<std::uint32_t>(install->files[1].size - 100);
        (void)read_at(rt, fd, last, 100); // file 9, unchanged
        MHF_CHECK(data_install_use(rt, false) == DataInstallUse::Disc);
        (void)read_at(rt, fd, 0, 100);
        call(rt, kClose, fd);
        MHF_CHECK(data_install_use(rt, true) == DataInstallUse::Disc); // the game has not looked at it yet
        MHF_CHECK(data_install_use(rt, false) == DataInstallUse::Off);
        MHF_CHECK(data_install_use(rt, true) == DataInstallUse::Off);
        MHF_CHECK(savedata(rt, 18) == 0 && savedata(rt, 7, "ULUS10391", "DAT") == 0);
        MHF_CHECK(read_file(made / "00000000") == Bytes(10, 9));
        Runtime again(changed); // the next start
        MHF_CHECK(data_install_use(again, false) == DataInstallUse::Disc);
    }
    { // The drive is away while the plan is made: that says nothing about the disc.
        const Bytes image = read_file(options.disc_image);
        mhf::psp::hle::data_install_retry = std::chrono::milliseconds(100);
        Runtime rt(options);
        const auto fd = open_file(rt, "disc0:/PSP_GAME/USRDIR/DATA.BIN"); // the image is open
        MHF_CHECK(static_cast<std::int32_t>(fd) >= 0);
        write_file(options.disc_image, {});
        MHF_CHECK(data_install_use(rt, true) == DataInstallUse::Off);
        MHF_CHECK(static_cast<std::int32_t>(open_file(rt, name + "00000000")) < 0); // not the damaged one of the player's
        MHF_CHECK(savedata(rt, 18) != 0 && savedata(rt, 10) != 0);
        write_file(options.disc_image, image);
        MHF_CHECK(data_install_use(rt, true) == DataInstallUse::Off); // not asked every frame
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        MHF_CHECK(data_install_use(rt, false) == DataInstallUse::Disc);
        const auto installed = open_file(rt, name + "00000000");
        MHF_CHECK(static_cast<std::int32_t>(installed) >= 0);
        // Away again in the middle of reading an installed file: the read waits, and goes on over the gap between its parts.
        const Bytes want = content(install->files[0], disc.archive);
        const auto gap = static_cast<std::uint32_t>(install->files[0].parts[0].size);
        write_file(options.disc_image, {});
        std::thread back([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            write_file(options.disc_image, image);
        });
        const Bytes got = read_at(rt, installed, gap - 3000, 200'000);
        back.join();
        MHF_CHECK(got == Bytes(want.begin() + (gap - 3000), want.begin() + (gap - 3000) + 200'000));
        MHF_CHECK(read_file(made / "00000000") == Bytes(10, 9));
    }
    fs::remove_all(folder);
}

// The player's own disc: every installed file has the digest the game compares it with.
void real_disc(const fs::path &disc, const fs::path &executable_path) {
    mhf::psp::IsoImage image(disc);
    const auto entry = image.find("/PSP_GAME/USRDIR/DATA.BIN");
    MHF_CHECK(entry.has_value());
    if (!entry) return;
    const DataBin::Reader reader = [&](std::uint64_t offset, std::size_t size) {
        return image.read_bytes(static_cast<std::uint64_t>(entry->lba) * mhf::psp::IsoImage::kSectorSize + offset, size);
    };
    const Bytes executable = read_file(executable_path);
    const auto archive = DataBin::open(reader, entry->size, mhf::mhfu::find_substitution_table_candidates(executable));
    MHF_CHECK(archive.has_value());
    if (!archive) return;
    const auto install = plan_data_install(*archive, executable);
    MHF_CHECK(install.has_value());
    if (!install) return;
    // The parts, taken apart into the archive's files again.
    std::uint64_t total = 0;
    std::size_t files = 0, wrong = 0;
    std::uint32_t id = 0;
    for (const auto &file : install->files) {
        MHF_CHECK(file.size <= mhf::psp::kDataInstallFileSize);
        total += file.size;
        for (const auto &part : file.parts) {
            const auto &first_block = archive->header();
            while (first_block[id] * std::uint64_t{kBlock} < part.offset || first_block[id + 1] == first_block[id]) ++id;
            MHF_CHECK(first_block[id] * std::uint64_t{kBlock} == part.offset);
            for (; id < archive->files().size() && first_block[id + 1] * std::uint64_t{kBlock} <= part.offset + part.size; ++id) {
                const Bytes digest = sha1(archive->read(id));
                if (std::search(executable.begin(), executable.end(), digest.begin(), digest.end()) == executable.end()) ++wrong;
                ++files;
            }
        }
    }
    std::printf("data install: %zu files, %llu bytes, %zu files of the archive, %zu with another digest\n", install->files.size(),
                static_cast<unsigned long long>(total), files, wrong);
    MHF_CHECK(install->files.size() == 183 && total == 605218816u && wrong == 0);
}

} // namespace

int main() {
    const char *disc = std::getenv("MHF_TEST_DISC"), *executable = std::getenv("MHF_TEST_EXECUTABLE");
    if (disc != nullptr && executable != nullptr) real_disc(disc, executable);
    else made_up_disc();
    return mhf::test::finish("test_data_install");
}
