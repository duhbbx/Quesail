#include "metadata_controller.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/query_service.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/sql.hpp"
#include "query_pane.hpp"
#include "query_snippet_controller.hpp"
#include "source_pane.hpp"
#include "table_pane.hpp"
#include <QFileInfo>
#include <QSet>
#include <QTabWidget>
#include <QUuid>
#include <algorithm>

namespace {
bool hasRequiredMetadataScope(const quesail::ConnectionProfile &profile,
                              const QString &database, const QString &schema) {
  if (profile.driver == quesail::DatabaseKind::BigQuery && schema.isEmpty() &&
      database.section(QLatin1Char('.'), 1, 1).isEmpty() &&
      profile.database.section(QLatin1Char('.'), 1, 1).isEmpty())
    return false;
  return true;
}

bool supportsCrossDatabaseMetadata(quesail::DatabaseKind kind) {
  using quesail::DatabaseKind;
  return quesail::isMySqlFamily(kind) || kind == DatabaseKind::SQLServer ||
         kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s;
}

bool primaryCoversSchema(const quesail::MetadataSnapshot &primary, const QString &schema) {
  if (!quesail::usesPostgresCompatibleSql(primary.driver) || schema.isEmpty()) return false;
  for (const auto &obj : primary.objects) {
    if ((obj.kind == QLatin1String("table") || obj.kind == QLatin1String("view") ||
         obj.kind == QLatin1String("materializedView")) &&
        obj.schema.compare(schema, Qt::CaseInsensitive) == 0)
      return true;
  }
  return false;
}

bool usesSchemaScopedFallback(quesail::DatabaseKind driver) {
  return !quesail::isCommandDatabase(driver);
}

QString formatScopeDisplay(const QString &database, const QString &schema) {
  if (!database.isEmpty() && !schema.isEmpty())
    return database + QLatin1Char('.') + schema;
  return !database.isEmpty() ? database : (!schema.isEmpty() ? schema : QStringLiteral("<default>"));
}

QString unquoteSqlToken(const QByteArray &token) {
  QString text = QString::fromUtf8(token).trimmed();
  if (text.size() >= 2 &&
      ((text.front() == QLatin1Char('`') && text.back() == QLatin1Char('`')) ||
       (text.front() == QLatin1Char('"') && text.back() == QLatin1Char('"')) ||
       (text.front() == QLatin1Char('[') && text.back() == QLatin1Char(']')))) {
    text = text.mid(1, text.size() - 2);
    text.replace(QStringLiteral("``"), QStringLiteral("`"));
    text.replace(QStringLiteral("\"\""), QStringLiteral("\""));
    text.replace(QStringLiteral("]]"), QStringLiteral("]"));
  }
  return text;
}

qint64 snapshotBytes(const quesail::MetadataSnapshot &s) {
  qint64 bytes = sizeof(s);
  for (const auto &o : s.objects) {
    bytes += sizeof(o) + 2 * (o.key.size() + o.kind.size() + o.database.size() +
                              o.schema.size() + o.name.size() + o.type.size() +
                              o.definition.size());
    for (const auto &c : o.columns)
      bytes += sizeof(c) + 2 * (c.name.size() + c.type.size() + c.mode.size());
    for (const auto &c : o.resultColumns)
      bytes += sizeof(c) + 2 * (c.name.size() + c.type.size());
  }
  if (s.statistics)
    for (const auto &t : s.statistics->tables) {
      bytes += sizeof(t) + 2 * (t.name.size() + t.schema.size() +
                                t.database.size() + t.provenance.size());
      for (const auto &col : t.columns)
        bytes += sizeof(col) + 2 * col.name.size();
      for (const auto &index : t.indexes) {
        bytes += sizeof(index) + 2 * index.name.size();
        for (const auto &col : index.columns)
          bytes += sizeof(col) + 2 * col.size();
      }
    }
  return bytes;
}
} // namespace

MetadataController::MetadataController(
    quesail::QueryService &service, QTabWidget &tabs,
    const QVector<quesail::ConnectionProfile> &profiles,
    const QString &cachePath, bool autoRefresh)
    : service_(service), tabs_(tabs), profiles_(profiles), autoRefresh_(autoRefresh) {
  service_.setMetadataCachePath(cachePath);

  refreshDelay_.setSingleShot(true);
  refreshDelay_.setInterval(100);
  connect(&refreshDelay_, &QTimer::timeout, this, &MetadataController::refreshCurrent);
  refreshTimer_.setInterval(15000);
  connect(&refreshTimer_, &QTimer::timeout, this, &MetadataController::refreshCurrent);
  refreshTimer_.start();

  connect(&tabs_, &QTabWidget::currentChanged, this, &MetadataController::scheduleRefresh);
  connect(&service_, &quesail::QueryService::connectionStatesChanged,
          this, &MetadataController::onConnectionStatesChanged);
  connect(&service_, &quesail::QueryService::profileActivityDetected,
          this, &MetadataController::clearManuallyDisconnected);
  connect(&service_, &quesail::QueryService::metadataInvalidated,
          this, &MetadataController::invalidate);
  connect(&service_, &quesail::QueryService::metadataCompleted,
          this, &MetadataController::complete);
  connect(&service_, &quesail::QueryService::completed, this, [this] {
    // The window updates each query's session and transaction state on completion.
    QTimer::singleShot(0, this, [this] {
      for (int i = 0; i < tabs_.count(); ++i)
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i)))
          updateContext(*pane);
      refreshCurrent();
    });
  });
  connect(&service_, &quesail::QueryService::catalogCompleted, this, [this] {
    QTimer::singleShot(0, this, &MetadataController::refreshCurrent);
  });
  connect(&service_, &quesail::QueryService::tableDesignCompleted,
          this, &MetadataController::scheduleRefresh);
}

void MetadataController::setCredentialPreparer(CredentialPreparer preparer) {
  credentialPreparer_ = std::move(preparer);
  scheduleRefresh();
}

void MetadataController::markManuallyDisconnected(const QString &profileId) {
  if (profileId.isEmpty())
    return;
  manuallyDisconnectedProfiles_.insert(profileId);
  needsInteractiveAuthProfiles_.remove(profileId);
  refreshTabsForProfile(profileId);
}

void MetadataController::clearManuallyDisconnected(const QString &profileId) {
  if (manuallyDisconnectedProfiles_.remove(profileId)) {
    refreshTabsForProfile(profileId);
    scheduleRefresh();
  }
}

bool MetadataController::isManuallyDisconnected(const QString &profileId) const {
  return manuallyDisconnectedProfiles_.contains(profileId);
}

void MetadataController::clearAuthState(const QString &profileId) {
  if (profileId.isEmpty())
    return;
  authBlockedProfiles_.remove(profileId);
  needsInteractiveAuthProfiles_.remove(profileId);
  profileRetryAt_.remove(profileId);
  profileFailures_.remove(profileId);
  refreshTabsForProfile(profileId);
  scheduleRefresh();
}

void MetadataController::onConnectionStatesChanged() {
  QStringList reconnected;
  for (const auto &id : std::as_const(manuallyDisconnectedProfiles_))
    if (service_.isConnected(id)) reconnected.push_back(id);
  for (const auto &id : std::as_const(needsInteractiveAuthProfiles_))
    if (service_.isConnected(id) && !reconnected.contains(id)) reconnected.push_back(id);
  for (const auto &id : reconnected) {
    manuallyDisconnectedProfiles_.remove(id);
    needsInteractiveAuthProfiles_.remove(id);
    refreshTabsForProfile(id);
  }
  scheduleRefresh();
}

void MetadataController::refreshTabsForProfile(const QString &profileId) {
  for (int i = 0; i < tabs_.count(); ++i) {
    auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i));
    if (!pane || pane->profileId != profileId || pane->property("closingWorkspace").toBool())
      continue;
    const auto context = contextFor(*pane);
    if (!context.hasEditors() || !context.profile)
      continue;
    updateEditorSnapshots(context);
    if (!context.sessionLocal && manuallyDisconnectedProfiles_.contains(profileId)) {
      const auto exact = snapshot(context.key);
      if (!exact || !exact->usable())
        for (auto *editor : context.editors)
          editor->setMetadataSyncState(quesail::trText(QStringLiteral("已断开连接（点击重连并校验）")));
    }
  }
}

bool MetadataController::canAutoSyncWithoutPrompt(const quesail::ConnectionProfile &profile,
                                                  const QString &database) const {
  if (manuallyDisconnectedProfiles_.contains(profile.id) ||
      needsInteractiveAuthProfiles_.contains(profile.id))
    return false;
  if (service_.isConnected(profile.id) ||
      (quesail::isFileDatabase(profile.driver) && QFileInfo(database).isFile()))
    return true;
  if (profile.ssh.enabled && !profile.ssh.jumpIds.isEmpty())
    return false;
  if (credentialPreparer_ && quesail::hasRememberedSecrets(profile))
    return true;
  if (profile.driver == quesail::DatabaseKind::DuckDb ||
      profile.driver == quesail::DatabaseKind::SQLite ||
      profile.credentialSource == quesail::CredentialSource::Passwordless ||
      quesail::usesExternalDatabaseAuth(profile) ||
      !profile.password.isEmpty())
    return true;
  return false;
}

bool MetadataController::prepareProfileForMetadata(quesail::ConnectionProfile &profile,
                                                   bool interactive) const {
  const bool localFile = quesail::isFileDatabase(profile.driver) && QFileInfo(profile.database).isFile();
  if (credentialPreparer_)
    return credentialPreparer_(profile, interactive);
  return localFile || service_.isConnected(profile.id) ||
         profile.credentialSource == quesail::CredentialSource::Passwordless ||
         quesail::usesExternalDatabaseAuth(profile) ||
         !profile.password.isEmpty();
}

void MetadataController::setAutoRefreshEnabled(bool enabled) {
  autoRefresh_ = enabled;
  scheduleRefresh();
}

MetadataController::Context MetadataController::contextFor(const WorkspacePane &pane) const {
  Context context;
  auto database = pane.database;
  if (auto *query = dynamic_cast<const QueryPane *>(&pane);
      query && query->kind == quesail::WorkspaceTabKind::Query) {
    if (query->editor) context.editors.push_back(query->editor);
    context.schema = query->schema;
    context.sessionLocal = query->sessionContextChanged;
  } else if (auto *split = dynamic_cast<const PackageSplitPane *>(&pane)) {
    if (split->spec && split->spec->editor) context.editors.push_back(split->spec->editor);
    if (split->body && split->body->editor) context.editors.push_back(split->body->editor);
    if (split->spec) {
      context.schema = split->spec->node.schema;
      if (!split->spec->node.database.isEmpty()) database = split->spec->node.database;
    }
  } else if (auto *source = dynamic_cast<const SourcePane *>(&pane)) {
    if (source->editor) context.editors.push_back(source->editor);
    context.schema = source->node.schema;
  } else if (auto *table = dynamic_cast<const TablePane *>(&pane); table && table->triggerSql) {
    context.tablePane = const_cast<TablePane *>(table);
    context.editors.push_back(table->triggerSql);
    context.schema = table->tableNode().schema;
  } else if (auto *snippet = dynamic_cast<const QuerySnippetPane *>(&pane)) {
    if (snippet->sqlEditor()) context.editors.push_back(snippet->sqlEditor());
  } else {
    const auto editor = pane.metadataEditor();
    if (!editor.editor)
      return context;
    context.editors.push_back(editor.editor);
    context.schema = editor.schema;
    context.sessionLocal = editor.sessionLocal;
    if (!editor.database.isEmpty()) database = editor.database;
  }

  const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &p) { return p.id == pane.profileId; });
  if (profile != profiles_.cend() && !quesail::isCommandDatabase(profile->driver)) {
    context.profile = &*profile;
    context.database = quesail::metadataDatabase(*profile, database);
    if (profile->driver == quesail::DatabaseKind::BigQuery && context.schema.isEmpty()) {
      const QString fromPane = database.section(QLatin1Char('.'), 1, 1);
      context.schema = !fromPane.isEmpty() ? fromPane
                                           : profile->database.section(QLatin1Char('.'), 1, 1);
    }
    context.key = quesail::metadataKey(*profile, context.database, context.schema);
  }
  return context;
}

quesail::MetadataSnapshotPtr MetadataController::snapshot(
    const quesail::ConnectionProfile &profile, const QString &database,
    const QString &schema) const {
  return snapshot(quesail::metadataKey(profile, quesail::metadataDatabase(profile, database), schema));
}

quesail::MetadataSnapshotPtr MetadataController::assistantSnapshot(
    const quesail::ConnectionProfile &profile, const QString &database, const QString &schema) const {
  auto specific = snapshot(profile, database, schema);
  if (schema.isEmpty() || (specific && specific->usable()))
    return specific;
  const auto all = snapshot(profile, database, {});
  if (all && !all->invalidated && (!specific || specific->invalidated || all->refreshedMs > specific->refreshedMs))
    return all;
  return specific;
}

bool MetadataController::requestAssistantObjects(const quesail::ConnectionProfile &profile,
                                                  const QString &database, const QString &schema) {
  Context context;
  context.profile = &profile;
  context.database = quesail::metadataDatabase(profile, database);
  context.schema = schema;
  if (profile.driver == quesail::DatabaseKind::BigQuery && context.schema.isEmpty()) {
    const QString fromDb = database.section(QLatin1Char('.'), 1, 1);
    context.schema = !fromDb.isEmpty() ? fromDb
                                       : profile.database.section(QLatin1Char('.'), 1, 1);
  }
  context.key = quesail::metadataKey(profile, context.database, context.schema);
  if (transactionOpen(profile.id, context.database, true))
    return false;
  if (std::any_of(requests_.cbegin(), requests_.cend(), [&](const auto &pending) { return pending.key == context.key; }))
    return true;
  if (manuallyDisconnectedProfiles_.contains(profile.id) || authBlockedProfiles_.contains(profile.id))
    return false;
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  if (profileRetryAt_.value(profile.id) > now)
    return false;
  const auto entry = cache_.constFind(context.key);
  if (entry == cache_.cend())
    return request(context, false);
  if (entry->retryAt > now || (entry->snapshot && entry->snapshot->usable()))
    return false;
  if (!hasRequiredMetadataScope(profile, context.database, context.schema))
    return false;
  auto prepared = profile;
  prepared.database = context.database;
  return prepareProfileForMetadata(prepared, false) && request(context, true, &prepared);
}

quesail::MetadataSnapshotPtr MetadataController::snapshot(const QString &key) const {
  const auto entry = cache_.constFind(key);
  return entry == cache_.cend() ? quesail::MetadataSnapshotPtr{} : entry->snapshot;
}

void MetadataController::removeProfile(const QString &id) {
  for (auto it = cache_.begin(); it != cache_.end();) {
    if (it->profileId == id) {
      snapshotOrder_.removeAll(it.key());
      it = cache_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = requests_.begin(); it != requests_.end();) {
    if (it->profileId == id)
      it = requests_.erase(it);
    else
      ++it;
  }
  for (int i = 0; i < tabs_.count(); ++i) {
    auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i));
    if (!pane || pane->profileId != id)
      continue;
    const auto context = contextFor(*pane);
    if (!context.hasEditors())
      continue;
    pane->setProperty("metadataKey", {});
    if (context.tablePane)
      context.tablePane->setBaseMetadataSnapshot({});
    for (auto *editor : context.editors) {
      if (!context.tablePane)
        editor->setMetadataSnapshot({});
      editor->setCompletionMetadataPending(false);
      editor->setMetadataSyncState({});
    }
  }
  authBlockedProfiles_.remove(id);
  manuallyDisconnectedProfiles_.remove(id);
  needsInteractiveAuthProfiles_.remove(id);
  profileRetryAt_.remove(id);
  profileFailures_.remove(id);
  semanticGraph_.evictProfile(id);
  service_.removeMetadata(id);
}

WorkspacePane *MetadataController::currentPane() const {
  return dynamic_cast<WorkspacePane *>(tabs_.currentWidget());
}

bool MetadataController::transactionOpen(const QString &id, const QString &database, bool includeExecuting) const {
  for (int i = 0; i < tabs_.count(); ++i)
    if (auto *pane = dynamic_cast<QueryPane *>(tabs_.widget(i));
        pane && pane->profileId == id &&
        (pane->database == database || pane->sessionDatabase == database) &&
        ((includeExecuting && pane->executing) ||
         pane->transactionState == quesail::TransactionState::Active ||
         pane->transactionState == quesail::TransactionState::Failed))
      return true;
  return false;
}

quesail::MetadataSnapshotPtr MetadataController::primarySnapshotForEditor(const Context &context) const {
  const auto exact = snapshot(context.key);
  if (exact && exact->usable())
    return exact;
  if (!context.profile)
    return exact;
  const auto &profile = *context.profile;
  const auto identity = quesail::metadataIdentity(profile);
  const auto isBetter = [&](const quesail::MetadataSnapshotPtr &candidate) {
    if (!candidate || candidate->invalidated)
      return false;
    return !exact || exact->invalidated || candidate->usable() ||
           (exact->objects.isEmpty() && !candidate->objects.isEmpty());
  };
  const auto matchesDb = [&](const quesail::MetadataSnapshot &cand) {
    return cand.database == context.database ||
           (!cand.caseSensitive && cand.database.compare(context.database, Qt::CaseInsensitive) == 0);
  };
  // 1. Case-insensitive same-database / same-schema cache match.
  if (!context.schema.isEmpty()) {
    quesail::MetadataSnapshotPtr bestCase;
    for (auto it = snapshotOrder_.crbegin(); it != snapshotOrder_.crend(); ++it) {
      const auto cand = snapshot(*it);
      if (!cand || cand->invalidated || cand->profileId != profile.id ||
          cand->identity != identity || !matchesDb(*cand) ||
          cand->schema.compare(context.schema, Qt::CaseInsensitive) != 0)
        continue;
      if (cand->usable()) { bestCase = cand; break; }
      if (!bestCase) bestCase = cand;
    }
    if (isBetter(bestCase))
      return bestCase;
  }
  // 2. Forward (database, "") fallback covering context.schema.
  if (!context.schema.isEmpty() && usesSchemaScopedFallback(profile.driver)) {
    const auto fallback = snapshot(profile, context.database, {});
    if (isBetter(fallback) && quesail::metadataSnapshotCoversSchema(*fallback, context.schema))
      return fallback;
  }
  // 3. Reverse (database, defaultSchema) fallback when tab schema is empty.
  if (context.schema.isEmpty()) {
    const QString defSchema = quesail::defaultMetadataSchemaForDriver(profile.driver);
    if (!defSchema.isEmpty()) {
      quesail::MetadataSnapshotPtr bestDef;
      for (auto it = snapshotOrder_.crbegin(); it != snapshotOrder_.crend(); ++it) {
        const auto cand = snapshot(*it);
        if (!cand || cand->invalidated || cand->profileId != profile.id ||
            cand->identity != identity || !matchesDb(*cand) ||
            cand->schema.compare(defSchema, Qt::CaseInsensitive) != 0)
          continue;
        if (cand->usable()) { bestDef = cand; break; }
        if (!bestDef) bestDef = cand;
      }
      if (isBetter(bestDef))
        return bestDef;
    }
  }
  return exact;
}

void MetadataController::updateContext(WorkspacePane &pane) {
  const auto context = contextFor(pane);
  if (!context.hasEditors() || pane.property("closingWorkspace").toBool())
    return;
  for (auto *editor : context.editors)
    connect(editor, &SqlEditor::metadataRefreshRequested, this,
            &MetadataController::onEditorRefreshRequested, Qt::UniqueConnection);
  if (dynamic_cast<QueryPane *>(&pane) || dynamic_cast<QuerySnippetPane *>(&pane) ||
      dynamic_cast<SourcePane *>(&pane) || dynamic_cast<PackageSplitPane *>(&pane) ||
      pane.metadataEditor().editor)
    for (auto *editor : context.editors)
      connect(editor, &QPlainTextEdit::textChanged, this,
              &MetadataController::editorChanged, Qt::UniqueConnection);
  if (pane.property("metadataKey").toString() != context.key)
    for (auto *editor : context.editors)
      editor->setMetadataSyncState({});
  pane.setProperty("metadataKey", context.key);
  updateEditorSnapshots(context);
  if (context.profile) {
    if (!cache_.contains(context.key))
      request(context, false);
    const auto exact = snapshot(context.key);
    const bool exactUsable = exact && exact->usable();
    if (!exactUsable && !context.schema.isEmpty() &&
        usesSchemaScopedFallback(context.profile->driver)) {
      Context emptyCtx;
      emptyCtx.profile = context.profile;
      emptyCtx.database = context.database;
      emptyCtx.key = quesail::metadataKey(*context.profile, context.database, {});
      if (!cache_.contains(emptyCtx.key))
        request(emptyCtx, false);
    } else if (!exactUsable && context.schema.isEmpty()) {
      const QString defSchema = quesail::defaultMetadataSchemaForDriver(context.profile->driver);
      if (!defSchema.isEmpty()) {
        Context defCtx;
        defCtx.profile = context.profile;
        defCtx.database = context.database;
        defCtx.schema = defSchema;
        defCtx.key = quesail::metadataKey(*context.profile, context.database, defSchema);
        if (!cache_.contains(defCtx.key))
          request(defCtx, false);
      }
    }
    if (!exactUsable && &pane == currentPane())
      scheduleRefresh();
  }
}

void MetadataController::recordTraceOnce(const QString &scopeKey, const QString &event,
                                         const QString &detail) const {
  const QString sig = event + QLatin1Char('\x1f') + detail;
  if (lastTraceByScope_.value(scopeKey) == sig)
    return;
  lastTraceByScope_.insert(scopeKey, sig);
  quesail::recordMetadataTraceEvent(event, detail);
}

MetadataAvailabilityInfo MetadataController::buildAvailability(
    const Context &context, const quesail::MetadataSnapshotPtr &primary,
    bool exactUsable, bool pending) const {
  MetadataAvailabilityInfo info;
  if (!context.profile)
    return info;
  const auto &profile = *context.profile;
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  const bool txOpen = transactionOpen(profile.id, context.database);
  const bool txExecOpen = transactionOpen(profile.id, context.database, true);
  const bool connected = (quesail::isFileDatabase(profile.driver) && QFileInfo(context.database).isFile()) ||
                         service_.isConnected(profile.id);
  const bool manuallyDisconnected = manuallyDisconnectedProfiles_.contains(profile.id);
  const bool canAutoSync = !manuallyDisconnected && canAutoSyncWithoutPrompt(profile, context.database);
  const bool authBlocked = authBlockedProfiles_.contains(profile.id);
  const auto entryIt = cache_.constFind(context.key);
  const bool hasEntry = entryIt != cache_.cend();
  const int entryFailures = hasEntry ? entryIt->failures : 0;
  const qint64 entryRetryAt = hasEntry ? entryIt->retryAt : 0;
  const qint64 profileRetryAt = profileRetryAt_.value(profile.id);
  const qint64 effectiveRetryAt = std::max(entryRetryAt, profileRetryAt);
  const qint64 retryInSec = effectiveRetryAt > now ? (effectiveRetryAt - now + 999) / 1000 : 0;
  const QString lastError = hasEntry ? entryIt->lastError : QString{};
  const bool scopeOk = hasRequiredMetadataScope(profile, context.database, context.schema);
  const bool canSyncOnDemand = !txExecOpen && scopeOk;
  const bool usingFallback = primary && !primary->invalidated && primary->key != context.key;
  const bool hasLocalCache = primary && !primary->invalidated && !primary->objects.isEmpty();
  const bool anyUsable = primary && !primary->invalidated && (primary->usable(now) || usingFallback);

  info.scopeLabel = formatScopeDisplay(context.database, context.schema);
  if (exactUsable) {
    info.state = MetadataAvailabilityState::Ready;
    info.shortLabel = quesail::trText(QStringLiteral("元数据已就绪"));
    info.canForceRefresh = canSyncOnDemand;
  } else if (usingFallback) {
    info.state = MetadataAvailabilityState::Fallback;
    info.shortLabel = quesail::trText(QStringLiteral("库级缓存"));
    info.completionHint = (connected || canAutoSync)
        ? quesail::trText(QStringLiteral("正使用库级缓存 · 后台正在校验 %1")).arg(info.scopeLabel)
        : quesail::trText(QStringLiteral("使用本地缓存 · 点击状态栏连接并校验 %1")).arg(info.scopeLabel);
    info.canForceRefresh = canSyncOnDemand;
  } else if (pending) {
    info.state = MetadataAvailabilityState::Loading;
    info.shortLabel = quesail::trText(QStringLiteral("正在同步"));
    info.completionHint = quesail::trText(QStringLiteral("正在同步 %1 对象")).arg(info.scopeLabel);
    info.canForceRefresh = false;
  } else if (txOpen) {
    info.state = MetadataAvailabilityState::PausedInTransaction;
    info.shortLabel = quesail::trText(QStringLiteral("事务中暂停刷新"));
    info.completionHint = quesail::trText(QStringLiteral("事务中已暂停元数据刷新"));
    info.canForceRefresh = false;
  } else if (authBlocked) {
    info.state = MetadataAvailabilityState::AuthBlocked;
    info.shortLabel = quesail::trText(QStringLiteral("认证失败"));
    info.completionHint = quesail::trText(QStringLiteral("认证失败，已暂停 %1 元数据同步")).arg(info.scopeLabel);
    info.canForceRefresh = canSyncOnDemand;
    info.isAttention = !anyUsable && !hasLocalCache;
  } else if (!scopeOk) {
    info.state = MetadataAvailabilityState::ScopeMissing;
    info.shortLabel = quesail::trText(QStringLiteral("需选作用域"));
    info.completionHint = quesail::trText(QStringLiteral("请先选择数据库或 Schema 以加载补全元数据"));
    info.canForceRefresh = false;
    info.isAttention = true;
  } else if (!connected && !canAutoSync) {
    info.state = MetadataAvailabilityState::Disconnected;
    if (manuallyDisconnected) {
      info.shortLabel = quesail::trText(QStringLiteral("已断开"));
      info.completionHint = hasLocalCache
          ? quesail::trText(QStringLiteral("使用本地缓存 · 点击状态栏重连并校验 %1")).arg(info.scopeLabel)
          : quesail::trText(QStringLiteral("连接已断开，点击状态栏重连并同步 %1")).arg(info.scopeLabel);
    } else if (hasLocalCache) {
      info.shortLabel = quesail::trText(QStringLiteral("本地缓存"));
      info.completionHint = quesail::trText(QStringLiteral("使用本地缓存 · 点击状态栏连接并校验 %1")).arg(info.scopeLabel);
    } else {
      info.shortLabel = quesail::trText(QStringLiteral("需认证"));
      info.completionHint = quesail::trText(QStringLiteral("需认证以同步 %1 对象，点击状态栏连接")).arg(info.scopeLabel);
    }
    info.isAttention = !anyUsable && !hasLocalCache;
    info.canForceRefresh = canSyncOnDemand;
  } else if (retryInSec > 0 || !lastError.isEmpty()) {
    info.state = MetadataAvailabilityState::BackoffError;
    info.shortLabel = quesail::trText(QStringLiteral("同步失败"));
    info.completionHint = quesail::trText(QStringLiteral("同步失败，点击状态栏重试"));
    info.canForceRefresh = canSyncOnDemand;
    info.isAttention = !anyUsable && !hasLocalCache;
  } else {
    info.state = MetadataAvailabilityState::DisabledOrBusy;
    info.shortLabel = quesail::trText(QStringLiteral("待同步"));
    info.completionHint = autoRefresh_
        ? quesail::trText(QStringLiteral("等待同步 %1 元数据")).arg(info.scopeLabel)
        : quesail::trText(QStringLiteral("已关闭自动元数据同步，点击状态栏可刷新"));
    info.canForceRefresh = canSyncOnDemand;
    info.isAttention = !anyUsable && !hasLocalCache;
  }

  QStringList tipLines;
  tipLines << quesail::trText(QStringLiteral("元数据作用域：%1（%2）")).arg(info.scopeLabel, info.shortLabel);
  if (primary) {
    const qint64 ageSec = primary->refreshedMs > 0 ? qMax<qint64>(0, (now - primary->refreshedMs) / 1000) : -1;
    const qint64 ttlRemainSec = primary->refreshedMs > 0
        ? (primary->refreshedMs + primary->effectiveTtlMs() - now) / 1000 : -1;
    tipLines << quesail::trText(QStringLiteral("缓存快照：%1 个对象（%2 · 剩余有效期 %3 秒）"))
                    .arg(int(primary->objects.size()))
                    .arg(ageSec >= 0 ? quesail::trText(QStringLiteral("%1 秒前")).arg(ageSec) : QStringLiteral("-"))
                    .arg(qMax<qint64>(0, ttlRemainSec));
  }
  if (!lastError.isEmpty())
    tipLines << quesail::trText(QStringLiteral("最近错误：%1")).arg(lastError.left(180));
  if (retryInSec > 0)
    tipLines << quesail::trText(QStringLiteral("自动重试倒计时：%1 秒")).arg(retryInSec);
  info.tooltip = tipLines.join(QLatin1Char('\n'));

  QString resolution = exactUsable ? QStringLiteral("exact=HIT") : QStringLiteral("exact=MISS");
  if (usingFallback && primary) {
    if (!context.schema.isEmpty() && primary->schema.isEmpty())
      resolution += QStringLiteral(", fallback(db,\"\")=HIT");
    else if (context.schema.isEmpty() && !primary->schema.isEmpty())
      resolution += QStringLiteral(", fallback(defaultSchema)=HIT");
    else
      resolution += QStringLiteral(", fallback(case)=HIT");
  } else if (!context.schema.isEmpty()) {
    resolution += QStringLiteral(", fallback(db,\"\")=MISS");
  }
  const QString keyPrefix = context.key.left(12);
  const qint64 ageSec = (primary && primary->refreshedMs > 0) ? qMax<qint64>(0, (now - primary->refreshedMs) / 1000) : -1;
  const qint64 ttlSec = (primary && primary->refreshedMs > 0)
      ? (primary->refreshedMs + primary->effectiveTtlMs() - now) / 1000 : -1;
  QStringList report;
  report << QStringLiteral("Driver: %1").arg(quesail::databaseKindName(profile.driver));
  report << QStringLiteral("Tab Scope: db=\"%1\", schema=\"%2\", key=%3")
                .arg(context.database, context.schema, keyPrefix);
  report << QStringLiteral("Resolution: %1").arg(resolution);
  report << QStringLiteral("Guards: connected=%1, sessionLocal=%2, txOpen=%3, serviceBusy=%4, autoRefresh=%5, scopeOk=%6")
                .arg(connected ? QStringLiteral("true") : QStringLiteral("false"),
                     context.sessionLocal ? QStringLiteral("true") : QStringLiteral("false"),
                     txOpen ? QStringLiteral("true") : QStringLiteral("false"),
                     service_.busy() ? QStringLiteral("true") : QStringLiteral("false"),
                     autoRefresh_ ? QStringLiteral("true") : QStringLiteral("false"),
                     scopeOk ? QStringLiteral("true") : QStringLiteral("false"));
  report << QStringLiteral("Retry: failures=%1, retryIn=%2s, authBlocked=%3, lastError=\"%4\"")
                .arg(entryFailures)
                .arg(retryInSec)
                .arg(authBlocked ? QStringLiteral("true") : QStringLiteral("false"),
                     lastError.simplified().left(180));
  report << QStringLiteral("Snapshot: objects=%1, age=%2s, ttlRemain=%3s")
                .arg(primary ? int(primary->objects.size()) : 0)
                .arg(ageSec)
                .arg(ttlSec);
  const auto recent = quesail::recentMetadataTraceEvents(32);
  int matched = 0;
  for (int i = int(recent.size()) - 1; i >= 0 && matched < 5; --i) {
    if (recent.at(i).contains(keyPrefix) || recent.at(i).contains(info.scopeLabel)) {
      if (matched == 0) report << QStringLiteral("Recent Trace:");
      report << QStringLiteral("  ") + recent.at(i);
      ++matched;
    }
  }
  info.diagnosticReport = report.join(QLatin1Char('\n'));
  return info;
}

void MetadataController::updateEditorSnapshots(const Context &context) {
  if (!context.profile) {
    for (auto *editor : context.editors) {
      editor->setCompletionMetadataPending(false);
      editor->setSemanticGraph(&semanticGraph_);
      editor->setMetadataAvailability({});
    }
    if (context.tablePane)
      context.tablePane->setBaseMetadataSnapshot({});
    else
      for (auto *editor : context.editors)
        editor->setMetadataSnapshot({});
    return;
  }
  const bool txOpen = transactionOpen(context.profile->id, context.database);
  const bool isolated = context.sessionLocal || txOpen;
  const auto exact = snapshot(context.key);
  const bool exactUsable = exact && exact->usable();
  const auto primary = primarySnapshotForEditor(context);
  const auto related = relatedSnapshots(context);
  const bool usingFallback = primary && !primary->invalidated && primary->key != context.key;
  // Editors can attach to a key after another tab started the read.
  const bool pending = (!primary || !primary->usable()) && !txOpen &&
      std::any_of(requests_.cbegin(), requests_.cend(),
                  [&](const auto &request) { return request.key == context.key; });
  if (usingFallback) {
    recordTraceOnce(context.key, QStringLiteral("metadata.fallback_used"),
                    QStringLiteral("key=%1 scope=%2 objects=%3")
                        .arg(context.key.left(12), formatScopeDisplay(context.database, context.schema))
                        .arg(int(primary->objects.size())));
  } else if (!primary || !primary->usable()) {
    recordTraceOnce(context.key, QStringLiteral("metadata.cache_miss"),
                    QStringLiteral("key=%1 driver=%2 scope=%3")
                        .arg(context.key.left(12), quesail::databaseKindKey(context.profile->driver),
                             formatScopeDisplay(context.database, context.schema)));
  }
  const auto availability = buildAvailability(context, primary, exactUsable, pending);
  for (auto *editor : context.editors) {
    editor->setCompletionMetadataPending(pending);
    editor->setSemanticGraph(&semanticGraph_);
    editor->setMetadataAvailability(availability);
  }
  if (context.tablePane) {
    if (isolated)
      context.tablePane->setBaseMetadataSnapshot({});
    else
      context.tablePane->setBaseMetadataSnapshot(primary, related);
  } else {
    for (auto *editor : context.editors)
      editor->setMetadataSnapshot(primary, related, isolated);
  }
}

QVector<quesail::MetadataSnapshotPtr> MetadataController::relatedSnapshots(const Context &context) const {
  QVector<quesail::MetadataSnapshotPtr> related;
  const auto &profile = *context.profile;
  if (!quesail::supportsRelatedMetadata(profile.driver))
    return related;
  const bool crossDb = supportsCrossDatabaseMetadata(profile.driver);
  const auto identity = quesail::metadataIdentity(profile);
  for (auto entry = snapshotOrder_.crbegin(); entry != snapshotOrder_.crend(); ++entry) {
    const auto candidate = snapshot(*entry);
    if (!candidate || candidate->profileId != profile.id || candidate->identity != identity ||
        candidate->invalidated)
      continue;
    const bool sameDb = candidate->database == context.database;
    if (sameDb) {
      if (!candidate->isSystemSchemaSnapshot() ||
          candidate->schema.compare(context.schema, Qt::CaseInsensitive) == 0)
        continue;
    } else {
      if (!crossDb || transactionOpen(profile.id, candidate->database))
        continue;
    }
    const auto previous = std::find_if(related.begin(), related.end(), [&](const auto &known) {
      return known->database == candidate->database &&
             known->schema.compare(candidate->schema, Qt::CaseInsensitive) == 0;
    });
    if (previous == related.end()) related.push_back(candidate);
    else if (!(*previous)->usable() && candidate->usable()) *previous = candidate;
  }
  return related;
}

bool MetadataController::request(const Context &context, bool refresh,
                                 const quesail::ConnectionProfile *overrideProfile, bool explicitSync) {
  for (const auto &pending : requests_)
    if (pending.key == context.key)
      return false;
  const auto id = QUuid::createUuid().toString();
  using Policy = quesail::QueryService::MetadataRefreshPolicy;
  const auto &targetProfile = overrideProfile ? *overrideProfile : *context.profile;
  // Background metadata refreshes initiated by MetadataController are cache
  // syncs and TTL revalidations, not DDL mutations (real DDL calls
  // QueryService::invalidateMetadata directly). Avoid emitting
  // metadataInvalidated here so NavigationPane does not wipe and re-query
  // folder counts on every tab sync or TTL refresh.
  if (!service_.metadata(targetProfile, context.database, context.schema, id, refresh,
                         refresh ? Policy::Revalidate : Policy::Invalidate))
    return false;
  requests_.insert(id, {context.key, targetProfile.id, context.database, refresh, explicitSync});
  if (!context.sessionLocal && !transactionOpen(targetProfile.id, context.database))
    for (auto *editor : context.editors) editor->setCompletionMetadataPending(true);
  return true;
}

void MetadataController::complete(const QString &requestId, const quesail::MetadataResult &result) {
  const auto it = requests_.find(requestId);
  if (it == requests_.end())
    return;
  const auto request = it.value();
  requests_.erase(it);

  auto &entry = cache_[request.key];
  entry.profileId = request.profileId;
  if (result.superseded) {
    // The table structure changed past this worker's cache epoch. The
    // refresh was preempted, so reconnect backoff would delay completion.
    entry.failures = 0;
    entry.retryAt = 0;
    entry.lastError.clear();
    publish(request.key, request.profileId, &result);
    scheduleRefresh();
    return;
  }
  if (result.snapshot) {
    entry.snapshot = result.snapshot;
    semanticGraph_.ingestMetadataSnapshot(*result.snapshot);
    snapshotOrder_.removeAll(request.key);
    snapshotOrder_ << request.key;
  }
  if (!request.refresh) {
    scheduleRefresh();
  } else if (result.snapshot && result.snapshot->usable()) {
    entry.failures = 0;
    entry.retryAt = 0;
    entry.lastError.clear();
    authBlockedProfiles_.remove(request.profileId);
    manuallyDisconnectedProfiles_.remove(request.profileId);
    needsInteractiveAuthProfiles_.remove(request.profileId);
    profileFailures_.remove(request.profileId);
    profileRetryAt_.remove(request.profileId);
    scheduleRefresh();
  } else {
    // Back off on errors, cancellations, or live refreshes that still yield
    // an unusable snapshot (e.g. no active default database scope) so
    // automatic refresh can never enter a tight retry loop.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    entry.failures = std::min(5, entry.failures + 1);
    entry.retryAt = now + std::min(300, 15 * (1 << entry.failures)) * 1000LL;
    entry.lastError = result.error;
    quesail::recordMetadataTraceEvent(
        QStringLiteral("metadata.refresh_failed"),
        QStringLiteral("key=%1 db=%2 err=%3").arg(request.key.left(12), request.database, result.error.left(140)));
    if (quesail::isAuthenticationFailureError(result.error)) {
      authBlockedProfiles_.insert(request.profileId);
    } else {
      const int pf = std::min(5, profileFailures_.value(request.profileId) + 1);
      profileFailures_.insert(request.profileId, pf);
      profileRetryAt_.insert(request.profileId, now + std::min(300, 15 * (1 << pf)) * 1000LL);
    }
  }

  if (result.snapshot)
    evictSnapshots();
  if (request.explicitSync && explicitSyncCallback_) {
    if (result.snapshot && result.snapshot->usable())
      explicitSyncCallback_(formatScopeDisplay(result.snapshot->database, result.snapshot->schema), true, int(result.snapshot->objects.size()), {});
    else
      explicitSyncCallback_(request.database, false, 0, result.error.isEmpty() ? quesail::trText(QStringLiteral("元数据同步未完成")) : result.error.left(160));
  }
  publish(request.key, request.profileId, request.refresh ? &result : nullptr);
}

void MetadataController::invalidate(const QString &id, const QString &database) {
  authBlockedProfiles_.remove(id);
  manuallyDisconnectedProfiles_.remove(id);
  needsInteractiveAuthProfiles_.remove(id);
  profileRetryAt_.remove(id);
  profileFailures_.remove(id);
  for (auto it = cache_.begin(); it != cache_.end(); ++it) {
    const auto &snapshot = it->snapshot;
    if (!snapshot || snapshot->profileId != id || snapshot->invalidated ||
        (!database.isEmpty() && (snapshot->database != database || snapshot->isSystemMetadataSnapshot())))
      continue;
    auto invalidated = std::make_shared<quesail::MetadataSnapshot>(*snapshot);
    invalidated->invalidated = true;
    it->snapshot = std::move(invalidated);
    publish(it.key(), id);
  }
  scheduleRefresh();
}

void MetadataController::evictSnapshots() {
  constexpr int kMaxSnapshots = 32;
  constexpr qint64 kMaxBytes = 64 * 1024 * 1024;
  QSet<QString> pinned;
  for (int i = 0; i < tabs_.count(); ++i) {
    if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i))) {
      const auto ctx = contextFor(*pane);
      if (!ctx.profile) continue;
      pinned.insert(ctx.key);
      if (!ctx.schema.isEmpty() && usesSchemaScopedFallback(ctx.profile->driver)) {
        const auto exact = snapshot(ctx.key);
        if (!exact || !exact->usable()) {
          const auto fallbackKey = quesail::metadataKey(*ctx.profile, ctx.database, {});
          if (cache_.contains(fallbackKey))
            pinned.insert(fallbackKey);
        }
      }
      for (const auto &scope : quesail::systemMetadataScopesForDriver(ctx.profile->driver)) {
        const auto targetDb = scope.database.isEmpty() ? ctx.database : scope.database;
        const auto sysKey = quesail::metadataKey(*ctx.profile, targetDb, scope.schema);
        if (scope.preloadByDefault || cache_.contains(sysKey))
          pinned.insert(sysKey);
      }
    }
  }
  qint64 bytes = 0;
  for (const auto &key : snapshotOrder_)
    bytes += snapshotBytes(*snapshot(key));
  while (snapshotOrder_.size() > kMaxSnapshots || bytes > kMaxBytes) {
    int victim = -1;
    for (int i = 0; i < snapshotOrder_.size(); ++i) {
      if (!pinned.contains(snapshotOrder_.at(i))) {
        victim = i;
        break;
      }
    }
    if (victim < 0) {
      if (bytes <= kMaxBytes) break;
      victim = 0;
    }
    const auto key = snapshotOrder_.takeAt(victim);
    const auto entry = cache_.take(key);
    bytes -= snapshotBytes(*entry.snapshot);
    publish(key, entry.profileId);
  }
}

void MetadataController::publish(const QString &key, const QString &profileId,
                                 const quesail::MetadataResult *refreshResult) {
  for (int i = 0; i < tabs_.count(); ++i) {
    auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i));
    if (!pane || pane->profileId != profileId || pane->property("closingWorkspace").toBool())
      continue;
    const auto context = contextFor(*pane);
    if (!context.hasEditors() || !context.profile)
      continue;
    const bool primary = context.key == key;
    const auto publishedSnap = snapshot(key);
    const bool sameDbCandidate = !primary && publishedSnap &&
        publishedSnap->database.compare(context.database, Qt::CaseInsensitive) == 0;
    const bool fallbackMatch = !primary && !context.schema.isEmpty() &&
        usesSchemaScopedFallback(context.profile->driver) &&
        key == quesail::metadataKey(*context.profile, context.database, {});
    if (refreshResult && refreshResult->superseded) {
      // Clear the wait indication without republishing obsolete metadata.
      if (primary)
        for (auto *editor : context.editors) editor->setCompletionMetadataPending(false);
      continue;
    }
    if (!primary && !fallbackMatch && !sameDbCandidate && !quesail::supportsRelatedMetadata(context.profile->driver))
      continue;
    if (primary && refreshResult && !context.sessionLocal) {
      for (auto *editor : context.editors) {
        editor->setProperty("metadataSyncError", refreshResult->error);
        editor->setMetadataSyncState(refreshResult->error.isEmpty()
                                         ? QString{}
                                         : "后台校验失败，将自动重试");
      }
    }
    updateEditorSnapshots(context);
  }
}

void MetadataController::editorChanged() {
  const auto *pane = currentPane();
  if (pane && contextFor(*pane).editors.contains(qobject_cast<SqlEditor *>(sender())))
    scheduleRefresh();
}

void MetadataController::onEditorRefreshRequested() {
  forceRefreshEditor(qobject_cast<SqlEditor *>(sender()));
}

bool MetadataController::forceRefreshContext(const Context &context) {
  if (!context.profile || !context.hasEditors())
    return false;
  const QString profileId = context.profile->id;
  manuallyDisconnectedProfiles_.remove(profileId);
  needsInteractiveAuthProfiles_.remove(profileId);
  authBlockedProfiles_.remove(profileId);
  profileRetryAt_.remove(profileId);
  profileFailures_.remove(profileId);
  if (auto it = cache_.find(context.key); it != cache_.end()) {
    it->retryAt = 0;
    it->failures = 0;
    it->lastError.clear();
  }
  quesail::recordMetadataTraceEvent(
      QStringLiteral("metadata.force_refresh"),
      QStringLiteral("key=%1 driver=%2 scope=%3")
          .arg(context.key.left(12), quesail::databaseKindKey(context.profile->driver),
               formatScopeDisplay(context.database, context.schema)));
  if (transactionOpen(profileId, context.database, true)) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=tx_open key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    return false;
  }
  if (!hasRequiredMetadataScope(*context.profile, context.database, context.schema)) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=missing_scope key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    return false;
  }
  auto prepared = *context.profile;
  prepared.database = context.database;
  if (!prepareProfileForMetadata(prepared, true)) {
    needsInteractiveAuthProfiles_.insert(profileId);
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=auth_required key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    return false;
  }
  if (service_.busy()) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=service_busy key=%1").arg(context.key.left(12)));
    scheduleRefresh();
    updateEditorSnapshots(context);
    return false;
  }
  const bool started = request(context, true, &prepared);
  updateEditorSnapshots(context);
  if (started && !context.sessionLocal)
    for (auto *editor : context.editors)
      editor->setMetadataSyncState(quesail::trText(QStringLiteral("正在同步元数据…")));
  return started;
}

bool MetadataController::forceRefreshCurrent() {
  auto *pane = currentPane();
  if (!pane || pane->property("closingWorkspace").toBool())
    return false;
  return forceRefreshContext(contextFor(*pane));
}

bool MetadataController::forceRefreshEditor(SqlEditor *editor) {
  if (!editor)
    return false;
  for (int i = 0; i < tabs_.count(); ++i) {
    auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i));
    if (!pane || pane->property("closingWorkspace").toBool())
      continue;
    const auto context = contextFor(*pane);
    if (context.editors.contains(editor))
      return forceRefreshContext(context);
  }
  return false;
}

bool MetadataController::forceRefreshScope(const QString &profileId, const QString &database,
                                           const QString &schema) {
  const auto prof = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                 [&](const auto &p) { return p.id == profileId; });
  if (prof == profiles_.cend() || quesail::isCommandDatabase(prof->driver))
    return false;
  Context ctx;
  ctx.profile = &*prof;
  ctx.database = quesail::metadataDatabase(*prof, database.isEmpty() ? prof->database : database);
  ctx.schema = schema;
  if (prof->driver == quesail::DatabaseKind::BigQuery && ctx.schema.isEmpty())
    ctx.schema = ctx.database.section(QLatin1Char('.'), 1, 1);
  ctx.key = quesail::metadataKey(*prof, ctx.database, ctx.schema);
  manuallyDisconnectedProfiles_.remove(profileId);
  needsInteractiveAuthProfiles_.remove(profileId);
  authBlockedProfiles_.remove(profileId);
  profileRetryAt_.remove(profileId);
  profileFailures_.remove(profileId);
  if (auto it = cache_.find(ctx.key); it != cache_.end()) { it->retryAt = 0; it->failures = 0; it->lastError.clear(); }
  const QString scopeLabel = formatScopeDisplay(ctx.database, ctx.schema);
  if (transactionOpen(profileId, ctx.database, true)) { if (explicitSyncCallback_) explicitSyncCallback_(scopeLabel, false, 0, quesail::trText(QStringLiteral("事务中暂不刷新元数据"))); return false; }
  if (!hasRequiredMetadataScope(*prof, ctx.database, ctx.schema)) return false;
  auto prepared = *prof; prepared.database = ctx.database;
  if (!prepareProfileForMetadata(prepared, true)) { needsInteractiveAuthProfiles_.insert(profileId); return false; }
  if (service_.busy()) { if (explicitSyncCallback_) explicitSyncCallback_(scopeLabel, false, 0, quesail::trText(QStringLiteral("当前有数据库操作正在执行，请稍后再试"))); return false; }
  const bool started = request(ctx, true, &prepared, true);
  refreshTabsForProfile(profileId);
  return started;
}

void MetadataController::scheduleRefresh() {
  if (autoRefresh_ && !refreshDelay_.isActive())
    refreshDelay_.start();
}

QStringList MetadataController::referencedDatabasesForSql(
    const QString &sql, quesail::DatabaseKind driver,
    const quesail::MetadataSnapshot &primarySnapshot) {
  if (!supportsCrossDatabaseMetadata(driver) || sql.isEmpty() || sql.size() > 256 * 1024)
    return {};
  const bool mysql = quesail::isMySqlFamily(driver);
  const bool foldUserDb = !mysql || !primarySnapshot.caseSensitive;
  QStringList known;
  QSet<QString> knownFolded, knownExact;
  auto addKnown = [&](const QString &name) {
    if (name.isEmpty()) return;
    if (!knownExact.contains(name)) { knownExact.insert(name); known.push_back(name); }
    knownFolded.insert(name.toLower());
  };
  for (const auto &obj : primarySnapshot.objects)
    if (obj.kind == QLatin1String("database")) addKnown(obj.name);
  if (mysql) addKnown(QStringLiteral("information_schema"));

  const auto matchKnown = [&](const QString &raw) -> QString {
    if (raw.isEmpty()) return {};
    const auto lower = raw.toLower();
    if (mysql && lower == QLatin1String("information_schema")) {
      for (const auto &name : known)
        if (name.compare(raw, Qt::CaseInsensitive) == 0) return name;
      return QStringLiteral("information_schema");
    }
    if (foldUserDb) {
      if (!knownFolded.contains(lower)) return {};
      for (const auto &name : known)
        if (name.compare(raw, Qt::CaseInsensitive) == 0) return name;
      return {};
    }
    return knownExact.contains(raw) ? raw : QString{};
  };

  const auto unquote = [](const QByteArray &token) -> QString {
    return unquoteSqlToken(token);
  };

  const auto utf8 = sql.toUtf8();
  const auto lexed = quesail::sql::lex(
      std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
      quesail::scriptDialect(driver));
  struct Tok { quesail::sql::TokenKind kind; QByteArray text; };
  QVector<Tok> toks;
  toks.reserve(int(lexed.tokens.size()));
  for (const auto &t : lexed.tokens) {
    if (t.kind == quesail::sql::TokenKind::Comment)
      continue;
    toks.push_back({t.kind, QByteArray(utf8.constData() + int(t.begin), int(t.end - t.begin))});
  }

  auto isName = [](quesail::sql::TokenKind k) {
    return k == quesail::sql::TokenKind::Word || k == quesail::sql::TokenKind::Identifier;
  };
  auto isDot = [](const Tok &t) {
    return t.kind == quesail::sql::TokenKind::Symbol && t.text == ".";
  };
  auto sameAsPrimary = [&](const QString &db) {
    if (mysql && db.compare(QLatin1String("information_schema"), Qt::CaseInsensitive) == 0 &&
        primarySnapshot.database.compare(QLatin1String("information_schema"), Qt::CaseInsensitive) == 0)
      return true;
    return foldUserDb ? db.compare(primarySnapshot.database, Qt::CaseInsensitive) == 0
                      : db == primarySnapshot.database;
  };

  QStringList result;
  QSet<QString> seen;
  auto pushCandidate = [&](const QByteArray &rawBytes) {
    if (result.size() >= 4) return;
    const QString matched = matchKnown(unquote(rawBytes));
    if (matched.isEmpty() || sameAsPrimary(matched)) return;
    const QString dedupKey = foldUserDb ? matched.toLower() : matched;
    if (!seen.contains(dedupKey)) { seen.insert(dedupKey); result.push_back(matched); }
  };

  for (int i = 0; i < toks.size() && result.size() < 4; ++i) {
    if (isName(toks[i].kind) && i + 1 < toks.size() && isDot(toks[i + 1]) &&
        (i == 0 || !isDot(toks[i - 1]))) {
      pushCandidate(toks[i].text);
    } else if (toks[i].kind == quesail::sql::TokenKind::Word &&
               toks[i].text.compare("USE", Qt::CaseInsensitive) == 0 &&
               i + 1 < toks.size() && isName(toks[i + 1].kind)) {
      pushCandidate(toks[i + 1].text);
    }
  }
  return result;
}

QVector<quesail::SystemMetadataScope> MetadataController::referencedSystemScopesForSql(
    const QString &sql, quesail::DatabaseKind driver,
    const QString &activeDatabase, const QString &activeSchema) {
  if (!quesail::supportsRelatedMetadata(driver) || sql.isEmpty() || sql.size() > 256 * 1024)
    return {};
  const auto available = quesail::systemMetadataScopesForDriver(driver);
  if (available.isEmpty()) return {};
  const bool mysql = quesail::isMySqlFamily(driver);
  const auto utf8 = sql.toUtf8();
  const auto lexed = quesail::sql::lex(
      std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
      quesail::scriptDialect(driver));
  struct Tok { quesail::sql::TokenKind kind; QByteArray text; };
  QVector<Tok> toks;
  toks.reserve(int(lexed.tokens.size()));
  for (const auto &t : lexed.tokens) {
    if (t.kind == quesail::sql::TokenKind::Comment) continue;
    toks.push_back({t.kind, QByteArray(utf8.constData() + int(t.begin), int(t.end - t.begin))});
  }
  const auto isName = [](quesail::sql::TokenKind k) {
    return k == quesail::sql::TokenKind::Word || k == quesail::sql::TokenKind::Identifier;
  };
  const auto isDot = [](const Tok &t) {
    return t.kind == quesail::sql::TokenKind::Symbol && t.text == ".";
  };

  QVector<quesail::SystemMetadataScope> result;
  QSet<QString> seen;
  const auto addScope = [&](const quesail::SystemMetadataScope &scope) {
    if (!scope.database.isEmpty() &&
        scope.database.compare(activeDatabase, Qt::CaseInsensitive) == 0 &&
        scope.schema.isEmpty())
      return;
    if (scope.database.isEmpty() && !scope.schema.isEmpty() &&
        scope.schema.compare(activeSchema, Qt::CaseInsensitive) == 0)
      return;
    const QString key = scope.database.toLower() + QLatin1Char('\x1f') + scope.schema.toLower();
    if (seen.contains(key)) return;
    seen.insert(key);
    result.push_back(scope);
  };
  const auto matchSystemScope = [&](const QString &name) -> std::optional<quesail::SystemMetadataScope> {
    for (const auto &scope : available) {
      if (mysql && !scope.database.isEmpty() &&
          scope.database.compare(name, Qt::CaseInsensitive) == 0)
        return scope;
      if (!scope.schema.isEmpty() && scope.schema.compare(name, Qt::CaseInsensitive) == 0)
        return scope;
    }
    return std::nullopt;
  };
  const bool allowUnqualifiedSys = driver == quesail::DatabaseKind::Dameng || quesail::usesOracleSql(driver);

  for (int i = 0; i < toks.size(); ++i) {
    if (!isName(toks[i].kind)) continue;
    const QString name = unquoteSqlToken(toks[i].text);
    if (name.isEmpty()) continue;
    if (i + 1 < toks.size() && isDot(toks[i + 1]) && (i == 0 || !isDot(toks[i - 1]))) {
      if (auto matched = matchSystemScope(name))
        addScope(*matched);
      continue;
    }
    if (mysql && toks[i].kind == quesail::sql::TokenKind::Word &&
        toks[i].text.compare("USE", Qt::CaseInsensitive) == 0 &&
        i + 1 < toks.size() && isName(toks[i + 1].kind)) {
      if (auto matched = matchSystemScope(unquoteSqlToken(toks[i + 1].text)))
        addScope(*matched);
      continue;
    }
    if (allowUnqualifiedSys && (i == 0 || !isDot(toks[i - 1])) &&
        quesail::isUnqualifiedSystemRelationName(driver, name)) {
      addScope({{}, QStringLiteral("SYS"), false, true});
    }
  }
  return result;
}

void MetadataController::ensureRelatedSnapshots(
    const Context &context, const quesail::MetadataSnapshot &primary) {
  if (!context.profile || !quesail::supportsRelatedMetadata(context.profile->driver) || service_.busy())
    return;
  QVector<quesail::SystemMetadataScope> candidates;
  QSet<QString> seen;
  const auto pushCandidate = [&](const quesail::SystemMetadataScope &scope) {
    const QString targetDb = scope.database.isEmpty() ? context.database : scope.database;
    const QString targetSchema = scope.schema;
    if (targetDb.compare(context.database, Qt::CaseInsensitive) == 0 &&
        targetSchema.compare(context.schema, Qt::CaseInsensitive) == 0)
      return;
    if (scope.database.isEmpty() && primaryCoversSchema(primary, targetSchema))
      return;
    const QString dedup = targetDb.toLower() + QLatin1Char('\x1f') + targetSchema.toLower();
    if (seen.contains(dedup)) return;
    seen.insert(dedup);
    candidates.push_back(scope);
  };
  for (const auto &scope : quesail::systemMetadataScopesForDriver(context.profile->driver)) {
    if (scope.preloadByDefault) pushCandidate(scope);
  }
  if (!context.editors.isEmpty() && context.editors.first()) {
    const QString sql = context.editors.first()->toPlainText();
    for (const auto &scope : referencedSystemScopesForSql(
             sql, context.profile->driver, context.database, context.schema)) {
      pushCandidate(scope);
    }
    for (const auto &db : referencedDatabasesForSql(sql, context.profile->driver, primary)) {
      pushCandidate({db, {}, false, false});
    }
  }
  const auto now = QDateTime::currentMSecsSinceEpoch();
  if (manuallyDisconnectedProfiles_.contains(context.profile->id) ||
      authBlockedProfiles_.contains(context.profile->id) ||
      profileRetryAt_.value(context.profile->id) > now)
    return;
  for (const auto &scope : candidates) {
    const QString targetDb = scope.database.isEmpty() ? context.database : scope.database;
    const bool isSys = quesail::isSystemMetadataScope(context.profile->driver, targetDb, scope.schema);
    if (!isSys && transactionOpen(context.profile->id, targetDb, true)) continue;
    Context refCtx;
    refCtx.profile = context.profile;
    refCtx.database = targetDb;
    refCtx.schema = scope.schema;
    refCtx.key = quesail::metadataKey(*context.profile, targetDb, scope.schema);
    const auto refEntry = cache_.constFind(refCtx.key);
    if (refEntry == cache_.cend()) {
      request(refCtx, false);
      return;
    }
    if (refEntry->retryAt <= now && !(refEntry->snapshot && refEntry->snapshot->usable(now))) {
      auto prepared = *context.profile;
      prepared.database = targetDb;
      if (prepareProfileForMetadata(prepared, false))
        request(refCtx, true, &prepared);
      return;
    }
  }
}

void MetadataController::refreshCurrent() {
  auto *pane = currentPane();
  if (!pane || pane->property("closingWorkspace").toBool())
    return;
  const auto context = contextFor(*pane);
  if (!context.hasEditors() || !context.profile)
    return;
  if (!autoRefresh_) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=auto_refresh_off key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    return;
  }
  if (pane->property("metadataKey").toString() != context.key) {
    updateContext(*pane);
    return;
  }
  if (transactionOpen(context.profile->id, context.database, true)) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=tx_open key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    return;
  }
  if (authBlockedProfiles_.contains(context.profile->id)) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=auth_blocked key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    if (!context.sessionLocal)
      for (auto *editor : context.editors)
        editor->setMetadataSyncState(QStringLiteral("认证失败，已暂停后台刷新"));
    return;
  }
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  if (profileRetryAt_.value(context.profile->id) > now) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=profile_backoff key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    return;
  }
  const auto entry = cache_.constFind(context.key);
  if (entry != cache_.cend()) {
    if (entry->retryAt > now) {
      recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                      QStringLiteral("reason=entry_backoff key=%1").arg(context.key.left(12)));
      updateEditorSnapshots(context);
      return;
    }
    if (entry->snapshot && entry->snapshot->usable()) {
      updateEditorSnapshots(context);
      if (!context.sessionLocal)
        for (auto *editor : context.editors)
          editor->setMetadataSyncState({});
      ensureRelatedSnapshots(context, *entry->snapshot);
      return;
    }
  }
  if (manuallyDisconnectedProfiles_.contains(context.profile->id)) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=manually_disconnected key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    if (!context.sessionLocal)
      for (auto *editor : context.editors)
        editor->setMetadataSyncState(quesail::trText(QStringLiteral("已断开连接（点击重连并校验）")));
    return;
  }
  if (!hasRequiredMetadataScope(*context.profile, context.database, context.schema)) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=missing_scope key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    return;
  }
  if (service_.busy()) {
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=service_busy key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    return;
  }
  auto prepared = *context.profile;
  prepared.database = context.database;
  if (!prepareProfileForMetadata(prepared, false)) {
    needsInteractiveAuthProfiles_.insert(context.profile->id);
    recordTraceOnce(context.key, QStringLiteral("metadata.refresh_skipped"),
                    QStringLiteral("reason=auth_required key=%1").arg(context.key.left(12)));
    updateEditorSnapshots(context);
    if (!context.sessionLocal)
      for (auto *editor : context.editors)
        editor->setMetadataSyncState(quesail::trText(QStringLiteral("需认证以校验对象（点击连接）")));
    return;
  }
  needsInteractiveAuthProfiles_.remove(context.profile->id);
  if (request(context, true, &prepared)) {
    updateEditorSnapshots(context);
    if (!context.sessionLocal)
      for (auto *editor : context.editors)
        editor->setMetadataSyncState(quesail::trText(QStringLiteral("正在同步元数据…")));
  }
}

QVector<quesail::MetadataSnapshotPtr> MetadataController::cachedSnapshots() const {
  QVector<quesail::MetadataSnapshotPtr> snapshots;
  snapshots.reserve(cache_.size());
  for (auto it = cache_.cbegin(); it != cache_.cend(); ++it) {
    if (it->snapshot)
      snapshots.push_back(it->snapshot);
  }
  return snapshots;
}

MetadataController::MemoryStats MetadataController::memoryStats() const {
  MemoryStats stats;
  for (auto it = cache_.cbegin(); it != cache_.cend(); ++it) {
    if (!it->snapshot)
      continue;
    ++stats.snapshotCount;
    stats.objectCount += int(it->snapshot->objects.size());
    for (const auto &obj : it->snapshot->objects)
      stats.columnCount += int(obj.columns.size() + obj.resultColumns.size());
    stats.estimatedBytes += snapshotBytes(*it->snapshot);
  }
  return stats;
}

QVector<MetadataController::ScopeSummary> MetadataController::scopeSummaries() const {
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  QVector<ScopeSummary> out;
  out.reserve(cache_.size());
  for (auto it = cache_.cbegin(); it != cache_.cend(); ++it) {
    if (!it->snapshot)
      continue;
    const auto &snap = *it->snapshot;
    ScopeSummary row;
    const auto prof = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                   [&](const auto &p) { return p.id == it->profileId; });
    row.connectionName = prof != profiles_.cend() ? prof->name : it->profileId;
    row.driverName = quesail::databaseKindName(snap.driver);
    row.database = snap.database;
    row.schema = snap.schema;
    row.objectCount = int(snap.objects.size());
    for (const auto &obj : snap.objects)
      row.columnCount += int(obj.columns.size() + obj.resultColumns.size());
    row.estimatedBytes = snapshotBytes(snap);
    row.usable = snap.usable(now);
    if (snap.refreshedMs > 0)
      row.remainingTtlSec = (snap.refreshedMs + snap.effectiveTtlMs() - now) / 1000;
    if (snap.invalidated)
      row.stateLabel = quesail::trText(QStringLiteral("已失效"));
    else if (!snap.verified)
      row.stateLabel = quesail::trText(QStringLiteral("待验证"));
    else if (row.usable)
      row.stateLabel = quesail::trText(QStringLiteral("有效"));
    else
      row.stateLabel = quesail::trText(QStringLiteral("已过期"));
    out.push_back(std::move(row));
  }
  std::sort(out.begin(), out.end(), [](const ScopeSummary &a, const ScopeSummary &b) {
    if (a.connectionName != b.connectionName)
      return a.connectionName.compare(b.connectionName, Qt::CaseInsensitive) < 0;
    if (a.database != b.database)
      return a.database.compare(b.database, Qt::CaseInsensitive) < 0;
    return a.schema.compare(b.schema, Qt::CaseInsensitive) < 0;
  });
  return out;
}

int MetadataController::clearMemoryCache() {
  const int count = int(cache_.size());
  cache_.clear();
  snapshotOrder_.clear();
  semanticGraph_.clear();
  for (int i = 0; i < tabs_.count(); ++i) {
    if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i))) {
      const auto context = contextFor(*pane);
      if (context.tablePane)
        context.tablePane->setBaseMetadataSnapshot({});
      for (auto *editor : context.editors) {
        if (!context.tablePane)
          editor->setMetadataSnapshot({});
        editor->setCompletionMetadataPending(false);
        editor->setMetadataSyncState({});
      }
    }
  }
  return count;
}
