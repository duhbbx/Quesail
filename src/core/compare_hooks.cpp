// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/compare_hooks.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/schema_data_compare.hpp"

#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

QMutex &compareHooksMutex() {
    static QMutex mutex;
    return mutex;
}

CompareRuntimeHooks &compareHooksStorage() {
    static CompareRuntimeHooks hooks;
    return hooks;
}

} // namespace

void registerCompareRuntimeHooks(const CompareRuntimeHooks &hooks) {
    QMutexLocker locker(&compareHooksMutex());
    compareHooksStorage() = hooks;
}

CompareRuntimeHooks compareRuntimeHooks() {
    QMutexLocker locker(&compareHooksMutex());
    return compareHooksStorage();
}

QVector<CatalogNode> collectScopeTables(Database &db,
                                        const ConnectionProfile &profile,
                                        const CatalogNode &scopeNode,
                                        const Cancellation &cancel) {
    QVector<CatalogNode> tables;
    const auto top = quesail::loadCatalog(db, profile, scopeNode, cancel);
    if (cancel && cancel->load())
        return tables;
    if (!top.error.isEmpty())
        throw std::runtime_error(top.error.toStdString());

    auto collectFromFolder = [&](const CatalogNode &folder) {
        const auto res = quesail::loadCatalog(db, profile, folder, cancel);
        if (cancel && cancel->load())
            return;
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        for (const auto &item : res.nodes) {
            if (item.kind == QLatin1String("table"))
                tables.append(item);
        }
    };

    bool foundTablesFolder = false;
    QVector<CatalogNode> schemaNodes;
    for (const auto &node : top.nodes) {
        if (node.kind == QLatin1String("tables")) {
            foundTablesFolder = true;
            collectFromFolder(node);
        } else if (node.kind == QLatin1String("table")) {
            tables.append(node);
        } else if (node.kind == QLatin1String("schema") &&
                   !quesail::isSystemCatalogNode(profile.driver, node)) {
            schemaNodes.append(node);
        }
    }

    if (!foundTablesFolder && !schemaNodes.isEmpty()) {
        std::stable_sort(schemaNodes.begin(), schemaNodes.end(),
                         [](const CatalogNode &a, const CatalogNode &b) {
                             auto rank = [](const CatalogNode &n) {
                                 if (n.schema.compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0 ||
                                     n.schema.compare(QStringLiteral("dbo"), Qt::CaseInsensitive) == 0) {
                                     return 0;
                                 }
                                 return 1;
                             };
                             return rank(a) < rank(b);
                         });
        for (const auto &schema : schemaNodes) {
            if (cancel && cancel->load())
                break;
            const auto schemaChildren = quesail::loadCatalog(db, profile, schema, cancel);
            if (!schemaChildren.error.isEmpty())
                continue;
            for (const auto &child : schemaChildren.nodes) {
                if (cancel && cancel->load())
                    break;
                if (child.kind == QLatin1String("tables"))
                    collectFromFolder(child);
                else if (child.kind == QLatin1String("table"))
                    tables.append(child);
            }
        }
    }

    std::sort(tables.begin(), tables.end(), [](const CatalogNode &a, const CatalogNode &b) {
        const int s = a.schema.compare(b.schema, Qt::CaseInsensitive);
        if (s != 0)
            return s < 0;
        return a.object.compare(b.object, Qt::CaseInsensitive) < 0;
    });
    return tables;
}

} // namespace quesail
