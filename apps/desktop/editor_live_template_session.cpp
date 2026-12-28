// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_live_template_session.hpp"
#include "editor.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr const char *kLiveTemplateCtrlProp = "quesailLiveTemplateController";

void shiftSpan(int &start, int &length, int editPos, int removed, int added) {
    const int delta = added - removed;
    const int end = start + length;
    if (editPos + removed <= start) {
        start += delta;
    } else if (editPos >= end) {
        // After span — unchanged.
    } else {
        // Edit overlaps span.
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

} // namespace

SqlLiveTemplateController *SqlLiveTemplateController::install(
    QPlainTextEdit *editor,
    std::function<quesail::DatabaseKind()> dialectProvider) {
    if (!editor)
        return nullptr;
    if (auto *existing = forEditor(editor))
        return existing;
    return new SqlLiveTemplateController(editor, std::move(dialectProvider));
}

SqlLiveTemplateController *SqlLiveTemplateController::forEditor(const QPlainTextEdit *editor) {
    if (!editor)
        return nullptr;
    return qobject_cast<SqlLiveTemplateController *>(
        editor->property(kLiveTemplateCtrlProp).value<QObject *>());
}

SqlLiveTemplateController::SqlLiveTemplateController(
    QPlainTextEdit *editor,
    std::function<quesail::DatabaseKind()> dialectProvider)
    : QObject(editor), editor_(editor), dialectProvider_(std::move(dialectProvider)) {
    editor_->setProperty(kLiveTemplateCtrlProp, QVariant::fromValue(static_cast<QObject *>(this)));
    editor_->installEventFilter(this);
    if (editor_->document()) {
        connect(editor_->document(), &QTextDocument::contentsChange, this,
                [this](int pos, int removed, int added) { onContentsChange(pos, removed, added); });
    }
}

bool SqlLiveTemplateController::completionPopupVisible() const {
    if (!editor_)
        return false;
    const auto popups = editor_->findChildren<QWidget *>(QStringLiteral("sqlCompletionPopup"));
    for (int i = 0; i < popups.size(); ++i) {
        if (popups.at(i) && popups.at(i)->isVisible())
            return true;
    }
    return false;
}

bool SqlLiveTemplateController::eventFilter(QObject *watched, QEvent *event) {
    if (watched == editor_ && event && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (active_) {
            if (key->key() == Qt::Key_Tab && key->modifiers() == Qt::NoModifier) {
                return advanceTabStop(true);
            }
            if (key->key() == Qt::Key_Backtab ||
                (key->key() == Qt::Key_Tab && (key->modifiers() & Qt::ShiftModifier))) {
                return advanceTabStop(false);
            }
            if (key->key() == Qt::Key_Escape) {
                endSession(false);
                return true;
            }
        } else if (key->key() == Qt::Key_Tab && key->modifiers() == Qt::NoModifier &&
                   !completionPopupVisible()) {
            const QTextCursor tc = editor_->textCursor();
            if (!tc.hasSelection() && tryExpandAtCursor())
                return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

bool SqlLiveTemplateController::tryExpandAtCursor() {
    if (!editor_)
        return false;
    const QString sql = editor_->toPlainText();
    const int pos = editor_->textCursor().position();
    const quesail::DatabaseKind dialect = dialectProvider_ ? dialectProvider_() : quesail::DatabaseKind::PostgreSQL;

    quesail::TemplateExpansionResult res = quesail::tryExpandSqlPostfix(sql, pos, dialect);
    if (!res.matched) {
        res = quesail::tryExpandSqlLiveTemplate(sql, pos, quesail::mergedSqlLiveTemplates());
    }
    if (!res.matched)
        return false;

    mutating_ = true;
    QTextCursor tc = editor_->textCursor();
    tc.beginEditBlock();
    tc.setPosition(res.replaceStart);
    tc.setPosition(res.replaceEnd, QTextCursor::KeepAnchor);
    tc.insertText(res.expandedText);
    tc.endEditBlock();
    editor_->setTextCursor(tc);
    mutating_ = false;

    groups_.clear();
    for (int i = 0; i < res.groups.size(); ++i) {
        LiveGroup g;
        g.index = res.groups.at(i).index;
        for (int s = 0; s < res.groups.at(i).spans.size(); ++s) {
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
        endTc.setPosition(qBound(0, endOffset_, editor_->toPlainText().size()));
        editor_->setTextCursor(endTc);
        mutating_ = false;
        active_ = false;
        activeGroupIdx_ = -1;
        return true;
    }

    active_ = true;
    activeGroupIdx_ = 0;
    selectActiveGroup();
    return true;
}

bool SqlLiveTemplateController::advanceTabStop(bool forward) {
    if (!active_ || groups_.isEmpty())
        return false;
    if (forward) {
        if (activeGroupIdx_ + 1 < groups_.size()) {
            ++activeGroupIdx_;
            selectActiveGroup();
        } else {
            endSession(true);
        }
    } else {
        if (activeGroupIdx_ > 0) {
            --activeGroupIdx_;
            selectActiveGroup();
        } else {
            selectActiveGroup();
        }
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
        tc.setPosition(qBound(0, target, editor_->toPlainText().size()));
        editor_->setTextCursor(tc);
    }
}

void SqlLiveTemplateController::selectActiveGroup() {
    if (!editor_ || !active_ || activeGroupIdx_ < 0 || activeGroupIdx_ >= groups_.size())
        return;
    const auto &primary = groups_.at(activeGroupIdx_).spans.at(0);
    const int maxPos = editor_->toPlainText().size();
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
    if (!active_ || mutating_ || !editor_ || activeGroupIdx_ < 0 || activeGroupIdx_ >= groups_.size())
        return;

    const int delta = charsAdded - charsRemoved;
    auto &activeGroup = groups_[activeGroupIdx_];
    const auto &primary = activeGroup.spans.at(0);
    const bool insidePrimary = position >= primary.start && position <= primary.start + primary.length;

    if (!insidePrimary) {
        // User edited outside active placeholder — gracefully exit template mode.
        endSession(false);
        return;
    }

    // Update primary span length and mirror exact text to linked placeholders of the same group.
    const int newPrimaryLen = qMax(0, primary.length + delta);
    const QString fullText = editor_->toPlainText();
    const QString replacement = fullText.mid(primary.start, newPrimaryLen);

    mutating_ = true;
    const int prevCursor = editor_->textCursor().position();
    activeGroup.spans[0].length = newPrimaryLen;

    // Shift all other groups/endOffset relative to primary edit first.
    for (int g = 0; g < groups_.size(); ++g) {
        for (int s = 0; s < groups_.at(g).spans.size(); ++s) {
            if (g == activeGroupIdx_ && s == 0)
                continue;
            shiftSpan(groups_[g].spans[s].start, groups_[g].spans[s].length, position, charsRemoved, charsAdded);
        }
    }
    if (position <= endOffset_)
        endOffset_ = qMax(0, endOffset_ + delta);

    // Mirror to secondary spans in reverse document order so earlier offsets stay valid.
    QVector<int> secondaryOrder;
    for (int s = 1; s < activeGroup.spans.size(); ++s)
        secondaryOrder.append(s);
    std::sort(secondaryOrder.begin(), secondaryOrder.end(), [&](int a, int b) {
        return activeGroup.spans.at(a).start > activeGroup.spans.at(b).start;
    });

    QTextCursor tc(editor_->document());
    tc.beginEditBlock();
    for (int i = 0; i < secondaryOrder.size(); ++i) {
        const int sIdx = secondaryOrder.at(i);
        const int mStart = activeGroup.spans.at(sIdx).start;
        const int mOldLen = activeGroup.spans.at(sIdx).length;
        const int docLen = editor_->toPlainText().size();
        const int clampedStart = qBound(0, mStart, docLen);
        const int clampedEnd = qBound(clampedStart, mStart + mOldLen, docLen);
        tc.setPosition(clampedStart);
        tc.setPosition(clampedEnd, QTextCursor::KeepAnchor);
        tc.insertText(replacement);
        const int mDelta = replacement.size() - mOldLen;
        activeGroup.spans[sIdx].length = replacement.size();

        for (int g = 0; g < groups_.size(); ++g) {
            for (int s = 0; s < groups_.at(g).spans.size(); ++s) {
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
    restore.setPosition(qBound(0, prevCursor, editor_->toPlainText().size()));
    editor_->setTextCursor(restore);
    mutating_ = false;
    updateHighlights();
}

void SqlLiveTemplateController::updateHighlights() {
    if (!editor_)
        return;
    // Keep selection-based visual focus clean without clobbering SQL diagnostics ExtraSelections.
    if (!active_)
        return;
}

LiveTemplateManagerDialog::LiveTemplateManagerDialog(QWidget *parent) : Dialog(parent) {
    setObjectName(QStringLiteral("liveTemplateManagerDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("SQL 实时模板与后缀补全")));
    resize(780, 500);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    tabs_ = new QTabWidget(this);

    // Tab 1: Live Templates
    auto *tplPage = new QWidget(tabs_);
    auto *tplLay = new QVBoxLayout(tplPage);
    auto *splitter = new QSplitter(Qt::Horizontal, tplPage);
    splitter->setChildrenCollapsible(false);

    auto *left = new QWidget(splitter);
    auto *leftLay = new QVBoxLayout(left);
    leftLay->setContentsMargins(0, 0, 0, 0);
    tplList_ = new QTreeWidget(left);
    tplList_->setRootIsDecorated(false);
    tplList_->setAlternatingRowColors(true);
    tplList_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("触发词")),
        quesail::trText(QStringLiteral("说明")),
        quesail::trText(QStringLiteral("来源"))
    });
    tplList_->header()->resizeSection(0, 88);
    tplList_->header()->setStretchLastSection(true);
    leftLay->addWidget(tplList_, 1);

    auto *leftBtns = new QHBoxLayout;
    addBtn_ = new Button(quesail::trText(QStringLiteral("新建模板")),
                         QStringLiteral("liveTplAdd"), QuickActionIcon::Add, left);
    deleteBtn_ = new Button(quesail::trText(QStringLiteral("删除模板")),
                            QStringLiteral("liveTplDelete"), QuickActionIcon::Remove, left);
    leftBtns->addWidget(addBtn_);
    leftBtns->addWidget(deleteBtn_);
    leftBtns->addStretch(1);
    leftLay->addLayout(leftBtns);
    splitter->addWidget(left);

    auto *right = new QWidget(splitter);
    auto *rightLay = new QVBoxLayout(right);
    rightLay->setContentsMargins(8, 0, 0, 0);
    rightLay->setSpacing(6);
    rightLay->addWidget(new QLabel(quesail::trText(QStringLiteral("触发词（输入后按 Tab 展开）")), right));
    triggerInput_ = new TextInput(right);
    rightLay->addWidget(triggerInput_);
    rightLay->addWidget(new QLabel(quesail::trText(QStringLiteral("说明")), right));
    descInput_ = new TextInput(right);
    rightLay->addWidget(descInput_);
    rightLay->addWidget(new QLabel(quesail::trText(QStringLiteral("模板内容（支持 ${1:默认}、$1 镜像联动与 $END$）")), right));
    bodyInput_ = new MultiLineInput(right);
    rightLay->addWidget(bodyInput_, 1);
    saveBtn_ = new PushButton(quesail::trText(QStringLiteral("保存自定义模板")), right);
    saveBtn_->setProperty("primary", true);
    rightLay->addWidget(saveBtn_, 0, Qt::AlignRight);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 4);
    tplLay->addWidget(splitter, 1);
    tabs_->addTab(tplPage, quesail::trText(QStringLiteral("实时模板")));

    // Tab 2: Postfix rules
    auto *pfPage = new QWidget(tabs_);
    auto *pfLay = new QVBoxLayout(pfPage);
    auto *pfHint = new QLabel(quesail::trText(QStringLiteral("在表名或表达式后输入以下后缀并按 Tab 即可就地展开：")), pfPage);
    pfHint->setObjectName(QStringLiteral("muted"));
    pfLay->addWidget(pfHint);
    postfixTable_ = new QTableWidget(pfPage);
    postfixTable_->setColumnCount(2);
    postfixTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("后缀")),
        quesail::trText(QStringLiteral("展开规则"))
    });
    postfixTable_->horizontalHeader()->setStretchLastSection(true);
    postfixTable_->horizontalHeader()->resizeSection(0, 100);
    postfixTable_->verticalHeader()->hide();
    postfixTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    postfixTable_->setAlternatingRowColors(true);
    pfLay->addWidget(postfixTable_, 1);
    tabs_->addTab(pfPage, quesail::trText(QStringLiteral("后缀补全")));

    root->addWidget(tabs_, 1);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(tplList_, &QTreeWidget::currentItemChanged, this, [this] { loadSelectedIntoEditor(); });
    connect(addBtn_, &QToolButton::clicked, this, [this] { addNewTemplate(); });
    connect(deleteBtn_, &QToolButton::clicked, this, [this] { deleteCurrentTemplate(); });
    connect(saveBtn_, &QPushButton::clicked, this, [this] { saveCurrentTemplate(); });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);

    populatePostfixTable();
    reloadTemplateList();
}

void LiveTemplateManagerDialog::populatePostfixTable() {
    const auto rules = quesail::builtInSqlPostfixRules();
    postfixTable_->setRowCount(rules.size());
    for (int i = 0; i < rules.size(); ++i) {
        postfixTable_->setItem(i, 0, new QTableWidgetItem(rules.at(i).first));
        postfixTable_->setItem(i, 1, new QTableWidgetItem(rules.at(i).second));
    }
}

void LiveTemplateManagerDialog::reloadTemplateList() {
    templates_ = quesail::mergedSqlLiveTemplates();
    tplList_->clear();
    for (int i = 0; i < templates_.size(); ++i) {
        const auto &t = templates_.at(i);
        auto *item = new QTreeWidgetItem(tplList_);
        item->setData(0, Qt::UserRole, i);
        item->setText(0, t.trigger);
        item->setText(1, t.description);
        item->setText(2, t.builtIn ? quesail::trText(QStringLiteral("内置"))
                                   : quesail::trText(QStringLiteral("自定义")));
    }
    if (tplList_->topLevelItemCount() > 0)
        tplList_->setCurrentItem(tplList_->topLevelItem(0));
}

void LiveTemplateManagerDialog::loadSelectedIntoEditor() {
    auto *item = tplList_->currentItem();
    if (!item) {
        deleteBtn_->setEnabled(false);
        return;
    }
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= templates_.size())
        return;
    const auto &t = templates_.at(idx);
    triggerInput_->setText(t.trigger);
    descInput_->setText(t.description);
    bodyInput_->setPlainText(t.body);
    deleteBtn_->setEnabled(!t.builtIn);
}

void LiveTemplateManagerDialog::addNewTemplate() {
    triggerInput_->clear();
    descInput_->clear();
    bodyInput_->setPlainText(QStringLiteral("SELECT ${1:*}\nFROM ${2:table_name};$END$"));
    triggerInput_->setFocus();
}

void LiveTemplateManagerDialog::saveCurrentTemplate() {
    const QString trig = triggerInput_->text().trimmed();
    const QString body = bodyInput_->toPlainText();
    if (trig.isEmpty() || body.isEmpty())
        return;
    QVector<quesail::SqlLiveTemplate> custom = quesail::loadCustomSqlLiveTemplates();
    bool updated = false;
    for (int i = 0; i < custom.size(); ++i) {
        if (custom.at(i).trigger.compare(trig, Qt::CaseInsensitive) == 0) {
            custom[i] = {trig, descInput_->text().trimmed(), body, false};
            updated = true;
            break;
        }
    }
    if (!updated)
        custom.append({trig, descInput_->text().trimmed(), body, false});
    quesail::saveCustomSqlLiveTemplates(custom);
    reloadTemplateList();
}

void LiveTemplateManagerDialog::deleteCurrentTemplate() {
    auto *item = tplList_->currentItem();
    if (!item)
        return;
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= templates_.size() || templates_.at(idx).builtIn)
        return;
    const QString trig = templates_.at(idx).trigger;
    QVector<quesail::SqlLiveTemplate> custom = quesail::loadCustomSqlLiveTemplates();
    for (int i = custom.size() - 1; i >= 0; --i) {
        if (custom.at(i).trigger.compare(trig, Qt::CaseInsensitive) == 0)
            custom.removeAt(i);
    }
    quesail::saveCustomSqlLiveTemplates(custom);
    reloadTemplateList();
}

} // namespace quesail::ui
