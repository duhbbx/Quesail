// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/bulk_tables.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <tuple>

namespace quesail {
namespace {
using K = DatabaseKind;

bool policyMysqlFamily(K k) { return isMySqlFamily(k) || isAnalyticalMySql(k); }

bool policyIsSystemScope(const QString& scope, K driver) {
    const auto name = scope.toLower();
    if (name == QLatin1String("information_schema") || name == QLatin1String("sys") ||
        name == QLatin1String("system") || name == QLatin1String("system_schema"))
        return true;
    if (usesPostgresCompatibleSql(driver) &&
        (name.startsWith(QLatin1String("pg_")) || name.startsWith(QLatin1String("_timescaledb")) ||
         name == QLatin1String("crdb_internal")))
        return true;
    if (policyMysqlFamily(driver) &&
        QStringList{QStringLiteral("mysql"), QStringLiteral("performance_schema"),
                    QStringLiteral("oceanbase"), QStringLiteral("internal")}.contains(name))
        return true;
    if (driver == K::GBase8a &&
        QStringList{QStringLiteral("gbase"), QStringLiteral("gclusterdb"),
                    QStringLiteral("gctmpdb"), QStringLiteral("performance_schema")}.contains(name))
        return true;
    if (driver == K::TiDB &&
        (name == QLatin1String("metrics_schema") || name == QLatin1String("inspection_schema")))
        return true;
    if (driver == K::PolarDbX &&
        (name == QLatin1String("__cdc__") || name == QLatin1String("__meta_db__")))
        return true;
    if (driver == K::SQLServer &&
        QStringList{QStringLiteral("master"), QStringLiteral("model"),
                    QStringLiteral("msdb"), QStringLiteral("tempdb")}.contains(name))
        return true;
    if ((usesOracleSql(driver) || driver == K::Dameng) &&
        QStringList{QStringLiteral("sysaux"), QStringLiteral("xdb"), QStringLiteral("outln"),
                    QStringLiteral("mdsys"), QStringLiteral("ordsys"), QStringLiteral("dbsnmp"),
                    QStringLiteral("dvsys"), QStringLiteral("ctxsys"), QStringLiteral("wmsys")}.contains(name))
        return true;
    if (driver == K::Db2 && name.startsWith(QLatin1String("sys"))) return true;
    if (driver == K::Snowflake &&
        (name == QLatin1String("snowflake") || name == QLatin1String("snowflake_sample_data")))
        return true;
    if (driver == K::DatabricksSql && name == QLatin1String("samples")) return true;
    if (driver == K::Impala && name == QLatin1String("_impala_builtins")) return true;
    if (isCqlFamily(driver) && name.startsWith(QLatin1String("system"))) return true;
    return isMongoFamily(driver) &&
           QStringList{QStringLiteral("admin"), QStringLiteral("local"), QStringLiteral("config")}.contains(name);
}

QString policyTableKey(const CatalogNode& node, K k) {
    if (k == K::Access) return node.object.toCaseFolded();
    if (k == K::Impala) return (node.database + QChar(0x1f) + node.object).toCaseFolded();
    if (isTrinoFamily(k) || k == K::Snowflake || k == K::DatabricksSql || usesSparkObjectDialect(k))
        return node.database + QChar(0x1f) + node.schema + QChar(0x1f) + node.object;
    if (policyMysqlFamily(k) || k == K::GBase8a || k == K::ClickHouse || isCqlFamily(k))
        return (node.database.isEmpty() ? node.schema : node.database) + QChar(0x1f) + node.object;
    if (k == K::SQLite || k == K::Rqlite || k == K::CloudflareD1 || k == K::Turso)
        return node.object.toCaseFolded();
    if (k == K::DuckDb) return (node.schema + QChar(0x1f) + node.object).toCaseFolded();
    return node.schema + QChar(0x1f) + node.object;
}

} // namespace

ForeignKeyDeleteRule parseForeignKeyDeleteRule(const QString& raw) {
    const auto normalized = raw.trimmed().toUpper();
    if (normalized.isEmpty()) return ForeignKeyDeleteRule::NoAction;
    if (normalized == QLatin1String("CASCADE") || normalized == QLatin1String("C") || normalized == QLatin1String("0"))
        return ForeignKeyDeleteRule::Cascade;
    if (normalized == QLatin1String("RESTRICT") || normalized == QLatin1String("R") || normalized == QLatin1String("1"))
        return ForeignKeyDeleteRule::Restrict;
    if (normalized == QLatin1String("SET NULL") || normalized == QLatin1String("SET_NULL") ||
        normalized == QLatin1String("N") || normalized == QLatin1String("2"))
        return ForeignKeyDeleteRule::SetNull;
    if (normalized == QLatin1String("SET DEFAULT") || normalized == QLatin1String("SET_DEFAULT") ||
        normalized == QLatin1String("D") || normalized == QLatin1String("4"))
        return ForeignKeyDeleteRule::SetDefault;
    return ForeignKeyDeleteRule::NoAction;
}

QString foreignKeyDeleteRuleLabel(ForeignKeyDeleteRule rule) {
    if (rule == ForeignKeyDeleteRule::Cascade)
        return quesail::trText(QStringLiteral("ON DELETE CASCADE（级联删除）"));
    if (rule == ForeignKeyDeleteRule::SetNull)
        return quesail::trText(QStringLiteral("ON DELETE SET NULL（级联置空）"));
    if (rule == ForeignKeyDeleteRule::SetDefault)
        return quesail::trText(QStringLiteral("ON DELETE SET DEFAULT（级联置为默认值）"));
    if (rule == ForeignKeyDeleteRule::Restrict)
        return quesail::trText(QStringLiteral("ON DELETE RESTRICT（阻止删除）"));
    return quesail::trText(QStringLiteral("ON DELETE NO ACTION（禁止违反引用）"));
}

TableClearPolicy tableClearPolicy(DatabaseKind k) {
    TableClearPolicy policy;
    if (k == K::Dameng) {
        policy.constraintSyntax = BulkConstraintToggleSyntax::DamengSuffix;
        policy.truncateFkStrategy = BulkTruncateFkStrategy::ExternalConstraintToggle;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::ExternalConstraintToggle;
        policy.selfRefNeedsCycleHandling = true;
        policy.deleteTransactional = true;
        policy.truncateTransactional = false;
        policy.supportsDeferConstraints = true;
        return policy;
    }
    if (usesOracleSql(k)) {
        policy.constraintSyntax = BulkConstraintToggleSyntax::OraclePrefix;
        policy.truncateFkStrategy = BulkTruncateFkStrategy::ExternalConstraintToggle;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::ExternalConstraintToggle;
        policy.selfRefNeedsCycleHandling = true;
        policy.deleteTransactional = true;
        policy.truncateTransactional = false;
        policy.supportsDeferConstraints = true;
        return policy;
    }
    if (usesPostgresCompatibleSql(k) && k != K::Doltgres && k != K::CockroachDb) {
        policy.truncateFkStrategy = BulkTruncateFkStrategy::MultiTableAtomic;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::PgDeferOrTempDrop;
        policy.selfRefNeedsCycleHandling = false;
        policy.supportsMultiTableTruncate = true;
        policy.deleteTransactional = true;
        policy.truncateTransactional = true;
        policy.supportsDeferConstraints = true;
        return policy;
    }
    if (k == K::CockroachDb) {
        policy.truncateFkStrategy = BulkTruncateFkStrategy::MultiTableAtomic;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::BlockManualBreak;
        policy.supportsMultiTableTruncate = true;
        policy.deleteTransactional = true;
        policy.truncateTransactional = true;
        return policy;
    }
    if (k == K::Doltgres) {
        policy.truncateFkStrategy = BulkTruncateFkStrategy::BlockRecommendDelete;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::BlockManualBreak;
        policy.deleteTransactional = true;
        return policy;
    }
    if (isMySqlFamily(k) && k != K::PolarDbX && k != K::Dolt) {
        policy.truncateFkStrategy = BulkTruncateFkStrategy::SessionDisableFk;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::SessionDisableFk;
        policy.selfRefNeedsCycleHandling = true;
        policy.supportsSessionFkToggle = true;
        policy.deleteTransactional = true;
        policy.truncateTransactional = false;
        return policy;
    }
    if (k == K::PolarDbX || k == K::Dolt) {
        policy.truncateFkStrategy = BulkTruncateFkStrategy::BlockRecommendDelete;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::BlockManualBreak;
        policy.selfRefNeedsCycleHandling = true;
        policy.deleteTransactional = true;
        return policy;
    }
    if (k == K::SQLServer) {
        policy.constraintSyntax = BulkConstraintToggleSyntax::SqlServerNocheck;
        policy.truncateFkStrategy = BulkTruncateFkStrategy::BlockRecommendDelete;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::SqlServerNocheckInTx;
        policy.selfRefNeedsCycleHandling = true;
        policy.deleteTransactional = true;
        policy.truncateTransactional = true;
        return policy;
    }
    if (k == K::SQLite) {
        policy.truncateFkStrategy = BulkTruncateFkStrategy::None;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::DeferInTx;
        policy.selfRefNeedsCycleHandling = true;
        policy.supportsSessionFkToggle = true;
        policy.deleteTransactional = true;
        policy.truncateTransactional = true;
        policy.supportsDeferConstraints = true;
        return policy;
    }
    if (k == K::Rqlite || k == K::CloudflareD1 || k == K::Turso) {
        policy.truncateFkStrategy = BulkTruncateFkStrategy::BlockRecommendDelete;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::BlockManualBreak;
        policy.selfRefNeedsCycleHandling = true;
        policy.deleteTransactional = false;
        return policy;
    }
    if (isH2Family(k)) {
        policy.constraintSyntax = BulkConstraintToggleSyntax::H2ReferentialIntegrity;
        policy.truncateFkStrategy = BulkTruncateFkStrategy::BlockRecommendDelete;
        policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::H2ReferentialIntegrity;
        policy.selfRefNeedsCycleHandling = true;
        policy.deleteTransactional = true;
        return policy;
    }
    policy.truncateFkStrategy = BulkTruncateFkStrategy::BlockRecommendDelete;
    policy.cycleDeleteStrategy = BulkCycleDeleteStrategy::BlockManualBreak;
    policy.selfRefNeedsCycleHandling = (k == K::Firebird || k == K::Db2 || k == K::HsqlDb ||
                                        k == K::Derby || k == K::YashanDb || k == K::SapHana);
    policy.deleteTransactional = true;
    return policy;
}

QPair<QString, QString> formatConstraintToggleSql(DatabaseKind kind,
                                                  const QString& qualifiedTable,
                                                  const QString& quotedConstraintName,
                                                  bool validated) {
    const auto syntax = tableClearPolicy(kind).constraintSyntax;
    if (syntax == BulkConstraintToggleSyntax::DamengSuffix) {
        const auto disableSql = QStringLiteral("ALTER TABLE %1 DISABLE CONSTRAINT %2")
                                    .arg(qualifiedTable, quotedConstraintName);
        const auto enableSql = validated
            ? QStringLiteral("ALTER TABLE %1 ENABLE CONSTRAINT %2").arg(qualifiedTable, quotedConstraintName)
            : QStringLiteral("ALTER TABLE %1 ENABLE CONSTRAINT %2 NOVALIDATE").arg(qualifiedTable, quotedConstraintName);
        return qMakePair(disableSql, enableSql);
    }
    if (syntax == BulkConstraintToggleSyntax::OraclePrefix) {
        const auto disableSql = QStringLiteral("ALTER TABLE %1 DISABLE NOVALIDATE CONSTRAINT %2")
                                    .arg(qualifiedTable, quotedConstraintName);
        const auto enableSql = validated
            ? QStringLiteral("ALTER TABLE %1 ENABLE VALIDATE CONSTRAINT %2").arg(qualifiedTable, quotedConstraintName)
            : QStringLiteral("ALTER TABLE %1 ENABLE NOVALIDATE CONSTRAINT %2").arg(qualifiedTable, quotedConstraintName);
        return qMakePair(disableSql, enableSql);
    }
    if (syntax == BulkConstraintToggleSyntax::SqlServerNocheck) {
        const auto disableSql = QStringLiteral("ALTER TABLE %1 NOCHECK CONSTRAINT %2")
                                    .arg(qualifiedTable, quotedConstraintName);
        const auto enableSql = validated
            ? QStringLiteral("ALTER TABLE %1 WITH CHECK CHECK CONSTRAINT %2").arg(qualifiedTable, quotedConstraintName)
            : QStringLiteral("ALTER TABLE %1 WITH NOCHECK CHECK CONSTRAINT %2").arg(qualifiedTable, quotedConstraintName);
        return qMakePair(disableSql, enableSql);
    }
    if (syntax == BulkConstraintToggleSyntax::H2ReferentialIntegrity) {
        return qMakePair(QStringLiteral("ALTER TABLE %1 SET REFERENTIAL_INTEGRITY FALSE").arg(qualifiedTable),
                         QStringLiteral("ALTER TABLE %1 SET REFERENTIAL_INTEGRITY TRUE CHECK").arg(qualifiedTable));
    }
    return {};
}

BulkTableInventory expandBulkTableInventoryWithReferencingChildren(const BulkTableInventory& in,
                                                                   DatabaseKind kind) {
    BulkTableInventory out = in;
    out.includeReferencingChildren = true;
    const auto& pool = in.allReferences.isEmpty() ? in.references : in.allReferences;
    QHash<QString, CatalogNode> catalogByKey;
    for (const auto& node : in.allTables)
        catalogByKey.insert(policyTableKey(node, kind), node);
    for (const auto& node : in.tables)
        catalogByKey.insert(policyTableKey(node, kind), node);

    QSet<QString> included;
    QVector<QString> queue;
    for (const auto& node : out.tables) {
        const auto key = policyTableKey(node, kind);
        if (!included.contains(key)) {
            included.insert(key);
            queue.append(key);
        }
    }

    for (int idx = 0; idx < queue.size(); ++idx) {
        const auto parentKey = queue.at(idx);
        for (const auto& fk : pool) {
            if (policyTableKey(fk.parent, kind) != parentKey) continue;
            const auto childKey = policyTableKey(fk.child, kind);
            if (included.contains(childKey)) continue;
            if (policyIsSystemScope(fk.child.schema, kind) || policyIsSystemScope(fk.child.database, kind))
                continue;
            included.insert(childKey);
            auto childNode = catalogByKey.contains(childKey) ? catalogByKey.value(childKey) : fk.child;
            if (childNode.database.isEmpty() && !out.tables.isEmpty())
                childNode.database = out.tables.front().database;
            out.tables.append(childNode);
            queue.append(childKey);
        }
    }

    std::sort(out.tables.begin(), out.tables.end(), [&](const CatalogNode& a, const CatalogNode& b) {
        return policyTableKey(a, kind) < policyTableKey(b, kind);
    });

    out.references.clear();
    QSet<QString> seenRefs;
    for (const auto& fk : pool) {
        if (!included.contains(policyTableKey(fk.parent, kind))) continue;
        const auto refKey = policyTableKey(fk.child, kind) + QChar(0x1f) +
                            policyTableKey(fk.parent, kind) + QChar(0x1f) + fk.name;
        if (seenRefs.contains(refKey)) continue;
        seenRefs.insert(refKey);
        out.references.append(fk);
    }
    std::sort(out.references.begin(), out.references.end(), [&](const BulkReference& a, const BulkReference& b) {
        return std::make_tuple(policyTableKey(a.child, kind), policyTableKey(a.parent, kind), a.name) <
               std::make_tuple(policyTableKey(b.child, kind), policyTableKey(b.parent, kind), b.name);
    });
    return out;
}

} // namespace quesail
