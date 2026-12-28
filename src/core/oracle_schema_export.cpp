#include "quesail/oracle_schema_export.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_export.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql_file_task.hpp"
#include "quesail/table_design.hpp"

#include <algorithm>
#include <set>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QScopeGuard>
#include <QTemporaryFile>

namespace quesail {
namespace {
constexpr auto oracle = DatabaseKind::Oracle;
constexpr int maximumObjects = 6000;
constexpr qint64 maximumBytes = 256 * 1024 * 1024;

[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QueryResult read(Database& db, const QString& sql, const QVector<QVariant>& args, const Cancellation& cancel,
                 int maximumRows = maximumObjects) {
    if (cancel->load()) fail("操作已停止");
    const QueryLimits limits{maximumRows, 16 * 1024 * 1024, 1024 * 1024};
    const auto result = args.isEmpty() ? db.execute(sql, limits, cancel) : db.executeBound(sql, args, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Oracle 目录或定义超过导出上限。");
    return result;
}

QString identifier(const QString& name) {
    if (name.isEmpty() || name.contains(QChar(0)) || name.contains('\r') || name.contains('\n'))
        fail("Oracle 对象名称包含无法导出的字符。");
    return quoteIdentifier(name, oracle);
}

QString qualified(const QString& owner, const QString& name) { return identifier(owner) + '.' + identifier(name); }
QString literal(QString value) { return "'" + value.replace("'", "''") + "'"; }

const QHash<QString, QString> metadataTypes = {
    {"TABLE", "TABLE"}, {"VIEW", "VIEW"}, {"MATERIALIZED VIEW", "MATERIALIZED_VIEW"},
    {"SEQUENCE", "SEQUENCE"}, {"SYNONYM", "SYNONYM"}, {"INDEX", "INDEX"},
    {"FUNCTION", "FUNCTION"}, {"PROCEDURE", "PROCEDURE"}, {"TRIGGER", "TRIGGER"},
    {"PACKAGE", "PACKAGE_SPEC"}, {"PACKAGE BODY", "PACKAGE_BODY"},
    {"TYPE", "TYPE_SPEC"}, {"TYPE BODY", "TYPE_BODY"}
};

struct Object {
    QString name, type, table;
};

using CatalogRows = QVector<QVector<QVariant>>;

CatalogRows inventory(Database& db, const QString& owner, const Cancellation& cancel) {
    return read(db,
        "SELECT o.object_name,o.object_type,o.object_id,TO_CHAR(o.last_ddl_time,'YYYY-MM-DD HH24:MI:SS'),"
        "o.status,i.table_name FROM all_objects o LEFT JOIN all_indexes i "
        "ON i.owner=o.owner AND i.index_name=o.object_name AND o.object_type='INDEX' "
        "WHERE o.owner=:1 AND o.subobject_name IS NULL AND o.generated='N' "
        "AND (o.object_type<>'TABLE' OR NOT EXISTS (SELECT 1 FROM all_mviews m "
        "WHERE m.owner=o.owner AND m.container_name=o.object_name)) "
        "AND (o.object_type<>'INDEX' OR (i.table_owner=o.owner AND i.index_type<>'LOB' "
        "AND NOT EXISTS (SELECT 1 FROM all_constraints c WHERE c.index_owner=i.owner AND c.index_name=i.index_name "
        "AND c.constraint_type IN ('P','U')))) "
        "ORDER BY o.object_type,o.object_name,o.object_id", {owner}, cancel).rows;
}

QString objectKey(const QString& name, const QString& type) { return type + QChar(0) + name; }

QVector<int> dependencyOrder(const QVector<Object>& objects, const CatalogRows& dependencies) {
    QHash<QString, int> index;
    QVector<QSet<int>> prerequisites(objects.size());
    QVector<QVector<int>> dependents(objects.size());
    for (int i = 0; i < objects.size(); ++i)
        index.insert(objectKey(objects[i].name, objects[i].type), i);
    const auto require = [&](int dependent, int dependency) {
        if (dependent < 0 || dependency < 0 || dependent == dependency ||
            prerequisites[dependent].contains(dependency))
            return;
        prerequisites[dependent].insert(dependency);
        dependents[dependency].append(dependent);
    };
    for (const auto& row : dependencies) {
        const auto dependent = index.value(objectKey(row[0].toString(), row[1].toString()), -1);
        auto dependency = index.value(objectKey(row[2].toString(), row[3].toString()), -1);
        if (dependency < 0 && row[3].toString() == "TABLE")
            dependency = index.value(objectKey(row[2].toString(), "MATERIALIZED VIEW"), -1);
        require(dependent, dependency);
    }
    for (int i = 0; i < objects.size(); ++i) {
        const auto& o = objects[i];
        if (o.type == "TYPE BODY" || o.type == "PACKAGE BODY")
            require(i, index.value(objectKey(o.name, o.type.section(' ', 0, 0)), -1));
        if (o.type == "INDEX") {
            const auto table = index.value(objectKey(o.table, "TABLE"), -1);
            require(i, table < 0 ? index.value(objectKey(o.table, "MATERIALIZED VIEW"), -1) : table);
        }
    }
    std::set<int> ready;
    for (int i = 0; i < prerequisites.size(); ++i)
        if (prerequisites[i].isEmpty()) ready.insert(i);
    QVector<int> ordered;
    ordered.reserve(objects.size());
    while (!ready.empty()) {
        const auto next = *ready.begin();
        ready.erase(ready.begin());
        ordered.append(next);
        for (const auto dependent : dependents[next]) {
            prerequisites[dependent].remove(next);
            if (prerequisites[dependent].isEmpty()) ready.insert(dependent);
        }
    }
    if (ordered.size() != objects.size()) {
        const auto cycle = std::find_if(prerequisites.cbegin(), prerequisites.cend(),
                                        [](const auto& edges) { return !edges.isEmpty(); });
        fail(quesail::trText(QStringLiteral("Oracle 对象 %1 存在循环依赖。请单独导出并重新编译相关定义。"))
                 .arg(identifier(objects[cycle - prerequisites.cbegin()].name)));
    }
    return ordered;
}

QString objectDdl(Database& db, const QString& owner, const QString& name, const QString& type,
                  const Cancellation& cancel) {
    try {
        const auto rows = read(db, "SELECT DBMS_METADATA.GET_DDL(:1,:2,:3) FROM dual", {type, name, owner}, cancel, 1).rows;
        const auto ddl = rows.value(0).value(0).toString().trimmed();
        if (ddl.isEmpty()) fail("服务器未返回对象定义。");
        return ddl;
    } catch (const std::exception& error) {
        fail(quesail::trText(QStringLiteral("读取 %1 的定义失败。\n%2"))
                 .arg(qualified(owner, name), QString::fromUtf8(error.what())));
    }
}

}

QStringList readOracleTableDdl(Database& db, const TableDefinition& table, const Cancellation& cancel) {
    const auto& owner = table.node.schema;
    const auto& name = table.node.object;
    const auto target = qualified(owner, name);
    QStringList statements;
    const auto append = [&](QString ddl) {
        ddl = ddl.trimmed();
        if (ddl.isEmpty()) fail("服务器未返回对象定义。");
        if (!ddl.endsWith(';')) ddl += ';';
        statements << ddl;
    };
    const auto comment = [&](const QString& column, const QString& text) {
        if (text.isEmpty()) return;
        const auto subject = column.isEmpty() ? "TABLE " + target : "COLUMN " + target + "." + identifier(column);
        append("COMMENT ON " + subject + " IS " + literal(text));
    };
    append(objectDdl(db, owner, name, "TABLE", cancel));
    if (table.detailsLoaded) {
        // The inspector has already read index DDL. Constraint-backed indexes
        // are included in GET_DDL('TABLE') and must not be emitted twice.
        const auto indexDdl = table.node.tableProperties.value("oracleIndexDdl").toMap();
        for (const auto& object : table.objects) {
            if (object.kind == TableObjectKind::Index && !object.constraint)
                append(indexDdl.value(object.name, object.sql).toString());
        }
        comment({}, table.comment);
        for (const auto& field : table.columns) comment(field.name, field.comment);
    } else {
        // Single-table export loads only column types. Read dependent metadata
        // in bulk without requiring privileges to inspect trigger definitions.
        const auto indexes = read(db,
            "SELECT DBMS_METADATA.GET_DDL('INDEX',i.index_name,i.owner) FROM all_indexes i "
            "WHERE i.table_owner=:1 AND i.table_name=:2 AND i.index_type<>'LOB' "
            "AND NOT EXISTS (SELECT 1 FROM all_constraints c WHERE c.index_owner=i.owner "
            "AND c.index_name=i.index_name AND c.constraint_type IN ('P','U')) ORDER BY i.owner,i.index_name",
            {owner, name}, cancel);
        for (const auto& row : indexes.rows) append(row.value(0).toString());
        const auto comments = read(db,
            "SELECT CAST(NULL AS VARCHAR2(128)),comments FROM all_tab_comments "
            "WHERE owner=:1 AND table_name=:2 AND comments IS NOT NULL "
            "UNION ALL SELECT column_name,comments FROM all_col_comments "
            "WHERE owner=:3 AND table_name=:4 AND comments IS NOT NULL ORDER BY 1 NULLS FIRST",
            {owner, name, owner, name}, cancel);
        for (const auto& row : comments.rows) comment(row.value(0).toString(), row.value(1).toString());
    }
    return statements;
}

qint64 writeOracleTableInsertSql(Database& db, const QString& owner, const QString& table, const TaskContext& task,
                                const std::function<void(const QByteArray&)>& write) {
    const auto target = qualified(owner, table);
    const auto metadata = read(db, "SELECT t.temporary,t.nested,t.secondary,t.iot_type,"
        "CASE WHEN EXISTS (SELECT 1 FROM all_external_tables e WHERE e.owner=t.owner AND e.table_name=t.table_name) "
        "THEN 1 ELSE 0 END FROM all_tables t WHERE t.owner=:1 AND t.table_name=:2", {owner, table}, task.cancel, 2).rows;
    if (metadata.size() != 1) fail(quesail::trText(QStringLiteral("找不到表 %1 的数据导出属性。")).arg(target));
    const auto& tableType = metadata.front();
    if (tableType.value(0).toString() == "Y" || tableType.value(3).toString() == "IOT_OVERFLOW") return 0;
    if (tableType.value(1).toString() == "YES" || tableType.value(2).toString() == "Y" || tableType.value(4).toInt())
        fail(quesail::trText(QStringLiteral("表 %1 使用专用存储或外部文件，请单独迁移后导出结构。")).arg(target));

    const auto columns = read(db, "SELECT column_name FROM all_tab_cols WHERE owner=:1 AND table_name=:2 "
        "AND user_generated='YES' AND virtual_column='NO' ORDER BY internal_column_id",
        {owner, table}, task.cancel, 1024).rows;
    if (columns.isEmpty()) fail(quesail::trText(QStringLiteral("表 %1 没有可导出的数据列。")).arg(target));
    QStringList names, quoted;
    for (const auto& column : columns) {
        names << column.value(0).toString();
        quoted << identifier(names.constLast());
    }
    const auto identities = read(db, "SELECT column_name,generation_type FROM all_tab_identity_cols "
        "WHERE owner=:1 AND table_name=:2", {owner, table}, task.cancel, 2).rows;
    if (identities.size() > 1) fail(quesail::trText(QStringLiteral("表 %1 返回多个标识字段。")).arg(target));
    const auto identity = identities.value(0).value(0).toString();
    const auto generation = identities.value(0).value(1).toString();
    if (!identity.isEmpty() && (!names.contains(identity) ||
        (generation != "ALWAYS" && generation != "BY DEFAULT" && generation != "BY DEFAULT ON NULL")))
        fail(quesail::trText(QStringLiteral("表 %1 使用未识别的标识字段设置。")).arg(target));

    // The range and stable ROWID order are shared by all pages in the read-only transaction.
    QString rowNumber = "QUESAIL_EXPORT_ROW";
    while (names.contains(rowNumber, Qt::CaseInsensitive)) rowNumber += '_';
    const auto ordinal = identifier(rowNumber);
    const auto projection = quoted.join(", ");
    const auto sql = "SELECT " + projection + " FROM (SELECT " + projection +
        ", ROW_NUMBER() OVER (ORDER BY quesail_data.ROWID) " + ordinal + " FROM " + target +
        " quesail_data) WHERE " + ordinal + " BETWEEN :1 AND :2 ORDER BY " + ordinal;
    const auto alterIdentity = [&](const QString& mode, const QString& options = {}) {
        write(("ALTER TABLE " + target + " MODIFY (" + identifier(identity) + " GENERATED " + mode +
               " AS IDENTITY" + options + ");\n").toUtf8());
    };
    int pageSize = 128;
    qint64 offset = 0;
    for (;;) {
        if (task.cancel->load()) fail("操作已停止");
        const auto result = db.executeBound(sql, {offset + 1, offset + pageSize},
            {pageSize, 16 * 1024 * 1024, 4 * 1024 * 1024}, task.cancel);
        if (result.cancelled || task.cancel->load()) fail("操作已停止");
        if (!result.error.isEmpty()) fail(result.error);
        if (result.cellTruncated) fail(quesail::trText(QStringLiteral("表 %1 的字段超过完整导出上限。")).arg(target));
        if (result.truncated && pageSize > 1) {
            pageSize /= 2;
            continue;
        }
        if (result.truncated || result.columns != names) fail(quesail::trText(QStringLiteral("无法完整读取表 %1 的数据。")).arg(target));
        if (result.rows.isEmpty()) break;
        if (offset == 0 && generation == "ALWAYS") alterIdentity("BY DEFAULT");
        write(exportInsertRows(result, oracle, owner, table, task.cancel));
        offset += result.rows.size();
        if (task.report) task.report({offset, 0, TaskUnit::Rows, quesail::trText(QStringLiteral("正在导出 %1 的数据")).arg(table)});
        if (result.rows.size() < pageSize) break;
    }
    if (offset > 0) {
        write("COMMIT;\n");
        if (!identity.isEmpty()) alterIdentity(generation, " (START WITH LIMIT VALUE)");
        write("\n");
    }
    return offset;
}

void writeOracleSchemaSql(Database& db, const QString& owner, QIODevice& output, const TaskContext& task, bool withData) {
    const auto access = read(db,
        "SELECT SYS_CONTEXT('USERENV','SESSION_USER'),"
        "(SELECT COUNT(*) FROM session_roles WHERE role='SELECT_CATALOG_ROLE') FROM dual", {}, task.cancel, 1).rows.value(0);
    if (access.value(0).toString() != owner && !access.value(1).toInt())
        fail("请使用此 Schema 的所有者或已启用 SELECT_CATALOG_ROLE 的账户导出。");
    const auto schemas = read(db, "SELECT username,oracle_maintained FROM all_users WHERE username=:1",
                              {owner}, task.cancel, 1).rows;
    if (schemas.size() != 1 || schemas.front().value(1).toString() != "N")
        fail("请选择当前 Oracle 容器中的用户 Schema。");
    const auto settings = db.executeDefinition(
        "BEGIN "
        "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SQLTERMINATOR', TRUE); "
        "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SEGMENT_ATTRIBUTES', FALSE); "
        "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'REF_CONSTRAINTS', FALSE, 'TABLE'); "
        "END;", {1, 65536, 16384}, task.cancel);
    if (settings.cancelled || task.cancel->load()) fail("操作已停止");
    if (!settings.error.isEmpty()) fail(settings.error);
    bool inSnapshot = false;
    const auto finish = qScopeGuard([&] {
        if (inSnapshot) {
            try { db.transaction(TransactionAction::Rollback, cancellation()); }
            catch (const std::exception&) {}
        }
    });
    if (withData) {
        if (access.value(0).toString() == "SYS") fail("Oracle 一致性数据导出需要使用普通用户会话。");
        read(db, "SET TRANSACTION READ ONLY", {}, task.cancel, 1);
        inSnapshot = true;
    }
    const auto before = inventory(db, owner, task.cancel);
    QVector<Object> objects;
    QStringList skipped;
    QSet<QString> relations;
    for (const auto& row : before) {
        const auto name = row[0].toString();
        const auto type = row[1].toString();
        if (metadataTypes.contains(type)) {
            objects.append({name, type, row.value(5).toString()});
            if (type == "TABLE" || type == "VIEW" || type == "MATERIALIZED VIEW") relations.insert(name);
        } else {
            skipped.append(type + " " + identifier(name));
        }
    }
    const auto dependencies = read(db,
        "SELECT name,type,referenced_name,referenced_type FROM all_dependencies "
        "WHERE owner=:1 AND referenced_owner=:2 AND referenced_link_name IS NULL",
        {owner, owner}, task.cancel, 35000).rows;
    const auto order = dependencyOrder(objects, dependencies);
    const auto foreignKeys = read(db,
        "SELECT constraint_name FROM all_constraints WHERE owner=:1 AND constraint_type='R' ORDER BY constraint_name",
        {owner}, task.cancel).rows;
    const auto comments = read(db,
        "SELECT table_name,CAST(NULL AS VARCHAR2(128)),comments FROM all_tab_comments WHERE owner=:1 AND comments IS NOT NULL "
        "UNION ALL SELECT table_name,column_name,comments FROM all_col_comments WHERE owner=:2 AND comments IS NOT NULL",
        {owner, owner}, task.cancel, 25000).rows;
    const auto disabledTriggers = read(db,
        "SELECT trigger_name FROM all_triggers WHERE owner=:1 AND status='DISABLED' ORDER BY trigger_name",
        {owner}, task.cancel).rows;

    qint64 written = 0;
    const auto writeBytes = [&](const QByteArray& bytes) {
        if (task.cancel->load()) fail("操作已停止");
        if (written + bytes.size() > maximumBytes) fail("Oracle SQL 导出超过 256 MiB。");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
        written += bytes.size();
    };
    const auto write = [&](const QString& statement) { writeBytes(statement.toUtf8()); };
    write((withData
               ? quesail::trText(QStringLiteral(
                     "-- Quesail Oracle Schema 结构和表数据导出\n"
                     "-- 源 Schema %1\n"
                     "-- 请在准备好的同名目标 Schema 中执行。跨 Schema 依赖需要在目标端预先准备。\n"
                     "-- 物化视图内容由目标库刷新。标识列会从已导入数据确定后续值。\n"
                     "-- 账户、授权、表空间和物理存储设置需另行迁移。\n"
                     "-- 使用 SQL*Plus 时，请先运行 SET DEFINE OFF 和 SET SQLBLANKLINES ON。\n\n"))
               : quesail::trText(QStringLiteral(
                     "-- Quesail Oracle Schema 结构导出\n"
                     "-- 源 Schema %1\n"
                     "-- 请在准备好的同名目标 Schema 中执行。跨 Schema 依赖需要在目标端预先准备。\n"
                     "-- 此文件只包含对象结构。\n"
                     "-- 账户、授权、表空间和物理存储设置需另行迁移。\n"
                     "-- 使用 SQL*Plus 时，请先运行 SET DEFINE OFF 和 SET SQLBLANKLINES ON。\n\n")))
              .arg(identifier(owner)));
    for (const auto& object : skipped) write(quesail::trText(QStringLiteral("-- 本次未导出的对象 %1\n")).arg(object));
    if (!skipped.isEmpty()) write("\n");

    const int total = order.size() + foreignKeys.size();
    int completed = 0;
    QHash<QString, QString> prefetchedDdl;
    {
        auto oraLit = [](QString s) {
            s.replace(QLatin1Char('\''), QStringLiteral("''"));
            return QLatin1Char('\'') + s + QLatin1Char('\'');
        };
        const QString ownerLit = oraLit(owner);
        QHash<QString, QStringList> byType;
        for (const auto i : order)
            byType[objects[i].type].append(objects[i].name);
        for (auto it = byType.cbegin(); it != byType.cend(); ++it) {
            const QString metaType = metadataTypes.value(it.key());
            if (metaType.isEmpty() || int(it.value().size()) < 2)
                continue;
            const QString typeLit = oraLit(it.key());
            const QString metaLit = oraLit(metaType);
            for (int off = 0; off < int(it.value().size()); off += 64) {
                if (task.cancel && task.cancel->load()) fail("操作已停止");
                QStringList chunk;
                const int end = std::min(off + 64, int(it.value().size()));
                for (int k = off; k < end; ++k) chunk.append(oraLit(it.value().at(k)));
                try {
                    const auto res = db.execute(
                        QStringLiteral("SELECT object_name, DBMS_METADATA.GET_DDL(%1, object_name, owner) "
                                       "FROM all_objects WHERE owner = %2 AND object_type = %3 AND object_name IN (%4)")
                            .arg(metaLit, ownerLit, typeLit, chunk.join(QStringLiteral(", "))),
                        {128, 4 * 1024 * 1024, 64 * 1024 * 1024}, task.cancel);
                    if (res.cancelled) fail("操作已停止");
                    if (res.error.isEmpty() && !res.truncated && !res.cellTruncated) {
                        for (const auto& row : res.rows) {
                            const QString nm = row.value(0).toString();
                            const QString ddl = row.value(1).toString().trimmed();
                            if (!nm.isEmpty() && !ddl.isEmpty())
                                prefetchedDdl.insert(metaType + QLatin1Char('|') + nm, ddl);
                        }
                    }
                } catch (const std::exception&) {
                    if (task.cancel && task.cancel->load()) throw;
                }
            }
        }
        if (int(foreignKeys.size()) >= 2) {
            for (int off = 0; off < int(foreignKeys.size()); off += 64) {
                if (task.cancel && task.cancel->load()) fail("操作已停止");
                QStringList chunk;
                const int end = std::min(off + 64, int(foreignKeys.size()));
                for (int k = off; k < end; ++k) chunk.append(oraLit(foreignKeys[k][0].toString()));
                try {
                    const auto res = db.execute(
                        QStringLiteral("SELECT constraint_name, DBMS_METADATA.GET_DDL('REF_CONSTRAINT', constraint_name, owner) "
                                       "FROM all_constraints WHERE owner = %1 AND constraint_type = 'R' AND constraint_name IN (%2)")
                            .arg(ownerLit, chunk.join(QStringLiteral(", "))),
                        {128, 4 * 1024 * 1024, 64 * 1024 * 1024}, task.cancel);
                    if (res.cancelled) fail("操作已停止");
                    if (res.error.isEmpty() && !res.truncated && !res.cellTruncated) {
                        for (const auto& row : res.rows) {
                            const QString nm = row.value(0).toString();
                            const QString ddl = row.value(1).toString().trimmed();
                            if (!nm.isEmpty() && !ddl.isEmpty())
                                prefetchedDdl.insert(QStringLiteral("REF_CONSTRAINT|") + nm, ddl);
                        }
                    }
                } catch (const std::exception&) {
                    if (task.cancel && task.cancel->load()) throw;
                }
            }
        }
    }
    const auto exportObject = [&](const QString& name, const QString& type) {
        if (task.report) task.report({completed, total, TaskUnit::Items, quesail::trText(QStringLiteral("正在导出 %1")).arg(name)});
        const auto it = prefetchedDdl.constFind(type + QLatin1Char('|') + name);
        const QString ddl = (it != prefetchedDdl.cend()) ? it.value() : objectDdl(db, owner, name, type, task.cancel);
        write(ddl + "\n\n");
        ++completed;
    };
    for (const auto i : order) {
        const auto& object = objects[i];
        exportObject(object.name, metadataTypes.value(object.type));
        if (withData && object.type == "TABLE") writeOracleTableInsertSql(db, owner, object.name, task, writeBytes);
    }
    for (const auto& row : foreignKeys) exportObject(row[0].toString(), "REF_CONSTRAINT");
    for (const auto& row : comments) {
        const auto relation = row[0].toString();
        if (!relations.contains(relation)) continue;
        const auto target = qualified(owner, relation);
        write((row[1].isNull() ? "COMMENT ON TABLE " + target
                               : "COMMENT ON COLUMN " + target + '.' + identifier(row[1].toString())) +
              " IS " + literal(row[2].toString()) + ";\n");
    }
    for (const auto& row : disabledTriggers)
        write("ALTER TRIGGER " + qualified(owner, row[0].toString()) + " DISABLE;\n");

    if (inSnapshot) {
        const auto closed = db.transaction(TransactionAction::Rollback, task.cancel);
        if (!closed.error.isEmpty()) fail(closed.error);
        if (closed.cancelled || task.cancel->load()) fail("操作已停止");
        inSnapshot = false;
    }
    if (inventory(db, owner, task.cancel) != before)
        fail("导出期间 Oracle 对象结构发生变化，请重新导出。");
    if (task.report) task.report({total, total, TaskUnit::Items, "Oracle SQL 已导出"});
}

QString exportOracleSchemaSql(const ConnectionProfile& profile, const CatalogNode& scope, const QString& destination,
                              const TaskContext& task, bool withData) {
    try {
        if (profile.driver != oracle || scope.kind != "schema" || scope.schema.isEmpty() ||
            isSystemCatalogNode(oracle, scope) || profile.http.enabled)
            fail("请选择可直接读取目录的 Oracle 用户 Schema。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.quesail-schema-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        auto connection = profile;
        connection.advanced.initialSql.clear();
        const auto database = connectDatabase(connection);
        writeOracleSchemaSql(*database, scope.schema, staging, task, withData);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QStringList buildOracleExpdpArguments(const QString& schema,
                                      const QString& directoryObject,
                                      const QString& dumpFile,
                                      const QString& logFile,
                                      int parallel,
                                      bool compressAll,
                                      const QString& flashbackTime) {
    const auto safeToken = [](const QString& s, const QString& label) -> QString {
        const QString trimmed = s.trimmed();
        if (trimmed.isEmpty() || trimmed.contains(QChar(0)) || trimmed.contains('\r') ||
            trimmed.contains('\n') || trimmed.contains('='))
            fail(quesail::trText(QStringLiteral("%1 参数无效。")).arg(label));
        return trimmed;
    };
    QStringList args;
    args << QStringLiteral("SCHEMAS=") + safeToken(schema, QStringLiteral("Oracle Schema"));
    args << QStringLiteral("DIRECTORY=") + safeToken(directoryObject, QStringLiteral("DIRECTORY"));
    args << QStringLiteral("DUMPFILE=") + safeToken(dumpFile, QStringLiteral("DUMPFILE"));
    if (!logFile.trimmed().isEmpty())
        args << QStringLiteral("LOGFILE=") + safeToken(logFile, QStringLiteral("LOGFILE"));
    if (compressAll)
        args << QStringLiteral("COMPRESSION=ALL");
    const int clampedParallel = qBound(1, parallel, 32);
    if (clampedParallel > 1)
        args << QStringLiteral("PARALLEL=%1").arg(clampedParallel);
    if (!flashbackTime.trimmed().isEmpty()) {
        const QString fb = safeToken(flashbackTime, QStringLiteral("FLASHBACK_TIME"));
        args << QStringLiteral("FLASHBACK_TIME=") + fb;
    }
    return args;
}

QString formatOracleDdlForDisplay(const QString& rawDdl, const OracleDdlDisplayOptions& options) {
    QString out = rawDdl;
    out.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    out.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    if (out.trimmed().isEmpty())
        return {};

    if (!options.includeStorage) {
        static const QRegularExpression storageRe(QStringLiteral("\\bSTORAGE\\s*\\([^)]*\\)"),
                                                  QRegularExpression::CaseInsensitiveOption);
        out.replace(storageRe, QString());
    }
    if (!options.includeTablespace) {
        static const QRegularExpression tsRe(QStringLiteral("\\bTABLESPACE\\s+(?:\"[^\"]+\"|[A-Za-z0-9_$#]+)"),
                                             QRegularExpression::CaseInsensitiveOption);
        out.replace(tsRe, QString());
    }
    if (!options.includeSegmentAttributes) {
        static const QRegularExpression segRe(
            QStringLiteral("\\b(?:SEGMENT\\s+CREATION\\s+(?:IMMEDIATE|DEFERRED)|PCTFREE\\s+\\d+|PCTUSED\\s+\\d+|INITRANS\\s+\\d+|MAXTRANS\\s+\\d+|NOCOMPRESS|LOGGING|NOLOGGING)\\b"),
            QRegularExpression::CaseInsensitiveOption);
        out.replace(segRe, QString());
    }
    if (!options.includeSchemaPrefix) {
        static const QRegularExpression prefixRe(
            QStringLiteral("\\b(CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:TABLE|VIEW|INDEX|UNIQUE\\s+INDEX)\\s+)(?:\"[^\"]+\"|[A-Za-z0-9_$#]+)\\."),
            QRegularExpression::CaseInsensitiveOption);
        out.replace(prefixRe, QStringLiteral("\\1"));
    }

    QStringList cleanedLines;
    const QStringList lines = out.split(QLatin1Char('\n'));
    for (QString line : lines) {
        static const QRegularExpression multiSpaceRe(QStringLiteral("[ \\t]{2,}"));
        while (line.endsWith(QLatin1Char(' ')) || line.endsWith(QLatin1Char('\t')))
            line.chop(1);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty())
            continue;
        const int leadingSpaces = line.size() - trimmed.size();
        const QString indent = line.left(leadingSpaces);
        QString collapsed = trimmed;
        collapsed.replace(multiSpaceRe, QStringLiteral(" "));
        cleanedLines.append(indent + collapsed);
    }
    return cleanedLines.join(QLatin1Char('\n'));
}

QString oracleViewSourceFallbackSql(const QString& owner, const QString& viewName) {
    QString cleanOwner = owner.trimmed().toUpper();
    QString cleanView = viewName.trimmed().toUpper();
    cleanOwner.replace(QLatin1Char('\''), QStringLiteral("''"));
    cleanView.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("SELECT TEXT FROM ALL_VIEWS WHERE OWNER = '%1' AND VIEW_NAME = '%2'")
        .arg(cleanOwner, cleanView);
}

QString oracleDbmsOutputEnableSql(int bufferBytes) {
    const int clamped = qBound(2000, bufferBytes, 1000000);
    return QStringLiteral("BEGIN DBMS_OUTPUT.ENABLE(%1); END;").arg(clamped);
}

QString oracleDbmsOutputFetchSql(int maxLines) {
    const int capped = qBound(1, maxLines, 2000);
    return QStringLiteral(
               "DECLARE\n"
               "  l_line VARCHAR2(32767);\n"
               "  l_status INTEGER := 0;\n"
               "  l_count INTEGER := 0;\n"
               "  l_buf CLOB;\n"
               "BEGIN\n"
               "  DBMS_LOB.CREATETEMPORARY(l_buf, TRUE);\n"
               "  WHILE l_count < %1 LOOP\n"
               "    DBMS_OUTPUT.GET_LINE(l_line, l_status);\n"
               "    EXIT WHEN l_status <> 0;\n"
               "    IF l_count > 0 THEN DBMS_LOB.WRITEAPPEND(l_buf, 1, CHR(10)); END IF;\n"
               "    IF l_line IS NOT NULL THEN DBMS_LOB.WRITEAPPEND(l_buf, LENGTH(l_line), l_line); END IF;\n"
               "    l_count := l_count + 1;\n"
               "  END LOOP;\n"
               "  ? := l_buf;\n"
               "END;")
        .arg(capped);
}

QString oracleSequencesCatalogSql(const QString& owner, bool fallbackToUserSequences) {
    const QString trimmed = owner.trimmed();
    if (trimmed.isEmpty()) {
        if (!fallbackToUserSequences)
            return {};
        return QStringLiteral(
            "SELECT sequence_name, min_value, max_value, increment_by, last_number, "
            "cache_size, cycle_flag, order_flag "
            "FROM USER_SEQUENCES ORDER BY sequence_name");
    }
    const QString escaped = QString(trimmed).replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT sequence_name, min_value, max_value, increment_by, last_number, "
               "cache_size, cycle_flag, order_flag "
               "FROM ALL_SEQUENCES WHERE UPPER(sequence_owner) = UPPER('%1') ORDER BY sequence_name")
        .arg(escaped);
}

QString oracleSafeSelectColumnExpr(const QString& quotedColumn,
                                   const QString& columnType,
                                   int maxPreviewChars) {
    const QString col = quotedColumn.trimmed();
    if (col.isEmpty())
        return {};
    const int limit = qBound(64, maxPreviewChars, 32767);
    const QString upType = columnType.trimmed().toUpper();
    if (upType.contains(QLatin1String("XMLTYPE"))) {
        return QStringLiteral("SUBSTR(XMLSERIALIZE(CONTENT %1 AS CLOB), 1, %2)").arg(col).arg(limit);
    }
    if (upType.startsWith(QLatin1String("CLOB")) || upType.startsWith(QLatin1String("NCLOB"))) {
        return QStringLiteral("DBMS_LOB.SUBSTR(%1, %2, 1)").arg(col).arg(limit);
    }
    return col;
}

QString oracleObjectGrantsCatalogSql(const QString& owner, const QString& objectName) {
    QString own = owner.trimmed().toUpper();
    QString obj = objectName.trimmed().toUpper();
    if (own.isEmpty() || obj.isEmpty() || own.contains(QChar::Null) || obj.contains(QChar::Null))
        return {};
    own.replace(QLatin1Char('\''), QStringLiteral("''"));
    obj.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT GRANTEE, PRIVILEGE, GRANTABLE, HIERARCHY, TYPE "
        "FROM ALL_TAB_PRIVS "
        "WHERE TABLE_SCHEMA = '%1' AND TABLE_NAME = '%2' "
        "ORDER BY GRANTEE, PRIVILEGE;")
        .arg(own, obj);
}

QString buildOracleObjectGrantDdl(const QString& owner,
                                  const QString& objectName,
                                  const QString& grantee,
                                  const QString& privilege,
                                  bool grantable,
                                  bool includeSchemaPrefix) {
    const QString own = owner.trimmed();
    const QString obj = objectName.trimmed();
    const QString gr = grantee.trimmed();
    const QString priv = privilege.trimmed().toUpper();
    if (own.contains(QChar::Null) || obj.isEmpty() || obj.contains(QChar::Null) ||
        gr.isEmpty() || gr.contains(QChar::Null)) {
        return {};
    }

    static const QSet<QString> kAllowedOraclePrivs{
        QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"),
        QStringLiteral("DELETE"), QStringLiteral("ALTER"), QStringLiteral("INDEX"),
        QStringLiteral("REFERENCES"), QStringLiteral("READ"), QStringLiteral("EXECUTE"),
        QStringLiteral("FLASHBACK"), QStringLiteral("ON COMMIT REFRESH"),
        QStringLiteral("QUERY REWRITE"), QStringLiteral("ALL"),
        QStringLiteral("ALL PRIVILEGES")
    };
    if (!kAllowedOraclePrivs.contains(priv))
        return {};

    auto oraIdent = [](const QString& s) {
        return quoteIdentifier(s, DatabaseKind::Oracle);
    };
    const QString target = (includeSchemaPrefix && !own.isEmpty())
                               ? (oraIdent(own) + QLatin1Char('.') + oraIdent(obj))
                               : oraIdent(obj);
    const QString granteeSql = (gr.compare(QLatin1String("PUBLIC"), Qt::CaseInsensitive) == 0)
                                   ? QStringLiteral("PUBLIC")
                                   : oraIdent(gr);
    QString sql = QStringLiteral("GRANT %1 ON %2 TO %3").arg(priv, target, granteeSql);
    if (grantable)
        sql += QStringLiteral(" WITH GRANT OPTION");
    sql += QLatin1Char(';');
    return sql;
}

OracleDbLinkTableRef parseOracleDbLinkTableRef(const QString& rawIdentifier) {
    OracleDbLinkTableRef res;
    const QString s = rawIdentifier.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return res;

    // Locate @ outside double-quoted identifiers
    bool inQuote = false;
    int atIdx = -1;
    int dotIdx = -1;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('"')) {
            if (i + 1 < s.size() && s.at(i + 1) == QLatin1Char('"')) {
                ++i;
            } else {
                inQuote = !inQuote;
            }
            continue;
        }
        if (inQuote)
            continue;
        if (c == QLatin1Char('@') && atIdx < 0)
            atIdx = i;
        else if (c == QLatin1Char('.') && atIdx < 0)
            dotIdx = i;
    }

    auto unquote = [](const QString& raw) {
        QString t = raw.trimmed();
        if (t.size() >= 2 && t.startsWith(QLatin1Char('"')) && t.endsWith(QLatin1Char('"'))) {
            t = t.mid(1, t.size() - 2);
            t.replace(QStringLiteral("\"\""), QStringLiteral("\""));
        }
        return t;
    };

    const QString objPart = (atIdx >= 0) ? s.left(atIdx).trimmed() : s;
    const QString linkPart = (atIdx >= 0) ? s.mid(atIdx + 1).trimmed() : QString();
    if (objPart.isEmpty())
        return res;
    if (atIdx >= 0 && linkPart.isEmpty())
        return res;

    if (dotIdx >= 0 && dotIdx < objPart.size()) {
        res.schema = unquote(objPart.left(dotIdx));
        res.table = unquote(objPart.mid(dotIdx + 1));
    } else {
        res.table = unquote(objPart);
    }

    if (res.table.isEmpty())
        return res;

    res.dbLink = unquote(linkPart);
    res.hasDbLink = !res.dbLink.isEmpty();
    res.valid = true;
    return res;
}

QString buildOracleFastObjectsCatalogSql(const QString& owner,
                                         const QString& objectType,
                                         bool currentUserOnly) {
    QString type = objectType.trimmed().toUpper();
    static const QRegularExpression kTypeRe(QStringLiteral("^[A-Z0-9_ ]{2,40}$"));
    if (!kTypeRe.match(type).hasMatch())
        return {};
    type.replace(QLatin1Char('\''), QStringLiteral("''"));

    if (currentUserOnly) {
        return QStringLiteral(
                   "SELECT OBJECT_NAME, OBJECT_TYPE, STATUS, CREATED, LAST_DDL_TIME "
                   "FROM USER_OBJECTS "
                   "WHERE OBJECT_TYPE = '%1' "
                   "ORDER BY OBJECT_NAME")
            .arg(type);
    }

    QString own = owner.trimmed();
    if (own.isEmpty() || own.contains(QChar::Null))
        return {};
    own.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT OBJECT_NAME, OBJECT_TYPE, STATUS, CREATED, LAST_DDL_TIME "
               "FROM ALL_OBJECTS "
               "WHERE OWNER = '%1' AND OBJECT_TYPE = '%2' "
               "ORDER BY OBJECT_NAME")
        .arg(own, type);
}

QStringList splitOracleScriptPreservingSlashBlocks(const QString& scriptSql) {
    QStringList out;
    if (scriptSql.trimmed().isEmpty())
        return out;

    // Share the editor's Oracle lexer and block boundaries. EOF is a
    // valid end of input for END; even without a SQL*Plus slash line.
    const auto utf8 = scriptSql.toUtf8();
    const std::string_view source(utf8.constData(), std::size_t(utf8.size()));
    const sql::ScriptLimits limits{source.size(), maxSqlFileStatements};
    for (const auto &span : sql::splitStatements(source, sql::Dialect::Oracle, limits)) {
        const auto text = sql::statementSource(source, span, sql::Dialect::Oracle);
        out.append(QString::fromUtf8(text.data(), int(text.size())).trimmed());
    }

    return out;
}

QString buildOracleCreateSequenceDdl(const QString& schema,
                                     const QString& sequenceName,
                                     qint64 minValue,
                                     qint64 incrementBy,
                                     qint64 startWith,
                                     qint64 cacheSize,
                                     bool cycle) {
    const QString seq = sequenceName.trimmed();
    if (seq.isEmpty())
        return {};
    const QString s = schema.trimmed();
    const QString target = s.isEmpty()
                               ? quoteIdentifier(seq, DatabaseKind::Oracle)
                               : (quoteIdentifier(s, DatabaseKind::Oracle) + QLatin1Char('.') +
                                  quoteIdentifier(seq, DatabaseKind::Oracle));
    const QString cacheClause = (cacheSize > 1)
                                    ? QStringLiteral("CACHE %1").arg(cacheSize)
                                    : QStringLiteral("NOCACHE");
    return QStringLiteral(
               "CREATE SEQUENCE %1 MINVALUE %2 INCREMENT BY %3 START WITH %4 %5 %6;")
        .arg(target)
        .arg(minValue)
        .arg(incrementBy == 0 ? 1 : incrementBy)
        .arg(startWith)
        .arg(cacheClause, cycle ? QStringLiteral("CYCLE") : QStringLiteral("NOCYCLE"));
}

bool isOracleSystemSchemaName(const QString& schemaName) {
    static const QSet<QString> kSystemSchemas = {
        QStringLiteral("SYS"), QStringLiteral("SYSTEM"), QStringLiteral("CTXSYS"),
        QStringLiteral("MDSYS"), QStringLiteral("XDB"), QStringLiteral("WMSYS"),
        QStringLiteral("ORDDATA"), QStringLiteral("ORDSYS"), QStringLiteral("OUTLN"),
        QStringLiteral("DBSNMP"), QStringLiteral("APPQOSSYS"), QStringLiteral("AUDSYS"),
        QStringLiteral("OJVMSYS"), QStringLiteral("GSMADMIN_INTERNAL"), QStringLiteral("LBACSYS"),
        QStringLiteral("OLAPSYS"), QStringLiteral("APEX_PUBLIC_USER"), QStringLiteral("FLOWS_FILES")
    };
    return kSystemSchemas.contains(schemaName.trimmed().toUpper());
}

QString buildOracleSchemasCatalogSql(bool includeSystemSchemas) {
    if (includeSystemSchemas) {
        return QStringLiteral("SELECT USERNAME FROM ALL_USERS ORDER BY USERNAME");
    }
    return QStringLiteral(
        "SELECT USERNAME FROM ALL_USERS "
        "WHERE USERNAME NOT IN ('SYS', 'SYSTEM', 'CTXSYS', 'MDSYS', 'XDB', 'WMSYS', "
        "'ORDDATA', 'ORDSYS', 'OUTLN', 'DBSNMP', 'APPQOSSYS', 'AUDSYS', 'OJVMSYS') "
        "ORDER BY USERNAME");
}

QVector<QStringList> splitOracleWideTableColumnsForSafeFetch(const QStringList& allColumns,
                                                             int maxColumnsPerBatch) {
    QVector<QStringList> batches;
    if (allColumns.isEmpty())
        return batches;
    const int batchSize = qBound(1, maxColumnsPerBatch, 1000);
    for (int i = 0; i < allColumns.size(); i += batchSize) {
        batches.append(allColumns.mid(i, batchSize));
    }
    return batches;
}

QString wrapOracleProcedureCallWithSavepoint(const QString& callPlSql,
                                             const QString& savepointName) {
    const QString call = callPlSql.trimmed();
    if (call.isEmpty())
        return {};
    static const QRegularExpression safeSpRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$#]*$"));
    const QString sp = safeSpRe.match(savepointName.trimmed()).hasMatch()
        ? savepointName.trimmed()
        : QStringLiteral("quesail_sp_call");
    return quesail::trText(QStringLiteral(
        "SAVEPOINT %1;\n"
        "%2\n"
        "-- 如需回滚本次过程调用，可执行: ROLLBACK TO SAVEPOINT %1;"))
        .arg(sp, call);
}

bool isOraclePackageBodyEditable(const QString& ownerSchema,
                                 const QString& sourceText,
                                 bool isReadOnlyConnection) {
    if (isReadOnlyConnection || isOracleSystemSchemaName(ownerSchema))
        return false;
    const QString trimmed = sourceText.trimmed();
    if (trimmed.isEmpty())
        return true;
    static const QRegularExpression wrappedRe(
        QStringLiteral("\\bPACKAGE(?:\\s+BODY)?\\s+\\S+\\s+WRAPPED\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return !wrappedRe.match(trimmed.left(512)).hasMatch();
}

QString buildOracleUniqueConstraintDdl(const QString& schema,
                                     const QString& tableName,
                                     const QString& constraintName,
                                     const QStringList& columns,
                                     bool dropExisting) {
    if (tableName.trimmed().isEmpty() || constraintName.trimmed().isEmpty() || columns.isEmpty())
        return {};
    auto qId = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    const QString qualifiedTbl = schema.trimmed().isEmpty()
        ? qId(tableName)
        : (qId(schema) + QLatin1Char('.') + qId(tableName));
    QStringList qCols;
    for (const QString& c : columns) {
        if (!c.trimmed().isEmpty())
            qCols << qId(c);
    }
    if (qCols.isEmpty())
        return {};
    QStringList stmts;
    if (dropExisting) {
        stmts << QStringLiteral("ALTER TABLE %1 DROP CONSTRAINT %2;")
                     .arg(qualifiedTbl, qId(constraintName));
    }
    stmts << QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 UNIQUE (%3);")
                 .arg(qualifiedTbl, qId(constraintName), qCols.join(QStringLiteral(", ")));
    return stmts.join(QLatin1Char('\n'));
}

bool isOracle23cNativeJsonType(const QString& typeName) {
    const QString t = typeName.trimmed().toUpper();
    return t == QLatin1String("JSON") || t == QLatin1String("SYS.JSON");
}

QString buildOracleJsonColumnDdl(const QString& columnName,
                                 int oracleMajorVersion,
                                 bool strictCheckConstraint) {
    QString col = columnName.trimmed();
    if (col.isEmpty() || col.contains(QChar::Null))
        return {};
    col.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    const QString qCol = QLatin1Char('"') + col + QLatin1Char('"');
    if (oracleMajorVersion >= 21)
        return QStringLiteral("%1 JSON").arg(qCol);
    if (strictCheckConstraint)
        return QStringLiteral("%1 CLOB CHECK (%1 IS JSON FORMAT JSON STRICT)").arg(qCol);
    return QStringLiteral("%1 CLOB CHECK (%1 IS JSON)").arg(qCol);
}

QString formatOracleRaw16Global(const QByteArray& raw16Bytes,
                                bool asUuidHyphenated,
                                bool uppercase) {
    QString hex = QString::fromLatin1(uppercase ? raw16Bytes.toHex().toUpper() : raw16Bytes.toHex().toLower());
    if (!asUuidHyphenated || raw16Bytes.size() != 16)
        return hex;
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(hex.mid(0, 8), hex.mid(8, 4), hex.mid(12, 4), hex.mid(16, 4), hex.mid(20, 12));
}

QString buildOracleSafeSpatialColumnExpr(const QString& columnName, const QString& typeName) {
    QString col = columnName.trimmed();
    if (col.isEmpty() || col.contains(QChar::Null))
        return {};
    col.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    const QString qCol = QLatin1Char('"') + col + QLatin1Char('"');
    const QString t = typeName.trimmed().toUpper();
    if (t.contains(QLatin1String("ST_GEOMETRY")))
        return QStringLiteral("SDE.ST_ASTEXT(%1) AS %1").arg(qCol);
    if (t.contains(QLatin1String("SDO_GEOMETRY")))
        return QStringLiteral("SDO_UTIL.TO_WKTGEOMETRY(%1) AS %1").arg(qCol);
    return qCol;
}

QString formatOracleDateTimeCopyLiteral(const QString& isoDateTime,
                                        bool includeFractionalSeconds) {
    QString s = isoDateTime.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return QStringLiteral("NULL");
    if (s.size() >= 19 && s.at(10) == QLatin1Char('T'))
        s[10] = QLatin1Char(' ');
    if (s.endsWith(QLatin1Char('Z'), Qt::CaseInsensitive) && s.size() > 11)
        s.chop(1);
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (includeFractionalSeconds)
        return QStringLiteral("TO_TIMESTAMP('%1', 'YYYY-MM-DD HH24:MI:SS.FF6')").arg(s);
    return QStringLiteral("TO_DATE('%1', 'YYYY-MM-DD HH24:MI:SS')").arg(s.left(19));
}

QString buildOracleAnalyzeObjectSql(const QString& owner,
                                    const QString& objectName,
                                    bool isIndex,
                                    bool useDbmsStats,
                                    int estimatePercent) {
    QString own = owner.trimmed().toUpper();
    QString obj = objectName.trimmed();
    if (obj.isEmpty() || own.contains(QChar::Null) || obj.contains(QChar::Null))
        return {};
    auto qDouble = [](QString id) {
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(id);
    };
    auto escSql = [](QString s) {
        s.replace(QLatin1Char('\''), QStringLiteral("''"));
        return s;
    };
    if (useDbmsStats) {
        const QString proc = isIndex ? QStringLiteral("GATHER_INDEX_STATS")
                                     : QStringLiteral("GATHER_TABLE_STATS");
        const QString indCol = isIndex ? QStringLiteral("indname") : QStringLiteral("tabname");
        QString extra;
        if (estimatePercent > 0 && estimatePercent <= 100)
            extra = QStringLiteral(", estimate_percent => %1").arg(estimatePercent);
        else
            extra = QStringLiteral(", estimate_percent => DBMS_STATS.AUTO_SAMPLE_SIZE");
        return QStringLiteral("BEGIN DBMS_STATS.%1(ownname => '%2', %3 => '%4'%5); END;")
            .arg(proc, escSql(own), indCol, escSql(obj.toUpper()), extra);
    }
    const QString qualified = own.isEmpty() ? qDouble(obj)
                                            : QStringLiteral("%1.%2").arg(qDouble(own), qDouble(obj));
    return QStringLiteral("ANALYZE %1 %2 COMPUTE STATISTICS;")
        .arg(isIndex ? QStringLiteral("INDEX") : QStringLiteral("TABLE"), qualified);
}

QString buildOracleTriggersMetadataSql(const QString& owner, const QString& tableName) {
    QString own = owner.trimmed().toUpper();
    if (own.isEmpty() || own.contains(QChar::Null))
        return {};
    own.replace(QLatin1Char('\''), QStringLiteral("''"));
    QString tblFilter;
    if (!tableName.trimmed().isEmpty()) {
        QString tbl = tableName.trimmed().toUpper();
        tbl.replace(QLatin1Char('\''), QStringLiteral("''"));
        tblFilter = QStringLiteral(" AND TABLE_NAME = '%1'").arg(tbl);
    }
    return QStringLiteral(
        "SELECT OWNER, TRIGGER_NAME, TABLE_OWNER, TABLE_NAME, TRIGGER_TYPE, TRIGGERING_EVENT, "
        "STATUS, DESCRIPTION, WHEN_CLAUSE, TRIGGER_BODY "
        "FROM ALL_TRIGGERS "
        "WHERE OWNER = '%1'%2 "
        "ORDER BY TRIGGER_NAME;")
        .arg(own, tblFilter);
}

QString formatOracleTriggerCreateDdl(const QString& owner,
                                     const QString& triggerName,
                                     const QString& description,
                                     const QString& whenClause,
                                     const QString& triggerBody) {
    QString desc = description.trimmed();
    QString body = triggerBody.trimmed();
    if (desc.isEmpty()) {
        QString tName = triggerName.trimmed();
        tName.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        desc = owner.trimmed().isEmpty()
            ? QStringLiteral("\"%1\"").arg(tName)
            : QStringLiteral("\"%1\".\"%2\"").arg(owner.trimmed().toUpper(), tName);
    }
    if (desc.isEmpty() && body.isEmpty())
        return {};
    QString ddl = QStringLiteral("CREATE OR REPLACE TRIGGER ") + desc + QLatin1Char('\n');
    const QString wc = whenClause.trimmed();
    if (!wc.isEmpty())
        ddl += QStringLiteral("WHEN (%1)\n").arg(wc);
    ddl += body;
    return ddl;
}

QString buildOracleObjectTypeResolveSql(const QString& owner, const QString& objectName) {
    QString own = owner.trimmed().toUpper();
    QString obj = objectName.trimmed().toUpper();
    if (obj.isEmpty() || own.contains(QChar::Null) || obj.contains(QChar::Null))
        return {};
    own.replace(QLatin1Char('\''), QStringLiteral("''"));
    obj.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (own.isEmpty()) {
        return QStringLiteral(
            "SELECT OBJECT_TYPE FROM USER_OBJECTS WHERE UPPER(OBJECT_NAME) = '%1' "
            "AND OBJECT_TYPE IN ('TABLE', 'VIEW', 'MATERIALIZED VIEW', 'SYNONYM');")
            .arg(obj);
    }
    return QStringLiteral(
        "SELECT OBJECT_TYPE FROM ALL_OBJECTS WHERE UPPER(OWNER) = '%1' AND UPPER(OBJECT_NAME) = '%2' "
        "AND OBJECT_TYPE IN ('TABLE', 'VIEW', 'MATERIALIZED VIEW', 'SYNONYM');")
        .arg(own, obj);
}

QString resolveOracleDdlObjectType(const QString& reportedObjectType) {
    const QString u = reportedObjectType.trimmed().toUpper();
    if (u == QLatin1String("VIEW"))
        return QStringLiteral("VIEW");
    if (u == QLatin1String("MATERIALIZED VIEW") || u == QLatin1String("MATERIALIZED_VIEW"))
        return QStringLiteral("MATERIALIZED_VIEW");
    if (u == QLatin1String("SYNONYM"))
        return QStringLiteral("SYNONYM");
    return QStringLiteral("TABLE");
}

QString formatOracleTemporalExportLiteral(const QString& typeName,
                                          const QString& rawValue,
                                          bool forSqlInsert) {
    QString s = rawValue.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    if (s.size() >= 19 && s.at(10) == QLatin1Char('T'))
        s[10] = QLatin1Char(' ');
    if (s.endsWith(QLatin1Char('Z'), Qt::CaseInsensitive) && s.size() > 11)
        s.chop(1);
    const QString upperType = typeName.trimmed().toUpper();
    if (!forSqlInsert)
        return s;
    QString escaped = s;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (upperType.contains(QLatin1String("WITH TIME ZONE")) ||
        upperType.contains(QLatin1String("WITH LOCAL TIME ZONE"))) {
        if (s.contains(QLatin1Char('+')) || s.lastIndexOf(QLatin1Char('-')) > 10)
            return QStringLiteral("TO_TIMESTAMP_TZ('%1', 'YYYY-MM-DD HH24:MI:SS.FF6 TZH:TZM')").arg(escaped);
        return QStringLiteral("TO_TIMESTAMP('%1', 'YYYY-MM-DD HH24:MI:SS.FF6')").arg(escaped);
    }
    if (upperType.contains(QLatin1String("TIMESTAMP")) || s.contains(QLatin1Char('.')))
        return QStringLiteral("TO_TIMESTAMP('%1', 'YYYY-MM-DD HH24:MI:SS.FF6')").arg(escaped);
    return QStringLiteral("TO_DATE('%1', 'YYYY-MM-DD HH24:MI:SS')").arg(escaped.left(19));
}

QString diagnoseOracleCharsetOrEmptyCatalog(const QString& errorOrCharset) {
    const QString u = errorOrCharset.trimmed().toUpper();
    if (u.contains(QLatin1String("ZHS16GBK")) ||
        u.contains(QLatin1String("ZHT16")) ||
        u.contains(QLatin1String("CHARSET")) ||
        u.contains(QLatin1String("ORAI18N")) ||
        u.contains(QLatin1String("CHARACTER SET"))) {
        return QStringLiteral("检测到 Oracle 扩展字符集（如 ZHS16GBK）：请在驱动配置中添加 orai18n 字符集扩展包或设置匹配的服务端 NLS_LANG。");
    }
    return {};
}
}
