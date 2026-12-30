// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/dba_live_monitor.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QPointer>
#include <QVector>

class MainWindow;
class QFrame;
class QLabel;
class QTableWidget;
class QThread;
class QTimer;
class QWidget;

namespace quesail::ui {

class Select;
class SingleLineStatusLabel;

class DbaLiveMonitorPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit DbaLiveMonitorPane(const ConnectionProfile &profile,
                                bool embeddedInTab = true,
                                QWidget *parent = nullptr);
    ~DbaLiveMonitorPane() override;

    DatabaseKind driver() const { return profile_.driver; }
    QString connectionKey() const;
    QJsonObject sessionState() const override;

    // Public helpers for automated testing and visual audits.
    void injectDemoSamples(int count = 24);
    int sampleCount() const;
    int alertCount() const;
    void refreshThemeStyles();

signals:
    void closeRequested();

private:
    class SparklineChart;

    struct KpiCardWidgets {
        QFrame *card = nullptr;
        QLabel *titleLabel = nullptr;
        QLabel *badgeLabel = nullptr;
        QLabel *valueLabel = nullptr;
        QLabel *detailLabel = nullptr;
        SparklineChart *chart = nullptr;
    };

    void buildUi();
    QWidget *buildHeaderCard(QWidget *parent);
    QWidget *buildKpiGrid(QWidget *parent);
    KpiCardWidgets buildKpiCard(const QString &cardObjectName,
                                const QString &chartObjectName,
                                const QString &title,
                                const QString &initialDetail,
                                QWidget *parent);
    QWidget *buildThresholdCard(QWidget *parent);
    QWidget *buildAlertTableCard(QWidget *parent);
    QWidget *buildFooterBar(QWidget *parent);
    QFrame *makeCard(QWidget *parent);

    DbaAlertThresholds collectThresholds() const;
    int selectedIntervalMs() const;
    void setBadgeAppearance(QLabel *label, const QString &text, const QString &kind);
    void setStatusMessage(const QString &text);
    void setSamplingState(bool sampling);
    void updateLiveControls();

    void ingestSample(const DbaTelemetrySample &sample, bool isDemo);
    void refreshKpiCards();
    void appendAlertsToHistory(const QVector<DbaAlertEvent> &events);
    void rebuildAlertTable();

    void onStartMonitoring();
    void onPauseMonitoring();
    void onSampleNow();
    void onSimulateDemo();
    void onExportCsv();
    void onCancelSampling();
    void onClearAlerts();
    void onIntervalChanged();
    void onThresholdsChanged();
    void onPollTick();

    ConnectionProfile profile_;
    bool embeddedInTab_ = true;
    DbaTelemetryCounters counters_;
    QVector<DbaTelemetrySample> samples_;
    QVector<DbaAlertEvent> alerts_;
    int demoTick_ = 0;
    int consecutiveErrors_ = 0;
    bool monitoring_ = false;
    bool sampling_ = false;
    bool demoMode_ = false;

    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    QTimer *pollTimer_ = nullptr;

    QVector<QFrame *> cards_;

    // Header widgets
    QLabel *iconLabel_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLabel *subtitleLabel_ = nullptr;
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    Select *intervalSelect_ = nullptr;
    PushButton *startBtn_ = nullptr;
    PushButton *pauseBtn_ = nullptr;
    PushButton *sampleBtn_ = nullptr;
    PushButton *demoBtn_ = nullptr;
    PushButton *exportCsvBtn_ = nullptr;

    // 4 KPI cards
    KpiCardWidgets kpiConnections_;
    KpiCardWidgets kpiQps_;
    KpiCardWidgets kpiLocks_;
    KpiCardWidgets kpiCacheHit_;

    // Threshold controls
    DecimalInput *connWarnSpin_ = nullptr;
    DecimalInput *connCritSpin_ = nullptr;
    NumberInput *lockWarnSpin_ = nullptr;
    NumberInput *lockCritSpin_ = nullptr;
    DecimalInput *cacheWarnSpin_ = nullptr;
    DecimalInput *cacheCritSpin_ = nullptr;
    DecimalInput *lagWarnSpin_ = nullptr;
    DecimalInput *lagCritSpin_ = nullptr;

    // Alert history table
    QLabel *alertCountBadge_ = nullptr;
    PushButton *clearAlertsBtn_ = nullptr;
    QTableWidget *alertTable_ = nullptr;

    // Footer widgets
    SingleLineStatusLabel *statusLabel_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

void openDbaLiveMonitorPane(MainWindow *window, const ConnectionProfile &profile);

} // namespace quesail::ui
