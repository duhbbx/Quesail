// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QStringList>
#include <optional>

class QKeyEvent;
class QPlainTextEdit;
class QTextCursor;

namespace quesail::ui {

struct SmartEnterPlan {
    QString insertText;
    int cursorBackOffset = 0;
    int trimLeadingSpacesAfter = 0;
};

SmartEnterPlan computeSmartEnterPlan(const QString &textBeforeCursor,
                                     const QString &textAfterCursor,
                                     const QStringList &precedingLines,
                                     int indentWidth,
                                     bool isJsonMode,
                                     bool isCommandDb);

std::optional<QString> computeSmartOutdentTarget(const QString &textBeforeCursor,
                                                 const QString &triggerToken,
                                                 const QStringList &precedingLines,
                                                 int indentWidth,
                                                 bool isJsonMode,
                                                 bool isCommandDb);

void applySmartEnterToCursor(QTextCursor &cursor,
                             int indentWidth,
                             bool isJsonMode,
                             bool isCommandDb);

bool handleSmartIndentKey(QPlainTextEdit &editor,
                          QKeyEvent *event,
                          int indentWidth,
                          bool isJsonMode,
                          bool isCommandDb);

} // namespace quesail::ui
