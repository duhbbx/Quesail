// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "worker_table_child_batch_rpc.hpp"

#include "quesail/object_management.hpp"

#include <QBuffer>
#include <QJsonArray>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {
constexpr int kInvalidParams = -32602;
constexpr int kExecutionError = -32603;
constexpr int kReadOnlyViolation = -32004;
constexpr qint64 kMaxBatchDdlBytes = 4 * 1024 * 1024;
} // namespace

QJsonObject handleWorkerTableChildBatch(const QJsonValue &id,
                                        const QJsonObject &params,
                                        const Cancellation &cancel,
                                        const WorkerTableChildBatchHelpers &helpers) {
    if (!params.value(QStringLiteral("profile")).isObject())
        return helpers.makeError(id, kInvalidParams, QStringLiteral("missing profile object"));

    ConnectionProfile profile;
    QString profileErr;
    if (!helpers.parseProfile(params.value(QStringLiteral("profile")).toObject(),
                              params.value(QStringLiteral("database")).toString(),
                              profile,
                              &profileErr)) {
        return helpers.makeError(id, kInvalidParams, profileErr);
    }

    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed();
    const QString action = params.value(QStringLiteral("action")).toString().trimmed().toLower();
    if (table.isEmpty())
        return helpers.makeError(id, kInvalidParams, QStringLiteral("missing table name"));
    if (kind != QLatin1String("index") && kind != QLatin1String("foreignKey"))
        return helpers.makeError(id, kInvalidParams, QStringLiteral("kind must be index or foreignKey"));

    const QJsonArray rawNames = params.value(QStringLiteral("names")).toArray();
    if (rawNames.isEmpty() || rawNames.size() > 128)
        return helpers.makeError(id, kInvalidParams, QStringLiteral("names must contain 1..128 items"));

    QVector<CatalogNode> nodes;
    nodes.reserve(rawNames.size());
    QSet<QString> seen;
    for (const auto &v : rawNames) {
        const QString name = v.toString().trimmed();
        if (name.isEmpty() || seen.contains(name))
            return helpers.makeError(id, kInvalidParams, QStringLiteral("invalid or duplicate object name"));
        seen.insert(name);
        CatalogNode node;
        node.kind = kind;
        node.database = profile.database;
        node.schema = schema;
        node.object = table;
        node.name = name;
        nodes.append(std::move(node));
    }

    TaskContext taskCtx;
    taskCtx.cancel = cancel ? cancel : cancellation();

    if (action == QLatin1String("drop")) {
        if (profile.readOnly)
            return helpers.makeError(id, kReadOnlyViolation, QStringLiteral("read-only mode rejects batch drop"));
        if (nodes.size() == 1) {
            const auto res = changeCatalogObject(profile, nodes.front(), CatalogObjectChange::Drop, taskCtx.cancel);
            QJsonArray removed;
            if (res.applied)
                removed.append(nodes.front().name);
            return helpers.makeSuccess(id, QJsonObject{
                {QStringLiteral("ok"), res.applied},
                {QStringLiteral("action"), action},
                {QStringLiteral("kind"), kind},
                {QStringLiteral("table"), table},
                {QStringLiteral("removed"), removed},
                {QStringLiteral("rolledBack"), false},
                {QStringLiteral("error"), res.error},
            });
        }
        const auto res = dropCatalogBatch(profile, nodes, false, taskCtx);
        QJsonArray removed;
        for (const auto &n : res.removed)
            removed.append(n.name);
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("ok"), res.error.isEmpty() && !res.cancelled},
            {QStringLiteral("action"), action},
            {QStringLiteral("kind"), kind},
            {QStringLiteral("table"), table},
            {QStringLiteral("removed"), removed},
            {QStringLiteral("rolledBack"), res.rolledBack},
            {QStringLiteral("error"), res.cancelled ? QStringLiteral("cancelled") : res.error},
        });
    }

    CatalogDdl ddlAction = CatalogDdl::Create;
    if (action == QLatin1String("ddl_alter"))
        ddlAction = CatalogDdl::Alter;
    else if (action == QLatin1String("ddl_drop"))
        ddlAction = CatalogDdl::Drop;
    else if (action != QLatin1String("ddl_create"))
        return helpers.makeError(id, kInvalidParams, QStringLiteral("unsupported action: %1").arg(action));

    try {
        QBuffer buf;
        buf.open(QIODevice::WriteOnly);
        writeCatalogBatchDdl(profile, nodes, ddlAction, buf, taskCtx, kMaxBatchDdlBytes);
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), action},
            {QStringLiteral("kind"), kind},
            {QStringLiteral("table"), table},
            {QStringLiteral("count"), nodes.size()},
            {QStringLiteral("sql"), QString::fromUtf8(buf.data())},
            {QStringLiteral("error"), QString()},
        });
    } catch (const std::exception &ex) {
        return helpers.makeError(id, kExecutionError, QString::fromUtf8(ex.what()));
    }
}

} // namespace quesail
