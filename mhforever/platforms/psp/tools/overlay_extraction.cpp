#include "overlay_extraction.hpp"

#include <cstring>
#include <utility>

namespace mhf::mhfu {

ExtractResult extract_overlays(psp::IsoImage& iso, std::span<const std::uint8_t> executable,
                               const std::function<bool(ExtractedOverlay&&)>& sink, const ExtractOptions& options) {
    ExtractResult result;
    const auto end = [&](ExtractStatus status) {
        result.status = status;
        return result;
    };
    const auto data_entry = iso.find("/PSP_GAME/USRDIR/DATA.BIN");
    if (!data_entry) return end(ExtractStatus::NoArchive);
    if (executable.size() >= 4 && std::memcmp(executable.data(), "~PSP", 4) == 0) return end(ExtractStatus::EncryptedExecutable);

    const auto candidates = find_substitution_table_candidates(executable);
    result.candidates = candidates.size();
    const auto reader = [&iso, entry = *data_entry](std::uint64_t offset, std::size_t size) { return iso.read_file(entry, offset, size); };
    const auto data_bin = DataBin::open(reader, data_entry->size, candidates);
    if (!data_bin) return end(ExtractStatus::WrongExecutable);

    result.files = data_bin->files().size();
    for (const auto& file : data_bin->files()) {
        if (options.stop != nullptr && options.stop->load(std::memory_order_relaxed)) return end(ExtractStatus::Stopped);
        if (options.progress) options.progress(file.id, result.files);
        if (file.size < OverlayHeader::kSize) continue;
        const auto header = parse_overlay_header(data_bin->read(file.id, OverlayHeader::kSize));
        if (!header) continue;
        if (header->file_size() > file.size) {
            result.warnings.push_back(std::string("overlay ") + header->name + " in file " + std::to_string(file.id) +
                                      " is larger than its container entry; skipped");
            continue;
        }
        if (!sink({*header, file.id, data_bin->read(file.id, header->file_size())})) return end(ExtractStatus::SinkFailed);
        ++result.overlays;
    }
    if (options.progress) options.progress(result.files, result.files);
    return result;
}

} // namespace mhf::mhfu
