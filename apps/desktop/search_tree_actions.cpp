// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "search_tree_actions.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/search_index.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "search_dialogs.hpp"
#include "task_tracker.hpp"

#include <QAction>
#include <QJsonDocument>
#include <QMenu>
#include <QPointer>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <memory>

namespace quesail::ui {
namespace {

using Icon = QuickActionIcon;

bool isWriteCommand(const QJsonObject &command) {
    const QString op = command.value(QStringLiteral("operation")).toString();
    return op != QLatin1String("indices") && op != QLatin1String("indexSettings") &&
           op != QLatin1String("mapping") && op != QLatin1String("indexStats") &&
           op != QLatin1String("aliases") && op != QLatin1String("indexTemplates") &&
           op != QLatin1String("clusterHealth");
}

void runSearchTreeCommand(QWidget *parent,
                          const SearchTreeActionCallbacks &callbacks,
                          const QString &taskTitle,
                          const QString &targetName,
                          const QJsonObject &command,
                          bool refreshOnSuccess,
                          std::function<void(const quesail::QueryResult &)> onResult = {}) {
    if (!parent || !callbacks.resolveProfile)
        return;
    const auto profileOpt = callbacks.resolveProfile();
    if (!profileOpt)
        return;
    const bool writes = isWriteCommand(command);
    if (writes && profileOpt->readOnly) {
        MessageDialog::warning(parent,
                               quesail::trText(QStringLiteral("无法执行索引操作")),
                               quesail::trText(QStringLiteral("只读连接不能执行索引变更操作。")));
        return;
    }

    const quesail::ConnectionProfile work = *profileOpt;
    const QString displayName = work.name.isEmpty() ? work.host : work.name;
    const QString scope = targetName.isEmpty()
                              ? displayName
                              : quesail::trText(QStringLiteral("%1 · %2")).arg(displayName, targetName);
    const QString jsonCommand = QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
    const QString op = command.value(QStringLiteral("operation")).toString();

    struct CommandOutcome {
        quesail::QueryResult result;
        QString error;
        bool cancelled = false;
    };
    auto out = std::make_shared<CommandOutcome>();
    auto cancel = quesail::cancellation();
    const auto tracked = trackBackgroundTask(parent, quesail::TaskSpec{taskTitle, scope, {}, {}}, cancel);
    QPointer<QWidget> guard(parent);

    auto *thread = createGuardedThread(
        "search-index-action",
        [work, jsonCommand, cancel, out] {
            auto db = quesail::connectDatabase(work);
            if (!db) {
                out->error = quesail::trText(QStringLiteral("无法建立搜索服务连接。"));
                return;
            }
            quesail::QueryLimits limits;
            limits.maxRows = 500;
            limits.maxCellBytes = 256 * 1024;
            limits.maxBytes = 8 * 1024 * 1024;
            out->result = db->execute(jsonCommand, limits, cancel);
            out->cancelled = out->result.cancelled;
            out->error = out->result.error;
        },
        [out](const QString &err) { out->error = err; });

    QObject::connect(thread, &QThread::finished, parent,
                     [guard, out, cancel, tracked, taskTitle, targetName, op, writes,
                      refreshOnSuccess, callbacks, onResult = std::move(onResult)] {
                         if (!guard)
                             return;
                         if (out->cancelled || cancel->load()) {
                             const QString msg = quesail::trText(QStringLiteral("已取消操作：%1")).arg(taskTitle);
                             tracked->finish({msg, {}, {}, {}, true, {}});
                             if (callbacks.notifyStatus)
                                 callbacks.notifyStatus(msg);
                             return;
                         }
                         if (!out->error.isEmpty()) {
                             tracked->finish({{}, out->error, {}, {}, false, {}});
                             if (callbacks.notifyStatus)
                                 callbacks.notifyStatus(
                                     quesail::trText(QStringLiteral("%1失败：%2")).arg(taskTitle, out->error));
                             MessageDialog::warning(guard,
                                                    quesail::trText(QStringLiteral("%1失败")).arg(taskTitle),
                                                    out->error);
                             return;
                         }

                         QString okMsg;
                         if (op == QLatin1String("clearIndex") && !out->result.rows.isEmpty()) {
                             const int deleted = out->result.rows.first().value(1).toInt();
                             okMsg = quesail::trText(QStringLiteral("已清空索引 %1（删除 %2 条文档）"))
                                         .arg(targetName)
                                         .arg(deleted);
                         } else {
                             okMsg = targetName.isEmpty()
                                         ? quesail::trText(QStringLiteral("%1已完成")).arg(taskTitle)
                                         : quesail::trText(QStringLiteral("%1已完成：%2")).arg(taskTitle, targetName);
                         }
                         tracked->finish({okMsg, {}, {}, {}, false, {}});
                         if (callbacks.notifyStatus && (!onResult || writes))
                             callbacks.notifyStatus(okMsg);
                         if (refreshOnSuccess && callbacks.onMutated)
                             callbacks.onMutated();
                         if (onResult)
                             onResult(out->result);
                     });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void scheduleOnParent(QWidget *parent, std::function<void()> fn) {
    QPointer<QWidget> guard(parent);
    QTimer::singleShot(0, parent, [guard, fn = std::move(fn)] {
        if (guard)
            fn();
    });
}

} // namespace

void appendSearchIndexTreeActions(QMenu &menu,
                                  QWidget *parent,
                                  quesail::DatabaseKind driver,
                                  const quesail::CatalogNode &node,
                                  bool enabled,
                                  const SearchTreeActionCallbacks &callbacks) {
    if (!quesail::isSearchService(driver))
        return;

    const bool isIndex = node.kind == QLatin1String("searchIndex");
    const bool systemIndex = isIndex && node.object.startsWith(QLatin1Char('.'));
    const bool writableIndex = enabled && isIndex && !systemIndex;
    const bool hasUuid = isIndex && !node.key.isEmpty();

    auto *createAction = addIconAction(menu, Icon::Add, quesail::trText(QStringLiteral("新建索引")), parent,
                                       [parent, callbacks] {
                                           scheduleOnParent(parent, [parent, callbacks] {
                                               if (const auto cmd = quesail::searchui::promptCreateSearchIndex(parent)) {
                                                   runSearchTreeCommand(
                                                       parent, callbacks,
                                                       quesail::trText(QStringLiteral("新建索引")),
                                                       cmd->value(QStringLiteral("index")).toString(),
                                                       *cmd, true);
                                               }
                                           });
                                       });
    createAction->setObjectName(QStringLiteral("contextSearchCreateIndex"));
    createAction->setEnabled(enabled);

    if (!isIndex)
        return;

    const QString indexName = node.object;
    const QString indexUuid = node.key;

    auto *settingsAction = addIconAction(
        menu, Icon::Settings, quesail::trText(QStringLiteral("编辑设置")), parent,
        [parent, indexName, indexUuid, callbacks] {
            scheduleOnParent(parent, [parent, indexName, indexUuid, callbacks] {
                runSearchTreeCommand(
                    parent, callbacks,
                    quesail::trText(QStringLiteral("读取索引设置")),
                    indexName,
                    QJsonObject{{QStringLiteral("operation"), QStringLiteral("indexSettings")},
                                {QStringLiteral("index"), indexName}},
                    false,
                    [parent, indexName, indexUuid, callbacks](const quesail::QueryResult &res) {
                        const QJsonObject current = res.rows.isEmpty()
                            ? QJsonObject{}
                            : QJsonDocument::fromJson(res.rows.first().value(1).toString().toUtf8()).object();
                        if (const auto cmd = quesail::searchui::promptEditSearchSettings(
                                parent, indexName, indexUuid, current)) {
                            runSearchTreeCommand(
                                parent, callbacks,
                                quesail::trText(QStringLiteral("更新索引设置")),
                                indexName, *cmd, true);
                        }
                    });
            });
        });
    settingsAction->setObjectName(QStringLiteral("contextSearchEditSettings"));
    settingsAction->setEnabled(writableIndex && hasUuid);

    auto *mappingAction = addIconAction(
        menu, Icon::Columns, quesail::trText(QStringLiteral("更新字段映射")), parent,
        [parent, indexName, indexUuid, callbacks] {
            scheduleOnParent(parent, [parent, indexName, indexUuid, callbacks] {
                runSearchTreeCommand(
                    parent, callbacks,
                    quesail::trText(QStringLiteral("读取字段映射")),
                    indexName,
                    QJsonObject{{QStringLiteral("operation"), QStringLiteral("mapping")},
                                {QStringLiteral("index"), indexName}},
                    false,
                    [parent, indexName, indexUuid, callbacks](const quesail::QueryResult &res) {
                        const QJsonObject current = res.rows.isEmpty()
                            ? QJsonObject{}
                            : QJsonDocument::fromJson(res.rows.first().value(1).toString().toUtf8()).object();
                        if (const auto cmd = quesail::searchui::promptEditSearchMapping(
                                parent, indexName, indexUuid, current)) {
                            runSearchTreeCommand(
                                parent, callbacks,
                                quesail::trText(QStringLiteral("更新字段映射")),
                                indexName, *cmd, true);
                        }
                    });
            });
        });
    mappingAction->setObjectName(QStringLiteral("contextSearchEditMapping"));
    mappingAction->setEnabled(writableIndex && hasUuid);

    auto *refreshAction = addIconAction(
        menu, Icon::Refresh, quesail::trText(QStringLiteral("刷新索引")), parent,
        [parent, indexName, callbacks] {
            scheduleOnParent(parent, [parent, indexName, callbacks] {
                runSearchTreeCommand(
                    parent, callbacks,
                    quesail::trText(QStringLiteral("刷新索引")),
                    indexName,
                    QJsonObject{{QStringLiteral("operation"), QStringLiteral("refreshIndex")},
                                {QStringLiteral("index"), indexName}},
                    true);
            });
        });
    refreshAction->setObjectName(QStringLiteral("contextSearchRefreshIndex"));
    refreshAction->setEnabled(writableIndex);

    auto *clearAction = addIconAction(
        menu, Icon::Erase, quesail::trText(QStringLiteral("清空数据")), parent,
        [parent, indexName, indexUuid, callbacks] {
            scheduleOnParent(parent, [parent, indexName, indexUuid, callbacks] {
                if (!quesail::searchui::confirmSearchTargetName(
                        parent,
                        quesail::trText(QStringLiteral("清空索引数据 · %1")).arg(indexName),
                        quesail::trText(QStringLiteral("此操作将删除索引 %1 中的全部文档且不可恢复。请输入完整索引名称 %1 以确认清空：")).arg(indexName),
                        indexName,
                        quesail::trText(QStringLiteral("确认清空")))) {
                    return;
                }
                const QJsonObject cmd{
                    {QStringLiteral("operation"), QStringLiteral("clearIndex")},
                    {QStringLiteral("index"), indexName},
                    {QStringLiteral("uuid"), indexUuid},
                    {QStringLiteral("confirm"), indexName}
                };
                runSearchTreeCommand(parent, callbacks,
                                     quesail::trText(QStringLiteral("清空索引数据")),
                                     indexName, cmd, true);
            });
        });
    clearAction->setObjectName(QStringLiteral("contextSearchClearIndex"));
    clearAction->setEnabled(writableIndex && hasUuid);

    auto *deleteAction = addIconAction(
        menu, Icon::Remove, quesail::trText(QStringLiteral("删除索引")), parent,
        [parent, indexName, indexUuid, callbacks] {
            scheduleOnParent(parent, [parent, indexName, indexUuid, callbacks] {
                if (!quesail::searchui::confirmSearchTargetName(
                        parent,
                        quesail::trText(QStringLiteral("删除索引 · %1")).arg(indexName),
                        quesail::trText(QStringLiteral("删除操作不可恢复。请输入完整索引名称 %1 以确认删除：")).arg(indexName),
                        indexName)) {
                    return;
                }
                const QJsonObject cmd{
                    {QStringLiteral("operation"), QStringLiteral("deleteIndex")},
                    {QStringLiteral("index"), indexName},
                    {QStringLiteral("uuid"), indexUuid},
                    {QStringLiteral("confirm"), indexName}
                };
                runSearchTreeCommand(parent, callbacks,
                                     quesail::trText(QStringLiteral("删除索引")),
                                     indexName, cmd, true);
            });
        });
    deleteAction->setObjectName(QStringLiteral("contextSearchDeleteIndex"));
    deleteAction->setEnabled(writableIndex && hasUuid);

    auto *opsMenu = addIconMenu(menu, Icon::Repair, quesail::trText(QStringLiteral("索引运维")));
    opsMenu->setObjectName(QStringLiteral("contextSearchIndexOpsMenu"));
    opsMenu->setEnabled(enabled);

    const auto addLifecycle = [&](Icon icon, const QString &label, const QString &op,
                                  const QJsonObject &extra = {}) {
        auto *entry = addIconAction(*opsMenu, icon, label, parent,
                                    [parent, indexName, label, op, extra, callbacks] {
                                        scheduleOnParent(parent, [parent, indexName, label, op, extra, callbacks] {
                                            QJsonObject cmd = extra;
                                            cmd.insert(QStringLiteral("operation"), op);
                                            cmd.insert(QStringLiteral("index"), indexName);
                                            runSearchTreeCommand(parent, callbacks, label, indexName, cmd,
                                                                 quesail::isSearchCatalogChange(op));
                                        });
                                    });
        entry->setEnabled(writableIndex);
    };

    addLifecycle(Icon::Save, quesail::trText(QStringLiteral("落盘 (Flush)")), QStringLiteral("flushIndex"));
    addLifecycle(Icon::Run, quesail::trText(QStringLiteral("打开索引")), QStringLiteral("openIndex"));
    addLifecycle(Icon::Close, quesail::trText(QStringLiteral("关闭索引")), QStringLiteral("closeIndex"));
    addLifecycle(Icon::Repair, quesail::trText(QStringLiteral("合并段 (Forcemerge)")),
                 QStringLiteral("forcemergeIndex"), QJsonObject{{QStringLiteral("maxSegments"), 1}});

    auto *reindexAction = addIconAction(
        *opsMenu, Icon::Compare, quesail::trText(QStringLiteral("数据迁移 Reindex")), parent,
        [parent, indexName, callbacks] {
            scheduleOnParent(parent, [parent, indexName, callbacks] {
                runSearchTreeCommand(
                    parent, callbacks,
                    quesail::trText(QStringLiteral("读取索引列表")),
                    QString(),
                    QJsonObject{{QStringLiteral("operation"), QStringLiteral("indices")}},
                    false,
                    [parent, indexName, callbacks](const quesail::QueryResult &res) {
                        QStringList names;
                        for (const auto &row : res.rows) {
                            const QString name = row.value(0).toString();
                            if (!name.isEmpty() && !name.startsWith(QLatin1Char('.')))
                                names << name;
                        }
                        if (const auto cmd = quesail::searchui::promptSearchReindex(parent, names, indexName)) {
                            runSearchTreeCommand(
                                parent, callbacks,
                                quesail::trText(QStringLiteral("数据迁移 Reindex")),
                                cmd->value(QStringLiteral("body")).toObject()
                                    .value(QStringLiteral("dest")).toObject()
                                    .value(QStringLiteral("index")).toString(),
                                *cmd, true);
                        }
                    });
            });
        });
    reindexAction->setEnabled(writableIndex);

    opsMenu->addSeparator();
    auto *draftMenu = addIconMenu(*opsMenu, Icon::Document, quesail::trText(QStringLiteral("生成管理命令")));
    draftMenu->setEnabled(callbacks.openQueryDraft != nullptr);
    const auto addDraft = [&](Icon icon, const QString &title, const QJsonObject &command, bool needsIdentity) {
        auto *entry = addIconAction(*draftMenu, icon, title, parent, [callbacks, command] {
            if (callbacks.openQueryDraft)
                callbacks.openQueryDraft(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented)));
        });
        if (needsIdentity)
            entry->setEnabled(hasUuid && !systemIndex);
    };
    addDraft(Icon::Add, quesail::trText(QStringLiteral("新建索引")),
             {{QStringLiteral("operation"), QStringLiteral("createIndex")},
              {QStringLiteral("index"), QString()},
              {QStringLiteral("body"), QJsonObject{
                   {QStringLiteral("settings"), QJsonObject{{QStringLiteral("number_of_shards"), 1}}},
                   {QStringLiteral("mappings"), QJsonObject{{QStringLiteral("properties"), QJsonObject{}}}}}}},
             false);
    addDraft(Icon::Settings, quesail::trText(QStringLiteral("编辑索引设置")),
             {{QStringLiteral("operation"), QStringLiteral("updateIndexSettings")},
              {QStringLiteral("index"), indexName},
              {QStringLiteral("uuid"), indexUuid},
              {QStringLiteral("body"), QJsonObject{{QStringLiteral("index"),
                   QJsonObject{{QStringLiteral("refresh_interval"), QStringLiteral("1s")}}}}}},
             true);
    addDraft(Icon::Edit, quesail::trText(QStringLiteral("更新字段映射")),
             {{QStringLiteral("operation"), QStringLiteral("updateIndexMapping")},
              {QStringLiteral("index"), indexName},
              {QStringLiteral("uuid"), indexUuid},
              {QStringLiteral("body"), QJsonObject{{QStringLiteral("properties"), QJsonObject{}}}}},
             true);
    addDraft(Icon::Erase, quesail::trText(QStringLiteral("清空数据")),
             {{QStringLiteral("operation"), QStringLiteral("clearIndex")},
              {QStringLiteral("index"), indexName},
              {QStringLiteral("uuid"), indexUuid},
              {QStringLiteral("confirm"), QString()}},
             true);
    addDraft(Icon::Remove, quesail::trText(QStringLiteral("删除索引")),
             {{QStringLiteral("operation"), QStringLiteral("deleteIndex")},
              {QStringLiteral("index"), indexName},
              {QStringLiteral("uuid"), indexUuid},
              {QStringLiteral("confirm"), QString()}},
             true);
}

} // namespace quesail::ui
