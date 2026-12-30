// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql.hpp"

#include <QChar>
#include <QColor>
#include <QList>
#include <QString>
#include <QTextEdit>
#include <QVector>
#include <functional>

class QRect;
class QTextCharFormat;
class SqlEditor;

namespace quesail {
struct ThemeSpec;
}

inline constexpr int kMaxBracketScanChars = 256 * 1024;
inline constexpr int kInlineRainbowThreshold = 256;
inline constexpr int kMaxPaintedBracketGuides = 64;

struct BracketToken {
    int pos = -1;
    int line = 0;
    int column = 0;
    int lineIndent = 0;
    QChar ch;
    bool isOpen = false;
    int depth = 0;
    int partnerIndex = -1;
    int pairIndex = -1;
    bool matched = false;
};

struct BracketPair {
    int openIndex = -1;
    int closeIndex = -1;
    int openPos = -1;
    int closePos = -1;
    int openLine = 0;
    int closeLine = 0;
    int openColumn = 0;
    int closeColumn = 0;
    int openLineIndent = 0;
    int closeLineIndent = 0;
    int depth = 0;
};

struct BracketAnalysis {
    int revision = -1;
    bool isJson = false;
    int dialectValue = -1;
    int indentWidth = 4;
    int textLength = 0;
    bool skipped = false;
    QVector<BracketToken> tokens;
    QVector<BracketPair> pairs;
    QVector<int> multilinePairIndices;
    mutable QVector<int> dirtyRainbowLines;
};

BracketAnalysis analyzeEditorBrackets(const QString &text,
                                      bool isJson,
                                      quesail::sql::Dialect dialect,
                                      int indentWidth = 4);
int findBracketTokenAtCaret(const BracketAnalysis &analysis, int cursorPos);
int findActiveEnclosingBracketPair(const BracketAnalysis &analysis, int cursorPos);
QColor rainbowBracketColor(int depth, const quesail::ThemeSpec &spec);

const BracketAnalysis &ensureEditorBracketAnalysis(const SqlEditor &editor);
void applyEditorRainbowBracketFormats(const SqlEditor &editor,
                                      int blockNumber,
                                      const std::function<void(int, const QTextCharFormat &)> &applyFormat);
void syncEditorRainbowBracketHighlights(SqlEditor &editor);
void appendEditorBracketPairSelections(const SqlEditor &editor,
                                       QList<QTextEdit::ExtraSelection> &selections);
void paintEditorBracketPairMatch(const SqlEditor &editor, const QRect &clipRect);
void paintEditorBracketPairGuides(const SqlEditor &editor, const QRect &clipRect);
void onEditorBracketPairCursorMoved(SqlEditor &editor);
void onEditorBracketPairViewportScrolled(SqlEditor &editor);
