// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dump_config_dialog.hpp"
#include "quesail/dump_executor.hpp"
#include "quesail/i18n.hpp"
#include "result_grid.hpp"
#include "task_center.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QStackedWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QVBoxLayout>
#include <thread>

namespace quesail::ui {
namespace {
enum ProgCol {
    ProgTarget = 0,
    ProgState = 1,
    ProgPhase = 2,
    ProgTime = 3,
    ProgSize = 4,
    ProgDetail = 5,
    ProgCount = 6,
};

QString progStateLabel(DumpTargetRunState s) {
    switch (s) {
    case DumpTargetRunState::Pending: return quesail::trText(QStringLiteral("等待中"));
    case DumpTargetRunState::Running: return quesail::trText(QStringLiteral("导出中"));
    case DumpTargetRunState::Succeeded: return quesail::trText(QStringLiteral("完成"));
    case DumpTargetRunState::Failed: return quesail::trText(QStringLiteral("失败"));
    case DumpTargetRunState::Cancelled: return quesail::trText(QStringLiteral("已取消"));
    }
    return {};
}

QColor progStateColor(DumpTargetRunState s) {
    const auto& c = quesail::activeThemeSpec().colors;
    switch (s) {
    case DumpTargetRunState::Succeeded: return parseThemeColor(c.success, Qt::darkGreen);
    case DumpTargetRunState::Failed: return parseThemeColor(c.danger, Qt::red);
    case DumpTargetRunState::Running: return parseThemeColor(c.accentText, Qt::blue);
    case DumpTargetRunState::Cancelled: return parseThemeColor(c.warning, Qt::darkYellow);
    case DumpTargetRunState::Pending: break;
    }
    return parseThemeColor(c.textMuted, Qt::gray);
}

} // namespace

QWidget* DumpConfigDialog::buildStep2Page(QWidget* parent) {
    auto* page = new QWidget(parent);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(10);

    // Cross-schema dependency preflight card
    preflightCard_ = qobject_cast<QFrame*>(buildCard(page, quesail::trText(QStringLiteral("跨模式依赖预检")), QStringLiteral("dumpPreflightCard")));
    auto* pfLay = qobject_cast<QVBoxLayout*>(preflightCard_->layout());
    preflightTitle_ = new QLabel(quesail::trText(QStringLiteral("正在检测跨模式引用")), preflightCard_);
    preflightTitle_->setObjectName(QStringLiteral("dumpMutedText"));
    preflightTitle_->setWordWrap(true);
    pfLay->addWidget(preflightTitle_);
    preflightDetails_ = new QPlainTextEdit(preflightCard_);
    preflightDetails_->setObjectName(QStringLiteral("dumpPreflightDetails"));
    preflightDetails_->setReadOnly(true);
    preflightDetails_->setMaximumHeight(92);
    pfLay->addWidget(preflightDetails_);
    preflightDetails_->hide();

    auto* pfBtns = new QHBoxLayout;
    autoAddDepsBtn_ = new PushButton(quesail::trText(QStringLiteral("自动加入引用对象")), preflightCard_);
    autoAddDepsBtn_->setObjectName(QStringLiteral("dumpAutoAddDepsBtn"));
    ignoreDepsBtn_ = new PushButton(quesail::trText(QStringLiteral("仍然导出")), preflightCard_);
    pfBtns->addWidget(autoAddDepsBtn_);
    pfBtns->addWidget(ignoreDepsBtn_);
    pfBtns->addStretch();
    pfLay->addLayout(pfBtns);
    autoAddDepsBtn_->hide();
    ignoreDepsBtn_->hide();
    lay->addWidget(preflightCard_);

    // CLI equivalent preview card
    auto* cliCard = buildCard(page, quesail::trText(QStringLiteral("命令行等价预览（已隐藏密码）")), QStringLiteral("dumpCliCard"));
    auto* cliLay = qobject_cast<QVBoxLayout*>(cliCard->layout());
    auto* cliRow = new QHBoxLayout;
    cliPreview_ = new QPlainTextEdit(cliCard);
    cliPreview_->setObjectName(QStringLiteral("dumpCliPreview"));
    cliPreview_->setReadOnly(true);
    cliPreview_->setMaximumHeight(68);
    cliPreview_->setFont(QFont(QStringLiteral("Menlo"), 11));
    copyCliBtn_ = new PushButton(quesail::trText(QStringLiteral("复制命令")), cliCard);
    copyCliBtn_->setObjectName(QStringLiteral("dumpCopyCliBtn"));
    cliRow->addWidget(cliPreview_, 1);
    cliRow->addWidget(copyCliBtn_, 0, Qt::AlignTop);
    cliLay->addLayout(cliRow);
    lay->addWidget(cliCard);

    // Per-target progress card
    auto* progCard = buildCard(page, quesail::trText(QStringLiteral("目标导出进度与结果")));
    auto* pLay = qobject_cast<QVBoxLayout*>(progCard->layout());
    progressHeading_ = new QLabel(quesail::trText(QStringLiteral("准备就绪，点击开始转储")), progCard);
    progressHeading_->setObjectName(QStringLiteral("dumpMutedText"));
    pLay->addWidget(progressHeading_);
    overallProgress_ = new QProgressBar(progCard);
    overallProgress_->setObjectName(QStringLiteral("dumpOverallProgress"));
    overallProgress_->setRange(0, 100);
    overallProgress_->setValue(0);
    pLay->addWidget(overallProgress_);

    progressModel_ = new QStandardItemModel(0, ProgCount, progCard);
    progressModel_->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("目标")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("进度 / 阶段")),
        quesail::trText(QStringLiteral("耗时")),
        quesail::trText(QStringLiteral("输出大小")),
        quesail::trText(QStringLiteral("结果 / 错误")),
    });
    progressTable_ = new ObjectGrid(progCard);
    progressTable_->setObjectName(QStringLiteral("dumpProgressTable"));
    progressTable_->setModel(progressModel_);
    auto* progHeader = progressTable_->horizontalHeader();
    progHeader->setStretchLastSection(true);
    progHeader->setSectionResizeMode(QHeaderView::Interactive);
    progHeader->setSectionResizeMode(ProgDetail, QHeaderView::Stretch);
    progressTable_->verticalHeader()->hide();
    progressTable_->verticalHeader()->setDefaultSectionSize(32);
    progressTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    progressTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    progressTable_->setAlternatingRowColors(true);
    pLay->addWidget(progressTable_, 1);
    lay->addWidget(progCard, 1);

    // Footer buttons
    auto* footer = new QHBoxLayout;
    backBtn_ = new PushButton(quesail::trText(QStringLiteral("上一步")), page);
    runBtn_ = new PushButton(quesail::trText(QStringLiteral("开始转储")), page);
    runBtn_->setObjectName(QStringLiteral("dumpStartBtn"));
    stopBtn_ = new PushButton(quesail::trText(QStringLiteral("停止")), page);
    retryFailedBtn_ = new PushButton(quesail::trText(QStringLiteral("仅重试失败项")), page);
    retryFailedBtn_->setObjectName(QStringLiteral("dumpRetryFailedBtn"));
    openFileBtn_ = new PushButton(quesail::trText(QStringLiteral("打开文件")), page);
    openFolderBtn_ = new PushButton(quesail::trText(QStringLiteral("打开所在文件夹")), page);
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), page);
    stopBtn_->setEnabled(false);
    retryFailedBtn_->setEnabled(false);
    openFileBtn_->setEnabled(false);
    openFolderBtn_->setEnabled(false);
    footer->addWidget(backBtn_);
    footer->addWidget(runBtn_);
    footer->addWidget(stopBtn_);
    footer->addWidget(retryFailedBtn_);
    footer->addStretch();
    footer->addWidget(openFileBtn_);
    footer->addWidget(openFolderBtn_);
    footer->addWidget(closeBtn_);
    lay->addLayout(footer);

    connect(copyCliBtn_, &QPushButton::clicked, this, [this] {
        if (auto* cb = QApplication::clipboard())
            cb->setText(cliPreview_->toPlainText());
    });
    connect(autoAddDepsBtn_, &QPushButton::clicked, this, &DumpConfigDialog::autoIncludeReferencedDependencies);
    connect(ignoreDepsBtn_, &QPushButton::clicked, this, [this] {
        preflightDetails_->hide();
        autoAddDepsBtn_->hide();
        ignoreDepsBtn_->hide();
        preflightTitle_->setText(quesail::trText(QStringLiteral("已忽略跨模式依赖提示，将继续按当前目标导出。")));
    });
    connect(backBtn_, &QPushButton::clicked, this, &DumpConfigDialog::returnToStep1);
    connect(runBtn_, &QPushButton::clicked, this, [this] { startDumpExecution(); });
    connect(stopBtn_, &QPushButton::clicked, this, &DumpConfigDialog::cancelDumpExecution);
    connect(retryFailedBtn_, &QPushButton::clicked, this, [this] {
        if (!failedTargetIndices_.isEmpty())
            startDumpExecution(failedTargetIndices_);
    });
    connect(openFileBtn_, &QPushButton::clicked, this, [this] { openDumpArtifact(false); });
    connect(openFolderBtn_, &QPushButton::clicked, this, [this] { openDumpArtifact(true); });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);
    return page;
}

void DumpConfigDialog::enterStep2() {
    if (!validateDumpConfig(config_, profile_.driver).valid)
        return;
    preflightCard_->show();
    stepBadge1_->setObjectName(QStringLiteral("dumpStepInactive"));
    stepBadge2_->setObjectName(QStringLiteral("dumpStepActive"));
    stepBadge1_->style()->unpolish(stepBadge1_);
    stepBadge1_->style()->polish(stepBadge1_);
    stepBadge2_->style()->unpolish(stepBadge2_);
    stepBadge2_->style()->polish(stepBadge2_);

    updateCliPreview();

    // Initialize progress rows
    progressModel_->setRowCount(int(config_.targets.size()));
    for (int i = 0; i < config_.targets.size(); ++i) {
        progressModel_->setItem(i, ProgTarget, new QStandardItem(config_.targets[i].label()));
        auto* st = new QStandardItem(progStateLabel(DumpTargetRunState::Pending));
        st->setForeground(progStateColor(DumpTargetRunState::Pending));
        progressModel_->setItem(i, ProgState, st);
        progressModel_->setItem(i, ProgPhase, new QStandardItem(quesail::trText(QStringLiteral("等待中"))));
        progressModel_->setItem(i, ProgTime, new QStandardItem(QStringLiteral("—")));
        progressModel_->setItem(i, ProgSize, new QStandardItem(QStringLiteral("—")));
        progressModel_->setItem(i, ProgDetail, new QStandardItem(QString{}));
    }
    autoFitGridColumns(progressTable_, 360, 72, 120);
    progressHeading_->setText(
        quesail::trText(QStringLiteral("已就绪，共 %1 个目标")).arg(config_.targets.size()));
    overallProgress_->setValue(0);

    stack_->setCurrentIndex(1);
    startPreflightScan();
}

void DumpConfigDialog::returnToStep1() {
    if (running_) return;
    stepBadge1_->setObjectName(QStringLiteral("dumpStepActive"));
    stepBadge2_->setObjectName(QStringLiteral("dumpStepInactive"));
    stepBadge1_->style()->unpolish(stepBadge1_);
    stepBadge1_->style()->polish(stepBadge1_);
    stepBadge2_->style()->unpolish(stepBadge2_);
    stepBadge2_->style()->polish(stepBadge2_);
    stack_->setCurrentIndex(0);
}

void DumpConfigDialog::updateCliPreview() {
    cliPreview_->setPlainText(buildDumpCliPreview(profile_, config_));
}

void DumpConfigDialog::startPreflightScan() {
    if (preflightRunning_) return;
    preflightRunning_ = true;
    preflightDetails_->hide();
    autoAddDepsBtn_->hide();
    ignoreDepsBtn_->hide();
    preflightTitle_->setText(quesail::trText(QStringLiteral("正在检测跨模式引用")));

    QPointer<DumpConfigDialog> guard(this);
    const ConnectionProfile prof = profile_;
    const auto targets = config_.targets;
    std::thread([guard, prof, targets] {
        QVector<DumpCrossDependency> deps;
        try {
            auto copy = prof;
            copy.advanced.initialSql.clear();
            auto db = connectDatabase(copy);
            deps = detectCrossSchemaDependencies(*db, copy.driver, targets, cancellation());
        } catch (const std::exception&) {
        }
        if (!guard) return;
        QMetaObject::invokeMethod(guard.data(), [guard, deps] {
            if (!guard) return;
            guard->preflightRunning_ = false;
            guard->renderPreflightResult(deps);
        }, Qt::QueuedConnection);
    }).detach();
}

void DumpConfigDialog::renderPreflightResult(const QVector<DumpCrossDependency>& deps) {
    lastExternalDeps_ = deps;
    if (deps.isEmpty()) {
        preflightTitle_->setText(quesail::trText(QStringLiteral("未检测到未包含的跨模式依赖。")));
        preflightDetails_->hide();
        autoAddDepsBtn_->hide();
        ignoreDepsBtn_->hide();
        return;
    }
    preflightTitle_->setText(
        quesail::trText(QStringLiteral("检测到 %1 处跨模式依赖（目标未包含被引用对象）")).arg(deps.size()));
    QStringList lines;
    for (const auto& d : deps)
        lines << (QStringLiteral("· ") + d.summary());
    preflightDetails_->setPlainText(lines.join(QLatin1Char('\n')));
    preflightDetails_->show();
    autoAddDepsBtn_->show();
    ignoreDepsBtn_->show();
}

void DumpConfigDialog::autoIncludeReferencedDependencies() {
    if (lastExternalDeps_.isEmpty()) return;
    QSet<QString> existing;
    for (const auto& t : config_.targets)
        existing.insert(t.schema.toUpper());
    int added = 0;
    for (const auto& d : lastExternalDeps_) {
        const QString sc = d.targetSchema.trimmed();
        if (sc.isEmpty() || existing.contains(sc.toUpper()))
            continue;
        existing.insert(sc.toUpper());
        DumpTargetItem item;
        item.database = config_.targets.isEmpty() ? profile_.database : config_.targets.first().database;
        item.schema = sc;
        item.isSchema = true;
        item.includeData = config_.content.includeData;
        item.includeIndexes = config_.content.includeIndexes;
        item.includeConstraints = config_.content.includeConstraints;
        item.includeTriggers = config_.content.includeTriggers;
        item.compress = config_.compress;
        config_.targets.append(item);
        ++added;
    }
    if (added > 0) {
        rebuildTargetChipsAndTable();
        updateCliPreview();
        enterStep2();
    }
}

void DumpConfigDialog::setCredentialPrompter(std::function<bool(ConnectionProfile&)> prompter) {
    ensureCredentials_ = std::move(prompter);
}

void DumpConfigDialog::restoreFromSnapshot(const DumpTaskSnapshot& snapshot, const QString& restoredTaskId) {
    const QVector<DumpTargetItem> savedTargets = snapshot.config.targets;
    preselected_.clear();
    for (const auto& t : savedTargets) {
        CatalogNode n;
        n.database = t.database;
        n.schema = t.schema;
        n.object = t.table;
        n.name = !t.table.isEmpty() ? t.table : (!t.schema.isEmpty() ? t.schema : t.database);
        n.kind = !t.table.isEmpty() ? QStringLiteral("table")
            : (!t.schema.isEmpty() ? QStringLiteral("schema") : QStringLiteral("database"));
        preselected_.append(n);
    }
    applyConfigToUi(snapshot.config);
    populateObjectTree();
    config_.targets = savedTargets;
    rebuildTargetChipsAndTable();
    refreshValidation();

    hasStartedRun_ = snapshot.hasStartedRun || !restoredTaskId.isEmpty();
    running_ = false;
    activePresets_.clear();
    prePresetConfig_.reset();
    syncPresetButtonStates();

    preflightCard_->hide();
    stepBadge1_->setObjectName(QStringLiteral("dumpStepInactive"));
    stepBadge2_->setObjectName(QStringLiteral("dumpStepActive"));
    stepBadge1_->style()->unpolish(stepBadge1_);
    stepBadge1_->style()->polish(stepBadge1_);
    stepBadge2_->style()->unpolish(stepBadge2_);
    stepBadge2_->style()->polish(stepBadge2_);
    updateCliPreview();

    lastTargetResults_.clear();
    lastTargetResults_.reserve(config_.targets.size());
    for (int i = 0; i < config_.targets.size(); ++i) {
        DumpTargetProgress p;
        p.targetIndex = i;
        p.targetLabel = config_.targets[i].label();
        p.state = DumpTargetRunState::Pending;
        p.phase = quesail::trText(QStringLiteral("等待中"));
        lastTargetResults_.append(p);
    }
    for (const auto& r : snapshot.targetResults) {
        if (r.targetIndex >= 0 && r.targetIndex < lastTargetResults_.size())
            lastTargetResults_[r.targetIndex] = r;
    }

    progressModel_->setRowCount(int(config_.targets.size()));
    failedTargetIndices_.clear();
    allOutputFiles_.clear();
    int doneCount = 0;
    for (int i = 0; i < config_.targets.size(); ++i) {
        progressModel_->setItem(i, ProgTarget, new QStandardItem(config_.targets[i].label()));
        const auto& r = lastTargetResults_[i];
        auto* st = new QStandardItem(progStateLabel(r.state));
        st->setForeground(progStateColor(r.state));
        progressModel_->setItem(i, ProgState, st);
        progressModel_->setItem(i, ProgPhase, new QStandardItem(r.phase));
        progressModel_->setItem(i, ProgTime, new QStandardItem(
            r.elapsedMs > 0 ? QStringLiteral("%1s").arg(QString::number(double(r.elapsedMs) / 1000.0, 'f', 1))
                            : QStringLiteral("—")));
        progressModel_->setItem(i, ProgSize, new QStandardItem(
            r.bytesWritten > 0 ? QLocale().formattedDataSize(r.bytesWritten) : QStringLiteral("—")));
        const QString msg = !r.error.isEmpty() ? r.error
            : !r.outputFiles.isEmpty() ? QFileInfo(r.outputFiles.first()).fileName() : QString{};
        auto* dt = new QStandardItem(msg);
        dt->setToolTip(!r.error.isEmpty() ? r.error : r.outputFiles.join(QLatin1Char('\n')));
        progressModel_->setItem(i, ProgDetail, dt);
        if (r.state != DumpTargetRunState::Pending && r.state != DumpTargetRunState::Running)
            ++doneCount;
        if (r.state == DumpTargetRunState::Failed)
            failedTargetIndices_.append(i);
        for (const QString& f : r.outputFiles) {
            if (!allOutputFiles_.contains(f))
                allOutputFiles_.append(f);
        }
    }
    autoFitGridColumns(progressTable_, 360, 72, 120);
    const int total = std::max(1, int(config_.targets.size()));
    overallProgress_->setValue((doneCount * 100) / total);
    const QString summary = !failedTargetIndices_.isEmpty()
        ? quesail::trText(QStringLiteral("部分目标失败（%1 项可重试）")).arg(failedTargetIndices_.size())
        : (doneCount == int(config_.targets.size()) && doneCount > 0)
        ? quesail::trText(QStringLiteral("全部转储完成，共生成 %1 个文件")).arg(allOutputFiles_.size())
        : quesail::trText(QStringLiteral("已就绪，共 %1 个目标")).arg(config_.targets.size());
    progressHeading_->setText(summary);

    backBtn_->setEnabled(true);
    runBtn_->setEnabled(true);
    stopBtn_->setEnabled(false);
    retryFailedBtn_->setEnabled(!failedTargetIndices_.isEmpty());
    const bool hasOutputs = !allOutputFiles_.isEmpty();
    openFileBtn_->setEnabled(hasOutputs);
    openFolderBtn_->setEnabled(hasOutputs || QFileInfo::exists(config_.outputPath));

    stack_->setCurrentIndex(1);

    if (!restoredTaskId.isEmpty()) {
        setAttribute(Qt::WA_DeleteOnClose, false);
        quesail::ui::rememberTaskOrigin(restoredTaskId, this, true);
    }
}

void DumpConfigDialog::startDumpExecution(const QVector<int>& onlyIndices) {
    if (running_) return;
    if (config_.encrypt && config_.encryptPassword.isEmpty()) {
        returnToStep1();
        refreshValidation();
        if (advancedToggle_)
            advancedToggle_->setChecked(true);
        if (encryptPwdInput_)
            encryptPwdInput_->setFocus();
        return;
    }
    if (ensureCredentials_ && !ensureCredentials_(profile_))
        return;

    running_ = true;
    hasStartedRun_ = true;
    activeCancel_ = cancellation();
    failedTargetIndices_.clear();
    if (onlyIndices.isEmpty()) {
        allOutputFiles_.clear();
        lastTargetResults_.clear();
        lastTargetResults_.reserve(config_.targets.size());
        for (int i = 0; i < config_.targets.size(); ++i) {
            DumpTargetProgress p;
            p.targetIndex = i;
            p.targetLabel = config_.targets[i].label();
            p.state = DumpTargetRunState::Pending;
            p.phase = quesail::trText(QStringLiteral("等待中"));
            lastTargetResults_.append(p);
        }
    }

    backBtn_->setEnabled(false);
    runBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    retryFailedBtn_->setEnabled(false);
    openFileBtn_->setEnabled(false);
    openFolderBtn_->setEnabled(false);

    if (tasks_) {
        TaskSpec spec;
        spec.title = quesail::trText(QStringLiteral("多目标转储 · %1")).arg(profile_.name);
        spec.scope = config_.outputPath;
        spec.resource = profile_.id;
        spec.output = config_.outputPath;
        spec.originKind = QStringLiteral("dump_config");
        DumpTaskSnapshot snap{profile_.id, config_, lastTargetResults_, true};
        spec.originPayloadJson = QString::fromUtf8(
            QJsonDocument(dumpTaskSnapshotToJson(snap)).toJson(QJsonDocument::Compact));
        externalTaskId_ = tasks_->trackExternal(std::move(spec), activeCancel_);
        if (!externalTaskId_.isEmpty()) {
            setAttribute(Qt::WA_DeleteOnClose, false);
            quesail::ui::rememberTaskOrigin(externalTaskId_, this, true);
        }
    }

    QPointer<DumpConfigDialog> guard(this);
    const ConnectionProfile prof = profile_;
    const DumpConfig cfg = config_;
    const Cancellation cancel = activeCancel_;
    const TaskContext ctx{cancel, [guard](const TaskProgress& tp) {
        if (!guard || guard->externalTaskId_.isEmpty() || !guard->tasks_) return;
        QMetaObject::invokeMethod(guard.data(), [guard, tp] {
            if (guard && guard->tasks_ && !guard->externalTaskId_.isEmpty())
                guard->tasks_->updateExternalProgress(guard->externalTaskId_, tp);
        }, Qt::QueuedConnection);
    }};

    std::thread([guard, prof, cfg, onlyIndices, ctx] {
        const auto result = executeConfigurableDump(
            prof, cfg, onlyIndices, ctx,
            [guard](const DumpTargetProgress& prog) {
                if (!guard) return;
                QMetaObject::invokeMethod(guard.data(), [guard, prog] {
                    if (guard) guard->updateProgressRow(prog);
                }, Qt::QueuedConnection);
            });
        if (!guard) return;
        QMetaObject::invokeMethod(guard.data(), [guard, result] {
            if (guard) guard->finishDumpExecution(result);
        }, Qt::QueuedConnection);
    }).detach();
}

void DumpConfigDialog::cancelDumpExecution() {
    if (activeCancel_)
        activeCancel_->store(true);
    stopBtn_->setEnabled(false);
}

void DumpConfigDialog::updateProgressRow(const DumpTargetProgress& prog) {
    const int row = prog.targetIndex;
    if (row >= 0 && row < lastTargetResults_.size())
        lastTargetResults_[row] = prog;
    if (row < 0 || row >= progressModel_->rowCount())
        return;
    auto* st = progressModel_->item(row, ProgState);
    if (st) {
        st->setText(progStateLabel(prog.state));
        st->setForeground(progStateColor(prog.state));
    }
    if (auto* ph = progressModel_->item(row, ProgPhase))
        ph->setText(prog.state == DumpTargetRunState::Running && prog.percent > 0
                        ? QStringLiteral("%1 %2%").arg(prog.phase).arg(prog.percent)
                        : prog.phase);
    if (auto* tm = progressModel_->item(row, ProgTime))
        tm->setText(prog.elapsedMs > 0
                        ? QStringLiteral("%1s").arg(QString::number(double(prog.elapsedMs) / 1000.0, 'f', 1))
                        : QStringLiteral("—"));
    if (auto* sz = progressModel_->item(row, ProgSize))
        sz->setText(prog.bytesWritten > 0 ? QLocale().formattedDataSize(prog.bytesWritten) : QStringLiteral("—"));
    if (auto* dt = progressModel_->item(row, ProgDetail)) {
        const QString msg = !prog.error.isEmpty()
            ? prog.error
            : !prog.outputFiles.isEmpty()
            ? QFileInfo(prog.outputFiles.first()).fileName()
            : QString{};
        dt->setText(msg);
        dt->setToolTip(!prog.error.isEmpty() ? prog.error : prog.outputFiles.join(QLatin1Char('\n')));
    }

    int doneCount = 0;
    for (int r = 0; r < progressModel_->rowCount(); ++r) {
        const QString s = progressModel_->item(r, ProgState) ? progressModel_->item(r, ProgState)->text() : QString{};
        if (s != progStateLabel(DumpTargetRunState::Pending) && s != progStateLabel(DumpTargetRunState::Running))
            ++doneCount;
    }
    const int total = std::max(1, progressModel_->rowCount());
    overallProgress_->setValue((doneCount * 100) / total);
    progressHeading_->setText(
        quesail::trText(QStringLiteral("导出进度 %1 / %2")).arg(doneCount).arg(progressModel_->rowCount()));
    autoFitGridColumns(progressTable_, 360, 72, 120);
}

void DumpConfigDialog::finishDumpExecution(const DumpExecutionResult& result) {
    running_ = false;
    backBtn_->setEnabled(true);
    runBtn_->setEnabled(true);
    stopBtn_->setEnabled(false);

    failedTargetIndices_ = result.failedTargetIndices;
    for (const auto& r : result.targetResults) {
        if (r.targetIndex >= 0 && r.targetIndex < lastTargetResults_.size())
            lastTargetResults_[r.targetIndex] = r;
    }
    for (const QString& f : result.allOutputFiles) {
        if (!allOutputFiles_.contains(f))
            allOutputFiles_.append(f);
    }
    retryFailedBtn_->setEnabled(!failedTargetIndices_.isEmpty());
    const bool hasOutputs = !allOutputFiles_.isEmpty();
    openFileBtn_->setEnabled(hasOutputs);
    openFolderBtn_->setEnabled(hasOutputs || QFileInfo::exists(config_.outputPath));

    const QString summary = result.cancelled
        ? quesail::trText(QStringLiteral("转储已取消"))
        : result.allSucceeded
        ? quesail::trText(QStringLiteral("全部转储完成，共生成 %1 个文件")).arg(allOutputFiles_.size())
        : quesail::trText(QStringLiteral("部分目标失败（%1 项可重试）")).arg(failedTargetIndices_.size());
    progressHeading_->setText(summary);
    overallProgress_->setValue(result.allSucceeded ? 100 : overallProgress_->value());

    if (tasks_ && !externalTaskId_.isEmpty()) {
        TaskResult tr;
        tr.detail = summary;
        tr.artifacts = allOutputFiles_;
        tr.cancelled = result.cancelled;
        if (!result.allSucceeded && !result.cancelled)
            tr.error = quesail::trText(QStringLiteral("%1 个目标导出失败")).arg(failedTargetIndices_.size());
        DumpTaskSnapshot snap{profile_.id, config_, lastTargetResults_, true};
        tr.originPayloadJson = QString::fromUtf8(
            QJsonDocument(dumpTaskSnapshotToJson(snap)).toJson(QJsonDocument::Compact));
        tasks_->finishExternal(externalTaskId_, tr);
        externalTaskId_.clear();
    }
}

void DumpConfigDialog::openDumpArtifact(bool directory) {
    QString target = allOutputFiles_.isEmpty() ? config_.outputPath : allOutputFiles_.first();
    if (target.isEmpty()) return;
    const QFileInfo fi(target);
    if (directory && !fi.isDir())
        target = fi.absolutePath();
    if (QFileInfo::exists(target))
        QDesktopServices::openUrl(QUrl::fromLocalFile(target));
}

} // namespace quesail::ui
