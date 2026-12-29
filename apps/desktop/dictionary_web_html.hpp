// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dictionary_document.hpp"

namespace quesail::ui {

/**
 * @brief Renders a standalone, offline-ready interactive HTML data dictionary
 *        designed for modern web browsers (sidebar navigation, global search,
 *        bi-directional foreign key jumps, dark/light toggle, copy helpers,
 *        and print stylesheet).
 */
QString dictionaryWebHtml(const DatabaseDictionary& dictionary,
                          const DictionaryLayout& layout,
                          const Cancellation& cancel);

} // namespace quesail::ui
