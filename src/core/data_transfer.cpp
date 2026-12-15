#include "quesail/data_transfer.hpp"
#include "quesail/i18n.hpp"

#include "quesail/catalog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/migration_ir.hpp"
#include "quesail/sql.hpp"
#include "table_design_internal.hpp"

#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QTime>
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>

namespace quesail {
namespace {

using K = DatabaseKind;

bool isPostgresFamily(DatabaseKind kind) {
    return usesPostgresCompatibleSql(kind) || isDistributedPostgres(kind) ||
           usesPostgresCatalogDdl(kind) || kind == K::Doltgres;
}

bool isSqliteFamily(DatabaseKind kind) {
    return kind == K::SQLite || usesRemoteSqliteDialect(kind);
}

bool isOracleFamily(DatabaseKind kind) {
    return usesOracleSql(kind) || kind == K::YashanDb;
}

QString effectiveSchemaName(const ConnectionProfile &profile, const QString &schema) {
    const QString trimmed = schema.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    if (isMySqlFamily(profile.driver))
        return profile.database;
    if (isSqliteFamily(profile.driver))
        return QStringLiteral("main");
    return {};
}

ConnectionProfile scopedProfileForSchema(const ConnectionProfile &profile, const QString &schema) {
    ConnectionProfile scoped = profile;
    if (isMySqlFamily(scoped.driver) && !schema.trimmed().isEmpty())
        scoped.database = schema.trimmed();
    scoped.advanced.initialSql.clear();
    return scoped;
}

enum class CanonType {
    Unknown,
    Bool,
    TinyInt,
    SmallInt,
    Int,
    BigInt,
    Decimal,
    Float,
    Double,
    Char,
    VarChar,
    Text,
    Clob,
    Blob,
    Date,
    Time,
    DateTime,
    Timestamp,
    Json,
    Uuid
};

struct ParsedSqlType {
    CanonType kind = CanonType::Unknown;
    int lengthOrPrecision = -1;
    int scale = -1;
    bool withTimeZone = false;
    bool maxLength = false;
};

ParsedSqlType parseSqlType(const QString &rawType, DatabaseKind sourceKind) {
    ParsedSqlType out;
    QString work = rawType.simplified();
    if (work.isEmpty())
        return out;

    const QString upper = work.toUpper();
    if (upper.contains(QStringLiteral("WITH TIME ZONE")) || upper == QLatin1String("TIMESTAMPTZ") ||
        upper.startsWith(QStringLiteral("TIMESTAMPTZ(")) || upper == QLatin1String("DATETIMEOFFSET")) {
        out.withTimeZone = true;
    }

    // Strip trailing modifiers like UNSIGNED, ZEROFILL, WITH [LOCAL] TIME ZONE, WITHOUT TIME ZONE.
    QString clean = upper;
    clean.remove(QRegularExpression(QStringLiteral("\\b(?:UNSIGNED|SIGNED|ZEROFILL)\\b")));
    clean.remove(QRegularExpression(QStringLiteral("\\bWITH\\s+(?:LOCAL\\s+)?TIME\\s+ZONE\\b")));
    clean.remove(QRegularExpression(QStringLiteral("\\bWITHOUT\\s+TIME\\s+ZONE\\b")));
    clean = clean.simplified();

    QString base = clean;
    const int openParen = clean.indexOf(QLatin1Char('('));
    if (openParen >= 0) {
        const int closeParen = clean.indexOf(QLatin1Char(')'), openParen);
        base = clean.left(openParen).trimmed();
        if (closeParen > openParen) {
            const QString inside = clean.mid(openParen + 1, closeParen - openParen - 1).trimmed();
            if (inside == QLatin1String("MAX")) {
                out.maxLength = true;
            } else {
                const QStringList parts = inside.split(QLatin1Char(','), Qt::SkipEmptyParts);
                if (!parts.isEmpty()) {
                    bool ok1 = false;
                    // Strip Oracle CHAR/BYTE qualifier such as VARCHAR2(100 CHAR).
                    const QString firstArg = parts[0].trimmed().section(QLatin1Char(' '), 0, 0);
                    const int v1 = firstArg.toInt(&ok1);
                    if (ok1 && v1 >= 0)
                        out.lengthOrPrecision = v1;
                }
                if (parts.size() >= 2) {
                    bool ok2 = false;
                    const int v2 = parts[1].trimmed().toInt(&ok2);
                    if (ok2)
                        out.scale = v2;
                }
            }
        }
    }

    // Normalize common multi-word aliases.
    if (base == QLatin1String("CHARACTER VARYING"))
        base = QStringLiteral("VARCHAR");
    else if (base == QLatin1String("NATIONAL CHARACTER VARYING") || base == QLatin1String("NVARCHAR VARYING"))
        base = QStringLiteral("NVARCHAR");
    else if (base == QLatin1String("CHARACTER") || base == QLatin1String("NATIONAL CHARACTER"))
        base = QStringLiteral("CHAR");
    else if (base == QLatin1String("DOUBLE PRECISION") || base == QLatin1String("FLOAT8") ||
             base == QLatin1String("BINARY_DOUBLE"))
        base = QStringLiteral("DOUBLE");
    else if (base == QLatin1String("FLOAT4") || base == QLatin1String("BINARY_FLOAT"))
        base = QStringLiteral("REAL");

    if (base == QLatin1String("BOOLEAN") || base == QLatin1String("BOOL")) {
        out.kind = CanonType::Bool;
    } else if (base == QLatin1String("BIT")) {
        out.kind = (out.lengthOrPrecision <= 1) ? CanonType::Bool : CanonType::Blob;
    } else if (base == QLatin1String("TINYINT") || base == QLatin1String("INT1")) {
        if ((isMySqlFamily(sourceKind) || sourceKind == K::Unknown) && out.lengthOrPrecision == 1)
            out.kind = CanonType::Bool;
        else
            out.kind = CanonType::TinyInt;
    } else if (base == QLatin1String("SMALLINT") || base == QLatin1String("INT2") ||
               base == QLatin1String("SMALLSERIAL")) {
        out.kind = CanonType::SmallInt;
    } else if (base == QLatin1String("INT") || base == QLatin1String("INTEGER") ||
               base == QLatin1String("INT4") || base == QLatin1String("MEDIUMINT") ||
               base == QLatin1String("SERIAL") || base == QLatin1String("PLS_INTEGER") ||
               base == QLatin1String("BINARY_INTEGER")) {
        out.kind = CanonType::Int;
    } else if (base == QLatin1String("BIGINT") || base == QLatin1String("INT8") ||
               base == QLatin1String("BIGSERIAL")) {
        out.kind = CanonType::BigInt;
    } else if (base == QLatin1String("NUMBER") && isOracleFamily(sourceKind)) {
        if (out.lengthOrPrecision == 1 && out.scale <= 0) {
            out.kind = CanonType::Bool;
        } else if (out.lengthOrPrecision > 0 && out.scale == 0) {
            if (out.lengthOrPrecision <= 4)
                out.kind = CanonType::SmallInt;
            else if (out.lengthOrPrecision <= 10)
                out.kind = CanonType::Int;
            else if (out.lengthOrPrecision <= 19)
                out.kind = CanonType::BigInt;
            else
                out.kind = CanonType::Decimal;
        } else {
            out.kind = CanonType::Decimal;
        }
    } else if (base == QLatin1String("DECIMAL") || base == QLatin1String("NUMERIC") ||
               base == QLatin1String("DEC") || base == QLatin1String("NUMBER")) {
        out.kind = CanonType::Decimal;
    } else if (base == QLatin1String("REAL")) {
        out.kind = CanonType::Float;
    } else if (base == QLatin1String("FLOAT")) {
        if (out.lengthOrPrecision > 24)
            out.kind = CanonType::Double;
        else
            out.kind = CanonType::Float;
    } else if (base == QLatin1String("DOUBLE")) {
        out.kind = CanonType::Double;
    } else if (base == QLatin1String("CHAR") || base == QLatin1String("NCHAR")) {
        out.kind = CanonType::Char;
    } else if (base == QLatin1String("VARCHAR") || base == QLatin1String("NVARCHAR") ||
               base == QLatin1String("VARCHAR2") || base == QLatin1String("NVARCHAR2")) {
        out.kind = out.maxLength ? CanonType::Text : CanonType::VarChar;
    } else if (base == QLatin1String("TEXT") || base == QLatin1String("TINYTEXT") ||
               base == QLatin1String("MEDIUMTEXT") || base == QLatin1String("LONGTEXT") ||
               base == QLatin1String("NTEXT") || base == QLatin1String("LONG")) {
        out.kind = CanonType::Text;
    } else if (base == QLatin1String("CLOB") || base == QLatin1String("NCLOB")) {
        out.kind = CanonType::Clob;
    } else if (base == QLatin1String("BLOB") || base == QLatin1String("TINYBLOB") ||
               base == QLatin1String("MEDIUMBLOB") || base == QLatin1String("LONGBLOB") ||
               base == QLatin1String("BYTEA") || base == QLatin1String("BINARY") ||
               base == QLatin1String("VARBINARY") || base == QLatin1String("IMAGE") ||
               base == QLatin1String("RAW") || base == QLatin1String("LONG RAW")) {
        out.kind = CanonType::Blob;
    } else if (base == QLatin1String("DATE")) {
        out.kind = CanonType::Date;
    } else if (base == QLatin1String("TIME") || base == QLatin1String("TIMETZ")) {
        out.kind = CanonType::Time;
    } else if (base == QLatin1String("DATETIME") || base == QLatin1String("DATETIME2") ||
               base == QLatin1String("SMALLDATETIME")) {
        out.kind = CanonType::DateTime;
    } else if (base == QLatin1String("TIMESTAMP") || base == QLatin1String("TIMESTAMPTZ") ||
               base == QLatin1String("DATETIMEOFFSET")) {
        out.kind = CanonType::Timestamp;
    } else if (base == QLatin1String("JSON") || base == QLatin1String("JSONB")) {
        out.kind = CanonType::Json;
    } else if (base == QLatin1String("UUID") || base == QLatin1String("UNIQUEIDENTIFIER")) {
        out.kind = CanonType::Uuid;
    }

    return out;
}

QString formatDecimal(const QString &keyword, int precision, int scale, int defaultPrecision, int defaultScale) {
    if (precision > 0) {
        if (scale >= 0)
            return QStringLiteral("%1(%2,%3)").arg(keyword).arg(precision).arg(scale);
        return QStringLiteral("%1(%2)").arg(keyword).arg(precision);
    }
    if (defaultPrecision > 0)
        return QStringLiteral("%1(%2,%3)").arg(keyword).arg(defaultPrecision).arg(defaultScale);
    return keyword;
}

QString sanitizeDefaultExpression(const QString &expr, DatabaseKind sourceKind, DatabaseKind targetKind,
                                  const QString &colName, QStringList &warnings) {
    const QString trimmed = expr.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (sourceKind == targetKind)
        return trimmed;
    const DefaultExprIR ir = parseDefaultExprToIr(trimmed, sourceKind);
    return renderDefaultExprFromIr(ir, targetKind, colName, &warnings);
}

QStringList extractForeignKeyTargets(const TableDefinition &table) {
    QStringList targets;
    QSet<QString> seen;
    for (const auto &obj : table.objects) {
        if (obj.kind != TableObjectKind::ForeignKey || obj.referenceTable.isEmpty())
            continue;
        const QString key = obj.referenceTable.toCaseFolded();
        if (!seen.contains(key)) {
            seen.insert(key);
            targets.append(obj.referenceTable);
        }
    }
    return targets;
}

void resolveMissingSqliteFkReferenceColumns(QVector<TableDefinition> &tables) {
    QHash<QString, QStringList> pkByTable;
    for (const auto &tbl : tables) {
        QVector<TableColumn> pks;
        for (const auto &col : tbl.columns) {
            if (col.primaryKey > 0)
                pks.push_back(col);
        }
        std::stable_sort(pks.begin(), pks.end(), [](const TableColumn &a, const TableColumn &b) {
            return a.primaryKey < b.primaryKey;
        });
        QStringList pkNames;
        pkNames.reserve(pks.size());
        for (const auto &pk : pks)
            pkNames.append(pk.name);
        pkByTable.insert(tbl.node.object.toCaseFolded(), pkNames);
    }

    for (auto &tbl : tables) {
        for (auto &obj : tbl.objects) {
            if (obj.kind != TableObjectKind::ForeignKey || obj.referenceTable.isEmpty())
                continue;
            const bool hasEmpty = std::any_of(obj.referenceColumns.cbegin(), obj.referenceColumns.cend(),
                                              [](const QString &col) { return col.trimmed().isEmpty(); });
            if (obj.referenceColumns.isEmpty() || hasEmpty) {
                const QStringList pkNames = pkByTable.value(obj.referenceTable.toCaseFolded());
                if (!pkNames.isEmpty() && pkNames.size() == obj.columns.size())
                    obj.referenceColumns = pkNames;
            }
        }
    }
}

void topologicalSortTablePlans(QVector<DataTransferTablePlan> &plans, QStringList &warnings) {
    if (plans.size() <= 1)
        return;

    QHash<QString, int> nameToIndex;
    for (int i = 0; i < plans.size(); ++i)
        nameToIndex.insert(plans[i].sourceTable.object.toCaseFolded(), i);

    QVector<int> inDegree(plans.size(), 0);
    QVector<QVector<int>> dependents(plans.size());

    for (int i = 0; i < plans.size(); ++i) {
        QSet<int> parents;
        for (const QString &ref : plans[i].foreignKeyTargets) {
            const int parentIdx = nameToIndex.value(ref.toCaseFolded(), -1);
            if (parentIdx >= 0 && parentIdx != i && !parents.contains(parentIdx)) {
                parents.insert(parentIdx);
                dependents[parentIdx].push_back(i);
                ++inDegree[i];
            }
        }
    }

    auto byName = [&](int a, int b) {
        return plans[a].sourceTable.object.compare(plans[b].sourceTable.object, Qt::CaseInsensitive) < 0;
    };

    QVector<int> ready;
    for (int i = 0; i < plans.size(); ++i) {
        if (inDegree[i] == 0)
            ready.push_back(i);
    }
    std::sort(ready.begin(), ready.end(), byName);

    QVector<int> ordered;
    ordered.reserve(plans.size());
    QVector<bool> visited(plans.size(), false);

    while (!ready.isEmpty()) {
        const int u = ready.front();
        ready.removeFirst();
        if (visited[u])
            continue;
        visited[u] = true;
        ordered.push_back(u);
        for (int v : dependents[u]) {
            if (--inDegree[v] == 0) {
                ready.push_back(v);
                std::sort(ready.begin(), ready.end(), byName);
            }
        }
    }

    if (ordered.size() < plans.size()) {
        warnings << QStringLiteral("检测到循环外键依赖，已按确定性顺序排列部分表的迁移顺序");
        QVector<int> remaining;
        for (int i = 0; i < plans.size(); ++i) {
            if (!visited[i])
                remaining.push_back(i);
        }
        std::sort(remaining.begin(), remaining.end(), byName);
        for (int idx : remaining)
            ordered.push_back(idx);
    }

    QVector<DataTransferTablePlan> sorted;
    sorted.reserve(plans.size());
    for (int idx : ordered)
        sorted.push_back(std::move(plans[idx]));
    plans = std::move(sorted);
}

QString formatSqlLiteral(const QVariant &value, DatabaseKind driver) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::Bool) {
        if (isPostgresFamily(driver) || driver == K::DuckDb)
            return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
        return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    }
    if (value.userType() == QMetaType::Int || value.userType() == QMetaType::LongLong ||
        value.userType() == QMetaType::UInt || value.userType() == QMetaType::ULongLong) {
        return QString::number(value.toLongLong());
    }
    if (value.userType() == QMetaType::Double)
        return QString::number(value.toDouble(), 'g', 17);
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray hex = value.toByteArray().toHex();
        if (isSqliteFamily(driver) || isMySqlFamily(driver))
            return QStringLiteral("X'%1'").arg(QString::fromLatin1(hex));
        if (isPostgresFamily(driver))
            return QStringLiteral("'\\x%1'").arg(QString::fromLatin1(hex));
        if (driver == K::SQLServer)
            return QStringLiteral("0x%1").arg(QString::fromLatin1(hex));
        return QStringLiteral("'%1'").arg(QString::fromLatin1(hex));
    }
    QString text;
    if (value.userType() == QMetaType::QDateTime)
        text = value.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    else if (value.userType() == QMetaType::QDate)
        text = value.toDate().toString(QStringLiteral("yyyy-MM-dd"));
    else if (value.userType() == QMetaType::QTime)
        text = value.toTime().toString(QStringLiteral("HH:mm:ss"));
    else
        text = value.toString();

    if (isMySqlFamily(driver))
        text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("'") + text + QStringLiteral("'");
}

QVariant normalizeValueForTarget(const QVariant &value, const TableColumn &targetCol, DatabaseKind targetKind) {
    if (!value.isValid() || value.isNull())
        return {};
    if (value.userType() == QMetaType::QDateTime)
        return value.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (value.userType() == QMetaType::QDate)
        return value.toDate().toString(QStringLiteral("yyyy-MM-dd"));
    if (value.userType() == QMetaType::QTime)
        return value.toTime().toString(QStringLiteral("HH:mm:ss"));

    const QString upperType = targetCol.type.trimmed().toUpper();
    if (value.userType() == QMetaType::Bool) {
        if (isPostgresFamily(targetKind) || targetKind == K::DuckDb)
            return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        if (upperType == QLatin1String("TEXT") || upperType.startsWith(QLatin1String("VARCHAR")))
            return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        return value.toBool() ? 1 : 0;
    }
    return value;
}

bool supportsMultiRowInsert(DatabaseKind kind) {
    return isSqliteFamily(kind) || isMySqlFamily(kind) || isPostgresFamily(kind) || kind == K::DuckDb;
}

bool targetTableExists(Database &dstDb, const ConnectionProfile &target, const CatalogNode &node,
                       const Cancellation &cancel) {
    const QString qualified = tableQualifiedName(target, node);
    try {
        const QueryResult probe = dstDb.execute(QStringLiteral("SELECT 1 FROM ") + qualified + QStringLiteral(" WHERE 1=0"),
                                                {1, 4096, 1024}, cancel);
        if (probe.cancelled || (cancel && cancel->load()))
            throw std::runtime_error("迁移已取消");
        return probe.error.isEmpty();
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw std::runtime_error("迁移已取消");
        return false;
    }
}

// The plan starts with the source schema. For existing tables the destination
// may compute a mapped column even when the source stores an ordinary value.
QString generatedColumnKey(QString column, K driver) {
    if (isMySqlFamily(driver)) return column.toCaseFolded();
    // SQLite identifier folding only affects ASCII.
    for (int i = 0; i < column.size(); ++i)
        if (column.at(i) >= 'A' && column.at(i) <= 'Z') column[i] = column.at(i).toLower();
    return column;
}

QSet<QString> generatedTargetColumns(Database &db, const ConnectionProfile &profile,
                                     const CatalogNode &table, const Cancellation &cancel) {
    QSet<QString> names;
    const auto driver = profile.driver;
    QString query;
    if (driver == K::SQLite) {
        query = "SELECT name FROM pragma_table_xinfo(" + design::lit(table.object, driver) + "," +
                design::lit(effectiveSchemaName(profile, table.schema), driver) + ") WHERE hidden IN (2,3)";
    } else if (isMySqlFamily(driver)) {
        // DEFAULT_GENERATED means a default expression, not a generated column.
        query = "SELECT column_name FROM information_schema.columns WHERE table_schema=" +
                design::lit(effectiveSchemaName(profile, table.database), driver) + " AND table_name=" +
                design::lit(table.object, driver) +
                " AND (extra LIKE '%VIRTUAL GENERATED%' OR extra LIKE '%STORED GENERATED%')";
    } else {
        return names;
    }
    const auto result = design::read(db, query, cancel);
    for (const auto &row : result.rows)
        names.insert(generatedColumnKey(row.value(0).toString(), driver));
    return names;
}

void dropTargetTableIfExists(Database &dstDb, const ConnectionProfile &target, const CatalogNode &node,
                             const Cancellation &cancel) {
    const QString qualified = tableQualifiedName(target, node);
    if (isOracleFamily(target.driver) || target.driver == K::Firebird || target.driver == K::Db2) {
        if (!targetTableExists(dstDb, target, node, cancel))
            return;
        const auto res = dstDb.executeDefinition(QStringLiteral("DROP TABLE ") + qualified, {}, cancel);
        if (res.cancelled || (cancel && cancel->load()))
            throw std::runtime_error("迁移已取消");
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        return;
    }

    const auto res = dstDb.executeDefinition(QStringLiteral("DROP TABLE IF EXISTS ") + qualified, {}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("迁移已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
}

void clearTargetTable(Database &dstDb, const ConnectionProfile &target, const CatalogNode &node,
                      const Cancellation &cancel) {
    const QString qualified = tableQualifiedName(target, node);
    const auto res = dstDb.execute(QStringLiteral("DELETE FROM ") + qualified, {}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("迁移已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
}

qint64 queryTableRowCount(Database &db, const ConnectionProfile &profile, const CatalogNode &node,
                          const Cancellation &cancel) {
    const QString qualified = tableQualifiedName(profile, node);
    const auto res = db.execute(QStringLiteral("SELECT COUNT(*) FROM ") + qualified, {1, 4096, 1024}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("迁移已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    if (res.rows.isEmpty() || res.rows.front().isEmpty())
        return 0;
    return res.rows.front().front().toLongLong();
}

QStringList buildOrderByColumns(const TableDefinition &def, DatabaseKind kind) {
    QVector<TableColumn> pkCols;
    for (const auto &col : def.columns) {
        if (col.primaryKey > 0)
            pkCols.push_back(col);
    }
    std::stable_sort(pkCols.begin(), pkCols.end(), [](const TableColumn &a, const TableColumn &b) {
        return a.primaryKey < b.primaryKey;
    });

    QStringList order;
    if (!pkCols.isEmpty()) {
        for (const auto &pk : pkCols)
            order.append(quoteIdentifier(pk.name, kind));
        return order;
    }

    if (isSqliteFamily(kind) && !def.withoutRowid) {
        order.append(QStringLiteral("_rowid_"));
        return order;
    }

    for (const auto &col : def.columns) {
        const QString upper = col.type.trimmed().toUpper();
        if (upper.contains(QStringLiteral("BLOB")) || upper.contains(QStringLiteral("CLOB")) ||
            upper.contains(QStringLiteral("BYTEA")) || upper.contains(QStringLiteral("IMAGE")) ||
            upper.contains(QStringLiteral("JSON")) || upper.contains(QStringLiteral("TEXT"))) {
            continue;
        }
        order.append(quoteIdentifier(col.name, kind));
        if (order.size() >= 4)
            break;
    }
    if (order.isEmpty() && kind == K::SQLServer)
        order.append(QStringLiteral("(SELECT NULL)"));
    return order;
}

QString buildPagedSelectSql(const ConnectionProfile &source, const CatalogNode &node,
                            const QStringList &quotedColumns, const QStringList &orderColumns,
                            qint64 offset, int limit) {
    const QString qualified = tableQualifiedName(source, node);
    QString sql = QStringLiteral("SELECT ") + quotedColumns.join(QStringLiteral(", ")) +
                  QStringLiteral(" FROM ") + qualified;
    if (!orderColumns.isEmpty())
        sql += QStringLiteral(" ORDER BY ") + orderColumns.join(QStringLiteral(", "));

    const K k = source.driver;
    if (k == K::SQLServer || k == K::Db2 || k == K::Derby || k == K::HsqlDb || k == K::YashanDb) {
        if (k == K::SQLServer && orderColumns.isEmpty())
            sql += QStringLiteral(" ORDER BY (SELECT NULL)");
        sql += QStringLiteral(" OFFSET %1 ROWS FETCH NEXT %2 ROWS ONLY").arg(offset).arg(limit);
    } else if (isOracleFamily(k) || k == K::Dameng) {
        if (offset > 0) {
            sql = QStringLiteral("SELECT * FROM (SELECT q.*, ROWNUM AS QUESAIL_RN__ FROM (%1) q WHERE ROWNUM <= %2) "
                                 "WHERE QUESAIL_RN__ > %3 ORDER BY QUESAIL_RN__")
                      .arg(sql)
                      .arg(offset + limit)
                      .arg(offset);
        } else {
            sql = QStringLiteral("SELECT * FROM (%1) WHERE ROWNUM <= %2").arg(sql).arg(limit);
        }
    } else if (k == K::Firebird) {
        sql += QStringLiteral(" ROWS %1 TO %2").arg(offset + 1).arg(offset + limit);
    } else {
        sql += QStringLiteral(" LIMIT %1").arg(limit);
        if (offset > 0)
            sql += QStringLiteral(" OFFSET %1").arg(offset);
    }
    return sql;
}

void executeBoundOrLiteral(Database &dstDb, const QString &boundSql, const QVector<QVariant> &args,
                           const QString &literalSql, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("迁移已取消");
    try {
        const QueryResult res = args.isEmpty()
                                    ? dstDb.execute(boundSql, {1, 65536, 4096}, cancel)
                                    : dstDb.executeBound(boundSql, args, {1, 65536, 4096}, cancel);
        if (res.cancelled || (cancel && cancel->load()))
            throw std::runtime_error("迁移已取消");
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        return;
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        if (!msg.contains(QStringLiteral("未实现参数绑定")))
            throw;
    }

    const QueryResult fallback = dstDb.execute(literalSql, {1, 65536, 4096}, cancel);
    if (fallback.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("迁移已取消");
    if (!fallback.error.isEmpty())
        throw std::runtime_error(fallback.error.toStdString());
}

void insertBatchRows(Database &dstDb, const ConnectionProfile &target, const TableDefinition &targetDef,
                     const QVector<TableColumn> &transferCols, const QStringList &quotedCols,
                     const QVector<QVector<QVariant>> &rows, const Cancellation &cancel) {
    if (rows.isEmpty())
        return;

    const QString qualified = tableQualifiedName(target, targetDef.node);
    const QString colList = quotedCols.join(QStringLiteral(", "));
    const K k = target.driver;

    bool useTransaction = false;
    try {
        const auto tx = dstDb.transaction(TransactionAction::Begin, cancel);
        if (tx.cancelled || (cancel && cancel->load()))
            throw std::runtime_error("迁移已取消");
        if (tx.error.isEmpty())
            useTransaction = true;
    } catch (const std::exception &) {
        useTransaction = false;
    }

    bool identityInsertOn = false;
    const bool hasIdentity = std::any_of(transferCols.cbegin(), transferCols.cend(),
                                         [](const TableColumn &c) { return c.autoIncrement; });
    auto cleanupIdentityInsert = [&]() {
        if (identityInsertOn) {
            try {
                dstDb.executeDefinition(QStringLiteral("SET IDENTITY_INSERT ") + qualified + QStringLiteral(" OFF"),
                                        {}, cancellation());
            } catch (...) {
            }
            identityInsertOn = false;
        }
    };

    auto enableIdentityInsert = [&](bool requireSuccess) {
        const QString sql = QStringLiteral("SET IDENTITY_INSERT ") + qualified + QStringLiteral(" ON");
        try {
            const auto result = dstDb.executeDefinition(sql, {}, cancel);
            if (result.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (!result.error.isEmpty())
                throw std::runtime_error(result.error.toStdString());
            identityInsertOn = true;
        } catch (const std::exception &e) {
            if (requireSuccess || (cancel && cancel->load()))
                throw std::runtime_error(QStringLiteral("%1：%2").arg(sql, QString::fromUtf8(e.what())).toStdString());
        }
    };

    try {
        if ((k == K::SQLServer || k == K::Dameng) && hasIdentity)
            enableIdentityInsert(k == K::Dameng);

        auto executeInsertWithIdentityRetry = [&](const QString &boundSql,
                                                  const QVector<QVariant> &args,
                                                  const QString &literalSql) {
            try {
                executeBoundOrLiteral(dstDb, boundSql, args, literalSql, cancel);
            } catch (const std::exception &ex) {
                const QString msg = QString::fromUtf8(ex.what());
                if ((k == K::SQLServer || k == K::Dameng) && !identityInsertOn &&
                    msg.contains(QStringLiteral("IDENTITY_INSERT"), Qt::CaseInsensitive)) {
                    enableIdentityInsert(true);
                    if (identityInsertOn) {
                        executeBoundOrLiteral(dstDb, boundSql, args, literalSql, cancel);
                        return;
                    }
                }
                throw;
            }
        };

        if (supportsMultiRowInsert(k)) {
            const int colsPerRow = qMax(1, transferCols.size());
            const int maxRowsPerStmt = qBound(1, 900 / colsPerRow, 200);
            for (int start = 0; start < rows.size(); start += maxRowsPerStmt) {
                if (cancel && cancel->load())
                    throw std::runtime_error("迁移已取消");
                const int end = qMin(rows.size(), start + maxRowsPerStmt);
                QVector<QVariant> args;
                args.reserve((end - start) * colsPerRow);
                QStringList tuplePlaceholders;
                QStringList tupleLiterals;
                tuplePlaceholders.reserve(end - start);
                tupleLiterals.reserve(end - start);

                for (int r = start; r < end; ++r) {
                    const auto &row = rows[r];
                    QStringList rowPh;
                    QStringList rowLit;
                    rowPh.reserve(colsPerRow);
                    rowLit.reserve(colsPerRow);
                    for (int c = 0; c < transferCols.size(); ++c) {
                        const QVariant rawVal = (c < row.size()) ? row[c] : QVariant{};
                        const QVariant normVal = normalizeValueForTarget(rawVal, transferCols[c], k);
                        rowPh.append(bindDataColumn(args, normVal, k, transferCols[c]));
                        rowLit.append(formatSqlLiteral(normVal, k));
                    }
                    tuplePlaceholders.append(QStringLiteral("(") + rowPh.join(QStringLiteral(", ")) + QStringLiteral(")"));
                    tupleLiterals.append(QStringLiteral("(") + rowLit.join(QStringLiteral(", ")) + QStringLiteral(")"));
                }

                const QString boundSql = QStringLiteral("INSERT INTO %1 (%2) VALUES %3")
                                             .arg(qualified, colList, tuplePlaceholders.join(QStringLiteral(", ")));
                const QString literalSql = QStringLiteral("INSERT INTO %1 (%2) VALUES %3")
                                               .arg(qualified, colList, tupleLiterals.join(QStringLiteral(", ")));
                executeInsertWithIdentityRetry(boundSql, args, literalSql);
            }
        } else {
            for (const auto &row : rows) {
                if (cancel && cancel->load())
                    throw std::runtime_error("迁移已取消");
                QVector<QVariant> args;
                args.reserve(transferCols.size());
                QStringList rowPh;
                QStringList rowLit;
                rowPh.reserve(transferCols.size());
                rowLit.reserve(transferCols.size());
                for (int c = 0; c < transferCols.size(); ++c) {
                    const QVariant rawVal = (c < row.size()) ? row[c] : QVariant{};
                    const QVariant normVal = normalizeValueForTarget(rawVal, transferCols[c], k);
                    rowPh.append(bindDataColumn(args, normVal, k, transferCols[c]));
                    rowLit.append(formatSqlLiteral(normVal, k));
                }
                const QString boundSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                             .arg(qualified, colList, rowPh.join(QStringLiteral(", ")));
                const QString literalSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                               .arg(qualified, colList, rowLit.join(QStringLiteral(", ")));
                executeInsertWithIdentityRetry(boundSql, args, literalSql);
            }
        }

        cleanupIdentityInsert();
        if (useTransaction) {
            const auto commitRes = dstDb.transaction(TransactionAction::Commit, cancel);
            if (commitRes.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (!commitRes.error.isEmpty())
                throw std::runtime_error(commitRes.error.toStdString());
            useTransaction = false;
        }
    } catch (...) {
        cleanupIdentityInsert();
        if (useTransaction) {
            try {
                dstDb.transaction(TransactionAction::Rollback, cancellation());
            } catch (...) {
            }
        }
        throw;
    }
}

const ColumnTypeMapping *findColumnMappingFor(const DataTransferTablePlan &tp, int idx, const TableColumn &col) {
    const auto &mappings = tp.columnMappings;
    if (idx >= 0 && idx < mappings.size()) {
        const auto &m = mappings[idx];
        const QString effTarget = m.effectiveTargetColumnName();
        if (effTarget.compare(col.name, Qt::CaseInsensitive) == 0 ||
            m.columnName.compare(col.name, Qt::CaseInsensitive) == 0 ||
            (!col.originalName.isEmpty() && m.columnName.compare(col.originalName, Qt::CaseInsensitive) == 0)) {
            return &m;
        }
    }
    for (const auto &m : mappings) {
        const QString effTarget = m.effectiveTargetColumnName();
        if (!effTarget.isEmpty() && effTarget.compare(col.name, Qt::CaseInsensitive) == 0)
            return &m;
        if (!col.originalName.isEmpty() && m.columnName.compare(col.originalName, Qt::CaseInsensitive) == 0)
            return &m;
        if (m.columnName.compare(col.name, Qt::CaseInsensitive) == 0)
            return &m;
    }
    if (idx >= 0 && idx < mappings.size() && mappings.size() == tp.targetDefinition.columns.size())
        return &mappings[idx];
    return nullptr;
}

QString writableColumnName(const DataTransferTablePlan &tp, int position,
                           const QSet<QString> &generated, K driver) {
    const auto &col = tp.targetDefinition.columns[position];
    if (!col.generatedExpression.isEmpty()) return {};
    const auto *cm = findColumnMappingFor(tp, position, col);
    auto name = cm ? cm->effectiveTargetColumnName() : QString();
    if (name.isEmpty()) name = col.name;
    if (!generated.isEmpty() && generated.contains(generatedColumnKey(name, driver))) return {};
    return name;
}

TableDefinition resolveEffectiveTargetDefinition(const DataTransferTablePlan &tp,
                                               DatabaseKind targetKind,
                                               bool *defChangedOut = nullptr) {
    TableDefinition def = tp.targetDefinition;
    QHash<QString, QString> renamedCols;
    QHash<QString, QString> renamedIndexColumns;
    bool changed = false;

    for (int i = 0; i < def.columns.size(); ++i) {
        auto &col = def.columns[i];
        const ColumnTypeMapping *cm = findColumnMappingFor(tp, i, col);
        if (!cm)
            continue;
        const QString effName = cm->effectiveTargetColumnName().trimmed();
        if (!effName.isEmpty()) {
            if (!cm->columnName.trimmed().isEmpty() &&
                effName.compare(cm->columnName.trimmed(), Qt::CaseSensitive) != 0) {
                renamedCols.insert(cm->columnName.trimmed().toCaseFolded(), effName);
            }
            if (col.name != effName) {
                renamedCols.insert(col.name.toCaseFolded(), effName);
                renamedIndexColumns.insert(col.name.toCaseFolded(), effName);
                col.name = effName;
                changed = true;
            }
        }
        if (!cm->targetType.trimmed().isEmpty() && col.type != cm->targetType.trimmed()) {
            col.type = cm->targetType.trimmed();
            changed = true;
        }
    }

    if (!renamedCols.isEmpty()) {
        for (auto &tobj : def.objects) {
            if (tobj.kind == TableObjectKind::Index && tobj.migrationIssue.isEmpty()) {
                if (auto keys = parseIndexKeysToIr(tobj, targetKind); keys && !renamedIndexColumns.isEmpty()) {
                    tobj.columns.clear();
                    for (auto &key : *keys) {
                        key.column = renamedIndexColumns.value(key.column.toCaseFolded(), key.column);
                        tobj.columns.append(key.column);
                    }
                    tobj.expression = renderIndexKeysFromIr(*keys, targetKind);
                }
                continue;
            }
            for (QString &c : tobj.columns) {
                const auto it = renamedCols.constFind(c.toCaseFolded());
                if (it != renamedCols.constEnd())
                    c = it.value();
            }
        }
    }

    if (defChangedOut)
        *defChangedOut = changed;
    return def;
}

QString resolveEffectiveCreateTableDdl(const ConnectionProfile &scopedDst, const DataTransferTablePlan &tp) {
    bool defsDiffer = false;
    const TableDefinition effectiveDef = resolveEffectiveTargetDefinition(tp, scopedDst.driver, &defsDiffer);
    if (tp.createTableDdl.trimmed().isEmpty() || defsDiffer)
        return createTableSql(scopedDst, effectiveDef);

    for (const auto &cm : tp.columnMappings) {
        const QString effName = cm.effectiveTargetColumnName().trimmed();
        const QString srcName = cm.columnName.trimmed();
        if (!effName.isEmpty() && !srcName.isEmpty() && effName != srcName) {
            const QString quotedTarget = quoteIdentifier(effName, scopedDst.driver);
            if (!tp.createTableDdl.contains(quotedTarget, Qt::CaseSensitive) &&
                !tp.createTableDdl.contains(effName, Qt::CaseInsensitive)) {
                return createTableSql(scopedDst, effectiveDef);
            }
        }
    }
    return tp.createTableDdl;
}

} // namespace

QString mapColumnTypeBetweenDialects(const QString &sourceType, DatabaseKind sourceKind, DatabaseKind targetKind) {
    const QString trimmed = sourceType.trimmed();
    if (trimmed.isEmpty()) {
        if (isSqliteFamily(targetKind) || isPostgresFamily(targetKind))
            return QStringLiteral("TEXT");
        if (isOracleFamily(targetKind))
            return QStringLiteral("VARCHAR2(255)");
        return QStringLiteral("VARCHAR(255)");
    }

    if (sourceKind == targetKind && sourceKind != K::Unknown)
        return trimmed;

    const ParsedSqlType parsed = parseSqlType(trimmed, sourceKind);
    if (parsed.kind == CanonType::Unknown)
        return trimmed;

    const int n = parsed.lengthOrPrecision;
    const int s = parsed.scale;

    if (isSqliteFamily(targetKind)) {
        switch (parsed.kind) {
        case CanonType::Bool:
        case CanonType::TinyInt:
        case CanonType::SmallInt:
        case CanonType::Int:
        case CanonType::BigInt:
            return QStringLiteral("INTEGER");
        case CanonType::Float:
        case CanonType::Double:
            return QStringLiteral("REAL");
        case CanonType::Decimal:
            return QStringLiteral("NUMERIC");
        case CanonType::Blob:
            return QStringLiteral("BLOB");
        case CanonType::Char:
        case CanonType::VarChar:
        case CanonType::Text:
        case CanonType::Clob:
        case CanonType::Date:
        case CanonType::Time:
        case CanonType::DateTime:
        case CanonType::Timestamp:
        case CanonType::Json:
        case CanonType::Uuid:
            return QStringLiteral("TEXT");
        case CanonType::Unknown:
            return trimmed;
        }
    }

    if (isMySqlFamily(targetKind)) {
        switch (parsed.kind) {
        case CanonType::Bool:
            return QStringLiteral("TINYINT(1)");
        case CanonType::TinyInt:
            return QStringLiteral("TINYINT");
        case CanonType::SmallInt:
            return QStringLiteral("SMALLINT");
        case CanonType::Int:
            return QStringLiteral("INT");
        case CanonType::BigInt:
            return QStringLiteral("BIGINT");
        case CanonType::Decimal:
            return formatDecimal(QStringLiteral("DECIMAL"), n, s, 18, 2);
        case CanonType::Float:
            return QStringLiteral("FLOAT");
        case CanonType::Double:
            return QStringLiteral("DOUBLE");
        case CanonType::Char:
            return QStringLiteral("CHAR(%1)").arg(n > 0 ? qMin(n, 255) : 1);
        case CanonType::VarChar:
            if (n > 16383)
                return QStringLiteral("TEXT");
            return QStringLiteral("VARCHAR(%1)").arg(n > 0 ? n : 255);
        case CanonType::Text:
            return QStringLiteral("TEXT");
        case CanonType::Clob:
            return QStringLiteral("LONGTEXT");
        case CanonType::Blob:
            return QStringLiteral("LONGBLOB");
        case CanonType::Date:
            return QStringLiteral("DATE");
        case CanonType::Time:
            return QStringLiteral("TIME");
        case CanonType::DateTime:
        case CanonType::Timestamp:
            return QStringLiteral("DATETIME");
        case CanonType::Json:
            return QStringLiteral("JSON");
        case CanonType::Uuid:
            return QStringLiteral("CHAR(36)");
        case CanonType::Unknown:
            return trimmed;
        }
    }

    if (isPostgresFamily(targetKind)) {
        switch (parsed.kind) {
        case CanonType::Bool:
            return QStringLiteral("BOOLEAN");
        case CanonType::TinyInt:
        case CanonType::SmallInt:
            return QStringLiteral("SMALLINT");
        case CanonType::Int:
            return QStringLiteral("INTEGER");
        case CanonType::BigInt:
            return QStringLiteral("BIGINT");
        case CanonType::Decimal:
            return formatDecimal(QStringLiteral("NUMERIC"), n, s, 0, 0);
        case CanonType::Float:
            return QStringLiteral("REAL");
        case CanonType::Double:
            return QStringLiteral("DOUBLE PRECISION");
        case CanonType::Char:
            return QStringLiteral("CHAR(%1)").arg(n > 0 ? n : 1);
        case CanonType::VarChar:
            return n > 0 ? QStringLiteral("VARCHAR(%1)").arg(n) : QStringLiteral("TEXT");
        case CanonType::Text:
        case CanonType::Clob:
            return QStringLiteral("TEXT");
        case CanonType::Blob:
            return QStringLiteral("BYTEA");
        case CanonType::Date:
            return QStringLiteral("DATE");
        case CanonType::Time:
            return QStringLiteral("TIME");
        case CanonType::DateTime:
            return QStringLiteral("TIMESTAMP");
        case CanonType::Timestamp:
            return parsed.withTimeZone ? QStringLiteral("TIMESTAMPTZ") : QStringLiteral("TIMESTAMP");
        case CanonType::Json:
            return QStringLiteral("JSONB");
        case CanonType::Uuid:
            return QStringLiteral("UUID");
        case CanonType::Unknown:
            return trimmed;
        }
    }

    if (targetKind == K::SQLServer) {
        switch (parsed.kind) {
        case CanonType::Bool:
            return QStringLiteral("BIT");
        case CanonType::TinyInt:
            return QStringLiteral("TINYINT");
        case CanonType::SmallInt:
            return QStringLiteral("SMALLINT");
        case CanonType::Int:
            return QStringLiteral("INT");
        case CanonType::BigInt:
            return QStringLiteral("BIGINT");
        case CanonType::Decimal:
            return formatDecimal(QStringLiteral("DECIMAL"), n, s, 18, 2);
        case CanonType::Float:
            return QStringLiteral("REAL");
        case CanonType::Double:
            return QStringLiteral("FLOAT");
        case CanonType::Char:
            return QStringLiteral("NCHAR(%1)").arg(n > 0 ? qMin(n, 4000) : 1);
        case CanonType::VarChar:
            if (n > 4000)
                return QStringLiteral("NVARCHAR(MAX)");
            return QStringLiteral("NVARCHAR(%1)").arg(n > 0 ? n : 255);
        case CanonType::Text:
        case CanonType::Clob:
        case CanonType::Json:
            return QStringLiteral("NVARCHAR(MAX)");
        case CanonType::Blob:
            return QStringLiteral("VARBINARY(MAX)");
        case CanonType::Date:
            return QStringLiteral("DATE");
        case CanonType::Time:
            return QStringLiteral("TIME");
        case CanonType::DateTime:
        case CanonType::Timestamp:
            return parsed.withTimeZone ? QStringLiteral("DATETIMEOFFSET") : QStringLiteral("DATETIME2");
        case CanonType::Uuid:
            return QStringLiteral("UNIQUEIDENTIFIER");
        case CanonType::Unknown:
            return trimmed;
        }
    }

    if (isOracleFamily(targetKind)) {
        switch (parsed.kind) {
        case CanonType::Bool:
            return QStringLiteral("NUMBER(1)");
        case CanonType::TinyInt:
            return QStringLiteral("NUMBER(3)");
        case CanonType::SmallInt:
            return QStringLiteral("NUMBER(5)");
        case CanonType::Int:
            return QStringLiteral("NUMBER(10)");
        case CanonType::BigInt:
            return QStringLiteral("NUMBER(19)");
        case CanonType::Decimal:
            return formatDecimal(QStringLiteral("NUMBER"), n, s, 0, 0);
        case CanonType::Float:
            return QStringLiteral("BINARY_FLOAT");
        case CanonType::Double:
            return QStringLiteral("BINARY_DOUBLE");
        case CanonType::Char:
            return QStringLiteral("CHAR(%1)").arg(n > 0 ? qMin(n, 2000) : 1);
        case CanonType::VarChar:
            if (n > 4000)
                return QStringLiteral("CLOB");
            return QStringLiteral("VARCHAR2(%1)").arg(n > 0 ? n : 255);
        case CanonType::Text:
        case CanonType::Clob:
        case CanonType::Json:
            return QStringLiteral("CLOB");
        case CanonType::Blob:
            return QStringLiteral("BLOB");
        case CanonType::Date:
            return QStringLiteral("DATE");
        case CanonType::Time:
            return QStringLiteral("VARCHAR2(32)");
        case CanonType::DateTime:
            return QStringLiteral("TIMESTAMP");
        case CanonType::Timestamp:
            return parsed.withTimeZone ? QStringLiteral("TIMESTAMP WITH TIME ZONE") : QStringLiteral("TIMESTAMP");
        case CanonType::Uuid:
            return QStringLiteral("VARCHAR2(36)");
        case CanonType::Unknown:
            return trimmed;
        }
    }

    if (targetKind == K::Dameng) {
        switch (parsed.kind) {
        case CanonType::Bool:
            return QStringLiteral("BIT");
        case CanonType::TinyInt:
            return QStringLiteral("TINYINT");
        case CanonType::SmallInt:
            return QStringLiteral("SMALLINT");
        case CanonType::Int:
            return QStringLiteral("INT");
        case CanonType::BigInt:
            return QStringLiteral("BIGINT");
        case CanonType::Decimal:
            return formatDecimal(QStringLiteral("DECIMAL"), n, s, 18, 2);
        case CanonType::Float:
            return QStringLiteral("FLOAT");
        case CanonType::Double:
            return QStringLiteral("DOUBLE");
        case CanonType::Char:
            return QStringLiteral("CHAR(%1)").arg(n > 0 ? n : 1);
        case CanonType::VarChar:
            return QStringLiteral("VARCHAR(%1)").arg(n > 0 ? n : 255);
        case CanonType::Text:
        case CanonType::Json:
            return QStringLiteral("TEXT");
        case CanonType::Clob:
            return QStringLiteral("CLOB");
        case CanonType::Blob:
            return QStringLiteral("BLOB");
        case CanonType::Date:
            return QStringLiteral("DATE");
        case CanonType::Time:
            return QStringLiteral("TIME");
        case CanonType::DateTime:
        case CanonType::Timestamp:
            return parsed.withTimeZone ? QStringLiteral("TIMESTAMP WITH TIME ZONE") : QStringLiteral("TIMESTAMP");
        case CanonType::Uuid:
            return QStringLiteral("VARCHAR(36)");
        case CanonType::Unknown:
            return trimmed;
        }
    }

    if (targetKind == K::DuckDb) {
        switch (parsed.kind) {
        case CanonType::Bool:
            return QStringLiteral("BOOLEAN");
        case CanonType::TinyInt:
            return QStringLiteral("TINYINT");
        case CanonType::SmallInt:
            return QStringLiteral("SMALLINT");
        case CanonType::Int:
            return QStringLiteral("INTEGER");
        case CanonType::BigInt:
            return QStringLiteral("BIGINT");
        case CanonType::Decimal:
            return formatDecimal(QStringLiteral("DECIMAL"), n, s, 18, 3);
        case CanonType::Float:
            return QStringLiteral("FLOAT");
        case CanonType::Double:
            return QStringLiteral("DOUBLE");
        case CanonType::Char:
        case CanonType::VarChar:
            return n > 0 ? QStringLiteral("VARCHAR(%1)").arg(n) : QStringLiteral("VARCHAR");
        case CanonType::Text:
        case CanonType::Clob:
            return QStringLiteral("VARCHAR");
        case CanonType::Blob:
            return QStringLiteral("BLOB");
        case CanonType::Date:
            return QStringLiteral("DATE");
        case CanonType::Time:
            return QStringLiteral("TIME");
        case CanonType::DateTime:
            return QStringLiteral("TIMESTAMP");
        case CanonType::Timestamp:
            return parsed.withTimeZone ? QStringLiteral("TIMESTAMPTZ") : QStringLiteral("TIMESTAMP");
        case CanonType::Json:
            return QStringLiteral("JSON");
        case CanonType::Uuid:
            return QStringLiteral("UUID");
        case CanonType::Unknown:
            return trimmed;
        }
    }

    // Generic SQL fallback.
    switch (parsed.kind) {
    case CanonType::Bool:
        return QStringLiteral("BOOLEAN");
    case CanonType::TinyInt:
    case CanonType::SmallInt:
        return QStringLiteral("SMALLINT");
    case CanonType::Int:
        return QStringLiteral("INTEGER");
    case CanonType::BigInt:
        return QStringLiteral("BIGINT");
    case CanonType::Decimal:
        return formatDecimal(QStringLiteral("DECIMAL"), n, s, 18, 2);
    case CanonType::Float:
        return QStringLiteral("REAL");
    case CanonType::Double:
        return QStringLiteral("DOUBLE PRECISION");
    case CanonType::Char:
        return QStringLiteral("CHAR(%1)").arg(n > 0 ? n : 1);
    case CanonType::VarChar:
        return QStringLiteral("VARCHAR(%1)").arg(n > 0 ? n : 255);
    case CanonType::Text:
    case CanonType::Json:
        return QStringLiteral("TEXT");
    case CanonType::Clob:
        return QStringLiteral("CLOB");
    case CanonType::Blob:
        return QStringLiteral("BLOB");
    case CanonType::Date:
        return QStringLiteral("DATE");
    case CanonType::Time:
        return QStringLiteral("TIME");
    case CanonType::DateTime:
    case CanonType::Timestamp:
        return QStringLiteral("TIMESTAMP");
    case CanonType::Uuid:
        return QStringLiteral("VARCHAR(36)");
    case CanonType::Unknown:
        return trimmed;
    }
    return trimmed;
}

DataTransferPlan planDataTransfer(const ConnectionProfile &source, const QString &sourceSchema,
                                  const ConnectionProfile &target, const QString &targetSchema,
                                  const QStringList &tableFilter,
                                  DataTransferMode mode,
                                  DataTransferConflict conflict,
                                  const Cancellation &cancel) {
    DataTransferPlan plan;
    plan.sourceSchema = effectiveSchemaName(source, sourceSchema);
    plan.targetSchema = effectiveSchemaName(target, targetSchema);
    plan.mode = mode;
    plan.conflict = conflict;

    if (cancel && cancel->load()) {
        plan.cancelled = true;
        return plan;
    }

    const ConnectionProfile scopedSrc = scopedProfileForSchema(source, plan.sourceSchema);
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    auto srcDb = connectDatabase(scopedSrc);

    CatalogNode folder;
    folder.kind = QStringLiteral("tables");
    folder.database = scopedSrc.database;
    folder.schema = plan.sourceSchema;

    const CatalogResult catalog = loadCatalog(*srcDb, scopedSrc, folder, cancel);
    if (catalog.cancelled || (cancel && cancel->load())) {
        plan.cancelled = true;
        return plan;
    }
    if (!catalog.error.isEmpty())
        throw std::runtime_error(catalog.error.toStdString());
    if (catalog.truncated)
        plan.warnings << QStringLiteral("源端表目录超过单次读取上限，部分表可能未列出");

    QSet<QString> filterSet;
    for (const QString &name : tableFilter) {
        const QString trimmed = name.trimmed();
        if (!trimmed.isEmpty())
            filterSet.insert(trimmed.toCaseFolded());
    }

    QVector<TableDefinition> sourceDefs;
    for (const auto &node : catalog.nodes) {
        if (cancel && cancel->load()) {
            plan.cancelled = true;
            return plan;
        }
        if (node.kind != QLatin1String("table"))
            continue;
        if (!filterSet.isEmpty() && !filterSet.contains(node.object.toCaseFolded()))
            continue;

        TableDefinition def = readTableDefinition(*srcDb, scopedSrc, node, cancel, true);
        if (cancel && cancel->load()) {
            plan.cancelled = true;
            return plan;
        }
        if (def.columns.isEmpty()) {
            plan.warnings << quesail::trText(QStringLiteral("表 %1 未读取到有效字段，已跳过")).arg(node.object);
            continue;
        }
        sourceDefs.push_back(std::move(def));
    }

    if (isSqliteFamily(source.driver))
        resolveMissingSqliteFkReferenceColumns(sourceDefs);

    const bool sameDialect = (source.driver == target.driver);

    for (const auto &srcDef : sourceDefs) {
        if (cancel && cancel->load()) {
            plan.cancelled = true;
            return plan;
        }

        DataTransferTablePlan tp;
        tp.sourceTable = srcDef.node;
        tp.foreignKeyTargets = extractForeignKeyTargets(srcDef);

        TableDefinition dstDef = srcDef;
        dstDef.exists = false;
        dstDef.rawSql.clear();
        dstDef.sqlMode.clear();
        dstDef.node.kind = QStringLiteral("table");
        dstDef.node.object = dstDef.node.name = srcDef.node.object;
        dstDef.node.database = scopedDst.database;
        if (isMySqlFamily(target.driver)) {
            dstDef.node.database = plan.targetSchema;
            dstDef.node.schema.clear();
        } else {
            dstDef.node.schema = plan.targetSchema;
        }

        if (!sameDialect) {
            dstDef.node.key.clear();
            dstDef.node.tableProperties.clear();
            dstDef.engine.clear();
            dstDef.charset.clear();
            dstDef.collation.clear();
            dstDef.rowFormat.clear();
            dstDef.tablespace.clear();
            dstDef.withoutRowid = false;
            dstDef.strict = false;
            dstDef.tdSqlLayout.clear();
            dstDef.tdSqlShardKey.clear();
            dstDef.goldenDbPlacement.clear();
            dstDef.goldenDbShardKeys.clear();
            dstDef.goldenDbGroups.clear();
            dstDef.cloudberryDistribution.clear();
            if (dstDef.primaryKeyName.compare(QStringLiteral("PRIMARY"), Qt::CaseInsensitive) == 0)
                dstDef.primaryKeyName.clear();
        }

        int pkCount = 0;
        for (const auto &c : dstDef.columns) {
            if (c.primaryKey > 0)
                ++pkCount;
        }

        tp.columnMappings.reserve(dstDef.columns.size());
        for (auto &col : dstDef.columns) {
            const QString srcType = col.type;
            QString mappedType = mapColumnTypeBetweenDialects(srcType, source.driver, target.driver);
            col.originalName.clear();
            col.type = mappedType;

            if (!sameDialect) {
                col.collation.clear();
                col.attributes.clear();
                col.defaultConstraint.clear();
                col.protectedReason.clear();
                if (!col.generatedExpression.isEmpty()) {
                    plan.warnings << quesail::trText(QStringLiteral("表 %1.%2 为生成列，跨库迁移时将转为普通字段"))
                                         .arg(srcDef.node.object, col.name);
                    col.generatedExpression.clear();
                    col.generation.clear();
                }

                if (col.autoIncrement) {
                    if (target.driver == K::DuckDb) {
                        col.autoIncrement = false;
                        plan.warnings << quesail::trText(QStringLiteral("DuckDB 表 %1.%2 不支持自增属性，已取消 AUTO_INCREMENT"))
                                             .arg(srcDef.node.object, col.name);
                    } else if (isSqliteFamily(target.driver)) {
                        if (pkCount == 1 && col.primaryKey > 0) {
                            col.type = QStringLiteral("INTEGER");
                            mappedType = col.type;
                        } else {
                            col.autoIncrement = false;
                            plan.warnings << quesail::trText(QStringLiteral("SQLite 仅允许单一 INTEGER 主键自增，已取消 %1.%2 的自增属性"))
                                                 .arg(srcDef.node.object, col.name);
                        }
                    } else if (isPostgresFamily(target.driver) || isOracleFamily(target.driver)) {
                        col.generation = QStringLiteral("BY DEFAULT");
                    }
                }

                if (col.autoIncrement) {
                    col.defaultExpression.clear();
                } else if (!col.defaultExpression.trimmed().isEmpty()) {
                    col.defaultExpression = sanitizeDefaultExpression(col.defaultExpression, source.driver,
                                                                      target.driver, srcDef.node.object + QLatin1Char('.') + col.name,
                                                                      plan.warnings);
                }
            } else if (col.autoIncrement && (isPostgresFamily(target.driver) || isOracleFamily(target.driver))) {
                col.generation = QStringLiteral("BY DEFAULT");
            }

            ColumnTypeMapping mapping;
            mapping.columnName = col.name;
            mapping.sourceType = srcType;
            mapping.targetType = mappedType;
            mapping.nullable = col.nullable;
            mapping.primaryKey = col.primaryKey;
            tp.columnMappings.push_back(std::move(mapping));
        }

        QVector<TableObject> keptObjects;
        keptObjects.reserve(dstDef.objects.size());
        for (auto obj : dstDef.objects) {
            obj.originalName.clear();
            if (obj.kind == TableObjectKind::Trigger) {
                if (!sameDialect)
                    plan.warnings << quesail::trText(QStringLiteral("已跳过表 %1 的触发器 %2（跨方言迁移不自动转换触发器）"))
                                         .arg(srcDef.node.object, obj.name);
                continue;
            }
            if (obj.kind == TableObjectKind::Check && !sameDialect) {
                plan.warnings << quesail::trText(QStringLiteral("已跳过表 %1 的检查约束 %2（跨方言表达式可能不兼容）"))
                                     .arg(srcDef.node.object, obj.name);
                continue;
            }
            if (obj.kind != TableObjectKind::Trigger)
                obj.sql.clear();
            if (obj.kind == TableObjectKind::Index) {
                if (!sameDialect) {
                    obj.tablespace.clear();
                    if (!obj.constraint) {
                        const auto decision = evaluateIndexMigration(obj, source.driver, target.driver, dstDef.columns);
                        obj.migrationIssue = decision.reason;
                        if (decision.disposition == ConversionDisposition::Equivalent) {
                            obj.expression = renderIndexKeysFromIr(decision.ir.keyColumns, target.driver);
                            obj.columns.clear();
                            for (const auto &key : decision.ir.keyColumns)
                                obj.columns.append(key.column);
                            if (decision.ir.storageKind == IndexStorageType::BTree && !decision.ir.clustered)
                                obj.method.clear();
                        } else {
                            plan.warnings << quesail::trText(QStringLiteral("表 %1 的索引 %2（%3）：%4"))
                                                 .arg(srcDef.node.object, obj.name,
                                                      conversionDispositionLabel(decision.disposition), decision.reason);
                        }
                    }
                }
                if (obj.migrationIssue.isEmpty() && obj.expression.trimmed().isEmpty() && !obj.columns.isEmpty())
                    obj.expression = formatIdentifierList(obj.columns, target.driver);
            }
            if (obj.kind == TableObjectKind::ForeignKey) {
                if (isSqliteFamily(target.driver)) {
                    obj.referenceSchema.clear();
                    obj.referenceDatabase.clear();
                } else if (isMySqlFamily(target.driver)) {
                    obj.referenceDatabase = plan.targetSchema;
                    obj.referenceSchema.clear();
                } else if (!plan.targetSchema.isEmpty() &&
                           (obj.referenceSchema.isEmpty() || obj.referenceSchema == plan.sourceSchema)) {
                    obj.referenceSchema = plan.targetSchema;
                }
            }
            keptObjects.push_back(std::move(obj));
        }
        dstDef.objects = std::move(keptObjects);

        try {
            tp.createTableDdl = createTableSql(scopedDst, dstDef);
        } catch (const std::exception &e) {
            plan.warnings << quesail::trText(QStringLiteral("生成表 %1 的目标 DDL 失败：%2"))
                                 .arg(srcDef.node.object, QString::fromUtf8(e.what()));
        }

        tp.targetTable = dstDef.node;
        tp.targetDefinition = std::move(dstDef);
        tp.selected = true;
        plan.tables.push_back(std::move(tp));
    }

    topologicalSortTablePlans(plan.tables, plan.warnings);
    return plan;
}

DataTransferReport runDataTransfer(const ConnectionProfile &source, const ConnectionProfile &target,
                                   const DataTransferPlan &plan, int batchSize,
                                   const Cancellation &cancel,
                                   const std::function<void(int, int, const QString &)> &progress) {
    DataTransferReport report;
    if (cancel && cancel->load()) {
        report.cancelled = true;
        report.error = QStringLiteral("数据迁移已取消");
        return report;
    }
    if (target.readOnly) {
        report.error = QStringLiteral("目标连接为只读模式，无法执行数据迁移");
        return report;
    }

    const int boundedBatch = qBound(1, batchSize, 2000);

    QVector<const DataTransferTablePlan *> selected;
    for (const auto &tp : plan.tables) {
        if (tp.selected)
            selected.push_back(&tp);
    }
    if (selected.isEmpty())
        return report;

    report.tables.resize(selected.size());
    for (int i = 0; i < selected.size(); ++i)
        report.tables[i].tableName = selected[i]->targetTable.object.isEmpty()
                                         ? selected[i]->sourceTable.object
                                         : selected[i]->targetTable.object;

    bool sqliteRestoreFk = false;
    std::unique_ptr<Database> dstDbHandle;

    try {
        const ConnectionProfile scopedSrc = scopedProfileForSchema(source, plan.sourceSchema);
        const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
        auto srcDb = connectDatabase(scopedSrc);
        dstDbHandle = connectDatabase(scopedDst);
        Database *dstDb = dstDbHandle.get();

        const int totalSteps = selected.size();

        if (plan.conflict == DataTransferConflict::DropAndRecreate && isSqliteFamily(target.driver)) {
            const auto fk = dstDb->execute(QStringLiteral("PRAGMA foreign_keys"), {1, 4096, 1024}, cancel);
            if (fk.error.isEmpty() && !fk.rows.isEmpty() && fk.rows.front().value(0).toInt() != 0) {
                sqliteRestoreFk = true;
                const auto off = dstDb->execute(QStringLiteral("PRAGMA foreign_keys=OFF"), {}, cancel);
                if (off.cancelled || (cancel && cancel->load())) {
                    report.cancelled = true;
                    report.error = QStringLiteral("数据迁移已取消");
                    dstDb->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
                    return report;
                }
                if (!off.error.isEmpty())
                    throw std::runtime_error(off.error.toStdString());
            }
        }

        // Read before any truncation. A failed metadata lookup must not clear the target.
        QVector<QSet<QString>> generated(selected.size());
        if (plan.mode != DataTransferMode::SchemaOnly && plan.conflict != DataTransferConflict::DropAndRecreate &&
            (plan.mode == DataTransferMode::DataOnly || plan.conflict != DataTransferConflict::Fail) &&
            (target.driver == K::SQLite || isMySqlFamily(target.driver))) {
            for (int i = 0; i < selected.size(); ++i) {
                if (cancel && cancel->load()) {
                    report.cancelled = true;
                    report.error = QStringLiteral("数据迁移已取消");
                    return report;
                }
                const auto &tp = *selected[i];
                generated[i] = generatedTargetColumns(*dstDb, scopedDst, tp.targetTable, cancel);
                if (generated[i].isEmpty()) continue;
                bool writable = false;
                for (int j = 0; j < tp.targetDefinition.columns.size(); ++j) {
                    if (!writableColumnName(tp, j, generated[i], target.driver).isEmpty()) {
                        writable = true;
                        break;
                    }
                }
                if (!writable) {
                    report.error = quesail::trText(QStringLiteral("表 %1 没有可迁移的普通字段")).arg(report.tables[i].tableName);
                    report.tables[i].error = report.error;
                    return report;
                }
            }
        }

        // Phase 1: Drop / Truncate existing target tables in reverse FK order when requested.
        if (plan.conflict == DataTransferConflict::DropAndRecreate) {
            for (int i = selected.size() - 1; i >= 0; --i) {
                if (cancel && cancel->load()) {
                    report.cancelled = true;
                    report.error = QStringLiteral("数据迁移已取消");
                    return report;
                }
                dropTargetTableIfExists(*dstDb, scopedDst, selected[i]->targetTable, cancel);
            }
        } else if (plan.conflict == DataTransferConflict::Truncate) {
            for (int i = selected.size() - 1; i >= 0; --i) {
                if (cancel && cancel->load()) {
                    report.cancelled = true;
                    report.error = QStringLiteral("数据迁移已取消");
                    return report;
                }
                if (targetTableExists(*dstDb, scopedDst, selected[i]->targetTable, cancel))
                    clearTargetTable(*dstDb, scopedDst, selected[i]->targetTable, cancel);
            }
        }

        // Phase 2: Create / prepare target schemas in forward FK order (parent before child).
        for (int i = 0; i < selected.size(); ++i) {
            if (cancel && cancel->load()) {
                report.cancelled = true;
                report.error = QStringLiteral("数据迁移已取消");
                return report;
            }

            const auto *tp = selected[i];
            auto &tblReport = report.tables[i];

            if (plan.mode == DataTransferMode::DataOnly) {
                if (plan.conflict == DataTransferConflict::DropAndRecreate) {
                    const QString ddl = resolveEffectiveCreateTableDdl(scopedDst, *tp);
                    const auto res = dstDb->executeDefinition(ddl, {}, cancel);
                    if (res.cancelled || (cancel && cancel->load())) {
                        report.cancelled = true;
                        report.error = QStringLiteral("数据迁移已取消");
                        return report;
                    }
                    if (!res.error.isEmpty()) {
                        tblReport.error = res.error;
                        report.error = quesail::trText(QStringLiteral("表 %1 重建失败：%2")).arg(tblReport.tableName, res.error);
                        return report;
                    }
                    tblReport.schemaApplied = true;
                } else {
                    if (!targetTableExists(*dstDb, scopedDst, tp->targetTable, cancel)) {
                        const QString msg = quesail::trText(QStringLiteral("目标表 %1 不存在（仅数据模式）")).arg(tblReport.tableName);
                        tblReport.error = msg;
                        report.error = msg;
                        return report;
                    }
                    if (plan.conflict == DataTransferConflict::Fail) {
                        const qint64 existingRows = queryTableRowCount(*dstDb, scopedDst, tp->targetTable, cancel);
                        if (existingRows > 0) {
                            const QString msg = quesail::trText(QStringLiteral("目标表 %1 已有 %2 行数据（冲突策略：失败）"))
                                                    .arg(tblReport.tableName)
                                                    .arg(existingRows);
                            tblReport.error = msg;
                            report.error = msg;
                            return report;
                        }
                    }
                }
                continue;
            }

            const bool exists = (plan.conflict != DataTransferConflict::DropAndRecreate) &&
                                targetTableExists(*dstDb, scopedDst, tp->targetTable, cancel);
            if (exists && plan.conflict == DataTransferConflict::Fail) {
                const QString msg = quesail::trText(QStringLiteral("目标表 %1 已存在（冲突策略：失败）")).arg(tblReport.tableName);
                tblReport.error = msg;
                report.error = msg;
                return report;
            }

            if (!exists) {
                const QString ddl = resolveEffectiveCreateTableDdl(scopedDst, *tp);
                const auto res = dstDb->executeDefinition(ddl, {}, cancel);
                if (res.cancelled || (cancel && cancel->load())) {
                    report.cancelled = true;
                    report.error = QStringLiteral("数据迁移已取消");
                    return report;
                }
                if (!res.error.isEmpty()) {
                    tblReport.error = res.error;
                    report.error = quesail::trText(QStringLiteral("建表 %1 失败：%2")).arg(tblReport.tableName, res.error);
                    return report;
                }
                tblReport.schemaApplied = true;
            }
        }

        // Phase 3: Copy data in bounded batches and verify source/target row counts.
        for (int i = 0; i < selected.size(); ++i) {
            if (cancel && cancel->load()) {
                report.cancelled = true;
                report.error = QStringLiteral("数据迁移已取消");
                return report;
            }

            const auto *tp = selected[i];
            auto &tblReport = report.tables[i];
            if (progress)
                progress(i, totalSteps, tblReport.tableName);

            tblReport.sourceRows = queryTableRowCount(*srcDb, scopedSrc, tp->sourceTable, cancel);

            if (plan.mode == DataTransferMode::SchemaOnly) {
                tblReport.targetRows = queryTableRowCount(*dstDb, scopedDst, tp->targetTable, cancel);
                tblReport.verified = tblReport.error.isEmpty();
                if (progress)
                    progress(i + 1, totalSteps, tblReport.tableName);
                continue;
            }

            if (tblReport.schemaApplied) generated[i].clear();
            QVector<TableColumn> transferCols;
            QStringList srcQuotedCols;
            QStringList dstQuotedCols;
            TableDefinition srcOrderDef;
            srcOrderDef.withoutRowid = tp->targetDefinition.withoutRowid;
            for (int colIdx = 0; colIdx < tp->targetDefinition.columns.size(); ++colIdx) {
                const auto &col = tp->targetDefinition.columns[colIdx];
                const auto dstColName = writableColumnName(*tp, colIdx, generated[i], target.driver);
                if (dstColName.isEmpty()) continue;
                const ColumnTypeMapping *cm = findColumnMappingFor(*tp, colIdx, col);
                const QString srcColName = (cm && !cm->columnName.trimmed().isEmpty())
                                               ? cm->columnName.trimmed()
                                               : (!col.originalName.trimmed().isEmpty() ? col.originalName.trimmed() : col.name);

                TableColumn dstCol = col;
                dstCol.name = dstColName;
                if (cm && !cm->targetType.trimmed().isEmpty())
                    dstCol.type = cm->targetType.trimmed();
                transferCols.push_back(std::move(dstCol));

                TableColumn srcCol = col;
                srcCol.name = srcColName;
                srcOrderDef.columns.push_back(std::move(srcCol));

                srcQuotedCols.append(quoteIdentifier(srcColName, source.driver));
                dstQuotedCols.append(quoteIdentifier(dstColName, target.driver));
            }

            if (transferCols.isEmpty()) {
                const QString msg = quesail::trText(QStringLiteral("表 %1 没有可迁移的普通字段")).arg(tblReport.tableName);
                tblReport.error = msg;
                report.error = msg;
                return report;
            }

            const QStringList orderCols = buildOrderByColumns(srcOrderDef, source.driver);

            qint64 offset = 0;
            while (offset < tblReport.sourceRows) {
                if (cancel && cancel->load()) {
                    report.cancelled = true;
                    report.error = QStringLiteral("数据迁移已取消");
                    return report;
                }

                const QString selectSql = buildPagedSelectSql(scopedSrc, tp->sourceTable, srcQuotedCols,
                                                              orderCols, offset, boundedBatch);
                QueryLimits limits;
                limits.maxRows = boundedBatch + 1;
                limits.maxBytes = 32 * 1024 * 1024;
                limits.maxCellBytes = 1048576;

                const QueryResult page = srcDb->execute(selectSql, limits, cancel);
                if (page.cancelled || (cancel && cancel->load())) {
                    report.cancelled = true;
                    report.error = QStringLiteral("数据迁移已取消");
                    return report;
                }
                if (!page.error.isEmpty()) {
                    tblReport.error = page.error;
                    report.error = quesail::trText(QStringLiteral("读取表 %1 失败：%2")).arg(tblReport.tableName, page.error);
                    return report;
                }
                if (page.rows.isEmpty())
                    break;

                QVector<QVector<QVariant>> batchRows = page.rows;
                // Oracle ROWNUM pagination appends QUESAIL_RN__ as an extra trailing column.
                if ((isOracleFamily(source.driver) || source.driver == K::Dameng) && offset > 0) {
                    for (auto &r : batchRows) {
                        if (r.size() > transferCols.size())
                            r.resize(transferCols.size());
                    }
                }

                insertBatchRows(*dstDb, scopedDst, tp->targetDefinition, transferCols, dstQuotedCols,
                                batchRows, cancel);

                tblReport.transferredRows += batchRows.size();
                report.totalTransferredRows += batchRows.size();
                offset += batchRows.size();

                if (batchRows.size() < boundedBatch)
                    break;
            }

            tblReport.targetRows = queryTableRowCount(*dstDb, scopedDst, tp->targetTable, cancel);
            if (plan.conflict == DataTransferConflict::Append) {
                tblReport.verified = tblReport.error.isEmpty() &&
                                     tblReport.transferredRows == tblReport.sourceRows &&
                                     tblReport.targetRows >= tblReport.transferredRows;
            } else {
                tblReport.verified = tblReport.error.isEmpty() &&
                                     tblReport.transferredRows == tblReport.sourceRows &&
                                     tblReport.targetRows == tblReport.sourceRows;
            }

            if (!tblReport.verified && tblReport.error.isEmpty()) {
                tblReport.error = quesail::trText(QStringLiteral("行数校验不一致（源 %1，写入 %2，目标 %3）"))
                                      .arg(tblReport.sourceRows)
                                      .arg(tblReport.transferredRows)
                                      .arg(tblReport.targetRows);
                report.error = tblReport.error;
            }

            if (progress)
                progress(i + 1, totalSteps, tblReport.tableName);
        }
        if (sqliteRestoreFk && dstDb) {
            dstDb->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
            sqliteRestoreFk = false;
        }
    } catch (const std::exception &e) {
        if (sqliteRestoreFk && dstDbHandle) {
            try {
                dstDbHandle->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
            } catch (...) {
            }
            sqliteRestoreFk = false;
        }
        if (cancel && cancel->load()) {
            report.cancelled = true;
            report.error = QStringLiteral("数据迁移已取消");
        } else {
            report.error = QString::fromUtf8(e.what());
        }
    }

    if (sqliteRestoreFk && dstDbHandle) {
        try {
            dstDbHandle->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
        } catch (...) {
        }
    }

    return report;
}

DatabaseCopyPlan validateDatabaseCopyPlan(const DatabaseCopyPlan &plan) {
    DatabaseCopyPlan validated = plan;
    validated.sourceProfileId = validated.sourceProfileId.trimmed();
    validated.sourceDatabase = validated.sourceDatabase.trimmed();
    validated.sourceSchema = validated.sourceSchema.trimmed();
    validated.targetProfileId = validated.targetProfileId.trimmed();
    validated.targetDatabase = validated.targetDatabase.trimmed();
    validated.targetSchema = validated.targetSchema.trimmed();
    validated.error.clear();

    if (validated.sourceProfileId.isEmpty()) {
        validated.error = QStringLiteral("请选择源连接。");
        return validated;
    }
    if (validated.targetProfileId.isEmpty()) {
        validated.error = QStringLiteral("请选择目标连接。");
        return validated;
    }
    if (!validated.includeSchema && !validated.includeData) {
        validated.error = QStringLiteral("请至少选择复制结构或复制数据中的一项。");
        return validated;
    }
    const QString srcScope = validated.sourceSchema.isEmpty() ? validated.sourceDatabase : validated.sourceSchema;
    const QString dstScope = validated.targetSchema.isEmpty() ? validated.targetDatabase : validated.targetSchema;
    if (srcScope.isEmpty()) {
        validated.error = QStringLiteral("请选择要拷贝的源数据库或 Schema。");
        return validated;
    }
    if (dstScope.isEmpty()) {
        validated.error = QStringLiteral("请填写目标数据库或 Schema 名称。");
        return validated;
    }
    if (validated.sourceProfileId == validated.targetProfileId &&
        validated.sourceDatabase.compare(validated.targetDatabase, Qt::CaseInsensitive) == 0 &&
        validated.sourceSchema.compare(validated.targetSchema, Qt::CaseInsensitive) == 0) {
        validated.error = QStringLiteral("源库与目标库相同，请指定不同的目标连接、数据库或 Schema。");
        return validated;
    }
    return validated;
}

} // namespace quesail
