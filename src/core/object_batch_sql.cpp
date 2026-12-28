// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/object_management.hpp"

#include "quesail/bulk_tables.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/source_design.hpp"
#include "quesail/table_design.hpp"

#include <QIODevice>
#include <QPair>
#include <QSet>

#include <memory>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;

[[noreturn]] void failBatch(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

bool supportsTableBatchTruncate(K driver) {
    if (driver == K::Unknown || isCommandDatabase(driver) || isGenericJdbc(driver) || driver == K::Kylin)
        return false;
    if (supportsBulkTruncate(driver))
        return true;
    switch (driver) {
    case K::Kyuubi:
    case K::Informix:
    case K::GBase8s:
    case K::SapHana:
    case K::Vertica:
    case K::YashanDb:
    case K::SunDb:
    case K::Oscar:
    case K::XuguDb:
    case K::SingleStore:
    case K::Hologres:
    case K::HsqlDb:
    case K::Derby:
    case K::Teradata:
        return true;
    default:
        return false;
    }
}

std::optional<StatementTemplate> toStatementTemplate(ObjectBatchSqlKind statement) {
    switch (statement) {
    case ObjectBatchSqlKind::Select: return StatementTemplate::Select;
    case ObjectBatchSqlKind::Insert: return StatementTemplate::Insert;
    case ObjectBatchSqlKind::Update: return StatementTemplate::Update;
    case ObjectBatchSqlKind::Delete: return StatementTemplate::Delete;
    case ObjectBatchSqlKind::Create:
    case ObjectBatchSqlKind::Truncate:
    case ObjectBatchSqlKind::Drop:
        return std::nullopt;
    }
    return std::nullopt;
}

QString terminateStatement(QString sql, K driver) {
    sql = sql.trimmed();
    if (driver == K::SQLServer && sql.endsWith(QLatin1String("\nGO"), Qt::CaseInsensitive))
        return sql;
    if (!sql.endsWith(QLatin1Char(';')))
        sql += QLatin1Char(';');
    if (driver == K::SQLServer)
        sql += QLatin1String("\nGO");
    return sql;
}

void validateBatchSqlNodes(const QVector<CatalogNode>& nodes) {
    if (nodes.isEmpty() || int(nodes.size()) > 128)
        failBatch(QStringLiteral("请选择同一目录的 1–128 个对象"));
    const auto& first = nodes.front();
    QSet<QPair<QString, QString>> objects;
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto& node = nodes.at(i);
        const auto identity = qMakePair(node.object, node.key);
        if (node.database != first.database || node.schema != first.schema ||
            node.kind != first.kind || node.object.isEmpty() || objects.contains(identity))
            failBatch(QStringLiteral("批量操作必须使用同一目录中不同的对象"));
        objects.insert(identity);
    }
}
} // namespace

bool supportsObjectBatchSql(K driver, const QString& kind, ObjectBatchSqlKind statement) {
    switch (statement) {
    case ObjectBatchSqlKind::Create:
        return supportsObjectBatchSql(driver, kind, std::optional<StatementTemplate>{});
    case ObjectBatchSqlKind::Select:
    case ObjectBatchSqlKind::Insert:
    case ObjectBatchSqlKind::Update:
    case ObjectBatchSqlKind::Delete:
        return supportsObjectBatchSql(driver, kind, toStatementTemplate(statement));
    case ObjectBatchSqlKind::Truncate:
        return kind == QLatin1String("table") && supportsTableBatchTruncate(driver);
    case ObjectBatchSqlKind::Drop:
        if (driver == K::Unknown || isCommandDatabase(driver) || isCqlFamily(driver) ||
            driver == K::Kylin || driver == K::IoTDb || driver == K::CnosDb)
            return false;
        return supportsObjectBatchDrop(driver, kind) ||
               (driver == K::ClickHouse && kind == QLatin1String("table")) ||
               (kind == QLatin1String("materializedView") && supportsSourceDesign(driver, kind));
    }
    return false;
}

QString objectBatchSqlMenuTitle(K driver, const QString&, ObjectBatchSqlKind statement) {
    switch (statement) {
    case ObjectBatchSqlKind::Create: return QStringLiteral("CREATE");
    case ObjectBatchSqlKind::Select: return QStringLiteral("SELECT");
    case ObjectBatchSqlKind::Insert: return QStringLiteral("INSERT");
    case ObjectBatchSqlKind::Update: return QStringLiteral("UPDATE");
    case ObjectBatchSqlKind::Delete: return QStringLiteral("DELETE");
    case ObjectBatchSqlKind::Truncate:
        return driver == K::Teradata ? QStringLiteral("DELETE ALL") : QStringLiteral("TRUNCATE");
    case ObjectBatchSqlKind::Drop: return QStringLiteral("DROP");
    }
    return {};
}

QString catalogObjectBatchTruncateSql(const ConnectionProfile& profile, const CatalogNode& node) {
    if (!supportsObjectBatchSql(profile.driver, node.kind, ObjectBatchSqlKind::Truncate))
        failBatch(QStringLiteral("此对象不支持所选 SQL 模板"));
    if (node.object.isEmpty() || isSystemCatalogNode(profile.driver, node))
        failBatch(QStringLiteral("此对象不支持所选 SQL 模板"));
    const QString target = tableQualifiedName(profile, node);
    QString sql;
    if (profile.driver == K::Teradata)
        sql = QStringLiteral("DELETE FROM ") + target + QStringLiteral(" ALL");
    else if (profile.driver == K::Db2)
        sql = QStringLiteral("TRUNCATE TABLE ") + target + QStringLiteral(" IMMEDIATE");
    else if (isCqlFamily(profile.driver))
        sql = QStringLiteral("TRUNCATE ") + target;
    else
        sql = QStringLiteral("TRUNCATE TABLE ") + target;
    return terminateStatement(sql, profile.driver);
}

namespace {
void writeCatalogBatchSqlWithOptionalDb(Database* existingDb, const ConnectionProfile& profile,
                                        const QVector<CatalogNode>& nodes, ObjectBatchSqlKind statement,
                                        QIODevice& output, const TaskContext& task, qint64 byteLimit) {
    if (statement != ObjectBatchSqlKind::Truncate && statement != ObjectBatchSqlKind::Drop) {
        if (existingDb)
            writeCatalogBatchSql(*existingDb, profile, nodes, toStatementTemplate(statement), output, task, byteLimit);
        else
            writeCatalogBatchSql(profile, nodes, toStatementTemplate(statement), output, task, byteLimit);
        return;
    }
    validateBatchSqlNodes(nodes);
    const auto& first = nodes.front();
    if (!supportsObjectBatchSql(profile.driver, first.kind, statement))
        failBatch(QStringLiteral("此对象不支持所选 SQL 模板"));
    if (task.cancel && task.cancel->load())
        failBatch(QStringLiteral("已停止"));

    std::unique_ptr<Database> ownedDb;
    Database* activeDb = existingDb;
    const bool needsDb = statement == ObjectBatchSqlKind::Drop &&
                         (first.kind == QLatin1String("function") ||
                          first.kind == QLatin1String("procedure") ||
                          profile.driver == K::RisingWave);
    if (needsDb && !activeDb) {
        ownedDb = connectDatabase(profile);
        activeDb = ownedDb.get();
    }

    ConnectionProfile syntax = profile;
    syntax.readOnly = false;
    syntax.http.enabled = false;

    qint64 written = 0;
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto& node = nodes.at(i);
        if (task.cancel && task.cancel->load())
            failBatch(QStringLiteral("已停止"));
        QString sql;
        if (statement == ObjectBatchSqlKind::Truncate) {
            sql = catalogObjectBatchTruncateSql(profile, node);
        } else if (needsDb) {
            sql = readCatalogDdl(*activeDb, profile, node, CatalogDdl::Drop, task.cancel);
        } else {
            if (isSystemCatalogNode(profile.driver, node))
                failBatch(QStringLiteral("此对象暂无可生成的 SQL 定义。"));
            sql = terminateStatement(catalogObjectChangeSql(syntax, node, CatalogObjectChange::Drop), profile.driver);
        }
        const QByteArray bytes = (sql + QLatin1String("\n\n")).toUtf8();
        if (byteLimit && written + bytes.size() > byteLimit)
            failBatch(QStringLiteral("SQL 草稿超过 4 MiB，请使用导出 SQL"));
        if (output.write(bytes) != bytes.size())
            failBatch(output.errorString());
        written += bytes.size();
        if (task.report)
            task.report({i + 1, int(nodes.size()), TaskUnit::Items, QStringLiteral("正在读取并生成 SQL")});
    }
}
} // namespace

void writeCatalogBatchSql(Database& db, const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                          ObjectBatchSqlKind statement, QIODevice& output, const TaskContext& task, qint64 byteLimit) {
    writeCatalogBatchSqlWithOptionalDb(&db, profile, nodes, statement, output, task, byteLimit);
}

void writeCatalogBatchSql(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                          ObjectBatchSqlKind statement, QIODevice& output, const TaskContext& task, qint64 byteLimit) {
    writeCatalogBatchSqlWithOptionalDb(nullptr, profile, nodes, statement, output, task, byteLimit);
}

} // namespace quesail
