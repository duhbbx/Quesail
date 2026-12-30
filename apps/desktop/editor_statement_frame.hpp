// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "application_settings.hpp"
#include "quesail/sql.hpp"
#include "quesail/types.hpp"

#include <QColor>
#include <QString>

class QPainter;
class QRect;
class QRectF;
class SqlEditor;

namespace quesail {
struct ThemeSpec;
}

inline constexpr int kMaxStatementFrameBytes = 512 * 1024;
inline constexpr int kMaxStatementFrameBlocks = 4000;

enum class StatementFrameRisk : int {
    Normal = 0,
    Warning = 1,
    Danger = 2
};

struct StatementFramePalette {
    QColor border;
    QColor accentBar;
    QColor fill;
    QColor badgeBg;
    QColor badgeFg;
};

struct ActiveStatementFrame {
    bool valid = false;
    int revision = -1;
    int dialectValue = -1;
    int databaseKindValue = -1;
    bool riskEvaluated = false;
    int spanBeginUtf16 = 0;
    int spanEndUtf16 = 0;
    int visualBeginUtf16 = 0;
    int visualEndUtf16 = 0;
    int startBlock = -1;
    int endBlock = -1;
    StatementFrameRisk risk = StatementFrameRisk::Normal;
    QString riskReason;
    mutable bool horizontalBoundsComputed = false;
    mutable bool hasNonBlankHorizontalBounds = false;
    mutable qreal minDocLeft = 0.0;
    mutable qreal maxDocRight = 0.0;
    mutable QString cachedFontKey;
    mutable int cachedLineWrapMode = -1;
    mutable qreal cachedWrapWidth = -1.0;
    mutable qreal cachedTabStopDistance = -1.0;
};

StatementFramePalette resolveStatementFramePalette(StatementFrameRisk risk,
                                                   const quesail::ThemeSpec &spec);

StatementFrameRisk classifyStatementFrameRisk(quesail::DatabaseKind kind,
                                              quesail::sql::Dialect dialect,
                                              const QString &statementSql,
                                              QString *reasonOut = nullptr);

ActiveStatementFrame resolveStatementFrame(const QString &source,
                                           quesail::DatabaseKind kind,
                                           quesail::sql::Dialect dialect,
                                           int cursorUtf16,
                                           bool evaluateRisk);

void paintStatementFrameMockup(QPainter &painter,
                               const QRectF &cardRect,
                               StatementFrameStyle style,
                               bool enabled,
                               bool riskHighlight,
                               bool selected,
                               const quesail::ThemeSpec &spec);

const ActiveStatementFrame &ensureEditorStatementFrame(const SqlEditor &editor);
QRectF computeEditorStatementFrameRect(const SqlEditor &editor);
void paintEditorStatementFrame(const SqlEditor &editor, const QRect &clipRect);
void paintEditorStatementFrameGutterCap(const SqlEditor &editor, QPainter &painter, const QRect &clipRect);
void onEditorStatementFrameCursorMoved(SqlEditor &editor);
void onEditorStatementFrameDocumentChanged(SqlEditor &editor);
