#include "table_design_controller.hpp"
#include "table_pane.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/table_design_impact.hpp"
#include "semantic_graph_workspace_indexer.hpp"
#include "table_design_rename_impact.hpp"
#include "database_job.hpp"

#include "message_dialog.hpp"
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <utility>

namespace {

QString impactKindLabel(quesail::ColumnChangeImpactKind kind) {
    using K = quesail::ColumnChangeImpactKind;
    switch (kind) {
    case K::Index: return quesail::trText(QStringLiteral("索引"));
    case K::ForeignKey: return quesail::trText(QStringLiteral("外键"));
    case K::Check: return quesail::trText(QStringLiteral("检查约束"));
    case K::Trigger: return quesail::trText(QStringLiteral("触发器"));
    case K::GeneratedColumn: return quesail::trText(QStringLiteral("生成列"));
    case K::ExternalForeignKey: return quesail::trText(QStringLiteral("跨表外键"));
    case K::ExternalView: return quesail::trText(QStringLiteral("依赖视图"));
    case K::ColumnRenamePlan: return quesail::trText(QStringLiteral("字段改名调度"));
    case K::PartitionKey: return quesail::trText(QStringLiteral("分区键"));
    case K::ExternalRoutine: return quesail::trText(QStringLiteral("存储过程"));
    case K::WorkspaceScript: return quesail::trText(QStringLiteral("本地脚本"));
    }
    return {};
}

QString impactActionLabel(quesail::ColumnChangeImpactAction action) {
    using A = quesail::ColumnChangeImpactAction;
    switch (action) {
    case A::AutoUpdateColumn: return quesail::trText(QStringLiteral("自动同步列"));
    case A::AutoUpdateExpression: return quesail::trText(QStringLiteral("自动更新表达式"));
    case A::AutoDropObject: return quesail::trText(QStringLiteral("保存时先删除"));
    case A::ManualReviewRequired: return quesail::trText(QStringLiteral("需人工检查"));
    }
    return {};
}

enum class ImpactChoice { Cancel, AutoSyncAndSave, SaveAsDraft };

ImpactChoice promptColumnImpactDialog(
    QWidget *parent,
    const quesail::TableColumnImpactReport &report,
    const std::function<void(QWidget *)> &onPreviewCrossObject) {
    QDialog dlg(parent);
    dlg.setWindowTitle(quesail::trText(QStringLiteral("字段变更依赖影响检查")));
    dlg.resize(760, 420);

    auto *layout = new QVBoxLayout(&dlg);
    auto *header = new QLabel(
        quesail::trText(QStringLiteral("检测到删除或重命名字段会影响以下 %1 个对象或外部依赖，请选择处理方式："))
            .arg(report.impacts.size()),
        &dlg);
    header->setWordWrap(true);
    layout->addWidget(header);

    auto *table = new QTableWidget(report.impacts.size(), 5, &dlg);
    table->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("对象名称")),
        quesail::trText(QStringLiteral("涉及字段")),
        quesail::trText(QStringLiteral("处理方式")),
        quesail::trText(QStringLiteral("影响说明"))});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);

    for (int row = 0; row < report.impacts.size(); ++row) {
        const auto &imp = report.impacts[row];
        const QString fieldDesc = imp.newColumn.isEmpty()
            ? imp.oldColumn
            : (imp.oldColumn + QStringLiteral(" -> ") + imp.newColumn);
        table->setItem(row, 0, new QTableWidgetItem(impactKindLabel(imp.kind)));
        table->setItem(row, 1, new QTableWidgetItem(imp.objectName));
        table->setItem(row, 2, new QTableWidgetItem(fieldDesc));
        table->setItem(row, 3, new QTableWidgetItem(impactActionLabel(imp.action)));
        table->setItem(row, 4, new QTableWidgetItem(imp.summary));
    }
    layout->addWidget(table, 1);

    if (report.hasManualReviewItems()) {
        auto *warn = new QLabel(
            quesail::trText(QStringLiteral("注意：包含跨表外键、视图、触发器或已引用该列的生成列，保存后请按需调整相关外部对象。")),
            &dlg);
        warn->setWordWrap(true);
        layout->addWidget(warn);
    }

    auto *buttons = new QHBoxLayout;
    if (onPreviewCrossObject) {
        auto *crossBtn = new quesail::ui::PushButton(
            quesail::trText(QStringLiteral("跨对象影响预览")), &dlg);
        crossBtn->setObjectName(QStringLiteral("tableImpactCrossObjectButton"));
        QObject::connect(crossBtn, &QPushButton::clicked, &dlg, [&] {
            onPreviewCrossObject(&dlg);
        });
        buttons->addWidget(crossBtn);
    }
    buttons->addStretch(1);
    ImpactChoice choice = ImpactChoice::Cancel;

    QPushButton *syncBtn = nullptr;
    if (report.hasAutoSyncItems()) {
        syncBtn = new QPushButton(quesail::trText(QStringLiteral("自动同步并保存")), &dlg);
        syncBtn->setProperty("primary", true);
        QObject::connect(syncBtn, &QPushButton::clicked, &dlg, [&] {
            choice = ImpactChoice::AutoSyncAndSave;
            dlg.accept();
        });
        buttons->addWidget(syncBtn);
    }

    auto *draftBtn = new QPushButton(quesail::trText(QStringLiteral("按当前草稿保存")), &dlg);
    if (!syncBtn) draftBtn->setProperty("primary", true);
    QObject::connect(draftBtn, &QPushButton::clicked, &dlg, [&] {
        choice = ImpactChoice::SaveAsDraft;
        dlg.accept();
    });
    buttons->addWidget(draftBtn);

    auto *cancelBtn = new QPushButton(quesail::trText(QStringLiteral("取消")), &dlg);
    QObject::connect(cancelBtn, &QPushButton::clicked, &dlg, [&] {
        choice = ImpactChoice::Cancel;
        dlg.reject();
    });
    buttons->addWidget(cancelBtn);

    layout->addLayout(buttons);
    dlg.exec();
    return choice;
}

} // namespace

TableDesignController::TableDesignController(TablePane &pane, quesail::QueryService &service,
                                             ResolveProfile resolveProfile,
                                             HasDataDraft hasDataDraft,
                                             CheckExternalDeps checkExternalDeps)
    : QObject(&pane), pane_(pane), service_(service),
      resolveProfile_(std::move(resolveProfile)), hasDataDraft_(std::move(hasDataDraft)),
      checkExternalDeps_(std::move(checkExternalDeps)) {
    pane_.setReferenceLoader([this](QObject* owner, const quesail::CatalogNode& request,
                                   TablePane::ReferenceChoices finish) {
        const QPointer<QObject> editor(owner);
        const auto profile = resolveProfile_();
        if (!editor) return;
        if (!profile) {
            finish({}, quesail::trText(QStringLiteral("连接不可用")));
            return;
        }
        auto target = quesail::scopeDatabase(*profile, request);
        target.advanced.initialSql.clear();
        target.readOnly = target.readOnly || quesail::isFileDatabase(target.driver) ||
            quesail::isMySqlFamily(target.driver) || quesail::usesNativePostgres(target.driver);
        const auto token = quesail::cancellation();
        connect(owner, &QObject::destroyed, this, [token] { token->store(true); });
        runDatabaseJob(owner, [target, request, token] {
            const auto database = quesail::connectDatabase(target);
            if (request.kind.startsWith("tableChoice_")) {
                using K = quesail::DatabaseKind;
                const auto key = request.kind.mid(12);
                QString sql;
                if (key == "engine") sql = "SELECT ENGINE FROM information_schema.ENGINES WHERE SUPPORT IN ('YES','DEFAULT') ORDER BY ENGINE";
                else if (key == "charset") sql = "SHOW CHARACTER SET";
                else if (target.driver == K::SQLServer) sql = "SELECT name FROM sys.fn_helpcollations() ORDER BY name";
                else if (quesail::usesPostgresCompatibleSql(target.driver))
                    sql = "SELECT DISTINCT collname FROM pg_catalog.pg_collation "
                          "WHERE collencoding IN (-1, pg_char_to_encoding(current_setting('server_encoding'))) "
                          "AND pg_collation_is_visible(oid) ORDER BY collname";
                else
                    sql = "SHOW COLLATION";
                const auto rows = database->execute(sql, {12000, 2 * 1024 * 1024, 1024}, token);
                QStringList choices;
                for (const auto& row : rows.rows)
                    if (!row.value(0).toString().isEmpty() &&
                        (request.key.isEmpty() || row.value(1).toString().compare(request.key, Qt::CaseInsensitive)==0))
                        choices << row.value(0).toString();
                choices.removeDuplicates();
                choices.sort(Qt::CaseInsensitive);
                return qMakePair(choices, rows.error);
            }
            const auto result = quesail::loadCatalog(*database, target, request, token);
            QStringList choices;
            for (const auto& node : result.nodes) {
                if (node.kind == "database" || node.kind == "schema" || node.kind == "table" || node.kind == "column")
                    choices << node.name;
                if (node.kind == "tablespace" && node.detail != "TEMPORARY" && node.detail != "UNDO" &&
                    node.detail != "用户临时" && node.detail != "系统临时" &&
                    node.tableProperties.value("status").toString() != "OFFLINE" && node.name != "pg_global" &&
                    (target.driver != quesail::DatabaseKind::PolarDbXStandard || node.detail == "General"))
                    choices << node.name;
            }
            if (request.kind == "tablespaces" && quesail::usesStandardMySqlDialect(target.driver))
                choices << "innodb_file_per_table" << "innodb_system";
            if (request.kind == "tablespaces" && target.driver == quesail::DatabaseKind::PolarDbXStandard)
                choices << "innodb_file_per_table";
            return qMakePair(choices, result.error);
        }, [finish = std::move(finish)](std::optional<QPair<QStringList, QString>> result, const QString& error) {
            if (result) finish(result->first, result->second);
            else finish({}, error);
        });
    });
    connect(&pane_, &TablePane::draftChanged, this, [this] {
        if (operation_ != Operation::Idle || !pane_.isLoaded() || !pane_.originalDefinition().exists)
            return;
        const auto profile = resolveProfile_();
        if (!profile) return;
        auto report = quesail::analyzeTableColumnChangeImpacts(
            profile->driver, pane_.originalDefinition(), pane_.definition());
        if (const auto *semGraph = quesail::ui::workspaceSemanticGraphForWindow(pane_.window())) {
            const auto colChanges = quesail::detectTableColumnChanges(
                profile->driver, pane_.originalDefinition(), pane_.definition());
            const auto semImpacts = quesail::desktop::collectSemanticColumnImpacts(
                semGraph, *profile, pane_.originalDefinition(), colChanges);
            for (int i = 0; i < int(semImpacts.size()); ++i)
                report.impacts.push_back(semImpacts.at(i));
        }
        if (!report.isEmpty()) {
            emit statusChanged(
                quesail::trText(QStringLiteral("字段删除或重命名会影响 %1 个关联对象，保存时可自动同步"))
                    .arg(report.impacts.size()));
        }
    });
    connect(&pane_, &TablePane::reloadRequested, this, &TableDesignController::reload);
    connect(&pane_, &TablePane::saveRequested, this, &TableDesignController::save);
    connect(&pane_, &TablePane::stopRequested, this, [this] {
        if (operation_ == Operation::Read)
            service_.cancelRead(requestId_);
        else if (operation_ == Operation::Save)
            service_.cancelOperation();
    });
    connect(&service_, &quesail::QueryService::tableDesignCompleted,
            this, &TableDesignController::complete);
}

void TableDesignController::reload() {
    if (pane_.property("closingWorkspace").toBool() || operation_ != Operation::Idle)
        return;
    if (service_.operationBusy()) {
        emit statusChanged(quesail::trText(QStringLiteral("请等待当前操作完成后重新读取")));
        return;
    }
    if (pane_.isLoaded() && pane_.dirty() &&
        quesail::ui::MessageDialog::question(pane_.window(), quesail::trText(QStringLiteral("重新读取表结构")),
                              quesail::trText(QStringLiteral("丢弃尚未保存的修改并重新读取？")),
                              QMessageBox::Discard | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Discard)
        return;

    const auto profile = resolveProfile_();
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (!profile || !service_.tableDefinition(*profile, pane_.tableNode(), id))
        return;
    pane_.setConnectionProfile(*profile);
    start(Operation::Read, id, quesail::trText(QStringLiteral("正在读取表结构…")));
}

bool TableDesignController::applySyncedColumnImpacts(const quesail::TableDefinition &synced) {
    bool modified = false;
    for (auto kind : {quesail::TableObjectKind::Index,
                      quesail::TableObjectKind::ForeignKey,
                      quesail::TableObjectKind::Check,
                      quesail::TableObjectKind::Trigger}) {
        if (auto *objModel = pane_.objectModels.value(int(kind), nullptr)) {
            objModel->resetObjects(synced.objects);
            modified = true;
        }
    }
    if (pane_.model) {
        for (int row = 0; row < pane_.model->columns.size() && row < synced.columns.size(); ++row) {
            if (pane_.model->columns[row].generatedExpression != synced.columns[row].generatedExpression) {
                pane_.model->setData(pane_.model->index(row, 8),
                                     synced.columns[row].generatedExpression,
                                     Qt::EditRole);
                modified = true;
            }
        }
    }
    if (auto *trigModel = pane_.objectModels.value(int(quesail::TableObjectKind::Trigger), nullptr)) {
        auto *trigView = pane_.objectViews.value(int(quesail::TableObjectKind::Trigger), nullptr);
        if (pane_.triggerSql && trigView) {
            const int r = trigView->currentIndex().row();
            if (r >= 0 && r < trigModel->objects.size()) {
                pane_.triggerSql->setPlainText(trigModel->objects[r].sql);
            }
        }
    }
    return modified;
}

void TableDesignController::proceedSave(const quesail::ConnectionProfile &profile,
                                        const quesail::TableDefinition &targetDef) {
    const auto before = pane_.originalDefinition();
    pendingRenameFrom_ = (before.exists && before.node.object != targetDef.node.object)
                             ? before.node
                             : quesail::CatalogNode{};
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (!service_.saveTable(profile, before, targetDef, id)) {
        pendingRenameFrom_ = {};
        return;
    }
    pane_.setConnectionProfile(profile);
    start(Operation::Save, id, quesail::trText(QStringLiteral("正在保存表结构…")));
}

void TableDesignController::save() {
    if (service_.busy() || operation_ != Operation::Idle || !pane_.canSave() ||
        pane_.property("closingWorkspace").toBool())
        return;
    pane_.commitEditor();
    if (hasDataDraft_(pane_.profileId, pane_.tableNode())) {
        quesail::ui::MessageDialog::information(pane_.window(), quesail::trText(QStringLiteral("未提交的数据")),
                                 quesail::trText(QStringLiteral("请先提交或放弃此表数据页中的修改，再保存表结构。")));
        return;
    }
    const auto profile = resolveProfile_();
    if (!profile) return;

    const auto before = pane_.originalDefinition();
    const auto draft = pane_.definition();
    const auto colChanges = quesail::detectTableColumnChanges(profile->driver, before, draft);
    auto localReport = quesail::analyzeTableColumnChangeImpacts(profile->driver, before, draft);
    const quesail::SemanticGraph *semGraph = quesail::ui::workspaceSemanticGraphForWindow(pane_.window());
    if (semGraph && !colChanges.isEmpty()) {
        const auto semImpacts = quesail::desktop::collectSemanticColumnImpacts(
            semGraph, *profile, before, colChanges);
        for (int i = 0; i < int(semImpacts.size()); ++i)
            localReport.impacts.push_back(semImpacts.at(i));
    }

    if (colChanges.isEmpty()) {
        proceedSave(*profile, draft);
        return;
    }

    QVector<QPair<QString, QString>> changedPairs;
    changedPairs.reserve(colChanges.size());
    for (const auto &c : colChanges) {
        changedPairs.push_back({c.oldName, c.dropped ? QString{} : c.newName});
    }

    const bool checkExternal = !checkExternalDeps_ || checkExternalDeps_();
    auto target = quesail::scopeDatabase(*profile, before.node);
    target.advanced.initialSql.clear();
    target.advanced.connectTimeout = target.advanced.connectTimeout > 0 ? qMin(target.advanced.connectTimeout, 3) : 3;
    target.advanced.readTimeout = target.advanced.readTimeout > 0 ? qMin(target.advanced.readTimeout, 3) : 3;
    target.readOnly = target.readOnly || quesail::isFileDatabase(target.driver) ||
        quesail::isMySqlFamily(target.driver) || quesail::usesNativePostgres(target.driver);
    const auto token = quesail::cancellation();
    const auto impactId = QUuid::createUuid().toString(QUuid::Id128);
    start(Operation::InspectImpact, impactId, quesail::trText(QStringLiteral("正在检查字段变更依赖影响")));

    connect(&pane_, &QObject::destroyed, this, [token] { token->store(true); });
    const QPointer<TableDesignController> guard(this);
    const auto profileCopy = *profile;
    const auto metadataSnapshot = pane_.triggerSql
                                      ? pane_.triggerSql->compilerMetadataSnapshot()
                                      : quesail::MetadataSnapshotPtr{};

    auto handleOutcome = [guard, profileCopy, before, draft, metadataSnapshot, semGraph](
                             quesail::TableColumnImpactReport report,
                             const QVector<quesail::ColumnChangeImpact> &externalDeps,
                             bool hasCrossImpact) {
        if (!guard) return;
        quesail::desktop::TableDesignCrossObjectInput crossInput;
        crossInput.profile = profileCopy;
        crossInput.before = before;
        crossInput.after = draft;
        crossInput.metadata = metadataSnapshot;
        crossInput.externalDependents = externalDeps;
        crossInput.semanticGraph = semGraph;
        if (report.isEmpty() && !hasCrossImpact) {
            guard->proceedSave(profileCopy, draft);
            return;
        }
        if (report.isEmpty() && hasCrossImpact) {
            quesail::desktop::previewTableDesignCrossObjectImpact(
                guard->pane_.window(), crossInput, false);
            const auto confirm = quesail::ui::MessageDialog::question(
                guard->pane_.window(),
                quesail::trText(QStringLiteral("确认保存表结构")),
                quesail::trText(QStringLiteral("检测到跨对象引用或需要迁移的依赖对象，是否仍继续保存表结构？")),
                QMessageBox::Save | QMessageBox::Cancel,
                QMessageBox::Cancel);
            if (confirm != QMessageBox::Save) {
                emit guard->statusChanged(quesail::trText(QStringLiteral("已取消保存表结构")));
                return;
            }
            guard->proceedSave(profileCopy, draft);
            return;
        }
        const auto choice = promptColumnImpactDialog(
            guard->pane_.window(), report, [&crossInput](QWidget *dlgParent) {
                quesail::desktop::previewTableDesignCrossObjectImpact(dlgParent, crossInput, true);
            });
        if (choice == ImpactChoice::Cancel) {
            emit guard->statusChanged(quesail::trText(QStringLiteral("已取消保存表结构")));
            return;
        }
        if (choice == ImpactChoice::AutoSyncAndSave) {
            const auto synced = quesail::applyTableColumnImpactSync(
                profileCopy.driver, before, draft, true, true);
            guard->applySyncedColumnImpacts(synced);
            guard->proceedSave(profileCopy, synced);
            return;
        }
        guard->proceedSave(profileCopy, draft);
    };

    if (checkExternal) {
        QTimer::singleShot(3000, this, [guard, impactId, token, localReport, handleOutcome]() mutable {
            if (!guard || guard->operation_ != Operation::InspectImpact || guard->requestId_ != impactId)
                return;
            token->store(true);
            guard->operation_ = Operation::Idle;
            guard->requestId_.clear();
            guard->pane_.setDesignInProgress(false);
            emit guard->activityChanged();
            emit guard->statusChanged(quesail::trText(QStringLiteral("外部依赖预检超时，已跳过远程检查")));
            handleOutcome(localReport, {}, false);
        });
    }

    struct InspectResult {
        QVector<quesail::ColumnChangeImpact> externalDeps;
        bool hasCrossImpact = false;
    };
    runDatabaseJob(&pane_, [target, profileCopy, before, draft, metadataSnapshot, semGraph, changedPairs, token, checkExternal] {
        InspectResult res;
        if (checkExternal && !token->load()) {
            try {
                const auto db = quesail::connectDatabase(target);
                res.externalDeps = quesail::queryExternalColumnDependents(*db, target, before.node, changedPairs, token);
            } catch (...) {
            }
        }
        if (!token->load()) {
            quesail::desktop::TableDesignCrossObjectInput crossInput;
            crossInput.profile = profileCopy;
            crossInput.before = before;
            crossInput.after = draft;
            crossInput.metadata = metadataSnapshot;
            crossInput.externalDependents = res.externalDeps;
            crossInput.semanticGraph = semGraph;
            const auto crossPlan = quesail::desktop::buildTableDesignCrossObjectPlan(crossInput);
            res.hasCrossImpact = quesail::desktop::hasTableDesignCrossObjectImpact(crossPlan);
        }
        return res;
    }, [guard, impactId, localReport, handleOutcome](std::optional<InspectResult> result, const QString &) mutable {
        if (!guard || guard->operation_ != Operation::InspectImpact || guard->requestId_ != impactId)
            return;
        guard->operation_ = Operation::Idle;
        guard->requestId_.clear();
        guard->pane_.setDesignInProgress(false);
        emit guard->activityChanged();

        QVector<quesail::ColumnChangeImpact> extDeps;
        bool hasCrossImpact = false;
        if (result) {
            extDeps = result->externalDeps;
            hasCrossImpact = result->hasCrossImpact;
            for (const auto &ext : extDeps) {
                bool duplicate = false;
                for (int i = 0; i < int(localReport.impacts.size()); ++i) {
                    const auto &cur = localReport.impacts.at(i);
                    if (cur.kind == ext.kind &&
                        cur.objectName.compare(ext.objectName, Qt::CaseInsensitive) == 0 &&
                        cur.oldColumn.compare(ext.oldColumn, Qt::CaseInsensitive) == 0) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate)
                    localReport.impacts.push_back(ext);
            }
        }
        handleOutcome(localReport, extDeps, hasCrossImpact);
    });
}

void TableDesignController::start(Operation operation, const QString &id, const QString &message) {
    operation_ = operation;
    requestId_ = id;
    pane_.setDesignInProgress(true, message);
    emit activityChanged();
    emit statusChanged(message);
}

void TableDesignController::complete(const QString &id, const quesail::TableDesignResult &result) {
    if (operation_ == Operation::Idle || requestId_ != id)
        return;
    const bool saved = operation_ == Operation::Save;
    const auto renamedFrom = pendingRenameFrom_;
    pendingRenameFrom_ = {};
    operation_ = Operation::Idle;
    requestId_.clear();
    pane_.setDesignInProgress(false);
    emit activityChanged();
    const auto detail = pane_.applyDesignResult(result, saved);
    if (result.cancelled || !result.error.isEmpty()) {
        emit statusChanged(result.cancelled
                               ? quesail::trText(QStringLiteral("表操作已停止"))
                               : quesail::trText(QStringLiteral("表操作失败")));
        if (!result.cancelled)
            emit errorOccurred(quesail::trText(QStringLiteral("表操作失败")), detail);
    } else {
        emit statusChanged(detail);
    }
    if (saved && (result.partial || (!result.cancelled && result.error.isEmpty()))) {
        if (!renamedFrom.object.isEmpty() && !result.cancelled && result.error.isEmpty() &&
            pane_.tableNode().object != renamedFrom.object)
            emit tableRenamed(pane_.profileId, renamedFrom, pane_.tableNode().object);
        emit structureSaved(pane_.profileId, pane_.tableNode());
    }
    emit operationFinished();
}
