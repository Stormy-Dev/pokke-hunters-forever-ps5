// The game's fires (frontend/fire.hpp): the light's mean and its largest step, no two fires alike, fires found again from flip to
// flip while the camera moves, and their time standing still with the game's.

#include "fire.hpp"

#include "check.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

using namespace mhf::psp::fire;

struct Curve {
    double mean{}, deviation{}, largest_step{}, least{1e9}, most{};
};

// A fire's strength over ten minutes at `rate` pictures a second.
Curve curve(std::uint32_t seed, double rate) {
    Curve c;
    const int n = static_cast<int>(600.0 * rate);
    double squares = 0.0, before = 0.0;
    for (int i = 0; i < n; ++i) {
        const double v = static_cast<double>(kMeanRoll * brightness(seed, i / rate));
        c.mean += v;
        squares += v * v;
        c.least = std::min(c.least, v);
        c.most = std::max(c.most, v);
        if (i > 0) c.largest_step = std::max(c.largest_step, std::fabs(v - before));
        before = v;
    }
    c.mean /= n;
    c.deviation = std::sqrt(squares / n - c.mean * c.mean);
    return c;
}

std::uint32_t roll(std::uint32_t &state) { // as the game does: 64 to 127
    state = state * 1103515245u + 12345u;
    return (state >> 16u & 63u) + 64u;
}

} // namespace

int main() {
    // As bright as the game's light over time, within what it rolls, and without its steps (up to 63 of a mean of 95.5).
    for (std::uint32_t seed = 1; seed <= 24; ++seed) {
        const Curve flips = curve(seed, 30.0), pictures = curve(seed, 120.0);
        MHF_CHECK(std::fabs(flips.mean - 95.5) < 0.5 && std::fabs(pictures.mean - 95.5) < 0.5);
        MHF_CHECK(flips.least >= 64.0 && flips.most <= 127.0);
        MHF_CHECK(flips.deviation > 2.5); // it does flicker
        MHF_CHECK(flips.largest_step < 8.0 && pictures.largest_step < 2.1);
        if (seed == 1) std::printf("mean %.2f, deviation %.2f, largest step %.2f a flip, %.2f a picture at 120\n", flips.mean, flips.deviation, flips.largest_step, pictures.largest_step);
    }
    // Two fires do not pulse together.
    for (std::uint32_t seed = 1; seed < 12; ++seed) {
        double both = 0.0, one = 0.0, other = 0.0;
        for (int i = 0; i < 18000; ++i) {
            const double a = static_cast<double>(brightness(seed, i / 30.0)) - 1.0, b = static_cast<double>(brightness(seed + 1, i / 30.0)) - 1.0;
            both += a * b;
            one += a * a;
            other += b * b;
        }
        MHF_CHECK(std::fabs(both / std::sqrt(one * other)) < 0.35);
    }

    MHF_CHECK(kind_of(0xCA14026EC4BC2423ull) == Kind::Light && kind_of(1) == Kind::None);
    MHF_CHECK(may_be_fire(4, 32, 32) && !may_be_fire(5, 32, 32) && !may_be_fire(4, 128, 128));

    // Six stands seen by a camera that turns 3 degrees a flip: each stays itself, and its flame has its light's rhythm.
    const float stands[6][2] = {{4153, 5509}, {4802, 5078}, {5152, 5619}, {5868, 5232}, {5557, 4509}, {5516, 5072}};
    Fires fires;
    std::uint32_t state = 7;
    std::vector<std::uint32_t> seeds;
    std::uint64_t flip = 1;
    std::uint64_t went = 0;
    for (; flip <= 60; ++flip) {
        const float turn = 0.052f * static_cast<float>(flip), c = std::cos(turn), s = std::sin(turn);
        for (std::size_t k = 0; k < 6; ++k) {
            const float x = stands[k][0] - 4500.0f, z = stands[k][1] - 4900.0f;
            const std::array<float, 3> eye{c * x + s * z, 100.0f, c * z - s * x};
            const Shown light = fires.note(Kind::Light, eye, roll(state), flip);
            const Shown flame = fires.note(Kind::Flames, eye, static_cast<std::uint32_t>(flip) & 15u, flip);
            MHF_CHECK(light.kind == Kind::Light && flame.kind == Kind::Flames && light.seed == flame.seed);
            if (flip == 1) seeds.push_back(light.seed);
            else MHF_CHECK(light.seed == seeds[k] && light.moved);
            went = light.flip;
        }
    }
    MHF_CHECK(fires.count() == 6 && went == 60);
    std::sort(seeds.begin(), seeds.end());
    MHF_CHECK(std::unique(seeds.begin(), seeds.end()) == seeds.end());

    // The game stands still: after a few flips so do the fires; then they go on from there.
    Shown still;
    for (; flip <= 100; ++flip) still = fires.note(Kind::Light, {0, 0, -500}, 90, flip);
    MHF_CHECK(!still.moved && still.flip <= 60 + 6);
    MHF_CHECK(still.seconds(0.25f) == still.seconds(1.0f));
    const std::uint64_t stood = still.flip;
    for (; flip <= 110; ++flip) still = fires.note(Kind::Light, {0, 0, -500}, roll(state), flip);
    MHF_CHECK(still.moved && still.flip >= stood + 8);
    // In between two flips its time lies in between.
    MHF_CHECK(std::fabs(still.seconds(1.0f) - still.seconds(0.0f) - 1.0 / 30.0) < 1e-9);

    // A disc of light that keeps its strength while a fire beside it burns is none; nor is one stronger than any roll.
    Fires hall;
    Shown lamp, bright, fire;
    for (std::uint64_t f = 1; f <= 40; ++f) {
        fire = hall.note(Kind::Light, {0, 0, -500}, roll(state), f);
        lamp = hall.note(Kind::Light, {900, 0, -500}, 100, f);
        bright = hall.note(Kind::Light, {-900, 0, -500}, 255, f);
    }
    MHF_CHECK(fire.kind == Kind::Light && lamp.kind == Kind::None && bright.kind == Kind::None);

    // The candles' two pictures: each has its turn, and one goes into the other within a few pictures, not at once.
    float least = 1.0f, most = 0.0f, step = 0.0f;
    for (int i = 0; i < 72000; ++i) {
        const float a = first_candle(3, i / 120.0), b = first_candle(3, (i + 1) / 120.0);
        least = std::min(least, a);
        most = std::max(most, a);
        step = std::max(step, std::fabs(b - a));
    }
    MHF_CHECK(least > 0.2f && least < 0.4f && most > 1.1f && most < 1.3f && step < 0.15f);

    // A flame's sheet from three of its corners, seen in perspective: the fourth comes out where it is, and so does its place in eye space.
    const View view{{1.5f, 2.6f, -1.02f, -1.0f, -40.0f, 0.0f}, {240.0f, -136.0f, -32000.0f}, {240.0f, 136.0f, 32000.0f}};
    const auto seen = [&](float x, float y, float z, float across, float up) {
        const float w = view.proj[3] * z + view.proj[5];
        return Corner{x * view.proj[0] / w * view.scale[0] + view.centre[0], y * view.proj[1] / w * view.scale[1] + view.centre[1],
                      (view.proj[2] * z + view.proj[4]) / w * view.scale[2] + view.centre[2], 1.0f / w, across, up};
    };
    const Corner a = seen(-50, 0, -600, 0, 0), b = seen(60, 0, -500, 1, 0), c = seen(-50, 120, -640, 0, 1), d = seen(60, 120, -540, 1, 1);
    Sheet sheet;
    Corner found, middle;
    MHF_CHECK(Sheet::through(a, b, c, sheet) && sheet.at(1.0f, 1.0f, found) && sheet.at(0.5f, 0.5f, middle));
    MHF_CHECK(std::fabs(found.x - d.x) < 0.02f && std::fabs(found.y - d.y) < 0.02f && std::fabs(found.inv_w - d.inv_w) < 1e-6f && std::fabs(found.z - d.z) < 1.0f);
    const auto eye = view.eye(middle);
    MHF_CHECK(std::fabs(eye[0] - 5.0f) < 0.05f && std::fabs(eye[1] - 60.0f) < 0.05f && std::fabs(eye[2] + 570.0f) < 0.05f);
    MHF_CHECK(!sheet.at(0.5f, 30.0f, found) || found.inv_w > 0.0f); // never from behind the eye
    MHF_CHECK(!Sheet::through(a, a, c, sheet));

    // Seen from about level it stands as the game has it; from well above it leans towards the eye, on its foot and as high as it
    // was. The eye looks down by `down` here (radians), the sheet 100 wide and high, 600 away.
    const auto stand = [&](float down, Sheet &out) {
        const float y = 100.0f * std::cos(down), z = 100.0f * std::sin(down);
        return Sheet::through(seen(-50, 0, -600, 0, 0), seen(50, 0, -600, 1, 0), seen(-50, y, -600 + z, 0, 1), out);
    };
    const auto tip = [&](const Sheet &of) {
        Corner foot, top;
        MHF_CHECK(of.at(0.5f, 0.0f, foot) && of.at(0.5f, 1.0f, top));
        const auto from = view.eye(foot), to = view.eye(top);
        MHF_CHECK(std::fabs(from[1]) < 0.05f && std::fabs(from[2] + 600.0f) < 0.05f);
        return std::array<float, 2>{to[1], to[2] + 600.0f};
    };
    Sheet level, above;
    MHF_CHECK(stand(0.25f, level) && stand(0.9f, above));
    const auto level_tip = tip(level), above_tip = tip(above);
    MHF_CHECK(view.lean(level) == 0.0f && tip(level) == level_tip);
    MHF_CHECK(view.lean(above) == 1.0f);
    const auto leant = tip(above);
    MHF_CHECK(std::fabs(std::hypot(leant[0], leant[1]) - 100.0f) < 0.1f);
    MHF_CHECK(above_tip[0] < 65.0f && leant[0] > 98.0f && std::fabs(leant[1]) < 15.0f); // seen whole

    return mhf::test::finish("fire");
}
