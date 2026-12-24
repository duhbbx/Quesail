// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/apollo_commands.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "../drivers/collector.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSet>
#include <QUrl>

namespace quesail {
namespace {

using native::fail;

bool hasControlChars(const QString &text) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch < 0x20 || ch == 0x7f) return true;
    }
    return false;
}

QString requireSegment(const QJsonObject &command, const QString &field, const QString &label, const QString &fallback = {}) {
    if (command.contains(field) && !command.value(field).isString())
        fail(quesail::trText(QStringLiteral("Apollo %1 必须为文本。")).arg(label));
    const QString value = command.contains(field) ? command.value(field).toString().trimmed() : fallback.trimmed();
    if (value.isEmpty() || int(value.size()) > 256 || hasControlChars(value) ||
        value.contains(QLatin1Char('/')) || value.contains(QLatin1Char('\\')) ||
        value == QStringLiteral(".") || value == QStringLiteral(".."))
        fail(quesail::trText(QStringLiteral("Apollo %1 无效。")).arg(label));
    return value;
}

QString optionalText(const QJsonObject &command, const QString &field, const QString &fallback = {}) {
    if (!command.contains(field)) return fallback;
    const QJsonValue val = command.value(field);
    if (!val.isString()) fail(quesail::trText(QStringLiteral("Apollo 参数 %1 必须为文本。")).arg(field));
    const QString text = val.toString();
    if (text.contains(QChar(0)) || int(text.toUtf8().size()) > 1024 * 1024)
        fail(quesail::trText(QStringLiteral("Apollo 参数 %1 无效或过长。")).arg(field));
    return text;
}

int nonNegativeInt(const QJsonObject &command, const QString &field, int fallback, int maxVal = 10000) {
    if (!command.contains(field)) return fallback;
    const qint64 n = jsonInteger(command.value(field), -1);
    if (n < 0 || n > maxVal) fail(quesail::trText(QStringLiteral("Apollo 参数 %1 超出范围。")).arg(field));
    return int(n);
}

QByteArray enc(const QString &segment) { return QUrl::toPercentEncoding(segment); }
QByteArray compactJson(const QJsonObject &obj) { return QJsonDocument(obj).toJson(QJsonDocument::Compact); }

QString valueToString(const QJsonValue &val) {
    if (val.isUndefined() || val.isNull()) return {};
    if (val.isString()) return val.toString();
    if (val.isBool()) return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble()) return QString::number(val.toDouble(), 'g', 15);
    if (val.isObject()) return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    if (val.isArray()) return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

QString stringId(const QJsonValue &val) {
    if (val.isString()) return val.toString();
    const qint64 n = jsonInteger(val, -1);
    return n >= 0 ? QString::number(n) : QString{};
}

QByteArray namespaceBasePath(const ApolloRequest &req) {
    return QByteArray("/openapi/v1/envs/") + enc(req.env) + "/apps/" + enc(req.appId) +
           "/clusters/" + enc(req.cluster) + "/namespaces/" + enc(req.namespaceName);
}

QString parseClusterAndNamespace(const CatalogNode &node, QString *namespaceOut) {
    const QString propCluster = node.tableProperties.value(QStringLiteral("cluster")).toString();
    const QString propNs = node.tableProperties.value(QStringLiteral("namespaceName")).toString();
    if (!propCluster.isEmpty() && !propNs.isEmpty()) {
        if (namespaceOut) *namespaceOut = propNs;
        return propCluster;
    }
    int sep = node.key.indexOf(QChar(0x1f));
    if (sep <= 0) sep = node.key.indexOf(QLatin1Char('/'));
    if (sep > 0) {
        if (namespaceOut) *namespaceOut = node.key.mid(sep + 1);
        return node.key.left(sep);
    }
    if (namespaceOut) *namespaceOut = node.detail.isEmpty() ? QStringLiteral("application") : node.detail;
    return node.key.isEmpty() ? QStringLiteral("default") : node.key;
}

QString extractErrorMessage(const QByteArray &body) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return QString::fromUtf8(body.left(240)).trimmed();
    const QJsonObject obj = doc.object();
    const QString msg = obj.value(QStringLiteral("message")).toString();
    return (msg.isEmpty() ? obj.value(QStringLiteral("error")).toString() : msg).left(240);
}

QJsonArray extractArrayField(const QJsonDocument &doc, const QStringList &keys) {
    if (doc.isArray()) return doc.array();
    if (!doc.isObject()) return {};
    const QJsonObject obj = doc.object();
    for (int i = 0; i < int(keys.size()); ++i) {
        const QJsonValue v = obj.value(keys.at(i));
        if (v.isArray()) return v.toArray();
    }
    return {};
}

QString releaseSnapshotJson(const QJsonObject &rel) {
    const QJsonValue cfg = rel.value(QStringLiteral("configurations"));
    if (cfg.isObject()) return QString::fromUtf8(QJsonDocument(cfg.toObject()).toJson(QJsonDocument::Compact));
    return cfg.isString() ? cfg.toString() : QStringLiteral("{}");
}

} // namespace

bool apolloWriteOperation(const QString &operation) {
    return operation == QLatin1String("createNamespace") || operation == QLatin1String("createItem") ||
           operation == QLatin1String("updateItem") || operation == QLatin1String("deleteItem") ||
           operation == QLatin1String("publish") || operation == QLatin1String("rollback");
}

ApolloRequest apolloCommand(const QJsonObject &command) {
    ApolloRequest out;
    out.operation = command.value(QStringLiteral("operation")).toString().trimmed();
    if (out.operation.isEmpty()) fail(quesail::trText(QStringLiteral("缺少 Apollo operation 参数。")));
    out.writes = apolloWriteOperation(out.operation);
    out.method = "GET";
    out.contentType = "application/json";

    if (out.operation == QLatin1String("info") || out.operation == QLatin1String("apps")) {
        out.path = "/openapi/v1/apps";
        const QString appIds = optionalText(command, QStringLiteral("appIds"));
        if (!appIds.isEmpty()) out.path += QByteArray("?appIds=") + enc(appIds);
        return out;
    }
    if (out.operation == QLatin1String("envclusters")) {
        out.appId = requireSegment(command, QStringLiteral("appId"), QStringLiteral("AppId"));
        out.path = QByteArray("/openapi/v1/apps/") + enc(out.appId) + "/envclusters";
        return out;
    }
    if (out.operation == QLatin1String("createNamespace")) {
        out.method = "POST";
        out.appId = requireSegment(command, QStringLiteral("appId"), QStringLiteral("AppId"));
        out.namespaceName = requireSegment(command, QStringLiteral("name"), QStringLiteral("命名空间名"),
                                           command.value(QStringLiteral("namespaceName")).toString());
        const QString format = optionalText(command, QStringLiteral("format"), QStringLiteral("properties")).toLower();
        static const QStringList validFmts{QStringLiteral("properties"), QStringLiteral("xml"), QStringLiteral("json"),
                                           QStringLiteral("yml"), QStringLiteral("yaml"), QStringLiteral("txt")};
        if (!validFmts.contains(format)) fail(quesail::trText(QStringLiteral("Apollo 命名空间格式不受支持。")));
        const QString createdBy = requireSegment(command, QStringLiteral("dataChangeCreatedBy"), QStringLiteral("创建人"),
                                                 command.value(QStringLiteral("operator")).toString(QStringLiteral("apollo")));
        out.path = QByteArray("/openapi/v1/apps/") + enc(out.appId) + "/appnamespaces";
        out.body = compactJson(QJsonObject{
            {QStringLiteral("name"), out.namespaceName}, {QStringLiteral("appId"), out.appId},
            {QStringLiteral("format"), format}, {QStringLiteral("isPublic"), command.value(QStringLiteral("isPublic")).toBool(false)},
            {QStringLiteral("comment"), optionalText(command, QStringLiteral("comment"))},
            {QStringLiteral("dataChangeCreatedBy"), createdBy}
        });
        return out;
    }

    out.env = requireSegment(command, QStringLiteral("env"), QStringLiteral("环境"), QStringLiteral("DEV"));
    out.appId = requireSegment(command, QStringLiteral("appId"), QStringLiteral("AppId"));
    if (out.operation == QLatin1String("rollback")) {
        out.method = "PUT";
        out.releaseId = requireSegment(command, QStringLiteral("releaseId"), QStringLiteral("发布 ID"));
        bool validId = false;
        if (out.releaseId.toLongLong(&validId) <= 0 || !validId)
            fail(quesail::trText(QStringLiteral("Apollo 发布 ID 必须为正整数。")));
        const QString op = requireSegment(command, QStringLiteral("operator"), QStringLiteral("操作人"), QStringLiteral("apollo"));
        out.path = QByteArray("/openapi/v1/envs/") + enc(out.env) + "/releases/" + enc(out.releaseId) + "/rollback?operator=" + enc(op);
        return out;
    }

    out.cluster = requireSegment(command, QStringLiteral("cluster"), QStringLiteral("集群"),
                                 command.value(QStringLiteral("clusterName")).toString(QStringLiteral("default")));
    if (out.operation == QLatin1String("namespaces")) {
        out.path = QByteArray("/openapi/v1/envs/") + enc(out.env) + "/apps/" + enc(out.appId) +
                   "/clusters/" + enc(out.cluster) + "/namespaces";
        return out;
    }

    out.namespaceName = requireSegment(command, QStringLiteral("namespaceName"), QStringLiteral("命名空间"),
                                       command.value(QStringLiteral("namespace")).toString(QStringLiteral("application")));
    const QByteArray nsPath = namespaceBasePath(out);
    if (out.operation == QLatin1String("namespace") || out.operation == QLatin1String("items")) { out.path = nsPath; return out; }
    if (out.operation == QLatin1String("instances")) { out.path = nsPath + "/instances"; return out; }
    if (out.operation == QLatin1String("releases")) {
        const bool latestOnly = command.value(QStringLiteral("latest")).toBool(false) ||
                                command.value(QStringLiteral("mode")).toString() == QLatin1String("latest");
        if (latestOnly) out.path = nsPath + "/releases/latest";
        else {
            out.page = nonNegativeInt(command, QStringLiteral("page"), 0, 10000);
            const int size = nonNegativeInt(command, QStringLiteral("size"), 50, 200);
            out.path = nsPath + "/releases/all?page=" + QByteArray::number(out.page) + "&size=" + QByteArray::number(size > 0 ? size : 50);
        }
        return out;
    }
    if (out.operation == QLatin1String("publish")) {
        out.method = "POST";
        const QString title = optionalText(command, QStringLiteral("releaseTitle"));
        if (title.trimmed().isEmpty()) fail(quesail::trText(QStringLiteral("请填写 Apollo 发布标题。")));
        const QString releasedBy = requireSegment(command, QStringLiteral("releasedBy"), QStringLiteral("发布人"),
                                                  command.value(QStringLiteral("operator")).toString(QStringLiteral("apollo")));
        QJsonObject payload{{QStringLiteral("releaseTitle"), title.trimmed()},
                            {QStringLiteral("releaseComment"), optionalText(command, QStringLiteral("releaseComment"))},
                            {QStringLiteral("releasedBy"), releasedBy}};
        if (command.contains(QStringLiteral("isEmergencyPublish")))
            payload.insert(QStringLiteral("isEmergencyPublish"), command.value(QStringLiteral("isEmergencyPublish")).toBool(false));
        out.path = nsPath + "/releases";
        out.body = compactJson(payload);
        return out;
    }
    if (out.operation == QLatin1String("item") || out.operation == QLatin1String("createItem") ||
        out.operation == QLatin1String("updateItem") || out.operation == QLatin1String("deleteItem")) {
        out.key = requireSegment(command, QStringLiteral("key"), QStringLiteral("配置项 Key"));
        if (out.operation == QLatin1String("item")) { out.path = nsPath + "/items/" + enc(out.key); return out; }
        if (out.operation == QLatin1String("deleteItem")) {
            out.method = "DELETE";
            if (command.contains(QStringLiteral("confirm")) && command.value(QStringLiteral("confirm")).toString() != out.key)
                fail(quesail::trText(QStringLiteral("请输入完整配置项 Key 以确认删除。")));
            const QString op = requireSegment(command, QStringLiteral("operator"), QStringLiteral("操作人"), QStringLiteral("apollo"));
            out.path = nsPath + "/items/" + enc(out.key) + "?operator=" + enc(op);
            return out;
        }
        if (!command.contains(QStringLiteral("value"))) fail(quesail::trText(QStringLiteral("请填写配置项 value。")));
        const QString opFallback = command.value(QStringLiteral("operator")).toString(QStringLiteral("apollo"));
        QJsonObject payload{{QStringLiteral("key"), out.key},
                            {QStringLiteral("value"), optionalText(command, QStringLiteral("value"))},
                            {QStringLiteral("comment"), optionalText(command, QStringLiteral("comment"))}};
        if (out.operation == QLatin1String("createItem")) {
            out.method = "POST";
            payload.insert(QStringLiteral("dataChangeCreatedBy"),
                           requireSegment(command, QStringLiteral("dataChangeCreatedBy"), QStringLiteral("创建人"), opFallback));
            out.path = nsPath + "/items";
        } else {
            out.method = "PUT";
            payload.insert(QStringLiteral("dataChangeLastModifiedBy"),
                           requireSegment(command, QStringLiteral("dataChangeLastModifiedBy"), QStringLiteral("修改人"), opFallback));
            out.path = nsPath + "/items/" + enc(out.key);
            if (command.value(QStringLiteral("createIfNotExists")).toBool(false)) out.path += "?createIfNotExists=true";
        }
        out.body = compactJson(payload);
        return out;
    }
    fail(quesail::trText(QStringLiteral("未知的 Apollo 操作：%1。")).arg(out.operation));
}

ApolloRequest apolloCommand(const ConnectionProfile &profile, const QJsonObject &command) {
    ApolloRequest req = apolloCommand(command);
    if (profile.driver != DatabaseKind::Apollo) fail(quesail::trText(QStringLiteral("当前连接不是 Apollo 配置中心。")));
    if (req.writes && profile.readOnly) fail(quesail::trText(QStringLiteral("该 Apollo 连接为只读模式，未启用写入操作。")));
    return req;
}

QueryResult apolloReadResult(const ApolloRequest &request, const QByteArray &body, int status,
                             QueryLimits limits, const Cancellation &cancel) {
    native::Collector out(limits);
    if (cancel && cancel->load()) { out.result.cancelled = true; return std::move(out.result); }
    if (status < 200 || status >= 300) {
        if (status == 401 || status == 403) out.result.error = quesail::trText(QStringLiteral("Apollo OpenAPI Token 无效或缺少对应命名空间权限。"));
        else if (status == 404) out.result.error = quesail::trText(QStringLiteral("Apollo 目标对象不存在。"));
        else {
            const QString detail = extractErrorMessage(body);
            out.result.error = detail.isEmpty()
                ? quesail::trText(QStringLiteral("Apollo 操作失败（HTTP %1）。")).arg(status)
                : quesail::trText(QStringLiteral("Apollo 操作失败（HTTP %1）：%2")).arg(status).arg(detail);
        }
        out.result.executionUnknown = request.writes && status >= 500;
        return std::move(out.result);
    }

    const auto addRow = [&](QVector<QVariant> row) {
        for (int i = 0; i < int(row.size()); ++i) {
            const QByteArray utf8 = row.at(i).toString().toUtf8();
            if (int(utf8.size()) > limits.maxCellBytes) {
                row[i] = QString::fromUtf8(utf8.left(limits.maxCellBytes));
                out.result.cellTruncated = true;
            }
        }
        return out.add(std::move(row));
    };

    if (request.writes) {
        out.result.affectedRows = 1;
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (request.operation == QLatin1String("publish")) {
                out.result.columns = QStringList{quesail::trText(QStringLiteral("发布 ID")), quesail::trText(QStringLiteral("发布标题")),
                                                 quesail::trText(QStringLiteral("Release Key")), quesail::trText(QStringLiteral("发布人"))};
                addRow({stringId(obj.value(QStringLiteral("id"))), obj.value(QStringLiteral("name")).toString(),
                        obj.value(QStringLiteral("releaseKey")).toString(), obj.value(QStringLiteral("dataChangeCreatedBy")).toString()});
            } else if (request.operation == QLatin1String("createNamespace")) {
                out.result.columns = QStringList{quesail::trText(QStringLiteral("AppId")), quesail::trText(QStringLiteral("命名空间")),
                                                 quesail::trText(QStringLiteral("格式")), quesail::trText(QStringLiteral("公开"))};
                addRow({obj.value(QStringLiteral("appId")).toString(request.appId), obj.value(QStringLiteral("name")).toString(request.namespaceName),
                        obj.value(QStringLiteral("format")).toString(), obj.value(QStringLiteral("isPublic")).toBool(false)});
            } else {
                out.result.columns = QStringList{quesail::trText(QStringLiteral("操作")), quesail::trText(QStringLiteral("Key")),
                                                 quesail::trText(QStringLiteral("值")), quesail::trText(QStringLiteral("备注"))};
                addRow({request.operation, obj.value(QStringLiteral("key")).toString(request.key),
                        valueToString(obj.value(QStringLiteral("value"))), obj.value(QStringLiteral("comment")).toString()});
            }
        } else {
            out.result.columns = QStringList{quesail::trText(QStringLiteral("操作")), quesail::trText(QStringLiteral("目标")), quesail::trText(QStringLiteral("状态"))};
            addRow({request.operation, request.releaseId.isEmpty() ? request.key : request.releaseId, QStringLiteral("OK")});
        }
        return std::move(out.result);
    }

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) fail(quesail::trText(QStringLiteral("Apollo 响应不是有效 JSON。")));

    const QString op = request.operation;
    if (op == QLatin1String("info")) {
        const QJsonArray apps = extractArrayField(doc, QStringList{QStringLiteral("content"), QStringLiteral("apps")});
        out.result.columns = QStringList{quesail::trText(QStringLiteral("服务")), quesail::trText(QStringLiteral("接口版本")), quesail::trText(QStringLiteral("可访问应用数"))};
        addRow({QStringLiteral("Apollo Config Center"), QStringLiteral("OpenAPI v1"), int(apps.size())});
    } else if (op == QLatin1String("apps")) {
        const QJsonArray apps = extractArrayField(doc, QStringList{QStringLiteral("content"), QStringLiteral("apps")});
        out.result.columns = QStringList{quesail::trText(QStringLiteral("AppId")), quesail::trText(QStringLiteral("名称")), quesail::trText(QStringLiteral("组织")),
                                         quesail::trText(QStringLiteral("负责人")), quesail::trText(QStringLiteral("邮箱"))};
        for (int i = 0; i < int(apps.size()) && !(cancel && cancel->load()); ++i) {
            const QJsonObject app = apps.at(i).toObject();
            const QString id = app.value(QStringLiteral("appId")).toString();
            if (!id.isEmpty() && !addRow({id, app.value(QStringLiteral("name")).toString(id), app.value(QStringLiteral("orgName")).toString(),
                                          app.value(QStringLiteral("ownerName")).toString(), app.value(QStringLiteral("ownerEmail")).toString()})) break;
        }
    } else if (op == QLatin1String("envclusters")) {
        const QJsonArray list = extractArrayField(doc, QStringList{QStringLiteral("content")});
        out.result.columns = QStringList{quesail::trText(QStringLiteral("环境")), quesail::trText(QStringLiteral("集群")), quesail::trText(QStringLiteral("AppId"))};
        for (int i = 0; i < int(list.size()) && !(cancel && cancel->load()); ++i) {
            const QJsonObject entry = list.at(i).toObject();
            const QString env = entry.value(QStringLiteral("env")).toString();
            const QJsonArray clusters = entry.value(QStringLiteral("clusters")).toArray();
            if (clusters.isEmpty()) { if (!addRow({env, QStringLiteral("default"), request.appId})) break; continue; }
            for (int j = 0; j < int(clusters.size()); ++j)
                if (!addRow({env, clusters.at(j).toString(), request.appId})) return std::move(out.result);
        }
    } else if (op == QLatin1String("namespaces") || op == QLatin1String("namespace")) {
        QJsonArray arr;
        if (op == QLatin1String("namespaces")) arr = extractArrayField(doc, QStringList{QStringLiteral("content")});
        else if (doc.isObject()) arr.append(doc.object());
        out.result.columns = QStringList{quesail::trText(QStringLiteral("命名空间")), quesail::trText(QStringLiteral("格式")), quesail::trText(QStringLiteral("公开")),
                                         quesail::trText(QStringLiteral("配置项数")), quesail::trText(QStringLiteral("备注"))};
        for (int i = 0; i < int(arr.size()) && !(cancel && cancel->load()); ++i) {
            const QJsonObject ns = arr.at(i).toObject();
            if (!addRow({ns.value(QStringLiteral("namespaceName")).toString(ns.value(QStringLiteral("name")).toString()),
                         ns.value(QStringLiteral("format")).toString(), ns.value(QStringLiteral("isPublic")).toBool(false),
                         int(ns.value(QStringLiteral("items")).toArray().size()), ns.value(QStringLiteral("comment")).toString()})) break;
        }
    } else if (op == QLatin1String("items") || op == QLatin1String("item")) {
        QJsonArray items;
        if (op == QLatin1String("items")) items = extractArrayField(doc, QStringList{QStringLiteral("items"), QStringLiteral("content")});
        else if (doc.isObject()) items.append(doc.object());
        out.result.columns = QStringList{quesail::trText(QStringLiteral("Key")), quesail::trText(QStringLiteral("值")), quesail::trText(QStringLiteral("备注")),
                                         quesail::trText(QStringLiteral("修改人")), quesail::trText(QStringLiteral("修改时间"))};
        for (int i = 0; i < int(items.size()) && !(cancel && cancel->load()); ++i) {
            const QJsonObject item = items.at(i).toObject();
            const QString key = item.value(QStringLiteral("key")).toString(op == QLatin1String("item") ? request.key : QString{});
            if (!key.isEmpty() && !addRow({key, valueToString(item.value(QStringLiteral("value"))), item.value(QStringLiteral("comment")).toString(),
                                           item.value(QStringLiteral("dataChangeLastModifiedBy")).toString(),
                                           item.value(QStringLiteral("dataChangeLastModifiedTime")).toString()})) break;
        }
    } else if (op == QLatin1String("releases")) {
        QJsonArray arr;
        if (doc.isArray()) arr = doc.array();
        else if (doc.isObject() && doc.object().value(QStringLiteral("content")).isArray()) arr = doc.object().value(QStringLiteral("content")).toArray();
        else if (doc.isObject()) arr.append(doc.object());
        out.result.columns = QStringList{quesail::trText(QStringLiteral("发布 ID")), quesail::trText(QStringLiteral("发布标题")),
                                         quesail::trText(QStringLiteral("Release Key")), quesail::trText(QStringLiteral("发布人")),
                                         quesail::trText(QStringLiteral("发布时间")), quesail::trText(QStringLiteral("配置快照"))};
        for (int i = 0; i < int(arr.size()) && !(cancel && cancel->load()); ++i) {
            const QJsonObject rel = arr.at(i).toObject();
            if (!addRow({stringId(rel.value(QStringLiteral("id"))), rel.value(QStringLiteral("name")).toString(),
                         rel.value(QStringLiteral("releaseKey")).toString(), rel.value(QStringLiteral("dataChangeCreatedBy")).toString(),
                         rel.value(QStringLiteral("dataChangeCreatedTime")).toString(), releaseSnapshotJson(rel)})) break;
        }
    } else if (op == QLatin1String("instances")) {
        const QJsonArray arr = extractArrayField(doc, QStringList{QStringLiteral("content"), QStringLiteral("instances")});
        out.result.columns = QStringList{quesail::trText(QStringLiteral("实例 IP")), quesail::trText(QStringLiteral("数据中心")),
                                         quesail::trText(QStringLiteral("集群")), quesail::trText(QStringLiteral("Release Key")),
                                         quesail::trText(QStringLiteral("命名空间")), quesail::trText(QStringLiteral("实例 ID"))};
        for (int i = 0; i < int(arr.size()) && !(cancel && cancel->load()); ++i) {
            const QJsonObject inst = arr.at(i).toObject();
            QString relKey = inst.value(QStringLiteral("releaseKey")).toString();
            QString nsName = request.namespaceName;
            const QJsonArray configs = inst.value(QStringLiteral("configs")).toArray();
            if (relKey.isEmpty() && !configs.isEmpty()) {
                for (int j = 0; j < int(configs.size()); ++j) {
                    const QJsonObject c = configs.at(j).toObject();
                    const QString cNs = c.value(QStringLiteral("namespaceName")).toString();
                    if (cNs == request.namespaceName || j == 0) {
                        relKey = c.value(QStringLiteral("releaseKey")).toString();
                        if (!cNs.isEmpty()) nsName = cNs;
                        if (cNs == request.namespaceName) break;
                    }
                }
            }
            if (!addRow({inst.value(QStringLiteral("ip")).toString(), inst.value(QStringLiteral("dataCenter")).toString(),
                         inst.value(QStringLiteral("clusterName")).toString(request.cluster), relKey, nsName,
                         stringId(inst.value(QStringLiteral("id")))})) break;
        }
    } else {
        fail(quesail::trText(QStringLiteral("未知的 Apollo 响应解析操作：%1。")).arg(op));
    }
    out.result.cancelled = cancel && cancel->load();
    return std::move(out.result);
}

QJsonObject apolloNodeCommand(const CatalogNode &node, bool definition) {
    if (node.kind == QLatin1String("apolloApps")) return QJsonObject{{QStringLiteral("operation"), QStringLiteral("apps")}};
    if (node.kind == QLatin1String("apolloApp"))
        return QJsonObject{{QStringLiteral("operation"), QStringLiteral("envclusters")},
                           {QStringLiteral("appId"), node.database.isEmpty() ? node.object : node.database}};
    if (node.kind == QLatin1String("apolloEnvCluster"))
        return QJsonObject{{QStringLiteral("operation"), QStringLiteral("namespaces")}, {QStringLiteral("appId"), node.database},
                           {QStringLiteral("env"), node.schema}, {QStringLiteral("cluster"), node.key.isEmpty() ? QStringLiteral("default") : node.key}};
    if (node.kind == QLatin1String("apolloNamespace"))
        return QJsonObject{{QStringLiteral("operation"), definition ? QStringLiteral("namespace") : QStringLiteral("items")},
                           {QStringLiteral("appId"), node.database}, {QStringLiteral("env"), node.schema},
                           {QStringLiteral("cluster"), node.key.isEmpty() ? QStringLiteral("default") : node.key},
                           {QStringLiteral("namespaceName"), node.object}};
    if (node.kind == QLatin1String("apolloItem")) {
        QString nsName;
        const QString cluster = parseClusterAndNamespace(node, &nsName);
        return QJsonObject{{QStringLiteral("operation"), QStringLiteral("item")}, {QStringLiteral("appId"), node.database},
                           {QStringLiteral("env"), node.schema}, {QStringLiteral("cluster"), cluster},
                           {QStringLiteral("namespaceName"), nsName},
                           {QStringLiteral("key"), node.tableProperties.value(QStringLiteral("itemKey")).toString().isEmpty() ? node.object : node.tableProperties.value(QStringLiteral("itemKey")).toString()}};
    }
    return QJsonObject{{QStringLiteral("operation"), QStringLiteral("info")}};
}

QJsonObject apolloMutationCommand(const QString &operation, const QString &appId, const QString &env,
                                  const QString &cluster, const QString &namespaceName, const QJsonObject &params) {
    QJsonObject cmd = params;
    cmd.insert(QStringLiteral("operation"), operation);
    if (!appId.isEmpty()) cmd.insert(QStringLiteral("appId"), appId);
    if (!env.isEmpty()) cmd.insert(QStringLiteral("env"), env);
    if (!cluster.isEmpty()) cmd.insert(QStringLiteral("cluster"), cluster);
    if (!namespaceName.isEmpty()) cmd.insert(QStringLiteral("namespaceName"), namespaceName);
    return cmd;
}

QVector<ApolloCommandTemplate> apolloTemplates(const CatalogNode &node) {
    QVector<ApolloCommandTemplate> list;
    const QString appId = node.database.isEmpty() ? QStringLiteral("my-app") : node.database;
    const QString env = node.schema.isEmpty() ? QStringLiteral("DEV") : node.schema;
    if (node.kind == QLatin1String("apolloNamespace") || node.kind == QLatin1String("apolloItem")) {
        QString ns = node.object.isEmpty() ? QStringLiteral("application") : node.object;
        QString cluster = node.key.isEmpty() ? QStringLiteral("default") : node.key;
        if (node.kind == QLatin1String("apolloItem")) cluster = parseClusterAndNamespace(node, &ns);
        list.append({quesail::trText(QStringLiteral("读取命名空间配置项")), apolloMutationCommand(QStringLiteral("items"), appId, env, cluster, ns), false});
        list.append({quesail::trText(QStringLiteral("读取最新已发布版本")), apolloMutationCommand(QStringLiteral("releases"), appId, env, cluster, ns, QJsonObject{{QStringLiteral("latest"), true}}), false});
        list.append({quesail::trText(QStringLiteral("查看在线实例")), apolloMutationCommand(QStringLiteral("instances"), appId, env, cluster, ns), false});
        list.append({quesail::trText(QStringLiteral("新增或更新配置项")), apolloMutationCommand(QStringLiteral("updateItem"), appId, env, cluster, ns,
                     QJsonObject{{QStringLiteral("key"), QStringLiteral("example.key")}, {QStringLiteral("value"), QStringLiteral("value")},
                                 {QStringLiteral("comment"), QString()}, {QStringLiteral("createIfNotExists"), true},
                                 {QStringLiteral("operator"), QStringLiteral("apollo")}}), true});
        list.append({quesail::trText(QStringLiteral("发布命名空间")), apolloMutationCommand(QStringLiteral("publish"), appId, env, cluster, ns,
                     QJsonObject{{QStringLiteral("releaseTitle"), QStringLiteral("release")}, {QStringLiteral("releaseComment"), QString()},
                                 {QStringLiteral("releasedBy"), QStringLiteral("apollo")}}), true});
    } else if (node.kind == QLatin1String("apolloEnvCluster")) {
        list.append({quesail::trText(QStringLiteral("列出命名空间")),
                     apolloMutationCommand(QStringLiteral("namespaces"), appId, env, node.key.isEmpty() ? QStringLiteral("default") : node.key, QString{}), false});
    } else {
        list.append({quesail::trText(QStringLiteral("列出可访问应用")), QJsonObject{{QStringLiteral("operation"), QStringLiteral("apps")}}, false});
    }
    return list;
}

CatalogResult apolloCatalog(Database &service, const ConnectionProfile &profile,
                            const CatalogNode &parent, const Cancellation &cancel) {
    Q_UNUSED(profile);
    CatalogResult catalog;
    const auto run = [&](const QJsonObject &command, QueryLimits limits) {
        return service.execute(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact)), limits, cancel);
    };
    const auto load = [&](const QJsonObject &cmd, QueryLimits limits, QueryResult &res) {
        res = run(cmd, limits);
        catalog.error = res.error;
        catalog.cancelled = res.cancelled;
        catalog.truncated = res.truncated || res.cellTruncated;
        return catalog.error.isEmpty() && !catalog.cancelled;
    };

    QueryResult res;
    if (parent.kind == QLatin1String("apolloApps")) {
        if (!load(QJsonObject{{QStringLiteral("operation"), QStringLiteral("apps")}}, {2000, 4 * 1024 * 1024, 16384}, res)) return catalog;
        for (int i = 0; i < int(res.rows.size()); ++i) {
            const auto &row = res.rows.at(i);
            const QString appId = row.value(0).toString();
            if (appId.isEmpty()) continue;
            CatalogNode child = parent;
            child.kind = QStringLiteral("apolloApp"); child.database = child.object = appId;
            child.name = row.value(1).toString().isEmpty() ? appId : row.value(1).toString(); child.detail = row.value(2).toString(); child.expandable = true;
            catalog.nodes.append(std::move(child));
        }
    } else if (parent.kind == QLatin1String("apolloApp")) {
        if (!load(QJsonObject{{QStringLiteral("operation"), QStringLiteral("envclusters")}, {QStringLiteral("appId"), parent.database}}, {1000, 2 * 1024 * 1024, 8192}, res)) return catalog;
        QSet<QString> seen;
        for (int i = 0; i < int(res.rows.size()); ++i) {
            const QString env = res.rows.at(i).value(0).toString();
            const QString cluster = res.rows.at(i).value(1).toString();
            const QString id = env + QChar(0x1f) + cluster;
            if (env.isEmpty() || cluster.isEmpty() || seen.contains(id)) continue;
            seen.insert(id);
            CatalogNode child = parent;
            child.kind = QStringLiteral("apolloEnvCluster"); child.schema = env; child.key = cluster;
            child.object = env + QStringLiteral("/") + cluster; child.name = env + QStringLiteral(" / ") + cluster;
            child.detail = parent.database; child.expandable = true;
            catalog.nodes.append(std::move(child));
        }
    } else if (parent.kind == QLatin1String("apolloEnvCluster")) {
        if (!load(QJsonObject{{QStringLiteral("operation"), QStringLiteral("namespaces")}, {QStringLiteral("appId"), parent.database},
                              {QStringLiteral("env"), parent.schema}, {QStringLiteral("cluster"), parent.key}}, {1000, 2 * 1024 * 1024, 16384}, res)) return catalog;
        for (int i = 0; i < int(res.rows.size()); ++i) {
            const QString nsName = res.rows.at(i).value(0).toString();
            if (nsName.isEmpty()) continue;
            CatalogNode child = parent;
            child.kind = QStringLiteral("apolloNamespace"); child.object = child.name = nsName;
            child.detail = res.rows.at(i).value(1).toString(); child.expandable = true;
            catalog.nodes.append(std::move(child));
        }
    } else if (parent.kind == QLatin1String("apolloNamespace")) {
        if (!load(QJsonObject{{QStringLiteral("operation"), QStringLiteral("items")}, {QStringLiteral("appId"), parent.database},
                              {QStringLiteral("env"), parent.schema}, {QStringLiteral("cluster"), parent.key},
                              {QStringLiteral("namespaceName"), parent.object}}, {2000, 4 * 1024 * 1024, 32768}, res)) return catalog;
        for (int i = 0; i < int(res.rows.size()); ++i) {
            const QString itemKey = res.rows.at(i).value(0).toString();
            if (itemKey.isEmpty()) continue;
            CatalogNode child = parent;
            child.kind = QStringLiteral("apolloItem"); child.name = child.object = itemKey;
            child.key = parent.key + QChar(0x1f) + parent.object; child.detail = res.rows.at(i).value(2).toString();
            child.expandable = false;
            child.tableProperties.insert(QStringLiteral("appId"), parent.database);
            child.tableProperties.insert(QStringLiteral("env"), parent.schema);
            child.tableProperties.insert(QStringLiteral("cluster"), parent.key);
            child.tableProperties.insert(QStringLiteral("namespaceName"), parent.object);
            child.tableProperties.insert(QStringLiteral("itemKey"), itemKey);
            catalog.nodes.append(std::move(child));
        }
    }
    return catalog;
}

} // namespace quesail
