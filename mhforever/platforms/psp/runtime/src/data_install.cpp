#include "data_install.hpp"

#include "ext/libkirk/SHA1.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace mhf::psp {

namespace {

using mhf::mhfu::DataBin;
using Digest = std::array<std::uint8_t, 20>;

Digest sha1(std::span<const std::uint8_t> bytes) {
    SHA_CTX context;
    SHAInit(&context);
    SHAUpdate(&context, bytes.data(), static_cast<int>(bytes.size()));
    Digest out{};
    SHAFinal(out.data(), &context);
    return out;
}

} // namespace

std::optional<DataInstall> plan_data_install(const DataBin &archive, std::span<const std::uint8_t> executable) {
    constexpr std::uint64_t kBlock = DataBin::kBlockSize;
    const auto count = static_cast<std::uint32_t>(archive.files().size());
    const auto &first_block = archive.header(); // one more than there are files
    if (count == 0 || first_block.size() <= count || executable.size() < count * sizeof(Digest)) return std::nullopt;
    const auto bytes_of = [&](std::uint32_t id) { return (first_block[id + 1] - first_block[id]) * kBlock; };

    // The table is found by what is in it: the SHA-1 of a few small files with different contents.
    std::vector<std::pair<std::uint32_t, Digest>> known;
    for (std::uint32_t id = 1, looked = 0; id < count && looked < 200 && known.size() < 6; ++id) {
        const std::uint64_t size = bytes_of(id);
        if (size == 0 || size > 64u * 1024u) continue;
        ++looked;
        const Digest digest = sha1(archive.read(id));
        if (std::ranges::none_of(known, [&](const auto &k) { return k.second == digest; })) known.emplace_back(id, digest);
    }
    const std::size_t table_size = count * sizeof(Digest);
    const auto entry = [&](std::size_t table, std::uint32_t id) { return executable.data() + table + id * sizeof(Digest); };
    constexpr Digest kNone{};
    const auto fits = [&](std::size_t table) {
        std::size_t same = 0;
        for (const auto &[id, digest] : known) {
            if (std::memcmp(entry(table, id), digest.data(), sizeof(Digest)) == 0) ++same;
            else if (std::memcmp(entry(table, id), kNone.data(), sizeof(Digest)) != 0) return false;
        }
        return same >= 3;
    };
    std::optional<std::size_t> table;
    for (std::size_t at = 0; !known.empty() && !table && at + table_size <= executable.size(); at += 4) {
        if (fits(at)) table = at;
    }
    if (!table) return std::nullopt;

    // The way the game fills its files: the next one begins where the largest size would be passed.
    DataInstall install;
    install.digests.resize(count);
    std::memcpy(install.digests.data(), executable.data() + *table, table_size);
    for (std::uint32_t id = 0; id < count; ++id) {
        if (std::memcmp(entry(*table, id), kNone.data(), sizeof(Digest)) == 0) continue;
        const std::uint64_t offset = first_block[id] * kBlock, size = bytes_of(id);
        if (install.files.empty() || install.files.back().size + size > kDataInstallFileSize) install.files.emplace_back();
        auto &file = install.files.back();
        if (!file.parts.empty() && file.parts.back().offset + file.parts.back().size == offset) file.parts.back().size += size;
        else if (size != 0) file.parts.push_back({offset, size});
        file.size += size;
    }
    return install;
}

bool data_install_file_fits(const DataBin &archive, const DataInstall &install, std::uint64_t offset) {
    const auto &first_block = archive.header();
    const auto end = first_block.begin() + static_cast<std::ptrdiff_t>(install.digests.size()) + 1;
    const auto next = std::upper_bound(first_block.begin(), end, static_cast<std::uint32_t>(offset / DataBin::kBlockSize));
    if (next == first_block.begin() || next == end) return false;
    const auto id = static_cast<std::uint32_t>(next - first_block.begin() - 1);
    return sha1(archive.read(id)) == install.digests[id];
}

} // namespace mhf::psp
