// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/i18n.hpp"
#include <QString>
#include <functional>

namespace quesail {

// In-memory display text. Build it at dispatch; driver parameter values remain
// separate and are not interpolated into the SQL shown in the workspace.
inline QString queryTraceText(const QString& sql) {
    constexpr int maxCharacters = 2048, maxLines = 8;
    int end = qMin(maxCharacters, int(sql.size()));
    int lines = 1;
    for (int i = 0; i < end; ++i) {
        const auto c = sql.at(i);
        const bool paragraph = c == '\n' || c == '\r' ||
            c == QChar::ParagraphSeparator || c == QChar::LineSeparator;
        if (paragraph && ++lines > maxLines) {
            end = i;
            break;
        }
    }
    if (end == sql.size()) return sql;
    if (end && sql.at(end - 1).isHighSurrogate()) --end;
    return sql.left(end) + quesail::trText(QStringLiteral(" …〔显示已截断〕"));
}

struct QueryStatementTrace {
    int index = 0;
    int begin = 0, end = 0; // UTF-16 offsets in the submitted editor text.
    QString sql;
};

enum class ImpactQueryKind { MatchingRows, TotalRows };
using ImpactQueryTrace = std::function<void(int, ImpactQueryKind, QString)>;

struct SqlTraceContextConfig {
    bool enabled = false;
    QString application = QStringLiteral("quesail");
    QString connectionName;
    QString tabLabel;
    QString traceId;
    QString spanId;
    bool includeTraceparent = true;
};

struct QueryStageTimings {
    qint64 connectUs = -1;
    qint64 prepareUs = -1;
    qint64 executeUs = -1;
    qint64 firstRowUs = -1;
    qint64 fetchUs = -1;
    qint64 decodeUs = -1;
    qint64 totalUs = 0;
    bool sessionReused = false;

    bool hasAnyStage() const noexcept {
        return connectUs >= 0 || prepareUs >= 0 || executeUs >= 0 ||
               firstRowUs >= 0 || fetchUs >= 0 || decodeUs >= 0 || totalUs > 0;
    }

    QString formatCompactSummary() const;
};
}
