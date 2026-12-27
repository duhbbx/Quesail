#include "editor.hpp"
#include "editor_internal.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/lint_cst_rules.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "json_code_view.hpp"
#include "sql_i18n_adapter.hpp"
#include "sql_editor_refactoring_helpers.hpp"
#include "sql_refactoring_preview_dialog.hpp"
#include "sql_workspace_usages_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include <QApplication>
#include <QClipboard>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QMessageBox>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
#include <algorithm>
#include <memory>

QVector<SqlQuickFix> SqlEditor::quickFixesAtCursor() const {
  if (isReadOnly() || largeDocument_) return {};
  const int pos = textCursor().position();
  QVector<SqlQuickFix> out;
  auto pushUnique = [&](const SqlQuickFix &f) {
    if (f.edits.isEmpty()) return;
    for (const auto &existing : out) {
      if (existing.id == f.id && existing.title == f.title) return;
    }
    out.push_back(f);
  };
  for (const auto &d : diagnostics_) {
    if (d.begin <= pos && pos <= d.end) {
      for (const auto &f : d.quickFixes) pushUnique(f);
    }
  }
  for (const auto &f : localQuickFixes_) {
    const bool hit = std::any_of(f.edits.cbegin(), f.edits.cend(), [&](const SqlTextEdit &e) {
      return e.begin <= pos && pos <= e.end;
    });
    if (hit) pushUnique(f);
  }
  if (out.isEmpty() && document()->characterCount() <= 65536) {
    const auto docSnap = documentSnapshot();
    const QString text = docSnap ? docSnap->text() : textSnapshot();
    const auto known = quesail::compilerProfileFor(diagnosticKind_, serverVersions_);
    const auto profile = known.value_or(quesail::sql::compiler::DialectProfile{quesail::sql::compiler::Dialect::PostgreSQL});
    quesail::sql::compiler::LanguageOptions lang;
    lang.extension = profile.extension;
    lang.setServerVersions(serverVersions_);
    const bool useDocSnap = !compilerMetadata_ && docSnap &&
                            docSnap->dialect() == profile.dialect &&
                            docSnap->extension() == profile.extension &&
                            docSnap->versions() == serverVersions_ &&
                            docSnap->text() == text;
    const QByteArray bytes = useDocSnap ? docSnap->utf8() : text.toUtf8();
    const auto bytePos = std::size_t(text.left(pos).toUtf8().size());
    quesail::MetadataCatalog cat(compilerMetadata_);
    quesail::sql::compiler::NameResolutionContext ctx{diagnosticDatabase_.toStdString(), diagnosticSchema_.toStdString(), profile.dialect};
    const std::shared_ptr<const quesail::sql::compiler::Compilation> comp =
        useDocSnap
            ? docSnap->syntaxCompilation(lang, ctx)
            : std::shared_ptr<const quesail::sql::compiler::Compilation>(
                  quesail::sql::compiler::compile(
                      profile.dialect, bytes.toStdString(), lang,
                      compilerMetadata_ ? &cat : nullptr, ctx));
    auto appendFixes = [&](const std::vector<quesail::sql::compiler::QuickFix> &fixes, bool checkCursorRange) {
      for (const auto &f : fixes) {
        SqlQuickFix mapped;
        mapped.id = QString::fromStdString(f.id);
        mapped.title = quesail::desktop::localizeSqlQuickFixTitle(
            mapped.id, QString::fromStdString(f.title));
        mapped.isPreferred = f.isPreferred;
        bool overlapsPos = !checkCursorRange;
        for (const auto &e : f.edits) {
          if (e.range.end > std::size_t(bytes.size()) || e.range.begin > e.range.end) continue;
          if (e.range.begin <= bytePos && bytePos <= e.range.end)
            overlapsPos = true;
          const int b = useDocSnap
                            ? docSnap->utf16OffsetForByte(e.range.begin)
                            : QString::fromUtf8(bytes.constData(), int(e.range.begin)).size();
          const int en = useDocSnap
                             ? docSnap->utf16OffsetForByte(e.range.end)
                             : QString::fromUtf8(bytes.constData(), int(e.range.end)).size();
          mapped.edits.push_back({b, en, QString::fromStdString(e.replacement)});
        }
        if (overlapsPos)
          pushUnique(mapped);
      }
    };
    const auto buildLintOpts = [&]() {
      quesail::sql::optimizer::LintOptions lintOpts;
      const QString cfgJson = diagnosticController_->lintRuleConfigJson();
      if (!cfgJson.isEmpty()) {
        if (const auto parsed =
                quesail::sql::optimizer::LintOptions::parseJsonConfig(cfgJson.toStdString())) {
          lintOpts = *parsed;
        }
      }
      for (const QString &rule : diagnosticController_->disabledLintRules()) {
        const QString trimmed = rule.trimmed();
        if (!trimmed.isEmpty())
          lintOpts.disabledRules.insert(trimmed.toStdString());
      }
      return lintOpts;
    };
    if (comp) {
      const auto computed = quesail::sql::compiler::computeSqlQuickFixes(
          profile.dialect, bytes.toStdString(), *comp, compilerMetadata_ ? &cat : nullptr, ctx, bytePos);
      appendFixes(computed, false);
      if (diagnosticController_->staticLintEnabled() && comp->syntaxValid) {
        const auto lintOpts = buildLintOpts();
        for (const auto &ld : quesail::sql::optimizer::lintSql(
                 profile.dialect, bytes.toStdString(), *comp,
                 compilerMetadata_ ? &cat : nullptr, ctx, lintOpts)) {
          if (ld.range.begin <= bytePos && bytePos <= ld.range.end)
            appendFixes(ld.quickFixes, false);
        }
      }
    }
    if (diagnosticController_->staticLintEnabled()) {
      const auto lintOpts = buildLintOpts();
      const auto greenRoot =
          (cstSession_ && cstSession_->greenRoot() && cstSession_->text() == bytes.toStdString())
              ? cstSession_->greenRoot()
              : quesail::sql::cst::parseSqlCst(profile.dialect, bytes.toStdString(), lang).green;
      if (greenRoot) {
        appendFixes(
            quesail::sql::optimizer::computeCstLintQuickFixes(*greenRoot, bytes.toStdString(), lintOpts),
            true);
      }
    }
  }
  return out;
}

bool SqlEditor::applyQuickFix(const SqlQuickFix &fix) {
  if (isReadOnly() || fix.edits.isEmpty()) return false;
  auto edits = fix.edits;
  std::sort(edits.begin(), edits.end(), [](const SqlTextEdit &a, const SqlTextEdit &b) {
    return a.begin != b.begin ? a.begin > b.begin : a.end > b.end;
  });
  const int maxPos = qMax(0, document()->characterCount() - 1);
  QTextCursor tc = textCursor();
  tc.beginEditBlock();
  for (const auto &e : edits) {
    const int b = qBound(0, e.begin, maxPos);
    const int en = qBound(b, e.end, maxPos);
    tc.setPosition(b);
    tc.setPosition(en, QTextCursor::KeepAnchor);
    tc.insertText(e.replacement);
  }
  tc.endEditBlock();
  setTextCursor(tc);
  diagnosticCard_->hide();
  return true;
}

int SqlEditor::applyAllQuickFixes() {
  if (isReadOnly())
    return 0;
  struct CandidateFix {
    bool preferred = false;
    int begin = 0;
    int end = 0;
    QVector<SqlTextEdit> edits;
  };
  QVector<CandidateFix> candidates;
  auto pushFix = [&candidates](const SqlQuickFix &f) {
    if (f.edits.isEmpty())
      return;
    int minBegin = std::numeric_limits<int>::max();
    int maxEnd = 0;
    for (const auto &e : f.edits) {
      minBegin = qMin(minBegin, e.begin);
      maxEnd = qMax(maxEnd, e.end);
    }
    candidates.push_back({f.isPreferred, minBegin, maxEnd, f.edits});
  };
  for (const auto &diag : diagnostics_) {
    if (diag.quickFixes.isEmpty())
      continue;
    int chosen = 0;
    for (int i = 0; i < diag.quickFixes.size(); ++i) {
      if (diag.quickFixes.at(i).isPreferred) {
        chosen = i;
        break;
      }
    }
    pushFix(diag.quickFixes.at(chosen));
  }
  if (candidates.isEmpty()) {
    for (const auto &f : localQuickFixes_) {
      if (f.isPreferred)
        pushFix(f);
    }
  }
  if (candidates.isEmpty())
    return 0;
  std::sort(candidates.begin(), candidates.end(), [](const CandidateFix &a, const CandidateFix &b) {
    if (a.preferred != b.preferred)
      return a.preferred > b.preferred;
    if (a.begin != b.begin)
      return a.begin < b.begin;
    return a.end < b.end;
  });
  QVector<SqlTextEdit> acceptedEdits;
  int appliedCount = 0;
  const auto overlapsAccepted = [&acceptedEdits](const SqlTextEdit &e) {
    for (const auto &existing : acceptedEdits) {
      if (e.begin == e.end && existing.begin == existing.end) {
        if (e.begin == existing.begin)
          return true;
      } else if (e.begin < existing.end && existing.begin < e.end) {
        return true;
      }
    }
    return false;
  };
  for (const auto &cand : candidates) {
    bool conflict = false;
    for (const auto &e : cand.edits) {
      if (overlapsAccepted(e)) {
        conflict = true;
        break;
      }
    }
    if (conflict)
      continue;
    for (const auto &e : cand.edits)
      acceptedEdits.push_back(e);
    ++appliedCount;
  }
  if (acceptedEdits.isEmpty())
    return 0;
  std::sort(acceptedEdits.begin(), acceptedEdits.end(), [](const SqlTextEdit &a, const SqlTextEdit &b) {
    return a.begin != b.begin ? a.begin > b.begin : a.end > b.end;
  });
  const int maxPos = qMax(0, document()->characterCount() - 1);
  QTextCursor tc = textCursor();
  tc.beginEditBlock();
  for (const auto &e : acceptedEdits) {
    const int b = qBound(0, e.begin, maxPos);
    const int en = qBound(b, e.end, maxPos);
    tc.setPosition(b);
    tc.setPosition(en, QTextCursor::KeepAnchor);
    tc.insertText(e.replacement);
  }
  tc.endEditBlock();
  setTextCursor(tc);
  diagnosticCard_->hide();
  return appliedCount;
}

void SqlEditor::setWorkspaceDocumentProvider(std::function<QVector<WorkspaceSqlDocument>()> provider) {
  workspaceDocumentProvider_ = std::move(provider);
}

bool SqlEditor::runRefactoring(quesail::sql::compiler::RefactoringKind kind) {
  if (isReadOnly() || largeDocument_)
    return false;
  const QString snap = textSnapshot();
  const QByteArray bytes = snap.toUtf8();
  const QTextCursor tc = textCursor();
  const int selStart16 = qBound(0, tc.selectionStart(), snap.size());
  const int selEnd16 = qBound(selStart16, tc.selectionEnd(), snap.size());
  const std::size_t byteBegin = std::size_t(snap.left(selStart16).toUtf8().size());
  const std::size_t byteEnd = std::size_t(snap.left(selEnd16).toUtf8().size());

  const auto [dialect, lang] = editorCompilerContext();
  quesail::sql::compiler::RefactoringRequest req;
  req.dialect = dialect;
  req.extension = lang.extension;
  req.kind = kind;
  req.uri = "file:///current.sql";
  req.source.assign(bytes.constData(), std::size_t(bytes.size()));
  req.selection = {byteBegin, byteEnd};

  QVector<WorkspaceSqlDocument> wsDocs;
  if (workspaceDocumentProvider_)
    wsDocs = workspaceDocumentProvider_();
  quesail::sql::compiler::SqlWorkspaceStubIndex wsIndex;
  const bool isSafeRename =
      kind == quesail::sql::compiler::RefactoringKind::SafeRenameSymbol;
  const auto hydration = quesail::desktop::hydrateRefactoringWorkspaceIndex(
      wsIndex, wsDocs, this, compilerMetadata_, dialect, lang, diagnosticDatabase_, isSafeRename);
  req.uri = hydration.currentUri.toStdString();
  const bool hasWorkspace = hydration.hasWorkspace;

  if (kind == quesail::sql::compiler::RefactoringKind::ExtractCte ||
      kind == quesail::sql::compiler::RefactoringKind::SubqueryToCte) {
    const QString dialogTitle =
        kind == quesail::sql::compiler::RefactoringKind::SubqueryToCte
            ? quesail::trText(QStringLiteral("子查询转为 CTE"))
            : quesail::trText(QStringLiteral("提取为 CTE"));
    const QString defaultName =
        kind == quesail::sql::compiler::RefactoringKind::SubqueryToCte
            ? QStringLiteral("subq_cte")
            : QStringLiteral("cte_extracted");
    bool ok = false;
    const QString cteName = QInputDialog::getText(
        this,
        dialogTitle,
        quesail::trText(QStringLiteral("CTE 名称：")),
        QLineEdit::Normal,
        defaultName,
        &ok).trimmed();
    if (!ok || cteName.isEmpty())
      return false;
    req.newName = cteName.toStdString();
  } else if (isSafeRename) {
    const QString selected = tc.selectedText().trimmed();
    bool ok = false;
    const QString newName = QInputDialog::getText(
        this,
        quesail::trText(QStringLiteral("安全重命名符号")),
        quesail::trText(QStringLiteral("新名称：")),
        QLineEdit::Normal,
        selected,
        &ok).trimmed();
    if (!ok || newName.isEmpty())
      return false;
    req.newName = newName.toStdString();
  }

  quesail::MetadataCatalog cat(compilerMetadata_);
  const quesail::sql::compiler::NameResolutionContext ctx{
      diagnosticDatabase_.toStdString(), diagnosticSchema_.toStdString(), dialect};
  auto plan = quesail::sql::compiler::planRefactoring(
      req, compilerMetadata_ ? &cat : nullptr, hasWorkspace ? &wsIndex : nullptr, ctx);
  if (!plan.applicable && plan.conflicts.empty()) {
    QMessageBox::information(
        this,
        quesail::trText(QStringLiteral("代码重构")),
        quesail::trText(QStringLiteral("当前位置或选区不满足该重构条件。")));
    return false;
  }

  plan.title = quesail::desktop::localizeRefactoringTitle(
                   QString::fromStdString(plan.id), QString::fromStdString(plan.title))
                   .toStdString();
  const auto &wsDocIndexByUri = hydration.wsDocIndexByUri;
  quesail::desktop::populateRefactoringFilePreviews(
      plan, hydration.currentUri, wsDocs, wsDocIndexByUri, compilerMetadata_);

  SqlRefactoringPreviewDialog dlg(plan, this);
  if (dlg.exec() != QDialog::Accepted)
    return false;

  const auto toQuickFix = [&](const quesail::sql::compiler::RefactoringFileEdit &fe,
                              const QByteArray &utf8Bytes) {
    SqlQuickFix qf;
    qf.id = QString::fromStdString(plan.id);
    qf.title = quesail::desktop::localizeSqlQuickFixTitle(
        qf.id, QString::fromStdString(plan.title));
    for (const auto &e : fe.edits) {
      if (e.range.end > std::size_t(utf8Bytes.size()) || e.range.begin > e.range.end)
        continue;
      const int b = QString::fromUtf8(utf8Bytes.constData(), int(e.range.begin)).size();
      const int en = QString::fromUtf8(utf8Bytes.constData(), int(e.range.end)).size();
      qf.edits.push_back({b, en, QString::fromStdString(e.replacement)});
    }
    return qf;
  };

  bool anyApplied = false;
  for (const auto &fe : plan.fileEdits) {
    if (fe.uri == req.uri) {
      if (applyQuickFix(toQuickFix(fe, bytes)))
        anyApplied = true;
      continue;
    }
    const QString feUri = QString::fromStdString(fe.uri);
    const int idx = wsDocIndexByUri.value(feUri, -1);
    if (idx < 0 || !wsDocs[idx].editor || wsDocs[idx].editor->isReadOnly())
      continue;
    const QByteArray targetBytes = wsDocs[idx].sql.toUtf8();
    if (wsDocs[idx].editor->applyQuickFix(toQuickFix(fe, targetBytes)))
      anyApplied = true;
  }
  return anyApplied;
}

bool SqlEditor::renameSymbolAtCursor(const QString &newName) {
  if (isReadOnly() || largeDocument_)
    return false;
  const QString snap = textSnapshot();
  const auto hl = collectLocalSymbolHighlights(
      snap, textCursor().position(), diagnosticKind_, highlightDialect_, extension_,
      serverVersions(), diagnosticDatabase_, diagnosticSchema_, compilerMetadata_);
  using SK = quesail::sql::compiler::SqlSymbolKind;
  const bool semanticRenameable = !hl.ranges.isEmpty() &&
      (hl.kind == SK::Table || hl.kind == SK::View || hl.kind == SK::Cte ||
       hl.kind == SK::Alias || hl.kind == SK::Column || hl.kind == SK::Parameter ||
       hl.kind == SK::Variable || hl.kind == SK::Constant || hl.kind == SK::Cursor ||
       hl.kind == SK::Function || hl.kind == SK::Procedure || hl.kind == SK::Package);
  if (!semanticRenameable)
    return renameSqlAliasAtCursor(newName);

  QVector<QPair<int, int>> targets = hl.ranges;
  std::sort(targets.begin(), targets.end(), [](const auto &a, const auto &b) {
    return a.first != b.first ? a.first > b.first : a.second > b.second;
  });
  QVector<QPair<int, int>> deduped;
  for (const auto &r : targets) {
    if (!deduped.isEmpty() && r.second > deduped.last().first)
      continue;
    deduped.push_back(r);
  }
  QString currentDisplay = hl.name;
  if (currentDisplay.isEmpty() && !deduped.isEmpty())
    currentDisplay = snap.mid(deduped.last().first, deduped.last().second - deduped.last().first);
  const bool interactive = newName.trimmed().isEmpty();
  QString chosen = newName.trimmed();
  if (chosen.isEmpty()) {
    bool ok = false;
    chosen = QInputDialog::getText(
        this,
        quesail::trText(QStringLiteral("重命名符号")),
        quesail::trText(QStringLiteral("新名称：")),
        QLineEdit::Normal,
        currentDisplay,
        &ok).trimmed();
    if (!ok || chosen.isEmpty())
      return false;
  }
  if (chosen == currentDisplay)
    return false;

  if (hl.kind == SK::Cte || hl.kind == SK::Alias || hl.kind == SK::Table || hl.kind == SK::View ||
      hl.kind == SK::Parameter || hl.kind == SK::Variable || hl.kind == SK::Constant ||
      hl.kind == SK::Cursor || hl.kind == SK::Function || hl.kind == SK::Procedure ||
      hl.kind == SK::Package) {
    const auto [renameDialect, lang] = editorCompilerContext();
    const bool usableCat = compilerMetadata_ && compilerMetadata_->usable() &&
                           compilerMetadata_->database == diagnosticDatabase_ &&
                           compilerMetadata_->schema == diagnosticSchema_;
    quesail::MetadataCatalog cat(compilerMetadata_);
    const quesail::sql::compiler::NameResolutionContext ctx{
        diagnosticDatabase_.toStdString(), diagnosticSchema_.toStdString(), renameDialect};
    const QByteArray bytes = snap.toUtf8();
    const std::string utf8(bytes.constData(), std::size_t(bytes.size()));
    const std::size_t byteOffset = std::size_t(snap.left(textCursor().position()).toUtf8().size());
    const auto plan = quesail::sql::compiler::computeSqlRenameEditsInScript(
        renameDialect, utf8, lang, usableCat ? &cat : nullptr, ctx, byteOffset, chosen.toStdString());
    if (plan.ok && !plan.edits.empty()) {
      auto sortedEdits = plan.edits;
      std::sort(sortedEdits.begin(), sortedEdits.end(),
                [](const quesail::sql::compiler::TextEdit &a,
                   const quesail::sql::compiler::TextEdit &b) {
                  return a.range.begin != b.range.begin
                      ? a.range.begin > b.range.begin
                      : a.range.end > b.range.end;
                });
      QTextCursor tc = textCursor();
      tc.beginEditBlock();
      for (const auto &ed : sortedEdits) {
        if (ed.range.end > std::size_t(bytes.size()) || ed.range.begin > ed.range.end)
          continue;
        const int start16 = QString::fromUtf8(bytes.constData(), int(ed.range.begin)).size();
        const int end16 = QString::fromUtf8(bytes.constData(), int(ed.range.end)).size();
        tc.setPosition(start16);
        tc.setPosition(end16, QTextCursor::KeepAnchor);
        tc.insertText(QString::fromStdString(ed.replacement));
      }
      tc.endEditBlock();
      setTextCursor(tc);
      return true;
    }
    if (!plan.ok && !plan.error.empty()) {
      if (interactive) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("重命名失败")),
            QString::fromStdString(plan.error));
      }
      return false;
    }
  }

  const auto applyDelimiters = [](const QString &orig, const QString &rep) -> QString {
    if (rep.size() >= 2 &&
        ((rep.startsWith(QLatin1Char('"')) && rep.endsWith(QLatin1Char('"'))) ||
         (rep.startsWith(QLatin1Char('`')) && rep.endsWith(QLatin1Char('`'))) ||
         (rep.startsWith(QLatin1Char('[')) && rep.endsWith(QLatin1Char(']'))))) {
      return rep;
    }
    if (orig.size() >= 2) {
      if (orig.startsWith(QLatin1Char('"')) && orig.endsWith(QLatin1Char('"')))
        return QLatin1Char('"') + rep + QLatin1Char('"');
      if (orig.startsWith(QLatin1Char('`')) && orig.endsWith(QLatin1Char('`')))
        return QLatin1Char('`') + rep + QLatin1Char('`');
      if (orig.startsWith(QLatin1Char('[')) && orig.endsWith(QLatin1Char(']')))
        return QLatin1Char('[') + rep + QLatin1Char(']');
    }
    return rep;
  };

  QTextCursor tc = textCursor();
  tc.beginEditBlock();
  for (const auto &r : deduped) {
    const QString origToken = snap.mid(r.first, r.second - r.first);
    tc.setPosition(r.first);
    tc.setPosition(r.second, QTextCursor::KeepAnchor);
    tc.insertText(applyDelimiters(origToken, chosen));
  }
  tc.endEditBlock();
  setTextCursor(tc);
  return true;
}

