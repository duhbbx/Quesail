// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QVariant>
#include <QVector>

namespace quesail {

bool supportsQueryCursorPaging(DatabaseKind driver);

QString injectCursorIntoCommand(DatabaseKind driver,
                                const QString &command,
                                const QByteArray &cursor);

void extractNextCursorFromResult(DatabaseKind driver,
                                 const QString &command,
                                 const QueryLimits &limits,
                                 QueryResult &result);

QueryResult executeWithCursorPaging(Database &db,
                                    const ConnectionProfile &profile,
                                    const QString &text,
                                    const QVector<QVariant> &params,
                                    QueryLimits limits,
                                    const QByteArray &cursor,
                                    const Cancellation &cancel);

} // namespace quesail
