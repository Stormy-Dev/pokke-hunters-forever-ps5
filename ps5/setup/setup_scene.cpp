// SPDX-License-Identifier: GPL-3.0-or-later
#include "setup_scene.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace mhf::ps5::setup_scene {

float hash(int x, int y) {
    auto h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFFFu) / 16777215.0f;
}

float noise(float x, float y) {
    const float fx = std::floor(x), fy = std::floor(y);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
    float u = x - fx, v = y - fy;
    u = u * u * (3.0f - 2.0f * u);
    v = v * v * (3.0f - 2.0f * v);
    return mix(mix(hash(ix, iy), hash(ix + 1, iy), u), mix(hash(ix, iy + 1), hash(ix + 1, iy + 1), u), v);
}

namespace {

Color times(Color c, float f) { return {c.r * f, c.g * f, c.b * f}; }
float smooth(float from, float to, float v) {
    const float t = std::clamp((v - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Several sizes of noise at once, 0..1.
float cloud(float x, float y, int octaves) {
    float sum = 0.0f, size = 0.5f, all = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum += noise(x, y) * size;
        all += size;
        size *= 0.5f;
        x = x * 2.03f + 17.1f;
        y = y * 2.03f + 9.7f;
    }
    return sum / all;
}

std::uint32_t pack(Color c) {
    const auto byte = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return byte(c.r) | byte(c.g) << 8 | byte(c.b) << 16 | 0xFF000000u;
}
Color unpack(std::uint32_t p) {
    return {static_cast<float>(p & 255u) / 255.0f, static_cast<float>(p >> 8 & 255u) / 255.0f, static_cast<float>(p >> 16 & 255u) / 255.0f};
}

// How far (x, y) is inside a box with round corners.
float inside(const Box &b, float corner, float x, float y) {
    const float qx = std::fabs(x - b.x - b.w / 2.0f) - b.w / 2.0f + corner, qy = std::fabs(y - b.y - b.h / 2.0f) - b.h / 2.0f + corner;
    return corner - std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) - std::min(std::max(qx, qy), 0.0f);
}

} // namespace

void paint_mountains(Pixels &out, const Place &place) {
    struct Ridge {
        float base, height, size;
        Color color;
        bool firs;
    };
    constexpr std::array<Ridge, 5> kRidges{{{560, 250, 460, {0.76f, 0.47f, 0.25f}, false},
                                            {640, 330, 330, {0.60f, 0.33f, 0.17f}, false},
                                            {730, 190, 260, {0.45f, 0.23f, 0.12f}, false},
                                            {800, 110, 200, {0.32f, 0.16f, 0.085f}, true},
                                            {900, 100, 170, {0.20f, 0.10f, 0.055f}, true}}};
    std::array<std::vector<float>, kRidges.size()> tops;
    for (std::size_t r = 0; r < kRidges.size(); ++r) {
        const Ridge &ridge = kRidges[r];
        tops[r].resize(static_cast<std::size_t>(place.width));
        for (int px = 0; px < place.width; ++px) {
            const float x = place.x(px);
            float up = 0.0f, part = 0.62f, at = x / ridge.size + static_cast<float>(r) * 31.7f;
            for (int i = 0; i < 6; ++i) { // sharp crests: folded noise
                const float n = 1.0f - std::fabs(2.0f * noise(at, static_cast<float>(i) * 7.3f) - 1.0f);
                up += n * (i == 0 ? n : 1.0f) * part;
                part *= 0.42f;
                at *= 2.1f;
            }
            if (ridge.firs) {
                const float step = r == 3 ? 17.0f : 30.0f;
                float with_tree = up;
                for (int k = -1; k <= 1; ++k) {
                    const int tree = static_cast<int>(std::floor(x / step)) + k;
                    const float middle = (static_cast<float>(tree) + 0.2f + 0.6f * hash(tree, static_cast<int>(r))) * step;
                    const float tall = step * (1.6f + 1.9f * hash(tree, 50 + static_cast<int>(r)));
                    const float down = std::fabs(x - middle) / (step * 0.62f); // from the tip to the lowest branch
                    if (down < 1.0f) with_tree = std::max(with_tree, up + tall * (1.0f - down + 0.10f * (std::fmod(down * 5.0f, 1.0f) - 0.5f)) / ridge.height);
                }
                up = with_tree;
            }
            tops[r][static_cast<std::size_t>(px)] = ridge.base - (up - 0.45f) * ridge.height;
        }
    }
    constexpr float kSunX = 1330.0f, kSunY = 330.0f;
    for_rows(0, place.height, [&](int py) {
        const float y = place.y(py);
        for (int px = 0; px < place.width; ++px) {
            const float x = place.x(px);
            const float dx = x - kSunX, dy = y - kSunY, far = std::hypot(dx, dy);
            Color c = mix({0.50f, 0.22f, 0.12f}, {0.97f, 0.74f, 0.42f}, smooth(-80.0f, 640.0f, y));
            const float turn = std::atan2(dy, dx) * 12.0f / std::numbers::pi_v<float>;
            const float ray = smooth(0.24f, 0.26f, std::fabs(turn - std::round(turn))); // 24 rays
            c = mix(c, {1.0f, 0.86f, 0.55f}, std::min(1.0f, (0.55f - 0.30f * ray) * std::exp(-far / 520.0f)));
            c = mix(c, {0.86f, 0.36f, 0.14f}, 1.0f - smooth(146.0f, 147.5f, far));
            c = mix(c, {1.0f, 0.90f, 0.62f}, 1.0f - smooth(130.0f, 131.5f, far));
            for (std::size_t r = 0; r < kRidges.size(); ++r) {
                const float depth = y - tops[r][static_cast<std::size_t>(px)];
                const float cover = std::clamp(depth * place.scale + 0.5f, 0.0f, 1.0f);
                if (cover <= 0.0f) continue;
                Color own = kRidges[r].color;
                if (r < 2) { // snow on the high crests, with a ragged lower edge
                    const float edge = 46.0f + 90.0f * (noise(x / 21.0f, static_cast<float>(r) * 5.0f) - 0.35f) - (y - kRidges[r].base + 130.0f) * 0.35f;
                    own = mix(own, r == 0 ? Color{0.93f, 0.74f, 0.50f} : Color{0.97f, 0.85f, 0.66f}, 1.0f - smooth(edge - 4.0f, edge + 1.0f, depth));
                }
                own = mix(own, {0.93f, 0.62f, 0.34f}, r < 4 ? smooth(60.0f, 420.0f, depth) * 0.45f : 0.0f); // haze in the valleys
                c = mix(c, own, cover);
            }
            c = times(c, 0.93f + 0.12f * cloud(x / 3.1f, y / 3.1f, 2)); // paper
            const float side = std::hypot((x - 960.0f) / 1250.0f, (y - 500.0f) / 800.0f);
            out[place.at(px, py)] = pack(times(c, 1.0f - 0.38f * smooth(0.55f, 1.25f, side)));
        }
    });
}

void paint_map(Pixels &out, const Place &place, const SetupPicture &map) {
    const float scale = std::max(static_cast<float>(place.width) / static_cast<float>(map.width), static_cast<float>(place.height) / static_cast<float>(map.height));
    const auto weights = [](float t) { // Catmull-Rom
        const float t2 = t * t, t3 = t2 * t;
        return std::array<float, 4>{-0.5f * t + t2 - 0.5f * t3, 1.0f - 2.5f * t2 + 1.5f * t3, 0.5f * t + 2.0f * t2 - 1.5f * t3, -0.5f * t2 + 0.5f * t3};
    };
    const auto source = [&](int p, int size, int from) {
        return (static_cast<float>(p) + 0.5f - static_cast<float>(size) / 2.0f) / scale + static_cast<float>(from) / 2.0f - 0.5f;
    };
    // Across first, for the map's own rows.
    std::vector<Color> across(static_cast<std::size_t>(place.width) * static_cast<std::size_t>(map.height));
    for (int px = 0; px < place.width; ++px) {
        const float sx = source(px, place.width, map.width), fx = std::floor(sx);
        const auto w = weights(sx - fx);
        for (int y = 0; y < map.height; ++y) {
            Color sum{0, 0, 0};
            for (int k = 0; k < 4; ++k) {
                const int x = std::clamp(static_cast<int>(fx) + k - 1, 0, map.width - 1);
                const Color c = unpack(map.pixels[static_cast<std::size_t>(y * map.width + x)]);
                const float f = w[static_cast<std::size_t>(k)];
                sum = {sum.r + c.r * f, sum.g + c.g * f, sum.b + c.b * f};
            }
            across[place.at(px, y)] = sum;
        }
    }
    for_rows(0, place.height, [&](int py) {
        const float sy = source(py, place.height, map.height), fy = std::floor(sy);
        const auto w = weights(sy - fy);
        for (int px = 0; px < place.width; ++px) {
            Color c{0, 0, 0};
            for (int k = 0; k < 4; ++k) {
                const Color &from = across[place.at(px, std::clamp(static_cast<int>(fy) + k - 1, 0, map.height - 1))];
                const float f = w[static_cast<std::size_t>(k)];
                c = {c.r + from.r * f, c.g + from.g * f, c.b + from.b * f};
            }
            const float side = std::hypot((place.x(px) - 960.0f) / 1250.0f, (place.y(py) - 480.0f) / 800.0f);
            const float light = 1.12f - 0.45f * smooth(0.45f, 1.25f, side);
            out[place.at(px, py)] = pack({c.r * light, c.g * light * 0.98f, c.b * light * 0.92f});
        }
    });
}

void paint_parchment(Pixels &out, const Place &place, const Box &box) {
    constexpr float kAround = 56.0f;
    const int x0 = std::max(0, place.px(box.x - kAround)), x1 = std::min(place.width, place.px(box.x + box.w + kAround));
    for_rows(std::max(0, place.py(box.y - kAround)), std::min(place.height, place.py(box.y + box.h + kAround)), [&](int py) {
        const float y = place.y(py);
        for (int px = x0; px < x1; ++px) {
            const float x = place.x(px);
            std::uint32_t &pixel = out[place.at(px, py)];
            float in = inside(box, 14.0f, x, y);
            if (in < 40.0f) in -= 13.0f * cloud(x / 34.0f, y / 34.0f, 3) + 3.0f * noise(x / 3.5f, y / 3.5f) - 3.0f; // torn
            const float cover = std::clamp(in * place.scale + 0.5f, 0.0f, 1.0f);
            if (cover < 1.0f) pixel = pack(times(unpack(pixel), 1.0f - 0.62f * smooth(-46.0f, 6.0f, inside(box, 14.0f, x, y - 12.0f)))); // its shadow
            if (cover <= 0.0f) continue;
            const float stain = cloud(x / 210.0f + 3.0f, y / 170.0f, 4), fibre = noise(x / 2.2f, y / 1.6f) * 0.5f + noise(x / 26.0f, y / 2.4f) * 0.5f;
            Color c = mix({0.80f, 0.67f, 0.46f}, {0.94f, 0.85f, 0.67f}, smooth(0.22f, 0.62f, stain));
            c = times(c, 0.965f + 0.06f * fibre);
            const float edge = std::max(in, 0.0f);
            c = mix(c, {0.45f, 0.26f, 0.11f}, 0.62f * std::exp(-edge / 9.0f) + 0.16f * std::exp(-edge / 48.0f));
            pixel = pack(mix(unpack(pixel), c, cover));
        }
    });
}

void paint_sign(Pixels &out, const Place &place, const Box &b) {
    for_rows(0, std::min(place.height, place.py(b.y + b.h + 30.0f)), [&](int py) {
        const float y = place.y(py);
        for (int px = std::max(0, place.px(b.x - 30.0f)); px < std::min(place.width, place.px(b.x + b.w + 30.0f)); ++px) {
            const float x = place.x(px);
            std::uint32_t &pixel = out[place.at(px, py)];
            for (const float rope : {b.x + 90.0f, b.x + b.w - 90.0f}) {
                const float off = std::fabs(x - rope);
                if (y < b.y + 20.0f && off < 8.0f) {
                    const float twist = std::fmod(std::fabs(y + (x - rope) * 1.3f + 1000.0f), 11.0f) / 11.0f;
                    pixel = pack(mix(unpack(pixel), times({0.74f, 0.58f, 0.36f}, 0.55f + 0.5f * twist), std::clamp((5.5f - off) * place.scale + 0.5f, 0.0f, 1.0f)));
                }
            }
            const float rough = 5.0f * noise(x / 27.0f, y < b.y + b.h / 2.0f ? 1.0f : 8.0f) + 7.0f * noise(y / 13.0f, x < b.x + b.w / 2.0f ? 2.0f : 5.0f);
            const float in = inside(b, 10.0f, x, y) - rough * 0.6f;
            const float cover = std::clamp(in * place.scale + 0.5f, 0.0f, 1.0f);
            if (cover < 1.0f) pixel = pack(times(unpack(pixel), 1.0f - 0.55f * smooth(-24.0f, 2.0f, inside(b, 10.0f, x, y - 6.0f))));
            if (cover <= 0.0f) continue;
            const float wave = 14.0f * noise(x / 190.0f, 3.0f);
            const float grain = noise(x / 90.0f, (y + wave) / 2.6f) * 0.6f + noise(x / 34.0f, (y + wave) / 1.1f) * 0.4f;
            Color c = mix({0.23f, 0.12f, 0.06f}, {0.46f, 0.27f, 0.13f}, smooth(0.15f, 0.85f, grain));
            c = times(c, 0.72f + 0.38f * smooth(0.0f, 14.0f, in) - 0.14f * smooth(b.y + 20.0f, b.y + b.h, y));
            pixel = pack(mix(unpack(pixel), c, cover));
        }
    });
}

} // namespace mhf::ps5::setup_scene
