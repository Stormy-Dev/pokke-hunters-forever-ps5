// The fires of the game (enhancement, LiveSettings::fire, Vulkan). Freedom Unite draws a fire as a small sheet of 16 pictures of
// flames on a board that turns to the camera, and its light as soft discs added over floor and walls, whose strength it rolls
// anew for every picture (64 to 127 of 255): neighbours up to twice as bright, 30 times a second. Here is what tells those
// draws from the rest (by what their textures show, so on every disc and in every place), which fire a draw belongs to, and
// the light led softly instead, for any moment between two flips too. The game's own state is only read: it rolls its
// numbers as ever, and nothing it works out changes.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace mhf::psp::fire {

enum class Kind : std::uint8_t {
    None,
    Light,   // a disc of light, its strength rolled
    Flames,  // the 4 x 4 pictures of a flame
    Candles, // two pictures of three candle flames, one over the other
};

// What is drawn: each level has those before it.
enum Level : int { kOriginal, kSoftLight, kFlames, kGlow };

// By the pictures themselves (ABGR8888 texels): the address they are at differs from place to place and from disc to disc.
[[nodiscard]] inline bool may_be_fire(std::uint32_t format, std::uint32_t width, std::uint32_t height) {
    return format == 4u && width == height && (width == 32u || width == 64u); // 16 colours
}

[[nodiscard]] inline std::uint64_t picture_hash(std::span<const std::uint32_t> texels) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const std::uint32_t t : texels) h = (h ^ t) * 0x100000001B3ull;
    return h;
}

// A made-up picture that a test, which has none of the game's, wants taken for one of them.
struct StandIn {
    std::uint64_t hash{};
    Kind kind{Kind::None};
};
inline StandIn stand_in;

[[nodiscard]] inline Kind kind_of(std::uint64_t hash) {
    switch (hash) {
    case 0xCA14026EC4BC2423ull: return Kind::Light;   // the halls, the house
    case 0x22979BE8BF51F831ull:                       // the halls
    case 0x0044A4522327F76Aull: return Kind::Flames;  // the house, the village
    case 0xC367730DACD3D32Aull: return Kind::Candles; // the house
    default: return hash == stand_in.hash ? stand_in.kind : Kind::None;
    }
}

// The game rolls (rand() & 63) + 64.
constexpr float kLeastRoll = 64.0f, kMostRoll = 127.0f, kMeanRoll = (kLeastRoll + kMostRoll) / 2.0f;
constexpr double kFlipsPerSecond = 30.0;

// A number of the fire's own, 0 to 1.
[[nodiscard]] inline float own(std::uint32_t seed, std::uint32_t which) {
    std::uint32_t h = seed * 0x9E3779B1u ^ (which + 1u) * 0x85EBCA77u;
    h = (h ^ h >> 15u) * 0x2C1B3C6Du;
    h = (h ^ h >> 12u) * 0x297A2D39u;
    return static_cast<float>((h ^ h >> 15u) >> 8u) / 16777216.0f;
}

// How bright the fire is at a moment of its time, as a share of its mean: a slow swell with a light flutter over it, between
// 1 - kSway and 1 + kSway. No two fires swell alike, and the parts of one never meet again as they were.
constexpr float kSway = 0.15f;
[[nodiscard]] inline float brightness(std::uint32_t seed, double seconds) {
    constexpr float kPart[5][2] = {{0.67f, 0.36f}, {1.61f, 0.27f}, {2.93f, 0.19f}, {5.2f, 0.12f}, {7.7f, 0.06f}}; // Hz, share
    double sum = 0.0;
    for (std::uint32_t i = 0; i < 5; ++i) {
        const double hz = kPart[i][0] * (0.88 + 0.24 * own(seed, 2 * i));
        sum += kPart[i][1] * std::sin(6.283185307179586 * (hz * seconds + own(seed, 2 * i + 1)));
    }
    return 1.0f + kSway * static_cast<float>(sum);
}

// The strength in place of the rolled one, as a vertex's alpha.
[[nodiscard]] inline std::uint8_t strength(std::uint32_t seed, double seconds) {
    return static_cast<std::uint8_t>(kMeanRoll * brightness(seed, seconds) + 0.5f);
}

// How strong the first of the two pictures of the candles is, the second has the rest of kBothCandles: the game shows them in
// turn, two flips each. Each is always there a little, as one alone is hardly to be seen.
constexpr float kBothCandles = 1.5f;
[[nodiscard]] inline float first_candle(std::uint32_t seed, double seconds) {
    return kBothCandles * std::clamp(0.5f + 0.6f * (brightness(seed + 0x5000u, seconds * 1.3) - 1.0f) / kSway, 0.15f, 0.85f);
}

// What a draw shows of its fire.
struct Shown {
    Kind kind{Kind::None};
    std::uint8_t level{};
    bool moved{};          // the fire went on since the flip before
    std::uint32_t seed{};  // the fire's own rhythm
    std::uint64_t flip{};  // of the fires' time
    float cell[2]{};       // where in its texture the picture shown begins (Flames, Candles)
    // Its time at a moment between the flip before (0) and this one (1).
    [[nodiscard]] double seconds(float t = 1.0f) const {
        return (static_cast<double>(flip) - (moved ? 1.0 - static_cast<double>(t) : 0.0)) / kFlipsPerSecond;
    }
};

// The fires on the screen, from flip to flip. The camera is inside the game's world matrices, so a fire is known by where it is
// from the eye: near where one was in the flip before. Their time goes on while the game changes them, and stands still when it does.
class Fires {
public:
    // A draw of a fire: where it is from the eye, and what the game changes of it from flip to flip (the rolled strength, or
    // which picture). `flip` counts the game's flips.
    Shown note(Kind kind, const std::array<float, 3> &eye, std::uint32_t value, std::uint64_t flip) {
        if (flip != flip_) {
            moved_ = still_ < kStillFlips;
            if (moved_) ++time_;
            ++still_;
            flip_ = flip;
            std::erase_if(fires_, [&](const Fire &f) { return f.flip + kForget < flip; });
        }
        Fire &f = find(eye);
        f.eye = eye;
        f.flip = flip;
        Last &last = f.last[static_cast<std::size_t>(kind) & 3u];
        if (last.flip != flip) {
            if (last.flip != 0 && last.value != value) {
                still_ = 0;
                last.held = 0;
            } else if (last.flip != 0 && still_ == 0) {
                ++last.held;
            }
            last.flip = flip;
            last.value = value;
        }
        Shown s;
        // A light that holds its strength while other fires go on, or is outside of what is rolled, is not a fire's.
        const bool rolled = kind != Kind::Light || (last.held < kHeld && value >= static_cast<std::uint32_t>(kLeastRoll) && value <= static_cast<std::uint32_t>(kMostRoll));
        s.kind = rolled ? kind : Kind::None;
        s.moved = moved_;
        s.seed = f.seed;
        s.flip = time_;
        return s;
    }

    [[nodiscard]] std::size_t count() const { return fires_.size(); }

private:
    static constexpr std::uint64_t kForget = 30; // flips
    static constexpr int kStillFlips = 5;        // the candles change every second flip, a rolled strength now and then to itself
    static constexpr int kHeld = 6;
    struct Last {
        std::uint64_t flip{};
        std::uint32_t value{};
        int held{};
    };
    struct Fire {
        std::array<float, 3> eye{};
        std::uint64_t flip{};
        std::uint32_t seed{};
        std::array<Last, 4> last{};
    };

    Fire &find(const std::array<float, 3> &eye) {
        const auto apart = [&](const Fire &f) {
            return std::hypot(f.eye[0] - eye[0], f.eye[1] - eye[1], f.eye[2] - eye[2]);
        };
        // This flip's own, drawn in several pieces; else the nearest that this flip has not drawn yet, as far as the camera can
        // have moved it.
        Fire *best = nullptr;
        float least = 100.0f + 0.25f * std::hypot(eye[0], eye[1], eye[2]);
        for (Fire &f : fires_) {
            const float d = apart(f);
            if (f.flip == flip_) {
                if (d < 1.0f) return f;
            } else if (d < least) {
                least = d;
                best = &f;
            }
        }
        if (best != nullptr) return *best;
        fires_.push_back({});
        fires_.back().seed = ++seeds_;
        return fires_.back();
    }

    std::vector<Fire> fires_;
    std::uint64_t flip_{~0ull}, time_{};
    std::uint32_t seeds_{};
    int still_{};
    bool moved_{};
};

// A flame drawn anew: the sheet the game drew its picture on, larger.

// A corner on the screen (x, y in PSP pixels, z 0..65535, 1/w) and where on the picture it is: 0..1, y up.
struct Corner {
    float x{}, y{}, z{}, inv_w{1.0f};
    float across{}, up{};
};

// The plane through three corners that are not in a line: any other point of it. Worked out before the division by w, where a flat
// thing is flat for the numbers too.
struct Sheet {
    double origin[4]{}, across[4]{}, up[4]{};

    static bool through(const Corner &a, const Corner &b, const Corner &c, Sheet &out) {
        const auto at = [](const Corner &p, double (&v)[4]) {
            const double w = 1.0 / static_cast<double>(p.inv_w);
            v[0] = p.x * w, v[1] = p.y * w, v[2] = p.z * w, v[3] = w;
        };
        double pa[4], pb[4], pc[4];
        at(a, pa), at(b, pb), at(c, pc);
        const double u1 = static_cast<double>(b.across - a.across), v1 = static_cast<double>(b.up - a.up);
        const double u2 = static_cast<double>(c.across - a.across), v2 = static_cast<double>(c.up - a.up), area = u1 * v2 - u2 * v1;
        if (std::fabs(area) < 0.02) return false;
        for (int k = 0; k < 4; ++k) {
            const double d1 = pb[k] - pa[k], d2 = pc[k] - pa[k];
            out.across[k] = (d1 * v2 - d2 * v1) / area;
            out.up[k] = (d2 * u1 - d1 * u2) / area;
            out.origin[k] = pa[k] - out.across[k] * static_cast<double>(a.across) - out.up[k] * static_cast<double>(a.up);
        }
        return true;
    }

    // False behind the eye.
    [[nodiscard]] bool at(float u, float v, Corner &out) const {
        double p[4];
        for (int k = 0; k < 4; ++k) p[k] = origin[k] + across[k] * static_cast<double>(u) + up[k] * static_cast<double>(v);
        if (p[3] <= 1.0) return false;
        out = {static_cast<float>(p[0] / p[3]), static_cast<float>(p[1] / p[3]), static_cast<float>(p[2] / p[3]), static_cast<float>(1.0 / p[3]), u, v};
        return true;
    }
};

// How the game's eye space comes to the screen: projection elements 0, 5, 10, 11, 14 and 15, the viewport's scale (x, y, z) and its
// centre, less the screen offset.
struct View {
    std::array<float, 6> proj{};
    std::array<float, 3> scale{}, centre{};

    [[nodiscard]] std::array<float, 3> eye(const Corner &c) const {
        const float w = 1.0f / c.inv_w;
        return {(c.x - centre[0]) * w / (scale[0] * proj[0]), (c.y - centre[1]) * w / (scale[1] * proj[1]), (w - proj[5]) / proj[3]};
    }

    // Seen from well above (or below), a flame's upright sheet shows as a low strip that the wood and the ground around it cut
    // straight off. There it leans on its foot towards the eye, as far as it takes to be seen whole, by and by: from up to
    // kUpright (the sine of how far the eye looks down on it) it stays as the game has it. How much of that it does, 0 to 1.
    static constexpr float kUpright = 0.35f, kLeant = 0.6f;
    float lean(Sheet &sheet) const {
        Corner foot, top, middle;
        if (!sheet.at(0.5f, 0.0f, foot) || !sheet.at(0.5f, 1.0f, top) || !sheet.at(0.5f, 0.36f, middle)) return 0.0f;
        const auto a = eye(foot), b = eye(top), m = eye(middle);
        const std::array<float, 3> up{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const float height = std::hypot(up[0], up[1], up[2]), far = std::hypot(m[0], m[1], m[2]);
        if (height < 1e-3f || far < 1e-3f) return 0.0f;
        const float along = (up[0] * m[0] + up[1] * m[1] + up[2] * m[2]) / (height * far); // the sine
        const float t = std::clamp((std::fabs(along) - kUpright) / (kLeant - kUpright), 0.0f, 1.0f), part = t * t * (3.0f - 2.0f * t);
        if (part <= 0.0f) return 0.0f;
        std::array<float, 3> leant{};
        for (std::size_t k = 0; k < 3; ++k) leant[k] = up[k] / height - part * along * m[k] / far;
        const float size = std::hypot(leant[0], leant[1], leant[2]);
        if (size < 1e-3f) return 0.0f; // from right above
        for (std::size_t k = 0; k < 3; ++k) leant[k] = leant[k] / size * height - up[k];
        // The difference as the screen has it, before the division by w.
        const float w = proj[3] * leant[2];
        sheet.up[0] += static_cast<double>(leant[0] * proj[0] * scale[0] + centre[0] * w);
        sheet.up[1] += static_cast<double>(leant[1] * proj[1] * scale[1] + centre[1] * w);
        sheet.up[2] += static_cast<double>(leant[2] * proj[2] * scale[2] + centre[2] * w);
        sheet.up[3] += static_cast<double>(w);
        return part;
    }
};

} // namespace mhf::psp::fire
