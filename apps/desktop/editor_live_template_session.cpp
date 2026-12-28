// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_live_template_session.hpp"
#include "editor.hpp"
#include "editor_completion.hpp"
#include "editor_completion_popup.hpp"
#include "quesail/i18n.hpp"

#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QKeyEvent>
#include <QModelIndex>
#include <QPlainTextEdit>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <algorithm>

namespace quesail::ui {
namespace {

constexpr const char *kLiveTemplateCtrlProp = "quesailLiveTemplateController";
constexpr int kMaxCompletionTemplates = 16;

bool isWordChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

bool isIdentBoundaryChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$') ||
           ch == QLatin1Char('`') || ch == QLatin1Char('"') || ch == QLatin1Char('[') || ch == QLatin1Char(']');
}

void shiftSpan(int &start, int &length, int editPos, int removed, int added) {
    const int delta = added - removed;
    const int end = start + length;
    if (editPos + removed <= start) {
        start += delta;
    } else if (editPos >= end) {
        // After span — unchanged.
    } else {
        if (editPos <= start) {
            const int cutFromStart = qMin(length, (editPos + removed) - start);
            start = editPos + added;
            length = qMax(0, length - cutFromStart);
        } else {
            const int overlap = qMin(end - editPos, removed);
            length = qMax(0, length - overlap + added);
        }
    }
}

QString compactPreview(const QString &body, const quesail::LiveTemplateContext &ctx) {
    QString preview = quesail::parseLiveTemplateBody(body, 0, 0, {}, ctx).expandedText;
    preview.replace(QLatin1Char('\r'), QLatin1Char(' '));
    preview.replace(QLatin1Char('\n'), QLatin1Char(' '));
    preview = preview.simplified();
    if (preview.size() > 96)
        preview = preview.left(96);
    return preview;
}

} // namespace

SqlLiveTemplateController *SqlLiveTemplateController::install(
    QPlainTextEdit *editor,
    std::function<quesail::DatabaseKind()> dialectProvider) {
    return install(editor, [dp = std::move(dialectProvider)] {
        EditorContext ctx;
        if (dp)
            ctx.dialect = dp();
        return ctx;
    });
}

SqlLiveTemplateController *SqlLiveTemplateController::install(
    QPlainTextEdit *editor,
    std::function<EditorContext()> contextProvider) {
    if (!editor)
        return nullptr;
    if (auto *existing = forEditor(editor)) {
        if (contextProvider)
            existing->contextProvider_ = std::move(contextProvider);
        return existing;
    }
    return new SqlLiveTemplateController(editor, std::move(contextProvider));
}

SqlLiveTemplateController *SqlLiveTemplateController::forEditor(const QPlainTextEdit *editor) {
    if (!editor)
        return nullptr;
    return qobject_cast<SqlLiveTemplateController *>(
        editor->property(kLiveTemplateCtrlProp).value<QObject *>());
}

SqlLiveTemplateController::SqlLiveTemplateController(
    QPlainTextEdit *editor,
    std::function<EditorContext()> contextProvider)
    : QObject(editor), editor_(editor), contextProvider_(std::move(contextProvider)) {
    editor_->setProperty(kLiveTemplateCtrlProp, QVariant::fromValue(static_cast<QObject *>(this)));
    editor_->installEventFilter(this);
    if (editor_->document()) {
        connect(editor_->document(), &QTextDocument::contentsChange, this,
                [this](int pos, int removed, int added) { onContentsChange(pos, removed, added); });
    }
}

quesail::LiveTemplateContext SqlLiveTemplateController::buildExpansionContext() const {
    quesail::LiveTemplateContext out;
    if (contextProvider_) {
        const EditorContext c = contextProvider_();
        out.dialect = c.dialect;
        out.database = c.database;
        out.schema = c.schema;
        out.user = c.user;
    }
    if (const QClipboard *cb = QApplication::clipboard())
        out.clipboard = cb->text();
    const auto settings = quesail::loadLiveTemplateSettings();
    out.keywordCase = settings.followKeywordCase
                          ? quesail::liveTemplateKeywordCase()
                          : quesail::LiveTemplateKeywordCase::Preserve;
    return out;
}

bool SqlLiveTemplateController::completionPopupVisible() const {
    if (!editor_)
        return false;
    const auto popups = editor_->findChildren<QWidget *>(QStringLiteral("sqlCompletionPopup"));
    for (int i = 0; i < int(popups.size()); ++i) {
        if (popups.at(i) && popups.at(i)->isVisible())
            return true;
    }
    return false;
}

bool SqlLiveTemplateController::eventFilter(QObject *watched, QEvent *event) {
    if (watched == editor_ && event && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (editor_->isReadOnly())
            return QObject::eventFilter(watched, event);

        if (active_) {
            if (key->key() == Qt::Key_Tab && key->modifiers() == Qt::NoModifier)
                return advanceTabStop(true);
            if (key->key() == Qt::Key_Backtab ||
                (key->key() == Qt::Key_Tab && (key->modifiers() & Qt::ShiftModifier))) {
                return advanceTabStop(false);
            }
            if (key->key() == Qt::Key_Escape) {
                endSession(false);
                return true;
            }
            return QObject::eventFilter(watched, event);
        }

        const QTextCursor tc = editor_->textCursor();
        if (tc.hasSelection())
            return QObject::eventFilter(watched, event);

        if (key->key() == Qt::Key_Tab && key->modifiers() == Qt::NoModifier &&
            !completionPopupVisible()) {
            const auto settings = quesail::loadLiveTemplateSettings();
            if (settings.liveTemplatesEnabled && tryExpandAtCursor(false))
                return true;
        } else if (key->key() == Qt::Key_Space && key->modifiers() == Qt::NoModifier &&
                   key->text() == QLatin1String(" ")) {
            const auto settings = quesail::loadLiveTemplateSettings();
            if (settings.liveTemplatesEnabled && settings.autoReplaceOnSpace && tryExpandAtCursor(true))
                return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

bool SqlLiveTemplateController::tryExpandAtCursor(bool viaSpace) {
    if (!editor_ || editor_->isReadOnly())
        return false;
    const QString sql = editor_->toPlainText();
    const int pos = editor_->textCursor().position();
    const quesail::LiveTemplateContext ctx = buildExpansionContext();

    quesail::TemplateExpansionResult res;
    if (!viaSpace)
        res = quesail::tryExpandSqlPostfix(sql, pos, ctx.dialect);
    if (!res.matched) {
        const auto activeTemplates = quesail::activeSqlLiveTemplatesForDialect(ctx.dialect);
        res = quesail::tryExpandSqlLiveTemplate(sql, pos, activeTemplates, viaSpace, ctx);
    }
    if (!res.matched)
        return false;

    if (auto *sqlEditor = qobject_cast<SqlEditor *>(editor_.data()))
        sqlEditor->dismissCompletion();

    return applyExpansion(res, viaSpace);
}

bool SqlLiveTemplateController::applyExpansion(const quesail::TemplateExpansionResult &res,
                                               bool twoStepSpaceUndo) {
    if (!editor_)
        return false;

    mutating_ = true;
    QTextCursor tc = editor_->textCursor();
    if (twoStepSpaceUndo) {
        // Edit block 1: insert the raw space so first Undo restores "sf ".
        tc.beginEditBlock();
        tc.insertText(QStringLiteral(" "));
        tc.endEditBlock();
        // Edit block 2: replace "sf " with the expanded SQL snippet.
        tc.beginEditBlock();
        tc.setPosition(res.replaceStart);
        tc.setPosition(res.replaceEnd + 1, QTextCursor::KeepAnchor);
        tc.insertText(res.expandedText);
        tc.endEditBlock();
    } else {
        tc.beginEditBlock();
        tc.setPosition(res.replaceStart);
        tc.setPosition(res.replaceEnd, QTextCursor::KeepAnchor);
        tc.insertText(res.expandedText);
        tc.endEditBlock();
    }
    editor_->setTextCursor(tc);
    mutating_ = false;

    groups_.clear();
    for (int i = 0; i < int(res.groups.size()); ++i) {
        LiveGroup g;
        g.index = res.groups.at(i).index;
        for (int s = 0; s < int(res.groups.at(i).spans.size()); ++s) {
            const auto &sp = res.groups.at(i).spans.at(s);
            g.spans.append({res.replaceStart + sp.offset, sp.length});
        }
        if (!g.spans.isEmpty())
            groups_.append(std::move(g));
    }
    endOffset_ = res.replaceStart + res.endCursorOffset;

    if (groups_.isEmpty()) {
        mutating_ = true;
        QTextCursor endTc = editor_->textCursor();
        endTc.setPosition(qBound(0, endOffset_, int(editor_->toPlainText().size())));
        editor_->setTextCursor(endTc);
        mutating_ = false;
        active_ = false;
        activeGroupIdx_ = -1;
        if (res.triggerCompletionAfter) {
            if (auto *sqlEditor = qobject_cast<SqlEditor *>(editor_.data())) {
                const QPointer<SqlEditor> guard(sqlEditor);
                QTimer::singleShot(0, sqlEditor, [guard] {
                    if (guard && !guard->isReadOnly() && guard->hasFocus())
                        guard->showCompletion();
                });
            }
        }
        return true;
    }

    active_ = true;
    activeGroupIdx_ = 0;
    selectActiveGroup();
    return true;
}

void SqlLiveTemplateController::augmentCompletions(EditorCompletionResult &result) {
    pendingCompletionTemplates_.clear();
    if (!editor_ || editor_->isReadOnly())
        return;
    const auto settings = quesail::loadLiveTemplateSettings();
    if (!settings.liveTemplatesEnabled || !settings.showInCompletion)
        return;

    const QString sql = editor_->toPlainText();
    const int pos = editor_->textCursor().position();
    if (pos <= 0 || quesail::isSqlLiveTemplateCursorInCommentOrString(sql, pos))
        return;

    int start = pos;
    while (start > 0 && isWordChar(sql.at(start - 1)))
        --start;
    if (start == pos)
        return;
    if (start > 0 && sql.at(start - 1) == QLatin1Char('.'))
        return;
    if (start > 0 && isIdentBoundaryChar(sql.at(start - 1)))
        return;

    const QString prefix = sql.mid(start, pos - start);
    const bool atStmtStart = quesail::isSqlLiveTemplateAtStatementStart(sql, start);
    const bool afterAs = quesail::isSqlLiveTemplateAfterAsKeyword(sql, start);
    if (afterAs)
        return;

    const quesail::LiveTemplateContext ctx = buildExpansionContext();
    const auto active = quesail::activeSqlLiveTemplatesForDialect(ctx.dialect);

    QVector<EditorCompletionItem> exactItems;
    QVector<EditorCompletionItem> prefixItems;
    int added = 0;
    for (int i = 0; i < int(active.size()) && added < kMaxCompletionTemplates; ++i) {
        const auto &tpl = active.at(i);
        if (!tpl.enabled)
            continue;
        if (tpl.statementStartOnly && !atStmtStart)
            continue;
        if (!tpl.trigger.startsWith(prefix, Qt::CaseInsensitive))
            continue;

        const bool exact = (tpl.trigger.compare(prefix, Qt::CaseInsensitive) == 0);
        const QString triggerHint = tpl.triggerKey == quesail::TemplateTriggerKey::SpaceOrTab
                                        ? quesail::trText(QStringLiteral("空格 / Tab"))
                                        : quesail::trText(QStringLiteral("Tab"));
        EditorCompletionItem item;
        item.label = tpl.trigger;
        item.insertText = tpl.body;
        item.kind = QStringLiteral("snippet");
        item.detail = tpl.description.isEmpty()
                          ? triggerHint
                          : quesail::trText(QStringLiteral("%1（%2）")).arg(tpl.description, triggerHint);
        item.comment = compactPreview(tpl.body, ctx);
        item.begin = start;
        item.end = pos;
        item.cursor = 0;
        item.selection = 0;
        item.expandSnippet = true;

        pendingCompletionTemplates_.insert(tpl.trigger.toLower(), tpl);
        if (exact)
            exactItems.append(item);
        else
            prefixItems.append(item);
        ++added;
    }

    if (exactItems.isEmpty() && prefixItems.isEmpty())
        return;

    QVector<EditorCompletionItem> merged;
    merged.reserve(exactItems.size() + result.items.size() + prefixItems.size());
    for (int i = 0; i < int(exactItems.size()); ++i)
        merged.append(exactItems.at(i));
    for (int i = 0; i < int(result.items.size()); ++i)
        merged.append(result.items.at(i));
    for (int i = 0; i < int(prefixItems.size()); ++i)
        merged.append(prefixItems.at(i));
    result.items = std::move(merged);
}

bool SqlLiveTemplateController::tryAcceptCompletion(const QModelIndex &index) {
    if (!editor_ || editor_->isReadOnly() || !index.isValid())
        return false;
    const QModelIndex firstCol = index.sibling(index.row(), 0);
    if (firstCol.data(CompletionKindRole).toString() != QLatin1String("snippet"))
        return false;
    const QString label = firstCol.data(Qt::DisplayRole).toString();
    const auto it = pendingCompletionTemplates_.constFind(label.toLower());
    if (it == pendingCompletionTemplates_.cend())
        return false;

    const int begin = firstCol.data(CompletionBeginRole).toInt();
    const int end = firstCol.data(CompletionEndRole).toInt();
    const int docLen = int(editor_->toPlainText().size());
    if (begin < 0 || end < begin || end > docLen)
        return false;

    const quesail::SqlLiveTemplate tpl = it.value();
    pendingCompletionTemplates_.clear();

    const quesail::LiveTemplateContext ctx = buildExpansionContext();
    quesail::TemplateExpansionResult res = quesail::parseLiveTemplateBody(tpl.body, begin, end, tpl.trigger, ctx);
    res.triggerCompletionAfter = tpl.triggerCompletionAfter;
    res.templateId = tpl.id;

    if (auto *sqlEditor = qobject_cast<SqlEditor *>(editor_.data()))
        sqlEditor->dismissCompletion();

    return applyExpansion(res, false);
}

bool SqlLiveTemplateController::advanceTabStop(bool forward) {
    if (!active_ || groups_.isEmpty())
        return false;
    if (forward) {
        if (activeGroupIdx_ + 1 < int(groups_.size())) {
            ++activeGroupIdx_;
            selectActiveGroup();
        } else {
            endSession(true);
        }
    } else {
        if (activeGroupIdx_ > 0)
            --activeGroupIdx_;
        selectActiveGroup();
    }
    return true;
}

void SqlLiveTemplateController::endSession(bool jumpToEnd) {
    const int target = endOffset_;
    active_ = false;
    activeGroupIdx_ = -1;
    groups_.clear();
    updateHighlights();
    if (jumpToEnd && editor_) {
        QTextCursor tc = editor_->textCursor();
        tc.setPosition(qBound(0, target, int(editor_->toPlainText().size())));
        editor_->setTextCursor(tc);
    }
}

void SqlLiveTemplateController::selectActiveGroup() {
    if (!editor_ || !active_ || activeGroupIdx_ < 0 || activeGroupIdx_ >= int(groups_.size()))
        return;
    const auto &primary = groups_.at(activeGroupIdx_).spans.at(0);
    const int maxPos = int(editor_->toPlainText().size());
    mutating_ = true;
    QTextCursor tc = editor_->textCursor();
    tc.setPosition(qBound(0, primary.start, maxPos));
    if (primary.length > 0)
        tc.setPosition(qBound(0, primary.start + primary.length, maxPos), QTextCursor::KeepAnchor);
    editor_->setTextCursor(tc);
    mutating_ = false;
    updateHighlights();
}

void SqlLiveTemplateController::onContentsChange(int position, int charsRemoved, int charsAdded) {
    if (!active_ || mutating_ || !editor_ || activeGroupIdx_ < 0 || activeGroupIdx_ >= int(groups_.size()))
        return;

    const int delta = charsAdded - charsRemoved;
    auto &activeGroup = groups_[activeGroupIdx_];
    const auto &primary = activeGroup.spans.at(0);
    const bool insidePrimary = position >= primary.start && position <= primary.start + primary.length;

    if (!insidePrimary) {
        endSession(false);
        return;
    }

    const int newPrimaryLen = qMax(0, primary.length + delta);
    const QString fullText = editor_->toPlainText();
    const QString replacement = fullText.mid(primary.start, newPrimaryLen);

    mutating_ = true;
    const int prevCursor = editor_->textCursor().position();
    activeGroup.spans[0].length = newPrimaryLen;

    for (int g = 0; g < int(groups_.size()); ++g) {
        for (int s = 0; s < int(groups_.at(g).spans.size()); ++s) {
            if (g == activeGroupIdx_ && s == 0)
                continue;
            shiftSpan(groups_[g].spans[s].start, groups_[g].spans[s].length, position, charsRemoved, charsAdded);
        }
    }
    if (position <= endOffset_)
        endOffset_ = qMax(0, endOffset_ + delta);

    QVector<int> secondaryOrder;
    for (int s = 1; s < int(activeGroup.spans.size()); ++s)
        secondaryOrder.append(s);
    std::sort(secondaryOrder.begin(), secondaryOrder.end(), [&](int a, int b) {
        return activeGroup.spans.at(a).start > activeGroup.spans.at(b).start;
    });

    QTextCursor tc(editor_->document());
    tc.beginEditBlock();
    for (int i = 0; i < int(secondaryOrder.size()); ++i) {
        const int sIdx = secondaryOrder.at(i);
        const int mStart = activeGroup.spans.at(sIdx).start;
        const int mOldLen = activeGroup.spans.at(sIdx).length;
        const int docLen = int(editor_->toPlainText().size());
        const int clampedStart = qBound(0, mStart, docLen);
        const int clampedEnd = qBound(clampedStart, mStart + mOldLen, docLen);
        tc.setPosition(clampedStart);
        tc.setPosition(clampedEnd, QTextCursor::KeepAnchor);
        tc.insertText(replacement);
        const int mDelta = int(replacement.size()) - mOldLen;
        activeGroup.spans[sIdx].length = int(replacement.size());

        for (int g = 0; g < int(groups_.size()); ++g) {
            for (int s = 0; s < int(groups_.at(g).spans.size()); ++s) {
                if (g == activeGroupIdx_ && s == sIdx)
                    continue;
                if (groups_.at(g).spans.at(s).start > mStart)
                    groups_[g].spans[s].start += mDelta;
            }
        }
        if (endOffset_ > mStart)
            endOffset_ = qMax(0, endOffset_ + mDelta);
    }
    tc.endEditBlock();

    QTextCursor restore = editor_->textCursor();
    restore.setPosition(qBound(0, prevCursor, int(editor_->toPlainText().size())));
    editor_->setTextCursor(restore);
    mutating_ = false;
    updateHighlights();
}

void SqlLiveTemplateController::updateHighlights() {
    if (!editor_ || !active_)
        return;
}

} // namespace quesail::ui
