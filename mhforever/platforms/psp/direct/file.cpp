#include "file.hpp"

#include "psprecomp/allegrex_context.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <type_traits>

namespace mhf::psp::direct {
namespace {

constexpr std::size_t kMost = 256u * 1024u * 1024u;
constexpr char kSystemName[14] =
#if defined(__PROSPERO__) || defined(PS5)
    "ps5";
#else
    "linux";
#endif

std::uint32_t crc32(std::span<const char> bytes) noexcept {
    // Eight bytes at a time: a start of the game reads some 33 MB with it.
    static constexpr auto kTable = [] {
        std::array<std::array<std::uint32_t, 256>, 8> table{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1u) : c >> 1u;
            table[0][i] = c;
        }
        for (std::size_t k = 1; k < 8; ++k)
            for (std::size_t i = 0; i < 256; ++i) table[k][i] = table[0][table[k - 1][i] & 0xFFu] ^ (table[k - 1][i] >> 8u);
        return table;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    for (; bytes.size() >= 8; bytes = bytes.subspan(8)) {
        std::uint32_t a, b;
        std::memcpy(&a, bytes.data(), 4);
        std::memcpy(&b, bytes.data() + 4, 4);
        a ^= c;
        c = kTable[7][a & 0xFFu] ^ kTable[6][a >> 8u & 0xFFu] ^ kTable[5][a >> 16u & 0xFFu] ^ kTable[4][a >> 24u] ^
            kTable[3][b & 0xFFu] ^ kTable[2][b >> 8u & 0xFFu] ^ kTable[1][b >> 16u & 0xFFu] ^ kTable[0][b >> 24u];
    }
    for (const char b : bytes) c = kTable[0][(c ^ static_cast<unsigned char>(b)) & 0xFFu] ^ (c >> 8u);
    return ~c;
}

struct Out {
    std::vector<char> bytes;
    void raw(const void *p, std::size_t n) { const auto *c = static_cast<const char *>(p); bytes.insert(bytes.end(), c, c + n); }
    void number(std::uint32_t v) { raw(&v, 4); }
    void text(const std::string &s) { number(static_cast<std::uint32_t>(s.size())); raw(s.data(), s.size()); }
    template <class T> void list(const std::vector<T> &v) {
        static_assert(std::is_trivially_copyable_v<T> && std::has_unique_object_representations_v<T>);
        number(static_cast<std::uint32_t>(v.size()));
        raw(v.data(), v.size() * sizeof(T));
    }
};

struct In {
    std::span<const char> bytes;
    [[noreturn]] static void bad() { throw std::runtime_error("a length in it is wrong"); }
    std::span<const char> raw(std::size_t n) {
        if (n > bytes.size()) bad();
        const auto part = bytes.first(n);
        bytes = bytes.subspan(n);
        return part;
    }
    std::uint32_t number() {
        std::uint32_t v = 0;
        std::memcpy(&v, raw(4).data(), 4);
        return v;
    }
    std::uint32_t count(std::size_t least) { // of things that take at least that many bytes each
        const std::uint32_t n = number();
        if (n > bytes.size() / least) bad();
        return n;
    }
    std::string text() {
        const auto t = raw(number());
        return {t.begin(), t.end()};
    }
    template <class T> std::vector<T> list() {
        std::vector<T> v(count(sizeof(T)));
        const auto part = raw(v.size() * sizeof(T));
        if (!v.empty()) std::memcpy(v.data(), part.data(), part.size());
        return v;
    }
};

template <std::size_t N> bool set(char (&to)[N], std::string_view text) {
    if (text.size() >= N) return false;
    std::copy(text.begin(), text.end(), to);
    return true;
}

void check(const Code &c) {
    const auto need = [](bool ok) { if (!ok) throw std::runtime_error("a number in it is wrong"); };
    const auto by_address = [](const auto &a, const auto &b) { return a.address < b.address; };
    need(c.enter_size != 0 && c.enter_size < c.code.size());
    need(std::is_sorted(c.functions.begin(), c.functions.end(), by_address) && std::is_sorted(c.call_patches.begin(), c.call_patches.end(), by_address));
    for (const auto &f : c.functions) need(f.offset >= c.enter_size && f.offset < c.code.size());
    for (const auto &p : c.call_patches) need(p.name < c.names.size());
}

void write_program(Out &out, const Code &code) {
    out.text(code.name);
    for (const std::uint32_t v : {code.enter_size, code.entry, code.gp, code.code_start, code.code_end, static_cast<std::uint32_t>(code.overlay_id)}) out.number(v);
    out.list(code.code);
    out.list(code.words);
    out.list(code.interpreted);
    out.list(code.functions);
    out.list(code.call_patches);
    out.list(code.reach);
    out.number(static_cast<std::uint32_t>(code.names.size()));
    for (const auto &n : code.names) out.text(n);
    out.number(static_cast<std::uint32_t>(code.imports.size()));
    for (const auto &i : code.imports) {
        out.text(i.library);
        out.number(i.nid);
        out.number(i.stub);
    }
}

Code read_program(In &in) {
    Code c;
    c.name = in.text();
    c.enter_size = in.number();
    c.entry = in.number();
    c.gp = in.number();
    c.code_start = in.number();
    c.code_end = in.number();
    c.overlay_id = static_cast<std::int32_t>(in.number());
    c.code = in.list<std::uint8_t>();
    c.words = in.list<std::uint32_t>();
    c.interpreted = in.list<std::uint32_t>();
    c.functions = in.list<FunctionAt>();
    c.call_patches = in.list<CallPatch>();
    c.reach = in.list<Reach>();
    c.names.resize(in.count(4));
    for (auto &n : c.names) n = in.text();
    c.imports.resize(in.count(12));
    for (auto &i : c.imports) {
        i.library = in.text();
        i.nid = in.number();
        i.stub = in.number();
    }
    check(c);
    return c;
}

} // namespace

std::vector<char> write_file(std::span<const Code> programs, const Identity &identity) {
    FileHeader h{};
    std::memcpy(h.magic, kFileMagic, sizeof h.magic);
    std::memcpy(h.system, kSystemName, sizeof h.system);
    h.context_size = sizeof(psprecomp::AllegrexContext);
    if (!set(h.version, identity.version) || !set(h.disc, identity.disc) || !set(h.executable, identity.executable) ||
        !set(h.overlays, identity.overlays)) return {};
    Out out;
    std::size_t size = 0;
    for (const auto &p : programs) size += p.code.size();
    out.bytes.reserve(size + size / 8u + 4096u);
    out.raw(&h, sizeof h);
    out.number(static_cast<std::uint32_t>(programs.size()));
    for (const auto &p : programs) write_program(out, p);
    out.number(static_cast<std::uint32_t>(out.bytes.size()));
    out.number(crc32(out.bytes));
    return std::move(out.bytes);
}

FileContents read_file(std::span<const char> file) {
    if (file.size() < sizeof(FileHeader) + 8u || file.size() > kMost) throw std::runtime_error("its size");
    std::uint32_t seal[2];
    std::memcpy(seal, file.data() + file.size() - 8u, 8u);
    if (std::memcmp(file.data(), kFileMagic, 7) != 0) throw std::runtime_error("it is no such file");
    if (seal[0] != file.size() - 8u || seal[1] != crc32(file.first(file.size() - 4u))) throw std::runtime_error("cut short or changed");
    FileContents r;
    std::memcpy(&r.header, file.data(), sizeof r.header);
    if (std::memcmp(r.header.magic, kFileMagic, sizeof kFileMagic) != 0 || std::memcmp(r.header.system, kSystemName, sizeof kSystemName) != 0 ||
        r.header.context_size != sizeof(psprecomp::AllegrexContext)) {
        r.header.version[0] = '\0';
        return r;
    }
    In in{file.subspan(sizeof(FileHeader), file.size() - sizeof(FileHeader) - 8u)};
    const std::uint32_t programs = in.count(64);
    for (std::uint32_t i = 0; i < programs; ++i) r.programs.push_back(read_program(in));
    if (!in.bytes.empty() || r.programs.empty()) In::bad();
    return r;
}

std::optional<std::vector<char>> read_bytes(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    char magic[sizeof kFileMagic - 1]{}; // without the number of the layout: an old file is an old version, not a damaged one
    if (!in.read(magic, sizeof magic) || !std::equal(std::begin(magic), std::end(magic), kFileMagic)) return std::nullopt;
    in.seekg(0, std::ios::end);
    std::vector<char> bytes(static_cast<std::size_t>(std::clamp<std::streamoff>(in.tellg(), 0, kMost + 1)));
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) bytes.clear(); // damaged
    return bytes;
}

} // namespace mhf::psp::direct
