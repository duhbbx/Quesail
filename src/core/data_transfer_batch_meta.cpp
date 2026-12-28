// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_transfer_batch_meta.hpp"
#include "er_reverse_ext_queries.hpp"

#include "quesail/er_model.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <exception>

namespace quesail {
namespace {

bool supportsTransferBatchReverse(DatabaseKind kind) {
    if (kind == DatabaseKind::CockroachDb)
        return false;
    return isMySqlFamily(kind) || usesNativePostgres(kind) || usesOracleSql(kind) ||
           kind == DatabaseKind::Dameng || kind == DatabaseKind::SQLServer ||
           er::supportsExtendedBatchReverse(kind);
}

} // namespace

namespace er {

QHash<QString, TableDefinition> prefetchTableDefinitionsByName(
    Database &db,
    const ConnectionProfile &scopedProfile,
    const QString &schema,
    const QVector<CatalogNode> &targets,
    const Cancellation &cancel) {
    QHash<QString, TableDefinition> prefetched;
    if (int(targets.size()) < 2 || !supportsTransferBatchReverse(scopedProfile.driver))
        return prefetched;
    ImportOptions opts;
    opts.schema = schema;
    opts.includeViews = false;
    opts.exactNames.reserve(int(targets.size()));
    for (const auto &node : targets) {
        if (!node.object.isEmpty())
            opts.exactNames.push_back(node.object);
    }
    if (int(opts.exactNames.size()) < 2)
        return prefetched;
    try {
        const auto imported = reverse(db, scopedProfile, opts, cancel);
        if (cancel && cancel->load())
            return prefetched;
        for (const auto &entity : imported.project.entities) {
            if (entity.removed || entity.table.node.kind != QLatin1String("table"))
                continue;
            if (!entity.table.columns.isEmpty())
                prefetched.insert(entity.table.node.object, entity.table);
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }
    return prefetched;
}

QVector<TableDefinition> readBatchTableDefinitions(
    Database &db,
    const ConnectionProfile &scopedProfile,
    const QString &schema,
    const QVector<CatalogNode> &targets,
    const Cancellation &cancel,
    QStringList *warnings) {
    QVector<TableDefinition> out;
    if (targets.isEmpty())
        return out;
    const auto prefetched = prefetchTableDefinitionsByName(db, scopedProfile, schema, targets, cancel);
    if (cancel && cancel->load())
        return out;
    out.reserve(int(targets.size()));
    for (const auto &node : targets) {
        if (cancel && cancel->load())
            return out;
        TableDefinition def;
        const auto it = prefetched.constFind(node.object);
        if (it != prefetched.cend()) {
            def = it.value();
            def.node.database = node.database;
            def.node.schema = node.schema;
            def.node.object = node.object;
            def.node.name = node.name.isEmpty() ? node.object : node.name;
            def.node.kind = QStringLiteral("table");
        } else {
            def = readTableDefinition(db, scopedProfile, node, cancel, true);
            if (cancel && cancel->load())
                return out;
        }
        if (warnings && def.columns.isEmpty()) {
            *warnings << quesail::trText(QStringLiteral("表 %1 未读取到有效字段，已跳过")).arg(node.object);
            continue;
        }
        out.push_back(std::move(def));
    }
    return out;
}

} // namespace er

QVector<TableDefinition> readTransferSourceTables(
    Database &srcDb,
    const ConnectionProfile &scopedSrc,
    const QString &sourceSchema,
    const QVector<CatalogNode> &targets,
    const Cancellation &cancel,
    QStringList &warnings) {
    return er::readBatchTableDefinitions(srcDb, scopedSrc, sourceSchema, targets, cancel, &warnings);
}

} // namespace quesail
