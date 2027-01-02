// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_transfer_pane.hpp"
#include "drag_copy_tables_dialog.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "navigation_table_dnd.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/i18n.hpp"
#include "quesail/table_drag_copy.hpp"

#include <QApplication>
#include <QClipboard>
#include <QMetaObject>
#include <QPointer>
#include <QStatusBar>
#include <QTabWidget>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <memory>

void MainWindow::installTableCopyWiring() {
    if (!navigation_)
        return;
    connect(navigation_, &NavigationPane::tablesDropped, this,
            &MainWindow::openTableCopyDialog);
    connect(navigation_, &NavigationPane::copyTablesRequested, this,
            [this](const QString &profileId, const quesail::CatalogNode &scope, const QStringList &tables) {
                quesail::ui::copyTableReferenceToClipboard(profileId, scope.database, scope.schema, tables);
                if (status_) {
                    status_->setText(quesail::trText(QStringLiteral("已复制 %1 张表，可在目标库粘贴")).arg(int(tables.size())));
                }
            });
    connect(navigation_, &NavigationPane::pasteTablesRequested, this,
            &MainWindow::pasteTable);
}

void MainWindow::pasteTable(QTreeWidgetItem *item) {
    if (!item || service_.busy())
        return;
    auto *clipboard = QApplication::clipboard();
    if (!clipboard)
        return;
    quesail::ui::TableClipboardPayload payload;
    if (!quesail::ui::readTableClipboardPayload(clipboard->mimeData(), &payload))
        return;

    QString targetProfileId;
    QString targetDatabase;
    QString targetSchema;
    if (!quesail::ui::resolveTableDropTarget(item, profiles_, &targetProfileId, &targetDatabase, &targetSchema)) {
        if (status_)
            status_->setText(quesail::trText(QStringLiteral("当前节点不支持粘贴数据表（目标可能为只读或非关系型数据源）。")));
        return;
    }

    quesail::TableCopySeed seed;
    seed.sourceProfileId = payload.profileId;
    seed.sourceDatabase = payload.database;
    seed.sourceSchema = payload.schema;
    seed.sourceTables = payload.tables;
    seed.targetProfileId = targetProfileId;
    seed.targetDatabase = targetDatabase;
    seed.targetSchema = targetSchema;
    seed.fromClipboard = true;
    openTableCopyDialog(seed);
}

void MainWindow::openTableCopyDialog(const quesail::TableCopySeed &seed) {
    if (seed.sourceTables.isEmpty() || seed.sourceProfileId.isEmpty() || seed.targetProfileId.isEmpty())
        return;

    auto srcIt = std::find_if(profiles_.begin(), profiles_.end(),
                              [&](const auto &p) { return p.id == seed.sourceProfileId; });
    auto dstIt = std::find_if(profiles_.begin(), profiles_.end(),
                              [&](const auto &p) { return p.id == seed.targetProfileId; });
    if (srcIt == profiles_.end() || dstIt == profiles_.end()) {
        if (status_)
            status_->setText(quesail::trText(QStringLiteral("未找到源连接或目标连接配置。")));
        return;
    }
    if (dstIt->readOnly) {
        if (status_)
            status_->setText(quesail::trText(QStringLiteral("目标连接为只读模式，无法复制表到该连接。")));
        return;
    }
    if (!quesail::canUseTableDragCopySource(srcIt->driver) || !quesail::canUseTableDragCopyTarget(dstIt->driver)) {
        if (status_)
            status_->setText(quesail::trText(QStringLiteral("当前数据源类型不支持跨库复制表。")));
        return;
    }

    if (!promptPassword(*srcIt))
        return;
    const quesail::ConnectionProfile authedSrc = *srcIt;
    quesail::ConnectionProfile authedDst = *srcIt;
    if (seed.targetProfileId != seed.sourceProfileId) {
        if (!promptPassword(*dstIt))
            return;
        authedDst = *dstIt;
    }

    quesail::ui::DragCopyTablesDialog dialog(
        authedSrc, seed.sourceDatabase, seed.sourceSchema, seed.sourceTables,
        authedDst, seed.targetDatabase, seed.targetSchema, this);

    auto analysisCancel = std::make_shared<std::atomic_bool>(false);
    QPointer<quesail::ui::DragCopyTablesDialog> dlgGuard(&dialog);
    auto *analysisThread = QThread::create(
        [authedSrc, authedDst, seed, analysisCancel, dlgGuard]() {
            quesail::TableCopyDependencyReport report;
            try {
                report = quesail::analyzeTableCopyDependencies(
                    authedSrc, seed.sourceDatabase, seed.sourceSchema, seed.sourceTables,
                    authedDst, seed.targetDatabase, seed.targetSchema, analysisCancel);
            } catch (const std::exception &ex) {
                report.valid = false;
                report.error = QString::fromUtf8(ex.what());
            } catch (...) {
                report.valid = false;
                report.error = quesail::trText(QStringLiteral("后台任务遇到未知错误"));
            }
            if (!analysisCancel->load() && dlgGuard) {
                QMetaObject::invokeMethod(
                    dlgGuard.data(),
                    [dlgGuard, report]() {
                        if (!dlgGuard)
                            return;
                        if (report.valid)
                            dlgGuard->setAnalysisReport(report);
                        else
                            dlgGuard->setAnalysisError(report.error);
                    },
                    Qt::QueuedConnection);
            }
        });
    QObject::connect(analysisThread, &QThread::finished, analysisThread, &QObject::deleteLater);
    analysisThread->start();

    const int execResult = dialog.exec();
    analysisCancel->store(true);

    if (dialog.openInMigrationWorkbench()) {
        openDataTransfer();
        if (auto *pane = qobject_cast<DataTransferPane *>(tabs_->currentWidget())) {
            pane->setSourceSelection(seed.sourceProfileId, seed.sourceSchema, seed.sourceDatabase);
            pane->setTargetSelection(seed.targetProfileId, seed.targetSchema, seed.targetDatabase);
        }
        return;
    }

    if (execResult != QDialog::Accepted)
        return;

    const quesail::TableCopyRequest req = dialog.buildRequest();
    if (!tasks_)
        return;

    quesail::TaskSpec spec;
    const QString targetScope = !req.targetSchema.trimmed().isEmpty() ? req.targetSchema.trimmed() : req.targetDatabase.trimmed();
    spec.title = quesail::trText(QStringLiteral("复制 %1 张表：%2")).arg(int(req.tables.size())).arg(targetScope);
    spec.scope = QStringLiteral("%1 → %2").arg(req.target.name, targetScope);
    spec.resource = QStringLiteral("table-copy:%1:%2").arg(req.target.id, targetScope.toLower());

    const QString dstProfileId = req.target.id;
    const QString dstDb = req.targetDatabase;
    const QString dstSchema = req.targetSchema;
    const QString taskId = tasks_->submit(
        std::move(spec),
        [req](const quesail::TaskContext &task) {
            const auto report = quesail::executeTableCopy(req, task);
            quesail::TaskResult tr;
            tr.cancelled = report.cancelled;
            tr.detail = report.summary;
            if (!report.succeeded && !report.partial && !report.cancelled)
                tr.error = report.summary;
            tr.payload = QVariant::fromValue(report);
            return tr;
        });

    if (!taskId.isEmpty() && navigation_) {
        QPointer<NavigationPane> navGuard(navigation_);
        QPointer<QLabel> statusGuard(status_);
        auto conn = std::make_shared<QMetaObject::Connection>();
        *conn = QObject::connect(
            tasks_, &quesail::BackgroundTasks::finished, this,
            [conn, taskId, dstProfileId, dstDb, dstSchema, navGuard, statusGuard](
                const QString &finishedId, const quesail::TaskResult &result) {
                if (finishedId != taskId)
                    return;
                QObject::disconnect(*conn);
                if (statusGuard && !result.detail.isEmpty())
                    statusGuard->setText(result.detail);
                if (!navGuard || result.cancelled)
                    return;
                quesail::CatalogNode scope;
                scope.kind = dstSchema.trimmed().isEmpty() ? QStringLiteral("database") : QStringLiteral("schema");
                scope.database = dstDb;
                scope.schema = dstSchema;
                scope.name = dstSchema.trimmed().isEmpty() ? dstDb : dstSchema;
                navGuard->refreshFolder(dstProfileId, scope, QStringLiteral("tables"));
            });
    }
}
