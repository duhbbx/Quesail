// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "main_window.hpp"

#include "message_dialog.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "query_pane.hpp"
#include "query_session_controller.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_rename.hpp"
#include "rename_namespace_dialog.hpp"

#include <QPointer>
#include <QTabWidget>
#include <algorithm>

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

                if (!result.payload.canConvert<quesail::NamespaceRenameReport>())
                    return;
                const auto report = result.payload.value<quesail::NamespaceRenameReport>();
                if (dlgGuard)
                    dlgGuard->applyRenameReport(report);

                if (!report.succeeded)
                    return;

                // Post-rename client state sync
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

                if (metadata_)
                    metadata_->invalidate(profileId, req.oldName);
                if (navigation_)
                    navigation_->queueRefresh(profileId);

                if (tabs_ && req.updateProfileReference) {
                    for (int i = 0; i < tabs_->count(); ++i) {
                        auto *pane = qobject_cast<QueryPane *>(tabs_->widget(i));
                        if (!pane)
                            continue;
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
                        } else if (req.kind == quesail::NamespaceKind::Schema &&
                                   pane->schema.compare(req.oldName, Qt::CaseInsensitive) == 0) {
                            pane->schema = req.newName;
                            pane->sessionContextChanged = true;
                            configureQueryContext(pane, false);
                        }
                    }
                }
            });
    });

    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}
