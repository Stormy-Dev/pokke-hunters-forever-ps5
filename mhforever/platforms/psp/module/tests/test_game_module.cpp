// A program that holds no recompiled code runs it from a game module; damaged and foreign modules are told apart.
#include "game_module.hpp"

#include "mhf/psp/runtime.hpp"
#include "module_abi.hpp"
#include "check.hpp"

#include <elf.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>

using namespace mhf::psp;
using module::Problem;

namespace {

const module::Expected kExpected{MHF_MODULE_ABI, "TEST00001", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}; // mini_executable.txt
int g_hooked = 0;

void throws(Runtime &, Context &) { throw std::runtime_error("from the host"); }
const HleFunction kTestLibrary[] = {{"TestLibrary", 1u, "test_throws", throws}};

std::vector<char> read_file(const char *path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// After a change to the ELF: the seal fits again, so the change gets as far as the ELF's own checks.
void seal(std::vector<char> &file) {
    module::Seal s{};
    std::memcpy(s.magic, module::kSealMagic, sizeof s.magic);
    s.size = static_cast<std::uint32_t>(file.size() - sizeof s);
    s.crc32 = module::crc32(std::span<const char>(file).first(s.size));
    std::memcpy(file.data() + s.size, &s, sizeof s);
}

Problem problem_of(const std::vector<char> &file, const module::Expected &expected = kExpected) {
    module::Image image;
    const module::Result r = image.load(std::span<const char>(file), expected, false);
    MHF_CHECK(static_cast<bool>(r) == (image.info() != nullptr));
    MHF_CHECK(static_cast<bool>(r) || !r.message.empty());
    return r.problem;
}

std::string thrown(Runtime &rt, Context &ctx, std::uint32_t address) {
    try {
        rt.call(ctx, address);
    } catch (const std::exception &e) {
        return e.what();
    }
    return {};
}

void test_runs(const char *path) {
    MHF_CHECK(module::game_programs().empty());
    MHF_CHECK(module::load_game("/nonexistent/module.so", kExpected).problem == Problem::Missing);
    MHF_CHECK(module::load_game("/", kExpected).problem == Problem::System);
    const module::Result r = module::load_game(path, kExpected);
    MHF_CHECK(r);
    if (!r) {
        std::printf("%s\n", r.message.c_str());
        return;
    }
    MHF_CHECK(module::load_game(path, kExpected)); // once is enough
    const auto programs = module::game_programs();
    MHF_CHECK(programs.size() == 1 && std::string_view(programs[0]->name) == "mini");

    Runtime rt{{}};
    rt.add_hle(kTestLibrary);
    rt.register_hook("test_hook", [](Runtime &, Context &) { ++g_hooked; });
    rt.add_program(*programs[0]);
    Context ctx{};
    ctx.gpr[29] = 0x09F00000u;
    ctx.gpr[31] = 0x08000010u;
    ctx.gpr[4] = 40, ctx.gpr[5] = 2;
    rt.call(ctx, 0x08804000u);
    MHF_CHECK(ctx.gpr[2] == 42 && rt.memory().load32(0x08900000u) == 42 && g_hooked == 1);

    // Exceptions from the host's code through the module's, whose own clean-up runs on the way.
    MHF_CHECK(thrown(rt, ctx, 0x08804010u) == "from the host" && ctx.gpr[3] == 1);
    MHF_CHECK(thrown(rt, ctx, 0x08804030u) == "from the host" && ctx.gpr[3] == 2);
    MHF_CHECK(thrown(rt, ctx, 0x08804020u).find("outside PSP RAM") != std::string::npos && ctx.gpr[3] == 3);
}

void test_refused(const std::vector<char> &good) {
    MHF_CHECK(problem_of(good) == Problem::None);
    MHF_CHECK(problem_of(good, {MHF_MODULE_ABI, "ULUS10391", kExpected.executable}) == Problem::OtherDisc);
    MHF_CHECK(problem_of(good, {"0123", "TEST00001", kExpected.executable}) == Problem::OtherVersion);
    // Another edition of the same disc, and a program that forgot to say.
    MHF_CHECK(problem_of(good, {MHF_MODULE_ABI, "TEST00001", "1123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}) == Problem::OtherExecutable);
    MHF_CHECK(problem_of(good, {MHF_MODULE_ABI, "TEST00001", kExpected.executable.substr(0, 63)}) == Problem::OtherExecutable);
    MHF_CHECK(problem_of(good, {MHF_MODULE_ABI, "TEST00001", ""}) == Problem::OtherExecutable);
    MHF_CHECK(problem_of(good, {"0123", "TEST00001", ""}) == Problem::OtherVersion); // what else is wrong comes first
    MHF_CHECK(module::load_game("/nonexistent/module.so", {MHF_MODULE_ABI, "TEST00001", ""}).problem == Problem::Missing);
    { // the message names both versions, and what it takes from the file is cleaned
        module::Image image;
        const auto result = image.load(std::span<const char>(good), {"0123456789abcdef", "TEST00001", kExpected.executable, 7}, false);
        const std::string &said = result.message;
        MHF_CHECK(result.problem == Problem::OtherVersion && !result.versions.empty() && said.find(result.versions) != std::string::npos);
        MHF_CHECK(said.find("format without a number (" + std::string(MHF_MODULE_ABI).substr(0, 8) + ")") != std::string::npos);
        MHF_CHECK(said.find("format 7 (01234567)") != std::string::npos);
    }
    MHF_CHECK(problem_of({}) == Problem::Damaged);
    MHF_CHECK(problem_of(std::vector<char>(4096, 'x')) == Problem::Damaged);

    // Cut short anywhere, and any one byte another.
    for (std::size_t n = 0; n < good.size(); n += std::max<std::size_t>(1, good.size() / 200))
        MHF_CHECK(problem_of({good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n)}) == Problem::Damaged);
    std::vector<char> file = good;
    for (std::size_t i = 0; i < good.size(); i += std::max<std::size_t>(1, good.size() / 500)) {
        file[i] = static_cast<char>(file[i] ^ 0x20);
        MHF_CHECK(problem_of(file) == Problem::Damaged);
        file[i] = good[i];
    }

    const auto edited = [&](std::string_view from, std::string_view to) {
        std::vector<char> f = good;
        const auto at = std::search(f.begin(), f.end(), from.begin(), from.end());
        MHF_CHECK(at != f.end());
        if (at != f.end()) std::copy(to.begin(), to.end(), at);
        seal(f);
        return problem_of(f);
    };
    MHF_CHECK(edited("_ZN3mhf3psp3abi9find_hook", "_ZN3mhf3psp3abi9find_hoax") == Problem::OtherVersion); // an import we do not have
    MHF_CHECK(edited({"linux\0\0", 7}, {"ps5\0\0\0\0", 7}) == Problem::OtherVersion);
    MHF_CHECK(edited("MHFGAME2", "MHFGAME1") == Problem::OtherVersion); // another Info
    MHF_CHECK(edited("MHFGAME2", "XHFGAME2") == Problem::Damaged);
    file = good;
    file[file.size() - sizeof(module::Seal) + 7] = '2';
    MHF_CHECK(problem_of(file) == Problem::OtherVersion); // another seal
    MHF_CHECK(edited("mhf_game_module", "mhf_game_nodule") == Problem::Damaged);

    Elf64_Ehdr eh;
    std::memcpy(&eh, good.data(), sizeof eh);
    const auto with_segment = [&](auto change) {
        std::vector<char> f = good;
        for (unsigned i = 0; i < eh.e_phnum; ++i) {
            Elf64_Phdr ph;
            std::memcpy(&ph, f.data() + eh.e_phoff + i * sizeof ph, sizeof ph);
            change(ph);
            std::memcpy(f.data() + eh.e_phoff + i * sizeof ph, &ph, sizeof ph);
        }
        seal(f);
        return problem_of(f);
    };
    for (unsigned i = 0; i < eh.e_shnum; ++i) { // relocations of the packed kind, which the loader does not read
        std::uint32_t type;
        const std::size_t at = eh.e_shoff + i * sizeof(Elf64_Shdr) + offsetof(Elf64_Shdr, sh_type);
        std::memcpy(&type, good.data() + at, sizeof type);
        if (type != SHT_RELA) continue;
        file = good;
        type = 19; // SHT_RELR
        std::memcpy(file.data() + at, &type, sizeof type);
        seal(file);
        MHF_CHECK(problem_of(file) == Problem::Damaged);
    }
    MHF_CHECK(with_segment([](Elf64_Phdr &ph) { if (ph.p_type == PT_GNU_STACK) ph.p_type = PT_TLS; }) == Problem::Damaged);
    MHF_CHECK(with_segment([](Elf64_Phdr &ph) { if ((ph.p_flags & PF_X) != 0) ph.p_flags |= PF_W; }) == Problem::Damaged);
    MHF_CHECK(with_segment([](Elf64_Phdr &ph) { if (ph.p_type == PT_LOAD) ph.p_memsz = ~0ull - 7; }) == Problem::Damaged);
}

// Changes with a seal that fits: whatever they do, the loader answers and stays within its bounds (run it with ASan too).
void test_random_changes(const std::vector<char> &good) {
    Elf64_Ehdr eh;
    std::memcpy(&eh, good.data(), sizeof eh);
    std::vector<std::pair<std::size_t, std::size_t>> places{{0, sizeof eh}, {eh.e_phoff, eh.e_phnum * sizeof(Elf64_Phdr)}, {eh.e_shoff, eh.e_shnum * sizeof(Elf64_Shdr)}};
    for (unsigned i = 0; i < eh.e_shnum; ++i) { // the tables the loader reads: symbols, names, relocations, unwind data
        Elf64_Shdr sh;
        std::memcpy(&sh, good.data() + eh.e_shoff + i * sizeof sh, sizeof sh);
        if (sh.sh_type != SHT_NOBITS && sh.sh_size != 0 && (sh.sh_flags & (SHF_EXECINSTR | SHF_WRITE)) == 0) places.emplace_back(sh.sh_offset, sh.sh_size);
    }
    std::mt19937 random(20261227);
    int refused = 0;
    constexpr int kRounds = 20000;
    std::vector<char> file = good;
    for (int round = 0; round < kRounds; ++round) {
        const auto &[at, size] = places[random() % places.size()];
        std::size_t changed[3];
        const std::size_t count = 1 + random() % 3;
        for (std::size_t i = 0; i < count; ++i) {
            changed[i] = at + random() % size;
            static constexpr unsigned char kEdges[] = {0, 1, 0x7F, 0x80, 0xFF};
            file[changed[i]] = static_cast<char>((random() & 1u) != 0 ? kEdges[random() % std::size(kEdges)] : random());
        }
        seal(file);
        refused += problem_of(file) != Problem::None ? 1 : 0;
        for (std::size_t i = 0; i < count; ++i) file[changed[i]] = good[changed[i]];
    }
    std::printf("%d changed modules: %d refused, no crash\n", kRounds, refused);
    MHF_CHECK(refused > kRounds / 10);
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    MHF_CHECK(module::crc32(std::span<const char>("123456789", 9)) == 0xCBF43926u);
    const std::vector<char> good = read_file(argv[1]);
    test_refused(good);
    test_random_changes(good);
    test_runs(argv[1]);
    return mhf::test::finish("game module");
}
