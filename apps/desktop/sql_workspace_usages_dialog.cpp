#include "sql_workspace_usages_dialog.hpp"

#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/refactoring_migration.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/workspace_index_store.hpp"
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTextCursor>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>

namespace {

constexpr int kUriRole = Qt::UserRole + 1;
constexpr int kBegin16Role = Qt::UserRole + 2;
constexpr int kEnd16Role = Qt::UserRole + 3;

QString roleLabel(quesail::sql::compiler::WorkspaceRefRole role) {
  using Role = quesail::sql::compiler::WorkspaceRefRole;
  switch (role) {
  case Role::Read: return quesail::trText(QStringLiteral("读取"));
  case Role::Write: return quesail::trText(QStringLiteral("写入"));
  case Role::DdlDefinition: return quesail::trText(QStringLiteral("DDL 定义"));
  case Role::ViewDependency: return quesail::trText(QStringLiteral("视图依赖"));
  }
  return quesail::trText(QStringLiteral("读取"));
}

QString docKindLabel(quesail::sql::compiler::WorkspaceDocKind kind) {
  using Kind = quesail::sql::compiler::WorkspaceDocKind;
  switch (kind) {
  case Kind::QueryTab: return quesail::trText(QStringLiteral("查询标签"));
  case Kind::ScriptFile: return quesail::trText(QStringLiteral("本地脚本"));
  case Kind::DatabaseView: return quesail::trText(QStringLiteral("实库视图"));
  case Kind::DatabaseRoutine: return quesail::trText(QStringLiteral("实库过程"));
  case Kind::DatabaseTrigger: return quesail::trText(QStringLiteral("实库触发器"));
  }
  return quesail::trText(QStringLiteral("查询标签"));
}

int utf8ByteToUtf16(const QByteArray &utf8, std::size_t byteOffset) {
  const std::size_t clamped = std::min(byteOffset, std::size_t(utf8.size()));
  return QString::fromUtf8(utf8.constData(), int(clamped)).size();
}

} // namespace

SqlWorkspaceUsagesDialog::SqlWorkspaceUsagesDialog(
    const QString &objectName,
    const QString &columnName,
    QVector<WorkspaceSqlDocument> documents,
    QWidget *parent)
    : quesail::ui::Dialog(parent),
      objectName_(objectName.trimmed()),
      columnName_(columnName.trimmed()),
      documents_(std::move(documents)) {
  setObjectName(QStringLiteral("sqlWorkspaceUsagesDialog"));
  setMinimumSize(720, 440);
  const QString targetDisplay = columnName_.isEmpty()
      ? objectName_
      : (objectName_ + QLatin1Char('.') + columnName_);
  setWindowTitle(
      quesail::trText(QStringLiteral("工作区引用与影响分析 - %1")).arg(targetDisplay));

  auto *root = new QVBoxLayout(this);
  root->setContentsMargins(16, 14, 16, 14);
  root->setSpacing(10);

  summaryLabel_ = new QLabel(this);
  summaryLabel_->setObjectName(QStringLiteral("workspaceImpactSummaryLabel"));
  summaryLabel_->setWordWrap(true);
  root->addWidget(summaryLabel_);

  tree_ = new quesail::ui::ObjectTree(this);
  tree_->setObjectName(QStringLiteral("workspaceUsagesTree"));
  tree_->setRootIsDecorated(false);
  tree_->setAlternatingRowColors(true);
  tree_->setSelectionMode(QAbstractItemView::SingleSelection);
  tree_->setHeaderLabels({quesail::trText(QStringLiteral("来源")),
                          quesail::trText(QStringLiteral("类型")),
                          quesail::trText(QStringLiteral("行号")),
                          quesail::trText(QStringLiteral("代码片段"))});
  tree_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  tree_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  if (auto *hdr = tree_->header()) {
    hdr->setSectionResizeMode(0, QHeaderView::Interactive);
    hdr->setSectionResizeMode(1, QHeaderView::Interactive);
    hdr->setSectionResizeMode(2, QHeaderView::Interactive);
    hdr->setSectionResizeMode(3, QHeaderView::Stretch);
    hdr->resizeSection(0, 180);
    hdr->resizeSection(1, 64);
    hdr->resizeSection(2, 76);
  }
  root->addWidget(tree_, 1);

  if (!objectName_.isEmpty()) {
    auto *renameRow = new QHBoxLayout;
    renameRow->setSpacing(8);
    renameInput_ = new quesail::ui::TextInput(this);
    renameInput_->setObjectName(QStringLiteral("workspaceRenameInput"));
    renameInput_->setPlaceholderText(
        quesail::trText(QStringLiteral("输入新的对象名称")));
    renameRow->addWidget(renameInput_, 1);

    renameApplyButton_ = new quesail::ui::PushButton(
        columnName_.isEmpty()
            ? quesail::trText(QStringLiteral("跨工作区重命名"))
            : quesail::trText(QStringLiteral("跨工作区安全重命名")),
        this);
    renameApplyButton_->setObjectName(
        QStringLiteral("workspaceRenameApplyButton"));
    renameRow->addWidget(renameApplyButton_);

    connect(renameApplyButton_, &QPushButton::clicked, this, [this] {
      const QString nextName = renameInput_->text().trimmed();
      if (nextName.isEmpty())
        return;
      applyWorkspaceRename(nextName);
    });

    chooseFolderButton_ = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("选择本地 SQL 文件夹")), this);
    chooseFolderButton_->setObjectName(
        QStringLiteral("workspaceChooseFolderButton"));
    renameRow->addWidget(chooseFolderButton_);
    connect(chooseFolderButton_, &QPushButton::clicked, this, [this] {
      const QString dir = QFileDialog::getExistingDirectory(
          this, quesail::trText(QStringLiteral("选择本地 SQL 脚本文件夹")), workspaceDir_);
      if (!dir.isEmpty())
        setWorkspaceDirectory(dir, workspaceCachePath_);
    });

    migrationDdlButton_ = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("生成迁移 DDL")), this);
    migrationDdlButton_->setObjectName(
        QStringLiteral("workspaceMigrationDdlButton"));
    renameRow->addWidget(migrationDdlButton_);

    if (!columnName_.isEmpty()) {
      dropColumnDdlButton_ = new quesail::ui::PushButton(
          quesail::trText(QStringLiteral("生成删列 DDL")), this);
      dropColumnDdlButton_->setObjectName(
          QStringLiteral("workspaceDropColumnDdlButton"));
      renameRow->addWidget(dropColumnDdlButton_);
    }

    openDdlTabButton_ = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("在新查询页打开")), this);
    openDdlTabButton_->setObjectName(
        QStringLiteral("workspaceOpenDdlTabButton"));
    openDdlTabButton_->setEnabled(false);
    openDdlTabButton_->hide();
    renameRow->addWidget(openDdlTabButton_);
    root->addLayout(renameRow);

    migrationPreview_ = new QPlainTextEdit(this);
    migrationPreview_->setObjectName(
        QStringLiteral("workspaceMigrationPreview"));
    migrationPreview_->setReadOnly(true);
    migrationPreview_->setProperty("i18nSkip", true);
    migrationPreview_->setFont(
        QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const auto edSpec = quesail::activeThemeSpec().editor;
    QPalette previewPal = migrationPreview_->palette();
    previewPal.setColor(QPalette::Base, QColor(edSpec.background));
    previewPal.setColor(QPalette::Text, QColor(edSpec.foreground));
    migrationPreview_->setPalette(previewPal);
    migrationPreview_->setMaximumHeight(160);
    migrationPreview_->hide();
    root->addWidget(migrationPreview_);

    auto updatePreview = [this](const QString &ddl) {
      if (migrationPreview_) {
        migrationPreview_->setPlainText(ddl);
        migrationPreview_->setVisible(!ddl.isEmpty());
      }
      if (openDdlTabButton_) {
        const bool hasDdl = !ddl.trimmed().isEmpty();
        openDdlTabButton_->setVisible(hasDdl);
        openDdlTabButton_->setEnabled(hasDdl);
      }
    };

    connect(migrationDdlButton_, &QPushButton::clicked, this, [this, updatePreview] {
      const QString nextName = renameInput_ ? renameInput_->text().trimmed() : QString{};
      updatePreview(generateMigrationDdl(nextName, false));
    });
    if (dropColumnDdlButton_) {
      connect(dropColumnDdlButton_, &QPushButton::clicked, this, [this, updatePreview] {
        updatePreview(generateMigrationDdl({}, true));
      });
    }
    connect(openDdlTabButton_, &QPushButton::clicked, this, [this] {
      if (!migrationPreview_)
        return;
      const QString ddl = migrationPreview_->toPlainText().trimmed();
      if (!ddl.isEmpty())
        emit openMigrationDdlRequested(ddl);
    });
  }

  auto *footer = new QHBoxLayout;
  footer->setSpacing(8);
  statusLabel_ = new QLabel(this);
  statusLabel_->setObjectName(QStringLiteral("workspaceUsagesStatusLabel"));
  const auto &colors = quesail::activeThemeSpec().colors;
  QPalette stPal = statusLabel_->palette();
  stPal.setColor(QPalette::WindowText, QColor(colors.textSecondary));
  statusLabel_->setPalette(stPal);
  footer->addWidget(statusLabel_, 1);

  jumpButton_ = new quesail::ui::PushButton(
      quesail::trText(QStringLiteral("跳转到位置")), this);
  jumpButton_->setObjectName(QStringLiteral("workspaceUsageJumpButton"));
  jumpButton_->setProperty("primary", true);
  footer->addWidget(jumpButton_);

  auto *closeBtn = new quesail::ui::PushButton(
      quesail::trText(QStringLiteral("关闭")), this);
  closeBtn->setObjectName(QStringLiteral("workspaceUsageCloseButton"));
  footer->addWidget(closeBtn);
  root->addLayout(footer);

  connect(jumpButton_, &QPushButton::clicked, this,
          &SqlWorkspaceUsagesDialog::jumpToSelectedItem);
  connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
  connect(tree_, &QTreeWidget::itemDoubleClicked, this,
          [this](QTreeWidgetItem *, int) { jumpToSelectedItem(); });

  rebuildIndexAndPopulate();
}

void SqlWorkspaceUsagesDialog::setWorkspaceDirectory(const QString &dirPath,
                                                     const QString &cachePath) {
  workspaceDir_ = dirPath.trimmed();
  if (!cachePath.trimmed().isEmpty()) {
    workspaceCachePath_ = cachePath.trimmed();
  } else if (!workspaceDir_.isEmpty()) {
    const QString cacheDir =
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (!cacheDir.isEmpty()) {
      workspaceCachePath_ = quesail::WorkspaceIndexSqliteStore::defaultPath(
          cacheDir, workspaceDir_ + QLatin1Char('|') + catalogProfileId_ +
                        QLatin1Char('|') + catalogDatabase_);
    }
  }
  if (!documents_.isEmpty()) workspaceDialect_ = documents_.front().dialect;
  rebuildIndexAndPopulate();
}

void SqlWorkspaceUsagesDialog::setIndexStorePath(const QString &storePath) {
  workspaceCachePath_ = storePath.trimmed();
  rebuildIndexAndPopulate();
}

void SqlWorkspaceUsagesDialog::setCatalogMetadata(const quesail::MetadataSnapshotPtr &metadata,
                                                  const QString &database,
                                                  const QString &schema,
                                                  const QString &profileId) {
  catalogMetadata_ = metadata;
  catalogDatabase_ = database.trimmed();
  catalogSchema_ = schema.trimmed();
  catalogProfileId_ = profileId.trimmed();
  rebuildIndexAndPopulate();
}

bool SqlWorkspaceUsagesDialog::hasRenameConflicts(const QString &newName) const {
  const QString cleanNew = newName.trimmed();
  if (cleanNew.isEmpty()) return false;
  const auto plan = columnName_.isEmpty()
      ? index_.computeWorkspaceRename(objectName_.toStdString(), cleanNew.toStdString())
      : index_.computeWorkspaceColumnRename(objectName_.toStdString(),
                                            columnName_.toStdString(),
                                            cleanNew.toStdString());
  return plan.hasConflicts();
}

void SqlWorkspaceUsagesDialog::rebuildIndexAndPopulate() {
  index_.clear();
  const bool useSqliteStore =
      !workspaceCachePath_.isEmpty() && !workspaceCachePath_.endsWith(QLatin1String(".qstb"));
  if (!workspaceCachePath_.isEmpty()) {
    if (useSqliteStore)
      quesail::WorkspaceIndexSqliteStore(workspaceCachePath_).load(index_);
    else
      index_.loadFromFile(workspaceCachePath_.toStdString());
  }
  if (!workspaceDir_.isEmpty()) {
    index_.scanDirectory(workspaceDir_.toStdString(), workspaceDialect_);
  }
  if (catalogMetadata_) {
    quesail::ingestMetadataObjectsIntoWorkspaceIndex(
        index_, catalogMetadata_, workspaceDialect_, catalogProfileId_);
  }
  for (auto &doc : documents_) {
    if (doc.editor)
      doc.sql = doc.editor->toPlainText();
    const QByteArray bytes = doc.sql.toUtf8();
    index_.upsertDocument(
        doc.uri.toStdString(), doc.kind, doc.dialect,
        std::string_view(bytes.constData(), std::size_t(bytes.size())),
        doc.language);
  }
  if (!workspaceCachePath_.isEmpty()) {
    if (useSqliteStore)
      quesail::WorkspaceIndexSqliteStore(workspaceCachePath_).save(index_);
    else if (!workspaceDir_.isEmpty())
      index_.saveToFile(workspaceCachePath_.toStdString());
  }

  report_ = index_.analyzeImpact(objectName_.toStdString(),
                                   columnName_.toStdString());

  std::size_t dbObjHits = 0;
  std::size_t scriptHits = 0;
  for (const auto &h : report_.hits) {
    if (h.docKind == quesail::sql::compiler::WorkspaceDocKind::ScriptFile)
      ++scriptHits;
    else if (h.docKind == quesail::sql::compiler::WorkspaceDocKind::DatabaseView ||
             h.docKind == quesail::sql::compiler::WorkspaceDocKind::DatabaseRoutine ||
             h.docKind == quesail::sql::compiler::WorkspaceDocKind::DatabaseTrigger)
      ++dbObjHits;
  }
  summaryLabel_->setText(
      quesail::trText(
          QStringLiteral("影响面：%1 处读取 · %2 处写入 · %3 处 DDL · %4 处视图依赖（含 %5 处实库对象、%6 处本地脚本，共 %7 个文档）"))
          .arg(report_.readCount)
          .arg(report_.writeCount)
          .arg(report_.ddlCount)
          .arg(report_.viewDependencyCount)
          .arg(dbObjHits)
          .arg(scriptHits)
          .arg(report_.affectedUris.size()));

  tree_->clear();
  for (const auto &hit : report_.hits) {
    const QString uri = QString::fromStdString(hit.uri);
    const auto docIt = std::find_if(documents_.cbegin(), documents_.cend(),
                                    [&](const WorkspaceSqlDocument &d) {
                                      return d.uri == uri;
                                    });
    QString title = uri;
    int begin16 = 0;
    int end16 = 0;
    int lineNumber = 1;
    if (docIt != documents_.cend()) {
      title = docIt->title.isEmpty() ? uri : docIt->title;
      const QByteArray utf8 = docIt->sql.toUtf8();
      begin16 = utf8ByteToUtf16(utf8, hit.range.begin);
      end16 = utf8ByteToUtf16(utf8, hit.range.end);
      const QString prefix = docIt->sql.left(begin16);
      lineNumber = 1 + int(prefix.count(QLatin1Char('\n')));
    } else if (uri.startsWith(QLatin1String("file://"))) {
      title = QUrl(uri).toLocalFile();
    }
    const QString snippet = QString::fromStdString(hit.previewLine).trimmed();
    const QString kindAndRole = docKindLabel(hit.docKind) + QStringLiteral(" · ") + roleLabel(hit.role);
    auto *item = new QTreeWidgetItem(
        tree_, {title, kindAndRole, QString::number(lineNumber), snippet});
    item->setData(0, kUriRole, uri);
    item->setData(0, kBegin16Role, begin16);
    item->setData(0, kEnd16Role, end16);
  }
  if (tree_->topLevelItemCount() > 0)
    tree_->setCurrentItem(tree_->topLevelItem(0));
  jumpButton_->setEnabled(tree_->topLevelItemCount() > 0);
}

int SqlWorkspaceUsagesDialog::hitCount() const {
  return tree_ ? tree_->topLevelItemCount() : 0;
}

void SqlWorkspaceUsagesDialog::jumpToSelectedItem() {
  if (!tree_)
    return;
  QTreeWidgetItem *item = tree_->currentItem();
  if (!item)
    return;
  const QString uri = item->data(0, kUriRole).toString();
  const int begin16 = item->data(0, kBegin16Role).toInt();
  const int end16 = item->data(0, kEnd16Role).toInt();
  emit navigateToHit(uri, begin16, end16);
  accept();
}

int SqlWorkspaceUsagesDialog::applyWorkspaceRename(const QString &newName) {
  const QString cleanNew = newName.trimmed();
  if (cleanNew.isEmpty())
    return 0;

  const auto plan = columnName_.isEmpty()
      ? index_.computeWorkspaceRename(objectName_.toStdString(), cleanNew.toStdString())
      : index_.computeWorkspaceColumnRename(objectName_.toStdString(),
                                            columnName_.toStdString(),
                                            cleanNew.toStdString());
  if (!plan.ok || plan.totalReplacements == 0) {
    if (statusLabel_) {
      statusLabel_->setText(
          plan.error.empty()
              ? quesail::trText(QStringLiteral("无可重命名的工作区引用"))
              : QString::fromStdString(plan.error));
    }
    return 0;
  }
  if (plan.hasConflicts()) {
    if (statusLabel_) {
      statusLabel_->setText(
          quesail::trText(
              QStringLiteral("目标名称 '%1' 在 %2 个工作区文档中已存在"))
              .arg(cleanNew)
              .arg(plan.conflicts.size()));
    }
    return 0;
  }

  int appliedTotal = 0;
  int updatedDiskFiles = 0;
  int affectedDbObjects = 0;
  for (const auto &fe : plan.fileEdits) {
    const QString uri = QString::fromStdString(fe.uri);
    auto edits = fe.edits;
    std::sort(edits.begin(), edits.end(),
              [](const quesail::sql::compiler::TextEdit &a,
                 const quesail::sql::compiler::TextEdit &b) {
                return a.range.begin != b.range.begin
                    ? a.range.begin > b.range.begin
                    : a.range.end > b.range.end;
              });
    const auto docIt = std::find_if(documents_.begin(), documents_.end(),
                                    [&](const WorkspaceSqlDocument &d) {
                                      return d.uri == uri;
                                    });
    if (docIt != documents_.end() && docIt->editor) {
      const QString currentText = docIt->editor->toPlainText();
      const QByteArray bytes = currentText.toUtf8();
      QTextCursor tc(docIt->editor->document());
      tc.beginEditBlock();
      for (const auto &ed : edits) {
        if (ed.range.begin > ed.range.end ||
            ed.range.end > std::size_t(bytes.size())) {
          continue;
        }
        tc.setPosition(utf8ByteToUtf16(bytes, ed.range.begin));
        tc.setPosition(utf8ByteToUtf16(bytes, ed.range.end), QTextCursor::KeepAnchor);
        tc.insertText(QString::fromStdString(ed.replacement));
        ++appliedTotal;
      }
      tc.endEditBlock();
      docIt->sql = docIt->editor->toPlainText();
      continue;
    }
    if (uri.startsWith(QLatin1String("file://"))) {
      const QString localPath = QUrl(uri).toLocalFile();
      QFile inFile(localPath);
      if (!inFile.open(QIODevice::ReadOnly))
        continue;
      QByteArray bytes = inFile.readAll();
      inFile.close();
      bool changedFile = false;
      for (const auto &ed : edits) {
        if (ed.range.begin > ed.range.end ||
            ed.range.end > std::size_t(bytes.size())) {
          continue;
        }
        bytes.replace(int(ed.range.begin), int(ed.range.end - ed.range.begin),
                      QByteArray::fromStdString(ed.replacement));
        ++appliedTotal;
        changedFile = true;
      }
      if (changedFile) {
        QSaveFile outFile(localPath);
        if (outFile.open(QIODevice::WriteOnly)) {
          outFile.write(bytes);
          if (outFile.commit())
            ++updatedDiskFiles;
        }
      }
    } else if (uri.startsWith(QLatin1String("db://"))) {
      ++affectedDbObjects;
    }
  }

  if (columnName_.isEmpty())
    objectName_ = cleanNew;
  else
    columnName_ = cleanNew;
  rebuildIndexAndPopulate();
  if (affectedDbObjects > 0 && migrationPreview_) {
    const QString ddl = generateMigrationDdl(cleanNew, false);
    if (!ddl.isEmpty()) {
      migrationPreview_->setPlainText(ddl);
      migrationPreview_->show();
    }
  }
  if (statusLabel_) {
    statusLabel_->setText(
        quesail::trText(QStringLiteral("已更新 %1 处引用（含 %2 个本地脚本，%3 个实库对象已生成迁移 DDL 预览）"))
            .arg(appliedTotal)
            .arg(updatedDiskFiles)
            .arg(affectedDbObjects));
  }
  return appliedTotal;
}

QString SqlWorkspaceUsagesDialog::generateMigrationDdl(const QString &newName,
                                                       bool dropColumn) const {
  quesail::sql::compiler::SchemaMigrationRequest req;
  req.dialect = documents_.isEmpty() ? workspaceDialect_ : documents_.first().dialect;
  req.schemaName = catalogSchema_.trimmed().toStdString();
  req.kind = (dropColumn && !columnName_.isEmpty())
                 ? quesail::sql::compiler::SchemaMigrationKind::DropColumn
                 : (columnName_.isEmpty()
                        ? quesail::sql::compiler::SchemaMigrationKind::RenameTable
                        : quesail::sql::compiler::SchemaMigrationKind::RenameColumn);
  req.tableName = objectName_.trimmed().toStdString();
  req.columnName = columnName_.trimmed().toStdString();
  req.newName = newName.trimmed().toStdString();

  const bool usableCat = catalogMetadata_ && catalogMetadata_->usable();
  std::optional<quesail::MetadataCatalog> catalog;
  if (usableCat)
    catalog.emplace(catalogMetadata_);
  const quesail::sql::compiler::NameResolutionContext nameCtx{
      catalogDatabase_.toStdString(), catalogSchema_.toStdString(), req.dialect};
  const auto plan = quesail::sql::compiler::planSchemaMigration(
      req, catalog ? &*catalog : nullptr, &index_, nameCtx);
  if (statusLabel_) {
    if (!plan.blockingErrors.empty()) {
      statusLabel_->setText(
          quesail::trText(QStringLiteral("迁移 DDL 存在 %1 处阻塞冲突"))
              .arg(plan.blockingErrors.size()));
    } else if (!plan.warnings.empty()) {
      statusLabel_->setText(
          quesail::trText(QStringLiteral("已生成迁移 DDL（含 %1 条提醒）"))
              .arg(plan.warnings.size()));
    } else {
      statusLabel_->setText(quesail::trText(QStringLiteral("已生成迁移 DDL")));
    }
  }
  if (!plan.migrationSql.empty())
    return QString::fromStdString(plan.migrationSql);
  if (!plan.blockingErrors.empty())
    return QString::fromStdString("-- " + plan.blockingErrors.front());
  return {};
}
