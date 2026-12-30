// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "setup_text.hpp"

namespace mhf::ps5 {

// setup_text() and setup_error_text() for the languages from French on.
std::string_view setup_text_elsewhere(SetupText id, SetupLanguage language);
SetupErrorText setup_error_text_elsewhere(SetupErrorCode code, SetupLanguage language);

} // namespace mhf::ps5
