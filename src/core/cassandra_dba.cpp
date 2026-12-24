// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cassandra_dba.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_design.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void fail(const QString &msg) {
    throw std::runtime_error(msg.toStdString());
}

QString requireIdent(const QString &raw, const QString &label) {
    const QString name = raw.trimmed();
    if (name.isEmpty() || name.size() > 128 || name.contains(QChar(0)) ||
        name.contains(QLatin1Char('\r')) || name.contains(QLatin1Char('\n')))
        fail(quesail::trText(QStringLiteral("%1 不能为空或包含非法字符。")).arg(label));
    return quoteIdentifier(name, DatabaseKind::Cassandra);
}

QString requireTypeExpr(const QString &raw) {
    const QString type = raw.trimmed();
    if (type.isEmpty() || type.size() > 512 || type.contains(QChar(0)) ||
        type.contains(QLatin1Char(';')) || type.contains(QLatin1Char('\r')) ||
        type.contains(QLatin1Char('\n')))
        fail(QStringLiteral("请输入有效的 CQL 字段类型表达式。"));
    static const QRegularExpression safeType(QStringLiteral(R"(^[A-Za-z0-9_<>,\s".]+$)"));
    if (!safeType.match(type).hasMatch())
        fail(QStringLiteral("CQL 字段类型包含不支持的字符。"));
    return type;
}

QString formatCqlLiteral(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        fail(QStringLiteral("主键条件值不能为空。"));
    const QString s = v.toString().trimmed();
    if (s.isEmpty() || s.contains(QChar(0)))
        fail(QStringLiteral("主键条件值无效。"));
    static const QRegularExpression numRe(QStringLiteral(R"(^[+-]?\d+(?:\.\d+)?$)"));
    static const QRegularExpression uuidRe(QStringLiteral(R"(^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$)"));
    static const QRegularExpression boolRe(QStringLiteral(R"(^(?:true|false)$)"), QRegularExpression::CaseInsensitiveOption);
    if (numRe.match(s).hasMatch() || uuidRe.match(s).hasMatch() || boolRe.match(s).hasMatch())
        return s;
    QString quoted = s;
    if (quoted.startsWith(QLatin1Char('\'')) && quoted.endsWith(QLatin1Char('\'')) && quoted.size() >= 2)
        quoted = quoted.mid(1, quoted.size() - 2).replace(QStringLiteral("''"), QStringLiteral("'"));
    return QLatin1Char('\'') + quoted.replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\'');
}

QueryLimits dbaLimits(int maxRows = 500) {
    QueryLimits lim;
    lim.maxRows = maxRows;
    lim.maxBytes = 8 * 1024 * 1024;
    lim.maxCellBytes = 65536;
    return lim;
}

QVector<QJsonObject> readJsonRows(Database &db, const QString &sql, int maxRows,
                                  const Cancellation &cancel, QString *errOut = nullptr) {
    QVector<QJsonObject> out;
    if (cancel && cancel->load())
        return out;
    const auto res = db.execute(sql, dbaLimits(maxRows), cancel);
    if (res.cancelled || (cancel && cancel->load()))
        return out;
    if (!res.error.isEmpty()) {
        if (errOut) *errOut = res.error;
        return out;
    }
    for (const auto &row : res.rows)
        out.append(QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object());
    return out;
}

int exportOrderRank(const QString &type) {
    const QString t = type.trimmed().toLower();
    if (t == QLatin1String("keyspace")) return 0;
    if (t == QLatin1String("type")) return 1;
    if (t == QLatin1String("table")) return 2;
    if (t == QLatin1String("index")) return 3;
    if (t == QLatin1String("materialized_view") || t == QLatin1String("view")) return 4;
    if (t == QLatin1String("function")) return 5;
    if (t == QLatin1String("aggregate")) return 6;
    if (t == QLatin1String("trigger")) return 7;
    return 8;
}

QString formatWriteTimeUtc(const QString &usText) {
    bool ok = false;
    const qint64 us = usText.toLongLong(&ok);
    if (!ok || us <= 0)
        return {};
    const qint64 ms = us / 1000;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC);
#else
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(ms, Qt::UTC);
#endif
    return dt.isValid() ? dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz UTC")) : QString{};
}

} // namespace

QString buildCassandraCreateRoleSql(const QString &role, bool canLogin, bool isSuperuser) {
    const QString r = requireIdent(role, QStringLiteral("角色名"));
    return quesail::trText(QStringLiteral("/* 请在执行前按需补充 WITH PASSWORD = '<PASSWORD>' */\n"
                                          "CREATE ROLE %1 WITH LOGIN = %2 AND SUPERUSER = %3;"))
        .arg(r, canLogin ? QStringLiteral("true") : QStringLiteral("false"),
             isSuperuser ? QStringLiteral("true") : QStringLiteral("false"));
}

QString buildCassandraDropRoleSql(const QString &role) {
    return QStringLiteral("DROP ROLE IF EXISTS %1;").arg(requireIdent(role, QStringLiteral("角色名")));
}

QString buildCassandraGrantRevokeSql(bool grant, const QString &permission,
                                     const QString &scope, const QString &keyspace,
                                     const QString &table, const QString &role) {
    const QString perm = permission.trimmed().toUpper();
    static const QStringList validPerms{
        QStringLiteral("ALL PERMISSIONS"),
        QStringLiteral("SELECT"),
        QStringLiteral("MODIFY"),
        QStringLiteral("CREATE"),
        QStringLiteral("ALTER"),
        QStringLiteral("DROP"),
        QStringLiteral("AUTHORIZE"),
        QStringLiteral("DESCRIBE"),
        QStringLiteral("EXECUTE"),
    };
    if (!validPerms.contains(perm))
        fail(QStringLiteral("不支持的 Cassandra 权限类型。"));
    const QString verb = grant ? QStringLiteral("GRANT") : QStringLiteral("REVOKE");
    const QString prep = grant ? QStringLiteral("TO") : QStringLiteral("FROM");
    const QString roleIdent = requireIdent(role, QStringLiteral("角色名"));
    const QString normScope = scope.trimmed().toLower();
    QString resource;
    if (normScope == QLatin1String("all_keyspaces")) {
        resource = QStringLiteral("ALL KEYSPACES");
    } else if (normScope == QLatin1String("keyspace")) {
        resource = QStringLiteral("KEYSPACE %1").arg(requireIdent(keyspace, QStringLiteral("键空间")));
    } else if (normScope == QLatin1String("table")) {
        resource = QStringLiteral("TABLE %1.%2")
                       .arg(requireIdent(keyspace, QStringLiteral("键空间")),
                            requireIdent(table, QStringLiteral("表名")));
    } else {
        fail(QStringLiteral("不支持的权限作用域。"));
    }
    return QStringLiteral("%1 %2 ON %3 %4 %5;").arg(verb, perm, resource, prep, roleIdent);
}

QString buildCassandraCreateTypeSql(const QString &keyspace, const QString &typeName,
                                    const QVector<CassandraUdtField> &fields) {
    if (fields.isEmpty() || fields.size() > 128)
        fail(QStringLiteral("UDT 至少需要 1 个字段，且不超过 128 个。"));
    QStringList defs;
    QSet<QString> seen;
    for (const auto &f : fields) {
        const QString fname = requireIdent(f.name, QStringLiteral("字段名"));
        const QString key = f.name.trimmed().toLower();
        if (seen.contains(key))
            fail(quesail::trText(QStringLiteral("UDT 字段名重复：%1")).arg(f.name.trimmed()));
        seen.insert(key);
        defs << QStringLiteral("    %1 %2").arg(fname, requireTypeExpr(f.type));
    }
    return QStringLiteral("CREATE TYPE IF NOT EXISTS %1.%2 (\n%3\n);")
        .arg(requireIdent(keyspace, QStringLiteral("键空间")),
             requireIdent(typeName, QStringLiteral("类型名")),
             defs.join(QStringLiteral(",\n")));
}

QString buildCassandraAlterTypeAddFieldSql(const QString &keyspace, const QString &typeName,
                                           const QString &fieldName, const QString &fieldType) {
    return QStringLiteral("ALTER TYPE %1.%2 ADD %3 %4;")
        .arg(requireIdent(keyspace, QStringLiteral("键空间")),
             requireIdent(typeName, QStringLiteral("类型名")),
             requireIdent(fieldName, QStringLiteral("字段名")),
             requireTypeExpr(fieldType));
}

QString buildCassandraAlterTypeRenameFieldSql(const QString &keyspace, const QString &typeName,
                                              const QString &oldField, const QString &newField) {
    return QStringLiteral("ALTER TYPE %1.%2 RENAME %3 TO %4;")
        .arg(requireIdent(keyspace, QStringLiteral("键空间")),
             requireIdent(typeName, QStringLiteral("类型名")),
             requireIdent(oldField, QStringLiteral("原字段名")),
             requireIdent(newField, QStringLiteral("新字段名")));
}

QString buildCassandraDropTypeSql(const QString &keyspace, const QString &typeName) {
    return QStringLiteral("DROP TYPE IF EXISTS %1.%2;")
        .arg(requireIdent(keyspace, QStringLiteral("键空间")),
             requireIdent(typeName, QStringLiteral("类型名")));
}

QString buildCassandraDropObjectSql(const QString &kind, const QString &keyspace,
                                    const QString &name, const QString &tableName,
                                    const QStringList &argTypes) {
    const QString ks = requireIdent(keyspace, QStringLiteral("键空间"));
    const QString obj = requireIdent(name, QStringLiteral("对象名"));
    if (kind == QLatin1String("type"))
        return QStringLiteral("DROP TYPE IF EXISTS %1.%2;").arg(ks, obj);
    if (kind == QLatin1String("function")) {
        return argTypes.isEmpty()
                   ? QStringLiteral("DROP FUNCTION IF EXISTS %1.%2;").arg(ks, obj)
                   : QStringLiteral("DROP FUNCTION IF EXISTS %1.%2(%3);").arg(ks, obj, argTypes.join(QStringLiteral(", ")));
    }
    if (kind == QLatin1String("aggregate")) {
        return argTypes.isEmpty()
                   ? QStringLiteral("DROP AGGREGATE IF EXISTS %1.%2;").arg(ks, obj)
                   : QStringLiteral("DROP AGGREGATE IF EXISTS %1.%2(%3);").arg(ks, obj, argTypes.join(QStringLiteral(", ")));
    }
    if (kind == QLatin1String("trigger")) {
        return QStringLiteral("DROP TRIGGER IF EXISTS %1 ON %2.%3;")
            .arg(obj, ks, requireIdent(tableName, QStringLiteral("表名")));
    }
    fail(QStringLiteral("不支持生成 DROP 语句的对象类型。"));
}

QString buildCassandraCellMetadataSql(const QString &keyspace, const QString &table,
                                      const QStringList &pkColumns, const QVector<QVariant> &pkValues,
                                      const QStringList &targetColumns) {
    if (pkColumns.isEmpty() || pkColumns.size() != pkValues.size())
        fail(QStringLiteral("主键列名与主键值数量必须一致且非空。"));
    if (targetColumns.isEmpty() || targetColumns.size() > 64)
        fail(QStringLiteral("请指定 1 至 64 个待检视列。"));
    QStringList exprs;
    for (const QString &col : targetColumns) {
        const QString q = requireIdent(col, QStringLiteral("列名"));
        exprs << QStringLiteral("TTL(%1)").arg(q) << QStringLiteral("WRITETIME(%1)").arg(q);
    }
    QStringList preds;
    for (int i = 0; i < pkColumns.size(); ++i)
        preds << QStringLiteral("%1 = %2").arg(requireIdent(pkColumns[i], QStringLiteral("主键列")),
                                               formatCqlLiteral(pkValues[i]));
    return QStringLiteral("SELECT %1 FROM %2.%3 WHERE %4 LIMIT 1;")
        .arg(exprs.join(QStringLiteral(", ")),
             requireIdent(keyspace, QStringLiteral("键空间")),
             requireIdent(table, QStringLiteral("表名")),
             preds.join(QStringLiteral(" AND ")));
}

QVector<QPair<QString, QString>> orderCqlExportEntries(const QVector<QPair<QString, QString>> &typeAndSql) {
    QVector<QPair<QString, QString>> ordered = typeAndSql;
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) {
        return exportOrderRank(a.first) < exportOrderRank(b.first);
    });
    return ordered;
}

CassandraTopologyReport readCassandraTopology(Database &db, const Cancellation &cancel) {
    CassandraTopologyReport report;
    QString err;
    const auto localRows = readJsonRows(
        db,
        QStringLiteral("SELECT JSON cluster_name,data_center,rack,release_version,schema_version,rpc_address,listen_address,tokens FROM system.local"),
        2, cancel, &err);
    if (cancel && cancel->load()) { report.cancelled = true; return report; }
    if (!err.isEmpty())
        report.warnings << quesail::trText(QStringLiteral("读取 system.local 失败：%1")).arg(err);
    QSet<QString> schemaVersions;
    for (const auto &obj : localRows) {
        report.clusterName = obj.value(QStringLiteral("cluster_name")).toString();
        CassandraNodeTopologyEntry entry;
        entry.address = obj.value(QStringLiteral("rpc_address")).toString();
        if (entry.address.isEmpty())
            entry.address = obj.value(QStringLiteral("listen_address")).toString();
        entry.dataCenter = obj.value(QStringLiteral("data_center")).toString();
        entry.rack = obj.value(QStringLiteral("rack")).toString();
        entry.releaseVersion = obj.value(QStringLiteral("release_version")).toString();
        entry.schemaVersion = obj.value(QStringLiteral("schema_version")).toString();
        entry.role = QStringLiteral("local");
        const QJsonArray tokens = obj.value(QStringLiteral("tokens")).toArray();
        entry.tokenCount = int(tokens.size());
        if (!tokens.isEmpty())
            entry.sampleToken = tokens.first().toString();
        if (!entry.schemaVersion.isEmpty())
            schemaVersions.insert(entry.schemaVersion);
        report.nodes.append(std::move(entry));
    }

    err.clear();
    auto peerRows = readJsonRows(
        db,
        QStringLiteral("SELECT JSON peer,native_address,data_center,rack,release_version,schema_version,tokens FROM system.peers_v2"),
        200, cancel, &err);
    if (cancel && cancel->load()) { report.cancelled = true; return report; }
    if (!err.isEmpty()) {
        err.clear();
        peerRows = readJsonRows(
            db,
            QStringLiteral("SELECT JSON peer,rpc_address,data_center,rack,release_version,schema_version,tokens FROM system.peers"),
            200, cancel, &err);
        if (!err.isEmpty())
            report.warnings << quesail::trText(QStringLiteral("读取节点列表失败：%1")).arg(err);
    }
    for (const auto &obj : peerRows) {
        CassandraNodeTopologyEntry entry;
        entry.address = obj.value(QStringLiteral("native_address")).toString();
        if (entry.address.isEmpty())
            entry.address = obj.value(QStringLiteral("rpc_address")).toString();
        if (entry.address.isEmpty())
            entry.address = obj.value(QStringLiteral("peer")).toString();
        entry.dataCenter = obj.value(QStringLiteral("data_center")).toString();
        entry.rack = obj.value(QStringLiteral("rack")).toString();
        entry.releaseVersion = obj.value(QStringLiteral("release_version")).toString();
        entry.schemaVersion = obj.value(QStringLiteral("schema_version")).toString();
        entry.role = QStringLiteral("peer");
        const QJsonArray tokens = obj.value(QStringLiteral("tokens")).toArray();
        entry.tokenCount = int(tokens.size());
        if (!tokens.isEmpty())
            entry.sampleToken = tokens.first().toString();
        if (!entry.schemaVersion.isEmpty())
            schemaVersions.insert(entry.schemaVersion);
        report.nodes.append(std::move(entry));
    }
    report.distinctSchemaVersions = int(schemaVersions.size());
    report.schemaConsistent = report.distinctSchemaVersions <= 1;
    if (!report.schemaConsistent)
        report.warnings << quesail::trText(QStringLiteral("检测到 %1 个不同的 Schema 版本，节点间存在分歧或正在同步。"))
                               .arg(report.distinctSchemaVersions);
    return report;
}

CassandraDiagnosticsReport readCassandraDiagnostics(Database &db, const Cancellation &cancel) {
    CassandraDiagnosticsReport report;
    QString err;

    const auto diskRows = readJsonRows(
        db,
        QStringLiteral("SELECT JSON keyspace_name,table_name,mebibytes FROM system_views.disk_usage"),
        500, cancel, &err);
    if (cancel && cancel->load()) { report.cancelled = true; return report; }
    if (!err.isEmpty()) {
        report.warnings << quesail::trText(QStringLiteral("system_views.disk_usage 不可用：%1")).arg(err);
    } else {
        for (const auto &obj : diskRows) {
            report.diskUsage.append({
                obj.value(QStringLiteral("keyspace_name")).toString(),
                obj.value(QStringLiteral("table_name")).toString(),
                obj.value(QStringLiteral("mebibytes")).toVariant().toString(),
            });
        }
        std::sort(report.diskUsage.begin(), report.diskUsage.end(), [](const auto &a, const auto &b) {
            return a.mebibytes.toDouble() > b.mebibytes.toDouble();
        });
    }

    err.clear();
    const auto tasks = readJsonRows(
        db,
        QStringLiteral("SELECT JSON task_id,keyspace_name,table_name,kind,progress,total,unit FROM system_views.sstable_tasks"),
        200, cancel, &err);
    if (cancel && cancel->load()) { report.cancelled = true; return report; }
    if (err.isEmpty()) {
        for (const auto &obj : tasks) {
            report.sstableTasks.append({
                obj.value(QStringLiteral("task_id")).toString(),
                obj.value(QStringLiteral("keyspace_name")).toString(),
                obj.value(QStringLiteral("table_name")).toString(),
                obj.value(QStringLiteral("kind")).toString(),
                obj.value(QStringLiteral("progress")).toVariant().toString(),
                obj.value(QStringLiteral("total")).toVariant().toString(),
                obj.value(QStringLiteral("unit")).toString(),
            });
        }
    }

    err.clear();
    const auto pools = readJsonRows(
        db,
        QStringLiteral("SELECT JSON name,active_tasks,pending_tasks,blocked_tasks,completed_tasks FROM system_views.thread_pools"),
        200, cancel, &err);
    if (cancel && cancel->load()) { report.cancelled = true; return report; }
    if (err.isEmpty()) {
        for (const auto &obj : pools) {
            report.threadPools.append({
                obj.value(QStringLiteral("name")).toString(),
                obj.value(QStringLiteral("active_tasks")).toVariant().toLongLong(),
                obj.value(QStringLiteral("pending_tasks")).toVariant().toLongLong(),
                obj.value(QStringLiteral("blocked_tasks")).toVariant().toLongLong(),
                obj.value(QStringLiteral("completed_tasks")).toVariant().toLongLong(),
            });
        }
    }

    err.clear();
    const auto clients = readJsonRows(
        db,
        QStringLiteral("SELECT JSON address FROM system_views.clients"),
        1000, cancel, &err);
    if (err.isEmpty())
        report.clientCount = int(clients.size());

    err.clear();
    const auto readLat = readJsonRows(
        db,
        QStringLiteral("SELECT JSON p99th_ms FROM system_views.coordinator_read_latency"),
        5, cancel, &err);
    if (err.isEmpty() && !readLat.isEmpty())
        report.readLatencyP99Ms = readLat.front().value(QStringLiteral("p99th_ms")).toDouble();

    err.clear();
    const auto writeLat = readJsonRows(
        db,
        QStringLiteral("SELECT JSON p99th_ms FROM system_views.coordinator_write_latency"),
        5, cancel, &err);
    if (err.isEmpty() && !writeLat.isEmpty())
        report.writeLatencyP99Ms = writeLat.front().value(QStringLiteral("p99th_ms")).toDouble();

    err.clear();
    const auto tombs = readJsonRows(
        db,
        QStringLiteral("SELECT JSON count,max FROM system_views.tombstones_per_read"),
        5, cancel, &err);
    if (err.isEmpty() && !tombs.isEmpty()) {
        report.tombstoneCount = tombs.front().value(QStringLiteral("count")).toVariant().toLongLong();
        report.tombstoneMax = tombs.front().value(QStringLiteral("max")).toVariant().toLongLong();
    }
    return report;
}

void readCassandraRolesAndPermissions(Database &db, const Cancellation &cancel,
                                      QVector<CassandraRoleEntry> &roles,
                                      QVector<CassandraPermissionEntry> &permissions,
                                      QStringList &warnings) {
    roles.clear();
    permissions.clear();
    const auto roleRes = db.execute(QStringLiteral("LIST ROLES"), dbaLimits(500), cancel);
    if (roleRes.cancelled || (cancel && cancel->load()))
        return;
    if (!roleRes.error.isEmpty()) {
        warnings << quesail::trText(QStringLiteral("读取角色失败：%1")).arg(roleRes.error);
    } else {
        const int iRole = roleRes.columns.indexOf(QStringLiteral("role"));
        const int iSuper = roleRes.columns.indexOf(QStringLiteral("super"));
        const int iLogin = roleRes.columns.indexOf(QStringLiteral("login"));
        for (const auto &row : roleRes.rows) {
            CassandraRoleEntry entry;
            entry.name = row.value(iRole >= 0 ? iRole : 0).toString();
            entry.isSuperuser = iSuper >= 0 ? row.value(iSuper).toBool() : false;
            entry.canLogin = iLogin >= 0 ? row.value(iLogin).toBool() : false;
            if (!entry.name.isEmpty())
                roles.append(std::move(entry));
        }
    }

    const auto permRes = db.execute(QStringLiteral("LIST ALL PERMISSIONS"), dbaLimits(1000), cancel);
    if (permRes.cancelled || (cancel && cancel->load()))
        return;
    if (!permRes.error.isEmpty()) {
        warnings << quesail::trText(QStringLiteral("读取权限失败：%1")).arg(permRes.error);
    } else {
        const int iRole = permRes.columns.indexOf(QStringLiteral("role"));
        const int iUser = permRes.columns.indexOf(QStringLiteral("username"));
        const int iRes = permRes.columns.indexOf(QStringLiteral("resource"));
        const int iPerm = permRes.columns.indexOf(QStringLiteral("permission"));
        for (const auto &row : permRes.rows) {
            CassandraPermissionEntry entry;
            entry.role = iRole >= 0 ? row.value(iRole).toString() : QString{};
            entry.username = iUser >= 0 ? row.value(iUser).toString() : QString{};
            entry.resource = iRes >= 0 ? row.value(iRes).toString() : QString{};
            entry.permission = iPerm >= 0 ? row.value(iPerm).toString() : QString{};
            permissions.append(std::move(entry));
        }
    }
}

QVector<CassandraUdtInfo> readCassandraUdts(Database &db, const QString &keyspace,
                                            const Cancellation &cancel, QStringList &warnings) {
    QVector<CassandraUdtInfo> out;
    const QString ks = keyspace.trimmed();
    if (ks.isEmpty()) {
        warnings << QStringLiteral("请输入要查询的 Keyspace 名称。");
        return out;
    }
    const auto res = db.executeBound(
        QStringLiteral("SELECT JSON type_name,field_names,field_types FROM system_schema.types WHERE keyspace_name=?"),
        {ks}, dbaLimits(500), cancel);
    if (res.cancelled || (cancel && cancel->load()))
        return out;
    if (!res.error.isEmpty()) {
        warnings << quesail::trText(QStringLiteral("读取 UDT 失败：%1")).arg(res.error);
        return out;
    }
    for (const auto &row : res.rows) {
        const QJsonObject obj = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
        CassandraUdtInfo info;
        info.keyspace = ks;
        info.name = obj.value(QStringLiteral("type_name")).toString();
        const QJsonArray names = obj.value(QStringLiteral("field_names")).toArray();
        const QJsonArray types = obj.value(QStringLiteral("field_types")).toArray();
        const int n = int(std::min(names.size(), types.size()));
        for (int i = 0; i < n; ++i)
            info.fields.append({names.at(i).toString(), types.at(i).toString()});
        if (!info.name.isEmpty())
            out.append(std::move(info));
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.name < b.name; });
    return out;
}

QVector<CassandraCellMetaEntry> readCassandraRowCellMeta(Database &db,
                                                         const QString &keyspace,
                                                         const QString &table,
                                                         const QStringList &pkColumns,
                                                         const QVector<QVariant> &pkValues,
                                                         const QStringList &targetColumns,
                                                         const Cancellation &cancel,
                                                         QString &errorOut) {
    QVector<CassandraCellMetaEntry> out;
    errorOut.clear();
    try {
        const QString sql = buildCassandraCellMetadataSql(keyspace, table, pkColumns, pkValues, targetColumns);
        const auto res = db.execute(sql, dbaLimits(2), cancel);
        if (res.cancelled || (cancel && cancel->load()))
            return out;
        if (!res.error.isEmpty()) {
            errorOut = res.error;
            return out;
        }
        if (res.rows.isEmpty()) {
            errorOut = QStringLiteral("未查询到匹配该主键的记录。");
            return out;
        }
        const auto &row = res.rows.front();
        for (int i = 0; i < targetColumns.size(); ++i) {
            CassandraCellMetaEntry entry;
            entry.column = targetColumns[i];
            const QVariant ttlVal = row.value(i * 2);
            const QVariant wtVal = row.value(i * 2 + 1);
            entry.ttlSeconds = (!ttlVal.isValid() || ttlVal.isNull()) ? QString{} : ttlVal.toString();
            entry.writeTimeUs = (!wtVal.isValid() || wtVal.isNull()) ? QString{} : wtVal.toString();
            entry.writeTimeUtc = formatWriteTimeUtc(entry.writeTimeUs);
            out.append(std::move(entry));
        }
    } catch (const std::exception &ex) {
        errorOut = QString::fromUtf8(ex.what());
    }
    return out;
}

QString executeCassandraDbaSql(const ConnectionProfile &profile, const QString &sql,
                               const Cancellation &cancel) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("SQL 语句不能为空。");
    try {
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = connectDatabase(target);
        const auto res = db->execute(trimmed, dbaLimits(100), cancel);
        if (res.cancelled || (cancel && cancel->load()))
            return QStringLiteral("操作已停止。");
        return res.error;
    } catch (const std::exception &ex) {
        return QString::fromUtf8(ex.what());
    }
}

} // namespace quesail
