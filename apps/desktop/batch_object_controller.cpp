#include "quesail/package_design.hpp"
#include "quesail/i18n.hpp"
#include "quesail/catalog.hpp"
#include "main_window.hpp"
#include "components.hpp"
#include "data_pane.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "navigation_pane.hpp"
#include "quesail/database_tools.hpp"
#include "object_dialogs.hpp"
#include "source_pane.hpp"
#include "table_pane.hpp"

#include <QBuffer>
#include <QClipboard>
#include <QFileInfo>
#include <QLabel>
#include <QMenu>
#include <QSaveFile>
#include <QSet>
#include <QTabWidget>
#include <QUuid>
#include <algorithm>

namespace {
using namespace quesail;
struct TemplateChoice { const char* title; std::optional<StatementTemplate> type; };
const TemplateChoice choices[] = {{"CREATE", {}}, {"SELECT", StatementTemplate::Select},
    {"INSERT", StatementTemplate::Insert}, {"UPDATE", StatementTemplate::Update}, {"DELETE", StatementTemplate::Delete}};
struct DdlChoice { const char* title; CatalogDdl ddl; };
const DdlChoice ddlChoices[] = {{"CREATE", CatalogDdl::Create}, {"ALTER", CatalogDdl::Alter}, {"DROP", CatalogDdl::Drop}};

bool isTableChildBatchKind(const QString& kind) {
    return kind == QLatin1String("index") || kind == QLatin1String("foreignKey");
}

QString folderObjectKind(const QString& kind) {
    if (kind == "tables") return "table";
    if (kind == "views") return "view";
    if (kind == "materializedViews") return "materializedView";
    if (kind == "functions") return "function";
    if (kind == "procedures") return "procedure";
    if (kind == "triggers") return "trigger";
    if (kind == "sequences") return "sequence";
    if (kind == "packages") return "package";
    if (kind == "indexes") return "index";
    if (kind == "foreignKeys") return "foreignKey";
    return {};
}

bool matchesSource(const SourcePane& pane, const QString& profileId, const CatalogNode& node) {
    const auto& saved = pane.baseline.node;
    const bool package=isPackageObject(saved.kind) && isPackageObject(node.kind);
    const bool sameKind=saved.kind==node.kind || (package && (node.kind!="packageBody" || saved.kind=="packageBody"));
    return (pane.baseline.exists || package) && pane.profileId==profileId && saved.database==node.database &&
        saved.schema==node.schema && sameKind && saved.object==node.object &&
        (!isRoutineObject(node.kind) || saved.key==node.key);
}

bool matchesPane(QWidget* widget, const QString& id, const CatalogNode& node, bool requireDirty) {
    if (isTableChildBatchKind(node.kind)) {
        if (!requireDirty) return false;
        auto* pane = qobject_cast<TablePane*>(widget);
        if (!pane || !pane->dirty()) return false;
        auto tableNode = node;
        tableNode.kind = QStringLiteral("table");
        tableNode.name = node.object;
        tableNode.key.clear();
        return pane->matchesTable(id, tableNode);
    }
    const auto sources = sourceEditors(widget);
    if (!sources.isEmpty())
        return std::any_of(sources.cbegin(), sources.cend(), [&](auto *pane) {
            return matchesSource(*pane, id, node) && (!requireDirty || pane->dirty());
        });
    if (node.kind!="table" && !isSourceRelation(node.kind)) return false;
    if (auto* pane=qobject_cast<DataPane*>(widget))
        return pane->matchesTable(id,node) && (!requireDirty || pane->dirty());
    if (auto* pane=qobject_cast<TablePane*>(widget))
        return pane->matchesTable(id,node) && (!requireDirty || pane->dirty());
    return false;
}
}

void MainWindow::populateBatchObjectMenu(QMenu* menu, const QString& id, const QVector<quesail::CatalogNode>& nodes) {
    const auto profile=std::find_if(profiles_.cbegin(),profiles_.cend(),[&](const auto& entry) { return entry.id==id; });
    if (profile==profiles_.cend() || nodes.size()<2) return;
    const auto& kind = nodes.front().kind;
    const auto driver = profile->driver;
    const bool sameKind = std::all_of(nodes.cbegin(), nodes.cend(), [&](const auto& entry) {
        return entry.kind == kind &&
               entry.database == nodes.front().database &&
               entry.schema == nodes.front().schema &&
               (!isTableChildBatchKind(kind) || entry.object == nodes.front().object);
    });
    auto* heading = menu->addAction(quesail::trText(QString("已选择 %1 个对象")).arg(nodes.size()));
    heading->setEnabled(false);
    menu->addSeparator();
    if (sameKind) {
        auto* generate = quesail::ui::addIconMenu(*menu, quesail::ui::QuickActionIcon::Query, "批量生成 SQL");
        generate->setObjectName("contextGenerateBatchSql");
        auto* exportMenu = quesail::ui::addIconMenu(*menu, quesail::ui::QuickActionIcon::Export, "批量导出 SQL");
        exportMenu->setObjectName("contextExportBatchSql");
        if (isTableChildBatchKind(kind)) {
            for (const auto& choice : ddlChoices) {
                if (!quesail::supportsObjectBatchDdl(driver, kind, choice.ddl))
                    continue;
                const auto ddl = choice.ddl;
                const auto icon = ddl == CatalogDdl::Create ? quesail::ui::QuickActionIcon::NewQuery
                    : ddl == CatalogDdl::Alter ? quesail::ui::QuickActionIcon::Edit
                    : quesail::ui::QuickActionIcon::Remove;
                quesail::ui::addIconAction(*generate, icon, choice.title, this,
                                           [this, id, nodes, ddl] { submitBatchObjectDdl(id, nodes, ddl, false); });
                quesail::ui::addIconAction(*exportMenu, quesail::ui::QuickActionIcon::Export, choice.title, this,
                                           [this, id, nodes, ddl] { submitBatchObjectDdl(id, nodes, ddl, true); });
            }
        } else {
            for (const auto& choice : choices) {
                if (!quesail::supportsObjectBatchSql(driver, kind, choice.type))
                    continue;
                const auto type = choice.type;
                quesail::ui::addIconAction(*generate, quesail::ui::QuickActionIcon::Query, choice.title, this,
                                           [this, id, nodes, type] { submitBatchObjectSql(id, nodes, type, false); });
                quesail::ui::addIconAction(*exportMenu, quesail::ui::QuickActionIcon::Export, choice.title, this,
                                           [this, id, nodes, type] { submitBatchObjectSql(id, nodes, type, true); });
            }
        }
        generate->setEnabled(!service_.busy() && !generate->isEmpty());
        exportMenu->setEnabled(!service_.busy() && !exportMenu->isEmpty());
    }
    QVector<quesail::CatalogNode> compilable;
    QVector<quesail::CatalogNode> invalidCompilable;
    for (const auto& entry : nodes) {
        if (quesail::supportsObjectCompile(driver, entry.kind) &&
            !quesail::isSystemCatalogNode(driver, entry)) {
            compilable.push_back(entry);
            if (quesail::catalogObjectHealth(entry) != quesail::CatalogObjectHealth::Normal)
                invalidCompilable.push_back(entry);
        }
    }
    if (!compilable.isEmpty()) {
        const bool writable = !profile->readOnly && !profile->http.enabled && !service_.busy();
        menu->addSeparator();
        auto* compileSel = quesail::ui::addIconAction(
            *menu, quesail::ui::QuickActionIcon::Run, "批量编译选中对象", this,
            [this, id, compilable] { compileSelectedObjects(id, compilable); });
        compileSel->setObjectName("contextBatchCompileSelected");
        compileSel->setEnabled(writable);
        if (!invalidCompilable.isEmpty() && invalidCompilable.size() < compilable.size()) {
            auto* compileInv = quesail::ui::addIconAction(
                *menu, quesail::ui::QuickActionIcon::Run, "仅编译选中无效对象", this,
                [this, id, invalidCompilable] { compileSelectedObjects(id, invalidCompilable); });
            compileInv->setObjectName("contextBatchCompileSelectedInvalid");
            compileInv->setEnabled(writable);
        }
    }
    if (sameKind && quesail::supportsObjectBatchDrop(driver, kind)) {
        const bool writable=!profile->readOnly && !profile->http.enabled && !service_.busy();
        menu->addSeparator();
        auto* drop=quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Remove, "批量删除",this,[this,id,nodes] { deleteSelectedObjects(id,nodes,false); });
        drop->setObjectName("contextBatchDrop");
        drop->setEnabled(writable);
        if (quesail::supportsObjectCascade(driver,kind)) {
            auto* cascade=quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Remove, "批量级联删除",this,[this,id,nodes] { deleteSelectedObjects(id,nodes,true); });
            cascade->setObjectName("contextBatchCascadeDrop");
            cascade->setEnabled(writable);
        }
    }
    menu->addSeparator();
    quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Copy, "复制名称",this,[nodes] {
        QStringList names;
        for (const auto& node : nodes) names << node.name;
        QApplication::clipboard()->setText(names.join('\n'));
    });
}

void MainWindow::appendCatalogDdlActions(QMenu& generate, const QString& id,
                                         const quesail::CatalogNode& actionNode, quesail::DatabaseKind driver) {
    const bool create = quesail::supportsCatalogDdl(driver, actionNode, quesail::CatalogDdl::Create);
    const bool alter = quesail::supportsCatalogDdl(driver, actionNode, quesail::CatalogDdl::Alter);
    const bool drop = quesail::supportsCatalogDdl(driver, actionNode, quesail::CatalogDdl::Drop);
    if (!generate.isEmpty() && (create || alter || drop)) generate.addSeparator();
    if (create)
        quesail::ui::addIconAction(generate, quesail::ui::QuickActionIcon::NewQuery, "CREATE", this,
            [this, id, actionNode] { submitCatalogDdl(id, actionNode, quesail::CatalogDdl::Create); })
            ->setObjectName("contextGenerateCreateSql");
    if (alter)
        quesail::ui::addIconAction(generate, quesail::ui::QuickActionIcon::Edit, "ALTER", this,
            [this, id, actionNode] { submitCatalogDdl(id, actionNode, quesail::CatalogDdl::Alter); })
            ->setObjectName("contextGenerateAlterSql");
    if (drop)
        quesail::ui::addIconAction(generate, quesail::ui::QuickActionIcon::Remove, "DROP", this,
            [this, id, actionNode] { submitCatalogDdl(id, actionNode, quesail::CatalogDdl::Drop); })
            ->setObjectName("contextGenerateDropSql");
}

void MainWindow::appendFolderBatchSqlMenu(QMenu& menu, const QString& id, const quesail::CatalogNode& folder) {
    const auto childKind = folderObjectKind(folder.kind);
    if (childKind.isEmpty()) return;
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& entry) { return entry.id == id; });
    if (profile == profiles_.cend()) return;
    const auto driver = profile->driver;
    const bool idle = !service_.busy();
    auto* generate = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Query, "批量生成 SQL");
    generate->setObjectName("contextFolderGenerateBatchSql");
    auto* exportMenu = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Export, "批量导出 SQL");
    exportMenu->setObjectName("contextFolderExportBatchSql");
    if (isTableChildBatchKind(childKind)) {
        for (const auto& choice : ddlChoices) {
            if (!quesail::supportsObjectBatchDdl(driver, childKind, choice.ddl)) continue;
            const auto ddl = choice.ddl;
            const auto icon = ddl == CatalogDdl::Create ? quesail::ui::QuickActionIcon::NewQuery
                : ddl == CatalogDdl::Alter ? quesail::ui::QuickActionIcon::Edit
                : quesail::ui::QuickActionIcon::Remove;
            quesail::ui::addIconAction(*generate, icon, choice.title, this,
                [this, id, folder, childKind, ddl] { submitFolderBatchDdl(id, folder, childKind, ddl, false); });
            quesail::ui::addIconAction(*exportMenu, quesail::ui::QuickActionIcon::Export, choice.title, this,
                [this, id, folder, childKind, ddl] { submitFolderBatchDdl(id, folder, childKind, ddl, true); });
        }
    } else {
        for (const auto& choice : choices) {
            if (!quesail::supportsObjectBatchSql(driver, childKind, choice.type)) continue;
            const auto type = choice.type;
            quesail::ui::addIconAction(*generate, quesail::ui::QuickActionIcon::Query, choice.title, this,
                [this, id, folder, childKind, type] { submitFolderBatchSql(id, folder, childKind, type, false); });
            quesail::ui::addIconAction(*exportMenu, quesail::ui::QuickActionIcon::Export, choice.title, this,
                [this, id, folder, childKind, type] { submitFolderBatchSql(id, folder, childKind, type, true); });
        }
    }
    if (generate->isEmpty()) {
        menu.removeAction(generate->menuAction());
        menu.removeAction(exportMenu->menuAction());
        return;
    }
    generate->setEnabled(idle);
    exportMenu->setEnabled(idle);
    menu.addSeparator();
}

void MainWindow::submitBatchObjectSql(const QString& id, const QVector<quesail::CatalogNode>& nodes,
                                      std::optional<quesail::StatementTemplate> statement, bool saveFile) {
    if (nodes.isEmpty() || service_.busy() || workspaceCloseFlow_) return;
    if (nodes.size()>128) { showError("选中对象过多","单批最多处理 128 个对象"); return; }
    const auto& context=nodes.front();
    const auto profile=databaseToolProfile(id,context);
    if (!profile || !quesail::supportsObjectBatchSql(profile->driver,context.kind,statement)) return;
    QString path;
    const auto title=saveFile ? QString("批量导出 SQL") : QString("批量生成 SQL");
    if (saveFile) {
        path=quesail::ui::chooseExportFile(this,title,quesail::ui::exportContext(*profile,context.database,context.schema),
                                           title,"SQL (*.sql)");
        if (path.isEmpty()) return;
    }
    QString rejection;
    const auto job=tasks_->submit({title,quesail::trText(QString("%1 · %2 个对象")).arg(profile->name).arg(nodes.size()),{},path},
        [profile=*profile,nodes,statement,path](const quesail::TaskContext& task) {
            quesail::TaskResult result;
            if (!path.isEmpty()) {
                QSaveFile file(path);
                if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error(file.errorString().toStdString());
                quesail::writeCatalogBatchSql(profile,nodes,statement,file,task);
                if (task.cancel->load()) { result.cancelled=true; return result; }
                if (!file.commit()) throw std::runtime_error(file.errorString().toStdString());
                result.artifacts << QFileInfo(path).absoluteFilePath();
            } else {
                QBuffer temporary;
                temporary.open(QIODevice::WriteOnly);
                quesail::writeCatalogBatchSql(profile,nodes,statement,temporary,task,4*1024*1024);
                if (task.cancel->load()) { result.cancelled=true; return result; }
                result.payload=temporary.data();
            }
            result.detail=quesail::trText(QString("已处理 %1 个对象")).arg(nodes.size());
            return result;
        },&rejection);
    if (job.isEmpty()) { showError("无法启动批量 SQL 任务",rejection); return; }
    status_->setText(quesail::trText(QStringLiteral("已提交%1任务")).arg(title));
    if (!saveFile) {
        auto* scope=new QObject(this);
        connect(tasks_,&quesail::BackgroundTasks::finished,scope,
            [this,scope,job,id,context](const QString& done,const quesail::TaskResult& result) {
                if (done!=job) return;
                scope->deleteLater();
                if (result.cancelled) status_->setText("已取消生成 SQL");
                else if (!result.error.isEmpty()) showError("批量生成 SQL 失败",result.error);
                else {
                    newQuery(QString::fromUtf8(result.payload.toByteArray()),id,context.database,
                             quesail::WorkspaceTabKind::Query,context.schema);
                    status_->setText("已生成 SQL 草稿");
                }
            });
    }
}

void MainWindow::submitFolderBatchSql(const QString& id, const quesail::CatalogNode& folder, const QString& childKind,
                                      std::optional<quesail::StatementTemplate> statement, bool saveFile) {
    if (service_.busy() || workspaceCloseFlow_) return;
    const auto profile = databaseToolProfile(id, folder);
    if (!profile || !quesail::supportsObjectBatchSql(profile->driver, childKind, statement)) return;
    QString path;
    const auto title = saveFile ? QString("批量导出 SQL") : QString("批量生成 SQL");
    if (saveFile) {
        path = quesail::ui::chooseExportFile(this, title, quesail::ui::exportContext(*profile, folder.database, folder.schema),
                                             title, "SQL (*.sql)");
        if (path.isEmpty()) return;
    }
    QString rejection;
    const auto job = tasks_->submit({title, profile->name + " · " + folder.name, {}, path},
        [profile = *profile, folder, childKind, statement, path](const quesail::TaskContext& task) {
            if (task.cancel->load()) { quesail::TaskResult r; r.cancelled = true; return r; }
            auto db = quesail::connectDatabase(profile);
            const auto catalog = quesail::loadCatalog(*db, profile, folder, task.cancel);
            if (catalog.cancelled || task.cancel->load()) { quesail::TaskResult r; r.cancelled = true; return r; }
            if (!catalog.error.isEmpty()) throw std::runtime_error(catalog.error.toStdString());
            QVector<quesail::CatalogNode> targets;
            for (const auto& entry : catalog.nodes)
                if (entry.kind == childKind && !entry.object.isEmpty()) targets << entry;
            if (targets.isEmpty()) throw std::runtime_error("当前目录下没有可生成 SQL 的对象");
            if (targets.size() > 128) throw std::runtime_error("目录下对象过多，单批最多处理 128 个对象");
            quesail::TaskResult result;
            if (!path.isEmpty()) {
                QSaveFile file(path);
                if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error(file.errorString().toStdString());
                quesail::writeCatalogBatchSql(profile, targets, statement, file, task);
                if (task.cancel->load()) { result.cancelled = true; return result; }
                if (!file.commit()) throw std::runtime_error(file.errorString().toStdString());
                result.artifacts << QFileInfo(path).absoluteFilePath();
            } else {
                QBuffer temporary;
                temporary.open(QIODevice::WriteOnly);
                quesail::writeCatalogBatchSql(profile, targets, statement, temporary, task, 4 * 1024 * 1024);
                if (task.cancel->load()) { result.cancelled = true; return result; }
                result.payload = temporary.data();
            }
            result.detail = quesail::trText(QString("已处理 %1 个对象")).arg(targets.size());
            return result;
        }, &rejection);
    if (job.isEmpty()) { showError("无法启动批量 SQL 任务", rejection); return; }
    status_->setText(quesail::trText(QStringLiteral("已提交%1任务")).arg(title));
    if (!saveFile) {
        auto* scope = new QObject(this);
        connect(tasks_, &quesail::BackgroundTasks::finished, scope,
            [this, scope, job, id, folder](const QString& done, const quesail::TaskResult& result) {
                if (done != job) return;
                scope->deleteLater();
                if (result.cancelled) status_->setText("已取消生成 SQL");
                else if (!result.error.isEmpty()) showError("批量生成 SQL 失败", result.error);
                else {
                    newQuery(QString::fromUtf8(result.payload.toByteArray()), id, folder.database,
                             quesail::WorkspaceTabKind::Query, folder.schema);
                    status_->setText("已生成 SQL 草稿");
                }
            });
    }
}

void MainWindow::submitBatchObjectDdl(const QString& id, const QVector<quesail::CatalogNode>& nodes,
                                      quesail::CatalogDdl ddl, bool saveFile) {
    if (nodes.isEmpty() || service_.busy() || workspaceCloseFlow_) return;
    if (nodes.size() > 128) { showError("选中对象过多", "单批最多处理 128 个对象"); return; }
    const auto& context = nodes.front();
    auto profile = databaseToolProfile(id, context);
    if (!profile || !quesail::supportsObjectBatchDdl(profile->driver, context.kind, ddl)) return;
    if (profile->driver != quesail::DatabaseKind::Dameng)
        profile->readOnly = true;
    profile->advanced.initialSql.clear();
    QString path;
    const auto title = saveFile ? QString("批量导出 SQL") : QString("批量生成 SQL");
    if (saveFile) {
        path = quesail::ui::chooseExportFile(this, title, quesail::ui::exportContext(*profile, context.database, context.schema),
                                             title, "SQL (*.sql)");
        if (path.isEmpty()) return;
    }
    QString rejection;
    const auto job = tasks_->submit({title, quesail::trText(QString("%1 · %2 个对象")).arg(profile->name).arg(nodes.size()), {}, path},
        [profile = *profile, nodes, ddl, path](const quesail::TaskContext& task) {
            quesail::TaskResult result;
            if (!path.isEmpty()) {
                QSaveFile file(path);
                if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error(file.errorString().toStdString());
                quesail::writeCatalogBatchDdl(profile, nodes, ddl, file, task);
                if (task.cancel->load()) { result.cancelled = true; return result; }
                if (!file.commit()) throw std::runtime_error(file.errorString().toStdString());
                result.artifacts << QFileInfo(path).absoluteFilePath();
            } else {
                QBuffer temporary;
                temporary.open(QIODevice::WriteOnly);
                quesail::writeCatalogBatchDdl(profile, nodes, ddl, temporary, task, 4 * 1024 * 1024);
                if (task.cancel->load()) { result.cancelled = true; return result; }
                result.payload = temporary.data();
            }
            result.detail = quesail::trText(QString("已处理 %1 个对象")).arg(nodes.size());
            return result;
        }, &rejection);
    if (job.isEmpty()) { showError("无法启动批量 SQL 任务", rejection); return; }
    status_->setText(quesail::trText(QStringLiteral("已提交%1任务")).arg(title));
    if (!saveFile) {
        auto* scope = new QObject(this);
        connect(tasks_, &quesail::BackgroundTasks::finished, scope,
            [this, scope, job, id, context](const QString& done, const quesail::TaskResult& result) {
                if (done != job) return;
                scope->deleteLater();
                if (result.cancelled) status_->setText("已取消生成 SQL");
                else if (!result.error.isEmpty()) showError("批量生成 SQL 失败", result.error);
                else {
                    newQuery(QString::fromUtf8(result.payload.toByteArray()), id, context.database,
                             quesail::WorkspaceTabKind::Query, context.schema);
                    status_->setText("已生成 SQL 草稿");
                }
            });
    }
}

void MainWindow::submitFolderBatchDdl(const QString& id, const quesail::CatalogNode& folder, const QString& childKind,
                                      quesail::CatalogDdl ddl, bool saveFile) {
    if (service_.busy() || workspaceCloseFlow_) return;
    auto profile = databaseToolProfile(id, folder);
    if (!profile || !quesail::supportsObjectBatchDdl(profile->driver, childKind, ddl)) return;
    if (profile->driver != quesail::DatabaseKind::Dameng)
        profile->readOnly = true;
    profile->advanced.initialSql.clear();
    QString path;
    const auto title = saveFile ? QString("批量导出 SQL") : QString("批量生成 SQL");
    if (saveFile) {
        path = quesail::ui::chooseExportFile(this, title, quesail::ui::exportContext(*profile, folder.database, folder.schema),
                                             title, "SQL (*.sql)");
        if (path.isEmpty()) return;
    }
    QString rejection;
    const auto job = tasks_->submit({title, profile->name + " · " + folder.name, {}, path},
        [profile = *profile, folder, childKind, ddl, path](const quesail::TaskContext& task) {
            if (task.cancel->load()) { quesail::TaskResult r; r.cancelled = true; return r; }
            auto db = quesail::connectDatabase(profile);
            const auto catalog = quesail::loadCatalog(*db, profile, folder, task.cancel);
            if (catalog.cancelled || task.cancel->load()) { quesail::TaskResult r; r.cancelled = true; return r; }
            if (!catalog.error.isEmpty()) throw std::runtime_error(catalog.error.toStdString());
            QVector<quesail::CatalogNode> targets;
            for (const auto& entry : catalog.nodes)
                if (entry.kind == childKind && !entry.object.isEmpty() && !entry.name.isEmpty()) targets << entry;
            if (targets.isEmpty()) throw std::runtime_error("当前目录下没有可生成 SQL 的对象");
            if (targets.size() > 128) throw std::runtime_error("目录下对象过多，单批最多处理 128 个对象");
            quesail::TaskResult result;
            if (!path.isEmpty()) {
                QSaveFile file(path);
                if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error(file.errorString().toStdString());
                quesail::writeCatalogBatchDdl(profile, targets, ddl, file, task);
                if (task.cancel->load()) { result.cancelled = true; return result; }
                if (!file.commit()) throw std::runtime_error(file.errorString().toStdString());
                result.artifacts << QFileInfo(path).absoluteFilePath();
            } else {
                QBuffer temporary;
                temporary.open(QIODevice::WriteOnly);
                quesail::writeCatalogBatchDdl(profile, targets, ddl, temporary, task, 4 * 1024 * 1024);
                if (task.cancel->load()) { result.cancelled = true; return result; }
                result.payload = temporary.data();
            }
            result.detail = quesail::trText(QString("已处理 %1 个对象")).arg(targets.size());
            return result;
        }, &rejection);
    if (job.isEmpty()) { showError("无法启动批量 SQL 任务", rejection); return; }
    status_->setText(quesail::trText(QStringLiteral("已提交%1任务")).arg(title));
    if (!saveFile) {
        auto* scope = new QObject(this);
        connect(tasks_, &quesail::BackgroundTasks::finished, scope,
            [this, scope, job, id, folder](const QString& done, const quesail::TaskResult& result) {
                if (done != job) return;
                scope->deleteLater();
                if (result.cancelled) status_->setText("已取消生成 SQL");
                else if (!result.error.isEmpty()) showError("批量生成 SQL 失败", result.error);
                else {
                    newQuery(QString::fromUtf8(result.payload.toByteArray()), id, folder.database,
                             quesail::WorkspaceTabKind::Query, folder.schema);
                    status_->setText("已生成 SQL 草稿");
                }
            });
    }
}

void MainWindow::compileSelectedObjects(const QString& id, const QVector<quesail::CatalogNode>& nodes,
                                          const std::function<void()>& onDone) {
    if (nodes.isEmpty() || service_.busy() || workspaceCloseFlow_)
        return;
    if (nodes.size() > 1024) {
        showError("选中对象过多", "单批最多处理 1024 个对象");
        return;
    }
    const auto& context = nodes.front();
    const auto profile = databaseToolProfile(id, context);
    if (!profile)
        return;
    const QString title = QStringLiteral("批量编译对象");
    QString rejection;
    const auto job = tasks_->submit(
        {title, quesail::trText(QString("%1 · %2 个对象")).arg(profile->name).arg(nodes.size()), {}, {}},
        [profile = *profile, nodes](const quesail::TaskContext& task) {
            const auto compiled = quesail::compileCatalogObjects(profile, nodes, task.cancel);
            quesail::TaskResult result;
            result.cancelled = compiled.cancelled;
            result.payload = QVariant::fromValue(QStringList{
                QString::number(compiled.attempted),
                QString::number(compiled.succeeded),
                QString::number(compiled.failed),
                [&compiled] {
                    QStringList errs;
                    for (const auto& item : compiled.items) {
                        if (!item.attempted || item.succeeded)
                            continue;
                        const QString msg = !item.error.isEmpty() ? item.error : item.diagnostics;
                        errs << QStringLiteral("%1: %2").arg(item.node.name, msg);
                        if (errs.size() >= 12)
                            break;
                    }
                    return errs.join(QLatin1Char('\n'));
                }()
            });
            result.detail = quesail::trText(QString("已编译 %1 个对象，成功 %2 个，失败 %3 个"))
                                .arg(compiled.attempted).arg(compiled.succeeded).arg(compiled.failed);
            return result;
        },
        &rejection);
    if (job.isEmpty()) {
        showError("无法启动批量编译任务", rejection);
        return;
    }
    status_->setText(QStringLiteral("正在批量编译所选对象"));
    auto* scope = new QObject(this);
    connect(tasks_, &quesail::BackgroundTasks::finished, scope,
            [this, scope, job, id, nodes, onDone](const QString& done, const quesail::TaskResult& result) {
                if (done != job)
                    return;
                scope->deleteLater();
                if (navigation_) {
                    QSet<QString> refreshed;
                    for (const auto& node : nodes) {
                        const QString fk = quesail::isPackageObject(node.kind) ? QStringLiteral("packages")
                            : node.kind == QLatin1String("materializedView")   ? QStringLiteral("materializedViews")
                                                                               : node.kind + QLatin1Char('s');
                        const QString key = node.database + QLatin1Char('\n') + node.schema + QLatin1Char('\n') + fk;
                        if (!refreshed.contains(key)) {
                            refreshed.insert(key);
                            navigation_->refreshFolder(id, node, fk);
                        }
                    }
                }
                if (onDone)
                    onDone();
                if (!result.error.isEmpty()) {
                    status_->setText(QStringLiteral("批量编译失败"));
                    showError(QStringLiteral("批量编译失败"), result.error);
                    return;
                }
                const QStringList parts = result.payload.toStringList();
                const int attempted = parts.value(0).toInt();
                const int succeeded = parts.value(1).toInt();
                const int failed = parts.value(2).toInt();
                const QString errSummary = parts.value(3);
                if (result.cancelled) {
                    status_->setText(quesail::trText(QStringLiteral("批量编译已停止：成功 %1 个，失败 %2 个"))
                                         .arg(succeeded).arg(failed));
                    return;
                }
                status_->setText(quesail::trText(QStringLiteral("批量编译完成：成功 %1 个，失败 %2 个"))
                                     .arg(succeeded).arg(failed));
                if (failed == 0) {
                    quesail::ui::MessageDialog::information(
                        this, QStringLiteral("批量编译完成"),
                        quesail::trText(QStringLiteral("已编译 %1 个对象，全部成功。")).arg(succeeded));
                } else {
                    quesail::ui::MessageDialog::warning(
                        this, QStringLiteral("批量编译完成（部分失败）"),
                        quesail::trText(QStringLiteral("共尝试 %1 个，成功 %2 个，失败 %3 个：\n%4"))
                            .arg(attempted).arg(succeeded).arg(failed).arg(errSummary));
                }
            });
}

void MainWindow::submitCatalogDdl(const QString& id, const quesail::CatalogNode& node,
                                  quesail::CatalogDdl action) {
    if (service_.busy() || workspaceCloseFlow_) return;
    auto profile=databaseToolProfile(id,node);
    if (!profile || !quesail::supportsCatalogDdl(profile->driver,node,action)) return;
    // Dameng's DBMS_METADATA.GET_DDL writes to an internal temporary table and
    // fails with -6506 if a session is forced into read-only mode.
    if (profile->driver != quesail::DatabaseKind::Dameng)
        profile->readOnly = true;
    profile->advanced.initialSql.clear();
    const auto title = action == quesail::CatalogDdl::Create ? QString("生成 CREATE 语句")
                     : action == quesail::CatalogDdl::Alter  ? QString("生成 ALTER 语句")
                                                             : QString("生成 DROP 语句");
    QString rejection;
    const auto job=tasks_->submit({title,node.name,{},{}},
        [profile=*profile,node,action](const quesail::TaskContext& task) {
            auto db=quesail::connectDatabase(profile);
            quesail::TaskResult result;
            result.payload=quesail::readCatalogDdl(*db,profile,node,action,task.cancel);
            return result;
        },&rejection);
    if (job.isEmpty()) { showError("无法启动 SQL 生成任务",rejection); return; }
    auto* scope=new QObject(this);
    connect(tasks_,&quesail::BackgroundTasks::finished,scope,
        [this,scope,job,id,node](const QString& done,const quesail::TaskResult& result) {
            if (done!=job) return;
            scope->deleteLater();
            if (result.cancelled) status_->setText("已取消生成 SQL");
            else if (!result.error.isEmpty()) showError("生成 SQL 失败",result.error);
            else if (!workspaceCloseFlow_) {
                newQuery(result.payload.toString(),id,node.database,quesail::WorkspaceTabKind::Query,node.schema);
                status_->setText("已生成 SQL 草稿，尚未执行");
            }
        });
}

void MainWindow::deleteSelectedObjects(const QString& id, const QVector<quesail::CatalogNode>& nodes, bool cascade) {
    if (nodes.size()<2 || service_.busy() || workspaceCloseFlow_) return;
    const auto saved=std::find_if(profiles_.cbegin(),profiles_.cend(),[&](const auto& profile) { return profile.id==id; });
    if (saved==profiles_.cend()) return;
    const auto haveDrafts=[&] {
        for (int i=0;i<tabs_->count();++i)
            for (const auto& node : nodes)
                if (matchesPane(tabs_->widget(i),id,node,true)) return true;
        return false;
    };
    if (haveDrafts()) {showError("还有未保存的草稿","请先处理所选对象的编辑草稿。");return;}
    try {
        const auto preview=quesail::scopeDatabase(*saved,nodes.front());
        const auto sql=quesail::catalogBatchDropSql(preview,nodes,cascade);
        if (!quesail::ui::confirmObjectBatchDrop(this,preview.driver,int(nodes.size()),cascade,sql)) return;
        const auto target=databaseToolProfile(id,nodes.front());
        if (!target || target->driver!=preview.driver || workspaceCloseFlow_ || haveDrafts()) return;
        const auto request=QUuid::createUuid().toString(QUuid::Id128);
        if (!service_.dropObjects(*target,nodes,cascade,request)) return;
        auto* scope=new QObject(this);
        connect(&service_,&quesail::QueryService::objectBatchDropCompleted,scope,
            [this,scope,id,request,total=nodes.size()](const QString& done,const quesail::CatalogBatchDropResult& result) {
                if (done!=request) return;
                scope->deleteLater();
                for (int i=tabs_->count()-1;i>=0;--i) {
                    auto* pane=tabs_->widget(i);
                    const auto removed = std::find_if(result.removed.cbegin(), result.removed.cend(),
                        [&](const auto &node) { return matchesPane(pane, id, node, false) && !matchesPane(pane, id, node, true); });
                    if (removed == result.removed.cend())
                        continue;
                    if (auto *split = dynamic_cast<PackageSplitPane *>(pane); split && removed->kind == "packageBody") {
                        split->clearDeletedBody();
                    } else {
                        tabs_->removeTab(i);
                        pane->deleteLater();
                    }
                }
                navigation_->removeTableSettings(id,result.removed);
                if (!result.removed.isEmpty() && isTableChildBatchKind(result.removed.front().kind))
                    navigation_->refreshFolder(id, result.removed.front(),
                        result.removed.front().kind == QLatin1String("index") ? QStringLiteral("indexes") : QStringLiteral("foreignKeys"));
                navigation_->queueRefresh(id);
                if (tabs_->count()==0) newQuery();
                refreshWorkspaceActivity();
                const auto summary=quesail::trText(QString("已删除 %1 / %2 个对象")).arg(result.removed.size()).arg(total);
                status_->setText(summary);
                if (!result.error.isEmpty())
                    showError("批量删除失败",
                              result.rolledBack ? quesail::trText(QStringLiteral("%1 · 已回滚\n%2")).arg(summary, result.error)
                                                : (summary + "\n" + result.error));
                else if (result.cancelled) status_->setText(quesail::trText(QStringLiteral("%1 · 已停止，正在刷新确认")).arg(summary));
                emit queryFinished();
            });
        refreshWorkspaceActivity();
        status_->setText("正在批量删除对象…");
    } catch (const std::exception& error) {
        showError("无法批量删除",QString::fromUtf8(error.what()));
    }
}
