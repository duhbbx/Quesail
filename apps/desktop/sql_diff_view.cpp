// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sql_diff_view.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QCheckBox>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

QColor tintedThemeColor(const QString &hex, int alpha) {
    QColor c(hex);
    if (!c.isValid())
        return QColor();
    c.setAlpha(alpha);
    return c;
}

class UnifiedDiffHighlighter final : public QSyntaxHighlighter {
public:
    explicit UnifiedDiffHighlighter(QTextDocument *doc) : QSyntaxHighlighter(doc) {}

protected:
    void highlightBlock(const QString &text) override {
        const auto &c = quesail::activeThemeSpec().colors;
        QTextCharFormat fmt;
        if (text.startsWith(QLatin1String("+++")) || text.startsWith(QLatin1String("---")) ||
            text.startsWith(QLatin1String("diff ")) || text.startsWith(QLatin1String("index "))) {
            fmt.setForeground(QColor(c.textMuted));
            fmt.setFontWeight(QFont::Bold);
            setFormat(0, int(text.size()), fmt);
        } else if (text.startsWith(QLatin1String("@@"))) {
            fmt.setForeground(QColor(c.accent));
            fmt.setFontWeight(QFont::DemiBold);
            setFormat(0, int(text.size()), fmt);
        } else if (text.startsWith(QLatin1Char('+'))) {
            fmt.setForeground(QColor(c.success));
            fmt.setBackground(tintedThemeColor(c.success, 34));
            setFormat(0, int(text.size()), fmt);
        } else if (text.startsWith(QLatin1Char('-'))) {
            fmt.setForeground(QColor(c.danger));
            fmt.setBackground(tintedThemeColor(c.danger, 34));
            setFormat(0, int(text.size()), fmt);
        }
    }
};

class DiffSqlSyntaxHighlighter final : public QSyntaxHighlighter {
public:
    explicit DiffSqlSyntaxHighlighter(QTextDocument *doc) : QSyntaxHighlighter(doc) {}
    void setDialect(quesail::DatabaseKind kind) {
        if (kind_ != kind) {
            kind_ = kind;
            rehighlight();
        }
    }

protected:
    void highlightBlock(const QString &text) override {
        const int sepIdx = text.indexOf(QLatin1String(" | "));
        const int offset = (sepIdx >= 0 && sepIdx <= 8) ? (sepIdx + 3) : 0;
        if (offset > 0) {
            QTextCharFormat gutterFmt;
            gutterFmt.setForeground(QColor(quesail::activeThemeSpec().colors.textMuted));
            setFormat(0, offset, gutterFmt);
        }
        const QString code = text.mid(offset);
        if (code.isEmpty())
            return;
        applySqlBlockColors(code, kind_, false, [this, offset](int start, int len, const QColor &color) {
            QTextCharFormat fmt;
            fmt.setForeground(color);
            setFormat(offset + start, len, fmt);
        });
    }

private:
    quesail::DatabaseKind kind_ = quesail::DatabaseKind::PostgreSQL;
};

} // namespace

SqlDiffView::SqlDiffView(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("sqlDiffView"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    // Header bar
    auto *bar = new QWidget(this);
    auto *barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(4, 2, 4, 2);
    barLayout->setSpacing(6);

    titleLabel_ = new QLabel(quesail::trText(QStringLiteral("差异预览")), bar);
    titleLabel_->setObjectName(QStringLiteral("sectionTitle"));
    statsLabel_ = new QLabel(bar);
    statsLabel_->setObjectName(QStringLiteral("muted"));
    statsLabel_->setProperty("i18nSkip", true);

    prevBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("上一处")), QStringLiteral("diffPrevHunk"), bar);
    nextBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("下一处")), QStringLiteral("diffNextHunk"), bar);
    ignoreWsCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("忽略空白")), bar);

    sideBySideBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("并排")), QStringLiteral("diffModeSideBySide"), bar);
    sideBySideBtn_->setCheckable(true);
    sideBySideBtn_->setChecked(true);
    unifiedBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("统一")), QStringLiteral("diffModeUnified"), bar);
    unifiedBtn_->setCheckable(true);

    stageHunkBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("暂存当前块")), QStringLiteral("diffStageHunk"), bar);
    unstageHunkBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("取消暂存块")), QStringLiteral("diffUnstageHunk"), bar);
    revertHunkBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("还原当前块")), QStringLiteral("diffRevertHunk"), bar);
    stageHunkBtn_->setVisible(false);
    unstageHunkBtn_->setVisible(false);
    revertHunkBtn_->setVisible(false);

    barLayout->addWidget(titleLabel_, 1);
    barLayout->addWidget(statsLabel_);
    barLayout->addWidget(prevBtn_);
    barLayout->addWidget(nextBtn_);
    barLayout->addWidget(ignoreWsCheck_);
    barLayout->addWidget(sideBySideBtn_);
    barLayout->addWidget(unifiedBtn_);
    barLayout->addWidget(stageHunkBtn_);
    barLayout->addWidget(unstageHunkBtn_);
    barLayout->addWidget(revertHunkBtn_);
    root->addWidget(bar);

    stack_ = new QStackedWidget(this);

    // Page 0: Side-by-side
    auto *sidePage = new QSplitter(Qt::Horizontal, stack_);
    sidePage->setChildrenCollapsible(false);
    const QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    auto *leftBox = new QWidget(sidePage);
    auto *leftCol = new QVBoxLayout(leftBox);
    leftCol->setContentsMargins(0, 0, 2, 0);
    leftCol->setSpacing(2);
    leftHeader_ = new QLabel(quesail::trText(QStringLiteral("基准版本")), leftBox);
    leftHeader_->setObjectName(QStringLiteral("muted"));
    leftHeader_->setProperty("i18nSkip", true);
    leftEdit_ = new QPlainTextEdit(leftBox);
    leftEdit_->setObjectName(QStringLiteral("sqlDiffLeftEdit"));
    leftEdit_->setReadOnly(true);
    leftEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    leftEdit_->setFont(monoFont);
    leftEdit_->setProperty("i18nSkip", true);
    auto *leftHl = new DiffSqlSyntaxHighlighter(leftEdit_->document());
    leftHl->setObjectName(QStringLiteral("diffLeftHighlighter"));
    leftCol->addWidget(leftHeader_);
    leftCol->addWidget(leftEdit_, 1);

    auto *rightBox = new QWidget(sidePage);
    auto *rightCol = new QVBoxLayout(rightBox);
    rightCol->setContentsMargins(2, 0, 0, 0);
    rightCol->setSpacing(2);
    rightHeader_ = new QLabel(quesail::trText(QStringLiteral("当前版本")), rightBox);
    rightHeader_->setObjectName(QStringLiteral("muted"));
    rightHeader_->setProperty("i18nSkip", true);
    rightEdit_ = new QPlainTextEdit(rightBox);
    rightEdit_->setObjectName(QStringLiteral("sqlDiffRightEdit"));
    rightEdit_->setReadOnly(true);
    rightEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    rightEdit_->setFont(monoFont);
    rightEdit_->setProperty("i18nSkip", true);
    auto *rightHl = new DiffSqlSyntaxHighlighter(rightEdit_->document());
    rightHl->setObjectName(QStringLiteral("diffRightHighlighter"));
    rightCol->addWidget(rightHeader_);
    rightCol->addWidget(rightEdit_, 1);

    sidePage->addWidget(leftBox);
    sidePage->addWidget(rightBox);
    stack_->addWidget(sidePage);

    // Page 1: Unified
    unifiedEdit_ = new QPlainTextEdit(stack_);
    unifiedEdit_->setObjectName(QStringLiteral("sqlDiffUnifiedEdit"));
    unifiedEdit_->setReadOnly(true);
    unifiedEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    unifiedEdit_->setFont(monoFont);
    unifiedEdit_->setProperty("i18nSkip", true);
    new UnifiedDiffHighlighter(unifiedEdit_->document());
    stack_->addWidget(unifiedEdit_);

    root->addWidget(stack_, 1);

    // Sync scrollbars between side-by-side panes
    auto syncBar = [this](QScrollBar *src, QScrollBar *dst) {
        connect(src, &QScrollBar::valueChanged, this, [this, dst](int v) {
            if (syncingScroll_)
                return;
            syncingScroll_ = true;
            dst->setValue(v);
            syncingScroll_ = false;
        });
    };
    syncBar(leftEdit_->verticalScrollBar(), rightEdit_->verticalScrollBar());
    syncBar(rightEdit_->verticalScrollBar(), leftEdit_->verticalScrollBar());
    syncBar(leftEdit_->horizontalScrollBar(), rightEdit_->horizontalScrollBar());
    syncBar(rightEdit_->horizontalScrollBar(), leftEdit_->horizontalScrollBar());

    connect(prevBtn_, &QToolButton::clicked, this, [this] {
        if (!diffResult_.hunks.isEmpty())
            jumpToHunk((currentHunk_ <= 0 ? int(diffResult_.hunks.size()) : currentHunk_) - 1);
    });
    connect(nextBtn_, &QToolButton::clicked, this, [this] {
        if (!diffResult_.hunks.isEmpty())
            jumpToHunk((currentHunk_ + 1) % int(diffResult_.hunks.size()));
    });
    connect(ignoreWsCheck_, &QCheckBox::toggled, this, [this](bool) {
        if (!fallbackMode_)
            rebuildRenderedDiff();
    });
    connect(sideBySideBtn_, &QToolButton::clicked, this, [this] { setSideBySide(true); });
    connect(unifiedBtn_, &QToolButton::clicked, this, [this] { setSideBySide(false); });

    connect(stageHunkBtn_, &QToolButton::clicked, this, [this] {
        if (currentHunk_ >= 0 && currentHunk_ < int(diffResult_.hunks.size()))
            emit stageHunkRequested(diffResult_.hunks.at(currentHunk_));
    });
    connect(unstageHunkBtn_, &QToolButton::clicked, this, [this] {
        if (currentHunk_ >= 0 && currentHunk_ < int(diffResult_.hunks.size()))
            emit unstageHunkRequested(diffResult_.hunks.at(currentHunk_));
    });
    connect(revertHunkBtn_, &QToolButton::clicked, this, [this] {
        if (currentHunk_ >= 0 && currentHunk_ < int(diffResult_.hunks.size()))
            emit revertHunkRequested(diffResult_.hunks.at(currentHunk_));
    });

    updateActionStates();
}

void SqlDiffView::setDiffTexts(const QString &leftTitle,
                               const QString &leftText,
                               const QString &rightTitle,
                               const QString &rightText,
                               quesail::DatabaseKind dialect,
                               const QString &relativePath) {
    fallbackMode_ = false;
    leftTitle_ = leftTitle;
    leftText_ = leftText;
    rightTitle_ = rightTitle;
    rightText_ = rightText;
    dialect_ = dialect;
    relativePath_ = relativePath;
    if (auto *lh = static_cast<DiffSqlSyntaxHighlighter *>(
            leftEdit_->document()->findChild<QObject *>(QStringLiteral("diffLeftHighlighter"), Qt::FindDirectChildrenOnly)))
        lh->setDialect(dialect);
    if (auto *rh = static_cast<DiffSqlSyntaxHighlighter *>(
            rightEdit_->document()->findChild<QObject *>(QStringLiteral("diffRightHighlighter"), Qt::FindDirectChildrenOnly)))
        rh->setDialect(dialect);
    rebuildRenderedDiff();
}

void SqlDiffView::setUnifiedFallback(const QString &title, const QString &unifiedDiffText) {
    fallbackMode_ = true;
    fallbackTitle_ = title;
    fallbackUnified_ = unifiedDiffText;
    diffResult_ = quesail::GitTextDiffResult{};
    hunkFirstRow_.clear();
    currentHunk_ = -1;
    titleLabel_->setText(title.isEmpty() ? quesail::trText(QStringLiteral("差异预览")) : title);
    statsLabel_->clear();
    unifiedEdit_->setPlainText(unifiedDiffText);
    stack_->setCurrentIndex(1);
    updateActionStates();
}

void SqlDiffView::clearView(const QString &placeholder) {
    fallbackMode_ = true;
    diffResult_ = quesail::GitTextDiffResult{};
    hunkFirstRow_.clear();
    currentHunk_ = -1;
    titleLabel_->setText(quesail::trText(QStringLiteral("差异预览")));
    statsLabel_->clear();
    leftEdit_->clear();
    rightEdit_->clear();
    unifiedEdit_->clear();
    unifiedEdit_->setPlaceholderText(placeholder);
    leftEdit_->setPlaceholderText(placeholder);
    rightEdit_->setPlaceholderText(placeholder);
    stack_->setCurrentIndex(sideBySide_ ? 0 : 1);
    updateActionStates();
}

void SqlDiffView::setHunkActions(bool canStage, bool canUnstage, bool canRevert) {
    canStage_ = canStage;
    canUnstage_ = canUnstage;
    canRevert_ = canRevert;
    updateActionStates();
}

void SqlDiffView::setSideBySide(bool sideBySide) {
    sideBySide_ = sideBySide;
    sideBySideBtn_->setChecked(sideBySide);
    unifiedBtn_->setChecked(!sideBySide);
    if (!fallbackMode_)
        stack_->setCurrentIndex(sideBySide_ ? 0 : 1);
}

void SqlDiffView::jumpToHunk(int index) {
    if (index < 0 || index >= int(hunkFirstRow_.size()))
        return;
    currentHunk_ = index;
    const int row = hunkFirstRow_.at(index);
    const QTextBlock lb = leftEdit_->document()->findBlockByNumber(row);
    if (lb.isValid()) {
        QTextCursor lc(lb);
        leftEdit_->setTextCursor(lc);
        leftEdit_->centerCursor();
    }
    const QTextBlock rb = rightEdit_->document()->findBlockByNumber(row);
    if (rb.isValid()) {
        QTextCursor rc(rb);
        rightEdit_->setTextCursor(rc);
        rightEdit_->centerCursor();
    }
    updateActionStates();
}

void SqlDiffView::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::StyleChange || event->type() == QEvent::PaletteChange))
        refreshThemeStyles();
}

void SqlDiffView::rebuildRenderedDiff() {
    diffResult_ = quesail::computeTextLineDiff(leftText_, rightText_, ignoreWsCheck_->isChecked());
    const QString title = !relativePath_.isEmpty()
                              ? relativePath_
                              : quesail::trText(QStringLiteral("%1 ↔ %2")).arg(leftTitle_, rightTitle_);
    titleLabel_->setText(title);
    leftHeader_->setText(leftTitle_);
    rightHeader_->setText(rightTitle_);
    statsLabel_->setText(QStringLiteral("+%1  -%2").arg(diffResult_.addedLines).arg(diffResult_.removedLines));

    hunkFirstRow_.clear();
    int hunkIdx = 0;
    bool inChange = false;
    for (int i = 0; i < int(diffResult_.rows.size()); ++i) {
        const bool isChg = diffResult_.rows.at(i).kind != quesail::TextDiffRowKind::Equal;
        if (isChg && !inChange) {
            hunkFirstRow_.append(i);
            ++hunkIdx;
        }
        inChange = isChg;
    }
    Q_UNUSED(hunkIdx);
    currentHunk_ = hunkFirstRow_.isEmpty() ? -1 : 0;

    renderSideBySide();
    renderUnified();
    stack_->setCurrentIndex(sideBySide_ ? 0 : 1);
    updateActionStates();
}

void SqlDiffView::renderSideBySide() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QColor addedBg = tintedThemeColor(c.success, 42);
    const QColor removedBg = tintedThemeColor(c.danger, 42);
    const QColor modBg = tintedThemeColor(c.warning, 42);
    const QColor emptyBg = tintedThemeColor(c.border, 24);

    QStringList leftLines;
    QStringList rightLines;
    leftLines.reserve(int(diffResult_.rows.size()));
    rightLines.reserve(int(diffResult_.rows.size()));
    for (const auto &row : diffResult_.rows) {
        const QString lno = row.leftLine > 0 ? QString::number(row.leftLine).rightJustified(4) : QStringLiteral("    ");
        const QString rno = row.rightLine > 0 ? QString::number(row.rightLine).rightJustified(4) : QStringLiteral("    ");
        leftLines.append(lno + QStringLiteral(" | ") + row.leftText);
        rightLines.append(rno + QStringLiteral(" | ") + row.rightText);
    }

    syncingScroll_ = true;
    leftEdit_->setPlainText(leftLines.join(QLatin1Char('\n')));
    rightEdit_->setPlainText(rightLines.join(QLatin1Char('\n')));
    syncingScroll_ = false;

    QList<QTextEdit::ExtraSelection> leftSel;
    QList<QTextEdit::ExtraSelection> rightSel;
    for (int i = 0; i < int(diffResult_.rows.size()); ++i) {
        const auto kind = diffResult_.rows.at(i).kind;
        if (kind == quesail::TextDiffRowKind::Equal)
            continue;
        auto addMark = [](QPlainTextEdit *edit, int blockNum, const QColor &bg, QList<QTextEdit::ExtraSelection> &out) {
            const QTextBlock b = edit->document()->findBlockByNumber(blockNum);
            if (!b.isValid() || !bg.isValid())
                return;
            QTextEdit::ExtraSelection s;
            s.format.setBackground(bg);
            s.format.setProperty(QTextFormat::FullWidthSelection, true);
            s.cursor = QTextCursor(b);
            out.append(s);
        };
        if (kind == quesail::TextDiffRowKind::Added) {
            addMark(leftEdit_, i, emptyBg, leftSel);
            addMark(rightEdit_, i, addedBg, rightSel);
        } else if (kind == quesail::TextDiffRowKind::Removed) {
            addMark(leftEdit_, i, removedBg, leftSel);
            addMark(rightEdit_, i, emptyBg, rightSel);
        } else {
            addMark(leftEdit_, i, modBg, leftSel);
            addMark(rightEdit_, i, modBg, rightSel);
        }
    }
    leftEdit_->setExtraSelections(leftSel);
    rightEdit_->setExtraSelections(rightSel);
}

void SqlDiffView::renderUnified() {
    if (diffResult_.hunks.isEmpty()) {
        unifiedEdit_->setPlainText(quesail::trText(QStringLiteral("无内容差异。")));
        return;
    }
    QStringList chunks;
    const QString path = relativePath_.isEmpty() ? QStringLiteral("script.sql") : relativePath_;
    for (const auto &h : diffResult_.hunks)
        chunks.append(quesail::buildHunkUnifiedPatch(path, h));
    unifiedEdit_->setPlainText(chunks.join(QLatin1Char('\n')));
}

void SqlDiffView::updateActionStates() {
    const bool hasHunks = !fallbackMode_ && !diffResult_.hunks.isEmpty();
    prevBtn_->setEnabled(hasHunks);
    nextBtn_->setEnabled(hasHunks);
    const bool validHunk = hasHunks && currentHunk_ >= 0 && currentHunk_ < int(diffResult_.hunks.size());
    stageHunkBtn_->setVisible(canStage_ && !fallbackMode_);
    unstageHunkBtn_->setVisible(canUnstage_ && !fallbackMode_);
    revertHunkBtn_->setVisible(canRevert_ && !fallbackMode_);
    stageHunkBtn_->setEnabled(validHunk && canStage_);
    unstageHunkBtn_->setEnabled(validHunk && canUnstage_);
    revertHunkBtn_->setEnabled(validHunk && canRevert_);
}

void SqlDiffView::refreshThemeStyles() {
    if (!fallbackMode_) {
        renderSideBySide();
        renderUnified();
    } else if (!fallbackUnified_.isEmpty()) {
        unifiedEdit_->setPlainText(fallbackUnified_);
    }
}
