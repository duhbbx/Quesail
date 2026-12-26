#pragma once

#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/workspace_index.hpp"
#include <QHash>
#include <QString>
#include <QVector>
#include <functional>

class QMenu;
class QObject;
class SqlEditor;
struct WorkspaceSqlDocument;

namespace quesail::desktop {

struct RefactoringWorkspaceHydrationResult {
  bool hasWorkspace = false;
  QString currentUri = QStringLiteral("file:///current.sql");
  QHash<QString, int> wsDocIndexByUri;
};

void populateSqlRefactoringMenu(
    QMenu &menu,
    QObject *parent,
    const std::function<void(quesail::sql::compiler::RefactoringKind)> &onTrigger);

QString localizeRefactoringTitle(const QString &id, const QString &rawTitle);

RefactoringWorkspaceHydrationResult hydrateRefactoringWorkspaceIndex(
    quesail::sql::compiler::SqlWorkspaceStubIndex &wsIndex,
    const QVector<WorkspaceSqlDocument> &wsDocs,
    const SqlEditor *currentEditor,
    const quesail::MetadataSnapshotPtr &metadata,
    quesail::sql::compiler::Dialect dialect,
    const quesail::sql::compiler::LanguageOptions &lang,
    const QString &database,
    bool includePersistedAndLiveObjects);

void populateRefactoringFilePreviews(
    quesail::sql::compiler::RefactoringPlan &plan,
    const QString &currentUri,
    const QVector<WorkspaceSqlDocument> &wsDocs,
    const QHash<QString, int> &wsDocIndexByUri,
    const quesail::MetadataSnapshotPtr &metadata);

} // namespace quesail::desktop
