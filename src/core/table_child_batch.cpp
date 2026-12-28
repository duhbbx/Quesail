// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "table_child_batch_internal.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/table_design.hpp"

#include <QIODevice>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

void validateTableChildBatch(const QVector<CatalogNode>& nodes, int minCount) {
    if (nodes.size() < minCount || nodes.size() > 128)
        fail(minCount <= 1 ? QStringLiteral("请选择同一张表的 1–128 个对象")
                           : QStringLiteral("请选择同一张表的 2–128 个对象"));
    const auto& first = nodes.front();
    if (!isBatchableTableChildKind(first.kind))
        fail("此对象暂不支持批量表子对象操作");
    QSet<QString> seen;
    for (const auto& node : nodes) {
        if (node.kind != first.kind || node.database != first.database ||
            node.schema != first.schema || node.object != first.object ||
            node.object.isEmpty() || node.name.isEmpty() || seen.contains(node.name))
            fail("批量操作必须使用同一张表中不同的索引或外键对象");
        seen.insert(node.name);
    }
}

CatalogNode parentTableNode(const CatalogNode& child) {
    CatalogNode table = child;
    table.kind = QStringLiteral("table");
    table.name = child.object;
    table.key.clear();
    return table;
}

QueryResult executeDropStatement(Database& db, const QString& sql, const Cancellation& cancel) {
    if (cancel->load()) fail("已停止");
    QueryLimits limits;
    limits.maxRows = 16;
    limits.maxCellBytes = 64 * 1024;
    limits.maxBytes = 256 * 1024;
    auto result = db.execute(sql, limits, cancel);
    if (result.cancelled) fail("已停止");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}

QString singleTableChildSql(Database& db, const ConnectionProfile& original, const ConnectionProfile& syntax,
                            const TableDefinition& definition, const CatalogNode& tableNode,
                            const CatalogNode& node, const TableObject& item, CatalogDdl action,
                            const Cancellation& cancel) {
    if (action == CatalogDdl::Drop) {
        TableDefinition before = definition;
        before.objects = {item};
        TableDefinition after = before;
        after.objects.clear();
        return tableObjectDrops(syntax, before, after).join(QStringLiteral(";\n"));
    }
    if (action == CatalogDdl::Alter)
        return tableObjectAlterSql(syntax, definition, item);

    // CatalogDdl::Create
    if (node.kind == QLatin1String("index") && !item.sql.trimmed().isEmpty())
        return item.sql.trimmed();
    if (!(original.driver == K::Dameng && (item.constraint || item.kind == TableObjectKind::ForeignKey))) {
        TableDefinition target;
        target.node = tableNode;
        target.objects = {item};
        TableDefinition existing;
        existing.exists = true;
        const QString built = tableObjectCreates(syntax, existing, target).join(QStringLiteral(";\n"));
        if (!built.trimmed().isEmpty())
            return built;
    }
    const auto details = readCatalogObjectDetails(db, original, node, cancel);
    if (details.cancelled || cancel->load()) fail("已停止");
    if (!details.error.isEmpty()) fail(details.error);
    if (details.incompleteDefinition || details.sql.trimmed().isEmpty())
        fail(details.warning.isEmpty() ? QStringLiteral("未能读取完整的创建定义。") : details.warning);
    return details.sql.trimmed();
}
} // namespace

bool isBatchableTableChildKind(const QString& kind) {
    return kind == QLatin1String("index") || kind == QLatin1String("foreignKey");
}

bool supportsTableChildDdl(DatabaseKind driver, const QString& kind, CatalogDdl action) {
    if (driver == K::Unknown || isCommandDatabase(driver) || isCqlFamily(driver) ||
        driver == K::IoTDb || driver == K::CnosDb)
        return false;
    if (kind == QLatin1String("check")) {
        if (action == CatalogDdl::Alter || driver == K::SQLite)
            return false;
        return objectTableMetadataSupported(driver) && supportsObjectProperties(driver, kind);
    }
    if (!isBatchableTableChildKind(kind))
        return false;
    if (driver == K::Hive || driver == K::DatabricksSql || driver == K::Impala ||
        usesSparkObjectDialect(driver) || driver == K::Materialize || driver == K::Access ||
        driver == K::ManticoreSearch || isGenericJdbc(driver))
        return false;
    if (kind == QLatin1String("foreignKey") && (driver == K::SQLite || driver == K::DuckDb))
        return false;
    return objectTableMetadataSupported(driver) && supportsObjectProperties(driver, kind);
}

bool supportsTableChildBatchDrop(DatabaseKind driver, const QString& kind) {
    if (!isBatchableTableChildKind(kind) || !supportsTableChildDdl(driver, kind, CatalogDdl::Drop))
        return false;
    if (driver == K::Teradata && kind == QLatin1String("foreignKey"))
        return false;
    if (driver == K::ArgoDb && kind == QLatin1String("index"))
        return false;
    return true;
}

QString terminateTableChildSql(QString sql, DatabaseKind driver) {
    sql = sql.trimmed();
    if (driver == K::SQLServer && sql.endsWith(QStringLiteral("\nGO"), Qt::CaseInsensitive))
        return sql;
    if (!sql.endsWith(QLatin1Char(';')))
        sql += QLatin1Char(';');
    if (driver == K::SQLServer)
        sql += QStringLiteral("\nGO");
    return sql;
}

QString readTableChildDdl(Database& db, const ConnectionProfile& original, const CatalogNode& node,
                          CatalogDdl action, const Cancellation& cancel) {
    if (!supportsTableChildDdl(original.driver, node.kind, action))
        fail("此对象暂无可生成的 SQL 定义。");
    if (cancel->load()) fail("已停止");
    const auto tableNode = parentTableNode(node);
    const auto definition = readTableDefinition(db, original, tableNode, cancel);
    const auto item = std::find_if(definition.objects.cbegin(), definition.objects.cend(), [&](const auto& entry) {
        return tableObjectKindKey(entry.kind) == node.kind && entry.name == node.name;
    });
    if (item == definition.objects.cend())
        fail("表对象已变化，请刷新导航树。");
    ConnectionProfile syntax = original;
    syntax.readOnly = false;
    syntax.http.enabled = false;
    const QString sql = singleTableChildSql(db, original, syntax, definition, tableNode, node, *item, action, cancel);
    if (sql.trimmed().isEmpty())
        fail("此对象暂无完整的 SQL 定义。");
    return terminateTableChildSql(sql, original.driver);
}

QStringList tableChildBatchDropPreviewSql(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes) {
    validateTableChildBatch(nodes, 2);
    if (profile.readOnly || profile.http.enabled)
        fail("此连接不允许删除对象。");
    const auto driver = profile.driver;
    const auto& kind = nodes.front().kind;
    if (!supportsTableChildBatchDrop(driver, kind))
        fail("此对象暂不支持批量删除");
    ConnectionProfile syntax = profile;
    syntax.readOnly = false;
    syntax.http.enabled = false;
    QStringList out;
    out.reserve(nodes.size());
    for (const auto& node : nodes) {
        if (isSystemCatalogNode(driver, node))
            fail("系统对象不支持批量删除。");
        out << tableObjectDropPreviewSql(syntax, node);
    }
    return out;
}

CatalogBatchDropResult dropTableChildBatch(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                                           const TaskContext& context) {
    CatalogBatchDropResult result;
    std::unique_ptr<Database> db;
    bool transaction = false;
    const auto driver = profile.driver;
    try {
        validateTableChildBatch(nodes, 2);
        if (profile.readOnly || profile.http.enabled)
            fail("此连接不允许删除对象。");
        if (!supportsTableChildBatchDrop(driver, nodes.front().kind))
            fail("此对象暂不支持批量删除");
        for (const auto& node : nodes) {
            if (isSystemCatalogNode(driver, node))
                fail("系统对象不支持批量删除。");
        }
        if (context.cancel->load()) { result.cancelled = true; return result; }
        ConnectionProfile target = profile;
        if (driver == K::PolarDbPostgres || driver == K::IvorySql || driver == K::Doltgres ||
            usesPostgresCoordinator(driver)) {
            target.advanced.initialSql.clear();
            target.database = scopeDatabase(profile, nodes.front()).database;
        } else if (driver == K::SQLServer && !nodes.front().database.isEmpty()) {
            target.database = nodes.front().database;
        }
        db = connectDatabase(target);
        if (context.report) context.report({0, nodes.size(), TaskUnit::Items, "正在核对对象"});
        const auto tableNode = parentTableNode(nodes.front());
        const auto definition = readTableDefinition(*db, target, tableNode, context.cancel);
        QStringList commands;
        commands.reserve(nodes.size());
        for (const auto& node : nodes) {
            const auto item = std::find_if(definition.objects.cbegin(), definition.objects.cend(),
                [&](const auto& entry) { return tableObjectKindKey(entry.kind) == node.kind && entry.name == node.name; });
            if (item == definition.objects.cend())
                fail(quesail::trText(QStringLiteral("%1 · 表对象已变化，请刷新导航树。")).arg(node.name));
            if (!item->protectedReason.isEmpty())
                fail(node.name + QStringLiteral(" · ") + item->protectedReason);
            TableDefinition before = definition;
            before.objects = {*item};
            TableDefinition after = before;
            after.objects.clear();
            const QStringList drops = tableObjectDrops(target, before, after);
            if (drops.isEmpty())
                fail(quesail::trText(QStringLiteral("%1 · 无法生成删除语句。")).arg(node.name));
            commands << drops.join(QStringLiteral(";\n"));
        }
        if (driver == K::SQLite || driver == K::SQLServer || driver == K::Doltgres || usesPostgresCatalogDdl(driver)) {
            executeDropStatement(*db, driver == K::SQLite ? QStringLiteral("BEGIN IMMEDIATE") : QStringLiteral("BEGIN TRANSACTION"), context.cancel);
            transaction = true;
        }
        for (int i = 0; i < commands.size(); ++i) {
            try {
                executeDropStatement(*db, commands.at(i), context.cancel);
            } catch (const std::exception& error) {
                fail(nodes.at(i).name + QStringLiteral(" · ") + QString::fromUtf8(error.what()));
            }
            result.removed << nodes.at(i);
            if (context.report) context.report({i + 1, nodes.size(), TaskUnit::Items, "正在删除对象"});
        }
        if (transaction) {
            executeDropStatement(*db, QStringLiteral("COMMIT"), context.cancel);
            transaction = false;
        }
        if (context.report) context.report({nodes.size(), nodes.size(), TaskUnit::Items, "删除完成"});
    } catch (const std::exception& error) {
        result.cancelled = context.cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
        if (transaction && db) {
            try {
                executeDropStatement(*db, QStringLiteral("ROLLBACK"), cancellation());
                result.rolledBack = true;
                result.removed.clear();
            } catch (const std::exception&) {
                result.error += QStringLiteral("\n无法确认回滚结果，请刷新目录核对。");
            }
        }
    }
    return result;
}

bool supportsObjectBatchDdl(DatabaseKind driver, const QString& kind, CatalogDdl action) {
    return isBatchableTableChildKind(kind) && supportsTableChildDdl(driver, kind, action);
}

void writeCatalogBatchDdl(Database& db, const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                          CatalogDdl action, QIODevice& output, const TaskContext& task, qint64 byteLimit) {
    validateTableChildBatch(nodes, 1);
    if (!supportsObjectBatchDdl(profile.driver, nodes.front().kind, action))
        fail("此对象不支持所选 SQL 模板");
    if (task.cancel && task.cancel->load()) fail("已停止");
    ConnectionProfile target = profile;
    if (profile.driver == K::PolarDbPostgres || profile.driver == K::IvorySql || profile.driver == K::Doltgres ||
        usesPostgresCoordinator(profile.driver)) {
        target.advanced.initialSql.clear();
        target.database = scopeDatabase(profile, nodes.front()).database;
    }
    const auto tableNode = parentTableNode(nodes.front());
    const auto definition = readTableDefinition(db, target, tableNode, task.cancel);
    ConnectionProfile syntax = target;
    syntax.readOnly = false;
    syntax.http.enabled = false;
    qint64 written = 0;
    for (int i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes.at(i);
        if (task.cancel && task.cancel->load()) fail("已停止");
        const auto item = std::find_if(definition.objects.cbegin(), definition.objects.cend(),
            [&](const auto& entry) { return tableObjectKindKey(entry.kind) == node.kind && entry.name == node.name; });
        if (item == definition.objects.cend())
            fail(quesail::trText(QStringLiteral("%1 · 表对象已变化，请刷新导航树。")).arg(node.name));
        QString sql = singleTableChildSql(db, target, syntax, definition, tableNode, node, *item, action, task.cancel);
        if (sql.trimmed().isEmpty())
            fail(quesail::trText(QStringLiteral("%1 · 此对象暂无完整的 SQL 定义。")).arg(node.name));
        sql = terminateTableChildSql(sql, profile.driver);
        const auto bytes = (sql + QStringLiteral("\n\n")).toUtf8();
        if (byteLimit && written + bytes.size() > byteLimit)
            fail("SQL 草稿超过 4 MiB，请使用导出 SQL");
        if (output.write(bytes) != bytes.size())
            fail(output.errorString());
        written += bytes.size();
        if (task.report) task.report({i + 1, nodes.size(), TaskUnit::Items, "正在读取并生成 SQL"});
    }
}

void writeCatalogBatchDdl(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                          CatalogDdl action, QIODevice& output, const TaskContext& task, qint64 byteLimit) {
    validateTableChildBatch(nodes, 1);
    if (!supportsObjectBatchDdl(profile.driver, nodes.front().kind, action))
        fail("此对象不支持所选 SQL 模板");
    if (task.cancel && task.cancel->load()) fail("已停止");
    ConnectionProfile target = profile;
    if (profile.driver == K::PolarDbPostgres || profile.driver == K::IvorySql || profile.driver == K::Doltgres ||
        usesPostgresCoordinator(profile.driver)) {
        target.advanced.initialSql.clear();
        target.database = scopeDatabase(profile, nodes.front()).database;
    }
    auto db = connectDatabase(target);
    writeCatalogBatchDdl(*db, target, nodes, action, output, task, byteLimit);
}

} // namespace quesail
