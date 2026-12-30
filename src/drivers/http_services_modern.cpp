// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "http_services_modern.hpp"
#include "http_json.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUrl>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;
using Auth = HttpServiceAuth;

const QVector<HttpServiceInfo> kModernServices{
    {K::SurrealDb, "surrealdb", "SurrealDB", 8000, Auth::Basic,
     "https://surrealdb.com/docs/surrealdb/integration/http", "命名空间 / 数据库："},
    {K::Pinecone, "pinecone", "Pinecone", 443, Auth::ApiKey,
     "https://docs.pinecone.io/reference/api/introduction", "索引 Host / 命名空间："},
    {K::Typesense, "typesense", "Typesense", 8108, Auth::ApiKey,
     "https://typesense.org/docs/api/", ""},
    {K::ArangoDb, "arangodb", "ArangoDB", 8529, Auth::Basic,
     "https://docs.arangodb.com/stable/develop/http-api/", "数据库："},
    {K::HugeGraph, "hugegraph", "Apache HugeGraph", 8080, Auth::Basic,
     "https://hugegraph.apache.org/docs/clients/restful-api/", "图名称："},
    {K::HashiCorpVault, "vault", "HashiCorp Vault", 8200, Auth::Bearer,
     "https://developer.hashicorp.com/vault/api-docs", "KV 挂载路径："}
};

QByteArray jsonCompact(const QJsonObject &obj) {
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

QByteArray urlEnc(const QString &s) {
    return QUrl::toPercentEncoding(s);
}

QueryResult jsonObjectsToTable(const QJsonArray &arr, const QueryLimits &limits) {
    QueryResult r;
    QVector<QJsonObject> objs;
    QStringList cols;
    QSet<QString> seen;
    const int maxRows = qMax(1, limits.maxRows);
    for (const auto &v : arr) {
        if (int(objs.size()) >= maxRows) { r.truncated = true; break; }
        if (v.isObject()) {
            const QJsonObject o = v.toObject();
            for (auto it = o.constBegin(); it != o.constEnd(); ++it) {
                if (!seen.contains(it.key())) {
                    seen.insert(it.key());
                    cols << it.key();
                }
            }
            objs.append(o);
        } else {
            if (!seen.contains(QStringLiteral("value"))) {
                seen.insert(QStringLiteral("value"));
                cols << QStringLiteral("value");
            }
            objs.append(QJsonObject{{QStringLiteral("value"), v}});
        }
    }
    r.columns = cols;
    for (const auto &o : objs) {
        QVector<QVariant> row;
        row.reserve(int(cols.size()));
        for (const QString &c : cols) {
            const auto val = o.value(c);
            if (val.isObject() || val.isArray())
                row.append(QString::fromUtf8((val.isObject() ? QJsonDocument(val.toObject()) : QJsonDocument(val.toArray())).toJson(QJsonDocument::Compact)));
            else
                row.append(val.toVariant());
        }
        r.rows.append(std::move(row));
    }
    return r;
}

class ModernHttpDatabase final : public Database {
public:
    ModernHttpDatabase(const HttpServiceInfo &info, const ConnectionProfile &profile)
        : info_(info), profile_(profile), transport_(profile), timeoutMs_(qMax(2000, profile.advanced.connectTimeout * 1000)) {
        if (info_.kind == K::Typesense && !profile.password.isEmpty()) {
            headers_.append({QByteArrayLiteral("X-TYPESENSE-API-KEY"), profile.password.toUtf8()});
        } else if (info_.kind == K::Pinecone && !profile.password.isEmpty()) {
            headers_.append({QByteArrayLiteral("Api-Key"), profile.password.toUtf8()});
        } else if (info_.kind == K::HashiCorpVault && !profile.password.isEmpty()) {
            // Never log Vault tokens.
            headers_.append({QByteArrayLiteral("X-Vault-Token"), profile.password.toUtf8()});
        } else if (info_.auth == Auth::Basic && !profile.user.isEmpty()) {
            headers_.append({QByteArrayLiteral("Authorization"),
                             native::HttpJsonTransport::basicAuth(profile.user, profile.password)});
        }
        if (info_.kind == K::SurrealDb) {
            const QStringList parts = profile.database.split(QLatin1Char('/'), Qt::SkipEmptyParts);
            surrealNs_ = parts.size() >= 1 ? parts.at(0).trimmed() : QStringLiteral("main");
            surrealDb_ = parts.size() >= 2 ? parts.at(1).trimmed() : QStringLiteral("main");
            headers_.append({QByteArrayLiteral("NS"), surrealNs_.toUtf8()});
            headers_.append({QByteArrayLiteral("DB"), surrealDb_.toUtf8()});
            headers_.append({QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json")});
        }
        version_ = detectVersion({});
    }

    QString serverVersion() override { return version_; }
    bool healthy() const override { return true; }
    QStringList tables() override { return listCatalog({}); }

    QueryResult execute(const QString &raw, QueryLimits limits, const Cancellation &cancel) override {
        const QString cmd = raw.trimmed();
        if (cmd.isEmpty()) {
            QueryResult r;
            r.error = quesail::trText(QStringLiteral("请输入查询语句或命令"));
            return r;
        }
        switch (info_.kind) {
        case K::SurrealDb: return execSurreal(cmd, limits, cancel);
        case K::Pinecone: return execPinecone(cmd, limits, cancel);
        case K::Typesense: return execTypesense(cmd, limits, cancel);
        case K::ArangoDb: return execArango(cmd, limits, cancel);
        case K::HugeGraph: return execHugeGraph(cmd, limits, cancel);
        case K::HashiCorpVault: return execVault(cmd, limits, cancel);
        default: break;
        }
        QueryResult r;
        r.error = quesail::trText(QStringLiteral("不支持的 HTTP 服务类型"));
        return r;
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        CatalogResult out;
        if (parent.kind == QLatin1String("connection")) {
            for (const QString &item : listCatalog(cancel)) {
                CatalogNode n = parent;
                n.kind = QStringLiteral("table");
                n.object = n.name = item;
                n.expandable = false;
                out.nodes.append(std::move(n));
            }
        }
        return out;
    }

private:
    const HttpServiceInfo &info_;
    ConnectionProfile profile_;
    native::HttpJsonTransport transport_;
    native::HttpHeaders headers_;
    int timeoutMs_ = 8000;
    QString version_;
    QString surrealNs_;
    QString surrealDb_;

    native::HttpResponse call(const QByteArray &method, const QByteArray &target, const QByteArray &body,
                              const native::HttpHeaders &extra, const Cancellation &cancel) {
        native::HttpHeaders merged = headers_;
        for (const auto &h : extra) merged.append(h);
        return transport_.request(method, target, body, merged, cancel, timeoutMs_);
    }

    QString detectVersion(const Cancellation &cancel) {
        if (info_.kind == K::SurrealDb) {
            const auto r = call("GET", "/version", {}, {}, cancel);
            if (r.status == 200) return QString::fromUtf8(r.body).trimmed();
            const auto h = call("GET", "/health", {}, {}, cancel);
            if (h.status == 200) return QStringLiteral("SurrealDB");
            throw std::runtime_error(quesail::trText(QStringLiteral("SurrealDB 返回 HTTP %1")).arg(h.status).toStdString());
        }
        if (info_.kind == K::Pinecone) {
            const auto r = call("GET", "/describe_index_stats", {}, {}, cancel);
            if (r.status == 200) return QStringLiteral("Pinecone Index");
            const auto i = call("GET", "/indexes", {}, {}, cancel);
            if (i.status == 200) return QStringLiteral("Pinecone Control Plane");
            throw std::runtime_error(quesail::trText(QStringLiteral("Pinecone 返回 HTTP %1")).arg(i.status).toStdString());
        }
        if (info_.kind == K::Typesense) {
            const auto r = call("GET", "/health", {}, {}, cancel);
            if (r.status == 200) return QStringLiteral("Typesense");
            throw std::runtime_error(quesail::trText(QStringLiteral("Typesense 返回 HTTP %1")).arg(r.status).toStdString());
        }
        if (info_.kind == K::ArangoDb) {
            const auto r = call("GET", "/_api/version", {}, {}, cancel);
            if (r.status == 200) {
                const auto o = QJsonDocument::fromJson(r.body).object();
                return QStringLiteral("ArangoDB %1").arg(o.value(QStringLiteral("version")).toString());
            }
            throw std::runtime_error(quesail::trText(QStringLiteral("ArangoDB 返回 HTTP %1")).arg(r.status).toStdString());
        }
        if (info_.kind == K::HugeGraph) {
            const auto r = call("GET", "/versions", {}, {}, cancel);
            if (r.status == 200) {
                const auto ver = QJsonDocument::fromJson(r.body).object().value(QStringLiteral("versions")).toObject().value(QStringLiteral("version")).toString();
                return ver.isEmpty() ? QStringLiteral("HugeGraph") : QStringLiteral("HugeGraph %1").arg(ver);
            }
            throw std::runtime_error(quesail::trText(QStringLiteral("HugeGraph 返回 HTTP %1")).arg(r.status).toStdString());
        }
        if (info_.kind == K::HashiCorpVault) {
            const auto r = call("GET", "/v1/sys/health", {}, {}, cancel);
            if (r.status == 200 || r.status == 429 || r.status == 472 || r.status == 473) {
                const auto o = QJsonDocument::fromJson(r.body).object();
                return QStringLiteral("Vault %1").arg(o.value(QStringLiteral("version")).toString());
            }
            throw std::runtime_error(quesail::trText(QStringLiteral("HashiCorp Vault 返回 HTTP %1")).arg(r.status).toStdString());
        }
        return QString::fromLatin1(info_.name);
    }

    QStringList listCatalog(const Cancellation &cancel) {
        QStringList items;
        if (info_.kind == K::SurrealDb) {
            const auto r = execSurreal(QStringLiteral("INFO FOR DB;"), {200, 1024 * 1024, 4096}, cancel);
            if (!r.rows.isEmpty()) {
                for (const QString &col : r.columns) items << col;
            }
        } else if (info_.kind == K::Pinecone) {
            const auto resp = call("GET", "/indexes", {}, {}, cancel);
            if (resp.status == 200) {
                for (const auto &v : QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("indexes")).toArray())
                    items << v.toObject().value(QStringLiteral("name")).toString();
            }
        } else if (info_.kind == K::Typesense) {
            const auto resp = call("GET", "/collections", {}, {}, cancel);
            if (resp.status == 200) {
                for (const auto &v : QJsonDocument::fromJson(resp.body).array())
                    items << v.toObject().value(QStringLiteral("name")).toString();
            }
        } else if (info_.kind == K::ArangoDb) {
            const QString db = profile_.database.trimmed().isEmpty() ? QStringLiteral("_system") : profile_.database.trimmed();
            const auto resp = call("GET", "/_db/" + urlEnc(db) + "/_api/collection?excludeSystem=true", {}, {}, cancel);
            if (resp.status == 200) {
                for (const auto &v : QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("result")).toArray())
                    items << v.toObject().value(QStringLiteral("name")).toString();
            }
        } else if (info_.kind == K::HugeGraph) {
            const auto resp = call("GET", "/graphs", {}, {}, cancel);
            if (resp.status == 200) {
                for (const auto &v : QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("graphs")).toArray())
                    items << v.toString();
            }
        } else if (info_.kind == K::HashiCorpVault) {
            const QString mount = profile_.database.trimmed().isEmpty() ? QStringLiteral("secret") : profile_.database.trimmed();
            const auto resp = call("GET", "/v1/" + urlEnc(mount) + "/metadata/?list=true", {}, {}, cancel);
            if (resp.status == 200) {
                for (const auto &v : QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("data")).toObject().value(QStringLiteral("keys")).toArray())
                    items << v.toString();
            }
        }
        return items;
    }

    QueryResult execSurreal(const QString &sql, const QueryLimits &limits, const Cancellation &cancel) {
        const auto resp = call("POST", "/sql", sql.toUtf8(),
                               {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("text/plain; charset=utf-8")}}, cancel);
        if (resp.cancelled) { QueryResult r; r.cancelled = true; return r; }
        if (resp.status != 200) {
            QueryResult r;
            r.error = QStringLiteral("SurrealDB HTTP %1: %2").arg(resp.status).arg(QString::fromUtf8(resp.body.left(512)));
            return r;
        }
        return parseSurrealSqlResponse(resp.body, limits);
    }

    QueryResult execPinecone(const QString &cmd, const QueryLimits &limits, const Cancellation &cancel) {
        const QJsonObject obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
        const QString op = obj.value(QStringLiteral("operation")).toString().toLower();
        if (op == QLatin1String("indexes") || cmd.compare(QStringLiteral("INDEXES"), Qt::CaseInsensitive) == 0) {
            const auto resp = call("GET", "/indexes", {}, {}, cancel);
            if (resp.status != 200) { QueryResult r; r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
            return jsonObjectsToTable(QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("indexes")).toArray(), limits);
        }
        if (op == QLatin1String("query")) {
            const auto resp = call("POST", "/query", jsonCompact(obj.value(QStringLiteral("body")).toObject()),
                                   {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")}}, cancel);
            if (resp.status != 200) { QueryResult r; r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
            return parsePineconeQueryResponse(resp.body, limits);
        }
        const auto resp = call("GET", "/describe_index_stats", {}, {}, cancel);
        if (resp.status != 200) { QueryResult r; r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
        QueryResult r;
        r.columns = QStringList{QStringLiteral("stats_json")};
        r.rows.append(QVector<QVariant>{QString::fromUtf8(resp.body)});
        return r;
    }

    QueryResult execTypesense(const QString &cmd, const QueryLimits &limits, const Cancellation &cancel) {
        const QJsonObject obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
        const QString op = obj.value(QStringLiteral("operation")).toString().toLower();
        if (op == QLatin1String("collections") || cmd.compare(QStringLiteral("COLLECTIONS"), Qt::CaseInsensitive) == 0) {
            const auto resp = call("GET", "/collections", {}, {}, cancel);
            if (resp.status != 200) { QueryResult r; r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
            return jsonObjectsToTable(QJsonDocument::fromJson(resp.body).array(), limits);
        }
        const QString col = obj.value(QStringLiteral("collection")).toString(obj.value(QStringLiteral("index")).toString());
        const QString q = obj.value(QStringLiteral("q")).toString(QStringLiteral("*"));
        const QString queryBy = obj.value(QStringLiteral("query_by")).toString();
        QByteArray target = "/collections/" + urlEnc(col) + "/documents/search?q=" + urlEnc(q);
        if (!queryBy.isEmpty()) target += "&query_by=" + urlEnc(queryBy);
        const auto resp = call("GET", target, {}, {}, cancel);
        if (resp.status != 200) { QueryResult r; r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
        return parseTypesenseSearchResponse(resp.body, limits);
    }

    QueryResult execArango(const QString &aql, const QueryLimits &limits, const Cancellation &cancel) {
        const QString db = profile_.database.trimmed().isEmpty() ? QStringLiteral("_system") : profile_.database.trimmed();
        const int batch = qBound(1, limits.maxRows, 1000);
        const QByteArray payload = jsonCompact(QJsonObject{{QStringLiteral("query"), aql}, {QStringLiteral("batchSize"), batch}});
        const auto resp = call("POST", "/_db/" + urlEnc(db) + "/_api/cursor", payload,
                               {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")}}, cancel);
        if (resp.cancelled) { QueryResult r; r.cancelled = true; return r; }
        if (resp.status != 200 && resp.status != 201) {
            QueryResult r;
            r.error = QStringLiteral("ArangoDB HTTP %1: %2").arg(resp.status).arg(QString::fromUtf8(resp.body.left(512)));
            return r;
        }
        bool hasMore = false;
        QString cursorId;
        QueryResult r = parseArangoCursorResponse(resp.body, limits, &hasMore, &cursorId);
        if (hasMore && !cursorId.isEmpty()) {
            r.truncated = true;
            // Clean up server cursor to avoid leaks.
            call("DELETE", "/_db/" + urlEnc(db) + "/_api/cursor/" + urlEnc(cursorId), {}, {}, cancel);
        }
        return r;
    }

    QueryResult execHugeGraph(const QString &gremlin, const QueryLimits &limits, const Cancellation &cancel) {
        const QString graph = profile_.database.trimmed().isEmpty() ? QStringLiteral("hugegraph") : profile_.database.trimmed();
        const QByteArray target = "/gremlin?gremlin=" + urlEnc(graph + "." + gremlin);
        const auto resp = call("GET", target, {}, {}, cancel);
        if (resp.cancelled) { QueryResult r; r.cancelled = true; return r; }
        if (resp.status != 200) {
            QueryResult r;
            r.error = QStringLiteral("HugeGraph HTTP %1: %2").arg(resp.status).arg(QString::fromUtf8(resp.body.left(512)));
            return r;
        }
        return parseHugeGraphGremlinResponse(resp.body, limits);
    }

    QueryResult execVault(const QString &cmd, const QueryLimits &limits, const Cancellation &cancel) {
        Q_UNUSED(limits);
        const QString mount = profile_.database.trimmed().isEmpty() ? QStringLiteral("secret") : profile_.database.trimmed();
        if (cmd.startsWith(QLatin1Char('{'))) {
            const QJsonObject obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
            const QString op = obj.value(QStringLiteral("operation")).toString().toLower();
            const QString path = obj.value(QStringLiteral("prefix")).toString(obj.value(QStringLiteral("key")).toString());
            if (op == QLatin1String("list")) {
                const auto resp = call("GET", "/v1/" + urlEnc(mount) + "/metadata/" + path.toUtf8() + "?list=true", {}, {}, cancel);
                if (resp.status != 200) { QueryResult r; r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
                QueryResult r;
                r.columns = QStringList{QStringLiteral("key")};
                for (const auto &v : QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("data")).toObject().value(QStringLiteral("keys")).toArray())
                    r.rows.append(QVector<QVariant>{v.toString()});
                return r;
            }
            if (op == QLatin1String("get")) {
                const auto resp = call("GET", "/v1/" + urlEnc(mount) + "/data/" + path.toUtf8(), {}, {}, cancel);
                if (resp.status != 200) { QueryResult r; r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
                return parseVaultKvDataResponse(resp.body);
            }
            if (op == QLatin1String("put")) {
                const QJsonObject dataObj = QJsonDocument::fromJson(obj.value(QStringLiteral("value")).toString().toUtf8()).object();
                const QByteArray payload = jsonCompact(QJsonObject{{QStringLiteral("data"), dataObj}});
                const auto resp = call("POST", "/v1/" + urlEnc(mount) + "/data/" + path.toUtf8(), payload,
                                       {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")}}, cancel);
                QueryResult r;
                if (resp.status != 200 && resp.status != 204) r.error = QStringLiteral("HTTP %1").arg(resp.status);
                else { r.columns = QStringList{QStringLiteral("result")}; r.rows.append(QVector<QVariant>{QStringLiteral("OK")}); }
                return r;
            }
        }
        const auto resp = call("GET", "/v1/" + urlEnc(mount) + "/data/" + cmd.toUtf8(), {}, {}, cancel);
        if (resp.status != 200) { QueryResult r; r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
        return parseVaultKvDataResponse(resp.body);
    }
};

} // namespace

const QVector<HttpServiceInfo> &modernHttpServiceInfos() {
    return kModernServices;
}

bool validateModernHttpService(const ConnectionProfile &profile) {
    for (const auto &info : kModernServices) {
        if (info.kind == profile.driver) {
            if (profile.host.trimmed().isEmpty() || profile.port < 1 || profile.port > 65535)
                throw std::runtime_error(quesail::trText(QStringLiteral("%1 需要有效的 HTTP(S) 主机和端口")).arg(QString::fromLatin1(info.name)).toStdString());
            return true;
        }
    }
    return false;
}

std::unique_ptr<Database> tryConnectModernHttpService(const ConnectionProfile &profile) {
    for (const auto &info : kModernServices) {
        if (info.kind == profile.driver)
            return std::make_unique<ModernHttpDatabase>(info, profile);
    }
    return nullptr;
}

QueryResult parseSurrealSqlResponse(const QByteArray &json, const QueryLimits &limits) {
    QueryResult r;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isArray()) { r.error = QStringLiteral("SurrealDB 响应格式无效"); return r; }
    const QJsonArray arr = doc.array();
    if (arr.isEmpty()) return r;
    const QJsonObject last = arr.last().toObject();
    if (last.value(QStringLiteral("status")).toString() != QLatin1String("OK")) {
        r.error = last.value(QStringLiteral("result")).toString(QStringLiteral("SurrealDB 查询失败"));
        return r;
    }
    const QJsonValue result = last.value(QStringLiteral("result"));
    if (result.isArray()) return jsonObjectsToTable(result.toArray(), limits);
    if (result.isObject()) return jsonObjectsToTable(QJsonArray{result.toObject()}, limits);
    r.columns = QStringList{QStringLiteral("result")};
    r.rows.append(QVector<QVariant>{result.toVariant()});
    return r;
}

QueryResult parsePineconeQueryResponse(const QByteArray &json, const QueryLimits &limits) {
    const QJsonArray matches = QJsonDocument::fromJson(json).object().value(QStringLiteral("matches")).toArray();
    QueryResult r;
    r.columns = QStringList{QStringLiteral("id"), QStringLiteral("score"), QStringLiteral("metadata")};
    const int maxRows = qMax(1, limits.maxRows);
    for (const auto &m : matches) {
        if (int(r.rows.size()) >= maxRows) { r.truncated = true; break; }
        const QJsonObject o = m.toObject();
        r.rows.append(QVector<QVariant>{o.value(QStringLiteral("id")).toString(),
                                   o.value(QStringLiteral("score")).toDouble(),
                                   QString::fromUtf8(QJsonDocument(o.value(QStringLiteral("metadata")).toObject()).toJson(QJsonDocument::Compact))});
    }
    return r;
}

QueryResult parseTypesenseSearchResponse(const QByteArray &json, const QueryLimits &limits) {
    QJsonArray docs;
    for (const auto &h : QJsonDocument::fromJson(json).object().value(QStringLiteral("hits")).toArray())
        docs.append(h.toObject().value(QStringLiteral("document")).toObject());
    return jsonObjectsToTable(docs, limits);
}

QueryResult parseArangoCursorResponse(const QByteArray &json, const QueryLimits &limits, bool *hasMoreOut, QString *cursorIdOut) {
    const QJsonObject obj = QJsonDocument::fromJson(json).object();
    if (hasMoreOut) *hasMoreOut = obj.value(QStringLiteral("hasMore")).toBool(false);
    if (cursorIdOut) *cursorIdOut = obj.value(QStringLiteral("id")).toString();
    return jsonObjectsToTable(obj.value(QStringLiteral("result")).toArray(), limits);
}

QueryResult parseHugeGraphGremlinResponse(const QByteArray &json, const QueryLimits &limits) {
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    const QJsonArray data = root.value(QStringLiteral("result")).toObject().value(QStringLiteral("data")).toArray();
    return jsonObjectsToTable(data, limits);
}

QueryResult parseVaultKvDataResponse(const QByteArray &json) {
    QueryResult r;
    r.columns = QStringList{QStringLiteral("key"), QStringLiteral("value")};
    const QJsonObject data = QJsonDocument::fromJson(json).object()
                                 .value(QStringLiteral("data")).toObject()
                                 .value(QStringLiteral("data")).toObject();
    for (auto it = data.constBegin(); it != data.constEnd(); ++it) {
        r.rows.append(QVector<QVariant>{it.key(), it.value().toVariant().toString()});
    }
    return r;
}

} // namespace quesail
