// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/operation_timing.hpp"
#include <QDateTime>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <memory>

class QApplication;
class QTimer;

namespace quesail::ui {

struct HangCaptureEvent {
    QDateTime timestampUtc;
    qint64 lagMs = 0;
    bool severe = false;
    QString activity;
    QString activeWindow;
    QString focusWidget;
    qint64 physicalBytes = 0;
    qint64 residentBytes = 0;
    qint64 iosurfaceBytes = 0;
    QStringList stackFrames;
    QVector<quesail::OperationBreadcrumb> breadcrumbs;
    QString filePath;
};

class UiActivityScope final {
public:
    explicit UiActivityScope(const QString &activity);
    ~UiActivityScope();

    UiActivityScope(const UiActivityScope &) = delete;
    UiActivityScope &operator=(const UiActivityScope &) = delete;

private:
    QString previous_;
};

class SuppressHangWatchdogScope final {
public:
    SuppressHangWatchdogScope();
    ~SuppressHangWatchdogScope();

    SuppressHangWatchdogScope(const SuppressHangWatchdogScope &) = delete;
    SuppressHangWatchdogScope &operator=(const SuppressHangWatchdogScope &) = delete;
};

class UiHangWatchdog final : public QObject {
    Q_OBJECT

public:
    static UiHangWatchdog &instance();

    void install(QApplication *app, const QString &dataDir = {});
    void shutdown();

    void setEnabled(bool enabled);
    bool isEnabled() const;
    void setDataDirectory(const QString &dataDir);
    void setLightStallThresholdMs(qint64 ms);
    qint64 lightStallThresholdMs() const;
    void setSevereHangThresholdMs(qint64 ms);
    qint64 severeHangThresholdMs() const;
    void setEnableForTesting(bool enabled);

    void recordHeartbeat();
    void updateActiveUiContext(const QString &activeWindow, const QString &focusWidget);
    QString currentActivity() const;

    QVector<HangCaptureEvent> recentCaptures(int maxEntries = 64) const;
    void clearCaptures();
    static QVector<HangCaptureEvent> loadPersistedCaptures(const QString &dataDir, int maxEntries = 64);
    static QString formatCaptureJson(const HangCaptureEvent &event);

    QStringList captureMainThreadStackNow();

private:
    explicit UiHangWatchdog(QObject *parent = nullptr);
    ~UiHangWatchdog() override;

    friend class UiActivityScope;
    friend class SuppressHangWatchdogScope;
    void pushActivity(const QString &activity, QString *prevOut);
    void popActivity(const QString &prev);
    void persistCapture(HangCaptureEvent &event);
    void recordCapture(HangCaptureEvent event);
    void watchdogLoop();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace quesail::ui
