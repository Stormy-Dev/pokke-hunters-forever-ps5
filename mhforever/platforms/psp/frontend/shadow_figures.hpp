#pragma once

// Which characters get a small fine map of their shadow each (shadow_planner.cpp). The big map holds the whole surroundings,
// 32000 units across: 4 to 16 of them a texel, against 1.6 on the player's own map, and it is drawn 30 times a second. The
// villager or the cat next to the hunter had a shadow of blocks. The sun's rays are parallel, so a shadow never leaves the
// column under what casts it, and a field just around a character holds all of its shadow, however long.
//
// All small maps lie in one image, the atlas: the player's field, one large one (a monster) and eight small ones; a second monster
// has a large one in the place of the last four small ones. Those that are biggest in the picture get them, and keep them until another is clearly bigger, so that a shadow does not go to and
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
inline constexpr int kLargeFields = 2, kSmallFields = 8;
inline constexpr int kFields = 1 + kLargeFields + kSmallFields; // 0: the player's; then the large; then the small
inline constexpr int kFirstSmall = 1 + kLargeFields;
inline constexpr int kSmallBeside = 4;             // so many small ones next to two large ones
inline constexpr int kMostFigures = kSmallFields + 1; // in use at once, the player's not counted (the shader's arrays)
inline constexpr float kSmallHalf = 400.0f; // half a small field's side, in units of the world: 1.56 a texel, as the player's

struct FieldRect {
    int x{}, y{}, size{};
};
[[nodiscard]] constexpr FieldRect field_rect(int field) {
    if (field < kFirstSmall) return {1024 * (field % 2), 1024 * (field / 2), 1024};
    const int i = field - kFirstSmall; // four in the last quarter of the atlas, then four in the second large one's
    return {1024 * (1 - i / 4) + 512 * (i % 2), 1024 + 512 * (i % 4 / 2), 512};
}
// Whether two fields may not be in use at once.
[[nodiscard]] constexpr bool overlap(int a, int b) {
    const FieldRect x = field_rect(a), y = field_rect(b);
    return x.x < y.x + y.size && y.x < x.x + x.size && x.y < y.y + y.size && y.y < x.y + x.size;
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

// Tests: how often a monster's shadow goes to another map, or to a field of another size, flip by flip. Each change can be seen (its
// edge gets sharper or softer); several within half a second are a flicker. Not in the picture for a while is no change.
class ShadowChanges {
public:
    enum Where : int { kNone, kHunters, kField, kBig }; // which map has it (kNone: seen for the first time)
    struct Place {
        Where where = kNone;
        float half{}; // of its field
        bool operator==(const Place &) const = default;
    };
    static constexpr std::uint64_t kSoon = 15;     // flips: half a second
    static constexpr std::uint64_t kForgets = 60;  // flips out of the picture
    static constexpr float kMonster = 450.0f;      // once as big as this it is one, in whatever pose (people are smaller)
    // One figure in one flip. True: its shadow is not where it was, in `was`; `soon`: how many changes it had within kSoon.
    bool flip(std::uint64_t flip, std::uint32_t id, float size, Place now, Place &was, int &soon) {
        std::erase_if(seen_, [&](const Seen &s) { return flip - s.last > kForgets; });
        auto at = std::find_if(seen_.begin(), seen_.end(), [&](const Seen &s) { return s.id == id; });
        if (at == seen_.end()) {
            if (size < kMonster) return false;
            at = seen_.insert(seen_.end(), Seen{id, now, flip, {}});
            return false;
        }
        at->last = flip;
        was = std::exchange(at->place, now);
        if (was == now) return false;
        std::erase_if(at->changes, [&](std::uint64_t c) { return flip - c > kSoon; });
        at->changes.push_back(flip);
        soon = static_cast<int>(at->changes.size());
        return true;
    }

private:
    struct Seen {
        std::uint32_t id{};
        Place place{};
        std::uint64_t last{};
        std::vector<std::uint64_t> changes;
    };
    std::vector<Seen> seen_;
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
        for (const float half : {kSmallHalf, 2.0f * kSmallHalf, 4.0f * kSmallHalf, 6.0f * kSmallHalf, 8.0f * kSmallHalf}) {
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
        const auto monsters = std::count_if(order_.begin(), order_.end(), [](const Wanted &w) { return w.half > kSmallHalf; });
        if (large > 1 && monsters > 1) small = std::min(small, kSmallBeside);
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
            // Grown out of its large field: that one takes in more from now on. By way of the big map it went to and fro with a monster's
            // wings, and the in-between pictures mix that map's last two.
            if (!off && w != order_.end() && t.half > kSmallHalf && w->half > t.half) {
                t.half = w->half;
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
            if (std::none_of(tracks_.begin(), tracks_.end(), [&](const Track &t) { return t.field >= 0 && overlap(t.field, field); })) return field;
        }
        // One kept for characters that are not in the picture.
        for (int field = first; field < first + count; ++field) {
            const auto in_it = [&](const Track &t) { return t.field >= 0 && overlap(t.field, field); };
            if (std::any_of(tracks_.begin(), tracks_.end(), [&](const Track &t) { return in_it(t) && t.figure >= 0; })) continue;
            for (Track &t : tracks_) {
                if (in_it(t)) t.field = -1;
            }
            return field;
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
