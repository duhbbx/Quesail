#include "catalog_surface_spec.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "components.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "connection_controller.hpp"
#include "extended_panes_launcher.hpp"
#include "main_window.hpp"
#include "kv_browser_pane.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/search_index.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "query_session_controller.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "query_pane.hpp"
#include "query_pane_dialect_bar.hpp"
#include "query_surface_spec.hpp"
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QUuid>
#include <algorithm>

namespace {
QString schemaKey(const QString &id, const QString &db) {
  return id + QChar(0x1f) + db;
}
QString selectedValue(QComboBox *combo) {
  const auto value = combo->currentData();
  return combo->currentIndex() >= 0 && value.isValid() &&
                 combo->itemText(combo->currentIndex()) == combo->currentText()
             ? value.toString()
             : combo->currentText().trimmed();
}
void fill(QComboBox *combo, const QString &current, QStringList values,
          const QString &defaultLabel, bool showCurrent) {
  QSignalBlocker block(combo);
  combo->clear();
  combo->setPlaceholderText({});
  combo->addItem(quesail::trText(defaultLabel), QString{});
  if (showCurrent)
    values << current;
  values.removeAll(QString{});
  values.removeDuplicates();
  values.sort(Qt::CaseInsensitive);
  for (const auto &value : values) {
    combo->addItem(value, value);
    combo->setItemData(combo->count() - 1, "<qt>" + value.toHtmlEscaped() + "</qt>", Qt::ToolTipRole);
  }
  if (!showCurrent && !current.isEmpty()) {
    combo->setCurrentIndex(-1);
    if (auto *edit = combo->lineEdit()) {
      combo->setEditText(current);
      edit->setModified(false);
    } else {
      combo->setPlaceholderText(current);
    }
    return;
  }
  combo->setCurrentIndex(qMax(0, combo->findData(current)));
}
void setContextHelp(QComboBox *combo, const QString &help) {
  combo->setToolTip(QStringLiteral("<b>%1</b><br>%2")
                       .arg(combo->currentText().toHtmlEscaped(), quesail::trText(help).toHtmlEscaped()));
}
} // namespace

bool MainWindow::showNamespaceChoice(quesail::DatabaseKind driver, const quesail::CatalogNode &node) const {
  return preferences_.objectNavigation.showSystemObjects || !quesail::isSystemCatalogNode(driver, node);
}

void MainWindow::configureQueryContext(QueryPane *pane, bool preserveInput) {
  const bool pendingDatabase = preserveInput &&
                               pane->databaseContext->lineEdit() &&
                               pane->databaseContext->lineEdit()->isModified();
  const auto databaseInput = pane->databaseContext->currentText();
  const bool pendingSchema = preserveInput && pane->schemaContext->lineEdit() &&
                             pane->schemaContext->lineEdit()->isModified();
  const auto schemaInput = pane->schemaContext->currentText();
  auto it =
      std::find_if(profiles_.begin(), profiles_.end(),
                   [&](const auto &p) { return p.id == pane->profileId; });
  const bool transactionsSupported =
      it == profiles_.end() || quesail::queryTransactionsSupported(*it);
  pane->setConnectionCapabilities(
      it == profiles_.end() ? quesail::DatabaseKind::Unknown : it->driver,
      transactionsSupported,
      it != profiles_.end() && it->http.enabled,
      it == profiles_.end() ? QString{} : it->cassandraConsistency);
  if (it == profiles_.end())
    return;
  pane->setProperty("configuringQueryContext", true);
  const auto &p = *it;
  const bool spark = quesail::canUseSparkObjectDialect(p);
  const auto scopeSpec = quesail::queryScopeSpec(p, pane->kind == quesail::WorkspaceTabKind::Query);
  if (!scopeSpec.defaultPrimaryDatabase.isEmpty() && pane->database.isEmpty())
    pane->database = scopeSpec.defaultPrimaryDatabase;
  if (scopeSpec.schemaOnly)
    pane->database.clear();
  auto *redisScope = pane->findChild<QLabel *>("redisCommandScope");
  const bool redis = quesail::isRedisFamily(p.driver);
  const auto environment = redis ? connectionController_->sshEnvironment(p) : quesail::SshEnvironment::Inherit;
  const bool production = environment == quesail::SshEnvironment::Production;
  const auto environmentName = quesail::sshEnvironmentLabel(environment);
  QString scope = environmentName;
  if (redis && (p.readOnly || production))
    scope = scope.isEmpty() ? quesail::trText(QStringLiteral("只读"))
                            : quesail::trText(QStringLiteral("%1 · 只读")).arg(scope);
  if (!scope.isEmpty() && !redisScope) {
    auto *row = dynamic_cast<QHBoxLayout *>(pane->connection->parentWidget()->layout());
    if (row) {
      redisScope = new QLabel;
      redisScope->setObjectName("redisCommandScope");
      redisScope->setTextFormat(Qt::PlainText);
      row->insertWidget(row->indexOf(pane->connection) + 1, redisScope);
    }
  }
  if (redisScope) {
    redisScope->setText(scope);
    redisScope->setVisible(!scope.isEmpty());
    redisScope->setStyleSheet(production
        ? (pane->palette().window().color().lightness() < 128 ? "color:#ff9b91" : "color:#9c3028")
        : QString{});
  }
  if (scopeSpec.clearSchema)
    pane->schema.clear();
  const auto database = scopeSpec.schemaOnly ? QString{} : pane->database.isEmpty() ? p.database : pane->database;
  pane->selectedExportContext = quesail::ui::exportContext(p, database, pane->schema);
  const auto surfaceSpec = quesail::querySurfaceSpec(p.driver, p.http.enabled, transactionsSupported,
                                                     quesail::hasQuerySurfaceCompiler(p.driver));
  quesail::syncQueryDialectControl(
      pane, p, pane->kind == quesail::WorkspaceTabKind::Query && surfaceSpec.supportsDialectSelector,
      [this, pane, id = p.id] {
        const auto found = std::find_if(profiles_.begin(), profiles_.end(),
                                        [&](const auto &item) { return item.id == id; });
        if (found != profiles_.end() && pane) {
          pane->updateEditorContext(*found);
          metadata_->updateContext(*pane);
        }
      });
  pane->updateEditorContext(p);
  metadata_->updateContext(*pane);
  auto databases = queryDatabases_.value(p.id),
       schemas = querySchemas_.value(schemaKey(p.id, database));
  if (!spark && !p.database.isEmpty())
    databases << p.database;
  for (const auto &n : navigation_->namespaces(p.id)) {
    if (n.kind == "database" || n.kind == "nebulaSpace" || n.kind=="nacosNamespace")
      databases << n.database;
    else if (n.kind == "schema" && ((quesail::usesSchemaAtConnection(p.driver) && !spark) ||
                                    quesail::hasAnalyticalJdbcWorkbench(p.driver) || ((p.driver==quesail::DatabaseKind::XuguDb || p.driver==quesail::DatabaseKind::Redshift) && database.isEmpty()) || n.database == database))
      schemas << n.schema;
  }
  const auto showDatabase = [&](const QString &name) {
    return showNamespaceChoice(p.driver, {"database", name, name});
  };
  const auto showSchema = [&](const QString &name) {
    return showNamespaceChoice(p.driver, {"schema", name, database, name});
  };
  databases.erase(std::remove_if(databases.begin(), databases.end(),
                                 [&](const auto &name) { return !showDatabase(name); }), databases.end());
  schemas.erase(std::remove_if(schemas.begin(), schemas.end(),
                               [&](const auto &name) { return !showSchema(name); }), schemas.end());
  pane->setContextEditable(scopeSpec.primarySelectable, scopeSpec.secondarySelectable);
  pane->databaseContext->setVisible(scopeSpec.primaryVisible);
  if (quesail::isFileDatabase(p.driver)) {
    QSignalBlocker block(pane->databaseContext);
    pane->databaseContext->clear();
    pane->databaseContext->addItem(QFileInfo(p.database).fileName(),
                                   p.database);
  } else
    fill(pane->databaseContext, database, databases, surfaceSpec.primaryScopePlaceholder,
         showDatabase(database));
  pane->schemaContext->setSearchPlaceholder(surfaceSpec.secondaryScopeSearchPlaceholder);
  if (scopeSpec.secondarySelectable || (scopeSpec.schemaOnDatabase && !p.http.enabled))
    fill(pane->schemaContext, pane->schema, schemas, surfaceSpec.secondaryScopePlaceholder,
         showSchema(pane->schema));
  else {
    QSignalBlocker block(pane->schemaContext);
    pane->schemaContext->clear();
    pane->schemaContext->addItem(
        quesail::isMySqlFamily(p.driver)
            ? (database.isEmpty() ? quesail::trText(QStringLiteral("同数据库")) : database)
            : quesail::trText(scopeSpec.secondaryFallbackLabel),
        QString{});
  }
  setContextHelp(pane->databaseContext, scopeSpec.primaryHelpKey);
  setContextHelp(pane->schemaContext, scopeSpec.secondaryHelpKey);
  if (pendingDatabase && scopeSpec.primarySelectable) {
    QSignalBlocker block(pane->databaseContext);
    pane->databaseContext->setEditText(databaseInput);
    pane->databaseContext->lineEdit()->setModified(true);
  }
  if (pendingSchema && scopeSpec.secondarySelectable) {
    QSignalBlocker block(pane->schemaContext);
    pane->schemaContext->setEditText(schemaInput);
    pane->schemaContext->lineEdit()->setModified(true);
  }
  pane->databaseContext->refreshDisplay();
  pane->schemaContext->refreshDisplay();
  pane->setProperty("configuringQueryContext", false);
  pane->updateWorkspaceActivity({service_.busy(), service_.operationBusy()});
}

bool MainWindow::changeQueryContext(QueryPane *pane, QueryContextPart part) {
  if (workspaceCloseFlow_ || pane->property("closingWorkspace").toBool() ||
      pane->property("configuringQueryContext").toBool() ||
      pane->changingContext)
    return false;
  const auto id =
      part == QueryContextPart::Connection ? pane->connection->currentData().toString()
                                           : pane->profileId;
  auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                              [&](const auto &p) { return p.id == id; });
  if (profile == profiles_.end())
    return false;
  const auto database =
      part == QueryContextPart::Database ? selectedValue(pane->databaseContext)
                                        : pane->database;
  const auto schema =
      part == QueryContextPart::Schema ? selectedValue(pane->schemaContext)
                                      : pane->schema;
  if ((part == QueryContextPart::Connection && id == pane->profileId) ||
      (part == QueryContextPart::Database &&
       database == (pane->database.isEmpty() ? profile->database : pane->database)) ||
      (part == QueryContextPart::Schema && schema == pane->schema))
    return true;
  QScopedValueRollback<bool> changing(pane->changingContext, true);
  if (pane->executing || pane->hasResultEdits() || pane->committingResultEdits() ||
      service_.operationBusy() || !querySessions_->release(*pane)) {
    {
      QSignalBlocker block(pane->connection);
      pane->connection->setCurrentIndex(
          pane->connection->findData(pane->profileId));
    }
    configureQueryContext(pane);
    return false;
  }
  pane->closeCleanResultEditor();
  if (part == QueryContextPart::Connection) {
    quesail::resetQueryDialectOverride(pane);
    pane->profileId = id;
    pane->editor->setLocateInNavigationEnabled(!id.isEmpty());
    pane->database = quesail::defaultPrimaryDatabaseForConnection(*profile);
    pane->schema.clear();
  } else if (part == QueryContextPart::Database) {
    pane->database = database;
    pane->schema.clear();
  } else
    pane->schema = schema;
  configureQueryContext(pane);
  {
    QSignalBlocker block(connection_);
    connection_->setCurrentIndex(connection_->findData(pane->profileId));
  }
  const auto namespaceName = quesail::queryTabNamespaceName(*profile, pane->database, pane->schema);
  const auto label = namespaceName.isEmpty() ? quesail::trText(QStringLiteral("查询"))
                                             : namespaceName + QStringLiteral(" · ") + quesail::trText(QStringLiteral("查询"));
  pane->setProperty("queryBaseTitle", label);
  emit pane->documentChanged();
  const auto index = tabs_->indexOf(pane);
  if (index >= 0 && pane->script.path.isEmpty()) {
    QStringList scope{profile->name, pane->database, pane->schema};
    scope.removeAll(QString{});
    tabs_->setTabToolTip(index, scope.join(" / "));
  }
  status_->setText("查询上下文已切换，SQL 草稿已保留");
  return true;
}

void MainWindow::cacheQueryCatalog(const QString &id,
                                   const quesail::CatalogNode &node,
                                   const quesail::CatalogResult &result,
                                   const QueryPane *requestingPane) {
  if (!result.error.isEmpty() || result.cancelled)
    return;
  QStringList databases, schemas;
  for (const auto &n : result.nodes) {
    if (n.kind == "database" || n.kind=="nacosNamespace")
      databases << n.database;
    if (n.kind == "schema")
      schemas << n.schema;
  }
  if (node.kind == "connection") {
    auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                                [&](const auto &p) { return p.id == id; });
    if (profile != profiles_.end() &&
        quesail::queryScopeSpec(*profile, true).usesSchemaCatalogAtConnection)
      querySchemas_[schemaKey(id, quesail::usesSchemaOnlyJdbc(profile->driver) ? QString{} : profile->database)] = schemas;
    else
      queryDatabases_[id] = databases;
  } else if (node.kind=="nacosNamespaces")
    queryDatabases_[id]=databases;
  else if (node.kind == "database")
    querySchemas_[schemaKey(id, node.database)] = schemas;
  for (int i = 0; i < tabs_->count(); ++i)
    if (auto *p = dynamic_cast<QueryPane *>(tabs_->widget(i));
        p && p != requestingPane && p->profileId == id && !p->databaseContext->hasFocus() &&
        !p->schemaContext->hasFocus())
      configureQueryContext(p, true);
}

void MainWindow::requestQueryCatalog(QueryPane *pane, bool schemas) {
  if (pane->executing || service_.operationBusy())
    return;
  auto profile =
      std::find_if(profiles_.begin(), profiles_.end(),
                   [&](const auto &p) { return p.id == pane->profileId; });
  if (profile == profiles_.end())
    return;
  if (service_.catalogBusy()) {
    status_->setText(
        "正在读取其他对象，请稍后重新展开列表；可继续编辑 SQL 或新建查询");
    return;
  }
  if (!promptPassword(*profile))
    return;
  auto p = *profile;
  if (quesail::usesSchemaOnlyJdbc(p.driver) && !schemas)
    return;
  const auto database = quesail::usesSchemaOnlyJdbc(p.driver) ? QString{} : pane->database.isEmpty() ? p.database : pane->database;
  quesail::CatalogNode node;
  node.kind = quesail::queryCatalogRequestNodeKind(p, schemas);
  node.database = database;
  const auto request = QUuid::createUuid().toString();
  if (service_.catalog(p, node, request)) {
    queryCatalogRequests_.insert(request, {pane, p.id, database, schemas});
    refreshWorkspaceActivity();
    status_->setText(quesail::queryCatalogLoadingStatusKey(p.driver, schemas));
  } else
    status_->setText("正在处理其他请求，请稍后重新展开列表");
}

void MainWindow::handleQueryCatalog(const QString &request,
                                    const quesail::CatalogResult &result) {
  auto requested = queryCatalogRequests_.take(request);
  quesail::CatalogNode node;
  node.database = requested.database;
  auto profile =
      std::find_if(profiles_.begin(), profiles_.end(), [&](const auto &p) {
        return p.id == requested.profileId;
      });
  node.kind = profile != profiles_.end()
                  ? quesail::queryCatalogRequestNodeKind(*profile, requested.schema)
                  : QStringLiteral("connection");
  cacheQueryCatalog(requested.profileId, node, result, requested.pane);
  auto currentDatabase =
      requested.pane ? requested.pane->database : QString{};
  if (currentDatabase.isEmpty() && profile != profiles_.end() && !quesail::usesSchemaOnlyJdbc(profile->driver))
    currentDatabase = profile->database;
  if (requested.pane && requested.pane->profileId == requested.profileId &&
      currentDatabase == requested.database)
    configureQueryContext(requested.pane, true);
  if (!result.error.isEmpty())
    showError("读取查询上下文失败", result.error);
  status_->setText(result.cancelled         ? "对象加载已停止"
                   : result.error.isEmpty() ? "查询上下文列表已更新"
                                            : "读取列表失败；可重新展开重试");
}

void MainWindow::openQueryForCreatedNamespace(const quesail::ConnectionProfile &target,
                                              const quesail::CatalogNode &sourceNode,
                                              quesail::NamespaceKind kind,
                                              const QString &createdName,
                                              const QString &createdProfileId) {
  if (!createdProfileId.isEmpty()) {
    newQuery({}, createdProfileId, {}, quesail::WorkspaceTabKind::Query, {}, true, false);
    return;
  }
  const QString name = createdName.trimmed();
  if (name.isEmpty())
    return;
  if (kind == quesail::NamespaceKind::Database) {
    newQuery({}, target.id, name, quesail::WorkspaceTabKind::Query, {}, true, false);
    return;
  }
  const QString database =
      (quesail::usesSchemaAtConnection(target.driver) ||
       target.driver == quesail::DatabaseKind::DuckDb ||
       quesail::isSpanner(target.driver))
          ? sourceNode.database
          : target.database;
  newQuery({}, target.id, database, quesail::WorkspaceTabKind::Query, name, true, false);
}

void MainWindow::openQueryForOpenedNamespace(const QString &profileId,
                                             const quesail::CatalogNode &node) {
  if (node.kind != "database" && node.kind != "schema")
    return;
  const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                               [&](const auto &p) { return p.id == profileId; });
  if (it == profiles_.cend() || !quesail::opensQueryOnNamespaceExpand(it->driver))
    return;
  QString database;
  QString schema;
  const auto scopeSpec = quesail::queryScopeSpec(*it, true);
  if (node.kind == "database") {
    database = !node.database.isEmpty() ? node.database : node.name;
  } else {
    schema = !node.schema.isEmpty() ? node.schema : node.name;
    database = scopeSpec.schemaOnly ? QString{} : (!node.database.isEmpty() ? node.database : it->database);
  }
  for (int i = 0; i < tabs_->count(); ++i) {
    if (auto *pane = dynamic_cast<QueryPane *>(tabs_->widget(i));
        pane && pane->profileId == profileId &&
        pane->database == database && pane->schema == schema &&
        pane->kind == quesail::WorkspaceTabKind::Query &&
        pane->editor && pane->editor->toPlainText().trimmed().isEmpty()) {
      tabs_->setCurrentIndex(i);
      return;
    }
  }
  newQuery({}, profileId, database, quesail::WorkspaceTabKind::Query, schema, true, false);
}

KvBrowserPane *MainWindow::openKvBrowser(const QString &id, const QString &initialPrefix) {
  const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
    return profile.id == id && quesail::supportsKvBrowser(profile.driver);
  });
  if (entry == profiles_.cend())
    return nullptr;
  for (int i = 0; i < tabs_->count(); ++i) {
    if (auto *existing = dynamic_cast<KvBrowserPane *>(tabs_->widget(i))) {
      if (existing->profileId == id) {
        tabs_->setCurrentIndex(i);
        return existing;
      }
    }
  }
  auto profile = *entry;
  profile.ssh.environment = connectionController_->sshEnvironment(profile);
  if (profile.ssh.environment == quesail::SshEnvironment::Production)
    profile.readOnly = true;
  auto *pane = new KvBrowserPane(
      profile,
      service_,
      [this, id] { return connectionController_->authenticatedProfile(id); },
      [this, id](const QString &draft) {
        newQuery(draft, id, {}, quesail::WorkspaceTabKind::Query, {}, true, false);
      },
      [this, id] {
        if (navigation_) navigation_->queueRefresh(id);
      },
      tabs_);
  const int tabIndex = addWorkspaceTab(
      pane,
      quesail::trText(QStringLiteral("%1 · KV 浏览器")).arg(entry->name),
      quesail::ui::databaseIcon(entry->driver));
  tabs_->setCurrentIndex(tabIndex);
  return pane;
}

bool MainWindow::tryOpenDedicatedWorkbenchOnNewQuery(const QString &id, const QString &database) {
  if (openRedisConsole(id, database, {}))
    return true;
  const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                               [&](const auto &p) { return p.id == id; });
  if (it == profiles_.cend())
    return false;
  const auto driver = it->driver;
  if (quesail::supportsMqWorkbench(driver)) {
    openMqWorkbench(id);
    return true;
  }
  if (quesail::ui::hasDedicatedExtendedWorkbench(driver, false)) {
    const auto auth = connectionController_->authenticatedProfile(id);
    if (!auth) return false;
    return quesail::ui::tryOpenExtendedClientPane(
        *auth, tabs_, [this](WorkspacePane *w, const QString &t) { return addWorkspaceTab(w, t); });
  }
  if (quesail::supportsKvBrowser(driver)) {
    openKvBrowser(id);
    return true;
  }
  if (preferences_.preferDedicatedWorkbenchOnNewQuery) {
    if (quesail::ui::hasDedicatedExtendedWorkbench(driver, true)) {
      if (quesail::ui::extendedWorkbenchRequiresAuth(driver)) {
        const auto auth = connectionController_->authenticatedProfile(id);
        if (!auth) return false;
        return quesail::ui::tryOpenExtendedClientPane(
            *auth, tabs_, [this](WorkspacePane *w, const QString &t) { return addWorkspaceTab(w, t); });
      }
      return quesail::ui::tryOpenExtendedClientPane(
          *it, tabs_, [this](WorkspacePane *w, const QString &t) { return addWorkspaceTab(w, t); });
    }
    if (quesail::isSearchService(driver)) { openSearchWorkbench(id); return true; }
    if (quesail::isMongoFamily(driver)) { openMongoWorkbench(id, {}, database); return true; }
    if (quesail::supportsGraphWorkbench(driver)) { openGraphWorkbench(id, database); return true; }
    if (quesail::supportsOlapTsWorkbench(driver)) { openOlapTsWorkbench(id, {}, database); return true; }
  }
  return false;
}

void QueryPane::updateWorkbenchActions(quesail::DatabaseKind driver) {
  if (driver != quesail::DatabaseKind::Unknown && statementDriver_ != driver) {
    statementDriver_ = driver;
    statementDialect_ = quesail::scriptDialect(driver);
  }
  updateSqlActions();
}
