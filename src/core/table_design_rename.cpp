// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "table_design_rename.hpp"
#include "table_design_internal.hpp"
#include <QHash>

namespace quesail::design {
namespace {

QString canonicalColumnName(DatabaseKind kind, const QString &name) {
    return tableColumnsCaseInsensitive(kind) ? name.toCaseFolded() : name;
}

struct PendingRename {
    QString curName;
    QString curKey;
    QString originalName;
    QString finalName;
    QString finalKey;
    bool fromTemp = false;
};

QString nextTempColumnName(DatabaseKind kind,
                           QSet<QString> &allReserved,
                           const QSet<QString> &occupied,
                           int &counter) {
    for (;;) {
        const QString candidate = QStringLiteral("__qs_rn_%1").arg(counter++);
        const QString key = canonicalColumnName(kind, candidate);
        if (!allReserved.contains(key) && !occupied.contains(key)) {
            allReserved.insert(key);
            return candidate;
        }
    }
}

} // namespace

bool supportsTransactionalTableDdl(DatabaseKind kind) {
    return kind == DatabaseKind::SQLite ||
           (usesNativePostgres(kind) && !isDistributedPostgres(kind)) ||
           kind == DatabaseKind::SQLServer ||
           kind == DatabaseKind::DuckDb ||
           kind == DatabaseKind::OpenGauss;
}

TableColumnRenamePlan planTableColumnRenames(
    DatabaseKind kind,
    const QVector<TableColumn> &beforeColumns,
    const QVector<TableColumn> &afterColumns,
    const QSet<QString> &deferredDropCanonicalNames) {
    TableColumnRenamePlan plan;
    plan.transactionalDdl = supportsTransactionalTableDdl(kind);

    QHash<QString, const TableColumn *> afterByOriginal;
    QSet<QString> allReserved;
    for (const auto &col : beforeColumns)
        allReserved.insert(canonicalColumnName(kind, col.name));
    for (const auto &col : afterColumns) {
        allReserved.insert(canonicalColumnName(kind, col.name));
        if (!col.originalName.isEmpty())
            afterByOriginal.insert(col.originalName, &col);
    }

    QSet<QString> droppedCanonical;
    QSet<QString> occupied;
    QVector<PendingRename> pending;

    for (const auto &oldCol : beforeColumns) {
        const QString oldKey = canonicalColumnName(kind, oldCol.name);
        const TableColumn *afterCol = afterByOriginal.value(oldCol.name, nullptr);
        if (!afterCol) {
            if (deferredDropCanonicalNames.contains(oldKey))
                occupied.insert(oldKey);
            else
                droppedCanonical.insert(oldKey);
            continue;
        }
        occupied.insert(oldKey);
        if (afterCol->name != oldCol.name) {
            PendingRename item;
            item.curName = oldCol.name;
            item.curKey = oldKey;
            item.originalName = oldCol.name;
            item.finalName = afterCol->name;
            item.finalKey = canonicalColumnName(kind, afterCol->name);
            pending.push_back(item);
        }
    }

    for (const auto &item : pending) {
        if (droppedCanonical.contains(item.finalKey)) {
            plan.reusesDroppedName = true;
            break;
        }
    }

    int tempCounter = 1;
    while (!pending.isEmpty()) {
        int readyIdx = -1;
        for (int i = 0; i < int(pending.size()); ++i) {
            const auto &item = pending.at(i);
            if (item.finalKey == item.curKey || !occupied.contains(item.finalKey)) {
                readyIdx = i;
                break;
            }
        }

        if (readyIdx >= 0) {
            if (readyIdx > 0)
                plan.hasChainReordering = true;
            const auto item = pending.at(readyIdx);
            TableColumnRenameStep step;
            step.fromName = item.curName;
            step.toName = item.finalName;
            step.originalName = item.originalName;
            step.finalName = item.finalName;
            step.isTempStep = false;
            step.fromTemp = item.fromTemp;
            plan.steps.push_back(step);

            occupied.remove(item.curKey);
            occupied.insert(item.finalKey);
            pending.removeAt(readyIdx);
            continue;
        }

        // All remaining renames are blocked: locate a concrete cycle member to break.
        QHash<QString, int> byCurKey;
        for (int i = 0; i < int(pending.size()); ++i)
            byCurKey.insert(pending.at(i).curKey, i);

        int breakIdx = 0;
        QVector<int> chain;
        QHash<int, int> seenAt;
        int curIdx = 0;
        while (curIdx >= 0 && !seenAt.contains(curIdx)) {
            seenAt.insert(curIdx, int(chain.size()));
            chain.push_back(curIdx);
            const QString nextKey = pending.at(curIdx).finalKey;
            curIdx = byCurKey.contains(nextKey) ? byCurKey.value(nextKey) : -1;
        }
        if (curIdx >= 0 && seenAt.contains(curIdx)) {
            const int startPos = seenAt.value(curIdx);
            breakIdx = chain.at(startPos);
            for (int p = startPos; p < int(chain.size()); ++p) {
                const QString participant = pending.at(chain.at(p)).originalName;
                if (!plan.cycleParticipants.contains(participant))
                    plan.cycleParticipants.push_back(participant);
            }
        } else {
            const QString participant = pending.at(breakIdx).originalName;
            if (!plan.cycleParticipants.contains(participant))
                plan.cycleParticipants.push_back(participant);
        }

        auto &item = pending[breakIdx];
        const QString tmpName = nextTempColumnName(kind, allReserved, occupied, tempCounter);
        const QString tmpKey = canonicalColumnName(kind, tmpName);
        plan.usesTemporaryColumn = true;
        plan.temporaryColumnNames.push_back(tmpName);

        TableColumnRenameStep step;
        step.fromName = item.curName;
        step.toName = tmpName;
        step.originalName = item.originalName;
        step.finalName = item.finalName;
        step.isTempStep = true;
        step.fromTemp = false;
        plan.steps.push_back(step);

        occupied.remove(item.curKey);
        occupied.insert(tmpKey);
        item.curName = tmpName;
        item.curKey = tmpKey;
        item.fromTemp = true;
    }

    return plan;
}

QString buildStandardColumnRenameSql(
    DatabaseKind kind,
    const QString &tableSql,
    const QString &fromName,
    const QString &toName) {
    const QString fromId = tableDdlIdentifier(fromName, kind);
    const QString toId = tableDdlIdentifier(toName, kind);
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral("EXEC sys.sp_rename @objname=") +
               lit(tableSql + QLatin1Char('.') + fromId, kind) +
               QStringLiteral(", @newname=") + lit(toName, kind) +
               QStringLiteral(", @objtype=N'COLUMN'");
    }
    if (kind == DatabaseKind::Derby) {
        return QStringLiteral("RENAME COLUMN ") + tableSql + QLatin1Char('.') +
               fromId + QStringLiteral(" TO ") + toId;
    }
    if (kind == DatabaseKind::Firebird || kind == DatabaseKind::HsqlDb) {
        return QStringLiteral("ALTER TABLE ") + tableSql +
               QStringLiteral(" ALTER COLUMN ") + fromId +
               (kind == DatabaseKind::HsqlDb ? QStringLiteral(" RENAME TO ")
                                             : QStringLiteral(" TO ")) +
               toId;
    }
    return QStringLiteral("ALTER TABLE ") + tableSql +
           QStringLiteral(" RENAME COLUMN ") + fromId +
           QStringLiteral(" TO ") + toId;
}

void appendInceptorColumnAlter(
    DatabaseKind k,
    const QString &table,
    const TableDefinition &before,
    const TableColumn &old,
    const TableColumn &now,
    const QString &fromName,
    const std::function<QString(const TableColumn &)> &formatColumnSql,
    QStringList &statements) {
    const auto buckets = before.node.tableProperties.value(QStringLiteral("hiveBucketColumns")).toStringList();
    if (buckets.contains(old.name, Qt::CaseInsensitive))
        fail(QStringLiteral("Inceptor 分桶键的名称和类型需在存储迁移中调整。"));
    if (old.type.compare(now.type, Qt::CaseInsensitive) != 0 &&
        !QStringList{QStringLiteral("TEXTFILE"), QStringLiteral("CSV"),
                     QStringLiteral("SEQUENCEFILE"), QStringLiteral("RCFILE")}.contains(before.engine)) {
        static const QRegularExpression sized(
            QStringLiteral(R"(^\s*(CHAR|VARCHAR|DECIMAL)\s*\(\s*(\d+)\s*(?:,\s*(\d+)\s*)?\)\s*$)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto a = sized.match(old.type);
        const auto b = sized.match(now.type);
        const int oldScale = a.captured(3).toInt();
        const int newScale = b.captured(3).toInt();
        if (!a.hasMatch() || !b.hasMatch() ||
            a.captured(1).compare(b.captured(1), Qt::CaseInsensitive) != 0 ||
            newScale < oldScale ||
            b.captured(2).toInt() - newScale < a.captured(2).toInt() - oldScale) {
            fail(QStringLiteral("该 Inceptor 存储格式仅允许扩大同类字段的长度或精度。"));
        }
    }
    if (old.nullable != now.nullable && now.nullable) {
        const auto constraint = before.node.tableProperties
            .value(QStringLiteral("hiveNotNullConstraints")).toMap().value(old.name).toString();
        if (constraint.isEmpty())
            fail(QStringLiteral("Inceptor 未返回非空约束名，请重新读取。"));
        statements << QStringLiteral("ALTER TABLE ") + table +
                          QStringLiteral(" DROP CONSTRAINT ") + tableDdlIdentifier(constraint, k);
    }
    if (!old.defaultExpression.isEmpty() && now.defaultExpression.isEmpty()) {
        if (old.defaultConstraint.isEmpty())
            fail(QStringLiteral("Inceptor 未返回默认值约束名，请重新读取。"));
        statements << QStringLiteral("ALTER TABLE ") + table +
                          QStringLiteral(" DROP CONSTRAINT ") + tableDdlIdentifier(old.defaultConstraint, k);
    }
    if (fromName != now.name || old.type != now.type || old.comment != now.comment ||
        (!now.nullable && old.nullable) ||
        (!now.defaultExpression.isEmpty() && old.defaultExpression != now.defaultExpression)) {
        statements << QStringLiteral("ALTER TABLE ") + table +
                          QStringLiteral(" CHANGE COLUMN ") + tableDdlIdentifier(fromName, k) +
                          QLatin1Char(' ') + formatColumnSql(now);
    }
}

void appendHiveColumnAlter(
    DatabaseKind k,
    const QString &table,
    const TableDefinition &before,
    const TableColumn &old,
    const TableColumn &now,
    const QString &fromName,
    const std::function<QString(const QString &)> &formatHiveLiteral,
    QStringList &statements) {
    const auto column = tableDdlIdentifier(now.name, k);
    if (old.autoIncrement != now.autoIncrement ||
        old.generatedExpression != now.generatedExpression ||
        old.collation != now.collation ||
        old.attributes != now.attributes) {
        fail(QStringLiteral("Hive 此字段属性需要通过原生 SQL 修改。"));
    }
    if (!before.node.tableProperties.value(QStringLiteral("hivePartitionColumns")).toStringList().isEmpty() &&
        (fromName != now.name || old.type != now.type)) {
        fail(QStringLiteral("Hive 分区表的字段变更需要明确分区迁移策略。"));
    }
    if (fromName != now.name || old.type != now.type || old.comment != now.comment) {
        statements << QStringLiteral("ALTER TABLE ") + table +
                          QStringLiteral(" CHANGE COLUMN ") + tableDdlIdentifier(fromName, k) +
                          QLatin1Char(' ') + column + QLatin1Char(' ') + now.type +
                          QStringLiteral(" COMMENT ") + formatHiveLiteral(now.comment) +
                          QStringLiteral(" RESTRICT");
    }
    const auto currentPrefix = QStringLiteral("ALTER TABLE ") + table +
                               QStringLiteral(" CHANGE COLUMN ") + column +
                               QLatin1Char(' ') + column + QLatin1Char(' ') + now.type;
    if (old.nullable != now.nullable) {
        const auto constraint = before.node.tableProperties
            .value(QStringLiteral("hiveNotNullConstraints")).toMap().value(old.name).toString();
        if (now.nullable) {
            if (constraint.isEmpty())
                fail(QStringLiteral("Hive 未返回非空约束名，请重新读取。"));
            statements << QStringLiteral("ALTER TABLE ") + table +
                              QStringLiteral(" DROP CONSTRAINT ") + tableDdlIdentifier(constraint, k);
        } else {
            statements << currentPrefix + QStringLiteral(" NOT NULL ENABLE");
        }
    }
    if (old.defaultExpression != now.defaultExpression) {
        if (!old.defaultConstraint.isEmpty()) {
            statements << QStringLiteral("ALTER TABLE ") + table +
                              QStringLiteral(" DROP CONSTRAINT ") + tableDdlIdentifier(old.defaultConstraint, k);
        }
        if (!now.defaultExpression.isEmpty()) {
            statements << currentPrefix + QStringLiteral(" DEFAULT ") +
                              now.defaultExpression + QStringLiteral(" ENABLE");
        }
    }
}

} // namespace quesail::design
