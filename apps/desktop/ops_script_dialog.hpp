// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/ops_script_runner.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QTableWidget;
class QToolButton;
class QWidget;

class OpsScriptDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    explicit OpsScriptDialog(const quesail::ConnectionProfile &profile,
                             const QString &initialScript = {},
                             const QString &initialFilePath = {},
                             QWidget *parent = nullptr);
    ~OpsScriptDialog() override;

private:
    void refreshThemeStyles();
    void setRunningState(bool running);
    quesail::OpsScriptDialect selectedDialect() const;
    QMap<QString, QString> readVariablesFromTable() const;
    void openScriptFile();
    void rebuildPlan(bool keepVarEdits = true);
    void startExecution();
    void stopExecution();
    void openLastSpoolFile();
    void appendLogLine(const QString &line);

    quesail::ConnectionProfile profile_;
    QString currentFilePath_;
    QString baseDir_;
    quesail::OpsScriptPlan currentPlan_;
    quesail::Cancellation cancel_;
    QStringList spoolFiles_;
    bool running_ = false;

    QToolButton *openButton_ = nullptr;
    QToolButton *parseButton_ = nullptr;
    QToolButton *runButton_ = nullptr;
    QToolButton *stopButton_ = nullptr;
    QToolButton *openSpoolButton_ = nullptr;
    QComboBox *dialectCombo_ = nullptr;
    QCheckBox *continueOnErrorCheck_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QPlainTextEdit *scriptEdit_ = nullptr;
    QTableWidget *stepsTable_ = nullptr;
    QPlainTextEdit *includeTreeEdit_ = nullptr;
    QTableWidget *varsTable_ = nullptr;
    QPlainTextEdit *logEdit_ = nullptr;
};

void openOpsScriptDialog(QWidget *parent,
                         const quesail::ConnectionProfile &profile,
                         const QString &initialScript = {},
                         const QString &initialFilePath = {});
