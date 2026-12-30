#include "connection_controller.hpp"
#include "db_monitor_pane.hpp"
#include "main_window.hpp"
#include "quesail/i18n.hpp"
#include "mysql_accounts_pane.hpp"
#include "search_highlights.hpp"
#include "server_accounts_pane.hpp"
#include "server_dashboard_pane.hpp"
#include "query_session_controller.hpp"
#include "query_snippet_controller.hpp"
#include "export_paths.hpp"
#include "navigation_pane.hpp"
#include "data_pane.hpp"
#include "editor.hpp"
#include "metadata_controller.hpp"
#include "query_pane.hpp"
#include "mysql_event_dialog.hpp"
#include "scheduled_jobs_dialog.hpp"
#include "tablespace_pane.hpp"
#include "git_workspace_controller.hpp"
#include "script_repo_dock.hpp"
#include "script_repo_sidebar.hpp"
#include "application_settings_editor_prefs.hpp"
#include "saved_sql_target_store.hpp"
#include "quesail/database_tools.hpp"

#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QHash>
#include <QJsonValue>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include "message_dialog.hpp"
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollBar>
#include <QShortcut>
#include <QSet>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QThreadPool>
#include <algorithm>
#include <cmath>
#include <functional>

namespace {
using quesail::DatabaseKind;
using Icon = quesail::ui::QuickActionIcon;

class ResultChart final : public QWidget {
public:
    explicit ResultChart(quesail::QueryResult result) : values(std::move(result)) { setMinimumSize(520, 310); }
    void setColumns(int category, int metric) { labelColumn = category; valueColumn = metric; update(); }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor("#ffffff"));
        struct Bar { QString label; double value; };
        QVector<Bar> bars;
        double low = 0, high = 0;
        for (const auto& row : values.rows) {
            const auto cell = row.value(valueColumn);
            bool ok = false;
            const auto number = cell.toDouble(&ok);
            if (ok && !cell.isNull() && std::isfinite(number)) {
                const auto label = row.value(labelColumn);
                bars.push_back({label.isNull() ? QString("NULL") : label.toString(), number});
                low = std::min(low, number); high = std::max(high, number);
            }
            if (bars.size() == 24) break;
        }
        painter.setPen(QColor("#344d64"));
        if (bars.isEmpty()) {
            painter.drawText(rect(), Qt::AlignCenter, quesail::trText(QStringLiteral("所选数值列没有可绘制的数据")));
            return;
        }
        const auto left = 158.0, right = double(width() - 78);
        const auto extent = std::max(std::abs(low), std::abs(high));
        const auto scaledLow = extent > 0 ? low / extent : 0.0;
        const auto span = extent > 0 ? high / extent - scaledLow : 1.0;
        const auto position = [&](double value) {
            return left + ((extent > 0 ? value / extent : 0.0) - scaledLow) / span * (right - left);
        };
        const auto zero = position(0);
        const auto step = (height() - 20.0) / bars.size();
        painter.setPen(QPen(QColor("#cbd7e3"), 1));
        painter.drawLine(QLineF(zero, 6, zero, height() - 6));
        for (int i = 0; i < bars.size(); ++i) {
            const auto& bar = bars[i];
            const auto y = 10 + i * step, x = position(bar.value);
            painter.setPen(QColor("#344d64"));
            painter.drawText(QRectF(8, y, 140, step), Qt::AlignRight | Qt::AlignVCenter,
                             fontMetrics().elidedText(bar.label, Qt::ElideRight, 140));
            painter.fillRect(QRectF(std::min(zero, x), y + step * .18, std::max(1.0, std::abs(zero - x)), step * .64),
                             bar.value < 0 ? QColor("#9c5391") : QColor("#167f7a"));
            painter.drawText(QRectF(right + 8, y, 62, step), Qt::AlignRight | Qt::AlignVCenter,
                             QString::number(bar.value, 'g', 6));
        }
    }
private:
    quesail::QueryResult values;
    int labelColumn = 0, valueColumn = 0;
};
}

quesail::CatalogNode MainWindow::quickEntryContext(QString& profileId) const {
    quesail::CatalogNode context;
    if (auto* selected = navigation_->currentItem()) {
        profileId = selected->data(0, Qt::UserRole).toString();
        context = selected->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
        for (auto* item = selected->parent(); item; item = item->parent()) {
            const auto parent = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
            if (context.database.isEmpty()) context.database = parent.database;
            if (context.schema.isEmpty()) context.schema = parent.schema;
        }
    }
    if (profileId.isEmpty()) {
        if (const auto* current = dynamic_cast<WorkspacePane*>(tabs_->currentWidget())) {
            profileId = current->profileId;
            context.database = current->database;
            if (const auto* query = dynamic_cast<const QueryPane*>(current)) context.schema = query->schema;
        }
        if (profileId.isEmpty()) profileId = connection_->currentData().toString();
    }
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == profileId; });
    if (profile != profiles_.cend() && profile->driver != DatabaseKind::SQLite && context.database.isEmpty())
        context.database = profile->database;
    if (profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite) {
        // The connection already identifies the file; the tree may display a friendly database name.
        context.database.clear();
        context.schema.clear();
    }
    return context;
}

MySqlAccountsPane *MainWindow::openMySqlAccounts(const QString &id, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend() || !quesail::supportsMySqlAccountWorkbench(profile->driver))
        return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *pane = qobject_cast<MySqlAccountsPane *>(tabs_->widget(i));
        if (pane && pane->profileId == id) {
            tabs_->setCurrentIndex(i);
            if (readNow)
                pane->refresh();
            return pane;
        }
    }
    auto *pane = new MySqlAccountsPane(*profile, [this, id] {
        return databaseToolProfile(id, quesail::CatalogNode{});
    });
    const auto index = addWorkspaceTab(pane, profile->name + QStringLiteral(" · ") + quesail::trText(QStringLiteral("用户与权限")),
                                       quesail::ui::objectIcon("users"));
    tabs_->setCurrentIndex(index);
    if (readNow)
        pane->refresh();
    return pane;
}

void MainWindow::attachEventEditor(EventEditorPane *pane, const QString &title, WorkspacePane *list,
                                   std::function<void()> refresh) {
    tabs_->setCurrentIndex(addWorkspaceTab(pane, title, quesail::ui::objectIcon("events")));
    QTimer::singleShot(0, pane, [pane = QPointer<EventEditorPane>(pane)] { if (pane) pane->focusInitialField(); });
    setSqlTextAppearance(*pane, preferences_.editorFontFamily,
                         preferences_.editorFontSize, preferences_.editorIndentWidth);
    if (auto *editor = pane->metadataEditor().editor) {
        editor->setQuerySafetyPolicy(preferences_.querySafety);
        editor->setHoverDdlPreviewEnabled(preferences_.hoverDdlPreview);
        editor->setEmacsKeybindingsEnabled(keymapProfile_.preset == quesail::KeymapPreset::Emacs);
        editor->applyPreferences(preferences_);
    }
    metadata_->updateContext(*pane);
    pane->closeRequested = [this, pane] { requestCloseWorkspaceTab(pane); };
    pane->saved = [this, pane, list = QPointer<WorkspacePane>(list), refresh = std::move(refresh)] {
        const bool active = tabs_->currentWidget() == pane;
        requestCloseWorkspaceTab(pane);
        if (active && list)
            tabs_->setCurrentWidget(list);
        status_->setText("事件已保存");
        if (refresh)
            QTimer::singleShot(0, this, refresh);
    };
}

ScheduledJobsPane *MainWindow::openScheduledJobs(const QString &id, const quesail::CatalogNode &scope, bool readNow) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !quesail::supportsScheduledJobs(found->driver))
        return nullptr;
    auto profile = quesail::scopeDatabase(*found, scope);
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *list = dynamic_cast<ScheduledJobsPane *>(tabs_->widget(i));
        if (list && list->profileId == id && list->database == profile.database &&
            list->property("eventSchema").toString() == scope.schema) {
            tabs_->setCurrentIndex(i);
            if (readNow) list->refresh();
            return list;
        }
    }

    auto *list = new ScheduledJobsPane(profile, service_, [this, id, scope] { return databaseToolProfile(id, scope); });
    list->setProperty("eventSchema", scope.schema);
    list->editRequested = [this, id, scope, list](const auto &job) { openScheduledJobEditor(id, scope, job, list); };
    tabs_->setCurrentIndex(addWorkspaceTab(list, quesail::trText(QStringLiteral("%1 · 事件")).arg(quesail::scheduledJobsName(profile.driver)),
                                          quesail::ui::objectIcon("events")));
    if (readNow) list->refresh();
    return list;
}

TablespacePane *MainWindow::openTablespacePane(const QString &id, const quesail::CatalogNode &node,
                                               std::optional<quesail::TablespaceAction> initialAction) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend())
        return nullptr;
    if (initialAction && *initialAction == quesail::TablespaceAction::Create &&
        quesail::oceanBaseTablespaceDdlLimited(*found, node)) {
        quesail::ui::MessageDialog::information(
            this, quesail::trText(QStringLiteral("新建表空间")),
            found->serverVersion.isEmpty()
                ? quesail::trText(QStringLiteral("当前租户使用 OceanBase 社区版，支持浏览表空间目录，创建表空间需要支持此功能的版本。"))
                : quesail::trText(QStringLiteral("当前租户使用 OceanBase 社区版，支持浏览表空间目录，创建表空间需要支持此功能的版本。\n\n服务器版本 %1"))
                      .arg(found->serverVersion));
        return nullptr;
    }

    for (int i = 0; i < tabs_->count(); ++i) {
        auto *existing = dynamic_cast<TablespacePane *>(tabs_->widget(i));
        if (existing && existing->profileId == id) {
            tabs_->setCurrentIndex(i);
            existing->focusNode(node, initialAction);
            return existing;
        }
    }

    const auto resolver = [this, id](const quesail::CatalogNode &targetNode) -> std::optional<quesail::ConnectionProfile> {
        return databaseToolProfile(id, targetNode);
    };
    const auto meta = quesail::tablespaceSurfaceMeta(found->driver);
    const auto onMutated = [this, id, meta](const quesail::CatalogNode &targetNode, quesail::TablespaceAction action) {
        QTimer::singleShot(0, this, [this, id, meta, targetNode, action] {
            if (action == quesail::TablespaceAction::DropWithContents || targetNode.kind == QLatin1String("database"))
                navigation_->queueRefresh(id);
            else {
                quesail::CatalogNode refreshNode = targetNode;
                if (!meta.databaseScoped) {
                    refreshNode.database.clear();
                    refreshNode.schema.clear();
                }
                navigation_->refreshFolder(id, refreshNode, meta.folderKind);
            }
        });
    };
    auto *pane = new TablespacePane(*found, node, initialAction, resolver, onMutated, this);
    tabs_->setCurrentIndex(addWorkspaceTab(pane, QStringLiteral("%1 · %2").arg(meta.paneTitlePrefix, found->name),
                                           quesail::ui::objectIcon(meta.folderKind)));
    return pane;
}

void MainWindow::openScheduledJobEditor(const QString &id, const quesail::CatalogNode &scope,
                                       const quesail::ScheduledJob &job, ScheduledJobsPane *list,
                                       const QJsonObject &state) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !quesail::supportsScheduledJobs(found->driver)) return;
    auto profile = quesail::scopeDatabase(*found, scope);
    auto *pane = new ScheduledJobEditor(profile, job, service_, [this, id, scope] { return databaseToolProfile(id, scope); });
    pane->setProperty("eventSchema", scope.schema);
    if (!state.isEmpty()) pane->restoreDraft(state);
    attachEventEditor(pane, job.key.isEmpty() ? quesail::trText(QStringLiteral("新建事件"))
                                              : quesail::trText(QStringLiteral("事件 · %1")).arg(job.name), list,
        [list = QPointer<ScheduledJobsPane>(list)] { if (list) list->refresh(); });
}

void MainWindow::openMysqlEventEditor(const QString &id, const quesail::CatalogNode &scope,
                                     const quesail::MysqlEventDefinition &definition, QueryPane *list,
                                     const QString &listSql, const QJsonObject &state) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !quesail::supportsMysqlEvents(found->driver)) return;
    auto profile = *found;
    profile.database = scope.database;
    auto target = scope;
    if (!definition.schema.isEmpty()) target.schema = definition.schema;
    auto *pane = new MysqlEventPane(profile, definition, service_, [this, id, target] { return databaseToolProfile(id, target); });
    if (!state.isEmpty()) pane->restoreDraft(state);
    attachEventEditor(pane, definition.draft.name.isEmpty() ? quesail::trText(QStringLiteral("新建事件"))
                                                            : quesail::trText(QStringLiteral("事件 · %1")).arg(definition.draft.name), list,
        [this, list = QPointer<QueryPane>(list), listSql] { if (list) querySessions_->run(*list, listSql); });
}

bool MainWindow::restoreEventWorkspace(const QJsonObject &state) {
    const auto kind = state["kind"].toString();
    quesail::CatalogNode scope;
    scope.kind = "database";
    scope.database = state["database"].toString();
    scope.schema = state["schema"].toString();
    const auto id = state["profileId"].toString();
    if (kind == "mysqlEventEditor")
        openMysqlEventEditor(id, scope, MysqlEventPane::restoredDefinition(state), nullptr, {}, state);
    else if (kind == "mysqlEventList")
        openMysqlEventList(id, scope, false);
    else if (kind == "scheduledJobs")
        openScheduledJobs(id, scope, false);
    else if (kind == "scheduledJobEditor")
        openScheduledJobEditor(id, scope, ScheduledJobEditor::restoredJob(state), nullptr, state);
    else
        return false;
    return true;
}

ServerAccountsPane *MainWindow::openServerAccounts(const QString &id, const QString &requested, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend() || (quesail::accountEngine(profile->driver)==quesail::AccountEngine::None &&
        !quesail::isGenericJdbc(profile->driver)))
        return nullptr;
    if (quesail::supportsMySqlAccountWorkbench(profile->driver)) {
        openMySqlAccounts(id,readNow);
        return nullptr;
    }
    quesail::CatalogNode context;
    if (!quesail::usesOracleSql(profile->driver) && !quesail::isFileDatabase(profile->driver) &&
        !quesail::isRedisFamily(profile->driver))
        context.database=requested;
    const auto database=quesail::scopeDatabase(*profile,context).database;
    for (int i=0;i<tabs_->count();++i) {
        auto *pane=qobject_cast<ServerAccountsPane *>(tabs_->widget(i));
        if (!pane || pane->profileId!=id || pane->database!=database) continue;
        tabs_->setCurrentIndex(i);
        if (readNow) pane->refresh();
        return pane;
    }
    auto *pane=new ServerAccountsPane(*profile,database,[this,id,context] {
        return databaseToolProfile(id,context);
    });
    const auto index=addWorkspaceTab(pane,profile->name+
        (database.isEmpty() ? QString{} : " / "+database)+QStringLiteral(" · ")+quesail::trText(QStringLiteral("用户与权限")), quesail::ui::objectIcon("users"));
    tabs_->setCurrentIndex(index);
    if (readNow) pane->refresh();
    return pane;
}

void MainWindow::browseServerObjects(bool events) {
    QString id;
    const auto context = quickEntryContext(id);
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == id; });
    if (profile == profiles_.cend()) { status_->setText("请先选择数据库连接"); return; }
    if (!events) {
        openServerAccounts(id, context.database);
    } else if (quesail::supportsScheduledJobs(profile->driver)) {
        openScheduledJobs(id, context, true);
    } else {
        openMysqlEventList(id, context, true);
    }
}

void MainWindow::openMysqlEventList(const QString &id, const quesail::CatalogNode &context, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend()) return;
    QString sql;
    switch (profile->driver) {
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
    case DatabaseKind::Dolt:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::OceanBase:
        sql = "SELECT EVENT_SCHEMA, EVENT_NAME, STATUS, EVENT_TYPE, EXECUTE_AT, "
              "INTERVAL_VALUE, INTERVAL_FIELD, LAST_EXECUTED FROM information_schema.EVENTS "
              "WHERE EVENT_SCHEMA = DATABASE() ORDER BY EVENT_NAME";
        if (context.database.isEmpty()) { status_->setText("请先选择要查看事件的数据库"); return; }
        break;
    case DatabaseKind::GBase8a:
        if (context.database.isEmpty()) { status_->setText("请先选择要查看事件的数据库"); return; }
        sql = "SHOW EVENTS";
        break;
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::MogDb:
    case DatabaseKind::Vastbase:
    case DatabaseKind::GBase8c:
        if (context.database.isEmpty()) { status_->setText("请先选择 B 兼容模式数据库"); return; }
        sql = context.schema.isEmpty() ? QString("SHOW EVENTS")
            : "SHOW EVENTS IN " + quesail::quoteIdentifier(context.schema, profile->driver);
        break;
    default: break;
    }
    const QString title = "事件";
    if (sql.isEmpty()) { status_->setText(quesail::trText(QStringLiteral("%1 暂无 %2 列表入口")).arg(quesail::databaseKindName(profile->driver), title)); return; }
    const auto kind = profile->driver;
    const auto attachActions = [this, id, context, kind, sql](QueryPane* list) {
        if (list->findChild<QWidget*>("serverObjectActions")) return;
        list->run->setText("刷新列表");
        quesail::ui::setButtonIcon(list->run, Icon::Refresh, Qt::white);
        auto* actions = new QWidget(list);
        actions->setObjectName("serverObjectActions");
        auto* tools = new QHBoxLayout(actions);
        quesail::ui::compactToolbarRow(tools, 3, 3);
        const auto add = [actions, tools](const QString& title, const QString& name, Icon icon,
                                          std::function<void()> handler) {
            auto* button = new quesail::ui::Button(title, name, icon);
            tools->addWidget(button);
            QObject::connect(button, &QToolButton::clicked, actions, std::move(handler));
        };
        const auto runChange = [this, id, context, sql, guard = QPointer<QueryPane>(list)](const QString& statement) {
            newQuery(statement, id, context.database, quesail::WorkspaceTabKind::Query, context.schema);
            auto* operation = currentPane();
            querySessions_->run(*operation, statement);
            if (!operation->executing) return;
            const auto session = operation->sessionId;
            auto completion = std::make_shared<QMetaObject::Connection>();
            *completion = connect(&service_, &quesail::QueryService::completed, operation,
                [this, session, guard, sql, completion](const quesail::QueryOutcome& result) {
                    if (result.sessionId != session) return;
                    disconnect(*completion);
                    if (guard && result.result.error.isEmpty() && !result.result.cancelled)
                        QTimer::singleShot(0, guard, [this, guard, sql] { if (guard) querySessions_->run(*guard, sql); });
                });
        };
        if (quesail::supportsMysqlEvents(kind)) {
            const auto selectedEvent = [this, list, kind] {
                const auto selection = list->table->currentIndex();
                const auto &rows = list->model->result().rows;
                if (!selection.isValid() || selection.row() >= rows.size()) {
                    status_->setText("请先选中一个事件");
                    return QString{};
                }
                if (kind == DatabaseKind::GBase8a) {
                    const auto &columns = list->model->result().columns;
                    for (qsizetype i = 0; i < columns.size(); ++i)
                        if (columns[i].compare("Name", Qt::CaseInsensitive) == 0 ||
                            columns[i].compare("EVENT_NAME", Qt::CaseInsensitive) == 0)
                            return rows.at(selection.row()).value(i).toString();
                    status_->setText("服务器未返回事件名称");
                    return QString{};
                }
                return rows.at(selection.row()).value(quesail::usesGaussEvents(kind) ? 0 : 1).toString();
            };
            const auto selectedSchema = [list, context, kind] {
                if (!quesail::usesGaussEvents(kind) || !context.schema.isEmpty()) return context.schema;
                const auto row = list->table->currentIndex().row();
                return list->model->result().rows.value(row).value(1).toString();
            };
            const auto qualifiedEvent = [selectedEvent, selectedSchema, context, kind] {
                const auto name = selectedEvent();
                if (kind == DatabaseKind::OceanBase)
                    return name.isEmpty() ? QString{} : quesail::quoteIdentifier(name, kind);
                const auto scope = quesail::usesGaussEvents(kind) ? selectedSchema() : context.database;
                return name.isEmpty() || scope.isEmpty() ? QString{} :
                    quesail::quoteIdentifier(scope, kind) + "." + quesail::quoteIdentifier(name, kind);
            };
            const auto openDesigner = [this, id, context, sql, guard = QPointer<QueryPane>(list)](const QString &name, const QString &schema) {
                auto found = std::find_if(profiles_.begin(), profiles_.end(),
                    [&](const auto &profile) { return profile.id == id; });
                if (found == profiles_.end())
                    return;
                if (found->readOnly && name.isEmpty()) {
                    status_->setText("只读连接无法新建事件");
                    return;
                }
                if (!promptPassword(*found) || !guard)
                    return;
                auto target = *found;
                target.database = context.database;
                const auto request = QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!service_.readMysqlEvent(target, name, request, schema)) {
                    status_->setText("有数据库操作正在运行，请稍后重试");
                    return;
                }
                status_->setText("正在读取事件设置…");
                auto completion = std::make_shared<QMetaObject::Connection>();
                *completion = connect(&service_, &quesail::QueryService::mysqlEventCompleted, guard,
                    [this, id, context, request, completion, guard, sql](const QString &reply, const quesail::MysqlEventResult &result) {
                        if (reply != request)
                            return;
                        disconnect(*completion);
                        if (result.cancelled) {
                            status_->setText("已停止读取事件");
                            return;
                        }
                        if (!result.error.isEmpty()) {
                            showError("无法打开事件", result.error);
                            return;
                        }
                        status_->clear();
                        openMysqlEventEditor(id, context, result.definition, guard, sql);
                    });
            };
            add("新建事件", "newServerEvent", Icon::Add, [openDesigner, context] { openDesigner({}, context.schema); });
            const auto usesFormForDefinition = quesail::usesGaussEvents(kind) || kind == DatabaseKind::OceanBase ||
                kind == DatabaseKind::GBase8a;
            if (!usesFormForDefinition) add("查看定义", "viewServerEventDefinition", Icon::Document, [this, id, context, qualifiedEvent] {
                const auto name = qualifiedEvent();
                if (name.isEmpty())
                    return;
                const auto statement = "SHOW CREATE EVENT " + name;
                newQuery(statement, id, context.database, quesail::WorkspaceTabKind::Definition, context.schema);
                tabs_->setTabText(tabs_->currentIndex(), "事件定义");
                querySessions_->run(*currentPane(), statement);
            });
            if (kind != DatabaseKind::PolarDbXStandard)
                add(usesFormForDefinition ? "查看 / 编辑事件" : "编辑事件", "editServerEvent", Icon::Edit,
                [openDesigner, selectedEvent, selectedSchema] {
                const auto name = selectedEvent();
                if (!name.isEmpty())
                    openDesigner(name, selectedSchema());
            });
            const struct {
                QString title;
                QString command;
                Icon icon;
            } operations[] = {
                {"启用", "ENABLE", Icon::Check},
                {"停用", "DISABLE", Icon::Pause},
                {"删除", "DROP", Icon::Remove},
            };
            for (const auto& operation : operations) {
                if ((kind == DatabaseKind::OceanBase || kind == DatabaseKind::PolarDbXStandard ||
                     quesail::usesGaussEvents(kind)) && operation.command != "DROP")
                    continue;
                add(operation.title, "event" + operation.command, operation.icon, [this, qualifiedEvent, runChange, operation] {
                    const auto name = qualifiedEvent();
                    if (name.isEmpty()) return;
                    const QString question = operation.command == "ENABLE"
                        ? quesail::trText(QStringLiteral("%1事件 %2。启用后将按已有计划运行。")).arg(operation.title, name)
                        : quesail::trText(QStringLiteral("%1事件 %2？")).arg(operation.title, name);
                    if (quesail::ui::MessageDialog::question(this, quesail::trText(QStringLiteral("%1事件")).arg(operation.title),
                            question,
                            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
                    runChange(operation.command == "DROP" ? "DROP EVENT " + name :
                              "ALTER EVENT " + name + " " + operation.command);
                });
            }
        }
        tools->addStretch();
        if (tools->count() > 1)
            static_cast<QVBoxLayout*>(list->layout())->insertWidget(2, actions);
        else actions->hide();
    };
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* query = dynamic_cast<QueryPane*>(tabs_->widget(i));
        if (query && query->kind == quesail::WorkspaceTabKind::Definition && query->profileId == id &&
            query->database == context.database && query->schema == context.schema && query->editor->toPlainText() == sql) {
            tabs_->setCurrentIndex(i);
            query->editor->setReadOnly(true);
            query->setProperty("mysqlEventList", true);
            attachActions(query);
            if (readNow) querySessions_->run(*query, sql);
            return;
        }
    }
    newQuery(sql, id, context.database, quesail::WorkspaceTabKind::Definition, context.schema);
    auto* query = currentPane();
    if (!query) return;
    query->editor->setReadOnly(true);
    query->setProperty("mysqlEventList", true);
    query->setProperty("queryBaseTitle", title);
    attachActions(query);
    tabs_->setTabText(tabs_->currentIndex(), title);
    if (readNow) querySessions_->run(*query, sql);
}

void MainWindow::showQuickBi() {
    quesail::QueryResult result;
    quesail::ui::ExportContext context;
    if (const auto* query = currentPane()) {
        const auto* model = query->activeResultSourceModel();
        if (model) result = model->displayedResult();
        context = query->resultExportContext;
    } else if (const auto* data = dynamic_cast<DataPane*>(tabs_->currentWidget())) {
        result = data->cachedRows();
        context = data->exportContext();
    }
    if (result.rows.isEmpty()) {
        auto* item = navigation_->currentItem();
        if (item && item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind == "table")
            tableTaskDialog(item, quesail::TableAction::BuildBI);
        else status_->setText("请先运行查询、加载数据页或选择一张表");
        return;
    }
    auto* dialog = new quesail::ui::Dialog(this);
    dialog->setObjectName("quickBiDialog");
    dialog->setWindowTitle("BI 图表");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(790, 620);
    auto* layout = new QVBoxLayout(dialog);
    auto* tools = new QHBoxLayout;
    quesail::ui::compactToolbarRow(tools, 0, 0, 0);
    auto* category = new quesail::ui::Select;
    auto* metric = new quesail::ui::Select;
    category->setObjectName("biCategory");
    metric->setObjectName("biMetric");
    category->addItems(result.columns);
    metric->addItems(result.columns);
    for (int col = 0; col < result.columns.size(); ++col) {
        if (std::any_of(result.rows.cbegin(), result.rows.cend(), [col](const auto& row) {
            bool ok = false;
            const auto cell = row.value(col);
            const auto value = cell.toDouble(&ok);
            return ok && !cell.isNull() && std::isfinite(value);
        })) { metric->setCurrentIndex(col); break; }
    }
    tools->addWidget(new QLabel("分类列")); tools->addWidget(category, 1);
    tools->addWidget(new QLabel("数值列")); tools->addWidget(metric, 1);
    auto* save = new quesail::ui::Button("导出 PNG", "exportQuickBi");
    tools->addWidget(save);
    layout->addLayout(tools);
    auto* chart = new ResultChart(std::move(result));
    chart->setObjectName("quickResultChart");
    layout->addWidget(chart, 1);
    auto* info = new QLabel("图表使用当前缓存结果，最多绘制前 24 条有数值的记录。");
    info->setObjectName("muted");
    layout->addWidget(info);
    const auto update = [chart, category, metric] { chart->setColumns(category->currentIndex(), metric->currentIndex()); };
    connect(category, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, update);
    connect(metric, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, update);
    connect(save, &QToolButton::clicked, dialog, [this, dialog, chart, context] {
        const auto path = quesail::ui::chooseExportFile(dialog, "导出 BI 图表", context, "BI图表", "PNG (*.png)");
        if (path.isEmpty()) return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || !chart->grab().save(&file, "PNG") || !file.commit())
            showError("图表导出失败", file.errorString());
    });
    update();
    dialog->show();
}

void MainWindow::openDbMonitorForConnection(const QString &profileId) {
    openDbMonitor();
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *monitor = qobject_cast<DbMonitorPane *>(tabs_->widget(i))) {
            monitor->selectConnection(profileId);
            tabs_->setCurrentIndex(i);
            return;
        }
    }
}

void MainWindow::openServerDashboard(const QString &profileId) {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<ServerDashboardPane *>(tabs_->widget(i));
            existing && existing->profileId == profileId) {
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &entry) { return entry.id == profileId; });
    if (found == profiles_.cend() || !quesail::supportsServerDashboard(found->driver))
        return;
    auto *pane = new ServerDashboardPane(
        *found,
        [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
        this);
    connect(pane, &ServerDashboardPane::openSessionMonitorRequested,
            this, &MainWindow::openDbMonitorForConnection);
    const QString title = quesail::trText(QStringLiteral("%1 · 服务器仪表盘")).arg(found->name);
    const int idx = addWorkspaceTab(pane, title, quesail::ui::databaseIcon(found->driver));
    tabs_->setCurrentIndex(idx);
}
