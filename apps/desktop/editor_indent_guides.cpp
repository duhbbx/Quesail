// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_indent_guides.hpp"

#include "editor.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractTextDocumentLayout>
#include <QFontMetricsF>
#include <QPainter>
#include <QRect>
#include <QRectF>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QWidget>
#include <algorithm>
#include <cmath>

namespace {

constexpr int kMaxScopeScanBlocks = 2000;
constexpr int kMaxBlankBridgeScanBlocks = 500;
constexpr int kMaxGuideLevels = 24;

int clampIndentStep(int indentWidth) {
    return qBound(1, indentWidth, 8);
}

int blockEffectiveIndent(const QTextDocument *doc,
                         const QTextBlock &block,
                         int step,
                         bool *isBlankOut = nullptr) {
    bool isBlank = true;
    const int rawCols = measureLeadingIndentColumns(block.text(), step, &isBlank);
    if (isBlankOut)
        *isBlankOut = isBlank;
    if (!isBlank || !doc)
        return rawCols;

    bool hasPrev = false;
    int prevCols = 0;
    QTextBlock prev = block.previous();
    for (int scanned = 0; prev.isValid() && scanned < kMaxBlankBridgeScanBlocks;
         prev = prev.previous(), ++scanned) {
        bool prevBlank = true;
        const int cols = measureLeadingIndentColumns(prev.text(), step, &prevBlank);
        if (!prevBlank) {
            hasPrev = true;
            prevCols = cols;
            break;
        }
    }

    bool hasNext = false;
    int nextCols = 0;
    QTextBlock next = block.next();
    for (int scanned = 0; next.isValid() && scanned < kMaxBlankBridgeScanBlocks;
         next = next.next(), ++scanned) {
        bool nextBlank = true;
        const int cols = measureLeadingIndentColumns(next.text(), step, &nextBlank);
        if (!nextBlank) {
            hasNext = true;
            nextCols = cols;
            break;
        }
    }

    const int bridgeCols = (hasPrev && hasNext) ? qMin(prevCols, nextCols) : 0;
    return qMax(rawCols, bridgeCols);
}

} // namespace

int measureLeadingIndentColumns(const QString &text, int indentWidth, bool *isBlankOut) {
    const int step = clampIndentStep(indentWidth);
    int cols = 0;
    bool isBlank = true;
    for (const QChar ch : text) {
        if (ch == QLatin1Char(' ')) {
            ++cols;
        } else if (ch == QLatin1Char('\t')) {
            cols += step - (cols % step);
        } else if (ch == QLatin1Char('\r')) {
            continue;
        } else {
            isBlank = false;
            break;
        }
    }
    if (isBlankOut)
        *isBlankOut = isBlank;
    return cols;
}

ActiveIndentGuideRange computeActiveIndentGuideRange(const QTextDocument *doc,
                                                     int caretBlockNumber,
                                                     int indentWidth) {
    if (!doc || caretBlockNumber < 0)
        return {};
    const QTextBlock caretBlock = doc->findBlockByNumber(caretBlockNumber);
    if (!caretBlock.isValid())
        return {};

    const int step = clampIndentStep(indentWidth);
    bool caretBlank = true;
    const int caretRawCols = measureLeadingIndentColumns(caretBlock.text(), step, &caretBlank);

    // Case A: Caret sits on a block-opening header line whose next non-blank line is more indented.
    if (!caretBlank) {
        bool hasNext = false;
        int nextCols = 0;
        QTextBlock next = caretBlock.next();
        for (int scanned = 0; next.isValid() && scanned < kMaxBlankBridgeScanBlocks;
             next = next.next(), ++scanned) {
            bool nextBlank = true;
            const int cols = measureLeadingIndentColumns(next.text(), step, &nextBlank);
            if (!nextBlank) {
                hasNext = true;
                nextCols = cols;
                break;
            }
        }
        if (hasNext && nextCols > caretRawCols) {
            const int activeCol = (caretRawCols / step) * step;
            int lastNonBlankInRange = -1;
            QTextBlock scan = caretBlock.next();
            for (int scanned = 0; scan.isValid() && scanned < kMaxScopeScanBlocks;
                 scan = scan.next(), ++scanned) {
                bool scanBlank = true;
                const int cols = measureLeadingIndentColumns(scan.text(), step, &scanBlank);
                if (!scanBlank) {
                    if (cols <= activeCol)
                        break;
                    lastNonBlankInRange = scan.blockNumber();
                }
            }
            if (lastNonBlankInRange >= caretBlockNumber + 1)
                return {activeCol, caretBlockNumber + 1, lastNonBlankInRange};
        }
    }

    // Case B: Caret is inside an indented block or on an enclosed blank line.
    const int eff = caretBlank ? blockEffectiveIndent(doc, caretBlock, step) : caretRawCols;
    if (eff <= 0)
        return {};

    const int activeCol = ((eff - 1) / step) * step;

    int startBlock = caretBlockNumber;
    int firstNonBlank = -1;
    bool hitParent = false;
    QTextBlock up = caretBlock;
    for (int scanned = 0; up.isValid() && scanned < kMaxScopeScanBlocks;
         up = up.previous(), ++scanned) {
        bool upBlank = true;
        const int cols = measureLeadingIndentColumns(up.text(), step, &upBlank);
        if (!upBlank) {
            if (cols <= activeCol) {
                hitParent = true;
                break;
            }
            firstNonBlank = up.blockNumber();
        }
        startBlock = up.blockNumber();
    }
    if (!hitParent && firstNonBlank >= 0 && caretBlockNumber >= firstNonBlank)
        startBlock = firstNonBlank;

    int lastNonBlank = -1;
    QTextBlock down = caretBlock;
    for (int scanned = 0; down.isValid() && scanned < kMaxScopeScanBlocks;
         down = down.next(), ++scanned) {
        bool downBlank = true;
        const int cols = measureLeadingIndentColumns(down.text(), step, &downBlank);
        if (!downBlank) {
            if (cols <= activeCol)
                break;
            lastNonBlank = down.blockNumber();
        }
    }
    const int endBlock = qMax(caretBlockNumber, lastNonBlank);
    if (endBlock < startBlock)
        return {};
    return {activeCol, startBlock, endBlock};
}

QVector<int> computeLineIndentGuideStops(const QTextDocument *doc,
                                         int blockNumber,
                                         int indentWidth) {
    QVector<int> stops;
    if (!doc || blockNumber < 0)
        return stops;
    const QTextBlock block = doc->findBlockByNumber(blockNumber);
    if (!block.isValid())
        return stops;
    const int step = clampIndentStep(indentWidth);
    const int eff = blockEffectiveIndent(doc, block, step);
    if (eff <= 0)
        return stops;
    int emitted = 0;
    for (int col = 0; col < eff && emitted < kMaxGuideLevels; col += step, ++emitted)
        stops.append(col);
    return stops;
}

void SqlEditor::setIndentGuidesEnabled(bool enabled) {
    if (indentGuidesEnabled_ == enabled)
        return;
    indentGuidesEnabled_ = enabled;
    lastIndentGuideBlock_ = -1;
    if (auto *vp = viewport())
        vp->update();
}

void paintEditorIndentGuides(const SqlEditor &editor, const QRect &clipRect) {
    if (!editor.indentGuidesEnabled_ || editor.largeDocument_ ||
        !editor.document() || !editor.viewport() || clipRect.isEmpty()) {
        return;
    }
    const qreal spaceWidth = QFontMetricsF(editor.font()).horizontalAdvance(QLatin1Char(' '));
    if (spaceWidth <= 0.5)
        return;

    const auto spec = quesail::activeThemeSpec();
    QColor inactiveColor(spec.editor.gutterText);
    inactiveColor.setAlpha(spec.isDark ? 72 : 68);
    QColor activeColor(spec.colors.textSecondary);
    activeColor.setAlpha(spec.isDark ? 165 : 155);

    const int step = clampIndentStep(editor.indentWidth_);
    const QTextDocument *doc = editor.document();
    const ActiveIndentGuideRange active =
        computeActiveIndentGuideRange(doc, editor.textCursor().blockNumber(), step);

    QPainter painter(editor.viewport());
    painter.setClipRect(clipRect);
    painter.setRenderHint(QPainter::Antialiasing, false);

    const QPointF offset = editor.contentOffset();
    const qreal clipTop = clipRect.top();
    const qreal clipBottom = clipRect.bottom() + 1;
    const qreal clipLeft = clipRect.left() - 1;
    const qreal clipRight = clipRect.right() + 1;

    for (QTextBlock block = editor.firstVisibleBlock(); block.isValid();
         block = editor.nextVisibleBlock(block)) {
        const QRectF bounds = editor.blockBoundingGeometry(block).translated(offset);
        if (bounds.top() > clipBottom)
            break;
        if (!block.isVisible() || bounds.bottom() < clipTop)
            continue;

        qreal yTop = bounds.top();
        qreal yBottom = bounds.bottom();
        const QTextLayout *layout = block.layout();
        if (layout && layout->lineCount() > 1)
            yBottom = bounds.top() + layout->lineAt(1).y();

        yTop = qMax(yTop, clipTop);
        yBottom = qMin(yBottom, clipBottom);
        if (yBottom <= yTop)
            continue;

        const qreal originX =
            bounds.left() + ((layout && layout->lineCount() > 0) ? layout->lineAt(0).cursorToX(0) : 0.0);
        const int blockNum = block.blockNumber();
        const QVector<int> stops = computeLineIndentGuideStops(doc, blockNum, step);
        if (stops.isEmpty())
            continue;

        const bool blockInActive =
            active.isValid() && blockNum >= active.startBlock && blockNum <= active.endBlock;
        for (const int col : stops) {
            const qreal x = std::floor(originX + col * spaceWidth);
            if (x < clipLeft || x > clipRight)
                continue;
            const bool isActive = blockInActive && col == active.column;
            painter.fillRect(QRectF(x, yTop, 1.0, yBottom - yTop),
                             isActive ? activeColor : inactiveColor);
        }
    }
}

void onEditorIndentGuideCursorMoved(SqlEditor &editor) {
    if (!editor.indentGuidesEnabled_ || editor.largeDocument_)
        return;
    const int blockNum = editor.textCursor().blockNumber();
    if (blockNum == editor.lastIndentGuideBlock_)
        return;
    editor.lastIndentGuideBlock_ = blockNum;
    if (auto *vp = editor.viewport())
        vp->update();
}
