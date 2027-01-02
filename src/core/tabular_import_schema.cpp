// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tabular_import.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/olap_designer.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/olap_workbench.hpp"

#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace quesail {
namespace {

bool isNumericColumnType(const QString &typeName) {
    const QString t = typeName.trimmed().toLower();
    return t.contains(QLatin1String("decimal")) || t.contains(QLatin1String("numeric")) ||
           t.contains(QLatin1String("float")) || t.contains(QLatin1String("double")) ||
           t.contains(QLatin1String("real")) || t.contains(QLatin1String("number")) ||
           t.contains(QLatin1String("money"));
}

bool isDateOnlyColumnType(const QString &typeName) {
    const QString t = typeName.trimmed().toLower();
    return t == QLatin1String("date");
}

QString sanitizeTableName(const QString &rawName) {
    QString out;
    out.reserve(rawName.size());
    for (int i = 0; i < int(rawName.size()); ++i) {
        const QChar ch = rawName.at(i);
        if (ch.isPrint() && !ch.isSpace() && ch != QLatin1Char(';') &&
            ch != QLatin1Char('.') && ch != QLatin1Char('\0')) {
            out.append(ch);
        } else if (ch.isSpace() || ch == QLatin1Char('-')) {
            out.append(QLatin1Char('_'));
        }
    }
    return out.trimmed();
}

enum class InferredKind {
    Empty,
    Bool,
    Int32,
    Int64,
    Double,
    Date,
    Timestamp,
    Json,
    Text
};

QString mapInferredTypeToDialect(DatabaseKind kind, InferredKind inf, int maxLen) {
    const bool sqlite = (kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind));
    const bool mysql = isMySqlFamily(kind);
    const bool olapMysql = hasOlapWorkbench(kind);
    const bool clickhouse = (kind == DatabaseKind::ClickHouse);
    const bool mssql = (kind == DatabaseKind::SQLServer);
    const bool oracle = usesOracleSql(kind) || kind == DatabaseKind::Dameng;
    const bool pg = usesPostgresCompatibleSql(kind) || usesNativePostgres(kind) ||
                    kind == DatabaseKind::DuckDb || isDistributedPostgres(kind);

    const int paddedLen = qBound(32, maxLen > 0 ? ((maxLen <= 64) ? 128 : (maxLen <= 255 ? 255 : (maxLen <= 1024 ? 1024 : 4000))) : 255, 4000);

    if (clickhouse) {
        switch (inf) {
        case InferredKind::Bool: return QStringLiteral("Bool");
        case InferredKind::Int32: return QStringLiteral("Int32");
        case InferredKind::Int64: return QStringLiteral("Int64");
        case InferredKind::Double: return QStringLiteral("Float64");
        case InferredKind::Date: return QStringLiteral("Date");
        case InferredKind::Timestamp: return QStringLiteral("DateTime");
        case InferredKind::Json:
        case InferredKind::Text:
        case InferredKind::Empty: return QStringLiteral("String");
        }
    }
    if (olapMysql) {
        switch (inf) {
        case InferredKind::Bool: return QStringLiteral("BOOLEAN");
        case InferredKind::Int32: return QStringLiteral("INT");
        case InferredKind::Int64: return QStringLiteral("BIGINT");
        case InferredKind::Double: return QStringLiteral("DOUBLE");
        case InferredKind::Date: return QStringLiteral("DATE");
        case InferredKind::Timestamp: return QStringLiteral("DATETIME");
        case InferredKind::Json: return QStringLiteral("STRING");
        case InferredKind::Text:
        case InferredKind::Empty:
            return maxLen <= 255 ? QStringLiteral("VARCHAR(%1)").arg(paddedLen) : QStringLiteral("STRING");
        }
    }
    if (oracle) {
        switch (inf) {
        case InferredKind::Bool: return QStringLiteral("NUMBER(1)");
        case InferredKind::Int32: return QStringLiteral("NUMBER(10)");
        case InferredKind::Int64: return QStringLiteral("NUMBER(19)");
        case InferredKind::Double: return QStringLiteral("NUMBER(18, 6)");
        case InferredKind::Date: return QStringLiteral("DATE");
        case InferredKind::Timestamp: return QStringLiteral("TIMESTAMP");
        case InferredKind::Json:
        case InferredKind::Text:
        case InferredKind::Empty:
            return maxLen <= 1000 ? QStringLiteral("VARCHAR2(%1)").arg(paddedLen) : QStringLiteral("CLOB");
        }
    }
    if (mssql) {
        switch (inf) {
        case InferredKind::Bool: return QStringLiteral("BIT");
        case InferredKind::Int32: return QStringLiteral("INT");
        case InferredKind::Int64: return QStringLiteral("BIGINT");
        case InferredKind::Double: return QStringLiteral("FLOAT");
        case InferredKind::Date: return QStringLiteral("DATE");
        case InferredKind::Timestamp: return QStringLiteral("DATETIME2");
        case InferredKind::Json:
        case InferredKind::Text:
        case InferredKind::Empty:
            return maxLen <= 1000 ? QStringLiteral("NVARCHAR(%1)").arg(paddedLen) : QStringLiteral("NVARCHAR(MAX)");
        }
    }
    if (sqlite) {
        switch (inf) {
        case InferredKind::Bool:
        case InferredKind::Int32:
        case InferredKind::Int64: return QStringLiteral("INTEGER");
        case InferredKind::Double: return QStringLiteral("REAL");
        case InferredKind::Date:
        case InferredKind::Timestamp:
        case InferredKind::Json:
        case InferredKind::Text:
        case InferredKind::Empty: return QStringLiteral("TEXT");
        }
    }
    if (mysql) {
        switch (inf) {
        case InferredKind::Bool: return QStringLiteral("TINYINT(1)");
        case InferredKind::Int32: return QStringLiteral("INT");
        case InferredKind::Int64: return QStringLiteral("BIGINT");
        case InferredKind::Double: return QStringLiteral("DOUBLE");
        case InferredKind::Date: return QStringLiteral("DATE");
        case InferredKind::Timestamp: return QStringLiteral("DATETIME");
        case InferredKind::Json: return QStringLiteral("JSON");
        case InferredKind::Text:
        case InferredKind::Empty:
            return maxLen <= 1000 ? QStringLiteral("VARCHAR(%1)").arg(paddedLen) : QStringLiteral("TEXT");
        }
    }
    if (pg) {
        switch (inf) {
        case InferredKind::Bool: return QStringLiteral("BOOLEAN");
        case InferredKind::Int32: return QStringLiteral("INTEGER");
        case InferredKind::Int64: return QStringLiteral("BIGINT");
        case InferredKind::Double: return QStringLiteral("DOUBLE PRECISION");
        case InferredKind::Date: return QStringLiteral("DATE");
        case InferredKind::Timestamp: return QStringLiteral("TIMESTAMP");
        case InferredKind::Json: return (kind == DatabaseKind::DuckDb) ? QStringLiteral("JSON") : QStringLiteral("JSONB");
        case InferredKind::Text:
        case InferredKind::Empty: return QStringLiteral("TEXT");
        }
    }
    // Generic SQL fallback
    switch (inf) {
    case InferredKind::Bool: return QStringLiteral("BOOLEAN");
    case InferredKind::Int32: return QStringLiteral("INTEGER");
    case InferredKind::Int64: return QStringLiteral("BIGINT");
    case InferredKind::Double: return QStringLiteral("DOUBLE PRECISION");
    case InferredKind::Date: return QStringLiteral("DATE");
    case InferredKind::Timestamp: return QStringLiteral("TIMESTAMP");
    case InferredKind::Json:
    case InferredKind::Text:
    case InferredKind::Empty: return QStringLiteral("TEXT");
    }
    return QStringLiteral("TEXT");
}

QDateTime utcFromEpochMs(qint64 ms) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC);
#else
    return QDateTime::fromMSecsSinceEpoch(ms, Qt::UTC);
#endif
}

QDateTime utcFromEpochSec(qint64 sec) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QDateTime::fromSecsSinceEpoch(sec, QTimeZone::UTC);
#else
    return QDateTime::fromSecsSinceEpoch(sec, Qt::UTC);
#endif
}

QString formatJsonTransform(const TabularColumnTransform &t) {
    Q_UNUSED(t);
    return {};
}

QJsonObject transformToJson(const TabularColumnTransform &t) {
    QJsonObject obj;
    obj.insert(QStringLiteral("trimWhitespace"), t.trimWhitespace);
    obj.insert(QStringLiteral("emptyAsNull"), t.emptyAsNull);
    obj.insert(QStringLiteral("nullTokens"), QJsonArray::fromStringList(t.nullTokens));
    obj.insert(QStringLiteral("commaDecimal"), t.commaDecimal);
    obj.insert(QStringLiteral("dateInputFormat"), t.dateInputFormat);
    obj.insert(QStringLiteral("defaultValue"), t.defaultValue);
    obj.insert(QStringLiteral("useConstant"), t.useConstant);
    return obj;
}

TabularColumnTransform transformFromJson(const QJsonObject &obj) {
    TabularColumnTransform t;
    t.trimWhitespace = obj.value(QStringLiteral("trimWhitespace")).toBool(false);
    t.emptyAsNull = obj.value(QStringLiteral("emptyAsNull")).toBool(true);
    const QJsonArray arr = obj.value(QStringLiteral("nullTokens")).toArray();
    for (int i = 0; i < int(arr.size()); ++i) {
        const QString s = arr.at(i).toString();
        if (!s.isEmpty()) t.nullTokens.append(s);
    }
    t.commaDecimal = obj.value(QStringLiteral("commaDecimal")).toBool(false);
    t.dateInputFormat = obj.value(QStringLiteral("dateInputFormat")).toString();
    t.defaultValue = obj.value(QStringLiteral("defaultValue")).toString();
    t.useConstant = obj.value(QStringLiteral("useConstant")).toBool(false);
    return t;
}

} // namespace

QVariant applyColumnTransform(const QVariant &rawValue,
                              const QString &targetColumnType,
                              const TabularColumnTransform &transform) {
    Q_UNUSED(formatJsonTransform);
    if (transform.useConstant)
        return transform.defaultValue.isEmpty() && transform.emptyAsNull ? QVariant{} : QVariant(transform.defaultValue);

    QVariant val = rawValue;
    bool isNull = !val.isValid() || val.isNull();
    if (!isNull) {
        QString text = val.toString();
        if (transform.trimWhitespace)
            text = text.trimmed();

        for (int i = 0; i < int(transform.nullTokens.size()); ++i) {
            if (text == transform.nullTokens.at(i)) {
                isNull = true;
                break;
            }
        }
        if (!isNull && transform.emptyAsNull && text.isEmpty())
            isNull = true;

        if (!isNull) {
            if (val.userType() == QMetaType::QString || transform.trimWhitespace)
                val = text;

            const QString fmt = transform.dateInputFormat.trimmed();
            if (!fmt.isEmpty()) {
                if (fmt.compare(QLatin1String("unix_s"), Qt::CaseInsensitive) == 0) {
                    bool ok = false;
                    const qint64 sec = text.toLongLong(&ok);
                    if (ok) {
                        const QDateTime dt = utcFromEpochSec(sec);
                        val = isDateOnlyColumnType(targetColumnType)
                                  ? dt.date().toString(Qt::ISODate)
                                  : dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                    }
                } else if (fmt.compare(QLatin1String("unix_ms"), Qt::CaseInsensitive) == 0) {
                    bool ok = false;
                    const qint64 ms = text.toLongLong(&ok);
                    if (ok) {
                        const QDateTime dt = utcFromEpochMs(ms);
                        val = isDateOnlyColumnType(targetColumnType)
                                  ? dt.date().toString(Qt::ISODate)
                                  : dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                    }
                } else if (fmt.compare(QLatin1String("excel_serial"), Qt::CaseInsensitive) == 0) {
                    bool ok = false;
                    const double serial = text.toDouble(&ok);
                    if (ok && std::isfinite(serial) && serial >= 1.0 && serial < 2958466.0) {
                        const qint64 ms = static_cast<qint64>(std::llround((serial - 25569.0) * 86400000.0));
                        const QDateTime dt = utcFromEpochMs(ms);
                        val = isDateOnlyColumnType(targetColumnType)
                                  ? dt.date().toString(Qt::ISODate)
                                  : dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                    }
                } else {
                    const QDateTime parsedDt = QDateTime::fromString(text, fmt);
                    if (parsedDt.isValid()) {
                        val = isDateOnlyColumnType(targetColumnType)
                                  ? parsedDt.date().toString(Qt::ISODate)
                                  : parsedDt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                    } else {
                        const QDate parsedDate = QDate::fromString(text, fmt);
                        if (parsedDate.isValid())
                            val = parsedDate.toString(Qt::ISODate);
                    }
                }
            }

            if (transform.commaDecimal && isNumericColumnType(targetColumnType)) {
                QString num = val.toString().trimmed();
                if (num.contains(QLatin1Char(','))) {
                    const int lastComma = num.lastIndexOf(QLatin1Char(','));
                    const int lastDot = num.lastIndexOf(QLatin1Char('.'));
                    if (lastComma > lastDot) {
                        num.remove(QLatin1Char('.'));
                        num.replace(QLatin1Char(','), QLatin1Char('.'));
                        bool ok = false;
                        const double d = num.toDouble(&ok);
                        if (ok && std::isfinite(d))
                            val = num;
                    }
                }
            }
        }
    }

    if (isNull) {
        if (!transform.defaultValue.isEmpty())
            return QVariant(transform.defaultValue);
        return QVariant{};
    }
    return val;
}

TabularNewTablePlan inferTabularNewTablePlan(DatabaseKind kind,
                                             const CatalogNode &scopeNode,
                                             const QString &sourcePath,
                                             const QString &customTableName,
                                             const QStringList &headers,
                                             const QVector<QVector<QVariant>> &sampleRows,
                                             const ConnectionProfile &profile) {
    TabularNewTablePlan plan;
    QString rawName = customTableName.trimmed();
    if (rawName.isEmpty() && !sourcePath.trimmed().isEmpty())
        rawName = QFileInfo(sourcePath.trimmed()).completeBaseName().trimmed();
    const QString sanitized = sanitizeTableName(rawName);
    if (sanitized.isEmpty()) {
        plan.error = QStringLiteral("请指定有效的目标新建表名。");
        return plan;
    }
    if (headers.isEmpty()) {
        plan.error = QStringLiteral("源文件至少需要一列标题才能推断建表结构。");
        return plan;
    }

    static const QRegularExpression intRe(QStringLiteral(R"(^[+-]?\d{1,18}$)"));
    static const QRegularExpression floatRe(QStringLiteral(R"(^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?$)"));
    static const QRegularExpression dateRe(QStringLiteral(R"(^\d{4}-\d{2}-\d{2}$)"));
    static const QRegularExpression tsRe(QStringLiteral(R"(^\d{4}-\d{2}-\d{2}[ T]\d{2}:\d{2}:\d{2}(?:\.\d+)?(?:Z|[+-]\d{2}:?\d{2})?$)"));

    QSet<QString> usedLower;
    plan.columns.reserve(headers.size());
    for (int colIdx = 0; colIdx < int(headers.size()); ++colIdx) {
        QString colName = headers.at(colIdx).trimmed();
        if (colName.isEmpty())
            colName = QStringLiteral("col_%1").arg(colIdx + 1);
        QString unique = colName;
        int suffix = 2;
        while (usedLower.contains(unique.toLower()))
            unique = QStringLiteral("%1_%2").arg(colName).arg(suffix++);
        usedLower.insert(unique.toLower());

        bool sawNonEmpty = false;
        bool sawNull = false;
        bool allBool = true;
        bool allInt32 = true;
        bool allInt64 = true;
        bool allDouble = true;
        bool allDate = true;
        bool allTimestamp = true;
        bool allJson = true;
        int maxLen = 0;

        for (int r = 0; r < int(sampleRows.size()); ++r) {
            const QVector<QVariant> &row = sampleRows.at(r);
            if (colIdx >= int(row.size()) || !row.at(colIdx).isValid() || row.at(colIdx).isNull()) {
                sawNull = true;
                continue;
            }
            const QVariant &v = row.at(colIdx);
            const QString cell = v.toString().trimmed();
            if (cell.isEmpty()) {
                sawNull = true;
                continue;
            }
            sawNonEmpty = true;
            maxLen = qMax(maxLen, int(cell.size()));

            if (v.userType() == QMetaType::Bool) {
                allInt32 = allInt64 = allDouble = allDate = allTimestamp = allJson = false;
                continue;
            }
            const QString lower = cell.toLower();
            if (lower != QLatin1String("true") && lower != QLatin1String("false"))
                allBool = false;
            if (!intRe.match(cell).hasMatch()) {
                allInt32 = false;
                allInt64 = false;
            } else if (allInt32) {
                bool ok = false;
                const qint64 num = cell.toLongLong(&ok);
                if (!ok || num < -2147483648LL || num > 2147483647LL)
                    allInt32 = false;
            }
            if (!floatRe.match(cell).hasMatch())
                allDouble = false;
            if (!dateRe.match(cell).hasMatch())
                allDate = false;
            if (!tsRe.match(cell).hasMatch() && !dateRe.match(cell).hasMatch())
                allTimestamp = false;
            if (allJson) {
                if (!((cell.startsWith(QLatin1Char('{')) && cell.endsWith(QLatin1Char('}'))) ||
                      (cell.startsWith(QLatin1Char('[')) && cell.endsWith(QLatin1Char(']'))))) {
                    allJson = false;
                } else {
                    QJsonParseError err;
                    QJsonDocument::fromJson(cell.toUtf8(), &err);
                    if (err.error != QJsonParseError::NoError)
                        allJson = false;
                }
            }
        }

        InferredKind inf = InferredKind::Empty;
        if (!sawNonEmpty) inf = InferredKind::Empty;
        else if (allBool) inf = InferredKind::Bool;
        else if (allInt32) inf = InferredKind::Int32;
        else if (allInt64) inf = InferredKind::Int64;
        else if (allDouble) inf = InferredKind::Double;
        else if (allDate) inf = InferredKind::Date;
        else if (allTimestamp) inf = InferredKind::Timestamp;
        else if (allJson) inf = InferredKind::Json;
        else inf = InferredKind::Text;

        TabularInferredColumn col;
        col.name = unique;
        col.sqlType = mapInferredTypeToDialect(kind, inf, maxLen);
        col.nullable = sawNull || !sawNonEmpty || true;
        col.maxLength = maxLen;
        plan.columns.push_back(col);
    }

    plan.tableName = sanitized;
    rebuildTabularCreateTableSql(kind, scopeNode, plan, profile);
    return plan;
}

QString rebuildTabularCreateTableSql(DatabaseKind kind,
                                     const CatalogNode &scopeNode,
                                     TabularNewTablePlan &plan,
                                     const ConnectionProfile &profile) {
    plan.tableName = sanitizeTableName(plan.tableName);
    if (plan.tableName.isEmpty()) {
        plan.valid = false;
        plan.createTableSql.clear();
        plan.error = QStringLiteral("请指定有效的目标新建表名。");
        return {};
    }
    if (plan.columns.isEmpty()) {
        plan.valid = false;
        plan.createTableSql.clear();
        plan.error = QStringLiteral("请至少保留一个字段。");
        return {};
    }

    if (hasOlapWorkbench(kind)) {
        DorisTableSpec spec;
        spec.catalog = olapCatalogName(scopeNode, profile);
        const QString rawDb = !scopeNode.database.trimmed().isEmpty()
                                  ? scopeNode.database.trimmed()
                                  : parseOlapCatalogDatabase(profile.database).database;
        spec.database = rawDb;
        spec.tableName = plan.tableName;
        spec.starRocks = (kind == DatabaseKind::StarRocks);
        spec.modelKind = DorisModelKind::Duplicate;
        spec.buckets = 1;
        spec.replicationNum = 1;
        for (int i = 0; i < int(plan.columns.size()); ++i) {
            const auto &c = plan.columns.at(i);
            OlapColumnSpec oc;
            oc.name = c.name.trimmed();
            oc.type = c.sqlType.trimmed().isEmpty() ? QStringLiteral("STRING") : c.sqlType.trimmed();
            oc.nullable = c.nullable;
            oc.isKey = c.primaryKey;
            spec.columns.push_back(oc);
            if (c.primaryKey) spec.keyColumns.append(oc.name);
        }
        if (spec.catalog.isEmpty() && spec.keyColumns.isEmpty())
            spec.keyColumns.append(spec.columns.first().name);
        const QStringList errs = validateDorisTableSpec(spec);
        if (!errs.isEmpty()) {
            plan.valid = false;
            plan.error = errs.first();
            plan.createTableSql.clear();
            return {};
        }
        plan.valid = true;
        plan.error.clear();
        plan.createTableSql = buildDorisCreateTableSql(spec);
        return plan.createTableSql;
    }

    QStringList defs;
    QStringList pks;
    defs.reserve(plan.columns.size());
    for (int i = 0; i < int(plan.columns.size()); ++i) {
        const auto &c = plan.columns.at(i);
        const QString name = c.name.trimmed();
        if (name.isEmpty()) {
            plan.valid = false;
            plan.error = QStringLiteral("字段名不能为空。");
            plan.createTableSql.clear();
            return {};
        }
        const QString qCol = quoteIdentifier(name, kind);
        const QString sqlType = c.sqlType.trimmed().isEmpty() ? QStringLiteral("TEXT") : c.sqlType.trimmed();
        QString line = QStringLiteral("  %1 %2").arg(qCol, sqlType);
        if (c.primaryKey) {
            if (kind == DatabaseKind::ClickHouse) {
                pks.append(qCol);
            } else {
                line += QStringLiteral(" NOT NULL");
                pks.append(qCol);
            }
        } else if (!c.nullable && kind != DatabaseKind::ClickHouse) {
            line += QStringLiteral(" NOT NULL");
        }
        defs.append(line);
    }

    if (!pks.isEmpty() && kind != DatabaseKind::ClickHouse)
        defs.append(QStringLiteral("  PRIMARY KEY (%1)").arg(pks.join(QStringLiteral(", "))));

    QString ns;
    if (isMySqlFamily(kind) || kind == DatabaseKind::ClickHouse)
        ns = !scopeNode.database.trimmed().isEmpty() ? scopeNode.database.trimmed() : profile.database.trimmed();
    else if (kind != DatabaseKind::SQLite && !usesRemoteSqliteDialect(kind))
        ns = scopeNode.schema.trimmed();

    const QString qualified = ns.isEmpty()
                                  ? quoteIdentifier(plan.tableName, kind)
                                  : quoteIdentifier(ns, kind) + QLatin1Char('.') + quoteIdentifier(plan.tableName, kind);

    if (kind == DatabaseKind::ClickHouse) {
        const QString orderBy = pks.isEmpty() ? QStringLiteral("tuple()") : (QStringLiteral("(") + pks.join(QStringLiteral(", ")) + QLatin1Char(')'));
        plan.createTableSql = QStringLiteral("CREATE TABLE %1 (\n%2\n) ENGINE = MergeTree()\nORDER BY %3;")
                                  .arg(qualified, defs.join(QStringLiteral(",\n")), orderBy);
    } else {
        plan.createTableSql = QStringLiteral("CREATE TABLE %1 (\n%2\n);")
                                  .arg(qualified, defs.join(QStringLiteral(",\n")));
    }
    plan.valid = true;
    plan.error.clear();
    return plan.createTableSql;
}

QJsonObject TabularImportTemplate::toJson() const {
    QJsonObject src;
    src.insert(QStringLiteral("format"), int(source.format));
    src.insert(QStringLiteral("encoding"), source.encoding);
    src.insert(QStringLiteral("csvDelimiter"), source.csvDelimiter);
    src.insert(QStringLiteral("csvQuote"), QString(source.csvQuote));
    src.insert(QStringLiteral("headerRow"), source.headerRow);
    src.insert(QStringLiteral("dataStartRow"), source.dataStartRow);
    src.insert(QStringLiteral("sheetIndex"), source.sheetIndex);
    src.insert(QStringLiteral("jsonRootPath"), source.jsonRootPath);
    src.insert(QStringLiteral("jsonNesting"), int(source.jsonNesting));
    src.insert(QStringLiteral("schemaSampleRows"), source.schemaSampleRows);

    QJsonArray mapArr;
    for (int i = 0; i < int(mappings.size()); ++i) {
        const auto &m = mappings.at(i);
        QJsonObject entry;
        entry.insert(QStringLiteral("sourceIndex"), m.sourceIndex);
        entry.insert(QStringLiteral("sourceName"), m.sourceName);
        entry.insert(QStringLiteral("targetColumn"), m.targetColumn.name);
        entry.insert(QStringLiteral("targetType"), m.targetColumn.type);
        entry.insert(QStringLiteral("transform"), transformToJson(m.transform));
        mapArr.append(entry);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("name"), name);
    root.insert(QStringLiteral("source"), src);
    root.insert(QStringLiteral("writeMode"), int(writeMode));
    root.insert(QStringLiteral("conflictMode"), int(conflictMode));
    root.insert(QStringLiteral("conflictKeyColumns"), QJsonArray::fromStringList(conflictKeyColumns));
    root.insert(QStringLiteral("mappings"), mapArr);
    root.insert(QStringLiteral("useTransaction"), useTransaction);
    root.insert(QStringLiteral("stopOnError"), stopOnError);
    root.insert(QStringLiteral("preferBulkFastPath"), preferBulkFastPath);
    root.insert(QStringLiteral("batchSize"), batchSize);
    return root;
}

TabularImportTemplate TabularImportTemplate::fromJson(const QJsonObject &obj, QString *error) {
    TabularImportTemplate tpl;
    if (obj.value(QStringLiteral("version")).toInt(0) != 1) {
        if (error) *error = QStringLiteral("不支持的导入模板版本。");
        return tpl;
    }
    tpl.name = obj.value(QStringLiteral("name")).toString();
    const QJsonObject src = obj.value(QStringLiteral("source")).toObject();
    tpl.source.format = static_cast<TabularSourceFormat>(src.value(QStringLiteral("format")).toInt(0));
    tpl.source.encoding = src.value(QStringLiteral("encoding")).toString(QStringLiteral("auto"));
    tpl.source.csvDelimiter = src.value(QStringLiteral("csvDelimiter")).toString(QStringLiteral("auto"));
    const QString qStr = src.value(QStringLiteral("csvQuote")).toString(QStringLiteral("\""));
    tpl.source.csvQuote = qStr.isEmpty() ? QLatin1Char('"') : qStr.at(0);
    tpl.source.headerRow = src.value(QStringLiteral("headerRow")).toInt(1);
    tpl.source.dataStartRow = src.value(QStringLiteral("dataStartRow")).toInt(2);
    tpl.source.sheetIndex = src.value(QStringLiteral("sheetIndex")).toInt(0);
    tpl.source.jsonRootPath = src.value(QStringLiteral("jsonRootPath")).toString();
    tpl.source.jsonNesting = static_cast<TabularJsonNestingMode>(src.value(QStringLiteral("jsonNesting")).toInt(0));
    tpl.source.schemaSampleRows = src.value(QStringLiteral("schemaSampleRows")).toInt(500);

    tpl.writeMode = static_cast<TabularWriteMode>(obj.value(QStringLiteral("writeMode")).toInt(0));
    tpl.conflictMode = static_cast<TabularConflictMode>(obj.value(QStringLiteral("conflictMode")).toInt(0));
    const QJsonArray keysArr = obj.value(QStringLiteral("conflictKeyColumns")).toArray();
    for (int i = 0; i < int(keysArr.size()); ++i)
        tpl.conflictKeyColumns.append(keysArr.at(i).toString());

    const QJsonArray mapArr = obj.value(QStringLiteral("mappings")).toArray();
    for (int i = 0; i < int(mapArr.size()); ++i) {
        const QJsonObject e = mapArr.at(i).toObject();
        TabularColumnMapping m;
        m.sourceIndex = e.value(QStringLiteral("sourceIndex")).toInt(-1);
        m.sourceName = e.value(QStringLiteral("sourceName")).toString();
        m.targetColumn.name = e.value(QStringLiteral("targetColumn")).toString();
        m.targetColumn.type = e.value(QStringLiteral("targetType")).toString();
        m.transform = transformFromJson(e.value(QStringLiteral("transform")).toObject());
        tpl.mappings.push_back(m);
    }

    tpl.useTransaction = obj.value(QStringLiteral("useTransaction")).toBool(true);
    tpl.stopOnError = obj.value(QStringLiteral("stopOnError")).toBool(true);
    tpl.preferBulkFastPath = obj.value(QStringLiteral("preferBulkFastPath")).toBool(true);
    tpl.batchSize = qBound(1, obj.value(QStringLiteral("batchSize")).toInt(250), 5000);
    return tpl;
}

} // namespace quesail
