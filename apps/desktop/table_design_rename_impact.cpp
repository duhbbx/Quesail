#include "table_design_rename_impact.hpp"

#include "message_dialog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/refactoring_migration.hpp"
#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/workspace_index_store.hpp"
#include "sql_refactoring_preview_dialog.hpp"
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>
#include <algorithm>
#include <map>

namespace quesail::desktop {

namespace {

constexpr qint64 kMaxLocalScriptPreviewBytes = 512 * 1024;

QString buildDbObjectUri(const quesail::MetadataSnapshot &meta,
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
  auto sorted = edits;
  std::sort(sorted.begin(), sorted.end(),
            [](const quesail::sql::compiler::TextEdit &a,
               const quesail::sql::compiler::TextEdit &b) {
              return a.range.begin != b.range.begin
                  ? a.range.begin > b.range.begin
                  : a.range.end > b.range.end;
            });
  for (const auto &e : sorted) {
    if (e.range.end <= after.size() && e.range.begin <= e.range.end)
      after.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  }
  return after;
}

std::string readLocalScriptFile(const QString &uri) {
  const QUrl url(uri);
  if (!url.isLocalFile())
    return {};
  const QString path = url.toLocalFile();
  if (path.isEmpty())
    return {};
  QFile file(path);
  if (!file.exists() || file.size() <= 0 || file.size() > kMaxLocalScriptPreviewBytes)
    return {};
  if (!file.open(QIODevice::ReadOnly))
    return {};
  const QByteArray raw = file.read(kMaxLocalScriptPreviewBytes);
  return std::string(raw.constData(), std::size_t(raw.size()));
}

quesail::sql::compiler::WorkspaceDocKind externalImpactDocKind(
    quesail::ColumnChangeImpactKind kind) {
  using K = quesail::ColumnChangeImpactKind;
  using DK = quesail::sql::compiler::WorkspaceDocKind;
  switch (kind) {
  case K::ExternalView:
    return DK::DatabaseView;
  case K::Trigger:
    return DK::DatabaseTrigger;
  default:
    return DK::DatabaseRoutine;
  }
}

std::string externalImpactObjectKind(quesail::ColumnChangeImpactKind kind) {
  using K = quesail::ColumnChangeImpactKind;
  switch (kind) {
  case K::ExternalView: return "view";
  case K::Trigger: return "trigger";
  case K::ExternalForeignKey:
  case K::ForeignKey: return "foreign_key";
  default: return "table";
  }
}

} // namespace

quesail::sql::compiler::RefactoringPlan buildTableDesignCrossObjectPlan(
    const TableDesignCrossObjectInput &input) {
  using namespace quesail::sql::compiler;

  RefactoringPlan plan;
  plan.kind = RefactoringKind::SafeRenameSymbol;
  plan.id = "refactor.table_design_cross_object_impact";
  plan.title = quesail::trText(QStringLiteral("表字段跨对象影响预览")).toStdString();

  const auto changes = quesail::detectTableColumnChanges(
      input.profile.driver, input.before, input.after);
  if (changes.isEmpty())
    return plan;

  const auto versions = quesail::compilerServerVersions(input.profile);
  const auto profileOpt = quesail::compilerProfileFor(input.profile.driver, versions);
  const Dialect dialect = profileOpt ? profileOpt->dialect : Dialect::PostgreSQL;
  LanguageOptions lang;
  if (profileOpt) lang.extension = profileOpt->extension;
  if (input.profile.driver == quesail::DatabaseKind::SQLite)
    quesail::configureSqliteCompiler(lang);
  lang.setServerVersions(versions);
  const QString effectiveDb = !input.before.node.database.isEmpty()
                                  ? input.before.node.database
                                  : (input.metadata ? input.metadata->database : QString{});
  const QString effectiveSchema = !input.before.node.schema.isEmpty()
                                      ? input.before.node.schema
                                      : (input.metadata ? input.metadata->schema : QString{});
  const QString tableName = input.before.node.object;

  SqlWorkspaceStubIndex wsIndex;
  const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  if (!cacheDir.isEmpty() && !input.profile.id.isEmpty()) {
    const QString storePath = quesail::WorkspaceIndexSqliteStore::defaultPath(
        cacheDir, input.profile.id + QLatin1Char('|') + effectiveDb);
    if (QFileInfo::exists(storePath))
      quesail::WorkspaceIndexSqliteStore(storePath).load(wsIndex);
  }
  if (input.metadata) {
    quesail::ingestMetadataObjectsIntoWorkspaceIndex(
        wsIndex, input.metadata, dialect, input.profile.id, lang);
  }

  quesail::MetadataCatalog catalog(input.metadata);
  const NameResolutionContext nameCtx{
      effectiveDb.toStdString(), effectiveSchema.toStdString(), dialect};

  std::map<std::string, RefactoringAffectedTarget> targetMap;
  std::map<std::string, std::vector<TextEdit>> editsByUri;
  QHash<QString, QString> metadataDefs;
  if (input.metadata) {
    for (const auto &obj : input.metadata->objects) {
      if (!obj.definition.trimmed().isEmpty())
        metadataDefs.insert(buildDbObjectUri(*input.metadata, obj), obj.definition);
    }
  }

  auto ensureTarget = [&](const std::string &uri,
                          WorkspaceDocKind fallbackKind = WorkspaceDocKind::ScriptFile,
                          const std::string &fallbackSchema = {},
                          const std::string &fallbackName = {},
                          const std::string &fallbackObjKind = {}) -> RefactoringAffectedTarget & {
    auto &t = targetMap[uri];
    if (t.uri.empty()) {
      t.uri = uri;
      t.docKind = fallbackKind;
      WorkspaceStubRecord rec;
      if (wsIndex.getRecord(uri, rec)) {
        t.docKind = rec.docKind;
        t.schemaName = rec.metadata.schemaName;
        t.objectName = rec.metadata.objectName;
        t.objectKind = rec.metadata.objectKind;
      }
      if (t.schemaName.empty()) t.schemaName = fallbackSchema;
      if (t.objectName.empty()) {
        if (!fallbackName.empty()) {
          t.objectName = fallbackName;
        } else {
          const auto slash = uri.rfind('/');
          t.objectName = (slash != std::string::npos) ? uri.substr(slash + 1) : uri;
        }
      }
      if (t.objectKind.empty()) t.objectKind = fallbackObjKind;
    }
    return t;
  };

  QSet<QString> seenStepStatements;
  std::size_t nextStepOrder = 1;
  bool anyBlocking = false;

  for (const auto &change : changes) {
    SchemaMigrationRequest migReq;
    migReq.dialect = dialect;
    migReq.extension = lang.extension;
    migReq.kind = change.dropped ? SchemaMigrationKind::DropColumn
                                 : SchemaMigrationKind::RenameColumn;
    migReq.schemaName = effectiveSchema.toStdString();
    migReq.tableName = tableName.toStdString();
    migReq.columnName = change.oldName.toStdString();
    migReq.newName = change.dropped ? std::string{} : change.newName.toStdString();
    migReq.wrapInTransaction = true;
    migReq.includeDependentViewDrafts = true;
    migReq.emitExecutableCascadeDdl = true;

    const auto migPlan = planSchemaMigration(
        migReq, input.metadata ? &catalog : nullptr, &wsIndex, nameCtx);

    if (!migPlan.migrationSql.empty())
      plan.ddlStatements.push_back(migPlan.migrationSql);

    for (const auto &b : migPlan.blockingErrors) {
      anyBlocking = true;
      plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                "refactor.migration_blocked", b, {}, {}});
    }
    for (const auto &w : migPlan.warnings) {
      plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                "refactor.migration_warning", w, {}, {}});
    }

    for (const auto &st : migPlan.orderedSteps) {
      const QString stmtKey = QString::fromStdString(st.objectKind + "|" + st.objectName + "|" + st.statement);
      if (!seenStepStatements.contains(stmtKey)) {
        seenStepStatements.insert(stmtKey);
        MigrationStep ordered = st;
        ordered.order = nextStepOrder++;
        plan.orderedMigrationSteps.push_back(std::move(ordered));
      }
      if (!st.uri.empty()) {
        auto &target = ensureTarget(st.uri, WorkspaceDocKind::DatabaseView,
                                    effectiveSchema.toStdString(), st.objectName, st.objectKind);
        if (st.severity == MigrationConflictSeverity::Blocking) {
          target.hasBlockingConflict = true;
          anyBlocking = true;
        } else if (st.severity == MigrationConflictSeverity::Warning) {
          target.hasWarning = true;
        }
      }
    }

    const auto impact = wsIndex.analyzeImpact(tableName.toStdString(),
                                              change.oldName.toStdString());
    for (const auto &hit : impact.hits) {
      auto &target = ensureTarget(hit.uri, hit.docKind, {}, {}, {});
      if (change.dropped && (hit.docKind == WorkspaceDocKind::DatabaseView ||
                             hit.docKind == WorkspaceDocKind::DatabaseRoutine ||
                             hit.docKind == WorkspaceDocKind::DatabaseTrigger)) {
        target.hasBlockingConflict = true;
        anyBlocking = true;
      }
    }

    if (!change.dropped && !change.newName.isEmpty()) {
      const auto renPlan = wsIndex.computeWorkspaceColumnRename(
          tableName.toStdString(),
          change.oldName.toStdString(),
          change.newName.toStdString());
      for (const auto &fe : renPlan.fileEdits) {
        auto &dst = editsByUri[fe.uri];
        dst.insert(dst.end(), fe.edits.begin(), fe.edits.end());
        auto &target = ensureTarget(fe.uri, WorkspaceDocKind::ScriptFile);
        target.editCount += fe.edits.size();
      }
      for (const auto &c : renPlan.conflicts) {
        plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                  "refactor.name_collision", c, {}, {}});
      }
    }
  }

  for (const auto &ext : input.externalDependents) {
    if (ext.kind != quesail::ColumnChangeImpactKind::ExternalView &&
        ext.kind != quesail::ColumnChangeImpactKind::ExternalForeignKey &&
        ext.kind != quesail::ColumnChangeImpactKind::Trigger) {
      continue;
    }
    const QString objSchema = ext.ownerSchema.isEmpty() ? effectiveSchema : ext.ownerSchema;
    const QString objKind = QString::fromStdString(externalImpactObjectKind(ext.kind));
    const QString syntheticUri = QStringLiteral("db://%1/%2/%3/%4/%5")
                                     .arg(input.profile.id, effectiveDb, objSchema,
                                          objKind, ext.objectName);
    auto &target = ensureTarget(syntheticUri.toStdString(),
                                externalImpactDocKind(ext.kind),
                                objSchema.toStdString(),
                                ext.objectName.toStdString(),
                                objKind.toStdString());
    if (ext.action == quesail::ColumnChangeImpactAction::ManualReviewRequired)
      target.hasWarning = true;
  }

  for (const auto &kv : editsByUri) {
    RefactoringFileEdit fe;
    fe.uri = kv.first;
    fe.edits = kv.second;
    const QString qUri = QString::fromStdString(kv.first);
    std::string before;
    if (const auto metaIt = metadataDefs.constFind(qUri); metaIt != metadataDefs.constEnd())
      before = metaIt.value().toUtf8().toStdString();
    else if (qUri.startsWith(QLatin1String("file://")))
      before = readLocalScriptFile(qUri);
    if (!before.empty()) {
      fe.previewAfter = applyByteEdits(before, fe.edits);
      fe.previewBefore = std::move(before);
    }
    plan.fileEdits.push_back(std::move(fe));
  }

  for (auto &kv : targetMap) {
    switch (kv.second.docKind) {
    case WorkspaceDocKind::ScriptFile: ++plan.impactSummary.scriptFileCount; break;
    case WorkspaceDocKind::QueryTab: ++plan.impactSummary.queryTabCount; break;
    case WorkspaceDocKind::DatabaseView: ++plan.impactSummary.viewCount; break;
    case WorkspaceDocKind::DatabaseRoutine: ++plan.impactSummary.routineCount; break;
    case WorkspaceDocKind::DatabaseTrigger: ++plan.impactSummary.triggerCount; break;
    }
    plan.affectedTargets.push_back(std::move(kv.second));
  }

  plan.applicable = !plan.affectedTargets.empty() || !plan.orderedMigrationSteps.empty() ||
                    !plan.ddlStatements.empty() || !plan.conflicts.empty();
  plan.safeToApply = !anyBlocking;
  return plan;
}

bool hasTableDesignCrossObjectImpact(
    const quesail::sql::compiler::RefactoringPlan &plan) {
  if (!plan.affectedTargets.empty() || !plan.fileEdits.empty() ||
      !plan.conflicts.empty()) {
    return true;
  }
  for (const auto &step : plan.orderedMigrationSteps) {
    if (!step.uri.empty() || step.objectKind != "table" ||
        step.severity != quesail::sql::compiler::MigrationConflictSeverity::Safe) {
      return true;
    }
  }
  return false;
}

bool previewTableDesignCrossObjectImpact(
    QWidget *parent,
    const TableDesignCrossObjectInput &input,
    bool showEmptyNotice) {
  const auto changes = quesail::detectTableColumnChanges(
      input.profile.driver, input.before, input.after);
  if (changes.isEmpty()) {
    if (showEmptyNotice) {
      quesail::ui::MessageDialog::information(
          parent,
          quesail::trText(QStringLiteral("跨对象影响预览")),
          quesail::trText(QStringLiteral("当前未检测到字段重命名或删除变更。")));
    }
    return false;
  }

  const auto plan = buildTableDesignCrossObjectPlan(input);
  if (!hasTableDesignCrossObjectImpact(plan)) {
    if (showEmptyNotice) {
      quesail::ui::MessageDialog::information(
          parent,
          quesail::trText(QStringLiteral("跨对象影响预览")),
          quesail::trText(QStringLiteral("未在本地 SQL 脚本或已缓存数据库对象中发现引用受影响字段的对象。")));
    }
    return false;
  }

  SqlRefactoringPreviewDialog dlg(plan, parent);
  return dlg.exec() == QDialog::Accepted;
}

} // namespace quesail::desktop
