// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Every sentence of the setup screen, in the languages of SetupLanguage.

#include "status.hpp" // MHForever, platforms/psp/setup: SetupStep, SetupProgress, SetupErrorCode, SetupError

#include <cstdint>
#include <string>
#include <string_view>

namespace mhf::ps5 {

using psp::setup::SetupError;
using psp::setup::SetupErrorCode;
using psp::setup::SetupProgress;
using psp::setup::SetupStep;

enum class SetupLanguage : std::uint8_t { english, german, french, spanish, italian, portuguese, dutch, polish, russian, count };

// The console's language as sceSystemServiceParamGetInt(1) gives it; English for one that is not here.
SetupLanguage setup_language(int console_language);

enum class SetupText : std::uint8_t {
    searching, searching_hint,
    no_disc, no_disc_body, no_disc_sure, place_console, place_usb, drives_hidden, other_games, goes_on, textures_tip,
    receiving, receiving_body, receiving_so_far,
    step_of, check_disc, decrypt, extract, analyse, translate, write, sharpen, sharpen_note,
    once, update, update_note, a_moment, minutes_left, minute_left, soon,
    copying, copying_note,
    ready, ready_body, ready_tile,
    choose_disc, choose_disc_body, choose_disc_later, disc_us, disc_eu,
    on_usb, on_usb_body, usb_copy, usb_copy_detail, usb_later, usb_later_detail,
    textures_one, textures_many, textures_body, textures_use, textures_none, textures_none_detail,
    textures_look, textures_look_body, textures_detailed, textures_soft, textures_takes, textures_made, textures_pack_detail, textures_own, textures_original, make_when, make_too, make_body, make_behind, make_behind_detail, make_too_detail, make_now, make_now_detail, make_no, make_no_detail,
    icon_title, icon_body, icon_use, icon_use_detail, icon_go_on,
    hdr_title, hdr_body, hdr_use, hdr_use_detail,
    anew, anew_body, anew_yes, anew_yes_detail, anew_no, anew_no_detail,
    drive_gone, drive_gone_body, drive_gone_rest,
    stop, stop_body, stop_copy_body, stop_no, stop_yes, stop_sharpen, stop_sharpen_body, stop_play, stop_play_detail, stop_wait, stop_wait_detail, stop_close, stop_close_detail, key_play,
    key_choose, key_select, key_cancel, key_close, key_again, key_back,
    count
};
std::string_view setup_text(SetupText id, SetupLanguage language);
// The same with {0} and {1} filled in.
std::string setup_text(SetupText id, SetupLanguage language, std::string_view first, std::string_view second = {});

// The screen's own words for every error; empty only for `none` and `stopped`, which are never shown.
struct SetupErrorText {
    std::string_view what, todo;
};
SetupErrorText setup_error_text(SetupErrorCode code, SetupLanguage language);

// "1.3 GB", "640 MB" (everywhere but in English: "1,3 GB"). Rounded up, so that what is missing is never told too small.
std::string setup_size(std::uint64_t bytes, SetupLanguage language);

} // namespace mhf::ps5
