// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "firebird_table_design_ext.hpp"

#include "quesail/database_sql.hpp"
#include "table_design_internal.hpp"

#include <QRegularExpression>
#include <stdexcept>

namespace quesail {
namespace {

QString fbQuote(const QString &name) {
    return quoteIdentifier(name, DatabaseKind::Firebird);
}

QString stripLeadingKeyword(QString value, const QString &kw) {
    value = value.trimmed();
    const QRegularExpression re(QStringLiteral("^") + QRegularExpression::escape(kw) + QStringLiteral("\\b\\s*"),
                                QRegularExpression::CaseInsensitiveOption);
    value.remove(re);
    return value.trimmed();
}

} // namespace

QVector<FirebirdDomainInfo> readFirebirdUserDomains(Database &db, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已停止");
    const QString sql =
        QStringLiteral("SELECT TRIM(TRAILING FROM f.RDB$FIELD_NAME), ") +
        design::firebirdFieldTypeSql() +
        QStringLiteral(", COALESCE(f.RDB$NULL_FLAG, 0), "
                       "f.RDB$DEFAULT_SOURCE, f.RDB$VALIDATION_SOURCE, "
                       "TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME), "
                       "TRIM(TRAILING FROM co.RDB$COLLATION_NAME), "
                       "f.RDB$DESCRIPTION "
                       "FROM RDB$FIELDS f "
                       "LEFT JOIN RDB$TYPES t ON t.RDB$TYPE = f.RDB$FIELD_TYPE AND t.RDB$FIELD_NAME = 'RDB$FIELD_TYPE' "
                       "LEFT JOIN RDB$CHARACTER_SETS cs ON cs.RDB$CHARACTER_SET_ID = f.RDB$CHARACTER_SET_ID "
                       "LEFT JOIN RDB$COLLATIONS co ON co.RDB$CHARACTER_SET_ID = f.RDB$CHARACTER_SET_ID "
                       "AND co.RDB$COLLATION_ID = f.RDB$COLLATION_ID "
                       "WHERE COALESCE(f.RDB$SYSTEM_FLAG, 0) = 0 "
                       "AND TRIM(TRAILING FROM f.RDB$FIELD_NAME) NOT STARTING WITH 'RDB$' "
                       "ORDER BY 1");
    const auto res = db.execute(sql, {2000, 8 * 1024 * 1024, 65536}, cancel);
    if (res.cancelled)
        throw std::runtime_error("操作已停止");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());

    QVector<FirebirdDomainInfo> out;
    out.reserve(res.rows.size());
    for (const auto &row : res.rows) {
        FirebirdDomainInfo info;
        info.name = row.value(0).toString().trimmed();
        if (info.name.isEmpty())
            continue;
        info.baseType = row.value(1).toString().trimmed();
        info.notNull = row.value(2).toInt() != 0;
        info.defaultExpression = stripLeadingKeyword(row.value(3).toString(), QStringLiteral("DEFAULT"));
        info.checkExpression = row.value(4).toString().trimmed();
        info.charset = row.value(5).toString().trimmed();
        info.collation = row.value(6).toString().trimmed();
        info.comment = row.value(7).toString().trimmed();
        out.push_back(std::move(info));
    }
    return out;
}

QStringList firebirdStandardColumnTypes() {
    return QStringList{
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
}

QStringList firebirdColumnTypeChoices(Database &db, const Cancellation &cancel) {
    QStringList choices = firebirdStandardColumnTypes();
    const auto domains = readFirebirdUserDomains(db, cancel);
    for (const auto &d : domains) {
        if (!d.name.isEmpty() && !choices.contains(d.name, Qt::CaseInsensitive))
            choices << d.name;
    }
    return choices;
}

QString buildFirebirdColumnDdl(const TableColumn &column) {
    QString out = fbQuote(column.name);
    const QString genExpr = column.generatedExpression.trimmed();
    if (!genExpr.isEmpty()) {
        out += QStringLiteral(" COMPUTED BY (%1)").arg(genExpr);
        return out;
    }
    const QString typeText = column.type.trimmed();
    if (!typeText.isEmpty())
        out += QLatin1Char(' ') + typeText;
    if (column.autoIncrement) {
        const QString mode = column.generation.trimmed().compare(QStringLiteral("ALWAYS"), Qt::CaseInsensitive) == 0
                                 ? QStringLiteral("ALWAYS")
                                 : QStringLiteral("BY DEFAULT");
        out += QStringLiteral(" GENERATED %1 AS IDENTITY").arg(mode);
    }
    const QString defExpr = column.defaultExpression.trimmed();
    if (!defExpr.isEmpty() &&
        !(defExpr.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0 && (!column.nullable || column.primaryKey > 0))) {
        out += QStringLiteral(" DEFAULT %1").arg(defExpr);
    }
    if (!column.nullable || column.primaryKey > 0 || column.autoIncrement)
        out += QStringLiteral(" NOT NULL");
    if (!column.collation.trimmed().isEmpty())
        out += QStringLiteral(" COLLATE %1").arg(column.collation.trimmed());
    return out;
}

QString buildFirebirdIndexDdl(const QString &tableName, const TableObject &index) {
    const QString method = index.method.trimmed().toUpper();
    const bool descending = (method == QLatin1String("DESC") || method == QLatin1String("DESCENDING"));
    QString out = QStringLiteral("CREATE ");
    if (index.unique)
        out += QStringLiteral("UNIQUE ");
    if (descending)
        out += QStringLiteral("DESCENDING ");
    out += QStringLiteral("INDEX %1 ON %2").arg(fbQuote(index.name), fbQuote(tableName));

    const QString expr = index.expression.trimmed();
    if (!expr.isEmpty()) {
        out += QStringLiteral(" COMPUTED BY (%1)").arg(expr);
    } else if (!index.columns.isEmpty()) {
        QStringList cols;
        for (const auto &col : index.columns)
            cols << fbQuote(col);
        out += QStringLiteral(" (%1)").arg(cols.join(QStringLiteral(", ")));
    }
    const QString pred = index.predicate.trimmed();
    if (!pred.isEmpty())
        out += QStringLiteral(" WHERE %1").arg(pred);
    return out;
}

} // namespace quesail
