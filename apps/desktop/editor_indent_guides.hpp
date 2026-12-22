// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QVector>

class QRect;
class QString;
class QTextDocument;
class SqlEditor;

struct ActiveIndentGuideRange {
    int column = -1;
    int startBlock = -1;
    int endBlock = -1;

    bool isValid() const {
        return column >= 0 && startBlock >= 0 && endBlock >= startBlock;
    }

    bool operator==(const ActiveIndentGuideRange &other) const {
        return column == other.column && startBlock == other.startBlock &&
               endBlock == other.endBlock;
    }

    bool operator!=(const ActiveIndentGuideRange &other) const {
        return !(*this == other);
    }
};

struct IndentGuideLineInfo {
    int effectiveColumns = 0;
    bool isBlank = true;
};

int measureLeadingIndentColumns(const QString &text, int indentWidth, bool *isBlankOut = nullptr);
ActiveIndentGuideRange computeActiveIndentGuideRange(const QTextDocument *doc,
                                                     int caretBlockNumber,
                                                     int indentWidth);
QVector<int> computeLineIndentGuideStops(const QTextDocument *doc,
                                         int blockNumber,
                                         int indentWidth);
void paintEditorIndentGuides(const SqlEditor &editor, const QRect &clipRect);
void onEditorIndentGuideCursorMoved(SqlEditor &editor);
