#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "../core/client_codec.hpp"
#include "collector.hpp"
#include "http_json.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

namespace quesail {
namespace {
using native::fail;

QString tdengineHttpTypeName(const QJsonValue &val) {
    if (val.isString())
        return val.toString();
    switch (val.toInt(-1)) {
    case 1: return QStringLiteral("BOOL");
    case 2: return QStringLiteral("TINYINT");
    case 3: return QStringLiteral("SMALLINT");
    case 4: return QStringLiteral("INT");
    case 5: return QStringLiteral("BIGINT");
    case 6: return QStringLiteral("FLOAT");
    case 7: return QStringLiteral("DOUBLE");
    case 8: return QStringLiteral("VARCHAR");
    case 9: return QStringLiteral("TIMESTAMP");
    case 10: return QStringLiteral("NCHAR");
    case 11: return QStringLiteral("TINYINT UNSIGNED");
    case 12: return QStringLiteral("SMALLINT UNSIGNED");
    case 13: return QStringLiteral("INT UNSIGNED");
    case 14: return QStringLiteral("BIGINT UNSIGNED");
    case 15: return QStringLiteral("JSON");
    case 16: return QStringLiteral("VARBINARY");
    case 17: return QStringLiteral("DECIMAL");
    case 18: return QStringLiteral("BLOB");
    case 20: return QStringLiteral("GEOMETRY");
    default: return QStringLiteral("VARCHAR");
    }
}

QVariant tdCell(const QJsonValue &val, native::Collector &collector) {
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

    auto len = qMin(size_t(utf8.size()), size_t(collector.limits.maxCellBytes));
    const bool truncated = len < size_t(utf8.size());
    collector.result.cellTruncated |= truncated;
    if (truncated)
        len = snapUtf8TruncateLength(utf8.constData(), size_t(utf8.size()), len);
    return QString::fromUtf8(utf8.constData(), int(len));
}

class TdengineHttpDatabase final : public Database {
    native::HttpJsonTransport http_;
    QByteArray authorization_;
    QByteArray endpoint_;
    QString version_;
    int timeoutMs_;

    QJsonObject postSql(const QString &sql, const Cancellation &cancel, int timeoutMs) {
        const native::HttpHeaders headers{
            {QByteArray("Content-Type"), QByteArray("text/plain; charset=utf-8")},
            {QByteArray("Authorization"), authorization_},
        };
        const auto response = http_.request(QByteArray("POST"), endpoint_, sql.toUtf8(), headers, cancel, timeoutMs);
        if (response.cancelled)
            return {};
        const auto doc = QJsonDocument::fromJson(response.body);
        if (response.status < 200 || response.status >= 300) {
            const auto desc = doc.isObject() ? doc.object().value(QStringLiteral("desc")).toString() : QString{};
            if (!desc.isEmpty())
                fail(desc.left(2000));
            fail(quesail::trText(QStringLiteral("TDengine REST 接口返回 HTTP %1")).arg(response.status));
        }
        if (!doc.isObject())
            fail("TDengine REST 接口未返回有效 JSON");
        const auto obj = doc.object();
        const int code = obj.value(QStringLiteral("code")).toInt(0);
        if (code != 0) {
            const auto desc = obj.value(QStringLiteral("desc")).toString();
            fail(desc.isEmpty()
                     ? quesail::trText(QStringLiteral("TDengine 执行失败（代码 %1）")).arg(code)
                     : desc.left(2000));
        }
        return obj;
    }

public:
    explicit TdengineHttpDatabase(const ConnectionProfile &profile)
        : http_(profile),
          authorization_(native::HttpJsonTransport::basicAuth(
              profile.user.isEmpty() ? QStringLiteral("root") : profile.user,
              profile.password.isEmpty() && profile.user.isEmpty() ? QStringLiteral("taosdata") : profile.password)),
          endpoint_(profile.database.isEmpty()
                        ? QByteArray("/rest/sql")
                        : (QByteArray("/rest/sql/") + QUrl::toPercentEncoding(profile.database))),
          timeoutMs_(1000 * qBound(1, profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30, 600)) {
        const int connectMs = 1000 * qBound(1, profile.advanced.connectTimeout, 600);
        const auto info = postSql(QStringLiteral("SELECT SERVER_VERSION()"), cancellation(), connectMs);
        const auto data = info.value(QStringLiteral("data")).toArray();
        if (!data.isEmpty())
            version_ = data.first().toArray().first().toString();
    }

    ~TdengineHttpDatabase() override { authorization_.fill('\0'); }
    QString serverVersion() override { return version_; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }

    QStringList tables() override {
        const auto listed = execute(QStringLiteral("SHOW TABLES"), {1000}, cancellation());
        QStringList out;
        for (const auto &row : listed.rows)
            out << row.value(0).toString();
        return out;
    }

    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector collector(limits);
        auto &out = collector.result;
        try {
            native::validate(sql, sql::Dialect::Tdengine, definitionMode_);
            if (cancel->load()) {
                out.cancelled = true;
                return out;
            }
            const auto obj = postSql(sql, cancel, timeoutMs_);
            if (cancel->load()) {
                out.cancelled = true;
                return out;
            }
            const auto meta = obj.value(QStringLiteral("column_meta")).toArray();
            if (meta.size() > 4096)
                fail("TDengine 查询列数超过限制");
            if (meta.isEmpty()) {
                out.affectedRows = jsonInteger(obj.value(QStringLiteral("rows")), 0);
                return out;
            }
            for (const auto &entry : meta) {
                const auto col = entry.toArray();
                out.columns << col.at(0).toString();
                out.columnTypes << tdengineHttpTypeName(col.at(1));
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
                if (cells.size() != out.columns.size())
                    fail("TDengine 查询结果列数与元数据不一致");
                QVector<QVariant> values;
                values.reserve(cells.size());
                for (const auto &cell : cells)
                    values << tdCell(cell, collector);
                if (!collector.add(std::move(values)))
                    break;
            }
            if (preview_ && !out.rows.isEmpty())
                preview_(out);
        } catch (const std::exception &error) {
            if (!cancel->load())
                out.error = QString::fromUtf8(error.what());
        }
        out.cancelled = cancel->load();
        return out;
    }
};
} // namespace

std::unique_ptr<Database> connectTdengineHttp(const ConnectionProfile &profile) {
    return std::make_unique<TdengineHttpDatabase>(profile);
}
} // namespace quesail
