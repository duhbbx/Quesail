#include "worker_transport.hpp"
#include "collector.hpp"
#include "quesail/i18n.hpp"

#include <QDeadlineTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <limits>

namespace quesail::native {
namespace {
constexpr int maxWorkerRequestBytes = 8 * 1024 * 1024;
constexpr int maxWorkerReplyBytes = 24 * 1024 * 1024;
constexpr int maxWorkerStderrBytes = 4096;

struct WorkerInterrupted {};
} // namespace

WorkerProcessSession::WorkerProcessSession(DriverPackage package, QString driverLabel)
    : package_(package), driverLabel_(std::move(driverLabel)) {}

WorkerProcessSession::~WorkerProcessSession() {
    if (process_.state() != QProcess::NotRunning) {
        process_.closeWriteChannel();
        if (!process_.waitForFinished(400))
            stop();
    }
}

void WorkerProcessSession::stop() {
    if (process_.state() == QProcess::NotRunning)
        return;
    process_.kill();
    process_.waitForFinished(1000);
    stdoutBuffer_.clear();
}

bool WorkerProcessSession::running() const {
    return process_.state() == QProcess::Running;
}

void WorkerProcessSession::drainStderr() {
    if (process_.bytesAvailable() == 0 && process_.state() == QProcess::NotRunning) {
        // Still drain any remaining buffered stderr below.
    }
    const QByteArray chunk = process_.readAllStandardError();
    if (!chunk.isEmpty()) {
        stderrBuffer_ += chunk;
        if (stderrBuffer_.size() > maxWorkerStderrBytes)
            stderrBuffer_ = stderrBuffer_.right(maxWorkerStderrBytes);
    }
}

QString WorkerProcessSession::recentStderr() const {
    return QString::fromUtf8(stderrBuffer_).trimmed();
}

void WorkerProcessSession::start(const QJsonObject &openRequest, int connectTimeoutMs, QString *versionOut) {
    const QString path = workerExecutablePath(package_);
    if (path.isEmpty())
        fail(quesail::trText(QStringLiteral("未安装 %1 独立驱动组件，请在「工具 → 驱动与运行时」下载安装。")).arg(driverLabel_));

    stdoutBuffer_.clear();
    stderrBuffer_.clear();
    process_.start(path, QStringList{});
    if (!process_.waitForStarted(qBound(1000, connectTimeoutMs, 60000)))
        fail(quesail::trText(QStringLiteral("无法启动 %1 驱动进程：%2")).arg(driverLabel_, process_.errorString()));

    try {
        const auto ready = request(openRequest, cancellation(), qBound(1000, connectTimeoutMs, 120000));
        const auto error = ready.value(QStringLiteral("error")).toString();
        if (!error.isEmpty())
            fail(error);
        if (versionOut)
            *versionOut = ready.value(QStringLiteral("version")).toString();
    } catch (...) {
        stop();
        throw;
    }
}

QJsonObject WorkerProcessSession::request(const QJsonObject &payload, const Cancellation &cancel, int timeoutMs) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已取消");
    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact) + '\n';
    if (data.size() >= maxWorkerRequestBytes) {
        data.fill('\0');
        fail(quesail::trText(QStringLiteral("%1 请求大小超出上限")).arg(driverLabel_));
    }
    const qint64 expected = data.size();
    const qint64 written = (process_.state() == QProcess::Running) ? process_.write(data) : -1;
    data.fill('\0');
    if (written != expected) {
        drainStderr();
        const QString errTail = recentStderr();
        stop();
        fail(errTail.isEmpty()
                 ? quesail::trText(QStringLiteral("%1 驱动进程已断开")).arg(driverLabel_)
                 : quesail::trText(QStringLiteral("%1 驱动进程已断开：%2")).arg(driverLabel_, errTail));
    }

    const QDeadlineTimer deadline(qMax(100, timeoutMs));
    while (!deadline.hasExpired()) {
        if (cancel && cancel->load()) {
            stop();
            throw std::runtime_error("操作已取消");
        }
        drainStderr();
        stdoutBuffer_ += process_.readAllStandardOutput();
        if (stdoutBuffer_.size() > maxWorkerReplyBytes) {
            stop();
            fail(quesail::trText(QStringLiteral("%1 驱动响应超过大小上限")).arg(driverLabel_));
        }
        const int newline = stdoutBuffer_.indexOf('\n');
        if (newline >= 0) {
            const QByteArray line = stdoutBuffer_.left(newline).trimmed();
            stdoutBuffer_.remove(0, newline + 1);
            const auto document = QJsonDocument::fromJson(line);
            if (!document.isObject()) {
                stop();
                fail(quesail::trText(QStringLiteral("%1 驱动返回了无效的响应格式")).arg(driverLabel_));
            }
            return document.object();
        }
        if (process_.state() == QProcess::NotRunning)
            break;
        process_.waitForReadyRead(int(qMin<qint64>(40, deadline.remainingTime())));
    }
    drainStderr();
    stdoutBuffer_ += process_.readAllStandardOutput();
    const int newline = stdoutBuffer_.indexOf('\n');
    if (newline >= 0) {
        const QByteArray line = stdoutBuffer_.left(newline).trimmed();
        stdoutBuffer_.remove(0, newline + 1);
        const auto document = QJsonDocument::fromJson(line);
        if (document.isObject())
            return document.object();
    }
    const QString errTail = recentStderr();
    const bool timedOut = deadline.hasExpired() && process_.state() == QProcess::Running;
    stop();
    if (timedOut)
        fail(quesail::trText(QStringLiteral("%1 请求超时")).arg(driverLabel_));
    fail(errTail.isEmpty()
             ? quesail::trText(QStringLiteral("%1 驱动工作进程异常退出")).arg(driverLabel_)
             : quesail::trText(QStringLiteral("%1 驱动工作进程异常退出：%2")).arg(driverLabel_, errTail));
}

QVariant WorkerProcessSession::decodeCell(const QJsonValue &cell, const QString &driverLabel) {
    if (cell.isBool() || cell.isString() || cell.isNull() || cell.isUndefined())
        return cell.isUndefined() ? QVariant{} : cell.toVariant();
    if (cell.isDouble())
        return cell.toDouble();
    if (cell.isObject()) {
        const auto tagged = cell.toObject();
        bool valid = false;
        if (tagged.contains(QStringLiteral("integer"))) {
            const auto value = tagged.value(QStringLiteral("integer")).toString().toLongLong(&valid);
            if (valid)
                return QVariant::fromValue<qlonglong>(value);
        }
        if (tagged.contains(QStringLiteral("uinteger"))) {
            const auto value = tagged.value(QStringLiteral("uinteger")).toString().toULongLong(&valid);
            if (valid)
                return QVariant::fromValue<qulonglong>(value);
        }
        if (tagged.contains(QStringLiteral("real"))) {
            const auto text = tagged.value(QStringLiteral("real")).toString();
            const auto value = text.toDouble(&valid);
            if (valid)
                return value;
            if (text == QStringLiteral("NaN"))
                return std::numeric_limits<double>::quiet_NaN();
            if (text == QStringLiteral("+Inf"))
                return std::numeric_limits<double>::infinity();
            if (text == QStringLiteral("-Inf"))
                return -std::numeric_limits<double>::infinity();
        }
        if (tagged.contains(QStringLiteral("bytes"))) {
            const auto encoded = tagged.value(QStringLiteral("bytes")).toString().toLatin1();
            const auto bytes = QByteArray::fromBase64(encoded);
            if (bytes.toBase64() == encoded)
                return bytes;
        }
    }
    fail(quesail::trText(QStringLiteral("%1 驱动返回了无效的单元格值")).arg(driverLabel));
}

QJsonValue WorkerProcessSession::encodeVariant(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue::Null;
    switch (value.userType()) {
    case QMetaType::Bool:
        return value.toBool();
    case QMetaType::Int:
    case QMetaType::LongLong:
        return QJsonObject{{QStringLiteral("integer"), QString::number(value.toLongLong())}};
    case QMetaType::UInt:
    case QMetaType::ULongLong:
        return QJsonObject{{QStringLiteral("uinteger"), QString::number(value.toULongLong())}};
    case QMetaType::Double:
    case QMetaType::Float:
        return value.toDouble();
    case QMetaType::QByteArray:
        return QJsonObject{{QStringLiteral("bytes"), QString::fromLatin1(value.toByteArray().toBase64())}};
    default:
        return value.toString();
    }
}

} // namespace quesail::native
