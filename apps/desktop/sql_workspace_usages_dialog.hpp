#pragma once

#include "components.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include "quesail/sql/compiler/workspace_index.hpp"
#include <QPointer>
#include <QString>
#include <QVector>

class QLabel;
class QPlainTextEdit;
class QTreeWidgetItem;
class SqlEditor;

struct WorkspaceSqlDocument {
  QString uri;
  QString title;
  quesail::sql::compiler::WorkspaceDocKind kind =
      quesail::sql::compiler::WorkspaceDocKind::QueryTab;
  quesail::sql::compiler::Dialect dialect =
      quesail::sql::compiler::Dialect::PostgreSQL;
  quesail::sql::compiler::LanguageOptions language;
  QString sql;
  QPointer<SqlEditor> editor;
};

class SqlWorkspaceUsagesDialog final : public quesail::ui::Dialog {
  Q_OBJECT
public:
  SqlWorkspaceUsagesDialog(const QString &objectName,
                           const QString &columnName,
                           QVector<WorkspaceSqlDocument> documents,
                           QWidget *parent = nullptr);

  int hitCount() const;
  const quesail::sql::compiler::WorkspaceImpactReport &impactReport() const {
    return report_;
  }
  void setWorkspaceDirectory(const QString &dirPath, const QString &cachePath = {});
  void setCatalogMetadata(const quesail::MetadataSnapshotPtr &metadata,
                          const QString &database = {},
                          const QString &schema = {},
                          const QString &profileId = {});
  void setIndexStorePath(const QString &storePath);
  bool hasRenameConflicts(const QString &newName) const;
  int applyWorkspaceRename(const QString &newName);
  QString generateMigrationDdl(const QString &newName, bool dropColumn = false) const;

signals:
  void navigateToHit(const QString &uri, int utf16Begin, int utf16End);
  void openMigrationDdlRequested(const QString &ddl);

private:
  void rebuildIndexAndPopulate();
  void jumpToSelectedItem();

  QString objectName_;
  QString columnName_;
  QString workspaceDir_;
  QString workspaceCachePath_;
  quesail::MetadataSnapshotPtr catalogMetadata_;
  QString catalogDatabase_;
  QString catalogSchema_;
  QString catalogProfileId_;
  quesail::sql::compiler::Dialect workspaceDialect_ =
      quesail::sql::compiler::Dialect::PostgreSQL;
  QVector<WorkspaceSqlDocument> documents_;
  quesail::sql::compiler::SqlWorkspaceStubIndex index_;
  quesail::sql::compiler::WorkspaceImpactReport report_;

  QLabel *summaryLabel_ = nullptr;
  quesail::ui::ObjectTree *tree_ = nullptr;
  quesail::ui::TextInput *renameInput_ = nullptr;
  quesail::ui::PushButton *renameApplyButton_ = nullptr;
  quesail::ui::PushButton *chooseFolderButton_ = nullptr;
  quesail::ui::PushButton *migrationDdlButton_ = nullptr;
  quesail::ui::PushButton *dropColumnDdlButton_ = nullptr;
  quesail::ui::PushButton *openDdlTabButton_ = nullptr;
  quesail::ui::PushButton *jumpButton_ = nullptr;
  QLabel *statusLabel_ = nullptr;
  QPlainTextEdit *migrationPreview_ = nullptr;
};
