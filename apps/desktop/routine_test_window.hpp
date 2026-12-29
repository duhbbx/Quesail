// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/routine_test_profiler.hpp"
#include "quesail/source_design.hpp"

#include <QVector>
#include <QWidget>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;
class QToolButton;
class RoutineProfilerPanel;

class RoutineTestWindow final : public QWidget {
    Q_OBJECT
public:
    explicit RoutineTestWindow(QWidget *parent = nullptr);
    ~RoutineTestWindow() override;

    void setContext(const quesail::ConnectionProfile &profile,
                    const quesail::SourceDefinition &definition);
    bool isRunning() const { return running_; }

signals:
    void sourceLineSelected(int lineNumber);
    void statusNotice(const QString &message);

private:
    void refreshThemeStyles();
    void setRunningState(bool running);
    void populateParamsTable(const QVector<quesail::RoutineParamSpec> &params);
    QVector<quesail::RoutineParamSpec> readParamsFromTable() const;
    void generateScript();
    void startRun(bool withProfiler);
    void stopRun();
    void applyRunResult(const quesail::RoutineTestRunResult &result);
    void savePreset();
    void loadPreset();

    quesail::ConnectionProfile profile_;
    quesail::SourceDefinition definition_;
    quesail::Cancellation cancel_;
    bool running_ = false;
    bool hasContext_ = false;

    QToolButton *generateButton_ = nullptr;
    QToolButton *runButton_ = nullptr;
    QToolButton *profileButton_ = nullptr;
    QToolButton *stopButton_ = nullptr;
    QToolButton *savePresetButton_ = nullptr;
    QToolButton *loadPresetButton_ = nullptr;
    QCheckBox *dbmsOutputCheck_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QPlainTextEdit *sqlEdit_ = nullptr;
    QTableWidget *paramsTable_ = nullptr;
    QTabWidget *resultsTabs_ = nullptr;
    QTabWidget *cursorTabs_ = nullptr;
    QTableWidget *outParamsTable_ = nullptr;
    QPlainTextEdit *logEdit_ = nullptr;
    RoutineProfilerPanel *profilerPanel_ = nullptr;
};
