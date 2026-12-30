#pragma once
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "sql_document_snapshot.hpp"
#include <QHash>
#include <QObject>
#include <QTimer>
#include <atomic>
#include <functional>
struct EditorCompletionItem {
  QString label, insertText, detail, kind;
  int begin = 0, end = 0, cursor = 0, selection = 0;
  QString comment;
  bool expandSnippet = false;
};
struct EditorCompletionResult {
  QVector<EditorCompletionItem> items;
  bool explicitRequest = false;
  QString status;
  bool canUseMetadataRefresh = false;
};

struct EditorSignatureParameter {
  QString label;
  QString type;
  QString documentation;
  bool optional = false;
  bool variadic = false;
};
struct EditorSignatureItem {
  QString label;
  QString documentation;
  QString returnType;
  QVector<EditorSignatureParameter> parameters;
};
struct EditorSignatureHelp {
  QVector<EditorSignatureItem> signatures;
  int activeSignature = 0;
  int activeParameter = 0;
  int callBegin = 0;
  int callEnd = 0;
};
Q_DECLARE_METATYPE(EditorSignatureHelp)

enum class SearchCompletionScope {
  Auto,
  CommandJson,
  RestBody,
  QueryDsl,
  Mapping,
  Settings,
  Document
};

struct SearchCompletionContext {
  SearchCompletionScope scope = SearchCompletionScope::Auto;
  QString restPath;
  QStringList indices;
  QStringList fields;
  bool operator==(const SearchCompletionContext &other) const {
    return scope == other.scope && restPath == other.restPath &&
           indices == other.indices && fields == other.fields;
  }
  bool operator!=(const SearchCompletionContext &other) const { return !(*this == other); }
};
Q_DECLARE_METATYPE(EditorCompletionResult)
// One active task per editor, two worker threads globally; context/revision
// changes cancel old work. No drivers or live catalog calls are used here.
class SqlCompletionController final : public QObject {
  Q_OBJECT
public:
  enum class Activation { Automatic, ColumnList, Manual, ProjectionStar };
  using Read = std::function<std::pair<QString, int>()>;
  SqlCompletionController(Read, QObject *parent = nullptr);
  ~SqlCompletionController() override;
  void setContext(quesail::DatabaseKind, const QString &, const QString &, bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions = {});
  void setMetadataSnapshot(quesail::MetadataSnapshotPtr, QVector<quesail::MetadataSnapshotPtr> related);
  void setMetadataPending(bool pending);
  void invalidate();
  void noteEdit(int position, int removed, int added);
  void setRedisKeys(QVector<QByteArray> keys) { redisKeys_ = std::move(keys); invalidate(); }
  void setSearchCompletionContext(SearchCompletionContext context) {
    if (searchContext_ == context)
      return;
    const bool refresh = activeRequest_;
    const auto activation = activation_;
    searchContext_ = std::move(context);
    invalidate();
    if (refresh)
      request(activation);
  }
  void setSnippets(QVector<QPair<QString,QString>> items, QHash<QString, QString> abbreviations = {}) {
    snippets_ = std::move(items);
    abbreviations_ = std::move(abbreviations);
    invalidate();
  }
  void setScriptIncludeProvider(std::function<QStringList()> provider) {
    scriptIncludeProvider_ = std::move(provider);
  }
  void setAutoTriggerDelayMs(int ms);
  void setQualifyColumnsWithAlias(bool enabled);
  void setAutoTableAliasOptions(quesail::sql::compiler::AutoTableAliasMode mode,
                                quesail::sql::compiler::TableAliasStyle style,
                                bool useAs,
                                bool uppercase);
  void setSuggestSequenceNames(bool enabled);
  void setKeywordCase(quesail::sql::compiler::KeywordCase value);
  int autoTriggerDelayMs() const { return autoTriggerDelayMs_; }
  void setDocumentSnapshotProvider(std::function<SqlDocumentSnapshotPtr()> provider);
  using CachedCstProvider = std::function<std::pair<std::shared_ptr<const quesail::sql::cst::GreenNode>, std::string>()>;
  void setCachedCstProvider(CachedCstProvider provider) { cachedCstProvider_ = std::move(provider); }
  static bool isInsideCteColumnList(const QString &sql, int cursorOffset);
  static QString normalizeCteColumnInsertText(const QString &sql, int cursorOffset,
                                              const QString &insertText, const QString &itemKind);
  void request(Activation = Activation::Automatic);
  void requestSignatureHelp(bool immediate = false);
  void invalidateSignatureHelp();
signals:
  void ready(const EditorCompletionResult &);
  void signatureHelpReady(quint64 generation, const EditorSignatureHelp &);
  void metadataWaitingChanged(bool waiting);
  void cleared();

private:
  Read read_;
  std::function<SqlDocumentSnapshotPtr()> snapshotProvider_;
  CachedCstProvider cachedCstProvider_;
  std::function<QStringList()> scriptIncludeProvider_;
  QVector<QPair<QString,QString>> snippets_;
  QHash<QString, QString> abbreviations_;
  QTimer timer_, metadataDelay_, signatureTimer_;
  bool metadataPending_ = false, canRefresh_ = false, waitingVisible_ = false;
  void updateMetadataWait();
  quesail::DatabaseKind kind_ = quesail::DatabaseKind::Unknown;
  QString database_, schema_;
  QVector<QByteArray> redisKeys_;
  SearchCompletionContext searchContext_;
  quesail::MetadataSnapshotPtr metadata_;
  QVector<quesail::MetadataSnapshotPtr> related_;
  bool calciteExtensions_ = false;
  bool qualifyColumnsWithAlias_ = false;
  quesail::sql::compiler::AutoTableAliasMode autoTableAliasMode_ = quesail::sql::compiler::AutoTableAliasMode::Off;
  quesail::sql::compiler::TableAliasStyle tableAliasStyle_ = quesail::sql::compiler::TableAliasStyle::Initials;
  bool tableAliasUseAs_ = false;
  bool tableAliasUppercase_ = false;
  bool suggestSequenceNames_ = true;
  quesail::sql::compiler::KeywordCase keywordCase_ = quesail::sql::compiler::KeywordCase::Upper;
  quesail::sql::compiler::ServerVersionOptions serverVersions_;
  std::uint64_t generation_ = 0;
  std::uint64_t signatureGeneration_ = 0;
  bool signatureRequested_ = false;
  bool signatureRunning_ = false;
  void startSignatureHelp();
  bool running_ = false, requested_ = false, activeRequest_ = false;
  int autoTriggerDelayMs_ = 150;
  int insertionStart_ = 0, insertionEnd_ = 0;
  Activation activation_ = Activation::Automatic;
  std::shared_ptr<std::atomic_bool> cancel_;
  void start();
};
