#pragma once

// Which characters get a small fine map of their shadow each (shadow_planner.cpp). The big map holds the whole surroundings,
// 32000 units across: 4 to 16 of them a texel, against 1.6 on the player's own map, and it is drawn 30 times a second. The
// villager or the cat next to the hunter had a shadow of blocks. The sun's rays are parallel, so a shadow never leaves the
// column under what casts it, and a field just around a character holds all of its shadow, however long.
//
// All small maps lie in one image, the atlas: the player's field, one large one (a monster) and eight small ones. Those that are
// biggest in the picture get them, and keep them until another is clearly bigger, so that a shadow does not go to and
// fro. One that comes out of the big map starts as soft as it was there and sharpens in a third of a second, and softens before
// it goes back. In the flip it goes back it is in both (the darker wins, so it is not twice as dark): the in-between
// pictures mix that flip's big map with the one before, which does not hold it yet.
//
// Pure: no renderer.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace mhf::psp::shadow {

inline constexpr int kAtlasSize = 2048;                 // texels each way
inline constexpr int kLargeFields = 1, kSmallFields = 8;
inline constexpr int kFields = 1 + kLargeFields + kSmallFields; // 0: the player's; then the large; then the small
inline constexpr int kFirstSmall = 1 + kLargeFields;
inline constexpr float kSmallHalf = 400.0f; // half a small field's side, in units of the world: 1.56 a texel, as the player's

struct FieldRect {
    int x{}, y{}, size{};
};
[[nodiscard]] constexpr FieldRect field_rect(int field) {
    if (field < kFirstSmall) return {1024 * field, 0, 1024};
    const int i = field - kFirstSmall;
    return {512 * (i % 4), 1024 + 512 * (i / 4), 512};
}

// A character in the picture.
struct Figure {
    std::uint64_t key{};  // its model (its texture): the same from flip to flip
    float centre[3]{};    // in eye space
    float size{};         // its longest side
    float radius{};       // how far it reaches from its centre across the sun's rays
    bool player{};        // it has the player's own map
    // What FigureFields::update says:
    std::uint32_t id{};   // the same as long as it is seen
    int field{-1};        // the field it is drawn in (-1: none, it is in the big map)
    bool both{};          // and in the big map too
    float half{};         // half the field's side
    float soft{};         // 0 as sharp as the field is, 1 as soft as the big map
};

// Which skinned object of a picture is the player's hunter: the most detailed of the people in it (monsters are bigger; villagers,
// even close to the camera, have about half its triangles). With a long weapon swung the hunter is bigger than a person: known by
// its triangles then, or the monster next to it was taken for it, and a piece of that one's shadow came and went.
class HunterFinder {
public:
    static constexpr float kPerson = 300.0f, kArmed = 600.0f; // as big as people are, and as the hunter gets
    struct Object {
        std::uint32_t triangles{};
        float size{};
    };
    // Which of them it is; -1: none.
    int find(std::span<const Object> objects) {
        int found = -1;
        for (std::size_t i = 0; i < objects.size(); ++i) {
            const Object &o = objects[i];
            if (o.size > kPerson && (o.size > kArmed || o.triangles != triangles_)) continue;
            if (o.triangles != 0 && (found < 0 || o.triangles > objects[static_cast<std::size_t>(found)].triangles)) found = static_cast<int>(i);
        }
        if (found >= 0) triangles_ = objects[static_cast<std::size_t>(found)].triangles;
        return found;
    }

private:
    std::uint32_t triangles_{}; // the last one's
};

// Tests: how often the map that holds the biggest character's shadow changes, flip by flip. Each change can cost it its shadow for a
// picture or two; several within half a second are a flicker one sees.
class ShadowChanges {
public:
    enum Where : int { kNone, kHunters, kField, kBig }; // not in the picture; which map has it
    static constexpr std::uint64_t kSoon = 15;          // flips: half a second
    // One flip: where the shadow of the figure looked at is. True: it changed, `soon` how many changes there were within kSoon.
    bool flip(std::uint64_t flip, Where now, int &soon) {
        if (std::exchange(where_, now) == now) return false;
        std::erase_if(changes_, [&](std::uint64_t at) { return flip - at > kSoon; });
        changes_.push_back(flip);
        soon = static_cast<int>(changes_.size());
        return true;
    }
    [[nodiscard]] Where where() const { return where_; }

private:
    Where where_ = kNone;
    std::vector<std::uint64_t> changes_;
};

class FigureFields {
public:
    static constexpr float kKeeps = 1.3f;        // one with a field counts as so much bigger
    static constexpr float kLeast = 0.02f;       // size over distance: smaller ones stay in the big map
    static constexpr float kStep = 0.1f;         // of the way between soft and sharp, a flip
    static constexpr int kUnseen = 15;           // flips a character is remembered while it is not drawn
    static constexpr float kFollows = 1000.0f;   // how far one may get in eye space from flip to flip (the camera turns)

    // One flip. `small`, `large`: how many fields of each kind may be used.
    void update(std::span<Figure> figures, int small, int large) {
        small = std::clamp(small, 0, kSmallFields);
        large = std::clamp(large, 0, kLargeFields);
        // Those that went back to the big map in the last flip are in it alone now.
        for (Track &t : tracks_) {
            if (std::exchange(t.leaving, false)) t.field = -1;
        }
        follow(figures);
        choose(figures, small, large);
        for (Track &t : tracks_) {
            if (t.figure < 0) continue;
            Figure &f = figures[static_cast<std::size_t>(t.figure)];
            f.id = t.id;
            f.field = t.field;
            f.both = t.leaving;
            f.half = t.field >= 0 ? t.half : 0.0f;
            f.soft = t.soft;
            if (t.field < 0) t.soft = f.player ? 0.0f : 1.0f; // where it is now, should it get a field next
        }
    }
    void clear() { tracks_.clear(); }

private:
    struct Track {
        std::uint32_t id{};
        std::uint64_t key{};
        float centre[3]{};
        int field{-1};
        float half{}, soft{};
        int unseen{};
        bool leaving{};
        int figure{-1}; // this flip's
    };

    static float apart(const Track &t, const Figure &f) {
        const float x = t.centre[0] - f.centre[0], y = t.centre[1] - f.centre[1], z = t.centre[2] - f.centre[2];
        return x * x + y * y + z * z;
    }
    static float score(const Figure &f) {
        const float away = std::sqrt(f.centre[0] * f.centre[0] + f.centre[1] * f.centre[1] + f.centre[2] * f.centre[2]);
        return f.size / std::max(away, 1.0f);
    }

    // Each figure's track: the nearest of its model, the closest pairs first.
    void follow(std::span<Figure> figures) {
        for (Track &t : tracks_) t.figure = -1;
        pairs_.clear();
        for (std::size_t t = 0; t < tracks_.size(); ++t) {
            for (std::size_t f = 0; f < figures.size(); ++f) {
                if (tracks_[t].key != figures[f].key) continue;
                const float d2 = apart(tracks_[t], figures[f]);
                if (d2 < kFollows * kFollows) pairs_.emplace_back(d2, t, f);
            }
        }
        std::sort(pairs_.begin(), pairs_.end());
        taken_.assign(figures.size(), 0);
        for (const auto &[d2, t, f] : pairs_) {
            if (tracks_[t].figure >= 0 || taken_[f] != 0) continue;
            tracks_[t].figure = static_cast<int>(f);
            taken_[f] = 1;
        }
        for (Track &t : tracks_) t.unseen = t.figure >= 0 ? 0 : t.unseen + 1;
        std::erase_if(tracks_, [](const Track &t) { return t.unseen > kUnseen; });
        for (std::size_t f = 0; f < figures.size(); ++f) {
            if (taken_[f] != 0) continue;
            Track &t = tracks_.emplace_back();
            t.id = ++last_id_;
            t.key = figures[f].key;
            t.figure = static_cast<int>(f);
        }
        for (Track &t : tracks_) {
            if (t.figure >= 0) std::copy_n(figures[static_cast<std::size_t>(t.figure)].centre, 3, t.centre);
        }
    }

    // The half side of the field a figure fits in, with room for its movement; 0: none. One that has a field stays in it a little longer.
    static float wanted_half(const Track &t, const Figure &f) {
        if (t.field >= 0 && f.radius <= 0.9f * t.half) return t.half;
        for (const float half : {kSmallHalf, 2.0f * kSmallHalf, 4.0f * kSmallHalf}) {
            if (f.radius <= 0.75f * half) return half;
        }
        return 0.0f;
    }

    void choose(std::span<const Figure> figures, int small, int large) {
        order_.clear();
        for (std::size_t i = 0; i < tracks_.size(); ++i) {
            Track &t = tracks_[i];
            if (t.figure < 0) continue;
            const Figure &f = figures[static_cast<std::size_t>(t.figure)];
            if (f.player) t.field = -1; // the player's map has it from this flip on
            if (f.player) continue;
            const float half = wanted_half(t, f), s = score(f) * (t.field >= 0 ? kKeeps : 1.0f);
            if (half > 0.0f && s >= kLeast) order_.push_back({s, i, half});
        }
        std::sort(order_.begin(), order_.end(), [](const Wanted &a, const Wanted &b) { return a.score != b.score ? a.score > b.score : a.track < b.track; });
        int left[2] = {small, large};
        std::erase_if(order_, [&](const Wanted &w) { return left[w.half > kSmallHalf ? 1 : 0]-- <= 0; });
        // Those with a field: sharper while they are to keep it, else softer, and back to the big map once as soft as that.
        for (std::size_t i = 0; i < tracks_.size(); ++i) {
            Track &t = tracks_[i];
            if (t.figure < 0 || t.field < 0) continue;
            const auto w = std::find_if(order_.begin(), order_.end(), [&](const Wanted &x) { return x.track == i; });
            const bool off = t.field >= kFirstSmall ? t.field - kFirstSmall >= small : t.field - 1 >= large; // there are fewer fields now
            if (!off && w != order_.end() && w->half == t.half) {
                t.soft = std::max(0.0f, t.soft - kStep);
                continue;
            }
            const bool fits = figures[static_cast<std::size_t>(t.figure)].radius <= 0.9f * t.half;
            t.soft = std::min(1.0f, t.soft + kStep);
            if (off || !fits || t.soft >= 1.0f) t.leaving = true;
        }
        for (const Wanted &w : order_) {
            Track &t = tracks_[w.track];
            if (t.field >= 0) continue;
            const bool big = w.half > kSmallHalf;
            const int field = free_field(big ? 1 : kFirstSmall, big ? large : small);
            if (field < 0) continue; // the one that has it is on its way out
            t.field = field;
            t.half = w.half;
        }
    }

    int free_field(int first, int count) {
        for (int field = first; field < first + count; ++field) {
            if (std::none_of(tracks_.begin(), tracks_.end(), [&](const Track &t) { return t.field == field; })) return field;
        }
        // One kept for a character that is not in the picture.
        for (Track &t : tracks_) {
            if (t.figure < 0 && t.field >= first && t.field < first + count) return std::exchange(t.field, -1);
        }
        return -1;
    }

    struct Wanted {
        float score{};
        std::size_t track{};
        float half{};
    };
    std::vector<Track> tracks_;
    std::vector<std::tuple<float, std::size_t, std::size_t>> pairs_;
    std::vector<std::uint8_t> taken_;
    std::vector<Wanted> order_;
    std::uint32_t last_id_{};
};

} // namespace mhf::psp::shadow
