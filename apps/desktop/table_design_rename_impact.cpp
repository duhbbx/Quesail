#include "table_design_rename_impact.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/i18n.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/repo_lineage_coordinator.hpp"
#include "quesail/semantic_graph.hpp"
#include "quesail/semantic_graph_queries.hpp"
#include "semantic_graph_workspace_indexer.hpp"
#include "quesail/sql/compiler/refactoring_migration.hpp"
#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/workspace_index_store.hpp"
#include "sql_refactoring_preview_dialog.hpp"
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPalette>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QVBoxLayout>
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
  if (kind == K::ExternalView)
    return DK::DatabaseView;
  if (kind == K::Trigger)
    return DK::DatabaseTrigger;
  if (kind == K::WorkspaceScript)
    return DK::ScriptFile;
  return DK::DatabaseRoutine;
}

std::string externalImpactObjectKind(quesail::ColumnChangeImpactKind kind) {
  using K = quesail::ColumnChangeImpactKind;
  static constexpr struct { K kind; const char *name; } kTable[] = {
      {K::ExternalView, "view"},
      {K::Trigger, "trigger"},
      {K::ExternalForeignKey, "foreign_key"},
      {K::ForeignKey, "foreign_key"},
      {K::ExternalRoutine, "routine"},
      {K::WorkspaceScript, "script"},
  };
  for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
    if (kTable[i].kind == kind)
      return kTable[i].name;
  }
  return "table";
}

QString semanticDisplayName(const quesail::EntityId &id) {
  if (id.kind == quesail::EntityKind::Script)
    return id.name;
  return id.schema.isEmpty() ? id.name : (id.schema + QLatin1Char('.') + id.name);
}

quesail::ComplianceRiskLevel toComplianceRisk(quesail::GovernanceSensitivity level) {
  if (level == quesail::GovernanceSensitivity::Critical)
    return quesail::ComplianceRiskLevel::Critical;
  if (level == quesail::GovernanceSensitivity::High)
    return quesail::ComplianceRiskLevel::High;
  if (level == quesail::GovernanceSensitivity::Medium)
    return quesail::ComplianceRiskLevel::Medium;
  return quesail::ComplianceRiskLevel::Low;
}

struct LineageColumnChangeItem {
  QString oldName;
  QString newName;
  quesail::sql::compiler::ColumnSchemaChangeKind kind =
      quesail::sql::compiler::ColumnSchemaChangeKind::Rename;
};

bool isLikelyNarrowedColumnType(const QString &beforeType, const QString &afterType) {
  const QString bNorm = beforeType.trimmed().toUpper();
  const QString aNorm = afterType.trimmed().toUpper();
  if (bNorm.isEmpty() || aNorm.isEmpty() || bNorm == aNorm)
    return false;
  const QRegularExpression re(QStringLiteral("^([A-Z0-9_ ]+)\\s*(?:\\(\\s*(\\d+)(?:\\s*,\\s*(\\d+))?\\s*\\))?"));
  const auto mb = re.match(bNorm);
  const auto ma = re.match(aNorm);
  if (!mb.hasMatch() || !ma.hasMatch())
    return false;
  const QString bBase = mb.captured(1).trimmed();
  const QString aBase = ma.captured(1).trimmed();
  if (bBase == aBase && !mb.captured(2).isEmpty() && !ma.captured(2).isEmpty()) {
    const int bLen = mb.captured(2).toInt();
    const int aLen = ma.captured(2).toInt();
    if (aLen < bLen)
      return true;
    if (!mb.captured(3).isEmpty() && !ma.captured(3).isEmpty() &&
        ma.captured(3).toInt() < mb.captured(3).toInt()) {
      return true;
    }
    return false;
  }
  if ((bBase == QLatin1String("BIGINT") && (aBase == QLatin1String("INT") || aBase == QLatin1String("INTEGER") || aBase == QLatin1String("SMALLINT"))) ||
      ((bBase == QLatin1String("INT") || bBase == QLatin1String("INTEGER")) && aBase == QLatin1String("SMALLINT")) ||
      (bBase == QLatin1String("TEXT") && aBase.startsWith(QLatin1String("VARCHAR"))) ||
      (bBase == QLatin1String("DOUBLE") && aBase == QLatin1String("FLOAT"))) {
    return true;
  }
  return false;
}

QVector<LineageColumnChangeItem> detectLineageColumnChanges(
    const TableDesignCrossObjectInput &input) {
  using CK = quesail::sql::compiler::ColumnSchemaChangeKind;
  QVector<LineageColumnChangeItem> out;
  const auto changes = quesail::detectTableColumnChanges(
      input.profile.driver, input.before, input.after);
  for (int i = 0; i < int(changes.size()); ++i) {
    const auto &c = changes.at(i);
    LineageColumnChangeItem item;
    item.oldName = c.oldName;
    item.newName = c.newName;
    item.kind = c.dropped ? CK::Drop : CK::Rename;
    out.append(item);
  }
  QHash<QString, QString> beforeTypes;
  for (int i = 0; i < int(input.before.columns.size()); ++i) {
    const auto &col = input.before.columns.at(i);
    beforeTypes.insert(col.name.trimmed().toLower(), col.type);
  }
  for (int i = 0; i < int(input.after.columns.size()); ++i) {
    const auto &col = input.after.columns.at(i);
    const QString lookupKey = (!col.originalName.isEmpty() ? col.originalName : col.name).trimmed().toLower();
    if (!beforeTypes.contains(lookupKey))
      continue;
    if (isLikelyNarrowedColumnType(beforeTypes.value(lookupKey), col.type)) {
      bool alreadyListed = false;
      for (int j = 0; j < int(out.size()); ++j) {
        if (out.at(j).oldName.compare(col.originalName.isEmpty() ? col.name : col.originalName, Qt::CaseInsensitive) == 0 &&
            out.at(j).kind != CK::NarrowTypeOrLength) {
          alreadyListed = true;
          break;
        }
      }
      if (!alreadyListed) {
        LineageColumnChangeItem item;
        item.oldName = col.originalName.isEmpty() ? col.name : col.originalName;
        item.newName = col.name;
        item.kind = CK::NarrowTypeOrLength;
        out.append(item);
      }
    }
  }
  return out;
}

bool hasOnDiskFileEdits(const quesail::sql::compiler::WorkspaceRenamePlan &plan) {
  if (!plan.ok || plan.hasConflicts())
    return false;
  for (const auto &fe : plan.fileEdits) {
    const QString uri = QString::fromStdString(fe.uri);
    if (uri.startsWith(QLatin1String("file://")) || !uri.contains(QLatin1String("://")))
      return true;
  }
  return false;
}

QString formatImpactPathChain(const quesail::sql::compiler::ColumnImpactPath &path) {
  QStringList parts;
  for (const auto &node : path.chain)
    parts.append(QString::fromStdString(node.format()));
  return parts.join(QStringLiteral(" \u2192 "));
}

bool showLineageImpactSummaryDialog(
    QWidget *parent,
    const quesail::RepoLineageCoordinator &coordinator,
    const QVector<quesail::sql::compiler::ColumnImpactGraphReport> &reports,
    const quesail::sql::compiler::RefactoringPlan &plan) {
  using namespace quesail::sql::compiler;
  quesail::ui::Dialog dlg(parent);
  dlg.setWindowTitle(quesail::trText(QStringLiteral("跨对象血缘影响分析")));
  dlg.resize(780, 480);

  std::size_t viewCount = 0, mvCount = 0, routineCount = 0, triggerCount = 0, repoFileCount = 0;
  QSet<QString> seenUris;
  QVector<WorkspaceRenamePlan> applicableRenames;
  for (int i = 0; i < int(reports.size()); ++i) {
    const auto &r = reports.at(i);
    viewCount = std::max(viewCount, r.viewCount);
    mvCount = std::max(mvCount, r.materializedViewCount);
    routineCount = std::max(routineCount, r.routineCount);
    triggerCount = std::max(triggerCount, r.triggerCount);
    repoFileCount = std::max(repoFileCount, r.repoSqlFileCount + r.mapperXmlFileCount + r.migrationFileCount);
    for (const auto &u : r.affectedUris)
      seenUris.insert(QString::fromStdString(u));
    if (hasOnDiskFileEdits(r.renamePlan))
      applicableRenames.append(r.renamePlan);
  }
  (void)seenUris;

  auto *layout = new QVBoxLayout(&dlg);
  auto *strip = new QFrame(&dlg);
  strip->setFrameShape(QFrame::StyledPanel);
  strip->setAutoFillBackground(true);
  const auto &colors = quesail::activeThemeSpec().colors;
  QPalette stripPal = strip->palette();
  stripPal.setColor(QPalette::Window, QColor(colors.bgSubtle));
  stripPal.setColor(QPalette::WindowText, QColor(colors.textPrimary));
  strip->setPalette(stripPal);
  auto *stripLayout = new QHBoxLayout(strip);
  auto *summaryLabel = new QLabel(
      quesail::trText(QStringLiteral("血缘影响：影响 %1 个视图 · %2 个物化视图 · %3 个存储过程 · %4 个触发器 · %5 个仓库 SQL/XML 文件"))
          .arg(QString::number(viewCount),
               QString::number(mvCount),
               QString::number(routineCount),
               QString::number(triggerCount),
               QString::number(repoFileCount)),
      strip);
  summaryLabel->setWordWrap(true);
  QPalette labelPal = summaryLabel->palette();
  labelPal.setColor(QPalette::WindowText, QColor(colors.textPrimary));
  summaryLabel->setPalette(labelPal);
  stripLayout->addWidget(summaryLabel);
  layout->addWidget(strip);

  auto *tree = new quesail::ui::ObjectTree(&dlg);
  tree->setColumnCount(3);
  tree->setHeaderLabels(QStringList{
      quesail::trText(QStringLiteral("血缘链路")),
      quesail::trText(QStringLiteral("来源对象")),
      quesail::trText(QStringLiteral("代码片段"))});
  tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  tree->header()->setSectionResizeMode(2, QHeaderView::Stretch);
  for (int i = 0; i < int(reports.size()); ++i) {
    const auto &r = reports.at(i);
    for (const auto &p : r.impactPaths) {
      auto *item = new QTreeWidgetItem(tree);
      item->setText(0, formatImpactPathChain(p));
      item->setText(1, QString::fromStdString(p.uri));
      item->setText(2, QString::fromStdString(p.snippet));
    }
  }
  layout->addWidget(tree, 1);

  auto *btnRow = new QHBoxLayout();
  btnRow->addStretch(1);

  bool appliedSafeRename = false;
  if (!applicableRenames.isEmpty()) {
    auto *applyBtn = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("应用跨文件安全重命名")), &dlg);
    QObject::connect(applyBtn, &quesail::ui::PushButton::clicked, &dlg, [&]() {
      const auto answer = quesail::ui::MessageDialog::question(
          &dlg,
          quesail::trText(QStringLiteral("应用跨文件安全重命名")),
          quesail::trText(QStringLiteral("即将按精确字节偏移更新磁盘上的 SQL 与 MyBatis XML 文件，是否继续？")));
      if (answer != QMessageBox::Yes)
        return;
      QStringList allModified;
      QString errMsg;
      for (int i = 0; i < int(applicableRenames.size()); ++i) {
        QStringList modified;
        if (!coordinator.applyCrossFileRename(applicableRenames.at(i), false, &modified, &errMsg)) {
          quesail::ui::MessageDialog::warning(
              &dlg,
              quesail::trText(QStringLiteral("跨文件重命名失败")),
              errMsg);
          return;
        }
        allModified.append(modified);
      }
      appliedSafeRename = true;
      quesail::ui::MessageDialog::information(
          &dlg,
          quesail::trText(QStringLiteral("跨文件重命名完成")),
          quesail::trText(QStringLiteral("已安全更新 %1 个文件。")).arg(QString::number(int(allModified.size()))));
      applyBtn->setEnabled(false);
    });
    btnRow->addWidget(applyBtn);
  }

  bool openedDetails = false;
  if (hasTableDesignCrossObjectImpact(plan)) {
    auto *detailsBtn = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("查看迁移与重构详情")), &dlg);
    QObject::connect(detailsBtn, &quesail::ui::PushButton::clicked, &dlg, [&]() {
      SqlRefactoringPreviewDialog previewDlg(plan, &dlg);
      if (previewDlg.exec() == QDialog::Accepted)
        openedDetails = true;
    });
    btnRow->addWidget(detailsBtn);
  }

  auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), &dlg);
  QObject::connect(closeBtn, &quesail::ui::PushButton::clicked, &dlg, &QDialog::accept);
  btnRow->addWidget(closeBtn);
  layout->addLayout(btnRow);

  dlg.exec();
  return appliedSafeRename || openedDetails;
}

} // namespace

QVector<quesail::ColumnChangeImpact> collectSemanticColumnImpacts(
    const quesail::SemanticGraph *graph,
    const quesail::ConnectionProfile &profile,
    const quesail::TableDefinition &before,
    const QVector<quesail::ColumnChangeSpec> &changes) {
  QVector<quesail::ColumnChangeImpact> out;
  if (!graph || profile.id.trimmed().isEmpty() || changes.isEmpty() || before.node.object.trimmed().isEmpty())
    return out;

  const QString effectiveDb = before.node.database.trimmed();
  const QString effectiveSchema = before.node.schema.trimmed();
  const QString tableName = before.node.object.trimmed();
  QSet<QString> seen;

  for (int c = 0; c < int(changes.size()); ++c) {
    const auto &chg = changes.at(c);
    if (chg.oldName.trimmed().isEmpty())
      continue;

    quesail::EntityId colId;
    colId.profileId = profile.id.trimmed();
    colId.database = effectiveDb;
    colId.schema = effectiveSchema;
    colId.kind = quesail::EntityKind::Column;
    colId.name = tableName;
    colId.column = chg.oldName.trimmed();

    auto report = quesail::computeSemanticDropImpact(*graph, colId, 3, 64);
    if (report.affected.isEmpty() && !effectiveDb.isEmpty()) {
      quesail::EntityId noDbCol = colId;
      noDbCol.database.clear();
      report = quesail::computeSemanticDropImpact(*graph, noDbCol, 3, 64);
    }

    QString contextNote;
    if (report.targetStorage.present) {
      contextNote = quesail::trText(QStringLiteral("总占用")) + QStringLiteral(": ") +
                    quesail::formatUsageBytes(report.targetStorage.totalBytes);
      if (report.targetStorage.estimatedRows >= 0) {
        contextNote += QStringLiteral(" · ") + quesail::trText(QStringLiteral("估算行数")) +
                       QStringLiteral(": ") + QString::number(report.targetStorage.estimatedRows);
      }
    }
    if (report.targetGovernance.present) {
      const QString gov = quesail::trText(QStringLiteral("隐私合规扫描")) + QStringLiteral(": ") +
                          quesail::complianceRiskLevelLabel(toComplianceRisk(report.targetGovernance.highestRisk));
      contextNote = contextNote.isEmpty() ? gov : (contextNote + QStringLiteral(" · ") + gov);
    }

    for (int i = 0; i < int(report.affected.size()); ++i) {
      const auto &entry = report.affected.at(i);
      if (entry.entity.kind == quesail::EntityKind::Column)
        continue;
      quesail::ColumnChangeImpact imp;
      if (entry.entity.kind == quesail::EntityKind::Script ||
          entry.relationKind == quesail::SemanticEdgeKind::ScriptReference) {
        imp.kind = quesail::ColumnChangeImpactKind::WorkspaceScript;
      } else if (entry.relationKind == quesail::SemanticEdgeKind::ForeignKey) {
        imp.kind = quesail::ColumnChangeImpactKind::ExternalForeignKey;
      } else if (entry.entity.kind == quesail::EntityKind::View ||
                 entry.entity.kind == quesail::EntityKind::MaterializedView) {
        imp.kind = quesail::ColumnChangeImpactKind::ExternalView;
      } else if (entry.entity.kind == quesail::EntityKind::Trigger) {
        imp.kind = quesail::ColumnChangeImpactKind::Trigger;
      } else if (entry.entity.kind == quesail::EntityKind::Routine) {
        imp.kind = quesail::ColumnChangeImpactKind::ExternalRoutine;
      } else {
        continue;
      }
      imp.action = quesail::ColumnChangeImpactAction::ManualReviewRequired;
      imp.ownerSchema = entry.entity.schema;
      imp.ownerTable = entry.entity.name;
      imp.objectName = semanticDisplayName(entry.entity);
      imp.oldColumn = chg.oldName;
      imp.newColumn = chg.dropped ? QString{} : chg.newName;
      imp.isDrop = chg.dropped;
      const QString dedupKey = QString::number(int(imp.kind)) + QChar(0x1f) +
                               imp.objectName.toLower() + QChar(0x1f) +
                               imp.oldColumn.toLower();
      if (seen.contains(dedupKey))
        continue;
      seen.insert(dedupKey);
      QString summary = quesail::trText(QStringLiteral("依赖对象")) + QStringLiteral(": ") +
                        imp.objectName;
      if (!entry.label.isEmpty())
        summary += QStringLiteral(" (") + entry.label + QLatin1Char(')');
      if (!contextNote.isEmpty())
        summary += QStringLiteral(" · ") + contextNote;
      imp.summary = summary;
      out.append(std::move(imp));
    }
  }
  return out;
}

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
        ext.kind != quesail::ColumnChangeImpactKind::Trigger &&
        ext.kind != quesail::ColumnChangeImpactKind::ExternalRoutine &&
        ext.kind != quesail::ColumnChangeImpactKind::WorkspaceScript) {
      continue;
    }
    const QString objSchema = ext.ownerSchema.isEmpty() ? effectiveSchema : ext.ownerSchema;
    const QString objKind = QString::fromStdString(externalImpactObjectKind(ext.kind));
    const auto docKind = (ext.kind == quesail::ColumnChangeImpactKind::WorkspaceScript &&
                          ext.objectName.startsWith(QLatin1String("tab:")))
                             ? WorkspaceDocKind::QueryTab
                             : externalImpactDocKind(ext.kind);
    const QString syntheticUri = (ext.kind == quesail::ColumnChangeImpactKind::WorkspaceScript)
                                     ? (QStringLiteral("workspace://") + ext.objectName)
                                     : QStringLiteral("db://%1/%2/%3/%4/%5")
                                           .arg(input.profile.id, effectiveDb, objSchema,
                                                objKind, ext.objectName);
    auto &target = ensureTarget(syntheticUri.toStdString(),
                                docKind,
                                objSchema.toStdString(),
                                ext.objectName.toStdString(),
                                objKind.toStdString());
    if (ext.action == quesail::ColumnChangeImpactAction::ManualReviewRequired)
      target.hasWarning = true;
  }

  if (input.semanticGraph) {
    const auto semImpacts = collectSemanticColumnImpacts(
        input.semanticGraph, input.profile, input.before, changes);
    for (int i = 0; i < int(semImpacts.size()); ++i) {
      const auto &imp = semImpacts.at(i);
      const QString objSchema = imp.ownerSchema.isEmpty() ? effectiveSchema : imp.ownerSchema;
      const QString objKind = QString::fromStdString(externalImpactObjectKind(imp.kind));
      const auto docKind = (imp.kind == quesail::ColumnChangeImpactKind::WorkspaceScript &&
                            imp.objectName.startsWith(QLatin1String("tab:")))
                               ? WorkspaceDocKind::QueryTab
                               : externalImpactDocKind(imp.kind);
      const QString uri = (imp.kind == quesail::ColumnChangeImpactKind::WorkspaceScript)
                              ? (QStringLiteral("workspace://") + imp.objectName)
                              : QStringLiteral("db://%1/%2/%3/%4/%5")
                                    .arg(input.profile.id, effectiveDb, objSchema,
                                         objKind, imp.objectName);
      auto &target = ensureTarget(uri.toStdString(), docKind, objSchema.toStdString(),
                                  imp.objectName.toStdString(), objKind.toStdString());
      target.hasWarning = true;
    }

    quesail::EntityId tblId;
    tblId.profileId = input.profile.id;
    tblId.database = effectiveDb;
    tblId.schema = effectiveSchema;
    tblId.kind = quesail::EntityKind::Table;
    tblId.name = tableName;
    if (auto tblNode = input.semanticGraph->findNode(tblId); tblNode.has_value()) {
      if (tblNode->storage.present) {
        QString stMsg = quesail::trText(QStringLiteral("总占用")) + QStringLiteral(": ") +
                        quesail::formatUsageBytes(tblNode->storage.totalBytes);
        if (tblNode->storage.estimatedRows >= 0) {
          stMsg += QStringLiteral(" · ") + quesail::trText(QStringLiteral("估算行数")) +
                   QStringLiteral(": ") + QString::number(tblNode->storage.estimatedRows);
        }
        plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                  "semantic.storage_context", stMsg.toStdString(), {}, {}});
      }
      if (tblNode->governance.present) {
        const QString govMsg = quesail::trText(QStringLiteral("隐私合规扫描")) + QStringLiteral(": ") +
                               quesail::complianceRiskLevelLabel(toComplianceRisk(tblNode->governance.highestRisk));
        plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                  "semantic.governance_context", govMsg.toStdString(), {}, {}});
      }
    }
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
  TableDesignCrossObjectInput effective = input;
  if (!effective.semanticGraph)
    effective.semanticGraph = quesail::ui::workspaceSemanticGraphForWindow(parent);

  const auto lineageChanges = detectLineageColumnChanges(effective);
  if (lineageChanges.isEmpty()) {
    if (showEmptyNotice) {
      quesail::ui::MessageDialog::information(
          parent,
          quesail::trText(QStringLiteral("跨对象影响预览")),
          quesail::trText(QStringLiteral("当前未检测到字段重命名、删除或收窄变更。")));
    }
    return false;
  }

  const auto plan = buildTableDesignCrossObjectPlan(effective);
  QVector<quesail::sql::compiler::ColumnImpactGraphReport> lineageReports;
  quesail::RepoLineageCoordinator coordinator;
  bool hasLineageHits = false;

  if (!effective.gitRepoRoot.trimmed().isEmpty() || effective.metadata) {
    if (!effective.lineageCachePath.trimmed().isEmpty()) {
      coordinator.loadCacheIfPresent(effective.lineageCachePath);
    } else {
      const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
      if (!cacheDir.isEmpty()) {
        const QString scopeKey = effective.profile.id + QLatin1Char('|') + effective.gitRepoRoot;
        coordinator.loadCacheIfPresent(quesail::RepoLineageCoordinator::defaultCachePath(cacheDir, scopeKey));
      }
    }
    if (effective.metadata)
      coordinator.indexMetadataSnapshot(effective.metadata, effective.profile.driver);
    if (!effective.gitRepoRoot.trimmed().isEmpty())
      coordinator.indexGitRepository(effective.gitRepoRoot, effective.profile.driver);
    coordinator.saveCacheIfConfigured();

    const QString effectiveSchema = !effective.before.node.schema.isEmpty()
                                        ? effective.before.node.schema
                                        : (effective.metadata ? effective.metadata->schema : QString{});
    const QString tableName = effective.before.node.object;
    for (int i = 0; i < int(lineageChanges.size()); ++i) {
      const auto &chg = lineageChanges.at(i);
      const auto rep = coordinator.analyzeColumnChange(
          effectiveSchema, tableName, chg.oldName, chg.kind, chg.newName);
      if (!rep.affectedUris.empty() || !rep.impactPaths.empty() || hasOnDiskFileEdits(rep.renamePlan)) {
        hasLineageHits = true;
        lineageReports.append(rep);
      }
    }
  }

  if (!hasLineageHits && !hasTableDesignCrossObjectImpact(plan)) {
    if (showEmptyNotice) {
      quesail::ui::MessageDialog::information(
          parent,
          quesail::trText(QStringLiteral("跨对象影响预览")),
          quesail::trText(QStringLiteral("未在本地 SQL 脚本或已缓存数据库对象中发现引用受影响字段的对象。")));
    }
    return false;
  }

  if (hasLineageHits)
    return showLineageImpactSummaryDialog(parent, coordinator, lineageReports, plan);

  SqlRefactoringPreviewDialog dlg(plan, parent);
  return dlg.exec() == QDialog::Accepted;
}

} // namespace quesail::desktop
