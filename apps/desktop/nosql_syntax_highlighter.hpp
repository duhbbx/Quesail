// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/ui_theme.hpp"

#include <QColor>
#include <QString>
#include <functional>

namespace quesail {

enum class NonSqlHighlightLanguage {
    None,
    Cypher,
    NGql,
    PromQl,
    Flux,
    SearchRestJson,
    JsonCommand,
    Redis,
};

NonSqlHighlightLanguage nonSqlHighlightLanguage(DatabaseKind kind, const QString &lineText);

bool highlightNonSqlBlock(
    DatabaseKind kind,
    const QString &text,
    int prefix,
    const ThemeEditorTokens &ed,
    const std::function<void(int start, int length, const QColor &color)> &applyFormat);

} // namespace quesail
