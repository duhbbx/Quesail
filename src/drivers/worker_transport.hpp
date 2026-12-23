#pragma once

#include "quesail/database.hpp"
#include "quesail/driver_packages.hpp"

#include <QJsonObject>
#include <QJsonValue>
#include <QProcess>
#include <QString>
#include <QVariant>

namespace quesail::native {

class WorkerProcessSession {
public:
    WorkerProcessSession(DriverPackage package, QString driverLabel);
    ~WorkerProcessSession();

    WorkerProcessSession(const WorkerProcessSession &) = delete;
    WorkerProcessSession &operator=(const WorkerProcessSession &) = delete;

    using ProgressCallback = std::function<void(double percentage, qint64 rowsProcessed, qint64 totalRows)>;

    void start(const QJsonObject &openRequest, int connectTimeoutMs, QString *versionOut = nullptr,
               QJsonObject *openReplyOut = nullptr);
    QJsonObject request(const QJsonObject &payload, const Cancellation &cancel, int timeoutMs,
                        bool softCancel = false, const ProgressCallback &onProgress = {});
    void stop();
    bool running() const;
    QString recentStderr() const;
    int protocolVersion() const { return protocolVersion_; }
    QString workerVersion() const { return workerVersion_; }
    bool hasCapability(const QString &capability) const;

    static QVariant decodeCell(const QJsonValue &cell, const QString &driverLabel);
    static QJsonValue encodeVariant(const QVariant &value);

private:
    DriverPackage package_;
    QString driverLabel_;
    QProcess process_;
    QByteArray stdoutBuffer_;
    QByteArray stderrBuffer_;
    int protocolVersion_ = 0;
    QString workerVersion_;
    QStringList capabilities_;
    bool registeredActive_ = false;

    void drainStderr();
    void setRegisteredActive(bool active);
};

} // namespace quesail::native
