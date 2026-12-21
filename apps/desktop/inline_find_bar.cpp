// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "inline_find_bar.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QShortcut>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

namespace quesail::ui {

namespace {

QToolButton *makeInlineToggle(const QString &objectName, const QString &text,
                              const QString &tip, QWidget *parent) {
    auto *btn = new QToolButton(parent);
    btn->setObjectName(objectName);
    btn->setText(text);
    btn->setCheckable(true);
    btn->setAutoRaise(true);
    btn->setToolTip(tip);
    btn->setAccessibleName(tip);
    btn->setFixedSize(22, 22);
    btn->setFocusPolicy(Qt::ClickFocus);
    btn->setCursor(Qt::PointingHandCursor);
    return btn;
}

QToolButton *makeActionButton(const QString &objectName, const QString &tip,
                              QWidget *parent, int size = 24) {
    auto *btn = new QToolButton(parent);
    btn->setObjectName(objectName);
    btn->setAutoRaise(true);
    btn->setToolTip(tip);
    btn->setAccessibleName(tip);
    btn->setFixedSize(size, size);
    btn->setFocusPolicy(Qt::ClickFocus);
    btn->setCursor(Qt::PointingHandCursor);
    return btn;
}

} // namespace

InlineFindBar::InlineFindBar(bool allowReplace, QWidget *parent)
    : QFrame(parent), allowReplace_(allowReplace) {
    setObjectName(QStringLiteral("inlineFindBar"));
    setAttribute(Qt::WA_StyledBackground, true);
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::NoFocus);
    hide();

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 5, 6, 5);
    root->setSpacing(4);

    // Row 1: Find controls (VS Code layout)
    auto *findRow = new QHBoxLayout;
    findRow->setContentsMargins(0, 0, 0, 0);
    findRow->setSpacing(4);

    toggleReplaceBtn_ = makeActionButton(QStringLiteral("sqlFindToggleReplace"),
                                         quesail::trText(QStringLiteral("切换替换")), this, 20);
    toggleReplaceBtn_->setText(QStringLiteral("›"));
    findRow->addWidget(toggleReplaceBtn_);

    findInputBox_ = new QFrame(this);
    findInputBox_->setObjectName(QStringLiteral("inlineFindInputBox"));
    findInputBox_->setAttribute(Qt::WA_StyledBackground, true);
    findInputBox_->setFrameShape(QFrame::NoFrame);
    findInputBox_->setMinimumWidth(210);
    findInputBox_->setMaximumWidth(280);
    findInputBox_->setFixedHeight(26);
    auto *inputLayout = new QHBoxLayout(findInputBox_);
    inputLayout->setContentsMargins(6, 1, 2, 1);
    inputLayout->setSpacing(1);

    findInput_ = new QLineEdit(findInputBox_);
    findInput_->setObjectName(QStringLiteral("sqlFindText"));
    findInput_->setFrame(false);
    findInput_->setMaxLength(4096);
    findInput_->setPlaceholderText(quesail::trText(QStringLiteral("查找")));
    findInput_->setMinimumWidth(96);
    findInput_->installEventFilter(this);
    inputLayout->addWidget(findInput_, 1);

    caseBtn_ = makeInlineToggle(QStringLiteral("sqlFindCase"), QStringLiteral("Aa"),
                                quesail::trText(QStringLiteral("区分大小写")), findInputBox_);
    wordBtn_ = makeInlineToggle(QStringLiteral("sqlFindWord"), QStringLiteral("ab"),
                                quesail::trText(QStringLiteral("全字匹配")), findInputBox_);
    {
        QFont wf = wordBtn_->font();
        wf.setUnderline(true);
        wordBtn_->setFont(wf);
    }
    regexBtn_ = makeInlineToggle(QStringLiteral("sqlFindRegex"), QStringLiteral(".*"),
                                 quesail::trText(QStringLiteral("使用正则表达式")), findInputBox_);
    inputLayout->addWidget(caseBtn_);
    inputLayout->addWidget(wordBtn_);
    inputLayout->addWidget(regexBtn_);
    findRow->addWidget(findInputBox_, 1);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("sqlFindStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);
    statusLabel_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    statusLabel_->setMinimumWidth(58);
    statusLabel_->setProperty("findStatusKind", QStringLiteral("empty"));
    statusLabel_->setProperty("i18nSkip", true);
    statusLabel_->setText(quesail::trText(QStringLiteral("无结果")));
    findRow->addWidget(statusLabel_);

    prevBtn_ = makeActionButton(QStringLiteral("sqlFindPrevious"),
                                quesail::trText(QStringLiteral("上一个匹配")), this);
    nextBtn_ = makeActionButton(QStringLiteral("sqlFindNext"),
                                quesail::trText(QStringLiteral("下一个匹配")), this);
    selectionBtn_ = makeActionButton(QStringLiteral("sqlFindInSelection"),
                                     quesail::trText(QStringLiteral("在选中区域中查找")), this);
    selectionBtn_->setCheckable(true);
    selectionBtn_->setText(QStringLiteral("≡"));
    closeBtn_ = makeActionButton(QStringLiteral("sqlFindClose"),
                                 quesail::trText(QStringLiteral("关闭")), this);
    findRow->addWidget(prevBtn_);
    findRow->addWidget(nextBtn_);
    findRow->addWidget(selectionBtn_);
    findRow->addWidget(closeBtn_);
    root->addLayout(findRow);

    // Row 2: Replace controls
    replaceRow_ = new QWidget(this);
    replaceRow_->setObjectName(QStringLiteral("sqlReplaceRow"));
    auto *replaceLayout = new QHBoxLayout(replaceRow_);
    replaceLayout->setContentsMargins(0, 0, 0, 0);
    replaceLayout->setSpacing(4);
    replaceLayout->addSpacing(24);

    replaceInput_ = new QLineEdit(replaceRow_);
    replaceInput_->setObjectName(QStringLiteral("sqlReplaceText"));
    replaceInput_->setMaxLength(65536);
    replaceInput_->setPlaceholderText(quesail::trText(QStringLiteral("替换")));
    replaceInput_->setMinimumWidth(210);
    replaceInput_->setMaximumWidth(280);
    replaceInput_->setFixedHeight(26);
    replaceInput_->installEventFilter(this);
    replaceLayout->addWidget(replaceInput_, 1);

    replaceOneBtn_ = new QToolButton(replaceRow_);
    replaceOneBtn_->setObjectName(QStringLiteral("sqlReplaceOne"));
    replaceOneBtn_->setText(quesail::trText(QStringLiteral("替换")));
    replaceOneBtn_->setToolTip(quesail::trText(QStringLiteral("替换当前匹配")));
    replaceOneBtn_->setAutoRaise(true);
    replaceOneBtn_->setFixedHeight(24);
    replaceOneBtn_->setFocusPolicy(Qt::ClickFocus);
    replaceOneBtn_->setCursor(Qt::PointingHandCursor);

    replaceAllBtn_ = new QToolButton(replaceRow_);
    replaceAllBtn_->setObjectName(QStringLiteral("sqlReplaceAll"));
    replaceAllBtn_->setText(quesail::trText(QStringLiteral("全部替换")));
    replaceAllBtn_->setToolTip(quesail::trText(QStringLiteral("替换全部匹配")));
    replaceAllBtn_->setAutoRaise(true);
    replaceAllBtn_->setFixedHeight(24);
    replaceAllBtn_->setFocusPolicy(Qt::ClickFocus);
    replaceAllBtn_->setCursor(Qt::PointingHandCursor);

    replaceLayout->addWidget(replaceOneBtn_);
    replaceLayout->addWidget(replaceAllBtn_);
    replaceLayout->addStretch(1);
    replaceRow_->hide();
    root->addWidget(replaceRow_);

    connect(toggleReplaceBtn_, &QToolButton::clicked, this, [this] {
        setReplaceVisible(!replaceVisible_);
    });
    connect(findInput_, &QLineEdit::textChanged, this, [this] { emit searchChanged(); });
    connect(caseBtn_, &QToolButton::toggled, this, [this] { emit searchChanged(); });
    connect(wordBtn_, &QToolButton::toggled, this, [this] { emit searchChanged(); });
    connect(regexBtn_, &QToolButton::toggled, this, [this] { emit searchChanged(); });
    connect(prevBtn_, &QToolButton::clicked, this, &InlineFindBar::previousRequested);
    connect(nextBtn_, &QToolButton::clicked, this, &InlineFindBar::nextRequested);
    connect(selectionBtn_, &QToolButton::toggled, this, [this](bool checked) {
        emit selectionScopeToggled(checked);
    });
    connect(closeBtn_, &QToolButton::clicked, this, &InlineFindBar::closeBar);
    connect(replaceOneBtn_, &QToolButton::clicked, this, &InlineFindBar::replaceOneRequested);
    connect(replaceAllBtn_, &QToolButton::clicked, this, &InlineFindBar::replaceAllRequested);

    auto *nextSc = new QShortcut(QKeySequence::FindNext, this);
    nextSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(nextSc, &QShortcut::activated, this, &InlineFindBar::nextRequested);
    auto *prevSc = new QShortcut(QKeySequence::FindPrevious, this);
    prevSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(prevSc, &QShortcut::activated, this, &InlineFindBar::previousRequested);
    auto *findSc = new QShortcut(QKeySequence::Find, this);
    findSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(findSc, &QShortcut::activated, this, [this] {
        findInput_->setFocus();
        findInput_->selectAll();
    });
    auto *replaceSc = new QShortcut(QKeySequence::Replace, this);
    replaceSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(replaceSc, &QShortcut::activated, this, [this] {
        if (allowReplace_) {
            setReplaceVisible(true);
            replaceInput_->setFocus();
            replaceInput_->selectAll();
        }
    });

    quesail::ui::bindThemeRefresh(this, [this] {
        refreshIcons();
        updateToggleVisuals();
    });
    refreshIcons();
    updateToggleVisuals();
    setReplaceAllowed(allowReplace_);
}

void InlineFindBar::refreshIcons() {
    prevBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Previous, false));
    nextBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Next, false));
    closeBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Close, false));
}

void InlineFindBar::updateToggleVisuals() {
    toggleReplaceBtn_->setText(replaceVisible_ ? QStringLiteral("⌄") : QStringLiteral("›"));
    if (findInputBox_) {
        findInputBox_->style()->unpolish(findInputBox_);
        findInputBox_->style()->polish(findInputBox_);
    }
}

void InlineFindBar::applyStatusKind(const QString &kind) {
    if (statusLabel_->property("findStatusKind").toString() == kind)
        return;
    statusLabel_->setProperty("findStatusKind", kind);
    statusLabel_->style()->unpolish(statusLabel_);
    statusLabel_->style()->polish(statusLabel_);
}

void InlineFindBar::setSelectionScopeSupported(bool supported) {
    selectionScopeSupported_ = supported;
    if (!supported && selectionBtn_->isChecked())
        selectionBtn_->setChecked(false);
    selectionBtn_->setVisible(supported);
}

void InlineFindBar::setReplaceAllowed(bool allowed) {
    allowReplace_ = allowed;
    toggleReplaceBtn_->setVisible(allowed);
    if (!allowed)
        setReplaceVisible(false);
}

void InlineFindBar::setReplaceVisible(bool visible) {
    const bool next = allowReplace_ && visible;
    if (replaceVisible_ == next && replaceRow_->isVisible() == next)
        return;
    replaceVisible_ = next;
    replaceRow_->setVisible(next);
    updateToggleVisuals();
    if (auto *host = parentWidget())
        repositionIn(host);
}

void InlineFindBar::open(bool withReplace, const QString &initialQuery) {
    if (!initialQuery.isEmpty() && findInput_->text() != initialQuery)
        findInput_->setText(initialQuery);
    setReplaceVisible(withReplace);
    show();
    raise();
    if (auto *host = parentWidget())
        repositionIn(host);
    findInput_->setFocus();
    findInput_->selectAll();
    emit opened();
}

void InlineFindBar::closeBar() {
    if (!isVisible())
        return;
    hide();
    emit closed();
}

void InlineFindBar::repositionIn(const QWidget *host, int rightInset, int topInset) {
    if (!host)
        return;
    adjustSize();
    const QSize hint = sizeHint();
    const int availW = qMax(260, host->width() - rightInset - 8);
    const int w = qMin(hint.width(), availW);
    const int h = hint.height();
    resize(w, h);
    const int x = qMax(8, host->width() - w - rightInset);
    move(x, topInset);
    raise();
}

QString InlineFindBar::query() const { return findInput_->text(); }

void InlineFindBar::setQuery(const QString &text) { findInput_->setText(text); }

QString InlineFindBar::replacement() const { return replaceInput_->text(); }

bool InlineFindBar::caseSensitive() const { return caseBtn_->isChecked(); }

bool InlineFindBar::wholeWord() const { return wordBtn_->isChecked(); }

bool InlineFindBar::useRegex() const { return regexBtn_->isChecked(); }

bool InlineFindBar::inSelection() const { return selectionScopeSupported_ && selectionBtn_->isChecked(); }

void InlineFindBar::setInSelection(bool enabled) {
    if (!selectionScopeSupported_)
        return;
    selectionBtn_->setChecked(enabled);
}

bool InlineFindBar::replaceVisible() const { return replaceVisible_; }

void InlineFindBar::setMatchSummary(int currentOneBased, int total, bool capped,
                                    const QString &overrideStatus, bool error) {
    if (!overrideStatus.isEmpty()) {
        statusLabel_->setText(overrideStatus);
        statusLabel_->setToolTip(overrideStatus);
        applyStatusKind(error ? QStringLiteral("error") : QStringLiteral("ok"));
        return;
    }
    if (findInput_->text().isEmpty()) {
        const QString txt = quesail::trText(QStringLiteral("无结果"));
        statusLabel_->setText(txt);
        statusLabel_->setToolTip(QString{});
        applyStatusKind(QStringLiteral("empty"));
        return;
    }
    if (total <= 0) {
        const QString txt = quesail::trText(QStringLiteral("无结果"));
        statusLabel_->setText(txt);
        statusLabel_->setToolTip(txt);
        applyStatusKind(QStringLiteral("none"));
        return;
    }
    const QString countText = capped
        ? QStringLiteral("%1/%2+").arg(qMax(1, currentOneBased)).arg(total)
        : QStringLiteral("%1/%2").arg(qMax(1, currentOneBased)).arg(total);
    statusLabel_->setText(countText);
    statusLabel_->setToolTip(countText);
    applyStatusKind(QStringLiteral("ok"));
}

bool InlineFindBar::eventFilter(QObject *watched, QEvent *event) {
    if (watched == findInput_ || watched == replaceInput_) {
        if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
            const bool focused = (event->type() == QEvent::FocusIn && watched == findInput_);
            findInputBox_->setProperty("focused", focused);
            findInputBox_->style()->unpolish(findInputBox_);
            findInputBox_->style()->polish(findInputBox_);
        } else if (event->type() == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Escape) {
                closeBar();
                return true;
            }
            if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
                if (watched == findInput_) {
                    if (key->modifiers().testFlag(Qt::ShiftModifier))
                        emit previousRequested();
                    else
                        emit nextRequested();
                    return true;
                }
                if (watched == replaceInput_) {
                    emit replaceOneRequested();
                    return true;
                }
            }
        }
    }
    return QFrame::eventFilter(watched, event);
}

} // namespace quesail::ui
