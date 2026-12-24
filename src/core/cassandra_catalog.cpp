// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cassandra_catalog.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_design.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace quesail {
namespace {

CatalogNode makeNode(const CatalogNode &parent, const QString &kind, const QString &name,
                     bool expandable = false, const QString &detail = {}) {
    CatalogNode n;
    n.kind = kind;
    n.name = name;
    n.key = name;
    n.database = parent.database;
    n.schema = parent.schema;
    n.object = parent.kind == "table" || parent.kind == "triggers" ? parent.object : name;
    n.expandable = expandable;
    n.detail = detail;
    return n;
}

QString formatJsonValue(const QJsonValue &value) {
    if (value.isArray()) {
        QStringList items;
        for (const auto &v : value.toArray())
            items << v.toVariant().toString();
        return items.join(QStringLiteral(", "));
    }
    if (value.isObject())
        return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    if (value.isBool())
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    return value.toVariant().toString();
}

QStringList jsonStringList(const QJsonValue &value) {
    QStringList out;
    for (const auto &v : value.toArray())
        out << v.toString();
    return out;
}

QString quoteCql(const QString &name, DatabaseKind driver) {
    return quoteIdentifier(name, driver);
}

QString formatTypeDdl(DatabaseKind driver, const QString &keyspace, const QJsonObject &entry) {
    const QString name = entry.value(QStringLiteral("type_name")).toString();
    const QStringList fields = jsonStringList(entry.value(QStringLiteral("field_names")));
    const QStringList types = jsonStringList(entry.value(QStringLiteral("field_types")));
    QStringList defs;
    const int n = int(std::min(fields.size(), types.size()));
    for (int i = 0; i < n; ++i)
        defs << QStringLiteral("    %1 %2").arg(quoteCql(fields[i], driver), types[i]);
    return QStringLiteral("CREATE TYPE IF NOT EXISTS %1.%2 (\n%3\n);")
        .arg(quoteCql(keyspace, driver), quoteCql(name, driver), defs.join(QStringLiteral(",\n")));
}

QString formatFunctionDdl(DatabaseKind driver, const QString &keyspace, const QJsonObject &entry) {
    const QString name = entry.value(QStringLiteral("function_name")).toString();
    const QStringList argNames = jsonStringList(entry.value(QStringLiteral("argument_names")));
    const QStringList argTypes = jsonStringList(entry.value(QStringLiteral("argument_types")));
    QStringList args;
    const int n = int(std::min(argNames.size(), argTypes.size()));
    for (int i = 0; i < n; ++i)
        args << QStringLiteral("%1 %2").arg(quoteCql(argNames[i], driver), argTypes[i]);
    const bool calledOnNull = entry.value(QStringLiteral("called_on_null_input")).toBool();
    const QString retType = entry.value(QStringLiteral("return_type")).toString();
    const QString language = entry.value(QStringLiteral("language")).toString();
    const QString body = entry.value(QStringLiteral("body")).toString();
    return QStringLiteral("CREATE OR REPLACE FUNCTION %1.%2(%3)\n    %4\n    RETURNS %5\n    LANGUAGE %6\n    AS $$%7$$;")
        .arg(quoteCql(keyspace, driver), quoteCql(name, driver), args.join(QStringLiteral(", ")),
             calledOnNull ? QStringLiteral("CALLED ON NULL INPUT") : QStringLiteral("RETURNS NULL ON NULL INPUT"),
             retType, language, body);
}

QString formatAggregateDdl(DatabaseKind driver, const QString &keyspace, const QJsonObject &entry) {
    const QString name = entry.value(QStringLiteral("aggregate_name")).toString();
    const QStringList argTypes = jsonStringList(entry.value(QStringLiteral("argument_types")));
    const QString stateFunc = entry.value(QStringLiteral("state_func")).toString();
    const QString stateType = entry.value(QStringLiteral("state_type")).toString();
    const QString finalFunc = entry.value(QStringLiteral("final_func")).toString();
    const QString initCond = entry.value(QStringLiteral("initcond")).toString();
    QString sql = QStringLiteral("CREATE OR REPLACE AGGREGATE %1.%2(%3)\n    SFUNC %4\n    STYPE %5")
                      .arg(quoteCql(keyspace, driver), quoteCql(name, driver),
                           argTypes.join(QStringLiteral(", ")),
                           quoteCql(stateFunc, driver), stateType);
    if (!finalFunc.isEmpty())
        sql += QStringLiteral("\n    FINALFUNC %1").arg(quoteCql(finalFunc, driver));
    if (!initCond.isEmpty())
        sql += QStringLiteral("\n    INITCOND %1").arg(initCond);
    return sql + QLatin1Char(';');
}

QString formatTriggerDdl(DatabaseKind driver, const QString &keyspace, const QString &table,
                         const QJsonObject &entry) {
    const QString name = entry.value(QStringLiteral("trigger_name")).toString();
    const QJsonObject options = entry.value(QStringLiteral("options")).toObject();
    const QString cls = options.value(QStringLiteral("class")).toString();
    return QStringLiteral("CREATE TRIGGER %1 ON %2.%3 USING '%4';")
        .arg(quoteCql(name, driver), quoteCql(keyspace, driver), quoteCql(table, driver),
             QString(cls).replace(QLatin1Char('\''), QStringLiteral("''")));
}

bool isMissingSchemaTableError(const QString &error) {
    const QString lower = error.toLower();
    return lower.contains(QStringLiteral("unconfigured table")) ||
           lower.contains(QStringLiteral("does not exist")) ||
           lower.contains(QStringLiteral("unknown table")) ||
           lower.contains(QStringLiteral("no such table"));
}

} // namespace

bool isCassandraExtendedFolder(const QString &kind) {
    return kind == QLatin1String("types") || kind == QLatin1String("functions") ||
           kind == QLatin1String("aggregates") || kind == QLatin1String("triggers");
}

bool isCassandraExtendedObject(const QString &kind) {
    return kind == QLatin1String("type") || kind == QLatin1String("function") ||
           kind == QLatin1String("aggregate") || kind == QLatin1String("trigger");
}

void appendCassandraSchemaFolders(const CatalogNode &parent, QVector<CatalogNode> &out) {
    out << makeNode(parent, QStringLiteral("types"), QStringLiteral("类型"), true)
        << makeNode(parent, QStringLiteral("functions"), QStringLiteral("函数"), true)
        << makeNode(parent, QStringLiteral("aggregates"), QStringLiteral("聚合函数"), true);
}

CatalogResult loadCassandraExtendedCatalog(Database &db, const ConnectionProfile &profile,
                                           const CatalogNode &parent, const Cancellation &cancel) {
    CatalogResult out;
    if (cancel->load()) {
        out.cancelled = true;
        return out;
    }
    const int limit = effectiveCatalogObjectLimit(profile, parent, 3000);
    const QueryLimits qLimits{limit, limit > 3000 ? 16 * 1024 * 1024 : 8 * 1024 * 1024, 65536};
    QString sql;
    QVector<QVariant> params;
    QString itemKind;
    if (parent.kind == QLatin1String("types")) {
        sql = QStringLiteral("SELECT JSON type_name,field_names,field_types FROM system_schema.types WHERE keyspace_name=?");
        params = {parent.schema};
        itemKind = QStringLiteral("type");
    } else if (parent.kind == QLatin1String("functions")) {
        sql = QStringLiteral("SELECT JSON function_name,argument_types,return_type,language FROM system_schema.functions WHERE keyspace_name=?");
        params = {parent.schema};
        itemKind = QStringLiteral("function");
    } else if (parent.kind == QLatin1String("aggregates")) {
        sql = QStringLiteral("SELECT JSON aggregate_name,argument_types,return_type,state_func FROM system_schema.aggregates WHERE keyspace_name=?");
        params = {parent.schema};
        itemKind = QStringLiteral("aggregate");
    } else if (parent.kind == QLatin1String("triggers")) {
        sql = QStringLiteral("SELECT JSON trigger_name,options FROM system_schema.triggers WHERE keyspace_name=? AND table_name=?");
        params = {parent.schema, parent.object};
        itemKind = QStringLiteral("trigger");
    } else {
        return out;
    }

    const auto rows = db.executeBound(sql, params, qLimits, cancel);
    out.cancelled = rows.cancelled || cancel->load();
    if (out.cancelled)
        return out;
    if (!rows.error.isEmpty()) {
        if (isMissingSchemaTableError(rows.error))
            return out;
        out.error = rows.error;
        return out;
    }
    out.truncated = rows.truncated || rows.cellTruncated;
    for (const auto &row : rows.rows) {
        const QJsonObject obj = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
        QString name;
        QString detail;
        QString key;
        if (itemKind == QLatin1String("type")) {
            name = obj.value(QStringLiteral("type_name")).toString();
            const int fieldCount = jsonStringList(obj.value(QStringLiteral("field_names"))).size();
            detail = quesail::trText(QStringLiteral("%1 个字段")).arg(fieldCount);
            key = name;
        } else if (itemKind == QLatin1String("function")) {
            name = obj.value(QStringLiteral("function_name")).toString();
            const QStringList argTypes = jsonStringList(obj.value(QStringLiteral("argument_types")));
            const QString sig = QStringLiteral("(%1)").arg(argTypes.join(QStringLiteral(", ")));
            const QString ret = obj.value(QStringLiteral("return_type")).toString();
            detail = ret.isEmpty() ? sig : QStringLiteral("%1 → %2").arg(sig, ret);
            key = name + sig;
        } else if (itemKind == QLatin1String("aggregate")) {
            name = obj.value(QStringLiteral("aggregate_name")).toString();
            const QStringList argTypes = jsonStringList(obj.value(QStringLiteral("argument_types")));
            const QString sig = QStringLiteral("(%1)").arg(argTypes.join(QStringLiteral(", ")));
            const QString ret = obj.value(QStringLiteral("return_type")).toString();
            detail = ret.isEmpty() ? sig : QStringLiteral("%1 → %2").arg(sig, ret);
            key = name + sig;
        } else {
            name = obj.value(QStringLiteral("trigger_name")).toString();
            detail = obj.value(QStringLiteral("options")).toObject().value(QStringLiteral("class")).toString();
            key = name;
        }
        if (name.isEmpty())
            continue;
        CatalogNode node = makeNode(parent, itemKind, name, false, detail);
        node.key = key;
        if (itemKind == QLatin1String("function") || itemKind == QLatin1String("aggregate"))
            node.tableProperties.insert(QStringLiteral("cqlArgumentTypes"),
                                        jsonStringList(obj.value(QStringLiteral("argument_types"))));
        if (itemKind == QLatin1String("trigger"))
            node.object = parent.object;
        out.nodes << std::move(node);
    }
    std::sort(out.nodes.begin(), out.nodes.end(), [](const auto &a, const auto &b) {
        return a.name != b.name ? a.name < b.name : a.key < b.key;
    });
    return out;
}

CatalogObjectDetails readCassandraObjectDetails(Database &db, const ConnectionProfile &profile,
                                                const CatalogNode &node, const Cancellation &cancel) {
    CatalogObjectDetails details;
    auto &props = details.properties;
    props << qMakePair(QStringLiteral("名称"), node.name);
    props << qMakePair(QStringLiteral("连接"), profile.name);
    props << qMakePair(QStringLiteral("键空间"), node.schema);

    QString sql;
    QVector<QVariant> params;
    if (node.kind == QLatin1String("type")) {
        props << qMakePair(QStringLiteral("对象类型"), QStringLiteral("用户自定义类型 (UDT)"));
        sql = QStringLiteral("SELECT JSON type_name,field_names,field_types FROM system_schema.types WHERE keyspace_name=? AND type_name=?");
        params = {node.schema, node.name};
    } else if (node.kind == QLatin1String("function")) {
        props << qMakePair(QStringLiteral("对象类型"), QStringLiteral("用户自定义函数 (UDF)"));
        sql = QStringLiteral("SELECT JSON function_name,argument_names,argument_types,body,called_on_null_input,language,return_type FROM system_schema.functions WHERE keyspace_name=? AND function_name=?");
        params = {node.schema, node.name};
    } else if (node.kind == QLatin1String("aggregate")) {
        props << qMakePair(QStringLiteral("对象类型"), QStringLiteral("聚合函数 (UDA)"));
        sql = QStringLiteral("SELECT JSON aggregate_name,argument_types,final_func,initcond,return_type,state_func,state_type FROM system_schema.aggregates WHERE keyspace_name=? AND aggregate_name=?");
        params = {node.schema, node.name};
    } else if (node.kind == QLatin1String("trigger")) {
        props << qMakePair(QStringLiteral("对象类型"), QStringLiteral("触发器"));
        props << qMakePair(QStringLiteral("所属表"), node.object);
        sql = QStringLiteral("SELECT JSON trigger_name,options FROM system_schema.triggers WHERE keyspace_name=? AND table_name=? AND trigger_name=?");
        params = {node.schema, node.object, node.name};
    } else {
        details.error = QStringLiteral("不支持的 Cassandra 对象类型。");
        return details;
    }

    const auto rows = db.executeBound(sql, params, {64, 4 * 1024 * 1024, 65536}, cancel);
    if (rows.cancelled || cancel->load()) {
        details.cancelled = true;
        return details;
    }
    if (!rows.error.isEmpty()) {
        details.error = rows.error;
        return details;
    }
    if (rows.rows.isEmpty()) {
        details.error = QStringLiteral("未找到对应的 Cassandra 对象，请刷新目录。");
        return details;
    }

    const QStringList wantedArgs = node.tableProperties.value(QStringLiteral("cqlArgumentTypes")).toStringList();
    QJsonObject entry;
    for (const auto &row : rows.rows) {
        const QJsonObject candidate = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
        if (wantedArgs.isEmpty() ||
            jsonStringList(candidate.value(QStringLiteral("argument_types"))) == wantedArgs) {
            entry = candidate;
            break;
        }
    }
    if (entry.isEmpty())
        entry = QJsonDocument::fromJson(rows.rows.front().value(0).toString().toUtf8()).object();

    if (node.kind == QLatin1String("type")) {
        const QStringList names = jsonStringList(entry.value(QStringLiteral("field_names")));
        const QStringList types = jsonStringList(entry.value(QStringLiteral("field_types")));
        const int n = int(std::min(names.size(), types.size()));
        for (int i = 0; i < n; ++i)
            props << qMakePair(quesail::trText(QStringLiteral("字段 %1")).arg(i + 1),
                               QStringLiteral("%1 : %2").arg(names[i], types[i]));
        details.sql = formatTypeDdl(profile.driver, node.schema, entry);
    } else if (node.kind == QLatin1String("function")) {
        props << qMakePair(QStringLiteral("语言"), entry.value(QStringLiteral("language")).toString());
        props << qMakePair(QStringLiteral("返回值类型"), entry.value(QStringLiteral("return_type")).toString());
        props << qMakePair(QStringLiteral("参数类型"), formatJsonValue(entry.value(QStringLiteral("argument_types"))));
        props << qMakePair(QStringLiteral("空值调用"), entry.value(QStringLiteral("called_on_null_input")).toBool() ? QStringLiteral("是") : QStringLiteral("否"));
        details.sql = formatFunctionDdl(profile.driver, node.schema, entry);
    } else if (node.kind == QLatin1String("aggregate")) {
        props << qMakePair(QStringLiteral("状态函数"), entry.value(QStringLiteral("state_func")).toString());
        props << qMakePair(QStringLiteral("状态类型"), entry.value(QStringLiteral("state_type")).toString());
        props << qMakePair(QStringLiteral("结束函数"), entry.value(QStringLiteral("final_func")).toString());
        props << qMakePair(QStringLiteral("初始值"), entry.value(QStringLiteral("initcond")).toString());
        props << qMakePair(QStringLiteral("返回值类型"), entry.value(QStringLiteral("return_type")).toString());
        details.sql = formatAggregateDdl(profile.driver, node.schema, entry);
    } else if (node.kind == QLatin1String("trigger")) {
        const QJsonObject opts = entry.value(QStringLiteral("options")).toObject();
        for (auto it = opts.constBegin(); it != opts.constEnd(); ++it)
            props << qMakePair(it.key(), formatJsonValue(it.value()));
        details.sql = formatTriggerDdl(profile.driver, node.schema, node.object, entry);
    }
    return details;
}

void enrichCassandraTableProperties(const QJsonObject &entry,
                                    QVector<QPair<QString, QString>> &props) {
    const QVector<QPair<QString, QString>> extraLabels{
        {QStringLiteral("bloom_filter_fp_chance"), QStringLiteral("布隆过滤器误判率")},
        {QStringLiteral("cdc"), QStringLiteral("CDC")},
        {QStringLiteral("read_repair"), QStringLiteral("读修复策略")},
        {QStringLiteral("memtable_flush_period_in_ms"), QStringLiteral("Memtable 刷新周期（毫秒）")},
        {QStringLiteral("min_index_interval"), QStringLiteral("最小索引间隔")},
        {QStringLiteral("max_index_interval"), QStringLiteral("最大索引间隔")},
        {QStringLiteral("speculative_retry"), QStringLiteral("推测重试")},
    };
    for (const auto &pair : extraLabels) {
        if (!entry.contains(pair.first))
            continue;
        const QString formatted = formatJsonValue(entry.value(pair.first));
        if (!formatted.isEmpty())
            props << qMakePair(pair.second, formatted);
    }
}

void enrichCassandraTableProperties(Database &db, const CatalogNode &node,
                                    QVector<QPair<QString, QString>> &props,
                                    const Cancellation &cancel) {
    if (node.kind != QLatin1String("table") || cancel->load())
        return;
    const auto extra = db.executeBound(
        QStringLiteral("SELECT JSON bloom_filter_fp_chance,cdc,memtable_flush_period_in_ms,"
                       "min_index_interval,max_index_interval,speculative_retry "
                       "FROM system_schema.tables WHERE keyspace_name=? AND table_name=?"),
        {node.schema, node.object}, {2, 65536, 16384}, cancel);
    if (extra.cancelled || !extra.error.isEmpty() || extra.rows.isEmpty())
        return;
    const QJsonObject obj = QJsonDocument::fromJson(extra.rows.front().value(0).toString().toUtf8()).object();
    enrichCassandraTableProperties(obj, props);
}

} // namespace quesail
