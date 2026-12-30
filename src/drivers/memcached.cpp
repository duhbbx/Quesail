// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "memcached.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSslSocket>
#include <QUrl>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

bool isValidMemcachedKey(const QString &key) {
    if (key.isEmpty() || key.size() > 250) return false;
    for (const QChar ch : key) {
        if (ch.unicode() <= 0x20 || ch.unicode() == 0x7F) return false;
    }
    return true;
}

QByteArray boundedValueBytes(const QByteArray &raw, const QueryLimits &limits, bool &truncated) {
    if (raw.size() <= limits.maxCellBytes) return raw;
    truncated = true;
    return raw.left(limits.maxCellBytes);
}

class MemcachedDatabase final : public Database {
public:
    explicit MemcachedDatabase(const ConnectionProfile &profile)
        : profile_(profile),
          timeoutMs_(qMax(1000, profile.advanced.connectTimeout * 1000)) {
        host_ = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        port_ = profile.transportPort ? profile.transportPort : (profile.port ? profile.port : 11211);
        if (host_.trimmed().isEmpty())
            throw std::runtime_error("请输入有效的 Memcached 主机地址");
        ensureConnected();
        version_ = fetchVersion();
    }

    ~MemcachedDatabase() override {
        if (socket_.isOpen()) {
            socket_.write("quit\r\n");
            socket_.flush();
            socket_.disconnectFromHost();
        }
    }

    QString serverVersion() override { return version_; }

    bool healthy() const override { return socket_.state() == QAbstractSocket::ConnectedState; }

    QStringList tables() override {
        return QStringList{QStringLiteral("keys"), QStringLiteral("stats")};
    }

    QueryResult execute(const QString &command, QueryLimits limits, const Cancellation &cancel) override {
        QueryResult r;
        const QString trimmed = command.trimmed();
        if (trimmed.isEmpty()) {
            r.error = quesail::trText(QStringLiteral("请输入 Memcached 命令"));
            return r;
        }
        ensureConnected();
        if (cancel && cancel->load()) {
            r.cancelled = true;
            return r;
        }

        // JSON command support for KvBrowserPane integration.
        if (trimmed.startsWith(QLatin1Char('{'))) {
            return executeJsonCommand(trimmed, limits, cancel);
        }

        const QStringList parts = trimmed.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        const QString op = parts.at(0).toUpper();

        if (op == QLatin1String("VERSION")) {
            const QString ver = fetchVersion();
            r.columns = QStringList{QStringLiteral("version")};
            r.rows.append(QVector<QVariant>{ver});
            return r;
        }
        if (op == QLatin1String("STATS")) {
            const QString sub = parts.size() > 1 ? parts.at(1) : QString{};
            return runStats(sub, limits, cancel);
        }
        if (op == QLatin1String("KEYS")) {
            const QString prefix = parts.size() > 1 ? parts.at(1) : QString{};
            return runKeyScan(prefix, limits, cancel);
        }
        if (op == QLatin1String("GET") || op == QLatin1String("GETS")) {
            if (parts.size() < 2) {
                r.error = quesail::trText(QStringLiteral("用法：GET <key> [...]"));
                return r;
            }
            return runGet(parts.mid(1), op == QLatin1String("GETS"), limits, cancel);
        }
        if (op == QLatin1String("SET") || op == QLatin1String("ADD") || op == QLatin1String("REPLACE") ||
            op == QLatin1String("APPEND") || op == QLatin1String("PREPEND")) {
            if (parts.size() < 3) {
                r.error = quesail::trText(QStringLiteral("用法：%1 <key> <value> [exptime] [flags]")).arg(op);
                return r;
            }
            const QString key = parts.at(1);
            const QString value = trimmed.section(key, 1).trimmed();
            int exptime = 0;
            int flags = 0;
            if (parts.size() >= 4) {
                bool ok = false;
                const int maybeExp = parts.last().toInt(&ok);
                if (ok && parts.size() >= 4) {
                    exptime = maybeExp;
                }
            }
            return runStore(op, key, value.toUtf8(), exptime, flags);
        }
        if (op == QLatin1String("DELETE") || op == QLatin1String("DEL")) {
            if (parts.size() < 2) {
                r.error = quesail::trText(QStringLiteral("用法：DELETE <key>"));
                return r;
            }
            return runDelete(parts.at(1));
        }
        if (op == QLatin1String("INCR") || op == QLatin1String("DECR")) {
            if (parts.size() < 3) {
                r.error = quesail::trText(QStringLiteral("用法：%1 <key> <delta>")).arg(op);
                return r;
            }
            sendLine(QStringLiteral("%1 %2 %3").arg(op.toLower(), parts.at(1), parts.at(2)).toUtf8());
            const QString resp = readLine(cancel);
            r.columns = QStringList{QStringLiteral("result")};
            r.rows.append(QVector<QVariant>{resp});
            return r;
        }
        if (op == QLatin1String("TOUCH")) {
            if (parts.size() < 3) {
                r.error = quesail::trText(QStringLiteral("用法：TOUCH <key> <exptime>"));
                return r;
            }
            sendLine(QStringLiteral("touch %1 %2").arg(parts.at(1), parts.at(2)).toUtf8());
            const QString resp = readLine(cancel);
            r.columns = QStringList{QStringLiteral("result")};
            r.rows.append(QVector<QVariant>{resp});
            return r;
        }
        if (op == QLatin1String("FLUSH_ALL")) {
            sendLine("flush_all");
            const QString resp = readLine(cancel);
            r.columns = QStringList{QStringLiteral("result")};
            r.rows.append(QVector<QVariant>{resp});
            return r;
        }

        // Raw pass-through for single-line diagnostics.
        sendLine(trimmed.toUtf8());
        r.columns = QStringList{QStringLiteral("response")};
        r.rows.append(QVector<QVariant>{readLine(cancel)});
        return r;
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        CatalogResult out;
        if (parent.kind == QLatin1String("connection")) {
            CatalogNode keysNode = parent;
            keysNode.kind = QStringLiteral("keys");
            keysNode.name = quesail::trText(QStringLiteral("键列表"));
            keysNode.expandable = false;
            out.nodes.append(std::move(keysNode));

            CatalogNode statsNode = parent;
            statsNode.kind = QStringLiteral("stats");
            statsNode.name = quesail::trText(QStringLiteral("运行统计"));
            statsNode.expandable = false;
            out.nodes.append(std::move(statsNode));
        }
        Q_UNUSED(cancel);
        return out;
    }

private:
    ConnectionProfile profile_;
    QString host_;
    int port_ = 11211;
    int timeoutMs_ = 5000;
    QString version_;
    QSslSocket socket_;
    QByteArray buffer_;

    void ensureConnected() {
        if (socket_.state() == QAbstractSocket::ConnectedState) return;
        buffer_.clear();
        if (profile_.tls) {
            socket_.connectToHostEncrypted(host_, quint16(port_));
            if (!socket_.waitForEncrypted(timeoutMs_))
                throw std::runtime_error(socket_.errorString().toStdString());
        } else {
            socket_.connectToHost(host_, quint16(port_));
            if (!socket_.waitForConnected(timeoutMs_))
                throw std::runtime_error(socket_.errorString().toStdString());
        }
    }

    void sendLine(const QByteArray &line) {
        socket_.write(line + "\r\n");
        if (!socket_.waitForBytesWritten(timeoutMs_))
            throw std::runtime_error(socket_.errorString().toStdString());
    }

    QByteArray readExact(int length, const Cancellation &cancel) {
        QElapsedTimer timer;
        timer.start();
        while (buffer_.size() < length) {
            if (cancel && cancel->load()) return {};
            const int rem = qMax(50, timeoutMs_ - int(timer.elapsed()));
            if (timer.elapsed() >= timeoutMs_ || !socket_.waitForReadyRead(rem))
                throw std::runtime_error("读取 Memcached 响应超时");
            buffer_ += socket_.readAll();
        }
        const QByteArray chunk = buffer_.left(length);
        buffer_.remove(0, length);
        return chunk;
    }

    QString readLine(const Cancellation &cancel) {
        QElapsedTimer timer;
        timer.start();
        for (;;) {
            const int nl = buffer_.indexOf('\n');
            if (nl >= 0) {
                QByteArray line = buffer_.left(nl);
                buffer_.remove(0, nl + 1);
                if (line.endsWith('\r')) line.chop(1);
                return QString::fromUtf8(line);
            }
            if (cancel && cancel->load()) return {};
            const int rem = qMax(50, timeoutMs_ - int(timer.elapsed()));
            if (timer.elapsed() >= timeoutMs_ || !socket_.waitForReadyRead(rem))
                throw std::runtime_error("读取 Memcached 响应超时");
            buffer_ += socket_.readAll();
            if (buffer_.size() > 8 * 1024 * 1024)
                throw std::runtime_error("Memcached 响应超出大小上限");
        }
    }

    QString fetchVersion() {
        sendLine("version");
        const QString line = readLine({});
        if (line.startsWith(QStringLiteral("VERSION ")))
            return line.mid(8).trimmed();
        return line;
    }

    QueryResult runStats(const QString &sub, const QueryLimits &limits, const Cancellation &cancel) {
        QueryResult r;
        r.columns = QStringList{QStringLiteral("stat"), QStringLiteral("value")};
        sendLine(sub.isEmpty() ? QByteArrayLiteral("stats") : ("stats " + sub.toUtf8()));
        const int maxRows = qMax(1, limits.maxRows);
        while (true) {
            if (cancel && cancel->load()) {
                r.cancelled = true;
                break;
            }
            const QString line = readLine(cancel);
            if (line == QLatin1String("END") || line.isEmpty()) break;
            if (line.startsWith(QStringLiteral("ERROR"))) {
                r.error = line;
                break;
            }
            if (line.startsWith(QStringLiteral("STAT "))) {
                const QString rest = line.mid(5);
                const int sp = rest.indexOf(QLatin1Char(' '));
                const QString k = sp > 0 ? rest.left(sp) : rest;
                const QString v = sp > 0 ? rest.mid(sp + 1) : QString{};
                if (int(r.rows.size()) < maxRows)
                    r.rows.append(QVector<QVariant>{k, v});
                else
                    r.truncated = true;
            }
        }
        return r;
    }

    QueryResult runKeyScan(const QString &prefix, const QueryLimits &limits, const Cancellation &cancel) {
        QueryResult r;
        r.columns = QStringList{QStringLiteral("key"), QStringLiteral("exp"), QStringLiteral("size")};
        sendLine("lru_crawler metadump all");
        const int maxRows = qMax(1, limits.maxRows);
        while (true) {
            if (cancel && cancel->load()) {
                r.cancelled = true;
                break;
            }
            const QString line = readLine(cancel);
            if (line == QLatin1String("END") || line.isEmpty()) break;
            if (line.startsWith(QStringLiteral("ERROR")) || line.startsWith(QStringLiteral("BUSY"))) {
                r.error = line;
                break;
            }
            if (line.startsWith(QStringLiteral("key="))) {
                QString key, exp, size;
                for (const QString &part : line.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
                    if (part.startsWith(QStringLiteral("key=")))
                        key = QUrl::fromPercentEncoding(part.mid(4).toUtf8());
                    else if (part.startsWith(QStringLiteral("exp=")))
                        exp = part.mid(4);
                    else if (part.startsWith(QStringLiteral("size=")))
                        size = part.mid(5);
                }
                if (!prefix.isEmpty() && !key.startsWith(prefix)) continue;
                if (int(r.rows.size()) < maxRows)
                    r.rows.append(QVector<QVariant>{key, exp, size});
                else
                    r.truncated = true;
            }
        }
        return r;
    }

    QueryResult runGet(const QStringList &keys, bool withCas, const QueryLimits &limits, const Cancellation &cancel) {
        QueryResult r;
        r.columns = withCas
            ? QStringList{QStringLiteral("key"), QStringLiteral("value"), QStringLiteral("flags"), QStringLiteral("bytes"), QStringLiteral("cas")}
            : QStringList{QStringLiteral("key"), QStringLiteral("value"), QStringLiteral("flags"), QStringLiteral("bytes")};
        for (const QString &k : keys) {
            if (!isValidMemcachedKey(k)) {
                r.error = quesail::trText(QStringLiteral("无效的 Memcached 键名：%1")).arg(k);
                return r;
            }
        }
        sendLine((withCas ? QByteArrayLiteral("gets ") : QByteArrayLiteral("get ")) + keys.join(QLatin1Char(' ')).toUtf8());
        while (true) {
            if (cancel && cancel->load()) {
                r.cancelled = true;
                break;
            }
            const QString header = readLine(cancel);
            if (header == QLatin1String("END") || header.isEmpty()) break;
            if (header.startsWith(QStringLiteral("ERROR"))) {
                r.error = header;
                break;
            }
            if (header.startsWith(QStringLiteral("VALUE "))) {
                const QStringList hp = header.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if (hp.size() < 4) continue;
                const QString k = hp.at(1);
                const int flags = hp.at(2).toInt();
                const int nbytes = hp.at(3).toInt();
                const QString cas = hp.size() >= 5 ? hp.at(4) : QString{};
                if (nbytes < 0 || nbytes > 64 * 1024 * 1024) {
                    r.error = quesail::trText(QStringLiteral("Memcached 返回的值长度无效"));
                    break;
                }
                const QByteArray payload = readExact(nbytes, cancel);
                readExact(2, cancel); // CRLF
                bool cellTrunc = false;
                const QByteArray bounded = boundedValueBytes(payload, limits, cellTrunc);
                if (cellTrunc) r.cellTruncated = true;
                if (withCas)
                    r.rows.append(QVector<QVariant>{k, QString::fromUtf8(bounded), flags, nbytes, cas});
                else
                    r.rows.append(QVector<QVariant>{k, QString::fromUtf8(bounded), flags, nbytes});
            }
        }
        return r;
    }

    QueryResult runStore(const QString &op, const QString &key, const QByteArray &val, int exptime, int flags) {
        QueryResult r;
        if (!isValidMemcachedKey(key)) {
            r.error = quesail::trText(QStringLiteral("无效的 Memcached 键名：%1")).arg(key);
            return r;
        }
        const QByteArray cmd = QStringLiteral("%1 %2 %3 %4 %5")
                                   .arg(op.toLower(), key)
                                   .arg(flags)
                                   .arg(exptime)
                                   .arg(val.size())
                                   .toUtf8();
        socket_.write(cmd + "\r\n" + val + "\r\n");
        if (!socket_.waitForBytesWritten(timeoutMs_))
            throw std::runtime_error(socket_.errorString().toStdString());
        const QString resp = readLine({});
        r.columns = QStringList{QStringLiteral("result")};
        r.rows.append(QVector<QVariant>{resp});
        if (resp.startsWith(QStringLiteral("ERROR")) || resp.startsWith(QStringLiteral("CLIENT_ERROR")) ||
            resp.startsWith(QStringLiteral("SERVER_ERROR"))) {
            r.error = resp;
        }
        return r;
    }

    QueryResult runDelete(const QString &key) {
        QueryResult r;
        if (!isValidMemcachedKey(key)) {
            r.error = quesail::trText(QStringLiteral("无效的 Memcached 键名：%1")).arg(key);
            return r;
        }
        sendLine("delete " + key.toUtf8());
        const QString resp = readLine({});
        r.columns = QStringList{QStringLiteral("result")};
        r.rows.append(QVector<QVariant>{resp});
        return r;
    }

    QueryResult executeJsonCommand(const QString &jsonText, QueryLimits limits, const Cancellation &cancel) {
        const QJsonObject obj = QJsonDocument::fromJson(jsonText.toUtf8()).object();
        const QString op = obj.value(QStringLiteral("operation")).toString().trimmed().toLower();
        if (op == QLatin1String("list")) {
            return runKeyScan(obj.value(QStringLiteral("prefix")).toString(), limits, cancel);
        }
        if (op == QLatin1String("get")) {
            return runGet(QStringList{obj.value(QStringLiteral("key")).toString()}, false, limits, cancel);
        }
        if (op == QLatin1String("put") || op == QLatin1String("set")) {
            return runStore(QStringLiteral("SET"), obj.value(QStringLiteral("key")).toString(),
                            obj.value(QStringLiteral("value")).toString().toUtf8(),
                            obj.value(QStringLiteral("exptime")).toInt(0), 0);
        }
        if (op == QLatin1String("delete")) {
            return runDelete(obj.value(QStringLiteral("key")).toString());
        }
        if (op == QLatin1String("stats")) {
            return runStats({}, limits, cancel);
        }
        QueryResult r;
        r.error = quesail::trText(QStringLiteral("不支持的 Memcached 操作：%1")).arg(op);
        return r;
    }
};

} // namespace

std::unique_ptr<Database> connectMemcached(const ConnectionProfile &profile) {
    return std::make_unique<MemcachedDatabase>(profile);
}

} // namespace quesail
