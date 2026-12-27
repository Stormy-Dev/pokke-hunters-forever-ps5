#pragma once

// Split screen: which player's music is heard. Every game plays its own, and two pieces at once are noise. So:
// - Background music: one game's at a time. What a player is in decides (MusicRank): a monster's scene, then a quest, a
//   film in the village, the village, the title and the menus. Within a rank the music that plays goes on; when it has been
//   none for kHold seconds (not in every loading screen; in a fight kHoldFight) another game's comes in, the earliest
//   player's. A scene whose music another player has heard is ordinary quest music. Changes are faded.
// - A piece a player sets off (cooking meat, a fanfare): always heard, over the background, which is turned down
//   meanwhile. The same piece from several games within kSame seconds (a quest won together) is heard once; one that
//   loops (both cook) has no end to wait for, so the other's is heard as soon as the first's has stopped.
// A game whose player has the music at none is not asked about here: it would keep the others' silent for nothing.
// One game alone is never changed. Pure (the time is given), so it is tested without a game; one for the whole process,
// used from every game's thread.

#include "mhf/psp/runtime.hpp"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <vector>

namespace mhf::psp::hle {

enum class MusicRank { menus, village, film, quest, scene }; // the higher is heard

class SharedMusic {
public:
    static constexpr double kHold = 3.0;   // seconds without music before the next player's is heard
    static constexpr double kHoldFight = 1.5; // the same between two games in a quest
    static constexpr double kSceneAgain = 600.0; // a scene seen by another player this lately is not new
    static constexpr double kGone = 0.5;   // a game that has played none for so long plays none
    static constexpr double kSame = 3.0;   // the same piece started within that long is the same event
    static constexpr double kFade = 0.4;   // seconds from silent to full
    static constexpr float kUnder = 0.35f; // the background under a piece another player set off

    // The background music of `player`'s game (0 the first) is playing now: how loud it is to be, 0 to 1. `key` tells one
    // scene from another (0: not known).
    float background(const void *game, int player, MusicRank rank, double now, std::uint64_t key = 0) {
        std::lock_guard lock(mutex_);
        if (rank == MusicRank::scene && scene_known(game, key, now)) rank = MusicRank::quest;
        Game &mine = entry(game, player, now);
        mine.music = now;
        mine.rank = rank;
        Game *leader = nullptr, *next = nullptr; // whose is heard, and the best of the others
        for (Game &g : games_) {
            if (g.leads && now - g.music <= kHold) leader = &g;
        }
        for (Game &g : games_) {
            if (&g == leader || now - g.music > kGone) continue;
            if (next == nullptr || g.rank > next->rank || (g.rank == next->rank && g.player < next->player)) next = &g;
        }
        if (next != nullptr) {
            if (leader == nullptr) {
                leader = next;
            } else {
                const double silent = now - leader->music;
                // A scene that has ended keeps no quest's music waiting.
                const bool over = leader->rank == MusicRank::scene && silent > kGone;
                const bool paused = leader->rank == MusicRank::quest && silent > kHoldFight;
                if (next->rank > leader->rank || ((over || paused) && next->rank >= MusicRank::quest)) leader = next;
            }
        }
        const bool leads = leader == &mine;
        for (Game &g : games_) g.leads = &g == leader;
        if (leads && rank == MusicRank::scene) scene_heard(game, key, now);
        float wanted = leads ? 1.0f : 0.0f;
        if (leads) {
            for (const Piece &p : pieces_) {
                if (p.game != game && p.heard && now - p.seen <= kGone) wanted = kUnder;
            }
        }
        if (mine.gain < 0.0f || now - mine.mixed > kGone) mine.gain = wanted; // it starts: nothing to fade
        const float step = static_cast<float>(std::clamp(now - mine.mixed, 0.0, 0.1) / kFade);
        mine.gain = wanted > mine.gain ? std::min(wanted, mine.gain + step) : std::max(wanted, mine.gain - step);
        mine.mixed = now;
        return mine.gain;
    }

    // A piece the player set off is playing now (`track` tells one playing of it from the next, `key` which piece it is):
    // whether it is heard here.
    bool piece(const void *game, const void *track, std::uint64_t key, bool loops, double now) {
        std::lock_guard lock(mutex_);
        std::erase_if(pieces_, [now](const Piece &p) { return now - p.seen > 2.0 * kHold; });
        Piece *mine = nullptr;
        bool started = false, playing = false; // another game's that is heard: started just now, still playing
        for (Piece &p : pieces_) {
            if (p.game == game && p.track == track && p.key == key) mine = &p;
            if (p.game == game || p.key != key || !p.heard) continue;
            const bool on = p.track != nullptr && now - p.seen <= kGone;
            started = started || (now - p.started <= kSame && (on || !loops));
            playing = playing || on;
        }
        if (mine == nullptr) {
            pieces_.push_back({game, track, key, now, now, !started});
            return !started;
        }
        mine->seen = now;
        if (loops && !playing) mine->heard = true;
        return mine->heard;
    }
    // The game let go of the track.
    void ended(const void *game, const void *track) {
        std::lock_guard lock(mutex_);
        for (Piece &p : pieces_) {
            // Kept for a moment, for the games that start it a little later; its address may be another track's by then.
            if (p.game == game && p.track == track) p.track = nullptr;
        }
    }

private:
    struct Game {
        const void *game{};
        int player{};
        double music{}, mixed{}; // when its background music last played, and was last given a loudness
        float gain{-1.0f};
        bool leads{};
        MusicRank rank{};
    };
    struct Scene {
        const void *game{};
        std::uint64_t key{};
        double heard{};
    };
    struct Piece {
        const void *game{}, *track{};
        std::uint64_t key{};
        double started{}, seen{};
        bool heard{};
    };
    // Whether another player has heard the scene's music lately.
    bool scene_known(const void *game, std::uint64_t key, double now) {
        std::erase_if(scenes_, [now](const Scene &s) { return now - s.heard > kSceneAgain; });
        return std::any_of(scenes_.begin(), scenes_.end(), [&](const Scene &s) { return s.key == key && s.game != game; });
    }
    void scene_heard(const void *game, std::uint64_t key, double now) {
        for (Scene &s : scenes_) {
            if (s.key == key && s.game == game) {
                s.heard = now;
                return;
            }
        }
        scenes_.push_back({game, key, now});
    }
    Game &entry(const void *game, int player, double now) {
        std::erase_if(games_, [&](const Game &g) { return g.game != game && now - g.music > 2.0 * kHold; });
        for (Game &g : games_) {
            if (g.game != game) continue;
            g.player = player; // the address may have been another game's
            return g;
        }
        games_.push_back({game, player, now, now, -1.0f, false, MusicRank::menus});
        return games_.back();
    }
    std::mutex mutex_;
    std::vector<Game> games_;
    std::vector<Piece> pieces_;
    std::vector<Scene> scenes_;
};

inline SharedMusic &shared_music() {
    static SharedMusic music;
    return music;
}

// The rank of the music that `rt`'s game plays as background.
inline MusicRank music_rank(const Runtime &rt) {
    switch (rt.music_place()) {
    case Runtime::MusicPlace::quest: return MusicRank::quest;
    case Runtime::MusicPlace::village: return MusicRank::village;
    default: return MusicRank::menus;
    }
}

} // namespace mhf::psp::hle
