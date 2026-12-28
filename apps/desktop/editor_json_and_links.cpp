#include "editor.hpp"
#include "editor_internal.hpp"
#include "editor_smart_indent.hpp"
#include "quesail/search_index.hpp"
#include "components.hpp"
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

namespace {
class StatusLanguageRefreshFilter final : public QObject {
public:
  StatusLanguageRefreshFilter(QObject *parent, std::function<void()> onLanguageChange)
      : QObject(parent), onLanguageChange_(std::move(onLanguageChange)) {}
  bool eventFilter(QObject *watched, QEvent *event) override {
    if (event && event->type() == QEvent::LanguageChange && onLanguageChange_)
      onLanguageChange_();
    return QObject::eventFilter(watched, event);
  }
private:
  std::function<void()> onLanguageChange_;
};
} // namespace

void bindLiveSqlDiagnosticStatus(SqlEditor *editor, QLabel *statusLabel, bool includeInsertHint) {
  if (!editor || !statusLabel)
    return;
  // INSERT hints, multi-cursor count, and background diagnostics render from
  // one state so the newest diagnostic survives a cursor move.
  struct Status {
    QString diagnostic, hint, detail;
    int cursorCount = 1;
  };
  auto state = std::make_shared<Status>();
  state->diagnostic = editor->diagnosticStatus().isEmpty() ? statusLabel->text() : editor->diagnosticStatus();
  statusLabel->setProperty("i18nSkip", true);
  statusLabel->setTextFormat(Qt::PlainText);
  auto updateStatus = [statusLabel, state] {
    const QString baseTooltip = quesail::trText(QStringLiteral("在本地检查 SQL。红色波浪线表示语法或对象错误，琥珀色表示警告。悬停可查看详情。元数据不完整时无法判断对象是否存在。"));
    const auto status = quesail::trText(state->diagnostic);
    auto full = state->hint.isEmpty() ? status : quesail::trText(state->hint);
    if (state->cursorCount > 1) {
      const QString mcPill = quesail::trText(QStringLiteral("%1 个光标")).arg(state->cursorCount);
      full = full.isEmpty() ? mcPill : QStringLiteral("%1 · %2").arg(mcPill, full);
    }
    statusLabel->setProperty("_fullStatusText", full);
    statusLabel->setText(statusLabel->fontMetrics().elidedText(full, Qt::ElideRight, statusLabel->maximumWidth()));
    QStringList lines;
    if (!state->hint.isEmpty()) lines << full.toHtmlEscaped() << status.toHtmlEscaped();
    if (!state->detail.isEmpty()) lines << quesail::trText(state->detail).toHtmlEscaped().replace('\n', "<br/>");
    statusLabel->setToolTip(lines.isEmpty() ? baseTooltip :
        QStringLiteral("<qt>%1<br/><br/>%2</qt>").arg(lines.join("<br/>"), baseTooltip.toHtmlEscaped()));
  };
  auto updateDetail = [editor, statusLabel, state, updateStatus] {
    const auto &diags = editor->diagnostics();
    // The status may already be localized. Derive severity from diagnostics.
    const bool hasError = std::any_of(diags.cbegin(), diags.cend(), [](const auto &d) {
      return d.error && !d.metadata && !d.safety;
    });
    const auto severity = hasError ? QStringLiteral("error") :
        diags.isEmpty() ? QString() : QStringLiteral("warning");
    if (statusLabel->property("sqlSeverity").toString() != severity) {
      statusLabel->setProperty("sqlSeverity", severity);
      statusLabel->style()->unpolish(statusLabel);
      statusLabel->style()->polish(statusLabel);
      statusLabel->update();
    }
    const auto detail = diags.isEmpty() ? QString() : diags.first().message;
    if (state->detail != detail || statusLabel->toolTip().isEmpty()) {
      state->detail = detail;
      updateStatus();
    }
  };
  QObject::connect(editor, &SqlEditor::diagnosticsChanged, statusLabel, updateDetail);
  QObject::connect(editor, &SqlEditor::multiCursorCountChanged, statusLabel,
                   [state, updateStatus](int count) {
                     state->cursorCount = count;
                     updateStatus();
                   });
  QObject::connect(editor, &SqlEditor::diagnosticStatusChanged, statusLabel,
                   [state, updateStatus](const QString &status) {
                     state->diagnostic = status;
                     updateStatus();
                   });
  statusLabel->installEventFilter(new StatusLanguageRefreshFilter(statusLabel, updateStatus));
  if (includeInsertHint) {
    QObject::connect(editor, &SqlEditor::insertPairHintChanged, statusLabel,
                     [state, updateStatus](const QString &hint) {
                       state->hint = hint;
                       updateStatus();
                     });
  }
  if (editor->diagnostics().isEmpty()) updateStatus();
  else updateDetail();
}

// ---------------------------------------------------------------------------
// Multi-cursor editing & NoSQL JSON alignment
// ---------------------------------------------------------------------------

QVector<QTextCursor> SqlEditor::allCursors() const {
  QVector<QTextCursor> all;
  all.reserve(1 + multiCursors_.size());
  all.append(textCursor());
  for (const QTextCursor &mc : multiCursors_)
    all.append(mc);
  return all;
}

void SqlEditor::clearMultiCursors() {
  if (multiCursors_.isEmpty())
    return;
  multiCursors_.clear();
  updateEditorSelections();
  viewport()->update();
  emit multiCursorCountChanged(1);
}

void SqlEditor::normalizeMultiCursors() {
  if (multiCursors_.isEmpty())
    return;
  const int pStart = textCursor().selectionStart();
  const int pEnd = textCursor().selectionEnd();
  multiCursors_.erase(std::remove_if(multiCursors_.begin(), multiCursors_.end(),
                                     [pStart, pEnd](const QTextCursor &c) {
                                       if (c.isNull())
                                         return true;
                                       const int s = c.selectionStart();
                                       const int e = c.selectionEnd();
                                       if (pStart == pEnd && s == e)
                                         return s == pStart;
                                       return s < pEnd && pStart < e;
                                     }),
                      multiCursors_.end());
  std::sort(multiCursors_.begin(), multiCursors_.end(),
            [](const QTextCursor &a, const QTextCursor &b) {
              return a.selectionStart() < b.selectionStart();
            });
  QVector<QTextCursor> deduped;
  deduped.reserve(multiCursors_.size());
  for (const QTextCursor &c : multiCursors_) {
    if (!deduped.isEmpty()) {
      const QTextCursor &prev = deduped.constLast();
      const bool sameZero = !c.hasSelection() && !prev.hasSelection() && c.position() == prev.position();
      const bool overlap = c.selectionStart() < prev.selectionEnd() && prev.selectionStart() < c.selectionEnd();
      if (sameZero || overlap)
        continue;
    }
    deduped.append(c);
  }
  multiCursors_ = std::move(deduped);
}

bool SqlEditor::selectNextOccurrence() {
  if (largeDocument_ || document()->characterCount() > sqlSelectionLimit + 1)
    return false;
  constexpr int kMaxMultiCursors = 200;
  if (multiCursors_.size() >= kMaxMultiCursors)
    return false;

  QTextCursor primary = textCursor();
  if (multiCursors_.isEmpty() && !primary.hasSelection()) {
    QTextCursor word = primary;
    word.select(QTextCursor::WordUnderCursor);
    if (!word.hasSelection() || word.selectedText().trimmed().isEmpty())
      return false;
    setTextCursor(word);
    updateEditorSelections();
    viewport()->update();
    return true;
  }

  const QString needle = primary.selectedText();
  if (needle.isEmpty())
    return false;

  auto occupied = [&](int start, int end) {
    auto overlaps = [&](const QTextCursor &c) {
      return start < c.selectionEnd() && c.selectionStart() < end;
    };
    if (overlaps(primary))
      return true;
    for (const QTextCursor &mc : multiCursors_) {
      if (overlaps(mc))
        return true;
    }
    return false;
  };

  int searchPos = multiCursors_.isEmpty()
      ? primary.selectionEnd()
      : multiCursors_.constLast().selectionEnd();

  const auto findNonOverlapping = [&](int fromPos, int limitPos) -> QTextCursor {
    int pos = fromPos;
    while (pos >= 0 && pos < limitPos) {
      QTextCursor found = document()->find(needle, pos, QTextDocument::FindCaseSensitively);
      if (found.isNull() || found.selectionStart() >= limitPos)
        return {};
      if (!occupied(found.selectionStart(), found.selectionEnd()))
        return found;
      pos = qMax(pos + 1, found.selectionEnd());
    }
    return {};
  };

  const int docEnd = qMax(0, document()->characterCount() - 1);
  QTextCursor match = findNonOverlapping(searchPos, docEnd);
  if (match.isNull() && searchPos > 0)
    match = findNonOverlapping(0, searchPos);
  if (match.isNull())
    return false;

  multiCursors_.append(match);
  updateEditorSelections();
  viewport()->update();
  emit multiCursorCountChanged(multiCursorCount());
  return true;
}

bool SqlEditor::startLinkedEditingAtCursor() {
  if (isReadOnly() || largeDocument_ || document()->characterCount() > sqlSelectionLimit + 1)
    return false;
  const int caretPos = textCursor().position();
  const auto hl = collectLocalSymbolHighlights(
      textSnapshot(), caretPos, diagnosticKind_, highlightDialect_, extension_,
      serverVersions(), diagnosticDatabase_, diagnosticSchema_, compilerMetadata_);
  if (!hl.linkedEditable || hl.ranges.size() < 2)
    return false;

  int primaryIdx = 0;
  for (int i = 0; i < hl.ranges.size(); ++i) {
    if (caretPos >= hl.ranges[i].first && caretPos <= hl.ranges[i].second) {
      primaryIdx = i;
      break;
    }
  }
  const int maxPos = qMax(0, document()->characterCount() - 1);
  auto makeSel = [&](const QPair<int, int> &r) {
    QTextCursor tc(document());
    tc.setPosition(qBound(0, r.first, maxPos));
    tc.setPosition(qBound(0, r.second, maxPos), QTextCursor::KeepAnchor);
    return tc;
  };

  multiCursors_.clear();
  setTextCursor(makeSel(hl.ranges[primaryIdx]));
  for (int i = 0; i < hl.ranges.size(); ++i) {
    if (i == primaryIdx)
      continue;
    multiCursors_.append(makeSel(hl.ranges[i]));
  }
  normalizeMultiCursors();
  updateEditorSelections();
  viewport()->update();
  emit multiCursorCountChanged(multiCursorCount());
  return true;
}

void SqlEditor::applyMultiCursorEdit(const std::function<void(QTextCursor &)> &fn) {
  if (multiCursors_.isEmpty() || !fn)
    return;

  struct IndexedCursor {
    QTextCursor cursor;
    bool isPrimary = false;
  };
  QVector<IndexedCursor> all;
  all.reserve(1 + multiCursors_.size());
  all.append({textCursor(), true});
  for (const QTextCursor &mc : multiCursors_)
    all.append({mc, false});

  std::sort(all.begin(), all.end(), [](const IndexedCursor &a, const IndexedCursor &b) {
    return a.cursor.selectionStart() > b.cursor.selectionStart();
  });

  QTextCursor editBlock = textCursor();
  editBlock.beginEditBlock();
  for (IndexedCursor &item : all)
    fn(item.cursor);
  editBlock.endEditBlock();

  QVector<QTextCursor> nextSecondary;
  nextSecondary.reserve(multiCursors_.size());
  for (const IndexedCursor &item : all) {
    if (item.isPrimary)
      setTextCursor(item.cursor);
    else
      nextSecondary.append(item.cursor);
  }
  multiCursors_ = std::move(nextSecondary);
  normalizeMultiCursors();
  updateEditorSelections();
  viewport()->update();
}

bool SqlEditor::handleMultiCursorKey(QKeyEvent *event) {
  if (multiCursors_.isEmpty() || isReadOnly())
    return false;

  const int key = event->key();
  const auto mods = event->modifiers();

  if (event->matches(QKeySequence::Paste)) {
    const QClipboard *cb = QApplication::clipboard();
    const QString clip = cb ? cb->text() : QString();
    QVector<QTextCursor> ordered = allCursors();
    std::sort(ordered.begin(), ordered.end(), [](const QTextCursor &a, const QTextCursor &b) {
      return a.selectionStart() < b.selectionStart();
    });
    QVector<EditorCursorRange> ranges;
    ranges.reserve(ordered.size());
    for (const QTextCursor &c : ordered)
      ranges.append({c.selectionStart(), c.selectionEnd()});
    const auto edits = planMultiCursorPaste(ranges, clip);
    if (edits.size() == ordered.size()) {
      QTextCursor editBlock = textCursor();
      editBlock.beginEditBlock();
      for (int i = edits.size() - 1; i >= 0; --i) {
        ordered[i].insertText(edits.at(i).text);
      }
      editBlock.endEditBlock();
      setTextCursor(ordered.first());
      multiCursors_.clear();
      for (int i = 1; i < ordered.size(); ++i)
        multiCursors_.append(ordered.at(i));
      normalizeMultiCursors();
      updateEditorSelections();
      viewport()->update();
    }
    event->accept();
    return true;
  }

  if (key == Qt::Key_Backspace && !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    applyMultiCursorEdit([](QTextCursor &c) {
      if (c.hasSelection())
        c.removeSelectedText();
      else
        c.deletePreviousChar();
    });
    event->accept();
    return true;
  }

  if (key == Qt::Key_Delete && !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    applyMultiCursorEdit([](QTextCursor &c) {
      if (c.hasSelection())
        c.removeSelectedText();
      else
        c.deleteChar();
    });
    event->accept();
    return true;
  }

  if ((key == Qt::Key_Return || key == Qt::Key_Enter) &&
      !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    const int iw = indentWidth_;
    const bool json = isJsonContext();
    const bool cmdDb = quesail::isCommandDatabase(diagnosticKind_);
    applyMultiCursorEdit([iw, json, cmdDb](QTextCursor &c) {
      quesail::ui::applySmartEnterToCursor(c, iw, json, cmdDb);
    });
    event->accept();
    return true;
  }

  if (key == Qt::Key_Tab && mods == Qt::NoModifier) {
    applyMultiCursorEdit([](QTextCursor &c) { c.insertText(QStringLiteral("    ")); });
    event->accept();
    return true;
  }

  if ((key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Home || key == Qt::Key_End) &&
      !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    const QTextCursor::MoveMode mode = mods.testFlag(Qt::ShiftModifier)
        ? QTextCursor::KeepAnchor
        : QTextCursor::MoveAnchor;
    const QTextCursor::MoveOperation op = (key == Qt::Key_Left) ? QTextCursor::Left
        : (key == Qt::Key_Right) ? QTextCursor::Right
        : (key == Qt::Key_Home) ? QTextCursor::StartOfBlock
                                : QTextCursor::EndOfBlock;
    auto moveOne = [op, mode](QTextCursor &c) { c.movePosition(op, mode); };
    QTextCursor p = textCursor();
    moveOne(p);
    setTextCursor(p);
    for (QTextCursor &mc : multiCursors_)
      moveOne(mc);
    normalizeMultiCursors();
    updateEditorSelections();
    viewport()->update();
    event->accept();
    return true;
  }

  const QString text = event->text();
  if (!text.isEmpty() && !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    const QChar first = text.at(0);
    if (text.size() == 1) {
      QChar closeCh;
      if (first == QLatin1Char('\'')) closeCh = QLatin1Char('\'');
      else if (first == QLatin1Char('"')) closeCh = QLatin1Char('"');
      else if (first == QLatin1Char('`')) closeCh = QLatin1Char('`');
      else if (first == QLatin1Char('(')) closeCh = QLatin1Char(')');
      else if (first == QLatin1Char('[')) closeCh = QLatin1Char(']');
      if (!closeCh.isNull() && wrapMultiCursorSelections(first, closeCh)) {
        event->accept();
        return true;
      }
    }
    if (first.isPrint() || text == QLatin1String(" ")) {
      applyMultiCursorEdit([&text](QTextCursor &c) { c.insertText(text); });
      event->accept();
      return true;
    }
  }

  if (key == Qt::Key_Up || key == Qt::Key_Down) {
    clearMultiCursors();
    return false;
  }

  return false;
}

bool SqlEditor::isJsonContext() const {
  return quesail::isMongoFamily(diagnosticKind_) ||
         quesail::supportsSearchIndexManagement(diagnosticKind_);
}

bool SqlEditor::transformJsonSelectionOrDocument(bool compact, QString *error) {
  if (isReadOnly()) {
    if (error)
      *error = quesail::trText(QStringLiteral("编辑器处于只读状态"));
    return false;
  }
  QTextCursor cursor = textCursor();
  const bool useSelection = cursor.hasSelection();
  const QString source = useSelection ? cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'))
                                      : toPlainText();
  if (source.trimmed().isEmpty()) {
    if (error)
      *error = quesail::trText(QStringLiteral("JSON 内容为空"));
    return false;
  }
  constexpr int kMaxFormatJsonBytes = 4 * 1024 * 1024;
  const QByteArray utf8 = source.toUtf8();
  if (utf8.size() > kMaxFormatJsonBytes) {
    if (error)
      *error = quesail::trText(QStringLiteral("JSON 内容超过 4 MB 上限"));
    return false;
  }
  QJsonParseError parseErr{};
  const QJsonDocument doc = QJsonDocument::fromJson(utf8, &parseErr);
  if (parseErr.error != QJsonParseError::NoError || doc.isNull()) {
    if (error) {
      *error = quesail::trText(QStringLiteral("JSON 语法错误（偏移 %1）：%2"))
                   .arg(parseErr.offset)
                   .arg(parseErr.errorString());
    }
    return false;
  }
  QString formatted = QString::fromUtf8(
      doc.toJson(compact ? QJsonDocument::Compact : QJsonDocument::Indented));
  if (!compact && formatted.endsWith(QLatin1Char('\n')))
    formatted.chop(1);

  clearMultiCursors();
  expandAllJsonFolds();
  QTextCursor editCursor = useSelection ? cursor : QTextCursor(document());
  if (!useSelection)
    editCursor.select(QTextCursor::Document);
  editCursor.beginEditBlock();
  editCursor.insertText(formatted);
  editCursor.endEditBlock();
  if (!useSelection) {
    QTextCursor top(document());
    top.setPosition(0);
    setTextCursor(top);
  }
  if (isJsonContext())
    recomputeJsonFolds();
  return true;
}

bool SqlEditor::formatJsonSelectionOrDocument(QString *error) {
  return transformJsonSelectionOrDocument(false, error);
}

bool SqlEditor::minifyJsonSelectionOrDocument(QString *error) {
  return transformJsonSelectionOrDocument(true, error);
}

void SqlEditor::scheduleJsonFolds(int delayMs) {
  jsonFoldTimer_.stop();
  if (!isJsonContext() || largeDocument_ || blockCount() <= 1 || blockCount() > 50000 ||
      document()->characterCount() > 1024 * 1024 + 1) {
    if (!jsonFolds_.isEmpty()) {
      jsonFolds_.clear();
      if (sqlGutter())
        sqlGutter()->update();
    }
    return;
  }
  jsonFoldTimer_.start(qMax(0, delayMs));
}

void SqlEditor::recomputeJsonFolds() {
  if (!isJsonContext() || largeDocument_)
    return;
  jsonFolds_ = quesail::ui::computeJsonFoldRanges(textSnapshot());
  jsonCollapsed_.erase(std::remove_if(jsonCollapsed_.begin(), jsonCollapsed_.end(),
                                      [this](const JsonCollapsedRange &fold) {
                                        return !fold.first.isValid() || !fold.last.isValid() ||
                                               jsonFolds_.value(fold.first.blockNumber(), -1) !=
                                                   fold.last.blockNumber();
                                      }),
                       jsonCollapsed_.end());
  applyJsonFolds();
}

void SqlEditor::applyJsonFolds() {
  const QScopedValueRollback<bool> guard(updatingJsonVisibility_, true);
  jsonCollapsedEnds_.clear();
  for (const JsonCollapsedRange &fold : jsonCollapsed_) {
    if (fold.first.isValid() && fold.last.isValid() &&
        fold.first.blockNumber() < fold.last.blockNumber()) {
      jsonCollapsedEnds_.insert(fold.first.blockNumber(), fold.last.blockNumber());
    }
  }
  if (!jsonHidden_.isEmpty() || !jsonCollapsedEnds_.isEmpty()) {
    for (QTextBlock &block : jsonHidden_) {
      if (block.isValid()) {
        block.setVisible(true);
        block.setLineCount(block.layout() ? qMax(1, block.layout()->lineCount()) : 1);
      }
    }
    jsonHidden_.clear();
    int hiddenThrough = -1;
    for (auto it = jsonCollapsedEnds_.cbegin(); it != jsonCollapsedEnds_.cend(); ++it) {
      const int first = qMax(it.key(), hiddenThrough) + 1;
      for (QTextBlock b = document()->findBlockByNumber(first);
           b.isValid() && b.blockNumber() <= it.value(); b = b.next()) {
        b.setVisible(false);
        b.setLineCount(0);
        jsonHidden_.append(b);
      }
      hiddenThrough = qMax(hiddenThrough, it.value());
    }
    const QTextCursor caret = textCursor();
    if (!caret.hasSelection() && !caret.block().isVisible()) {
      QTextBlock visible = caret.block();
      while (visible.isValid() && !visible.isVisible())
        visible = visible.previous();
      if (visible.isValid())
        setTextCursor(QTextCursor(visible));
    }
    document()->markContentsDirty(0, document()->characterCount());
    if (auto *layout = qobject_cast<QPlainTextDocumentLayout *>(document()->documentLayout())) {
      layout->requestUpdate();
      emit layout->documentSizeChanged(layout->documentSize());
    }
    viewport()->update();
  }
  if (sqlGutter())
    sqlGutter()->update();
}

void SqlEditor::expandAllJsonFolds() {
  if (jsonCollapsed_.isEmpty() && jsonHidden_.isEmpty())
    return;
  jsonCollapsed_.clear();
  applyJsonFolds();
}

void SqlEditor::revealJsonLine(const QTextBlock &block) {
  if (!block.isValid() || block.isVisible() || updatingJsonVisibility_)
    return;
  const int line = block.blockNumber();
  jsonCollapsed_.erase(std::remove_if(jsonCollapsed_.begin(), jsonCollapsed_.end(),
                                      [line](const JsonCollapsedRange &fold) {
                                        return fold.first.blockNumber() < line &&
                                               fold.last.blockNumber() >= line;
                                      }),
                       jsonCollapsed_.end());
  applyJsonFolds();
}

int SqlEditor::jsonFoldAtLine(int line) const {
  if (jsonCollapsedEnds_.contains(line))
    return line;
  auto it = jsonFolds_.upperBound(line);
  while (it != jsonFolds_.cbegin()) {
    --it;
    if (it.value() >= line)
      return it.key();
  }
  return -1;
}

bool SqlEditor::toggleJsonFoldAtLine(int line) {
  if (!isJsonContext())
    return false;
  if (jsonFoldTimer_.isActive()) {
    jsonFoldTimer_.stop();
    recomputeJsonFolds();
  }
  auto active = std::find_if(jsonCollapsed_.begin(), jsonCollapsed_.end(),
                             [line](const JsonCollapsedRange &fold) {
                               return fold.first.blockNumber() == line;
                             });
  if (active != jsonCollapsed_.end()) {
    jsonCollapsed_.erase(active);
  } else {
    const int last = jsonFolds_.value(line, -1);
    if (last <= line)
      return false;
    jsonCollapsed_.append({document()->findBlockByNumber(line),
                           document()->findBlockByNumber(last)});
  }
  applyJsonFolds();
  return true;
}

void SqlEditor::foldAllJsonBlocks() {
  if (!isJsonContext())
    return;
  if (jsonFoldTimer_.isActive()) {
    jsonFoldTimer_.stop();
    recomputeJsonFolds();
  }
  jsonCollapsed_.clear();
  for (auto it = jsonFolds_.cbegin(); it != jsonFolds_.cend(); ++it) {
    jsonCollapsed_.append({document()->findBlockByNumber(it.key()),
                           document()->findBlockByNumber(it.value())});
  }
  applyJsonFolds();
}

void SqlEditor::unfoldAllJsonBlocks() {
  expandAllJsonFolds();
}
