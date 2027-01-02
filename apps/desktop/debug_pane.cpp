#include "debug_pane.hpp"
#include "components.hpp"
#include "debug_controller.hpp"
#include "debug_start_dialog.hpp"
#include "debug_timeline_bar.hpp"
#include "debug_why_not_panel.hpp"
#include "quesail/debug_why_not.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/script_document.hpp"
#include "quesail/ui_theme.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QPalette>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QShortcut>
#include <QShowEvent>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTextBlock>
#include <QTreeView>
#include <QUuid>
#include <algorithm>

namespace {
using quesail::ui::debug_helpers::appendVariableRows;
using quesail::ui::debug_helpers::installDebugVariableContextMenu;
using quesail::ui::debug_helpers::makeCell;
using quesail::ui::debug_helpers::makeDebugTable;

QString routineBody(const quesail::SourceDefinition &d,
                    quesail::DatabaseKind kind) {
    if (!d.debugSql.isEmpty())
        return d.debugSql;
    if (kind == quesail::DatabaseKind::Oracle) {
        auto text = d.sql;
        const auto prefix =
            QRegularExpression(
                QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:(?:EDITIONABLE|"
                               "NONEDITIONABLE|FORCE)\\s+)*(FUNCTION|PROCEDURE)\\b"),
                QRegularExpression::CaseInsensitiveOption)
                .match(text);
        if (prefix.hasMatch())
            text.replace(0, prefix.capturedEnd(), prefix.captured(1));
        return text;
    }
    if (quesail::usesPostgresCatalogDdl(kind)) {
        const QRegularExpression tag(QStringLiteral("\\$[a-zA-Z_0-9]*\\$"));
        const auto first = tag.match(d.sql);
        if (first.hasMatch()) {
            const int end = d.sql.indexOf(first.captured(), first.capturedEnd());
            if (end >= 0)
                return d.sql.mid(first.capturedEnd(),
                                 end - first.capturedEnd());
        }
    }
    return d.sql;
}

int countLinesBefore(const QString &text, int index) {
    return int(text.left(index).count(QLatin1Char('\n')));
}
} // namespace

DebugPane::DebugPane(SqlEditor *source, QWidget *parent)
    : QWidget(parent), source_(source), controller_(new DebugController(this)),
      runId_(QUuid::createUuid().toString(QUuid::Id128)) {
    setObjectName(QStringLiteral("routineDebugger"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    using Icon = quesail::ui::QuickActionIcon;
    auto *toolbarStrip = new quesail::ui::OverflowStrip;
    auto *toolbar = toolbarStrip->row();
    startButton_ = new quesail::ui::Button(QStringLiteral("启动 / 继续"), QStringLiteral("debugContinue"), Icon::Run);
    recordButton_ = new quesail::ui::Button(QStringLiteral("录制回放"), QStringLiteral("debugRecordTrace"), Icon::Undo);
    over_ = new quesail::ui::Button(QStringLiteral("逐过程"), QStringLiteral("debugStepOver"), Icon::Next);
    into_ = new quesail::ui::Button(QStringLiteral("逐语句"), QStringLiteral("debugStepInto"), Icon::Down);
    out_ = new quesail::ui::Button(QStringLiteral("跳出"), QStringLiteral("debugStepOut"), Icon::Up);
    stop_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("debugStop"), Icon::Stop);
    check_ = new quesail::ui::Button(QStringLiteral("重新检查"), QStringLiteral("debugInspect"), Icon::Refresh);
    mysqlCopyButton_ = new quesail::ui::Button(QStringLiteral("切换测试库"), QStringLiteral("debugChooseMySqlTestCopy"), Icon::Database);
    collapse_ = new quesail::ui::Button(QStringLiteral("辅助面板"), QStringLiteral("debugTogglePanels"), Icon::LayoutBelow);
    collapse_->setCheckable(true);
    collapse_->setChecked(true);

    runAssistButton_ = new quesail::ui::Button(QStringLiteral("运行 / 跟踪"), QStringLiteral("debugRunAssist"), Icon::Run);
    outputButton_ = new quesail::ui::Button(QStringLiteral("插入调试输出"), QStringLiteral("debugInsertOutput"), Icon::Debug);
    selectionButton_ = new quesail::ui::Button(QStringLiteral("执行定义选区"), QStringLiteral("debugExecuteSelection"), Icon::Run);
    splStartButton_ = new quesail::ui::Button(QStringLiteral("插入追踪开始"), QStringLiteral("debugSplTraceStart"), Icon::Debug);
    splStopButton_ = new quesail::ui::Button(QStringLiteral("插入追踪结束"), QStringLiteral("debugSplTraceStop"), Icon::Stop);
    splCallButton_ = new quesail::ui::Button(QStringLiteral("生成调用 SQL"), QStringLiteral("debugSplCall"), Icon::NewQuery);
    splOpenButton_ = new quesail::ui::Button(QStringLiteral("打开追踪文件"), QStringLiteral("debugSplOpenTrace"), Icon::Import);
    auto *copy = new quesail::ui::Button(QStringLiteral("复制上下文"), QStringLiteral("debugCopyContext"), Icon::Copy);

    keymap_ = new quesail::ui::Select;
    keymap_->setObjectName(QStringLiteral("debugKeymap"));
    keymap_->setMinimumWidth(135);
    keymap_->addItems(QStringList{QStringLiteral("VS Code 风格"), QStringLiteral("传统 IDE 风格")});
    keymap_->setCurrentIndex(QSettings().value(QStringLiteral("debugger/keymap"), 0).toInt() == 1 ? 1 : 0);
    keymap_->setToolTip(QStringLiteral("调试快捷键方案（仅在当前调试页生效）"));
    keymap_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);

    for (auto *b : {startButton_, recordButton_, over_, into_, out_, stop_, check_,
                    mysqlCopyButton_, runAssistButton_, outputButton_,
                    selectionButton_, splStartButton_, splStopButton_,
                    splCallButton_, splOpenButton_, collapse_})
        toolbar->addWidget(b);
    toolbar->addWidget(keymap_);
    toolbar->addStretch();
    toolbar->addWidget(copy);
    toolbarStrip->complete(
        {startButton_, recordButton_, over_, into_, out_, stop_, check_, mysqlCopyButton_,
         runAssistButton_, outputButton_, selectionButton_, splStartButton_,
         splStopButton_, splCallButton_, splOpenButton_, collapse_, copy},
        keymap_);
    layout->addWidget(toolbarStrip);

    // Compact theme-aware inline banner shown only when degraded, unready, or errored.
    inlineBanner_ = new QWidget(this);
    inlineBanner_->setObjectName(QStringLiteral("debugInlineBanner"));
    inlineBanner_->setAutoFillBackground(true);
    auto *bannerLayout = new QHBoxLayout(inlineBanner_);
    bannerLayout->setContentsMargins(10, 6, 10, 6);
    bannerLayout->setSpacing(8);
    bannerLabel_ = new QLabel(inlineBanner_);
    bannerLabel_->setObjectName(QStringLiteral("debugRuntimeError"));
    bannerLabel_->setTextFormat(Qt::PlainText);
    bannerLabel_->setWordWrap(true);
    bannerRetryButton_ = new quesail::ui::Button(QStringLiteral("重新检查"), QStringLiteral("debugBannerRetry"), Icon::Refresh);
    bannerSwitchDbButton_ = new quesail::ui::Button(QStringLiteral("切换测试库"), QStringLiteral("debugBannerSwitchDb"), Icon::Database);
    bannerCopyButton_ = new quesail::ui::Button(QStringLiteral("复制指引"), QStringLiteral("debugBannerCopy"), Icon::Copy);
    bannerLayout->addWidget(bannerLabel_, 1);
    bannerLayout->addWidget(bannerRetryButton_);
    bannerLayout->addWidget(bannerSwitchDbButton_);
    bannerLayout->addWidget(bannerCopyButton_);
    inlineBanner_->hide();
    layout->addWidget(inlineBanner_);
    timelineBar_ = new DebugTimelineBar(this);
    layout->addWidget(timelineBar_);

    splitter_ = new QSplitter(Qt::Vertical, this);
    splitter_->setObjectName(QStringLiteral("debugSplitter"));
    code_ = new SqlEditor;
    code_->setObjectName(QStringLiteral("debugSourceEditor"));
    code_->setReadOnly(true);
    code_->setDebugGutterEnabled(true);
    splitter_->addWidget(code_);

    panels_ = new QTabWidget(splitter_);
    panels_->setObjectName(QStringLiteral("debugPanels"));
    variablesView_ = makeDebugTable(variables_, QStringList{QStringLiteral("名称"), QStringLiteral("类型"), QStringLiteral("值")}, panels_);
    parametersView_ = makeDebugTable(parameters_, QStringList{QStringLiteral("名称"), QStringLiteral("类型 / 模式"), QStringLiteral("值")}, panels_);
    panels_->addTab(variablesView_, QStringLiteral("局部变量"));
    panels_->addTab(parametersView_, QStringLiteral("参数"));
    auto jumpPrev = [this](const QString &name) {
        const int idx = timelineBar_->findPreviousChange(name);
        if (idx >= 0) timelineBar_->jumpTo(idx);
        else appendOutput(quesail::trText(QStringLiteral("变量 %1 在当前步骤之前没有更早的变化记录。")).arg(name));
    };
    auto jumpNext = [this](const QString &name) {
        const int idx = timelineBar_->findNextChange(name);
        if (idx >= 0) timelineBar_->jumpTo(idx);
        else appendOutput(quesail::trText(QStringLiteral("变量 %1 在当前步骤之后没有更新的变化记录。")).arg(name));
    };
    auto sliceVar = [this](const QString &name) {
        const auto res = quesail::computeDynamicVariableSlice(code_->toPlainText(), profile_.driver, name, timelineBar_->steps());
        code_->setDebugVariableSlice(name, res.writeLines, res.readLines);
        if (source_ && viewingActiveRoutine()) {
            const int offset = sourceToCodeLineOffset(); QSet<int> sw, sr;
            for (int ln : res.writeLines) sw.insert(ln + offset); for (int ln : res.readLines) sr.insert(ln + offset);
            source_->setDebugVariableSlice(name, sw, sr);
        }
        if (diagnosticsPanel_) { diagnosticsPanel_->setSliceBanner(name, int(res.writeLines.size()), int(res.readLines.size())); panels_->setCurrentWidget(diagnosticsPanel_); }
    };
    installDebugVariableContextMenu(variablesView_, jumpPrev, jumpNext, sliceVar);
    installDebugVariableContextMenu(parametersView_, jumpPrev, jumpNext, sliceVar);

    auto *watches = new QWidget(panels_);
    auto *watchLayout = new QVBoxLayout(watches);
    watchLayout->setContentsMargins(0, 0, 0, 0);
    auto *watchTools = new QHBoxLayout;
    auto *add = new quesail::ui::Button(QStringLiteral("添加监视"), QStringLiteral("debugAddWatch"));
    auto *remove = new quesail::ui::Button(QStringLiteral("删除监视"), QStringLiteral("debugRemoveWatch"));
    watchTools->addWidget(add);
    watchTools->addWidget(remove);
    watchTools->addWidget(new QLabel(QStringLiteral("表达式使用暂停时变量快照，在控制连接求值；函数调用可能有副作用。")));
    watchTools->addStretch();
    watchLayout->addLayout(watchTools);
    watchView_ = makeDebugTable(watchModel_, QStringList{QStringLiteral("表达式"), QStringLiteral("类型"), QStringLiteral("值")}, watches);
    watchLayout->addWidget(watchView_);
    panels_->addTab(watches, QStringLiteral("监视"));

    stackView_ = makeDebugTable(stack_, QStringList{QStringLiteral("例程 : 行号"), QStringLiteral("参数")}, panels_);
    panels_->addTab(stackView_, QStringLiteral("调用堆栈"));

    auto *bps = new QWidget(panels_);
    auto *bpLayout = new QVBoxLayout(bps);
    bpLayout->setContentsMargins(0, 0, 0, 0);
    auto *bpTools = new QHBoxLayout;
    for (int mode = 0; mode < 3; ++mode) {
        auto *button = new quesail::ui::Button(
            mode == 0 ? QStringLiteral("全部启用") : mode == 1 ? QStringLiteral("全部禁用") : QStringLiteral("全部删除"),
            mode == 0 ? QStringLiteral("debugEnableAll") : mode == 1 ? QStringLiteral("debugDisableAll") : QStringLiteral("debugDeleteAll"));
        bpTools->addWidget(button);
        connect(button, &QToolButton::clicked, this, [this, mode] {
            if (controller_->busy())
                return;
            if (mode == 2)
                breakpoints_.clear();
            else
                for (auto &b : breakpoints_)
                    b.enabled = mode == 0;
            renderBreakpoints();
            sync();
            emit changed();
        });
    }
    bpTools->addStretch();
    bpLayout->addLayout(bpTools);
    bpView_ = makeDebugTable(bpModel_, QStringList{QStringLiteral("启用"), QStringLiteral("例程"), QStringLiteral("行号"), QStringLiteral("条件"), QStringLiteral("第 N 次命中"), QStringLiteral("日志模板")}, bps);
    bpLayout->addWidget(bpView_);
    panels_->addTab(bps, QStringLiteral("断点"));

    output_ = new QPlainTextEdit(panels_);
    installSqlTextAppearance(*output_);
    output_->setObjectName(QStringLiteral("debugOutput"));
    output_->setReadOnly(true);
    output_->setMaximumBlockCount(1000);
    panels_->addTab(output_, QStringLiteral("调试输出"));

    splTraceOutput_ = new QPlainTextEdit(panels_);
    splTraceOutput_->setObjectName(QStringLiteral("debugSplTraceOutput"));
    splTraceOutput_->setReadOnly(true);
    splTraceOutput_->setPlaceholderText(QStringLiteral("将服务器生成的 TRACE 文件下载到本机后，点击“打开追踪文件”。"));
    installSqlTextAppearance(*splTraceOutput_);
    panels_->addTab(splTraceOutput_, QStringLiteral("SPL 追踪"));

    diagnosticsPanel_ = new DebugDiagnosticsPanel(panels_); panels_->addTab(diagnosticsPanel_, QStringLiteral("诊断与透视"));
    connect(diagnosticsPanel_, &DebugDiagnosticsPanel::whyNotRequested, this, [this] {
        const auto *activeSnap = timelineBar_->currentSnapshot();
        const QString stmt = quesail::extractDebugStatementAtLine(code_->toPlainText(), activeSnap ? activeSnap->line : snapshot_.line, profile_.driver);
        controller_->diagnoseWhyNot(mysqlTestProfile_.value_or(profile_), definition_.node.schema, stmt.isEmpty() ? code_->textCursor().selectedText().replace(QChar(0x2029), QLatin1Char('\n')) : stmt, activeSnap ? activeSnap->variables : snapshot_.variables);
    });
    connect(diagnosticsPanel_, &DebugDiagnosticsPanel::peekRequested, this, [this](const QString &sql) { controller_->peekTransaction(sql); });
    connect(diagnosticsPanel_, &DebugDiagnosticsPanel::clearSliceRequested, this, [this] { code_->clearDebugVariableSlice(); if (source_) source_->clearDebugVariableSlice(); });
    connect(controller_, &DebugController::whyNotReady, this, [this](const quesail::WhyNotReport &report) { diagnosticsPanel_->showWhyNotReport(report); panels_->setCurrentWidget(diagnosticsPanel_); });
    connect(controller_, &DebugController::peekReady, this, [this](const quesail::QueryResult &result) { diagnosticsPanel_->showPeekResult(result); });

    splitter_->addWidget(panels_);
    splitter_->setStretchFactor(0, 3);
    splitter_->setStretchFactor(1, 2);
    splitter_->setSizes({420, 260});
    layout->addWidget(splitter_, 1);

    status_ = new QLabel(QStringLiteral("未启动"), this);
    status_->setObjectName(QStringLiteral("debugStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setContentsMargins(10, 4, 10, 4);
    layout->addWidget(status_);

    connect(mysqlCopyButton_, &QToolButton::clicked, this, &DebugPane::mysqlTestCopyRequested);
    connect(recordButton_, &QToolButton::clicked, this, [this] {
        if (active()) return;
        recordTraceOnNextStart_ = true;
        if (!capabilities_.ready) { autoStartOnReady_ = true; inspect(); return; }
        recordTraceOnNextStart_ = false;
        startMySqlTestCopy(true);
    });
    connect(timelineBar_, &DebugTimelineBar::stepSelected, this, [this](int, const quesail::DebugSnapshot &snap, bool replay) {
        renderSnapshotState(snap, replay);
    });
    connect(bannerRetryButton_, &QToolButton::clicked, this, [this] {
        hideBanner();
        inspect();
    });
    connect(bannerSwitchDbButton_, &QToolButton::clicked, this, &DebugPane::mysqlTestCopyRequested);
    connect(bannerCopyButton_, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(bannerLabel_->text());
        appendOutput(QStringLiteral("已复制环境检查指引。"));
    });
    connect(runAssistButton_, &QToolButton::clicked, this, [this] {
        if (quesail::supportsJdbcRoutineTrace(profile_.driver))
            emit traceCallRequested();
        else
            openCallQuery();
    });
    connect(splStartButton_, &QToolButton::clicked, this, &DebugPane::insertSplTraceStart);
    connect(splStopButton_, &QToolButton::clicked, this, [this] { insertSplTraceSql(QStringLiteral("TRACE OFF;\n")); });
    connect(splCallButton_, &QToolButton::clicked, this, [this] {
        if (quesail::supportsJdbcRoutineTrace(profile_.driver))
            emit traceCallRequested();
        else
            openCallQuery();
    });
    connect(splOpenButton_, &QToolButton::clicked, this, &DebugPane::openSplTrace);
    connect(outputButton_, &QToolButton::clicked, this, &DebugPane::insertOutput);
    connect(selectionButton_, &QToolButton::clicked, this, [this] {
        if (!source_->textCursor().hasSelection()) {
            appendOutput(QStringLiteral("请先在定义编辑器中选中 SQL 语句。选区中的局部变量需手动声明；选区执行使用独立连接。"));
            return;
        }
        if (!source_->hasBoundedSqlSelection()) {
            appendOutput(QStringLiteral("选区超过 256 KB 上限。"));
            return;
        }
        executePreview(source_->selectedSqlOrAll(), QStringLiteral("分段执行（独立连接，不保留局部作用域）"));
    });
    connect(copy, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(quesail::debugContextText(start_, snapshot_));
        appendOutput(QStringLiteral("已复制上下文。分享前请检查参数和变量中的敏感数据。"));
    });

    connect(add, &QToolButton::clicked, this, &DebugPane::addWatch);
    connect(remove, &QToolButton::clicked, this, [this] {
        auto rows = watchView_->selectionModel()->selectedRows();
        std::sort(rows.begin(), rows.end(), [](auto a, auto b) { return a.row() > b.row(); });
        for (const auto &row : rows)
            watches_.removeAt(row.row());
        watchModel_->removeRows(0, watchModel_->rowCount());
        for (const auto &expression : watches_)
            watchModel_->appendRow({makeCell(expression), makeCell({}), makeCell(QStringLiteral("等待暂停"))});
        sync();
        emit changed();
    });
    watchView_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(watchView_, &QWidget::customContextMenuRequested, this, [this](QPoint point) {
        quesail::ui::ContextMenu menu(this);
        quesail::ui::addIconAction(menu, Icon::Add, QStringLiteral("添加监视"), this, &DebugPane::addWatch);
        menu.execAt(watchView_->viewport()->mapToGlobal(point), watchView_);
    });
    connect(stackView_, &QTreeView::clicked, this, [this](const QModelIndex &index) {
        if (controller_->busy() || !controller_->active())
            return;
        frame_ = index.sibling(index.row(), 0).data(Qt::UserRole).toInt();
        sync();
    });
    connect(bpModel_, &QStandardItemModel::itemChanged, this, [this](QStandardItem *item) {
        if (updating_ || item->column() != 0 || item->row() >= breakpoints_.size())
            return;
        breakpoints_[item->row()].enabled = item->checkState() == Qt::Checked;
        renderBreakpoints();
        sync();
        emit changed();
    });
    connect(bpView_, &QTreeView::doubleClicked, this, [this](const QModelIndex &index) { editBreakpoint(index.row()); });
    bpView_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(bpView_, &QWidget::customContextMenuRequested, this, [this](QPoint point) {
        const auto index = bpView_->indexAt(point);
        if (!index.isValid())
            return;
        quesail::ui::ContextMenu menu(this);
        quesail::ui::addIconAction(menu, Icon::Edit, QStringLiteral("编辑条件 / 命中次数"), this,
                                   [this, index] { editBreakpoint(index.row()); });
        quesail::ui::addIconAction(menu, Icon::Remove, QStringLiteral("删除所选断点"), this, [this] {
            if (controller_->busy())
                return;
            auto rows = bpView_->selectionModel()->selectedRows();
            std::sort(rows.begin(), rows.end(), [](auto a, auto b) { return a.row() > b.row(); });
            for (const auto &row : rows)
                breakpoints_.removeAt(row.row());
            renderBreakpoints();
            sync();
            emit changed();
        });
        menu.execAt(bpView_->viewport()->mapToGlobal(point), bpView_);
    });

    connect(startButton_, &QToolButton::clicked, this, &DebugPane::start);
    connect(into_, &QToolButton::clicked, this, [this] { controller_->advance(quesail::DebugCommand::StepInto); });
    connect(over_, &QToolButton::clicked, this, [this] { controller_->advance(quesail::DebugCommand::StepOver); });
    connect(out_, &QToolButton::clicked, this, [this] { controller_->advance(quesail::DebugCommand::StepOut); });
    connect(stop_, &QToolButton::clicked, this, &DebugPane::stop);
    connect(check_, &QToolButton::clicked, this, &DebugPane::inspect);
    connect(collapse_, &QToolButton::toggled, panels_, &QWidget::setVisible);
    connect(keymap_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        QSettings().setValue(QStringLiteral("debugger/keymap"), keymap_->currentIndex());
        updateKeymap();
    });
    updateKeymap();

    connect(code_, &SqlEditor::debugBreakpointRequested, this, &DebugPane::toggleBreakpoint);
    connect(source_, &SqlEditor::debugBreakpointRequested, this, [this](int sourceLine, bool disable) {
        const int offset = sourceToCodeLineOffset();
        toggleBreakpoint(qMax(1, sourceLine - offset), disable);
    });
    connect(code_, &SqlEditor::debugWatchRequested, this, &DebugPane::addWatch);
    connect(source_, &QPlainTextEdit::textChanged, this, [this] { updateControls(); });
    connect(source_, &SqlEditor::debugAssistRequested, this, [this](int action) {
        if (action == 0)
            insertOutput();
        else if (action == 3 && source_->textCursor().hasSelection())
            executePreview(source_->selectedSqlOrAll(), QStringLiteral("分段执行"));
    });

    connect(controller_, &DebugController::executionStarted, this, [this] {
        code_->setDebugExecutionLine(0);
        if (source_)
            source_->setDebugExecutionLine(0);
        const QColor staleColor(quesail::activeThemeSpec().colors.warning);
        for (auto *model : {variables_, parameters_, watchModel_})
            for (int row = 0; row < model->rowCount(); ++row) {
                auto *value = model->item(row, 2);
                if (value) {
                    value->setText(quesail::trText(QStringLiteral("执行后未更新：%1")).arg(value->text()));
                    value->setForeground(staleColor);
                }
            }
    });
    connect(controller_, &DebugController::operationChanged, this, [this](bool busy) {
        if (busy) {
            status_->setText(quesail::trText(controller_->active() ? QStringLiteral("调试运行 / 通信中…")
                                                                   : QStringLiteral("正在检查或执行…")));
        } else if (snapshot_.state == quesail::DebugState::Paused && controller_->active()) {
            status_->setText(quesail::debugStateName(snapshot_.state) + QStringLiteral(" · ") +
                             snapshot_.routine + QStringLiteral(":") + QString::number(snapshot_.line));
        }
        updateControls();
        emit activityChanged();
    });
    connect(controller_, &DebugController::capabilitiesReady, this, [this](const quesail::DebugCapabilities &c) {
        capabilities_ = c;
        if (c.ready) {
            hideBanner();
            status_->setText(quesail::trText(QStringLiteral("环境就绪")));
            updateControls();
            if (autoStartOnReady_) {
                autoStartOnReady_ = false;
                const bool rec = recordTraceOnNextStart_;
                recordTraceOnNextStart_ = false;
                if (rec && c.backend == quesail::DebugBackend::MySqlTestCopy) startMySqlTestCopy(true);
                else start();
            }
            return;
        }
        autoStartOnReady_ = false;
        QStringList failedDetails;
        QStringList allLines;
        for (const auto &item : c.checks) {
            const QString state = item.passed ? (item.required ? QStringLiteral("通过") : QStringLiteral("提示"))
                                              : QStringLiteral("未通过");
            const QString line = quesail::trText(QStringLiteral("[%1] %2：%3"))
                                     .arg(quesail::trText(state),
                                          quesail::trText(item.name),
                                          quesail::trText(item.guidance));
            allLines << (item.link.isEmpty() ? line : line + QStringLiteral(" (") + item.link + QStringLiteral(")"));
            if (!item.passed && item.required)
                failedDetails << quesail::trText(item.guidance);
        }
        appendOutput(allLines.join(QLatin1Char('\n')));
        const QString summary = failedDetails.isEmpty()
            ? quesail::trText(c.summary)
            : failedDetails.join(QStringLiteral("；"));
        showBanner(summary, c.backend != quesail::DebugBackend::None && c.backend != quesail::DebugBackend::SqlServerExternal,
                   c.backend != quesail::DebugBackend::None,
                   supportsMySqlTestCopy(),
                   true);
        status_->setText(quesail::trText(QStringLiteral("前置条件尚未满足")));
        updateControls();
    });
    connect(controller_, &DebugController::snapshotReady, this, &DebugPane::applySnapshot);
    connect(controller_, &DebugController::failed, this, [this](const QString &error) {
        autoStartOnReady_ = false;
        appendOutput(error);
        showBanner(error, true, capabilities_.backend != quesail::DebugBackend::None,
                   supportsMySqlTestCopy(), true);
        updateControls();
    });
    connect(controller_, &DebugController::executionReady, this, [this](const quesail::QueryResult &result) {
        if (!result.error.isEmpty())
            appendOutput(result.error);
        else if (result.cancelled)
            appendOutput(QStringLiteral("执行已停止"));
        else
            appendOutput(quesail::trText(QStringLiteral("执行完成，返回 %1 行，影响 %2 行%3"))
                             .arg(int(result.rows.size()))
                             .arg(result.affectedRows)
                             .arg(result.truncated ? quesail::trText(QStringLiteral("（结果已截断）")) : QString{}));
        panels_->setCurrentWidget(output_);
    });

    outputButton_->setToolTip(QStringLiteral("自动发现定义光标之前的参数 / 声明，勾选后插入；不会自动保存例程"));
    selectionButton_->setToolTip(QStringLiteral("在独立连接执行定义编辑器选区；局部变量和临时上下文不共享"));
    copy->setToolTip(QStringLiteral("复制例程、调用参数、行号和变量快照"));
    check_->setToolTip(QStringLiteral("检测组件、权限和连接条件"));
    collapse_->setToolTip(QStringLiteral("折叠 / 展开辅助面板；拖动分隔条调整高度"));
    mysqlCopyButton_->setToolTip(QStringLiteral("切换执行临时调试对象的连接与数据库"));
    recordButton_->setToolTip(QStringLiteral("在独立事务内高速运行并录制完整执行轨迹，结束后可沿时间轴任意回看"));

    applyThemeColors();
    updateControls();
}

void DebugPane::applyThemeColors() {
    if (!inlineBanner_ || !bannerLabel_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    QPalette bannerPal = inlineBanner_->palette();
    bannerPal.setColor(QPalette::Window, QColor(bannerIsError_ ? c.badgeProdBg : c.badgeStagingBg));
    inlineBanner_->setPalette(bannerPal);
    QPalette labelPal = bannerLabel_->palette();
    labelPal.setColor(QPalette::WindowText, QColor(bannerIsError_ ? c.badgeProdFg : c.badgeStagingFg));
    bannerLabel_->setPalette(labelPal);
    if (timelineBar_) timelineBar_->applyTheme();
    if (diagnosticsPanel_) diagnosticsPanel_->applyTheme();
}

void DebugPane::showBanner(const QString &text, bool isError, bool showRetry,
                           bool showSwitchDb, bool showCopy) {
    bannerIsError_ = isError;
    bannerLabel_->setText(text);
    bannerRetryButton_->setVisible(showRetry);
    bannerSwitchDbButton_->setVisible(showSwitchDb);
    bannerCopyButton_->setVisible(showCopy);
    applyThemeColors();
    inlineBanner_->show();
}

void DebugPane::hideBanner() {
    inlineBanner_->hide();
}

void DebugPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange) {
        applyThemeColors();
    }
}

int DebugPane::sourceToCodeLineOffset() const {
    if (!code_ || definition_.sql.isEmpty())
        return 0;
    const QString codeText = code_->toPlainText();
    if (codeText.isEmpty() || codeText == definition_.sql)
        return 0;
    const int pos = definition_.sql.indexOf(codeText);
    return pos >= 0 ? countLinesBefore(definition_.sql, pos) : 0;
}

bool DebugPane::viewingActiveRoutine() const {
    const QString activeKey = snapshot_.sourceKey;
    if (!activeKey.isEmpty() && !definition_.node.key.isEmpty())
        return activeKey == definition_.node.key;
    return sourceRoutine() == definition_.node.object &&
           sourceSchema() == definition_.node.schema;
}

bool DebugPane::active() const {
    return controller_->busy() || controller_->active();
}

void DebugPane::stop() {
    autoStartOnReady_ = false;
    controller_->stop();
}

void DebugPane::setContext(const quesail::ConnectionProfile &profile,
                           const quesail::SourceDefinition &definition) {
    if (active())
        return;
    profile_ = profile;
    mysqlTestProfile_.reset();
    definition_ = definition;
    capabilities_ = quesail::debugCapabilities(profile.driver, profile.serverVersion);
    start_ = {};
    start_.definition = definition;
    snapshot_ = {};
    frame_ = 0;
    autoStartOnReady_ = false;
    recordTraceOnNextStart_ = false;
    timelineBar_->clear();
    if (diagnosticsPanel_) diagnosticsPanel_->clearAll();
    code_->clearDebugVariables();
    code_->clearDebugLineProfile();
    code_->clearDebugVariableSlice();
    if (source_) { source_->clearDebugVariables(); source_->clearDebugLineProfile(); source_->clearDebugVariableSlice(); }
    code_->setDiagnosticContext(profile.driver);
    code_->setPlainText(routineBody(definition, profile.driver));
    const bool splTrace = quesail::supportsSplFileTrace(profile.driver);
    const bool jdbcTrace = quesail::supportsJdbcRoutineTrace(profile.driver);
    const bool canInsert = quesail::canInsertRoutineTrace(profile.driver, definition) &&
                           (!splTrace || quesail::canTraceSplDefinition(definition));
    source_->setDebugAssistanceEnabled(canInsert, splTrace, jdbcTrace);
    if (splTrace) {
        status_->setText(quesail::trText(quesail::canTraceSplDefinition(definition)
                                             ? QStringLiteral("SPL 追踪就绪")
                                             : QStringLiteral("请读取原生 SPL 例程定义")));
    } else {
        status_->setText(quesail::trText(capabilities_.summary));
    }
    hideBanner();
    renderBreakpoints();
    updateControls();
}

void DebugPane::activate(const quesail::ConnectionProfile &profile,
                         const quesail::SourceDefinition &definition) {
    if (active())
        return;
    setContext(profile, definition);
    emit activated();
    if (quesail::supportsSplFileTrace(profile.driver)) {
        collapse_->setChecked(true);
        panels_->setCurrentWidget(splTraceOutput_);
        return;
    }
    if (quesail::supportsJdbcRoutineTrace(profile.driver)) {
        collapse_->setChecked(true);
        panels_->setCurrentWidget(output_);
        return;
    }
    if (capabilities_.backend == quesail::DebugBackend::None ||
        capabilities_.backend == quesail::DebugBackend::SqlServerExternal) {
        showBanner(quesail::trText(capabilities_.summary), false, false, false, false);
        panels_->setCurrentWidget(output_);
        if (capabilities_.backend == quesail::DebugBackend::SqlServerExternal)
            inspect();
        return;
    }
    autoStartOnReady_ = true;
    inspect();
}

bool DebugPane::supportsMySqlTestCopy() const {
    return quesail::supportsMySqlTestCopy(profile_.driver) &&
           quesail::isRoutineObject(definition_.node.kind) && definition_.exists;
}

void DebugPane::activateMySqlTestCopy(quesail::ConnectionProfile profile) {
    if (active() || profile.driver != profile_.driver || !supportsMySqlTestCopy() ||
        source_->toPlainText() != definition_.sql)
        return;
    mysqlTestProfile_ = std::move(profile);
    capabilities_ = {};
    capabilities_.backend = quesail::DebugBackend::MySqlTestCopy;
    capabilities_.level = quesail::DebugLevel::Limited;
    snapshot_ = {};
    frame_ = 0;
    code_->setPlainText(definition_.sql);
    hideBanner();
    renderBreakpoints();
    emit activated();
    autoStartOnReady_ = true;
    inspect();
}

void DebugPane::inspect() {
    if (source_->toPlainText() != definition_.sql && definition_.exists) {
        autoStartOnReady_ = false;
        showBanner(quesail::trText(QStringLiteral("请先保存或重新读取例程定义，再启动调试。")),
                   true, false, false, false);
        return;
    }
    if (!active())
        controller_->inspect(mysqlTestProfile_ ? *mysqlTestProfile_ : profile_,
                             definition_.node, mysqlTestProfile_.has_value());
}

void DebugPane::appendOutput(const QString &text) {
    emit notice(text.left(4096));
    output_->appendPlainText(
        QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss ")) +
        text.left(32768));
}

void DebugPane::updateControls() {
    const bool busy = controller_->busy();
    const bool paused = controller_->active() &&
                        snapshot_.state == quesail::DebugState::Paused;
    const bool native =
        capabilities_.backend != quesail::DebugBackend::None &&
        capabilities_.backend != quesail::DebugBackend::SqlServerExternal;
    const bool mysqlCopy =
        capabilities_.backend == quesail::DebugBackend::MySqlTestCopy;
    const bool pgTempCopy =
        capabilities_.backend == quesail::DebugBackend::PostgresTempCopy;
    const bool spl = quesail::supportsSplFileTrace(profile_.driver);
    const bool jdbcTrace = quesail::supportsJdbcRoutineTrace(profile_.driver);
    const bool loadedSpl = spl && quesail::canTraceSplDefinition(definition_);
    const bool writableSpl = loadedSpl && !profile_.readOnly && !profile_.http.enabled &&
                             !definition_.creationContext.value(QStringLiteral("readOnlyDefinition")).toBool();
    const bool trinoTrial = profile_.driver == quesail::DatabaseKind::Trino; // longtail-ok: existing inline draft trial capability
    const bool callableJdbcTrace = jdbcTrace && definition_.exists &&
                                   !profile_.readOnly && !profile_.http.enabled;

    auto showControl = [](QToolButton *button, bool visible) {
        button->setProperty("overflowExcluded", !visible);
        button->setVisible(visible);
    };
    for (auto *b : {startButton_, over_, into_, out_, stop_, check_})
        showControl(b, native && ((!mysqlCopy && !pgTempCopy) || b != out_) && (!pgTempCopy || (b != over_ && b != into_)));
    showControl(mysqlCopyButton_, supportsMySqlTestCopy());
    mysqlCopyButton_->setEnabled(!busy && !controller_->active());
    showControl(recordButton_, supportsMySqlTestCopy() && !spl && !jdbcTrace);
    recordButton_->setEnabled(!busy && !controller_->active() && source_->toPlainText() == definition_.sql);
    keymap_->setVisible(native);

    showControl(runAssistButton_, !native && !spl && !jdbcTrace);
    runAssistButton_->setText(capabilities_.backend == quesail::DebugBackend::SqlServerExternal
                                  ? QStringLiteral("生成调用 SQL")
                                  : QStringLiteral("运行 / 跟踪"));
    showControl(outputButton_, (!native && !spl) || (spl && loadedSpl && quesail::canInsertRoutineTrace(profile_.driver, definition_)));
    outputButton_->setText(spl ? QStringLiteral("插入变量追踪") : QStringLiteral("插入调试输出"));
    outputButton_->setEnabled((!spl && !jdbcTrace) || writableSpl ||
                              (jdbcTrace && !profile_.readOnly && !profile_.http.enabled &&
                               !definition_.creationContext.value(QStringLiteral("readOnlyDefinition")).toBool()));
    showControl(selectionButton_, !native && !spl && !jdbcTrace);

    for (auto *button : {splStartButton_, splStopButton_, splOpenButton_})
        showControl(button, spl);
    showControl(splCallButton_, spl || jdbcTrace);
    splCallButton_->setText(trinoTrial ? QStringLiteral("试跑函数草稿")
                                       : jdbcTrace ? QStringLiteral("跟踪例程调用")
                                                   : QStringLiteral("生成调用 SQL"));
    splStartButton_->setEnabled(writableSpl);
    splStopButton_->setEnabled(writableSpl);
    splCallButton_->setEnabled((loadedSpl || callableJdbcTrace) &&
                               (trinoTrial || source_->toPlainText() == definition_.sql));

    code_->setVisible(native);
    code_->setProperty("debugWatchUnavailable", mysqlCopy);
    bpView_->setColumnHidden(3, false);
    bpView_->setColumnHidden(4, false);
    bpView_->setColumnHidden(5, !mysqlCopy);
    // Tabs: 0=局部变量, 1=参数, 2=监视, 3=调用堆栈, 4=断点, 5=调试输出, 6=SPL 追踪, 7=诊断与透视
    panels_->setTabVisible(0, native);
    panels_->setTabVisible(1, native);
    panels_->setTabVisible(2, native && !mysqlCopy && !pgTempCopy);
    panels_->setTabVisible(3, native);
    panels_->setTabVisible(4, native);
    panels_->setTabVisible(5, !spl);
    panels_->setTabVisible(6, spl);
    panels_->setTabVisible(7, native);
    if (diagnosticsPanel_) diagnosticsPanel_->setPeekAvailable(mysqlCopy && paused && !busy);
    if (!native && panels_->currentIndex() < 5) {
        if (spl)
            panels_->setCurrentWidget(splTraceOutput_);
        else
            panels_->setCurrentWidget(output_);
    }
    startButton_->setText(paused ? QStringLiteral("继续") : QStringLiteral("启动调试"));
    startButton_->setEnabled(!busy && (paused || (native && source_->toPlainText() == definition_.sql)));
    into_->setEnabled(!busy && paused);
    over_->setEnabled(!busy && paused);
    out_->setEnabled(!busy && paused && !mysqlCopy);
    stop_->setEnabled(busy || paused);
    check_->setEnabled(!busy && !controller_->active());
    bpView_->setEnabled(!busy);
    keymap_->setEnabled(!busy);
}

void DebugPane::updateKeymap() {
    const bool traditional = keymap_->currentIndex() == 1;
    const QString continueKey = traditional ? QStringLiteral("F9") : QStringLiteral("F5");
    const QString overKey = traditional ? QStringLiteral("F8") : QStringLiteral("F10");
    const QString intoKey = traditional ? QStringLiteral("F7") : QStringLiteral("F11");
    const QString outKey = traditional ? QStringLiteral("Shift+F8") : QStringLiteral("Shift+F11");

    for (auto *shortcut : findChildren<QShortcut *>(QString{}, Qt::FindDirectChildrenOnly))
        delete shortcut;
    for (const auto &pair : QVector<QPair<QToolButton *, QString>>{
             {startButton_, continueKey},
             {over_, overKey},
             {into_, intoKey},
             {out_, outKey},
             {stop_, QStringLiteral("Shift+F5")}}) {
        pair.first->setShortcut({});
        auto *shortcut = new QShortcut(QKeySequence(pair.second), this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, pair.first, &QToolButton::click);
    }
    startButton_->setToolTip(quesail::trText(QStringLiteral("启动 / 继续（%1）：运行到断点或结束")).arg(continueKey));
    over_->setToolTip(quesail::trText(QStringLiteral("逐过程（%1）：单步推进到下一语句")).arg(overKey));
    into_->setToolTip(quesail::trText(QStringLiteral("逐语句（%1）：进入被调用例程")).arg(intoKey));
    out_->setToolTip(quesail::trText(QStringLiteral("跳出（%1）：返回调用者；PostgreSQL 通过逐过程推进实现")).arg(outKey));
    stop_->setToolTip(QStringLiteral("停止（Shift+F5）：终止会话，不可恢复"));
}

void DebugPane::start() {
    if (controller_->busy())
        return;
    if (controller_->active()) {
        controller_->advance(quesail::DebugCommand::Continue);
        return;
    }
    if (!capabilities_.ready) { autoStartOnReady_ = true; inspect(); return; }
    if (capabilities_.backend == quesail::DebugBackend::MySqlTestCopy) {
        startMySqlTestCopy();
        return;
    }
    if (capabilities_.backend == quesail::DebugBackend::InterSystems) {
        quesail::ui::Dialog launch(this);
        launch.setObjectName(QStringLiteral("atelierDebugStart"));
        launch.setWindowTitle(QStringLiteral("启动 ObjectScript 调试"));
        launch.resize(590, 420);
        auto *layout = new QVBoxLayout(&launch);
        auto *help = new QLabel(QStringLiteral("填写输入参数。数值类型按原值传入，文本类型保留原样。例程在独立调试进程运行，已提交的操作无法撤回。"));
        help->setWordWrap(true);
        layout->addWidget(help);
        auto *parameters = new QFormLayout;
        layout->addLayout(parameters);
        QVector<QLineEdit *> inputs;
        for (const auto &parameter : definition_.parameters) {
            if (parameter.name == QLatin1String("RETURN") ||
                parameter.detail.section(QLatin1Char(' '), 0, 0).toUpper() != QLatin1String("IN"))
                continue;
            auto *value = new quesail::ui::TextInput;
            value->setMaxLength(4096);
            parameters->addRow(parameter.name + QStringLiteral("  ") + parameter.detail, value);
            inputs << value;
        }
        auto *preview = new QPlainTextEdit;
        preview->setReadOnly(true);
        preview->setMaximumHeight(90);
        preview->setObjectName(QStringLiteral("atelierDebugInvocation"));
        layout->addWidget(preview);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        auto *run = buttons->button(QDialogButtonBox::Ok);
        run->setText(QStringLiteral("启动调试"));
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &launch, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &launch, &QDialog::reject);
        QVector<QVariant> values;
        const auto update = [&] {
            values.clear();
            for (const auto *input : inputs)
                values << input->text();
            try {
                preview->setPlainText(quesail::interSystemsDebugInvocation(definition_, values));
                run->setEnabled(true);
            } catch (const std::exception &e) {
                preview->setPlainText(QString::fromUtf8(e.what()));
                run->setEnabled(false);
            }
        };
        for (auto *input : inputs)
            connect(input, &QLineEdit::textChanged, &launch, update);
        update();
        const QPointer<DebugPane> self(this);
        if (launch.exec() != QDialog::Accepted || !self)
            return;
        start_ = {};
        start_.definition = definition_;
        start_.objectScriptArguments = values;
        frame_ = 0;
        snapshot_.state = quesail::DebugState::Starting;
        appendOutput(QStringLiteral("启动 ObjectScript 调试进程…"));
        controller_->start(start_, breakpoints_, watches_);
        return;
    }

    quesail::ui::Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("debugStartDialog"));
    dialog.setWindowTitle(QStringLiteral("启动例程调试"));
    dialog.resize(740, 560);
    auto *layout = new QVBoxLayout(&dialog);
    auto *mode = new quesail::ui::Select;
    mode->addItems(QStringList{QStringLiteral("直接调试：在独立会话调用例程"),
                               QStringLiteral("上下文调试：等待 / 附加其他会话")});
    if (!capabilities_.context)
        mode->removeItem(1);
    else
        layout->addWidget(mode);

    auto *params = new QStandardItemModel(&dialog);
    params->setHorizontalHeaderLabels(QStringList{QStringLiteral("参数"), QStringLiteral("类型 / 模式"), QStringLiteral("SQL 值 / 表达式")});
    auto *paramView = new QTreeView;
    paramView->setObjectName(QStringLiteral("debugStartParameters"));
    paramView->setModel(params);
    paramView->header()->setStretchLastSection(true);
    const bool oracle = profile_.driver == quesail::DatabaseKind::Oracle;
    const bool dameng = capabilities_.backend == quesail::DebugBackend::Dameng;
    const bool yashan = capabilities_.backend == quesail::DebugBackend::YashanDb;
    const bool jdbc = dameng || yashan || profile_.driver == quesail::DatabaseKind::Oscar; // longtail-ok: existing JDBC debugger invocation path
    const bool postgres = (quesail::usesPostgresCatalogDdl(profile_.driver) || profile_.driver == quesail::DatabaseKind::YugabyteDb) && // longtail-ok: existing PG overload invocation path
                          definition_.creationContext.contains(QStringLiteral("pgCallOverloaded"));
    for (int index = 0; index < int(definition_.parameters.size()); ++index) {
        const auto &p = definition_.parameters[index];
        if (p.name != QLatin1String("RETURN")) {
            const bool input = (jdbc || postgres) ? quesail::jdbcRoutineInput(p)
                                                  : (!oracle || quesail::oracleRoutineInput(p));
            auto *value = new QStandardItem(input
                ? ((oracle || jdbc) && p.tableProperties.value(QStringLiteral("defaulted")).toBool()
                       ? QStringLiteral("DEFAULT")
                       : QStringLiteral("NULL"))
                : QStringLiteral("调用后返回"));
            value->setEditable(input);
            if (input)
                value->setData(index, Qt::UserRole);
            params->appendRow({makeCell(p.name), makeCell(p.detail), value});
        }
    }
    layout->addWidget(paramView);

    auto *invocation = new SqlEditor;
    invocation->setSqlToolsEnabled(false, false);
    invocation->setHighlightDialect(quesail::compilerDialectFor(profile_.driver)
                                        .value_or(quesail::sql::compiler::Dialect::PostgreSQL));
    invocation->setObjectName(QStringLiteral("debugInvocation"));
    const auto postgresInvocation = [this, params] {
        using Mode = quesail::JdbcRoutineArgumentMode;
        QHash<int, quesail::JdbcRoutineArgument> args;
        for (int row = 0; row < params->rowCount(); ++row) {
            const auto *value = params->item(row, 2);
            if (!value->isEditable())
                continue;
            const auto text = value->text();
            const auto marker = text.trimmed().toUpper();
            args.insert(value->data(Qt::UserRole).toInt(),
                        {marker == QLatin1String("NULL") ? Mode::Null
                         : marker == QLatin1String("DEFAULT") ? Mode::Default
                                                              : Mode::Value,
                         text});
        }
        return quesail::postgresRoutineCallSql(definition_, args);
    };
    QString templateSql;
    try {
        if (quesail::usesGaussJdbc(profile_.driver)) {
            const auto quote = [this](const QString &name) {
                return quesail::quoteIdentifier(name, profile_.driver);
            };
            QStringList args;
            for (const auto &type : definition_.node.detail.split(QLatin1Char(','), Qt::SkipEmptyParts))
                args << QStringLiteral("NULL::") + type.trimmed();
            templateSql = (definition_.node.kind == QLatin1String("procedure") ? QStringLiteral("CALL ")
                                                                               : QStringLiteral("SELECT ")) +
                          quote(definition_.node.schema) + QLatin1Char('.') +
                          quote(definition_.node.object) + QLatin1Char('(') +
                          args.join(QStringLiteral(", ")) + QStringLiteral(");");
        } else if (oracle || jdbc) {
            QHash<int, QString> inputs;
            for (int row = 0; row < params->rowCount(); ++row) {
                const auto *value = params->item(row, 2);
                if (value->isEditable())
                    inputs.insert(value->data(Qt::UserRole).toInt(), value->text());
            }
            templateSql = jdbc ? quesail::jdbcDebugCallSql(profile_.driver, definition_, inputs)
                               : quesail::oracleRoutineCallSql(profile_, definition_, inputs);
        } else if (postgres) {
            templateSql = postgresInvocation();
        } else {
            templateSql = quesail::sourceCallSql(profile_, definition_);
        }
    } catch (...) {
        templateSql = quesail::usesGaussJdbc(profile_.driver)
                          ? QStringLiteral("CALL ") + definition_.node.object + QStringLiteral("();")
                          : QString{};
    }
    invocation->setPlainText(templateSql);
    layout->addWidget(new QLabel(QStringLiteral("调用 SQL（可直接编辑）")));
    layout->addWidget(invocation, 1);
    auto *invocationError = new QLabel;
    invocationError->setTextFormat(Qt::PlainText);
    invocationError->setWordWrap(true);
    invocationError->hide();
    layout->addWidget(invocationError);
    connect(params, &QStandardItemModel::itemChanged, &dialog,
            [this, postgres, invocation, invocationError, postgresInvocation, oracle, jdbc, params, templateSql](QStandardItem *item) {
                if (item->column() != 2)
                    return;
                if (postgres) {
                    try {
                        invocation->setPlainText(postgresInvocation());
                        invocationError->hide();
                    } catch (const std::exception &error) {
                        invocation->clear();
                        invocationError->setText(QString::fromUtf8(error.what()));
                        invocationError->show();
                    }
                    return;
                }
                if (oracle || jdbc) {
                    QHash<int, QString> inputs;
                    for (int row = 0; row < params->rowCount(); ++row) {
                        const auto *value = params->item(row, 2);
                        if (value->isEditable())
                            inputs.insert(value->data(Qt::UserRole).toInt(), value->text());
                    }
                    try {
                        invocation->setPlainText(jdbc ? quesail::jdbcDebugCallSql(profile_.driver, definition_, inputs)
                                                      : quesail::oracleRoutineCallSql(profile_, definition_, inputs));
                        invocationError->hide();
                    } catch (const std::exception &error) {
                        invocation->clear();
                        invocationError->setText(QString::fromUtf8(error.what()));
                        invocationError->show();
                    }
                    return;
                }
                auto sql = templateSql;
                int search = 0;
                for (int i = 0; i < params->rowCount(); ++i) {
                    const auto value = params->item(i, 2)->text().trimmed();
                    const int pos = sql.indexOf(QStringLiteral("NULL"), search, Qt::CaseSensitive);
                    if (pos < 0)
                        break;
                    sql.replace(pos, 4, value.isEmpty() ? QStringLiteral("NULL") : value);
                    search = pos + int(value.size());
                }
                invocation->setPlainText(sql);
            });

    auto *attach = new quesail::ui::TextInput;
    attach->setObjectName(QStringLiteral("debugAttachId"));
    attach->setPlaceholderText(
        capabilities_.backend == quesail::DebugBackend::Oracle
            ? QStringLiteral("外部会话调试 ID（INITIALIZE 返回值）")
        : capabilities_.backend == quesail::DebugBackend::OpenGauss
            ? QStringLiteral("turn_on 返回的节点名")
            : QStringLiteral("目标 backend PID（可空；空表示任意调用会话）"));
    auto *port = new quesail::ui::NumberInput;
    port->setRange(0, 65535);
    port->setPrefix(QStringLiteral("端口 "));
    port->setVisible(false);
    attach->hide();
    layout->addWidget(attach);
    layout->addWidget(port);
    auto *help = new QLabel(
        yashan ? QStringLiteral("崖山 JDBC 独立会话会回滚未提交的事务。")
        : dameng ? QStringLiteral("dmdbg 在独立会话执行调用。例程可以提交事务。")
                 : QStringLiteral("直接调试使用独立目标连接，完成或停止后回滚未提交事务；显式提交与 DDL 无法撤销。"));
    help->setWordWrap(true);
    help->setTextFormat(Qt::PlainText);
    layout->addWidget(help);
    connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
            [this, attach, port, paramView, invocation](int index) {
                attach->setVisible(index == 1);
                port->setVisible(index == 1 && capabilities_.backend == quesail::DebugBackend::OpenGauss);
                paramView->setEnabled(index == 0);
                invocation->setEnabled(index == 0);
            });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("启动调试"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    start_ = {};
    start_.definition = definition_;
    start_.invocation = invocation->toPlainText();
    start_.inContext = capabilities_.context && mode->currentIndex() == 1;
    start_.attachId = attach->text().trimmed();
    start_.attachNode = attach->text().trimmed();
    start_.attachPort = port->value();
    start_.targetPid = attach->text().toInt();
    frame_ = 0;
    snapshot_.state = start_.inContext ? quesail::DebugState::Waiting
                                       : quesail::DebugState::Starting;
    appendOutput(start_.inContext ? QStringLiteral("等待目标会话…") : QStringLiteral("启动独立目标会话…"));
    controller_->start(start_, breakpoints_, watches_);
}

void DebugPane::startMySqlTestCopy(bool recordTrace) {
    const auto activeProfile = mysqlTestProfile_.value_or(profile_);
    const QString dbName = activeProfile.database.isEmpty() ? definition_.node.database : activeProfile.database;

    int paramCount = 0;
    for (const auto &parameter : definition_.parameters) {
        if (!parameter.detail.startsWith(QStringLiteral("RETURN ")))
            ++paramCount;
    }

    if (paramCount == 0) {
        start_ = {};
        start_.definition = definition_;
        start_.recordTrace = recordTrace;
        start_.invocation = quesail::trText(QStringLiteral("调试库 %1 / %2")).arg(activeProfile.name, dbName);
        frame_ = 0;
        snapshot_.state = quesail::DebugState::Starting;
        timelineBar_->clear();
        code_->clearDebugVariables();
        code_->clearDebugLineProfile();
        if (source_) { source_->clearDebugVariables(); source_->clearDebugLineProfile(); }
        appendOutput(recordTrace ? QStringLiteral("正在录制完整执行轨迹…") : QStringLiteral("正在创建并启动调试会话…"));
        controller_->start(start_, breakpoints_, {});
        return;
    }

    const QPointer<DebugPane> self(this);
    const auto launch = showMySqlDebugStartDialog(
        this, controller_, activeProfile, dbName, definition_, recordTrace);
    if (!self)
        return;
    if (!launch.accepted) {
        if (launch.switchDbRequested)
            emit mysqlTestCopyRequested();
        return;
    }
    start_ = {};
    start_.definition = definition_;
    start_.recordTrace = launch.recordTrace;
    start_.mysqlArguments = launch.arguments;
    start_.invocation = launch.invocationSummary;
    frame_ = 0;
    snapshot_.state = quesail::DebugState::Starting;
    timelineBar_->clear();
    if (diagnosticsPanel_) diagnosticsPanel_->clearAll();
    code_->clearDebugVariables();
    code_->clearDebugLineProfile();
    code_->clearDebugVariableSlice();
    if (source_) { source_->clearDebugVariables(); source_->clearDebugLineProfile(); source_->clearDebugVariableSlice(); }
    appendOutput(start_.recordTrace ? QStringLiteral("正在录制完整执行轨迹…") : QStringLiteral("正在创建并启动调试会话…"));
    controller_->start(start_, breakpoints_, {});
}

void DebugPane::applySnapshot(const quesail::DebugSnapshot &snapshot) {
    snapshot_ = snapshot;
    const bool paused = snapshot.state == quesail::DebugState::Paused;
    timelineBar_->setLiveSessionActive(paused);
    if (!snapshot.traceSteps.isEmpty()) {
        timelineBar_->loadTrace(snapshot.traceSteps, snapshot.error.isEmpty() ? 0 : int(snapshot.traceSteps.size()) - 1);
        if (const auto *selected = timelineBar_->currentSnapshot()) renderSnapshotState(*selected, true);
        appendOutput(quesail::trText(QStringLiteral("轨迹录制完成，共捕获 %1 步（事务已回滚），可拖动上方时间轴回放。")).arg(int(snapshot.traceSteps.size())));
    } else if (paused) { timelineBar_->recordStep(snapshot); renderSnapshotState(snapshot, false);
    } else { renderSnapshotState(snapshot, false); }
    if (!snapshot.error.isEmpty()) {
        showBanner(snapshot.error, true, capabilities_.backend != quesail::DebugBackend::None, supportsMySqlTestCopy(), true);
        appendOutput(snapshot.error);
        if (!paused && snapshot.traceSteps.isEmpty()) panels_->setCurrentWidget(output_);
    } else {
        hideBanner();
        if ((paused || !snapshot.traceSteps.isEmpty()) && panels_->currentIndex() == 5) panels_->setCurrentIndex(0);
    }
    if (!snapshot.executableLines.isEmpty() || !snapshot.lineStats.isEmpty()) {
        code_->setDebugLineProfile(snapshot.executableLines, snapshot.lineStats);
        if (source_ && viewingActiveRoutine()) {
            const int offset = sourceToCodeLineOffset();
            QSet<int> srcExec;
            for (int ln : snapshot.executableLines) srcExec.insert(ln + offset);
            QMap<int, quesail::DebugLineProfile> srcStats;
            for (auto it = snapshot.lineStats.cbegin(); it != snapshot.lineStats.cend(); ++it)
                srcStats.insert(it.key() + offset, it.value());
            source_->setDebugLineProfile(srcExec, srcStats);
        }
    }
    if (!paused) capabilities_.ready = false;
    if (!snapshot.output.isEmpty()) appendOutput(snapshot.output);
    updateControls();
    emit activityChanged();
}

void DebugPane::renderSnapshotState(const quesail::DebugSnapshot &snapshot, bool replayMode) {
    frame_ = snapshot.selectedFrame;
    status_->setText(quesail::debugStateName(snapshot.state) +
                     (snapshot.routine.isEmpty()
                          ? QString{}
                          : QStringLiteral(" · ") + snapshot.routine + QStringLiteral(":") + QString::number(snapshot.line)));
    variables_->removeRows(0, variables_->rowCount()); parameters_->removeRows(0, parameters_->rowCount());
    watchModel_->removeRows(0, watchModel_->rowCount()); stack_->removeRows(0, stack_->rowCount());
    for (const auto &v : snapshot.variables) appendVariableRows((v.parameter ? parameters_ : variables_)->invisibleRootItem(), v);
    for (const auto &v : snapshot.watches) appendVariableRows(watchModel_->invisibleRootItem(), v);
    for (const auto &frame : snapshot.frames) {
        auto *item = makeCell(frame.routine + QStringLiteral(" : ") + QString::number(frame.line));
        item->setData(frame.index, Qt::UserRole); auto font = item->font(); font.setBold(frame.index == 0); item->setFont(font);
        stack_->appendRow({item, makeCell(frame.arguments)});
    }
    if (!snapshot.source.isEmpty() && snapshot.source != code_->toPlainText()) code_->setPlainText(snapshot.source);
    const bool showAtLine = snapshot.state == quesail::DebugState::Paused || replayMode;
    int line = snapshot.line;
    for (const auto &frame : snapshot.frames) if (frame.index == snapshot.selectedFrame) line = frame.line;
    const int activeLine = (showAtLine || !snapshot.error.isEmpty()) && snapshot.selectedFrame == 0 ? line : 0;
    const int srcLine = (activeLine > 0 && viewingActiveRoutine()) ? activeLine + sourceToCodeLineOffset() : 0;
    code_->setDebugExecutionLine(activeLine, snapshot.error);
    if (source_) source_->setDebugExecutionLine(srcLine, snapshot.error);
    if (showAtLine && !snapshot.variables.isEmpty()) {
        code_->setDebugVariables(snapshot.variables, activeLine, replayMode);
        if (source_ && viewingActiveRoutine()) source_->setDebugVariables(snapshot.variables, srcLine, replayMode);
    } else { code_->clearDebugVariables(); if (source_) source_->clearDebugVariables(); }
    if (showAtLine && line > 0) {
        if (const auto block = code_->document()->findBlockByNumber(line - 1); block.isValid()) { code_->setTextCursor(QTextCursor(block)); code_->centerCursor(); }
    }
    if (!showAtLine && snapshot.error.isEmpty()) { code_->setDebugExecutionLine(0); if (source_) source_->setDebugExecutionLine(0); }
    renderBreakpoints();
}

QString DebugPane::sourceKey() const {
    return snapshot_.sourceKey.isEmpty() ? definition_.node.key : snapshot_.sourceKey;
}

QString DebugPane::sourceRoutine() const {
    for (const auto &f : snapshot_.frames)
        if (f.index == frame_)
            return f.routine;
    return definition_.node.object;
}

QString DebugPane::sourceSchema() const {
    for (const auto &f : snapshot_.frames)
        if (f.index == frame_ && !f.schema.isEmpty())
            return f.schema;
    return definition_.node.schema;
}

void DebugPane::renderBreakpoints() {
    updating_ = true;
    bpModel_->removeRows(0, bpModel_->rowCount());
    QMap<int, QPair<bool, QString>> markers;
    QMap<int, QPair<bool, QString>> sourceMarkers;
    const int offset = sourceToCodeLineOffset();
    const bool syncSource = viewingActiveRoutine();
    for (const auto &b : breakpoints_) {
        auto *enabled = makeCell({});
        enabled->setCheckable(true);
        enabled->setCheckState(b.enabled ? Qt::Checked : Qt::Unchecked);
        bpModel_->appendRow(
            {enabled, makeCell(b.schema + QLatin1Char('.') + b.routine),
             makeCell(QString::number(b.line)), makeCell(b.condition),
             makeCell(b.hitCount ? QString::number(b.hitCount) : QStringLiteral("每次")),
             makeCell(b.logMessage)});
        if ((!sourceKey().isEmpty() && b.key == sourceKey()) ||
            (b.routine == sourceRoutine() && b.schema == sourceSchema())) {
            const QString tip = b.condition + (b.hitCount
                ? quesail::trText(QStringLiteral("\n第 %1 次命中暂停")).arg(b.hitCount)
                : QString{}) + (!b.logMessage.isEmpty()
                ? quesail::trText(QStringLiteral("\n日志断点：%1")).arg(b.logMessage)
                : QString{});
            markers[b.line] = {b.enabled, tip};
            if (syncSource)
                sourceMarkers[b.line + offset] = {b.enabled, tip};
        }
    }
    code_->setDebugBreakpoints(markers);
    if (source_)
        source_->setDebugBreakpoints(sourceMarkers);
    updating_ = false;
}

void DebugPane::toggleBreakpoint(int line, bool disable) {
    if (controller_->busy() ||
        capabilities_.backend == quesail::DebugBackend::None ||
        capabilities_.backend == quesail::DebugBackend::SqlServerExternal)
        return;
    const auto key = sourceKey();
    for (int i = 0; i < int(breakpoints_.size()); ++i) {
        if (breakpoints_[i].line == line && breakpoints_[i].key == key &&
            breakpoints_[i].routine == sourceRoutine()) {
            if (disable)
                breakpoints_[i].enabled = !breakpoints_[i].enabled;
            else
                breakpoints_.removeAt(i);
            renderBreakpoints();
            sync();
            emit changed();
            return;
        }
    }
    quesail::DebugBreakpoint b;
    b.key = key;
    b.routine = sourceRoutine();
    b.schema = sourceSchema();
    b.line = line;
    breakpoints_ << b;
    renderBreakpoints();
    sync();
    emit changed();
}

void DebugPane::editBreakpoint(int row) {
    if (controller_->busy() || row < 0 || row >= int(breakpoints_.size()) ||
        capabilities_.backend == quesail::DebugBackend::Dameng ||
        capabilities_.backend == quesail::DebugBackend::YashanDb)
        return;
    const bool mysqlCopy = capabilities_.backend == quesail::DebugBackend::MySqlTestCopy;
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("断点条件"));
    auto *layout = new QFormLayout(&dialog);
    auto *condition = new quesail::ui::TextInput;
    condition->setText(breakpoints_[row].condition);
    condition->setMaxLength(mysqlCopy ? 1024 : 4096);
    auto *count = new quesail::ui::NumberInput;
    count->setRange(0, 1000000000);
    count->setSpecialValueText(QStringLiteral("每次"));
    count->setValue(breakpoints_[row].hitCount);
    layout->addRow(capabilities_.backend == quesail::DebugBackend::InterSystems
                       ? QStringLiteral("ObjectScript 条件")
                       : mysqlCopy
                             ? QStringLiteral("布尔表达式（服务端下推求值）")
                             : QStringLiteral("布尔表达式（暂停快照求值）"),
                   condition);
    layout->addRow(QStringLiteral("仅第 N 次到达时暂停"), count);
    quesail::ui::TextInput *logInput = nullptr;
    if (mysqlCopy) {
        logInput = new quesail::ui::TextInput;
        logInput->setText(breakpoints_[row].logMessage);
        logInput->setMaxLength(4096);
        logInput->setPlaceholderText(QStringLiteral("留空则暂停；填写如 v_tier={v_tier} 仅输出日志"));
        layout->addRow(QStringLiteral("日志模板（不暂停）"), logInput);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    breakpoints_[row].condition = condition->text();
    breakpoints_[row].hitCount = count->value();
    if (logInput) breakpoints_[row].logMessage = logInput->text();
    renderBreakpoints();
    sync();
    emit changed();
}

void DebugPane::sync() {
    if (controller_->active() && !controller_->busy())
        controller_->refresh(frame_, breakpoints_, watches_);
}

void DebugPane::addWatch() {
    if (watches_.size() >= 128 ||
        capabilities_.backend == quesail::DebugBackend::MySqlTestCopy)
        return;
    bool ok = false;
    const auto selection = code_->textCursor().selectedText();
    const auto expression = QInputDialog::getText(
        this, QStringLiteral("添加监视"),
        QStringLiteral("变量或 SQL 表达式（使用暂停快照；函数在控制连接执行）"),
        QLineEdit::Normal, selection, &ok).trimmed();
    if (!ok || expression.isEmpty() || expression.size() > 4096 || watches_.contains(expression))
        return;
    watches_ << expression;
    watchModel_->appendRow({makeCell(expression), makeCell({}), makeCell(QStringLiteral("等待暂停"))});
    sync();
    emit changed();
}

void DebugPane::insertOutput() {
    if (source_->isReadOnly()) {
        appendOutput(QStringLiteral("当前定义只读或尚未载入，不能插入调试语句。"));
        return;
    }
    if (active()) {
        appendOutput(QStringLiteral("请结束交互调试后修改例程定义。"));
        return;
    }
    if (quesail::supportsSplFileTrace(profile_.driver) && !quesail::canTraceSplDefinition(definition_))
        return;
    const auto candidates = quesail::discoverDebugVariables(
        source_->toPlainText(), profile_.driver,
        source_->textCursor().blockNumber() + 1, definition_.parameters);
    quesail::ui::Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("debugVariablePicker"));
    dialog.setWindowTitle(QStringLiteral("选择输出变量"));
    dialog.resize(500, 440);
    auto *layout = new QVBoxLayout(&dialog);
    auto *help = new QLabel(QStringLiteral("从参数与光标前的声明中发现候选变量；可补充未识别的变量路径。"));
    help->setWordWrap(true);
    layout->addWidget(help);
    auto *list = new QListWidget;
    for (const auto &v : candidates) {
        auto *item = new QListWidgetItem(v.name + QStringLiteral(" · ") + v.type, list);
        item->setData(Qt::UserRole, v.name);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    layout->addWidget(list);
    auto *manual = new quesail::ui::TextInput;
    manual->setPlaceholderText(QStringLiteral("可选：补充变量路径，逗号分隔"));
    layout->addWidget(manual);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    QStringList names;
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->checkState() == Qt::Checked)
            names << list->item(i)->data(Qt::UserRole).toString();
    for (const auto &s : manual->text().split(QLatin1Char(','), Qt::SkipEmptyParts))
        names << s.trimmed();
    names.removeDuplicates();
    if (names.isEmpty())
        return;
    try {
        const auto sql = quesail::debugOutputSql(profile_.driver, names,
                                                 definition_.node.kind == QLatin1String("function"));
        if (quesail::supportsSplFileTrace(profile_.driver))
            insertSplTraceSql(sql);
        else {
            emit sourceInsertionRequested(sql);
            appendOutput(QStringLiteral("已插入到定义光标位置；请核对并保存例程。"));
        }
    } catch (const std::exception &e) {
        appendOutput(QString::fromUtf8(e.what()));
    }
}

void DebugPane::executePreview(const QString &sql, const QString &title) {
    if (active())
        return;
    if (profile_.readOnly) {
        appendOutput(QStringLiteral("只读连接不能执行调试辅助语句。"));
        return;
    }
    quesail::ui::Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("debugSqlPreview"));
    dialog.setWindowTitle(title);
    dialog.resize(720, 420);
    auto *layout = new QVBoxLayout(&dialog);
    auto *preview = new SqlReadOnlyView;
    preview->setDatabaseKind(profile_.driver);
    preview->setSourceSql(sql);
    layout->addWidget(preview);
    auto *help = new QLabel(QStringLiteral("将在独立连接执行以上 SQL。DDL 和已提交更改不会因停止而撤销。"));
    help->setWordWrap(true);
    layout->addWidget(help);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("执行 SQL"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted)
        controller_->execute(profile_, sql);
}

void DebugPane::insertSplTraceStart() {
    if (!quesail::canTraceSplDefinition(definition_) || source_->isReadOnly())
        return;
    bool accepted = false;
    const auto path = QInputDialog::getText(
        this, QStringLiteral("SPL 追踪文件"),
        QStringLiteral("输入数据库服务器上可写的新文件路径。运行追踪前请确认文件尚不存在。"),
        QLineEdit::Normal,
        QStringLiteral("quesail-") + QUuid::createUuid().toString(QUuid::Id128) + QStringLiteral(".trace"),
        &accepted);
    if (!accepted)
        return;
    try {
        insertSplTraceSql(quesail::splTraceStartSql(path));
    } catch (const std::exception &error) {
        appendOutput(QString::fromUtf8(error.what()));
    }
}

void DebugPane::insertSplTraceSql(const QString &sql) {
    if (active() || !quesail::canTraceSplDefinition(definition_) || source_->isReadOnly())
        return;
    auto cursor = source_->textCursor();
    if (cursor.hasSelection() || !cursor.block().text().trimmed().isEmpty()) {
        appendOutput(QStringLiteral("请先把定义光标放在 SPL 可执行语句区的空行。"));
        return;
    }
    cursor.movePosition(QTextCursor::StartOfBlock);
    source_->setTextCursor(cursor);
    emit sourceInsertionRequested(sql);
    appendOutput(QStringLiteral("已插入 SPL 追踪语句。请检查定义，并在测试环境中保存和调用。"));
}

void DebugPane::openSplTrace() {
    const auto path = QFileDialog::getOpenFileName(
        this, QStringLiteral("打开本地 SPL 追踪文件"),
        quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("追踪文件 (*.trace *.log *.out *.txt);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    try {
        auto document = quesail::readScriptDocument(path);
        splTraceOutput_->setPlainText(document.text);
        collapse_->setChecked(true);
        panels_->setCurrentWidget(splTraceOutput_);
        appendOutput(QStringLiteral("已载入本地 SPL 追踪文件。"));
    } catch (const std::exception &error) {
        const auto message = quesail::trText(QStringLiteral("无法打开追踪文件。对于其他编码，请先转成 UTF-8。\n%1"))
                                 .arg(QString::fromUtf8(error.what()));
        showBanner(message, true, false, false, true);
        appendOutput(message);
        return;
    }
    hideBanner();
}

void DebugPane::openCallQuery() {
    try {
        emit queryRequested(quesail::sourceCallSql(profile_, definition_));
    } catch (const std::exception &error) {
        appendOutput(QString::fromUtf8(error.what()));
    }
}

QJsonObject DebugPane::sessionState() const {
    QJsonArray bps, watches;
    for (const auto &b : breakpoints_)
        bps << quesail::debugBreakpointJson(b);
    for (const auto &expression : watches_)
        watches << expression;
    return {
        {QStringLiteral("breakpoints"), bps},
        {QStringLiteral("watches"), watches},
        {QStringLiteral("runId"), runId_},
        {QStringLiteral("splitter"), QString::fromLatin1(splitter_->saveState().toBase64())},
        {QStringLiteral("panelsOpen"), collapse_->isChecked()}};
}

void DebugPane::restoreState(const QJsonObject &state) {
    breakpoints_.clear();
    watches_.clear();
    for (const auto &value : state[QStringLiteral("breakpoints")].toArray()) {
        if (breakpoints_.size() >= 512)
            break;
        breakpoints_ << quesail::debugBreakpointFromJson(value.toObject());
    }
    for (const auto &value : state[QStringLiteral("watches")].toArray()) {
        if (watches_.size() >= 128)
            break;
        watches_ << value.toString().left(4096);
    }
    const auto id = state[QStringLiteral("runId")].toString();
    if (QRegularExpression(QStringLiteral("^[a-fA-F0-9]{32}$")).match(id).hasMatch())
        runId_ = id;
    splitter_->restoreState(QByteArray::fromBase64(state[QStringLiteral("splitter")].toString().toLatin1()));
    collapse_->setChecked(state[QStringLiteral("panelsOpen")].toBool(true));
    renderBreakpoints();
}

void DebugPane::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    keymap_->setCurrentIndex(QSettings().value(QStringLiteral("debugger/keymap"), 0).toInt() == 1 ? 1 : 0);
    updateKeymap();
}
