// A higher logic frame rate: see logic_rate.hpp. Each hook below is a call patch of the region map; the comments say
// what the game does there (found 2026-12-11 in the North American executable, docs/06-mhfu-module.md section 9).

#include "logic_rate.hpp"

#include "logic_rate_logic.hpp"

#include "mhf/psp/abi.hpp"
#include "mhfu_region_data.hpp"

#include <array>
#include <bit>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace mhf::mhfu::logic_rate {
namespace {

using psp::Context;
using psp::Runtime;

constexpr int kRegV0 = 2, kRegV1 = 3, kRegA1 = 5, kRegS0 = 16;
constexpr std::uint32_t kMainTaskAddress = 0x09A5F340; // code of the main task overlays (lobby, quest, menus; loaded 0x40 lower)

// What the higher rate keeps for one game (Runtime::state): several games can run side by side in one process.
struct State {
    FrameGate gate;
    IntegerShare turn;   // the camera's turn (camera_turn)
    unsigned factor = 1; // the rate switched on; the gate's factor follows the task loaded
    bool turn_full = false; // on_turn_step: this frame's step is a full one
    IntegerShare object_turn, stage_sway, hud_pulse_a, hud_pulse_b, monster_turn; // what each hook carries over
};

State &state(Runtime &rt) { return rt.state<State>(); }

// The motion update (per object, per animation layer): a blend into a new animation advances by its own speed (+0x24)
// every frame while a whole-frame count (+0x30) runs down, so a share of each. (The layer's own speed, +0x14, is the
// object's time scale that much of the game reads; the patches halve it where the game sets it, as Madwig's do.)
void on_motion_blend_advanced(Runtime &rt, Context &ctx) { ctx.fpr[2] = divided(ctx.fpr[2], state(rt).gate.factor()); }  // f2: blend speed
// v0 is the blend's frame count, about to go down by 1: on the frames in between, it stays.
void on_motion_blend_counted(Runtime &rt, Context &ctx) {
    if (!state(rt).gate.open()) ctx.gpr[kRegV0] += 1u;
}

// A timer of an object goes down by a1 (v1 = timer - a1, stored next): on the frames in between, it stays (Madwig's
// patch makes it go down every other frame).
void on_timer_counted(Runtime &rt, Context &ctx) {
    if (!state(rt).gate.open()) ctx.gpr[kRegV1] += ctx.gpr[kRegA1];
}

// A gauge of the hunter at +0x55A (v1 = gauge + s0, stored next): small steps, -4 to 3, are made on one frame in
// `factor`; larger ones at once (as Madwig's patch does).
void on_player_gauge_changed(Runtime &rt, Context &ctx) {
    const auto step = static_cast<std::int32_t>(ctx.gpr[kRegS0]);
    if (!state(rt).gate.open() && step >= -4 && step <= 3) ctx.gpr[kRegV1] -= ctx.gpr[kRegS0];
}

// A count at +0x698 going up by 1 (v1, stored next): on the frames in between, it stays.
void on_quest_count_up(Runtime &rt, Context &ctx) {
    if (!state(rt).gate.open()) ctx.gpr[kRegV1] -= 1u;
}

// A count at +0x414 going down by 1 (v0, tested and stored next): on the frames in between, it stays.
void on_quest_count_down(Runtime &rt, Context &ctx) {
    if (!state(rt).gate.open()) ctx.gpr[kRegV0] += 1u;
}

// A count going up by `Imm` a frame in register `Reg` (an addiu about to add it, stored next): on the frames in
// between it stays, so it keeps counting thirtieths of a second. Found by comparing the counts that grow every frame at
// 30 and at 120 fps (village, 2026-12-11).
template <int Reg, int Imm>
void on_count(Runtime &rt, Context &ctx) {
    if (!state(rt).gate.open()) ctx.gpr[Reg] -= static_cast<std::uint32_t>(Imm);
}

// A count in register `Reg` about to go down by register `By` (a subu): on the frames in between, it stays.
template <int Reg, int By>
void on_count_by(Runtime &rt, Context &ctx) {
    if (!state(rt).gate.open()) ctx.gpr[Reg] += ctx.gpr[By];
}

// A turn toward a target angle by at most 256 a frame (r6 the step, then tested against 256 for "still turning"): a
// full step is shared over the frames, the test still sees 256; the last, smaller step is taken as it is.
void on_turn_step(Runtime &rt, Context &ctx) {
    State &s = state(rt);
    s.turn_full = ctx.gpr[6] == 256u;
    if (s.turn_full) ctx.gpr[6] = static_cast<std::uint32_t>(s.object_turn.share(256, s.gate.factor()));
}
void on_turn_step_tested(Runtime &rt, Context &ctx) {
    State &s = state(rt);
    if (s.turn_full) ctx.gpr[6] = 256u;
    s.turn_full = false;
}

// A phase going up by `Imm` a frame in register `Reg` (an addiu about to add it, stored next), such as the angle of
// a swaying motion: a share of it every frame, so the motion stays smooth. `Share` keeps what does not divide.
template <int Reg, int Imm, IntegerShare State::*Share>
void on_phase(Runtime &rt, Context &ctx) {
    State &s = state(rt);
    ctx.gpr[Reg] += static_cast<std::uint32_t>((s.*Share).share(Imm, s.gate.factor()) - Imm);
}

// An argument in register `Reg` that is a step made every frame (a turn's largest step, toward a wanted angle): a share
// of it every frame, so the turn stays smooth and as fast as at 30 fps.
template <int Reg, IntegerShare State::*Share>
void on_step_argument(Runtime &rt, Context &ctx) {
    State &s = state(rt);
    ctx.gpr[Reg] = static_cast<std::uint32_t>(
        (s.*Share).share(static_cast<std::int32_t>(ctx.gpr[Reg] & 0xFFFFu), s.gate.factor()));
}

// A function that does its work once a frame at 30 fps and has no part a higher rate could share (a Skip patch at its
// entry): it runs on one frame in `factor`.
void on_gated(Runtime &rt, Context &) {
    if (!state(rt).gate.open()) psp::abi::skip_call(rt);
}

struct Hook {
    const char *name;
    psp::HookFunction function;
};
constexpr std::array kHooks{
    Hook{"mh_motion_blend_advanced", &on_motion_blend_advanced},
    Hook{"mh_motion_blend_counted", &on_motion_blend_counted},
    Hook{"mh_timer_counted", &on_timer_counted},
    Hook{"mh_player_gauge_changed", &on_player_gauge_changed},
    Hook{"mh_quest_count_up", &on_quest_count_up},
    Hook{"mh_quest_count_down", &on_quest_count_down},
    // Counts (call patches at the addiu).
    Hook{"mh_rate_frame_count", &on_count<3, 1>},       // the game's frame count, once a frame (09A06B94 NA)
    Hook{"mh_rate_draw_count", &on_count<4, 1>},        // a count the drawing keeps, once a frame
    Hook{"mh_rate_cycle_30", &on_count<5, 1>},          // a count kept modulo 30
    Hook{"mh_rate_system_count", &on_count<3, 1>},      // a byte count (+0x15E) of a system object
    Hook{"mh_rate_object_time", &on_count<3, 2>},       // an object's time in its state (+0x3F4), in sixtieths
    Hook{"mh_rate_object_hold_time", &on_count<2, 2>},  // an object's time (+0x45C) while a flag holds, in sixtieths
    Hook{"mh_rate_overlay_count", &on_count<3, 1>},     // a count (+0x1C0) of a stage object
    Hook{"mh_rate_stage_sway", &on_phase<3, 46, &State::stage_sway>}, // the stage object's sway angle (+0x1C2, 46/65536 a frame)
    Hook{"mh_rate_npc_count", &on_count<3, 1>},         // a village character's count (+0x4FC)
    Hook{"mh_rate_monster_timer_a", &on_count<2, -1>},  // a monster's timer (+0x54E) going down to 0 (quest)
    Hook{"mh_rate_monster_timer_b", &on_count<2, -1>},  // a monster's timer (+0x550) going down to 0
    Hook{"mh_rate_monster_timer_c", &on_count<6, -1>},  // a monster's part timer (+0x514) going down to 0
    Hook{"mh_rate_small_monster_timer", &on_count<3, -1>}, // a small monster's timer (+0x414) before its next move
    Hook{"mh_rate_hunter_climate", &on_count_by<3, 17>}, // the hunter's climate timer (+0x632), down by 1 + skills
    Hook{"mh_rate_hud_pulse_a", &on_phase<3, 18, &State::hud_pulse_a>}, // a HUD element's two pulse phases (+0x38, +0x3A)
    Hook{"mh_rate_hud_pulse_b", &on_phase<3, 5, &State::hud_pulse_b>},
    Hook{"mh_rate_hud_pulse_count", &on_count<3, 1>},   // and its frame count (+0x40)
    Hook{"mh_rate_quest_object_count", &on_count<3, 1>}, // a quest object's frame count (+0x30)
    Hook{"mh_rate_object_turn", &on_turn_step},         // an object turning toward its angle (+0x464) by 256 a frame
    Hook{"mh_rate_object_turn_tested", &on_turn_step_tested},
    // Steps shared over the frames (call patches at a function's entry).
    Hook{"mh_rate_monster_turn", &on_step_argument<5, &State::monster_turn>}, // a monster turning toward an angle by at most a1 a frame
    // Gated functions (skip patches at their entry).
    Hook{"mh_rate_npc_think", &on_gated},               // a village character's behaviour: states, their timers (+0x414)
    Hook{"mh_rate_npc_timers", &on_gated},              // a village character's times (+0x3F4, +0x4EC, +0x276)
    Hook{"mh_rate_ui_animation", &on_gated},            // a screen element's animation: frame index and its timer
    Hook{"mh_rate_ui_cycle", &on_gated},                // a screen element's frame (+0x38), one up modulo its count
    Hook{"mh_rate_ui_sparkle", &on_gated},              // a quest screen element's sparkle: frame (+0x3A), random place
};

// Animation and time-scale floats set for 30 fps (immediate patches, one per rate; the region map lists them).
constexpr std::array kSpeedPatches{
    "speed_motion_speed_cap",
    "speed_motion_speed_scale",
    "speed_lobby_09AAEED0",
    "speed_lobby_09AAB130",
    "speed_lobby_09AAB144",
    "speed_lobby_09AAF130",
    "speed_lobby_09ABC5C8",
    "speed_lobby_09AB245C",
    "speed_lobby_09AB25DC",
    "speed_lobby_09AB26B0",
    "speed_lobby_09AB32E8",
    "speed_lobby_09AB35DC",
    "speed_quest_09AA32F0",
    "speed_quest_09AA32CC",
    "speed_quest_09AA4BCC",
    "speed_quest_09AA32F4",
    "speed_quest_09AA4BD0",
    "speed_quest_09A660B0",
    "speed_quest_09A6777C",
    "speed_quest_09A6877C",
    "speed_quest_09A9E308",
    "speed_quest_09A9E334",
    "speed_quest_09A9E360",
    "speed_quest_09A75AD4",
    "speed_quest_09A75AB4",
    "speed_quest_09A75A9C",
    "speed_quest_09AC6798",
    "speed_quest_09AC6A64",
    "speed_quest_09AC6BF4",
    "speed_quest_09ACB640",
    "speed_quest_09ACB668",
    "speed_quest_09A9EDFC",
    "speed_quest_09A9EE10",
};

// Frame counts the game compares with (immediate patches, one per rate; the region map lists both).
constexpr std::array<const char *, 5> kFrameCounts{
    "frame_count_30", "frame_count_60", "frame_count_80", "frame_count_600", "frame_count_90",
};

bool is_game_task(const char *name) {
    const std::string_view n(name == nullptr ? "" : name);
    return n.ends_with("_lobby_task") || n.ends_with("_game_task");
}

} // namespace

bool enable(Runtime &rt, int fps) {
    if (fps != 60 && fps != 120) return false;
    for (const auto &hook : kHooks) rt.register_hook(hook.name, hook.function);
    for (const char *count : kFrameCounts) rt.enable_patch(std::string("mh_fps") + std::to_string(fps) + "_" + count);
    for (const char *speed : kSpeedPatches) rt.enable_patch(std::string("mh_fps") + std::to_string(fps) + "_" + speed);
    state(rt).factor = static_cast<unsigned>(fps / 30);
    std::fprintf(stderr, "[mhfu] logic at %d fps in villages and quests (factor %u)\n", fps, state(rt).factor);
    return true;
}

unsigned factor(Runtime &rt) { return state(rt).gate.factor(); }

void frame_done(Runtime &rt) { state(rt).gate.advance(); }

void overlay_changed(Runtime &rt) {
    State &s = state(rt);
    if (s.factor <= 1) return;
    const psp::Program *task = rt.active_overlay_at(kMainTaskAddress);
    const unsigned factor = task != nullptr && is_game_task(task->name) ? s.factor : 1u;
    if (factor != s.gate.factor()) {
        std::fprintf(stderr, "[mhfu] logic rate x%u (%s)\n", factor, task != nullptr ? task->name : "no task");
    }
    s.gate.set_factor(factor);
    rt.set_vblank_rate(factor);
    // lobby_task.ovl picks some animation speeds from a table in its data, loaded with it (2.0, 3.0, 4.0). Not mapped for
    // every release: a program for several knows only at run time.
    if (const std::optional<std::uint32_t> speeds = psp::generated::mhfu_region_data::mh_lobby_motion_speeds) {
        if (factor > 1 && task != nullptr && std::string_view(task->name).ends_with("_lobby_task")) {
            for (std::uint32_t i = 0; i < 3; ++i) {
                const float speed = std::bit_cast<float>(rt.memory().load32(*speeds + i * 4));
                if (speed == 2.0f + static_cast<float>(i)) {
                    rt.memory().store32(*speeds + i * 4, std::bit_cast<std::uint32_t>(divided(speed, factor)));
                }
            }
        }
    }
}

std::int32_t camera_turn(Runtime &rt, std::int32_t amount) {
    State &s = state(rt);
    return s.turn.share(amount, s.gate.factor());
}

} // namespace mhf::mhfu::logic_rate
