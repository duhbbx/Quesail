// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "sql.hpp"

#include <QString>
#include <QVector>
#include <optional>

namespace quesail {

enum class ReadOnlyBlockCategory { Ddl, Dml, DclOrAdmin };

struct ReadOnlyBlockedStatement {
    int statementIndex = 1; // 1-based index within the script.
    int line = 1;           // 1-based starting line number in the editor.
    ReadOnlyBlockCategory category = ReadOnlyBlockCategory::Dml;
    QString verb;           // e.g. "UPDATE", "ALTER TABLE", "CREATE", "DELETE"
    QString target;         // Best-effort target object/table name.
    QString snippet;        // Single-line trimmed SQL preview (max 180 chars).
};

QVector<ReadOnlyBlockedStatement> inspectReadOnlyBlockedSql(
    DatabaseKind driver,
    const QString &sql,
    std::optional<sql::Dialect> lexicalDialect = {});

QString readOnlyBlockCategoryLabel(ReadOnlyBlockCategory category);

} // namespace quesail
