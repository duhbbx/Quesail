// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "catalog_surface_spec.hpp"
#include "database_clone_detail_dialog.hpp"
#include "database_copy_dialog.hpp"
#include "data_transfer_pane.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/database_clone.hpp"
#include "quesail/i18n.hpp"
#include "task_origin_snapshots.hpp"

#include <QJsonDocument>
#include <QPointer>
#include <QTabWidget>
#include <algorithm>

namespace {

quesail::ui::DatabaseCloneTaskSnapshot buildCloneSnapshot(const quesail::DatabaseCloneRequest &req,
                                                          const QString &strategyLabel,
                                                          bool hasReport = false,
                                                          const quesail::DatabaseCloneReport &report = {}) {
    quesail::ui::DatabaseCloneTaskSnapshot snap;
    snap.sourceProfileId = req.source.id;
    snap.sourceProfileName = req.source.name;
    snap.targetProfileId = req.target.id;
    snap.targetProfileName = req.target.name;
    snap.sourceDatabase = req.sourceDatabase;
    snap.sourceSchema = req.sourceSchema;
    snap.targetDatabase = req.targetDatabase;
    snap.targetSchema = req.targetSchema;
    snap.isSchemaScope = req.isSchemaScope;
    snap.mode = int(req.mode);
    snap.conflictPolicy = int(req.conflictPolicy);
    snap.scope = req.scope;
    snap.options = req.options;
    snap.strategyLabel = strategyLabel;
    snap.hasReport = hasReport;
    if (hasReport)
        snap.report = report;
    return snap;
}

quesail::DataTransferMode toDataTransferMode(quesail::DatabaseCloneMode mode) {
    if (mode == quesail::DatabaseCloneMode::SchemaOnly)
        return quesail::DataTransferMode::SchemaOnly;
    if (mode == quesail::DatabaseCloneMode::DataOnly)
        return quesail::DataTransferMode::DataOnly;
    return quesail::DataTransferMode::SchemaAndData;
}

} // namespace

static QString submitDatabaseCloneTask(MainWindow *owner,
                                       quesail::BackgroundTasks *tasks,
                                       NavigationPane *navigation,
                                       const quesail::DatabaseCloneRequest &req,
                                       const quesail::DatabaseClonePlan &plan) {
    if (!owner || !tasks)
        return {};
    const QString srcScope = req.sourceScopeName();
    const QString dstScope = req.targetScopeName();

    quesail::TaskSpec spec;
    spec.title = quesail::isCqlFamily(req.source.driver)
        ? quesail::trText("拷贝键空间：%1 → %2").arg(srcScope, dstScope)
        : (req.isSchemaScope
            ? quesail::trText("拷贝 Schema：%1 → %2").arg(srcScope, dstScope)
            : quesail::trText("拷贝数据库：%1 → %2").arg(srcScope, dstScope));
    spec.scope = QStringLiteral("%1 → %2").arg(req.target.name, dstScope);
    spec.resource = QStringLiteral("db-clone:%1:%2").arg(req.target.id, dstScope.toLower());
    spec.originKind = QString::fromLatin1(quesail::ui::kOriginDatabaseClone);
    const auto initialSnap = buildCloneSnapshot(req, plan.strategyLabel, false);
    spec.originPayloadJson = quesail::ui::serializeOriginPayload(
        quesail::ui::databaseCloneSnapshotToJson(initialSnap));

    const QString targetProfileId = req.target.id;
    const QString targetDb = req.targetDatabase;
    const QString targetSchema = req.targetSchema;
    const bool isSchemaScope = req.isSchemaScope;
    const QString strategyLabel = plan.strategyLabel;

    const QString taskId = tasks->submit(
        std::move(spec),
        [req, strategyLabel](const quesail::TaskContext &task) {
            const auto report = quesail::executeDatabaseClone(req, task);
            quesail::TaskResult tr;
            tr.cancelled = report.cancelled;
            tr.detail = report.summary;
            tr.failedSqlExport = report.failedSqlExport;
            if (!report.succeeded && !report.partial && !report.cancelled) {
                tr.error = report.summary;
            }
            tr.payload = QVariant::fromValue(report);
            const auto doneSnap = buildCloneSnapshot(req, strategyLabel, true, report);
            tr.originPayloadJson = quesail::ui::serializeOriginPayload(
                quesail::ui::databaseCloneSnapshotToJson(doneSnap));
            return tr;
        });

    if (!taskId.isEmpty() && navigation) {
        QPointer<NavigationPane> navGuard(navigation);
        auto conn = std::make_shared<QMetaObject::Connection>();
        *conn = QObject::connect(tasks, &quesail::BackgroundTasks::finished, owner,
                                 [conn, taskId, targetProfileId, targetDb, targetSchema, isSchemaScope, navGuard](
                                     const QString &finishedId, const quesail::TaskResult &result) {
                                     if (finishedId != taskId)
                                         return;
                                     QObject::disconnect(*conn);
                                     if (!navGuard || result.cancelled)
                                         return;
                                     if (result.payload.canConvert<quesail::DatabaseCloneReport>()) {
                                         const auto rep = result.payload.value<quesail::DatabaseCloneReport>();
                                         if (rep.succeeded || rep.partial) {
                                             navGuard->queueRefresh(targetProfileId);
                                         }
                                     }
                                     Q_UNUSED(targetDb);
                                     Q_UNUSED(targetSchema);
                                     Q_UNUSED(isSchemaScope);
                                 });
    }
    return taskId;
}

void MainWindow::openDatabaseCopyDialog(const QString &profileId, const quesail::CatalogNode &node) {
    quesail::ui::DatabaseCopyDialog dialog(profiles_, profileId, node, this);
    if (dialog.exec() != QDialog::Accepted)
        return;

    const auto action = dialog.resultAction();
    const auto req = dialog.cloneRequest();
    if (action == quesail::ui::DatabaseCopyDialog::ResultAction::OpenCrossDialectMigration) {
        openDataTransfer();
        if (auto *pane = qobject_cast<DataTransferPane *>(tabs_->currentWidget())) {
            pane->setPreferredTransferMode(toDataTransferMode(req.mode));
            const QString srcDb = !req.sourceDatabase.trimmed().isEmpty() ? req.sourceDatabase.trimmed() : req.source.database.trimmed();
            const QString dstDb = !req.targetDatabase.trimmed().isEmpty() ? req.targetDatabase.trimmed() : req.target.database.trimmed();
            const QString srcSchema = req.isSchemaScope ? req.sourceScopeName()
                                                        : (quesail::scopeNamespaceSpec(req.source).hasSchema ? req.sourceSchema.trimmed() : req.sourceScopeName());
            const QString dstSchema = req.isSchemaScope ? req.targetScopeName()
                                                        : (quesail::scopeNamespaceSpec(req.target).hasSchema ? req.targetSchema.trimmed() : req.targetScopeName());
            pane->setSourceSelection(req.source.id, srcSchema, srcDb);
            pane->setTargetSelection(req.target.id, dstSchema, dstDb);
        }
        return;
    }

    if (action != quesail::ui::DatabaseCopyDialog::ResultAction::DirectClone)
        return;

    // Authenticate source and target profiles on the GUI thread before launching worker task.
    quesail::DatabaseCloneRequest authedReq = req;
    auto srcIt = std::find_if(profiles_.begin(), profiles_.end(),
                              [&](const auto &p) { return p.id == req.source.id; });
    if (srcIt != profiles_.end()) {
        if (!promptPassword(*srcIt))
            return;
        authedReq.source = *srcIt;
    }
    if (req.target.id != req.source.id) {
        auto dstIt = std::find_if(profiles_.begin(), profiles_.end(),
                                  [&](const auto &p) { return p.id == req.target.id; });
        if (dstIt != profiles_.end()) {
            if (!promptPassword(*dstIt))
                return;
            authedReq.target = *dstIt;
        }
    } else {
        authedReq.target = authedReq.source;
    }

    const auto plan = quesail::planDatabaseClone(authedReq);
    if (!plan.valid || !plan.canRunDirectClone) {
        showError(QStringLiteral("无法拷贝"), plan.error.isEmpty() ? plan.strategyDetail : plan.error);
        return;
    }
    submitDatabaseCloneTask(this, tasks_, navigation_, authedReq, plan);
}

bool MainWindow::restoreDatabaseCloneDialog(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::databaseCloneSnapshotFromJson(*obj);
    if (!snap)
        return false;

    auto *dlg = new quesail::ui::DatabaseCloneDetailDialog(*snap, task.id, tasks_, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setLocateTargetHandler([this](const QString &profileId, const QString &, const QString &, bool) {
        if (navigation_)
            navigation_->queueRefresh(profileId);
    });
    dlg->setRetryFailedHandler([this](const quesail::ui::DatabaseCloneTaskSnapshot &s, const QStringList &retryKeys) {
        auto srcIt = std::find_if(profiles_.begin(), profiles_.end(),
                                  [&](const auto &p) { return p.id == s.sourceProfileId; });
        auto dstIt = std::find_if(profiles_.begin(), profiles_.end(),
                                  [&](const auto &p) { return p.id == s.targetProfileId; });
        if (srcIt == profiles_.end() || dstIt == profiles_.end())
            return;
        if (!promptPassword(*srcIt))
            return;
        if (dstIt->id != srcIt->id && !promptPassword(*dstIt))
            return;
        quesail::DatabaseCloneRequest req;
        req.source = *srcIt;
        req.target = *dstIt;
        req.sourceDatabase = s.sourceDatabase;
        req.sourceSchema = s.sourceSchema;
        req.targetDatabase = s.targetDatabase;
        req.targetSchema = s.targetSchema;
        req.isSchemaScope = s.isSchemaScope;
        req.mode = static_cast<quesail::DatabaseCloneMode>(s.mode);
        req.conflictPolicy = quesail::DatabaseCloneConflictPolicy::Merge;
        req.scope = s.scope;
        req.options = s.options;
        req.retryObjectKeys = retryKeys;
        const auto plan = quesail::planDatabaseClone(req);
        if (plan.valid && plan.canRunDirectClone)
            submitDatabaseCloneTask(this, tasks_, navigation_, req, plan);
    });
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
    return true;
}
