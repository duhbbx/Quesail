#include "editor_workspace_sync.hpp"
#include "editor.hpp"
#include "editor_completion.hpp"
#include "editor_diagnostics.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"

namespace quesail::desktop {
namespace {

std::uint64_t hashDeclarationBlocks(const std::string &sql,
                                    const std::vector<std::string> &declared) {
  if (declared.empty()) return 0;
  std::uint64_t h = 14695981039346656037ULL;
  auto mix = [&](std::uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
  };
  for (const auto &d : declared) {
    mix(d.size());
    for (unsigned char c : d) mix(c);
  }
  // Include normalized non-whitespace signature of SQL when declarations exist
  // so column/signature changes inside CREATE TABLE / VIEW / PROCEDURE trigger invalidation.
  for (unsigned char c : sql) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    mix(c);
  }
  return h == 0 ? 1ULL : h;
}

} // namespace

SqlWorkspaceCoordinator::SqlWorkspaceCoordinator(QObject *parent) : QObject(parent) {
  debounceTimer_.setSingleShot(true);
  debounceTimer_.setInterval(350);
  connect(&debounceTimer_, &QTimer::timeout, this, &SqlWorkspaceCoordinator::flushDirtyEditors);
}

void SqlWorkspaceCoordinator::registerEditor(
    SqlEditor *editor, QString uri, quesail::sql::compiler::WorkspaceDocKind kind) {
  if (!editor || uri.isEmpty()) return;
  if (const auto existing = editors_.find(editor); existing != editors_.end()) {
    uriToEditor_.remove(existing->uri);
    index_.removeDocument(existing->uri.toStdString());
  }
  TrackedEditor entry;
  entry.editor = editor;
  entry.uri = uri;
  entry.kind = kind;
  editors_.insert(editor, entry);
  uriToEditor_.insert(uri, editor);
  connect(editor, &QPlainTextEdit::textChanged, this, [this, editor] {
    notifyEditorChanged(editor);
  });
  connect(editor, &QObject::destroyed, this, [this, editor] {
    unregisterEditor(editor);
  });
  notifyEditorChanged(editor);
}

void SqlWorkspaceCoordinator::unregisterEditor(SqlEditor *editor) {
  if (!editor) return;
  dirty_.remove(editor);
  const auto it = editors_.find(editor);
  if (it == editors_.end()) return;
  uriToEditor_.remove(it->uri);
  index_.removeDocument(it->uri.toStdString());
  editors_.erase(it);
}

void SqlWorkspaceCoordinator::notifyEditorChanged(SqlEditor *editor) {
  if (!editor || !editors_.contains(editor)) return;
  dirty_.insert(editor);
  debounceTimer_.start();
}

void SqlWorkspaceCoordinator::flushDirtyEditors() {
  if (dirty_.isEmpty()) return;
  const QSet<SqlEditor *> batch = dirty_;
  dirty_.clear();

  QSet<SqlEditor *> toInvalidate;
  bool anyDeclChanged = false;
  for (SqlEditor *editor : batch) {
    auto it = editors_.find(editor);
    if (it == editors_.end() || !it->editor) continue;
    const QByteArray bytes = it->editor->toPlainText().toUtf8();
    const std::string sql(bytes.constData(), std::size_t(bytes.size()));
    const auto [dialect, lang] = it->editor->sqlCompilerContext();
    const std::string uriUtf8 = it->uri.toStdString();
    const auto prevDeclared = index_.declaredObjectNames(uriUtf8);
    index_.upsertDocument(uriUtf8, it->kind, dialect, sql, lang);
    const auto currDeclared = index_.declaredObjectNames(uriUtf8);
    const std::uint64_t newSig = hashDeclarationBlocks(sql, currDeclared);
    const bool declChanged = (prevDeclared != currDeclared) || (newSig != it->lastDdlSig);
    it->lastDdlSig = newSig;
    if (!declChanged || (prevDeclared.empty() && currDeclared.empty())) continue;

    anyDeclChanged = true;
    const auto affected = index_.affectedDocumentsForDeclarationChange(
        uriUtf8, prevDeclared, currDeclared);
    for (const auto &depUri : affected) {
      if (auto target = uriToEditor_.value(QString::fromStdString(depUri));
          target && target != editor) {
        toInvalidate.insert(target.data());
      }
    }
  }

  if (anyDeclChanged) {
    ++workspaceRevision_;
    for (SqlEditor *target : toInvalidate) {
      if (target) target->invalidateWorkspaceAnalysis(workspaceRevision_);
    }
  }
}

} // namespace quesail::desktop

void SqlEditor::invalidateWorkspaceAnalysis(std::uint64_t workspaceRevision) {
  if (queryGraph_) queryGraph_->setWorkspaceRevision(workspaceRevision);
  if (completionController_) completionController_->invalidate();
  if (diagnosticController_) diagnosticController_->invalidate();
  refreshInlayHints();
}
