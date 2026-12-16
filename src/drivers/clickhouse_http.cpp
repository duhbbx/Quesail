#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "../core/client_codec.hpp"
#include "collector.hpp"
#include "http_json.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>
#include <QUuid>

namespace quesail {
namespace {
using native::fail;

QString clickHouseErrorMessage(const native::HttpResponse &reply, const ConnectionProfile &profile) {
    const auto bodyText = QString::fromUtf8(reply.body).trimmed();
    if (!bodyText.isEmpty()) {
        const auto doc = QJsonDocument::fromJson(reply.body);
        if (doc.isObject() && doc.object().contains(QStringLiteral("exception")))
            return doc.object().value(QStringLiteral("exception")).toString().left(2000);
        return bodyText.left(2000);
    }
    const int port = profile.transportPort ? profile.transportPort : profile.port;
    if (port == 9000) {
        return quesail::trText(QStringLiteral(
            "ClickHouse HTTP 协议连接端口 %1 失败：HTTP 接口默认端口为 8123（HTTPS 默认 8443），9000 为原生 TCP 端口。"))
            .arg(port);
    }
    return quesail::trText(QStringLiteral("ClickHouse HTTP 查询返回状态 %1")).arg(reply.status);
}

QVariant jsonCellToVariant(const QJsonValue &val, native::Collector &collector) {
    if (val.isNull() || val.isUndefined())
        return {};
    if (val.isBool())
        return val.toBool();
    if (val.isDouble())
        return val.toDouble();
    QByteArray utf8;
    if (val.isString())
        utf8 = val.toString().toUtf8();
    else if (val.isArray())
        utf8 = QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact);
    else if (val.isObject())
        utf8 = QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact);
    else
        utf8 = val.toVariant().toString().toUtf8();

    auto length = qMin(size_t(utf8.size()), size_t(collector.limits.maxCellBytes));
    const bool truncated = length < size_t(utf8.size());
    collector.result.cellTruncated |= truncated;
    if (truncated)
        length = snapUtf8TruncateLength(utf8.constData(), size_t(utf8.size()), length);
    return QString::fromUtf8(utf8.constData(), int(length));
}

class ClickHouseHttpDatabase final : public Database {
    native::HttpJsonTransport http_;
    ConnectionProfile profile_;
    QString version_;
    int timeoutMs_;

    native::HttpResponse sendSql(const QString &sql, const QVector<QVariant> &parameters,
                                 const Cancellation &cancel, int timeoutMs,
                                 const QString &format = QStringLiteral("JSONCompact")) {
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("default_format"), format);
        query.addQueryItem(QStringLiteral("send_progress_in_http_headers"), QStringLiteral("0"));
        query.addQueryItem(QStringLiteral("query_id"),
                           QStringLiteral("quesail-%1").arg(QUuid::createUuid().toString(QUuid::Id128)));
        for (int i = 0; i < parameters.size(); ++i) {
            const auto &value = parameters.at(i);
            const QString key = QStringLiteral("param_ndg_b%1").arg(i + 1);
            query.addQueryItem(key, value.isNull() ? QStringLiteral("\\N") : value.toString());
        }
        const QByteArray target = QByteArray("/?") + query.toString(QUrl::FullyEncoded).toUtf8();
        native::HttpHeaders headers{
            {QByteArray("Content-Type"), QByteArray("text/plain; charset=utf-8")},
            {QByteArray("X-ClickHouse-User"), profile_.user.isEmpty() ? QByteArray("default") : profile_.user.toUtf8()},
            {QByteArray("X-ClickHouse-Key"), profile_.password.toUtf8()},
            {QByteArray("X-ClickHouse-Database"),
             profile_.database.isEmpty() ? QByteArray("default") : profile_.database.toUtf8()},
        };
        return http_.request(QByteArray("POST"), target, sql.toUtf8(), headers, cancel, timeoutMs);
    }

public:
    explicit ClickHouseHttpDatabase(const ConnectionProfile &profile)
        : http_(profile),
          profile_(profile),
          timeoutMs_(1000 * qBound(1, profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30, 600)) {
        const int connectMs = 1000 * qBound(1, profile.advanced.connectTimeout, 600);
        try {
            const auto resp = sendSql(QStringLiteral("SELECT version()"), {}, cancellation(),
                                      connectMs, QStringLiteral("TabSeparated"));
            if (resp.cancelled)
                fail("ClickHouse 连接已取消");
            if (resp.status < 200 || resp.status >= 300)
                fail(clickHouseErrorMessage(resp, profile_));
            version_ = QString::fromUtf8(resp.body).trimmed();
        } catch (const std::exception &err) {
            const int port = profile_.transportPort ? profile_.transportPort : profile_.port;
            if (port == 9000) {
                fail(quesail::trText(QStringLiteral(
                    "ClickHouse HTTP 连接端口 9000 失败（%1）：请确认 HTTP 端口（默认 8123，HTTPS 默认 8443）。"))
                    .arg(QString::fromUtf8(err.what())));
            }
            throw;
        }
    }

    ~ClickHouseHttpDatabase() override { profile_.password.fill(QChar(0)); }
    QString serverVersion() override { return version_; }
    bool healthy() const override { return true; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }

    QStringList tables() override {
        const auto res = execute(QStringLiteral("SHOW TABLES"), {1000}, cancellation());
        QStringList out;
        for (const auto &row : res.rows)
            out << row.value(0).toString();
        return out;
    }

    QueryResult execute(const QString &statement, QueryLimits limits, const Cancellation &cancel) override {
        return executeBound(statement, {}, limits, cancel);
    }

    QueryResult executeBound(const QString &statement, const QVector<QVariant> &parameters,
                             QueryLimits limits, const Cancellation &cancel) override {
        native::validate(statement, sql::Dialect::ClickHouse, definitionMode_);
        native::Collector collector(limits);
        auto &out = collector.result;
        if (cancel->load()) {
            out.cancelled = true;
            return out;
        }
        try {
            const auto response = sendSql(statement, parameters, cancel, timeoutMs_, QStringLiteral("JSONCompact"));
            if (response.cancelled || cancel->load()) {
                out.cancelled = true;
                return out;
            }
            if (response.status < 200 || response.status >= 300) {
                out.error = clickHouseErrorMessage(response, profile_);
                return out;
            }
            if (response.body.trimmed().isEmpty()) {
                return out;
            }
            const auto doc = QJsonDocument::fromJson(response.body);
            if (!doc.isObject()) {
                // Queries with an explicit FORMAT clause (CSV/TabSeparated/etc.) return plain text.
                out.columns = QStringList{QStringLiteral("result")};
                out.columnTypes = QStringList{QStringLiteral("String")};
                QByteArray text = response.body;
                auto len = qMin(size_t(text.size()), size_t(limits.maxCellBytes));
                out.cellTruncated |= len < size_t(text.size());
                if (len < size_t(text.size()))
                    len = snapUtf8TruncateLength(text.constData(), size_t(text.size()), len);
                collector.add({QString::fromUtf8(text.constData(), int(len))});
                return out;
            }
            const auto obj = doc.object();
            if (obj.contains(QStringLiteral("exception"))) {
                out.error = obj.value(QStringLiteral("exception")).toString().left(2000);
                return out;
            }
            const auto meta = obj.value(QStringLiteral("meta")).toArray();
            if (meta.size() > 4096) {
                out.error = QStringLiteral("ClickHouse 结果列数超出上限");
                return out;
            }
            for (const auto &entry : meta) {
                const auto col = entry.toObject();
                out.columns << col.value(QStringLiteral("name")).toString();
                out.columnTypes << col.value(QStringLiteral("type")).toString();
            }
            const auto data = obj.value(QStringLiteral("data")).toArray();
            for (const auto &rowVal : data) {
                if (cancel->load()) {
                    out.cancelled = true;
                    break;
                }
                if (out.rows.size() >= limits.maxRows) {
                    out.truncated = true;
                    break;
                }
                const auto cells = rowVal.toArray();
                if (cells.size() != out.columns.size()) {
                    out.error = QStringLiteral("ClickHouse 结果列数与元数据不一致");
                    break;
                }
                QVector<QVariant> row;
                row.reserve(cells.size());
                for (const auto &cell : cells)
                    row << jsonCellToVariant(cell, collector);
                if (!collector.add(std::move(row)))
                    break;
            }
            if (preview_ && !out.rows.isEmpty())
                preview_(out);
        } catch (const std::exception &err) {
            if (!cancel->load())
                out.error = QString::fromUtf8(err.what());
        }
        out.cancelled = cancel->load();
        return out;
    }
};
} // namespace

std::unique_ptr<Database> connectClickHouseHttp(const ConnectionProfile &profile) {
    return std::make_unique<ClickHouseHttpDatabase>(profile);
}
} // namespace quesail
