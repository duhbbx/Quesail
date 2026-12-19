#pragma once

#include "quesail/sql/compiler/workspace_index.hpp"
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>
#include <cstdint>

class SqlEditor;

namespace quesail::desktop {

class SqlWorkspaceCoordinator final : public QObject {
  Q_OBJECT
public:
  explicit SqlWorkspaceCoordinator(QObject *parent = nullptr);

  void registerEditor(SqlEditor *editor, QString uri,
                      quesail::sql::compiler::WorkspaceDocKind kind =
                          quesail::sql::compiler::WorkspaceDocKind::QueryTab);
  void unregisterEditor(SqlEditor *editor);
  void notifyEditorChanged(SqlEditor *editor);
  std::uint64_t workspaceRevision() const { return workspaceRevision_; }

private slots:
  void flushDirtyEditors();

private:
  struct TrackedEditor {
    QPointer<SqlEditor> editor;
    QString uri;
    quesail::sql::compiler::WorkspaceDocKind kind =
        quesail::sql::compiler::WorkspaceDocKind::QueryTab;
    std::uint64_t lastDdlSig = 0;
  };

  quesail::sql::compiler::SqlWorkspaceStubIndex index_;
  std::uint64_t workspaceRevision_ = 0;
  QHash<SqlEditor *, TrackedEditor> editors_;
  QHash<QString, QPointer<SqlEditor>> uriToEditor_;
  QSet<SqlEditor *> dirty_;
  QTimer debounceTimer_;
};

} // namespace quesail::desktop
