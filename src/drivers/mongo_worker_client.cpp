#include "quesail/cluster_endpoints.hpp"
#include "quesail/database.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/json_integer.hpp"
#include "collector.hpp"
#include "worker_transport.hpp"

#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace quesail {
namespace {
using native::WorkerProcessSession;
using native::fail;

class MongoWorkerDatabase final : public Database {
    WorkerProcessSession worker_{DriverPackage::MongoWorker, QStringLiteral("MongoDB")};
    QString current_;
    QString version_;
    bool documentDb_ = false;
    int readTimeoutMs_ = 15000;

public:
    explicit MongoWorkerDatabase(const ConnectionProfile &p)
        : current_(p.database.isEmpty() ? QStringLiteral("admin") : p.database),
          documentDb_(p.driver == DatabaseKind::DocumentDb),
          readTimeoutMs_(1000 * qBound(1, p.advanced.readTimeout ? p.advanced.readTimeout : 15, 120)) {
        const QString uri = buildMongoClusterUriString(p);
        const auto mongoOpts = parseMongoClusterOptions(p.advanced.extraOptions);
        const auto seeds = expandSeedProfiles(p, p.transportPort ? p.transportPort : (p.port > 0 ? p.port : 27017));
        const auto firstSeed = seeds.first();
        QString host = p.transportHost.isEmpty() ? firstSeed.host : p.transportHost;
        if (host.startsWith('[') && host.endsWith(']'))
            host = host.mid(1, host.size() - 2);
        const int port = p.transportPort ? p.transportPort : firstSeed.port;

        QByteArray ca;
        if (p.tls && !p.ssl.caFile.isEmpty()) {
            QFile caFile(p.ssl.caFile);
            if (!caFile.open(QIODevice::ReadOnly) || caFile.size() > 1024 * 1024)
                fail("无法读取 MongoDB CA 证书");
            ca = caFile.readAll();
        }
        const int connectMs = 1000 * qBound(1, p.advanced.connectTimeout, 60);
        const QJsonObject openReq{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("host"), host},
            {QStringLiteral("port"), port},
            {QStringLiteral("uri"), uri},
            {QStringLiteral("replicaSet"), mongoOpts.replicaSet},
            {QStringLiteral("readPreference"), mongoOpts.readPreference},
            {QStringLiteral("user"), p.user},
            {QStringLiteral("password"), p.password},
            {QStringLiteral("authSource"), p.mongoAuthDatabase.isEmpty() ? QStringLiteral("admin") : p.mongoAuthDatabase},
            {QStringLiteral("database"), current_},
            {QStringLiteral("tls"), p.tls},
            {QStringLiteral("ca"), QString::fromUtf8(ca)},
            {QStringLiteral("verifyPeer"), p.ssl.verification != SslVerification::Encryption},
            {QStringLiteral("documentDb"), documentDb_},
            {QStringLiteral("connectTimeoutMs"), connectMs},
            {QStringLiteral("socketTimeoutMs"), readTimeoutMs_},
        };
        worker_.start(openReq, connectMs + 3000, &version_);
    }

    bool healthy() const override { return worker_.running(); }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version_.isEmpty() ? QStringLiteral("MongoDB") : version_; }

    QueryResult execute(const QString &source, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector output(limits);
        auto &result = output.result;
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const auto parsed = parseDocumentCommand(source);
        if (!parsed.error.isEmpty()) {
            result.error = parsed.error;
            return result;
        }
        if (parsed.name.isEmpty())
            return result;
        if (documentDb_ && !supportsDocumentDbCommand(parsed.name)) {
            result.error = QStringLiteral("此命令暂未接入 Amazon DocumentDB 兼容层。");
            return result;
        }
        if (parsed.options.contains(QStringLiteral("$db")) || parsed.options.contains(QStringLiteral("lsid"))) {
            result.error = QStringLiteral("请用查询页的数据库选择器和连接会话执行命令");
            return result;
        }
        const bool admin = parsed.name == QStringLiteral("listDatabases") ||
                           (documentDb_ && isMongoAccountCommand(parsed.name));
        const QString database = admin ? QStringLiteral("admin") : current_;
        try {
            const QJsonObject req{
                {QStringLiteral("operation"), QStringLiteral("command")},
                {QStringLiteral("database"), database},
                {QStringLiteral("command"), source},
                {QStringLiteral("name"), parsed.name},
                {QStringLiteral("maxRows"), limits.maxRows},
                {QStringLiteral("maxCell"), limits.maxCellBytes},
                {QStringLiteral("maxBytes"), int(qMin<qint64>(limits.maxBytes, 16 * 1024 * 1024))},
            };
            const auto reply = worker_.request(req, cancel, readTimeoutMs_ + 3000,
                                               worker_.hasCapability(QStringLiteral("soft_cancel")));
            if (reply.value(QStringLiteral("cancelled")).toBool()) {
                result.cancelled = true;
                return result;
            }
            result.error = reply.value(QStringLiteral("error")).toString();
            if (!result.error.isEmpty())
                return result;
            result.columns = QStringList{QStringLiteral("文档")};
            result.columnTypes = QStringList{QStringLiteral("Extended JSON")};
            if (reply.contains(QStringLiteral("affectedRows")))
                result.affectedRows = jsonInteger(reply.value(QStringLiteral("affectedRows")), 0);
            for (const auto &rowVal : reply.value(QStringLiteral("rows")).toArray()) {
                if (cancel && cancel->load()) {
                    result.cancelled = true;
                    break;
                }
                const auto cells = rowVal.toArray();
                if (!cells.isEmpty() && !output.add({cells.first().toString()}))
                    break;
            }
            result.truncated |= reply.value(QStringLiteral("truncated")).toBool();
            result.cellTruncated |= reply.value(QStringLiteral("cellTruncated")).toBool();
        } catch (const std::exception &err) {
            if (cancel && cancel->load())
                result.cancelled = true;
            else
                result.error = QString::fromUtf8(err.what());
        }
        result.cancelled |= (cancel && cancel->load());
        return result;
    }
};
} // namespace

std::unique_ptr<Database> connectMongoWorker(const ConnectionProfile &p) {
    return std::make_unique<MongoWorkerDatabase>(p);
}
} // namespace quesail
