// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "firebird_data_transfer.hpp"

#include <QRegularExpression>

namespace quesail {

QString buildFirebirdUpsertSql(const QString &qualifiedTable,
                               const QStringList &quotedColumns,
                               const QStringList &quotedMatchingKeys,
                               const QStringList &valueExpressions) {
    if (qualifiedTable.trimmed().isEmpty() || quotedColumns.isEmpty() ||
        quotedColumns.size() != valueExpressions.size())
        return {};
    QString sql = QStringLiteral("UPDATE OR INSERT INTO %1 (%2) VALUES (%3)")
                      .arg(qualifiedTable,
                           quotedColumns.join(QStringLiteral(", ")),
                           valueExpressions.join(QStringLiteral(", ")));
    if (!quotedMatchingKeys.isEmpty())
        sql += QStringLiteral(" MATCHING (%1)").arg(quotedMatchingKeys.join(QStringLiteral(", ")));
    return sql;
}

QString mapColumnTypeToFirebird(const QString &sourceType) {
    const QString t = sourceType.trimmed().toUpper();
    if (t.isEmpty())
        return QStringLiteral("VARCHAR(255)");
    if (t == QLatin1String("INT128") || t == QLatin1String("HUGEINT"))
        return QStringLiteral("INT128");
    if (t.startsWith(QLatin1String("DECFLOAT")))
        return QStringLiteral("DECFLOAT(34)");
    if (t.contains(QLatin1String("TIMESTAMPTZ")) || t.contains(QLatin1String("WITH TIME ZONE")) ||
        t.contains(QLatin1String("DATETIMEOFFSET")))
        return QStringLiteral("TIMESTAMP WITH TIME ZONE");
    if (t == QLatin1String("BOOL") || t == QLatin1String("BOOLEAN") || t == QLatin1String("BIT"))
        return QStringLiteral("BOOLEAN");
    if (t == QLatin1String("BIGINT") || t == QLatin1String("INT8") || t == QLatin1String("LONG"))
        return QStringLiteral("BIGINT");
    if (t == QLatin1String("SMALLINT") || t == QLatin1String("INT2") || t == QLatin1String("TINYINT"))
        return QStringLiteral("SMALLINT");
    if (t == QLatin1String("INT") || t == QLatin1String("INTEGER") || t == QLatin1String("INT4") ||
        t == QLatin1String("SERIAL"))
        return QStringLiteral("INTEGER");
    if (t == QLatin1String("REAL") || t == QLatin1String("FLOAT4"))
        return QStringLiteral("FLOAT");
    if (t.contains(QLatin1String("DOUBLE")) || t == QLatin1String("FLOAT8") || t == QLatin1String("FLOAT"))
        return QStringLiteral("DOUBLE PRECISION");
    if (t.startsWith(QLatin1String("NUMERIC")) || t.startsWith(QLatin1String("DECIMAL")))
        return t;
    if (t.startsWith(QLatin1String("NUMBER"))) {
        static const QRegularExpression prec(QStringLiteral("^NUMBER\\s*\\(([^)]+)\\)$"));
        const auto m = prec.match(t);
        return m.hasMatch() ? QStringLiteral("NUMERIC(%1)").arg(m.captured(1)) : QStringLiteral("DOUBLE PRECISION");
    }
    if (t == QLatin1String("DATE"))
        return QStringLiteral("DATE");
    if (t == QLatin1String("TIME"))
        return QStringLiteral("TIME");
    if (t.startsWith(QLatin1String("TIMESTAMP")) || t.startsWith(QLatin1String("DATETIME")))
        return QStringLiteral("TIMESTAMP");
    if (t == QLatin1String("TEXT") || t == QLatin1String("CLOB") || t == QLatin1String("NCLOB") ||
        t == QLatin1String("LONGTEXT") || t == QLatin1String("MEDIUMTEXT") || t == QLatin1String("JSON") ||
        t == QLatin1String("JSONB"))
        return QStringLiteral("BLOB SUB_TYPE TEXT");
    if (t.contains(QLatin1String("BLOB")) || t == QLatin1String("BYTEA") || t == QLatin1String("BINARY") ||
        t.startsWith(QLatin1String("VARBINARY")) || t == QLatin1String("IMAGE"))
        return QStringLiteral("BLOB SUB_TYPE BINARY");
    if (t.startsWith(QLatin1String("NVARCHAR")) || t.startsWith(QLatin1String("VARCHAR2")) ||
        t.startsWith(QLatin1String("VARCHAR"))) {
        static const QRegularExpression len(QStringLiteral("\\((\\d+)\\)"));
        const auto m = len.match(t);
        if (m.hasMatch())
            return QStringLiteral("VARCHAR(%1)").arg(qBound(1, m.captured(1).toInt(), 8191));
        return QStringLiteral("VARCHAR(255)");
    }
    if (t.startsWith(QLatin1String("CHAR")) || t.startsWith(QLatin1String("NCHAR"))) {
        static const QRegularExpression len(QStringLiteral("\\((\\d+)\\)"));
        const auto m = len.match(t);
        if (m.hasMatch())
            return QStringLiteral("CHAR(%1)").arg(qBound(1, m.captured(1).toInt(), 8191));
        return QStringLiteral("CHAR(1)");
    }
    return QStringLiteral("VARCHAR(255)");
}

} // namespace quesail
