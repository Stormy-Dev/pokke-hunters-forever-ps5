// Loads a game module: an x86-64 ELF shared object without thread-local data or constructors, with -Bsymbolic.
// Adapted from ps5/module/loader.cpp of la-ps5 (https://github.com/mshivam019/la-ps5, MIT, Copyright (c) 2026 Peiikai,
// third_party/la_ps5/LICENSE). Ours: the seal, the check of Info before anything is relocated, one mprotect per run of pages.
#include "game_module.hpp"

#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <type_traits>

#ifndef R_X86_64_JUMP_SLOT
#define R_X86_64_JUMP_SLOT R_X86_64_JMP_SLOT
#endif

// LLVM's libunwind takes a whole section by a name of its own (its __register_frame takes a single record).
#if defined(_LIBCPP_VERSION)
extern "C" void __unw_add_dynamic_eh_frame_section(std::uintptr_t);
extern "C" void __unw_remove_dynamic_eh_frame_section(std::uintptr_t);
#else
extern "C" void __register_frame(const void *);
extern "C" void __deregister_frame(const void *);
#endif

namespace mhf::psp::module {
namespace {

constexpr std::uint64_t kLimit = 256u * 1024u * 1024u;
constexpr std::uint32_t kRelr = 19; // SHT_RELR, which older elf.h lack

struct Failure : std::runtime_error {
    Failure(Problem p, const std::string &what, std::string both = {}) : std::runtime_error(what), problem(p), versions(std::move(both)) {}
    Problem problem;
    std::string versions;
};
[[noreturn]] void damaged(const std::string &what) { throw Failure(Problem::Damaged, "the game module is damaged (" + what + "): copy it again"); }

[[noreturn]] void other_version(const std::string &is, const std::string &needs) {
    const std::string versions = is + ", this version needs " + needs;
    throw Failure(Problem::OtherVersion, "the game module is " + versions + ": make it again with this version's tools", versions);
}

// "format 3 (1a2b3c4d)": the number is what players compare, the start of the checksum what we look up.
std::string version_text(std::uint32_t format, std::string_view abi) {
    std::string sum(abi.substr(0, 8));
    for (char &c : sum)
        if ((c < '0' || c > '9') && (c < 'a' || c > 'f')) c = '?'; // it comes from a file
    return "format " + (format != 0 ? std::to_string(format) : std::string("without a number")) + " (" + sum + ")";
}

// "MHFGAME2" and "MHFSEAL1" end in their layout's number.
void check_layout(const char (&magic)[8], const char (&ours)[8]) {
    if (std::memcmp(magic, ours, 7) == 0 && magic[7] != ours[7] && magic[7] >= '0' && magic[7] <= '9')
        other_version(std::string("of kind ") + magic[7], std::string("kind ") + ours[7]);
}

bool inside(std::uint64_t start, std::uint64_t length, std::uint64_t total) { return start <= total && length <= total - start; }

template <class T> T read(std::span<const char> bytes, std::uint64_t offset) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (!inside(offset, sizeof(T), bytes.size())) damaged("cut short");
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

std::string_view name_at(std::span<const char> names, std::uint32_t offset) {
    if (offset >= names.size()) damaged("a name");
    const char *start = names.data() + offset;
    const void *end = std::memchr(start, 0, names.size() - offset);
    if (end == nullptr) damaged("a name");
    return {start, static_cast<std::size_t>(static_cast<const char *>(end) - start)};
}

std::string_view text(std::span<const char> field) {
    const auto end = std::find(field.begin(), field.end(), '\0');
    return {field.data(), static_cast<std::size_t>(end - field.begin())};
}

void check_info(const Info &info, const Expected &expected) {
    if (std::memcmp(info.magic, kMagic, sizeof kMagic) != 0) damaged("no game module");
    if (text(info.system) != std::string_view(kSystem))
        throw Failure(Problem::OtherVersion, "the game module was made for another system (" + std::string(text(info.system)) + ")");
    if (text(info.disc) != expected.disc)
        throw Failure(Problem::OtherDisc, "the game module was made from the disc " + std::string(text(info.disc)) + ", this program plays " + std::string(expected.disc));
    if (text(info.abi) != expected.abi) other_version("of " + version_text(info.format, text(info.abi)), version_text(expected.format, expected.abi));
    if (!std::equal(std::begin(kSizes), std::end(kSizes), std::begin(info.sizes)))
        throw Failure(Problem::OtherVersion, "the game module was made with another compiler or C++ library than this program: make it again with this version's tools");
    if (expected.executable.empty()) throw Failure(Problem::OtherExecutable, "the game module cannot be compared with an executable.elf: there is none to read");
    if (text(info.executable) != expected.executable)
        throw Failure(Problem::OtherExecutable, "the game module was not made from this executable.elf: take both from the same disc image");
}

// Every record of .eh_frame within the section, and the end mark the unwinder stops at.
void check_frames(std::span<const char> frames) {
    std::uint64_t offset = 0;
    std::vector<std::uint64_t> cies;
    for (;;) {
        const auto length = read<std::uint32_t>(frames, offset);
        if (length == 0) return;
        if (length < 4 || length == UINT32_MAX || !inside(offset + 4, length, frames.size())) damaged("unwind data");
        const auto cie = read<std::uint32_t>(frames, offset + 4);
        if (cie == 0) cies.push_back(offset);
        else if (cie > offset + 4 || !std::binary_search(cies.begin(), cies.end(), offset + 4 - cie)) damaged("unwind data");
        offset += 4u + std::uint64_t{length};
    }
}

} // namespace

std::uint32_t crc32(std::span<const char> bytes) noexcept {
    static constexpr auto kTable = [] {
        std::array<std::uint32_t, 256> table{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1u) : c >> 1u;
            table[i] = c;
        }
        return table;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    for (const char b : bytes) c = kTable[(c ^ static_cast<unsigned char>(b)) & 0xFFu] ^ (c >> 8u);
    return ~c;
}

Image::~Image() {
    if (frames_ != nullptr) {
#if defined(_LIBCPP_VERSION)
        __unw_remove_dynamic_eh_frame_section(reinterpret_cast<std::uintptr_t>(frames_));
#else
        __deregister_frame(frames_);
#endif
    }
    if (memory_ != nullptr) munmap(memory_, size_);
}

Result Image::load(const std::filesystem::path &path, const Expected &expected, bool unwind) {
    // With read(): the PS5's C library moves a stream through its small buffer piece by piece, and this is a file of 40 MB.
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0 && (errno == ENOENT || errno == ENOTDIR)) return {Problem::Missing, "the game module is missing: " + path.string()};
    const Result unreadable{Problem::System, "the game module cannot be read: " + path.string()};
    if (fd < 0) return unreadable;
    std::vector<char> bytes;
    bool whole = false;
    try {
        struct stat st{};
        if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
            if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > kLimit) {
                ::close(fd);
                return {Problem::Damaged, "the game module is damaged (its size): copy it again"};
            }
            bytes.resize(static_cast<std::size_t>(st.st_size));
            std::size_t have = 0;
            while (have < bytes.size()) {
                const ::ssize_t n = ::read(fd, bytes.data() + have, bytes.size() - have);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                have += static_cast<std::size_t>(n);
            }
            whole = have == bytes.size();
        }
    } catch (const std::bad_alloc &) {
        ::close(fd);
        return {Problem::System, "no memory for the game module"};
    }
    ::close(fd);
    if (!whole) return unreadable;
    return load(std::span<const char>(bytes), expected, unwind);
}

Result Image::load(std::span<const char> file, const Expected &expected, bool unwind) {
    if (memory_ != nullptr) return {Problem::System, "a game module is already loaded"};
    char *base = nullptr;
    std::size_t span = 0;
    try {
        if (file.size() < sizeof(Seal) + sizeof(Elf64_Ehdr) || file.size() > kLimit) damaged("its size");
        const auto seal = read<Seal>(file, file.size() - sizeof(Seal));
        const auto bytes = file.first(file.size() - sizeof(Seal));
        check_layout(seal.magic, kSealMagic);
        if (std::memcmp(seal.magic, kSealMagic, sizeof kSealMagic) != 0 || seal.size != bytes.size()) damaged("cut short");
        if (seal.crc32 != crc32(bytes)) damaged("its checksum");

        const auto eh = read<Elf64_Ehdr>(bytes, 0);
        if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB ||
            eh.e_ident[EI_VERSION] != EV_CURRENT || eh.e_type != ET_DYN || eh.e_machine != EM_X86_64 || eh.e_version != EV_CURRENT ||
            eh.e_phentsize != sizeof(Elf64_Phdr) || eh.e_shentsize != sizeof(Elf64_Shdr) || eh.e_phnum == 0 || eh.e_shnum == 0 ||
            !inside(eh.e_phoff, std::uint64_t{eh.e_phnum} * sizeof(Elf64_Phdr), bytes.size()) ||
            !inside(eh.e_shoff, std::uint64_t{eh.e_shnum} * sizeof(Elf64_Shdr), bytes.size()))
            damaged("no module");

        const long asked = sysconf(_SC_PAGESIZE);
        const std::size_t page = asked > 0 ? static_cast<std::size_t>(asked) : 16384u;

        std::vector<Elf64_Phdr> segments;
        std::uint64_t end = 0;
        for (unsigned i = 0; i < eh.e_phnum; ++i) {
            const auto ph = read<Elf64_Phdr>(bytes, eh.e_phoff + i * sizeof(Elf64_Phdr));
            if (ph.p_type == PT_TLS) damaged("thread-local data");
            if (ph.p_type != PT_LOAD || ph.p_memsz == 0) continue;
            if (ph.p_filesz > ph.p_memsz || !inside(ph.p_offset, ph.p_filesz, bytes.size()) || !inside(ph.p_vaddr, ph.p_memsz, kLimit) ||
                (ph.p_flags & ~static_cast<unsigned>(PF_R | PF_W | PF_X)) != 0)
                damaged("a segment");
            for (const auto &old : segments)
                if (ph.p_vaddr < old.p_vaddr + old.p_memsz && old.p_vaddr < ph.p_vaddr + ph.p_memsz) damaged("overlapping segments");
            segments.push_back(ph);
            end = std::max<std::uint64_t>(end, ph.p_vaddr + ph.p_memsz);
        }
        if (end == 0) damaged("empty");
        // What each page may do at the end, before any memory is taken.
        const std::size_t pages = static_cast<std::size_t>((end + page - 1) / page);
        std::vector<int> permissions(pages, PROT_NONE);
        for (const auto &ph : segments) {
            const int bits = ((ph.p_flags & PF_R) != 0 ? PROT_READ : 0) | ((ph.p_flags & PF_W) != 0 ? PROT_WRITE : 0) |
                             ((ph.p_flags & PF_X) != 0 ? PROT_EXEC : 0);
            for (std::size_t i = ph.p_vaddr / page; i < (ph.p_vaddr + ph.p_memsz + page - 1) / page; ++i) permissions[i] |= bits;
        }
        for (const int p : permissions)
            if ((p & PROT_WRITE) != 0 && (p & PROT_EXEC) != 0) damaged("a page both writable and executable");

        std::vector<Elf64_Shdr> sections;
        std::size_t dynsym = 0, dynsyms = 0;
        for (unsigned i = 0; i < eh.e_shnum; ++i) {
            const auto sh = read<Elf64_Shdr>(bytes, eh.e_shoff + i * sizeof(Elf64_Shdr));
            if (sh.sh_type != SHT_NOBITS && sh.sh_type != SHT_NULL && !inside(sh.sh_offset, sh.sh_size, bytes.size())) damaged("a section");
            if (sh.sh_type == SHT_DYNSYM) dynsym = i, ++dynsyms;
            if ((sh.sh_flags & SHF_ALLOC) != 0 && sh.sh_size != 0 &&
                (sh.sh_type == SHT_INIT_ARRAY || sh.sh_type == SHT_FINI_ARRAY || sh.sh_type == SHT_PREINIT_ARRAY || sh.sh_type == SHT_REL ||
                 sh.sh_type == kRelr))
                damaged("a section of a kind it must not have");
            sections.push_back(sh);
        }
        if (dynsyms != 1) damaged("its symbols");
        const auto contents = [&](const Elf64_Shdr &sh) { return bytes.subspan(sh.sh_offset, sh.sh_size); };
        const Elf64_Shdr &syms = sections[dynsym];
        if (syms.sh_entsize != sizeof(Elf64_Sym) || syms.sh_size % sizeof(Elf64_Sym) != 0 || syms.sh_link >= sections.size() ||
            sections[syms.sh_link].sh_type != SHT_STRTAB || eh.e_shstrndx >= sections.size() || sections[eh.e_shstrndx].sh_type != SHT_STRTAB)
            damaged("its symbols");
        const auto names = contents(sections[syms.sh_link]), section_names = contents(sections[eh.e_shstrndx]);
        const std::size_t symbols = syms.sh_size / sizeof(Elf64_Sym);

        const auto mapped = [&](std::uint64_t at, std::uint64_t size, bool writable = false) {
            return std::any_of(segments.begin(), segments.end(), [&](const Elf64_Phdr &ph) {
                return (!writable || (ph.p_flags & PF_W) != 0) && at >= ph.p_vaddr && inside(at - ph.p_vaddr, size, ph.p_memsz);
            });
        };

        span = pages * page;
        void *memory = mmap(nullptr, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (memory == MAP_FAILED) throw Failure(Problem::System, std::string("no memory for the game module: ") + std::strerror(errno));
        base = static_cast<char *>(memory);
        for (const auto &ph : segments)
            if (ph.p_filesz != 0) std::memcpy(base + ph.p_vaddr, bytes.data() + ph.p_offset, ph.p_filesz);

        // Whose module it is, before its imports: one of another version may miss some, and that is not what to tell the player.
        const Info *info = nullptr;
        for (std::size_t i = 0; i < symbols; ++i) {
            const auto sym = read<Elf64_Sym>(bytes, syms.sh_offset + i * sizeof(Elf64_Sym));
            if (sym.st_shndx == SHN_UNDEF || name_at(names, sym.st_name) != kInfoSymbol) continue;
            char magic[sizeof kMagic]{};
            if (mapped(sym.st_value, sizeof magic)) std::memcpy(magic, base + sym.st_value, sizeof magic);
            check_layout(magic, kMagic); // its Info may have another size
            if (sym.st_size != sizeof(Info) || sym.st_value % alignof(Info) != 0 || !mapped(sym.st_value, sizeof(Info))) damaged("no game module");
            info = reinterpret_cast<const Info *>(base + sym.st_value);
        }
        if (info == nullptr) damaged("no game module");
        check_info(*info, expected);

        std::vector<std::uintptr_t> addresses;
        addresses.reserve(symbols);
        for (std::size_t i = 0; i < symbols; ++i) {
            const auto sym = read<Elf64_Sym>(bytes, syms.sh_offset + i * sizeof(Elf64_Sym));
            const std::string_view name = name_at(names, sym.st_name);
            const auto type = ELF64_ST_TYPE(sym.st_info);
            if (type == STT_TLS || type == STT_GNU_IFUNC) damaged("a symbol of a kind it must not have");
            if (sym.st_shndx == SHN_UNDEF) {
                void *host = name.empty() ? nullptr : import_address(name);
                if (host == nullptr && !name.empty())
                    throw Failure(Problem::OtherVersion, "the game module needs something this program does not have: " + std::string(name));
                addresses.push_back(reinterpret_cast<std::uintptr_t>(host));
            } else if (mapped(sym.st_value, std::max<std::uint64_t>(sym.st_size, 1))) {
                addresses.push_back(reinterpret_cast<std::uintptr_t>(base + sym.st_value));
            } else {
                damaged("a symbol");
            }
        }

        for (const auto &sh : sections) {
            if (sh.sh_type != SHT_RELA || (sh.sh_flags & SHF_ALLOC) == 0) continue;
            if (sh.sh_link != dynsym || sh.sh_entsize != sizeof(Elf64_Rela) || sh.sh_size % sizeof(Elf64_Rela) != 0) damaged("relocations");
            for (std::uint64_t offset = 0; offset < sh.sh_size; offset += sizeof(Elf64_Rela)) {
                const auto rel = read<Elf64_Rela>(bytes, sh.sh_offset + offset);
                const auto type = ELF64_R_TYPE(rel.r_info);
                const auto index = ELF64_R_SYM(rel.r_info);
                if (type == R_X86_64_NONE) continue;
                if (!mapped(rel.r_offset, 8, true) || index >= addresses.size()) damaged("a relocation");
                std::uint64_t value = 0;
                if (type == R_X86_64_RELATIVE) {
                    if (index != 0 || rel.r_addend < 0 || !mapped(static_cast<std::uint64_t>(rel.r_addend), 1)) damaged("a relocation");
                    value = reinterpret_cast<std::uintptr_t>(base) + static_cast<std::uint64_t>(rel.r_addend);
                } else if (type == R_X86_64_64) {
                    value = addresses[index] + static_cast<std::uint64_t>(rel.r_addend);
                } else if (type == R_X86_64_GLOB_DAT || type == R_X86_64_JUMP_SLOT) {
                    value = addresses[index];
                } else {
                    damaged("a relocation of a kind it must not have");
                }
                std::memcpy(base + rel.r_offset, &value, sizeof value);
            }
        }

        const char *frames = nullptr;
        for (const auto &sh : sections) {
            if (sh.sh_type == SHT_NULL || name_at(section_names, sh.sh_name) != ".eh_frame") continue;
            if (frames != nullptr || !mapped(sh.sh_addr, sh.sh_size)) damaged("unwind data");
            frames = base + sh.sh_addr;
            check_frames({frames, static_cast<std::size_t>(sh.sh_size)});
        }
        if (frames == nullptr) damaged("no unwind data");

        for (std::size_t first = 0; first < pages;) {
            std::size_t last = first + 1;
            while (last < pages && permissions[last] == permissions[first]) ++last;
            if (mprotect(base + first * page, (last - first) * page, permissions[first]) != 0)
                throw Failure(Problem::System, std::string("the system refuses to run the game module: ") + std::strerror(errno));
            first = last;
        }

        if (unwind) {
#if defined(_LIBCPP_VERSION)
            __unw_add_dynamic_eh_frame_section(reinterpret_cast<std::uintptr_t>(frames));
#else
            __register_frame(frames);
#endif
            frames_ = frames;
        }
        memory_ = base;
        size_ = span;
        info_ = info;
        return {};
    } catch (const Failure &e) {
        if (base != nullptr) munmap(base, span);
        return {e.problem, e.what(), e.versions};
    } catch (const std::bad_alloc &) {
        if (base != nullptr) munmap(base, span);
        return {Problem::System, "no memory for the game module"};
    }
}

} // namespace mhf::psp::module
