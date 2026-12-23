#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>

class QApplication;
class QTimer;

namespace quesail::ui {

struct UiStallEvent {
    QDateTime timestamp;
    qint64 lagMs = 0;
    QString activeWindow;
    QString focusWidget;
};

struct UiPerfSnapshot {
    quint64 totalSamples = 0;
    qint64 p50LagMs = 0;
    qint64 p95LagMs = 0;
    qint64 maxLagMs = 0;
    quint64 over16MsCount = 0;
    quint64 over50MsCount = 0;
    quint64 over200MsCount = 0;
    quint64 suppressedInactiveStalls = 0;
    qint64 stallThresholdMs = 50;
    bool active = false;
    QVector<UiStallEvent> recentStalls;
    QString startupReport;
};

class UiPerfMonitor final : public QObject {
    Q_OBJECT

public:
    static UiPerfMonitor &instance();

    void install(QApplication *app);
    void setStartupReport(const QString &report);
    void setStallThresholdMs(qint64 thresholdMs);
    void recordSample(qint64 lagMs, const QString &activeWindow = {}, const QString &focusWidget = {});
    void reset();
    UiPerfSnapshot snapshot() const;
    QString formatSummaryReport() const;

private:
    explicit UiPerfMonitor(QObject *parent = nullptr);
    void onHeartbeatTick();

    static constexpr int kHeartbeatIntervalMs = 50;
    static constexpr int kMaxLagSamples = 512;
    static constexpr int kMaxStallEvents = 64;

    QPointer<QApplication> app_;
    QTimer *heartbeatTimer_ = nullptr;
    QElapsedTimer tickClock_;
    bool installed_ = false;
    bool active_ = false;
    bool logStalls_ = false;
    qint64 stallThresholdMs_ = 50;

    QVector<qint64> lagRing_;
    int lagWritePos_ = 0;
    quint64 totalSamples_ = 0;
    qint64 maxLagMs_ = 0;
    quint64 over16MsCount_ = 0;
    quint64 over50MsCount_ = 0;
    quint64 over200MsCount_ = 0;
    quint64 suppressedInactiveStalls_ = 0;
    QVector<UiStallEvent> recentStalls_;
    QString startupReport_;
};

} // namespace quesail::ui
