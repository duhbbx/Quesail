#include "quesail/kafka_commands.hpp"
#include "quesail/i18n.hpp"

#include "../drivers/collector.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

using native::fail;

int integer(const QJsonValue& value, const QString& field, int minimum, int maximum) {
    const auto number=value.toDouble(-1);
    if (number<minimum || number>maximum || std::floor(number)!=number)
        fail(quesail::trText(QStringLiteral("%1 必须是允许范围内的整数。")).arg(field));
    return int(number);
}

std::optional<QByteArray> messageBytes(const QJsonObject& request, const QString& field) {
    const auto text=request.value(field);
    const auto encoded=request.value(field+"_b64");
    if (!text.isUndefined() && !encoded.isUndefined())
        fail(quesail::trText(QStringLiteral("%1 与 %1_b64 只能填写一项。")).arg(field));
    if (!encoded.isUndefined()) {
        if (!encoded.isString())
            fail(quesail::trText(QStringLiteral("%1_b64 必须是 Base64 字符串。")).arg(field));
        const auto bytes=QByteArray::fromBase64Encoding(encoded.toString().toLatin1(),
            QByteArray::AbortOnBase64DecodingErrors);
        if (!bytes || QString::fromLatin1(bytes.decoded.toBase64())!=encoded.toString())
            fail(quesail::trText(QStringLiteral("%1_b64 必须是标准 Base64，包含所需的填充字符。")).arg(field));
        return bytes.decoded;
    }
    if (text.isUndefined() || text.isNull()) return std::nullopt;
    if (!text.isString()) fail(quesail::trText(QStringLiteral("%1 必须是字符串或 null。")).arg(field));
    return text.toString().toUtf8();
}

}

KafkaCommand parseKafkaCommand(const ConnectionProfile& profile, const QString& script) {
    using O=KafkaCommand::Operation;
    constexpr auto maxMessageBytes=1024*1024;
    if (script.size()>2*maxMessageBytes) fail("Kafka 命令超过长度上限。");
    const auto json=QJsonDocument::fromJson(script.toUtf8());
    if (!json.isObject()) fail("请输入 Kafka 管理查询 JSON。");
    const auto request=json.object();
    const auto operation=request.value("operation").toString();
    static const auto operations=QMap<QString,O>{{"status",O::Status},{"topics",O::Topics},{"partitions",O::Partitions},
        {"groups",O::Groups},{"lag",O::Lag},{"preview",O::Preview},{"subscribe",O::Subscribe},{"publish",O::Publish},
        {"create_topic",O::CreateTopic}};
    const auto value=operations.constFind(operation);
    if (value==operations.cend()) fail("Kafka 查询支持 status、topics、partitions、groups、lag、preview、subscribe、publish 和 create_topic。");
    KafkaCommand out;
    out.operation=*value;
    if (out.operation!=O::Publish && script.size()>8192) fail("Kafka 查询超过长度上限。");
    QStringList allowed{"operation"};
    if (out.operation==O::Partitions || out.operation==O::Preview || out.operation==O::Subscribe ||
        out.operation==O::Publish || out.operation==O::CreateTopic) {
        static const QRegularExpression valid(R"(\A[a-zA-Z0-9_.-]{1,249}\z)");
        allowed<<"topic";
        out.topic=request.value("topic").toString();
        if (out.topic=="." || out.topic==".." || !valid.match(out.topic).hasMatch()) fail("Kafka Topic 名称无效。");
    }
    if (out.operation==O::CreateTopic) {
        if (profile.readOnly) fail("此 Kafka 连接处于只读模式。");
        allowed<<"partitions"<<"replication_factor"<<"configs"<<"confirm";
        if (request.value("confirm").toString()!=out.topic) fail("请核对并在 confirm 中输入完整 Topic 名称。");
        if (request.contains("partitions"))
            out.partitions=integer(request.value("partitions"),"partitions",1,10000);
        if (request.contains("replication_factor")) {
            const int rf=integer(request.value("replication_factor"),"replication_factor",-1,100);
            if (rf==0) fail("replication_factor 不能为 0（请使用 -1 或 1..100）。");
            out.replicationFactor=rf;
        }
        if (request.contains("configs")) {
            if (!request.value("configs").isObject()) fail("configs 必须是 JSON 对象。");
            const auto cfgObj=request.value("configs").toObject();
            if (cfgObj.size()>64) fail("configs 参数数量超过上限。");
            for (auto it=cfgObj.constBegin(); it!=cfgObj.constEnd(); ++it) {
                if (it.key().isEmpty() || it.key().size()>256 || !it.value().isString() || it.value().toString().size()>1024)
                    fail("configs 中的键值必须是有效字符串。");
                out.configs.insert(it.key(),it.value().toString());
            }
        }
    }
    if (out.operation==O::Lag) {
        allowed<<"group";
        out.group=request.value("group").toString();
        if (out.group.isEmpty() || out.group.contains(QChar(0)) || out.group.toUtf8().size()>512)
            fail("请指定有效的消费组名。");
    }
    if (out.operation==O::Preview || out.operation==O::Publish) {
        allowed<<"partition"<<"key"<<"key_b64";
        if (out.operation==O::Preview || request.contains("partition"))
            out.partition=integer(request.value("partition"),"partition",0,std::numeric_limits<int>::max());
        out.key=messageBytes(request,"key");
    }
    if (out.operation==O::Preview) {
        allowed<<"offset";
        bool ok=false;
        const auto offsetText=request.value("offset").toString();
        if (offsetText=="earliest") {
            out.offset=-1;
        } else {
            out.offset=offsetText.toLongLong(&ok);
            if (!ok || out.offset<0 || QString::number(out.offset)!=offsetText)
                fail("offset 必须是非负十进制字符串或 earliest。");
        }
    }
    if (out.operation==O::Subscribe) {
        allowed<<"from"<<"seconds";
        const auto origin=request.value("from").toString("earliest");
        if ((request.contains("from") && !request.value("from").isString()) ||
            (origin!="earliest" && origin!="latest")) fail("from 请选择 earliest 或 latest。");
        out.latest=origin=="latest";
        if (request.contains("seconds")) out.seconds=integer(request.value("seconds"),"seconds",1,60);
    }
    if (out.operation==O::Publish) {
        if (profile.readOnly) fail("此 Kafka 连接处于只读模式。");
        allowed<<"value"<<"value_b64"<<"confirm";
        if (request.value("confirm").toString()!=out.topic) fail("请核对并在 confirm 中输入完整 Topic 名称。");
        if (!request.contains("value") && !request.contains("value_b64")) fail("请填写 value 或 value_b64。");
        out.value=messageBytes(request,"value");
        const auto bytes=(out.key ? out.key->size() : 0)+(out.value ? out.value->size() : 0);
        if (bytes>maxMessageBytes) fail("Kafka 消息的键和值合计不能超过 1 MiB。");
    }
    for (auto it=request.constBegin(); it!=request.constEnd(); ++it)
        if (!allowed.contains(it.key()))
            fail(quesail::trText(QStringLiteral("Kafka 命令不支持参数 %1。")).arg(it.key()));
    return out;
}

QString formatKafkaBrokerEndpoint(const QString &host, int port, int brokerId) {
    const QString trimmedHost = host.trimmed();
    if (!trimmedHost.isEmpty())
        return port > 0 ? QStringLiteral("%1:%2").arg(trimmedHost).arg(port) : trimmedHost;
    if (brokerId >= 0)
        return QStringLiteral("broker#%1").arg(brokerId);
    return {};
}

QMap<QString, QString> parseAndValidateKafkaTopicConfigs(const QString &rawLines, QString *error) {
    if (error)
        error->clear();
    QMap<QString, QString> out;
    static const QRegularExpression keyRe(QStringLiteral("^[A-Za-z0-9._-]{1,128}$"));
    const QStringList lines = rawLines.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 行主题配置缺少 key=value 格式")).arg(i + 1);
            return {};
        }
        const QString k = line.left(eq).trimmed();
        const QString v = line.mid(eq + 1).trimmed();
        if (!keyRe.match(k).hasMatch() || v.isEmpty() || v.contains(QChar(0))) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 行主题配置键或值无效：%2")).arg(i + 1).arg(k);
            return {};
        }

        const QString kl = k.toLower();
        if (kl == QLatin1String("retention.ms") || kl == QLatin1String("segment.bytes") ||
            kl == QLatin1String("max.message.bytes") || kl == QLatin1String("min.insync.replicas")) {
            bool ok = false;
            const qint64 num = v.toLongLong(&ok);
            const qint64 minVal = kl == QLatin1String("retention.ms")
                ? -1
                : (kl == QLatin1String("segment.bytes") ? 1024 : 1);
            if (!ok || num < minVal) {
                if (error)
                    *error = quesail::trText(QStringLiteral("配置项 %1 数值无效：%2")).arg(k, v);
                return {};
            }
        } else if (kl == QLatin1String("cleanup.policy")) {
            const QString vl = v.toLower();
            if (vl != QLatin1String("delete") && vl != QLatin1String("compact") &&
                vl != QLatin1String("compact,delete") && vl != QLatin1String("delete,compact")) {
                if (error)
                    *error = quesail::trText(QStringLiteral("cleanup.policy 仅支持 delete 或 compact：%1")).arg(v);
                return {};
            }
        } else if (kl == QLatin1String("compression.type")) {
            const QString vl = v.toLower();
            if (vl != QLatin1String("uncompressed") && vl != QLatin1String("gzip") &&
                vl != QLatin1String("snappy") && vl != QLatin1String("lz4") &&
                vl != QLatin1String("zstd") && vl != QLatin1String("producer")) {
                if (error)
                    *error = quesail::trText(QStringLiteral("compression.type 不支持：%1")).arg(v);
                return {};
            }
        }
        out.insert(k, v);
    }
    return out;
}

bool validateKafkaTimeWindow(const KafkaTimeWindow &window, QString *error) {
    if (error)
        error->clear();
    if (window.startUtcMs && *window.startUtcMs < 0) {
        if (error)
            *error = QStringLiteral("起始时间戳不能为负数");
        return false;
    }
    if (window.endUtcMs && *window.endUtcMs < 0) {
        if (error)
            *error = QStringLiteral("结束时间戳不能为负数");
        return false;
    }
    if (window.startUtcMs && window.endUtcMs && *window.startUtcMs > *window.endUtcMs) {
        if (error)
            *error = QStringLiteral("起始时间不能晚于结束时间");
        return false;
    }
    return true;
}

bool kafkaTimestampInWindow(qint64 messageUtcMs, const KafkaTimeWindow &window) {
    if (window.startUtcMs && messageUtcMs < *window.startUtcMs)
        return false;
    if (window.endUtcMs && messageUtcMs > *window.endUtcMs)
        return false;
    return true;
}

KafkaMessageFilterResult filterKafkaMessages(const QVector<KafkaMessageRecord> &messages,
                                             const KafkaMessageFilterOptions &options) {
    KafkaMessageFilterResult res;
    const int cap = qBound(1, options.maxResults, 100000);
    const QString query = options.query.trimmed();
    const Qt::CaseSensitivity cs = options.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;

    for (const KafkaMessageRecord &msg : messages) {
        ++res.scannedCount;
        bool matched = false;
        if (query.isEmpty()) {
            matched = true;
        } else {
            if (options.searchKey && msg.key.contains(query, cs))
                matched = true;
            else if (options.searchValue && msg.value.contains(query, cs))
                matched = true;
        }
        if (!matched)
            continue;
        if (res.matches.size() >= cap) {
            res.truncated = true;
            break;
        }
        res.matches.append(msg);
    }
    return res;
}

KafkaSocksProxyResult buildKafkaSocksProxyConfig(const KafkaSocksProxySpec &spec) {
    KafkaSocksProxyResult res;
    const QString host = spec.host.trimmed();
    if (host.isEmpty() || host.contains(QLatin1Char(' ')) || host.contains(QLatin1Char('\t')) ||
        host.contains(QLatin1Char('\r')) || host.contains(QLatin1Char('\n')) ||
        host.contains(QLatin1Char('@')) || host.contains(QLatin1Char('/'))) {
        res.error = QStringLiteral("Kafka SOCKS5 代理主机地址无效。");
        return res;
    }
    if (spec.port < 1 || spec.port > 65535) {
        res.error = QStringLiteral("Kafka SOCKS5 代理端口必须在 1..65535 之间。");
        return res;
    }

    const QString scheme = spec.remoteDns ? QStringLiteral("socks5h") : QStringLiteral("socks5");
    const QString hostAuthority =
        (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
            ? QStringLiteral("[%1]").arg(host)
            : host;

    const QString user = spec.username.trimmed();
    const QString userPrefix = user.isEmpty()
        ? QString{}
        : (QString::fromUtf8(QUrl::toPercentEncoding(user)) + QLatin1Char('@'));

    res.valid = true;
    res.proxyUrl = QStringLiteral("%1://%2%3:%4").arg(scheme, userPrefix, hostAuthority).arg(spec.port);
    res.clientProperties.insert(QStringLiteral("socksProxyHost"), host);
    res.clientProperties.insert(QStringLiteral("socksProxyPort"), QString::number(spec.port));
    res.clientProperties.insert(QStringLiteral("socksProxyResolveRemote"),
                                spec.remoteDns ? QStringLiteral("true") : QStringLiteral("false"));
    if (!user.isEmpty())
        res.clientProperties.insert(QStringLiteral("socksProxyUsername"), user);
    return res;
}

QStringList normalizeKafkaBootstrapServers(const QString &rawBootstrapSpec,
                                         QString *error) {
    static const QRegularExpression kSepRe(QStringLiteral("[,;\\s]+"));
    const QStringList tokens = rawBootstrapSpec.trimmed().split(kSepRe, Qt::SkipEmptyParts);
    if (tokens.isEmpty()) {
        if (error)
            *error = QStringLiteral("Kafka Bootstrap Servers 不能为空。");
        return {};
    }

    QStringList normalized;
    for (const QString &rawTok : tokens) {
        QString tok = rawTok.trimmed();
        const int schemeIdx = tok.indexOf(QStringLiteral("://"));
        if (schemeIdx >= 0)
            tok = tok.mid(schemeIdx + 3);
        while (tok.endsWith(QLatin1Char('/')))
            tok.chop(1);

        int colonIdx = -1;
        if (tok.startsWith(QLatin1Char('['))) {
            const int closeBracket = tok.indexOf(QLatin1Char(']'));
            if (closeBracket > 0 && closeBracket + 1 < tok.size() &&
                tok.at(closeBracket + 1) == QLatin1Char(':')) {
                colonIdx = closeBracket + 1;
            }
        } else {
            colonIdx = tok.lastIndexOf(QLatin1Char(':'));
        }

        const QString host = (colonIdx > 0) ? tok.left(colonIdx).trimmed() : tok;
        int port = 9092;
        if (colonIdx > 0) {
            bool ok = false;
            port = tok.mid(colonIdx + 1).toInt(&ok);
            if (!ok || port < 1 || port > 65535) {
                if (error)
                    *error = quesail::trText(QStringLiteral("Kafka 端口无效: %1")).arg(tok);
                return {};
            }
        }

        if (host.isEmpty() || host.contains(QChar::Null)) {
            if (error)
                *error = quesail::trText(QStringLiteral("Kafka 主机名无效: %1")).arg(rawTok);
            return {};
        }

        const QString formatted = QStringLiteral("%1:%2").arg(host).arg(port);
        if (!normalized.contains(formatted))
            normalized.append(formatted);
    }
    return normalized;
}

QMap<QString, QString> buildKafkaSslClientProperties(const KafkaTlsClientConfig &cfg,
                                                     QString *error) {
    auto unsafePath = [](const QString &p) {
        return p.contains(QChar::Null) || p.contains(QLatin1Char('\r')) ||
               p.contains(QLatin1Char('\n')) || p.contains(QStringLiteral(".."));
    };

    const QString ca = cfg.caCertPath.trimmed();
    const QString cert = cfg.clientCertPath.trimmed();
    const QString key = cfg.clientKeyPath.trimmed();
    if (unsafePath(ca) || unsafePath(cert) || unsafePath(key)) {
        if (error)
            *error = QStringLiteral("Kafka SSL 证书路径包含非法字符或路径穿越。");
        return {};
    }
    if (cert.isEmpty() != key.isEmpty()) {
        if (error)
            *error = QStringLiteral("Kafka 双向 TLS 需要同时指定客户端证书与私钥路径。");
        return {};
    }

    QMap<QString, QString> props;
    props.insert(QStringLiteral("security.protocol"), QStringLiteral("SSL"));
    if (!ca.isEmpty())
        props.insert(QStringLiteral("ssl.ca.location"), ca);
    if (!cert.isEmpty()) {
        props.insert(QStringLiteral("ssl.certificate.location"), cert);
        props.insert(QStringLiteral("ssl.key.location"), key);
    }
    props.insert(QStringLiteral("ssl.endpoint.identification.algorithm"),
                 cfg.verifyHostname ? QStringLiteral("https") : QStringLiteral("none"));
    return props;
}

QVector<KafkaMessageRecord> sortKafkaMessagesByTimestamp(const QVector<KafkaMessageRecord> &messages,
                                                         bool descending) {
    QVector<KafkaMessageRecord> sorted = messages;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [descending](const KafkaMessageRecord &a, const KafkaMessageRecord &b) {
                         if (a.timestampUtcMs != b.timestampUtcMs) {
                             return descending ? (a.timestampUtcMs > b.timestampUtcMs)
                                               : (a.timestampUtcMs < b.timestampUtcMs);
                         }
                         if (a.partition != b.partition)
                             return a.partition < b.partition;
                         return descending ? (a.offset > b.offset) : (a.offset < b.offset);
                     });
    return sorted;
}

bool kafkaVersionUsesLegacyZookeeperDiscovery(const QString &brokerVersion) {
    const QString v = brokerVersion.trimmed();
    if (v.isEmpty())
        return false;
    const QString majorPart = v.split(QLatin1Char('.')).first();
    bool ok = false;
    const int major = majorPart.toInt(&ok);
    return ok && major >= 0 && major < 3;
}

KafkaAwsMskIamConfig buildKafkaAwsMskIamConfig(const QString &region,
                                               const QString &awsProfile,
                                               const QString &roleArn) {
    KafkaAwsMskIamConfig cfg;
    cfg.region = region.trimmed();
    cfg.awsProfile = awsProfile.trimmed();
    cfg.roleArn = roleArn.trimmed();
    if (cfg.region.isEmpty()) {
        cfg.error = QStringLiteral("AWS MSK IAM 需要填写 Region（例如 us-east-1）。");
        return cfg;
    }
    cfg.valid = true;
    return cfg;
}

QVector<KafkaConsumerGroupTopicSummary> aggregateKafkaTopicConsumerGroups(
    const QJsonArray &groupsJson,
    const QString &topicFilter) {
    QVector<KafkaConsumerGroupTopicSummary> out;
    const QString filter = topicFilter.trimmed();
    for (const QJsonValue &gv : groupsJson) {
        if (!gv.isObject())
            continue;
        const QJsonObject g = gv.toObject();
        const QString groupId = g.value(QStringLiteral("groupId")).toString().trimmed();
        if (groupId.isEmpty())
            continue;
        const int members = g.value(QStringLiteral("members")).toInt(0);
        const QJsonArray topics = g.value(QStringLiteral("topics")).toArray();
        for (const QJsonValue &tv : topics) {
            if (!tv.isObject())
                continue;
            const QJsonObject t = tv.toObject();
            const QString topic = t.value(QStringLiteral("topic")).toString().trimmed();
            if (topic.isEmpty())
                continue;
            if (!filter.isEmpty() && topic.compare(filter, Qt::CaseInsensitive) != 0)
                continue;
            KafkaConsumerGroupTopicSummary row;
            row.groupId = groupId;
            row.topic = topic;
            row.totalLag = static_cast<qint64>(t.value(QStringLiteral("lag")).toDouble(0.0));
            row.activeMembers = members;
            out.append(row);
        }
    }
    return out;
}

int clampKafkaBootstrapTimeoutMs(int requestedMs) {
    if (requestedMs <= 0)
        return 12000;
    return qBound(3000, requestedMs, 60000);
}

QString kafkaResetOffsetModeKey(KafkaResetOffsetMode mode) {
    switch (mode) {
    case KafkaResetOffsetMode::Earliest:
        return QStringLiteral("earliest");
    case KafkaResetOffsetMode::Latest:
        return QStringLiteral("latest");
    case KafkaResetOffsetMode::Timestamp:
        return QStringLiteral("timestamp");
    case KafkaResetOffsetMode::Offset:
        return QStringLiteral("offset");
    }
    return QStringLiteral("earliest");
}

bool parseKafkaResetOffsetMode(const QString &key, KafkaResetOffsetMode &out) {
    const QString normalized = key.trimmed().toLower();
    if (normalized == QLatin1String("earliest")) {
        out = KafkaResetOffsetMode::Earliest;
        return true;
    }
    if (normalized == QLatin1String("latest")) {
        out = KafkaResetOffsetMode::Latest;
        return true;
    }
    if (normalized == QLatin1String("timestamp")) {
        out = KafkaResetOffsetMode::Timestamp;
        return true;
    }
    if (normalized == QLatin1String("offset")) {
        out = KafkaResetOffsetMode::Offset;
        return true;
    }
    return false;
}

namespace {

bool isValidKafkaTopicNameStrict(const QString &topic) {
    static const QRegularExpression valid(QStringLiteral(R"(\A[a-zA-Z0-9_.-]{1,249}\z)"));
    return !topic.isEmpty() && topic != QLatin1String(".") && topic != QLatin1String("..") &&
           valid.match(topic).hasMatch();
}

qint64 nonNegativeInt64(const QJsonValue &value, const QString &field) {
    if (value.isString()) {
        bool ok = false;
        const QString text = value.toString().trimmed();
        const qint64 parsed = text.toLongLong(&ok);
        if (!ok || parsed < 0 || QString::number(parsed) != text)
            fail(quesail::trText(QStringLiteral("%1 必须是非负整数。")).arg(field));
        return parsed;
    }
    if (!value.isDouble())
        fail(quesail::trText(QStringLiteral("%1 必须是非负整数。")).arg(field));
    const double number = value.toDouble(-1.0);
    if (number < 0.0 || number > 9007199254740991.0 || std::floor(number) != number)
        fail(quesail::trText(QStringLiteral("%1 必须是非负整数。")).arg(field));
    return static_cast<qint64>(number);
}

} // namespace

KafkaResetOffsetCommand parseKafkaResetOffsetCommand(const ConnectionProfile &profile,
                                                     const QString &script) {
    if (profile.readOnly)
        fail("此 Kafka 连接处于只读模式，禁止重置消费组位点。");
    if (script.size() > 8192)
        fail("Kafka resetOffset 命令超过长度上限。");
    const QJsonDocument json = QJsonDocument::fromJson(script.toUtf8());
    if (!json.isObject())
        fail("请输入 Kafka resetOffset JSON 命令。");
    const QJsonObject req = json.object();
    if (req.value(QStringLiteral("operation")).toString() != QLatin1String("resetOffset"))
        fail("operation 必须为 resetOffset。");

    const QStringList allowed{
        QStringLiteral("operation"),
        QStringLiteral("group"),
        QStringLiteral("topic"),
        QStringLiteral("mode"),
        QStringLiteral("partition"),
        QStringLiteral("timestampMs"),
        QStringLiteral("offset"),
        QStringLiteral("confirm"),
        QStringLiteral("readOnly")
    };
    for (auto it = req.constBegin(); it != req.constEnd(); ++it) {
        if (!allowed.contains(it.key()))
            fail(quesail::trText(QStringLiteral("resetOffset 不支持参数 %1。")).arg(it.key()));
    }

    KafkaResetOffsetCommand out;
    out.group = req.value(QStringLiteral("group")).toString().trimmed();
    if (out.group.isEmpty() || out.group.contains(QChar(0)) || out.group.toUtf8().size() > 512)
        fail("请指定有效的消费组名。");

    out.topic = req.value(QStringLiteral("topic")).toString().trimmed();
    if (!isValidKafkaTopicNameStrict(out.topic))
        fail("Kafka Topic 名称无效。");

    if (req.value(QStringLiteral("confirm")).toString().trimmed() != out.group)
        fail("请核对并在 confirm 中输入完整消费组名称。");

    if (req.contains(QStringLiteral("partition")))
        out.partition = integer(req.value(QStringLiteral("partition")), QStringLiteral("partition"), -1, std::numeric_limits<int>::max());

    if (!parseKafkaResetOffsetMode(req.value(QStringLiteral("mode")).toString(), out.mode))
        fail("mode 仅支持 earliest、latest、timestamp 或 offset。");

    if (out.mode == KafkaResetOffsetMode::Timestamp) {
        if (!req.contains(QStringLiteral("timestampMs")))
            fail("timestamp 模式需要提供 timestampMs。");
        out.timestampMs = nonNegativeInt64(req.value(QStringLiteral("timestampMs")), QStringLiteral("timestampMs"));
    } else if (out.mode == KafkaResetOffsetMode::Offset) {
        if (!req.contains(QStringLiteral("offset")))
            fail("offset 模式需要提供 offset。");
        out.offset = nonNegativeInt64(req.value(QStringLiteral("offset")), QStringLiteral("offset"));
    }
    return out;
}

KafkaReplayDlqCommand parseKafkaReplayDlqCommand(const ConnectionProfile &profile,
                                                 const QString &script) {
    if (profile.readOnly)
        fail("此 Kafka 连接处于只读模式，禁止执行死信重放。");
    if (script.size() > 8192)
        fail("Kafka replayDlq 命令超过长度上限。");
    const QJsonDocument json = QJsonDocument::fromJson(script.toUtf8());
    if (!json.isObject())
        fail("请输入 Kafka replayDlq JSON 命令。");
    const QJsonObject req = json.object();
    if (req.value(QStringLiteral("operation")).toString() != QLatin1String("replayDlq"))
        fail("operation 必须为 replayDlq。");

    const QStringList allowed{
        QStringLiteral("operation"),
        QStringLiteral("sourceTopic"),
        QStringLiteral("targetTopic"),
        QStringLiteral("maxMessages"),
        QStringLiteral("partition"),
        QStringLiteral("fromOffset"),
        QStringLiteral("confirm"),
        QStringLiteral("readOnly")
    };
    for (auto it = req.constBegin(); it != req.constEnd(); ++it) {
        if (!allowed.contains(it.key()))
            fail(quesail::trText(QStringLiteral("replayDlq 不支持参数 %1。")).arg(it.key()));
    }

    KafkaReplayDlqCommand out;
    out.sourceTopic = req.value(QStringLiteral("sourceTopic")).toString().trimmed();
    out.targetTopic = req.value(QStringLiteral("targetTopic")).toString().trimmed();
    if (!isValidKafkaTopicNameStrict(out.sourceTopic))
        fail("源死信 Topic 名称无效。");
    if (!isValidKafkaTopicNameStrict(out.targetTopic))
        fail("目标 Topic 名称无效。");
    if (out.sourceTopic == out.targetTopic)
        fail("源死信 Topic 与目标 Topic 不能相同。");
    if (req.value(QStringLiteral("confirm")).toString().trimmed() != out.targetTopic)
        fail("请核对并在 confirm 中输入完整目标 Topic 名称。");

    if (!req.contains(QStringLiteral("maxMessages")))
        fail("请指定 maxMessages（1..500）。");
    out.maxMessages = integer(req.value(QStringLiteral("maxMessages")), QStringLiteral("maxMessages"), 1, 500);

    if (req.contains(QStringLiteral("partition")))
        out.partition = integer(req.value(QStringLiteral("partition")), QStringLiteral("partition"), -1, std::numeric_limits<int>::max());

    if (req.contains(QStringLiteral("fromOffset")) && !req.value(QStringLiteral("fromOffset")).isNull())
        out.fromOffset = nonNegativeInt64(req.value(QStringLiteral("fromOffset")), QStringLiteral("fromOffset"));

    return out;
}

}
