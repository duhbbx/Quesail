// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/table_partition_ddl.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QMap>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {

bool isMySqlDdlEngine(DatabaseKind d) {
    return isMySqlFamily(d) || d == DatabaseKind::GreatSql || d == DatabaseKind::GoldenDb ||
           d == DatabaseKind::TdSql || d == DatabaseKind::PolarDbMySql || d == DatabaseKind::PolarDbX;
}

bool isPgDdlEngine(DatabaseKind d) {
    return usesNativePostgres(d) || usesPostgresJdbcBindings(d) || usesGaussCatalog(d) ||
           d == DatabaseKind::CockroachDb || d == DatabaseKind::YugabyteDb || d == DatabaseKind::TimescaleDb;
}

bool isOracleOrDmDdlEngine(DatabaseKind d) {
    return usesOracleSql(d) || d == DatabaseKind::Dameng;
}

QString stripTrailingSemi(QString sql) {
    sql = sql.trimmed();
    while (sql.endsWith(QLatin1Char(';'))) {
        sql.chop(1);
        sql = sql.trimmed();
    }
    return sql;
}

QString canonCol(DatabaseKind d, const QString& col) {
    const QString t = col.trimmed();
    return tableColumnsCaseInsensitive(d) ? t.toCaseFolded() : t;
}

QString effectiveKeyExpression(DatabaseKind d, const TablePartitionSpec& spec) {
    if (!spec.keyExpression.trimmed().isEmpty())
        return spec.keyExpression.trimmed();
    if (!spec.keyColumns.isEmpty())
        return formatIdentifierList(spec.keyColumns, d);
    return {};
}

QString effectiveSubKeyExpression(DatabaseKind d, const TablePartitionSpec& spec) {
    if (!spec.subpartitionExpression.trimmed().isEmpty())
        return spec.subpartitionExpression.trimmed();
    if (!spec.subpartitionColumns.isEmpty())
        return formatIdentifierList(spec.subpartitionColumns, d);
    return {};
}

QString qualifyTbl(DatabaseKind d, const CatalogNode& node) {
    const QString schema = isMySqlDdlEngine(d)
        ? (node.database.isEmpty() ? node.schema : node.database)
        : node.schema;
    if (schema.trimmed().isEmpty())
        return quoteIdentifier(node.object, d);
    return quoteIdentifier(schema, d) + QLatin1Char('.') + quoteIdentifier(node.object, d);
}

bool isCatchAllItem(const TablePartitionItem& item) {
    return item.boundKind == PartitionBoundKind::Default ||
           item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0;
}

bool sameStrategyAndKey(DatabaseKind d, const TablePartitionSpec& a, const TablePartitionSpec& b) {
    if (a.strategy != b.strategy)
        return false;
    if (effectiveKeyExpression(d, a).compare(effectiveKeyExpression(d, b), Qt::CaseInsensitive) != 0)
        return false;
    if (a.subpartitionStrategy != b.subpartitionStrategy)
        return false;
    if (a.subpartitionStrategy != PartitionStrategy::None &&
        effectiveSubKeyExpression(d, a).compare(effectiveSubKeyExpression(d, b), Qt::CaseInsensitive) != 0)
        return false;
    if (a.intervalExpression.trimmed().compare(b.intervalExpression.trimmed(), Qt::CaseInsensitive) != 0)
        return false;
    return true;
}

bool sameBound(const TablePartitionItem& a, const TablePartitionItem& b) {
    if (a.boundKind != b.boundKind)
        return false;
    return a.lowerBound.trimmed() == b.lowerBound.trimmed() &&
           a.upperBound.trimmed() == b.upperBound.trimmed() &&
           a.listValues.trimmed() == b.listValues.trimmed() &&
           a.modulus == b.modulus &&
           a.remainder == b.remainder &&
           a.rawBoundExpr.trimmed() == b.rawBoundExpr.trimmed();
}

sql::Dialect lexicalDialect(DatabaseKind d) {
    if (isOracleOrDmDdlEngine(d))
        return sql::Dialect::Oracle;
    if (d == DatabaseKind::SQLServer)
        return sql::Dialect::SQLServer;
    if (isMySqlDdlEngine(d))
        return sql::Dialect::MySQL;
    return sql::Dialect::PostgreSQL;
}

bool isCommonFuncWord(const QString& upper) {
    static const QSet<QString> kFuncs = {
        QStringLiteral("YEAR"), QStringLiteral("MONTH"), QStringLiteral("DAY"),
        QStringLiteral("TO_DAYS"), QStringLiteral("TO_SECONDS"), QStringLiteral("UNIX_TIMESTAMP"),
        QStringLiteral("EXTRACT"), QStringLiteral("FROM"), QStringLiteral("DATE_TRUNC"),
        QStringLiteral("DATE"), QStringLiteral("CAST"), QStringLiteral("AS"),
        QStringLiteral("COALESCE"), QStringLiteral("ABS"), QStringLiteral("MOD"),
        QStringLiteral("FLOOR"), QStringLiteral("CEIL"), QStringLiteral("ROUND"),
        QStringLiteral("LOWER"), QStringLiteral("UPPER"), QStringLiteral("SUBSTR"),
        QStringLiteral("SUBSTRING"), QStringLiteral("INTEGER"), QStringLiteral("INT"),
        QStringLiteral("BIGINT"), QStringLiteral("TEXT"), QStringLiteral("DATE_PART")
    };
    return kFuncs.contains(upper);
}

QString unquoteIdent(QString s) {
    s = s.trimmed();
    if (s.size() >= 2 && ((s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"'))) ||
                          (s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`'))) ||
                          (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']'))))) {
        return s.mid(1, int(s.size()) - 2);
    }
    return s;
}

QString buildMySqlPartitionDefLine(DatabaseKind d, PartitionStrategy strategy, const TablePartitionItem& item) {
    QString line = QStringLiteral("  PARTITION ") + quoteIdentifier(item.name.trimmed(), d);
    if (!item.rawBoundExpr.trimmed().isEmpty() && item.boundKind == PartitionBoundKind::Raw) {
        line += QLatin1Char(' ') + item.rawBoundExpr.trimmed();
    } else if (strategy == PartitionStrategy::List || strategy == PartitionStrategy::ListColumns ||
               item.boundKind == PartitionBoundKind::ListValues) {
        line += QStringLiteral(" VALUES IN (%1)").arg(item.listValues.trimmed());
    } else if (item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0) {
        line += QStringLiteral(" VALUES LESS THAN MAXVALUE");
    } else {
        line += QStringLiteral(" VALUES LESS THAN (%1)").arg(item.upperBound.trimmed());
    }
    if (!item.tablespace.trimmed().isEmpty())
        line += QStringLiteral(" TABLESPACE = ") + quoteIdentifier(item.tablespace.trimmed(), d);
    if (!item.comment.trimmed().isEmpty()) {
        QString c = item.comment;
        c.replace(QLatin1Char('\''), QStringLiteral("''"));
        line += QStringLiteral(" COMMENT = '%1'").arg(c);
    }
    return line;
}

QString buildOraclePartitionDefLine(DatabaseKind d, PartitionStrategy strategy, const TablePartitionItem& item) {
    QString line = QStringLiteral("  PARTITION ") + quoteIdentifier(item.name.trimmed(), d);
    if (!item.rawBoundExpr.trimmed().isEmpty() && item.boundKind == PartitionBoundKind::Raw) {
        line += QLatin1Char(' ') + item.rawBoundExpr.trimmed();
    } else if (strategy == PartitionStrategy::List || item.boundKind == PartitionBoundKind::ListValues) {
        line += item.boundKind == PartitionBoundKind::Default
            ? QStringLiteral(" VALUES (DEFAULT)")
            : QStringLiteral(" VALUES (%1)").arg(item.listValues.trimmed());
    } else if (strategy == PartitionStrategy::Hash) {
        // Oracle/DM hash partition names take no VALUES clause.
    } else if (item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0) {
        line += QStringLiteral(" VALUES LESS THAN (MAXVALUE)");
    } else {
        line += QStringLiteral(" VALUES LESS THAN (%1)").arg(item.upperBound.trimmed());
    }
    if (!item.tablespace.trimmed().isEmpty())
        line += QStringLiteral(" TABLESPACE ") + quoteIdentifier(item.tablespace.trimmed(), d);
    return line;
}

} // namespace

QStringList extractPartitionKeyColumns(DatabaseKind driver, const TablePartitionSpec& spec) {
    QStringList out;
    if (!spec.keyColumns.isEmpty()) {
        for (const QString& col : spec.keyColumns) {
            const QString t = col.trimmed();
            if (!t.isEmpty() && !out.contains(t, tableColumnsCaseInsensitive(driver) ? Qt::CaseInsensitive : Qt::CaseSensitive))
                out.append(t);
        }
        return out;
    }
    const QString expr = spec.keyExpression.trimmed();
    if (expr.isEmpty())
        return out;
    const QByteArray utf8 = expr.toUtf8();
    const std::string_view sv(utf8.constData(), std::size_t(utf8.size()));
    const auto lexed = sql::lex(sv, lexicalDialect(driver));
    for (std::size_t i = 0; i < lexed.tokens.size(); ++i) {
        const auto& tok = lexed.tokens[i];
        if (tok.kind != sql::TokenKind::Word && tok.kind != sql::TokenKind::Identifier)
            continue;
        // Skip function calls followed immediately by '('
        if (i + 1 < lexed.tokens.size()) {
            const auto& next = lexed.tokens[i + 1];
            const QString nextTxt = QString::fromUtf8(utf8.constData() + next.begin, int(next.end - next.begin));
            if (next.kind == sql::TokenKind::Symbol && nextTxt == QLatin1String("("))
                continue;
        }
        const QString raw = QString::fromUtf8(utf8.constData() + tok.begin, int(tok.end - tok.begin));
        const QString ident = unquoteIdent(raw);
        if (ident.isEmpty() || (tok.kind == sql::TokenKind::Word && isCommonFuncWord(ident.toUpper())))
            continue;
        if (!out.contains(ident, tableColumnsCaseInsensitive(driver) ? Qt::CaseInsensitive : Qt::CaseSensitive))
            out.append(ident);
    }
    return out;
}

QVector<PartitionValidationIssue> validateTablePartitionDesign(DatabaseKind driver,
                                                               const TableDefinition& draft) {
    QVector<PartitionValidationIssue> issues;
    const auto& spec = draft.partitionSpec;
    if (!spec.enabled)
        return issues;

    const auto caps = partitionCapabilitiesFor(driver);
    if (!caps.supportsPartitions) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("当前数据库引擎不支持表分区。")), {}});
        return issues;
    }
    if (spec.strategy == PartitionStrategy::None) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("请选择分区策略。")), {}});
        return issues;
    }
    if (spec.strategy != PartitionStrategy::CustomRaw && !caps.supportedStrategies.contains(spec.strategy)) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("当前数据库不支持分区策略：%1"))
                           .arg(partitionStrategyLabel(spec.strategy)), {}});
    }

    const QString keyExpr = effectiveKeyExpression(driver, spec);
    if (spec.strategy != PartitionStrategy::CustomRaw && keyExpr.isEmpty()) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("请指定分区键列或表达式。")), {}});
    }

    if (driver == DatabaseKind::SQLServer) {
        if (spec.sqlServerFunctionName.trimmed().isEmpty() || spec.sqlServerSchemeName.trimmed().isEmpty()) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("SQL Server 分区表需要填写分区函数名和分区方案名。")), {}});
        }
    }

    QSet<QString> colKeys;
    for (const auto& c : draft.columns) {
        if (!c.name.trimmed().isEmpty())
            colKeys.insert(canonCol(driver, c.name));
    }
    const QStringList partCols = extractPartitionKeyColumns(driver, spec);
    if (!draft.columns.isEmpty() && !spec.keyColumns.isEmpty()) {
        for (const QString& kc : spec.keyColumns) {
            if (!colKeys.contains(canonCol(driver, kc))) {
                issues.append({PartitionValidationSeverity::Error,
                               quesail::trText(QStringLiteral("分区键字段不存在于表字段中：%1")).arg(kc), {}});
            }
        }
    }

    QSet<QString> seenNames;
    bool seenCatchAll = false;
    const bool isRange = (spec.strategy == PartitionStrategy::Range || spec.strategy == PartitionStrategy::RangeColumns ||
                          spec.strategy == PartitionStrategy::Interval);
    for (int i = 0; i < int(spec.partitions.size()); ++i) {
        const auto& p = spec.partitions.at(i);
        const QString nm = p.name.trimmed();
        if (nm.isEmpty()) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("第 %1 个分区名称不能为空。")).arg(i + 1), {}});
            continue;
        }
        const QString key = nm.toCaseFolded();
        if (seenNames.contains(key)) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("分区名称重复：%1")).arg(nm), {}});
        }
        seenNames.insert(key);

        if (isRange && seenCatchAll && !isCatchAllItem(p)) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("MAXVALUE / DEFAULT 兜底分区必须位于分区列表末尾（问题分区：%1）。")).arg(nm), {}});
        }
        if (isCatchAllItem(p))
            seenCatchAll = true;

        if (caps.usesChildTablePartitions && p.boundKind == PartitionBoundKind::RangeFromTo &&
            (p.lowerBound.trimmed().isEmpty() || p.upperBound.trimmed().isEmpty())) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("PostgreSQL 范围分区 %1 需要同时填写下界 FROM 和上界 TO。")).arg(nm), {}});
        }
        if ((spec.strategy == PartitionStrategy::List || spec.strategy == PartitionStrategy::ListColumns) &&
            p.boundKind != PartitionBoundKind::Default && p.listValues.trimmed().isEmpty() && p.rawBoundExpr.trimmed().isEmpty()) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("列表分区 %1 需要填写枚举值列表。")).arg(nm), {}});
        }
        if (caps.usesChildTablePartitions && p.boundKind == PartitionBoundKind::HashModulus &&
            (p.modulus < 1 || p.remainder < 0 || p.remainder >= p.modulus)) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("哈希分区 %1 的 MODULUS / REMAINDER 取值无效。")).arg(nm), {}});
        }
    }

    if (caps.requiresPartitionKeyInUniqueIndexes && !partCols.isEmpty()) {
        QSet<QString> pkSet;
        for (const auto& c : draft.columns) {
            if (c.primaryKey > 0)
                pkSet.insert(canonCol(driver, c.name));
        }
        if (!pkSet.isEmpty()) {
            QStringList missing;
            for (const QString& kc : partCols) {
                if (!pkSet.contains(canonCol(driver, kc)))
                    missing.append(kc);
            }
            if (!missing.isEmpty()) {
                issues.append({PartitionValidationSeverity::Error,
                               quesail::trText(QStringLiteral("主键必须包含全部分区键列，当前缺失：%1"))
                                   .arg(missing.join(QStringLiteral(", "))),
                               missing});
            }
        }
        for (const auto& obj : draft.objects) {
            if (obj.kind != TableObjectKind::Index || !obj.unique)
                continue;
            QSet<QString> ukSet;
            const QStringList ukCols = !obj.columns.isEmpty()
                ? obj.columns
                : extractIndexKeyColumnNames(obj.expression, driver);
            for (const QString& uc : ukCols)
                ukSet.insert(canonCol(driver, uc));
            if (ukSet.isEmpty())
                continue;
            QStringList missing;
            for (const QString& kc : partCols) {
                if (!ukSet.contains(canonCol(driver, kc)))
                    missing.append(kc);
            }
            if (!missing.isEmpty()) {
                issues.append({PartitionValidationSeverity::Error,
                               quesail::trText(QStringLiteral("唯一索引 %1 必须包含分区键列：%2"))
                                   .arg(obj.name, missing.join(QStringLiteral(", "))),
                               {}});
            }
        }
    }
    return issues;
}

QString buildCreateTablePartitionClause(const ConnectionProfile& p, const TableDefinition& after) {
    const auto& spec = after.partitionSpec;
    if (!spec.enabled)
        return {};
    const DatabaseKind d = p.driver;
    if (spec.strategy == PartitionStrategy::CustomRaw && !spec.rawPartitionClause.trimmed().isEmpty())
        return QLatin1Char(' ') + spec.rawPartitionClause.trimmed();

    const QString keyExpr = effectiveKeyExpression(d, spec);
    if (d == DatabaseKind::SQLServer) {
        if (spec.sqlServerSchemeName.trimmed().isEmpty() || keyExpr.isEmpty())
            return {};
        const QString keyCol = !spec.keyColumns.isEmpty() ? spec.keyColumns.first() : keyExpr;
        return QStringLiteral(" ON %1(%2)")
            .arg(quoteIdentifier(spec.sqlServerSchemeName.trimmed(), d), quoteIdentifier(keyCol, d));
    }

    if (keyExpr.isEmpty())
        return {};

    if (isPgDdlEngine(d)) {
        return QStringLiteral(" PARTITION BY %1 (%2)").arg(partitionStrategyKey(spec.strategy), keyExpr);
    }

    if (isMySqlDdlEngine(d)) {
        QString out = QStringLiteral("\nPARTITION BY %1 (%2)").arg(partitionStrategyKey(spec.strategy), keyExpr);
        if (spec.subpartitionStrategy != PartitionStrategy::None) {
            const QString subKey = effectiveSubKeyExpression(d, spec);
            if (!subKey.isEmpty()) {
                out += QStringLiteral("\nSUBPARTITION BY %1 (%2)")
                           .arg(partitionStrategyKey(spec.subpartitionStrategy), subKey);
                if (spec.subpartitionCount > 0)
                    out += QStringLiteral("\nSUBPARTITIONS %1").arg(spec.subpartitionCount);
            }
        }
        const bool isHashOrKey = (spec.strategy == PartitionStrategy::Hash ||
                                  spec.strategy == PartitionStrategy::LinearHash ||
                                  spec.strategy == PartitionStrategy::Key ||
                                  spec.strategy == PartitionStrategy::LinearKey);
        if (spec.partitions.isEmpty()) {
            if (isHashOrKey && spec.hashPartitionCount > 0)
                out += QStringLiteral("\nPARTITIONS %1").arg(spec.hashPartitionCount);
            return out;
        }
        if (isHashOrKey && spec.hashPartitionCount > 0) {
            bool anyCustom = false;
            for (const auto& item : spec.partitions) {
                if (!item.tablespace.trimmed().isEmpty() || !item.comment.trimmed().isEmpty()) {
                    anyCustom = true;
                    break;
                }
            }
            if (!anyCustom) {
                out += QStringLiteral("\nPARTITIONS %1").arg(spec.hashPartitionCount);
                return out;
            }
        }
        QStringList defs;
        for (const auto& item : spec.partitions) {
            if (!item.name.trimmed().isEmpty())
                defs.append(buildMySqlPartitionDefLine(d, spec.strategy, item));
        }
        if (!defs.isEmpty())
            out += QStringLiteral("\n(\n%1\n)").arg(defs.join(QStringLiteral(",\n")));
        return out;
    }

    if (isOracleOrDmDdlEngine(d)) {
        const PartitionStrategy baseStrategy = (spec.strategy == PartitionStrategy::Interval)
            ? PartitionStrategy::Range
            : spec.strategy;
        QString out = QStringLiteral("\nPARTITION BY %1 (%2)").arg(partitionStrategyKey(baseStrategy), keyExpr);
        if (!spec.intervalExpression.trimmed().isEmpty())
            out += QStringLiteral("\nINTERVAL (%1)").arg(spec.intervalExpression.trimmed());
        if (spec.subpartitionStrategy != PartitionStrategy::None) {
            const QString subKey = effectiveSubKeyExpression(d, spec);
            if (!subKey.isEmpty()) {
                out += QStringLiteral("\nSUBPARTITION BY %1 (%2)")
                           .arg(partitionStrategyKey(spec.subpartitionStrategy), subKey);
            }
        }
        if (spec.partitions.isEmpty()) {
            if (baseStrategy == PartitionStrategy::Hash && spec.hashPartitionCount > 0)
                out += QStringLiteral("\nPARTITIONS %1").arg(spec.hashPartitionCount);
            return out;
        }
        QStringList defs;
        for (const auto& item : spec.partitions) {
            if (!item.name.trimmed().isEmpty())
                defs.append(buildOraclePartitionDefLine(d, baseStrategy, item));
        }
        if (!defs.isEmpty())
            out += QStringLiteral("\n(\n%1\n)").arg(defs.join(QStringLiteral(",\n")));
        return out;
    }

    return {};
}

QStringList buildPreCreateTablePartitionSql(const ConnectionProfile& p, const TableDefinition& after) {
    QStringList out;
    if (p.driver != DatabaseKind::SQLServer || !after.partitionSpec.enabled)
        return out;
    const auto& spec = after.partitionSpec;
    if (spec.sqlServerFunctionName.trimmed().isEmpty() || spec.sqlServerSchemeName.trimmed().isEmpty() ||
        spec.sqlServerBoundaryType.trimmed().isEmpty()) {
        return out;
    }
    QStringList bounds;
    for (const auto& item : spec.partitions) {
        const QString ub = item.upperBound.trimmed();
        if (!ub.isEmpty() && ub.compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) != 0)
            bounds.append(ub);
    }
    if (bounds.isEmpty())
        return out;
    const QString side = spec.sqlServerRangeSide == SqlServerRangeSide::Left
        ? QStringLiteral("LEFT")
        : QStringLiteral("RIGHT");
    const QString pf = quoteIdentifier(spec.sqlServerFunctionName.trimmed(), p.driver);
    const QString ps = quoteIdentifier(spec.sqlServerSchemeName.trimmed(), p.driver);
    out.append(QStringLiteral("CREATE PARTITION FUNCTION %1 (%2) AS RANGE %3 FOR VALUES (%4)")
                   .arg(pf, spec.sqlServerBoundaryType.trimmed(), side, bounds.join(QStringLiteral(", "))));
    if (int(spec.sqlServerFilegroups.size()) >= int(bounds.size()) + 1) {
        QStringList fgs;
        for (const QString& fg : spec.sqlServerFilegroups)
            fgs.append(quoteIdentifier(fg.trimmed(), p.driver));
        out.append(QStringLiteral("CREATE PARTITION SCHEME %1 AS PARTITION %2 TO (%3)")
                       .arg(ps, pf, fgs.join(QStringLiteral(", "))));
    } else {
        const QString fg = !spec.sqlServerFilegroups.isEmpty() && !spec.sqlServerFilegroups.first().trimmed().isEmpty()
            ? spec.sqlServerFilegroups.first().trimmed()
            : QStringLiteral("PRIMARY");
        out.append(QStringLiteral("CREATE PARTITION SCHEME %1 AS PARTITION %2 ALL TO (%3)")
                       .arg(ps, pf, quoteIdentifier(fg, p.driver)));
    }
    return out;
}

QStringList buildPostCreateTablePartitionSql(const ConnectionProfile& p, const TableDefinition& after) {
    QStringList out;
    if (!isPgDdlEngine(p.driver) || !after.partitionSpec.enabled)
        return out;
    for (const auto& item : after.partitionSpec.partitions) {
        if (item.name.trimmed().isEmpty())
            continue;
        PartitionOpRequest req;
        req.op = PartitionOpKind::Add;
        req.schema = after.node.schema;
        req.tableName = after.node.object;
        req.partitionName = item.name;
        req.targetSchema = item.schema.isEmpty() ? after.node.schema : item.schema;
        req.boundKind = item.boundKind;
        req.lowerBound = item.lowerBound;
        req.upperBound = item.upperBound;
        req.listValues = item.listValues;
        req.modulus = item.modulus;
        req.remainder = item.remainder;
        req.rawClause = item.rawBoundExpr;
        req.tablespace = item.tablespace;
        QString err;
        const auto stmts = buildPartitionOpSql(p.driver, req, &err);
        if (!err.isEmpty())
            throw std::runtime_error(err.toStdString());
        for (const QString& s : stmts)
            out.append(stripTrailingSemi(s));
    }
    return out;
}

QStringList buildAlterTablePartitionSql(const ConnectionProfile& p,
                                        const TableDefinition& before,
                                        const TableDefinition& after) {
    if (before.partitionSpec == after.partitionSpec)
        return {};
    const DatabaseKind d = p.driver;
    const QString tbl = qualifyTbl(d, after.node);
    const auto& b = before.partitionSpec;
    const auto& a = after.partitionSpec;

    if (!b.enabled && a.enabled) {
        if (isMySqlDdlEngine(d))
            return QStringList{QStringLiteral("ALTER TABLE %1%2").arg(tbl, buildCreateTablePartitionClause(p, after))};
        if (d == DatabaseKind::Oracle || d == DatabaseKind::OceanBaseOracle)
            return QStringList{QStringLiteral("ALTER TABLE %1 MODIFY%2 ONLINE").arg(tbl, buildCreateTablePartitionClause(p, after))};
        if (d == DatabaseKind::Dameng)
            return QStringList{QStringLiteral("ALTER TABLE %1 MODIFY%2").arg(tbl, buildCreateTablePartitionClause(p, after))};
        throw std::runtime_error(
            quesail::trText(QStringLiteral("当前数据库不支持将普通表在线转换为分区表，请通过数据迁移或重建表完成。")).toStdString());
    }

    if (b.enabled && !a.enabled) {
        if (isMySqlDdlEngine(d))
            return QStringList{QStringLiteral("ALTER TABLE %1 REMOVE PARTITIONING").arg(tbl)};
        throw std::runtime_error(
            quesail::trText(QStringLiteral("当前数据库不支持在线移除表分区定义，请通过数据迁移或重建表完成。")).toStdString());
    }

    if (!sameStrategyAndKey(d, b, a)) {
        if (isMySqlDdlEngine(d))
            return QStringList{QStringLiteral("ALTER TABLE %1%2").arg(tbl, buildCreateTablePartitionClause(p, after))};
        throw std::runtime_error(
            quesail::trText(QStringLiteral("修改已有表的分区策略或分区键需要重建表，请使用迁移或克隆工具。")).toStdString());
    }

    QStringList stmts;
    const QString schema = isMySqlDdlEngine(d)
        ? (after.node.database.isEmpty() ? after.node.schema : after.node.database)
        : after.node.schema;

    // MySQL HASH/KEY count adjustment when no explicit item diff is present
    const bool isHashOrKey = (a.strategy == PartitionStrategy::Hash || a.strategy == PartitionStrategy::LinearHash ||
                              a.strategy == PartitionStrategy::Key || a.strategy == PartitionStrategy::LinearKey);
    if (isMySqlDdlEngine(d) && isHashOrKey && b.hashPartitionCount != a.hashPartitionCount &&
        b.partitions == a.partitions) {
        const int delta = a.hashPartitionCount - b.hashPartitionCount;
        if (delta > 0)
            return QStringList{QStringLiteral("ALTER TABLE %1 ADD PARTITION PARTITIONS %2").arg(tbl).arg(delta)};
        if (delta < 0)
            return QStringList{QStringLiteral("ALTER TABLE %1 COALESCE PARTITION %2").arg(tbl).arg(-delta)};
    }

    QMap<QString, TablePartitionItem> beforeByName;
    for (const auto& item : b.partitions) {
        const QString key = item.originalName.isEmpty() ? item.name : item.originalName;
        if (!key.isEmpty())
            beforeByName.insert(key, item);
    }

    QSet<QString> keptOriginals;
    for (const auto& item : a.partitions) {
        if (!item.originalName.isEmpty() && beforeByName.contains(item.originalName))
            keptOriginals.insert(item.originalName);
    }

    // 1. Drops
    for (auto it = beforeByName.constBegin(); it != beforeByName.constEnd(); ++it) {
        if (keptOriginals.contains(it.key()))
            continue;
        PartitionOpRequest req;
        req.op = PartitionOpKind::Drop;
        req.schema = schema;
        req.tableName = after.node.object;
        req.partitionName = it.value().name;
        req.targetSchema = it.value().schema.isEmpty() ? schema : it.value().schema;
        req.updateGlobalIndexes = true;
        QString err;
        const auto s = buildPartitionOpSql(d, req, &err);
        if (!err.isEmpty())
            throw std::runtime_error(err.toStdString());
        for (const QString& line : s)
            stmts.append(stripTrailingSemi(line));
    }

    // 2. Adds & Modifications
    for (const auto& item : a.partitions) {
        if (item.originalName.isEmpty() || !beforeByName.contains(item.originalName)) {
            PartitionOpRequest req;
            req.op = PartitionOpKind::Add;
            req.schema = schema;
            req.tableName = after.node.object;
            req.partitionName = item.name;
            req.targetSchema = item.schema.isEmpty() ? schema : item.schema;
            req.boundKind = item.boundKind;
            req.lowerBound = item.lowerBound;
            req.upperBound = item.upperBound;
            req.listValues = item.listValues;
            req.modulus = item.modulus;
            req.remainder = item.remainder;
            req.rawClause = item.rawBoundExpr;
            req.tablespace = item.tablespace;
            QString err;
            const auto s = buildPartitionOpSql(d, req, &err);
            if (!err.isEmpty())
                throw std::runtime_error(err.toStdString());
            for (const QString& line : s)
                stmts.append(stripTrailingSemi(line));
            continue;
        }

        const auto& old = beforeByName.value(item.originalName);
        if (!sameBound(old, item)) {
            if (isMySqlDdlEngine(d)) {
                PartitionOpRequest req;
                req.op = PartitionOpKind::Reorganize;
                req.schema = schema;
                req.tableName = after.node.object;
                req.partitionName = old.name;
                req.rawClause = buildMySqlPartitionDefLine(d, a.strategy, item).trimmed();
                QString err;
                const auto s = buildPartitionOpSql(d, req, &err);
                if (!err.isEmpty())
                    throw std::runtime_error(err.toStdString());
                for (const QString& line : s)
                    stmts.append(stripTrailingSemi(line));
            } else if (isPgDdlEngine(d)) {
                PartitionOpRequest detach;
                detach.op = PartitionOpKind::Detach;
                detach.schema = schema;
                detach.tableName = after.node.object;
                detach.partitionName = old.name;
                detach.targetSchema = old.schema.isEmpty() ? schema : old.schema;
                PartitionOpRequest attach;
                attach.op = PartitionOpKind::Attach;
                attach.schema = schema;
                attach.tableName = after.node.object;
                attach.partitionName = item.name;
                attach.targetTableName = old.name;
                attach.targetSchema = item.schema.isEmpty() ? schema : item.schema;
                attach.boundKind = item.boundKind;
                attach.lowerBound = item.lowerBound;
                attach.upperBound = item.upperBound;
                attach.listValues = item.listValues;
                attach.modulus = item.modulus;
                attach.remainder = item.remainder;
                attach.rawClause = item.rawBoundExpr;
                QString err;
                const auto ds = buildPartitionOpSql(d, detach, &err);
                if (!err.isEmpty())
                    throw std::runtime_error(err.toStdString());
                const auto as = buildPartitionOpSql(d, attach, &err);
                if (!err.isEmpty())
                    throw std::runtime_error(err.toStdString());
                for (const QString& line : ds)
                    stmts.append(stripTrailingSemi(line));
                for (const QString& line : as)
                    stmts.append(stripTrailingSemi(line));
            } else {
                throw std::runtime_error(
                    quesail::trText(QStringLiteral("修改分区 %1 的边界请使用「分区管理」中的拆分或合并操作。"))
                        .arg(old.name)
                        .toStdString());
            }
        } else if (old.tablespace.trimmed() != item.tablespace.trimmed() && !item.tablespace.trimmed().isEmpty()) {
            PartitionOpRequest req;
            req.op = PartitionOpKind::MoveTablespace;
            req.schema = schema;
            req.tableName = after.node.object;
            req.partitionName = item.name;
            req.targetSchema = item.schema.isEmpty() ? schema : item.schema;
            req.tablespace = item.tablespace;
            req.updateGlobalIndexes = true;
            QString err;
            const auto s = buildPartitionOpSql(d, req, &err);
            if (!err.isEmpty())
                throw std::runtime_error(err.toStdString());
            for (const QString& line : s)
                stmts.append(stripTrailingSemi(line));
        }
    }
    return stmts;
}

} // namespace quesail
