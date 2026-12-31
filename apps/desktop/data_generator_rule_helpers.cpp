// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generator_rule_helpers.hpp"
#include "data_generator_multi_table.hpp"

#include "quesail/data_generation.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QBrush>
#include <QColor>
#include <QJsonObject>
#include <QMenu>
#include <QTableWidget>
#include <QTableWidgetItem>

namespace quesail::ui {
namespace {

QString fkCanonicalKey(const quesail::CatalogNode &node) {
    return node.schema.trimmed() + QLatin1Char('.') + node.object.trimmed();
}

QString ruleCellKey(const QTableWidgetItem *item) {
    if (!item)
        return {};
    const QString key = item->data(Qt::UserRole).toString().trimmed();
    return key.isEmpty() ? item->text().trimmed() : key;
}

} // namespace

MultiTableFkRelationSummary analyzeMultiTableFkRelations(
    const QVector<quesail::TableDefinition> &defs,
    bool caseSensitive) {
    MultiTableFkRelationSummary summary;
    QHash<QString, QString> byExactKey;
    QHash<QString, QString> byFoldedKey;
    QHash<QString, QStringList> byExactObj;
    QHash<QString, QStringList> byFoldedObj;

    for (const auto &def : defs) {
        const QString key = fkCanonicalKey(def.node);
        const QString obj = def.node.object.trimmed();
        byExactKey.insert(key, key);
        byFoldedKey.insert(key.toCaseFolded(), key);
        byExactObj[obj].append(key);
        byFoldedObj[obj.toCaseFolded()].append(key);
    }

    auto resolveTarget = [&](const quesail::TableDefinition &src,
                             const quesail::TableObject &fk) -> QString {
        const QString refObj = fk.referenceTable.trimmed();
        const QString refSchema = fk.referenceSchema.trimmed();
        const QString srcSchema = src.node.schema.trimmed();
        auto tryKey = [&](const QString &candidate) -> QString {
            if (byExactKey.contains(candidate))
                return byExactKey.value(candidate);
            if (!caseSensitive && byFoldedKey.contains(candidate.toCaseFolded()))
                return byFoldedKey.value(candidate.toCaseFolded());
            return {};
        };
        if (!refSchema.isEmpty()) {
            if (const QString hit = tryKey(refSchema + QLatin1Char('.') + refObj); !hit.isEmpty())
                return hit;
        }
        if (const QString hit = tryKey(srcSchema + QLatin1Char('.') + refObj); !hit.isEmpty())
            return hit;
        const auto exactMatches = byExactObj.value(refObj);
        if (exactMatches.size() == 1)
            return exactMatches.first();
        if (!caseSensitive) {
            const auto foldedMatches = byFoldedObj.value(refObj.toCaseFolded());
            if (foldedMatches.size() == 1)
                return foldedMatches.first();
        }
        return {};
    };

    for (const auto &def : defs) {
        const QString srcKey = fkCanonicalKey(def.node);
        for (const auto &obj : def.objects) {
            if (obj.kind != quesail::TableObjectKind::ForeignKey || !obj.enabled ||
                obj.referenceTable.trimmed().isEmpty()) {
                continue;
            }
            summary.relatedKeys.insert(srcKey);
            const QString targetKey = resolveTarget(def, obj);
            if (!targetKey.isEmpty()) {
                summary.relatedKeys.insert(targetKey);
                auto &children = summary.referencedBy[targetKey];
                const QString childName = def.node.object.trimmed();
                if (!childName.isEmpty() && !children.contains(childName))
                    children.append(childName);
            }
        }
    }
    return summary;
}

void decorateRelationalRuleRows(QTableWidget *tableWidget,
                                const quesail::TableDefinition &def,
                                quesail::DatabaseKind driver) {
    if (!tableWidget)
        return;
    const auto &colors = quesail::activeThemeSpec().colors;
    const QColor dangerColor(colors.danger);
    const QColor warningColor(colors.warning);
    const int rowCount = qMin(tableWidget->rowCount(), int(def.columns.size()));

    for (int r = 0; r < rowCount; ++r) {
        const auto &col = def.columns.at(r);
        const QString ukInfo = describeUniqueKeyForColumn(def, r, driver);
        if (auto *nameItem = tableWidget->item(r, 0)) {
            nameItem->setToolTip(ukInfo);
        }
        if (auto *typeItem = tableWidget->item(r, 1)) {
            QString tip = quesail::describeColumnTypeForGeneration(def, col, driver);
            if (!ukInfo.isEmpty())
                tip = ukInfo + QLatin1Char('\n') + tip;
            typeItem->setToolTip(tip);
        }

        auto *ruleItem = tableWidget->item(r, 2);
        auto *paramItem = tableWidget->item(r, 3);
        auto *distItem = tableWidget->item(r, 4);
        if (!ruleItem)
            continue;

        const QString ruleKey = ruleCellKey(ruleItem);
        QJsonObject config;
        config.insert(QStringLiteral("kind"), ruleKey);
        config.insert(QStringLiteral("value"), paramItem ? paramItem->text().trimmed() : QString{});
        config.insert(QStringLiteral("distribution"), ruleCellKey(distItem));

        const QString err = quesail::validateGenerationFieldRule(def, col, driver, config);
        if (!err.isEmpty()) {
            const QString tip = quesail::trText(QStringLiteral("规则无效：%1")).arg(err);
            ruleItem->setForeground(QBrush(dangerColor));
            ruleItem->setToolTip(tip);
            if (paramItem) {
                paramItem->setForeground(QBrush(dangerColor));
                paramItem->setToolTip(tip);
            }
        } else if (!ukInfo.isEmpty() && ruleKey == QLatin1String("constant")) {
            const QString tip = quesail::trText(QStringLiteral("提示：该列存在唯一约束，固定值在多行生成时可能触发冲突。"));
            ruleItem->setForeground(QBrush(warningColor));
            ruleItem->setToolTip(tip);
            if (paramItem) {
                paramItem->setForeground(QBrush(warningColor));
                paramItem->setToolTip(tip);
            }
        } else {
            ruleItem->setForeground(QBrush());
            ruleItem->setToolTip(QString());
            if (paramItem) {
                paramItem->setForeground(QBrush());
                paramItem->setToolTip(QString());
            }
        }
    }
}

void attachRuleTableContextMenu(QTableWidget *tableWidget,
                                std::function<bool()> isRelationalLoaded,
                                std::function<void(int row)> resetRow,
                                std::function<void()> resetAll) {
    if (!tableWidget)
        return;
    tableWidget->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(tableWidget, &QTableWidget::customContextMenuRequested, tableWidget,
                     [tableWidget, isRelationalLoaded = std::move(isRelationalLoaded),
                      resetRow = std::move(resetRow), resetAll = std::move(resetAll)](const QPoint &pos) {
                         if (!isRelationalLoaded || !isRelationalLoaded())
                             return;
                         const QModelIndex idx = tableWidget->indexAt(pos);
                         QMenu menu(tableWidget);
                         QAction *resetRowAct = nullptr;
                         if (idx.isValid() && resetRow) {
                             resetRowAct = menu.addAction(
                                 quesail::trText(QStringLiteral("重置当前列为推荐规则")));
                         }
                         QAction *resetAllAct = nullptr;
                         if (resetAll) {
                             resetAllAct = menu.addAction(
                                 quesail::trText(QStringLiteral("重置全部列为推荐规则")));
                         }
                         if (menu.isEmpty())
                             return;
                         QAction *chosen = menu.exec(tableWidget->viewport()->mapToGlobal(pos));
                         if (resetRowAct && chosen == resetRowAct)
                             resetRow(idx.row());
                         else if (resetAllAct && chosen == resetAllAct)
                             resetAll();
                     });
}

} // namespace quesail::ui
