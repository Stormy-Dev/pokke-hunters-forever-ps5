// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The setup screen without any work behind it: every page it can show, by name (to look at and for the tests), and a whole
// first start with made-up progress.

#include "setup_model.hpp"

#include <functional>
#include <string>
#include <vector>

namespace mhf::ps5 {

struct SetupPage {
    std::string name;
    std::function<void(SetupModel &, const std::function<void(double)> &pass)> go; // may wait for an answer; `pass` lets the model's clock run on
    bool decrypted{}; // the game's pictures can be there
};
std::vector<SetupPage> setup_pages();
// Brings a new model to the page, looks at it with `look` and closes it.
void visit_setup_page(const SetupPage &page, SetupLanguage language, const std::function<void(SetupModel &)> &look);

// About half a minute: no disc, a disc arriving, two to choose from, all the steps. `sleep` waits so many seconds.
void run_setup_demo(SetupModel &model, const std::function<void(double)> &sleep);

} // namespace mhf::ps5
