// SPDX-License-Identifier: GPL-3.0-or-later
#include "setup_demo.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <utility>

namespace mhf::ps5 {
namespace {

using Pass = std::function<void(double)>;
constexpr const char *kFolder = "/data/mhforever/games";
constexpr std::uint64_t kDiscSize = 925'000'000;

void work_until(SetupModel &m, const Pass &pass, SetupStep last, std::uint64_t percent, double seconds) {
    for (const SetupStep step : {SetupStep::check_disc, SetupStep::decrypt, SetupStep::extract, SetupStep::analyse, SetupStep::translate, SetupStep::write}) {
        const std::uint64_t end = step == last ? percent : 100;
        for (std::uint64_t i = 0; i <= end; ++i) {
            m.progress({step, i, 100, {}});
            if (step == last) pass(seconds / static_cast<double>(end + 1));
        }
        if (step == last) return;
    }
}

void sharpen_until(SetupModel &m, const Pass &pass, std::uint64_t percent) {
    m.begin(false, {SetupStep::check_disc, SetupStep::decrypt, SetupStep::extract, SetupStep::analyse, SetupStep::translate, SetupStep::write, SetupStep::sharpen});
    for (std::uint64_t i = 0; i <= percent * 10; ++i) m.progress({SetupStep::sharpen, i, 1000, {}}), pass(0.6);
}

} // namespace

std::vector<SetupPage> setup_pages() {
    using Question = SetupQuestion::Kind;
    std::vector<SetupPage> pages{
        {"searching", [](SetupModel &m, const Pass &) { m.searching(); }},
        {"no-disc", [](SetupModel &m, const Pass &) { m.no_disc({kFolder, true, true, false}); }},
        {"no-disc-other-games", [](SetupModel &m, const Pass &) { m.no_disc({kFolder, true, true, true}); }},
        {"no-disc-drives-hidden", [](SetupModel &m, const Pass &) { m.no_disc({kFolder, false, true, true}); }},
        {"no-disc-search-cut-short", [](SetupModel &m, const Pass &) { m.no_disc({kFolder, false, false, false}); }},
        {"receiving", [](SetupModel &m, const Pass &) { m.receiving(412'000'000); }},
        {"on-usb", [](SetupModel &m, const Pass &) { m.ask({Question::usb_copy, {}, kDiscSize, 0}); }},
        {"copying", [](SetupModel &m, const Pass &pass) {
             for (std::uint64_t i = 0; i <= 45; ++i) m.progress({SetupStep::copy_files, i, 100, {}}), pass(2.4);
         }},
        {"choose-disc", [](SetupModel &m, const Pass &) { m.ask({Question::disc, {"ULUS10391", "ULES01213"}, 0, 0}); }},
        {"textures-one", [](SetupModel &m, const Pass &) { m.ask({Question::textures, {"MHFU HD Project"}, 0, 0}); }},
        {"textures-many", [](SetupModel &m, const Pass &) {
             m.ask({Question::textures, {"MHFU HD Project", "Kaneda HD Text", "Textures_ULUS10391_final_version_2_really_final_with_all_the_monsters_and_maps", "UI only", "Village", "Test"}, 0, 3});
         }},
        {"textures-sharp", [](SetupModel &m, const Pass &) { m.ask({Question::textures, {}, 0, 0, false, 0, "/data/mhforever/textures", {{mhf::ps5::SharpStrength::detailed, 6, 1'400'000'000, false}, {mhf::ps5::SharpStrength::soft, 2, 460'000'000, false}}}); }},
        {"textures-sharp-and-pack", [](SetupModel &m, const Pass &) { m.ask({Question::textures, {"MHFU HD Project"}, 0, 1, false, 0, "/data/mhforever/textures", {{mhf::ps5::SharpStrength::detailed, 6, 1'400'000'000, false}, {mhf::ps5::SharpStrength::soft, 2, 460'000'000, true}}}); }},
        {"textures-make-when", [](SetupModel &m, const Pass &) { m.ask({Question::make, {}, 0, 0, true, 10}); }},
        {"textures-make-too", [](SetupModel &m, const Pass &) { m.ask({Question::make, {}, 0, 0, false, 10}); }},
        {"sharpening", [](SetupModel &m, const Pass &pass) { sharpen_until(m, pass, 34); }, true},
        {"stop-sharpening", [](SetupModel &m, const Pass &pass) { sharpen_until(m, pass, 34), m.press(SetupButton::cancel); }, true},
        {"icon", [](SetupModel &m, const Pass &) { m.ask({Question::icon, {}, 0, 0}); }},
        {"icon-ticked", [](SetupModel &m, const Pass &) { m.ask({Question::icon, {}, 0, 1}); }},
        {"hdr", [](SetupModel &m, const Pass &) { m.ask({Question::hdr, {}, 0, 1}); }},
        {"set-up-again", [](SetupModel &m, const Pass &) { m.ask({Question::anew, {}, 0, 0}); }},
        {"checking", [](SetupModel &m, const Pass &pass) { m.begin(false), work_until(m, pass, SetupStep::check_disc, 40, 1.0); }},
        {"decrypting", [](SetupModel &m, const Pass &pass) { m.begin(false), work_until(m, pass, SetupStep::decrypt, 50, 1.0); }},
        {"extracting", [](SetupModel &m, const Pass &pass) { m.begin(false), work_until(m, pass, SetupStep::extract, 60, 1.0); }, true},
        {"analysing", [](SetupModel &m, const Pass &pass) { m.begin(false), work_until(m, pass, SetupStep::analyse, 70, 5.0); }, true},
        {"translating-start", [](SetupModel &m, const Pass &pass) { m.begin(false), work_until(m, pass, SetupStep::translate, 2, 2.0); }, true},
        {"translating", [](SetupModel &m, const Pass &pass) { m.begin(false), work_until(m, pass, SetupStep::translate, 55, 140.0); }, true},
        {"translating-pack-broken", [](SetupModel &m, const Pass &pass) { m.pack_trouble(SetupErrorCode::pack_unreadable), m.begin(false), work_until(m, pass, SetupStep::translate, 60, 40.0); }, true},
        {"translating-pack-locked", [](SetupModel &m, const Pass &pass) { m.pack_trouble(SetupErrorCode::pack_unsupported), m.begin(false), work_until(m, pass, SetupStep::translate, 80, 40.0); }, true},
        {"writing", [](SetupModel &m, const Pass &pass) { m.begin(false), work_until(m, pass, SetupStep::write, 90, 9.0); }, true},
        {"update", [](SetupModel &m, const Pass &pass) { m.begin(true), work_until(m, pass, SetupStep::translate, 30, 20.0); }, true},
        {"stop", [](SetupModel &m, const Pass &pass) { m.begin(false), work_until(m, pass, SetupStep::translate, 30, 20.0), m.press(SetupButton::cancel); }, true},
        {"stop-copying", [](SetupModel &m, const Pass &) { m.progress({SetupStep::copy_files, 1, 2, {}}), m.press(SetupButton::cancel); }},
        {"drive-gone", [](SetupModel &m, const Pass &) { m.drive_gone(); }},
        {"ready", [](SetupModel &m, const Pass &) { m.finished(); }, true},
        {"ready-tile", [](SetupModel &m, const Pass &) { m.finished(true); }, true},
    };
    for (const SetupErrorCode code : psp::setup::kSetupErrorCodes) {
        if (code == SetupErrorCode::stopped) continue;
        pages.push_back({std::string("error-") + psp::setup::name_of(code), [code](SetupModel &m, const Pass &) { m.failed({code, "what", "todo"}, "Monster Hunter Freedom Unite (USA) (v1.01) copy.iso"); }});
    }
    pages.push_back({"waiting-incomplete", [](SetupModel &m, const Pass &) { m.trouble({SetupErrorCode::disc_incomplete, "what", "todo"}, "mhfu-\xC3\xBC" "bertragen.iso"); }});
    pages.push_back({"waiting-archived", [](SetupModel &m, const Pass &) { m.trouble({SetupErrorCode::disc_archived, "what", "todo"}, "MHFU.zip"); }});
    return pages;
}

void visit_setup_page(const SetupPage &page, SetupLanguage language, const std::function<void(SetupModel &)> &look) {
    std::atomic<double> now{0.0};
    SetupModel model(language, [&now] { return now.load(); });
    std::atomic<bool> there{false};
    std::thread work([&] {
        page.go(model, [&now](double seconds) { now = now + seconds; });
        there = true;
    });
    // A question or an error is there before go() returns: such a page can be confirmed with Cross.
    const auto asks = [&model] {
        const SetupView view = model.view();
        return view.keys.size() > 1;
    };
    while (!there && !asks()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    look(model);
    while (!there) { // closes it, from the stop question too
        model.press(SetupButton::cancel);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    work.join();
}

void run_setup_demo(SetupModel &m, const std::function<void(double)> &sleep) {
    m.searching();
    sleep(2.0);
    m.no_disc({kFolder, true, true, false});
    sleep(4.0);
    for (std::uint64_t i = 0; i < 20 && !m.stopped(); ++i) {
        m.receiving(i * kDiscSize / 20);
        sleep(0.1);
    }
    if (m.stopped() || m.ask({SetupQuestion::Kind::disc, {"ULUS10391", "ULES01213"}, 0, 0}) < 0) return;
    m.begin(false);
    for (const auto &[step, seconds] : {std::pair{SetupStep::check_disc, 1.0}, {SetupStep::decrypt, 1.0}, {SetupStep::extract, 1.5}, {SetupStep::analyse, 3.0},
                                        {SetupStep::translate, 14.0}, {SetupStep::write, 1.0}}) {
        for (std::uint64_t i = 0; i <= 100; ++i) {
            if (m.stopped()) return;
            m.progress({step, i, 100, {}});
            sleep(seconds / 101.0);
        }
    }
    m.finished();
}

} // namespace mhf::ps5
