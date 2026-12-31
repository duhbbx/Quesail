// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/driver_host_client.hpp"

#include "driver_host_protocol.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QProcessEnvironment>

#include <stdexcept>

namespace quesail {
namespace {

QString hostBinaryName() {
#ifdef Q_OS_WIN
    return QStringLiteral("quesail-driver-host.exe");
#else
    return QStringLiteral("quesail-driver-host");
#endif
}

QProcessEnvironment buildChildEnvironment(const QStringList &pluginDirs,
                                          const QMap<QString, QString> &extraEnv) {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (!pluginDirs.isEmpty())
        env.insert(QStringLiteral("QUESAIL_DRIVER_PLUGINS_DIR"), pluginDirs.first());
    for (auto it = extraEnv.constBegin(); it != extraEnv.constEnd(); ++it)
        env.insert(it.key(), it.value());
    return env;
}

QStringList buildChildArgs(const QStringList &pluginDirs) {
    QStringList args;
    for (const QString &dir : pluginDirs) {
        if (!dir.trimmed().isEmpty()) {
            args.push_back(QStringLiteral("--plugin-dir"));
            args.push_back(dir);
        }
    }
    return args;
}

class DriverHostSession final {
public:
    DriverHostSession(QString exePath,
                      QStringList pluginDirs,
                      QMap<QString, QString> extraEnv,
                      int timeoutMs)
        : exePath_(std::move(exePath)),
          pluginDirs_(std::move(pluginDirs)),
          extraEnv_(std::move(extraEnv)),
          timeoutMs_(timeoutMs > 0 ? timeoutMs : 30000) {}

    ~DriverHostSession() { closeAndStop(); }

    void start() {
        QMutexLocker locker(&mutex_);
        process_.setProcessEnvironment(buildChildEnvironment(pluginDirs_, extraEnv_));
        process_.start(exePath_, buildChildArgs(pluginDirs_), QIODevice::ReadWrite);
        if (!process_.waitForStarted(timeoutMs_)) {
            throw std::runtime_error(
                trText(QStringLiteral("无法启动驱动隔离宿主进程 %1：%2"))
                    .arg(exePath_, process_.errorString())
                    .toUtf8()
                    .constData());
        }
    }

    QJsonObject request(const QString &method,
                        const QJsonObject &params,
                        const Cancellation &cancel = {},
                        int overrideTimeoutMs = 0) {
        QMutexLocker locker(&mutex_);
        if (process_.state() != QProcess::Running) {
            throw std::runtime_error(
                trText(QStringLiteral("驱动隔离宿主进程已退出")).toUtf8().constData());
        }

        const qint64 id = ++nextId_;
        QJsonObject req;
        req.insert(QStringLiteral("id"), QString::number(id));
        req.insert(QStringLiteral("method"), method);
        req.insert(QStringLiteral("params"), params);

        QByteArray frame = QJsonDocument(req).toJson(QJsonDocument::Compact);
        frame.append('\n');
        if (process_.write(frame) != frame.size() || !process_.waitForBytesWritten(timeoutMs_)) {
            throw std::runtime_error(
                trText(QStringLiteral("向驱动隔离宿主写入请求失败：%1"))
                    .arg(process_.errorString())
                    .toUtf8()
                    .constData());
        }

        const int budget = overrideTimeoutMs > 0 ? overrideTimeoutMs : timeoutMs_;
        QDeadlineTimer deadline(budget);
        while (true) {
            if (cancel && cancel->load()) {
                QJsonObject out;
                out.insert(QStringLiteral("cancelled"), true);
                return out;
            }
            const int newline = stdoutBuf_.indexOf('\n');
            if (newline >= 0) {
                const QByteArray line = stdoutBuf_.left(newline).trimmed();
                stdoutBuf_.remove(0, newline + 1);
                if (line.isEmpty())
                    continue;
                QJsonParseError err;
                const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
                if (err.error != QJsonParseError::NoError || !doc.isObject()) {
                    throw std::runtime_error(
                        trText(QStringLiteral("驱动隔离宿主返回了无效 JSON：%1"))
                            .arg(err.errorString())
                            .toUtf8()
                            .constData());
                }
                return doc.object();
            }
            if (deadline.hasExpired()) {
                throw std::runtime_error(
                    trText(QStringLiteral("驱动隔离宿主请求超时：%1")).arg(method).toUtf8().constData());
            }
            const int remaining = int(qMin<qint64>(200, deadline.remainingTime()));
            if (!process_.waitForReadyRead(remaining > 0 ? remaining : 50)) {
                if (process_.state() != QProcess::Running) {
                    const QByteArray tail = process_.readAllStandardOutput();
                    if (!tail.isEmpty()) {
                        stdoutBuf_.append(tail);
                        if (stdoutBuf_.indexOf('\n') >= 0)
                            continue;
                    }
                    const QString stderrText = QString::fromUtf8(process_.readAllStandardError()).trimmed();
                    const QString detail = stderrText.isEmpty()
                        ? trText(QStringLiteral("退出码 %1")).arg(process_.exitCode())
                        : stderrText;
                    throw std::runtime_error(
                        trText(QStringLiteral("驱动隔离宿主进程异常退出：%1")).arg(detail).toUtf8().constData());
                }
            } else {
                stdoutBuf_.append(process_.readAllStandardOutput());
            }
        }
    }

    void closeAndStop() {
        QMutexLocker locker(&mutex_);
        if (process_.state() == QProcess::Running) {
            QJsonObject req;
            req.insert(QStringLiteral("id"), QString::number(++nextId_));
            req.insert(QStringLiteral("method"), QStringLiteral("host.close"));
            req.insert(QStringLiteral("params"), QJsonObject{});
            QByteArray frame = QJsonDocument(req).toJson(QJsonDocument::Compact);
            frame.append('\n');
            process_.write(frame);
            process_.waitForBytesWritten(500);
            process_.closeWriteChannel();
            if (!process_.waitForFinished(1500)) {
                process_.kill();
                process_.waitForFinished(1000);
            }
        }
    }

private:
    QMutex mutex_;
    QString exePath_;
    QStringList pluginDirs_;
    QMap<QString, QString> extraEnv_;
    int timeoutMs_ = 30000;
    QProcess process_;
    QByteArray stdoutBuf_;
    qint64 nextId_ = 0;
};

class DriverHostDatabase final : public Database {
public:
    DriverHostDatabase(std::shared_ptr<DriverHostSession> session,
                       QString sessionId,
                       QString serverVersion,
                       qint64 childPid)
        : session_(std::move(session)),
          sessionId_(std::move(sessionId)),
          serverVersion_(std::move(serverVersion)),
          childPid_(childPid) {}

    ~DriverHostDatabase() override {
        if (session_)
            session_->closeAndStop();
    }

    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }

    QueryResult executeBound(const QString &sql,
                             const QVector<QVariant> &params,
                             QueryLimits limits,
                             const Cancellation &cancel) override {
        if (cancel && cancel->load()) {
            QueryResult r;
            r.cancelled = true;
            return r;
        }
        QJsonObject req;
        req.insert(QStringLiteral("sessionId"), sessionId_);
        req.insert(QStringLiteral("sql"), sql);
        req.insert(QStringLiteral("limits"), driver_host_protocol::encodeLimits(limits));
        QJsonArray jparams;
        for (const QVariant &p : params)
            jparams.append(driver_host_protocol::encodeVariant(p));
        req.insert(QStringLiteral("params"), jparams);
        req.insert(QStringLiteral("definitionMode"), definitionMode_);

        const QJsonObject reply = session_->request(QStringLiteral("host.execute"), req, cancel);
        if (reply.value(QStringLiteral("cancelled")).toBool(false)) {
            QueryResult r;
            r.cancelled = true;
            return r;
        }
        if (!reply.value(QStringLiteral("ok")).toBool(false)) {
            const QString err = reply.value(QStringLiteral("error")).toString(
                trText(QStringLiteral("驱动隔离宿主执行失败")));
            throw std::runtime_error(err.toUtf8().constData());
        }
        return driver_host_protocol::decodeQueryResult(
            reply.value(QStringLiteral("result")).toObject(), limits);
    }

    QueryResult transaction(TransactionAction action, const Cancellation &cancel) override {
        QJsonObject req;
        req.insert(QStringLiteral("sessionId"), sessionId_);
        req.insert(QStringLiteral("action"), int(action));
        const QJsonObject reply = session_->request(QStringLiteral("host.transaction"), req, cancel);
        if (!reply.value(QStringLiteral("ok")).toBool(false)) {
            throw std::runtime_error(
                reply.value(QStringLiteral("error")).toString().toUtf8().constData());
        }
        return driver_host_protocol::decodeQueryResult(
            reply.value(QStringLiteral("result")).toObject(), QueryLimits{});
    }

    bool healthy() const override {
        try {
            QJsonObject req;
            req.insert(QStringLiteral("sessionId"), sessionId_);
            const QJsonObject reply = session_->request(QStringLiteral("host.healthy"), req);
            return reply.value(QStringLiteral("ok")).toBool(false) &&
                   reply.value(QStringLiteral("healthy")).toBool(false);
        } catch (...) {
            return false;
        }
    }

    QStringList tables() override {
        QJsonObject req;
        req.insert(QStringLiteral("sessionId"), sessionId_);
        const QJsonObject reply = session_->request(QStringLiteral("host.tables"), req);
        if (!reply.value(QStringLiteral("ok")).toBool(false)) {
            throw std::runtime_error(
                reply.value(QStringLiteral("error")).toString().toUtf8().constData());
        }
        QStringList out;
        const QJsonArray arr = reply.value(QStringLiteral("tables")).toArray();
        for (int i = 0; i < int(arr.size()); ++i)
            out.push_back(arr.at(i).toString());
        return out;
    }

    QString serverVersion() override { return serverVersion_; }

    qint64 childPid() const { return childPid_; }

private:
    std::shared_ptr<DriverHostSession> session_;
    QString sessionId_;
    QString serverVersion_;
    qint64 childPid_ = 0;
};

} // namespace

QString findDriverHostExecutable() {
    const QString env = qEnvironmentVariable("QUESAIL_DRIVER_HOST_EXECUTABLE").trimmed();
    if (!env.isEmpty() && QFileInfo::exists(env))
        return QFileInfo(env).absoluteFilePath();

    const QString name = hostBinaryName();
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        const QDir dir(appDir);
        const QStringList candidates{
            dir.filePath(name),
            dir.filePath(QStringLiteral("../MacOS/") + name),
            dir.filePath(QStringLiteral("../") + name),
            dir.filePath(QStringLiteral("../../../") + name),
        };
        for (const QString &candidate : candidates) {
            const QFileInfo info(candidate);
            if (info.isFile() && info.isExecutable())
                return info.absoluteFilePath();
        }
    }
    return {};
}

OutOfProcessDriverHost::OutOfProcessDriverHost(QString hostExecutablePath,
                                               QSet<DatabaseKind> supportedKinds)
    : hostExecutablePath_(std::move(hostExecutablePath)),
      supportedKinds_(std::move(supportedKinds)) {}

QString OutOfProcessDriverHost::hostId() const {
    return QStringLiteral("quesail-driver-host");
}

bool OutOfProcessDriverHost::supports(DatabaseKind kind) const {
    return supportedKinds_.isEmpty() || supportedKinds_.contains(kind);
}

bool OutOfProcessDriverHost::isOutOfProcess() const {
    return true;
}

QString OutOfProcessDriverHost::hostExecutablePath() const {
    return hostExecutablePath_.isEmpty() ? findDriverHostExecutable() : hostExecutablePath_;
}

void OutOfProcessDriverHost::setPluginSearchDirectories(const QStringList &dirs) {
    pluginSearchDirs_ = dirs;
}

void OutOfProcessDriverHost::setExtraEnvironment(const QMap<QString, QString> &env) {
    extraEnv_ = env;
}

void OutOfProcessDriverHost::setRequestTimeoutMs(int timeoutMs) {
    if (timeoutMs > 0)
        requestTimeoutMs_ = timeoutMs;
}

DriverHostPingInfo OutOfProcessDriverHost::ping(int timeoutMs) const {
    DriverHostPingInfo info;
    const QString exe = hostExecutablePath();
    if (exe.isEmpty()) {
        info.error = trText(QStringLiteral("找不到 quesail-driver-host 可执行文件"));
        return info;
    }
    try {
        DriverHostSession session(exe, pluginSearchDirs_, extraEnv_, timeoutMs);
        session.start();
        const QJsonObject reply = session.request(QStringLiteral("host.ping"), QJsonObject{}, {}, timeoutMs);
        info.ok = reply.value(QStringLiteral("ok")).toBool(false);
        info.pid = driver_host_protocol::jsonLongLong(reply.value(QStringLiteral("pid")), 0);
        info.abiVersion = reply.value(QStringLiteral("abiVersion")).toInt(0);
        const QJsonArray loaded = reply.value(QStringLiteral("loadedPlugins")).toArray();
        for (int i = 0; i < int(loaded.size()); ++i)
            info.loadedPlugins.push_back(loaded.at(i).toString());
        const QJsonArray avail = reply.value(QStringLiteral("availablePlugins")).toArray();
        for (int i = 0; i < int(avail.size()); ++i)
            info.availablePlugins.push_back(avail.at(i).toString());
        info.error = reply.value(QStringLiteral("error")).toString();
        session.closeAndStop();
    } catch (const std::exception &e) {
        info.ok = false;
        info.error = QString::fromUtf8(e.what());
    }
    return info;
}

std::unique_ptr<Database> OutOfProcessDriverHost::openSession(
    const ConnectionProfile &profile,
    const std::function<std::unique_ptr<Database>()> &) {
    const QString exe = hostExecutablePath();
    if (exe.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("找不到 quesail-driver-host 可执行文件")).toUtf8().constData());
    }

    auto session = std::make_shared<DriverHostSession>(
        exe, pluginSearchDirs_, extraEnv_, requestTimeoutMs_);
    session->start();

    QJsonObject params;
    params.insert(QStringLiteral("profile"), driver_host_protocol::encodeProfile(profile));
    const QJsonObject reply = session->request(QStringLiteral("host.open"), params);
    if (!reply.value(QStringLiteral("ok")).toBool(false)) {
        const QString err = driver_host_protocol::redactSecret(
            reply.value(QStringLiteral("error")).toString(
                trText(QStringLiteral("驱动隔离宿主打开连接失败"))),
            profile.password);
        throw std::runtime_error(err.toUtf8().constData());
    }

    const QString sessionId = reply.value(QStringLiteral("sessionId")).toString();
    const QString serverVersion = reply.value(QStringLiteral("serverVersion")).toString();
    const qint64 pid = driver_host_protocol::jsonLongLong(reply.value(QStringLiteral("pid")), 0);
    return std::make_unique<DriverHostDatabase>(std::move(session), sessionId, serverVersion, pid);
}

} // namespace quesail
