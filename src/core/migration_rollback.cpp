// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_rollback.hpp"

#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

using K = DatabaseKind;

bool isPgLike(K kind) {
    return usesPostgresCompatibleSql(kind) || usesPostgresCatalogDdl(kind) ||
           isDistributedPostgres(kind) || kind == K::OpenGauss || kind == K::GaussDb ||
           kind == K::MogDb || kind == K::Vastbase || kind == K::GBase8c ||
           kind == K::Kingbase || kind == K::UxDb;
}

bool isMySqlLike(K kind) {
    return isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == K::OceanBase;
}

QString formatQualifiedDropName(K kind, const QString &schema, const QString &objectName) {
    const QString qObj = quoteIdentifier(objectName, kind);
    const QString s = schema.trimmed();
    if (s.isEmpty() || kind == K::SQLite)
        return qObj;
    return quoteIdentifier(s, kind) + QLatin1Char('.') + qObj;
}

int rollbackPriority(MigrationObjectKind kind) {
    // Lower number drops FIRST (reverse dependency order).
    if (kind == MigrationObjectKind::Trigger) return 10;
    if (kind == MigrationObjectKind::MaterializedView) return 20;
    if (kind == MigrationObjectKind::View) return 25;
    if (kind == MigrationObjectKind::Package) return 40;
    if (kind == MigrationObjectKind::Procedure) return 45;
    if (kind == MigrationObjectKind::Function) return 50;
    if (kind == MigrationObjectKind::Index) return 55;
    if (kind == MigrationObjectKind::ForeignKey) return 58;
    if (kind == MigrationObjectKind::Constraint) return 59;
    if (kind == MigrationObjectKind::Table) return 70;
    if (kind == MigrationObjectKind::Sequence) return 80;
    if (kind == MigrationObjectKind::Type) return 85;
    if (kind == MigrationObjectKind::DbLink) return 90;
    return 60;
}

QString buildSchemaDropSql(K kind, const QString &schema) {
    const QString s = schema.trimmed();
    if (s.isEmpty() || kind == K::SQLite)
        return {};
    const QString qS = quoteIdentifier(s, kind);
    if (isMySqlLike(kind))
        return QStringLiteral("DROP DATABASE IF EXISTS ") + qS;
    if (isPgLike(kind))
        return QStringLiteral("DROP SCHEMA IF EXISTS %1 CASCADE").arg(qS);
    if (kind == K::SQLServer)
        return QStringLiteral("DROP SCHEMA IF EXISTS %1").arg(qS);
    if (kind == K::ClickHouse)
        return QStringLiteral("DROP DATABASE IF EXISTS ") + qS;
    return {};
}

bool isTableDataOrSubObject(MigrationObjectKind kind) {
    return kind == MigrationObjectKind::TableData;
}

// Orders table names so child FK tables (which depend on parents) appear BEFORE parents.
QStringList reverseTopologicalTableOrder(const QVector<const MigrationObjectPlan *> &tables) {
    QHash<QString, QSet<QString>> childrenOfParent; // parent -> children that depend on it
    QHash<QString, int> outDegree;                  // count of un-dropped children
    QHash<QString, QString> keyToCanon;
    QStringList allKeys;

    for (int i = 0; i < int(tables.size()); ++i) {
        const auto *t = tables.at(i);
        const QString name = (t->targetName.trimmed().isEmpty() ? t->name : t->targetName).trimmed().toLower();
        const QString key = name;
        if (!keyToCanon.contains(key)) {
            keyToCanon.insert(key, name);
            allKeys.append(key);
            outDegree.insert(key, 0);
        }
    }

    for (int i = 0; i < int(tables.size()); ++i) {
        const auto *t = tables.at(i);
        const QString childKey = (t->targetName.trimmed().isEmpty() ? t->name : t->targetName).trimmed().toLower();
        for (int j = 0; j < int(t->dependsOn.size()); ++j) {
            QString dep = t->dependsOn.at(j).trimmed().toLower();
            const int dot = dep.lastIndexOf(QLatin1Char('.'));
            if (dot >= 0) dep = dep.mid(dot + 1);
            if (dep == childKey || !keyToCanon.contains(dep))
                continue;
            if (!childrenOfParent[dep].contains(childKey)) {
                childrenOfParent[dep].insert(childKey);
                outDegree[dep] = outDegree.value(dep) + 1;
            }
        }
        for (int j = 0; j < int(t->referencedBy.size()); ++j) {
            QString ref = t->referencedBy.at(j).trimmed().toLower();
            const int dot = ref.lastIndexOf(QLatin1Char('.'));
            if (dot >= 0) ref = ref.mid(dot + 1);
            if (ref == childKey || !keyToCanon.contains(ref))
                continue;
            if (!childrenOfParent[childKey].contains(ref)) {
                childrenOfParent[childKey].insert(ref);
                outDegree[childKey] = outDegree.value(childKey) + 1;
            }
        }
    }

    QStringList ready;
    for (int i = 0; i < int(allKeys.size()); ++i) {
        if (outDegree.value(allKeys.at(i)) == 0)
            ready.append(allKeys.at(i));
    }

    QStringList ordered;
    QSet<QString> emitted;
    while (!ready.isEmpty()) {
        const QString cur = ready.takeFirst();
        if (emitted.contains(cur))
            continue;
        emitted.insert(cur);
        ordered.append(cur);
        // Decrease remaining children count of every parent that cur depended on
        for (auto it = childrenOfParent.begin(); it != childrenOfParent.end(); ++it) {
            if (it.value().remove(cur)) {
                const QString parent = it.key();
                const int nextDeg = outDegree.value(parent) - 1;
                outDegree[parent] = nextDeg;
                if (nextDeg == 0 && !emitted.contains(parent))
                    ready.append(parent);
            }
        }
    }
    // Append any cycle participants deterministically
    for (int i = 0; i < int(allKeys.size()); ++i) {
        if (!emitted.contains(allKeys.at(i)))
            ordered.append(allKeys.at(i));
    }
    return ordered;
}

} // namespace

QString buildMigrationObjectDropSql(DatabaseKind targetDriver,
                                    const QString &schema,
                                    const QString &objectName,
                                    MigrationObjectKind kind) {
    const QString obj = objectName.trimmed();
    if (obj.isEmpty())
        return {};
    const QString qName = formatQualifiedDropName(targetDriver, schema, obj);
    const bool pg = isPgLike(targetDriver);
    const bool ora = usesOracleSql(targetDriver);
    const bool dm = (targetDriver == K::Dameng || targetDriver == K::YashanDb);
    const bool my = isMySqlLike(targetDriver);

    if (kind == MigrationObjectKind::Table) {
        if (ora)
            return QStringLiteral("DROP TABLE %1 CASCADE CONSTRAINTS PURGE").arg(qName);
        if (dm)
            return QStringLiteral("DROP TABLE IF EXISTS %1 CASCADE").arg(qName);
        if (pg)
            return QStringLiteral("DROP TABLE IF EXISTS %1 CASCADE").arg(qName);
        if (targetDriver == K::SQLServer || targetDriver == K::SQLite || my || targetDriver == K::ClickHouse)
            return QStringLiteral("DROP TABLE IF EXISTS %1").arg(qName);
        return QStringLiteral("DROP TABLE %1").arg(qName);
    }
    if (kind == MigrationObjectKind::View) {
        if (ora || dm)
            return QStringLiteral("DROP VIEW %1").arg(qName);
        if (pg)
            return QStringLiteral("DROP VIEW IF EXISTS %1 CASCADE").arg(qName);
        return QStringLiteral("DROP VIEW IF EXISTS %1").arg(qName);
    }
    if (kind == MigrationObjectKind::MaterializedView) {
        if (ora || dm)
            return QStringLiteral("DROP MATERIALIZED VIEW %1").arg(qName);
        if (pg)
            return QStringLiteral("DROP MATERIALIZED VIEW IF EXISTS %1 CASCADE").arg(qName);
        return QStringLiteral("DROP MATERIALIZED VIEW IF EXISTS %1").arg(qName);
    }
    if (kind == MigrationObjectKind::Trigger) {
        if (ora || dm)
            return QStringLiteral("DROP TRIGGER %1").arg(qName);
        return QStringLiteral("DROP TRIGGER IF EXISTS %1").arg(qName);
    }
    if (kind == MigrationObjectKind::Sequence) {
        if (ora || dm)
            return QStringLiteral("DROP SEQUENCE %1").arg(qName);
        if (pg)
            return QStringLiteral("DROP SEQUENCE IF EXISTS %1 CASCADE").arg(qName);
        return QStringLiteral("DROP SEQUENCE IF EXISTS %1").arg(qName);
    }
    if (kind == MigrationObjectKind::Procedure) {
        if (ora || dm)
            return QStringLiteral("DROP PROCEDURE %1").arg(qName);
        if (pg)
            return QStringLiteral("DROP PROCEDURE IF EXISTS %1 CASCADE").arg(qName);
        return QStringLiteral("DROP PROCEDURE IF EXISTS %1").arg(qName);
    }
    if (kind == MigrationObjectKind::Function) {
        if (ora || dm)
            return QStringLiteral("DROP FUNCTION %1").arg(qName);
        if (pg)
            return QStringLiteral("DROP FUNCTION IF EXISTS %1 CASCADE").arg(qName);
        return QStringLiteral("DROP FUNCTION IF EXISTS %1").arg(qName);
    }
    if (kind == MigrationObjectKind::Package) {
        return QStringLiteral("DROP PACKAGE %1").arg(qName);
    }
    if (kind == MigrationObjectKind::Type) {
        if (pg)
            return QStringLiteral("DROP TYPE IF EXISTS %1 CASCADE").arg(qName);
        if (ora || dm)
            return QStringLiteral("DROP TYPE %1 FORCE").arg(qName);
        return QStringLiteral("DROP TYPE IF EXISTS %1").arg(qName);
    }
    if (kind == MigrationObjectKind::DbLink) {
        return QStringLiteral("DROP DATABASE LINK %1").arg(qName);
    }
    return {};
}

MigrationRollbackPlan buildMigrationRollbackPlan(const ConnectionProfile &target,
                                                 const MigrationTaskPlan &plan,
                                                 const MigrationTaskReport &report,
                                                 bool includeCreatedTargetSchema) {
    MigrationRollbackPlan rb;
    rb.taskId = report.taskId.isEmpty() ? plan.taskId : report.taskId;
    rb.targetDriver = target.driver;
    rb.targetSchema = plan.targetSchema.trimmed();
    rb.includeTargetSchemaDrop = includeCreatedTargetSchema;
    if (includeCreatedTargetSchema)
        rb.targetSchemaDropSql = buildSchemaDropSql(target.driver, rb.targetSchema);

    QHash<QString, const MigrationObjectPlan *> planByKey;
    QVector<const MigrationObjectPlan *> tablePlans;
    for (int i = 0; i < int(plan.objects.size()); ++i) {
        const auto &po = plan.objects.at(i);
        planByKey.insert(po.objectKey, &po);
        if (po.kind == MigrationObjectKind::Table)
            tablePlans.append(&po);
    }

    const QStringList tableDropOrder = reverseTopologicalTableOrder(tablePlans);
    QHash<QString, int> tableRank;
    for (int i = 0; i < int(tableDropOrder.size()); ++i)
        tableRank.insert(tableDropOrder.at(i), i);

    QSet<QString> seen;
    for (int i = 0; i < int(report.objects.size()); ++i) {
        const auto &ro = report.objects.at(i);
        if (isTableDataOrSubObject(ro.kind))
            continue;
        const bool wasCreated = ro.schemaApplied ||
                                ro.status == QLatin1String("success") ||
                                ro.status == QLatin1String("warning") ||
                                ro.status == QLatin1String("resolved");
        if (!wasCreated)
            continue;

        const QString targetName = ro.targetName.trimmed().isEmpty() ? ro.objectName.trimmed() : ro.targetName.trimmed();
        if (targetName.isEmpty())
            continue;
        const QString dedupKey = QStringLiteral("%1:%2:%3").arg(int(ro.kind)).arg(rb.targetSchema.toLower(), targetName.toLower());
        if (seen.contains(dedupKey))
            continue;
        seen.insert(dedupKey);

        const QString dropSql = buildMigrationObjectDropSql(target.driver, rb.targetSchema, targetName, ro.kind);
        if (dropSql.isEmpty())
            continue;

        MigrationRollbackItem item;
        item.objectKey = ro.objectKey;
        item.schema = rb.targetSchema;
        item.objectName = targetName;
        item.kind = ro.kind;
        item.dropSql = dropSql;
        item.selected = true;
        rb.items.append(item);
    }

    std::stable_sort(rb.items.begin(), rb.items.end(),
                     [&](const MigrationRollbackItem &a, const MigrationRollbackItem &b) {
                         const int pa = rollbackPriority(a.kind);
                         const int pb = rollbackPriority(b.kind);
                         if (pa != pb)
                             return pa < pb;
                         if (a.kind == MigrationObjectKind::Table && b.kind == MigrationObjectKind::Table) {
                             const int ra = tableRank.value(a.objectName.toLower(), 100000);
                             const int rbIdx = tableRank.value(b.objectName.toLower(), 100000);
                             if (ra != rbIdx)
                                 return ra < rbIdx;
                         }
                         return a.objectName.compare(b.objectName, Qt::CaseInsensitive) < 0;
                     });

    if (rb.items.isEmpty()) {
        rb.warnings.append(trText(QStringLiteral("当前迁移报告中没有可回滚的新建对象。")));
    }
    return rb;
}

QString exportMigrationRollbackSql(const MigrationRollbackPlan &rollbackPlan) {
    QString out;
    out += trText(QStringLiteral("-- Quesail 迁移一键回滚脚本\n"));
    out += trText(QStringLiteral("-- 目标数据库: %1 | Schema: %2 | 对象数: %3\n\n"))
               .arg(databaseKindName(rollbackPlan.targetDriver),
                    rollbackPlan.targetSchema.isEmpty() ? QStringLiteral("(default)") : rollbackPlan.targetSchema)
               .arg(int(rollbackPlan.items.size()));
    for (int i = 0; i < int(rollbackPlan.items.size()); ++i) {
        const auto &item = rollbackPlan.items.at(i);
        if (!item.selected || item.dropSql.trimmed().isEmpty())
            continue;
        out += item.dropSql.trimmed() + QStringLiteral(";\n");
    }
    if (rollbackPlan.includeTargetSchemaDrop && !rollbackPlan.targetSchemaDropSql.trimmed().isEmpty()) {
        out += QLatin1Char('\n') + rollbackPlan.targetSchemaDropSql.trimmed() + QStringLiteral(";\n");
    }
    return out;
}

MigrationRollbackReport executeMigrationRollback(
    const ConnectionProfile &target,
    MigrationRollbackPlan &rollbackPlan,
    const Cancellation &cancel,
    const std::function<void(int done, int total, const MigrationRollbackItem &)> &progress) {
    MigrationRollbackReport rep;
    QElapsedTimer timer;
    timer.start();

    int totalSelected = 0;
    for (int i = 0; i < int(rollbackPlan.items.size()); ++i) {
        if (rollbackPlan.items.at(i).selected && !rollbackPlan.items.at(i).dropSql.trimmed().isEmpty())
            ++totalSelected;
    }

    if (totalSelected == 0 && !(rollbackPlan.includeTargetSchemaDrop && !rollbackPlan.targetSchemaDropSql.trimmed().isEmpty())) {
        rep.succeeded = true;
        rep.elapsedMs = timer.elapsed();
        rep.summary = trText(QStringLiteral("没有需要回滚的选中对象。"));
        return rep;
    }

    std::unique_ptr<Database> db;
    try {
        db = connectDatabase(target);
    } catch (const std::exception &ex) {
        rep.failedCount = totalSelected;
        rep.elapsedMs = timer.elapsed();
        rep.summary = trText(QStringLiteral("连接目标库失败：%1")).arg(QString::fromUtf8(ex.what()));
        return rep;
    }
    if (!db || !db->healthy()) {
        rep.failedCount = totalSelected;
        rep.elapsedMs = timer.elapsed();
        rep.summary = trText(QStringLiteral("目标数据库连接不可用。"));
        return rep;
    }

    const bool sqliteFkGuard = (target.driver == K::SQLite);
    const bool mysqlFkGuard = isMySqlLike(target.driver);
    if (sqliteFkGuard) {
        try { (void)db->execute(QStringLiteral("PRAGMA foreign_keys = OFF"), {}, cancel); } catch (const std::exception &) {}
    } else if (mysqlFkGuard) {
        try { (void)db->execute(QStringLiteral("SET FOREIGN_KEY_CHECKS = 0"), {}, cancel); } catch (const std::exception &) {}
    }

    int done = 0;
    for (int i = 0; i < int(rollbackPlan.items.size()); ++i) {
        auto &item = rollbackPlan.items[i];
        if (!item.selected || item.dropSql.trimmed().isEmpty())
            continue;
        if (cancel && cancel->load()) {
            rep.cancelled = true;
            break;
        }
        try {
            const QueryResult qr = db->executeDefinition(item.dropSql, {}, cancel);
            if (qr.cancelled || (cancel && cancel->load())) {
                rep.cancelled = true;
                break;
            }
            if (!qr.error.isEmpty()) {
                item.applied = false;
                item.error = qr.error;
                ++rep.failedCount;
            } else {
                item.applied = true;
                item.error.clear();
                ++rep.rolledBackCount;
            }
        } catch (const std::exception &ex) {
            item.applied = false;
            item.error = QString::fromUtf8(ex.what());
            ++rep.failedCount;
        }
        ++done;
        if (progress)
            progress(done, totalSelected, item);
        rep.items.append(item);
    }

    if (!rep.cancelled && rollbackPlan.includeTargetSchemaDrop &&
        !rollbackPlan.targetSchemaDropSql.trimmed().isEmpty() && rep.failedCount == 0) {
        try {
            const QueryResult qr = db->executeDefinition(rollbackPlan.targetSchemaDropSql, {}, cancel);
            if (!qr.error.isEmpty()) {
                ++rep.failedCount;
                rollbackPlan.warnings.append(qr.error);
            }
        } catch (const std::exception &ex) {
            ++rep.failedCount;
            rollbackPlan.warnings.append(QString::fromUtf8(ex.what()));
        }
    }

    if (sqliteFkGuard) {
        try { (void)db->execute(QStringLiteral("PRAGMA foreign_keys = ON"), {}, cancellation()); } catch (const std::exception &) {}
    } else if (mysqlFkGuard) {
        try { (void)db->execute(QStringLiteral("SET FOREIGN_KEY_CHECKS = 1"), {}, cancellation()); } catch (const std::exception &) {}
    }

    rep.elapsedMs = timer.elapsed();
    rep.succeeded = (!rep.cancelled && rep.failedCount == 0);
    rep.summary = trText(QStringLiteral("回滚完成：成功 %1 项，失败 %2 项（耗时 %3 ms）"))
                      .arg(rep.rolledBackCount)
                      .arg(rep.failedCount)
                      .arg(rep.elapsedMs);
    return rep;
}

} // namespace quesail
