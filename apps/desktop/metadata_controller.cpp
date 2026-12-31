#include "metadata_controller.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/query_service.hpp"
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
      database.section(QLatin1Char('.'), 1, 1).isEmpty())
    return false;
  return true;
}

bool supportsCrossDatabaseMetadata(quesail::DatabaseKind kind) {
  using quesail::DatabaseKind;
  return quesail::isMySqlFamily(kind) || kind == DatabaseKind::SQLServer ||
         kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s;
}

bool primaryCoversSchema(const quesail::MetadataSnapshot &primary, const QString &schema) {
  if (!quesail::usesNativePostgres(primary.driver) || schema.isEmpty()) return false;
  for (const auto &obj : primary.objects) {
    if ((obj.kind == QLatin1String("table") || obj.kind == QLatin1String("view") ||
         obj.kind == QLatin1String("materializedView")) &&
        obj.schema.compare(schema, Qt::CaseInsensitive) == 0)
      return true;
  }
  return false;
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
          this, &MetadataController::scheduleRefresh);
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
  context.key = quesail::metadataKey(profile, context.database, schema);
  if (transactionOpen(profile.id, context.database, true))
    return false;
  if (std::any_of(requests_.cbegin(), requests_.cend(), [&](const auto &pending) { return pending.key == context.key; }))
    return true;
  if (authBlockedProfiles_.contains(profile.id))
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
  const bool localFile = quesail::isFileDatabase(profile.driver) && QFileInfo(context.database).isFile();
  return (localFile || service_.isConnected(profile.id)) && request(context, true);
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

void MetadataController::updateContext(WorkspacePane &pane) {
  const auto context = contextFor(pane);
  if (!context.hasEditors() || pane.property("closingWorkspace").toBool())
    return;
  if (dynamic_cast<QueryPane *>(&pane) || dynamic_cast<QuerySnippetPane *>(&pane) ||
      pane.metadataEditor().editor)
    for (auto *editor : context.editors)
      connect(editor, &QPlainTextEdit::textChanged, this,
              &MetadataController::editorChanged, Qt::UniqueConnection);
  if (pane.property("metadataKey").toString() != context.key)
    for (auto *editor : context.editors)
      editor->setMetadataSyncState({});
  pane.setProperty("metadataKey", context.key);
  updateEditorSnapshots(context);
  if (context.profile && !cache_.contains(context.key))
    request(context, false);
}

void MetadataController::updateEditorSnapshots(const Context &context) {
  const bool isolated = !context.profile || context.sessionLocal ||
                        transactionOpen(context.profile->id, context.database);
  // Editors can attach to a key after another tab started the read.
  const bool pending = !isolated && std::any_of(requests_.cbegin(), requests_.cend(),
      [&](const auto &request) { return request.key == context.key; });
  for (auto *editor : context.editors) {
    editor->setCompletionMetadataPending(pending);
    editor->setSemanticGraph(&semanticGraph_);
  }
  if (isolated) {
    if (context.tablePane)
      context.tablePane->setBaseMetadataSnapshot({});
    else
      for (auto *editor : context.editors)
        editor->setMetadataSnapshot({});
    return;
  }
  const auto primary = snapshot(context.key);
  const auto related = relatedSnapshots(context);
  if (context.tablePane) {
    context.tablePane->setBaseMetadataSnapshot(primary, related);
  } else {
    for (auto *editor : context.editors)
      editor->setMetadataSnapshot(primary, related);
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

bool MetadataController::request(const Context &context, bool refresh) {
  for (const auto &pending : requests_)
    if (pending.key == context.key)
      return false;
  const auto id = QUuid::createUuid().toString();
  using Policy = quesail::QueryService::MetadataRefreshPolicy;
  // Background metadata refreshes initiated by MetadataController are cache
  // syncs and TTL revalidations, not DDL mutations (real DDL calls
  // QueryService::invalidateMetadata directly). Avoid emitting
  // metadataInvalidated here so NavigationPane does not wipe and re-query
  // folder counts on every tab sync or TTL refresh.
  if (!service_.metadata(*context.profile, context.database, context.schema, id, refresh,
                         refresh ? Policy::Revalidate : Policy::Invalidate))
    return false;
  requests_.insert(id, {context.key, context.profile->id, context.database, refresh});
  if (!context.sessionLocal && !transactionOpen(context.profile->id, context.database))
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
    authBlockedProfiles_.remove(request.profileId);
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
  publish(request.key, request.profileId, request.refresh ? &result : nullptr);
}

void MetadataController::invalidate(const QString &id, const QString &database) {
  authBlockedProfiles_.remove(id);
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
    if (refreshResult && refreshResult->superseded) {
      // Clear the wait indication without republishing obsolete metadata.
      if (primary)
        for (auto *editor : context.editors) editor->setCompletionMetadataPending(false);
      continue;
    }
    if (!primary && !quesail::supportsRelatedMetadata(context.profile->driver))
      continue;
    if (primary && refreshResult) {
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
  if (authBlockedProfiles_.contains(context.profile->id) ||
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
      request(refCtx, true);
      return;
    }
  }
}

void MetadataController::refreshCurrent() {
  auto *pane = currentPane();
  if (!autoRefresh_ || !pane || pane->property("closingWorkspace").toBool())
    return;
  const auto context = contextFor(*pane);
  if (!context.hasEditors() || !context.profile)
    return;
  if (pane->property("metadataKey").toString() != context.key) {
    updateContext(*pane);
    return;
  }
  if (context.sessionLocal || transactionOpen(context.profile->id, context.database)) {
    updateEditorSnapshots(context);
    return;
  }
  if (transactionOpen(context.profile->id, context.database, true))
    return;
  if (authBlockedProfiles_.contains(context.profile->id)) {
    for (auto *editor : context.editors)
      editor->setMetadataSyncState(QStringLiteral("认证失败，已暂停后台刷新"));
    return;
  }
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  if (profileRetryAt_.value(context.profile->id) > now)
    return;
  const auto entry = cache_.constFind(context.key);
  if (entry != cache_.cend()) {
    if (entry->retryAt > now)
      return;
    if (entry->snapshot && entry->snapshot->usable()) {
      updateEditorSnapshots(context);
      for (auto *editor : context.editors)
        editor->setMetadataSyncState({});
      ensureRelatedSnapshots(context, *entry->snapshot);
      return;
    }
  }
  if (!service_.isConnected(context.profile->id)) {
    for (auto *editor : context.editors)
      editor->setMetadataSyncState("连接后自动校验对象");
    return;
  }
  if (!hasRequiredMetadataScope(*context.profile, context.database, context.schema))
    return;
  if (!service_.busy() && request(context, true))
    for (auto *editor : context.editors)
      editor->setMetadataSyncState("正在后台校验对象");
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
