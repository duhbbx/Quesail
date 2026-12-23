// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "firebird_table_ui.hpp"

QStringList firebirdTableColumnTypeChoices(const QStringList &userDomains) {
    QStringList out{
        QStringLiteral("INTEGER"),
        QStringLiteral("BIGINT"),
        QStringLiteral("SMALLINT"),
        QStringLiteral("INT128"),
        QStringLiteral("NUMERIC(18, 2)"),
        QStringLiteral("DECIMAL(18, 2)"),
        QStringLiteral("DOUBLE PRECISION"),
        QStringLiteral("FLOAT"),
        QStringLiteral("DECFLOAT(34)"),
        QStringLiteral("VARCHAR(255)"),
        QStringLiteral("CHAR(32)"),
        QStringLiteral("BLOB SUB_TYPE TEXT"),
        QStringLiteral("BLOB SUB_TYPE BINARY"),
        QStringLiteral("DATE"),
        QStringLiteral("TIME"),
        QStringLiteral("TIMESTAMP"),
        QStringLiteral("TIMESTAMP WITH TIME ZONE"),
        QStringLiteral("BOOLEAN"),
    };
    for (const QString &domain : userDomains) {
        const QString trimmed = domain.trimmed();
        if (!trimmed.isEmpty() && !out.contains(trimmed, Qt::CaseInsensitive))
            out << trimmed;
    }
    return out;
}
