#include "hle.hpp"
#include "kernel.hpp"

#include "check.hpp"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>
#include <thread>
#include <vector>

namespace {

using mhf::psp::hle::resolve_under_root;
const std::filesystem::path kRoot = "memstick";

// The smallest image there is: a volume with an empty root directory, and a sector of text after it.
constexpr std::uint32_t kTextSector = 18, kSectors = 19, kSectorSize = 2048;
std::filesystem::path image_file;

std::string small_image() {
    std::string image(kSectors * kSectorSize, '\0');
    char *volume = image.data() + 16 * kSectorSize;
    std::memcpy(volume, "\1CD001", 6);
    volume[156 + 2] = 17;          // the root directory's sector
    volume[156 + 10 + 1] = '\x08'; // 2048 bytes
    std::memcpy(image.data() + kTextSector * kSectorSize, "text", 4);
    return image;
}

void put_image(bool there) {
    const std::string image = small_image();
    std::ofstream(image_file, std::ios::binary | std::ios::trunc).write(image.data(), there ? static_cast<std::streamsize>(image.size()) : 0);
}

// Another thread of the game, which must go on while the first one waits for the drive.
int other_ran = 0;
void guest_other(mhf::psp::Runtime &rt, mhf::psp::Context &) {
    while (true) {
        ++other_ran;
        rt.kernel().wait(mhf::psp::Kernel::WaitType::Delay, 0, rt.kernel().now_us() + 10'000);
    }
}

// The game reads its disc while the drive goes away: for a moment, then for good.
void guest_reads(mhf::psp::Runtime &rt, mhf::psp::Context &ctx) {
    const auto *open = rt.find_hle("IoFileMgrForUser", 0x109F50BCu);
    const auto *read = rt.find_hle("IoFileMgrForUser", 0x6A638D83u);
    const auto *seek = rt.find_hle("IoFileMgrForUser", 0x68963324u); // sceIoLseek32
    MHF_CHECK(open && read && seek);
    if (!open || !read || !seek) return;
    constexpr std::uint32_t name = 0x08A00000u, buffer = 0x08A01000u;
    const std::string path = "disc0:/sce_lbn0x12_size0x800";
    for (std::size_t i = 0; i <= path.size(); ++i) rt.memory().store8(name + static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(path.c_str()[i]));
    ctx.gpr[4] = name;
    ctx.gpr[5] = 1; // to read
    ctx.gpr[6] = 0;
    open->handler(rt, ctx);
    const std::uint32_t file = ctx.gpr[2];
    const auto reads = [&] {
        ctx.gpr[4] = file;
        ctx.gpr[5] = 0;
        ctx.gpr[6] = 0;
        seek->handler(rt, ctx);
        rt.memory().store32(buffer, 0);
        ctx.gpr[4] = file;
        ctx.gpr[5] = buffer;
        ctx.gpr[6] = 4;
        read->handler(rt, ctx);
        return ctx.gpr[2] == 4 && rt.memory().load32(buffer) == 0x74786574u;
    };
    MHF_CHECK(reads());
    const int other = rt.kernel().create_thread("other", 0x08800010u, 0x30, 0x1000, 0);
    MHF_CHECK(other > 0 && rt.kernel().start_thread(other, 0, 0) == 0);
    put_image(false);
    std::thread back([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        put_image(true);
    });
    MHF_CHECK(reads());
    back.join();
    MHF_CHECK(other_ran >= 5);
    put_image(false);
    mhf::psp::hle::disc_patience = std::chrono::milliseconds(200);
    (void)reads();
    MHF_CHECK(false); // the program has ended
}

void test_disc_gone() {
    image_file = std::filesystem::temp_directory_path() / "mhf_test_hle_io.iso";
    put_image(true);
    {
        mhf::psp::RuntimeOptions options;
        options.disc_image = image_file;
        mhf::psp::Runtime rt(options);
        constexpr mhf::psp::FunctionEntry entries[] = {{0x08800000u, &guest_reads}, {0x08800010u, &guest_other}};
        const mhf::psp::Program program{"disc gone", entries[0].address, 0, entries, {}};
        MHF_CHECK(rt.run(program, "disc0:/x") == mhf::psp::kExitDiscGone);
    }
    std::filesystem::remove(image_file);
}

} // namespace

int main() {
    // Plain paths stay under the root, whatever the separator.
    MHF_CHECK(resolve_under_root(kRoot, "/PSP/SAVEDATA/x") == kRoot / "PSP" / "SAVEDATA" / "x");
    MHF_CHECK(resolve_under_root(kRoot, "\\PSP\\x") == kRoot / "PSP" / "x");
    MHF_CHECK(resolve_under_root(kRoot, "/a/./b//c") == kRoot / "a" / "b" / "c");
    MHF_CHECK(resolve_under_root(kRoot, "") == kRoot);
    MHF_CHECK(resolve_under_root(kRoot, "/a/../b") == kRoot / "b");

    // Leaving the root is refused.
    MHF_CHECK(!resolve_under_root(kRoot, "/..").has_value());
    MHF_CHECK(!resolve_under_root(kRoot, "/a/../../b").has_value());

    // Drive letters and NTFS streams are refused on every platform (on Windows "C:" would replace the root).
    MHF_CHECK(!resolve_under_root(kRoot, "/C:/Windows/win.ini").has_value());
    MHF_CHECK(!resolve_under_root(kRoot, "/c:").has_value());
    MHF_CHECK(!resolve_under_root(kRoot, "/save/file.bin:stream").has_value());
    MHF_CHECK(!resolve_under_root(kRoot, "/a/b|c").has_value());
    MHF_CHECK(!resolve_under_root(kRoot, "/a/b?").has_value());

    // A device with no folder behind it (host0: in player builds) never resolves.
    MHF_CHECK(!resolve_under_root({}, "/a").has_value());
    MHF_CHECK(!resolve_under_root({}, "").has_value());
    MHF_CHECK(mhf::psp::RuntimeOptions{}.host_root.empty());

    // A Runtime's I/O state must not outlive it: a new Runtime at the same address starts from the defaults.
    {
        using mhf::psp::Runtime;
        alignas(Runtime) unsigned char storage[sizeof(Runtime)];
        auto *first = new (storage) Runtime();
        const std::string initial = mhf::psp::hle::working_directory(*first);
        mhf::psp::hle::set_working_directory(*first, "ms0:/elsewhere");
        MHF_CHECK(mhf::psp::hle::working_directory(*first) == "ms0:/elsewhere");
        first->~Runtime();
        auto *second = new (storage) Runtime();
        MHF_CHECK(mhf::psp::hle::working_directory(*second) == initial);
        second->~Runtime();
    }
    test_disc_gone();
    return mhf::test::finish("test_hle_io");
}
