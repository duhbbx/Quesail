#include "quesail/catalog.hpp"
#include "quesail/driver_packages.hpp"
#include "collector.hpp"
#include "worker_transport.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>

namespace quesail {
namespace {
using native::WorkerProcessSession;
constexpr int maxResultBytes = 6 * 1024 * 1024;

class NebulaDatabase final : public Database {
    WorkerProcessSession worker_{DriverPackage::NebulaWorker, QStringLiteral("NebulaGraph")};
    QString version_;
    const int queryMs_;

    QueryResult run(const QString &sql, const QString &scope, QueryLimits limits, const Cancellation &cancel) {
        native::Collector out(limits);
        if (cancel && cancel->load()) {
            out.result.cancelled = true;
            return std::move(out.result);
        }
        try {
            if (sql.trimmed().isEmpty() || sql.contains(QChar(0)))
                native::fail("请填写有效的 nGQL 查询");
            const QJsonObject req{
                {QStringLiteral("operation"), QStringLiteral("query")},
                {QStringLiteral("query"), sql},
                {QStringLiteral("space"), scope},
                {QStringLiteral("maxRows"), limits.maxRows},
                {QStringLiteral("maxCell"), limits.maxCellBytes},
                {QStringLiteral("maxBytes"), int(qMin<qint64>(maxResultBytes, limits.maxBytes))},
            };
            const auto reply = worker_.request(
                req, cancel, queryMs_, worker_.hasCapability(QStringLiteral("soft_cancel")));
            if (reply.value(QStringLiteral("disconnected")).toBool())
                worker_.stop();
            if (reply.value(QStringLiteral("cancelled")).toBool()) {
                out.result.cancelled = true;
                return std::move(out.result);
            }
            out.result.error = reply.value(QStringLiteral("error")).toString();
            if (!out.result.error.isEmpty())
                return std::move(out.result);
            const auto columns = reply.value(QStringLiteral("columns")).toArray();
            const auto types = reply.value(QStringLiteral("types")).toArray();
            if (columns.size() > 1024 || columns.size() != types.size())
                native::fail("NebulaGraph 客户端返回了无效的列");
            for (int i = 0; i < int(columns.size()); ++i) {
                out.result.columns << columns.at(i).toString();
                out.result.columnTypes << types.at(i).toString();
            }
            for (const auto &entry : reply.value(QStringLiteral("rows")).toArray()) {
                if (cancel && cancel->load()) {
                    out.result.cancelled = true;
                    break;
                }
                const auto cells = entry.toArray();
                if (cells.size() != columns.size())
                    native::fail("NebulaGraph 客户端返回了无效的行");
                QVector<QVariant> row;
                row.reserve(int(cells.size()));
                for (const auto &cell : cells)
                    row << WorkerProcessSession::decodeCell(cell, QStringLiteral("NebulaGraph"));
                if (!out.add(std::move(row)))
                    break;
            }
            out.result.truncated |= reply.value(QStringLiteral("truncated")).toBool();
            out.result.cellTruncated = reply.value(QStringLiteral("cellTruncated")).toBool();
        } catch (const std::exception &error) {
            if (cancel && cancel->load())
                out.result.cancelled = true;
            else
                out.result.error = QString::fromUtf8(error.what());
        }
        out.result.cancelled |= (cancel && cancel->load());
        return std::move(out.result);
    }

public:
    explicit NebulaDatabase(const ConnectionProfile &profile)
        : queryMs_(1000 * qBound(1, profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30, 600)) {
        const int connectMs = 1000 * qBound(1, profile.advanced.connectTimeout, 600);
        QByteArray ca;
        if (profile.tls && !profile.ssl.caFile.isEmpty()) {
            QFile file(profile.ssl.caFile);
            if (!file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024)
                native::fail("无法读取 NebulaGraph CA 证书");
            ca = file.readAll();
        }
        const QJsonObject openReq{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("host"), profile.host},
            {QStringLiteral("port"), profile.port},
            {QStringLiteral("user"), profile.user},
            {QStringLiteral("password"), profile.password},
            {QStringLiteral("space"), profile.database},
            {QStringLiteral("tls"), profile.tls},
            {QStringLiteral("ca"), QString::fromUtf8(ca)},
            {QStringLiteral("timeoutMs"), qMax(connectMs, queryMs_)},
        };
        QJsonObject openReply;
        worker_.start(openReq, connectMs, &version_, &openReply);
        if (openReply.value(QStringLiteral("session")).toString().isEmpty()) {
            worker_.stop();
            native::fail("NebulaGraph 未返回会话");
        }
    }

    bool healthy() const override { return worker_.running(); }
    QString serverVersion() override { return version_; }
    QStringList tables() override { return {}; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return run(sql, {}, limits, cancel);
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        CatalogResult out;
        if (cancel && cancel->load()) {
            out.cancelled = true;
            return out;
        }
        const auto add = [&](const QString &kind, const QString &name, const QString &detail, bool expandable) {
            auto node = parent;
            node.kind = kind;
            node.name = name;
            node.detail = detail;
            node.expandable = expandable;
            if (kind == "nebulaSpace") node.database = name;
            if (kind == "nebulaTag" || kind == "nebulaEdge") node.object = name;
            out.nodes << std::move(node);
        };
        if (parent.kind == "nebulaSpace") {
            add("nebulaTags", "标签（Tag）", {}, true);
            add("nebulaEdges", "边类型（Edge）", {}, true);
            return out;
        }
        QString query, kind;
        if (parent.kind == "connection") {
            query = "SHOW SPACES";
            kind = "nebulaSpace";
        } else if (parent.kind == "nebulaTags" || parent.kind == "nebulaEdges") {
            const bool edge = parent.kind == "nebulaEdges";
            query = edge ? "SHOW EDGES" : "SHOW TAGS";
            kind = edge ? "nebulaEdge" : "nebulaTag";
        } else if (parent.kind == "nebulaTag" || parent.kind == "nebulaEdge") {
            if (parent.object.contains('`') || parent.object.contains(QChar(0))) {
                out.error = "NebulaGraph 对象名无效";
                return out;
            }
            query = (parent.kind == "nebulaEdge" ? "DESCRIBE EDGE `" : "DESCRIBE TAG `") + parent.object + '`';
            kind = "column";
        } else {
            return out;
        }
        const auto result = run(query, parent.kind == "connection" ? QString{} : parent.database,
                                {2000, 1024 * 1024, 2048}, cancel);
        out.error = result.error;
        out.cancelled = result.cancelled;
        out.truncated = result.truncated || result.cellTruncated;
        for (const auto &row : result.rows) {
            const auto name = row.value(0).toString();
            if (!name.isEmpty())
                add(kind, name, kind == "column" ? row.value(1).toString() : QString{}, kind != "column");
        }
        return out;
    }
};
} // namespace

bool nebulaWorkerAvailable() { return !workerExecutablePath(DriverPackage::NebulaWorker).isEmpty(); }

std::unique_ptr<Database> connectNebula(const ConnectionProfile &profile) {
    return std::make_unique<NebulaDatabase>(profile);
}
} // namespace quesail
