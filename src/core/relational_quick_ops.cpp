// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/relational_quick_ops.hpp"

#include "quesail/i18n.hpp"

#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMetaType>
#include <QRegularExpression>
#include <QSet>
#include <QTime>

namespace quesail {
namespace {

constexpr int kMaxTypeSampleRows = 200;
constexpr int kMaxAllowedInsertRows = 100000;

enum class DialectFamily {
    MySql,
    Postgres,
    Oracle,
    SqlServer,
    DuckDb,
    Sqlite
};

DialectFamily classifyDialectFamily(DatabaseKind kind) {
    if (kind == DatabaseKind::DuckDb)
        return DialectFamily::DuckDb;
    if (kind == DatabaseKind::SQLServer)
        return DialectFamily::SqlServer;
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb)
        return DialectFamily::Oracle;
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::CustomPostgres ||
        kind == DatabaseKind::Redshift || kind == DatabaseKind::Doltgres ||
        isStreamingSql(kind) || kind == DatabaseKind::SpannerPostgres ||
        kind == DatabaseKind::Hologres) {
        return DialectFamily::Postgres;
    }
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == DatabaseKind::CustomMySql ||
        kind == DatabaseKind::SelectDb || kind == DatabaseKind::SingleStore) {
        return DialectFamily::MySql;
    }
    return DialectFamily::Sqlite;
}

bool isDuckDbCompatibleSuffix(const QString &suffix) {
    return suffix == QLatin1String("parquet") || suffix == QLatin1String("pq") ||
           suffix == QLatin1String("csv") || suffix == QLatin1String("tsv") ||
           suffix == QLatin1String("json") || suffix == QLatin1String("jsonl") ||
           suffix == QLatin1String("ndjson") || suffix == QLatin1String("xlsx");
}

bool isRelationalSqlDatabase(DatabaseKind kind) {
    if (kind == DatabaseKind::Unknown)
        return false;
    if (isNonDatabaseConnection(kind) || isRedisFamily(kind) || isMongoFamily(kind) ||
        isCqlFamily(kind) || isEtcd(kind) || isGraphDatabase(kind) || isSearchService(kind) ||
        isHttpMessageBrowser(kind) || isHttpMetadataService(kind)) {
        return false;
    }
    return true;
}

bool looksLikeIntegerString(const QString &text) {
    static const QRegularExpression re(QStringLiteral("^[+-]?(?:0|[1-9]\\d*)$"));
    if (!re.match(text).hasMatch())
        return false;
    bool ok = false;
    (void)text.toLongLong(&ok);
    return ok;
}

bool looksLikeDoubleString(const QString &text) {
    static const QRegularExpression re(QStringLiteral("^[+-]?\\d+\\.\\d+(?:[eE][+-]?\\d+)?$"));
    if (!re.match(text).hasMatch())
        return false;
    bool ok = false;
    (void)text.toDouble(&ok);
    return ok;
}

bool looksLikeIsoDateOrDateTime(const QString &text) {
    static const QRegularExpression re(
        QStringLiteral("^\\d{4}-\\d{2}-\\d{2}(?:[ T]\\d{2}:\\d{2}(?::\\d{2}(?:\\.\\d{1,9})?)?(?:Z|[+-]\\d{2}:?\\d{2})?)?$"));
    return re.match(text).hasMatch();
}

int bucketStringLength(int maxLen) {
    if (maxLen <= 64)
        return 64;
    if (maxLen <= 255)
        return 255;
    if (maxLen <= 1000)
        return 1000;
    if (maxLen <= 4000)
        return 4000;
    return -1; // unbounded LOB / TEXT / NVARCHAR(MAX)
}

QString mapStringType(DialectFamily family, int maxLen) {
    const int bucket = bucketStringLength(maxLen);
    switch (family) {
    case DialectFamily::MySql:
        return bucket > 0 ? QStringLiteral("VARCHAR(%1)").arg(bucket) : QStringLiteral("TEXT");
    case DialectFamily::Postgres:
        return bucket > 0 ? QStringLiteral("VARCHAR(%1)").arg(bucket) : QStringLiteral("TEXT");
    case DialectFamily::Oracle:
        return bucket > 0 ? QStringLiteral("VARCHAR2(%1)").arg(bucket) : QStringLiteral("CLOB");
    case DialectFamily::SqlServer:
        return bucket > 0 ? QStringLiteral("NVARCHAR(%1)").arg(bucket) : QStringLiteral("NVARCHAR(MAX)");
    case DialectFamily::DuckDb:
        return QStringLiteral("VARCHAR");
    case DialectFamily::Sqlite:
        break;
    }
    return QStringLiteral("TEXT");
}

QString mapInferredScalarType(DialectFamily family,
                              bool sawBool,
                              bool sawInt,
                              bool sawDouble,
                              bool sawDateTime,
                              bool sawString,
                              int maxLen) {
    if (sawString)
        return mapStringType(family, maxLen);

    const bool anyKind = sawBool || sawInt || sawDouble || sawDateTime;
    if (!anyKind)
        return mapStringType(family, 255);

    int distinctGroups = 0;
    if (sawBool)
        ++distinctGroups;
    if (sawInt || sawDouble)
        ++distinctGroups;
    if (sawDateTime)
        ++distinctGroups;
    if (distinctGroups > 1)
        return mapStringType(family, maxLen > 0 ? maxLen : 255);

    if (sawDateTime) {
        switch (family) {
        case DialectFamily::MySql: return QStringLiteral("DATETIME");
        case DialectFamily::Postgres: return QStringLiteral("TIMESTAMP");
        case DialectFamily::Oracle: return QStringLiteral("TIMESTAMP");
        case DialectFamily::SqlServer: return QStringLiteral("DATETIME2");
        case DialectFamily::DuckDb: return QStringLiteral("TIMESTAMP");
        case DialectFamily::Sqlite: return QStringLiteral("TEXT");
        }
    }
    if (sawBool) {
        switch (family) {
        case DialectFamily::MySql: return QStringLiteral("TINYINT(1)");
        case DialectFamily::Postgres: return QStringLiteral("BOOLEAN");
        case DialectFamily::Oracle: return QStringLiteral("NUMBER(1)");
        case DialectFamily::SqlServer: return QStringLiteral("BIT");
        case DialectFamily::DuckDb: return QStringLiteral("BOOLEAN");
        case DialectFamily::Sqlite: return QStringLiteral("BOOLEAN");
        }
    }
    if (sawDouble) {
        switch (family) {
        case DialectFamily::MySql: return QStringLiteral("DOUBLE");
        case DialectFamily::Postgres: return QStringLiteral("DOUBLE PRECISION");
        case DialectFamily::Oracle: return QStringLiteral("BINARY_DOUBLE");
        case DialectFamily::SqlServer: return QStringLiteral("FLOAT");
        case DialectFamily::DuckDb: return QStringLiteral("DOUBLE");
        case DialectFamily::Sqlite: return QStringLiteral("REAL");
        }
    }
    // Integer only
    switch (family) {
    case DialectFamily::MySql: return QStringLiteral("BIGINT");
    case DialectFamily::Postgres: return QStringLiteral("BIGINT");
    case DialectFamily::Oracle: return QStringLiteral("NUMBER(19)");
    case DialectFamily::SqlServer: return QStringLiteral("BIGINT");
    case DialectFamily::DuckDb: return QStringLiteral("BIGINT");
    case DialectFamily::Sqlite: return QStringLiteral("INTEGER");
    }
    return QStringLiteral("TEXT");
}

QString stripTrailingSemicolons(const QString &sql) {
    QString out = sql.trimmed();
    while (out.endsWith(QLatin1Char(';'))) {
        out.chop(1);
        out = out.trimmed();
    }
    return out;
}

QString qualifiedTableIdentifier(const QString &schema, const QString &tableName, DatabaseKind kind) {
    const QString trimmedTable = tableName.trimmed();
    const QString trimmedSchema = schema.trimmed();
    if (trimmedSchema.isEmpty())
        return quoteIdentifier(trimmedTable, kind);
    return quoteIdentifier(trimmedSchema, kind) + QLatin1Char('.') + quoteIdentifier(trimmedTable, kind);
}

QStringList normalizeColumnNames(const QStringList &rawColumns) {
    QStringList result;
    result.reserve(int(rawColumns.size()));
    QSet<QString> usedLower;
    for (int i = 0; i < int(rawColumns.size()); ++i) {
        QString base = rawColumns.at(i).trimmed();
        if (base.isEmpty())
            base = QStringLiteral("col_%1").arg(i + 1);
        QString candidate = base;
        int suffix = 2;
        while (usedLower.contains(candidate.toLower())) {
            candidate = QStringLiteral("%1_%2").arg(base).arg(suffix);
            ++suffix;
        }
        usedLower.insert(candidate.toLower());
        result.append(candidate);
    }
    return result;
}

QString formatInsertCell(DatabaseKind kind, DialectFamily family, const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    const int ut = value.userType();
    if (ut == QMetaType::Bool) {
        if (family == DialectFamily::Oracle || family == DialectFamily::SqlServer)
            return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    }
    if (ut == QMetaType::QDateTime) {
        const QDateTime dt = value.toDateTime();
        if (!dt.isValid())
            return QStringLiteral("NULL");
        return formatSqlInsertValueOrNull(kind, dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    }
    if (ut == QMetaType::QDate) {
        const QDate d = value.toDate();
        if (!d.isValid())
            return QStringLiteral("NULL");
        return formatSqlInsertValueOrNull(kind, d.toString(Qt::ISODate));
    }
    if (ut == QMetaType::QTime) {
        const QTime t = value.toTime();
        if (!t.isValid())
            return QStringLiteral("NULL");
        return formatSqlInsertValueOrNull(kind, t.toString(Qt::ISODate));
    }
    return formatSqlInsertValueOrNull(kind, value);
}

QString beginTransactionSql(DialectFamily family) {
    switch (family) {
    case DialectFamily::MySql:
        return QStringLiteral("START TRANSACTION;");
    case DialectFamily::SqlServer:
        return QStringLiteral("BEGIN TRANSACTION;");
    case DialectFamily::Oracle:
        // Oracle/Dameng/YashanDB auto-commit DDL and treat bare BEGIN as PL/SQL block start.
        return {};
    case DialectFamily::Postgres:
    case DialectFamily::DuckDb:
    case DialectFamily::Sqlite:
        break;
    }
    return QStringLiteral("BEGIN;");
}

QString inferFromDeclaredTypeHint(const QString &rawType, DialectFamily family) {
    const QString t = rawType.trimmed().toUpper();
    if (t.isEmpty())
        return {};
    if (t.contains(QLatin1String("BOOL")) || t == QLatin1String("BIT"))
        return mapInferredScalarType(family, true, false, false, false, false, 0);
    if (t.contains(QLatin1String("INT")) || t.contains(QLatin1String("SERIAL")))
        return mapInferredScalarType(family, false, true, false, false, false, 0);
    if (t.contains(QLatin1String("FLOAT")) || t.contains(QLatin1String("DOUBLE")) ||
        t.contains(QLatin1String("REAL")) || t.contains(QLatin1String("DEC")) ||
        t.contains(QLatin1String("NUM"))) {
        return mapInferredScalarType(family, false, false, true, false, false, 0);
    }
    if (t.contains(QLatin1String("DATE")) || t.contains(QLatin1String("TIME")))
        return mapInferredScalarType(family, false, false, false, true, false, 0);
    if (t.contains(QLatin1String("CLOB")) || t == QLatin1String("TEXT") ||
        t.contains(QLatin1String("MAX"))) {
        return mapStringType(family, 5000);
    }
    return {};
}

} // namespace

NavDropFileKind classifyNavDropFileKind(const QString &path) {
    const QString suffix = QFileInfo(path.trimmed()).suffix().toLower();
    if (suffix == QLatin1String("sql"))
        return NavDropFileKind::SqlScript;
    if (suffix == QLatin1String("csv") || suffix == QLatin1String("tsv") ||
        suffix == QLatin1String("xlsx") || suffix == QLatin1String("json") ||
        suffix == QLatin1String("jsonl") || suffix == QLatin1String("ndjson") ||
        suffix == QLatin1String("parquet") || suffix == QLatin1String("pq")) {
        return NavDropFileKind::TabularImport;
    }
    return NavDropFileKind::Unknown;
}

ClassifiedNavDropFiles classifyNavDroppedFiles(const QStringList &paths) {
    ClassifiedNavDropFiles out;
    for (int i = 0; i < int(paths.size()); ++i) {
        const QString path = paths.at(i).trimmed();
        if (path.isEmpty())
            continue;
        const QString suffix = QFileInfo(path).suffix().toLower();
        const NavDropFileKind kind = classifyNavDropFileKind(path);
        if (kind == NavDropFileKind::SqlScript) {
            out.sqlFiles.append(path);
        } else if (kind == NavDropFileKind::TabularImport) {
            out.tabularFiles.append(path);
            if (isDuckDbCompatibleSuffix(suffix))
                out.hasDuckDbFiles = true;
        } else {
            out.unsupportedFiles.append(path);
        }
    }
    return out;
}

bool isRelationalDropTargetNodeKind(const QString &nodeKind) {
    const QString k = nodeKind.trimmed().toLower();
    return k == QLatin1String("database") || k == QLatin1String("schema") ||
           k == QLatin1String("tables") || k == QLatin1String("table") ||
           k == QLatin1String("connection");
}

bool canAcceptNavFileDrop(DatabaseKind driver, const CatalogNode &targetNode, const QStringList &paths) {
    if (paths.isEmpty() || !isRelationalSqlDatabase(driver))
        return false;
    if (!isRelationalDropTargetNodeKind(targetNode.kind))
        return false;
    const ClassifiedNavDropFiles classified = classifyNavDroppedFiles(paths);
    if (driver == DatabaseKind::DuckDb)
        return classified.hasDuckDbFiles || !classified.sqlFiles.isEmpty();
    return !classified.sqlFiles.isEmpty() || !classified.tabularFiles.isEmpty();
}

QString inferSqlColumnTypeForResult(const QueryResult &result, int colIndex, DatabaseKind kind) {
    const DialectFamily family = classifyDialectFamily(kind);
    if (colIndex < 0)
        return mapStringType(family, 255);

    const int rowLimit = qMin(int(result.rows.size()), kMaxTypeSampleRows);
    bool sawBool = false;
    bool sawInt = false;
    bool sawDouble = false;
    bool sawDateTime = false;
    bool sawString = false;
    bool sawAnyNonNull = false;
    int maxLen = 0;

    for (int r = 0; r < rowLimit; ++r) {
        const auto &row = result.rows.at(r);
        if (colIndex >= int(row.size()))
            continue;
        const QVariant &v = row.at(colIndex);
        if (!v.isValid() || v.isNull())
            continue;
        sawAnyNonNull = true;

        const int ut = v.userType();
        if (ut == QMetaType::Bool) {
            sawBool = true;
            maxLen = qMax(maxLen, 5);
            continue;
        }
        if (ut == QMetaType::Int || ut == QMetaType::UInt ||
            ut == QMetaType::LongLong || ut == QMetaType::ULongLong) {
            sawInt = true;
            maxLen = qMax(maxLen, int(v.toString().size()));
            continue;
        }
        if (ut == QMetaType::Double || ut == QMetaType::Float) {
            sawDouble = true;
            maxLen = qMax(maxLen, int(v.toString().size()));
            continue;
        }
        if (ut == QMetaType::QDateTime || ut == QMetaType::QDate) {
            sawDateTime = true;
            maxLen = qMax(maxLen, 26);
            continue;
        }

        const QString str = v.toString();
        maxLen = qMax(maxLen, int(str.size()));
        const QString trimmed = str.trimmed();
        if (trimmed.isEmpty()) {
            sawString = true;
        } else if (trimmed.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0 ||
                   trimmed.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0) {
            sawBool = true;
        } else if (looksLikeIntegerString(trimmed)) {
            sawInt = true;
        } else if (looksLikeDoubleString(trimmed)) {
            sawDouble = true;
        } else if (looksLikeIsoDateOrDateTime(trimmed)) {
            sawDateTime = true;
        } else {
            sawString = true;
        }
    }

    if (!sawAnyNonNull && colIndex < int(result.columnTypes.size())) {
        const QString hinted = inferFromDeclaredTypeHint(result.columnTypes.at(colIndex), family);
        if (!hinted.isEmpty())
            return hinted;
    }

    return mapInferredScalarType(family, sawBool, sawInt, sawDouble, sawDateTime, sawString, maxLen);
}

QString buildCtasSql(const QString &sourceSelectSql,
                     DatabaseKind kind,
                     const QString &schema,
                     const QString &tableName) {
    const QString cleanedSelect = stripTrailingSemicolons(sourceSelectSql);
    const QString trimmedTable = tableName.trimmed();
    if (cleanedSelect.isEmpty() || trimmedTable.isEmpty())
        return {};

    const DialectFamily family = classifyDialectFamily(kind);
    const QString qualified = qualifiedTableIdentifier(schema, trimmedTable, kind);
    if (family == DialectFamily::SqlServer) {
        return QStringLiteral("SELECT * INTO %1 FROM (\n%2\n) AS q;").arg(qualified, cleanedSelect);
    }
    if (family == DialectFamily::Oracle) {
        return QStringLiteral("CREATE TABLE %1 AS SELECT * FROM (\n%2\n) q;").arg(qualified, cleanedSelect);
    }
    return QStringLiteral("CREATE TABLE %1 AS SELECT * FROM (\n%2\n) AS q;").arg(qualified, cleanedSelect);
}

SaveResultTablePlan buildSaveResultTablePlan(const QueryResult &result,
                                             const QString &sourceSelectSql,
                                             DatabaseKind kind,
                                             const SaveResultTableOptions &opts) {
    SaveResultTablePlan plan;
    const QString trimmedTable = opts.tableName.trimmed();
    if (trimmedTable.isEmpty()) {
        plan.error = quesail::trText(QStringLiteral("请输入目标表名。"));
        return plan;
    }

    const DialectFamily family = classifyDialectFamily(kind);
    const QString qualified = qualifiedTableIdentifier(opts.schema, trimmedTable, kind);

    if (opts.mode == SaveResultTableMode::CreateTableAsSelect) {
        const QString cleanedSelect = stripTrailingSemicolons(sourceSelectSql);
        if (cleanedSelect.isEmpty()) {
            plan.error = quesail::trText(QStringLiteral("缺少源 SELECT SQL，无法生成 CTAS 语句。"));
            return plan;
        }
        plan.createTableSql = buildCtasSql(cleanedSelect, kind, opts.schema, trimmedTable);
        plan.inferredColumns = normalizeColumnNames(result.columns);
        for (int i = 0; i < int(plan.inferredColumns.size()); ++i)
            plan.inferredTypes.append(inferSqlColumnTypeForResult(result, i, kind));

        QStringList scriptParts;
        if (opts.dropIfExists)
            scriptParts.append(QStringLiteral("DROP TABLE IF EXISTS %1;").arg(qualified));
        scriptParts.append(plan.createTableSql);
        plan.fullScript = scriptParts.join(QLatin1Char('\n'));
        plan.valid = true;
        return plan;
    }

    if (result.columns.isEmpty()) {
        plan.error = quesail::trText(QStringLiteral("当前结果集没有列信息，无法生成建表 SQL。"));
        return plan;
    }

    plan.inferredColumns = normalizeColumnNames(result.columns);
    QStringList columnDefs;
    columnDefs.reserve(int(plan.inferredColumns.size()));
    for (int i = 0; i < int(plan.inferredColumns.size()); ++i) {
        const QString colType = inferSqlColumnTypeForResult(result, i, kind);
        plan.inferredTypes.append(colType);
        columnDefs.append(QStringLiteral("    %1 %2")
                              .arg(quoteIdentifier(plan.inferredColumns.at(i), kind), colType));
    }

    plan.createTableSql = QStringLiteral("CREATE TABLE %1 (\n%2\n);")
                              .arg(qualified, columnDefs.join(QStringLiteral(",\n")));

    const int maxRows = qBound(0, opts.maxInsertRows, kMaxAllowedInsertRows);
    const int totalRows = int(result.rows.size());
    if (opts.includeData && totalRows > 0 && maxRows > 0) {
        const int emitCount = qMin(totalRows, maxRows);
        plan.truncated = totalRows > maxRows;
        plan.rowCount = emitCount;

        QStringList quotedCols;
        quotedCols.reserve(int(plan.inferredColumns.size()));
        for (int c = 0; c < int(plan.inferredColumns.size()); ++c)
            quotedCols.append(quoteIdentifier(plan.inferredColumns.at(c), kind));
        const QString colList = quotedCols.join(QStringLiteral(", "));

        QStringList insertLines;
        insertLines.reserve(emitCount);
        for (int r = 0; r < emitCount; ++r) {
            const auto &row = result.rows.at(r);
            QStringList vals;
            vals.reserve(int(plan.inferredColumns.size()));
            for (int c = 0; c < int(plan.inferredColumns.size()); ++c) {
                const QVariant cell = c < int(row.size()) ? row.at(c) : QVariant();
                vals.append(formatInsertCell(kind, family, cell));
            }
            insertLines.append(QStringLiteral("INSERT INTO %1 (%2) VALUES (%3);")
                                   .arg(qualified, colList, vals.join(QStringLiteral(", "))));
        }
        plan.insertSql = insertLines.join(QLatin1Char('\n'));
    }

    QStringList scriptParts;
    if (opts.wrapInTransaction) {
        const QString beginStmt = beginTransactionSql(family);
        if (!beginStmt.isEmpty())
            scriptParts.append(beginStmt);
    }
    if (opts.dropIfExists)
        scriptParts.append(QStringLiteral("DROP TABLE IF EXISTS %1;").arg(qualified));
    scriptParts.append(plan.createTableSql);
    if (!plan.insertSql.isEmpty())
        scriptParts.append(plan.insertSql);
    if (opts.wrapInTransaction) {
        if (family != DialectFamily::Oracle || !plan.insertSql.isEmpty())
            scriptParts.append(QStringLiteral("COMMIT;"));
    }

    plan.fullScript = scriptParts.join(QStringLiteral("\n\n"));
    plan.valid = true;
    return plan;
}

QVector<SavedExportPreset> loadExportPresetsFromJson(const QByteArray &jsonBytes) {
    QVector<SavedExportPreset> out;
    if (jsonBytes.trimmed().isEmpty())
        return out;

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || doc.isNull())
        return out;

    QJsonArray items;
    if (doc.isArray()) {
        items = doc.array();
    } else if (doc.isObject()) {
        const QJsonValue val = doc.object().value(QStringLiteral("presets"));
        if (val.isArray())
            items = val.toArray();
    }

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonValue entry = items.at(i);
        if (!entry.isObject())
            continue;
        SavedExportPreset preset = parseSavedExportPreset(entry.toObject());
        preset.name = preset.name.trimmed();
        if (preset.name.isEmpty())
            continue;
        out = upsertExportPreset(out, preset);
    }
    return out;
}

QByteArray saveExportPresetsToJson(const QVector<SavedExportPreset> &presets) {
    QJsonArray arr;
    for (int i = 0; i < int(presets.size()); ++i) {
        SavedExportPreset copy = presets.at(i);
        copy.name = copy.name.trimmed();
        if (copy.name.isEmpty())
            continue;
        arr.append(serializeSavedExportPreset(copy));
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("presets"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

QVector<SavedExportPreset> upsertExportPreset(QVector<SavedExportPreset> presets,
                                              const SavedExportPreset &preset) {
    const QString trimmedName = preset.name.trimmed();
    if (trimmedName.isEmpty())
        return presets;
    SavedExportPreset normalized = preset;
    normalized.name = trimmedName;
    for (int i = 0; i < int(presets.size()); ++i) {
        if (presets.at(i).name.trimmed().compare(trimmedName, Qt::CaseInsensitive) == 0) {
            presets[i] = normalized;
            return presets;
        }
    }
    presets.append(normalized);
    return presets;
}

QVector<SavedExportPreset> removeExportPreset(QVector<SavedExportPreset> presets,
                                              const QString &presetName) {
    const QString target = presetName.trimmed();
    if (target.isEmpty())
        return presets;
    QVector<SavedExportPreset> remaining;
    remaining.reserve(int(presets.size()));
    for (int i = 0; i < int(presets.size()); ++i) {
        if (presets.at(i).name.trimmed().compare(target, Qt::CaseInsensitive) != 0)
            remaining.append(presets.at(i));
    }
    return remaining;
}

} // namespace quesail
