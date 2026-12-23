#include "quesail/database.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/zookeeper_commands.hpp"
#include "collector.hpp"
#include "worker_transport.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace quesail {
namespace {
using native::WorkerProcessSession;

class ZooKeeperWorkerDatabase final : public Database {
    WorkerProcessSession worker_{DriverPackage::ZooKeeperWorker, QStringLiteral("Apache ZooKeeper")};
    ConnectionProfile profile_;

public:
    explicit ZooKeeperWorkerDatabase(const ConnectionProfile &profile) : profile_(profile) {
        auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        if (host.startsWith('[') && host.endsWith(']'))
            host = host.mid(1, host.size() - 2);
        const int connectMs = 1000 * qBound(3, profile.advanced.connectTimeout, 30);
        const QJsonObject openReq{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("host"), host},
            {QStringLiteral("port"), profile.transportPort ? profile.transportPort : profile.port},
            {QStringLiteral("user"), profile.user},
            {QStringLiteral("password"), profile.password},
            {QStringLiteral("rootPath"), profile.database.isEmpty() ? QStringLiteral("/") : profile.database},
            {QStringLiteral("connectTimeoutMs"), connectMs},
        };
        worker_.start(openReq, connectMs + 3000, nullptr);
    }

    ~ZooKeeperWorkerDatabase() override { profile_.password.fill(QChar(0)); }
    bool healthy() const override { return worker_.running(); }
    QString serverVersion() override { return {}; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QStringList tables() override { return {}; }

    QueryResult execute(const QString &text, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector c(limits);
        try {
            const auto cmd = parseZooKeeperCommand(profile_, text);
            if (cancel && cancel->load()) {
                c.result.cancelled = true;
                return c.result;
            }
            const bool watching = cmd.operation == QStringLiteral("watch") ||
                                  cmd.operation == QStringLiteral("watchChildren");
            const int timeoutSec = profile_.advanced.readTimeout > 0 ? profile_.advanced.readTimeout
                                                                     : (watching ? 120 : profile_.advanced.connectTimeout);
            const int timeoutMs = 1000 * qBound(1, timeoutSec, 600);

            QJsonArray aclJson;
            for (const auto &entry : cmd.acl) {
                aclJson.append(QJsonObject{
                    {QStringLiteral("scheme"), entry.scheme},
                    {QStringLiteral("identity"), entry.identity},
                    {QStringLiteral("perms"), entry.permissions},
                });
            }
            QJsonObject req{
                {QStringLiteral("operation"), cmd.operation},
                {QStringLiteral("path"), cmd.path},
                {QStringLiteral("mode"), cmd.mode},
                {QStringLiteral("dataB64"), cmd.nullData ? QString{} : QString::fromLatin1(cmd.data.toBase64())},
                {QStringLiteral("nullData"), cmd.nullData},
                {QStringLiteral("acl"), aclJson},
                {QStringLiteral("version"), cmd.version},
                {QStringLiteral("writes"), cmd.writes},
                {QStringLiteral("timeoutMs"), timeoutMs},
                {QStringLiteral("maxRows"), limits.maxRows},
                {QStringLiteral("maxCell"), limits.maxCellBytes},
                {QStringLiteral("maxBytes"), int(qMin<qint64>(limits.maxBytes, 8 * 1024 * 1024))},
            };
            if (cmd.creationZxid)
                req.insert(QStringLiteral("creationZxid"), QString::number(*cmd.creationZxid));

            const auto reply = worker_.request(req, cancel, timeoutMs + 3000,
                                               worker_.hasCapability(QStringLiteral("soft_cancel")));
            if (reply.value(QStringLiteral("cancelled")).toBool()) {
                c.result.cancelled = true;
                return c.result;
            }
            c.result.executionUnknown = reply.value(QStringLiteral("executionUnknown")).toBool();
            c.result.error = reply.value(QStringLiteral("error")).toString();
            if (!c.result.error.isEmpty())
                return c.result;
            if (reply.contains(QStringLiteral("affectedRows")))
                c.result.affectedRows = jsonInteger(reply.value(QStringLiteral("affectedRows")), 0);
            const auto cols = reply.value(QStringLiteral("columns")).toArray();
            const auto types = reply.value(QStringLiteral("types")).toArray();
            for (int i = 0; i < cols.size(); ++i) {
                c.result.columns << cols.at(i).toString();
                if (i < types.size())
                    c.result.columnTypes << types.at(i).toString();
            }
            for (const auto &entry : reply.value(QStringLiteral("rows")).toArray()) {
                if (cancel && cancel->load()) {
                    c.result.cancelled = true;
                    break;
                }
                const auto cells = entry.toArray();
                QVector<QVariant> row;
                row.reserve(cells.size());
                for (const auto &cell : cells)
                    row << WorkerProcessSession::decodeCell(cell, QStringLiteral("ZooKeeper"));
                if (!c.add(std::move(row)))
                    break;
            }
            c.result.truncated |= reply.value(QStringLiteral("truncated")).toBool();
            c.result.cellTruncated |= reply.value(QStringLiteral("cellTruncated")).toBool();
            if (cmd.operation == QStringLiteral("get") && !c.result.cellTruncated && !c.result.rows.isEmpty())
                c.result.cachedRecordKind = CachedRecordKind::ZooKeeperNode;
        } catch (const std::exception &error) {
            if (!cancel || !cancel->load())
                c.result.error = QString::fromUtf8(error.what());
        }
        c.result.cancelled = (cancel && cancel->load());
        return c.result;
    }
};
} // namespace

std::unique_ptr<Database> connectZooKeeperWorker(const ConnectionProfile &profile) {
    return std::make_unique<ZooKeeperWorkerDatabase>(profile);
}
} // namespace quesail
