// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_test_window.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "quesail/debugger.hpp"
#include "quesail/i18n.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include "routine_profiler_panel.hpp"

#include <QCheckBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSaveFile>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QThreadPool>
#include <QVBoxLayout>
#include <exception>

namespace {

enum ParamCol {
    ParamColName = 0,
    ParamColDir,
    ParamColType,
    ParamColInput,
    ParamColNull,
    ParamColOutput,
    ParamColCount
};

} // namespace

RoutineTestWindow::RoutineTestWindow(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("routineTestWindow"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *toolbarHost = new QWidget(this);
    toolbarHost->setObjectName(QStringLiteral("routineTestToolbar"));
    auto *toolbar = new QHBoxLayout(toolbarHost);
    quesail::ui::compactToolbarRow(toolbar, 6, 6);

    generateButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("生成测试脚本")),
        QStringLiteral("generateRoutineTestScript"),
        quesail::ui::QuickActionIcon::NewQuery,
        toolbarHost);
    runButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("运行测试")),
        QStringLiteral("runRoutineTest"),
        quesail::ui::QuickActionIcon::Run,
        toolbarHost);
    profileButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("带 Profiler 运行")),
        QStringLiteral("runRoutineTestWithProfiler"),
        quesail::ui::QuickActionIcon::Dashboard,
        toolbarHost);
    stopButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("停止")),
        QStringLiteral("stopRoutineTest"),
        quesail::ui::QuickActionIcon::Stop,
        toolbarHost);
    savePresetButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("保存预设")),
        QStringLiteral("saveRoutineTestPreset"),
        quesail::ui::QuickActionIcon::Save,
        toolbarHost);
    loadPresetButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("加载预设")),
        QStringLiteral("loadRoutineTestPreset"),
        quesail::ui::QuickActionIcon::Open,
        toolbarHost);
    dbmsOutputCheck_ = new quesail::ui::CheckBox(
        quesail::trText(QStringLiteral("启用 DBMS_OUTPUT")), toolbarHost);
    dbmsOutputCheck_->setObjectName(QStringLiteral("enableDbmsOutputCheck"));
    dbmsOutputCheck_->setChecked(true);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), toolbarHost);
    statusLabel_->setObjectName(QStringLiteral("routineTestStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);

    toolbar->addWidget(generateButton_);
    toolbar->addWidget(runButton_);
    toolbar->addWidget(profileButton_);
    toolbar->addWidget(stopButton_);
    toolbar->addWidget(savePresetButton_);
    toolbar->addWidget(loadPresetButton_);
    toolbar->addWidget(dbmsOutputCheck_);
    toolbar->addStretch(1);
    toolbar->addWidget(statusLabel_);
    layout->addWidget(toolbarHost);

    auto *mainSplitter = new QSplitter(Qt::Vertical, this);
    mainSplitter->setChildrenCollapsible(false);

    auto *upperSplitter = new QSplitter(Qt::Horizontal, mainSplitter);
    upperSplitter->setChildrenCollapsible(false);

    sqlEdit_ = new QPlainTextEdit(upperSplitter);
    sqlEdit_->setObjectName(QStringLiteral("routineTestSqlEdit"));
    sqlEdit_->setFont(sqlTextFont());
    sqlEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    sqlEdit_->setPlaceholderText(quesail::trText(QStringLiteral("在此编辑或生成例程测试调用块")));
    upperSplitter->addWidget(sqlEdit_);

    paramsTable_ = new QTableWidget(0, ParamColCount, upperSplitter);
    paramsTable_->setObjectName(QStringLiteral("routineTestParamsTable"));
    paramsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("参数名")),
        quesail::trText(QStringLiteral("方向")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("输入值")),
        quesail::trText(QStringLiteral("NULL")),
        quesail::trText(QStringLiteral("输出值"))
    });
    paramsTable_->verticalHeader()->hide();
    paramsTable_->horizontalHeader()->setStretchLastSection(true);
    paramsTable_->setAlternatingRowColors(true);
    paramsTable_->setColumnWidth(ParamColName, 110);
    paramsTable_->setColumnWidth(ParamColDir, 64);
    paramsTable_->setColumnWidth(ParamColType, 120);
    paramsTable_->setColumnWidth(ParamColInput, 120);
    paramsTable_->setColumnWidth(ParamColNull, 48);
    upperSplitter->addWidget(paramsTable_);
    upperSplitter->setSizes({520, 460});
    mainSplitter->addWidget(upperSplitter);

    resultsTabs_ = new QTabWidget(mainSplitter);
    resultsTabs_->setObjectName(QStringLiteral("routineTestResultsTabs"));

    cursorTabs_ = new QTabWidget(resultsTabs_);
    cursorTabs_->setObjectName(QStringLiteral("routineTestCursorTabs"));
    resultsTabs_->addTab(cursorTabs_, quesail::trText(QStringLiteral("REF CURSOR 结果")));

    outParamsTable_ = new QTableWidget(0, 4, resultsTabs_);
    outParamsTable_->setObjectName(QStringLiteral("routineTestOutParamsTable"));
    outParamsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("参数名")),
        quesail::trText(QStringLiteral("方向")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("输出值"))
    });
    outParamsTable_->verticalHeader()->hide();
    outParamsTable_->horizontalHeader()->setStretchLastSection(true);
    outParamsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    outParamsTable_->setAlternatingRowColors(true);
    resultsTabs_->addTab(outParamsTable_, quesail::trText(QStringLiteral("输出参数")));

    logEdit_ = new QPlainTextEdit(resultsTabs_);
    logEdit_->setObjectName(QStringLiteral("routineTestLogEdit"));
    logEdit_->setFont(sqlTextFont());
    logEdit_->setReadOnly(true);
    resultsTabs_->addTab(logEdit_, quesail::trText(QStringLiteral("DBMS_OUTPUT / 日志")));

    profilerPanel_ = new RoutineProfilerPanel(resultsTabs_);
    resultsTabs_->addTab(profilerPanel_, quesail::trText(QStringLiteral("逐行性能热点")));
    connect(profilerPanel_, &RoutineProfilerPanel::sourceLineSelected,
            this, &RoutineTestWindow::sourceLineSelected);

    mainSplitter->addWidget(resultsTabs_);
    mainSplitter->setSizes({300, 280});
    layout->addWidget(mainSplitter, 1);

    connect(generateButton_, &QToolButton::clicked, this, &RoutineTestWindow::generateScript);
    connect(runButton_, &QToolButton::clicked, this, [this] { startRun(false); });
    connect(profileButton_, &QToolButton::clicked, this, [this] { startRun(true); });
    connect(stopButton_, &QToolButton::clicked, this, &RoutineTestWindow::stopRun);
    connect(savePresetButton_, &QToolButton::clicked, this, &RoutineTestWindow::savePreset);
    connect(loadPresetButton_, &QToolButton::clicked, this, &RoutineTestWindow::loadPreset);

    quesail::ui::bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setRunningState(false);
}

RoutineTestWindow::~RoutineTestWindow() {
    if (cancel_)
        cancel_->store(true);
}

void RoutineTestWindow::setContext(const quesail::ConnectionProfile &profile,
                                   const quesail::SourceDefinition &definition) {
    profile_ = profile;
    definition_ = definition;
    hasContext_ = true;

    const auto params = quesail::extractRoutineParameters(definition_, profile_.driver);
    populateParamsTable(params);
    if (sqlEdit_->toPlainText().trimmed().isEmpty()) {
        sqlEdit_->setPlainText(quesail::generateRoutineTestBlock(
            definition_, profile_.driver, params, dbmsOutputCheck_->isChecked()));
    }
    setRunningState(running_);
}

void RoutineTestWindow::refreshThemeStyles() {
    if (property("_quesailRefreshingTheme").toBool())
        return;
    setProperty("_quesailRefreshingTheme", true);
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;
    setStyleSheet(QStringLiteral(
                      "#routineTestToolbar { background: %1; border-bottom: 1px solid %2; }"
                      "#routineTestStatus { color: %3; }"
                      "#routineTestSqlEdit, #routineTestLogEdit {"
                      "  background: %4; color: %5; border: 1px solid %2;"
                      "  selection-background-color: %6; selection-color: %7; }")
                      .arg(c.bgToolbar, c.borderSubtle, c.textMuted,
                           e.background, e.foreground, e.selectionBg, e.selectionFg));
    setProperty("_quesailRefreshingTheme", false);
}

void RoutineTestWindow::setRunningState(bool running) {
    running_ = running;
    const bool ready = hasContext_ && !running;
    generateButton_->setEnabled(ready);
    runButton_->setEnabled(ready);
    profileButton_->setEnabled(ready);
    stopButton_->setEnabled(running);
    savePresetButton_->setEnabled(ready);
    loadPresetButton_->setEnabled(ready);
    dbmsOutputCheck_->setEnabled(!running);
}

void RoutineTestWindow::populateParamsTable(const QVector<quesail::RoutineParamSpec> &params) {
    paramsTable_->setRowCount(int(params.size()));
    for (int r = 0; r < int(params.size()); ++r) {
        const auto &p = params.at(r);
        auto *nameItem = new QTableWidgetItem(p.name);
        nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
        nameItem->setData(Qt::UserRole, int(p.direction));
        nameItem->setData(Qt::UserRole + 1, p.isRefCursor);
        nameItem->setData(Qt::UserRole + 2, p.defaultValue);
        paramsTable_->setItem(r, ParamColName, nameItem);

        auto *dirItem = new QTableWidgetItem(quesail::routineParamDirectionName(p.direction));
        dirItem->setFlags(dirItem->flags() & ~Qt::ItemIsEditable);
        paramsTable_->setItem(r, ParamColDir, dirItem);

        auto *typeItem = new QTableWidgetItem(p.dataType);
        typeItem->setFlags(typeItem->flags() & ~Qt::ItemIsEditable);
        paramsTable_->setItem(r, ParamColType, typeItem);

        const bool isInput = (p.direction == quesail::RoutineParamDirection::In ||
                              p.direction == quesail::RoutineParamDirection::InOut) &&
                             !p.isRefCursor;
        auto *valItem = new QTableWidgetItem(p.value.isEmpty() ? p.defaultValue : p.value);
        if (!isInput)
            valItem->setFlags(valItem->flags() & ~Qt::ItemIsEditable);
        paramsTable_->setItem(r, ParamColInput, valItem);

        auto *nullItem = new QTableWidgetItem();
        nullItem->setFlags((nullItem->flags() & ~Qt::ItemIsEditable) |
                           (isInput ? Qt::ItemIsUserCheckable : Qt::NoItemFlags));
        nullItem->setCheckState(p.isNull ? Qt::Checked : Qt::Unchecked);
        paramsTable_->setItem(r, ParamColNull, nullItem);

        auto *outItem = new QTableWidgetItem();
        outItem->setFlags(outItem->flags() & ~Qt::ItemIsEditable);
        paramsTable_->setItem(r, ParamColOutput, outItem);
    }
}

QVector<quesail::RoutineParamSpec> RoutineTestWindow::readParamsFromTable() const {
    QVector<quesail::RoutineParamSpec> params;
    const int rows = paramsTable_->rowCount();
    params.reserve(rows);
    for (int r = 0; r < rows; ++r) {
        quesail::RoutineParamSpec p;
        if (auto *ni = paramsTable_->item(r, ParamColName)) {
            p.name = ni->text();
            p.direction = static_cast<quesail::RoutineParamDirection>(ni->data(Qt::UserRole).toInt());
            p.isRefCursor = ni->data(Qt::UserRole + 1).toBool();
            p.defaultValue = ni->data(Qt::UserRole + 2).toString();
        }
        if (auto *ti = paramsTable_->item(r, ParamColType))
            p.dataType = ti->text();
        if (auto *vi = paramsTable_->item(r, ParamColInput))
            p.value = vi->text();
        if (auto *nli = paramsTable_->item(r, ParamColNull))
            p.isNull = (nli->checkState() == Qt::Checked);
        params.append(p);
    }
    return params;
}

void RoutineTestWindow::generateScript() {
    if (!hasContext_)
        return;
    const auto params = readParamsFromTable();
    sqlEdit_->setPlainText(quesail::generateRoutineTestBlock(
        definition_, profile_.driver, params, dbmsOutputCheck_->isChecked()));
    statusLabel_->setText(quesail::trText(QStringLiteral("已重新生成测试脚本")));
}

void RoutineTestWindow::startRun(bool withProfiler) {
    if (!hasContext_ || running_)
        return;
    quesail::RoutineTestRunRequest req;
    req.definition = definition_;
    req.params = readParamsFromTable();
    req.testBlockSql = sqlEdit_->toPlainText();
    req.enableDbmsOutput = dbmsOutputCheck_->isChecked();
    req.enableProfiler = withProfiler;
    req.limits.maxRows = 1000;
    req.limits.maxBytes = 16LL * 1024LL * 1024LL;
    req.limits.maxCellBytes = 64 * 1024;
    req.limits.collectServerOutput = req.enableDbmsOutput;

    cancel_ = quesail::cancellation();
    const auto cancelToken = cancel_;
    const auto profileCopy = profile_;

    setRunningState(true);
    statusLabel_->setText(withProfiler
                              ? quesail::trText(QStringLiteral("正在执行并采集剖析数据"))
                              : quesail::trText(QStringLiteral("正在执行测试")));
    logEdit_->clear();

    QPointer<RoutineTestWindow> guard(this);
    QThreadPool::globalInstance()->start([guard, profileCopy, req, cancelToken] {
        quesail::RoutineTestRunResult runResult;
        try {
            auto db = quesail::connectDebugDatabase(profileCopy);
            if (!db) {
                runResult.error = quesail::trText(QStringLiteral("无法建立测试数据库连接"));
            } else {
                runResult = quesail::executeRoutineTestRun(*db, profileCopy, req, cancelToken);
            }
        } catch (const std::exception &ex) {
            runResult.succeeded = false;
            runResult.error = QString::fromUtf8(ex.what());
        }
        if (!guard)
            return;
        QMetaObject::invokeMethod(
            guard,
            [guard, runResult] {
                if (guard)
                    guard->applyRunResult(runResult);
            },
            Qt::QueuedConnection);
    });
}

void RoutineTestWindow::stopRun() {
    if (cancel_)
        cancel_->store(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在取消")));
}

void RoutineTestWindow::applyRunResult(const quesail::RoutineTestRunResult &result) {
    setRunningState(false);

    // Clear previous cursor result tabs
    while (cursorTabs_->count() > 0) {
        QWidget *page = cursorTabs_->widget(0);
        cursorTabs_->removeTab(0);
        if (page)
            page->deleteLater();
    }

    for (int i = 0; i < int(result.refCursorTables.size()); ++i) {
        const auto &entry = result.refCursorTables.at(i);
        auto *grid = new quesail::ui::ObjectGrid(cursorTabs_);
        auto *model = new ResultModel(grid);
        model->setResult(entry.second);
        grid->setModel(model);
        quesail::ui::configureResultGrid(grid);
        cursorTabs_->addTab(grid, entry.first);
    }

    outParamsTable_->setRowCount(0);
    for (int r = 0; r < int(result.outParams.size()); ++r) {
        const auto &p = result.outParams.at(r);
        if (p.direction == quesail::RoutineParamDirection::In)
            continue;
        const int rowIdx = outParamsTable_->rowCount();
        outParamsTable_->insertRow(rowIdx);
        outParamsTable_->setItem(rowIdx, 0, new QTableWidgetItem(p.name));
        outParamsTable_->setItem(rowIdx, 1, new QTableWidgetItem(quesail::routineParamDirectionName(p.direction)));
        outParamsTable_->setItem(rowIdx, 2, new QTableWidgetItem(p.dataType));
        outParamsTable_->setItem(rowIdx, 3, new QTableWidgetItem(p.value));
        if (r < paramsTable_->rowCount()) {
            if (auto *oi = paramsTable_->item(r, ParamColOutput))
                oi->setText(p.value);
        }
    }

    QStringList logLines;
    if (!result.dbmsOutputLines.isEmpty())
        logLines.append(result.dbmsOutputLines);
    if (!result.error.isEmpty())
        logLines.append(quesail::trText(QStringLiteral("错误：%1")).arg(result.error));
    if (result.cancelled)
        logLines.append(quesail::trText(QStringLiteral("测试已取消")));
    logEdit_->setPlainText(logLines.join(QLatin1Char('\n')));

    if (result.profile.has_value()) {
        profilerPanel_->setReport(*result.profile);
        resultsTabs_->setCurrentWidget(profilerPanel_);
    } else if (!result.refCursorTables.isEmpty()) {
        resultsTabs_->setCurrentWidget(cursorTabs_);
    } else if (!result.error.isEmpty() || !result.dbmsOutputLines.isEmpty()) {
        resultsTabs_->setCurrentWidget(logEdit_);
    }

    QString summary;
    if (result.cancelled) {
        summary = quesail::trText(QStringLiteral("已取消"));
    } else if (result.succeeded) {
        summary = quesail::trText(QStringLiteral("执行成功 · %1 ms")).arg(result.elapsedMs);
    } else {
        summary = quesail::trText(QStringLiteral("执行失败：%1")).arg(result.error);
    }
    statusLabel_->setText(summary);
    emit statusNotice(summary);
}

void RoutineTestWindow::savePreset() {
    if (!hasContext_)
        return;
    const QString routine = definition_.node.object.isEmpty() ? definition_.node.name
                                                              : definition_.node.object;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("保存测试预设")),
        quesail::ui::defaultSaveFilePath(this, routine + QStringLiteral("_test_preset.json")),
        quesail::trText(QStringLiteral("JSON 文件 (*.json);;所有文件 (*)")));
    if (path.isEmpty())
        return;
    const QByteArray payload = quesail::serializeRoutineTestPreset(
        routine, definition_.node.schema, profile_.driver,
        readParamsFromTable(), sqlEdit_->toPlainText(), dbmsOutputCheck_->isChecked());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(payload) == -1 || !file.commit()) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("保存预设失败：%1")).arg(file.errorString()), quesail::ui::StatusTone::Error);
        return;
    }
    quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("已保存预设")), quesail::ui::StatusTone::Success);
}

void RoutineTestWindow::loadPreset() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        quesail::trText(QStringLiteral("加载测试预设")),
        quesail::ui::defaultOpenDirectory(this),
        quesail::trText(QStringLiteral("JSON 文件 (*.json);;所有文件 (*)")));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("读取预设失败：%1")).arg(file.errorString()), quesail::ui::StatusTone::Error);
        return;
    }
    QVector<quesail::RoutineParamSpec> params;
    QString customSql;
    bool enableOutput = dbmsOutputCheck_->isChecked();
    QString err;
    if (!quesail::parseRoutineTestPreset(file.readAll(), &params, &customSql, &enableOutput, &err)) {
        quesail::ui::setStatusLabelText(statusLabel_, err, quesail::ui::StatusTone::Error);
        return;
    }
    if (!params.isEmpty())
        populateParamsTable(params);
    if (!customSql.isEmpty())
        sqlEdit_->setPlainText(customSql);
    dbmsOutputCheck_->setChecked(enableOutput);
    statusLabel_->setText(quesail::trText(QStringLiteral("已加载预设")));
}
