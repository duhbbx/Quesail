// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generator_multi_table.hpp"

#include "data_generator_rule_helpers.hpp"
#include "quesail/catalog.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_export.hpp"

#include <QJsonDocument>
#include <QSet>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTreeWidgetItem>
#include <algorithm>

namespace quesail::ui {
namespace {

QString cellKeyOrText(const QTableWidgetItem *item) {
    if (!item)
        return {};
    const QString key = item->data(Qt::UserRole).toString().trimmed();
    return key.isEmpty() ? item->text().trimmed() : key;
}

bool isCaseInsensitiveDriver(quesail::DatabaseKind driver) {
    return driver == quesail::DatabaseKind::SQLite ||
           quesail::isMySqlFamily(driver) ||
           driver == quesail::DatabaseKind::SQLServer;
}

int columnIdxInTable(const quesail::TableDefinition &def,
                     const QString &name,
                     quesail::DatabaseKind driver) {
    const Qt::CaseSensitivity cs = isCaseInsensitiveDriver(driver)
        ? Qt::CaseInsensitive : Qt::CaseSensitive;
    for (int i = 0; i < int(def.columns.size()); ++i) {
        if (def.columns.at(i).name.compare(name, cs) == 0)
            return i;
    }
    return -1;
}

} // namespace

bool driverHasDatabaseAndSchema(quesail::DatabaseKind driver) {
    using K = quesail::DatabaseKind;
    if (quesail::usesNativePostgres(driver) ||
        quesail::usesPostgresCompatibleSql(driver) ||
        driver == K::SQLServer ||
        driver == K::DuckDb ||
        driver == K::Snowflake ||
        driver == K::Redshift ||
        driver == K::CockroachDb ||
        driver == K::YugabyteDb ||
        driver == K::Vertica ||
        driver == K::Synapse ||
        driver == K::FabricWarehouse) {
        return true;
    }
    return false;
}

bool driverIsSchemaOnlyScope(quesail::DatabaseKind driver) {
    using K = quesail::DatabaseKind;
    return quesail::usesOracleSql(driver) ||
           quesail::usesSchemaOnlyJdbc(driver) ||
           driver == K::Dameng ||
           driver == K::Db2 ||
           driver == K::SapHana ||
           driver == K::Informix ||
           driver == K::GBase8s;
}

QString formatDataGeneratorTabTitle(bool multiMode,
                                    int checkedCount,
                                    const quesail::CatalogNode &activeNode,
                                    const QString &fallbackScope,
                                    const QString &fallbackObject) {
    const QString base = quesail::trText(QStringLiteral("数据生成"));
    if (multiMode) {
        if (checkedCount > 0)
            return base + QStringLiteral(" · ") +
                   quesail::trText(QStringLiteral("多表(%1)")).arg(checkedCount);
        const QString scope = !activeNode.schema.isEmpty() ? activeNode.schema
                            : (!activeNode.database.isEmpty() ? activeNode.database : fallbackScope.trimmed());
        if (!scope.isEmpty())
            return base + QStringLiteral(" · ") + scope;
        return base;
    }
    const QString obj = !activeNode.object.trimmed().isEmpty()
        ? activeNode.object.trimmed() : fallbackObject.trimmed();
    if (!obj.isEmpty()) {
        const QString sch = activeNode.schema.trimmed();
        if (!sch.isEmpty() && sch != QLatin1String("main") && !obj.contains(QLatin1Char('.')))
            return base + QStringLiteral(" · ") + sch + QLatin1Char('.') + obj;
        return base + QStringLiteral(" · ") + obj;
    }
    const QString scope = !activeNode.schema.trimmed().isEmpty() ? activeNode.schema.trimmed()
                        : (!activeNode.database.trimmed().isEmpty() ? activeNode.database.trimmed() : fallbackScope.trimmed());
    if (!scope.isEmpty())
        return base + QStringLiteral(" · ") + scope;
    return base;
}

QString multiTableCanonicalKey(const quesail::CatalogNode &node) {
    const QString db = node.database.trimmed();
    const QString sch = node.schema.trimmed();
    const QString obj = node.object.trimmed();
    if (!db.isEmpty() && !sch.isEmpty())
        return db + QLatin1Char('.') + sch + QLatin1Char('.') + obj;
    if (!sch.isEmpty())
        return sch + QLatin1Char('.') + obj;
    return obj;
}

GeneratorNavigationContext resolveNavigationGeneratorContext(
    QTreeWidgetItem *item,
    const QVector<quesail::ConnectionProfile> &profiles) {
    GeneratorNavigationContext ctx;
    if (!item)
        return ctx;

    // Collect profileId from item or nearest ancestor.
    for (QTreeWidgetItem *cur = item; cur; cur = cur->parent()) {
        const QString pid = cur->data(0, Qt::UserRole).toString().trimmed();
        if (!pid.isEmpty()) {
            ctx.profileId = pid;
            break;
        }
    }
    if (ctx.profileId.isEmpty())
        return ctx;

    const auto it = std::find_if(profiles.cbegin(), profiles.cend(),
                                 [&](const auto &p) { return p.id == ctx.profileId; });
    if (it == profiles.cend() || !quesail::supportsUnifiedDataGeneration(it->driver)) {
        ctx.profileId.clear();
        return ctx;
    }

    // Walk up from selected item to gather database, schema, and table/collection/index.
    for (QTreeWidgetItem *cur = item; cur; cur = cur->parent()) {
        const auto node = cur->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
        if (ctx.node.database.isEmpty() && !node.database.isEmpty())
            ctx.node.database = node.database;
        if (ctx.node.schema.isEmpty() && !node.schema.isEmpty())
            ctx.node.schema = node.schema;
        if (ctx.node.object.isEmpty()) {
            if (node.kind == QLatin1String("table") ||
                node.kind == QLatin1String("mongoCollection") ||
                node.kind == QLatin1String("searchIndex")) {
                ctx.node.kind = node.kind;
                ctx.node.object = node.object.isEmpty() ? node.name : node.object;
                ctx.node.name = ctx.node.object;
            }
        }
        if (node.kind == QLatin1String("connection"))
            break;
    }
    if (ctx.node.kind.isEmpty()) {
        if (!ctx.node.schema.isEmpty())
            ctx.node.kind = QStringLiteral("schema");
        else if (!ctx.node.database.isEmpty())
            ctx.node.kind = QStringLiteral("database");
        else
            ctx.node.kind = QStringLiteral("connection");
    }
    return ctx;
}

QVector<quesail::CatalogNode> collectRelationalTablesInScope(
    quesail::Database &db,
    const quesail::ConnectionProfile &profile,
    const quesail::CatalogNode &scopeNode,
    const quesail::Cancellation &cancel) {
    QVector<quesail::CatalogNode> out;
    const auto top = quesail::loadCatalog(db, profile, scopeNode, cancel);
    if ((cancel && cancel->load()) || !top.error.isEmpty())
        return out;

    auto readFolder = [&](const quesail::CatalogNode &folder) {
        const auto res = quesail::loadCatalog(db, profile, folder, cancel);
        if (cancel && cancel->load())
            return;
        for (const auto &n : res.nodes) {
            if (n.kind == QLatin1String("table"))
                out.append(n);
        }
    };

    bool hadFolder = false;
    QVector<quesail::CatalogNode> schemas;
    for (const auto &n : top.nodes) {
        if (n.kind == QLatin1String("tables")) {
            hadFolder = true;
            readFolder(n);
        } else if (n.kind == QLatin1String("table")) {
            out.append(n);
        } else if (n.kind == QLatin1String("schema") &&
                   !quesail::isSystemCatalogNode(profile.driver, n)) {
            schemas.append(n);
        }
    }
    if (!hadFolder) {
        for (const auto &s : schemas) {
            if (cancel && cancel->load())
                break;
            const auto children = quesail::loadCatalog(db, profile, s, cancel);
            for (const auto &c : children.nodes) {
                if (c.kind == QLatin1String("tables"))
                    readFolder(c);
                else if (c.kind == QLatin1String("table"))
                    out.append(c);
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        if (const int si = a.schema.compare(b.schema, Qt::CaseInsensitive); si != 0)
            return si < 0;
        if (const int se = a.schema.compare(b.schema, Qt::CaseSensitive); se != 0)
            return se < 0;
        if (const int oi = a.object.compare(b.object, Qt::CaseInsensitive); oi != 0)
            return oi < 0;
        return a.object.compare(b.object, Qt::CaseSensitive) < 0;
    });
    return out;
}

QJsonObject collectRelationalRulesFromTable(const QTableWidget *tableWidget) {
    QJsonObject rules;
    if (!tableWidget)
        return rules;
    for (int r = 0; r < tableWidget->rowCount(); ++r) {
        const auto *nameItem = tableWidget->item(r, 0);
        if (!nameItem)
            continue;
        QJsonObject entry;
        if (const auto *ruleItem = tableWidget->item(r, 2))
            entry.insert(QStringLiteral("kind"), cellKeyOrText(ruleItem));
        if (const auto *paramItem = tableWidget->item(r, 3))
            entry.insert(QStringLiteral("value"), paramItem->text().trimmed());
        if (const auto *distItem = tableWidget->item(r, 4))
            entry.insert(QStringLiteral("distribution"), cellKeyOrText(distItem));
        rules.insert(nameItem->text(), entry);
    }
    return rules;
}

QJsonObject populateRelationalFieldsTable(
    QTableWidget *tableWidget,
    const quesail::TableDefinition &def,
    quesail::DatabaseKind driver,
    const QJsonObject &rulesOverride,
    const std::function<QString(const QString &)> &ruleLabelForKey,
    const std::function<QString(const QString &)> &distLabelForKey) {
    const auto effectiveRules = rulesOverride.isEmpty()
        ? quesail::suggestedGenerationRules(def, driver)
        : rulesOverride;
    if (!tableWidget)
        return effectiveRules;

    const QSignalBlocker blocker(tableWidget);
    tableWidget->clear();
    tableWidget->setColumnCount(5);
    tableWidget->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("列名")),
        quesail::trText(QStringLiteral("字段类型")),
        quesail::trText(QStringLiteral("生成规则")),
        quesail::trText(QStringLiteral("规则参数")),
        quesail::trText(QStringLiteral("分布"))
    });
    tableWidget->setRowCount(int(def.columns.size()));

    for (int r = 0; r < int(def.columns.size()); ++r) {
        const auto &col = def.columns.at(r);
        const auto ruleObj = effectiveRules.value(col.name).toObject();
        const QString kind = ruleObj.value(QLatin1String("kind")).toString(QStringLiteral("default"));
        const QString value = ruleObj.value(QLatin1String("value")).toString();
        const QString dist = ruleObj.value(QLatin1String("distribution")).toString(QStringLiteral("均匀"));

        auto *nameItem = new QTableWidgetItem(col.name);
        nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
        const QString ukBadge = describeUniqueKeyForColumn(def, r, driver);
        if (!ukBadge.isEmpty())
            nameItem->setToolTip(ukBadge);
        tableWidget->setItem(r, 0, nameItem);

        auto *typeItem = new QTableWidgetItem(col.type);
        typeItem->setFlags(typeItem->flags() & ~Qt::ItemIsEditable);
        tableWidget->setItem(r, 1, typeItem);

        auto *ruleItem = new QTableWidgetItem(ruleLabelForKey ? ruleLabelForKey(kind) : kind);
        ruleItem->setData(Qt::UserRole, kind);
        tableWidget->setItem(r, 2, ruleItem);

        tableWidget->setItem(r, 3, new QTableWidgetItem(value));

        auto *distItem = new QTableWidgetItem(distLabelForKey ? distLabelForKey(dist) : dist);
        distItem->setData(Qt::UserRole, dist);
        tableWidget->setItem(r, 4, distItem);
    }
    decorateRelationalRuleRows(tableWidget, def, driver);
    return effectiveRules;
}

QString describeUniqueKeyForColumn(const quesail::TableDefinition &def,
                                   int columnIndex,
                                   quesail::DatabaseKind driver) {
    if (columnIndex < 0 || columnIndex >= int(def.columns.size()))
        return {};
    QStringList parts;
    const auto &col = def.columns.at(columnIndex);
    if (col.primaryKey > 0) {
        parts.append(quesail::trText(QStringLiteral("主键（PK）")));
    }
    for (const auto &obj : def.objects) {
        if (obj.kind != quesail::TableObjectKind::Index || !obj.unique || !obj.enabled || !obj.predicate.isEmpty())
            continue;
        bool matches = false;
        for (const QString &cName : obj.columns) {
            if (columnIdxInTable(def, cName, driver) == columnIndex) {
                matches = true;
                break;
            }
        }
        if (!matches)
            continue;
        const QString cLabel = obj.name.isEmpty() ? QStringLiteral("UNIQUE") : obj.name;
        if (int(obj.columns.size()) > 1) {
            parts.append(quesail::trText(QStringLiteral("复合唯一约束：%1 (%2)"))
                             .arg(cLabel, obj.columns.join(QStringLiteral(", "))));
        } else {
            parts.append(quesail::trText(QStringLiteral("唯一约束：%1")).arg(cLabel));
        }
    }
    return parts.join(QStringLiteral("\n"));
}

int countEnabledTriggersOnTable(const quesail::TableDefinition &def) {
    int count = 0;
    for (const auto &obj : def.objects) {
        if (obj.kind == quesail::TableObjectKind::Trigger && obj.enabled)
            ++count;
    }
    return count;
}

QString formatMultiTableExecutionLine(int stepNumber,
                                      int totalTables,
                                      const QString &tableName,
                                      qint64 writtenRows,
                                      qint64 retries,
                                      qint64 skippedRows) {
    QString base = quesail::trText(QStringLiteral("-- [%1/%2] %3：已写入 %4 行"))
                       .arg(stepNumber)
                       .arg(totalTables)
                       .arg(tableName)
                       .arg(writtenRows);
    QStringList extras;
    if (retries > 0)
        extras.append(quesail::trText(QStringLiteral("重生成 %1 次")).arg(retries));
    if (skippedRows > 0)
        extras.append(quesail::trText(QStringLiteral("跳过 %1 行")).arg(skippedRows));
    if (!extras.isEmpty())
        base += QStringLiteral("（") + extras.join(QStringLiteral("，")) + QStringLiteral("）");
    return base;
}

QString formatGenerationPreviewSql(quesail::DatabaseKind driver,
                                   const quesail::CatalogNode &node,
                                   const quesail::TableDefinition &def,
                                   const quesail::QueryResult &rawResult,
                                   int maxRows) {
    if (rawResult.columns.isEmpty() || rawResult.rows.isEmpty())
        return {};
    QVector<int> keepCols;
    quesail::QueryResult projected;
    for (int i = 0; i < int(rawResult.columns.size()); ++i) {
        const QString &rawName = rawResult.columns.at(i);
        int matchedIdx = -1;
        for (int c = 0; c < int(def.columns.size()); ++c) {
            if (def.columns.at(c).name == rawName) {
                matchedIdx = c;
                break;
            }
        }
        if (matchedIdx >= 0) {
            keepCols.push_back(i);
            projected.columns << def.columns.at(matchedIdx).name;
            projected.columnTypes << def.columns.at(matchedIdx).type;
            continue;
        }
        if (i < int(def.columns.size())) {
            const QString &colName = def.columns.at(i).name;
            const QString omittedTag = quesail::trText(QStringLiteral("%1（数据库默认）")).arg(colName);
            const QString fkMissingTag = quesail::trText(QStringLiteral("%1（无父键）")).arg(colName);
            if (rawName == omittedTag)
                continue;
            if (rawName == fkMissingTag) {
                keepCols.push_back(i);
                projected.columns << colName;
                projected.columnTypes << def.columns.at(i).type;
            }
        }
    }
    if (keepCols.isEmpty())
        return {};
    projected.rows.reserve(int(rawResult.rows.size()));
    for (const auto &row : rawResult.rows) {
        QVector<QVariant> vals;
        vals.reserve(int(keepCols.size()));
        for (int idx : keepCols)
            vals.push_back(idx < int(row.size()) ? row.at(idx) : QVariant{});
        projected.rows.push_back(std::move(vals));
    }
    const auto formatted = quesail::tryFormatRelationalInsertSql(driver, node, def, projected, maxRows);
    if (!formatted.ok)
        return quesail::trText(QStringLiteral("-- 预览生成失败：%1")).arg(formatted.error);
    return formatted.value;
}

MultiTableDependencyHintResult computeMultiTableDependencyHint(
    const QTableWidget *multiTableList,
    const QHash<QString, quesail::TableDefinition> &cachedDefs,
    bool caseSensitive,
    bool hasCycles,
    const QStringList &cycleTables) {
    MultiTableDependencyHintResult out;
    if (!multiTableList)
        return out;

    auto keyOf = [](const quesail::CatalogNode &n) {
        return n.schema.trimmed() + QLatin1Char('.') + n.object.trimmed();
    };
    QSet<QString> loadedExactKeys, loadedExactObjects, loadedFoldedKeys, loadedFoldedObjects;
    QHash<QString, int> foldedObjectCounts;
    for (auto it = cachedDefs.cbegin(); it != cachedDefs.cend(); ++it) {
        const quesail::CatalogNode &n = it.value().node;
        const QString exactKey = keyOf(n);
        const QString exactObj = n.object.trimmed();
        const QString foldedObj = exactObj.toCaseFolded();
        loadedExactKeys.insert(exactKey);
        loadedExactObjects.insert(exactObj);
        loadedFoldedKeys.insert(exactKey.toCaseFolded());
        loadedFoldedObjects.insert(foldedObj);
        foldedObjectCounts[foldedObj] = foldedObjectCounts.value(foldedObj, 0) + 1;
    }

    QSet<QString> checkedExactKeys, checkedExactObjects, checkedFoldedKeys, checkedFoldedObjects;
    QStringList sortedChain;
    for (int r = 0; r < multiTableList->rowCount(); ++r) {
        const auto *item = multiTableList->item(r, 0);
        if (!item || item->checkState() != Qt::Checked) continue;
        const auto node = item->data(Qt::UserRole).value<quesail::CatalogNode>();
        const QString exactKey = keyOf(node);
        const QString exactObj = node.object.trimmed();
        checkedExactKeys.insert(exactKey);
        checkedExactObjects.insert(exactObj);
        checkedFoldedKeys.insert(exactKey.toCaseFolded());
        checkedFoldedObjects.insert(exactObj.toCaseFolded());
        sortedChain << node.object;
    }

    QStringList missingOrUncheckedParents;
    for (int r = 0; r < multiTableList->rowCount(); ++r) {
        const auto *item = multiTableList->item(r, 0);
        if (!item || item->checkState() != Qt::Checked) continue;
        const auto node = item->data(Qt::UserRole).value<quesail::CatalogNode>();
        const QString exactKey = keyOf(node);
        if (!cachedDefs.contains(exactKey)) continue;
        const auto &def = cachedDefs.value(exactKey);
        const QString objSchema = def.node.schema.trimmed();
        const QString objExact = def.node.object.trimmed();
        const QString objLower = objExact.toCaseFolded();

        for (const auto &obj : def.objects) {
            if (obj.kind != quesail::TableObjectKind::ForeignKey || !obj.enabled || obj.referenceTable.trimmed().isEmpty())
                continue;
            const QString refName = obj.referenceTable.trimmed();
            const QString refSchemaExplicit = obj.referenceSchema.trimmed();
            const QString effectiveRefSchema = refSchemaExplicit.isEmpty() ? objSchema : refSchemaExplicit;
            const QString refKey = effectiveRefSchema + QLatin1Char('.') + refName;
            const QString refLower = refName.toCaseFolded();
            const bool strictCase = caseSensitive || foldedObjectCounts.value(refLower, 0) > 1;
            const bool isSelf = strictCase
                ? ((refSchemaExplicit.isEmpty() || refSchemaExplicit == objSchema) && refName == objExact)
                : ((refSchemaExplicit.isEmpty() || refSchemaExplicit.compare(objSchema, Qt::CaseInsensitive) == 0) &&
                   refLower == objLower);

            const bool exactLoaded = loadedExactKeys.contains(refKey) ||
                                     (refSchemaExplicit.isEmpty() && loadedExactObjects.contains(refName));
            const bool exactChecked = checkedExactKeys.contains(refKey) ||
                                      (refSchemaExplicit.isEmpty() && checkedExactObjects.contains(refName));
            if (exactLoaded) {
                if (!isSelf && !exactChecked) {
                    missingOrUncheckedParents << quesail::trText(QStringLiteral("%1（未勾选，被 %2 引用）"))
                                                     .arg(refName, def.node.object);
                }
            } else if (strictCase) {
                if (!isSelf) {
                    missingOrUncheckedParents << quesail::trText(QStringLiteral("%1（缺失，被 %2 引用）"))
                                                     .arg(refName, def.node.object);
                }
            } else if (!isSelf) {
                const QString foldedRefKey = effectiveRefSchema.toCaseFolded() + QLatin1Char('.') + refLower;
                const bool foldedLoaded = loadedFoldedKeys.contains(foldedRefKey) ||
                                          (refSchemaExplicit.isEmpty() && loadedFoldedObjects.contains(refLower));
                const bool foldedChecked = checkedFoldedKeys.contains(foldedRefKey) ||
                                           (refSchemaExplicit.isEmpty() && checkedFoldedObjects.contains(refLower));
                if (!foldedLoaded) {
                    missingOrUncheckedParents << quesail::trText(QStringLiteral("%1（缺失，被 %2 引用）"))
                                                     .arg(refName, def.node.object);
                } else if (!foldedChecked) {
                    missingOrUncheckedParents << quesail::trText(QStringLiteral("%1（未勾选，被 %2 引用）"))
                                                     .arg(refName, def.node.object);
                }
            }
        }
    }

    QStringList hints;
    if (!sortedChain.isEmpty())
        hints << quesail::trText(QStringLiteral("拓扑执行顺序：%1")).arg(sortedChain.join(QStringLiteral(" -> ")));
    else
        hints << quesail::trText(QStringLiteral("已完成外键拓扑排序（当前未勾选任何表）。"));
    if (hasCycles)
        hints << quesail::trText(QStringLiteral("警告：检测到外键循环依赖（%1）。")).arg(cycleTables.join(QStringLiteral(", ")));
    missingOrUncheckedParents.removeDuplicates();
    if (!missingOrUncheckedParents.isEmpty())
        hints << quesail::trText(QStringLiteral("警告：存在缺失或未勾选的父表（%1）。")).arg(missingOrUncheckedParents.join(QStringLiteral("、")));

    out.hintText = hints.join(QStringLiteral("\n"));
    out.statusSummary = (hasCycles || !missingOrUncheckedParents.isEmpty())
        ? hints.join(QStringLiteral(" · "))
        : quesail::trText(QStringLiteral("外键拓扑排序完成：%1")).arg(sortedChain.join(QStringLiteral(" -> ")));
    return out;
}

quesail::TableDefinition buildSyntheticRelationalTable(const QString &tableName,
                                                       const QVector<quesail::DocumentFieldSpec> &fields) {
    quesail::TableDefinition def;
    def.node.object = tableName.trimmed().isEmpty() ? QStringLiteral("sample_table") : tableName.trimmed();
    for (const auto &f : fields) {
        quesail::TableColumn col;
        col.name = f.name;
        col.type = f.fieldType.isEmpty() ? QStringLiteral("VARCHAR(120)") : f.fieldType;
        col.nullable = true;
        def.columns.push_back(col);
    }
    return def;
}

quesail::QueryResult documentsToQueryResult(const QVector<quesail::DocumentFieldSpec> &fields,
                                            const QVector<QJsonObject> &docs) {
    quesail::QueryResult res;
    for (const auto &f : fields) {
        res.columns << f.name;
        res.columnTypes << (f.fieldType.isEmpty() ? QStringLiteral("TEXT") : f.fieldType);
    }
    for (const auto &doc : docs) {
        QVector<QVariant> row;
        row.reserve(int(fields.size()));
        for (const auto &f : fields) {
            const auto val = doc.value(f.name);
            if (val.isNull() || val.isUndefined())
                row.push_back(QVariant());
            else if (val.isBool())
                row.push_back(val.toBool());
            else if (val.isDouble())
                row.push_back(val.toVariant());
            else if (val.isArray() || val.isObject())
                row.push_back(QString::fromUtf8(QJsonDocument::fromVariant(val.toVariant()).toJson(QJsonDocument::Compact)));
            else
                row.push_back(val.toString());
        }
        res.rows.push_back(std::move(row));
    }
    return res;
}

} // namespace quesail::ui
