#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/nats_commands.hpp"
#include "collector.hpp"

#include <QDeadlineTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QThread>
#include <QUuid>
#include <limits>

namespace quesail {
namespace {
using native::fail;

struct Cancelled {};

constexpr qsizetype maxNatsPayloadBytes = 8 * 1024 * 1024;
constexpr qsizetype maxNatsLineBytes = 64 * 1024;

QByteArray nameToken(const QJsonObject &command, const char *key) {
    static const QRegularExpression pattern(R"(\A[A-Za-z0-9_-]{1,128}\z)");
    const auto text = command.value(QLatin1String(key)).toString();
    if (!pattern.match(text).hasMatch())
        fail("请输入有效的 JetStream 资源名");
    return text.toUtf8();
}

QString numberText(const QJsonValue &value) {
    return value.isDouble() ? value.toVariant().toString() : QString{};
}

QByteArray sanitizeWireToken(QByteArray token) {
    token.replace('\r', ' ');
    token.replace('\n', ' ');
    return token.trimmed();
}

class NatsWireDatabase final : public Database {
    QSslSocket socket_;
    QByteArray readBuffer_;
    QString serverId_;
    QString serverName_;
    QString serverVersion_;
    int timeoutMs_ = 3000;
    bool readOnly_ = false;
    bool verbose_ = false;
    quint64 nextSid_ = 1;

    void fillBuffer(const Cancellation &cancel, QDeadlineTimer &deadline) {
        if (cancel && cancel->load())
            throw Cancelled{};
        if (socket_.bytesAvailable() > 0)
            readBuffer_ += socket_.readAll();
        if (!readBuffer_.isEmpty())
            return;
        if (socket_.state() != QAbstractSocket::ConnectedState)
            fail("NATS 连接已断开");
        if (deadline.hasExpired())
            fail("NATS 请求超时");
        socket_.waitForReadyRead(int(qMin<qint64>(40, deadline.remainingTime())));
        if (socket_.bytesAvailable() > 0)
            readBuffer_ += socket_.readAll();
        if (readBuffer_.isEmpty() && socket_.state() != QAbstractSocket::ConnectedState)
            fail("NATS 连接已断开");
    }

    QByteArray readLine(const Cancellation &cancel, QDeadlineTimer &deadline) {
        for (;;) {
            const int nl = readBuffer_.indexOf('\n');
            if (nl >= 0) {
                QByteArray line = readBuffer_.left(nl);
                readBuffer_.remove(0, nl + 1);
                if (line.endsWith('\r'))
                    line.chop(1);
                return line;
            }
            if (readBuffer_.size() > maxNatsLineBytes)
                fail("NATS 控制帧行长度超过上限");
            fillBuffer(cancel, deadline);
            if (deadline.hasExpired() && !readBuffer_.contains('\n'))
                fail("NATS 等待服务端响应超时");
        }
    }

    QByteArray readExact(qsizetype bytes, const Cancellation &cancel, QDeadlineTimer &deadline) {
        if (bytes < 0 || bytes > maxNatsPayloadBytes)
            fail("NATS 消息负载大小超过读取上限");
        while (readBuffer_.size() < bytes) {
            fillBuffer(cancel, deadline);
            if (deadline.hasExpired() && readBuffer_.size() < bytes)
                fail("NATS 读取消息体超时");
        }
        QByteArray out = readBuffer_.left(bytes);
        readBuffer_.remove(0, bytes);
        return out;
    }

    void writeWire(const QByteArray &data) {
        if (socket_.state() != QAbstractSocket::ConnectedState)
            fail("NATS 连接已断开");
        qint64 sent = 0;
        while (sent < data.size()) {
            const qint64 n = socket_.write(data.constData() + sent, data.size() - sent);
            if (n < 0)
                fail(quesail::trText(QStringLiteral("写入 NATS 请求失败：%1")).arg(socket_.errorString()));
            sent += n;
            if (!socket_.waitForBytesWritten(timeoutMs_))
                fail("写入 NATS 请求超时");
        }
    }

    void handleServerError(const QByteArray &line) {
        auto text = QString::fromUtf8(line.mid(4)).trimmed();
        if (text.startsWith('\'') && text.endsWith('\'') && text.size() >= 2)
            text = text.mid(1, text.size() - 2);
        fail(quesail::trText(QStringLiteral("NATS 服务端拒绝：%1")).arg(text));
    }

    void configureTls(const ConnectionProfile &profile) {
        QSslConfiguration cfg = QSslConfiguration::defaultConfiguration();
        cfg.setProtocol(QSsl::TlsV1_2OrLater);
        const bool verifyPeer = profile.ssl.verification != SslVerification::Encryption;
        cfg.setPeerVerifyMode(verifyPeer ? QSslSocket::VerifyPeer : QSslSocket::VerifyNone);
        if (!profile.ssl.caFile.isEmpty()) {
            const auto certs = QSslCertificate::fromPath(profile.ssl.caFile, QSsl::Pem);
            if (certs.isEmpty())
                fail("无法读取 NATS CA 证书");
            cfg.setCaCertificates(certs);
        }
        if (!profile.ssl.certificateFile.isEmpty()) {
            const auto certs = QSslCertificate::fromPath(profile.ssl.certificateFile, QSsl::Pem);
            QFile keyFile(profile.ssl.keyFile);
            if (certs.isEmpty() || !keyFile.open(QIODevice::ReadOnly) || keyFile.size() > 1024 * 1024)
                fail("无法读取 NATS 客户端证书或私钥");
            auto keyBytes = keyFile.readAll();
            QSslKey key(keyBytes, QSsl::Rsa, QSsl::Pem);
            if (key.isNull())
                key = QSslKey(keyBytes, QSsl::Ec, QSsl::Pem);
            keyBytes.fill('\0');
            if (key.isNull())
                fail("请选择 PEM 格式的 NATS 客户端私钥");
            cfg.setLocalCertificateChain(certs);
            cfg.setPrivateKey(key);
        }
        socket_.setSslConfiguration(cfg);
        if (!verifyPeer)
            socket_.ignoreSslErrors();
        const QString peerName = !profile.ssl.serverName.trimmed().isEmpty()
            ? profile.ssl.serverName.trimmed()
            : profile.host.trimmed();
        socket_.setPeerVerifyName(peerName);
    }

    QByteArray requestBytes(const QByteArray &subject, const QByteArray &payload, int waitMs,
                            const QVector<QPair<QByteArray, QByteArray>> &headers = {},
                            const Cancellation &cancel = cancellation()) {
        const quint64 sid = ++nextSid_;
        const QByteArray inbox = "_INBOX.quesail." + QUuid::createUuid().toByteArray(QUuid::Id128);
        QByteArray wire;
        wire.reserve(256 + payload.size());
        wire += "SUB " + inbox + ' ' + QByteArray::number(sid) + "\r\n";
        wire += "UNSUB " + QByteArray::number(sid) + " 1\r\n";
        if (headers.isEmpty()) {
            wire += "PUB " + sanitizeWireToken(subject) + ' ' + inbox + ' ' + QByteArray::number(payload.size()) + "\r\n";
            wire += payload;
            wire += "\r\n";
        } else {
            QByteArray headerBlock = "NATS/1.0\r\n";
            for (const auto &kv : headers)
                headerBlock += sanitizeWireToken(kv.first) + ": " + sanitizeWireToken(kv.second) + "\r\n";
            headerBlock += "\r\n";
            const qsizetype totalLen = headerBlock.size() + payload.size();
            wire += "HPUB " + sanitizeWireToken(subject) + ' ' + inbox + ' ' +
                    QByteArray::number(headerBlock.size()) + ' ' + QByteArray::number(totalLen) + "\r\n";
            wire += headerBlock;
            wire += payload;
            wire += "\r\n";
        }
        writeWire(wire);

        QDeadlineTimer deadline(qMax(100, waitMs));
        for (;;) {
            const QByteArray line = readLine(cancel, deadline);
            if (line == "PING") {
                writeWire("PONG\r\n");
                continue;
            }
            if (line == "PONG" || line == "+OK" || line.isEmpty())
                continue;
            if (line.startsWith("-ERR"))
                handleServerError(line);
            const bool isHmsg = line.startsWith("HMSG ");
            const bool isMsg = !isHmsg && line.startsWith("MSG ");
            if (!isMsg && !isHmsg)
                fail("NATS 响应帧格式无效");

            const QList<QByteArray> parts = line.split(' ');
            // MSG <subject> <sid> [<reply-to>] <#bytes>
            // HMSG <subject> <sid> [<reply-to>] <#header-bytes> <#total-bytes>
            bool ok = false;
            quint64 msgSid = 0;
            qsizetype headerBytes = 0;
            qsizetype totalBytes = 0;
            if (isMsg && (parts.size() == 4 || parts.size() == 5)) {
                msgSid = parts.at(2).toULongLong(&ok);
                if (!ok) fail("NATS MSG SID 无效");
                totalBytes = parts.last().toLongLong(&ok);
                if (!ok) fail("NATS MSG 字节长度无效");
            } else if (isHmsg && (parts.size() == 5 || parts.size() == 6)) {
                msgSid = parts.at(2).toULongLong(&ok);
                if (!ok) fail("NATS HMSG SID 无效");
                headerBytes = parts.at(parts.size() - 2).toLongLong(&ok);
                if (!ok || headerBytes < 0) fail("NATS HMSG 头部长度无效");
                totalBytes = parts.last().toLongLong(&ok);
                if (!ok || totalBytes < headerBytes) fail("NATS HMSG 总长度无效");
            } else {
                fail("NATS 消息头参数数量无效");
            }

            const QByteArray frame = readExact(totalBytes + 2, cancel, deadline);
            if (!frame.endsWith("\r\n"))
                fail("NATS 消息帧缺少结尾分隔符");
            if (msgSid != sid)
                continue;

            const QByteArray body = frame.mid(headerBytes, totalBytes - headerBytes);
            if (isHmsg && body.isEmpty()) {
                const QByteArray hdrs = frame.left(headerBytes);
                if (hdrs.contains("NATS/1.0 503"))
                    fail("NATS JetStream 未响应（可能未在服务端启用 JetStream）");
            }
            if (body.size() > 4 * 1024 * 1024)
                fail("JetStream 响应超过读取上限");
            return body;
        }
    }

    QJsonObject request(const QByteArray &subject, const QJsonObject &body = {},
                        const Cancellation &cancel = cancellation()) {
        const auto payload = body.isEmpty() ? QByteArray{} : QJsonDocument(body).toJson(QJsonDocument::Compact);
        const auto raw = requestBytes(subject, payload, timeoutMs_, {}, cancel);
        const auto doc = QJsonDocument::fromJson(raw);
        if (!doc.isObject())
            fail("JetStream 返回了无效的 JSON");
        const auto result = doc.object();
        if (result.contains(QStringLiteral("error"))) {
            const auto errObj = result.value(QStringLiteral("error")).toObject();
            fail(quesail::trText(QStringLiteral("JetStream 拒绝请求（%1）")).arg(errObj.value(QStringLiteral("err_code")).toInt()));
        }
        return result;
    }

    QJsonObject streamInfo(const QByteArray &streamName, const Cancellation &cancel) {
        const auto info = request(QByteArray("$JS.API.STREAM.INFO.") + streamName, {}, cancel);
        const auto actualName = info.value(QStringLiteral("config")).toObject().value(QStringLiteral("name")).toString();
        if (actualName != QString::fromUtf8(streamName))
            fail("服务端未确认指定的 JetStream Stream");
        return info;
    }

    void publish(const NatsMessageCommand &command, native::Collector &collector, const Cancellation &cancel) {
        const auto info = streamInfo(command.stream, cancel);
        const auto config = info.value(QStringLiteral("config")).toObject();
        const auto subjects = config.value(QStringLiteral("subjects")).toArray();
        bool captures = false;
        for (const auto &patternVal : subjects)
            captures |= natsSubjectMatches(patternVal.toString().toUtf8(), command.subject);
        const bool isMirror = config.contains(QStringLiteral("mirror")) && config.value(QStringLiteral("mirror")).isObject();
        const bool isSealed = config.value(QStringLiteral("sealed")).toBool();
        const bool noAck = config.value(QStringLiteral("no_ack")).toBool();
        const qint64 maxMsgSize = jsonInteger(config.value(QStringLiteral("max_msg_size")), -1);
        if (!captures || isMirror || isSealed || noAck)
            fail("此 Subject 不在允许发布并返回确认的 Stream 范围内");
        if (maxMsgSize > 0 && command.payload.size() > maxMsgSize)
            fail("消息超过 Stream 设置的尺寸限制");
        if (cancel->load())
            return;

        const QByteArray messageId = command.messageId.isEmpty()
            ? QUuid::createUuid().toByteArray(QUuid::Id128)
            : command.messageId;
        const QVector<QPair<QByteArray, QByteArray>> headers{
            {QByteArray("Nats-Msg-Id"), messageId},
            {QByteArray("Nats-Expected-Stream"), command.stream},
        };
        const QByteArray rawAck = requestBytes(command.subject, command.payload, timeoutMs_, headers, cancel);
        const auto ackDoc = QJsonDocument::fromJson(rawAck);
        const auto ack = ackDoc.object();
        const auto ackStream = ack.value(QStringLiteral("stream")).toString().toUtf8();
        const quint64 seq = quint64(jsonInteger(ack.value(QStringLiteral("seq")), 0));
        const bool duplicate = ack.value(QStringLiteral("duplicate")).toBool();
        auto &result = collector.result;
        if (!ackDoc.isObject() || ack.contains(QStringLiteral("error")) || ackStream != command.stream || !seq) {
            result.executionUnknown = true;
            const auto errDesc = ack.value(QStringLiteral("error")).toObject().value(QStringLiteral("description")).toString();
            const int errCode = ack.value(QStringLiteral("error")).toObject().value(QStringLiteral("err_code")).toInt();
            result.error = quesail::trText(QStringLiteral("JetStream 未确认写入，去重 ID %1。请核对后再尝试（%2，服务端错误 %3）。"))
                .arg(QString::fromLatin1(messageId), errDesc)
                .arg(errCode);
            return;
        }
        result.columns = QStringList{QStringLiteral("Stream"), QStringLiteral("Subject"),
                                     QStringLiteral("消息序号"), QStringLiteral("去重 ID"),
                                     QStringLiteral("重复投递")};
        result.affectedRows = duplicate ? 0 : 1;
        collector.add({QString::fromUtf8(command.stream), QString::fromUtf8(command.subject),
                       QString::number(seq), QString::fromLatin1(messageId), duplicate});
    }

    void readMessages(const NatsMessageCommand &command, native::Collector &collector, const Cancellation &cancel) {
        auto &result = collector.result;
        result.columns = QStringList{QStringLiteral("Stream 序号"), QStringLiteral("Subject"),
                                     QStringLiteral("发布时间"), QStringLiteral("头部"), QStringLiteral("消息体")};
        if (cancel->load())
            return;
        const auto info = streamInfo(command.stream, cancel);
        const auto state = info.value(QStringLiteral("state")).toObject();
        const bool follow = command.operation == NatsMessageCommand::Operation::Follow;
        const bool exact = !follow && command.sequence && command.count == 1 && command.subject.isEmpty();
        const quint64 firstSeq = quint64(qMax<qint64>(1, jsonInteger(state.value(QStringLiteral("first_seq")), 1)));
        const quint64 lastSeq = quint64(qMax<qint64>(0, jsonInteger(state.value(QStringLiteral("last_seq")), 0)));
        const auto maxSeq = std::numeric_limits<quint64>::max();
        if (follow && !command.sequence && lastSeq == maxSeq)
            return;
        quint64 sequence = command.sequence ? command.sequence : (follow ? lastSeq + 1 : firstSeq);
        const QByteArray filter = command.subject.isEmpty() ? QByteArray(">") : command.subject;
        const QByteArray endpoint = QByteArray("$JS.API.STREAM.MSG.GET.") + command.stream;
        const int count = qMin(command.count, collector.limits.maxRows);
        QDeadlineTimer deadline(command.seconds * 1000);
        const auto clip = [&](const QByteArray &value) {
            result.cellTruncated |= value.size() > collector.limits.maxCellBytes;
            return value.left(collector.limits.maxCellBytes);
        };
        while (!cancel->load() && (!follow || !deadline.hasExpired())) {
            if (!follow && sequence > lastSeq)
                break;
            const auto query = natsMessageGetBody(sequence, exact ? QByteArray{} : filter);
            const int wait = follow ? qMax(100, qMin(timeoutMs_, int(deadline.remainingTime()))) : timeoutMs_;
            auto message = parseNatsStoredMessage(requestBytes(endpoint, query, wait, {}, cancel));
            if (cancel->load())
                return;
            if (!message) {
                if (!follow)
                    break;
                for (int i = 0; i < 5 && !cancel->load() && !deadline.hasExpired(); ++i)
                    QThread::msleep(40);
                continue;
            }
            if (message->sequence < sequence || (exact && message->sequence != sequence) ||
                (!command.subject.isEmpty() && message->subject != command.subject))
                fail("JetStream 响应与请求的消息范围不一致");
            if (!follow && message->sequence > lastSeq)
                break;
            if (result.rows.size() >= count) {
                result.truncated = true;
                break;
            }
            if (!collector.add({QString::number(message->sequence), QString::fromUtf8(clip(message->subject)),
                                QString::fromUtf8(clip(message->time)), clip(message->headers), clip(message->body)}))
                break;
            if (exact || message->sequence == maxSeq)
                break;
            if (follow && result.rows.size() >= count) {
                result.truncated = true;
                break;
            }
            sequence = message->sequence + 1;
        }
    }

public:
    explicit NatsWireDatabase(const ConnectionProfile &profile)
        : timeoutMs_(1000 * qBound(1, profile.advanced.readTimeout ? profile.advanced.readTimeout : 3, 15)),
          readOnly_(profile.readOnly) {
        if (profile.proxy.type == ConnectionProxyType::None) {
            socket_.setProxy(QNetworkProxy::NoProxy);
        } else {
            validateConnectionProxy(profile);
            socket_.setProxy(QNetworkProxy(
                profile.proxy.type == ConnectionProxyType::Socks5 ? QNetworkProxy::Socks5Proxy : QNetworkProxy::HttpProxy,
                profile.proxy.host.trimmed(), quint16(profile.proxy.port),
                profile.proxy.user, profile.proxy.password));
        }
        auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        if (host.startsWith('[') && host.endsWith(']'))
            host = host.mid(1, host.size() - 2);
        const quint16 port = quint16(profile.transportPort ? profile.transportPort : (profile.port ? profile.port : 4222));
        if (host.trimmed().isEmpty())
            fail("NATS 服务地址无效");

        const int connectMs = 1000 * qBound(1, profile.advanced.connectTimeout, 30);
        socket_.connectToHost(host, port);
        if (!socket_.waitForConnected(connectMs))
            fail(quesail::trText(QStringLiteral("无法连接 NATS 服务：%1")).arg(socket_.errorString()));

        QDeadlineTimer connectDeadline(connectMs);
        const QByteArray infoLine = readLine(cancellation(), connectDeadline);
        if (!infoLine.startsWith("INFO "))
            fail("NATS 握手未收到 INFO 帧");
        const auto infoObj = QJsonDocument::fromJson(infoLine.mid(5)).object();
        serverId_ = infoObj.value(QStringLiteral("server_id")).toString();
        serverName_ = infoObj.value(QStringLiteral("server_name")).toString();
        serverVersion_ = infoObj.value(QStringLiteral("version")).toString();
        const bool serverTlsRequired = infoObj.value(QStringLiteral("tls_required")).toBool();
        if ((profile.tls || serverTlsRequired)) {
            configureTls(profile);
            socket_.startClientEncryption();
            if (!socket_.waitForEncrypted(connectMs))
                fail(quesail::trText(QStringLiteral("NATS TLS 握手失败：%1")).arg(socket_.errorString()));
        }

        QJsonObject connectObj{
            {QStringLiteral("verbose"), verbose_},
            {QStringLiteral("pedantic"), false},
            {QStringLiteral("tls_required"), profile.tls || serverTlsRequired},
            {QStringLiteral("name"), QStringLiteral("Quesail")},
            {QStringLiteral("lang"), QStringLiteral("cpp")},
            {QStringLiteral("version"), QStringLiteral("1")},
            {QStringLiteral("protocol"), 1},
            {QStringLiteral("headers"), true},
            {QStringLiteral("no_responders"), true},
        };
        if (!profile.user.isEmpty()) {
            connectObj.insert(QStringLiteral("user"), profile.user);
            connectObj.insert(QStringLiteral("pass"), profile.password);
        } else if (!profile.password.isEmpty()) {
            connectObj.insert(QStringLiteral("auth_token"), profile.password);
        }
        QByteArray handshake = "CONNECT " + QJsonDocument(connectObj).toJson(QJsonDocument::Compact) + "\r\nPING\r\n";
        writeWire(handshake);
        handshake.fill('\0');

        for (;;) {
            const QByteArray line = readLine(cancellation(), connectDeadline);
            if (line == "PONG")
                break;
            if (line.startsWith("-ERR"))
                handleServerError(line);
        }
        request(QByteArray("$JS.API.INFO"));
    }

    ~NatsWireDatabase() override {
        if (socket_.state() == QAbstractSocket::ConnectedState)
            socket_.disconnectFromHost();
    }

    bool healthy() const override { return socket_.state() == QAbstractSocket::ConnectedState; }
    QStringList tables() override { return {}; }
    QString serverVersion() override {
        return serverVersion_.isEmpty() ? QStringLiteral("JetStream") : serverVersion_;
    }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }

    QueryResult execute(const QString &script, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector out(limits);
        try {
            if (cancel->load()) {
                out.result.cancelled = true;
                return std::move(out.result);
            }
            if (script.size() > 2 * 1024 * 1024)
                fail("JetStream 命令超过长度上限");
            const auto document = QJsonDocument::fromJson(script.toUtf8());
            if (!document.isObject())
                fail("请输入 JetStream JSON 命令");
            const auto command = document.object();
            const auto op = command.value(QStringLiteral("operation")).toString();
            if (op == QStringLiteral("info")) {
                const auto info = request(QByteArray("$JS.API.INFO"), {}, cancel);
                out.result.columns = QStringList{
                    QStringLiteral("服务"), QStringLiteral("服务节点"), QStringLiteral("服务 ID"),
                    QStringLiteral("Streams"), QStringLiteral("Consumers"),
                    QStringLiteral("内存"), QStringLiteral("磁盘")};
                out.add({QStringLiteral("NATS JetStream"), serverName_, serverId_,
                         numberText(info.value(QStringLiteral("streams"))),
                         numberText(info.value(QStringLiteral("consumers"))),
                         numberText(info.value(QStringLiteral("memory"))),
                         numberText(info.value(QStringLiteral("storage")))});
            } else if (op == QStringLiteral("streams") || op == QStringLiteral("consumers")) {
                const bool consumers = op == QStringLiteral("consumers");
                const auto subject = consumers ? (QByteArray("$JS.API.CONSUMER.LIST.") + nameToken(command, "stream"))
                                               : QByteArray("$JS.API.STREAM.LIST");
                const auto offset = command.value(QStringLiteral("offset")).toInt();
                if (offset < 0)
                    fail("分页偏移量不可为负值");
                const auto list = request(subject, QJsonObject{{QStringLiteral("offset"), offset}}, cancel);
                out.result.columns = QStringList{
                    consumers ? QStringLiteral("Consumer") : QStringLiteral("Stream"),
                    consumers ? QStringLiteral("待消费") : QStringLiteral("消息数"),
                    consumers ? QStringLiteral("待确认") : QStringLiteral("字节")};
                const auto entries = list.value(consumers ? QStringLiteral("consumers") : QStringLiteral("streams")).toArray();
                for (const auto &item : entries) {
                    if (cancel->load())
                        break;
                    const auto value = item.toObject();
                    const auto state = consumers ? value : value.value(QStringLiteral("state")).toObject();
                    const auto name = consumers
                        ? value.value(QStringLiteral("name")).toString()
                        : value.value(QStringLiteral("config")).toObject().value(QStringLiteral("name")).toString();
                    if (!out.add({name,
                                  numberText(state.value(consumers ? QStringLiteral("num_pending") : QStringLiteral("messages"))),
                                  numberText(state.value(consumers ? QStringLiteral("num_ack_pending") : QStringLiteral("bytes")))}))
                        break;
                }
                out.result.truncated |= qint64(offset) + entries.size() < list.value(QStringLiteral("total")).toVariant().toLongLong();
            } else if (op == QStringLiteral("consumer")) {
                const auto streamName = nameToken(command, "stream");
                const auto consumer = nameToken(command, "consumer");
                const auto info = request(QByteArray("$JS.API.CONSUMER.INFO.") + streamName + '.' + consumer, {}, cancel);
                if (info.value(QStringLiteral("name")).toString() != QString::fromUtf8(consumer))
                    fail("JetStream Consumer 详情无效");
                out.result.columns = QStringList{QStringLiteral("Consumer"), QStringLiteral("待处理"),
                                                 QStringLiteral("待确认"), QStringLiteral("已投递至"),
                                                 QStringLiteral("已确认至"), QStringLiteral("重投递")};
                out.add({QString::fromUtf8(consumer),
                         numberText(info.value(QStringLiteral("num_pending"))),
                         numberText(info.value(QStringLiteral("num_ack_pending"))),
                         numberText(info.value(QStringLiteral("delivered")).toObject().value(QStringLiteral("stream_seq"))),
                         numberText(info.value(QStringLiteral("ack_floor")).toObject().value(QStringLiteral("stream_seq"))),
                         numberText(info.value(QStringLiteral("num_redelivered")))});
            } else if (op == QStringLiteral("preview") || op == QStringLiteral("publish") || op == QStringLiteral("follow")) {
                const auto operation = parseNatsMessageCommand(readOnly_, command);
                if (op == QStringLiteral("publish")) {
                    publish(operation, out, cancel);
                    out.result.cancelled = cancel->load() && !out.result.executionUnknown && out.result.columns.isEmpty();
                    return std::move(out.result);
                }
                readMessages(operation, out, cancel);
            } else {
                fail("支持 info、streams、consumers、consumer、preview、follow 和 publish。");
            }
            out.result.cancelled = cancel->load();
        } catch (const Cancelled &) {
            out.result.cancelled = true;
        } catch (const std::exception &error) {
            out.result.cancelled = cancel->load();
            if (!out.result.cancelled)
                out.result.error = QString::fromUtf8(error.what());
        }
        return std::move(out.result);
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        CatalogResult out;
        if (cancel->load()) {
            out.cancelled = true;
            return out;
        }
        auto node = parent;
        if (parent.kind == QStringLiteral("connection")) {
            node.kind = QStringLiteral("natsStreams");
            node.name = QStringLiteral("Streams");
            node.expandable = true;
            out.nodes << node;
            node.kind = QStringLiteral("natsInfo");
            node.name = QStringLiteral("服务信息");
            node.expandable = false;
            out.nodes << node;
            return out;
        }
        const bool streams = parent.kind == QStringLiteral("natsStreams");
        if (!streams && parent.kind != QStringLiteral("natsStream"))
            return out;
        QJsonObject command{{QStringLiteral("operation"), streams ? QStringLiteral("streams") : QStringLiteral("consumers")}};
        if (!streams)
            command.insert(QStringLiteral("stream"), parent.object);
        const auto result = execute(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact)), {}, cancel);
        out.error = result.error;
        out.cancelled = result.cancelled;
        out.truncated = result.truncated;
        for (const auto &row : result.rows) {
            node.kind = streams ? QStringLiteral("natsStream") : QStringLiteral("natsConsumer");
            node.name = row.value(0).toString();
            node.object = streams ? node.name : parent.object;
            node.detail = row.value(1).toString();
            node.expandable = streams;
            out.nodes << node;
        }
        return out;
    }
};
} // namespace

std::unique_ptr<Database> connectNatsWire(const ConnectionProfile &profile) {
    return std::make_unique<NatsWireDatabase>(profile);
}
} // namespace quesail
