// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generator_turbo_bar.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/data_generation_turbo.hpp"
#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

namespace {

bool isSingleWriterEmbedded(quesail::DatabaseKind kind) {
    return kind == quesail::DatabaseKind::SQLite ||
           kind == quesail::DatabaseKind::DuckDb ||
           kind == quesail::DatabaseKind::Access ||
           kind == quesail::DatabaseKind::H2 ||
           kind == quesail::DatabaseKind::H2Legacy ||
           kind == quesail::DatabaseKind::HsqlDb ||
           kind == quesail::DatabaseKind::Derby;
}

} // namespace

DataGeneratorTurboBar::DataGeneratorTurboBar(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("dgTurboBar"));
    auto *row = new QHBoxLayout(this);
    quesail::ui::compactToolbarRow(row, 0, 0, 0);
    row->setSpacing(8);

    engineLabel_ = new QLabel(quesail::trText(QStringLiteral("写入引擎")), this);
    engineMode_ = new quesail::ui::Select(this);
    engineMode_->setObjectName(QStringLiteral("dgEngineMode"));
    engineMode_->addItem(quesail::trText(QStringLiteral("自动最优")), int(quesail::GenerationEngineMode::Auto));
    engineMode_->addItem(quesail::trText(QStringLiteral("服务端直生")), int(quesail::GenerationEngineMode::ServerPushdown));
    engineMode_->addItem(quesail::trText(QStringLiteral("流式旁路")), int(quesail::GenerationEngineMode::StreamingBulk));
    engineMode_->addItem(quesail::trText(QStringLiteral("多连接并行")), int(quesail::GenerationEngineMode::ParallelBatch));
    engineMode_->addItem(quesail::trText(QStringLiteral("标准批量")), int(quesail::GenerationEngineMode::Standard));
    engineMode_->setToolTip(quesail::trText(QStringLiteral("自动最优会依次尝试服务端 SQL 直生、原生流式旁路（COPY / LOAD DATA / Appender）、多连接并发批量与标准批量。")));

    workerLabel_ = new QLabel(quesail::trText(QStringLiteral("并发连接")), this);
    parallelWorkers_ = new quesail::ui::Select(this);
    parallelWorkers_->setObjectName(QStringLiteral("dgParallelWorkers"));
    const int options[] = {1, 2, 4, 6, 8};
    for (int w : options) {
        parallelWorkers_->addItem(quesail::trText(QStringLiteral("%1 线程")).arg(w), w);
    }

    fastLoadCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("快速装载模式")), this);
    fastLoadCheck_->setObjectName(QStringLiteral("dgFastLoadCheck"));
    fastLoadCheck_->setToolTip(quesail::trText(QStringLiteral("按数据库类型启用会话级提速选项（如 PG synchronous_commit=off、MySQL unique_checks=0、SQLite synchronous=OFF、Oracle/DM APPEND 提示）。结束后自动恢复。")));

    exportLoaderBtn_ = new quesail::ui::Button(QStringLiteral("导出高速装载包"),
                                               QStringLiteral("dgExportLoaderBtn"),
                                               quesail::ui::QuickActionIcon::Export,
                                               this);
    exportLoaderBtn_->setToolTip(quesail::trText(QStringLiteral("流式导出 CSV 数据文件、官方装载控制文件（dmfldr / sqlldr / bcp / psql / mysql）及不含密码的执行脚本。")));

    row->addWidget(engineLabel_);
    row->addWidget(engineMode_, 1);
    row->addWidget(workerLabel_);
    row->addWidget(parallelWorkers_);
    row->addWidget(fastLoadCheck_);
    row->addStretch(1);
    row->addWidget(exportLoaderBtn_);

    connect(exportLoaderBtn_, &QToolButton::clicked, this, [this] {
        if (exportHandler_) exportHandler_();
    });
    applyThemeStyles();
}

void DataGeneratorTurboBar::applyToRequest(quesail::GenerationRequest &request) const {
    const int modeVal = engineMode_ ? engineMode_->currentData().toInt() : 0;
    request.engineMode = static_cast<quesail::GenerationEngineMode>(qBound(0, modeVal, 4));
    request.parallelWorkers = parallelWorkers_ ? qBound(1, parallelWorkers_->currentData().toInt(), 8) : 1;
    request.fastLoadSessionOptions = fastLoadCheck_ && fastLoadCheck_->isChecked();
}

QJsonObject DataGeneratorTurboBar::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("engineMode"), engineMode_ ? engineMode_->currentData().toInt() : 0);
    obj.insert(QStringLiteral("parallelWorkers"), parallelWorkers_ ? parallelWorkers_->currentData().toInt() : 1);
    obj.insert(QStringLiteral("fastLoad"), fastLoadCheck_ && fastLoadCheck_->isChecked());
    return obj;
}

void DataGeneratorTurboBar::loadFromJson(const QJsonObject &json) {
    if (json.isEmpty()) return;
    if (engineMode_ && json.contains(QStringLiteral("engineMode"))) {
        const int idx = engineMode_->findData(json.value(QStringLiteral("engineMode")).toInt());
        if (idx >= 0) engineMode_->setCurrentIndex(idx);
    }
    if (parallelWorkers_ && json.contains(QStringLiteral("parallelWorkers"))) {
        const int idx = parallelWorkers_->findData(json.value(QStringLiteral("parallelWorkers")).toInt());
        if (idx >= 0) parallelWorkers_->setCurrentIndex(idx);
    }
    if (fastLoadCheck_ && json.contains(QStringLiteral("fastLoad"))) {
        fastLoadCheck_->setChecked(json.value(QStringLiteral("fastLoad")).toBool());
    }
}

void DataGeneratorTurboBar::updateForDriver(quesail::DatabaseKind kind) {
    const bool embedded = isSingleWriterEmbedded(kind);
    if (parallelWorkers_) {
        parallelWorkers_->setEnabled(!embedded);
        if (embedded) {
            const int idx = parallelWorkers_->findData(1);
            if (idx >= 0) parallelWorkers_->setCurrentIndex(idx);
            parallelWorkers_->setToolTip(quesail::trText(QStringLiteral("当前嵌入式数据库使用单写锁，已自动保持单线程写入。")));
        } else {
            parallelWorkers_->setToolTip(quesail::trText(QStringLiteral("大表写入时拆分互不重叠的分片，通过多条独立连接并发写入。")));
        }
    }
}

void DataGeneratorTurboBar::applyThemeStyles() {
    const auto &colors = quesail::activeThemeSpec().colors;
    const QColor muted(colors.textMuted);
    if (engineLabel_) {
        QPalette pal = engineLabel_->palette();
        pal.setColor(QPalette::WindowText, muted);
        engineLabel_->setPalette(pal);
    }
    if (workerLabel_) {
        QPalette pal = workerLabel_->palette();
        pal.setColor(QPalette::WindowText, muted);
        workerLabel_->setPalette(pal);
    }
}

void DataGeneratorTurboBar::setExportLoaderHandler(ExportLoaderHandler handler) {
    exportHandler_ = std::move(handler);
}

QString DataGeneratorTurboBar::selectedEngineLabel() const {
    return engineMode_ ? engineMode_->currentText() : QString();
}

bool DataGeneratorTurboBar::confirmHighVolumeGeneration(QWidget *parent,
                                                        qint64 estimatedRows,
                                                        const QString &engineLabel,
                                                        bool fastLoadEnabled) {
    if (estimatedRows <= 1000000)
        return true;
    const QString detail = quesail::trText(
        QStringLiteral("预计写入 %1 行数据，写入引擎：%2，快速装载模式：%3。\n确认继续执行？"))
        .arg(QLocale().toString(estimatedRows),
             engineLabel,
             fastLoadEnabled ? quesail::trText(QStringLiteral("已开启"))
                             : quesail::trText(QStringLiteral("未开启")));
    return quesail::ui::MessageDialog::question(
               parent,
               quesail::trText(QStringLiteral("确认超大规模数据生成")),
               detail,
               QMessageBox::Yes | QMessageBox::No,
               QMessageBox::No) == QMessageBox::Yes;
}

void DataGeneratorTurboBar::showExportLoaderBundleDialog(QWidget *parent,
                                                         const quesail::ConnectionProfile &profile,
                                                         const quesail::TableDefinition &table,
                                                         const QJsonObject &rules,
                                                         const quesail::GenerationRequest &request) {
    const QString dir = QFileDialog::getExistingDirectory(
        parent, quesail::trText(QStringLiteral("选择高速装载包输出目录")));
    if (dir.trimmed().isEmpty())
        return;

    auto *dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setWindowTitle(quesail::trText(QStringLiteral("导出高速装载包")));
    dialog->resize(640, 320);

    auto *layout = new QVBoxLayout(dialog);
    auto *status = new QLabel(quesail::trText(QStringLiteral("正在流式生成数据与装载控制文件")), dialog);
    auto *bar = new QProgressBar(dialog);
    bar->setRange(0, 100);
    bar->setValue(0);
    auto *preview = new QPlainTextEdit(dialog);
    preview->setReadOnly(true);
    preview->setProperty("i18nSkip", true);
    preview->setPlaceholderText(quesail::trText(QStringLiteral("导出完成后将在此显示装载命令与文件清单。")));

    auto *btnRow = new QHBoxLayout;
    auto *copyBtn = new quesail::ui::Button(QStringLiteral("复制命令"), QStringLiteral("dgCopyLoaderCmdBtn"), quesail::ui::QuickActionIcon::Copy, dialog);
    auto *openBtn = new quesail::ui::Button(QStringLiteral("打开目录"), QStringLiteral("dgOpenLoaderDirBtn"), quesail::ui::QuickActionIcon::Folder, dialog);
    auto *closeBtn = new quesail::ui::Button(QStringLiteral("取消"), QStringLiteral("dgCloseLoaderBtn"), quesail::ui::QuickActionIcon::Stop, dialog);
    copyBtn->setEnabled(false);
    openBtn->setEnabled(false);
    btnRow->addStretch(1);
    btnRow->addWidget(copyBtn);
    btnRow->addWidget(openBtn);
    btnRow->addWidget(closeBtn);

    layout->addWidget(status);
    layout->addWidget(bar);
    layout->addWidget(preview, 1);
    layout->addLayout(btnRow);

    auto cancelToken = quesail::cancellation();
    QPointer<QDialog> guard(dialog);
    QPointer<QLabel> statusPtr(status);
    QPointer<QProgressBar> barPtr(bar);
    QPointer<QPlainTextEdit> previewPtr(preview);
    QPointer<quesail::ui::Button> copyPtr(copyBtn);
    QPointer<quesail::ui::Button> openPtr(openBtn);
    QPointer<quesail::ui::Button> closePtr(closeBtn);
    auto commandHolder = std::make_shared<QString>();
    auto finished = std::make_shared<bool>(false);

    connect(copyBtn, &QToolButton::clicked, dialog, [commandHolder] {
        if (!commandHolder->isEmpty())
            QApplication::clipboard()->setText(*commandHolder);
    });
    connect(openBtn, &QToolButton::clicked, dialog, [dir] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    connect(closeBtn, &QToolButton::clicked, dialog, [guard, cancelToken, finished] {
        if (!*finished) cancelToken->store(true);
        if (guard) guard->close();
    });

    auto *worker = quesail::ui::createGuardedThread("dg-export-loader",
        [profile, table, rules, request, dir, cancelToken, guard, statusPtr, barPtr, previewPtr, copyPtr, openPtr, closePtr, commandHolder, finished]() {
            const auto res = quesail::exportExternalLoaderBundle(
                profile, table, rules, request, dir, cancelToken,
                [barPtr, statusPtr](qint64 done, qint64 total) {
                    QMetaObject::invokeMethod(qApp, [barPtr, statusPtr, done, total] {
                        if (barPtr && total > 0)
                            barPtr->setValue(int(std::clamp(100.0 * double(done) / double(total), 0.0, 100.0)));
                        if (statusPtr && total > 0)
                            statusPtr->setText(quesail::trText(QStringLiteral("正在导出：%1 / %2 行"))
                                                   .arg(QLocale().toString(done), QLocale().toString(total)));
                    }, Qt::QueuedConnection);
                });
            QMetaObject::invokeMethod(qApp, [res, guard, statusPtr, barPtr, previewPtr, copyPtr, openPtr, closePtr, commandHolder, finished] {
                *finished = true;
                if (!guard) return;
                if (closePtr) closePtr->setText(quesail::trText(QStringLiteral("关闭")));
                if (!res.ok) {
                    if (statusPtr) statusPtr->setText(quesail::trText(QStringLiteral("导出失败：%1")).arg(res.error));
                    return;
                }
                if (barPtr) barPtr->setValue(100);
                if (statusPtr) {
                    statusPtr->setText(quesail::trText(QStringLiteral("已导出 %1 行数据与高速装载脚本（不含密码）"))
                                           .arg(QLocale().toString(res.rowsWritten)));
                }
                *commandHolder = res.commandPreview;
                if (previewPtr) {
                    previewPtr->setPlainText(
                        quesail::trText(QStringLiteral("数据文件：%1\n控制文件：%2\n执行脚本：%3\n\n推荐命令：\n%4"))
                            .arg(res.dataFilePath, res.controlFilePath, res.scriptFilePath, res.commandPreview));
                }
                if (copyPtr) copyPtr->setEnabled(true);
                if (openPtr) openPtr->setEnabled(true);
            }, Qt::QueuedConnection);
        });
    QObject::connect(dialog, &QObject::destroyed, [cancelToken] { cancelToken->store(true); });
    worker->start();
    dialog->show();
}
