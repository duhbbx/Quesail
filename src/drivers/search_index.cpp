#include "quesail/search_index.hpp"
#include "collector.hpp"
#include "http_json.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QStringList>
#include <QUrl>

namespace quesail {
namespace {
using native::fail;

bool concreteIndex(const QString& name) {
    static const QRegularExpression pattern(R"(\A[\p{L}\p{N}][\p{L}\p{N}_.-]*\z)");
    return name.toLower()==name && name!="_all" && name.toUtf8().size()<=255 && pattern.match(name).hasMatch();
}

bool validUuid(const QString& uuid) {
    static const QRegularExpression pattern(R"(\A[A-Za-z0-9_-]{8,128}\z)");
    return pattern.match(uuid).hasMatch();
}

bool validIndexOrAlias(const QString& name) {
    static const QRegularExpression pattern(R"(^[\p{L}\p{N}_.-]{1,255}$)");
    return !name.isEmpty() && name != "." && name != ".." && pattern.match(name).hasMatch();
}

bool validDocumentId(const QString& id) {
    if (id.isEmpty() || id.toUtf8().size() > 512) return false;
    for (const QChar ch : id) {
        if (ch == '/' || ch == '?' || ch == '#' || ch.unicode() < 0x20 || ch.unicode() == 0x7f) return false;
    }
    return true;
}

bool validTemplateName(const QString& name) {
    static const QRegularExpression pattern(R"(^[\p{L}\p{N}_.-]{1,255}$)");
    return !name.isEmpty() && name != "." && name != ".." && !name.startsWith('.') && pattern.match(name).hasMatch();
}

bool isReadOnlyRestRequest(const QByteArray& method, const QString& path) {
    if (method == "GET" || method == "HEAD") return true;
    if (method != "POST") return false;
    const auto cleanPath = path.section('?', 0, 0);
    static const QStringList readEndpoints = {
        QStringLiteral("/_search"),
        QStringLiteral("/_count"),
        QStringLiteral("/_msearch"),
        QStringLiteral("/_analyze"),
        QStringLiteral("/_validate/query"),
        QStringLiteral("/_explain")
    };
    for (const auto& suffix : readEndpoints) {
        if (cleanPath == suffix || cleanPath.endsWith(suffix)) return true;
    }
    return false;
}
}

QByteArray searchServiceAuthorization(const QString& user, const QString& password) {
    if (!user.isEmpty()) {
        if (user.contains(':')) fail("搜索服务用户名不能包含冒号。");
        return native::HttpJsonTransport::basicAuth(user,password);
    }
    return password.isEmpty() ? QByteArray{} : "ApiKey " + password.toUtf8();
}

bool isSearchIndexChange(const QString& operation) {
    return operation=="createIndex" || operation=="updateIndexSettings" ||
        operation=="updateIndexMapping" || operation=="deleteIndex";
}

bool isSearchCatalogChange(const QString& operation) {
    return isSearchIndexChange(operation) || operation == "openIndex" || operation == "closeIndex" ||
           operation == "updateAliases" || operation == "putIndexTemplate" ||
           operation == "deleteIndexTemplate" || operation == "reindex";
}

bool isSearchManagementOperation(const QString& operation) {
    return operation == "clusterHealth" || operation == "clusterStats" || operation == "nodes" ||
           operation == "shards" || operation == "indexSettings" || operation == "indexStats" ||
           operation == "indexTemplates" || operation == "openIndex" || operation == "closeIndex" ||
           operation == "refreshIndex" || operation == "flushIndex" || operation == "forcemergeIndex" ||
           operation == "clearIndex" || operation == "reindex" || operation == "updateAliases" ||
           operation == "putIndexTemplate" || operation == "deleteIndexTemplate" ||
           operation == "getDocument" || operation == "indexDocument" || operation == "updateDocument" ||
           operation == "deleteDocument" || operation == "bulk" || operation == "rest";
}

SearchIndexChange searchIndexChange(DatabaseKind driver, bool readOnly, const QJsonObject& command) {
    if (!isSearchService(driver) || readOnly) fail("请选择可管理索引的可写连接。");
    const auto operation = command.value("operation").toString();
    if (!isSearchIndexChange(operation)) fail("不支持此索引操作。");
    SearchIndexChange request;
    request.name = command.value("index").toString();
    if (!concreteIndex(request.name)) fail("请输入具体的用户索引名称，最长 255 字节。");
    request.path = '/' + QUrl::toPercentEncoding(request.name);
    if (operation!="createIndex") {
        request.expectedUuid = command.value("uuid").toString();
        if (!validUuid(request.expectedUuid)) fail("请刷新目录并选择具有 UUID 的索引。");
    }
    if (operation=="deleteIndex") {
        if (command.value("confirm").toString()!=request.name)
            fail("请在 confirm 中输入完整索引名称确认删除。");
        request.method = "DELETE";
        return request;
    }
    const auto body = command.value("body");
    if (!body.isObject()) fail("索引操作需要 JSON 对象作为 body。");
    const auto definition = body.toObject();
    if (operation=="createIndex") {
        for (const auto& key : definition.keys())
            if ((key!="settings" && key!="mappings" && key!="aliases") || !definition.value(key).isObject())
                fail("新建索引的 body 支持 settings、mappings 和 aliases 对象。");
    } else {
        if (definition.isEmpty()) fail("请输入要更新的索引设置或映射。");
        request.path += operation=="updateIndexSettings" ? "/_settings" : "/_mapping";
    }
    request.method = "PUT";
    request.body = QJsonDocument(definition).toJson(QJsonDocument::Compact);
    if (request.body.size()>256*1024) fail("索引定义超过 256 KiB。");
    return request;
}

SearchHttpRequest searchManagementRequest(DatabaseKind driver, bool readOnly, const QJsonObject& command) {
    if (!isSearchService(driver)) fail("请选择 Elasticsearch 或 OpenSearch 连接。");
    const auto operation = command.value("operation").toString();
    SearchHttpRequest request;
    request.refreshesCatalog = isSearchCatalogChange(operation);

    if (operation == "clusterHealth") {
        request.method = "GET";
        request.path = "/_cluster/health";
        request.target = QStringLiteral("cluster");
        return request;
    }
    if (operation == "clusterStats") {
        request.method = "GET";
        request.path = "/_cluster/stats";
        request.target = QStringLiteral("cluster");
        return request;
    }
    if (operation == "nodes") {
        request.method = "GET";
        request.path = "/_cat/nodes?format=json&h=name,ip,node.role,master,heap.percent,ram.percent,cpu,load_1m,disk.used_percent,uptime,version";
        request.target = QStringLiteral("nodes");
        return request;
    }
    if (operation == "shards") {
        const auto index = command.value("index").toString();
        request.method = "GET";
        request.path = "/_cat/shards";
        if (!index.isEmpty()) {
            if (!validIndexOrAlias(index)) fail("请输入有效的索引名称。");
            request.path += '/' + QUrl::toPercentEncoding(index);
        }
        request.path += "?format=json&h=index,shard,prirep,state,docs,store,ip,node,unassigned.reason";
        request.target = index.isEmpty() ? QStringLiteral("shards") : index;
        return request;
    }
    if (operation == "indexSettings") {
        const auto index = command.value("index").toString();
        if (!validIndexOrAlias(index)) fail("请选择一个具体的索引或别名。");
        request.method = "GET";
        request.path = '/' + QUrl::toPercentEncoding(index) + "/_settings?flat_settings=true";
        request.target = index;
        return request;
    }
    if (operation == "indexStats") {
        const auto index = command.value("index").toString();
        if (!index.isEmpty() && !validIndexOrAlias(index)) fail("请输入有效的索引或别名名称。");
        request.method = "GET";
        request.path = index.isEmpty() ? QByteArray("/_stats") : ('/' + QUrl::toPercentEncoding(index) + "/_stats");
        request.target = index.isEmpty() ? QStringLiteral("cluster") : index;
        return request;
    }
    if (operation == "indexTemplates") {
        request.method = "GET";
        request.path = "/_index_template";
        request.target = QStringLiteral("templates");
        return request;
    }

    if (operation == "getDocument") {
        const auto index = command.value("index").toString();
        const auto id = command.value("id").toString();
        if (!validIndexOrAlias(index)) fail("请选择一个具体的索引或别名。");
        if (!validDocumentId(id)) fail("请输入有效的文档 ID。");
        request.method = "GET";
        request.path = '/' + QUrl::toPercentEncoding(index) + "/_doc/" + QUrl::toPercentEncoding(id);
        request.target = index + '/' + id;
        return request;
    }

    if (operation == "rest") {
        const auto method = command.value("method").toString("GET").trimmed().toUpper().toLatin1();
        if (method != "GET" && method != "POST" && method != "PUT" && method != "DELETE" && method != "HEAD")
            fail("REST 请求方法仅支持 GET、POST、PUT、DELETE 和 HEAD。");
        auto path = command.value("path").toString().trimmed();
        if (path.isEmpty()) path = QStringLiteral("/");
        if (!path.startsWith('/')) fail("REST 请求路径必须以 / 开头。");
        for (const QChar ch : path) {
            if (ch.unicode() <= 0x20 || ch.unicode() == 0x7f)
                fail("REST 请求路径不能包含空白或控制字符。");
        }
        const auto cleanPath = path.section('?', 0, 0);
        const auto segments = cleanPath.split('/', Qt::SkipEmptyParts);
        if (segments.contains("..")) fail("REST 请求路径不能包含上级目录跳转。");
        if (readOnly && !isReadOnlyRestRequest(method, path))
            fail("只读连接仅允许执行 GET、HEAD 或只读搜索/分析 REST 请求。");
        request.method = method;
        request.path = path.toUtf8();
        request.target = path;
        request.writes = !isReadOnlyRestRequest(method, path);
        const auto bodyValue = command.value("body");
        if (!bodyValue.isUndefined() && !bodyValue.isNull()) {
            const bool ndjsonEndpoint = cleanPath == QLatin1String("/_bulk") || cleanPath.endsWith(QLatin1String("/_bulk")) ||
                                        cleanPath == QLatin1String("/_msearch") || cleanPath.endsWith(QLatin1String("/_msearch"));
            if (bodyValue.isObject()) {
                request.body = QJsonDocument(bodyValue.toObject()).toJson(QJsonDocument::Compact);
                request.contentType = "application/json";
            } else if (bodyValue.isArray()) {
                request.body = QJsonDocument(bodyValue.toArray()).toJson(QJsonDocument::Compact);
                request.contentType = "application/json";
            } else if (bodyValue.isString()) {
                const auto text = bodyValue.toString();
                if (!text.trimmed().isEmpty()) {
                    request.body = text.toUtf8();
                    if (ndjsonEndpoint) {
                        if (!request.body.endsWith('\n')) request.body.append('\n');
                        request.contentType = "application/x-ndjson";
                    } else {
                        request.contentType = "application/json";
                    }
                }
            } else {
                fail("REST 请求 body 必须为 JSON 对象、数组或文本。");
            }
            if (request.body.size() > 4 * 1024 * 1024) fail("REST 请求体超过 4 MiB。");
        }
        return request;
    }

    if (readOnly) fail("请选择可写入的搜索服务连接。");
    request.writes = true;

    if (operation == "openIndex" || operation == "closeIndex" || operation == "refreshIndex" ||
        operation == "flushIndex" || operation == "forcemergeIndex") {
        const auto index = command.value("index").toString();
        if (!concreteIndex(index)) fail("请输入具体的用户索引名称，最长 255 字节。");
        const auto encoded = QUrl::toPercentEncoding(index);
        request.method = "POST";
        request.target = index;
        if (operation == "openIndex") request.path = '/' + encoded + "/_open";
        else if (operation == "closeIndex") request.path = '/' + encoded + "/_close";
        else if (operation == "refreshIndex") request.path = '/' + encoded + "/_refresh";
        else if (operation == "flushIndex") request.path = '/' + encoded + "/_flush";
        else {
            const int maxSegments = qBound(1, command.value("maxSegments").toInt(1), 100);
            request.path = '/' + encoded + "/_forcemerge?max_num_segments=" + QByteArray::number(maxSegments);
        }
        return request;
    }

    if (operation == "clearIndex") {
        const auto index = command.value("index").toString();
        if (!concreteIndex(index)) fail("请输入具体的用户索引名称，最长 255 字节。");
        const auto uuid = command.value("uuid").toString();
        if (!validUuid(uuid)) fail("请刷新目录并选择具有 UUID 的索引。");
        if (command.value("confirm").toString() != index)
            fail("请在 confirm 中输入完整索引名称确认清空。");
        request.method = "POST";
        request.path = '/' + QUrl::toPercentEncoding(index) + "/_delete_by_query?conflicts=proceed&refresh=true";
        request.contentType = "application/json";
        request.body = R"({"query":{"match_all":{}}})";
        request.target = index;
        request.expectedUuid = uuid;
        request.writes = true;
        return request;
    }

    if (operation == "reindex") {
        const auto body = command.value("body");
        if (!body.isObject()) fail("reindex 操作需要 JSON 对象作为 body。");
        const auto obj = body.toObject();
        if (!obj.value("source").isObject() || !obj.value("dest").isObject())
            fail("reindex 的 body 必须包含 source 和 dest 对象。");
        request.method = "POST";
        request.path = "/_reindex";
        request.contentType = "application/json";
        request.body = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        if (request.body.size() > 256 * 1024) fail("reindex 请求定义超过 256 KiB。");
        request.target = obj.value("dest").toObject().value("index").toString();
        return request;
    }

    if (operation == "updateAliases") {
        const auto body = command.value("body");
        if (!body.isObject()) fail("updateAliases 操作需要 JSON 对象作为 body。");
        const auto actions = body.toObject().value("actions");
        if (!actions.isArray() || actions.toArray().isEmpty())
            fail("别名操作需要非空的 actions 数组。");
        request.method = "POST";
        request.path = "/_aliases";
        request.contentType = "application/json";
        request.body = QJsonDocument(body.toObject()).toJson(QJsonDocument::Compact);
        if (request.body.size() > 256 * 1024) fail("别名变更定义超过 256 KiB。");
        request.target = QStringLiteral("aliases");
        return request;
    }

    if (operation == "putIndexTemplate" || operation == "deleteIndexTemplate") {
        const auto name = command.value("name").toString();
        if (!validTemplateName(name)) fail("请输入有效的索引模板名称。");
        request.target = name;
        request.path = "/_index_template/" + QUrl::toPercentEncoding(name);
        if (operation == "deleteIndexTemplate") {
            if (command.value("confirm").toString() != name)
                fail("请在 confirm 中输入完整模板名称确认删除。");
            request.method = "DELETE";
            return request;
        }
        const auto body = command.value("body");
        if (!body.isObject() || body.toObject().isEmpty())
            fail("索引模板定义需要非空 JSON 对象作为 body。");
        request.method = "PUT";
        request.contentType = "application/json";
        request.body = QJsonDocument(body.toObject()).toJson(QJsonDocument::Compact);
        if (request.body.size() > 256 * 1024) fail("索引模板定义超过 256 KiB。");
        return request;
    }

    if (operation == "indexDocument") {
        const auto index = command.value("index").toString();
        if (!concreteIndex(index)) fail("请输入具体的用户索引名称，最长 255 字节。");
        const auto id = command.value("id").toString();
        if (!id.isEmpty() && !validDocumentId(id)) fail("请输入有效的文档 ID。");
        const auto body = command.value("body");
        if (!body.isObject()) fail("文档内容需要 JSON 对象作为 body。");
        request.contentType = "application/json";
        request.body = QJsonDocument(body.toObject()).toJson(QJsonDocument::Compact);
        if (request.body.size() > 4 * 1024 * 1024) fail("单个文档内容超过 4 MiB。");
        request.method = id.isEmpty() ? QByteArray("POST") : QByteArray("PUT");
        request.path = '/' + QUrl::toPercentEncoding(index) + "/_doc" +
                       (id.isEmpty() ? QByteArray{} : ('/' + QUrl::toPercentEncoding(id))) + "?refresh=wait_for";
        request.target = id.isEmpty() ? index : (index + '/' + id);
        return request;
    }

    if (operation == "updateDocument") {
        const auto index = command.value("index").toString();
        const auto id = command.value("id").toString();
        if (!concreteIndex(index)) fail("请输入具体的用户索引名称，最长 255 字节。");
        if (!validDocumentId(id)) fail("更新文档需要提供有效的文档 ID。");
        const auto body = command.value("body");
        if (!body.isObject()) fail("更新文档需要 JSON 对象作为 body。");
        const auto obj = body.toObject();
        if (!obj.contains("doc") && !obj.contains("script"))
            fail("更新文档的 body 需要包含 doc 或 script。");
        request.method = "POST";
        request.path = '/' + QUrl::toPercentEncoding(index) + "/_update/" + QUrl::toPercentEncoding(id) + "?refresh=wait_for";
        request.contentType = "application/json";
        request.body = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        if (request.body.size() > 4 * 1024 * 1024) fail("文档更新内容超过 4 MiB。");
        request.target = index + '/' + id;
        return request;
    }

    if (operation == "deleteDocument") {
        const auto index = command.value("index").toString();
        const auto id = command.value("id").toString();
        if (!concreteIndex(index)) fail("请输入具体的用户索引名称，最长 255 字节。");
        if (!validDocumentId(id)) fail("删除文档需要提供有效的文档 ID。");
        request.method = "DELETE";
        request.path = '/' + QUrl::toPercentEncoding(index) + "/_doc/" + QUrl::toPercentEncoding(id) + "?refresh=wait_for";
        request.target = index + '/' + id;
        return request;
    }

    if (operation == "bulk") {
        const auto index = command.value("index").toString();
        if (!index.isEmpty() && !concreteIndex(index)) fail("默认索引名称无效或为系统索引。");
        QByteArray ndjson;
        if (command.value("ndjson").isString()) {
            const auto lines = command.value("ndjson").toString().split('\n');
            int nonEmpty = 0;
            for (const auto& rawLine : lines) {
                const auto trimmed = rawLine.trimmed();
                if (trimmed.isEmpty()) continue;
                ++nonEmpty;
                if (nonEmpty > 5000) fail("Bulk 单次操作行数不能超过 5000 行。");
                const auto parsed = QJsonDocument::fromJson(trimmed.toUtf8());
                if (!parsed.isObject()) fail("Bulk NDJSON 的每一行必须是合法的 JSON 对象。");
                ndjson.append(parsed.toJson(QJsonDocument::Compact));
                ndjson.append('\n');
            }
            if (nonEmpty == 0) fail("Bulk 内容不能为空。");
        } else if (command.value("actions").isArray()) {
            const auto actions = command.value("actions").toArray();
            if (actions.isEmpty() || actions.size() > 2500)
                fail("Bulk actions 数组需要 1 到 2500 条操作。");
            for (const auto& entryVal : actions) {
                if (!entryVal.isObject()) fail("Bulk actions 的每一项必须是 JSON 对象。");
                const auto entry = entryVal.toObject();
                const auto act = entry.value("action").toString("index");
                if (act != "index" && act != "create" && act != "update" && act != "delete")
                    fail("Bulk action 仅支持 index、create、update 和 delete。");
                QJsonObject metaBody;
                const auto itemIndex = entry.value("index").toString();
                if (!itemIndex.isEmpty()) {
                    if (!concreteIndex(itemIndex)) fail("Bulk 条目索引名称无效。");
                    metaBody["_index"] = itemIndex;
                } else if (index.isEmpty()) {
                    fail("Bulk 操作需要指定默认索引或每条动作中的 index。");
                }
                const auto itemId = entry.value("id").toString();
                if (!itemId.isEmpty()) {
                    if (!validDocumentId(itemId)) fail("Bulk 条目文档 ID 无效。");
                    metaBody["_id"] = itemId;
                } else if (act == "update" || act == "delete") {
                    fail("Bulk update 与 delete 操作必须指定文档 id。");
                }
                QJsonObject metaLine{{act, metaBody}};
                ndjson.append(QJsonDocument(metaLine).toJson(QJsonDocument::Compact));
                ndjson.append('\n');
                if (act != "delete") {
                    if (!entry.value("doc").isObject())
                        fail("Bulk index、create 和 update 操作需要 doc JSON 对象。");
                    const auto payload = act == "update"
                        ? QJsonObject{{"doc", entry.value("doc").toObject()}}
                        : entry.value("doc").toObject();
                    ndjson.append(QJsonDocument(payload).toJson(QJsonDocument::Compact));
                    ndjson.append('\n');
                }
            }
        } else {
            fail("Bulk 操作需要 ndjson 文本或 actions 数组。");
        }
        if (ndjson.size() > 4 * 1024 * 1024) fail("Bulk 请求体积超过 4 MiB。");
        QByteArray refreshQuery = "?refresh=wait_for";
        if (command.contains(QLatin1String("refresh"))) {
            const auto refresh = command.value(QLatin1String("refresh")).toString(QStringLiteral("wait_for")).trimmed();
            if (refresh != QLatin1String("wait_for") && refresh != QLatin1String("true") && refresh != QLatin1String("false"))
                fail("Bulk refresh 参数仅支持 wait_for、true 或 false。");
            refreshQuery = "?refresh=" + refresh.toUtf8();
        }
        request.method = "POST";
        request.path = (index.isEmpty() ? QByteArray("/_bulk") : ('/' + QUrl::toPercentEncoding(index) + "/_bulk")) + refreshQuery;
        request.contentType = "application/x-ndjson";
        request.body = std::move(ndjson);
        request.target = index.isEmpty() ? QStringLiteral("_bulk") : index;
        return request;
    }

    fail("不支持的搜索服务命令操作。");
}

QString searchIndexUuid(const QString& name, const QJsonObject& settings) {
    if (!concreteIndex(name) || settings.size()!=1 || !settings.contains(name)) return {};
    const auto index = settings.value(name).toObject().value("settings").toObject();
    const auto flat = index.value("index.uuid").toString();
    const auto uuid = flat.isEmpty() ? index.value("index").toObject().value("uuid").toString() : flat;
    return validUuid(uuid) ? uuid : QString{};
}
}
