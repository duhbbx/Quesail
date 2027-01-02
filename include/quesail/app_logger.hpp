// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace quesail {

enum class LogLevel {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
};

struct CrashReportEntry {
    QString path;
    QString fileName;
    QDateTime modifiedUtc;
    qint64 sizeBytes = 0;
    bool isMinidump = false;
};

LogLevel parseLogLevel(const QString &value);
QString logLevelKey(LogLevel level);

void setLogLevel(LogLevel level);
LogLevel logLevel();

void registerRedactedSecret(const QString &secret);
void clearRedactedSecrets();
QString redactSecrets(const QString &text, const QStringList &extraSecrets = {});

bool configureAppLogger(const QString &logDir, qint64 maxBytes = 5 * 1024 * 1024, int maxBackups = 5);
void flushAppLogger();
void shutdownAppLogger();
QString activeLogFilePath();
QString readRecentAppLogText(qint64 maxBytes = 512 * 1024);
bool clearAppLogFiles();
qint64 appLogTotalBytes();

void logMessage(LogLevel level, const QString &category, const QString &message);

void recordCrashBreadcrumb(const QString &tag, const QString &detail = {});
void clearCrashBreadcrumbs();

bool installCrashHandler(const QString &logDir, const QString &appVersion);
bool installGracefulShutdownSignals(void (*onSignal)(int));
QString crashReportDirectory();
QVector<CrashReportEntry> listCrashReports(const QString &logDir, int maxCount = 20);
QString formatCrashExceptionReport(const QString &version,
                                   const QString &source,
                                   const QString &exceptionType,
                                   const QString &whatText,
                                   const QString &threadName = {});
bool recordUnhandledExceptionReport(const QString &source,
                                    const QString &exceptionType,
                                    const QString &whatText);

} // namespace quesail
