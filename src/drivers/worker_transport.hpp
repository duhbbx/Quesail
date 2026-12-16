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

    void start(const QJsonObject &openRequest, int connectTimeoutMs, QString *versionOut = nullptr);
    QJsonObject request(const QJsonObject &payload, const Cancellation &cancel, int timeoutMs);
    void stop();
    bool running() const;
    QString recentStderr() const;

    static QVariant decodeCell(const QJsonValue &cell, const QString &driverLabel);
    static QJsonValue encodeVariant(const QVariant &value);

private:
    DriverPackage package_;
    QString driverLabel_;
    QProcess process_;
    QByteArray stdoutBuffer_;
    QByteArray stderrBuffer_;

    void drainStderr();
};

} // namespace quesail::native
