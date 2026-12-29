// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "main_window.hpp"

#include "data_compare_pane.hpp"
#include "data_pane.hpp"
#include "message_dialog.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "query_pane.hpp"
#include "query_session_controller.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_rename.hpp"
#include "rename_namespace_dialog.hpp"
#include "schema_compare_pane.hpp"
#include "source_pane.hpp"
#include "table_pane.hpp"
#include "task_origin_snapshots.hpp"

#include <QLabel>
#include <QPointer>
#include <QShortcut>
#include <QTabWidget>
#include <algorithm>

namespace {

quesail::ui::NamespaceRenameTaskSnapshot buildRenameSnapshot(const quesail::NamespaceRenameRequest &req,
                                                             bool hasReport = false,
                                                             const quesail::NamespaceRenameReport &report = {}) {
    quesail::ui::NamespaceRenameTaskSnapshot snap;
    snap.profileId = req.profile.id;
    snap.profileName = req.profile.name;
    snap.kind = int(req.kind);
    snap.oldName = req.oldName;
    snap.newName = req.newName;
    snap.strategy = int(req.strategy);
    snap.terminateSessions = req.terminateSessions;
    snap.rewriteReferences = req.rewriteReferences;
    snap.stripDefiner = req.stripDefiner;
    snap.migrateGrants = req.migrateGrants;
    snap.dropOldAfterVerify = req.dropOldAfterVerify;
    snap.updateProfileReference = req.updateProfileReference;
    snap.hasReport = hasReport;
    if (hasReport)
        snap.report = report;
    // Never serialize targetUserPassword into TaskInfo / TaskCenter snapshots.
    return snap;
}

} // namespace

void MainWindow::openRenameNamespaceDialog(const QString &profileId,
                                           const quesail::CatalogNode &node) {
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](const auto &p) { return p.id == profileId; });
    if (it == profiles_.end())
        return;

    if (it->readOnly) {
        quesail::ui::MessageDialog::warning(this,
                                            quesail::trText("只读连接"),
                                            quesail::trText("只读连接不允许执行重命名操作。"));
        return;
    }

    auto *dlg = new quesail::ui::RenameNamespaceDialog(*it, node, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);

    QPointer<quesail::ui::RenameNamespaceDialog> dlgGuard(dlg);
    auto activeTaskId = std::make_shared<QString>();

    dlg->setCancelHandler([this, activeTaskId] {
        if (tasks_ && !activeTaskId->isEmpty())
            tasks_->cancel(*activeTaskId);
    });
    dlg->setOpenSqlInEditorHandler([this, profileId](const QString &sql) {
        newQuery(sql, profileId);
    });

    dlg->setExecuteHandler([this, profileId, dlgGuard, activeTaskId](
                               const quesail::NamespaceRenameRequest &rawReq) {
        auto profIt = std::find_if(profiles_.begin(), profiles_.end(),
                                   [&](const auto &p) { return p.id == profileId; });
        if (profIt == profiles_.end()) {
            if (dlgGuard)
                dlgGuard->resetToConfigPage();
            return;
        }

        if (!promptPassword(*profIt)) {
            if (dlgGuard)
                dlgGuard->resetToConfigPage();
            return;
        }

        quesail::NamespaceRenameRequest req = rawReq;
        req.profile = *profIt;

        const bool isDbRename = (req.kind == quesail::NamespaceKind::Database);
        const bool isLocalFile = (req.strategy == quesail::NamespaceRenameStrategy::LocalFileRename);

        if (querySessions_ && isDbRename) {
            if (querySessions_->hasActiveTransaction(profileId, &req.oldName)) {
                quesail::ui::MessageDialog::warning(
                    dlgGuard ? static_cast<QWidget *>(dlgGuard.data()) : static_cast<QWidget *>(this),
                    quesail::trText("存在未提交事务"),
                    quesail::trText("请先提交或回滚「%1」上的活跃事务后再执行重命名。").arg(req.oldName));
                if (dlgGuard)
                    dlgGuard->resetToConfigPage();
                return;
            }
            if (isLocalFile)
                querySessions_->disconnectProfile(profileId);
            else
                querySessions_->disconnectDatabase(profileId, req.oldName);
        }

        quesail::TaskSpec spec;
        spec.title = req.kind == quesail::NamespaceKind::Schema
            ? quesail::trText("重命名 Schema：%1 → %2").arg(req.oldName, req.newName)
            : quesail::trText("重命名数据库：%1 → %2").arg(req.oldName, req.newName);
        spec.scope = QStringLiteral("%1 · %2").arg(req.profile.name, req.oldName);
        spec.resource = QStringLiteral("ns-rename:%1:%2").arg(profileId, req.oldName.toLower());
        spec.originKind = QString::fromLatin1(quesail::ui::kOriginNamespaceRename);
        spec.originPayloadJson = quesail::ui::serializeOriginPayload(
            quesail::ui::namespaceRenameSnapshotToJson(buildRenameSnapshot(req, false)));

        const QString taskId = tasks_->submit(
            std::move(spec),
            [req](const quesail::TaskContext &task) {
                const auto report = quesail::executeNamespaceRename(req, task);
                quesail::TaskResult tr;
                tr.cancelled = report.cancelled;
                tr.detail = report.summary;
                tr.failedSqlExport = report.failedSqlExport;
                if (!report.succeeded && !report.partial && !report.cancelled)
                    tr.error = report.summary;
                tr.payload = QVariant::fromValue(report);
                tr.originPayloadJson = quesail::ui::serializeOriginPayload(
                    quesail::ui::namespaceRenameSnapshotToJson(buildRenameSnapshot(req, true, report)));
                return tr;
            });

        if (taskId.isEmpty()) {
            if (dlgGuard)
                dlgGuard->resetToConfigPage();
            return;
        }
        *activeTaskId = taskId;

        auto changedConn = std::make_shared<QMetaObject::Connection>();
        *changedConn = QObject::connect(
            tasks_, &quesail::BackgroundTasks::changed, this,
            [this, taskId, dlgGuard](const QString &id) {
                if (id != taskId || !dlgGuard || !tasks_)
                    return;
                if (const auto *info = tasks_->info(id))
                    dlgGuard->applyTaskProgress(info->progress);
            });

        auto finishedConn = std::make_shared<QMetaObject::Connection>();
        *finishedConn = QObject::connect(
            tasks_, &quesail::BackgroundTasks::finished, this,
            [this, changedConn, finishedConn, taskId, profileId, req, dlgGuard](
                const QString &finishedId, const quesail::TaskResult &result) {
                if (finishedId != taskId)
                    return;
                QObject::disconnect(*changedConn);
                QObject::disconnect(*finishedConn);

                quesail::NamespaceRenameReport report;
                if (result.payload.canConvert<quesail::NamespaceRenameReport>()) {
                    report = result.payload.value<quesail::NamespaceRenameReport>();
                } else {
                    report.oldName = req.oldName;
                    report.newName = req.newName;
                    report.strategyUsed = req.strategy;
                    report.succeeded = false;
                    report.cancelled = result.cancelled;
                    QString errMsg = result.error.trimmed();
                    if (errMsg.isEmpty())
                        errMsg = result.detail.trimmed();
                    if (errMsg.isEmpty())
                        errMsg = result.cancelled ? quesail::trText("已取消") : quesail::trText("执行失败");
                    report.summary = errMsg;
                    quesail::NamespaceRenameStepResult step;
                    step.stage = quesail::trText("执行");
                    step.objectName = req.oldName;
                    step.succeeded = false;
                    step.warning = false;
                    step.message = errMsg;
                    report.steps.push_back(step);
                    report.failedSteps = 1;
                }
                if (dlgGuard)
                    dlgGuard->applyRenameReport(report);

                if (!report.succeeded)
                    return;

                // Post-rename profile & metadata cache sync
                if (!report.updatedProfileDatabase.isEmpty() && req.updateProfileReference) {
                    const QString newDb = report.updatedProfileDatabase;
                    for (auto &p : profiles_) {
                        if (p.id == profileId) {
                            p.database = newDb;
                            break;
                        }
                    }
                    store_.updateProfileMetadata(profileId, [newDb](quesail::ConnectionProfile &p) {
                        if (p.database == newDb)
                            return false;
                        p.database = newDb;
                        return true;
                    });
                }

                // Clear cached database/schema lists referencing the old name
                if (req.kind == quesail::NamespaceKind::Database) {
                    if (queryDatabases_.contains(profileId)) {
                        QStringList &dbs = queryDatabases_[profileId];
                        for (QString &d : dbs) {
                            if (d.compare(req.oldName, Qt::CaseInsensitive) == 0)
                                d = req.newName;
                        }
                        dbs.removeDuplicates();
                    }
                    const QString oldPrefix = profileId + QChar(0x1f) + req.oldName;
                    querySchemas_.remove(oldPrefix);
                } else {
                    const QString prefix = profileId + QChar(0x1f);
                    for (auto it = querySchemas_.begin(); it != querySchemas_.end(); ++it) {
                        if (!it.key().startsWith(prefix))
                            continue;
                        for (QString &s : it.value()) {
                            if (s.compare(req.oldName, Qt::CaseInsensitive) == 0)
                                s = req.newName;
                        }
                        it.value().removeDuplicates();
                    }
                }

                if (metadata_)
                    metadata_->invalidate(profileId, req.oldName);
                if (quesail::ui::migrateTableSettingsNamespaceKeys(
                        tableSettings_, profileId, req.kind, req.oldName, req.newName)) {
                    saveTableSettings(tableSettings_);
                }
                if (navigation_)
                    navigation_->queueRefresh(profileId);

                int syncedTabs = 0;
                int affectedOtherTabs = 0;
                if (tabs_ && req.updateProfileReference) {
                    for (int i = 0; i < tabs_->count(); ++i) {
                        QWidget *w = tabs_->widget(i);
                        if (auto *pane = qobject_cast<QueryPane *>(w)) {
                            if (pane->profileId != profileId)
                                continue;
                            if (req.kind == quesail::NamespaceKind::Database &&
                                (pane->database.compare(req.oldName, Qt::CaseInsensitive) == 0 ||
                                 pane->sessionDatabase.compare(req.oldName, Qt::CaseInsensitive) == 0)) {
                                if (pane->database.compare(req.oldName, Qt::CaseInsensitive) == 0)
                                    pane->database = req.newName;
                                if (pane->sessionDatabase.compare(req.oldName, Qt::CaseInsensitive) == 0)
                                    pane->sessionDatabase = req.newName;
                                pane->sessionContextChanged = true;
                                configureQueryContext(pane, false);
                                ++syncedTabs;
                            } else if (req.kind == quesail::NamespaceKind::Schema &&
                                       pane->schema.compare(req.oldName, Qt::CaseInsensitive) == 0) {
                                pane->schema = req.newName;
                                pane->sessionContextChanged = true;
                                configureQueryContext(pane, false);
                                ++syncedTabs;
                            }
                            continue;
                        }
                        if (auto *dataPane = qobject_cast<DataPane *>(w)) {
                            if (dataPane->profileId != profileId)
                                continue;
                            if (req.kind == quesail::NamespaceKind::Database &&
                                dataPane->database.compare(req.oldName, Qt::CaseInsensitive) == 0) {
                                dataPane->database = req.newName;
                                ++affectedOtherTabs;
                            } else if (req.kind == quesail::NamespaceKind::Schema &&
                                       dataPane->tableNode().schema.compare(req.oldName, Qt::CaseInsensitive) == 0) {
                                ++affectedOtherTabs;
                            }
                            continue;
                        }
                        if (auto *sourcePane = qobject_cast<SourcePane *>(w)) {
                            if (sourcePane->profileId != profileId)
                                continue;
                            if (req.kind == quesail::NamespaceKind::Database &&
                                sourcePane->database.compare(req.oldName, Qt::CaseInsensitive) == 0) {
                                sourcePane->database = req.newName;
                                sourcePane->node.database = req.newName;
                                ++syncedTabs;
                            } else if (req.kind == quesail::NamespaceKind::Schema &&
                                       sourcePane->node.schema.compare(req.oldName, Qt::CaseInsensitive) == 0) {
                                sourcePane->node.schema = req.newName;
                                ++syncedTabs;
                            }
                            continue;
                        }
                        if (auto *tablePane = qobject_cast<TablePane *>(w)) {
                            if (tablePane->profileId == profileId &&
                                ((req.kind == quesail::NamespaceKind::Database &&
                                  tablePane->database.compare(req.oldName, Qt::CaseInsensitive) == 0) ||
                                 (req.kind == quesail::NamespaceKind::Schema &&
                                  tablePane->tableNode().schema.compare(req.oldName, Qt::CaseInsensitive) == 0))) {
                                if (req.kind == quesail::NamespaceKind::Database)
                                    tablePane->database = req.newName;
                                ++affectedOtherTabs;
                            }
                            continue;
                        }
                        if (qobject_cast<SchemaComparePane *>(w) || qobject_cast<DataComparePane *>(w)) {
                            ++affectedOtherTabs;
                        }
                    }
                }
                if (status_ && (syncedTabs > 0 || affectedOtherTabs > 0)) {
                    status_->setText(quesail::trText("已重命名：%1 → %2（已同步 %3 个标签，建议刷新 %4 个已打开视图）")
                                         .arg(req.oldName, req.newName)
                                         .arg(syncedTabs)
                                         .arg(affectedOtherTabs));
                }
            });
    });

    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

bool MainWindow::restoreNamespaceRenameDialog(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::namespaceRenameSnapshotFromJson(*obj);
    if (!snap)
        return false;
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](const auto &p) { return p.id == snap->profileId; });
    if (it == profiles_.end())
        return false;

    quesail::CatalogNode node;
    const bool isSchema = (static_cast<quesail::NamespaceKind>(snap->kind) == quesail::NamespaceKind::Schema);
    node.kind = isSchema ? QStringLiteral("schema") : QStringLiteral("database");
    node.name = snap->oldName;
    if (isSchema)
        node.schema = snap->oldName;
    else
        node.database = snap->oldName;

    auto *dlg = new quesail::ui::RenameNamespaceDialog(*it, node, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setLivePreflightEnabled(false);
    const QString profileId = snap->profileId;
    dlg->setOpenSqlInEditorHandler([this, profileId](const QString &sql) {
        newQuery(sql, profileId);
    });
    if (snap->hasReport)
        dlg->showRestoredReport(snap->report);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
    return true;
}

void MainWindow::installNamespaceRenameShortcut() {
    if (!navigation_)
        return;
    auto *shortcut = new QShortcut(QKeySequence(Qt::Key_F2), navigation_);
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(shortcut, &QShortcut::activated, this, [this] {
        if (!navigation_)
            return;
        auto *item = navigation_->currentItem();
        if (!item)
            return;
        const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (node.kind != QLatin1String("database") && node.kind != QLatin1String("schema"))
            return;
        const QString profileId = item->data(0, ProfileRole).toString();
        auto it = std::find_if(profiles_.begin(), profiles_.end(),
                               [&](const auto &p) { return p.id == profileId; });
        if (it == profiles_.end() || it->readOnly)
            return;
        const auto nsKind = (node.kind == QLatin1String("schema"))
            ? quesail::NamespaceKind::Schema : quesail::NamespaceKind::Database;
        const QString nsName = (nsKind == quesail::NamespaceKind::Schema) ? node.schema : node.database;
        if (!quesail::supportsNamespaceRename(it->driver, nsKind) ||
            quesail::isProtectedNamespaceForRename(it->driver, nsKind, nsName)) {
            return;
        }
        openRenameNamespaceDialog(profileId, node);
    });
}
