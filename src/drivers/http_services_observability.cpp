// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "http_services_observability.hpp"
#include "http_json.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QThread>
#include <QUrl>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;
using Auth = HttpServiceAuth;

const QVector<HttpServiceInfo> kObservabilityServices{
    {K::Prometheus, "prometheus", "Prometheus / Thanos", 9090, Auth::Basic,
     "https://prometheus.io/docs/prometheus/latest/querying/api/", "租户 / 前缀："},
    {K::GrafanaLoki, "loki", "Grafana Loki", 3100, Auth::Basic,
     "https://grafana.com/docs/loki/latest/reference/loki-http-api/", "X-Scope-OrgID："},
    {K::VictoriaLogs, "victorialogs", "VictoriaLogs", 9428, Auth::Basic,
     "https://docs.victoriametrics.com/victorialogs/querying/", "租户 ID："},
    {K::FlinkSql, "flink-sql", "Apache Flink SQL Gateway", 8083, Auth::Basic,
     "https://nightlies.apache.org/flink/flink-docs-stable/docs/dev/table/sql-gateway/rest/", "默认 Catalog："},
    {K::KsqlDb, "ksqldb", "ksqlDB", 8088, Auth::Basic,
     "https://docs.ksqldb.io/en/latest/developer-guide/ksqldb-rest-api/", ""},
    {K::IcebergRest, "iceberg-rest", "Iceberg REST Catalog", 8181, Auth::Bearer,
     "https://iceberg.apache.org/rest-catalog-spec/", "前缀 / Warehouse："}
};

QString formatLabels(const QJsonObject &labels) {
    QStringList parts;
    for (auto it = labels.constBegin(); it != labels.constEnd(); ++it)
        parts << QStringLiteral("%1=\"%2\"").arg(it.key(), it.value().toString());
    std::sort(parts.begin(), parts.end());
    return QLatin1Char('{') + parts.join(QStringLiteral(", ")) + QLatin1Char('}');
}

QString boundedCell(const QString &s, const QueryLimits &limits, bool &cellTruncated) {
    const QByteArray utf8 = s.toUtf8();
    if (utf8.size() <= limits.maxCellBytes) return s;
    cellTruncated = true;
    int len = limits.maxCellBytes;
    while (len > 0 && (static_cast<unsigned char>(utf8.at(len)) & 0xC0) == 0x80) --len;
    return QString::fromUtf8(utf8.constData(), len);
}

QByteArray urlEncodeQuery(const QString &s) {
    return QUrl::toPercentEncoding(s);
}

class ObservabilityHttpDatabase final : public Database {
public:
    ObservabilityHttpDatabase(const HttpServiceInfo &info, const ConnectionProfile &profile)
        : info_(info), profile_(profile), transport_(profile), timeoutMs_(qMax(2000, profile.advanced.connectTimeout * 1000)) {
        if (info_.auth == Auth::Bearer && !profile.password.isEmpty()) {
            headers_.append({QByteArrayLiteral("Authorization"), "Bearer " + profile.password.toUtf8()});
        } else if (info_.auth == Auth::Basic && !profile.user.isEmpty()) {
            headers_.append({QByteArrayLiteral("Authorization"),
                             native::HttpJsonTransport::basicAuth(profile.user, profile.password)});
        }
        if (info_.kind == K::GrafanaLoki && !profile.database.trimmed().isEmpty()) {
            headers_.append({QByteArrayLiteral("X-Scope-OrgID"), profile.database.trimmed().toUtf8()});
        }
        version_ = detectVersion({});
    }

    QString serverVersion() override { return version_; }

    bool healthy() const override { return true; }

    QStringList tables() override {
        return listCatalogItems({});
    }

    QueryResult execute(const QString &rawQuery, QueryLimits limits, const Cancellation &cancel) override {
        const QString q = rawQuery.trimmed();
        if (q.isEmpty()) {
            QueryResult r;
            r.error = quesail::trText(QStringLiteral("请输入查询语句"));
            return r;
        }
        switch (info_.kind) {
        case K::Prometheus: return executePrometheus(q, limits, cancel);
        case K::GrafanaLoki: return executeLoki(q, limits, cancel);
        case K::VictoriaLogs: return executeVictoriaLogs(q, limits, cancel);
        case K::FlinkSql: return executeFlinkSql(q, limits, cancel);
        case K::KsqlDb: return executeKsql(q, limits, cancel);
        case K::IcebergRest: return executeIceberg(q, limits, cancel);
        default: break;
        }
        QueryResult r;
        r.error = quesail::trText(QStringLiteral("未知的 HTTP 可观测性服务类型"));
        return r;
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        CatalogResult out;
        if (parent.kind == QLatin1String("connection")) {
            const QStringList items = listCatalogItems(cancel);
            for (const QString &item : items) {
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
    QString flinkSessionHandle_;

    native::HttpResponse call(const QByteArray &method, const QByteArray &target, const QByteArray &body,
                              const native::HttpHeaders &extra, const Cancellation &cancel) {
        native::HttpHeaders merged = headers_;
        for (const auto &h : extra) merged.append(h);
        return transport_.request(method, target, body, merged, cancel, timeoutMs_);
    }

    QString detectVersion(const Cancellation &cancel) {
        if (info_.kind == K::Prometheus) {
            const auto resp = call("GET", "/api/v1/status/buildinfo", {}, {}, cancel);
            if (resp.status == 200) {
                const auto obj = QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("data")).toObject();
                const QString ver = obj.value(QStringLiteral("version")).toString();
                return ver.isEmpty() ? QStringLiteral("Prometheus") : QStringLiteral("Prometheus %1").arg(ver);
            }
            if (resp.status == 401 || resp.status == 403)
                throw std::runtime_error("Prometheus 拒绝凭据");
            throw std::runtime_error(quesail::trText(QStringLiteral("Prometheus 返回 HTTP %1")).arg(resp.status).toStdString());
        }
        if (info_.kind == K::GrafanaLoki) {
            const auto resp = call("GET", "/ready", {}, {}, cancel);
            if (resp.status == 200) return QStringLiteral("Grafana Loki (ready)");
            throw std::runtime_error(quesail::trText(QStringLiteral("Grafana Loki 返回 HTTP %1")).arg(resp.status).toStdString());
        }
        if (info_.kind == K::VictoriaLogs) {
            const auto resp = call("GET", "/health", {}, {}, cancel);
            if (resp.status == 200) return QStringLiteral("VictoriaLogs");
            throw std::runtime_error(quesail::trText(QStringLiteral("VictoriaLogs 返回 HTTP %1")).arg(resp.status).toStdString());
        }
        if (info_.kind == K::FlinkSql) {
            const auto resp = call("GET", "/v1/info", {}, {}, cancel);
            if (resp.status == 200) {
                const auto obj = QJsonDocument::fromJson(resp.body).object();
                return QStringLiteral("%1 %2").arg(
                    obj.value(QStringLiteral("productName")).toString(QStringLiteral("Flink")),
                    obj.value(QStringLiteral("version")).toString());
            }
            throw std::runtime_error(quesail::trText(QStringLiteral("Flink SQL Gateway 返回 HTTP %1")).arg(resp.status).toStdString());
        }
        if (info_.kind == K::KsqlDb) {
            const auto resp = call("GET", "/info", {}, {}, cancel);
            if (resp.status == 200) {
                const auto obj = QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("KsqlServerInfo")).toObject();
                return QStringLiteral("ksqlDB %1").arg(obj.value(QStringLiteral("version")).toString());
            }
            throw std::runtime_error(quesail::trText(QStringLiteral("ksqlDB 返回 HTTP %1")).arg(resp.status).toStdString());
        }
        if (info_.kind == K::IcebergRest) {
            const auto resp = call("GET", "/v1/config", {}, {}, cancel);
            if (resp.status == 200) return QStringLiteral("Iceberg REST Catalog");
            throw std::runtime_error(quesail::trText(QStringLiteral("Iceberg REST 返回 HTTP %1")).arg(resp.status).toStdString());
        }
        return QString::fromLatin1(info_.name);
    }

    QStringList listCatalogItems(const Cancellation &cancel) {
        QStringList items;
        if (info_.kind == K::Prometheus) {
            const auto resp = call("GET", "/api/v1/label/__name__/values", {}, {}, cancel);
            if (resp.status == 200) {
                const auto arr = QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("data")).toArray();
                for (int i = 0; i < qMin(int(arr.size()), 500); ++i) items << arr.at(i).toString();
            }
        } else if (info_.kind == K::GrafanaLoki) {
            const auto resp = call("GET", "/loki/api/v1/labels", {}, {}, cancel);
            if (resp.status == 200) {
                const auto arr = QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("data")).toArray();
                for (int i = 0; i < qMin(int(arr.size()), 200); ++i) items << arr.at(i).toString();
            }
        } else if (info_.kind == K::VictoriaLogs) {
            const auto resp = call("GET", "/select/logsql/field_names?query=*", {}, {}, cancel);
            if (resp.status == 200) {
                const auto arr = QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("values")).toArray();
                for (int i = 0; i < qMin(int(arr.size()), 200); ++i)
                    items << arr.at(i).toObject().value(QStringLiteral("value")).toString();
            }
        } else if (info_.kind == K::KsqlDb) {
            const auto r = executeKsql(QStringLiteral("LIST STREAMS;"), {200, 1024 * 1024, 4096}, cancel);
            for (const auto &row : r.rows) {
                if (!row.isEmpty()) items << row.at(0).toString();
            }
        } else if (info_.kind == K::IcebergRest) {
            const auto resp = call("GET", "/v1/namespaces", {}, {}, cancel);
            if (resp.status == 200) {
                const auto nss = QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("namespaces")).toArray();
                for (int i = 0; i < qMin(int(nss.size()), 100); ++i) {
                    const auto nsArr = nss.at(i).toArray();
                    QStringList parts;
                    for (const auto &p : nsArr) parts << p.toString();
                    if (!parts.isEmpty()) items << parts.join(QLatin1Char('.'));
                }
            }
        } else if (info_.kind == K::FlinkSql) {
            const auto r = executeFlinkSql(QStringLiteral("SHOW TABLES"), {200, 1024 * 1024, 4096}, cancel);
            for (const auto &row : r.rows) {
                if (!row.isEmpty()) items << row.at(0).toString();
            }
        }
        return items;
    }

    QueryResult executePrometheus(const QString &q, const QueryLimits &limits, const Cancellation &cancel) {
        const QByteArray target = "/api/v1/query?query=" + urlEncodeQuery(q);
        const auto resp = call("GET", target, {}, {}, cancel);
        if (resp.cancelled) { QueryResult r; r.cancelled = true; return r; }
        if (resp.status != 200) {
            QueryResult r;
            r.error = quesail::trText(QStringLiteral("Prometheus 查询失败 (HTTP %1): %2"))
                          .arg(resp.status).arg(QString::fromUtf8(resp.body.left(512)));
            return r;
        }
        return parsePrometheusQueryResponse(resp.body, limits);
    }

    QueryResult executeLoki(const QString &q, const QueryLimits &limits, const Cancellation &cancel) {
        const int lim = qBound(1, limits.maxRows, 1000);
        const QByteArray target = "/loki/api/v1/query_range?query=" + urlEncodeQuery(q) +
                                  "&limit=" + QByteArray::number(lim);
        const auto resp = call("GET", target, {}, {}, cancel);
        if (resp.cancelled) { QueryResult r; r.cancelled = true; return r; }
        if (resp.status != 200) {
            QueryResult r;
            r.error = quesail::trText(QStringLiteral("Loki 查询失败 (HTTP %1): %2"))
                          .arg(resp.status).arg(QString::fromUtf8(resp.body.left(512)));
            return r;
        }
        return parseLokiQueryResponse(resp.body, limits);
    }

    QueryResult executeVictoriaLogs(const QString &q, const QueryLimits &limits, const Cancellation &cancel) {
        const int lim = qBound(1, limits.maxRows, 5000);
        const QByteArray target = "/select/logsql/query?query=" + urlEncodeQuery(q) +
                                  "&limit=" + QByteArray::number(lim);
        const auto resp = call("GET", target, {}, {}, cancel);
        if (resp.cancelled) { QueryResult r; r.cancelled = true; return r; }
        if (resp.status != 200) {
            QueryResult r;
            r.error = quesail::trText(QStringLiteral("VictoriaLogs 查询失败 (HTTP %1): %2"))
                          .arg(resp.status).arg(QString::fromUtf8(resp.body.left(512)));
            return r;
        }
        return parseVictoriaLogsNdjson(resp.body, limits);
    }

    QString ensureFlinkSession(const Cancellation &cancel) {
        if (!flinkSessionHandle_.isEmpty()) return flinkSessionHandle_;
        const QByteArray body = R"({"properties":{}})";
        const auto resp = call("POST", "/v1/sessions", body,
                               {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")}},
                               cancel);
        if (resp.status != 200)
            throw std::runtime_error(quesail::trText(QStringLiteral("创建 Flink 会话失败 (HTTP %1)")).arg(resp.status).toStdString());
        flinkSessionHandle_ = QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("sessionHandle")).toString();
        return flinkSessionHandle_;
    }

    QueryResult executeFlinkSql(const QString &sql, const QueryLimits &limits, const Cancellation &cancel) {
        QueryResult r;
        const QString session = ensureFlinkSession(cancel);
        const QByteArray payload = QJsonDocument(QJsonObject{{QStringLiteral("statement"), sql}}).toJson(QJsonDocument::Compact);
        const auto sub = call("POST", "/v1/sessions/" + session.toUtf8() + "/statements", payload,
                              {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")}}, cancel);
        if (sub.cancelled) { r.cancelled = true; return r; }
        if (sub.status != 200) {
            r.error = quesail::trText(QStringLiteral("Flink 语句提交失败 (HTTP %1): %2"))
                          .arg(sub.status).arg(QString::fromUtf8(sub.body.left(512)));
            return r;
        }
        const QString opHandle = QJsonDocument::fromJson(sub.body).object().value(QStringLiteral("operationHandle")).toString();
        const int maxRows = qMax(1, limits.maxRows);
        for (int token = 0; token < 20; ++token) {
            if (cancel && cancel->load()) { r.cancelled = true; return r; }
            const QByteArray resPath = "/v1/sessions/" + session.toUtf8() + "/operations/" +
                                       opHandle.toUtf8() + "/result/" + QByteArray::number(token);
            const auto poll = call("GET", resPath, {}, {}, cancel);
            if (poll.status != 200) break;
            const QJsonObject obj = QJsonDocument::fromJson(poll.body).object();
            const QString resultType = obj.value(QStringLiteral("resultType")).toString();
            if (resultType == QLatin1String("NOT_READY")) {
                QThread::msleep(120);
                continue;
            }
            const QJsonObject results = obj.value(QStringLiteral("results")).toObject();
            if (r.columns.isEmpty()) {
                for (const auto &col : results.value(QStringLiteral("columns")).toArray())
                    r.columns << col.toObject().value(QStringLiteral("name")).toString();
            }
            const QJsonArray data = results.value(QStringLiteral("data")).toArray();
            for (const auto &item : data) {
                if (int(r.rows.size()) >= maxRows) { r.truncated = true; return r; }
                const QJsonArray fields = item.toObject().value(QStringLiteral("fields")).toArray();
                QVector<QVariant> row;
                for (const auto &f : fields) row.append(f.toVariant());
                r.rows.append(std::move(row));
            }
            if (obj.value(QStringLiteral("nextResultUri")).toString().isEmpty()) break;
        }
        return r;
    }

    QueryResult executeKsql(const QString &stmt, const QueryLimits &limits, const Cancellation &cancel) {
        const QString upper = stmt.trimmed().toUpper();
        const bool isPullQuery = upper.startsWith(QStringLiteral("SELECT "));
        const QByteArray endpoint = isPullQuery ? QByteArrayLiteral("/query") : QByteArrayLiteral("/ksql");
        const QByteArray payload = QJsonDocument(QJsonObject{{QStringLiteral("ksql"), stmt}}).toJson(QJsonDocument::Compact);
        const auto resp = call("POST", endpoint, payload,
                               {{QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/vnd.ksql.v1+json; charset=utf-8")}},
                               cancel);
        if (resp.cancelled) { QueryResult r; r.cancelled = true; return r; }
        if (resp.status != 200) {
            QueryResult r;
            r.error = quesail::trText(QStringLiteral("ksqlDB 请求失败 (HTTP %1): %2"))
                          .arg(resp.status).arg(QString::fromUtf8(resp.body.left(512)));
            return r;
        }
        return parseKsqlResponse(resp.body, limits);
    }

    QueryResult executeIceberg(const QString &q, const QueryLimits &limits, const Cancellation &cancel) {
        QueryResult r;
        const QString cmd = q.trimmed();
        if (cmd.compare(QStringLiteral("NAMESPACES"), Qt::CaseInsensitive) == 0 ||
            cmd.compare(QStringLiteral("SHOW NAMESPACES"), Qt::CaseInsensitive) == 0) {
            const auto resp = call("GET", "/v1/namespaces", {}, {}, cancel);
            if (resp.status != 200) { r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
            r.columns = QStringList{QStringLiteral("namespace")};
            for (const auto &v : QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("namespaces")).toArray()) {
                QStringList parts;
                for (const auto &p : v.toArray()) parts << p.toString();
                r.rows.append(QVector<QVariant>{parts.join(QLatin1Char('.'))});
            }
            return r;
        }
        // Support "TABLES <namespace>" or "DESCRIBE <namespace>.<table>"
        const QStringList parts = cmd.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() >= 2 && parts.at(0).compare(QStringLiteral("TABLES"), Qt::CaseInsensitive) == 0) {
            const QByteArray ns = urlEncodeQuery(parts.at(1));
            const auto resp = call("GET", "/v1/namespaces/" + ns + "/tables", {}, {}, cancel);
            if (resp.status != 200) { r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
            r.columns = QStringList{QStringLiteral("namespace"), QStringLiteral("table")};
            for (const auto &id : QJsonDocument::fromJson(resp.body).object().value(QStringLiteral("identifiers")).toArray()) {
                const auto obj = id.toObject();
                r.rows.append(QVector<QVariant>{parts.at(1), obj.value(QStringLiteral("name")).toString()});
            }
            return r;
        }
        if (parts.size() >= 2 && (parts.at(0).compare(QStringLiteral("DESCRIBE"), Qt::CaseInsensitive) == 0 ||
                                  parts.at(0).compare(QStringLiteral("DESC"), Qt::CaseInsensitive) == 0)) {
            const QString target = parts.at(1);
            const int dot = target.lastIndexOf(QLatin1Char('.'));
            if (dot <= 0) {
                r.error = quesail::trText(QStringLiteral("用法：DESCRIBE <namespace>.<table>"));
                return r;
            }
            const auto resp = call("GET", "/v1/namespaces/" + urlEncodeQuery(target.left(dot)) +
                                              "/tables/" + urlEncodeQuery(target.mid(dot + 1)), {}, {}, cancel);
            if (resp.status != 200) { r.error = QStringLiteral("HTTP %1").arg(resp.status); return r; }
            return parseIcebergTableMetadata(resp.body);
        }
        Q_UNUSED(limits);
        r.error = quesail::trText(QStringLiteral("Iceberg REST 支持命令：SHOW NAMESPACES、TABLES <ns>、DESCRIBE <ns>.<table>"));
        return r;
    }
};

} // namespace

const QVector<HttpServiceInfo> &observabilityHttpServiceInfos() {
    return kObservabilityServices;
}

bool isObservabilityTimeSeriesKind(DatabaseKind kind) {
    return kind == K::Prometheus || kind == K::GrafanaLoki || kind == K::VictoriaLogs;
}

bool validateObservabilityHttpService(const ConnectionProfile &profile) {
    for (const auto &info : kObservabilityServices) {
        if (info.kind == profile.driver) {
            if (profile.host.trimmed().isEmpty() || profile.port < 1 || profile.port > 65535)
                throw std::runtime_error(quesail::trText(QStringLiteral("%1 需要有效的 HTTP(S) 主机和端口")).arg(QString::fromLatin1(info.name)).toStdString());
            return true;
        }
    }
    return false;
}

std::unique_ptr<Database> tryConnectObservabilityHttpService(const ConnectionProfile &profile) {
    for (const auto &info : kObservabilityServices) {
        if (info.kind == profile.driver)
            return std::make_unique<ObservabilityHttpDatabase>(info, profile);
    }
    return nullptr;
}

QueryResult parsePrometheusQueryResponse(const QByteArray &json, const QueryLimits &limits) {
    QueryResult r;
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    if (root.value(QStringLiteral("status")).toString() != QLatin1String("success")) {
        r.error = root.value(QStringLiteral("error")).toString(QStringLiteral("Prometheus 返回错误状态"));
        return r;
    }
    const QJsonObject data = root.value(QStringLiteral("data")).toObject();
    const QString resultType = data.value(QStringLiteral("resultType")).toString();
    r.columns = QStringList{QStringLiteral("timestamp"), QStringLiteral("metric"), QStringLiteral("value")};
    const int maxRows = qMax(1, limits.maxRows);

    if (resultType == QLatin1String("vector")) {
        for (const auto &item : data.value(QStringLiteral("result")).toArray()) {
            if (int(r.rows.size()) >= maxRows) { r.truncated = true; break; }
            const QJsonObject obj = item.toObject();
            const QJsonArray val = obj.value(QStringLiteral("value")).toArray();
            const QString ts = val.size() >= 1 ? QDateTime::fromMSecsSinceEpoch(qint64(val.at(0).toDouble() * 1000.0), Qt::UTC).toString(Qt::ISODate) : QString{};
            const QString v = val.size() >= 2 ? val.at(1).toString() : QString{};
            r.rows.append(QVector<QVariant>{ts, formatLabels(obj.value(QStringLiteral("metric")).toObject()), v});
        }
    } else if (resultType == QLatin1String("matrix")) {
        for (const auto &item : data.value(QStringLiteral("result")).toArray()) {
            const QJsonObject obj = item.toObject();
            const QString labels = formatLabels(obj.value(QStringLiteral("metric")).toObject());
            for (const auto &pt : obj.value(QStringLiteral("values")).toArray()) {
                if (int(r.rows.size()) >= maxRows) { r.truncated = true; return r; }
                const QJsonArray val = pt.toArray();
                const QString ts = val.size() >= 1 ? QDateTime::fromMSecsSinceEpoch(qint64(val.at(0).toDouble() * 1000.0), Qt::UTC).toString(Qt::ISODate) : QString{};
                const QString v = val.size() >= 2 ? val.at(1).toString() : QString{};
                r.rows.append(QVector<QVariant>{ts, labels, v});
            }
        }
    } else if (resultType == QLatin1String("scalar")) {
        const QJsonArray val = data.value(QStringLiteral("result")).toArray();
        const QString ts = val.size() >= 1 ? QDateTime::fromMSecsSinceEpoch(qint64(val.at(0).toDouble() * 1000.0), Qt::UTC).toString(Qt::ISODate) : QString{};
        const QString v = val.size() >= 2 ? val.at(1).toString() : QString{};
        r.rows.append(QVector<QVariant>{ts, QStringLiteral("{}"), v});
    }
    return r;
}

QueryResult parseLokiQueryResponse(const QByteArray &json, const QueryLimits &limits) {
    QueryResult r;
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    if (root.value(QStringLiteral("status")).toString() != QLatin1String("success")) {
        r.error = QStringLiteral("Loki 返回错误状态");
        return r;
    }
    r.columns = QStringList{QStringLiteral("timestamp"), QStringLiteral("stream"), QStringLiteral("line")};
    const int maxRows = qMax(1, limits.maxRows);
    const QJsonArray streams = root.value(QStringLiteral("data")).toObject().value(QStringLiteral("result")).toArray();
    for (const auto &s : streams) {
        const QJsonObject obj = s.toObject();
        const QString labels = formatLabels(obj.value(QStringLiteral("stream")).toObject());
        for (const auto &v : obj.value(QStringLiteral("values")).toArray()) {
            if (int(r.rows.size()) >= maxRows) { r.truncated = true; return r; }
            const QJsonArray pair = v.toArray();
            const QString ts = pair.size() >= 1 ? pair.at(0).toString() : QString{};
            bool trunc = false;
            const QString line = pair.size() >= 2 ? boundedCell(pair.at(1).toString(), limits, trunc) : QString{};
            if (trunc) r.cellTruncated = true;
            r.rows.append(QVector<QVariant>{ts, labels, line});
        }
    }
    return r;
}

QueryResult parseVictoriaLogsNdjson(const QByteArray &ndjson, const QueryLimits &limits) {
    QueryResult r;
    const QList<QByteArray> lines = ndjson.split('\n');
    const int maxRows = qMax(1, limits.maxRows);
    QVector<QJsonObject> objs;
    QStringList cols;
    QSet<QString> seenCols;
    for (const QByteArray &line : lines) {
        const QByteArray t = line.trimmed();
        if (t.isEmpty()) continue;
        if (int(objs.size()) >= maxRows) { r.truncated = true; break; }
        const QJsonDocument doc = QJsonDocument::fromJson(t);
        if (!doc.isObject()) continue;
        const QJsonObject obj = doc.object();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!seenCols.contains(it.key())) {
                seenCols.insert(it.key());
                cols << it.key();
            }
        }
        objs.append(obj);
    }
    r.columns = cols;
    for (const auto &obj : objs) {
        QVector<QVariant> row;
        row.reserve(int(cols.size()));
        for (const QString &c : cols) {
            bool trunc = false;
            row.append(boundedCell(obj.value(c).toVariant().toString(), limits, trunc));
            if (trunc) r.cellTruncated = true;
        }
        r.rows.append(std::move(row));
    }
    return r;
}

QueryResult parseKsqlResponse(const QByteArray &json, const QueryLimits &limits) {
    QueryResult r;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isArray()) {
        r.error = QStringLiteral("ksqlDB 响应不是 JSON 数组");
        return r;
    }
    const QJsonArray arr = doc.array();
    if (arr.isEmpty()) return r;
    const QJsonObject first = arr.at(0).toObject();
    if (first.contains(QStringLiteral("streams"))) {
        r.columns = QStringList{QStringLiteral("name"), QStringLiteral("topic"), QStringLiteral("keyFormat"), QStringLiteral("valueFormat")};
        for (const auto &v : first.value(QStringLiteral("streams")).toArray()) {
            const auto o = v.toObject();
            r.rows.append(QVector<QVariant>{o.value(QStringLiteral("name")).toString(),
                                       o.value(QStringLiteral("topic")).toString(),
                                       o.value(QStringLiteral("keyFormat")).toString(),
                                       o.value(QStringLiteral("valueFormat")).toString()});
        }
        return r;
    }
    if (first.contains(QStringLiteral("tables"))) {
        r.columns = QStringList{QStringLiteral("name"), QStringLiteral("topic"), QStringLiteral("keyFormat"), QStringLiteral("valueFormat")};
        for (const auto &v : first.value(QStringLiteral("tables")).toArray()) {
            const auto o = v.toObject();
            r.rows.append(QVector<QVariant>{o.value(QStringLiteral("name")).toString(),
                                       o.value(QStringLiteral("topic")).toString(),
                                       o.value(QStringLiteral("keyFormat")).toString(),
                                       o.value(QStringLiteral("valueFormat")).toString()});
        }
        return r;
    }
    if (first.contains(QStringLiteral("header"))) {
        const QString schema = first.value(QStringLiteral("header")).toObject().value(QStringLiteral("schema")).toString();
        r.columns = schema.split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (QString &c : r.columns) c = c.trimmed();
        const int maxRows = qMax(1, limits.maxRows);
        for (int i = 1; i < int(arr.size()); ++i) {
            if (int(r.rows.size()) >= maxRows) { r.truncated = true; break; }
            const QJsonArray cols = arr.at(i).toObject().value(QStringLiteral("row")).toObject().value(QStringLiteral("columns")).toArray();
            QVector<QVariant> row;
            for (const auto &cv : cols) row.append(cv.toVariant());
            r.rows.append(std::move(row));
        }
        return r;
    }
    r.columns = QStringList{QStringLiteral("response")};
    r.rows.append(QVector<QVariant>{QString::fromUtf8(json)});
    return r;
}

QueryResult parseIcebergTableMetadata(const QByteArray &json) {
    QueryResult r;
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    const QJsonObject meta = root.value(QStringLiteral("metadata")).toObject();
    r.columns = QStringList{QStringLiteral("field_id"), QStringLiteral("name"), QStringLiteral("type"), QStringLiteral("required")};
    const int currentSchemaId = meta.value(QStringLiteral("current-schema-id")).toInt(-1);
    QJsonArray fields;
    for (const auto &s : meta.value(QStringLiteral("schemas")).toArray()) {
        const auto so = s.toObject();
        if (currentSchemaId < 0 || so.value(QStringLiteral("schema-id")).toInt(-2) == currentSchemaId) {
            fields = so.value(QStringLiteral("fields")).toArray();
            break;
        }
    }
    for (const auto &fv : fields) {
        const auto fo = fv.toObject();
        const QString typeStr = fo.value(QStringLiteral("type")).isString()
            ? fo.value(QStringLiteral("type")).toString()
            : QString::fromUtf8(QJsonDocument(fo.value(QStringLiteral("type")).toObject()).toJson(QJsonDocument::Compact));
        r.rows.append(QVector<QVariant>{fo.value(QStringLiteral("id")).toInt(),
                                   fo.value(QStringLiteral("name")).toString(),
                                   typeStr,
                                   fo.value(QStringLiteral("required")).toBool()});
    }
    return r;
}

} // namespace quesail
