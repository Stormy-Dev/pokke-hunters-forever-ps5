// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "poison.hpp"
#include "numbers.hpp"
#include "../rumble_logic.hpp"
#include "mhf/psp/runtime.hpp"
#include "damage_display/options.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace mhf::mhfu::damage {
namespace map = psp::generated::mhfu_region_data;

// All reads and menu changes run on the game thread. Publish immutable sprites
// to the overlay worker, keeping the normal 50 ms cadence of gathering hints.
class Hud : public Numbers {
    PoisonWrite poison_;
    std::string hint_;
    std::vector<Sprite> icons_;

public:
    static bool in_quest(psp::Runtime &rt) {
        const auto *active = rt.active_overlay_at(*map::mh_gathering_probe);
        return active && active->name && std::string_view(active->name) == "mhfu_ovl_game_task";
    }
    // In a quest, with none of the game's menus open over it.
    static bool visible(psp::Runtime &rt) {
        if (!in_quest(rt)) return false;
        const auto &m = rt.memory();
        const auto sys = m.load32(*map::mh_game_sys);
        const auto hud = m.load32(*map::mh_cockpit);
        return m.contains(sys, 0x11) && !m.load8(sys + 0x10) &&
               (!m.contains(hud, 0x605) || (!m.load8(hud + 0x604) && !m.load8(hud + 0x52F)));
    }
    // The controller's vibration (rumble_logic.hpp) is on.
    bool feel = false;

    static constexpr bool mapped() {
        return map::mh_damage_camera && map::mh_damage_hit_return && map::mh_gathering_probe &&
               map::mh_game_sys && map::mh_cockpit && map::mh_player_manager;
    }

    void clear() {
        poison_.clear();
        Numbers::clear();
    }
    void adjust(int Tuning::*member, int value) {
        poison_.clear();
        Numbers::adjust(member, value);
    }
    void poison(psp::Runtime &rt, const psp::Context &c, std::uint32_t actor, bool before) {
        if (!enabled || tuning.only_mine || !visible(rt)) {
            poison_.clear();
            return;
        }
        if (before) poison_.begin(rt.memory(), c, actor, rt.now_us());
        else if (auto hit = poison_.finish(rt.memory(), c, actor, rt.now_us())) submit(*hit);
    }
    void track_poison(const Memory &m) {
        follow_poison([&](std::uint32_t actor, unsigned kind) { return PoisonWrite::locate(m, actor, kind); });
    }

    void contact(psp::Runtime &rt, const psp::Context &ctx) {
        if (!enabled || ctx.gpr[31] != hit_return()) return;
        // The flag check has unrelated callers. Attribute only the combat call
        // while its corresponding overlay occupies the caller's address.
        const auto *sub = rt.active_overlay_at(hit_return() - 8u);
        if (sub && sub->name && std::string_view(sub->name) == "mhfu_ovl_game_sub") {
            computed(rt.memory(), ctx, rt.now_us());
        }
    }
    void written(psp::Runtime &rt, const psp::Context &ctx) {
        if (enabled) capture(rt.memory(), ctx, rt.now_us());
    }

    void set_hints(std::string text, std::vector<Sprite> sprites) {
        hint_ = std::move(text);
        icons_ = std::move(sprites);
    }

    void refresh(psp::Frontend &frontend, psp::Runtime &rt, Clock now) {
        auto sprites = icons_;
        if (mapped() && enabled && !frontend.game_input_blocked() && visible(rt)) {
            track_poison(rt.memory());
            append(sprites, rt.memory(), now, *map::mh_damage_camera, frontend.game_aspect(), rt.options().font_directory);
        } else {
            clear();
        }
        frontend.set_game_hint(hint_, std::move(sprites));
    }

    auto options() { return psp::damage_display::options_for(*this); }
};

// Each game has a HUD of its own (Runtime::state<Hud>), the poison's sample with it. Check the setting at each call so the
// player can toggle it mid-quest.
// `reg` holds the poisoned monster: preparation writes it into the region data beside the code it makes.
template<unsigned reg = map::mh_damage_poison_reg.value_or(0)>
void register_hooks(psp::Runtime &rt) {
    if constexpr ((reg >= 2 && reg <= 25) || reg == 30) {
        rt.register_hook("mh_poison_before", [](psp::Runtime &runtime, psp::Context &ctx) {
            runtime.state<Hud>().poison(runtime, ctx, ctx.gpr[reg], true);
        });
        rt.register_hook("mh_poison_after", [](psp::Runtime &runtime, psp::Context &ctx) {
            runtime.state<Hud>().poison(runtime, ctx, ctx.gpr[reg], false);
        });
    }
    rt.register_hook("mh_damage_contact", [](psp::Runtime &runtime, psp::Context &ctx) {
        runtime.state<Hud>().contact(runtime, ctx);
    });
    rt.register_hook("mh_damage_write", [](psp::Runtime &runtime, psp::Context &ctx) {
        runtime.state<Hud>().written(runtime, ctx);
    });
}

// That register from the game itself: the first observation is at the HP store (sh hp, 0x2E4(monster)). 0: not there.
inline unsigned poison_register(psp::Runtime &rt) {
    if (!map::mh_gathering_probe) return 0;
    const auto *task = rt.active_overlay_at(*map::mh_gathering_probe);
    if (!task) return 0;
    for (const auto &patch : task->call_patches) {
        if (std::string_view(patch.name) != "mh_poison_before") continue;
        const auto word = rt.memory().load32(patch.address);
        return word >> 26 == 41 && (word & 0xffff) == 0x2e4 ? word >> 21 & 31 : 0;
    }
    return 0;
}

// For a program without recompiled code (docs/24-game-module.md): its region data is from before any preparation, and the
// player's module may have the two observations or not.
inline void register_module_poison_hooks(psp::Runtime &rt) {
    rt.register_hook("mh_poison_before", [](psp::Runtime &runtime, psp::Context &ctx) {
        if (const unsigned reg = poison_register(runtime)) runtime.state<Hud>().poison(runtime, ctx, ctx.gpr[reg], true);
    });
    rt.register_hook("mh_poison_after", [](psp::Runtime &runtime, psp::Context &ctx) {
        if (const unsigned reg = poison_register(runtime)) runtime.state<Hud>().poison(runtime, ctx, ctx.gpr[reg], false);
    });
}
} // namespace mhf::mhfu::damage
