// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/memory_diagnostics.hpp"
#include "ui_hang_watchdog.hpp"
#include <QVector>
#include <QWidget>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;
class QTableWidget;

namespace quesail::ui {

class PerfTimelineChartWidget final : public QWidget {
    Q_OBJECT
public:
    explicit PerfTimelineChartWidget(QWidget *parent = nullptr);

    void setSamples(const QVector<quesail::ProcessResourceSample> &samples);

protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    QVector<quesail::ProcessResourceSample> samples_;
};

class StallsDiagnosticsTab final : public QWidget {
    Q_OBJECT
public:
    explicit StallsDiagnosticsTab(const QString &dataDirectory, QWidget *parent = nullptr);

    void setDataDirectory(const QString &dataDirectory);
    void refresh();

private:
    void showSelectedDetails();
    void exportSelectedStall();

    QString dataDirectory_;
    QVector<HangCaptureEvent> events_;
    QLabel *summaryLabel_ = nullptr;
    QTableWidget *table_ = nullptr;
    QPlainTextEdit *detailView_ = nullptr;
};

class OperationTimingTab final : public QWidget {
    Q_OBJECT
public:
    explicit OperationTimingTab(QWidget *parent = nullptr);

    void setConfigChangedHandler(std::function<void(bool enabled, qint64 thresholdMs)> handler);
    void refresh();

private:
    QCheckBox *enabledCheck_ = nullptr;
    QSpinBox *thresholdSpin_ = nullptr;
    QLineEdit *filterEdit_ = nullptr;
    QTableWidget *aggregateTable_ = nullptr;
    QTableWidget *entriesTable_ = nullptr;
    std::function<void(bool, qint64)> onConfigChanged_;
};

class AppLogsAndCrashesTab final : public QWidget {
    Q_OBJECT
public:
    explicit AppLogsAndCrashesTab(const QString &dataDirectory, QWidget *parent = nullptr);

    void setDataDirectory(const QString &dataDirectory);
    void refresh();

private:
    void refreshLogView();
    void refreshCrashList();
    void showSelectedCrash();

    QString dataDirectory_;
    QComboBox *levelFilter_ = nullptr;
    QLineEdit *searchEdit_ = nullptr;
    QPlainTextEdit *logView_ = nullptr;
    QTableWidget *crashTable_ = nullptr;
    QPlainTextEdit *crashView_ = nullptr;
    QStringList crashPaths_;
    QString cachedLogText_;
};

} // namespace quesail::ui
