#include "worker_transport.hpp"
#include "collector.hpp"
#include "quesail/component_manifest.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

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
    setRegisteredActive(false);
}

void WorkerProcessSession::setRegisteredActive(bool active) {
    if (registeredActive_ == active)
        return;
    registeredActive_ = active;
    recordActiveWorkerProcessDelta(package_, active ? 1 : -1);
}

void WorkerProcessSession::stop() {
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(1000);
    }
    setRegisteredActive(false);
    stdoutBuffer_.clear();
}

bool WorkerProcessSession::running() const {
    return process_.state() == QProcess::Running;
}

bool WorkerProcessSession::hasCapability(const QString &capability) const {
    return capabilities_.contains(capability);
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

void WorkerProcessSession::start(const QJsonObject &openRequest, int connectTimeoutMs, QString *versionOut,
                                 QJsonObject *openReplyOut) {
    const QString path = workerExecutablePath(package_);
    if (path.isEmpty())
        fail(quesail::trText(QStringLiteral("未安装 %1 独立驱动组件，请在「工具 → 驱动与运行时」下载安装。")).arg(driverLabel_));

    stdoutBuffer_.clear();
    stderrBuffer_.clear();
    protocolVersion_ = 0;
    workerVersion_.clear();
    capabilities_.clear();
    process_.start(path, QStringList{});
    if (!process_.waitForStarted(qBound(1000, connectTimeoutMs, 60000)))
        fail(quesail::trText(QStringLiteral("无法启动 %1 驱动进程：%2")).arg(driverLabel_, process_.errorString()));
    setRegisteredActive(true);

    try {
        const auto ready = request(openRequest, cancellation(), qBound(1000, connectTimeoutMs, 120000));
        const auto error = ready.value(QStringLiteral("error")).toString();
        if (!error.isEmpty())
            fail(error);
        protocolVersion_ = ready.value(QStringLiteral("protocolVersion")).toInt(0);
        workerVersion_ = ready.value(QStringLiteral("workerVersion")).toString().trimmed();
        const auto caps = ready.value(QStringLiteral("capabilities")).toArray();
        for (int i = 0; i < int(caps.size()); ++i) {
            const QString c = caps.at(i).toString().trimmed();
            if (!c.isEmpty())
                capabilities_ << c;
        }
        const auto spec = workerProtocolSpec(package_);
        if (protocolVersion_ < spec.minProtocolVersion) {
            fail(quesail::trText(QStringLiteral("%1 独立驱动组件协议版本过旧（当前 v%2，要求 v%3），请在「工具 → 驱动与运行时」更新组件。"))
                     .arg(driverLabel_)
                     .arg(protocolVersion_)
                     .arg(spec.minProtocolVersion));
        }
        if (protocolVersion_ > spec.targetProtocolVersion) {
            fail(quesail::trText(QStringLiteral("%1 独立驱动组件协议版本过高（当前 v%2，当前主程序支持 v%3），请更新 Quesail 主程序或重新安装匹配组件。"))
                     .arg(driverLabel_)
                     .arg(protocolVersion_)
                     .arg(spec.targetProtocolVersion));
        }
        if (versionOut)
            *versionOut = ready.value(QStringLiteral("version")).toString();
        if (openReplyOut)
            *openReplyOut = ready;
    } catch (...) {
        stop();
        throw;
    }
}

QJsonObject WorkerProcessSession::request(const QJsonObject &payload, const Cancellation &cancel, int timeoutMs,
                                         bool softCancel, const ProgressCallback &onProgress) {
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
    bool cancelSent = false;
    QDeadlineTimer cancelGrace;
    while (!deadline.hasExpired()) {
        if (cancel && cancel->load()) {
            if (!softCancel) {
                stop();
                throw std::runtime_error("操作已取消");
            }
            if (!cancelSent) {
                cancelSent = true;
                cancelGrace = QDeadlineTimer(2000);
                if (process_.state() == QProcess::Running) {
                    const QByteArray cancelMsg = QByteArrayLiteral("{\"operation\":\"cancel\"}\n");
                    process_.write(cancelMsg);
                    process_.waitForBytesWritten(200);
                }
            } else if (cancelGrace.hasExpired()) {
                stop();
                throw std::runtime_error("操作已取消");
            }
        }
        drainStderr();
        stdoutBuffer_ += process_.readAllStandardOutput();
        if (stdoutBuffer_.size() > maxWorkerReplyBytes) {
            stop();
            fail(quesail::trText(QStringLiteral("%1 驱动响应超过大小上限")).arg(driverLabel_));
        }
        while (true) {
            const int newline = stdoutBuffer_.indexOf('\n');
            if (newline < 0)
                break;
            const QByteArray line = stdoutBuffer_.left(newline).trimmed();
            stdoutBuffer_.remove(0, newline + 1);
            if (line.isEmpty())
                continue;
            const auto document = QJsonDocument::fromJson(line);
            if (!document.isObject()) {
                stop();
                fail(quesail::trText(QStringLiteral("%1 驱动返回了无效的响应格式")).arg(driverLabel_));
            }
            const QJsonObject obj = document.object();
            if (obj.value(QStringLiteral("type")).toString() == QLatin1String("progress")) {
                if (onProgress) {
                    onProgress(obj.value(QStringLiteral("percentage")).toDouble(-1.0),
                               quesail::jsonInteger(obj.value(QStringLiteral("rowsProcessed")), 0),
                               quesail::jsonInteger(obj.value(QStringLiteral("totalRows")), 0));
                }
                continue;
            }
            return obj;
        }
        if (process_.state() == QProcess::NotRunning)
            break;
        const qint64 waitMs = cancelSent
            ? qMin<qint64>(40, qMax<qint64>(1, cancelGrace.remainingTime()))
            : qMin<qint64>(40, qMax<qint64>(1, deadline.remainingTime()));
        process_.waitForReadyRead(int(waitMs));
    }
    drainStderr();
    stdoutBuffer_ += process_.readAllStandardOutput();
    while (true) {
        const int newline = stdoutBuffer_.indexOf('\n');
        if (newline < 0)
            break;
        const QByteArray line = stdoutBuffer_.left(newline).trimmed();
        stdoutBuffer_.remove(0, newline + 1);
        if (line.isEmpty())
            continue;
        const auto document = QJsonDocument::fromJson(line);
        if (document.isObject()) {
            const QJsonObject obj = document.object();
            if (obj.value(QStringLiteral("type")).toString() == QLatin1String("progress"))
                continue;
            return obj;
        }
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
