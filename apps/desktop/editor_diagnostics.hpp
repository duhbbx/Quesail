#pragma once
#include "quesail/database_types.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/sql/compiler/catalog.hpp"
#include "sql_document_snapshot.hpp"
#include <QObject>
#include <QTimer>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

namespace quesail::sql::optimizer { class SqlQueryGraph; }
struct SqlTextEdit {
  int begin = 0, end = 0; // UTF-16 document positions, half-open
  QString replacement;
};
struct SqlQuickFix {
  QString id, title;
  bool isPreferred = false;
  QVector<SqlTextEdit> edits;
};
Q_DECLARE_METATYPE(SqlTextEdit)
Q_DECLARE_METATYPE(SqlQuickFix)

struct SqlEditorDiagnostic {
  int begin = 0, end = 0; // UTF-16 document positions, half-open
  QString message;
  bool error = true;
  bool metadata = false;
  bool safety = false;
  bool warning = false;
  quesail::sql::compiler::DiagnosticSeverity severity =
      quesail::sql::compiler::DiagnosticSeverity::Error;
  QString ruleId;
  QVector<SqlQuickFix> quickFixes;
};
// Advisory styling only. These spans never contribute errors, warnings,
// status counts or gutter marks. All positions are UTF-16 and half-open.
struct SqlUnreferencedOutput {
  int begin = 0, end = 0;
};
// Negative rows suppress lexical guesses for known non-catalog sources.
struct SqlNavigationReference {
  int begin = 0, end = 0, row = -1;
  bool indirect = false;
};
// Each reference points to the specific written declaration, not a name.
// Source expressions are highlighted but never trigger a group on click.
struct SqlAliasReference {
  int declaration = 0, declarationEnd = 0, begin = 0, end = 0;
  bool activate = false;
};
struct SqlCheckResult {
  QVector<SqlEditorDiagnostic> diagnostics;
  QString status;
  QVector<SqlUnreferencedOutput> unreferencedOutputs = {};
  QVector<SqlNavigationReference> navigation = {};
  QVector<SqlAliasReference> aliases = {};
  QVector<SqlQuickFix> quickFixes = {};
};
Q_DECLARE_METATYPE(SqlCheckResult)
QVector<SqlEditorDiagnostic> querySafetyMarks(const QVector<quesail::QuerySafetyFinding>&,
    const quesail::QuerySafetyPolicy&, bool live = false);

// Local compiler only: no driver, metadata connection or SQL execution.
SqlCheckResult checkEditorSql(const QString &, quesail::DatabaseKind,
                              const QString &database, const QString &schema,
                              const std::shared_ptr<std::atomic_bool> &cancel,
                              quesail::MetadataSnapshotPtr snapshot = {},
                              bool calciteExtensions=false, quesail::sql::compiler::ServerVersionOptions versions = {},
                              const QVector<quesail::MetadataSnapshotPtr> &related = {},
                              bool staticLint = true,
                              const QStringList &disabledLintRules = {},
                              SqlDocumentSnapshotPtr docSnapshot = {},
                              const QString &lintRuleConfigJson = {},
                              std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> queryGraph = {},
                              const quesail::SessionLanguageState &sessionLanguageState = {});
class SqlDiagnosticController final : public QObject {
  Q_OBJECT
public:
  static constexpr int maxLiveDiagnosticNestingDepth = 48;
  static int computeMaxSqlParenNestingDepth(const QString &sql, int stopAtDepth = 64, bool backslashEscape = true);

  SqlDiagnosticController(std::function<QString()> source, QObject *parent);
  ~SqlDiagnosticController() override;
  void setContext(quesail::DatabaseKind, const QString &database,
                  const QString &schema, bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions = {});
  void invalidate();
  void setSuspended(bool suspended);
  void setMetadataSnapshot(quesail::MetadataSnapshotPtr, QVector<quesail::MetadataSnapshotPtr> related = {});
  void setQuerySafetyPolicy(const quesail::QuerySafetyPolicy&);
  void setStaticLintEnabled(bool enabled);
  bool staticLintEnabled() const { return staticLintEnabled_; }
  void setDisabledLintRules(const QStringList &rules);
  QStringList disabledLintRules() const { return disabledLintRules_; }
  void setLintRuleConfigJson(const QString &json);
  QString lintRuleConfigJson() const { return lintRuleConfigJson_; }
  void setDocumentSnapshotProvider(std::function<SqlDocumentSnapshotPtr()> provider);
  void setQueryGraph(std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> graph);
  void setSessionLanguageState(const quesail::SessionLanguageState &state);
signals:
  void updated(const SqlCheckResult &);

private:
  void launch();
  std::function<QString()> source_;
  std::function<SqlDocumentSnapshotPtr()> snapshotProvider_;
  QTimer timer_, expiry_;
  void scheduleExpiry();
  quesail::MetadataSnapshotPtr snapshot_;
  QVector<quesail::MetadataSnapshotPtr> related_;
  quesail::DatabaseKind kind_ = quesail::DatabaseKind::Unknown;
  QString database_, schema_;
  bool calciteExtensions_ = false;
  quesail::sql::compiler::ServerVersionOptions serverVersions_;
  quesail::SessionLanguageState sessionLanguageState_;
  quint64 revision_ = 0;
  bool running_ = false;
  bool waiting_ = false;
  std::shared_ptr<std::atomic_bool> cancel_;
  std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> queryGraph_;
  bool suspended_ = false;
  bool staticLintEnabled_ = true;
  QStringList disabledLintRules_;
  QString lintRuleConfigJson_;
  quesail::QuerySafetyPolicy safety_;
};
