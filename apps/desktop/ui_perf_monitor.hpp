#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>
#include <atomic>

class QApplication;
class QTimer;

namespace quesail::ui {

struct UiStallEvent {
    QDateTime timestamp;
    qint64 lagMs = 0;
    QString activeWindow;
    QString focusWidget;
};

struct UiSlowEvent {
    QDateTime timestamp;
    qint64 elapsedUs = 0;
    qint64 traceStartUs = 0;
    int eventType = 0;
    QString eventTypeName;
    QString receiverName;
    QString receiverClass;
};

struct SqlPhaseReportEntry {
    QDateTime timestamp;
    QString dialect;
    qint64 sourceBytes = 0;
    qint64 totalUs = 0;
    QString breakdown;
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
    bool slowEventTracingEnabled = false;
    qint64 slowEventThresholdMs = 32;
    QVector<UiStallEvent> recentStalls;
    QVector<UiSlowEvent> recentSlowEvents;
    QVector<SqlPhaseReportEntry> recentSqlPhases;
    QString startupReport;
};

class UiPerfMonitor final : public QObject {
    Q_OBJECT

public:
    static UiPerfMonitor &instance();

    void install(QApplication *app);
    void setStartupReport(const QString &report);
    void setStallThresholdMs(qint64 thresholdMs);
    void setSlowEventTracingEnabled(bool enabled);
    bool isSlowEventTracingEnabled() const noexcept {
        return slowEventTracingEnabled_.load(std::memory_order_relaxed);
    }
    void setSlowEventThresholdMs(qint64 thresholdMs);
    qint64 slowEventThresholdMs() const noexcept {
        return slowEventThresholdMs_.load(std::memory_order_relaxed);
    }
    void recordSample(qint64 lagMs, const QString &activeWindow = {}, const QString &focusWidget = {});
    void recordSlowEvent(int eventType,
                         const QString &receiverName,
                         const QString &receiverClass,
                         qint64 traceStartUs,
                         qint64 elapsedUs);
    void recordSqlPhaseSummary(const QString &dialect,
                               qint64 sourceBytes,
                               qint64 totalUs,
                               const QString &breakdown);
    void reset();
    UiPerfSnapshot snapshot() const;
    QString formatSummaryReport() const;
    QByteArray exportPerfettoTraceJson() const;

private:
    explicit UiPerfMonitor(QObject *parent = nullptr);
    void onHeartbeatTick();

    static constexpr int kHeartbeatIntervalMs = 50;
    static constexpr int kMaxLagSamples = 512;
    static constexpr int kMaxStallEvents = 64;
    static constexpr int kMaxSlowEvents = 128;
    static constexpr int kMaxSqlPhases = 32;

    QPointer<QApplication> app_;
    QTimer *heartbeatTimer_ = nullptr;
    QElapsedTimer tickClock_;
    bool installed_ = false;
    bool active_ = false;
    bool logStalls_ = false;
    qint64 stallThresholdMs_ = 50;
    std::atomic<bool> slowEventTracingEnabled_{false};
    std::atomic<qint64> slowEventThresholdMs_{32};

    QVector<qint64> lagRing_;
    int lagWritePos_ = 0;
    quint64 totalSamples_ = 0;
    qint64 maxLagMs_ = 0;
    quint64 over16MsCount_ = 0;
    quint64 over50MsCount_ = 0;
    quint64 over200MsCount_ = 0;
    quint64 suppressedInactiveStalls_ = 0;
    QVector<UiStallEvent> recentStalls_;
    QVector<UiSlowEvent> recentSlowEvents_;
    QVector<SqlPhaseReportEntry> recentSqlPhases_;
    QString startupReport_;
};

} // namespace quesail::ui
