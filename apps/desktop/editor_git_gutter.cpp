// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_git_gutter.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "theme_style.hpp"
#include "popup_surface.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>

EditorGitGutter::EditorGitGutter(SqlEditor &editor) : QObject(&editor), editor_(editor) {
    debounceTimer_.setSingleShot(true);
    debounceTimer_.setInterval(300);
    connect(&debounceTimer_, &QTimer::timeout, this, &EditorGitGutter::recomputeDiff);
    connect(&editor_, &QPlainTextEdit::textChanged, this, [this] {
        if (hasBaseline_)
            debounceTimer_.start();
    });
}

void EditorGitGutter::setBaselineText(const QString &repoRoot,
                                      const QString &relativePath,
                                      const QString &baselineText,
                                      bool fileExistsInHead) {
    repoRoot_ = repoRoot;
    relativePath_ = relativePath;
    baselineText_ = baselineText;
    existsInHead_ = fileExistsInHead;
    hasBaseline_ = true;
    debounceTimer_.stop();
    recomputeDiff();
}

void EditorGitGutter::clearBaseline() {
    debounceTimer_.stop();
    repoRoot_.clear();
    relativePath_.clear();
    baselineText_.clear();
    hasBaseline_ = false;
    existsInHead_ = true;
    diff_ = quesail::GitTextDiffResult{};
    marksByLine_.clear();
    hunkByLine_.clear();
    if (editor_.sqlGutter())
        editor_.sqlGutter()->update();
}

void EditorGitGutter::setBlameLines(QVector<quesail::GitBlameLine> lines) {
    blameByLine_.clear();
    for (const auto &l : lines) {
        if (l.lineNumber > 0)
            blameByLine_.insert(l.lineNumber, l);
    }
    blameEnabled_ = !blameByLine_.isEmpty();
    editor_.viewport()->update();
}

void EditorGitGutter::clearBlame() {
    blameByLine_.clear();
    blameEnabled_ = false;
    editor_.viewport()->update();
}

void EditorGitGutter::setShowDiffMarks(bool enabled) {
    if (showDiffMarks_ == enabled)
        return;
    showDiffMarks_ = enabled;
    if (editor_.sqlGutter())
        editor_.sqlGutter()->update();
}

void EditorGitGutter::recomputeDiff() {
    marksByLine_.clear();
    hunkByLine_.clear();
    if (!hasBaseline_ || editor_.largeDocument()) {
        diff_ = quesail::GitTextDiffResult{};
        if (editor_.sqlGutter())
            editor_.sqlGutter()->update();
        return;
    }
    if (!existsInHead_) {
        const int blocks = qMax(1, editor_.document()->blockCount());
        diff_ = quesail::GitTextDiffResult{};
        for (int b = 1; b <= blocks; ++b)
            marksByLine_.insert(b, LineMark::Added);
        if (editor_.sqlGutter())
            editor_.sqlGutter()->update();
        return;
    }
    diff_ = quesail::computeTextLineDiff(baselineText_, editor_.toPlainText(), false);
    for (int hi = 0; hi < int(diff_.hunks.size()); ++hi) {
        const auto &h = diff_.hunks.at(hi);
        if (h.kind == quesail::TextDiffHunkKind::Added) {
            for (int k = 0; k < h.newCount; ++k) {
                const int ln = h.newStart + k;
                marksByLine_.insert(ln, LineMark::Added);
                hunkByLine_.insert(ln, hi);
            }
        } else if (h.kind == quesail::TextDiffHunkKind::Modified) {
            for (int k = 0; k < h.newCount; ++k) {
                const int ln = h.newStart + k;
                marksByLine_.insert(ln, LineMark::Modified);
                hunkByLine_.insert(ln, hi);
            }
        } else {
            if (h.newStart <= 0) {
                marksByLine_.insert(1, LineMark::DeletedAbove);
                hunkByLine_.insert(1, hi);
            } else {
                marksByLine_.insert(h.newStart, LineMark::DeletedBelow);
                hunkByLine_.insert(h.newStart, hi);
            }
        }
    }
    if (editor_.sqlGutter())
        editor_.sqlGutter()->update();
}

void EditorGitGutter::paint(QPainter &painter, const QTextBlock &block, int top) {
    if (!showDiffMarks_ || !hasBaseline_ || !editor_.sqlGutter())
        return;
    const int line = block.blockNumber() + 1;
    const auto it = marksByLine_.constFind(line);
    if (it == marksByLine_.cend())
        return;

    const auto &c = quesail::activeThemeSpec().colors;
    const int h = editor_.fontMetrics().height();
    const int x = editor_.sqlGutter()->width() - 3;

    painter.save();
    painter.setPen(Qt::NoPen);
    switch (it.value()) {
    case LineMark::Added:
        painter.setBrush(QColor(c.success));
        painter.drawRect(x, top + 1, 3, qMax(2, h - 2));
        break;
    case LineMark::Modified:
        painter.setBrush(QColor(c.accent));
        painter.drawRect(x, top + 1, 3, qMax(2, h - 2));
        break;
    case LineMark::DeletedBelow: {
        painter.setBrush(QColor(c.danger));
        const QPointF tri[]{{double(x - 2), double(top + h)},
                            {double(x + 3), double(top + h - 4)},
                            {double(x + 3), double(top + h + 4)}};
        painter.drawPolygon(tri, 3);
        break;
    }
    case LineMark::DeletedAbove: {
        painter.setBrush(QColor(c.danger));
        const QPointF tri[]{{double(x - 2), double(top)},
                            {double(x + 3), double(top - 3)},
                            {double(x + 3), double(top + 4)}};
        painter.drawPolygon(tri, 3);
        break;
    }
    }
    painter.restore();
}

void EditorGitGutter::paintBlame(QPainter &painter, const QRect &rect) {
    if (!blameEnabled_ || blameByLine_.isEmpty())
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    QColor fg(c.textMuted);
    fg.setAlpha(180);
    painter.save();
    painter.setClipRect(rect);
    painter.setPen(fg);
    const QFont bf = quesail::ui::adjustedFont(editor_.font(), -1);
    painter.setFont(bf);
    const QFontMetrics fm(bf);

    const int vpWidth = editor_.viewport()->width();
    for (QTextBlock block = editor_.firstVisibleBlock(); block.isValid(); block = block.next()) {
        const auto geom = editor_.blockBoundingGeometry(block).translated(editor_.contentOffset());
        if (geom.top() > editor_.viewport()->height())
            break;
        if (!block.isVisible() || geom.bottom() < 0)
            continue;
        const auto it = blameByLine_.constFind(block.blockNumber() + 1);
        if (it == blameByLine_.cend())
            continue;
        const auto &bl = it.value();
        const QString text = QStringLiteral("%1 · %2 · %3").arg(bl.author, bl.dateIso, bl.shortHash);
        const int tw = fm.horizontalAdvance(text);
        const int lineEndX = int(geom.left()) + editor_.fontMetrics().horizontalAdvance(block.text()) + 28;
        if (lineEndX + tw + 12 > vpWidth)
            continue;
        painter.drawText(vpWidth - tw - 12, int(geom.top()) + editor_.fontMetrics().ascent(), text);
    }
    painter.restore();
}

int EditorGitGutter::hunkIndexForLine(int lineOneBased) const {
    return hunkByLine_.value(lineOneBased, -1);
}

bool EditorGitGutter::handleClick(const QTextBlock &block, const QPoint &globalPos) {
    if (!showDiffMarks_ || !hasBaseline_ || !existsInHead_)
        return false;
    const int hi = hunkIndexForLine(block.blockNumber() + 1);
    if (hi < 0 || hi >= int(diff_.hunks.size()))
        return false;
    showHunkPopup(hi, globalPos);
    return true;
}

QString EditorGitGutter::tooltipForBlock(const QTextBlock &block) const {
    const int line = block.blockNumber() + 1;
    QStringList parts;
    if (showDiffMarks_) {
        const auto gitIt = marksByLine_.constFind(line);
        if (gitIt != marksByLine_.cend()) {
            if (gitIt.value() == LineMark::Added)
                parts << quesail::trText(QStringLiteral("Git：新增行（点击查看或还原）"));
            else if (gitIt.value() == LineMark::Modified)
                parts << quesail::trText(QStringLiteral("Git：修改行（点击查看原内容或还原）"));
            else
                parts << quesail::trText(QStringLiteral("Git：此处删除了内容（点击查看或还原）"));
        }
    }
    if (blameEnabled_) {
        const auto blIt = blameByLine_.constFind(line);
        if (blIt != blameByLine_.cend()) {
            const auto &b = blIt.value();
            parts << QStringLiteral("%1 (%2) %3\n%4").arg(b.author, b.dateIso, b.shortHash, b.summary);
        }
    }
    return parts.join(QStringLiteral("\n"));
}

bool EditorGitGutter::revertHunkAtLine(int lineOneBased) {
    const int hi = hunkIndexForLine(lineOneBased);
    if (hi < 0 || hi >= int(diff_.hunks.size()) || editor_.isReadOnly())
        return false;
    const QString current = editor_.toPlainText();
    const QString reverted = quesail::revertHunkInText(current, diff_.hunks.at(hi));
    if (reverted == current)
        return false;
    QTextCursor cursor = editor_.textCursor();
    const int pos = qBound(0, cursor.position(), int(reverted.size()));
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(reverted);
    cursor.endEditBlock();
    cursor.setPosition(pos);
    editor_.setTextCursor(cursor);
    recomputeDiff();
    return true;
}

void EditorGitGutter::showHunkPopup(int hunkIndex, const QPoint &globalPos) {
    if (hunkIndex < 0 || hunkIndex >= int(diff_.hunks.size()))
        return;
    const quesail::TextDiffHunk hunk = diff_.hunks.at(hunkIndex);
    auto *popup = new quesail::ui::PopupSurface(&editor_, Qt::Popup);
    popup->setAttribute(Qt::WA_DeleteOnClose);
    popup->setMinimumWidth(420);
    auto *layout = new QVBoxLayout(popup);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);

    auto *title = new QLabel(quesail::trText(QStringLiteral("Git 变更块（HEAD 原始内容）")), popup);
    title->setObjectName(QStringLiteral("sectionTitle"));
    layout->addWidget(title);

    auto *origEdit = new QPlainTextEdit(popup);
    origEdit->setReadOnly(true);
    origEdit->setProperty("i18nSkip", true);
    origEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    origEdit->setMaximumHeight(160);
    const QString origText = hunk.oldLines.isEmpty()
                                 ? quesail::trText(QStringLiteral("（此块为新增内容，HEAD 中无对应行）"))
                                 : hunk.oldLines.join(QLatin1Char('\n'));
    origEdit->setPlainText(origText);
    layout->addWidget(origEdit);

    auto *btnRow = new QHBoxLayout;
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(6);
    auto *copyBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("复制原内容")), QStringLiteral("gitHunkCopy"), popup);
    auto *revertBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("还原此更改块")), QStringLiteral("gitHunkRevert"), popup);
    auto *diffBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("打开完整对比")), QStringLiteral("gitHunkOpenDiff"), popup);
    revertBtn->setEnabled(!editor_.isReadOnly());
    btnRow->addWidget(copyBtn);
    btnRow->addWidget(revertBtn);
    btnRow->addWidget(diffBtn);
    btnRow->addStretch(1);
    layout->addLayout(btnRow);
    diffBtn->setVisible(bool(openDiffRequested));

    QPointer<EditorGitGutter> self(this);
    QPointer<quesail::ui::PopupSurface> safePopup(popup);
    connect(copyBtn, &QToolButton::clicked, popup, [hunk, safePopup] {
        QApplication::clipboard()->setText(hunk.oldLines.join(QLatin1Char('\n')));
        if (safePopup)
            safePopup->close();
    });
    connect(revertBtn, &QToolButton::clicked, popup, [self, hunk, safePopup] {
        if (self && !self->editor_.isReadOnly()) {
            const QString current = self->editor_.toPlainText();
            const QString reverted = quesail::revertHunkInText(current, hunk);
            if (reverted != current) {
                QTextCursor c = self->editor_.textCursor();
                const int pos = qBound(0, c.position(), int(reverted.size()));
                c.beginEditBlock();
                c.select(QTextCursor::Document);
                c.insertText(reverted);
                c.endEditBlock();
                c.setPosition(pos);
                self->editor_.setTextCursor(c);
                self->recomputeDiff();
            }
        }
        if (safePopup)
            safePopup->close();
    });
    connect(diffBtn, &QToolButton::clicked, popup, [self, safePopup] {
        if (safePopup)
            safePopup->close();
        if (self && self->openDiffRequested)
            self->openDiffRequested();
    });

    popup->adjustSize();
    popup->move(globalPos);
    popup->show();
}
