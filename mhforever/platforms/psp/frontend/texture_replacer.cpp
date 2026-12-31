#include "texture_replacer.hpp"

#include "texture_making.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <thread>

namespace mhf::psp::textures {

namespace {
constexpr std::uint32_t kTexSize0 = 0xB8, kClutFormat = 0xC5; // GE registers

std::unique_ptr<Pack> open_pack(const std::string &where, const std::string &game_id) {
    if (where.empty()) return nullptr;
    std::string error;
    const std::filesystem::path chosen = from_utf8(where);
    const std::filesystem::path located = Pack::locate(chosen, game_id);
    auto pack = Pack::open(located.empty() ? chosen : located, game_id, error);
    if (!pack) {
        std::fprintf(stderr, "[textures] no texture pack: %s\n", error.c_str());
    } else {
        std::fprintf(stderr, "[textures] texture pack: %zu textures from %s\n", pack->size(), utf8(pack->ini()).c_str());
        for (const std::string &w : pack->warnings()) std::fprintf(stderr, "[textures] %s\n", w.c_str());
    }
    return pack;
}
} // namespace

TextureFacts texture_facts(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, std::uint16_t max_seen_v) {
    TextureFacts f;
    f.address = info.address;
    f.buffer_width = info.stride;
    f.format = info.format;
    f.width = info.width;
    f.height = info.height;
    f.dimension = static_cast<std::uint16_t>(ge.reg(kTexSize0) & 0x0F0Fu);
    f.max_seen_v = max_seen_v;
    f.clut_format_word = (kClutFormat << 24u) | (ge.reg(kClutFormat) & 0xFFFFFFu);
    f.clut = ge.clut_bytes();
    f.clut_last_bytes = ge.clut_last_bytes();
    f.clut_max_bytes = ge.clut_max_bytes();
    return f;
}

Replacer::Replacer(const std::string &pack_folder, const std::string &game_id, const std::string &builtin_folder, const std::vector<std::string> &other_folders) {
    log_ = std::getenv("MHF_TEXTURE_LOG") != nullptr || std::getenv("MHF_TEXTURE_DEBUG") != nullptr; // the latter: PR #39's name
#if defined(MHF_GLES)
    budget_ = std::size_t(384) << 20; // a phone's graphics card has no memory of its own
#endif
    if (const char *mb = std::getenv("MHF_TEXTURE_PACK_MEMORY")) budget_ = std::size_t(std::max(64L, std::atol(mb))) << 20;
    std::string folder = pack_folder;
    if (folder.empty()) {
        if (const char *env = std::getenv("MHF_TEXTURE_PACK")) folder = env;
    }
    if (const char *dump = std::getenv("MHF_TEXTURE_DUMP")) {
        dump_folder_ = from_utf8(dump);
        std::error_code ec;
        std::filesystem::create_directories(dump_folder_, ec);
    }
    game_id_ = game_id;
    packs_.resize(std::min(kMostPacks, 1 + other_folders.size()));
    bool later = false;
    for (std::size_t n = 0; n < packs_.size(); ++n) {
        const std::string &from = n == 0 ? folder : other_folders[n - 1];
        if (const Making *m = making(n); m != nullptr && m->state != Making::State::done) packs_[n].made_later = from, later = later || !from.empty();
        else packs_[n].pack = open_pack(from, game_id);
    }
    if (!builtin_folder.empty()) {
        std::error_code ec;
        const std::filesystem::path builtin = from_utf8(builtin_folder);
        std::string error;
        if (std::filesystem::exists(builtin / "textures.ini", ec)) builtin_ = Pack::open(builtin, {}, error);
        if (builtin_) std::fprintf(stderr, "[textures] built-in textures: %zu from %s\n", builtin_->size(), utf8(builtin).c_str());
    }
    if (first_there() != nullptr || builtin_ || later) {
        const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
        loader_ = std::make_unique<Loader>(std::clamp(cores / 3u, 1u, 3u), std::min(std::size_t(512) << 20, budget_ / 2u));
    }
    // Dumps take their keys from the pack's options when there is a pack (so edited images fit in it), else from a
    // new pack's: the quick hash, as PPSSPP writes them.
    if (!dump_folder_.empty() && first_there() == nullptr) {
        std::error_code ec;
        const std::filesystem::path ini = dump_folder_ / "textures.ini";
        if (!std::filesystem::exists(ini, ec)) {
            std::ofstream(ini, std::ios::binary) << "# Textures dumped by MHForever (MHF_TEXTURE_DUMP). Edit the images: their names are\n"
                                                    "# their keys, so the folder is a texture pack as it is.\n"
                                                    "[options]\nversion = 1\nhash = quick\n\n[hashes]\n";
        }
        dump_keys_ = Pack::keys_only();
    }
}

void Replacer::open_when_made() {
    for (std::size_t n = 0; n < packs_.size(); ++n) {
        Place &p = packs_[n];
        if (p.made_later.empty() || making(n)->state.load(std::memory_order_acquire) != Making::State::done) continue;
        p.pack = open_pack(p.made_later, game_id_);
        p.made_later.clear();
    }
}

const Pack *Replacer::first_there() const noexcept {
    for (const Place &p : packs_) {
        if (p.pack) return p.pack.get();
    }
    return nullptr;
}

void Replacer::look_up(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, std::uint16_t max_seen_v, bool pack_on, Replacement &out) {
    out.image.clear();
    out.files.clear();
    out.filter = 0;
    out.uv_scale[0] = out.uv_scale[1] = 1.0f;
    Key key;
    std::uint32_t covered_w = info.width, covered_h = info.height;
    const auto memory = [&ge](std::uint32_t address, std::uint32_t size) { return ge.guest_bytes(address, size); };
    const Pack *from = nullptr;
    Match m;
    const Pack *chosen = pack_on ? pack() : nullptr;
    if (chosen != nullptr) {
        m = chosen->match(texture_facts(ge, info, max_seen_v), memory, key);
        if (m.covered_width != 0) {
            covered_w = m.covered_width;
            covered_h = m.covered_height;
        }
        from = chosen;
    }
    // The textures MHForever ships, for one the player's pack leaves to the game. Their images are named apart from
    // the pack's, which may use the same file names.
    if ((m.entry == nullptr || m.entry->keeps_original()) && builtin_) {
        Key builtin_key;
        std::uint32_t builtin_w = info.width, builtin_h = info.height;
        if (builtin_->key_of(texture_facts(ge, info, max_seen_v), memory, builtin_key, builtin_w, builtin_h)) {
            if (const Match b = builtin_->find(builtin_key); b.entry != nullptr && !b.entry->keeps_original()) {
                m = b;
                key = builtin_key;
                covered_w = builtin_w;
                covered_h = builtin_h;
                from = builtin_.get();
            }
        }
    }
    if (log_ && from != nullptr) {
        std::fprintf(stderr, "[textures] %s %ux%u format %u: %s\n", format_key(key).c_str(), info.width, info.height,
                     info.format, m.entry == nullptr ? "not in the pack" : m.entry->keeps_original() ? "kept" : m.entry->image().c_str());
    }
    if (m.entry == nullptr || m.entry->keeps_original()) {
        ++missed_;
        return;
    }
    out.filter = m.filter == Filter::Nearest ? 1 : m.filter == Filter::Linear ? 2 : 0;
    // A [hashranges] image covers only part of the texture: coordinates reach past it in the same proportion.
    out.uv_scale[0] = static_cast<float>(info.width) / static_cast<float>(std::max(1u, covered_w));
    out.uv_scale[1] = static_cast<float>(info.height) / static_cast<float>(std::max(1u, covered_h));
    out.image = std::string(from == builtin_.get() ? kBuiltinImage : used_ != 0 ? kOtherImage + std::to_string(used_) + ":" : "") + m.entry->image_id();
    for (const auto &[level, name] : m.entry->levels) out.files.push_back(from->path_of(name));
}

void Replacer::dump(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, const std::uint32_t *pixels) {
    if (dump_folder_.empty()) return;
    const Pack *there = first_there(), *keys = there != nullptr ? there : dump_keys_.get();
    if (keys == nullptr) return;
    Key key;
    std::uint32_t covered_w = 0, covered_h = 0;
    const auto memory = [&ge](std::uint32_t address, std::uint32_t size) { return ge.guest_bytes(address, size); };
    if (!keys->key_of(texture_facts(ge, info, 0), memory, key, covered_w, covered_h)) return;
    const std::string name = format_key(key);
    if (!dumped_.insert(name).second) return;
    std::error_code ec;
    const std::filesystem::path file = dump_folder_ / (name + ".png");
    if (std::filesystem::exists(file, ec)) return; // an image already edited is never written over
    write_png(file, info.width, info.height, pixels);
}

void Replacer::log_counters(std::uint64_t frame, std::uint64_t uploaded, std::size_t on_gpu, std::uint64_t reused, std::size_t bytes) {
    if (!log_ || !loader_ || frame < logged_at_ + 300) return;
    logged_at_ = frame;
    const auto c = loader_->counters();
    std::fprintf(stderr, "[textures] %llu images on the GPU (%zu now, %llu reused), %llu not in the pack; %llu images decoded (%.1f ms each), %llu failed; %zu MB on the GPU\n",
                 static_cast<unsigned long long>(uploaded), on_gpu, static_cast<unsigned long long>(reused),
                 static_cast<unsigned long long>(missed_),
                 static_cast<unsigned long long>(c.decoded), c.decoded + c.failed != 0 ? c.decode_us / 1000.0 / double(c.decoded + c.failed) : 0.0,
                 static_cast<unsigned long long>(c.failed), bytes >> 20);
}

} // namespace mhf::psp::textures
