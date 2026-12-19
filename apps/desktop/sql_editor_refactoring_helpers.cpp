#include "sql_editor_refactoring_helpers.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/workspace_index_store.hpp"
#include "sql_i18n_adapter.hpp"
#include "sql_workspace_usages_dialog.hpp"
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMenu>
#include <QStandardPaths>
#include <QUrl>
#include <algorithm>

namespace quesail::desktop {

namespace {

constexpr qint64 kMaxPreviewScriptBytes = 512 * 1024;

QString buildMetadataObjectUri(const quesail::MetadataSnapshot &meta,
                               const quesail::MetadataObject &obj) {
  const QString kindLower = obj.kind.trimmed().toLower();
  const QString effectiveDb = obj.database.isEmpty() ? meta.database : obj.database;
  const QString effectiveSchema = obj.schema.isEmpty() ? meta.schema : obj.schema;
  return QStringLiteral("db://%1/%2/%3/%4/%5")
      .arg(meta.profileId, effectiveDb, effectiveSchema, kindLower, obj.name);
}

std::string applyByteEdits(const std::string &before,
                           const std::vector<quesail::sql::compiler::TextEdit> &edits) {
  std::string after = before;
  auto sortedEdits = edits;
  std::sort(sortedEdits.begin(), sortedEdits.end(),
            [](const quesail::sql::compiler::TextEdit &a,
               const quesail::sql::compiler::TextEdit &b) {
              return a.range.begin != b.range.begin
                  ? a.range.begin > b.range.begin
                  : a.range.end > b.range.end;
            });
  for (const auto &e : sortedEdits) {
    if (e.range.end <= after.size() && e.range.begin <= e.range.end)
      after.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  }
  return after;
}

std::string readLocalPreviewFile(const QString &uri) {
  const QUrl url(uri);
  if (!url.isLocalFile())
    return {};
  const QString localPath = url.toLocalFile();
  if (localPath.isEmpty())
    return {};
  QFile file(localPath);
  if (!file.exists() || file.size() <= 0 || file.size() > kMaxPreviewScriptBytes)
    return {};
  if (!file.open(QIODevice::ReadOnly))
    return {};
  const QByteArray raw = file.read(kMaxPreviewScriptBytes);
  return std::string(raw.constData(), std::size_t(raw.size()));
}

} // namespace

void populateSqlRefactoringMenu(
    QMenu &menu,
    QObject *parent,
    const std::function<void(quesail::sql::compiler::RefactoringKind)> &onTrigger) {
  using RK = quesail::sql::compiler::RefactoringKind;
  using Icon = quesail::ui::QuickActionIcon;
  auto addItem = [&](const QString &label, RK kind) {
    quesail::ui::addIconAction(menu, Icon::Edit, label, parent,
                               [onTrigger, kind] { onTrigger(kind); });
  };

  addItem(quesail::trText(QStringLiteral("提取为 CTE")), RK::ExtractCte);
  addItem(quesail::trText(QStringLiteral("内联 CTE")), RK::InlineCte);
  addItem(quesail::trText(QStringLiteral("子查询转为 CTE")), RK::SubqueryToCte);
  addItem(quesail::trText(QStringLiteral("CTE 转为子查询")), RK::CteToSubquery);
  menu.addSeparator();
  addItem(quesail::trText(QStringLiteral("补全所有列限定符")), RK::QualifyColumns);
  addItem(quesail::trText(QStringLiteral("展开 SELECT *")), RK::ExpandSelectStar);
  addItem(quesail::trText(QStringLiteral("隐式连接转显式 JOIN")), RK::ImplicitJoinToExplicitJoin);
  addItem(quesail::trText(QStringLiteral("IN 子查询转 EXISTS")), RK::InToExists);
  addItem(quesail::trText(QStringLiteral("提取公共条件")), RK::ExtractCommonPredicate);
  menu.addSeparator();
  addItem(quesail::trText(QStringLiteral("安全重命名符号")), RK::SafeRenameSymbol);
}

QString localizeRefactoringTitle(const QString &id, const QString &rawTitle) {
  if (id == QLatin1String("refactor.subquery_to_cte"))
    return quesail::trText(QStringLiteral("子查询转为 CTE"));
  if (id == QLatin1String("refactor.cte_to_subquery"))
    return quesail::trText(QStringLiteral("CTE 转为子查询"));
  if (id == QLatin1String("refactor.expand_select_star"))
    return quesail::trText(QStringLiteral("展开 SELECT *"));
  if (id == QLatin1String("refactor.extract_common_predicate"))
    return quesail::trText(QStringLiteral("提取公共条件"));
  return localizeSqlQuickFixTitle(id, rawTitle);
}

RefactoringWorkspaceHydrationResult hydrateRefactoringWorkspaceIndex(
    quesail::sql::compiler::SqlWorkspaceStubIndex &wsIndex,
    const QVector<WorkspaceSqlDocument> &wsDocs,
    const SqlEditor *currentEditor,
    const quesail::MetadataSnapshotPtr &metadata,
    quesail::sql::compiler::Dialect dialect,
    const quesail::sql::compiler::LanguageOptions &lang,
    const QString &database,
    bool includePersistedAndLiveObjects) {
  RefactoringWorkspaceHydrationResult result;

  if (includePersistedAndLiveObjects) {
    const QString effectiveDb =
        !database.isEmpty() ? database : (metadata ? metadata->database : QString{});
    const QString profileId = metadata ? metadata->profileId : QString{};
    const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (!cacheDir.isEmpty() && !profileId.isEmpty()) {
      const QString storePath = quesail::WorkspaceIndexSqliteStore::defaultPath(
          cacheDir, profileId + QLatin1Char('|') + effectiveDb);
      if (QFileInfo::exists(storePath)) {
        quesail::WorkspaceIndexSqliteStore(storePath).load(wsIndex);
        if (wsIndex.documentCount() > 0)
          result.hasWorkspace = true;
      }
    }
    if (metadata) {
      const int ingested = quesail::ingestMetadataObjectsIntoWorkspaceIndex(
          wsIndex, metadata, dialect, profileId, lang);
      if (ingested > 0)
        result.hasWorkspace = true;
    }
  }

  for (int i = 0; i < wsDocs.size(); ++i) {
    const auto &doc = wsDocs[i];
    if (doc.uri.isEmpty())
      continue;
    result.wsDocIndexByUri.insert(doc.uri, i);
    const QByteArray docBytes = doc.sql.toUtf8();
    wsIndex.upsertDocument(
        doc.uri.toStdString(), doc.kind, doc.dialect,
        std::string_view(docBytes.constData(), std::size_t(docBytes.size())),
        doc.language);
    if (doc.editor == currentEditor)
      result.currentUri = doc.uri;
    result.hasWorkspace = true;
  }

  return result;
}

void populateRefactoringFilePreviews(
    quesail::sql::compiler::RefactoringPlan &plan,
    const QString &currentUri,
    const QVector<WorkspaceSqlDocument> &wsDocs,
    const QHash<QString, int> &wsDocIndexByUri,
    const quesail::MetadataSnapshotPtr &metadata) {
  QHash<QString, QString> metadataDefByUri;
  if (metadata) {
    for (const auto &obj : metadata->objects) {
      if (obj.definition.trimmed().isEmpty())
        continue;
      metadataDefByUri.insert(buildMetadataObjectUri(*metadata, obj), obj.definition);
    }
  }

  const std::string currentUriStd = currentUri.toStdString();
  for (auto &fe : plan.fileEdits) {
    if (fe.uri == currentUriStd || !fe.previewBefore.empty())
      continue;
    const QString feUri = QString::fromStdString(fe.uri);
    std::string before;
    const int idx = wsDocIndexByUri.value(feUri, -1);
    if (idx >= 0 && idx < wsDocs.size()) {
      before = wsDocs[idx].sql.toUtf8().toStdString();
    } else if (const auto metaIt = metadataDefByUri.constFind(feUri);
               metaIt != metadataDefByUri.constEnd()) {
      before = metaIt.value().toUtf8().toStdString();
    } else if (feUri.startsWith(QLatin1String("file://"))) {
      before = readLocalPreviewFile(feUri);
    }
    if (before.empty())
      continue;
    fe.previewAfter = applyByteEdits(before, fe.edits);
    fe.previewBefore = std::move(before);
  }
}

} // namespace quesail::desktop
