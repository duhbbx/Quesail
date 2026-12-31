// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "ops_script_dialog.hpp"

#include "editor.hpp"
#include "export_paths.hpp"
#include "quesail/debugger.hpp"
#include "quesail/i18n.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QThreadPool>
#include <QUrl>
#include <QVBoxLayout>
#include <exception>

OpsScriptDialog::OpsScriptDialog(const quesail::ConnectionProfile &profile,
                                 const QString &initialScript,
                                 const QString &initialFilePath,
                                 QWidget *parent)
    : quesail::ui::Dialog(parent),
      profile_(profile),
      currentFilePath_(initialFilePath) {
    setObjectName(QStringLiteral("opsScriptDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("运维脚本执行器 - %1")).arg(profile_.name));
    resize(1040, 700);
    if (!currentFilePath_.isEmpty())
        baseDir_ = QFileInfo(currentFilePath_).absolutePath();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *toolbarHost = new QWidget(this);
    toolbarHost->setObjectName(QStringLiteral("opsScriptToolbar"));
    auto *toolbar = new QHBoxLayout(toolbarHost);
    quesail::ui::compactToolbarRow(toolbar, 6, 6);

    openButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("打开脚本")),
        QStringLiteral("opsScriptOpen"),
        quesail::ui::QuickActionIcon::Open,
        toolbarHost);
    parseButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("解析预览")),
        QStringLiteral("opsScriptParse"),
        quesail::ui::QuickActionIcon::Search,
        toolbarHost);
    runButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("运行脚本")),
        QStringLiteral("opsScriptRun"),
        quesail::ui::QuickActionIcon::Run,
        toolbarHost);
    stopButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("停止")),
        QStringLiteral("opsScriptStop"),
        quesail::ui::QuickActionIcon::Stop,
        toolbarHost);
    openSpoolButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("打开 SPOOL 文件")),
        QStringLiteral("opsScriptOpenSpool"),
        quesail::ui::QuickActionIcon::Export,
        toolbarHost);

    dialectCombo_ = new quesail::ui::Select(toolbarHost);
    dialectCombo_->setObjectName(QStringLiteral("opsScriptDialect"));
    dialectCombo_->addItem(quesail::trText(QStringLiteral("自动检测")), int(quesail::OpsScriptDialect::Auto));
    dialectCombo_->addItem(QStringLiteral("Oracle SQL*Plus"), int(quesail::OpsScriptDialect::OracleSqlPlus));
    dialectCombo_->addItem(QStringLiteral("PostgreSQL psql"), int(quesail::OpsScriptDialect::PostgresPsql));
    dialectCombo_->addItem(QStringLiteral("MySQL CLI"), int(quesail::OpsScriptDialect::MySqlCli));

    continueOnErrorCheck_ = new quesail::ui::CheckBox(
        quesail::trText(QStringLiteral("出错继续")), toolbarHost);
    continueOnErrorCheck_->setObjectName(QStringLiteral("opsScriptContinueOnError"));

    toolbar->addWidget(openButton_);
    toolbar->addWidget(parseButton_);
    toolbar->addWidget(runButton_);
    toolbar->addWidget(stopButton_);
    toolbar->addWidget(dialectCombo_);
    toolbar->addWidget(continueOnErrorCheck_);
    toolbar->addStretch(1);
    toolbar->addWidget(openSpoolButton_);
    layout->addWidget(toolbarHost);

    auto *mainSplitter = new QSplitter(Qt::Vertical, this);
    mainSplitter->setChildrenCollapsible(false);

    auto *topSplitter = new QSplitter(Qt::Horizontal, mainSplitter);
    topSplitter->setChildrenCollapsible(false);

    scriptEdit_ = new QPlainTextEdit(topSplitter);
    scriptEdit_->setObjectName(QStringLiteral("opsScriptEdit"));
    scriptEdit_->setFont(sqlTextFont());
    scriptEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    scriptEdit_->setPlaceholderText(quesail::trText(
        QStringLiteral("粘贴或打开包含 @/@@、SET DEFINE、SPOOL、PROMPT、\\i、\\copy 或 DELIMITER 的运维脚本")));
    if (!initialScript.isEmpty())
        scriptEdit_->setPlainText(initialScript);
    topSplitter->addWidget(scriptEdit_);

    auto *inspectTabs = new QTabWidget(topSplitter);
    inspectTabs->setObjectName(QStringLiteral("opsScriptInspectTabs"));

    stepsTable_ = new QTableWidget(0, 4, inspectTabs);
    stepsTable_->setObjectName(QStringLiteral("opsScriptStepsTable"));
    stepsTable_->setHorizontalHeaderLabels(QStringList{
        QStringLiteral("#"),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("来源行")),
        quesail::trText(QStringLiteral("指令 / SQL"))
    });
    stepsTable_->verticalHeader()->hide();
    stepsTable_->horizontalHeader()->setStretchLastSection(true);
    stepsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    stepsTable_->setAlternatingRowColors(true);
    stepsTable_->setColumnWidth(0, 42);
    stepsTable_->setColumnWidth(1, 100);
    stepsTable_->setColumnWidth(2, 110);
    inspectTabs->addTab(stepsTable_, quesail::trText(QStringLiteral("步骤预览")));

    includeTreeEdit_ = new QPlainTextEdit(inspectTabs);
    includeTreeEdit_->setObjectName(QStringLiteral("opsScriptIncludeTree"));
    includeTreeEdit_->setFont(sqlTextFont());
    includeTreeEdit_->setReadOnly(true);
    inspectTabs->addTab(includeTreeEdit_, quesail::trText(QStringLiteral("包含树与诊断")));

    varsTable_ = new QTableWidget(0, 2, inspectTabs);
    varsTable_->setObjectName(QStringLiteral("opsScriptVarsTable"));
    varsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("变量名")),
        quesail::trText(QStringLiteral("值"))
    });
    varsTable_->verticalHeader()->hide();
    varsTable_->horizontalHeader()->setStretchLastSection(true);
    varsTable_->setAlternatingRowColors(true);
    varsTable_->setColumnWidth(0, 140);
    inspectTabs->addTab(varsTable_, quesail::trText(QStringLiteral("替换变量")));

    topSplitter->addWidget(inspectTabs);
    topSplitter->setSizes({520, 480});
    mainSplitter->addWidget(topSplitter);

    logEdit_ = new QPlainTextEdit(mainSplitter);
    logEdit_->setObjectName(QStringLiteral("opsScriptLogEdit"));
    logEdit_->setFont(sqlTextFont());
    logEdit_->setReadOnly(true);
    mainSplitter->addWidget(logEdit_);
    mainSplitter->setSizes({420, 180});
    layout->addWidget(mainSplitter, 1);

    auto *footer = new QHBoxLayout();
    progressBar_ = new QProgressBar(this);
    progressBar_->setObjectName(QStringLiteral("opsScriptProgress"));
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    progressBar_->setMaximumWidth(220);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("opsScriptStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);

    footer->addWidget(progressBar_);
    footer->addWidget(statusLabel_, 1);
    layout->addLayout(footer);

    connect(openButton_, &QToolButton::clicked, this, &OpsScriptDialog::openScriptFile);
    connect(parseButton_, &QToolButton::clicked, this, [this] { rebuildPlan(true); });
    connect(runButton_, &QToolButton::clicked, this, &OpsScriptDialog::startExecution);
    connect(stopButton_, &QToolButton::clicked, this, &OpsScriptDialog::stopExecution);
    connect(openSpoolButton_, &QToolButton::clicked, this, &OpsScriptDialog::openLastSpoolFile);
    connect(dialectCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this] { rebuildPlan(true); });

    quesail::ui::bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setRunningState(false);

    if (!initialScript.isEmpty())
        rebuildPlan(false);
}

OpsScriptDialog::~OpsScriptDialog() {
    if (cancel_)
        cancel_->store(true);
}

void OpsScriptDialog::refreshThemeStyles() {
    if (property("_quesailRefreshingTheme").toBool())
        return;
    setProperty("_quesailRefreshingTheme", true);
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;
    setStyleSheet(QStringLiteral(
                      "#opsScriptToolbar { background: %1; border-bottom: 1px solid %2; }"
                      "#opsScriptStatus { color: %3; }"
                      "#opsScriptEdit, #opsScriptIncludeTree, #opsScriptLogEdit {"
                      "  background: %4; color: %5; border: 1px solid %2;"
                      "  selection-background-color: %6; selection-color: %7; }")
                      .arg(c.bgToolbar, c.borderSubtle, c.textMuted,
                           e.background, e.foreground, e.selectionBg, e.selectionFg));
    setProperty("_quesailRefreshingTheme", false);
}

void OpsScriptDialog::setRunningState(bool running) {
    running_ = running;
    openButton_->setEnabled(!running);
    parseButton_->setEnabled(!running);
    runButton_->setEnabled(!running);
    stopButton_->setEnabled(running);
    dialectCombo_->setEnabled(!running);
    continueOnErrorCheck_->setEnabled(!running);
    openSpoolButton_->setEnabled(!running && !spoolFiles_.isEmpty());
}

quesail::OpsScriptDialect OpsScriptDialog::selectedDialect() const {
    return static_cast<quesail::OpsScriptDialect>(dialectCombo_->currentData().toInt());
}

QMap<QString, QString> OpsScriptDialog::readVariablesFromTable() const {
    QMap<QString, QString> vars;
    for (int r = 0; r < varsTable_->rowCount(); ++r) {
        auto *ki = varsTable_->item(r, 0);
        auto *vi = varsTable_->item(r, 1);
        if (!ki)
            continue;
        const QString k = ki->text().trimmed();
        if (!k.isEmpty())
            vars.insert(k, vi ? vi->text() : QString{});
    }
    return vars;
}

void OpsScriptDialog::openScriptFile() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        quesail::trText(QStringLiteral("打开运维脚本")),
        quesail::ui::defaultOpenDirectory(this, currentFilePath_),
        quesail::trText(QStringLiteral("SQL 脚本 (*.sql *.pls *.pck);;所有文件 (*)")));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        statusLabel_->setText(
            quesail::trText(QStringLiteral("打开脚本失败：%1")).arg(file.errorString()));
        return;
    }
    currentFilePath_ = path;
    baseDir_ = QFileInfo(path).absolutePath();
    scriptEdit_->setPlainText(QString::fromUtf8(file.readAll()));
    rebuildPlan(false);
}

void OpsScriptDialog::rebuildPlan(bool keepVarEdits) {
    const QMap<QString, QString> previousVars = keepVarEdits ? readVariablesFromTable()
                                                             : QMap<QString, QString>{};

    quesail::OpsScriptOptions opts;
    opts.dialect = selectedDialect();
    opts.driver = profile_.driver;
    opts.baseDir = baseDir_;
    opts.rootFilePath = currentFilePath_;
    opts.variables = previousVars;
    opts.maxIncludeDepth = 16;

    currentPlan_ = quesail::planOpsScript(scriptEdit_->toPlainText(), opts);

    stepsTable_->setRowCount(int(currentPlan_.steps.size()));
    for (int r = 0; r < int(currentPlan_.steps.size()); ++r) {
        const auto &st = currentPlan_.steps.at(r);
        stepsTable_->setItem(r, 0, new QTableWidgetItem(QString::number(st.index + 1)));
        stepsTable_->setItem(r, 1, new QTableWidgetItem(quesail::opsScriptStepKindName(st.kind)));
        const QString src = st.sourceFile.isEmpty()
                                ? QString::number(st.lineNumber)
                                : QStringLiteral("%1:%2").arg(QFileInfo(st.sourceFile).fileName()).arg(st.lineNumber);
        stepsTable_->setItem(r, 2, new QTableWidgetItem(src));
        QString detail = !st.sql.isEmpty() ? st.sql
                                           : (!st.message.isEmpty() ? st.message : st.rawText);
        detail = detail.simplified();
        if (detail.size() > 180)
            detail = detail.left(177) + QStringLiteral("...");
        stepsTable_->setItem(r, 3, new QTableWidgetItem(detail));
    }

    QStringList diagLines;
    diagLines.append(quesail::trText(QStringLiteral("方言：%1"))
                         .arg(quesail::opsScriptDialectName(currentPlan_.dialect)));
    if (!currentPlan_.includeTree.isEmpty()) {
        diagLines.append(quesail::trText(QStringLiteral("\n[包含树]")));
        diagLines.append(currentPlan_.includeTree);
    }
    if (!currentPlan_.warnings.isEmpty()) {
        diagLines.append(quesail::trText(QStringLiteral("\n[警告]")));
        diagLines.append(currentPlan_.warnings);
    }
    if (!currentPlan_.errors.isEmpty()) {
        diagLines.append(quesail::trText(QStringLiteral("\n[错误]")));
        diagLines.append(currentPlan_.errors);
    }
    includeTreeEdit_->setPlainText(diagLines.join(QLatin1Char('\n')));

    // Refresh substitution variables table
    QStringList allVarNames = currentPlan_.variablesFound;
    for (auto it = currentPlan_.resolvedVariables.constBegin();
         it != currentPlan_.resolvedVariables.constEnd(); ++it) {
        if (!allVarNames.contains(it.key()))
            allVarNames.append(it.key());
    }
    varsTable_->setRowCount(int(allVarNames.size()));
    for (int r = 0; r < int(allVarNames.size()); ++r) {
        const QString &name = allVarNames.at(r);
        auto *nameItem = new QTableWidgetItem(name);
        nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
        const QString val = previousVars.contains(name)
                                ? previousVars.value(name)
                                : currentPlan_.resolvedVariables.value(name);
        varsTable_->setItem(r, 0, nameItem);
        varsTable_->setItem(r, 1, new QTableWidgetItem(val));
    }

    statusLabel_->setText(
        quesail::trText(QStringLiteral("已解析 %1 个步骤 · %2 个变量 · %3 个错误"))
            .arg(currentPlan_.steps.size())
            .arg(allVarNames.size())
            .arg(currentPlan_.errors.size()));
}

void OpsScriptDialog::startExecution() {
    if (running_)
        return;
    rebuildPlan(true);
    if (!currentPlan_.ok) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("脚本解析存在错误，请查看包含树与诊断")), quesail::ui::StatusTone::Error);
        return;
    }

    quesail::OpsScriptRunOptions runOpts;
    runOpts.variables = readVariablesFromTable();
    runOpts.continueOnError = continueOnErrorCheck_->isChecked();
    runOpts.baseDir = baseDir_;

    const auto planCopy = currentPlan_;
    const auto profileCopy = profile_;
    cancel_ = quesail::cancellation();
    const auto cancelToken = cancel_;

    logEdit_->clear();
    spoolFiles_.clear();
    progressBar_->setRange(0, qMax(1, int(planCopy.steps.size())));
    progressBar_->setValue(0);
    setRunningState(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在执行脚本")));

    QPointer<OpsScriptDialog> guard(this);
    QThreadPool::globalInstance()->start([guard, profileCopy, planCopy, runOpts, cancelToken] {
        quesail::OpsScriptRunResult finalRes;
        try {
            auto db = quesail::connectDebugDatabase(profileCopy);
            if (!db) {
                finalRes.succeeded = false;
                finalRes.error = quesail::trText(QStringLiteral("无法建立运维脚本数据库连接"));
            } else {
                finalRes = quesail::executeOpsScript(
                    *db, planCopy, runOpts, cancelToken,
                    [guard](int done, int total, const quesail::OpsScriptStepResult &sr) {
                        if (!guard)
                            return;
                        QMetaObject::invokeMethod(
                            guard,
                            [guard, done, total, sr] {
                                if (!guard)
                                    return;
                                guard->progressBar_->setRange(0, qMax(1, total));
                                guard->progressBar_->setValue(done);
                                if (!sr.outputText.isEmpty())
                                    guard->appendLogLine(sr.outputText);
                                if (!sr.error.isEmpty())
                                    guard->appendLogLine(
                                        quesail::trText(QStringLiteral("[步骤 %1 错误] %2"))
                                            .arg(sr.stepIndex + 1)
                                            .arg(sr.error));
                            },
                            Qt::QueuedConnection);
                    });
            }
        } catch (const std::exception &ex) {
            finalRes.succeeded = false;
            finalRes.error = QString::fromUtf8(ex.what());
        }
        if (!guard)
            return;
        QMetaObject::invokeMethod(
            guard,
            [guard, finalRes] {
                if (!guard)
                    return;
                guard->spoolFiles_ = finalRes.spoolFiles;
                guard->setRunningState(false);
                if (finalRes.cancelled) {
                    guard->statusLabel_->setText(quesail::trText(QStringLiteral("脚本执行已取消")));
                } else if (finalRes.succeeded) {
                    guard->statusLabel_->setText(
                        quesail::trText(QStringLiteral("执行完成：%1 成功 · %2 ms"))
                            .arg(finalRes.succeededSteps)
                            .arg(finalRes.totalElapsedMs));
                } else {
                    guard->statusLabel_->setText(
                        quesail::trText(QStringLiteral("执行失败：%1 成功 · %2 失败"))
                            .arg(finalRes.succeededSteps)
                            .arg(finalRes.failedSteps));
                }
            },
            Qt::QueuedConnection);
    });
}

void OpsScriptDialog::stopExecution() {
    if (cancel_)
        cancel_->store(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在取消")));
}

void OpsScriptDialog::openLastSpoolFile() {
    if (spoolFiles_.isEmpty())
        return;
    const QString &path = spoolFiles_.last();
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void OpsScriptDialog::appendLogLine(const QString &line) {
    logEdit_->appendPlainText(line);
}

void openOpsScriptDialog(QWidget *parent,
                         const quesail::ConnectionProfile &profile,
                         const QString &initialScript,
                         const QString &initialFilePath) {
    auto *dlg = new OpsScriptDialog(profile, initialScript, initialFilePath, parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
}
