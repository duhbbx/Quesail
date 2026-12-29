#include "quesail/mq_workbench.hpp"
#include "quesail/i18n.hpp"
#include "quesail/kafka_commands.hpp"
#include "quesail/nats_commands.hpp"
#include "quesail/rabbitmq_commands.hpp"
#include "quesail/rocketmq_commands.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>
#include <limits>

namespace quesail {
namespace {

constexpr int kMaxKafkaTopicsBytes = 1024 * 1024;
constexpr int kMaxRocketMqPayloadBytes = 64 * 1024;
constexpr int kMaxNatsPayloadBytes = 1024 * 1024;

QString compactJson(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

MqValidatedCommand makeValid(const QJsonObject &cmd, bool writes = false, bool ephemeralReadOnly = false) {
    MqValidatedCommand out;
    out.valid = true;
    out.writes = writes;
    out.ephemeralReadOnly = ephemeralReadOnly;
    out.command = cmd;
    out.commandText = compactJson(cmd);
    return out;
}

MqValidatedCommand makeError(const QString &msg) {
    MqValidatedCommand out;
    out.valid = false;
    out.error = msg;
    return out;
}

bool isValidKafkaTopicName(const QString &topic) {
    static const QRegularExpression valid(QStringLiteral(R"(\A[a-zA-Z0-9_.-]{1,249}\z)"));
    return !topic.isEmpty() && topic != QLatin1String(".") && topic != QLatin1String("..") &&
           valid.match(topic).hasMatch();
}

bool isValidRocketMqResourceName(const QString &name) {
    static const QRegularExpression valid(QStringLiteral(R"(\A[A-Za-z0-9_+|-]{1,127}\z)"));
    return valid.match(name).hasMatch();
}

bool isValidNatsStreamName(const QString &stream) {
    static const QRegularExpression valid(QStringLiteral(R"(\A[A-Za-z0-9_-]{1,128}\z)"));
    return valid.match(stream).hasMatch();
}

bool isValidNatsSubject(const QString &subject) {
    static const QRegularExpression valid(QStringLiteral(R"(\A[^\s\p{Cc}.*>]+(?:\.[^\s\p{Cc}.*>]+)*\z)"));
    return !subject.isEmpty() && subject.toUtf8().size() <= 1024 && valid.match(subject).hasMatch();
}

bool parseOptionalHeadersObject(const QString &raw, QJsonObject &outObj, QString *error) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        outObj = QJsonObject{};
        return true;
    }
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = quesail::trText(QStringLiteral("Headers 必须是有效的 JSON 对象：%1"))
                         .arg(parseError.errorString());
        }
        return false;
    }
    outObj = doc.object();
    return true;
}

QByteArray encodeRabbitPathPart(const QString &value) {
    return QUrl::toPercentEncoding(value);
}

bool isValidRabbitResourceName(const QString &name) {
    return !name.isEmpty() && name != QLatin1String(".") && name != QLatin1String("..") &&
           !name.contains(QChar(0)) && name.toUtf8().size() <= 1024;
}

QString variantText(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QString();
    if (v.userType() == QMetaType::QByteArray)
        return QString::fromUtf8(v.toByteArray());
    return v.toString();
}

qint64 variantInt64(const QVariant &v, qint64 fallback = 0) {
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 parsed = v.toLongLong(&ok);
    return ok ? parsed : fallback;
}

QString formatTimestampMs(qint64 tsMs) {
    if (tsMs <= 0)
        return QString();
    return QDateTime::fromMSecsSinceEpoch(tsMs).toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}

QJsonObject parseHeadersObjectLenient(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return QJsonObject{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8());
    if (doc.isObject())
        return doc.object();
    // NATS headers may use "NATS/1.0\r\nKey: Val\r\n" text lines.
    if (trimmed.startsWith(QLatin1String("NATS/"))) {
        QJsonObject obj;
        const QStringList lines = trimmed.split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts);
        for (int i = 1; i < lines.size(); ++i) {
            const int sep = lines.at(i).indexOf(QLatin1Char(':'));
            if (sep > 0)
                obj.insert(lines.at(i).left(sep).trimmed(), lines.at(i).mid(sep + 1).trimmed());
        }
        return obj;
    }
    return QJsonObject{};
}

} // namespace

bool supportsMqWorkbench(DatabaseKind kind) {
    return kind == DatabaseKind::Kafka ||
           kind == DatabaseKind::RabbitMq ||
           kind == DatabaseKind::RocketMq ||
           kind == DatabaseKind::Nats;
}

QString mqProtocolDisplayName(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Kafka:
        return QStringLiteral("Kafka");
    case DatabaseKind::RabbitMq:
        return QStringLiteral("RabbitMQ");
    case DatabaseKind::RocketMq:
        return QStringLiteral("RocketMQ");
    case DatabaseKind::Nats:
        return QStringLiteral("NATS JetStream");
    default:
        return QString();
    }
}

QString rabbitMqAckModeKey(RabbitMqAckMode mode) {
    switch (mode) {
    case RabbitMqAckMode::AckRequeueTrue:
        return QStringLiteral("ack_requeue_true");
    case RabbitMqAckMode::AckRequeueFalse:
        return QStringLiteral("ack_requeue_false");
    case RabbitMqAckMode::RejectRequeueTrue:
        return QStringLiteral("reject_requeue_true");
    }
    return QStringLiteral("ack_requeue_true");
}

RabbitMqAckMode parseRabbitMqAckMode(const QString &key, RabbitMqAckMode fallback) {
    const QString normalized = key.trimmed().toLower();
    if (normalized == QLatin1String("ack_requeue_true"))
        return RabbitMqAckMode::AckRequeueTrue;
    if (normalized == QLatin1String("ack_requeue_false"))
        return RabbitMqAckMode::AckRequeueFalse;
    if (normalized == QLatin1String("reject_requeue_true"))
        return RabbitMqAckMode::RejectRequeueTrue;
    return fallback;
}

// ---------------------------------------------------------------------------
// Kafka command builders
// ---------------------------------------------------------------------------

MqValidatedCommand buildKafkaStatusCommand() {
    return makeValid(QJsonObject{{QStringLiteral("operation"), QStringLiteral("status")}}, false, true);
}

MqValidatedCommand buildKafkaTopicsCommand() {
    return makeValid(QJsonObject{{QStringLiteral("operation"), QStringLiteral("topics")}}, false, true);
}

MqValidatedCommand buildKafkaPartitionsCommand(const QString &topic) {
    const QString clean = topic.trimmed();
    if (!isValidKafkaTopicName(clean))
        return makeError(quesail::trText(QStringLiteral("Kafka Topic 名称无效。")));
    return makeValid(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("partitions")},
        {QStringLiteral("topic"), clean}
    }, false, true);
}

MqValidatedCommand buildKafkaGroupsCommand() {
    return makeValid(QJsonObject{{QStringLiteral("operation"), QStringLiteral("groups")}}, false, true);
}

MqValidatedCommand buildKafkaLagCommand(const QString &group) {
    const QString clean = group.trimmed();
    if (clean.isEmpty() || clean.contains(QChar(0)) || clean.toUtf8().size() > 512)
        return makeError(quesail::trText(QStringLiteral("请指定有效的消费组名。")));
    return makeValid(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("lag")},
        {QStringLiteral("group"), clean}
    }, false, true);
}

MqValidatedCommand buildKafkaPreviewCommand(const MqKafkaPreviewSpec &spec) {
    const QString topic = spec.topic.trimmed();
    if (!isValidKafkaTopicName(topic))
        return makeError(quesail::trText(QStringLiteral("Kafka Topic 名称无效。")));
    if (spec.partition < 0)
        return makeError(quesail::trText(QStringLiteral("Kafka 分区号不能为负数。")));

    QString timeErr;
    if (!validateKafkaTimeWindow(KafkaTimeWindow{spec.startUtcMs, spec.endUtcMs}, &timeErr))
        return makeError(timeErr);

    // Safe read-only preview: never passes a consumer group or commits offsets.
    if (spec.mode == MqKafkaPreviewMode::Latest || spec.mode == MqKafkaPreviewMode::Timestamp) {
        const int secs = qBound(1, spec.seconds, 60);
        const QString from = (spec.mode == MqKafkaPreviewMode::Latest)
            ? QStringLiteral("latest")
            : QStringLiteral("earliest");
        QJsonObject cmd{
            {QStringLiteral("operation"), QStringLiteral("subscribe")},
            {QStringLiteral("topic"), topic},
            {QStringLiteral("from"), from},
            {QStringLiteral("seconds"), secs}
        };
        auto res = makeValid(cmd, false, true);
        res.warning = quesail::trText(QStringLiteral("独立只读预览会话（不加入或提交业务消费组位点）"));
        return res;
    }

    QString offsetStr = QStringLiteral("earliest");
    if (spec.mode == MqKafkaPreviewMode::Offset) {
        if (spec.offset < 0)
            return makeError(quesail::trText(QStringLiteral("offset 必须是非负整数。")));
        offsetStr = QString::number(spec.offset);
    }

    QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("preview")},
        {QStringLiteral("topic"), topic},
        {QStringLiteral("partition"), spec.partition},
        {QStringLiteral("offset"), offsetStr}
    };
    if (!spec.key.isEmpty())
        cmd.insert(QStringLiteral("key"), spec.key);

    auto res = makeValid(cmd, false, true);
    res.warning = quesail::trText(QStringLiteral("独立只读预览会话（手动分区分配，不提交业务消费组位点）"));
    return res;
}

MqValidatedCommand buildKafkaPublishCommand(bool readOnly, const MqKafkaPublishSpec &spec) {
    if (readOnly)
        return makeError(quesail::trText(QStringLiteral("此 Kafka 连接处于只读模式，禁止生产消息。")));

    const QString topic = spec.topic.trimmed();
    if (!isValidKafkaTopicName(topic))
        return makeError(quesail::trText(QStringLiteral("Kafka Topic 名称无效。")));

    if (spec.partition < -1)
        return makeError(quesail::trText(QStringLiteral("Kafka 分区号无效。")));

    QJsonObject headersObj;
    QString headerErr;
    if (!parseOptionalHeadersObject(spec.headersJson, headersObj, &headerErr))
        return makeError(headerErr);

    const QByteArray keyBytes = spec.key.toUtf8();
    const QByteArray valueBytes = spec.payload.toUtf8();
    if (valueBytes.isEmpty())
        return makeError(quesail::trText(QStringLiteral("请输入要发送的消息内容。")));
    if (keyBytes.size() + valueBytes.size() > kMaxKafkaTopicsBytes)
        return makeError(quesail::trText(QStringLiteral("Kafka 消息的键和值合计不能超过 1 MiB。")));

    QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("publish")},
        {QStringLiteral("topic"), topic},
        {QStringLiteral("confirm"), topic},
        {QStringLiteral("value"), spec.payload}
    };
    if (spec.partition >= 0)
        cmd.insert(QStringLiteral("partition"), spec.partition);
    if (!spec.key.isEmpty())
        cmd.insert(QStringLiteral("key"), spec.key);

    auto res = makeValid(cmd, true, false);
    if (!headersObj.isEmpty())
        res.warning = quesail::trText(QStringLiteral("当前 Kafka 发布接口仅发送 Key 与 Value，自定义 Headers 已校验但未附加到线协议。"));
    return res;
}

MqValidatedCommand buildKafkaCreateTopicCommand(bool readOnly, const MqKafkaCreateTopicSpec &spec) {
    if (readOnly)
        return makeError(quesail::trText(QStringLiteral("此 Kafka 连接处于只读模式，禁止创建 Topic。")));

    const QString topic = spec.topic.trimmed();
    if (!isValidKafkaTopicName(topic))
        return makeError(quesail::trText(QStringLiteral("Kafka Topic 名称无效。")));

    if (spec.partitions < 1 || spec.partitions > 10000)
        return makeError(quesail::trText(QStringLiteral("partitions 必须是 1..10000 之间的整数。")));

    if (spec.replicationFactor == 0 || spec.replicationFactor < -1 || spec.replicationFactor > 100)
        return makeError(quesail::trText(QStringLiteral("replication_factor 不能为 0（请使用 -1 或 1..100）。")));

    QString cfgErr;
    const QMap<QString, QString> cfgMap = parseAndValidateKafkaTopicConfigs(spec.configsText, &cfgErr);
    if (!cfgErr.isEmpty())
        return makeError(cfgErr);
    if (cfgMap.size() > 64)
        return makeError(quesail::trText(QStringLiteral("configs 参数数量不能超过 64 项。")));

    QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("create_topic")},
        {QStringLiteral("topic"), topic},
        {QStringLiteral("confirm"), topic},
        {QStringLiteral("partitions"), spec.partitions},
        {QStringLiteral("replication_factor"), spec.replicationFactor}
    };
    if (!cfgMap.isEmpty()) {
        QJsonObject cfgObj;
        for (auto it = cfgMap.constBegin(); it != cfgMap.constEnd(); ++it)
            cfgObj.insert(it.key(), it.value());
        cmd.insert(QStringLiteral("configs"), cfgObj);
    }
    return makeValid(cmd, true, false);
}

MqValidatedCommand buildKafkaResetOffsetCommand(bool readOnly, const MqKafkaResetOffsetSpec &spec) {
    if (readOnly)
        return makeError(quesail::trText(QStringLiteral("此 Kafka 连接处于只读模式，禁止重置消费组位点。")));

    const QString group = spec.group.trimmed();
    if (group.isEmpty() || group.contains(QChar(0)) || group.toUtf8().size() > 512)
        return makeError(quesail::trText(QStringLiteral("请指定有效的消费组名。")));

    const QString topic = spec.topic.trimmed();
    if (!isValidKafkaTopicName(topic))
        return makeError(quesail::trText(QStringLiteral("Kafka Topic 名称无效。")));

    if (spec.partition < -1)
        return makeError(quesail::trText(QStringLiteral("partition 必须为 -1（全部分区）或非负整数。")));

    QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("resetOffset")},
        {QStringLiteral("group"), group},
        {QStringLiteral("topic"), topic},
        {QStringLiteral("mode"), kafkaResetOffsetModeKey(spec.mode)},
        {QStringLiteral("partition"), spec.partition},
        {QStringLiteral("confirm"), group}
    };
    if (spec.mode == KafkaResetOffsetMode::Timestamp) {
        if (spec.timestampMs < 0)
            return makeError(quesail::trText(QStringLiteral("timestampMs 必须为非负毫秒时间戳。")));
        cmd.insert(QStringLiteral("timestampMs"), spec.timestampMs);
    } else if (spec.mode == KafkaResetOffsetMode::Offset) {
        if (spec.offset < 0)
            return makeError(quesail::trText(QStringLiteral("offset 必须为非负整数。")));
        cmd.insert(QStringLiteral("offset"), spec.offset);
    }

    auto out = makeValid(cmd, true, false);
    out.warning = quesail::trText(QStringLiteral("危险操作：将直接改写消费组 %1 在 %2 上的已提交位点。")).arg(group, topic);
    return out;
}

MqValidatedCommand buildKafkaReplayDlqCommand(bool readOnly, const MqKafkaReplayDlqSpec &spec) {
    if (readOnly)
        return makeError(quesail::trText(QStringLiteral("此 Kafka 连接处于只读模式，禁止执行死信重放。")));

    const QString src = spec.sourceTopic.trimmed();
    const QString dst = spec.targetTopic.trimmed();
    if (!isValidKafkaTopicName(src))
        return makeError(quesail::trText(QStringLiteral("源死信 Topic 名称无效。")));
    if (!isValidKafkaTopicName(dst))
        return makeError(quesail::trText(QStringLiteral("目标 Topic 名称无效。")));
    if (src == dst)
        return makeError(quesail::trText(QStringLiteral("源死信 Topic 与目标 Topic 不能相同。")));
    if (spec.maxMessages < 1 || spec.maxMessages > kMaxKafkaDlqReplayMessages)
        return makeError(quesail::trText(QStringLiteral("maxMessages 必须在 1..%1 之间。")).arg(kMaxKafkaDlqReplayMessages));
    if (spec.partition < -1)
        return makeError(quesail::trText(QStringLiteral("partition 必须为 -1（全部分区）或非负整数。")));
    if (spec.fromOffset && *spec.fromOffset < 0)
        return makeError(quesail::trText(QStringLiteral("fromOffset 不能为负数。")));

    QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("replayDlq")},
        {QStringLiteral("sourceTopic"), src},
        {QStringLiteral("targetTopic"), dst},
        {QStringLiteral("maxMessages"), spec.maxMessages},
        {QStringLiteral("partition"), spec.partition},
        {QStringLiteral("confirm"), dst}
    };
    if (spec.fromOffset)
        cmd.insert(QStringLiteral("fromOffset"), *spec.fromOffset);

    auto out = makeValid(cmd, true, false);
    out.warning = quesail::trText(QStringLiteral("将从 %1 最多读取 %2 条消息并重放至 %3（不改写业务消费组位点）。"))
                      .arg(src)
                      .arg(spec.maxMessages)
                      .arg(dst);
    return out;
}

// ---------------------------------------------------------------------------
// RabbitMQ command builders
// ---------------------------------------------------------------------------

MqValidatedCommand buildRabbitMqOverviewCommand() {
    auto out = makeValid(QJsonObject{{QStringLiteral("resource"), QStringLiteral("overview")}}, false, true);
    out.httpMethod = QStringLiteral("GET");
    out.httpPath = QByteArrayLiteral("/api/overview");
    return out;
}

MqValidatedCommand buildRabbitMqVhostsCommand() {
    auto out = makeValid(QJsonObject{{QStringLiteral("resource"), QStringLiteral("vhosts")}}, false, true);
    out.httpMethod = QStringLiteral("GET");
    out.httpPath = QByteArrayLiteral("/api/vhosts");
    return out;
}

MqValidatedCommand buildRabbitMqExchangesCommand(const QString &vhost) {
    const QString scope = vhost.isEmpty() ? QStringLiteral("/") : vhost;
    if (!isValidRabbitResourceName(scope))
        return makeError(quesail::trText(QStringLiteral("RabbitMQ Virtual Host 名称无效。")));
    auto out = makeValid(QJsonObject{
        {QStringLiteral("resource"), QStringLiteral("exchanges")},
        {QStringLiteral("vhost"), scope}
    }, false, true);
    out.httpMethod = QStringLiteral("GET");
    out.httpPath = QByteArray("/api/exchanges/") + encodeRabbitPathPart(scope);
    return out;
}

MqValidatedCommand buildRabbitMqQueuesCommand(const QString &vhost) {
    const QString scope = vhost.isEmpty() ? QStringLiteral("/") : vhost;
    if (!isValidRabbitResourceName(scope))
        return makeError(quesail::trText(QStringLiteral("RabbitMQ Virtual Host 名称无效。")));
    auto out = makeValid(QJsonObject{
        {QStringLiteral("resource"), QStringLiteral("queues")},
        {QStringLiteral("vhost"), scope}
    }, false, true);
    out.httpMethod = QStringLiteral("GET");
    out.httpPath = QByteArray("/api/queues/") + encodeRabbitPathPart(scope);
    return out;
}

MqValidatedCommand buildRabbitMqBindingsCommand(const QString &vhost) {
    const QString scope = vhost.isEmpty() ? QStringLiteral("/") : vhost;
    if (!isValidRabbitResourceName(scope))
        return makeError(quesail::trText(QStringLiteral("RabbitMQ Virtual Host 名称无效。")));
    auto out = makeValid(QJsonObject{
        {QStringLiteral("resource"), QStringLiteral("bindings")},
        {QStringLiteral("vhost"), scope}
    }, false, true);
    out.httpMethod = QStringLiteral("GET");
    out.httpPath = QByteArray("/api/bindings/") + encodeRabbitPathPart(scope);
    return out;
}

MqValidatedCommand buildRabbitMqConsumersCommand(const QString &vhost) {
    const QString scope = vhost.isEmpty() ? QStringLiteral("/") : vhost;
    if (!isValidRabbitResourceName(scope))
        return makeError(quesail::trText(QStringLiteral("RabbitMQ Virtual Host 名称无效。")));
    auto out = makeValid(QJsonObject{
        {QStringLiteral("resource"), QStringLiteral("consumers")},
        {QStringLiteral("vhost"), scope}
    }, false, true);
    out.httpMethod = QStringLiteral("GET");
    out.httpPath = QByteArray("/api/consumers/") + encodeRabbitPathPart(scope);
    return out;
}

MqValidatedCommand buildRabbitMqPreviewCommand(bool readOnly, const MqRabbitMqPreviewSpec &spec) {
    const QString vhost = spec.vhost.isEmpty() ? QStringLiteral("/") : spec.vhost;
    const QString queue = spec.queue.trimmed();
    if (!isValidRabbitResourceName(vhost) || !isValidRabbitResourceName(queue))
        return makeError(quesail::trText(QStringLiteral("RabbitMQ Virtual Host 或队列名称无效。")));

    if (readOnly && spec.ackMode == RabbitMqAckMode::AckRequeueFalse)
        return makeError(quesail::trText(QStringLiteral("只读连接禁止使用 ack_requeue_false 确认并出队消息。")));

    if (spec.count < 1 || spec.count > kMaxMqMessages)
        return makeError(quesail::trText(QStringLiteral("RabbitMQ 拉取数量须在 1..%1 之间。")).arg(kMaxMqMessages));

    const int driverCount = qBound(1, spec.count, 25);
    const int truncateLimit = qBound(1024, spec.truncateBytes, 128 * 1024);
    const QString ackModeText = rabbitMqAckModeKey(spec.ackMode);

    QJsonObject cmd{
        {QStringLiteral("resource"), QStringLiteral("messages")},
        {QStringLiteral("vhost"), vhost},
        {QStringLiteral("name"), queue},
        {QStringLiteral("confirm"), queue},
        {QStringLiteral("count"), driverCount}
    };
    const QString key = spec.routingKey.trimmed();
    if (!key.isEmpty()) {
        if (key.toUtf8().size() > 255 || key.contains(QChar(0)))
            return makeError(quesail::trText(QStringLiteral("RabbitMQ 路由键格式无效。")));
        cmd.insert(QStringLiteral("key"), key);
    }

    const bool destructive = (spec.ackMode == RabbitMqAckMode::AckRequeueFalse);
    auto out = makeValid(cmd, destructive, !destructive);
    out.httpMethod = QStringLiteral("POST");
    out.httpPath = QByteArray("/api/queues/") + encodeRabbitPathPart(vhost) +
                   QByteArray("/") + encodeRabbitPathPart(queue) + QByteArray("/get");
    out.httpBody = QJsonObject{
        {QStringLiteral("count"), driverCount},
        {QStringLiteral("ackmode"), ackModeText},
        {QStringLiteral("encoding"), QStringLiteral("base64")},
        {QStringLiteral("truncate"), truncateLimit}
    };
    if (destructive)
        out.warning = quesail::trText(QStringLiteral("注意：ack_requeue_false 将在读取后确认并移除队列中的消息。"));
    return out;
}

MqValidatedCommand buildRabbitMqPublishCommand(bool readOnly, const MqRabbitMqPublishSpec &spec) {
    if (readOnly)
        return makeError(quesail::trText(QStringLiteral("此 RabbitMQ 连接处于只读模式，禁止发布消息。")));

    const QString vhost = spec.vhost.isEmpty() ? QStringLiteral("/") : spec.vhost;
    const QString exchange = spec.exchange.trimmed().isEmpty()
        ? QStringLiteral("amq.default")
        : spec.exchange.trimmed();
    if (!isValidRabbitResourceName(vhost) || !isValidRabbitResourceName(exchange))
        return makeError(quesail::trText(QStringLiteral("RabbitMQ Virtual Host 或交换机名称无效。")));

    if (spec.routingKey.toUtf8().size() > 255 || spec.routingKey.contains(QChar(0)))
        return makeError(quesail::trText(QStringLiteral("RabbitMQ 路由键格式无效。")));

    QJsonObject headersObj;
    QString headerErr;
    if (!parseOptionalHeadersObject(spec.headersJson, headersObj, &headerErr))
        return makeError(headerErr);

    const QByteArray payloadBytes = spec.payload.toUtf8();
    if (payloadBytes.isEmpty())
        return makeError(quesail::trText(QStringLiteral("请输入要发布的 RabbitMQ 消息体。")));
    if (payloadBytes.size() > kMaxNatsPayloadBytes)
        return makeError(quesail::trText(QStringLiteral("RabbitMQ 消息不能超过 1 MiB。")));

    QJsonObject cmd{
        {QStringLiteral("resource"), QStringLiteral("publish")},
        {QStringLiteral("vhost"), vhost},
        {QStringLiteral("name"), exchange},
        {QStringLiteral("confirm"), exchange},
        {QStringLiteral("key"), spec.routingKey},
        {QStringLiteral("payload"), spec.payload},
        {QStringLiteral("persistent"), spec.persistent}
    };

    RabbitMqAmqpProperties props;
    props.contentType = spec.contentType.trimmed();
    props.deliveryMode = spec.persistent ? 2 : 1;
    props.headers = headersObj;

    auto out = makeValid(cmd, true, false);
    out.httpMethod = QStringLiteral("POST");
    out.httpPath = QByteArray("/api/exchanges/") + encodeRabbitPathPart(vhost) +
                   QByteArray("/") + encodeRabbitPathPart(exchange) + QByteArray("/publish");
    out.httpBody = QJsonObject{
        {QStringLiteral("routing_key"), spec.routingKey},
        {QStringLiteral("payload"), QString::fromLatin1(payloadBytes.toBase64())},
        {QStringLiteral("payload_encoding"), QStringLiteral("base64")},
        {QStringLiteral("properties"), serializeRabbitMqAmqpProperties(props)}
    };
    return out;
}

// ---------------------------------------------------------------------------
// RocketMQ command builders
// ---------------------------------------------------------------------------

MqValidatedCommand buildRocketMqStatusCommand() {
    return makeValid(QJsonObject{{QStringLiteral("op"), QStringLiteral("status")}}, false, true);
}

MqValidatedCommand buildRocketMqTopicsCommand() {
    return makeValid(QJsonObject{{QStringLiteral("op"), QStringLiteral("topics")}}, false, true);
}

MqValidatedCommand buildRocketMqTopicQueuesCommand(const QString &topic) {
    const QString clean = topic.trimmed();
    if (!isValidRocketMqResourceName(clean))
        return makeError(quesail::trText(QStringLiteral("RocketMQ Topic 名称无效。")));
    return makeValid(QJsonObject{
        {QStringLiteral("op"), QStringLiteral("queues")},
        {QStringLiteral("topic"), clean}
    }, false, true);
}

MqValidatedCommand buildRocketMqGroupsCommand() {
    return makeValid(QJsonObject{{QStringLiteral("op"), QStringLiteral("groups")}}, false, true);
}

MqValidatedCommand buildRocketMqOffsetsCommand(const QString &topic, const QString &group) {
    const QString cleanTopic = topic.trimmed();
    const QString cleanGroup = group.trimmed();
    if (cleanTopic.isEmpty() && cleanGroup.isEmpty())
        return makeError(quesail::trText(QStringLiteral("请至少指定 RocketMQ Topic 或消费组名称。")));
    if (!cleanTopic.isEmpty() && !isValidRocketMqResourceName(cleanTopic))
        return makeError(quesail::trText(QStringLiteral("RocketMQ Topic 名称无效。")));
    if (!cleanGroup.isEmpty() && !isValidRocketMqResourceName(cleanGroup))
        return makeError(quesail::trText(QStringLiteral("RocketMQ 消费组名称无效。")));

    QJsonObject cmd{{QStringLiteral("op"), QStringLiteral("offsets")}};
    if (!cleanTopic.isEmpty())
        cmd.insert(QStringLiteral("topic"), cleanTopic);
    if (!cleanGroup.isEmpty())
        cmd.insert(QStringLiteral("group"), cleanGroup);
    return makeValid(cmd, false, true);
}

MqValidatedCommand buildRocketMqPreviewCommand(const MqRocketMqPreviewSpec &spec) {
    const QString topic = spec.topic.trimmed();
    if (!isValidRocketMqResourceName(topic))
        return makeError(quesail::trText(QStringLiteral("RocketMQ Topic 名称无效。")));

    if (spec.mode == RocketMqMessageQueryMode::ByKey) {
        const QString key = spec.key.trimmed();
        if (key.isEmpty() || key.size() > 255 || key.contains(QRegularExpression(QStringLiteral("[\\s\\p{Cc}]"))))
            return makeError(quesail::trText(QStringLiteral("按 Key 查询需要填写单个无空白字符的 RocketMQ 消息 Key。")));
        return makeValid(QJsonObject{
            {QStringLiteral("op"), QStringLiteral("messages")},
            {QStringLiteral("topic"), topic},
            {QStringLiteral("key"), key}
        }, false, true);
    }

    const QString broker = spec.broker.trimmed();
    if (broker.isEmpty() || broker.toUtf8().size() > 255)
        return makeError(quesail::trText(QStringLiteral("请填写有效的 RocketMQ Broker 名称。")));
    if (spec.queue < 0)
        return makeError(quesail::trText(QStringLiteral("RocketMQ 队列编号不能为负数。")));

    const QString offsetText = spec.offsetOrEarliest.trimmed().isEmpty()
        ? QStringLiteral("earliest")
        : spec.offsetOrEarliest.trimmed();
    if (offsetText != QLatin1String("earliest") && offsetText != QLatin1String("latest")) {
        bool ok = false;
        const qint64 num = offsetText.toLongLong(&ok);
        if (!ok || num < 0 || QString::number(num) != offsetText)
            return makeError(quesail::trText(QStringLiteral("offset 必须为 earliest、latest 或非负整数。")));
    }

    if (spec.mode == RocketMqMessageQueryMode::ByMsgId) {
        static const QRegularExpression msgIdRe(QStringLiteral(R"(\A[A-Za-z0-9]{8,128}\z)"));
        const QString id = spec.msgId.trimmed();
        if (!msgIdRe.match(id).hasMatch())
            return makeError(quesail::trText(QStringLiteral("请输入有效的 RocketMQ MsgId（十六进制或字母数字标识）。")));
    }

    const int count = qBound(1, spec.count, 128);
    QJsonObject cmd{
        {QStringLiteral("op"), QStringLiteral("preview")},
        {QStringLiteral("topic"), topic},
        {QStringLiteral("broker"), broker},
        {QStringLiteral("queue"), spec.queue},
        {QStringLiteral("offset"), offsetText},
        {QStringLiteral("count"), count}
    };
    const QString key = spec.key.trimmed();
    if (!key.isEmpty()) {
        if (key.contains(QRegularExpression(QStringLiteral("\\s"))))
            return makeError(quesail::trText(QStringLiteral("RocketMQ Key 不能包含空白字符。")));
        cmd.insert(QStringLiteral("key"), key);
    }
    return makeValid(cmd, false, true);
}

MqValidatedCommand buildRocketMqPublishCommand(bool readOnly, const MqRocketMqPublishSpec &spec) {
    if (readOnly)
        return makeError(quesail::trText(QStringLiteral("此 RocketMQ 连接处于只读模式，禁止发送消息。")));

    const QString topic = spec.topic.trimmed();
    const QString broker = spec.broker.trimmed();
    if (!isValidRocketMqResourceName(topic) || broker.isEmpty() || broker.toUtf8().size() > 255)
        return makeError(quesail::trText(QStringLiteral("请填写有效的 RocketMQ Topic 和 Broker 名称。")));

    if (topic == QLatin1String("TBW102") || topic.startsWith(QLatin1String("RMQ_SYS_"), Qt::CaseInsensitive))
        return makeError(quesail::trText(QStringLiteral("请选择普通业务 Topic（禁止向系统内置 Topic 发送）。")));

    if (spec.queue < 0)
        return makeError(quesail::trText(QStringLiteral("RocketMQ 队列编号不能为负数。")));

    if (spec.tag.contains(QLatin1Char('|')) || spec.tag.toUtf8().size() > 255)
        return makeError(quesail::trText(QStringLiteral("RocketMQ Tag 仅支持单个标签名称。")));

    if (spec.key.contains(QRegularExpression(QStringLiteral("\\s"))) || spec.key.toUtf8().size() > 255)
        return makeError(quesail::trText(QStringLiteral("RocketMQ Key 不能包含空白字符。")));

    const QByteArray bodyBytes = spec.payload.toUtf8();
    if (bodyBytes.isEmpty() || bodyBytes.size() > kMaxRocketMqPayloadBytes)
        return makeError(quesail::trText(QStringLiteral("RocketMQ 消息需包含 1..65536 字节。")));

    QJsonObject cmd{
        {QStringLiteral("op"), QStringLiteral("publish")},
        {QStringLiteral("topic"), topic},
        {QStringLiteral("broker"), broker},
        {QStringLiteral("queue"), spec.queue},
        {QStringLiteral("confirm"), topic},
        {QStringLiteral("body"), spec.payload}
    };
    if (!spec.tag.trimmed().isEmpty())
        cmd.insert(QStringLiteral("tag"), spec.tag.trimmed());
    if (!spec.key.trimmed().isEmpty())
        cmd.insert(QStringLiteral("key"), spec.key.trimmed());
    return makeValid(cmd, true, false);
}

// ---------------------------------------------------------------------------
// NATS & JetStream command builders
// ---------------------------------------------------------------------------

MqValidatedCommand buildNatsInfoCommand() {
    return makeValid(QJsonObject{{QStringLiteral("operation"), QStringLiteral("info")}}, false, true);
}

MqValidatedCommand buildNatsStreamsCommand(int offset) {
    return makeValid(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("streams")},
        {QStringLiteral("offset"), qMax(0, offset)}
    }, false, true);
}

MqValidatedCommand buildNatsConsumersCommand(const QString &stream, int offset) {
    const QString clean = stream.trimmed();
    if (!isValidNatsStreamName(clean))
        return makeError(quesail::trText(QStringLiteral("请输入有效的 JetStream Stream 名称。")));
    return makeValid(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("consumers")},
        {QStringLiteral("stream"), clean},
        {QStringLiteral("offset"), qMax(0, offset)}
    }, false, true);
}

MqValidatedCommand buildNatsConsumerInfoCommand(const QString &stream, const QString &consumer) {
    const QString cleanStream = stream.trimmed();
    const QString cleanConsumer = consumer.trimmed();
    if (!isValidNatsStreamName(cleanStream) || !isValidNatsStreamName(cleanConsumer))
        return makeError(quesail::trText(QStringLiteral("请输入有效的 JetStream Stream 与 Consumer 名称。")));
    return makeValid(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("consumer")},
        {QStringLiteral("stream"), cleanStream},
        {QStringLiteral("consumer"), cleanConsumer}
    }, false, true);
}

MqValidatedCommand buildNatsPreviewCommand(const MqNatsPreviewSpec &spec) {
    const QString stream = spec.stream.trimmed();
    if (!isValidNatsStreamName(stream))
        return makeError(quesail::trText(QStringLiteral("请输入有效的 JetStream Stream 名称。")));

    QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("preview")},
        {QStringLiteral("stream"), stream},
        {QStringLiteral("count"), qBound(1, spec.count, 100)}
    };
    const QString subj = spec.subject.trimmed();
    if (!subj.isEmpty()) {
        if (!isValidNatsSubject(subj))
            return makeError(quesail::trText(QStringLiteral("请输入完整的 NATS Subject（不能包含通配符 * 或 >）。")));
        cmd.insert(QStringLiteral("subject"), subj);
    }
    if (spec.sequence > 0)
        cmd.insert(QStringLiteral("sequence"), QString::number(spec.sequence));
    return makeValid(cmd, false, true);
}

MqValidatedCommand buildNatsPublishCommand(bool readOnly, const MqNatsPublishSpec &spec) {
    if (readOnly)
        return makeError(quesail::trText(QStringLiteral("此 NATS 连接处于只读模式，禁止发布消息。")));

    const QString stream = spec.stream.trimmed();
    const QString subject = spec.subject.trimmed();
    if (!isValidNatsStreamName(stream))
        return makeError(quesail::trText(QStringLiteral("请输入有效的 JetStream Stream 名称。")));
    if (!isValidNatsSubject(subject) || subject.startsWith(QLatin1Char('$')) ||
        subject.startsWith(QLatin1String("_INBOX."))) {
        return makeError(quesail::trText(QStringLiteral("请选择合法的业务 NATS Subject（禁止系统 $ 或 _INBOX 前缀）。")));
    }

    QJsonObject headersObj;
    QString headerErr;
    if (!parseOptionalHeadersObject(spec.headersJson, headersObj, &headerErr))
        return makeError(headerErr);

    const QByteArray payloadBytes = spec.payload.toUtf8();
    if (payloadBytes.isEmpty())
        return makeError(quesail::trText(QStringLiteral("请输入要发布的 NATS 消息内容。")));
    if (payloadBytes.size() > kMaxNatsPayloadBytes)
        return makeError(quesail::trText(QStringLiteral("JetStream 消息不能超过 1 MiB。")));

    const QString msgId = spec.messageId.trimmed();
    if (!msgId.isEmpty()) {
        static const QRegularExpression idRe(QStringLiteral(R"(\A[A-Za-z0-9_.-]{1,128}\z)"));
        if (!idRe.match(msgId).hasMatch())
            return makeError(quesail::trText(QStringLiteral("去重 Message ID 仅支持字母、数字及 _.- 字符。")));
    }

    QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("publish")},
        {QStringLiteral("stream"), stream},
        {QStringLiteral("subject"), subject},
        {QStringLiteral("confirm"), subject},
        {QStringLiteral("data"), spec.payload}
    };
    if (!msgId.isEmpty())
        cmd.insert(QStringLiteral("messageId"), msgId);

    auto out = makeValid(cmd, true, false);
    if (!headersObj.isEmpty()) {
        NatsPublishSpec wireSpec;
        wireSpec.subject = subject;
        wireSpec.payload = payloadBytes;
        wireSpec.jetStream = true;
        for (auto it = headersObj.constBegin(); it != headersObj.constEnd(); ++it)
            wireSpec.headers.append(qMakePair(it.key(), it.value().toVariant().toString()));
        const QByteArray wirePreview = formatNatsProtocolCommand(wireSpec);
        if (!wirePreview.isEmpty())
            out.httpBody = QJsonObject{{QStringLiteral("wirePreview"), QString::fromUtf8(wirePreview)}};
    }
    return out;
}

// ---------------------------------------------------------------------------
// Bounded validation, formatting & parsers
// ---------------------------------------------------------------------------

bool validateMqBatchCount(int count, QString *error) {
    if (error)
        error->clear();
    if (count < 1 || count > kMaxMqPublishBatch) {
        if (error) {
            *error = quesail::trText(QStringLiteral("批量重复发送次数必须在 1..%1 之间。"))
                         .arg(kMaxMqPublishBatch);
        }
        return false;
    }
    return true;
}

QString formatPrettyJsonOrRaw(const QString &raw, bool *isJson) {
    if (isJson)
        *isJson = false;
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return raw;
    if (!(trimmed.startsWith(QLatin1Char('{')) || trimmed.startsWith(QLatin1Char('['))))
        return raw;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray()))
        return raw;
    if (isJson)
        *isJson = true;
    return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
}

QVector<MqNodeEntry> parseMqStatusResult(DatabaseKind kind, const QueryResult &result) {
    QVector<MqNodeEntry> nodes;
    for (const auto &row : result.rows) {
        MqNodeEntry node;
        if (kind == DatabaseKind::Kafka) {
            // columns: Broker, 主机, 端口
            node.id = variantText(row.value(0));
            node.address = formatKafkaBrokerEndpoint(variantText(row.value(1)),
                                                     int(variantInt64(row.value(2), 0)),
                                                     int(variantInt64(row.value(0), -1)));
            node.name = node.id.isEmpty() ? node.address : QStringLiteral("Broker %1").arg(node.id);
            node.detail = node.address;
        } else if (kind == DatabaseKind::RabbitMq) {
            // columns: RabbitMQ 版本, 集群, 队列, 连接, 就绪消息, 未确认消息, 发布/秒, 投递/秒
            node.id = variantText(row.value(1));
            node.name = node.id.isEmpty() ? QStringLiteral("RabbitMQ") : node.id;
            node.cluster = variantText(row.value(1));
            node.address = variantText(row.value(0));
            node.detail = quesail::trText(QStringLiteral("版本 %1 · 队列 %2 · 连接 %3"))
                              .arg(variantText(row.value(0)),
                                   variantText(row.value(2)),
                                   variantText(row.value(3)));
        } else if (kind == DatabaseKind::RocketMq) {
            // columns: Broker, 集群, 地址
            node.id = variantText(row.value(0));
            node.name = node.id;
            node.cluster = variantText(row.value(1));
            node.address = variantText(row.value(2));
            node.detail = node.cluster;
        } else if (kind == DatabaseKind::Nats) {
            // columns: 服务, 服务节点, 服务 ID, Streams, Consumers, 内存, 磁盘
            node.id = variantText(row.value(2));
            node.name = variantText(row.value(1)).isEmpty() ? variantText(row.value(0)) : variantText(row.value(1));
            node.address = node.id;
            node.cluster = variantText(row.value(0));
            node.detail = quesail::trText(QStringLiteral("Streams %1 · Consumers %2"))
                              .arg(variantText(row.value(3)), variantText(row.value(4)));
        }
        if (!node.name.isEmpty() || !node.address.isEmpty())
            nodes.append(std::move(node));
    }
    return nodes;
}

QVector<MqTopicQueueEntry> parseMqTopicsOrQueuesResult(DatabaseKind kind,
                                                       const QueryResult &result,
                                                       const QString &scope) {
    QVector<MqTopicQueueEntry> entries;
    for (const auto &row : result.rows) {
        MqTopicQueueEntry entry;
        entry.scope = scope;
        if (kind == DatabaseKind::Kafka) {
            // columns: Topic, Partition 数
            entry.kind = QStringLiteral("topic");
            entry.name = variantText(row.value(0));
            entry.partitionsOrQueues = int(variantInt64(row.value(1), 0));
            entry.state = QStringLiteral("active");
        } else if (kind == DatabaseKind::RabbitMq) {
            // columns: 队列, 类型, 节点, 就绪, 未确认, 消费者, 发布/秒, 投递/秒, 状态
            entry.kind = variantText(row.value(1)).isEmpty() ? QStringLiteral("queue") : variantText(row.value(1));
            entry.name = variantText(row.value(0));
            entry.scope = variantText(row.value(2)).isEmpty() ? scope : variantText(row.value(2));
            entry.readyMessages = variantInt64(row.value(3), 0);
            entry.unackedMessages = variantInt64(row.value(4), 0);
            entry.consumers = int(variantInt64(row.value(5), 0));
            entry.publishRate = row.value(6).toDouble();
            entry.deliverRate = row.value(7).toDouble();
            entry.state = variantText(row.value(8));
        } else if (kind == DatabaseKind::RocketMq) {
            // columns: Topic  (or TopicQueues: Broker, 读队列, 写队列, 权限)
            entry.kind = QStringLiteral("topic");
            entry.name = variantText(row.value(0));
            if (row.size() >= 4) {
                entry.scope = variantText(row.value(0));
                entry.partitionsOrQueues = int(variantInt64(row.value(1), 0));
                entry.rawDetail = quesail::trText(QStringLiteral("读:%1 写:%2 权限:%3"))
                                      .arg(variantText(row.value(1)),
                                           variantText(row.value(2)),
                                           variantText(row.value(3)));
            }
        } else if (kind == DatabaseKind::Nats) {
            // columns: Stream, 消息数, 字节
            entry.kind = QStringLiteral("stream");
            entry.name = variantText(row.value(0));
            entry.readyMessages = variantInt64(row.value(1), 0);
            entry.rawDetail = quesail::trText(QStringLiteral("%1 字节")).arg(variantText(row.value(2)));
            entry.state = QStringLiteral("active");
        }
        if (!entry.name.isEmpty())
            entries.append(std::move(entry));
    }
    return entries;
}

QVector<MqConsumerGroupEntry> parseMqConsumerGroupsResult(DatabaseKind kind, const QueryResult &result) {
    QVector<MqConsumerGroupEntry> out;
    for (const auto &row : result.rows) {
        MqConsumerGroupEntry entry;
        if (kind == DatabaseKind::Kafka) {
            // columns: 消费组, 状态
            entry.group = variantText(row.value(0));
            entry.state = variantText(row.value(1));
        } else if (kind == DatabaseKind::RabbitMq) {
            // consumers: 消费者标签, 队列, 连接, Channel, 预取, 确认模式, 活动, 状态
            // or bindings: 来源交换机, 目标, 目标类型, 路由键, 参数
            entry.group = variantText(row.value(0));
            entry.scope = variantText(row.value(1));
            entry.state = row.size() >= 8 ? variantText(row.value(7)) : variantText(row.value(3));
        } else if (kind == DatabaseKind::RocketMq) {
            // columns: 消费组, Broker, 可消费, 重试队列
            entry.group = variantText(row.value(0));
            entry.scope = variantText(row.value(1));
            entry.consumeEnabled = row.value(2).toBool();
            entry.retryQueues = int(variantInt64(row.value(3), 0));
            entry.state = entry.consumeEnabled ? QStringLiteral("enabled") : QStringLiteral("disabled");
        } else if (kind == DatabaseKind::Nats) {
            // columns: Consumer, 待消费, 待确认
            entry.group = variantText(row.value(0));
            entry.state = quesail::trText(QStringLiteral("待消费 %1 / 待确认 %2"))
                              .arg(variantText(row.value(1)), variantText(row.value(2)));
        }
        if (!entry.group.isEmpty())
            out.append(std::move(entry));
    }
    return out;
}

QVector<MqConsumerLagRow> parseMqConsumerLagResult(DatabaseKind kind,
                                                 const QString &groupOrScope,
                                                 const QueryResult &result) {
    QVector<MqConsumerLagRow> out;
    for (const auto &row : result.rows) {
        MqConsumerLagRow item;
        item.group = groupOrScope;
        if (kind == DatabaseKind::Kafka) {
            // columns: Topic, Partition, Leader Broker, 已提交位点, 最新位点, 积压
            item.topicOrQueue = variantText(row.value(0));
            item.partitionOrQueueId = int(variantInt64(row.value(1), 0));
            item.leaderOrNode = variantText(row.value(2));
            item.committedOffset = variantInt64(row.value(3), -1);
            item.endOffset = variantInt64(row.value(4), -1);
            if (row.value(5).isValid() && !row.value(5).isNull())
                item.lag = qMax<qint64>(0, variantInt64(row.value(5), 0));
            else if (item.committedOffset >= 0 && item.endOffset >= item.committedOffset)
                item.lag = item.endOffset - item.committedOffset;
        } else if (kind == DatabaseKind::RocketMq) {
            // columns: Broker, Topic, 队列, 已提交位点, 最新位点, 积压
            item.leaderOrNode = variantText(row.value(0));
            item.topicOrQueue = variantText(row.value(1));
            item.partitionOrQueueId = int(variantInt64(row.value(2), 0));
            item.committedOffset = variantInt64(row.value(3), -1);
            item.endOffset = variantInt64(row.value(4), -1);
            item.lag = qMax<qint64>(0, variantInt64(row.value(5), 0));
        } else if (kind == DatabaseKind::RabbitMq) {
            // queues: 队列, 类型, 节点, 就绪, 未确认, 消费者, ...
            item.topicOrQueue = variantText(row.value(0));
            item.leaderOrNode = variantText(row.value(2));
            const qint64 ready = qMax<qint64>(0, variantInt64(row.value(3), 0));
            const qint64 unacked = qMax<qint64>(0, variantInt64(row.value(4), 0));
            item.committedOffset = unacked;
            item.endOffset = ready + unacked;
            item.lag = ready;
            item.activeMembers = int(variantInt64(row.value(5), 0));
            item.state = variantText(row.value(8));
        } else if (kind == DatabaseKind::Nats) {
            // consumers: Consumer, 待消费, 待确认
            item.group = variantText(row.value(0));
            item.topicOrQueue = groupOrScope;
            const qint64 pending = qMax<qint64>(0, variantInt64(row.value(1), 0));
            const qint64 ackPending = qMax<qint64>(0, variantInt64(row.value(2), 0));
            item.lag = pending + ackPending;
            item.committedOffset = ackPending;
            item.endOffset = item.lag;
        }
        if (!item.topicOrQueue.isEmpty() || !item.group.isEmpty())
            out.append(std::move(item));
    }
    return out;
}

MqLagSummary summarizeMqLag(const QVector<MqConsumerLagRow> &rows, qint64 warningThreshold) {
    MqLagSummary summary;
    const qint64 threshold = qMax<qint64>(1, warningThreshold);
    summary.rowCount = rows.size();
    for (const auto &row : rows) {
        const qint64 lag = qMax<qint64>(0, row.lag);
        summary.totalLag += lag;
        summary.maxLag = qMax(summary.maxLag, lag);
        if (lag >= threshold)
            ++summary.highLagRows;
    }
    summary.highLagWarning = summary.highLagRows > 0;
    return summary;
}

MqMessageParseResult parseMqMessagesResult(DatabaseKind kind,
                                           const QueryResult &result,
                                           int maxMessages) {
    MqMessageParseResult out;
    const int cap = qBound(1, maxMessages, kMaxMqMessages);
    out.totalInputRows = result.rows.size();
    out.truncated = result.truncated || (result.rows.size() > cap);

    const int take = qMin(cap, int(result.rows.size()));
    out.messages.reserve(take);
    for (int i = 0; i < take; ++i) {
        const auto &row = result.rows.at(i);
        MqMessageRecord rec;
        rec.index = i;
        if (kind == DatabaseKind::Kafka) {
            // columns: Partition, Offset, 时间戳（毫秒）, 键, 值
            rec.partitionOrQueue = QStringLiteral("P%1").arg(variantInt64(row.value(0), 0));
            rec.offsetOrSeq = variantInt64(row.value(1), 0);
            rec.timestampMs = variantInt64(row.value(2), 0);
            rec.timestampText = formatTimestampMs(rec.timestampMs);
            rec.key = variantText(row.value(3));
            rec.bodyText = variantText(row.value(4));
            rec.id = QStringLiteral("%1:%2").arg(rec.partitionOrQueue).arg(rec.offsetOrSeq);
        } else if (kind == DatabaseKind::RabbitMq) {
            // columns: 路由键, 交换机, 消息 ID, 重投递, 消息大小, 消息体, 属性
            rec.subjectOrRoutingKey = variantText(row.value(0));
            rec.partitionOrQueue = variantText(row.value(1));
            rec.id = variantText(row.value(2));
            rec.key = rec.subjectOrRoutingKey;
            rec.redelivered = row.value(3).toBool();
            rec.bodyBytes = variantInt64(row.value(4), 0);
            rec.bodyText = variantText(row.value(5));
            rec.headersText = formatPrettyJsonOrRaw(variantText(row.value(6)));
            rec.headersJson = parseHeadersObjectLenient(rec.headersText);
        } else if (kind == DatabaseKind::RocketMq) {
            // columns: 消息 ID, Topic, 队列, 位点, 存储时间 (ms), 标签, 编码, 消息体
            rec.id = variantText(row.value(0));
            rec.partitionOrQueue = QStringLiteral("Q%1").arg(variantInt64(row.value(2), 0));
            rec.offsetOrSeq = variantInt64(row.value(3), 0);
            rec.timestampMs = variantInt64(row.value(4), 0);
            rec.timestampText = formatTimestampMs(rec.timestampMs);
            rec.subjectOrRoutingKey = variantText(row.value(5));
            rec.key = rec.subjectOrRoutingKey;
            rec.encoding = variantText(row.value(6));
            rec.bodyText = variantText(row.value(7));
            if (!rec.subjectOrRoutingKey.isEmpty()) {
                rec.headersJson.insert(QStringLiteral("tag"), rec.subjectOrRoutingKey);
                rec.headersText = formatPrettyJsonOrRaw(compactJson(rec.headersJson));
            }
        } else if (kind == DatabaseKind::Nats) {
            // columns: Stream 序号, Subject, 发布时间, 头部, 消息体
            rec.offsetOrSeq = variantInt64(row.value(0), 0);
            rec.id = QString::number(rec.offsetOrSeq);
            rec.subjectOrRoutingKey = variantText(row.value(1));
            rec.partitionOrQueue = rec.subjectOrRoutingKey;
            rec.timestampText = variantText(row.value(2));
            rec.headersText = variantText(row.value(3));
            rec.headersJson = parseHeadersObjectLenient(rec.headersText);
            if (!rec.headersJson.isEmpty())
                rec.headersText = formatPrettyJsonOrRaw(compactJson(rec.headersJson));
            rec.bodyText = variantText(row.value(4));
        }
        if (rec.bodyBytes <= 0)
            rec.bodyBytes = rec.bodyText.toUtf8().size();
        rec.prettyBodyText = formatPrettyJsonOrRaw(rec.bodyText);
        out.messages.append(std::move(rec));
    }
    return out;
}

QVector<MqMessageRecord> filterMqMessages(const QVector<MqMessageRecord> &messages,
                                          const QString &query,
                                          bool searchKey,
                                          bool searchHeaders,
                                          bool searchBody,
                                          bool caseSensitive) {
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty())
        return messages;

    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    QVector<MqMessageRecord> matched;
    matched.reserve(qMin(int(messages.size()), int(kMaxMqMessages)));
    for (const auto &msg : messages) {
        bool hit = false;
        if (searchKey && (msg.key.contains(trimmed, cs) ||
                          msg.id.contains(trimmed, cs) ||
                          msg.subjectOrRoutingKey.contains(trimmed, cs))) {
            hit = true;
        } else if (searchHeaders && msg.headersText.contains(trimmed, cs)) {
            hit = true;
        } else if (searchBody && (msg.bodyText.contains(trimmed, cs) ||
                                  msg.prettyBodyText.contains(trimmed, cs))) {
            hit = true;
        }
        if (hit)
            matched.append(msg);
        if (matched.size() >= kMaxMqMessages)
            break;
    }
    return matched;
}

QVector<MqPayloadTemplate> buildMqTemplatePayloads(DatabaseKind kind) {
    QVector<MqPayloadTemplate> out;
    out.append({
        quesail::trText(QStringLiteral("订单事件 JSON")),
        quesail::trText(QStringLiteral("标准业务订单状态变更事件模板")),
        QStringLiteral("{\n  \"content-type\": \"application/json\",\n  \"x-source\": \"quesail-workbench\"\n}"),
        QStringLiteral("{\n  \"eventId\": \"evt-1001\",\n  \"eventType\": \"order.paid\",\n  \"orderId\": \"ORD-2026-0001\",\n  \"amount\": 199.00,\n  \"currency\": \"CNY\"\n}")
    });
    out.append({
        quesail::trText(QStringLiteral("心跳与健康探测")),
        quesail::trText(QStringLiteral("轻量级连通性与延迟探测消息")),
        QStringLiteral("{\n  \"x-probe\": \"true\"\n}"),
        QStringLiteral("{\n  \"ping\": true,\n  \"producer\": \"quesail\",\n  \"seq\": 1\n}")
    });
    if (kind == DatabaseKind::RabbitMq || kind == DatabaseKind::Nats) {
        out.append({
            quesail::trText(QStringLiteral("死信重试测试消息")),
            quesail::trText(QStringLiteral("带重试计数和路由元数据的测试载荷")),
            QStringLiteral("{\n  \"x-retry-count\": 0,\n  \"x-trace-id\": \"trace-demo-01\"\n}"),
            QStringLiteral("{\n  \"taskId\": \"job-8801\",\n  \"action\": \"sync_inventory\",\n  \"attempt\": 1\n}")
        });
    }
    return out;
}

} // namespace quesail
