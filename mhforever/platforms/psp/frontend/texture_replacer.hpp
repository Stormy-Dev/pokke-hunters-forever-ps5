// What replaces the game's textures while it is drawn, for both GPU renderers (gl_backend.cpp, vk_backend.cpp): the
// player's texture pack, the textures MHForever ships (the HD text, LiveSettings::builtin_textures_folder), the loader
// that decodes their images, and texture dumps for pack makers (MHF_TEXTURE_DUMP). Nothing here touches the GPU: a
// renderer asks for the image of the current texture, takes it from the loader once it is decoded and keeps it on the
// GPU in its own way (texture_pack.hpp has the packs, texture_images.hpp the images).

#pragma once

#include "texture_images.hpp"
#include "texture_pack.hpp"

#include "ge.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace mhf::psp::textures {

// The name the built-in textures' images go by among the pack images (a pack may use the same file names).
inline constexpr const char *kBuiltinImage = "builtin:";
// And those of the player's packs after the first: "other1:", "other2:" and so on.
inline constexpr const char *kOtherImage = "other";

// The facts of the current texture a pack's key is made of (`max_seen_v`: the lowest row drawn in through mode).
TextureFacts texture_facts(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, std::uint16_t max_seen_v);

// The image to draw instead of a texture: its name among the decoded images (empty: none, the game's own is drawn)
// and its files, level 0 first; the pack's [filtering] for it (0 the game's, 1 nearest, 2 linear); and how far the
// texture's coordinates reach past it (a [hashranges] image covers only part of the texture).
struct Replacement {
    std::string image;
    std::vector<std::filesystem::path> files;
    std::uint8_t filter = 0;
    float uv_scale[2]{1.0f, 1.0f};
};

class Replacer {
public:
    // Opens the player's pack in `pack_folder` (empty: MHF_TEXTURE_PACK, or none) for the release `game_id`, the
    // built-in textures in `builtin_folder` (empty: none), and starts the loader when there is either. Logs what it found.
    // MHF_TEXTURE_LOG=1 logs every texture's key, MHF_TEXTURE_PACK_MEMORY=<MB> sets budget(), MHF_TEXTURE_DUMP=<folder>
    // writes the game's textures there.
    // `other_folders`: more packs to choose from.
    Replacer(const std::string &pack_folder, const std::string &game_id, const std::string &builtin_folder, const std::vector<std::string> &other_folders = {});

    // The player's pack that is used: the first, or another after use().
    // Each may still be made while the game runs (texture_making.hpp): opened once it is there.
    void open_when_made();
    [[nodiscard]] const Pack *pack() const noexcept { return packs_[used_].pack.get(); }
    // Whether the pack changed: then the renderer drops what it made of the old one. A pack that is not there is not chosen.
    bool use(int pack) noexcept {
        const auto n = static_cast<std::size_t>(pack);
        if (n == used_ || n >= packs_.size() || packs_[n].pack == nullptr) return false;
        used_ = n;
        return true;
    }
    [[nodiscard]] const Pack *builtin() const noexcept { return builtin_.get(); }
    // Decodes the images; nullptr when there is neither a pack nor built-in textures.
    [[nodiscard]] Loader *loader() const noexcept { return loader_.get(); }
    [[nodiscard]] bool log() const noexcept { return log_; }
    [[nodiscard]] bool dumping() const noexcept { return !dump_folder_.empty(); }
    // The bytes of pack images a renderer keeps on the GPU before it lets the least recently drawn go.
    [[nodiscard]] std::size_t budget() const noexcept { return budget_; }

    // The image for the current texture. `pack_on`: the player's pack is drawn (the menu can turn it off); the built-in
    // textures are looked in for those it leaves to the game. `out.image` stays empty when nothing replaces it.
    void look_up(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, std::uint16_t max_seen_v, bool pack_on, Replacement &out);
    // The game's texture as a PNG named by its key, once (MHF_TEXTURE_DUMP): with a textures.ini next to them the folder
    // is a pack (named images are found without being listed), so editing an image replaces the texture.
    void dump(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, const std::uint32_t *pixels);

    // MHF_TEXTURE_LOG: what the renderer did with the images (every 300 flips): images it put on the GPU, has there
    // now and drew again without an upload, and their size.
    void log_counters(std::uint64_t frame, std::uint64_t uploaded, std::size_t on_gpu, std::uint64_t reused, std::size_t bytes);

private:
    struct Place {
        std::unique_ptr<Pack> pack; // when one was given and could be opened
        std::string made_later;     // its file while it is not there yet; else empty
    };
    [[nodiscard]] const Pack *first_there() const noexcept;
    std::vector<Place> packs_; // the player's texture packs, at least one place
    std::size_t used_ = 0;
    std::string game_id_;
    std::unique_ptr<Pack> builtin_; // the textures MHForever ships
    std::unique_ptr<Loader> loader_;
    std::size_t budget_ = std::size_t(1024) << 20;
    bool log_ = false;
    std::uint64_t logged_at_ = 0, missed_ = 0;
    std::filesystem::path dump_folder_;
    std::unique_ptr<Pack> dump_keys_;
    std::set<std::string> dumped_;
};

} // namespace mhf::psp::textures
