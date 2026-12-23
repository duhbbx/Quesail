// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "firebird_tools_dialog.hpp"

#include "components.hpp"
#include "quesail/firebird_services.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTabWidget>
#include <QThread>
#include <QVBoxLayout>
#include <exception>

FirebirdToolsDialog::FirebirdToolsDialog(quesail::ConnectionProfile profile, QWidget *parent)
    : QDialog(parent), profile_(std::move(profile)), cancel_(quesail::cancellation()) {
    setObjectName(QStringLiteral("firebirdToolsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("Firebird 运维与服务工具 - %1")).arg(profile_.name));
    setAttribute(Qt::WA_DeleteOnClose, true);
    resize(760, 560);
    buildUi();
}

FirebirdToolsDialog::~FirebirdToolsDialog() {
    if (cancel_)
        cancel_->store(true);
}

void FirebirdToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    tabs_ = new QTabWidget(this);

    // Tab 1: Backup & Restore (gbak streaming)
    auto *backupTab = new QWidget(tabs_);
    auto *backupForm = new QFormLayout(backupTab);
    backupForm->setContentsMargins(12, 12, 12, 12);
    backupForm->setSpacing(10);

    auto *bkRow = new QHBoxLayout;
    backupPath_ = new quesail::ui::TextInput(backupTab);
    backupPath_->setPlaceholderText(quesail::trText(QStringLiteral("选择本地 .fbk 备份文件保存路径")));
    auto *bkBrowse = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), backupTab);
    auto *bkRun = new quesail::ui::PushButton(quesail::trText(QStringLiteral("开始备份")), backupTab);
    bkRun->setDefault(true);
    bkRow->addWidget(backupPath_, 1);
    bkRow->addWidget(bkBrowse);
    bkRow->addWidget(bkRun);
    backupForm->addRow(quesail::trText(QStringLiteral("备份文件")), bkRow);

    auto *rsSrcRow = new QHBoxLayout;
    restoreSrc_ = new quesail::ui::TextInput(backupTab);
    restoreSrc_->setPlaceholderText(quesail::trText(QStringLiteral("选择已有 .fbk 备份文件")));
    auto *rsBrowse = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), backupTab);
    rsSrcRow->addWidget(restoreSrc_, 1);
    rsSrcRow->addWidget(rsBrowse);
    backupForm->addRow(quesail::trText(QStringLiteral("恢复源")), rsSrcRow);

    restoreDst_ = new quesail::ui::TextInput(backupTab);
    restoreDst_->setPlaceholderText(quesail::trText(QStringLiteral("服务端目标 .fdb 路径或别名")));
    backupForm->addRow(quesail::trText(QStringLiteral("目标数据库")), restoreDst_);

    auto *rsOpts = new QHBoxLayout;
    restoreReplace_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("覆盖已有数据库")), backupTab);
    restorePageSize_ = new quesail::ui::Select(backupTab);
    restorePageSize_->addItem(quesail::trText(QStringLiteral("保持默认")), 0);
    for (int ps : {4096, 8192, 16384, 32768})
        restorePageSize_->addItem(QString::number(ps), ps);
    auto *rsRun = new quesail::ui::PushButton(quesail::trText(QStringLiteral("开始恢复")), backupTab);
    rsOpts->addWidget(restoreReplace_);
    rsOpts->addSpacing(12);
    rsOpts->addWidget(new QLabel(quesail::trText(QStringLiteral("页大小")), backupTab));
    rsOpts->addWidget(restorePageSize_);
    rsOpts->addStretch(1);
    rsOpts->addWidget(rsRun);
    backupForm->addRow(quesail::trText(QStringLiteral("恢复选项")), rsOpts);
    tabs_->addTab(backupTab, quesail::trText(QStringLiteral("备份与恢复")));

    // Tab 2: Maintenance (gfix / gstat / create database)
    auto *maintTab = new QWidget(tabs_);
    auto *maintLayout = new QVBoxLayout(maintTab);
    maintLayout->setContentsMargins(12, 12, 12, 12);
    maintLayout->setSpacing(10);

    auto *maintBtns = new QHBoxLayout;
    auto *sweepBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行 Sweep")), maintTab);
    auto *valBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("校验数据库")), maintTab);
    validateReadOnly_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("只读校验")), maintTab);
    validateReadOnly_->setChecked(true);
    auto *statBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("存储统计")), maintTab);
    auto *onlineBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("切换联机")), maintTab);
    auto *fwOnBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("开启强制写入")), maintTab);
    maintBtns->addWidget(sweepBtn);
    maintBtns->addWidget(valBtn);
    maintBtns->addWidget(validateReadOnly_);
    maintBtns->addWidget(statBtn);
    maintBtns->addWidget(onlineBtn);
    maintBtns->addWidget(fwOnBtn);
    maintBtns->addStretch(1);
    maintLayout->addLayout(maintBtns);

    auto *createForm = new QFormLayout;
    newDbPath_ = new quesail::ui::TextInput(maintTab);
    newDbPath_->setPlaceholderText(quesail::trText(QStringLiteral("例如 /var/lib/firebird/data/app.fdb")));
    newDbCharset_ = new quesail::ui::Select(maintTab);
    newDbCharset_->addItems(QStringList{QStringLiteral("UTF8"), QStringLiteral("NONE"), QStringLiteral("WIN1252"),
                                        QStringLiteral("GB_2312"), QStringLiteral("UNICODE_FSS")});
    newDbPageSize_ = new quesail::ui::Select(maintTab);
    for (int ps : {4096, 8192, 16384, 32768})
        newDbPageSize_->addItem(QString::number(ps), ps);
    newDbPageSize_->setCurrentText(QStringLiteral("8192"));
    auto *createBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("创建空数据库")), maintTab);
    auto *createRow = new QHBoxLayout;
    createRow->addWidget(newDbPath_, 1);
    createRow->addWidget(newDbCharset_);
    createRow->addWidget(newDbPageSize_);
    createRow->addWidget(createBtn);
    createForm->addRow(quesail::trText(QStringLiteral("新建数据库")), createRow);
    maintLayout->addLayout(createForm);
    maintLayout->addStretch(1);
    tabs_->addTab(maintTab, quesail::trText(QStringLiteral("维护与统计")));

    // Tab 3: Events (POST_EVENT)
    auto *evTab = new QWidget(tabs_);
    auto *evForm = new QFormLayout(evTab);
    evForm->setContentsMargins(12, 12, 12, 12);
    evForm->setSpacing(10);
    eventNames_ = new quesail::ui::TextInput(evTab);
    eventNames_->setPlaceholderText(quesail::trText(QStringLiteral("多个事件名用逗号分隔，例如 ORDER_NEW, STOCK_LOW")));
    eventTimeout_ = new quesail::ui::Select(evTab);
    eventTimeout_->addItem(QStringLiteral("3 s"), 3000);
    eventTimeout_->addItem(QStringLiteral("5 s"), 5000);
    eventTimeout_->addItem(QStringLiteral("10 s"), 10000);
    eventTimeout_->addItem(QStringLiteral("15 s"), 15000);
    auto *evBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("开始监听")), evTab);
    auto *evRow = new QHBoxLayout;
    evRow->addWidget(eventNames_, 1);
    evRow->addWidget(eventTimeout_);
    evRow->addWidget(evBtn);
    evForm->addRow(quesail::trText(QStringLiteral("事件名称")), evRow);
    tabs_->addTab(evTab, quesail::trText(QStringLiteral("事件监听")));

    // Tab 4: Trace
    auto *trTab = new QWidget(tabs_);
    auto *trForm = new QFormLayout(trTab);
    trForm->setContentsMargins(12, 12, 12, 12);
    trForm->setSpacing(10);
    traceTimeout_ = new quesail::ui::Select(trTab);
    traceTimeout_->addItem(QStringLiteral("3 s"), 3000);
    traceTimeout_->addItem(QStringLiteral("5 s"), 5000);
    traceTimeout_->addItem(QStringLiteral("10 s"), 10000);
    auto *trBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("捕获 Trace")), trTab);
    auto *trRow = new QHBoxLayout;
    trRow->addWidget(traceTimeout_);
    trRow->addWidget(trBtn);
    trRow->addStretch(1);
    trForm->addRow(quesail::trText(QStringLiteral("采样时长")), trRow);
    tabs_->addTab(trTab, quesail::trText(QStringLiteral("实时 Trace")));

    root->addWidget(tabs_);

    output_ = new QPlainTextEdit(this);
    output_->setReadOnly(true);
    output_->setPlaceholderText(quesail::trText(QStringLiteral("此处显示 Firebird Services 执行日志与结果")));
    root->addWidget(output_, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    cancelBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("停止")), this);
    cancelBtn_->setEnabled(false);
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(cancelBtn_);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(bkBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, quesail::trText(QStringLiteral("选择备份输出文件")), backupPath_->text(),
            QStringLiteral("Firebird Backup (*.fbk);;所有文件 (*)"));
        if (!path.isEmpty()) backupPath_->setText(path);
    });
    connect(rsBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, quesail::trText(QStringLiteral("选择备份源文件")), restoreSrc_->text(),
            QStringLiteral("Firebird Backup (*.fbk);;所有文件 (*)"));
        if (!path.isEmpty()) restoreSrc_->setText(path);
    });
    connect(bkRun, &QPushButton::clicked, this, [this] {
        const QString out = backupPath_->text().trimmed();
        if (out.isEmpty()) { appendLog(quesail::trText(QStringLiteral("请先选择备份输出路径。"))); return; }
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在备份")), [p, out](const quesail::Cancellation &c) {
            return quesail::firebirdBackupToFile(p, out, 0, c);
        });
    });
    connect(rsRun, &QPushButton::clicked, this, [this] {
        const QString src = restoreSrc_->text().trimmed();
        const QString dst = restoreDst_->text().trimmed();
        if (src.isEmpty() || dst.isEmpty()) {
            appendLog(quesail::trText(QStringLiteral("请填写备份源文件和目标数据库路径。")));
            return;
        }
        const bool rep = restoreReplace_->isChecked();
        const int ps = restorePageSize_->currentData().toInt();
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在恢复")), [p, src, dst, rep, ps](const quesail::Cancellation &c) {
            return quesail::firebirdRestoreFromFile(p, src, dst, rep, ps, c);
        });
    });
    connect(sweepBtn, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在执行 Sweep")), [p](const quesail::Cancellation &c) {
            return quesail::firebirdSweepDatabase(p, c);
        });
    });
    connect(valBtn, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const bool ro = validateReadOnly_->isChecked();
        runTask(quesail::trText(QStringLiteral("正在校验数据库")), [p, ro](const quesail::Cancellation &c) {
            return quesail::firebirdValidateDatabase(p, ro, c);
        });
    });
    connect(statBtn, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在读取存储统计")), [p](const quesail::Cancellation &c) {
            return quesail::firebirdDatabaseStatistics(p, 0, c);
        });
    });
    connect(onlineBtn, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在切换联机")), [p](const quesail::Cancellation &c) {
            return quesail::firebirdSetDatabaseMode(p, quesail::FirebirdMaintenanceMode::BringOnline, true, c);
        });
    });
    connect(fwOnBtn, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在开启强制写入")), [p](const quesail::Cancellation &c) {
            return quesail::firebirdSetDatabaseMode(p, quesail::FirebirdMaintenanceMode::ForcedWrites, true, c);
        });
    });
    connect(createBtn, &QPushButton::clicked, this, [this] {
        const QString path = newDbPath_->text().trimmed();
        if (path.isEmpty()) { appendLog(quesail::trText(QStringLiteral("请填写新数据库路径。"))); return; }
        const QString cs = newDbCharset_->currentText();
        const int ps = newDbPageSize_->currentData().toInt();
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在创建数据库")), [p, path, cs, ps](const quesail::Cancellation &c) {
            return quesail::firebirdCreateDatabase(p, path, cs, ps, c);
        });
    });
    connect(evBtn, &QPushButton::clicked, this, [this] {
        const QStringList names = eventNames_->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (names.isEmpty()) { appendLog(quesail::trText(QStringLiteral("请至少输入一个事件名称。"))); return; }
        const int ms = eventTimeout_->currentData().toInt();
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在监听事件")), [p, names, ms](const quesail::Cancellation &c) {
            const auto recs = quesail::firebirdListenEvents(p, names, 100, ms, c);
            if (recs.isEmpty())
                return quesail::trText(QStringLiteral("监听窗口内未收到事件。"));
            QStringList lines;
            for (const auto &r : recs) {
                const QString ts = QDateTime::fromMSecsSinceEpoch(r.timeMs).toString(QStringLiteral("HH:mm:ss.zzz"));
                lines << QStringLiteral("[%1] %2  x%3").arg(ts, r.name).arg(r.count);
            }
            return lines.join(QLatin1Char('\n'));
        });
    });
    connect(trBtn, &QPushButton::clicked, this, [this] {
        const int ms = traceTimeout_->currentData().toInt();
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在捕获 Trace")), [p, ms](const quesail::Cancellation &c) {
            return quesail::firebirdCaptureTrace(p, {}, ms, c);
        });
    });
    connect(cancelBtn_, &QPushButton::clicked, this, [this] {
        if (cancel_) cancel_->store(true);
    });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::close);
}

void FirebirdToolsDialog::setBusy(bool busy, const QString &statusText) {
    running_.store(busy);
    tabs_->setEnabled(!busy);
    cancelBtn_->setEnabled(busy);
    if (!statusText.isEmpty())
        statusLabel_->setText(statusText);
}

void FirebirdToolsDialog::appendLog(const QString &text) {
    output_->appendPlainText(text);
}

void FirebirdToolsDialog::runTask(const QString &label, std::function<QString(const quesail::Cancellation &)> work) {
    if (running_.load())
        return;
    cancel_ = quesail::cancellation();
    const auto token = cancel_;
    setBusy(true, label);
    output_->clear();
    QPointer<FirebirdToolsDialog> self(this);
    auto *thread = QThread::create([self, token, work = std::move(work)] {
        QString text;
        bool ok = true;
        try {
            text = work(token);
        } catch (const std::exception &e) {
            ok = false;
            text = QString::fromUtf8(e.what());
        } catch (...) {
            ok = false;
            text = quesail::trText(QStringLiteral("后台任务遇到未知错误"));
        }
        QMetaObject::invokeMethod(self, [self, ok, text] {
            if (!self) return;
            self->setBusy(false, ok ? quesail::trText(QStringLiteral("完成")) : quesail::trText(QStringLiteral("失败")));
            self->appendLog(text);
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
