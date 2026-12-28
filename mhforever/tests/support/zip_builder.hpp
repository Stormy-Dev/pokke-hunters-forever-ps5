#pragma once

// ZIP archives made in memory, for tests of what reads them.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mhf::test {

using Bytes = std::vector<std::uint8_t>;

inline void add(Bytes &out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
inline void add(Bytes &out, const std::string &text) { out.insert(out.end(), text.begin(), text.end()); }

inline std::uint32_t crc(const std::string &s) {
    std::uint32_t c = ~0u;
    for (const char ch : s) {
        c ^= static_cast<std::uint8_t>(ch);
        for (int k = 0; k < 8; ++k) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

struct Packed {
    std::string name, content;
    std::uint32_t method = 8, flags = 0;
    std::string deflated = {}; // the content as a compressor made it; empty: made here
};
inline Bytes zip(const std::vector<Packed> &files, bool large = false) {
    Bytes out, list;
    for (const Packed &f : files) {
        std::string data = f.content;
        if (!f.deflated.empty()) {
            data = f.deflated;
        } else if (f.method == 8) { // one stored block, which every inflater reads
            const auto n = static_cast<std::uint32_t>(data.size());
            data = std::string{'\1', static_cast<char>(n), static_cast<char>(n >> 8), static_cast<char>(~n), static_cast<char>(~n >> 8)} + data;
        }
        const std::size_t local = out.size();
        const auto common = [&](Bytes &b, bool in_list) {
            add(b, 20, 2);
            add(b, f.flags, 2);
            add(b, f.method, 2);
            add(b, 0, 4);
            add(b, crc(f.content), 4);
            add(b, in_list && large ? 0xFFFFFFFFu : data.size(), 4);
            add(b, in_list && large ? 0xFFFFFFFFu : f.content.size(), 4);
            add(b, f.name.size(), 2);
            add(b, in_list && large ? 28 : 0, 2);
        };
        add(out, 0x04034B50, 4);
        common(out, false);
        add(out, f.name + data);
        add(list, 0x02014B50, 4);
        add(list, 20, 2);
        common(list, true);
        add(list, 0, 8);
        add(list, 0, 2);
        add(list, large ? 0xFFFFFFFFu : local, 4);
        add(list, f.name);
        if (large) {
            add(list, 1, 2);
            add(list, 24, 2);
            add(list, f.content.size(), 8);
            add(list, data.size(), 8);
            add(list, local, 8);
        }
    }
    const std::size_t at = out.size();
    out.insert(out.end(), list.begin(), list.end());
    if (large) {
        const std::size_t record_at = out.size();
        add(out, 0x06064B50, 4);
        add(out, 44, 8);
        add(out, 0, 8);
        add(out, 0, 4);
        add(out, files.size(), 8);
        add(out, files.size(), 8);
        add(out, list.size(), 8);
        add(out, at, 8);
        add(out, 0x07064B50, 4);
        add(out, 0, 4);
        add(out, record_at, 8);
        add(out, 1, 4);
    }
    add(out, 0x06054B50, 4);
    add(out, 0, 4);
    add(out, large ? 0xFFFF : files.size(), 2);
    add(out, large ? 0xFFFF : files.size(), 2);
    add(out, large ? 0xFFFFFFFFu : list.size(), 4);
    add(out, large ? 0xFFFFFFFFu : at, 4);
    add(out, 0, 2);
    return out;
}

} // namespace mhf::test
