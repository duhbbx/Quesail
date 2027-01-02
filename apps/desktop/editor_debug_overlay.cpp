#include "editor_debug_overlay.hpp"
#include "chrome_buttons.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QApplication>
#include <QClipboard>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
#include <QTextBlock>
#include <QTextLayout>
#include <algorithm>

namespace {
constexpr int kMaxVariables = 128;
constexpr int kMaxScannedLines = 2000;
constexpr int kMaxVarsPerLine = 3;
constexpr int kMaxValuePreviewChars = 42;
constexpr int kMaxLineTextChars = 130;
constexpr int kMaxTooltipValueChars = 4096;

struct TokenSpan {
    int start = 0;
    int end = 0;
    QString name;
};

bool isIdentStart(QChar ch) {
    return ch.isLetter() || ch == QLatin1Char('_') || ch == QLatin1Char('@');
}

bool isIdentPart(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') ||
           ch == QLatin1Char('$');
}

QVector<TokenSpan> scanLineIdentifiers(const QString &line) {
    QVector<TokenSpan> spans;
    const int n = int(line.size());
    int i = 0;
    while (i < n) {
        const QChar ch = line.at(i);
        // Line comments: -- ... or # ...
        if (ch == QLatin1Char('#'))
            break;
        if (ch == QLatin1Char('-') && i + 1 < n &&
            line.at(i + 1) == QLatin1Char('-')) {
            break;
        }
        // Single-line block comments: /* ... */
        if (ch == QLatin1Char('/') && i + 1 < n &&
            line.at(i + 1) == QLatin1Char('*')) {
            const int end = line.indexOf(QLatin1String("*/"), i + 2);
            if (end < 0)
                break;
            i = end + 2;
            continue;
        }
        // Single-quoted string literals: skip contents
        if (ch == QLatin1Char('\'')) {
            ++i;
            while (i < n) {
                if (line.at(i) == QLatin1Char('\\') && i + 1 < n) {
                    i += 2;
                    continue;
                }
                if (line.at(i) == QLatin1Char('\'')) {
                    if (i + 1 < n && line.at(i + 1) == QLatin1Char('\'')) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        // Quoted identifiers: "..." or `...`
        if (ch == QLatin1Char('"') || ch == QLatin1Char('`')) {
            const QChar quote = ch;
            const int start = i++;
            QString inner;
            while (i < n) {
                if (line.at(i) == quote) {
                    if (i + 1 < n && line.at(i + 1) == quote) {
                        inner.append(quote);
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                inner.append(line.at(i));
                ++i;
            }
            if (!inner.isEmpty())
                spans.push_back({start, i, inner});
            continue;
        }
        // Bare identifier (supporting @user_var style)
        if (isIdentStart(ch)) {
            const int start = i++;
            while (i < n && isIdentPart(line.at(i)))
                ++i;
            spans.push_back({start, i, line.mid(start, i - start)});
            continue;
        }
        ++i;
    }
    return spans;
}

QString singleLineText(QString raw) {
    raw.replace(QLatin1Char('\r'), QLatin1Char(' '));
    raw.replace(QLatin1Char('\n'), QLatin1Char(' '));
    raw.replace(QLatin1Char('\t'), QLatin1Char(' '));
    return raw.trimmed();
}

QString formatDurationMicros(qint64 micros) {
    if (micros < 1000)
        return QString::number(micros) + QStringLiteral("\u00b5s");
    if (micros < 1000000) {
        const double ms = double(micros) / 1000.0;
        return QString::number(ms, 'f', ms < 10.0 ? 1 : 0) + QStringLiteral("ms");
    }
    return QString::number(double(micros) / 1000000.0, 'f', 2) + QStringLiteral("s");
}
} // namespace

EditorDebugOverlay::EditorDebugOverlay(SqlEditor &editor) : editor_(editor) {}

void EditorDebugOverlay::setVariables(
    const QVector<quesail::DebugVariable> &variables, int activeLine,
    bool isReplay) {
    varMap_.clear();
    inlineLines_.clear();
    activeLine_ = qMax(0, activeLine);
    isReplay_ = isReplay;
    const int count = qMin(int(variables.size()), kMaxVariables);
    for (int i = 0; i < count; ++i) {
        const auto &v = variables.at(i);
        if (v.name.isEmpty())
            continue;
        varMap_.insert(v.name.toCaseFolded(), v);
    }
    rebuildInlineLines();
    editor_.viewport()->update();
}

void EditorDebugOverlay::clear() {
    if (varMap_.isEmpty() && inlineLines_.isEmpty() && activeLine_ == 0)
        return;
    varMap_.clear();
    inlineLines_.clear();
    activeLine_ = 0;
    isReplay_ = false;
    editor_.viewport()->update();
}

void EditorDebugOverlay::setLineProfile(
    const QSet<int> &executableLines,
    const QMap<int, quesail::DebugLineProfile> &lineStats) {
    executableLines_ = executableLines;
    lineStats_ = lineStats;
    editor_.viewport()->update();
}

void EditorDebugOverlay::clearLineProfile() {
    if (executableLines_.isEmpty() && lineStats_.isEmpty())
        return;
    executableLines_.clear();
    lineStats_.clear();
    editor_.viewport()->update();
}

void EditorDebugOverlay::setVariableSlice(const QString &varName,
                                          const QSet<int> &writeLines,
                                          const QSet<int> &readLines) {
    slicedVar_ = varName;
    sliceWriteLines_ = writeLines;
    sliceReadLines_ = readLines;
    editor_.viewport()->update();
}

void EditorDebugOverlay::clearVariableSlice() {
    if (slicedVar_.isEmpty() && sliceWriteLines_.isEmpty() && sliceReadLines_.isEmpty())
        return;
    slicedVar_.clear();
    sliceWriteLines_.clear();
    sliceReadLines_.clear();
    editor_.viewport()->update();
}

int EditorDebugOverlay::coveredLineCount() const {
    int count = 0;
    for (int ln : executableLines_) {
        const auto it = lineStats_.constFind(ln);
        if (it != lineStats_.cend() && it->hitCount > 0)
            ++count;
    }
    return count;
}

int EditorDebugOverlay::uncoveredLineCount() const {
    int count = 0;
    for (int ln : executableLines_) {
        const auto it = lineStats_.constFind(ln);
        if (it == lineStats_.cend() || it->hitCount <= 0)
            ++count;
    }
    return count;
}

QString EditorDebugOverlay::profileTextForLine(int line) const {
    const auto it = lineStats_.constFind(line);
    if (it == lineStats_.cend() || it->hitCount <= 0)
        return {};
    qint64 totalUs = 0;
    for (auto s = lineStats_.cbegin(); s != lineStats_.cend(); ++s)
        totalUs += qMax<qint64>(0, s->totalMicros);
    const QString hits = QStringLiteral("\u00d7") + QString::number(it->hitCount);
    if (it->totalMicros <= 0)
        return hits;
    const QString dur = formatDurationMicros(it->totalMicros);
    if (totalUs > 0) {
        const int pct = qBound(0, int((it->totalMicros * 100 + totalUs / 2) / totalUs), 100);
        return hits + QStringLiteral(" \u00b7 ") + dur + QStringLiteral(" (") +
               QString::number(pct) + QStringLiteral("%)");
    }
    return hits + QStringLiteral(" \u00b7 ") + dur;
}

QString EditorDebugOverlay::inlineTextForLine(int line) const {
    const auto it = inlineLines_.constFind(line);
    return it == inlineLines_.cend() ? QString{} : it->text;
}

bool EditorDebugOverlay::lineHasChangedValue(int line) const {
    const auto it = inlineLines_.constFind(line);
    return it != inlineLines_.cend() && it->changed;
}

QString EditorDebugOverlay::formatValuePreview(
    const quesail::DebugVariable &v) {
    if (!v.error.isEmpty())
        return quesail::trText(QStringLiteral("<错误>"));
    QString val;
    if (v.isNull) {
        val = QStringLiteral("NULL");
    } else {
        val = singleLineText(v.value);
        if (int(val.size()) > kMaxValuePreviewChars)
            val = val.left(kMaxValuePreviewChars) + QChar(0x2026);
    }
    if (v.stale)
        val.prepend(QLatin1Char('~'));
    return val;
}

QString EditorDebugOverlay::formatFullValue(const quesail::DebugVariable &v) {
    if (!v.error.isEmpty())
        return quesail::trText(QStringLiteral("不可用：%1")).arg(v.error);
    if (v.isNull)
        return QStringLiteral("NULL");
    return v.value.left(kMaxTooltipValueChars);
}

void EditorDebugOverlay::rebuildInlineLines() {
    inlineLines_.clear();
    if (varMap_.isEmpty() || !editor_.document())
        return;
    const int docLines = editor_.document()->blockCount();
    const int limitLine = qMin(
        kMaxScannedLines, activeLine_ > 0 ? qMin(activeLine_, docLines) : docLines);
    for (int lineNo = 1; lineNo <= limitLine; ++lineNo) {
        const auto block = editor_.document()->findBlockByNumber(lineNo - 1);
        if (!block.isValid())
            break;
        const QString text = block.text();
        if (text.isEmpty())
            continue;
        const auto tokens = scanLineIdentifiers(text);
        if (tokens.isEmpty())
            continue;
        QSet<QString> seen;
        QStringList parts;
        bool changed = false;
        for (const auto &tok : tokens) {
            const QString key = tok.name.toCaseFolded();
            if (seen.contains(key))
                continue;
            const auto it = varMap_.constFind(key);
            if (it == varMap_.cend())
                continue;
            seen.insert(key);
            parts.append(it->name + QStringLiteral(" = ") +
                         formatValuePreview(*it));
            changed |= it->changed;
            if (int(parts.size()) >= kMaxVarsPerLine)
                break;
        }
        if (parts.isEmpty())
            continue;
        QString joined = parts.join(QStringLiteral("  \u00b7  "));
        if (int(joined.size()) > kMaxLineTextChars)
            joined = joined.left(kMaxLineTextChars) + QChar(0x2026);
        inlineLines_.insert(lineNo, {std::move(joined), changed});
    }
}

std::optional<quesail::DebugVariable> EditorDebugOverlay::variableAtPosition(
    int pos) const {
    if (varMap_.isEmpty() || !editor_.document())
        return std::nullopt;
    const auto block = editor_.document()->findBlock(pos);
    if (!block.isValid())
        return std::nullopt;
    const int col = pos - block.position();
    const auto tokens = scanLineIdentifiers(block.text());
    for (const auto &tok : tokens) {
        if (col >= tok.start && col <= tok.end) {
            const auto it = varMap_.constFind(tok.name.toCaseFolded());
            if (it != varMap_.cend())
                return *it;
        }
    }
    return std::nullopt;
}

void EditorDebugOverlay::paint(const QRect &clipRect, int debugLine,
                               const QString &debugError) const {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    const int vpWidth = editor_.viewport()->width();

    if (debugLine > 0 && !debugError.isEmpty()) {
        const auto block = editor_.document()->findBlockByNumber(debugLine - 1);
        if (block.isValid()) {
            QPainter hint(editor_.viewport());
            const auto rect = editor_.blockBoundingGeometry(block).translated(
                editor_.contentOffset());
            hint.fillRect(QRectF(0, rect.bottom(), vpWidth,
                                 editor_.fontMetrics().height() + 4),
                          QColor(ed.errorBg));
            hint.setPen(QColor(ed.errorText));
            hint.drawText(
                QPointF(8, rect.bottom() + editor_.fontMetrics().ascent() + 2),
                debugError.left(150));
        }
    }

    if (inlineLines_.isEmpty() && executableLines_.isEmpty() &&
        lineStats_.isEmpty() && slicedVar_.isEmpty())
        return;

    qint64 totalProfileMicros = 0;
    for (auto s = lineStats_.cbegin(); s != lineStats_.cend(); ++s)
        totalProfileMicros += qMax<qint64>(0, s->totalMicros);

    QPainter painter(editor_.viewport());
    painter.setClipRect(clipRect);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QFont badgeFont = quesail::ui::adjustedFont(editor_.font(), -1.0, 9.0);
    badgeFont.setItalic(true);
    painter.setFont(badgeFont);
    const QFontMetricsF fm(badgeFont);

    constexpr qreal kGap = 20.0;
    constexpr qreal kPadX = 6.0;
    constexpr qreal kMinAvail = 48.0;
    constexpr qreal kRadius = 4.0;

    for (auto block = editor_.firstVisibleBlock(); block.isValid();
         block = block.next()) {
        const auto geom = editor_.blockBoundingGeometry(block).translated(
            editor_.contentOffset());
        if (geom.top() > clipRect.bottom())
            break;
        if (!block.isVisible() || geom.bottom() < clipRect.top() ||
            !block.layout() || block.layout()->lineCount() == 0)
            continue;
        const int lineNo = block.blockNumber() + 1;
        // Left-edge coverage rail for executable lines.
        if (executableLines_.contains(lineNo)) {
            const auto ps = lineStats_.constFind(lineNo);
            const bool covered = ps != lineStats_.cend() && ps->hitCount > 0;
            QColor railColor(covered ? c.success : c.borderSubtle);
            railColor.setAlpha(covered ? 205 : 145);
            painter.fillRect(QRectF(1.0, geom.top() + 1.0, 3.0, qMax<qreal>(2.0, geom.height() - 2.0)),
                             railColor);
        }
        // Dynamic variable slice rail & subtle line tint.
        if (!slicedVar_.isEmpty()) {
            const bool isWrite = sliceWriteLines_.contains(lineNo);
            const bool isRead = !isWrite && sliceReadLines_.contains(lineNo);
            if (isWrite || isRead) {
                QColor tint(isWrite ? c.accentSoft : c.bgSubtle);
                tint.setAlpha(isWrite ? 90 : 55);
                painter.fillRect(QRectF(0.0, geom.top(), vpWidth, geom.height()), tint);
                QColor bar(isWrite ? c.accent : c.accentBorder);
                bar.setAlpha(isWrite ? 235 : 165);
                painter.fillRect(QRectF(5.0, geom.top() + 1.0, 3.0, qMax<qreal>(2.0, geom.height() - 2.0)), bar);
            }
        }

        const auto lastLine =
            block.layout()->lineAt(block.layout()->lineCount() - 1);
        qreal cursorX = geom.left() + lastLine.naturalTextWidth() + kGap;
        const qreal lineTop = geom.top() + lastLine.y();
        const qreal lineH = lastLine.height();
        const qreal pillH = qMin(lineH - 2.0, fm.height() + 2.0);
        const qreal pillY = lineTop + (lineH - pillH) / 2.0;

        const auto it = inlineLines_.constFind(lineNo);
        if (it != inlineLines_.cend()) {
            const qreal avail = vpWidth - cursorX - 8.0;
            if (avail >= kMinAvail) {
                const QString drawn =
                    fm.elidedText(it->text, Qt::ElideRight, avail - 2.0 * kPadX);
                if (!drawn.isEmpty()) {
                    const qreal pillW = fm.horizontalAdvance(drawn) + 2.0 * kPadX;
                    const QRectF pillRect(cursorX, pillY, pillW, pillH);
                    QColor bg(it->changed ? c.badgeStagingBg : c.bgSubtle);
                    bg.setAlpha(it->changed ? 225 : 205);
                    QColor border(it->changed ? c.accent : c.borderSubtle);
                    border.setAlpha(it->changed ? 120 : 165);
                    const QColor fg(it->changed ? c.badgeStagingFg : c.textMuted);
                    QPainterPath path;
                    path.addRoundedRect(pillRect, kRadius, kRadius);
                    painter.fillPath(path, bg);
                    painter.setPen(QPen(border, 1.0));
                    painter.drawPath(path);
                    painter.setPen(fg);
                    painter.drawText(pillRect.adjusted(kPadX, 0, -kPadX, 0),
                                     Qt::AlignVCenter | Qt::AlignLeft, drawn);
                    cursorX = pillRect.right() + 6.0;
                }
            }
        }

        const QString profText = profileTextForLine(lineNo);
        if (!profText.isEmpty()) {
            const qreal avail = vpWidth - cursorX - 8.0;
            if (avail >= kMinAvail) {
                const auto ps = lineStats_.constFind(lineNo);
                const int pct = (ps != lineStats_.cend() && totalProfileMicros > 0)
                                    ? int((ps->totalMicros * 100 + totalProfileMicros / 2) / totalProfileMicros)
                                    : 0;
                const bool hot = ps != lineStats_.cend() && ps->totalMicros >= 500 && pct >= 40;
                const bool warm = !hot && ps != lineStats_.cend() && ps->totalMicros >= 500 && pct >= 15;
                const QString drawn = fm.elidedText(profText, Qt::ElideRight, avail - 2.0 * kPadX);
                if (!drawn.isEmpty()) {
                    const qreal pillW = fm.horizontalAdvance(drawn) + 2.0 * kPadX;
                    const QRectF pillRect(cursorX, pillY, pillW, pillH);
                    QColor bg(hot ? c.badgeProdBg : warm ? c.badgeStagingBg : c.bgSubtle);
                    bg.setAlpha(hot || warm ? 220 : 190);
                    QColor fg(hot ? c.badgeProdFg : warm ? c.badgeStagingFg : c.textMuted);
                    QPainterPath path;
                    path.addRoundedRect(pillRect, kRadius, kRadius);
                    painter.fillPath(path, bg);
                    painter.setPen(fg);
                    painter.drawText(pillRect.adjusted(kPadX, 0, -kPadX, 0),
                                     Qt::AlignVCenter | Qt::AlignLeft, drawn);
                }
            }
        }
    }
}

bool EditorDebugOverlay::tryShowTooltip(
    int pos, const QRect &caretRect, quesail::ui::DiagnosticCard *card) const {
    if (!card || varMap_.isEmpty())
        return false;
    const auto found = variableAtPosition(pos);
    if (!found)
        return false;
    const auto &v = *found;
    const QString title =
        v.parameter ? quesail::trText(QStringLiteral("参数 · %1")).arg(v.name)
                    : quesail::trText(QStringLiteral("局部变量 · %1")).arg(v.name);
    QStringList lines;
    if (!v.type.isEmpty())
        lines.append(quesail::trText(QStringLiteral("类型：%1")).arg(v.type));
    lines.append(quesail::trText(QStringLiteral("值：%1")).arg(formatFullValue(v)));
    if (v.changed)
        lines.append(quesail::trText(QStringLiteral("状态：本步已变更")));
    else if (v.stale)
        lines.append(quesail::trText(QStringLiteral("状态：执行后未更新")));
    const QString footer = isReplay_
                               ? quesail::trText(QStringLiteral("时间轴回放快照"))
                               : quesail::trText(QStringLiteral("当前暂停快照"));
    const QString rawVal = v.isNull ? QStringLiteral("NULL") : v.value;
    QVector<QPair<QString, std::function<void()>>> actions;
    actions.push_back({quesail::trText(QStringLiteral("复制值")), [rawVal] {
                           QApplication::clipboard()->setText(rawVal);
                       }});
    const QRect anchor(editor_.viewport()->mapToGlobal(caretRect.topLeft()),
                       caretRect.size());
    card->present(title, lines.join(QLatin1Char('\n')), footer,
                  !v.error.isEmpty(), anchor, actions);
    return true;
}
