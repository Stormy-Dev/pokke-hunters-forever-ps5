#include "image.hpp"

#include "file.hpp"
#include "helpers.hpp"

#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <new>
#include <stdexcept>
#include <string>

// As in ../module/module_image.cpp: LLVM's libunwind takes a whole section by a name of its own.
#if defined(_LIBCPP_VERSION)
extern "C" void __unw_add_dynamic_eh_frame_section(std::uintptr_t);
extern "C" void __unw_remove_dynamic_eh_frame_section(std::uintptr_t);
#else
extern "C" void __register_frame(const void *);
extern "C" void __deregister_frame(const void *);
#endif

namespace mhf::psp::direct {

struct Image::Contents {
    char *memory{};
    std::size_t size{};
    const void *frames{};
    std::vector<std::unique_ptr<Loaded>> loaded;
    std::vector<const Program *> programs;

    Contents() = default;
    Contents(const Contents &) = delete;
    Contents &operator=(const Contents &) = delete;
    ~Contents() {
        if (frames != nullptr) {
#if defined(_LIBCPP_VERSION)
            __unw_remove_dynamic_eh_frame_section(reinterpret_cast<std::uintptr_t>(frames));
#else
            __deregister_frame(frames);
#endif
        }
        if (memory != nullptr) ::munmap(memory, size);
    }
};

namespace {

// .eh_frame by hand: for each program one record for the way in and one for all functions, which have the same frame. Right
// wherever a call can return to, which is where exceptions come from; not within the few bytes that set a frame up or take it down.
class UnwindData {
public:
    UnwindData() {
        record([&](std::size_t) {
            number(0, 4);                             // a CIE
            put({1, 0, 1, 0x78, 16});                 // version 1, no augmentation: absolute addresses; code in 1, data in -8; return address 16
            put({0x0C, 7, kFrame + 8, 0x80 | 16, 1}); // the caller's rsp is rsp + kFrame + 8, the return address 8 below it
        });
    }
    void add(std::uint64_t code, std::uint32_t enter_size, std::uint32_t code_size) {
        // DW_CFA_def_cfa_offset; DW_CFA_offset of rbx, r12, r13, r14, r15 in the order they were pushed.
        range(code, enter_size, {0x0E, kEnterFrame, 0x80 | 3, 2, 0x80 | 12, 3, 0x80 | 13, 4, 0x80 | 14, 5, 0x80 | 15, 6});
        range(code + enter_size, code_size - enter_size, {});
    }
    const std::vector<std::uint8_t> &end() {
        number(0, 4);
        return out_;
    }

private:
    void put(std::initializer_list<unsigned> bytes) { for (const auto b : bytes) out_.push_back(static_cast<std::uint8_t>(b)); }
    void number(std::uint64_t v, int bytes) { for (int i = 0; i < bytes; ++i) out_.push_back(static_cast<std::uint8_t>(v >> (8 * i))); }
    template <class F> void record(F body) {
        const std::size_t at = out_.size();
        number(0, 4);
        body(at + 4);
        while (out_.size() % 8 != 0) out_.push_back(0); // DW_CFA_nop
        const auto length = static_cast<std::uint32_t>(out_.size() - at - 4);
        std::memcpy(out_.data() + at, &length, 4);
    }
    void range(std::uint64_t start, std::uint64_t length, std::initializer_list<unsigned> rules) {
        record([&](std::size_t back) {
            number(back, 4); // the distance to the CIE, which is at 0
            number(start, 8);
            number(length, 8);
            put(rules);
        });
    }
    std::vector<std::uint8_t> out_;
};

} // namespace

Image::Image() = default;
Image::~Image() = default;

namespace {
// Short enough for a string to hold in itself: there may be no memory for more.
module::Result no_memory() { return {module::Problem::System, "out of memory"}; }
} // namespace

module::Result Image::load(std::vector<Code> given, std::uint32_t ram) {
    try {
        return place(std::move(given), ram);
    } catch (const std::bad_alloc &) {
        return no_memory();
    }
}

module::Result Image::place(std::vector<Code> given, std::uint32_t ram) {
    using module::Problem;
    if (contents_) return {Problem::System, "game code is already loaded"};
    if (ram < 16 || given.empty()) return {Problem::Damaged, "the game code is damaged (empty)"};
    const long asked = sysconf(_SC_PAGESIZE);
    const std::size_t page = asked > 0 ? static_cast<std::size_t>(asked) : 16384u;
    static_assert(sizeof(TableHead) + static_cast<std::size_t>(Helper::Count) * 8u <= kTableSpace);
    if (kTableSpace % page != 0) return {Problem::System, "this system's pages are too large for the game code"};
    const auto pages = [&](std::size_t n) { return (n + page - 1) / page * page; };

    // For each program its table and its code, at the end the unwind data: pages of their own each.
    std::size_t size = 0;
    std::vector<std::size_t> places;
    for (const auto &code : given) {
        if (code.enter_size == 0 || code.code.size() <= code.enter_size) return {Problem::Damaged, "the game code is damaged (empty)"};
        places.push_back(size + kTableSpace);
        size += kTableSpace + pages(code.code.size());
    }
    const std::size_t frames_at = size, frames_size = pages(64 + given.size() * 128);
    size += frames_size;
    auto c = std::make_unique<Contents>();
    void *memory = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return {Problem::System, "no memory for the game code"};
    c->memory = static_cast<char *>(memory);
    c->size = size;

    const module::Result refused{Problem::System, "this system does not let the game code run"};
    UnwindData unwind;
    for (std::size_t n = 0; n < given.size(); ++n) {
        c->loaded.push_back(std::make_unique<Loaded>());
        Loaded &l = *c->loaded.back();
        l.code = std::move(given[n]);
        const Code &code = l.code;
        char *start = c->memory + places[n], *table = start - kTableSpace;

        TableHead head{};
        const std::uint32_t lengths[4] = {1, 2, 4, 16};
        for (int i = 0; i < 4; ++i) {
            head.load_limits[i] = ram - (lengths[i] - 1u);
            head.store_limits[i] = watches_writes() ? 0u : head.load_limits[i];
        }
        l.start = reinterpret_cast<const std::uint8_t *>(start);
        l.end = l.start + code.code.size();
        head.code_mods = &abi::code_mods;
        head.image = &l;
        std::memcpy(table, &head, sizeof head);
        fill_helpers(reinterpret_cast<const void **>(table + kHelpers));
        std::memcpy(start, code.code.data(), code.code.size());
        unwind.add(reinterpret_cast<std::uint64_t>(start), code.enter_size, static_cast<std::uint32_t>(code.code.size()));
        if (::mprotect(table, kTableSpace, PROT_READ) != 0 || ::mprotect(start, pages(code.code.size()), PROT_READ | PROT_EXEC) != 0) return refused;

        for (const auto w : code.words) l.instructions.push_back(psprecomp::decode_allegrex(w));
        l.hooks = std::make_unique<Loaded::Named[]>(code.names.size());
        l.patches = std::make_unique<Loaded::Named[]>(code.names.size());
        for (const auto &i : code.imports) l.imports.push_back({i.library.c_str(), i.nid, i.stub, nullptr});
        for (const auto &f : code.functions) l.functions.push_back({f.address, reinterpret_cast<GuestFunction>(start + f.offset)});
        for (const auto &p : code.call_patches) l.call_patches.push_back({p.address, code.names[p.name].c_str()});
        for (const auto &r : code.reach) l.reach.push_back({r.entry, r.first, r.last});
        l.program = std::make_unique<Program>(Program{code.name.c_str(), code.entry, code.gp, l.functions, l.imports, code.code_start, code.code_end,
                                                      code.overlay_id, l.call_patches, l.reach});
        c->programs.push_back(l.program.get());
        std::vector<std::uint8_t>().swap(l.code.code); // it is in place
    }
    const auto &frames = unwind.end();
    if (frames.size() > frames_size) return {Problem::System, "no room for the unwind data"};
    std::memcpy(c->memory + frames_at, frames.data(), frames.size());
    if (::mprotect(c->memory + frames_at, frames_size, PROT_READ) != 0) return refused;
#if defined(_LIBCPP_VERSION)
    __unw_add_dynamic_eh_frame_section(reinterpret_cast<std::uintptr_t>(c->memory + frames_at));
#else
    __register_frame(c->memory + frames_at);
#endif
    c->frames = c->memory + frames_at;
    contents_ = std::move(c);
    return {};
}

module::Result Image::load(std::span<const char> file, const module::Expected &expected, std::uint32_t ram) {
    using module::Problem;
    try {
        FileContents f;
        try {
            f = read_file(file);
        } catch (const std::runtime_error &e) {
            return {Problem::Damaged, "the translated game code is damaged (" + std::string(e.what()) + ")"};
        }
        return load(std::move(f), expected, ram);
    } catch (const std::bad_alloc &) {
        return no_memory();
    }
}

module::Result Image::load(FileContents f, const module::Expected &expected, std::uint32_t ram) {
    try {
        if (auto r = fits(f.header, expected); !r) return r;
        return place(std::move(f.programs), ram);
    } catch (const std::bad_alloc &) {
        return no_memory();
    }
}

module::Result Image::fits(const FileHeader &header, const module::Expected &expected) {
    using module::Problem;
    const auto text = [](const auto &field) { return std::string_view(field, strnlen(field, sizeof field)); };
    if (expected.abi.empty() || text(header.version) != expected.abi)
        return {Problem::OtherVersion, "the game code was translated by another version"};
    if (text(header.disc) != expected.disc)
        return {Problem::OtherDisc, "the game code was made from the disc " + std::string(text(header.disc)) + ", not " + std::string(expected.disc)};
    if (expected.executable.empty() || text(header.executable) != expected.executable)
        return {Problem::OtherExecutable, "the game code was not made from this executable.elf"};
    return {};
}

std::span<const Program *const> Image::programs() const noexcept {
    return contents_ ? std::span<const Program *const>(contents_->programs) : std::span<const Program *const>{};
}

std::span<const char> Image::memory() const noexcept {
    return contents_ ? std::span<const char>(contents_->memory, contents_->size) : std::span<const char>{};
}

} // namespace mhf::psp::direct
