// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QComboBox>
#include <QSignalBlocker>
#include <QString>
#include <QTreeWidgetItem>
#include <QVector>

namespace quesail::ui {

inline bool isLeafCatalogObjectKind(const QString &kind) {
    return kind == QLatin1String("table") ||
           kind == QLatin1String("view") ||
           kind == QLatin1String("materializedView") ||
           kind == QLatin1String("function") ||
           kind == QLatin1String("procedure") ||
           kind == QLatin1String("trigger") ||
           kind == QLatin1String("sequence") ||
           kind == QLatin1String("package") ||
           kind == QLatin1String("packageBody") ||
           kind == QLatin1String("mongoCollection") ||
           kind == QLatin1String("searchIndex");
}

inline QString resolveProfileIdFromTreeItem(QTreeWidgetItem *item, int profileRole = Qt::UserRole) {
    for (QTreeWidgetItem *cur = item; cur; cur = cur->parent()) {
        const QString id = cur->data(0, profileRole).toString().trimmed();
        if (!id.isEmpty())
            return id;
    }
    return {};
}

inline quesail::CatalogNode inheritCatalogScopeFromParent(quesail::CatalogNode node,
                                                            QTreeWidgetItem *parent,
                                                            int catalogRole = Qt::UserRole + 2) {
    if (node.kind == QLatin1String("connection"))
        return node;
    for (QTreeWidgetItem *anc = parent; anc && (node.database.isEmpty() || node.schema.isEmpty()); anc = anc->parent()) {
        const auto a = anc->data(0, catalogRole).value<quesail::CatalogNode>();
        if (node.database.isEmpty()) {
            if (!a.database.isEmpty())
                node.database = a.database;
            else if (a.kind == QLatin1String("database") && !a.name.isEmpty())
                node.database = a.name;
        }
        if (node.schema.isEmpty()) {
            if (!a.schema.isEmpty())
                node.schema = a.schema;
            else if (a.kind == QLatin1String("schema") && !a.name.isEmpty())
                node.schema = a.name;
        }
        if (a.kind == QLatin1String("connection"))
            break;
    }
    if (node.object.isEmpty() && isLeafCatalogObjectKind(node.kind) && !node.name.isEmpty())
        node.object = node.name;
    return node;
}

inline quesail::CatalogNode resolveCatalogNodeFromTreeItem(QTreeWidgetItem *item,
                                                           int catalogRole = Qt::UserRole + 2) {
    if (!item)
        return {};
    return inheritCatalogScopeFromParent(item->data(0, catalogRole).value<quesail::CatalogNode>(),
                                           item->parent(),
                                           catalogRole);
}

inline quesail::CatalogNode pickPreferredDatabaseNode(const QVector<quesail::CatalogNode> &dbNodes,
                                                      const QString &preferredDb,
                                                      quesail::DatabaseKind driver) {
    if (dbNodes.isEmpty())
        return {};
    const QString wanted = preferredDb.trimmed();
    if (!wanted.isEmpty()) {
        for (int i = 0; i < int(dbNodes.size()); ++i) {
            const auto &n = dbNodes.at(i);
            const QString key = !n.database.isEmpty() ? n.database : n.name;
            if (key == wanted || n.name == wanted)
                return n;
        }
        for (int i = 0; i < int(dbNodes.size()); ++i) {
            const auto &n = dbNodes.at(i);
            const QString key = !n.database.isEmpty() ? n.database : n.name;
            if (key.compare(wanted, Qt::CaseInsensitive) == 0 ||
                n.name.compare(wanted, Qt::CaseInsensitive) == 0) {
                return n;
            }
        }
    }
    for (int i = 0; i < int(dbNodes.size()); ++i) {
        if (!quesail::isSystemCatalogNode(driver, dbNodes.at(i)))
            return dbNodes.at(i);
    }
    return dbNodes.first();
}

inline int findComboDataCaseInsensitive(const QComboBox *combo, const QString &target) {
    if (!combo)
        return -1;
    const QString wanted = target.trimmed();
    if (wanted.isEmpty())
        return -1;
    if (const int exact = combo->findData(wanted); exact >= 0)
        return exact;
    for (int i = 0; i < combo->count(); ++i) {
        if (combo->itemData(i).toString().compare(wanted, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

inline void selectOrInsertFallbackText(QComboBox *combo, const QString &target) {
    if (!combo)
        return;
    const QString wanted = target.trimmed();
    const QSignalBlocker blocker(combo);
    if (wanted.isEmpty()) {
        if (combo->count() > 0 && combo->currentIndex() < 0)
            combo->setCurrentIndex(0);
        return;
    }
    int idx = combo->findText(wanted, Qt::MatchExactly);
    if (idx < 0)
        idx = combo->findText(wanted, Qt::MatchFixedString);
    if (idx < 0) {
        combo->addItem(wanted);
        idx = combo->count() - 1;
    }
    combo->setCurrentIndex(idx);
}

} // namespace quesail::ui
