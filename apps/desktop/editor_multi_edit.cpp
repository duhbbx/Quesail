// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_multi_edit.hpp"

#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QColor>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextEdit>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QColor themeColorOrFallback(const QString &primary, const QString &fallback) {
    QColor color(primary);
    if (color.isValid())
        return color;
    QColor alt(fallback);
    return alt.isValid() ? alt : QColor();
}

} // namespace

EditorMultiEditController::EditorMultiEditController(QPlainTextEdit *editor, QObject *parent)
    : QObject(parent ? parent : editor)
    , editor_(editor) {
    if (!editor_)
        return;
    editor_->installEventFilter(this);
    connect(editor_.data(), &QPlainTextEdit::textChanged, this, [this]() {
        if (!internalEdit_ && hasAppliedSelections_)
            clearHighlights();
    });
}

EditorMultiEditController::~EditorMultiEditController() {
    if (editor_)
        editor_->removeEventFilter(this);
}

bool EditorMultiEditController::eventFilter(QObject *watched, QEvent *event) {
    if (watched == editor_.data() && event) {
        const QEvent::Type t = event->type();
        if (t == QEvent::PaletteChange || t == QEvent::StyleChange) {
            if (hasAppliedSelections_ && appliedThemeGen_ != quesail::activeThemeGeneration()) {
                refreshHighlights();
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

QString EditorMultiEditController::resolveActiveWord(bool *hadSelection) const {
    if (hadSelection)
        *hadSelection = false;
    if (!editor_)
        return QString();

    const QTextCursor cursor = editor_->textCursor();
    if (cursor.hasSelection()) {
        QString selected = cursor.selectedText();
        // QTextCursor uses U+2029 for paragraph separators; reject multi-line selections.
        if (!selected.contains(QChar::ParagraphSeparator) && !selected.trimmed().isEmpty()) {
            if (hadSelection)
                *hadSelection = true;
            return selected.trimmed();
        }
    }
    const QString text = editor_->toPlainText();
    return extractWordAtSqlCursor(text, cursor.position());
}

void EditorMultiEditController::applyHighlights(const QVector<SqlWordOccurrence> &matches, int activeIndex) {
    if (!editor_)
        return;

    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    appliedThemeGen_ = quesail::activeThemeGeneration();

    const QColor matchBg = themeColorOrFallback(spec.editor.pairBg, spec.colors.accentSoft);
    const QColor activeBg = themeColorOrFallback(spec.editor.selectionBg, spec.colors.bgSelected);
    const QColor underlineColor = themeColorOrFallback(spec.colors.accent, spec.colors.borderFocus);

    QList<QTextEdit::ExtraSelection> extras;
    extras.reserve(int(matches.size()));
    for (int i = 0; i < int(matches.size()); ++i) {
        const SqlWordOccurrence &occ = matches.at(i);
        QTextEdit::ExtraSelection sel;
        QTextCursor c = editor_->textCursor();
        c.setPosition(occ.start);
        c.setPosition(occ.start + occ.length, QTextCursor::KeepAnchor);
        sel.cursor = c;

        QTextCharFormat fmt;
        const QColor bg = (i == activeIndex) ? activeBg : matchBg;
        if (bg.isValid())
            fmt.setBackground(bg);
        if (underlineColor.isValid()) {
            fmt.setUnderlineStyle(QTextCharFormat::SingleUnderline);
            fmt.setUnderlineColor(underlineColor);
        }
        sel.format = fmt;
        extras.append(sel);
    }

    editor_->setExtraSelections(extras);
    hasAppliedSelections_ = !extras.isEmpty();
}

void EditorMultiEditController::refreshHighlights() {
    if (!editor_ || targetWord_.isEmpty())
        return;
    const QString text = editor_->toPlainText();
    occurrences_ = findAllWordOccurrencesInSql(text, targetWord_, caseSensitive_);
    if (occurrences_.isEmpty()) {
        clearHighlights();
        return;
    }
    const QTextCursor cursor = editor_->textCursor();
    int activeIdx = -1;
    if (cursor.hasSelection()) {
        const int selStart = cursor.selectionStart();
        for (int i = 0; i < int(occurrences_.size()); ++i) {
            if (occurrences_.at(i).start == selStart) {
                activeIdx = i;
                break;
            }
        }
    }
    applyHighlights(occurrences_, activeIdx);
}

bool EditorMultiEditController::selectNextOccurrence(bool caseSensitive) {
    if (!editor_)
        return false;

    bool hadSelection = false;
    const QString word = resolveActiveWord(&hadSelection);
    if (word.isEmpty()) {
        clearHighlights();
        return false;
    }

    const QString text = editor_->toPlainText();
    const QVector<SqlWordOccurrence> matches = findAllWordOccurrencesInSql(text, word, caseSensitive);
    if (matches.isEmpty()) {
        clearHighlights();
        return false;
    }

    targetWord_ = word;
    caseSensitive_ = caseSensitive;
    occurrences_ = matches;

    const QTextCursor cur = editor_->textCursor();
    const int searchFrom = hadSelection ? cur.selectionEnd() : cur.position();

    int nextIdx = 0;
    if (hadSelection) {
        bool found = false;
        for (int i = 0; i < int(matches.size()); ++i) {
            if (matches.at(i).start >= searchFrom) {
                nextIdx = i;
                found = true;
                break;
            }
        }
        if (!found)
            nextIdx = 0;
    } else {
        for (int i = 0; i < int(matches.size()); ++i) {
            const SqlWordOccurrence &occ = matches.at(i);
            if (occ.start <= searchFrom && searchFrom <= occ.start + occ.length) {
                nextIdx = i;
                break;
            }
        }
    }

    const SqlWordOccurrence &target = matches.at(nextIdx);
    QTextCursor updated = editor_->textCursor();
    updated.setPosition(target.start);
    updated.setPosition(target.start + target.length, QTextCursor::KeepAnchor);
    editor_->setTextCursor(updated);
    editor_->ensureCursorVisible();

    applyHighlights(matches, nextIdx);
    return true;
}

void EditorMultiEditController::clearHighlights() {
    targetWord_.clear();
    occurrences_.clear();
    if (!editor_ || !hasAppliedSelections_)
        return;
    editor_->setExtraSelections(QList<QTextEdit::ExtraSelection>{});
    hasAppliedSelections_ = false;
}

int EditorMultiEditController::renameAllOccurrences(const QString &newName, bool caseSensitive) {
    if (!editor_)
        return 0;

    const QString replacement = newName.trimmed();
    if (replacement.isEmpty())
        return 0;

    QString word = resolveActiveWord();
    if (word.isEmpty())
        word = targetWord_;
    if (word.isEmpty())
        return 0;

    const QString text = editor_->toPlainText();
    const QVector<SqlWordOccurrence> matches = findAllWordOccurrencesInSql(text, word, caseSensitive);
    if (matches.isEmpty())
        return 0;

    internalEdit_ = true;
    QTextCursor editCursor = editor_->textCursor();
    const int originalPos = editCursor.position();
    editCursor.beginEditBlock();
    for (int i = int(matches.size()) - 1; i >= 0; --i) {
        const SqlWordOccurrence &occ = matches.at(i);
        editCursor.setPosition(occ.start);
        editCursor.setPosition(occ.start + occ.length, QTextCursor::KeepAnchor);
        editCursor.insertText(replacement);
    }
    editCursor.endEditBlock();
    internalEdit_ = false;

    const int newLen = int(editor_->toPlainText().size());
    QTextCursor restore = editor_->textCursor();
    restore.setPosition(qBound(0, originalPos, newLen));
    editor_->setTextCursor(restore);

    targetWord_ = replacement;
    caseSensitive_ = caseSensitive;
    occurrences_ = findAllWordOccurrencesInSql(editor_->toPlainText(), replacement, caseSensitive);
    applyHighlights(occurrences_, -1);
    return int(matches.size());
}

bool EditorMultiEditController::openRenameAllDialog(QWidget *parent) {
    if (!editor_)
        return false;

    const QString word = resolveActiveWord();
    if (word.isEmpty())
        return false;

    const QString text = editor_->toPlainText();
    const QVector<SqlWordOccurrence> initialMatches = findAllWordOccurrencesInSql(text, word, false);
    if (initialMatches.isEmpty())
        return false;

    targetWord_ = word;
    caseSensitive_ = false;
    occurrences_ = initialMatches;
    applyHighlights(initialMatches, -1);

    Dialog dialog(parent ? parent : editor_.data());
    dialog.setWindowTitle(quesail::trText(QStringLiteral("批量重命名标识符")));
    dialog.setMinimumWidth(460);
    applyTheme(&dialog);

    auto *root = new QVBoxLayout(&dialog);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(12);

    auto *card = new QFrame(&dialog);
    styleCardPanel(card);
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(16, 16, 16, 16);
    cardLayout->setSpacing(12);

    auto *title = new QLabel(quesail::trText(QStringLiteral("批量重命名当前 SQL 标识符")), card);
    applyRelativeFont(title, 1, true);
    cardLayout->addWidget(title);

    auto *form = new QFormLayout();
    form->setSpacing(10);

    auto *currentWordLabel = new QLabel(word, card);
    currentWordLabel->setProperty("i18nSkip", true);
    applyRelativeFont(currentWordLabel, 0, true);
    form->addRow(quesail::trText(QStringLiteral("当前标识符")), currentWordLabel);

    auto *countLabel = new QLabel(
        quesail::trText(QStringLiteral("共检测到 %1 处匹配（已跳过字符串与注释）"))
            .arg(int(initialMatches.size())),
        card);
    countLabel->setProperty("muted", true);
    form->addRow(quesail::trText(QStringLiteral("匹配统计")), countLabel);

    auto *newNameInput = new TextInput(word, card);
    newNameInput->setPlaceholderText(quesail::trText(QStringLiteral("输入新的标识符名称")));
    newNameInput->selectAll();
    form->addRow(quesail::trText(QStringLiteral("替换为")), newNameInput);

    auto *caseSensitiveBox = new CheckBox(quesail::trText(QStringLiteral("区分大小写")), card);
    form->addRow(QString(), caseSensitiveBox);

    cardLayout->addLayout(form);
    root->addWidget(card);

    auto *buttonRow = new QHBoxLayout();
    buttonRow->setSpacing(8);
    buttonRow->addStretch(1);

    auto *cancelBtn = new PushButton(quesail::trText(QStringLiteral("取消")), &dialog);
    auto *replaceBtn = new PushButton(quesail::trText(QStringLiteral("全部替换")), &dialog);
    replaceBtn->setProperty("primary", true);
    replaceBtn->setDefault(true);
    buttonRow->addWidget(cancelBtn);
    buttonRow->addWidget(replaceBtn);
    root->addLayout(buttonRow);

    auto updatePreview = [&]() {
        const bool cs = caseSensitiveBox->isChecked();
        const QVector<SqlWordOccurrence> matches = findAllWordOccurrencesInSql(text, word, cs);
        countLabel->setText(
            quesail::trText(QStringLiteral("共检测到 %1 处匹配（已跳过字符串与注释）"))
                .arg(int(matches.size())));
        replaceBtn->setEnabled(!newNameInput->text().trimmed().isEmpty() && !matches.isEmpty());
        targetWord_ = word;
        caseSensitive_ = cs;
        occurrences_ = matches;
        applyHighlights(matches, -1);
    };

    connect(caseSensitiveBox, &QCheckBox::toggled, &dialog, [&](bool) { updatePreview(); });
    connect(newNameInput, &QLineEdit::textChanged, &dialog, [&](const QString &) { updatePreview(); });
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(replaceBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    bindThemeRefresh(&dialog, [card]() {
        styleCardPanel(card);
    });

    newNameInput->setFocus();
    if (dialog.exec() != QDialog::Accepted)
        return false;

    const int replaced = renameAllOccurrences(newNameInput->text(), caseSensitiveBox->isChecked());
    return replaced > 0;
}

} // namespace quesail::ui
