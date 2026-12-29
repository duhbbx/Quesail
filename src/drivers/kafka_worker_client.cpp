#include "quesail/database.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/kafka_commands.hpp"
#include "collector.hpp"
#include "worker_transport.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace quesail {
namespace {
using native::WorkerProcessSession;
using native::fail;

QString kafkaOpName(KafkaCommand::Operation op) {
    using O = KafkaCommand::Operation;
    switch (op) {
    case O::Status: return QStringLiteral("status");
    case O::Topics: return QStringLiteral("topics");
    case O::Partitions: return QStringLiteral("partitions");
    case O::Groups: return QStringLiteral("groups");
    case O::Lag: return QStringLiteral("lag");
    case O::Preview: return QStringLiteral("preview");
    case O::Subscribe: return QStringLiteral("subscribe");
    case O::Publish: return QStringLiteral("publish");
    case O::CreateTopic: return QStringLiteral("createTopic");
    }
    return {};
}

class KafkaWorkerDatabase final : public Database {
    WorkerProcessSession worker_{DriverPackage::KafkaWorker, QStringLiteral("Apache Kafka")};
    ConnectionProfile profile_;
    int timeoutMs_ = 10000;

public:
    explicit KafkaWorkerDatabase(const ConnectionProfile &profile)
        : profile_(profile),
          timeoutMs_(1000 * qBound(1, profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 10, 120)) {
        auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        if (host.startsWith('[') && host.endsWith(']'))
            host = host.mid(1, host.size() - 2);

        auto readPem = [](const QString &path, const char *errMsg) -> QString {
            if (path.isEmpty())
                return {};
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly) || f.size() > 1024 * 1024)
                fail(QString::fromUtf8(errMsg));
            return QString::fromUtf8(f.readAll());
        };
        const int connectMs = 1000 * qBound(1, profile.advanced.connectTimeout, 60);
        const QJsonObject openReq{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("host"), host},
            {QStringLiteral("port"), profile.transportPort ? profile.transportPort : profile.port},
            {QStringLiteral("user"), profile.user},
            {QStringLiteral("password"), profile.password},
            {QStringLiteral("sasl"), profile.kafkaSasl.isEmpty() ? QStringLiteral("PLAIN") : profile.kafkaSasl},
            {QStringLiteral("tls"), profile.tls},
            {QStringLiteral("verifyPeer"), profile.ssl.verification != SslVerification::Encryption},
            {QStringLiteral("ca"), profile.tls ? readPem(profile.ssl.caFile, "无法读取 Kafka CA 证书") : QString{}},
            {QStringLiteral("cert"), profile.tls ? readPem(profile.ssl.certificateFile, "无法读取 Kafka 客户端证书") : QString{}},
            {QStringLiteral("key"), profile.tls ? readPem(profile.ssl.keyFile, "无法读取 Kafka 客户端私钥") : QString{}},
            {QStringLiteral("connectTimeoutMs"), connectMs},
        };
        worker_.start(openReq, connectMs + 3000, nullptr);
    }

    ~KafkaWorkerDatabase() override { profile_.password.fill(QChar(0)); }
    bool healthy() const override { return worker_.running(); }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return {}; }

    QueryResult execute(const QString &text, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector collector(limits);
        auto &out = collector.result;
        try {
            if (cancel && cancel->load()) {
                out.cancelled = true;
                return out;
            }
            QJsonObject req;
            int waitMs = timeoutMs_ + 3000;
            const auto doc = QJsonDocument::fromJson(text.toUtf8());
            const QString rawOp = doc.isObject() ? doc.object().value(QStringLiteral("operation")).toString() : QString{};
            if (rawOp == QLatin1String("resetOffset")) {
                const auto reset = parseKafkaResetOffsetCommand(profile_, text);
                req = QJsonObject{
                    {QStringLiteral("operation"), QStringLiteral("resetOffset")},
                    {QStringLiteral("readOnly"), profile_.readOnly},
                    {QStringLiteral("group"), reset.group},
                    {QStringLiteral("topic"), reset.topic},
                    {QStringLiteral("mode"), kafkaResetOffsetModeKey(reset.mode)},
                    {QStringLiteral("timestampMs"), reset.timestampMs},
                    {QStringLiteral("offset"), reset.offset},
                    {QStringLiteral("partition"), reset.partition},
                    {QStringLiteral("timeoutMs"), timeoutMs_},
                    {QStringLiteral("maxRows"), limits.maxRows},
                    {QStringLiteral("maxCell"), limits.maxCellBytes},
                    {QStringLiteral("maxBytes"), int(qMin<qint64>(limits.maxBytes, 16 * 1024 * 1024))},
                };
            } else if (rawOp == QLatin1String("replayDlq")) {
                const auto replay = parseKafkaReplayDlqCommand(profile_, text);
                req = QJsonObject{
                    {QStringLiteral("operation"), QStringLiteral("replayDlq")},
                    {QStringLiteral("readOnly"), profile_.readOnly},
                    {QStringLiteral("sourceTopic"), replay.sourceTopic},
                    {QStringLiteral("targetTopic"), replay.targetTopic},
                    {QStringLiteral("maxMessages"), replay.maxMessages},
                    {QStringLiteral("partition"), replay.partition},
                    {QStringLiteral("timeoutMs"), timeoutMs_},
                    {QStringLiteral("maxRows"), limits.maxRows},
                    {QStringLiteral("maxCell"), limits.maxCellBytes},
                    {QStringLiteral("maxBytes"), int(qMin<qint64>(limits.maxBytes, 16 * 1024 * 1024))},
                };
                if (replay.fromOffset.has_value())
                    req.insert(QStringLiteral("fromOffset"), *replay.fromOffset);
            } else {
                const auto cmd = parseKafkaCommand(profile_, text);
                QJsonObject configsObj;
                for (auto it = cmd.configs.constBegin(); it != cmd.configs.constEnd(); ++it)
                    configsObj.insert(it.key(), it.value());
                req = QJsonObject{
                    {QStringLiteral("operation"), kafkaOpName(cmd.operation)},
                    {QStringLiteral("topic"), cmd.topic},
                    {QStringLiteral("group"), cmd.group},
                    {QStringLiteral("partition"), cmd.partition},
                    {QStringLiteral("partitions"), cmd.partitions},
                    {QStringLiteral("replicationFactor"), cmd.replicationFactor},
                    {QStringLiteral("configs"), configsObj},
                    {QStringLiteral("offset"), cmd.offset},
                    {QStringLiteral("seconds"), cmd.seconds},
                    {QStringLiteral("latest"), cmd.latest},
                    {QStringLiteral("timeoutMs"), timeoutMs_},
                    {QStringLiteral("maxRows"), limits.maxRows},
                    {QStringLiteral("maxCell"), limits.maxCellBytes},
                    {QStringLiteral("maxBytes"), int(qMin<qint64>(limits.maxBytes, 16 * 1024 * 1024))},
                };
                if (cmd.key)
                    req.insert(QStringLiteral("keyB64"), QString::fromLatin1(cmd.key->toBase64()));
                if (cmd.value)
                    req.insert(QStringLiteral("valueB64"), QString::fromLatin1(cmd.value->toBase64()));
                if (cmd.operation == KafkaCommand::Operation::Subscribe)
                    waitMs = qMax(timeoutMs_, cmd.seconds * 1000 + 3000);
            }
            const auto reply = worker_.request(req, cancel, waitMs,
                                               worker_.hasCapability(QStringLiteral("soft_cancel")));
            if (reply.value(QStringLiteral("cancelled")).toBool()) {
                out.cancelled = true;
                return out;
            }
            out.error = reply.value(QStringLiteral("error")).toString();
            out.executionUnknown = reply.value(QStringLiteral("executionUnknown")).toBool();
            if (reply.contains(QStringLiteral("affectedRows")))
                out.affectedRows = jsonInteger(reply.value(QStringLiteral("affectedRows")), 0);
            if (!out.error.isEmpty())
                return out;

            const auto cols = reply.value(QStringLiteral("columns")).toArray();
            const auto types = reply.value(QStringLiteral("types")).toArray();
            for (int i = 0; i < cols.size(); ++i) {
                out.columns << cols.at(i).toString();
                if (i < types.size())
                    out.columnTypes << types.at(i).toString();
            }
            for (const auto &entry : reply.value(QStringLiteral("rows")).toArray()) {
                if (cancel && cancel->load()) {
                    out.cancelled = true;
                    break;
                }
                const auto cells = entry.toArray();
                QVector<QVariant> row;
                row.reserve(cells.size());
                for (const auto &cell : cells)
                    row << WorkerProcessSession::decodeCell(cell, QStringLiteral("Kafka"));
                if (!collector.add(std::move(row)))
                    break;
            }
            out.truncated |= reply.value(QStringLiteral("truncated")).toBool();
            out.cellTruncated |= reply.value(QStringLiteral("cellTruncated")).toBool();
        } catch (const std::exception &err) {
            if (!cancel || !cancel->load())
                out.error = QString::fromUtf8(err.what());
        }
        out.cancelled = (cancel && cancel->load()) && !out.affectedRows && !out.executionUnknown;
        return out;
    }
};
} // namespace

std::unique_ptr<Database> connectKafkaWorker(const ConnectionProfile &profile) {
    return std::make_unique<KafkaWorkerDatabase>(profile);
}
} // namespace quesail
