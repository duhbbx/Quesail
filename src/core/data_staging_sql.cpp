// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog.hpp"
#include "quesail/data_staging_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QDate>
#include <QDateTime>
#include <QTime>
#include <algorithm>
#include <cmath>

namespace quesail {
namespace {

constexpr int kMaxPreviewStringChars = 1024;
constexpr int kMaxPreviewBlobBytes = 256;

bool isNullValue(const QVariant &v) {
    return !v.isValid() || v.isNull();
}

QString formatCompactValue(const QVariant &v) {
    if (isNullValue(v))
        return QStringLiteral("NULL");
    const int type = v.userType();
    if (type == QMetaType::QByteArray) {
        const QByteArray b = v.toByteArray();
        return quesail::trText(QStringLiteral("<BLOB %1 字节>")).arg(b.size());
    }
    if (type == QMetaType::QDateTime)
        return v.toDateTime().toString(Qt::ISODate);
    if (type == QMetaType::QDate)
        return v.toDate().toString(Qt::ISODate);
    if (type == QMetaType::QTime)
        return v.toTime().toString(Qt::ISODate);
    QString s = v.toString();
    if (s.size() > 160)
        s = s.left(160) + QStringLiteral(" …");
    return s;
}

QString escapeSqlString(QString text, DatabaseKind dialect) {
    if (isMySqlFamily(dialect) || dialect == DatabaseKind::ClickHouse)
        text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + text + QLatin1Char('\'');
}

QString formatSqlLiteral(const QVariant &v, DatabaseKind dialect) {
    if (isNullValue(v))
        return QStringLiteral("NULL");
    const int type = v.userType();
    if (type == QMetaType::Bool) {
        if (dialect == DatabaseKind::SQLServer || usesOracleSql(dialect))
            return v.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        return v.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    }
    if (type == QMetaType::ULongLong)
        return QString::number(v.toULongLong());
    if (type == QMetaType::Int || type == QMetaType::UInt ||
        type == QMetaType::Long || type == QMetaType::LongLong ||
        type == QMetaType::ULong || type == QMetaType::Short || type == QMetaType::UShort) {
        return QString::number(v.toLongLong());
    }
    if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = v.toDouble();
        if (std::isfinite(d))
            return QString::number(d, 'g', 17);
        return escapeSqlString(v.toString(), dialect);
    }
    if (type == QMetaType::QByteArray) {
        const QByteArray bytes = v.toByteArray();
        const bool truncated = bytes.size() > kMaxPreviewBlobBytes;
        const QByteArray hex = bytes.left(kMaxPreviewBlobBytes).toHex();
        QString out;
        if (dialect == DatabaseKind::SQLServer)
            out = QStringLiteral("0x") + QString::fromLatin1(hex);
        else if (usesPostgresCompatibleSql(dialect) || isDistributedPostgres(dialect))
            out = QStringLiteral("'\\x") + QString::fromLatin1(hex) + QLatin1Char('\'');
        else if (isFileDatabase(dialect) || isMySqlFamily(dialect))
            out = QStringLiteral("X'") + QString::fromLatin1(hex) + QLatin1Char('\'');
        else
            out = QLatin1Char('\'') + QString::fromLatin1(hex) + QLatin1Char('\'');
        if (truncated)
            out += quesail::trText(QStringLiteral(" /* 已截断，共 %1 字节 */")).arg(bytes.size());
        return out;
    }
    if (type == QMetaType::QDateTime)
        return escapeSqlString(v.toDateTime().toString(Qt::ISODate), dialect);
    if (type == QMetaType::QDate)
        return escapeSqlString(v.toDate().toString(Qt::ISODate), dialect);
    if (type == QMetaType::QTime)
        return escapeSqlString(v.toTime().toString(Qt::ISODate), dialect);

    QString s = v.toString();
    const bool truncated = s.size() > kMaxPreviewStringChars;
    if (truncated)
        s = s.left(kMaxPreviewStringChars);
    QString lit = escapeSqlString(s, dialect);
    if (truncated)
        lit += quesail::trText(QStringLiteral(" /* 已截断，共 %1 字符 */")).arg(v.toString().size());
    return lit;
}

QString quoteCol(DatabaseKind dialect, const QString &name) {
    return quoteIdentifier(name, dialect);
}

QString buildWhereClause(DatabaseKind dialect,
                         const TableDefinition &schema,
                         const DataRowChange &row,
                         const QVector<int> &pkCols) {
    QVector<int> keyCols = pkCols;
    if (keyCols.isEmpty()) {
        const int colCount = qMin(schema.columns.size(), row.original.size());
        for (int c = 0; c < colCount && keyCols.size() < 6; ++c)
            keyCols.append(c);
    }
    QStringList predicates;
    for (int i = 0; i < keyCols.size(); ++i) {
        const int c = keyCols.at(i);
        if (c < 0 || c >= schema.columns.size())
            continue;
        const QString colSql = quoteCol(dialect, schema.columns.at(c).name);
        const QVariant val = c < row.original.size() ? row.original.at(c) : QVariant();
        if (isNullValue(val))
            predicates.append(colSql + QStringLiteral(" IS NULL"));
        else
            predicates.append(colSql + QStringLiteral(" = ") + formatSqlLiteral(val, dialect));
    }
    if (predicates.isEmpty())
        return QStringLiteral("1 = 0");
    return predicates.join(QStringLiteral(" AND "));
}

QString buildKeySummary(const TableDefinition &schema,
                        const DataRowChange &row,
                        int modelRow,
                        const QVector<int> &pkCols) {
    if (!pkCols.isEmpty()) {
        QStringList parts;
        const QVector<QVariant> &src = row.state == DataRowState::Inserted ? row.values : row.original;
        for (int i = 0; i < pkCols.size() && parts.size() < 3; ++i) {
            const int c = pkCols.at(i);
            if (c < 0 || c >= schema.columns.size())
                continue;
            const QVariant v = c < src.size() ? src.at(c) : QVariant();
            parts.append(schema.columns.at(c).name + QLatin1Char('=') + formatCompactValue(v));
        }
        if (!parts.isEmpty())
            return parts.join(QStringLiteral(", "));
    }
    return quesail::trText(QStringLiteral("第 %1 行")).arg(modelRow + 1);
}

} // namespace

StagedChangesPreview buildStagedChangesPreview(DatabaseKind dialect,
                                               const TableDefinition &schema,
                                               const QVector<DataRowChange> &rows,
                                               int maxStatements) {
    StagedChangesPreview preview;
    const QString qualifiedTable = formatQualifiedPreviewTableName(dialect, schema.node);
    const QVector<int> pkCols = primaryKeyColumns(schema);
    const int cap = qMax(1, maxStatements);
    QStringList allSql;

    for (int r = 0; r < rows.size(); ++r) {
        const DataRowChange &change = rows.at(r);
        if (change.state == DataRowState::Clean)
            continue;

        if (change.state == DataRowState::Inserted)
            ++preview.insertedCount;
        else if (change.state == DataRowState::Modified)
            ++preview.updatedCount;
        else if (change.state == DataRowState::Deleted)
            ++preview.deletedCount;

        if (preview.items.size() >= cap) {
            preview.truncated = true;
            continue;
        }

        StagedRowPreview item;
        item.modelRow = r;
        item.state = change.state;
        item.keySummary = buildKeySummary(schema, change, r, pkCols);

        if (change.state == DataRowState::Inserted) {
            QStringList cols;
            QStringList vals;
            for (int c = 0; c < schema.columns.size(); ++c) {
                const bool isDefaulted = change.defaulted.contains(c) || !change.touched.contains(c);
                const QVariant val = c < change.values.size() ? change.values.at(c) : QVariant();
                if (isDefaulted) {
                    if (change.defaulted.contains(c)) {
                        cols.append(quoteCol(dialect, schema.columns.at(c).name));
                        vals.append(QStringLiteral("DEFAULT"));
                        item.fieldDiffs.append({schema.columns.at(c).name, QStringLiteral("—"), QStringLiteral("DEFAULT")});
                    }
                    continue;
                }
                cols.append(quoteCol(dialect, schema.columns.at(c).name));
                vals.append(formatSqlLiteral(val, dialect));
                item.fieldDiffs.append({schema.columns.at(c).name, QStringLiteral("—"), formatCompactValue(val)});
            }
            if (cols.isEmpty()) {
                if (dialect == DatabaseKind::SQLite || usesPostgresCompatibleSql(dialect) ||
                    isDistributedPostgres(dialect) || dialect == DatabaseKind::SQLServer) {
                    item.sql = QStringLiteral("INSERT INTO %1 DEFAULT VALUES;").arg(qualifiedTable);
                } else {
                    item.sql = QStringLiteral("INSERT INTO %1 () VALUES ();").arg(qualifiedTable);
                }
            } else {
                item.sql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3);")
                               .arg(qualifiedTable, cols.join(QStringLiteral(", ")), vals.join(QStringLiteral(", ")));
            }
        } else if (change.state == DataRowState::Modified) {
            QStringList sets;
            QVector<int> touchedSorted;
            touchedSorted.reserve(change.touched.size());
            for (int c : change.touched)
                touchedSorted.append(c);
            std::sort(touchedSorted.begin(), touchedSorted.end());
            for (int i = 0; i < touchedSorted.size(); ++i) {
                const int c = touchedSorted.at(i);
                if (c < 0 || c >= schema.columns.size())
                    continue;
                const QString colName = schema.columns.at(c).name;
                const QVariant oldVal = c < change.original.size() ? change.original.at(c) : QVariant();
                const QVariant newVal = c < change.values.size() ? change.values.at(c) : QVariant();
                if (change.defaulted.contains(c)) {
                    sets.append(quoteCol(dialect, colName) + QStringLiteral(" = DEFAULT"));
                    item.fieldDiffs.append({colName, formatCompactValue(oldVal), QStringLiteral("DEFAULT")});
                } else {
                    sets.append(quoteCol(dialect, colName) + QStringLiteral(" = ") + formatSqlLiteral(newVal, dialect));
                    item.fieldDiffs.append({colName, formatCompactValue(oldVal), formatCompactValue(newVal)});
                }
            }
            if (sets.isEmpty())
                continue;
            const QString whereSql = buildWhereClause(dialect, schema, change, pkCols);
            item.sql = QStringLiteral("UPDATE %1 SET %2 WHERE %3;")
                           .arg(qualifiedTable, sets.join(QStringLiteral(", ")), whereSql);
        } else if (change.state == DataRowState::Deleted) {
            const QString whereSql = buildWhereClause(dialect, schema, change, pkCols);
            item.sql = QStringLiteral("DELETE FROM %1 WHERE %2;").arg(qualifiedTable, whereSql);
            const int showCols = qMin(schema.columns.size(), qMin(change.original.size(), 12));
            for (int c = 0; c < showCols; ++c) {
                item.fieldDiffs.append({schema.columns.at(c).name, formatCompactValue(change.original.at(c)), QStringLiteral("(已删除)")});
            }
        }

        allSql.append(item.sql);
        preview.items.append(std::move(item));
    }

    preview.combinedSql = allSql.join(QLatin1Char('\n'));
    return preview;
}

} // namespace quesail
