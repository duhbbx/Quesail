#pragma once

#include "metadata_status.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/semantic_graph.hpp"
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <functional>

class QTabWidget;
class SqlEditor;
class TablePane;
class WorkspacePane;
namespace quesail {
class QueryService;
}

class MetadataController final : public QObject {
public:
  MetadataController(quesail::QueryService &, QTabWidget &,
                     const QVector<quesail::ConnectionProfile> &,
                     const QString &cachePath, bool autoRefresh);

  void updateContext(WorkspacePane &);
  using CredentialPreparer = std::function<bool(quesail::ConnectionProfile &, bool interactive)>;
  using ExplicitSyncCallback = std::function<void(const QString &scope, bool ok, int objectCount, const QString &error)>;
  void setCredentialPreparer(CredentialPreparer preparer);
  void setExplicitSyncCallback(ExplicitSyncCallback callback) { explicitSyncCallback_ = std::move(callback); }
  void markManuallyDisconnected(const QString &profileId);
  void clearManuallyDisconnected(const QString &profileId);
  bool isManuallyDisconnected(const QString &profileId) const;
  void clearAuthState(const QString &profileId);
  void setAutoRefreshEnabled(bool enabled);
  quesail::MetadataSnapshotPtr snapshot(const quesail::ConnectionProfile &,
                                        const QString &database,
                                        const QString &schema) const;
  quesail::MetadataSnapshotPtr assistantSnapshot(const quesail::ConnectionProfile &,
                                                  const QString &database, const QString &schema) const;
  quesail::SemanticGraph &semanticGraph() { return semanticGraph_; }
  const quesail::SemanticGraph &semanticGraph() const { return semanticGraph_; }
  QVector<quesail::MetadataSnapshotPtr> cachedSnapshots() const;
  bool requestAssistantObjects(const quesail::ConnectionProfile &, const QString &database, const QString &schema);
  void removeProfile(const QString &id);
  void invalidate(const QString &id, const QString &database);
  struct MemoryStats {
    int snapshotCount = 0;
    int objectCount = 0;
    int columnCount = 0;
    qint64 estimatedBytes = 0;
  };
  struct ScopeSummary {
    QString connectionName;
    QString driverName;
    QString database;
    QString schema;
    int objectCount = 0;
    int columnCount = 0;
    qint64 estimatedBytes = 0;
    QString stateLabel;
    qint64 remainingTtlSec = -1;
    bool usable = false;
  };
  MemoryStats memoryStats() const;
  QVector<ScopeSummary> scopeSummaries() const;
  bool forceRefreshCurrent();
  bool forceRefreshEditor(SqlEditor *editor);
  bool forceRefreshScope(const QString &profileId, const QString &database = {},
                         const QString &schema = {});
  int clearMemoryCache();
  static QStringList referencedDatabasesForSql(const QString &sql,
                                               quesail::DatabaseKind driver,
                                               const quesail::MetadataSnapshot &primarySnapshot);
  static QVector<quesail::SystemMetadataScope> referencedSystemScopesForSql(
      const QString &sql, quesail::DatabaseKind driver,
      const QString &activeDatabase, const QString &activeSchema);

private:
  struct Context {
    QVector<SqlEditor *> editors;
    TablePane *tablePane = nullptr;
    const quesail::ConnectionProfile *profile = nullptr;
    QString key, database, schema;
    bool sessionLocal = false;
    bool hasEditors() const { return !editors.isEmpty(); }
  };
  struct Request {
    QString key, profileId, database;
    bool refresh;
    bool explicitSync = false;
  };
  struct CacheEntry {
    QString profileId;
    quesail::MetadataSnapshotPtr snapshot;
    qint64 retryAt = 0;
    int failures = 0;
    QString lastError;
  };

  quesail::QueryService &service_;
  QTabWidget &tabs_;
  const QVector<quesail::ConnectionProfile> &profiles_;
  bool autoRefresh_;
  QTimer refreshDelay_, refreshTimer_;
  QHash<QString, Request> requests_;
  QHash<QString, CacheEntry> cache_;
  CredentialPreparer credentialPreparer_;
  ExplicitSyncCallback explicitSyncCallback_;
  QSet<QString> authBlockedProfiles_;
  QSet<QString> manuallyDisconnectedProfiles_;
  QSet<QString> needsInteractiveAuthProfiles_;
  QHash<QString, qint64> profileRetryAt_;
  QHash<QString, int> profileFailures_;
  QStringList snapshotOrder_;
  mutable QHash<QString, QString> lastTraceByScope_;
  quesail::SemanticGraph semanticGraph_;

  Context contextFor(const WorkspacePane &) const;
  quesail::MetadataSnapshotPtr snapshot(const QString &key) const;
  quesail::MetadataSnapshotPtr primarySnapshotForEditor(const Context &) const;
  MetadataAvailabilityInfo buildAvailability(const Context &, const quesail::MetadataSnapshotPtr &primary,
                                             bool exactUsable, bool pending) const;
  void recordTraceOnce(const QString &scopeKey, const QString &event, const QString &detail) const;
  bool forceRefreshContext(const Context &);
  WorkspacePane *currentPane() const;
  bool transactionOpen(const QString &id, const QString &database, bool includeExecuting = false) const;
  bool prepareProfileForMetadata(quesail::ConnectionProfile &profile, bool interactive) const;
  bool canAutoSyncWithoutPrompt(const quesail::ConnectionProfile &profile, const QString &database) const;
  bool request(const Context &, bool refresh, const quesail::ConnectionProfile *overrideProfile = nullptr, bool explicitSync = false);
  void onConnectionStatesChanged();
  void refreshTabsForProfile(const QString &profileId);
  void complete(const QString &requestId, const quesail::MetadataResult &);
  void evictSnapshots();
  void publish(const QString &key, const QString &profileId,
               const quesail::MetadataResult *refreshResult = nullptr);
  void updateEditorSnapshots(const Context &);
  void ensureRelatedSnapshots(const Context &, const quesail::MetadataSnapshot &primary);
  QVector<quesail::MetadataSnapshotPtr> relatedSnapshots(const Context &) const;
  void editorChanged();
  void onEditorRefreshRequested();
  void scheduleRefresh();
  void refreshCurrent();
};
