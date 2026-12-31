// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/search_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

bool hasControlChars(const QString &text, bool allowNewlines = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

QString shellSingleQuote(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

QString jsonToCompactString(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString jsonToPrettyString(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

double jsonDouble(const QJsonValue &val, double fallback = 0.0) {
    if (val.isDouble()) {
        const double d = val.toDouble(fallback);
        return std::isfinite(d) ? d : fallback;
    }
    if (val.isString()) {
        bool ok = false;
        const double d = val.toString().trimmed().toDouble(&ok);
        return (ok && std::isfinite(d)) ? d : fallback;
    }
    return fallback;
}

qint64 jsonInt64(const QJsonValue &val, qint64 fallback = 0) {
    if (val.isString()) {
        bool ok = false;
        const qint64 n = val.toString().trimmed().toLongLong(&ok);
        if (ok)
            return n;
    }
    return jsonInteger(val, fallback);
}

QByteArray encodePathSegment(const QString &segment) {
    return QUrl::toPercentEncoding(segment);
}

QString urlPathSegment(const QString &segment) {
    return QString::fromLatin1(encodePathSegment(segment));
}

void ensureSearchEngine(SearchDbaEngine engine, bool allowSolr, bool allowMeili, const QString &feature) {
    if (engine == SearchDbaEngine::Solr && !allowSolr) {
        throw std::runtime_error(
            trText(QStringLiteral("Apache Solr 不支持 %1，请使用 Solr Admin 或集合管理接口"))
                .arg(feature)
                .toStdString());
    }
    if (engine == SearchDbaEngine::Meilisearch && !allowMeili) {
        throw std::runtime_error(
            trText(QStringLiteral("Meilisearch 不支持 %1"))
                .arg(feature)
                .toStdString());
    }
}

QJsonDocument parseJsonStrict(const QByteArray &raw, const QString &context) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        throw std::runtime_error(
            trText(QStringLiteral("解析 %1 响应 JSON 失败：%2"))
                .arg(context, err.errorString())
                .toStdString());
    }
    return doc;
}

QString formatByteRate(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression re(R"re(^[0-9]+(?:\.[0-9]+)?(?:b|kb|mb|gb|tb)$)re",
                                       QRegularExpression::CaseInsensitiveOption);
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 格式无效（示例：40mb、100mb、1gb）"))
                .arg(label)
                .toStdString());
    }
    return trimmed.toLower();
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Selection & Validation
// ---------------------------------------------------------------------------

SearchDbaEngine SearchDbaResolveEngine(DatabaseKind kind) {
    static constexpr struct { DatabaseKind kind; SearchDbaEngine engine; } kTable[] = {
        {DatabaseKind::OpenSearch, SearchDbaEngine::OpenSearch},
        {DatabaseKind::Easysearch, SearchDbaEngine::Easysearch},
        {DatabaseKind::Solr, SearchDbaEngine::Solr},
        {DatabaseKind::Meilisearch, SearchDbaEngine::Meilisearch},
    };
    for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
        if (kTable[i].kind == kind)
            return kTable[i].engine;
    }
    return SearchDbaEngine::Elasticsearch;
}

bool SearchDbaSupportsLiveRest(DatabaseKind kind) {
    return kind == DatabaseKind::Elasticsearch ||
           kind == DatabaseKind::OpenSearch ||
           kind == DatabaseKind::Easysearch;
}

QString SearchDbaEngineLabel(SearchDbaEngine engine) {
    switch (engine) {
    case SearchDbaEngine::OpenSearch:
        return QStringLiteral("OpenSearch");
    case SearchDbaEngine::Easysearch:
        return QStringLiteral("Easysearch");
    case SearchDbaEngine::Solr:
        return QStringLiteral("Apache Solr");
    case SearchDbaEngine::Meilisearch:
        return QStringLiteral("Meilisearch");
    case SearchDbaEngine::Elasticsearch:
        break;
    }
    return QStringLiteral("Elasticsearch");
}

int SearchDbaDefaultPort(SearchDbaEngine engine) {
    switch (engine) {
    case SearchDbaEngine::Solr:
        return 8983;
    case SearchDbaEngine::Meilisearch:
        return 7700;
    case SearchDbaEngine::Elasticsearch:
    case SearchDbaEngine::OpenSearch:
    case SearchDbaEngine::Easysearch:
        break;
    }
    return 9200;
}

bool SearchDbaIsOpenSearchLike(SearchDbaEngine engine) {
    return engine == SearchDbaEngine::OpenSearch;
}

QString SearchDbaValidateIndexName(const QString &name, bool allowWildcard) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("索引名称不能为空")).toStdString());
    }
    if (hasControlChars(trimmed) || trimmed == QStringLiteral(".") || trimmed == QStringLiteral("..")) {
        throw std::runtime_error(trText(QStringLiteral("索引名称包含非法字符")).toStdString());
    }
    if (trimmed.toUtf8().size() > 255) {
        throw std::runtime_error(trText(QStringLiteral("索引名称长度不能超过 255 字节")).toStdString());
    }
    if (trimmed.contains(QStringLiteral("..")) || trimmed.contains(QLatin1Char('/')) ||
        trimmed.contains(QLatin1Char('\\')) || trimmed.contains(QLatin1Char('?')) ||
        trimmed.contains(QLatin1Char('#')) || trimmed.contains(QLatin1Char(' '))) {
        throw std::runtime_error(trText(QStringLiteral("索引名称不能包含路径或空白字符")).toStdString());
    }
    static const QRegularExpression strictRe(R"re(^[A-Za-z0-9._+\-]+$)re");
    static const QRegularExpression wildcardRe(R"re(^[A-Za-z0-9._+\-*,]+$)re");
    const QRegularExpression &re = allowWildcard ? wildcardRe : strictRe;
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("索引名称仅允许字母、数字及 ._+- 字符%1"))
                .arg(allowWildcard ? trText(QStringLiteral("（支持 * 与 , 通配）")) : QString{})
                .toStdString());
    }
    return trimmed;
}

QString SearchDbaValidateIdentifier(const QString &value, const QString &label, int maxLen) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (hasControlChars(trimmed) || trimmed.size() > maxLen) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超限或包含非法字符")).arg(label).toStdString());
    }
    static const QRegularExpression re(R"re(^[A-Za-z0-9][A-Za-z0-9._\-]{0,254}$)re");
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1只能包含字母、数字、点、下划线和短横线，且以字母或数字开头"))
                .arg(label)
                .toStdString());
    }
    return trimmed;
}

QString SearchDbaValidateRepoPath(const QString &location) {
    const QString trimmed = location.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("仓库路径不能为空")).toStdString());
    }
    if (hasControlChars(trimmed)) {
        throw std::runtime_error(trText(QStringLiteral("仓库路径包含非法控制字符")).toStdString());
    }
    if (trimmed.contains(QStringLiteral(".."))) {
        throw std::runtime_error(trText(QStringLiteral("仓库路径不能包含 .. 跳转")).toStdString());
    }
    if (!trimmed.startsWith(QLatin1Char('/')) && !trimmed.startsWith(QStringLiteral("s3://"))) {
        static const QRegularExpression winPathRe(R"re(^[A-Za-z]:\\)re");
        if (!winPathRe.match(trimmed).hasMatch()) {
            throw std::runtime_error(
                trText(QStringLiteral("仓库路径必须为绝对路径（如 /mnt/snapshots）"))
                    .toStdString());
        }
    }
    return trimmed;
}

QString SearchDbaValidateThreshold(const QString &value, const QString &label) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    static const QRegularExpression pctRe(R"re(^([0-9]{1,3}(?:\.[0-9]+)?)%$)re");
    const QRegularExpressionMatch pctMatch = pctRe.match(trimmed);
    if (pctMatch.hasMatch()) {
        const double pct = pctMatch.captured(1).toDouble();
        if (pct <= 0.0 || pct >= 100.0) {
            throw std::runtime_error(
                trText(QStringLiteral("%1百分比必须在 0% 到 100% 之间")).arg(label).toStdString());
        }
        return trimmed;
    }
    static const QRegularExpression byteRe(R"re(^[0-9]+(?:\.[0-9]+)?(?:b|kb|mb|gb|tb)$)re",
                                           QRegularExpression::CaseInsensitiveOption);
    if (byteRe.match(trimmed).hasMatch()) {
        return trimmed.toLower();
    }
    throw std::runtime_error(
        trText(QStringLiteral("%1格式无效（示例：85%、50gb）")).arg(label).toStdString());
}

QString SearchDbaValidateDuration(const QString &value, const QString &label) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (trimmed == QStringLiteral("-1"))
        return trimmed;
    static const QRegularExpression re(R"re(^[0-9]+(?:ms|s|m|h|d)$)re");
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1格式无效（示例：500ms、5s、1m，或 -1 禁用）"))
                .arg(label)
                .toStdString());
    }
    return trimmed;
}

QString SearchDbaRedactSecrets(const QString &text) {
    QString out = text;
    static const QRegularExpression authHeaderRe(
        R"re((Authorization\s*:\s*(?:Basic|Bearer|ApiKey|Token)\s+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^\s"'`]+)re",
        QRegularExpression::CaseInsensitiveOption);
    out.replace(authHeaderRe, QStringLiteral("\\1<REDACTED>"));

    static const QRegularExpression curlUserRe(
        R"re(((?:^|[^A-Za-z0-9])(?:-u|--user)\s+["']?[^:\s"']+:)[^\s"']+)re");
    out.replace(curlUserRe, QStringLiteral("\\1<PASSWORD>"));

    static const QRegularExpression kvSecretRe(
        R"re(((?:^|[^A-Za-z0-9])(?:password|passwd|api_key|apikey|access_key|secret_key|token)\s*[:=]\s*["']?)[^\s"',;]+)re",
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kvSecretRe, QStringLiteral("\\1<REDACTED>"));

    return out;
}

QString SearchDbaBuildBaseUrl(const ConnectionProfile &profile) {
    const SearchDbaEngine engine = SearchDbaResolveEngine(profile.driver);
    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    QString host = profile.host.trimmed();
    if (host.isEmpty())
        host = QStringLiteral("127.0.0.1");
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))) {
        host = QLatin1Char('[') + host + QLatin1Char(']');
    }
    const int port = (profile.port > 0) ? profile.port : SearchDbaDefaultPort(engine);
    return QStringLiteral("%1://%2:%3").arg(scheme, host).arg(port);
}

QString SearchDbaBuildCurlPreview(const ConnectionProfile &profile,
                                  const SearchDbaRequestSpec &req) {
    const SearchDbaEngine engine = SearchDbaResolveEngine(profile.driver);
    const QString baseUrl = SearchDbaBuildBaseUrl(profile);
    const QString method = req.method.trimmed().toUpper();
    const QString path = req.path.startsWith(QLatin1Char('/')) ? req.path : (QLatin1Char('/') + req.path);

    QStringList parts;
    parts.append(QStringLiteral("curl -sS"));
    if (profile.tls && profile.ssl.verification != SslVerification::Identity) {
        parts.append(QStringLiteral("--cacert <CA_CERT_PATH>"));
    }
    parts.append(QStringLiteral("-X %1").arg(method.isEmpty() ? QStringLiteral("GET") : method));

    if (engine == SearchDbaEngine::Meilisearch) {
        parts.append(QStringLiteral("-H \"Authorization: Bearer <API_KEY>\""));
    } else if (!profile.user.trimmed().isEmpty()) {
        QString safeUser = profile.user.trimmed();
        safeUser.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        parts.append(QStringLiteral("-u \"%1:<PASSWORD>\"").arg(safeUser));
    } else if (!profile.password.isEmpty()) {
        parts.append(QStringLiteral("-H \"Authorization: ApiKey <API_KEY>\""));
    }

    if (!req.body.trimmed().isEmpty()) {
        parts.append(QStringLiteral("-H \"Content-Type: application/json\""));
        parts.append(QStringLiteral("-d %1").arg(shellSingleQuote(req.body.trimmed())));
    }

    parts.append(shellSingleQuote(baseUrl + path));
    return SearchDbaRedactSecrets(parts.join(QStringLiteral(" \\\n  ")));
}

// ---------------------------------------------------------------------------
// 1. Cluster Health & Unassigned Shards
// ---------------------------------------------------------------------------

SearchDbaRequestSpec SearchDbaBuildClusterHealthRequest(SearchDbaEngine engine) {
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("GET");
    req.writes = false;
    if (engine == SearchDbaEngine::Solr) {
        req.path = QStringLiteral("/solr/admin/collections?action=CLUSTERSTATUS&wt=json");
        req.description = trText(QStringLiteral("SolrCloud 集群状态 (CLUSTERSTATUS)"));
        req.supportedLive = false;
        return req;
    }
    if (engine == SearchDbaEngine::Meilisearch) {
        req.path = QStringLiteral("/health");
        req.description = trText(QStringLiteral("Meilisearch 健康状态检查"));
        req.supportedLive = false;
        return req;
    }
    req.path = QStringLiteral("/_cluster/health?level=cluster");
    req.description = trText(QStringLiteral("查询集群健康状态与未分配分片概况"));
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildShardsRequest(SearchDbaEngine engine,
                                                 const QString &indexFilter,
                                                 bool unassignedOnly) {
    ensureSearchEngine(engine, true, false, trText(QStringLiteral("分片列表查询")));
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("GET");
    req.writes = false;
    if (engine == SearchDbaEngine::Solr) {
        QString path = QStringLiteral("/solr/admin/collections?action=CLUSTERSTATUS&wt=json");
        if (!indexFilter.trimmed().isEmpty()) {
            const QString col = SearchDbaValidateIdentifier(
                indexFilter, trText(QStringLiteral("Solr 集合名称")), 128);
            path += QStringLiteral("&collection=%1").arg(urlPathSegment(col));
        }
        req.path = path;
        req.description = trText(QStringLiteral("查询 Solr 集合分片状态"));
        req.supportedLive = false;
        return req;
    }
    QString path = QStringLiteral("/_cat/shards");
    if (!indexFilter.trimmed().isEmpty()) {
        const QString valid = SearchDbaValidateIndexName(indexFilter, true);
        path += QLatin1Char('/') + urlPathSegment(valid);
    }
    path += QStringLiteral("?format=json&h=index,shard,prirep,state,docs,store,ip,node,unassigned.reason");
    req.path = path;
    req.description = unassignedOnly
        ? trText(QStringLiteral("查询未分配分片 (UNASSIGNED)"))
        : trText(QStringLiteral("查询分片分布状态"));
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildAllocationExplainRequest(SearchDbaEngine engine,
                                                            const QString &indexName,
                                                            int shardId,
                                                            bool primary) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("分片分配诊断 (_cluster/allocation/explain)")));
    const QString validIndex = SearchDbaValidateIndexName(indexName, false);
    if (shardId < 0 || shardId > 10000) {
        throw std::runtime_error(trText(QStringLiteral("分片编号必须在 0 到 10000 之间")).toStdString());
    }
    QJsonObject body;
    body.insert(QStringLiteral("index"), validIndex);
    body.insert(QStringLiteral("shard"), shardId);
    body.insert(QStringLiteral("primary"), primary);

    SearchDbaRequestSpec req;
    req.method = QStringLiteral("POST");
    req.path = QStringLiteral("/_cluster/allocation/explain?include_disk_info=true");
    req.body = jsonToPrettyString(body);
    req.description = trText(QStringLiteral("解释分片未分配原因"));
    req.writes = false;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildReroutePreviewRequest(SearchDbaEngine engine,
                                                         const QString &commandType,
                                                         const QString &indexName,
                                                         int shardId,
                                                         const QString &nodeName,
                                                         bool allowPrimary) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("分片重路由 (_cluster/reroute)")));
    const QString cmd = commandType.trimmed();
    if (cmd != QStringLiteral("retry_failed") &&
        cmd != QStringLiteral("allocate_empty_primary") &&
        cmd != QStringLiteral("allocate_stale_primary") &&
        cmd != QStringLiteral("allocate_replica") &&
        cmd != QStringLiteral("move")) {
        throw std::runtime_error(trText(QStringLiteral("不支持的重路由命令类型")).toStdString());
    }

    QString path = QStringLiteral("/_cluster/reroute");
    QJsonObject body;
    if (cmd == QStringLiteral("retry_failed")) {
        path += QStringLiteral("?retry_failed=true");
        body.insert(QStringLiteral("commands"), QJsonArray{});
    } else {
        const QString validIndex = SearchDbaValidateIndexName(indexName, false);
        if (shardId < 0 || shardId > 10000) {
            throw std::runtime_error(trText(QStringLiteral("分片编号必须在 0 到 10000 之间")).toStdString());
        }
        const QString validNode = SearchDbaValidateIdentifier(
            nodeName, trText(QStringLiteral("目标节点名称")), 128);
        QJsonObject payload;
        payload.insert(QStringLiteral("index"), validIndex);
        payload.insert(QStringLiteral("shard"), shardId);
        payload.insert(QStringLiteral("node"), validNode);
        if (cmd == QStringLiteral("allocate_empty_primary") ||
            cmd == QStringLiteral("allocate_stale_primary")) {
            if (!allowPrimary) {
                throw std::runtime_error(
                    trText(QStringLiteral("主分片强制分配可能造成数据丢失，请显式勾选确认允许主分片操作"))
                        .toStdString());
            }
            payload.insert(QStringLiteral("accept_data_loss"), true);
        }
        QJsonObject cmdObj;
        cmdObj.insert(cmd, payload);
        QJsonArray arr;
        arr.append(cmdObj);
        body.insert(QStringLiteral("commands"), arr);
    }

    SearchDbaRequestSpec req;
    req.method = QStringLiteral("POST");
    req.path = path;
    req.body = jsonToPrettyString(body);
    req.description = trText(QStringLiteral("分片重路由命令预览（执行前请核对分配解释）"));
    req.writes = true;
    req.supportedLive = true;
    return req;
}

SearchDbaClusterHealth SearchDbaParseClusterHealth(const QByteArray &json, SearchDbaEngine engine) {
    const QJsonDocument doc = parseJsonStrict(json, trText(QStringLiteral("集群健康")));
    const QJsonObject obj = doc.object();
    SearchDbaClusterHealth out;

    if (engine == SearchDbaEngine::Meilisearch) {
        out.clusterName = QStringLiteral("Meilisearch");
        out.status = obj.value(QStringLiteral("status")).toString(QStringLiteral("unknown"));
        out.numberOfNodes = 1;
        out.numberOfDataNodes = 1;
        out.activeShardsPercent = (out.status == QStringLiteral("available")) ? 100.0 : 0.0;
        out.rawSummary = jsonToCompactString(obj);
        return out;
    }

    if (engine == SearchDbaEngine::Solr) {
        const QJsonObject cluster = obj.value(QStringLiteral("cluster")).toObject();
        const QJsonArray liveNodes = cluster.value(QStringLiteral("live_nodes")).toArray();
        const QJsonObject cols = cluster.value(QStringLiteral("collections")).toObject();
        out.clusterName = QStringLiteral("SolrCloud");
        out.numberOfNodes = int(liveNodes.size());
        out.numberOfDataNodes = int(liveNodes.size());
        int activeShards = 0;
        int inactiveShards = 0;
        for (auto it = cols.constBegin(); it != cols.constEnd(); ++it) {
            const QJsonObject shards = it.value().toObject().value(QStringLiteral("shards")).toObject();
            for (auto sit = shards.constBegin(); sit != shards.constEnd(); ++sit) {
                const QString st = sit.value().toObject().value(QStringLiteral("state")).toString();
                if (st == QStringLiteral("active"))
                    ++activeShards;
                else
                    ++inactiveShards;
            }
        }
        out.activeShards = activeShards;
        out.unassignedShards = inactiveShards;
        const int total = activeShards + inactiveShards;
        out.activeShardsPercent = (total > 0) ? (100.0 * double(activeShards) / double(total)) : 100.0;
        out.status = (out.numberOfNodes == 0) ? QStringLiteral("red")
                   : (inactiveShards > 0 ? QStringLiteral("yellow") : QStringLiteral("green"));
        out.rawSummary = jsonToCompactString(obj);
        return out;
    }

    out.clusterName = obj.value(QStringLiteral("cluster_name")).toString();
    out.status = obj.value(QStringLiteral("status")).toString();
    out.timedOut = obj.value(QStringLiteral("timed_out")).toBool(false);
    out.numberOfNodes = int(jsonInt64(obj.value(QStringLiteral("number_of_nodes"))));
    out.numberOfDataNodes = int(jsonInt64(obj.value(QStringLiteral("number_of_data_nodes"))));
    out.activePrimaryShards = int(jsonInt64(obj.value(QStringLiteral("active_primary_shards"))));
    out.activeShards = int(jsonInt64(obj.value(QStringLiteral("active_shards"))));
    out.relocatingShards = int(jsonInt64(obj.value(QStringLiteral("relocating_shards"))));
    out.initializingShards = int(jsonInt64(obj.value(QStringLiteral("initializing_shards"))));
    out.unassignedShards = int(jsonInt64(obj.value(QStringLiteral("unassigned_shards"))));
    out.delayedUnassignedShards = int(jsonInt64(obj.value(QStringLiteral("delayed_unassigned_shards"))));
    out.pendingTasks = int(jsonInt64(obj.value(QStringLiteral("number_of_pending_tasks"))));
    out.activeShardsPercent = jsonDouble(obj.value(QStringLiteral("active_shards_percent_as_number")));
    out.rawSummary = jsonToCompactString(obj);
    return out;
}

QVector<SearchDbaShardInfo> SearchDbaParseShards(const QByteArray &json, bool unassignedOnly) {
    const QJsonDocument doc = parseJsonStrict(json, trText(QStringLiteral("分片列表")));
    if (!doc.isArray()) {
        throw std::runtime_error(trText(QStringLiteral("分片列表响应格式无效（期望 JSON 数组）")).toStdString());
    }
    const QJsonArray arr = doc.array();
    QVector<SearchDbaShardInfo> out;
    const int limit = std::min(int(arr.size()), 500);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QString state = obj.value(QStringLiteral("state")).toString();
        if (unassignedOnly && state.compare(QStringLiteral("UNASSIGNED"), Qt::CaseInsensitive) != 0) {
            continue;
        }
        SearchDbaShardInfo info;
        info.index = obj.value(QStringLiteral("index")).toString();
        info.shard = obj.value(QStringLiteral("shard")).toString();
        info.prirep = obj.value(QStringLiteral("prirep")).toString();
        info.state = state;
        info.docs = obj.value(QStringLiteral("docs")).toString();
        info.store = obj.value(QStringLiteral("store")).toString();
        info.ip = obj.value(QStringLiteral("ip")).toString();
        info.node = obj.value(QStringLiteral("node")).toString();
        info.unassignedReason = obj.value(QStringLiteral("unassigned.reason")).toString();
        out.append(info);
    }
    return out;
}

SearchDbaAllocationExplain SearchDbaParseAllocationExplain(const QByteArray &json) {
    const QJsonDocument doc = parseJsonStrict(json, trText(QStringLiteral("分片分配解释")));
    const QJsonObject obj = doc.object();
    SearchDbaAllocationExplain out;
    out.index = obj.value(QStringLiteral("index")).toString();
    out.shard = int(jsonInt64(obj.value(QStringLiteral("shard"))));
    out.primary = obj.value(QStringLiteral("primary")).toBool(false);
    out.currentState = obj.value(QStringLiteral("current_state")).toString();
    const QJsonObject unInfo = obj.value(QStringLiteral("unassigned_info")).toObject();
    out.unassignedReason = unInfo.value(QStringLiteral("reason")).toString();
    out.unassignedDetails = unInfo.value(QStringLiteral("details")).toString();
    out.canAllocate = obj.value(QStringLiteral("can_allocate")).toString();
    out.allocateExplanation = obj.value(QStringLiteral("allocate_explanation")).toString();

    const QJsonArray decisions = obj.value(QStringLiteral("node_allocation_decisions")).toArray();
    const int limit = std::min(int(decisions.size()), 50);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject d = decisions.at(i).toObject();
        const QString nodeName = d.value(QStringLiteral("node_name")).toString();
        const QString dec = d.value(QStringLiteral("node_decision")).toString();
        QStringList reasons;
        const QJsonArray deciders = d.value(QStringLiteral("deciders")).toArray();
        for (int j = 0; j < int(deciders.size()); ++j) {
            const QJsonObject decider = deciders.at(j).toObject();
            if (decider.value(QStringLiteral("decision")).toString() != QStringLiteral("YES")) {
                reasons.append(QStringLiteral("%1: %2").arg(
                    decider.value(QStringLiteral("decider")).toString(),
                    decider.value(QStringLiteral("explanation")).toString()));
            }
        }
        out.nodeDecisions.append(QStringLiteral("%1 [%2] %3").arg(
            nodeName, dec, reasons.join(QStringLiteral("; "))));
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Node Watermarks & JVM Circuit Breakers
// ---------------------------------------------------------------------------

SearchDbaRequestSpec SearchDbaBuildNodesRequest(SearchDbaEngine engine) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("节点水位查询 (_cat/nodes)")));
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("GET");
    req.path = QStringLiteral(
        "/_cat/nodes?format=json&h=name,ip,node.role,master,heap.percent,ram.percent,"
        "cpu,load_1m,disk.used_percent,disk.avail,disk.total,uptime,version");
    req.description = trText(QStringLiteral("查询节点 CPU、堆内存、磁盘水位"));
    req.writes = false;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildNodesStatsRequest(SearchDbaEngine engine) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("节点 JVM 与熔断器统计 (_nodes/stats)")));
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("GET");
    req.path = QStringLiteral("/_nodes/stats/jvm,breaker");
    req.description = trText(QStringLiteral("查询节点 JVM 堆、GC 与熔断器 (Breaker) 触发次数"));
    req.writes = false;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildWatermarkSettingsRequest(SearchDbaEngine engine,
                                                            const SearchDbaWatermarkConfig &cfg) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("磁盘水位阈值设置")));
    const QString low = SearchDbaValidateThreshold(cfg.lowThreshold, trText(QStringLiteral("低水位阈值")));
    const QString high = SearchDbaValidateThreshold(cfg.highThreshold, trText(QStringLiteral("高水位阈值")));
    const QString flood = SearchDbaValidateThreshold(cfg.floodStageThreshold, trText(QStringLiteral("洪泛水位阈值")));

    if (low.endsWith(QLatin1Char('%')) && high.endsWith(QLatin1Char('%')) && flood.endsWith(QLatin1Char('%'))) {
        const double lowVal = low.left(int(low.size()) - 1).toDouble();
        const double highVal = high.left(int(high.size()) - 1).toDouble();
        const double floodVal = flood.left(int(flood.size()) - 1).toDouble();
        if (!(lowVal < highVal && highVal < floodVal)) {
            throw std::runtime_error(
                trText(QStringLiteral("磁盘水位百分比必须满足：低水位 < 高水位 < 洪泛水位")).toStdString());
        }
    }

    QJsonObject settings;
    settings.insert(QStringLiteral("cluster.routing.allocation.disk.threshold_enabled"), true);
    settings.insert(QStringLiteral("cluster.routing.allocation.disk.watermark.low"), low);
    settings.insert(QStringLiteral("cluster.routing.allocation.disk.watermark.high"), high);
    settings.insert(QStringLiteral("cluster.routing.allocation.disk.watermark.flood_stage"), flood);
    const QString reb = cfg.enableRebalance.trimmed();
    if (!reb.isEmpty()) {
        if (reb != QStringLiteral("all") && reb != QStringLiteral("primaries") &&
            reb != QStringLiteral("replicas") && reb != QStringLiteral("none")) {
            throw std::runtime_error(trText(QStringLiteral("重平衡策略无效")).toStdString());
        }
        settings.insert(QStringLiteral("cluster.routing.allocation.enable"), reb);
    }

    QJsonObject body;
    body.insert(cfg.persistent ? QStringLiteral("persistent") : QStringLiteral("transient"), settings);

    SearchDbaRequestSpec req;
    req.method = QStringLiteral("PUT");
    req.path = QStringLiteral("/_cluster/settings");
    req.body = jsonToPrettyString(body);
    req.description = trText(QStringLiteral("更新集群磁盘水位阈值配置"));
    req.writes = true;
    req.supportedLive = true;
    return req;
}

QVector<SearchDbaNodeInfo> SearchDbaParseNodes(const QByteArray &json) {
    const QJsonDocument doc = parseJsonStrict(json, trText(QStringLiteral("节点列表")));
    if (!doc.isArray()) {
        throw std::runtime_error(trText(QStringLiteral("节点列表响应格式无效（期望 JSON 数组）")).toStdString());
    }
    const QJsonArray arr = doc.array();
    QVector<SearchDbaNodeInfo> out;
    const int limit = std::min(int(arr.size()), 200);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        SearchDbaNodeInfo n;
        n.name = obj.value(QStringLiteral("name")).toString();
        n.ip = obj.value(QStringLiteral("ip")).toString();
        n.role = obj.value(QStringLiteral("node.role")).toString();
        n.master = obj.value(QStringLiteral("master")).toString();
        n.heapPercent = jsonDouble(obj.value(QStringLiteral("heap.percent")));
        n.ramPercent = jsonDouble(obj.value(QStringLiteral("ram.percent")));
        n.cpuPercent = jsonDouble(obj.value(QStringLiteral("cpu")));
        n.load1m = jsonDouble(obj.value(QStringLiteral("load_1m")));
        n.diskUsedPercent = jsonDouble(obj.value(QStringLiteral("disk.used_percent")));
        n.diskAvail = obj.value(QStringLiteral("disk.avail")).toString();
        n.diskTotal = obj.value(QStringLiteral("disk.total")).toString();
        n.uptime = obj.value(QStringLiteral("uptime")).toString();
        n.version = obj.value(QStringLiteral("version")).toString();
        out.append(n);
    }
    return out;
}

QVector<SearchDbaNodeJvmBreaker> SearchDbaParseNodeJvmBreakers(const QByteArray &json) {
    const QJsonDocument doc = parseJsonStrict(json, trText(QStringLiteral("节点 JVM 与熔断统计")));
    const QJsonObject nodes = doc.object().value(QStringLiteral("nodes")).toObject();
    QVector<SearchDbaNodeJvmBreaker> out;
    for (auto it = nodes.constBegin(); it != nodes.constEnd(); ++it) {
        if (int(out.size()) >= 400)
            break;
        const QJsonObject nodeObj = it.value().toObject();
        const QString nodeName = nodeObj.value(QStringLiteral("name")).toString(it.key());
        const QString nodeHost = nodeObj.value(QStringLiteral("host")).toString();
        const QJsonObject jvm = nodeObj.value(QStringLiteral("jvm")).toObject();
        const QJsonObject mem = jvm.value(QStringLiteral("mem")).toObject();
        const QJsonObject pools = mem.value(QStringLiteral("pools")).toObject();
        const QJsonObject gc = jvm.value(QStringLiteral("gc")).toObject().value(QStringLiteral("collectors")).toObject();
        const double heapPct = jsonDouble(mem.value(QStringLiteral("heap_used_percent")));
        const qint64 heapUsed = jsonInt64(mem.value(QStringLiteral("heap_used_in_bytes")));
        const qint64 heapMax = jsonInt64(mem.value(QStringLiteral("heap_max_in_bytes")));
        const qint64 oldUsed = jsonInt64(pools.value(QStringLiteral("old")).toObject().value(QStringLiteral("used_in_bytes")));
        const qint64 youngGc = jsonInt64(gc.value(QStringLiteral("young")).toObject().value(QStringLiteral("collection_count")));
        const qint64 oldGc = jsonInt64(gc.value(QStringLiteral("old")).toObject().value(QStringLiteral("collection_count")));

        const QJsonObject breakers = nodeObj.value(QStringLiteral("breakers")).toObject();
        if (breakers.isEmpty()) {
            SearchDbaNodeJvmBreaker row;
            row.nodeName = nodeName;
            row.nodeHost = nodeHost;
            row.heapUsedPercent = heapPct;
            row.heapUsedBytes = heapUsed;
            row.heapMaxBytes = heapMax;
            row.oldGenUsedBytes = oldUsed;
            row.youngGcCount = youngGc;
            row.oldGcCount = oldGc;
            row.breakerName = QStringLiteral("-");
            out.append(row);
            continue;
        }
        for (auto bit = breakers.constBegin(); bit != breakers.constEnd(); ++bit) {
            if (int(out.size()) >= 400)
                break;
            const QJsonObject b = bit.value().toObject();
            SearchDbaNodeJvmBreaker row;
            row.nodeName = nodeName;
            row.nodeHost = nodeHost;
            row.heapUsedPercent = heapPct;
            row.heapUsedBytes = heapUsed;
            row.heapMaxBytes = heapMax;
            row.oldGenUsedBytes = oldUsed;
            row.youngGcCount = youngGc;
            row.oldGcCount = oldGc;
            row.breakerName = bit.key();
            row.breakerLimitBytes = jsonInt64(b.value(QStringLiteral("limit_size_in_bytes")));
            row.breakerEstimatedBytes = jsonInt64(b.value(QStringLiteral("estimated_size_in_bytes")));
            row.breakerOverhead = jsonDouble(b.value(QStringLiteral("overhead")));
            row.breakerTrippedCount = jsonInt64(b.value(QStringLiteral("tripped")));
            out.append(row);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Index Lifecycle (ILM/ISM) & Segment Maintenance
// ---------------------------------------------------------------------------

SearchDbaRequestSpec SearchDbaBuildListLifecyclePoliciesRequest(SearchDbaEngine engine) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("生命周期策略 (ILM/ISM)")));
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("GET");
    req.writes = false;
    req.supportedLive = true;
    if (SearchDbaIsOpenSearchLike(engine)) {
        req.path = QStringLiteral("/_plugins/_ism/policies");
        req.description = trText(QStringLiteral("查询 OpenSearch ISM 索引状态管理策略"));
    } else {
        req.path = QStringLiteral("/_ilm/policy");
        req.description = trText(QStringLiteral("查询 ILM 索引生命周期策略"));
    }
    return req;
}

SearchDbaRequestSpec SearchDbaBuildPutLifecyclePolicyRequest(SearchDbaEngine engine,
                                                            const QString &policyName,
                                                            int rolloverMaxAgeDays,
                                                            int rolloverMaxSizeGb,
                                                            int deleteAfterDays) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("创建/更新生命周期策略")));
    const QString validName = SearchDbaValidateIdentifier(
        policyName, trText(QStringLiteral("策略名称")), 128);
    if (rolloverMaxAgeDays < 1 || rolloverMaxAgeDays > 3650) {
        throw std::runtime_error(trText(QStringLiteral("滚动周期天数必须在 1 到 3650 之间")).toStdString());
    }
    if (rolloverMaxSizeGb < 1 || rolloverMaxSizeGb > 10000) {
        throw std::runtime_error(trText(QStringLiteral("滚动分片大小(GB)必须在 1 到 10000 之间")).toStdString());
    }
    if (deleteAfterDays < 1 || deleteAfterDays > 36500) {
        throw std::runtime_error(trText(QStringLiteral("删除保留天数必须在 1 到 36500 之间")).toStdString());
    }

    SearchDbaRequestSpec req;
    req.method = QStringLiteral("PUT");
    req.writes = true;
    req.supportedLive = true;

    if (SearchDbaIsOpenSearchLike(engine)) {
        QJsonObject rollover;
        rollover.insert(QStringLiteral("min_index_age"), QStringLiteral("%1d").arg(rolloverMaxAgeDays));
        rollover.insert(QStringLiteral("min_primary_shard_size"), QStringLiteral("%1gb").arg(rolloverMaxSizeGb));
        QJsonObject hotState;
        hotState.insert(QStringLiteral("name"), QStringLiteral("hot"));
        hotState.insert(QStringLiteral("actions"), QJsonArray{QJsonObject{{QStringLiteral("rollover"), rollover}}});
        hotState.insert(QStringLiteral("transitions"), QJsonArray{QJsonObject{
            {QStringLiteral("state_name"), QStringLiteral("delete")},
            {QStringLiteral("conditions"), QJsonObject{{QStringLiteral("min_index_age"), QStringLiteral("%1d").arg(deleteAfterDays)}}}
        }});

        QJsonObject delState;
        delState.insert(QStringLiteral("name"), QStringLiteral("delete"));
        delState.insert(QStringLiteral("actions"), QJsonArray{QJsonObject{{QStringLiteral("delete"), QJsonObject{}}}});
        delState.insert(QStringLiteral("transitions"), QJsonArray{});

        QJsonObject policy;
        policy.insert(QStringLiteral("description"), QStringLiteral("Managed by Quesail Search Ops"));
        policy.insert(QStringLiteral("default_state"), QStringLiteral("hot"));
        policy.insert(QStringLiteral("states"), QJsonArray{hotState, delState});

        QJsonObject root;
        root.insert(QStringLiteral("policy"), policy);
        req.path = QStringLiteral("/_plugins/_ism/policies/%1").arg(urlPathSegment(validName));
        req.body = jsonToPrettyString(root);
        req.description = trText(QStringLiteral("创建或更新 OpenSearch ISM 策略"));
        return req;
    }

    QJsonObject rollover;
    rollover.insert(QStringLiteral("max_age"), QStringLiteral("%1d").arg(rolloverMaxAgeDays));
    rollover.insert(QStringLiteral("max_primary_shard_size"), QStringLiteral("%1gb").arg(rolloverMaxSizeGb));
    QJsonObject phases;
    phases.insert(QStringLiteral("hot"), QJsonObject{
        {QStringLiteral("actions"), QJsonObject{{QStringLiteral("rollover"), rollover}}}
    });
    phases.insert(QStringLiteral("delete"), QJsonObject{
        {QStringLiteral("min_age"), QStringLiteral("%1d").arg(deleteAfterDays)},
        {QStringLiteral("actions"), QJsonObject{{QStringLiteral("delete"), QJsonObject{}}}}
    });
    QJsonObject root;
    root.insert(QStringLiteral("policy"), QJsonObject{{QStringLiteral("phases"), phases}});

    req.path = QStringLiteral("/_ilm/policy/%1").arg(urlPathSegment(validName));
    req.body = jsonToPrettyString(root);
    req.description = trText(QStringLiteral("创建或更新 ILM 策略"));
    return req;
}

SearchDbaRequestSpec SearchDbaBuildForceMergeRequest(SearchDbaEngine engine,
                                                     const QString &indexName,
                                                     int maxNumSegments,
                                                     bool onlyExpungeDeletes) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("Segment 强制合并 (_forcemerge)")));
    const QString validIndex = SearchDbaValidateIndexName(indexName, true);
    if (maxNumSegments < 1 || maxNumSegments > 100) {
        throw std::runtime_error(trText(QStringLiteral("目标 Segment 数必须在 1 到 100 之间")).toStdString());
    }
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("POST");
    req.path = QStringLiteral("/%1/_forcemerge?max_num_segments=%2&only_expunge_deletes=%3")
                   .arg(urlPathSegment(validIndex))
                   .arg(maxNumSegments)
                   .arg(onlyExpungeDeletes ? QStringLiteral("true") : QStringLiteral("false"));
    req.description = trText(QStringLiteral("合并索引 Segment（建议仅在只读或冷索引上执行）"));
    req.writes = true;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildRefreshRequest(SearchDbaEngine engine,
                                                  const QString &indexName) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("索引刷新 (_refresh)")));
    const QString validIndex = SearchDbaValidateIndexName(indexName, true);
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("POST");
    req.path = QStringLiteral("/%1/_refresh").arg(urlPathSegment(validIndex));
    req.description = trText(QStringLiteral("立即刷新索引使新写入文档可搜索"));
    req.writes = true;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildSlowlogSettingsRequest(SearchDbaEngine engine,
                                                          const SearchDbaSlowlogConfig &cfg) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("慢日志配置 (_settings)")));
    const QString validIndex = SearchDbaValidateIndexName(cfg.index, true);
    const QString sqWarn = SearchDbaValidateDuration(cfg.searchQueryWarn, trText(QStringLiteral("查询慢日志 Warn 阈值")));
    const QString sqInfo = SearchDbaValidateDuration(cfg.searchQueryInfo, trText(QStringLiteral("查询慢日志 Info 阈值")));
    const QString sfWarn = SearchDbaValidateDuration(cfg.searchFetchWarn, trText(QStringLiteral("Fetch 慢日志 Warn 阈值")));
    const QString idxWarn = SearchDbaValidateDuration(cfg.indexingWarn, trText(QStringLiteral("写入慢日志 Warn 阈值")));
    const QString idxInfo = SearchDbaValidateDuration(cfg.indexingInfo, trText(QStringLiteral("写入慢日志 Info 阈值")));

    QJsonObject body;
    body.insert(QStringLiteral("index.search.slowlog.threshold.query.warn"), sqWarn);
    body.insert(QStringLiteral("index.search.slowlog.threshold.query.info"), sqInfo);
    body.insert(QStringLiteral("index.search.slowlog.threshold.fetch.warn"), sfWarn);
    body.insert(QStringLiteral("index.indexing.slowlog.threshold.index.warn"), idxWarn);
    body.insert(QStringLiteral("index.indexing.slowlog.threshold.index.info"), idxInfo);

    SearchDbaRequestSpec req;
    req.method = QStringLiteral("PUT");
    req.path = QStringLiteral("/%1/_settings").arg(urlPathSegment(validIndex));
    req.body = jsonToPrettyString(body);
    req.description = trText(QStringLiteral("更新索引查询与写入慢日志阈值"));
    req.writes = true;
    req.supportedLive = true;
    return req;
}

QVector<SearchDbaLifecyclePolicy> SearchDbaParseLifecyclePolicies(const QByteArray &json,
                                                                  SearchDbaEngine engine) {
    const QJsonDocument doc = parseJsonStrict(json, trText(QStringLiteral("生命周期策略")));
    const QJsonObject root = doc.object();
    QVector<SearchDbaLifecyclePolicy> out;

    if (SearchDbaIsOpenSearchLike(engine)) {
        const QJsonArray arr = root.value(QStringLiteral("policies")).toArray();
        const int limit = std::min(int(arr.size()), 200);
        for (int i = 0; i < limit; ++i) {
            const QJsonObject item = arr.at(i).toObject();
            const QJsonObject policy = item.value(QStringLiteral("policy")).toObject();
            SearchDbaLifecyclePolicy p;
            p.name = item.value(QStringLiteral("_id")).toString(policy.value(QStringLiteral("policy_id")).toString());
            p.engineKind = QStringLiteral("ISM");
            p.version = QString::number(jsonInt64(item.value(QStringLiteral("_seq_no"))));
            p.modifiedDate = QString::number(jsonInt64(policy.value(QStringLiteral("last_updated_time"))));
            QStringList stateNames;
            const QJsonArray states = policy.value(QStringLiteral("states")).toArray();
            for (int j = 0; j < int(states.size()); ++j) {
                stateNames.append(states.at(j).toObject().value(QStringLiteral("name")).toString());
            }
            p.phaseSummary = stateNames.join(QStringLiteral(" -> "));
            p.rawJson = jsonToCompactString(policy);
            out.append(p);
        }
        return out;
    }

    for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
        if (int(out.size()) >= 200)
            break;
        const QJsonObject entry = it.value().toObject();
        const QJsonObject phases = entry.value(QStringLiteral("policy")).toObject().value(QStringLiteral("phases")).toObject();
        SearchDbaLifecyclePolicy p;
        p.name = it.key();
        p.engineKind = QStringLiteral("ILM");
        p.version = QString::number(jsonInt64(entry.value(QStringLiteral("version"))));
        p.modifiedDate = entry.value(QStringLiteral("modified_date")).toString();
        p.phaseSummary = phases.keys().join(QStringLiteral(", "));
        p.rawJson = jsonToCompactString(entry);
        out.append(p);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. Snapshot Repository Wizard
// ---------------------------------------------------------------------------

SearchDbaRequestSpec SearchDbaBuildListSnapshotReposRequest(SearchDbaEngine engine) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("快照仓库列表 (_snapshot)")));
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("GET");
    req.path = QStringLiteral("/_snapshot/_all");
    req.description = trText(QStringLiteral("列出所有已注册的快照仓库"));
    req.writes = false;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildRegisterSnapshotRepoRequest(SearchDbaEngine engine,
                                                               const SearchDbaSnapshotConfig &cfg) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("注册快照仓库")));
    const QString repo = SearchDbaValidateIdentifier(cfg.repoName, trText(QStringLiteral("仓库名称")), 128);
    const QString type = cfg.repoType.trimmed().toLower();
    if (type != QStringLiteral("fs") && type != QStringLiteral("s3") &&
        type != QStringLiteral("gcs") && type != QStringLiteral("azure")) {
        throw std::runtime_error(trText(QStringLiteral("不支持的快照仓库类型（仅支持 fs、s3、gcs、azure）")).toStdString());
    }

    QJsonObject settings;
    if (type == QStringLiteral("fs")) {
        settings.insert(QStringLiteral("location"), SearchDbaValidateRepoPath(cfg.location));
    } else if (type == QStringLiteral("s3")) {
        const QString bucket = SearchDbaValidateIdentifier(cfg.location, trText(QStringLiteral("S3 Bucket 名称")), 128);
        settings.insert(QStringLiteral("bucket"), bucket);
    } else {
        const QString container = SearchDbaValidateIdentifier(cfg.location, trText(QStringLiteral("容器/Bucket 名称")), 128);
        settings.insert(type == QStringLiteral("azure") ? QStringLiteral("container") : QStringLiteral("bucket"), container);
    }
    settings.insert(QStringLiteral("compress"), cfg.compress);

    QJsonObject body;
    body.insert(QStringLiteral("type"), type);
    body.insert(QStringLiteral("settings"), settings);

    SearchDbaRequestSpec req;
    req.method = QStringLiteral("PUT");
    req.path = QStringLiteral("/_snapshot/%1").arg(urlPathSegment(repo));
    req.body = jsonToPrettyString(body);
    req.description = trText(QStringLiteral("注册快照仓库（不包含任何云凭证或密钥，请通过 keystore 配置）"));
    req.writes = true;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildListSnapshotsRequest(SearchDbaEngine engine,
                                                        const QString &repoName) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("快照列表")));
    const QString repo = SearchDbaValidateIdentifier(repoName, trText(QStringLiteral("仓库名称")), 128);
    SearchDbaRequestSpec req;
    req.method = QStringLiteral("GET");
    req.path = QStringLiteral("/_snapshot/%1/_all").arg(urlPathSegment(repo));
    req.description = trText(QStringLiteral("列出指定仓库内的所有快照"));
    req.writes = false;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildCreateSnapshotRequest(SearchDbaEngine engine,
                                                         const SearchDbaSnapshotConfig &cfg) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("创建快照")));
    const QString repo = SearchDbaValidateIdentifier(cfg.repoName, trText(QStringLiteral("仓库名称")), 128);
    const QString snap = SearchDbaValidateIdentifier(cfg.snapshotName, trText(QStringLiteral("快照名称")), 128);

    QJsonObject body;
    if (!cfg.indices.trimmed().isEmpty()) {
        body.insert(QStringLiteral("indices"), SearchDbaValidateIndexName(cfg.indices, true));
    }
    body.insert(QStringLiteral("ignore_unavailable"), cfg.ignoreUnavailable);
    body.insert(QStringLiteral("include_global_state"), cfg.includeGlobalState);

    SearchDbaRequestSpec req;
    req.method = QStringLiteral("PUT");
    req.path = QStringLiteral("/_snapshot/%1/%2?wait_for_completion=%3")
                   .arg(urlPathSegment(repo), urlPathSegment(snap),
                        cfg.waitForCompletion ? QStringLiteral("true") : QStringLiteral("false"));
    req.body = jsonToPrettyString(body);
    req.description = trText(QStringLiteral("创建集群或指定索引快照"));
    req.writes = true;
    req.supportedLive = true;
    return req;
}

SearchDbaRequestSpec SearchDbaBuildRestoreSnapshotRequest(SearchDbaEngine engine,
                                                          const SearchDbaSnapshotConfig &cfg) {
    ensureSearchEngine(engine, false, false, trText(QStringLiteral("恢复快照")));
    const QString repo = SearchDbaValidateIdentifier(cfg.repoName, trText(QStringLiteral("仓库名称")), 128);
    const QString snap = SearchDbaValidateIdentifier(cfg.snapshotName, trText(QStringLiteral("快照名称")), 128);

    QJsonObject body;
    if (!cfg.indices.trimmed().isEmpty()) {
        body.insert(QStringLiteral("indices"), SearchDbaValidateIndexName(cfg.indices, true));
    }
    body.insert(QStringLiteral("ignore_unavailable"), cfg.ignoreUnavailable);
    body.insert(QStringLiteral("include_global_state"), cfg.includeGlobalState);

    if (!cfg.renamePattern.trimmed().isEmpty() || !cfg.renameReplacement.trimmed().isEmpty()) {
        if (hasControlChars(cfg.renamePattern) || hasControlChars(cfg.renameReplacement)) {
            throw std::runtime_error(trText(QStringLiteral("重命名规则包含非法控制字符")).toStdString());
        }
        body.insert(QStringLiteral("rename_pattern"), cfg.renamePattern.trimmed());
        body.insert(QStringLiteral("rename_replacement"), cfg.renameReplacement.trimmed());
    }
    const QString rate = formatByteRate(cfg.maxRestoreBytesPerSec, trText(QStringLiteral("恢复限速")));
    if (!rate.isEmpty()) {
        body.insert(QStringLiteral("index_settings"), QJsonObject{});
        body.insert(QStringLiteral("partial"), false);
        body.insert(QStringLiteral("max_restore_bytes_per_sec"), rate);
    }

    SearchDbaRequestSpec req;
    req.method = QStringLiteral("POST");
    req.path = QStringLiteral("/_snapshot/%1/%2/_restore?wait_for_completion=%3")
                   .arg(urlPathSegment(repo), urlPathSegment(snap),
                        cfg.waitForCompletion ? QStringLiteral("true") : QStringLiteral("false"));
    req.body = jsonToPrettyString(body);
    req.description = trText(QStringLiteral("从快照恢复索引"));
    req.writes = true;
    req.supportedLive = true;
    return req;
}

QVector<SearchDbaSnapshotRepo> SearchDbaParseSnapshotRepos(const QByteArray &json) {
    const QJsonDocument doc = parseJsonStrict(json, trText(QStringLiteral("快照仓库列表")));
    const QJsonObject root = doc.object();
    QVector<SearchDbaSnapshotRepo> out;
    for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
        if (int(out.size()) >= 200)
            break;
        const QJsonObject obj = it.value().toObject();
        const QJsonObject settings = obj.value(QStringLiteral("settings")).toObject();
        SearchDbaSnapshotRepo repo;
        repo.name = it.key();
        repo.type = obj.value(QStringLiteral("type")).toString();
        repo.location = settings.value(QStringLiteral("location"))
                            .toString(settings.value(QStringLiteral("bucket"))
                                          .toString(settings.value(QStringLiteral("container")).toString()));
        repo.compress = settings.value(QStringLiteral("compress")).toBool(true);
        repo.rawJson = jsonToCompactString(obj);
        out.append(repo);
    }
    return out;
}

QVector<SearchDbaSnapshotInfo> SearchDbaParseSnapshots(const QByteArray &json,
                                                       const QString &repoName) {
    const QJsonDocument doc = parseJsonStrict(json, trText(QStringLiteral("快照列表")));
    const QJsonArray arr = doc.object().value(QStringLiteral("snapshots")).toArray();
    QVector<SearchDbaSnapshotInfo> out;
    const int limit = std::min(int(arr.size()), 200);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QJsonObject shards = obj.value(QStringLiteral("shards")).toObject();
        SearchDbaSnapshotInfo info;
        info.name = obj.value(QStringLiteral("snapshot")).toString();
        info.repository = repoName;
        info.state = obj.value(QStringLiteral("state")).toString();
        info.startTime = obj.value(QStringLiteral("start_time")).toString();
        info.endTime = obj.value(QStringLiteral("end_time")).toString();
        info.durationInMillis = jsonInt64(obj.value(QStringLiteral("duration_in_millis")));
        info.indicesCount = int(obj.value(QStringLiteral("indices")).toArray().size());
        info.shardsTotal = int(jsonInt64(shards.value(QStringLiteral("total"))));
        info.shardsSuccessful = int(jsonInt64(shards.value(QStringLiteral("successful"))));
        info.shardsFailed = int(jsonInt64(shards.value(QStringLiteral("failed"))));
        info.version = obj.value(QStringLiteral("version")).toString();
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Execution Helpers
// ---------------------------------------------------------------------------

SearchDbaLiveResponse SearchDbaExecuteRequest(const ConnectionProfile &profile,
                                              const SearchDbaRequestSpec &req,
                                              const Cancellation &cancel,
                                              QueryLimits limits) {
    SearchDbaLiveResponse resp;
    const Cancellation token = cancel ? cancel : cancellation();
    if (token->load()) {
        resp.cancelled = true;
        return resp;
    }
    if (!SearchDbaSupportsLiveRest(profile.driver)) {
        const SearchDbaEngine engine = SearchDbaResolveEngine(profile.driver);
        resp.error = trText(QStringLiteral("%1 暂不支持通过内置驱动直接执行该 REST 管理接口，请复制 curl 预览命令执行"))
                         .arg(SearchDbaEngineLabel(engine));
        return resp;
    }

    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("rest"));
    cmd.insert(QStringLiteral("method"), req.method.trimmed().toUpper());
    cmd.insert(QStringLiteral("path"), req.path.trimmed());
    if (!req.body.trimmed().isEmpty()) {
        cmd.insert(QStringLiteral("body"), req.body.trimmed());
    }

    try {
        auto db = connectDatabase(profile);
        if (!db) {
            resp.error = trText(QStringLiteral("无法创建搜索服务会话"));
            return resp;
        }
        const QueryResult res = db->execute(jsonToCompactString(cmd), limits, token);
        resp.cancelled = res.cancelled;
        if (res.cancelled)
            return resp;
        if (!res.error.isEmpty()) {
            resp.error = SearchDbaRedactSecrets(res.error);
            return resp;
        }
        if (res.rows.isEmpty() || int(res.rows.at(0).size()) < 3) {
            resp.error = trText(QStringLiteral("搜索服务未返回有效的 REST 响应行"));
            return resp;
        }
        const auto &row = res.rows.at(0);
        resp.httpStatus = row.at(0).toInt();
        resp.elapsedMs = row.at(1).toLongLong();
        resp.body = row.at(2).toString().toUtf8();
        if (resp.httpStatus < 200 || resp.httpStatus >= 300) {
            resp.error = SearchDbaRedactSecrets(
                trText(QStringLiteral("HTTP %1：%2"))
                    .arg(resp.httpStatus)
                    .arg(QString::fromUtf8(resp.body.left(512))));
        }
    } catch (const std::exception &e) {
        resp.error = SearchDbaRedactSecrets(QString::fromUtf8(e.what()));
    } catch (...) {
        resp.error = trText(QStringLiteral("执行搜索服务管理请求时发生未知异常"));
    }
    return resp;
}

QueryResult SearchDbaProbeConnectionInfo(const ConnectionProfile &profile,
                                         const Cancellation &cancel) {
    const Cancellation token = cancel ? cancel : cancellation();
    QueryResult out;
    if (token->load()) {
        out.cancelled = true;
        return out;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            out.error = trText(QStringLiteral("无法创建搜索服务会话"));
            return out;
        }
        out = db->execute(QStringLiteral("{\"operation\":\"info\"}"),
                          QueryLimits{10, 64 * 1024, 8192},
                          token);
        if (!out.error.isEmpty())
            out.error = SearchDbaRedactSecrets(out.error);
    } catch (const std::exception &e) {
        out.error = SearchDbaRedactSecrets(QString::fromUtf8(e.what()));
    } catch (...) {
        out.error = trText(QStringLiteral("探测搜索服务状态时发生未知异常"));
    }
    return out;
}

} // namespace quesail
