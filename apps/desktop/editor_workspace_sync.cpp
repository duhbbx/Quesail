#include "editor_workspace_sync.hpp"
#include "editor.hpp"
#include "editor_completion.hpp"
#include "editor_diagnostics.hpp"
#include "editor_lsp_session.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include <QRunnable>
#include <QThreadPool>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <utility>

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

class LspSyncRunnable final : public QRunnable {
public:
  LspSyncRunnable(std::function<void()> fn,
                  std::mutex *stateMutex,
                  std::condition_variable *idleCv,
                  int *inFlight,
                  bool *stopping)
      : fn_(std::move(fn)),
        stateMutex_(stateMutex),
        idleCv_(idleCv),
        inFlight_(inFlight),
        stopping_(stopping) {
    setAutoDelete(true);
  }
  void run() override {
    bool shouldRun = false;
    {
      std::lock_guard<std::mutex> lock(*stateMutex_);
      shouldRun = !(*stopping_);
    }
    if (shouldRun) {
      try {
        if (fn_) fn_();
      } catch (...) {
      }
    }
    {
      std::lock_guard<std::mutex> lock(*stateMutex_);
      --(*inFlight_);
      if (*inFlight_ == 0)
        idleCv_->notify_all();
    }
  }

private:
  std::function<void()> fn_;
  std::mutex *stateMutex_;
  std::condition_variable *idleCv_;
  int *inFlight_;
  bool *stopping_;
};

struct LspSyncPool {
  QThreadPool pool;
  std::mutex stateMutex;
  std::condition_variable idleCv;
  int inFlight = 0;
  bool stopping = false;

  LspSyncPool() {
    pool.setMaxThreadCount(1);
    pool.setStackSize(quesail::sql::compiler::workerStackBytes);
    pool.setExpiryTimeout(10000);
  }

  ~LspSyncPool() {
    {
      std::unique_lock<std::mutex> lock(stateMutex);
      stopping = true;
      idleCv.wait(lock, [this] { return inFlight == 0; });
    }
    pool.waitForDone();
  }

  void submit(std::function<void()> task) {
    {
      std::lock_guard<std::mutex> lock(stateMutex);
      if (stopping)
        return;
      ++inFlight;
    }
    pool.start(new LspSyncRunnable(std::move(task), &stateMutex, &idleCv, &inFlight, &stopping));
  }
};

void enqueueLspSync(std::function<void()> task) {
  // Ensure EditorLspSession::shared() is constructed before syncPool so
  // ~LspSyncPool() drains all workers before ~EditorLspSession() runs.
  (void)EditorLspSession::shared();
  static LspSyncPool syncPool;
  syncPool.submit(std::move(task));
}

void mirrorDocumentToLspAsync(std::string uri,
                              quesail::sql::compiler::Dialect dialect,
                              std::string sql) {
  if (uri.empty()) return;
  enqueueLspSync([uri = std::move(uri), dialect, sql = std::move(sql)]() {
    EditorLspSession::shared().syncDocument(uri, dialect, sql);
  });
}

void mirrorCloseToLspAsync(std::string uri) {
  if (uri.empty()) return;
  enqueueLspSync([uri = std::move(uri)]() {
    EditorLspSession::shared().closeDocument(uri);
  });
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
    const std::string oldUri = existing->uri.toStdString();
    uriToEditor_.remove(existing->uri);
    index_.removeDocument(oldUri);
    mirrorCloseToLspAsync(oldUri);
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
  const std::string uriUtf8 = it->uri.toStdString();
  uriToEditor_.remove(it->uri);
  index_.removeDocument(uriUtf8);
  mirrorCloseToLspAsync(uriUtf8);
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
    mirrorDocumentToLspAsync(uriUtf8, dialect, sql);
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
