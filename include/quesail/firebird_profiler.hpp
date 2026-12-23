// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"

#include <QString>
#include <QVector>

namespace quesail {

struct FirebirdProfileOperator {
    qint64 cursorId = 0;
    qint64 recordSourceId = 0;
    qint64 parentId = 0;
    int level = 0;
    QString accessPath;
    qint64 openCount = 0;
    qint64 fetchCount = 0;
    double openMs = 0.0;
    double fetchMs = 0.0;
};

struct FirebirdProfilePsqlLine {
    QString routineName;
    QString routineType;
    int lineNum = 0;
    int colNum = 0;
    qint64 counter = 0;
    double totalMs = 0.0;
};

struct FirebirdProfileReport {
    qint64 sessionId = 0;
    double totalElapsedMs = 0.0;
    int resultRowCount = 0;
    QVector<FirebirdProfileOperator> operators;
    QVector<FirebirdProfilePsqlLine> psqlLines;
    QString summaryText;
    QString error;
};

bool supportsFirebirdProfiler(Database &db);

FirebirdProfileReport runFirebirdProfiledQuery(Database &db,
                                               const QString &sql,
                                               QueryLimits limits = {1000, 16 * 1024 * 1024, 65536},
                                               const Cancellation &cancel = cancellation());

} // namespace quesail
