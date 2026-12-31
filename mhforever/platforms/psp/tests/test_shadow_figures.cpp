// Which characters get a small fine map of their shadow each (frontend/shadow_figures.hpp): the biggest in the picture, without
// going to and fro, and never out of both maps from one flip to the next.
#include "check.hpp"
#include "shadow_figures.hpp"

#include <cstdio>
#include <vector>

namespace {

using mhf::psp::shadow::Figure;
using mhf::psp::shadow::FigureFields;
using mhf::psp::shadow::field_rect;
using mhf::psp::shadow::kAtlasSize;
using mhf::psp::shadow::kFields;
using mhf::psp::shadow::kFirstSmall;
using mhf::psp::shadow::overlap;

// A villager `away` in front of the camera, `x` to the side.
Figure villager(std::uint64_t key, float x, float away) {
    Figure f;
    f.key = key;
    f.centre[0] = x;
    f.centre[2] = -away;
    f.size = 170.0f;
    f.radius = 110.0f;
    return f;
}

Figure monster(std::uint64_t key, float away, float radius) {
    Figure f = villager(key, 0.0f, away);
    f.size = 1.6f * radius;
    f.radius = radius;
    return f;
}

bool small(const Figure &f) { return f.field >= kFirstSmall; }

// No two in one field.
bool apart(const std::vector<Figure> &figures) {
    for (std::size_t i = 0; i < figures.size(); ++i) {
        for (std::size_t j = 0; j < i; ++j) {
            if (figures[i].field >= 0 && figures[j].field >= 0 && overlap(figures[i].field, figures[j].field)) return false;
        }
    }
    return true;
}

} // namespace

int main() {
    // The fields lie in the atlas, each in a place of its own.
    for (int i = 0; i < kFields; ++i) {
        const auto a = field_rect(i);
        MHF_CHECK(a.x >= 0 && a.y >= 0 && a.x + a.size <= kAtlasSize && a.y + a.size <= kAtlasSize);
        // But for the second large one, which takes the place of the last four small ones.
        for (int j = 0; j < i; ++j) MHF_CHECK(overlap(i, j) == (j == 2 && i >= kFirstSmall + mhf::psp::shadow::kSmallBeside));
    }

    { // New in the picture: a field at once, sharp at once. The hunter has the player's map.
        FigureFields fields;
        std::vector<Figure> f{villager(1, 0, 400), villager(2, 100, 900), villager(3, -300, 700)};
        f[0].player = true;
        fields.update(f, 8, 1);
        MHF_CHECK(f[0].field < 0 && small(f[1]) && small(f[2]) && apart(f));
        MHF_CHECK(f[1].soft == 0.0f && !f[1].both && f[1].half == 400.0f);
        // A texel is as fine as the player's: 1600 units over 1024.
        MHF_CHECK(2.0f * f[1].half / static_cast<float>(field_rect(f[1].field).size) == 1600.0f / 1024.0f);
        const auto ids = std::pair{f[1].id, f[2].id};
        const auto places = std::pair{f[1].field, f[2].field};
        // They keep them, drawn in another order too.
        std::vector<Figure> g{villager(3, -290, 710), villager(2, 110, 890)};
        fields.update(g, 8, 1);
        MHF_CHECK(g[1].id == ids.first && g[0].id == ids.second && g[1].field == places.first && g[0].field == places.second);
    }
    { // Far away nothing would be seen of it.
        FigureFields fields;
        std::vector<Figure> f{villager(1, 0, 12000)};
        fields.update(f, 8, 1);
        MHF_CHECK(f[0].field < 0 && !f[0].both);
    }
    { // More than there are fields: the biggest in the picture. Two that are about as big do not take turns.
        FigureFields fields;
        int changes = 0;
        std::vector<int> before;
        for (int flip = 0; flip < 60; ++flip) {
            const float sway = flip % 2 == 0 ? 40.0f : -40.0f;
            std::vector<Figure> f{villager(1, 0, 500), villager(2, 0, 1000 + sway), villager(3, 0, 1000 - sway)};
            fields.update(f, 2, 0);
            MHF_CHECK(small(f[0]) && small(f[1]) != small(f[2]) && apart(f));
            std::vector<int> now{f[0].field, f[1].field, f[2].field};
            if (!before.empty() && now != before) ++changes;
            before = now;
        }
        MHF_CHECK(changes == 0);
    }
    { // One comes clearly nearer: the other goes softly, then is in both maps for one flip, and only then does the field change hands.
        FigureFields fields;
        std::vector<Figure> f{villager(1, 0, 800), villager(2, 0, 1600)};
        fields.update(f, 1, 0);
        MHF_CHECK(small(f[0]) && f[1].field < 0);
        float soft = 0.0f;
        int flips = 0, both = 0;
        bool was_both = false;
        for (; flips < 40; ++flips) {
            std::vector<Figure> g{villager(1, 0, 800), villager(2, 0, 300)};
            fields.update(g, 1, 0);
            MHF_CHECK(apart(g));
            if (g[0].field >= 0) {
                MHF_CHECK(g[0].soft >= soft && g[0].soft - soft < 0.11f);
                soft = g[0].soft;
                MHF_CHECK(g[1].field < 0);
                both += g[0].both ? 1 : 0;
                was_both = g[0].both;
                continue;
            }
            // Never out of the field without having been in both, at its softest.
            MHF_CHECK(was_both && both == 1 && soft >= 0.99f);
            MHF_CHECK(small(g[1]) && g[1].soft == 1.0f);
            break;
        }
        MHF_CHECK(flips >= 9 && flips <= 12);
        // It sharpens from there.
        float last = 1.0f;
        for (int i = 0; i < 12; ++i) {
            std::vector<Figure> g{villager(1, 0, 800), villager(2, 0, 300)};
            fields.update(g, 1, 0);
            MHF_CHECK(small(g[1]) && g[1].soft <= last && last - g[1].soft < 0.11f && !g[1].both);
            last = g[1].soft;
        }
        MHF_CHECK(last == 0.0f);
    }
    { // Out of the picture for a moment: the same again. For long: forgotten.
        FigureFields fields;
        std::vector<Figure> f{villager(1, 0, 800)}, none;
        fields.update(f, 8, 1);
        const std::uint32_t id = f[0].id;
        for (int i = 0; i < 5; ++i) fields.update(none, 8, 1);
        fields.update(f, 8, 1);
        MHF_CHECK(f[0].id == id && small(f[0]) && f[0].soft == 0.0f);
        for (int i = 0; i < 40; ++i) fields.update(none, 8, 1);
        fields.update(f, 8, 1);
        MHF_CHECK(f[0].id != id && small(f[0]));
        // A field kept for one that is not there is given to one that is.
        std::vector<Figure> g{villager(2, 0, 800)};
        fields.update(f, 1, 0);
        fields.update(g, 1, 0);
        MHF_CHECK(small(g[0]));
    }
    { // Monsters: the large field, in the size it takes; too big for that, the big map.
        FigureFields fields;
        std::vector<Figure> f{monster(1, 2000, 500), villager(2, 0, 700)};
        fields.update(f, 8, 1);
        MHF_CHECK(f[0].field == 1 && f[0].half == 800.0f && small(f[1]));
        // It rears up and comes down: the same field all the time.
        for (int i = 0; i < 20; ++i) {
            std::vector<Figure> g{monster(1, 2000, i % 2 == 0 ? 700.0f : 450.0f), villager(2, 0, 700)};
            fields.update(g, 8, 1);
            MHF_CHECK(g[0].field == 1 && g[0].half == 800.0f && !g[0].both);
        }
        // Too big for it: the field takes in more at once, without the big map.
        std::vector<Figure> g{monster(1, 2000, 900)};
        fields.update(g, 8, 1);
        MHF_CHECK(g[0].field == 1 && !g[0].both && g[0].half == 1600.0f);
        // Wings spread and folded, over and over: the field grows once and stays, and it is never in the big map.
        int sizes = 0;
        float last = 1600.0f;
        for (int i = 0; i < 40; ++i) {
            std::vector<Figure> k{monster(1, 2000, i % 8 < 4 ? 1000.0f : 1700.0f)};
            fields.update(k, 8, 1);
            MHF_CHECK(k[0].field == 1 && !k[0].both && k[0].radius <= 0.9f * k[0].half);
            sizes += k[0].half != last ? 1 : 0;
            last = k[0].half;
        }
        MHF_CHECK(sizes == 1 && last == 2400.0f);
        std::vector<Figure> h{monster(3, 6000, 4000)};
        fields.update(h, 8, 1);
        MHF_CHECK(h[0].field < 0);
    }
    { // Fewer fields from now on (a third player): those that go are in both maps for a flip. None at all without any.
        FigureFields fields;
        std::vector<Figure> f;
        for (int i = 0; i < 8; ++i) f.push_back(villager(static_cast<std::uint64_t>(i), 200.0f * static_cast<float>(i), 800));
        f.push_back(monster(20, 2000, 500));
        fields.update(f, 8, 1);
        for (const Figure &x : f) MHF_CHECK(x.field > 0 && !x.both);
        fields.update(f, 4, 0);
        for (const Figure &x : f) MHF_CHECK(x.field >= kFirstSmall + 4 || x.field == 1 ? x.both : x.field >= kFirstSmall);
        fields.update(f, 4, 0);
        int left = 0;
        for (const Figure &x : f) left += x.field >= 0 ? 1 : 0;
        MHF_CHECK(left == 4 && apart(f));
    }
    { // Two monsters: a large field each, next to four small ones. The small ones in the way go by the big map, in both for a flip.
        FigureFields fields;
        std::vector<Figure> f;
        for (int i = 0; i < 8; ++i) f.push_back(villager(static_cast<std::uint64_t>(i), 200.0f * static_cast<float>(i), 800));
        f.push_back(monster(20, 2000, 900));
        fields.update(f, 8, 2);
        for (const Figure &x : f) MHF_CHECK(x.field > 0);
        f.push_back(monster(21, 2500, 900));
        for (int flip = 0; flip < 30; ++flip) {
            std::vector<int> before;
            for (const Figure &x : f) before.push_back(x.both ? -1 : x.field);
            fields.update(f, 8, 2);
            MHF_CHECK(apart(f) && f[8].field == 1 && !f[8].both);
            for (std::size_t i = 0; i < f.size(); ++i) MHF_CHECK(f[i].field == before[i] || f[i].both || before[i] < 0);
            int in_use = 0, little = 0;
            for (const Figure &x : f) in_use += x.field > 0 ? 1 : 0, little += small(x) && !x.both ? 1 : 0;
            MHF_CHECK(in_use <= mhf::psp::shadow::kMostFigures);
            if (flip > 1) MHF_CHECK(f[9].field == 2 && !f[9].both && little == 4);
        }
        f.pop_back(); // one is dead and gone: its place is for small ones again
        for (int flip = 0; flip < 30; ++flip) fields.update(f, 8, 2);
        for (const Figure &x : f) MHF_CHECK(x.field > 0 && !x.both);
        MHF_CHECK(apart(f));
    }
    { // The hunter another one now: its own map to a field, sharp all the way.
        FigureFields fields;
        std::vector<Figure> f{villager(1, 0, 500), villager(2, 100, 500)};
        f[0].player = true;
        fields.update(f, 8, 1);
        f = {villager(1, 0, 500), villager(2, 100, 500)};
        f[1].player = true;
        fields.update(f, 8, 1);
        MHF_CHECK(small(f[0]) && f[0].soft == 0.0f && f[1].field < 0);
    }
    { // The hunter among a monster, a small monster and a cat: the same in every pose, a long weapon swung past a person's size too.
        using Object = mhf::psp::shadow::HunterFinder::Object;
        mhf::psp::shadow::HunterFinder finder;
        const auto find = [&](float size) { return finder.find(std::vector<Object>{{5200, 2128.0f}, {900, 420.0f}, {1400, size}, {600, 85.0f}}); };
        for (const float size : {232.0f, 306.0f, 331.0f, 260.0f, 420.0f, 301.0f}) MHF_CHECK(find(size) == 2);
        // It is out of the picture: never the monster, whose shadow the player's own map would cut off.
        MHF_CHECK(finder.find(std::vector<Object>{{5200, 2128.0f}, {900, 420.0f}}) == -1);
        MHF_CHECK(find(310.0f) == 2);
        // Another weapon or armour: found again as soon as it is no bigger than a person.
        MHF_CHECK(finder.find(std::vector<Object>{{5200, 2128.0f}, {1650, 230.0f}}) == 1);
        MHF_CHECK(finder.find(std::vector<Object>{{5200, 2128.0f}, {1650, 325.0f}}) == 1);
        MHF_CHECK(finder.find({}) == -1);
    }
    { // The counter of the maps a monster's shadow goes through.
        using mhf::psp::shadow::ShadowChanges;
        using Place = ShadowChanges::Place;
        ShadowChanges changes;
        Place was;
        int soon = 0;
        const Place big{ShadowChanges::kBig, 0.0f}, hunters{ShadowChanges::kHunters, 0.0f}, field{ShadowChanges::kField, 1600.0f}, larger{ShadowChanges::kField, 2400.0f};
        MHF_CHECK(!changes.flip(10, 1, 600.0f, big, was, soon));
        MHF_CHECK(!changes.flip(11, 1, 1300.0f, big, was, soon) && !changes.flip(12, 1, 400.0f, big, was, soon)); // its pose changes nothing
        MHF_CHECK(changes.flip(13, 1, 400.0f, hunters, was, soon) && soon == 1 && was == big);
        MHF_CHECK(!changes.flip(13, 2, 1500.0f, field, was, soon)); // another one, counted by itself
        MHF_CHECK(changes.flip(14, 1, 600.0f, big, was, soon) && soon == 2);
        MHF_CHECK(!changes.flip(20, 1, 600.0f, big, was, soon));    // it was away for five flips
        MHF_CHECK(changes.flip(40, 2, 1500.0f, larger, was, soon) && soon == 1 && was == field);
        MHF_CHECK(!changes.flip(41, 3, 170.0f, field, was, soon) && !changes.flip(42, 3, 170.0f, big, was, soon)); // a villager
    }
    return mhf::test::finish("the characters' small maps");
}
