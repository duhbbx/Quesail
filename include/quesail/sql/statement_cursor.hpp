// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql.hpp"
#include <optional>

namespace quesail::sql {
struct StatementTarget {
    std::optional<StatementSpan> span;
    bool clientCommand = false;
    // Prepend only when submitting this one statement as a standalone script.
    // The raw span always refers to the original document.
    std::string scriptPrefix;
};

// UTF-8 byte offset in the original script. A client directive or batch
// separator is not a statement. Invalid scripts retain the splitter errors.
StatementTarget statementAtOffset(std::string_view source, Dialect dialect,
                                  std::size_t offset, ScriptLimits limits = {});
}
