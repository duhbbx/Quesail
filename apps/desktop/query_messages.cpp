// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_messages.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "inline_find_bar.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractListModel>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QDateTime>
#include <QEvent>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTextBlock>
#include <QTextLayout>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace {

constexpr int maxMessageEntries = 2500;
constexpr int maxSearchMatches = 2000;
constexpr int maxDisplayedOutputLines = 40;
constexpr int rowPadX = 12;
constexpr int rowPadY = 8;
constexpr int rowLineGap = 3;
constexpr int outputPadX = 8;
constexpr int outputPadY = 6;

QString cleanSqlDisplay(QString sql) {
    sql.replace(QStringLiteral("\r\n"), QStringLiteral("\n"))
       .replace(QLatin1Char('\r'), QLatin1Char('\n'));
    while (true) {
        const int nl = sql.indexOf(QLatin1Char('\n'));
        if (nl < 0)
            break;
        bool blankLine = true;
        for (int i = 0; i < nl; ++i) {
            if (!sql.at(i).isSpace()) {
                blankLine = false;
                break;
            }
        }
        if (!blankLine)
            break;
        sql.remove(0, nl + 1);
    }
    while (!sql.isEmpty() && sql.back().isSpace())
        sql.chop(1);
    return sql;
}

QString compactSqlPreviewText(const QString &rawSql) {
    const QString cleaned = cleanSqlDisplay(rawSql);
    if (cleaned.isEmpty())
        return {};
    const QStringList lines = cleaned.split(QLatin1Char('\n'));
    QStringList meaningful;
    bool inBlockComment = false;
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty())
            continue;
        if (inBlockComment) {
            if (trimmed.contains(QStringLiteral("*/")))
                inBlockComment = false;
            continue;
        }
        if (trimmed.startsWith(QStringLiteral("/*"))) {
            if (!trimmed.contains(QStringLiteral("*/")))
                inBlockComment = true;
            continue;
        }
        if (trimmed.startsWith(QStringLiteral("--")))
            continue;
        meaningful.append(trimmed);
        if (meaningful.size() >= 2)
            break;
    }
    const QString joined = meaningful.isEmpty() ? cleaned.simplified() : meaningful.join(QLatin1Char(' ')).simplified();
    return joined.left(480);
}

QString statusLabelFor(QueryMessages::Status status) {
    switch (status) {
    case QueryMessages::Status::Success:
        return quesail::trText(QStringLiteral("成功"));
    case QueryMessages::Status::Failed:
        return quesail::trText(QStringLiteral("失败"));
    case QueryMessages::Status::Cancelled:
        return quesail::trText(QStringLiteral("已取消"));
    case QueryMessages::Status::Info:
    default:
        return quesail::trText(QStringLiteral("信息"));
    }
}

bool isWordChar(QChar c) {
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('$') ||
           c.category() == QChar::Mark_NonSpacing || c.category() == QChar::Mark_SpacingCombining;
}

bool isWholeWordAt(const QString &text, int pos, int len) {
    return (pos == 0 || !isWordChar(text.at(pos - 1))) &&
           (pos + len == text.size() || !isWordChar(text.at(pos + len)));
}

void drawTextWithHighlights(QPainter *painter, const QRect &rect, const QFont &font,
                            const QColor &textColor, const QString &text, int flags,
                            const QVector<QPair<int, int>> &allRanges,
                            const QVector<int> &activeIndices,
                            const QColor &matchBg, const QColor &activeBg) {
    painter->save();
    painter->setFont(font);
    const QFontMetrics fm(font);
    const QString elided = (flags & Qt::TextWordWrap) ? text : fm.elidedText(text, Qt::ElideRight, rect.width());
    if (!allRanges.isEmpty() && !(flags & Qt::TextWordWrap)) {
        for (int i = 0; i < allRanges.size(); ++i) {
            const int s = qBound(0, allRanges[i].first, int(elided.size()));
            const int e = qBound(s, allRanges[i].first + allRanges[i].second, int(elided.size()));
            if (e <= s)
                continue;
            const int x1 = fm.horizontalAdvance(elided.left(s));
            const int w = fm.horizontalAdvance(elided.mid(s, e - s));
            QRect hr(rect.left() + x1, rect.top() + 1, qMax(2, w), qMax(10, fm.height() - 2));
            hr = hr.intersected(rect);
            if (!hr.isEmpty()) {
                painter->fillRect(hr, activeIndices.contains(i) ? activeBg : matchBg);
            }
        }
    } else if (!allRanges.isEmpty() && (flags & Qt::TextWordWrap)) {
        QTextLayout layout(elided, font);
        QTextOption opt;
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layout.setTextOption(opt);
        layout.beginLayout();
        qreal y = 0;
        while (true) {
            QTextLine line = layout.createLine();
            if (!line.isValid())
                break;
            line.setLineWidth(qMax(20, rect.width()));
            line.setPosition(QPointF(0, y));
            const int ls = line.textStart();
            const int le = ls + line.textLength();
            for (int i = 0; i < allRanges.size(); ++i) {
                const int ms = allRanges[i].first;
                const int me = ms + allRanges[i].second;
                const int s = qMax(ls, ms);
                const int e = qMin(le, me);
                if (e <= s)
                    continue;
                const qreal x1 = line.cursorToX(s);
                const qreal x2 = line.cursorToX(e);
                QRectF hr(rect.left() + x1, rect.top() + y, qMax<qreal>(2.0, x2 - x1), line.height());
                hr = hr.intersected(QRectF(rect));
                if (!hr.isEmpty())
                    painter->fillRect(hr, activeIndices.contains(i) ? activeBg : matchBg);
            }
            y += line.height();
            if (y > rect.height())
                break;
        }
        layout.endLayout();
    }
    painter->setPen(textColor);
    painter->drawText(rect, flags, elided);
    painter->restore();
}

} // namespace

bool QueryMessages::Entry::hasLink() const {
    return source.document && begin >= 0 && end > begin && end <= source.length;
}

QString QueryMessages::Entry::displayMeta() const {
    QStringList parts;
    if (elapsedMs >= 0)
        parts << QStringLiteral("%1 ms").arg(elapsedMs);
    if (rowOrAffectedCount >= 0)
        parts << quesail::trText(QString("影响/返回 %1")).arg(rowOrAffectedCount);
    if (!serverMessages.isEmpty())
        parts << quesail::trText(QStringLiteral("输出 %1 条")).arg(serverMessages.size());
    if (lineNumber > 0)
        parts << quesail::trText(QString("第 %1 行")).arg(lineNumber);
    if (!stageSummary.isEmpty())
        parts << stageSummary;
    if (!traceId.isEmpty())
        parts << QStringLiteral("trace=%1").arg(traceId.left(12));
    if (!timestamp.isEmpty())
        parts << timestamp;
    return parts.join(QStringLiteral(" · "));
}

QString QueryMessages::Entry::outputText() const {
    if (serverMessages.isEmpty() && !serverMessagesTruncated)
        return {};
    QString text = serverMessages.join(QLatin1Char('\n'));
    if (serverMessagesTruncated) {
        if (!text.isEmpty())
            text += QLatin1Char('\n');
        text += quesail::trText(QStringLiteral("…（服务端输出已达到上限，其余内容已省略）"));
    }
    return text;
}

QString QueryMessages::Entry::displayOutputText() const {
    if (serverMessages.isEmpty() && !serverMessagesTruncated)
        return {};
    if (int(serverMessages.size()) <= maxDisplayedOutputLines)
        return outputText();
    QStringList head;
    head.reserve(maxDisplayedOutputLines + 1);
    for (int i = 0; i < maxDisplayedOutputLines; ++i)
        head.append(serverMessages.at(i));
    const int remaining = int(serverMessages.size()) - maxDisplayedOutputLines;
    head.append(quesail::trText(QStringLiteral("…（还有 %1 行，右键可复制完整输出）")).arg(remaining));
    if (serverMessagesTruncated)
        head.append(quesail::trText(QStringLiteral("…（服务端输出已达到上限，其余内容已省略）")));
    return head.join(QLatin1Char('\n'));
}

QString QueryMessages::Entry::previewSql() const {
    return compactSqlPreviewText(sql);
}

QString QueryMessages::Entry::plainText() const {
    QStringList lines;
    QString header;
    if (!timestamp.isEmpty())
        header += timestamp + QStringLiteral("  ");
    const QString stmtTag = (statementIndex > 0 && totalStatements > 0)
                                ? QStringLiteral("#%1/%2").arg(statementIndex).arg(totalStatements)
                                : QString{};
    if (!stmtTag.isEmpty()) {
        header += QStringLiteral("%1 [%2]").arg(stmtTag, statusLabelFor(status));
        if (!heading.isEmpty() && heading != stmtTag) header += QLatin1Char(' ') + heading;
    } else if (status == Status::Failed || status == Status::Cancelled) {
        header += QStringLiteral("[%1] %2").arg(statusLabelFor(status), heading);
    } else {
        header += heading;
    }
    if (elapsedMs >= 0)
        header += (!stmtTag.isEmpty() ? QStringLiteral(" %1 ms") : QStringLiteral(" · %1 ms")).arg(elapsedMs);
    if (rowOrAffectedCount >= 0)
        header += QStringLiteral(" · ") + quesail::trText(QString("影响/返回 %1")).arg(rowOrAffectedCount);
    if (lineNumber > 0)
        header += QStringLiteral(" · ") + quesail::trText(QString("第 %1 行")).arg(lineNumber);
    lines << header;
    if (!sql.isEmpty())
        lines << cleanSqlDisplay(sql);
    if (const QString out = outputText(); !out.isEmpty())
        lines << out;
    if (!error.isEmpty())
        lines << error;
    return lines.join(QLatin1Char('\n'));
}

class QueryMessages::Model final : public QAbstractListModel {
public:
    explicit Model(QueryMessages &owner) : QAbstractListModel(&owner), owner_(owner) {}

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(owner_.visibleRows_.size());
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= owner_.visibleRows_.size())
            return {};
        const int entryIdx = owner_.visibleRows_[index.row()];
        if (entryIdx < 0 || entryIdx >= owner_.entries_.size())
            return {};
        const Entry &e = owner_.entries_[entryIdx];
        if (role == Qt::DisplayRole)
            return e.plainText();
        if (role == Qt::ToolTipRole) {
            QStringList tip;
            tip << QStringLiteral("[%1] %2").arg(statusLabelFor(e.status), e.heading);
            if (const QString meta = e.displayMeta(); !meta.isEmpty())
                tip << meta;
            if (!e.sql.isEmpty())
                tip << cleanSqlDisplay(e.sql).left(1200);
            if (const QString out = e.outputText(); !out.isEmpty())
                tip << out.left(1200);
            if (!e.error.isEmpty())
                tip << e.error.left(1200);
            if (e.hasLink())
                tip << quesail::trText(QStringLiteral("点击定位到编辑器中的 SQL"));
            return tip.join(QLatin1Char('\n'));
        }
        return {};
    }

    void resetAll() {
        beginResetModel();
        endResetModel();
    }

    void notifyRowChanged(int visibleRow) {
        if (visibleRow < 0 || visibleRow >= owner_.visibleRows_.size())
            return;
        const QModelIndex idx = index(visibleRow);
        emit dataChanged(idx, idx);
    }

private:
    QueryMessages &owner_;
};

class QueryMessages::Delegate final : public QStyledItemDelegate {
public:
    explicit Delegate(QueryMessages &owner) : QStyledItemDelegate(&owner), owner_(owner) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const int entryIdx = (index.row() >= 0 && index.row() < owner_.visibleRows_.size())
                                 ? owner_.visibleRows_[index.row()]
                                 : -1;
        if (entryIdx < 0 || entryIdx >= owner_.entries_.size())
            return {option.rect.width(), 32};
        const Entry &e = owner_.entries_[entryIdx];
        const int contentW = qMax(180, option.rect.width() - rowPadX * 2 - 4);
        const QFont uiFont = option.font;
        const QFontMetrics uiFm(uiFont);
        QFont monoFont = sqlTextFont();
        monoFont.setPixelSize(qMax(11, uiFont.pixelSize() > 0 ? uiFont.pixelSize() - 1 : 12));
        const QFontMetrics monoFm(monoFont);

        int h = rowPadY;
        h += qMax(20, uiFm.height() + 4); // top metadata row
        if (!e.sql.isEmpty()) {
            h += rowLineGap;
            h += qMax(monoFm.lineSpacing(), 16);
        }
        if (const QString out = e.displayOutputText(); !out.isEmpty()) {
            h += rowLineGap;
            const int outInnerW = qMax(120, contentW - outputPadX * 2 - 4);
            const QRect br = monoFm.boundingRect(QRect(0, 0, outInnerW, 4000),
                                                 Qt::TextWordWrap | Qt::AlignLeft, out);
            const int maxOutH = monoFm.lineSpacing() * maxDisplayedOutputLines + 8;
            h += qBound(monoFm.lineSpacing(), br.height() + 2, maxOutH) + outputPadY * 2;
        }
        if (!e.error.isEmpty()) {
            h += rowLineGap;
            const QRect br = uiFm.boundingRect(QRect(0, 0, contentW, 2000),
                                               Qt::TextWordWrap | Qt::AlignLeft, e.error);
            const int maxErrH = uiFm.lineSpacing() * 3 + 2;
            h += qBound(uiFm.lineSpacing(), br.height() + 2, maxErrH);
        }
        h += rowPadY;
        return {option.rect.width(), h};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        const int vRow = index.row();
        if (vRow < 0 || vRow >= owner_.visibleRows_.size())
            return;
        const int entryIdx = owner_.visibleRows_[vRow];
        if (entryIdx < 0 || entryIdx >= owner_.entries_.size())
            return;
        const Entry &e = owner_.entries_[entryIdx];
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        const auto &ed = spec.editor;

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        const QRect full = option.rect;
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);

        QColor bg(ed.background);
        if (selected) {
            bg = QColor(c.bgSelected);
        } else if (hovered) {
            bg = QColor(c.bgHover);
        } else if (e.status == Status::Failed) {
            QColor wash(c.danger);
            wash.setAlpha(spec.isDark ? 22 : 13);
            bg = wash;
        }
        painter->fillRect(full, bg);

        // Bottom divider
        painter->setPen(QColor(c.borderSubtle));
        painter->drawLine(full.left(), full.bottom(), full.right(), full.bottom());

        // Left semantic stripe
        QColor stripe(c.border);
        if (e.status == Status::Success)
            stripe = QColor(c.success);
        else if (e.status == Status::Failed)
            stripe = QColor(c.danger);
        else if (e.status == Status::Cancelled)
            stripe = QColor(c.warning);
        else
            stripe.setAlpha(spec.isDark ? 90 : 120);
        painter->fillRect(QRect(full.left(), full.top(), 3, full.height()), stripe);

        // Collect search match spans per field for this visibleRow
        QVector<QPair<int, int>> hMatches, mMatches, sMatches, eMatches, oMatches;
        QVector<int> hAct, mAct, sAct, eAct, oAct;
        if (!owner_.searchMatches_.isEmpty()) {
            for (int i = 0; i < owner_.searchMatches_.size(); ++i) {
                const auto &mr = owner_.searchMatches_[i];
                if (mr.visibleRow != vRow)
                    continue;
                const bool isAct = (i == owner_.activeMatchIndex_);
                if (mr.field == 0) {
                    if (isAct) hAct.append(int(hMatches.size()));
                    hMatches.append({mr.start, mr.length});
                } else if (mr.field == 1) {
                    if (isAct) mAct.append(int(mMatches.size()));
                    mMatches.append({mr.start, mr.length});
                } else if (mr.field == 2) {
                    if (isAct) sAct.append(int(sMatches.size()));
                    sMatches.append({mr.start, mr.length});
                } else if (mr.field == 3) {
                    if (isAct) eAct.append(int(eMatches.size()));
                    eMatches.append({mr.start, mr.length});
                } else if (mr.field == 4) {
                    if (isAct) oAct.append(int(oMatches.size()));
                    oMatches.append({mr.start, mr.length});
                }
            }
        }
        QColor matchBg(c.accent);
        matchBg.setAlpha(spec.isDark ? 65 : 44);
        QColor activeBg(c.warning);
        activeBg.setAlpha(spec.isDark ? 130 : 100);

        const int left = full.left() + 3 + rowPadX;
        const int right = full.right() - rowPadX;
        int y = full.top() + rowPadY;

        QFont uiFont = option.font;
        QFont smallFont = uiFont;
        if (smallFont.pixelSize() > 0)
            smallFont.setPixelSize(qMax(10, smallFont.pixelSize() - 1));
        QFont boldFont = uiFont;
        boldFont.setWeight(QFont::DemiBold);
        QFont badgeFont = smallFont;
        badgeFont.setWeight(QFont::DemiBold);

        const QFontMetrics badgeFm(badgeFont);
        const QString badgeText = statusLabelFor(e.status);
        const int badgeW = badgeFm.horizontalAdvance(badgeText) + 14;
        const int badgeH = qMax(18, badgeFm.height() + 2);
        const int rowTopH = qMax(20, QFontMetrics(uiFont).height() + 4);
        const QRect badgeRect(left, y + (rowTopH - badgeH) / 2, badgeW, badgeH);

        QColor badgeBg(c.bgSubtle);
        QColor badgeFg(c.textSecondary);
        QColor badgeBorder(c.borderSubtle);
        if (e.status == Status::Success) {
            badgeBg = QColor(c.success);
            badgeBg.setAlpha(spec.isDark ? 42 : 28);
            badgeFg = QColor(c.success);
            badgeBorder = QColor(c.success);
            badgeBorder.setAlpha(spec.isDark ? 95 : 70);
        } else if (e.status == Status::Failed) {
            badgeBg = QColor(c.danger);
            badgeBg.setAlpha(spec.isDark ? 46 : 30);
            badgeFg = QColor(c.danger);
            badgeBorder = QColor(c.danger);
            badgeBorder.setAlpha(spec.isDark ? 105 : 75);
        } else if (e.status == Status::Cancelled) {
            badgeBg = QColor(c.warning);
            badgeBg.setAlpha(spec.isDark ? 42 : 28);
            badgeFg = QColor(c.warning);
            badgeBorder = QColor(c.warning);
            badgeBorder.setAlpha(spec.isDark ? 95 : 70);
        }
        QPainterPath pill;
        pill.addRoundedRect(QRectF(badgeRect).adjusted(0.5, 0.5, -0.5, -0.5), badgeH / 2.0, badgeH / 2.0);
        painter->fillPath(pill, badgeBg);
        painter->setPen(badgeBorder);
        painter->drawPath(pill);
        painter->setFont(badgeFont);
        painter->setPen(badgeFg);
        painter->drawText(badgeRect, Qt::AlignCenter, badgeText);

        int x = badgeRect.right() + 8;
        int availRight = right;

        // Heading (#1/26 or title)
        const QFontMetrics boldFm(boldFont);
        const QString headingText = (e.statementIndex > 0 && e.totalStatements > 0)
            ? QStringLiteral("#%1/%2").arg(e.statementIndex).arg(e.totalStatements)
            : e.heading;
        const int headW = qMin(qMax(40, boldFm.horizontalAdvance(headingText) + 4), qMax(40, availRight - x));
        const QRect headRect(x, y, headW, rowTopH);
        const QColor headColor = (e.status == Status::Failed) ? QColor(c.danger) : QColor(c.textPrimary);
        drawTextWithHighlights(painter, headRect, boldFont, headColor, headingText,
                               Qt::AlignLeft | Qt::AlignVCenter, hMatches, hAct, matchBg, activeBg);
        x += headW + 10;

        // Metadata line (duration · rows · line · timestamp)
        const QString metaText = e.displayMeta();
        if (!metaText.isEmpty() && availRight > x + 20) {
            const QRect metaRect(x, y, availRight - x, rowTopH);
            drawTextWithHighlights(painter, metaRect, smallFont, QColor(c.textMuted), metaText,
                                   Qt::AlignLeft | Qt::AlignVCenter, mMatches, mAct, matchBg, activeBg);
        }
        y += rowTopH;

        // SQL preview line
        if (!e.sql.isEmpty()) {
            y += rowLineGap;
            QFont monoFont = sqlTextFont();
            monoFont.setPixelSize(qMax(11, uiFont.pixelSize() > 0 ? uiFont.pixelSize() - 1 : 12));
            const QFontMetrics monoFm(monoFont);
            const QString preview = e.previewSql();
            const QRect sqlRect(left, y, right - left, qMax(monoFm.lineSpacing(), 16));
            drawTextWithHighlights(painter, sqlRect, monoFont, QColor(c.textSecondary), preview,
                                   Qt::AlignLeft | Qt::AlignVCenter, sMatches, sAct, matchBg, activeBg);
            y += sqlRect.height();
        }

        // Server output block (DBMS_OUTPUT / RAISE NOTICE / PRINT / warnings)
        if (const QString out = e.displayOutputText(); !out.isEmpty()) {
            y += rowLineGap;
            QFont monoFont = sqlTextFont();
            monoFont.setPixelSize(qMax(11, uiFont.pixelSize() > 0 ? uiFont.pixelSize() - 1 : 12));
            const QFontMetrics monoFm(monoFont);
            const int contentW = qMax(180, right - left);
            const int outInnerW = qMax(120, contentW - outputPadX * 2 - 4);
            const QRect br = monoFm.boundingRect(QRect(0, 0, outInnerW, 4000),
                                                 Qt::TextWordWrap | Qt::AlignLeft, out);
            const int maxOutH = monoFm.lineSpacing() * maxDisplayedOutputLines + 8;
            const int boxH = qBound(monoFm.lineSpacing(), br.height() + 2, maxOutH) + outputPadY * 2;
            const QRect boxRect(left, y, right - left, boxH);
            QPainterPath boxPath;
            boxPath.addRoundedRect(QRectF(boxRect).adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
            painter->fillPath(boxPath, QColor(c.bgSubtle));
            painter->setPen(QColor(c.borderSubtle));
            painter->drawPath(boxPath);
            QColor accentBar(c.accent);
            accentBar.setAlpha(spec.isDark ? 190 : 165);
            painter->fillRect(QRect(boxRect.left() + 1, boxRect.top() + 3, 2, qMax(1, boxRect.height() - 6)), accentBar);
            const QRect textRect(boxRect.left() + outputPadX + 3, boxRect.top() + outputPadY,
                                 qMax(10, boxRect.width() - outputPadX * 2 - 3),
                                 qMax(10, boxRect.height() - outputPadY * 2));
            drawTextWithHighlights(painter, textRect, monoFont, QColor(c.textPrimary), out,
                                   Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, oMatches, oAct, matchBg, activeBg);
            y += boxH;
        }

        // Error detail text
        if (!e.error.isEmpty()) {
            y += rowLineGap;
            const QRect errRect(left, y, right - left, qMax(14, full.bottom() - rowPadY - y + 1));
            drawTextWithHighlights(painter, errRect, uiFont, QColor(c.danger), e.error,
                                   Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, eMatches, eAct, matchBg, activeBg);
        }

        painter->restore();
    }

private:
    QueryMessages &owner_;
};

QueryMessages::QueryMessages(SqlEditor &editor, QWidget *parent)
    : QWidget(parent), editor_(editor) {
    setObjectName(QStringLiteral("queryMessages"));
    setAttribute(Qt::WA_StyledBackground, true);
    setAccessibleDescription(quesail::trText(QStringLiteral("点击消息条目或按回车定位到编辑器中的原语句。")));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top filter & action toolbar
    auto *toolbar = new QWidget(this);
    toolbar->setObjectName(QStringLiteral("queryMessagesToolbar"));
    toolbar->setAttribute(Qt::WA_StyledBackground, true);
    auto *bar = new QHBoxLayout(toolbar);
    bar->setContentsMargins(8, 4, 8, 4);
    bar->setSpacing(6);

    auto *group = new QButtonGroup(toolbar);
    group->setExclusive(true);
    auto makeFilterBtn = [&](const QString &objName, const QString &text, FilterMode mode, const QString &tone) {
        auto *btn = new QToolButton(toolbar);
        btn->setObjectName(objName);
        btn->setText(text);
        btn->setCheckable(true);
        btn->setAutoRaise(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setProperty("filterTone", tone);
        btn->setProperty("i18nSkip", true);
        group->addButton(btn, int(mode));
        connect(btn, &QToolButton::clicked, this, [this, mode] { setFilterMode(mode); });
        bar->addWidget(btn);
        return btn;
    };
    filterAllBtn_ = makeFilterBtn(QStringLiteral("queryMessagesFilterAll"),
                                  quesail::trText(QStringLiteral("全部")), FilterMode::All, QStringLiteral("all"));
    filterSuccessBtn_ = makeFilterBtn(QStringLiteral("queryMessagesFilterSuccess"),
                                      quesail::trText(QStringLiteral("成功")), FilterMode::Success, QStringLiteral("success"));
    filterFailedBtn_ = makeFilterBtn(QStringLiteral("queryMessagesFilterFailed"),
                                     quesail::trText(QStringLiteral("失败")), FilterMode::Failed, QStringLiteral("danger"));
    filterAllBtn_->setChecked(true);
    bar->addStretch(1);

    auto makeToolBtn = [&](const QString &objName, const QString &tip) {
        auto *btn = new QToolButton(toolbar);
        btn->setObjectName(objName);
        btn->setToolTip(tip);
        btn->setAccessibleName(tip);
        btn->setAutoRaise(true);
        btn->setProperty("iconOnly", true);
        btn->setIconSize(QSize(16, 16));
        btn->setFixedSize(28, 26);
        btn->setCursor(Qt::PointingHandCursor);
        bar->addWidget(btn);
        return btn;
    };
    findBtn_ = makeToolBtn(QStringLiteral("queryMessagesFindBtn"), quesail::trText(QStringLiteral("搜索消息")));
    copyBtn_ = makeToolBtn(QStringLiteral("queryMessagesCopyBtn"), quesail::trText(QStringLiteral("复制可见消息")));
    clearBtn_ = makeToolBtn(QStringLiteral("queryMessagesClearBtn"), quesail::trText(QStringLiteral("清空消息")));
    connect(findBtn_, &QToolButton::clicked, this, &QueryMessages::showFind);
    connect(copyBtn_, &QToolButton::clicked, this, &QueryMessages::copyVisibleMessages);
    connect(clearBtn_, &QToolButton::clicked, this, &QueryMessages::clear);
    root->addWidget(toolbar);

    // Virtualized message list (no widget per row)
    listView_ = new QListView(this);
    listView_->setObjectName(QStringLiteral("queryMessagesList"));
    listView_->setUniformItemSizes(false);
    listView_->setWordWrap(true);
    listView_->setMouseTracking(true);
    listView_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    listView_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    listView_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    listView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    listView_->setContextMenuPolicy(Qt::CustomContextMenu);
    model_ = new Model(*this);
    delegate_ = new Delegate(*this);
    listView_->setModel(model_);
    listView_->setItemDelegate(delegate_);
    listView_->installEventFilter(this);
    listView_->viewport()->installEventFilter(this);
    connect(listView_, &QListView::clicked, this, [this](const QModelIndex &idx) {
        if ((QApplication::keyboardModifiers() &
             (Qt::ShiftModifier | Qt::ControlModifier | Qt::MetaModifier)) ||
            (listView_->selectionModel() && listView_->selectionModel()->selectedRows().size() > 1))
            return;
        locateVisibleRow(idx.row(), false);
    });
    connect(listView_, &QListView::activated, this, [this](const QModelIndex &idx) {
        locateVisibleRow(idx.row(), true);
    });
    connect(listView_, &QWidget::customContextMenuRequested, this, &QueryMessages::showContextMenu);
    root->addWidget(listView_, 1);

    // VS Code-style floating inline find bar inside listView_
    findBar_ = new quesail::ui::InlineFindBar(false, listView_);
    findBar_->setObjectName(QStringLiteral("queryMessagesFindBar"));
    findBar_->setSelectionScopeSupported(false);
    connect(findBar_, &quesail::ui::InlineFindBar::searchChanged, this, [this] {
        refreshSearchMatches(true);
    });
    connect(findBar_, &quesail::ui::InlineFindBar::nextRequested, this, [this] {
        findNext(false);
    });
    connect(findBar_, &quesail::ui::InlineFindBar::previousRequested, this, [this] {
        findNext(true);
    });
    connect(findBar_, &quesail::ui::InlineFindBar::closed, this, [this] {
        searchMatches_.clear();
        activeMatchIndex_ = -1;
        searchCapped_ = false;
        listView_->viewport()->update();
        listView_->setFocus();
    });

    quesail::ui::bindThemeRefresh(this, [this] {
        refreshIcons();
        if (listView_ && listView_->viewport())
            listView_->viewport()->update();
    });
    refreshIcons();
    updateFilterButtons();
}

QueryMessages::~QueryMessages() = default;

void QueryMessages::refreshIcons() {
    using Icon = quesail::ui::QuickActionIcon;
    findBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Search, false));
    copyBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Copy, false));
    clearBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Erase, false));
}

void QueryMessages::clear() {
    entries_.clear();
    visibleRows_.clear();
    searchMatches_.clear();
    activeMatchIndex_ = -1;
    searchCapped_ = false;
    model_->resetAll();
    updateFilterButtons();
    if (findBar_ && findBar_->isVisible())
        findBar_->setMatchSummary(0, 0);
    if (listView_ && listView_->viewport())
        listView_->viewport()->update();
}

void QueryMessages::appendEntry(Entry entry) {
    if (entry.timestamp.isEmpty())
        entry.timestamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    if (entry.hasLink() && entry.lineNumber <= 0 &&
        entry.source.document == editor_.document() &&
        entry.source.revision == editor_.document()->revision()) {
        const auto block = editor_.document()->findBlock(entry.source.start + entry.begin);
        if (block.isValid())
            entry.lineNumber = block.blockNumber() + 1;
    }
    if (entries_.size() >= maxMessageEntries)
        entries_.removeFirst();
    entries_.append(std::move(entry));
    rebuildFilter();
    scrollToBottomIfFollowing();
}

void QueryMessages::appendPlainText(const QString &text) {
    if (text.trimmed().isEmpty())
        return;
    Entry e;
    e.heading = text;
    if (text.contains(QStringLiteral("已取消")) || text.contains(QStringLiteral("已停止")))
        e.status = Status::Cancelled;
    else if (text.contains(QStringLiteral("失败")))
        e.status = Status::Failed;
    else if (text.contains(QStringLiteral("完成")) || text.contains(QStringLiteral("成功")))
        e.status = Status::Success;
    else
        e.status = Status::Info;
    appendEntry(std::move(e));
}

void QueryMessages::appendSql(const QString &heading, const QString &displaySql,
                              const QueryMessageSource &source, int begin, int end) {
    Entry e;
    e.status = Status::Info;
    e.heading = heading;
    e.sql = cleanSqlDisplay(displaySql);
    e.source = source;
    e.begin = begin;
    e.end = end;
    appendEntry(std::move(e));
}

void QueryMessages::appendOutcome(const QString &summary, bool failed, bool summaryOnly,
                                  const QStringList &serverMessages, bool serverMessagesTruncated) {
    Entry e;
    e.isSummary = summaryOnly;
    e.serverMessages = serverMessages;
    e.serverMessagesTruncated = serverMessagesTruncated;
    if (failed) {
        e.status = Status::Failed;
        e.heading = quesail::trText(QStringLiteral("执行失败"));
        e.error = summary;
    } else if (summary.contains(QStringLiteral("已取消")) || summary.contains(QStringLiteral("已停止"))) {
        e.status = Status::Cancelled;
        e.heading = summary;
    } else {
        e.status = Status::Success;
        e.heading = summary;
    }
    appendEntry(std::move(e));
}

void QueryMessages::applyEntryLink(Entry &entry, const QueryMessageSource &source, int begin, int end) const {
    entry.source = source;
    entry.begin = begin;
    entry.end = end;
    entry.lineNumber = 0;
    if (source.document == editor_.document() &&
        source.revision == editor_.document()->revision() &&
        entry.hasLink()) {
        const auto block = editor_.document()->findBlock(source.start + begin);
        if (block.isValid())
            entry.lineNumber = block.blockNumber() + 1;
    }
}

void QueryMessages::beginStatementBatch(const QueryMessageSource &source) {
    ++currentBatchId_;
    currentBatchSource_ = source;
}

void QueryMessages::recordStatementProgress(const quesail::StatementExecutionProgress &progress) {
    if (!progress.completed)
        return;
    const Status st = progress.cancelled ? Status::Cancelled
                    : progress.succeeded ? Status::Success
                                         : Status::Failed;
    auto applyProgressLink = [&](Entry &e) {
        e.batchId = currentBatchId_;
        if (currentBatchSource_.document && progress.begin >= 0 &&
            progress.end > progress.begin && progress.end <= currentBatchSource_.length) {
            applyEntryLink(e, currentBatchSource_, progress.begin, progress.end);
        }
    };
    for (int i = int(entries_.size()) - 1; i >= 0; --i) {
        const Entry &cur = entries_[i];
        if (cur.isSummary || cur.traceAttached || (currentBatchId_ > 0 && cur.batchId != currentBatchId_))
            break;
        if (cur.statementIndex == progress.statementIndex &&
            cur.totalStatements == progress.totalStatements) {
            Entry &e = entries_[i];
            e.status = st;
            e.elapsedMs = progress.elapsedMs;
            e.rowOrAffectedCount = progress.rowOrAffectedCount;
            if (e.sql.isEmpty())
                e.sql = progress.sqlPreview;
            if (!progress.error.isEmpty())
                e.error = progress.error;
            if (!progress.serverMessages.isEmpty() || progress.serverMessagesTruncated) {
                e.serverMessages = progress.serverMessages;
                e.serverMessagesTruncated = progress.serverMessagesTruncated;
            }
            applyProgressLink(e);
            rebuildFilter();
            return;
        }
    }
    Entry e;
    e.status = st;
    e.statementIndex = progress.statementIndex;
    e.totalStatements = progress.totalStatements;
    e.heading = QStringLiteral("#%1/%2").arg(progress.statementIndex).arg(progress.totalStatements);
    e.elapsedMs = progress.elapsedMs;
    e.rowOrAffectedCount = progress.rowOrAffectedCount;
    e.sql = progress.sqlPreview;
    e.error = progress.error;
    e.serverMessages = progress.serverMessages;
    e.serverMessagesTruncated = progress.serverMessagesTruncated;
    applyProgressLink(e);
    appendEntry(std::move(e));
}

bool QueryMessages::attachStatementTraces(const QVector<quesail::QueryStatementTrace> &traces,
                                          const QueryMessageSource &source,
                                          const QVector<quesail::QueryResult> &results,
                                          const quesail::QueryResult &finalResult,
                                          int failedStatement) {
    if (traces.isEmpty())
        return false;
    int failedResultCount = 0;
    for (const auto &r : results) {
        if (!r.error.isEmpty() && !r.cancelled)
            ++failedResultCount;
    }
    bool anyFailedAttached = false;
    bool anyCancelledAttached = false;
    const QString now = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    const int total = int(traces.size());
    int initialSize = int(entries_.size());
    int batchStart = initialSize;
    while (batchStart > 0) {
        const Entry &cand = entries_[batchStart - 1];
        if (cand.isSummary || cand.traceAttached ||
            (currentBatchId_ > 0 && cand.batchId != currentBatchId_))
            break;
        --batchStart;
    }
    bool hasExplicitStatementIndex = false;
    for (const auto &r : results) {
        if (r.statementIndex >= 0) {
            hasExplicitStatementIndex = true;
            break;
        }
    }
    for (const auto &trace : traces) {
        const int oneBased = trace.index + 1;
        const quesail::QueryResult *res = nullptr;
        QStringList mergedServerMessages;
        bool mergedTruncated = false;
        if (hasExplicitStatementIndex) {
            for (const auto &r : results) {
                if (r.statementIndex != trace.index)
                    continue;
                if (!res)
                    res = &r;
                if (!r.serverMessages.isEmpty())
                    mergedServerMessages.append(r.serverMessages);
                mergedTruncated |= r.serverMessagesTruncated;
            }
        } else if (trace.index >= 0 && trace.index < results.size()) {
            res = &results.at(trace.index);
            mergedServerMessages = res->serverMessages;
            mergedTruncated = res->serverMessagesTruncated;
        } else if (total == 1 && results.isEmpty()) {
            mergedServerMessages = finalResult.serverMessages;
            mergedTruncated = finalResult.serverMessagesTruncated;
        }
        const bool matchesFinalFailure = (failedStatement == trace.index) || (total == 1 && failedStatement < 0);
        if (matchesFinalFailure && !finalResult.serverMessages.isEmpty() && mergedServerMessages.isEmpty()) {
            mergedServerMessages = finalResult.serverMessages;
            mergedTruncated = finalResult.serverMessagesTruncated;
        }
        bool updated = false;
        for (int i = batchStart; i < initialSize; ++i) {
            Entry &e = entries_[i];
            if (e.traceAttached || e.statementIndex != oneBased)
                continue;
            if (e.totalStatements > 0 && e.totalStatements < total)
                continue;
            if (e.timestamp.isEmpty())
                e.timestamp = now;
            e.traceAttached = true;
            e.sql = cleanSqlDisplay(trace.sql);
            applyEntryLink(e, source, trace.begin, trace.end);
            if (!mergedServerMessages.isEmpty() || mergedTruncated) {
                e.serverMessages = mergedServerMessages;
                e.serverMessagesTruncated = mergedTruncated;
            }
            if (res) {
                if (!res->error.isEmpty()) {
                    e.status = res->cancelled ? Status::Cancelled : Status::Failed;
                    e.error = (!res->cancelled && matchesFinalFailure && failedResultCount <= 1 &&
                               !finalResult.error.isEmpty() && finalResult.error.contains(res->error))
                                  ? finalResult.error
                                  : res->error;
                } else if (res->cancelled) {
                    e.status = Status::Cancelled;
                }
                if (res->elapsedMs >= 0)
                    e.elapsedMs = res->elapsedMs;
                if (res->stageTimings.hasAnyStage())
                    e.stageSummary = res->stageTimings.formatCompactSummary();
                if (!res->traceId.isEmpty())
                    e.traceId = res->traceId;
            } else if (matchesFinalFailure) {
                if (finalResult.cancelled) {
                    e.status = Status::Cancelled;
                } else if (!finalResult.error.isEmpty()) {
                    e.status = Status::Failed;
                    e.error = finalResult.error;
                }
            }
            anyFailedAttached |= (e.status == Status::Failed);
            anyCancelledAttached |= (e.status == Status::Cancelled);
            updated = true;
            break;
        }
        if (!updated) {
            Entry e;
            e.timestamp = now;
            e.batchId = currentBatchId_;
            e.traceAttached = true;
            e.statementIndex = total > 1 ? oneBased : 0;
            e.totalStatements = total > 1 ? total : 0;
            e.sql = cleanSqlDisplay(trace.sql);
            if (!mergedServerMessages.isEmpty() || mergedTruncated) {
                e.serverMessages = mergedServerMessages;
                e.serverMessagesTruncated = mergedTruncated;
            }
            applyEntryLink(e, source, trace.begin, trace.end);
            const bool isFailed = (res && !res->error.isEmpty() && !res->cancelled) ||
                                  (matchesFinalFailure && !finalResult.error.isEmpty() && !finalResult.cancelled);
            const bool isCancelled = (res && res->cancelled) || (!res && finalResult.cancelled) ||
                                     (total == 1 && finalResult.cancelled);
            e.status = isCancelled ? Status::Cancelled : isFailed ? Status::Failed : Status::Success;
            e.heading = total > 1
                            ? QStringLiteral("#%1/%2").arg(oneBased).arg(total)
                            : isCancelled ? quesail::trText(QStringLiteral("查询已停止"))
                            : isFailed    ? quesail::trText(QStringLiteral("执行失败"))
                                          : quesail::trText(QString("执行 SQL · 第 %1 条")).arg(oneBased);
            if (res) {
                e.elapsedMs = res->elapsedMs;
                e.rowOrAffectedCount = res->rows.isEmpty() ? res->affectedRows : res->rows.size();
                if (res->stageTimings.hasAnyStage())
                    e.stageSummary = res->stageTimings.formatCompactSummary();
                if (!res->traceId.isEmpty())
                    e.traceId = res->traceId;
            } else if (total == 1) {
                e.elapsedMs = finalResult.elapsedMs;
                e.rowOrAffectedCount = finalResult.rows.isEmpty() ? finalResult.affectedRows : finalResult.rows.size();
                if (finalResult.stageTimings.hasAnyStage())
                    e.stageSummary = finalResult.stageTimings.formatCompactSummary();
                if (!finalResult.traceId.isEmpty())
                    e.traceId = finalResult.traceId;
            }
            if (isFailed) {
                const QString resErr = res ? res->error : QString{};
                e.error = (matchesFinalFailure && failedResultCount <= 1 && !finalResult.error.isEmpty() &&
                           (resErr.isEmpty() || finalResult.error.contains(resErr)))
                              ? finalResult.error
                              : resErr;
            }
            anyFailedAttached |= (e.status == Status::Failed);
            anyCancelledAttached |= (e.status == Status::Cancelled);
            entries_.append(std::move(e));
            while (entries_.size() > maxMessageEntries) {
                entries_.removeFirst();
                batchStart = qMax(0, batchStart - 1);
                initialSize = qMax(0, initialSize - 1);
            }
        }
    }
    rebuildFilter();
    scrollToBottomIfFollowing();
    if (finalResult.cancelled)
        return anyCancelledAttached;
    if (!finalResult.error.isEmpty())
        return anyFailedAttached;
    return true;
}

void QueryMessages::setFilterMode(FilterMode mode) {
    if (filterMode_ == mode)
        return;
    filterMode_ = mode;
    if (mode == FilterMode::All)
        filterAllBtn_->setChecked(true);
    else if (mode == FilterMode::Success)
        filterSuccessBtn_->setChecked(true);
    else
        filterFailedBtn_->setChecked(true);
    rebuildFilter();
}

void QueryMessages::rebuildFilter() {
    visibleRows_.clear();
    for (int i = 0; i < entries_.size(); ++i) {
        const auto &e = entries_[i];
        const Status st = e.status;
        const bool keep = (filterMode_ == FilterMode::All) ||
                          (filterMode_ == FilterMode::Success && !e.isSummary && st == Status::Success) ||
                          (filterMode_ == FilterMode::Failed && !e.isSummary && st == Status::Failed);
        if (keep)
            visibleRows_.append(i);
    }
    model_->resetAll();
    updateFilterButtons();
    if (findBar_ && findBar_->isVisible())
        refreshSearchMatches(false);
    if (listView_ && listView_->viewport())
        listView_->viewport()->update();
}

void QueryMessages::updateFilterButtons() {
    int okCount = 0;
    int failCount = 0;
    for (const auto &e : entries_) {
        if (e.isSummary)
            continue;
        if (e.status == Status::Success)
            ++okCount;
        else if (e.status == Status::Failed)
            ++failCount;
    }
    const int total = int(entries_.size());
    filterAllBtn_->setText(total > 0
                               ? QStringLiteral("%1 (%2)").arg(quesail::trText(QStringLiteral("全部"))).arg(total)
                               : quesail::trText(QStringLiteral("全部")));
    filterSuccessBtn_->setText(okCount > 0
                                   ? QStringLiteral("%1 (%2)").arg(quesail::trText(QStringLiteral("成功"))).arg(okCount)
                                   : quesail::trText(QStringLiteral("成功")));
    filterFailedBtn_->setText(failCount > 0
                                  ? QStringLiteral("%1 (%2)").arg(quesail::trText(QStringLiteral("失败"))).arg(failCount)
                                  : quesail::trText(QStringLiteral("失败")));
}

void QueryMessages::scrollToBottomIfFollowing() {
    if (!listView_)
        return;
    auto *sb = listView_->verticalScrollBar();
    if (sb && sb->value() >= sb->maximum() - 8)
        listView_->scrollToBottom();
}

void QueryMessages::repositionFindBar() {
    if (!findBar_ || !findBar_->isVisible() || !listView_)
        return;
    const int sbW = (listView_->verticalScrollBar() && listView_->verticalScrollBar()->isVisible())
                        ? listView_->verticalScrollBar()->width()
                        : 0;
    findBar_->repositionIn(listView_, sbW + 10, 8);
}

void QueryMessages::showFind() {
    findBar_->open(false);
    repositionFindBar();
    refreshSearchMatches(false);
}

void QueryMessages::refreshSearchMatches(bool jumpToNearest) {
    searchMatches_.clear();
    activeMatchIndex_ = -1;
    searchCapped_ = false;
    if (!findBar_ || !findBar_->isVisible())
        return;
    const QString needle = findBar_->query();
    if (needle.isEmpty()) {
        findBar_->setMatchSummary(0, 0);
        listView_->viewport()->update();
        return;
    }
    const bool csFlag = findBar_->caseSensitive();
    const bool wholeWord = findBar_->wholeWord();
    const bool useRegex = findBar_->useRegex();
    QRegularExpression rx;
    if (useRegex) {
        QString expr = needle;
        if (wholeWord)
            expr = QStringLiteral("\\b(?:%1)\\b").arg(needle);
        QRegularExpression::PatternOptions opts = QRegularExpression::MultilineOption;
        if (!csFlag)
            opts |= QRegularExpression::CaseInsensitiveOption;
        rx = QRegularExpression(expr, opts);
        if (!rx.isValid()) {
            findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("正则语法无效")), true);
            listView_->viewport()->update();
            return;
        }
    }
    const Qt::CaseSensitivity cs = csFlag ? Qt::CaseSensitive : Qt::CaseInsensitive;
    auto scanField = [&](int vRow, int field, const QString &text) {
        if (text.isEmpty() || searchCapped_)
            return;
        if (useRegex) {
            auto it = rx.globalMatch(text);
            while (it.hasNext()) {
                const auto m = it.next();
                if (m.capturedLength() == 0)
                    continue;
                if (searchMatches_.size() >= maxSearchMatches) {
                    searchCapped_ = true;
                    return;
                }
                searchMatches_.append({vRow, field, int(m.capturedStart()), int(m.capturedLength())});
            }
            return;
        }
        int pos = 0;
        while (pos <= text.size() - needle.size()) {
            const int at = text.indexOf(needle, pos, cs);
            if (at < 0)
                break;
            if (!wholeWord || isWholeWordAt(text, at, int(needle.size()))) {
                if (searchMatches_.size() >= maxSearchMatches) {
                    searchCapped_ = true;
                    return;
                }
                searchMatches_.append({vRow, field, at, int(needle.size())});
            }
            pos = at + qMax(1, int(needle.size()));
        }
    };

    for (int vRow = 0; vRow < visibleRows_.size() && !searchCapped_; ++vRow) {
        const Entry &e = entries_[visibleRows_[vRow]];
        const QString headText = (e.statementIndex > 0 && e.totalStatements > 0)
                                     ? QStringLiteral("#%1/%2").arg(e.statementIndex).arg(e.totalStatements)
                                     : e.heading;
        scanField(vRow, 0, headText);
        scanField(vRow, 1, e.displayMeta());
        scanField(vRow, 2, e.previewSql());
        scanField(vRow, 3, e.error);
        scanField(vRow, 4, e.outputText());
    }

    if (searchMatches_.isEmpty()) {
        findBar_->setMatchSummary(0, 0);
        listView_->viewport()->update();
        return;
    }
    const int curRow = qMax(0, listView_->currentIndex().row());
    int best = 0;
    for (int i = 0; i < searchMatches_.size(); ++i) {
        if (searchMatches_[i].visibleRow >= curRow) {
            best = i;
            break;
        }
    }
    activeMatchIndex_ = best;
    if (jumpToNearest) {
        const QModelIndex idx = model_->index(searchMatches_[best].visibleRow);
        listView_->setCurrentIndex(idx);
        listView_->scrollTo(idx, QAbstractItemView::PositionAtCenter);
    }
    findBar_->setMatchSummary(activeMatchIndex_ + 1, int(searchMatches_.size()), searchCapped_);
    listView_->viewport()->update();
}

bool QueryMessages::findNext(bool backward) {
    if (!findBar_ || !findBar_->isVisible()) {
        showFind();
        return false;
    }
    if (searchMatches_.isEmpty())
        refreshSearchMatches(false);
    if (searchMatches_.isEmpty())
        return false;
    if (backward)
        activeMatchIndex_ = (activeMatchIndex_ <= 0) ? int(searchMatches_.size()) - 1 : activeMatchIndex_ - 1;
    else
        activeMatchIndex_ = (activeMatchIndex_ + 1) % int(searchMatches_.size());
    const QModelIndex idx = model_->index(searchMatches_[activeMatchIndex_].visibleRow);
    listView_->setCurrentIndex(idx);
    listView_->scrollTo(idx, QAbstractItemView::PositionAtCenter);
    findBar_->setMatchSummary(activeMatchIndex_ + 1, int(searchMatches_.size()), searchCapped_);
    listView_->viewport()->update();
    return true;
}

bool QueryMessages::locateVisibleRow(int visibleRow, bool focusEditor) {
    if (visibleRow < 0 || visibleRow >= visibleRows_.size())
        return false;
    const Entry &e = entries_[visibleRows_[visibleRow]];
    if (!e.hasLink())
        return false;
    auto *document = editor_.document();
    const int start = e.source.start + e.begin;
    const int end = e.source.start + e.end;
    if (e.source.document != document || e.source.revision != document->revision() ||
        start < 0 || end <= start || start >= document->characterCount() ||
        end > document->characterCount()) {
        if (statusChanged)
            statusChanged(quesail::trText(QStringLiteral("SQL 编辑器内容已变化，请重新执行或在编辑器中查找该语句。")));
        return true;
    }
    if (focusEditor)
        editor_.setFocus();
    editor_.centerRangeInViewport(start, qMin(end, document->characterCount() - 1), true);
    return true;
}

void QueryMessages::copySelectedMessages() const {
    if (!listView_)
        return;
    QVector<int> rows;
    if (auto *sel = listView_->selectionModel()) {
        for (const QModelIndex &idx : sel->selectedRows()) {
            if (idx.isValid() && idx.row() >= 0 && idx.row() < visibleRows_.size())
                rows.append(idx.row());
        }
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    if (rows.isEmpty()) {
        const QModelIndex cur = listView_->currentIndex();
        if (cur.isValid() && cur.row() >= 0 && cur.row() < visibleRows_.size())
            rows.append(cur.row());
    }
    QStringList out;
    out.reserve(rows.size());
    for (int vRow : rows)
        out << entries_[visibleRows_[vRow]].plainText();
    if (!out.isEmpty()) {
        if (auto *cb = QGuiApplication::clipboard())
            cb->setText(out.join(QStringLiteral("\n\n")));
    }
}

void QueryMessages::copyVisibleMessages() {
    QStringList out;
    for (int idx : visibleRows_)
        out << entries_[idx].plainText();
    if (auto *cb = QGuiApplication::clipboard())
        cb->setText(out.join(QStringLiteral("\n\n")));
}

void QueryMessages::showContextMenu(const QPoint &pos) {
    const QModelIndex idx = listView_->indexAt(pos);
    const int vRow = idx.row();
    const Entry *e = (vRow >= 0 && vRow < visibleRows_.size()) ? &entries_[visibleRows_[vRow]] : nullptr;
    QMenu menu(this);
    quesail::ui::setTextMenuIcons(menu);
    if (e && e->hasLink()) {
        auto *locateAct = menu.addAction(quesail::trText(QStringLiteral("定位到 SQL")));
        quesail::ui::setActionIcon(locateAct, quesail::ui::QuickActionIcon::Locate);
        connect(locateAct, &QAction::triggered, this, [this, vRow] { locateVisibleRow(vRow); });
    }
    if (fixWithAi && hasAiError && hasAiError()) {
        auto *aiAct = menu.addAction(quesail::trText(QStringLiteral("用 AI 修正最近一次错误")));
        aiAct->setObjectName(QStringLiteral("fixLatestQueryWithAi"));
        quesail::ui::setActionIcon(aiAct, quesail::ui::QuickActionIcon::Message);
        connect(aiAct, &QAction::triggered, this, [this] { fixWithAi(); });
    }
    if (e && !e->sql.isEmpty()) {
        auto *copySqlAct = menu.addAction(quesail::trText(QStringLiteral("复制 SQL")));
        quesail::ui::setActionIcon(copySqlAct, quesail::ui::QuickActionIcon::Copy);
        const QString sql = e->sql;
        connect(copySqlAct, &QAction::triggered, this, [sql] {
            if (auto *cb = QGuiApplication::clipboard())
                cb->setText(sql);
        });
    }
    if (e && !e->serverMessages.isEmpty()) {
        auto *copyOutAct = menu.addAction(quesail::trText(QStringLiteral("复制服务端输出")));
        quesail::ui::setActionIcon(copyOutAct, quesail::ui::QuickActionIcon::Copy);
        const QString out = e->outputText();
        connect(copyOutAct, &QAction::triggered, this, [out] {
            if (auto *cb = QGuiApplication::clipboard())
                cb->setText(out);
        });
    }
    if (e && !e->error.isEmpty()) {
        auto *copyErrAct = menu.addAction(quesail::trText(QStringLiteral("复制错误信息")));
        quesail::ui::setActionIcon(copyErrAct, quesail::ui::QuickActionIcon::Copy);
        const QString err = e->error;
        connect(copyErrAct, &QAction::triggered, this, [err] {
            if (auto *cb = QGuiApplication::clipboard())
                cb->setText(err);
        });
    }
    const int selectedCount = (listView_->selectionModel())
                                  ? int(listView_->selectionModel()->selectedRows().size())
                                  : 0;
    if (selectedCount > 1) {
        auto *copySelAct = menu.addAction(quesail::trText(QStringLiteral("复制选中消息")));
        quesail::ui::setActionIcon(copySelAct, quesail::ui::QuickActionIcon::Copy);
        connect(copySelAct, &QAction::triggered, this, [this] { copySelectedMessages(); });
    } else if (e) {
        auto *copyRowAct = menu.addAction(quesail::trText(QStringLiteral("复制此条消息")));
        quesail::ui::setActionIcon(copyRowAct, quesail::ui::QuickActionIcon::Copy);
        const QString rowText = e->plainText();
        connect(copyRowAct, &QAction::triggered, this, [rowText] {
            if (auto *cb = QGuiApplication::clipboard())
                cb->setText(rowText);
        });
    }
    if (!menu.isEmpty())
        menu.addSeparator();
    auto *findAct = menu.addAction(quesail::trText(QStringLiteral("搜索消息")));
    quesail::ui::setActionIcon(findAct, quesail::ui::QuickActionIcon::Search);
    connect(findAct, &QAction::triggered, this, &QueryMessages::showFind);
    auto *copyAllAct = menu.addAction(quesail::trText(QStringLiteral("复制全部可见消息")));
    quesail::ui::setActionIcon(copyAllAct, quesail::ui::QuickActionIcon::Copy);
    connect(copyAllAct, &QAction::triggered, this, &QueryMessages::copyVisibleMessages);
    auto *clearAct = menu.addAction(quesail::trText(QStringLiteral("清空消息")));
    quesail::ui::setActionIcon(clearAct, quesail::ui::QuickActionIcon::Erase);
    connect(clearAct, &QAction::triggered, this, &QueryMessages::clear);
    menu.exec(listView_->viewport()->mapToGlobal(pos));
}

bool QueryMessages::eventFilter(QObject *watched, QEvent *event) {
    if (watched == listView_ && event->type() == QEvent::Resize) {
        repositionFindBar();
    } else if (watched == listView_ && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->matches(QKeySequence::Copy)) {
            if (event->type() == QEvent::ShortcutOverride)
                event->accept();
            else
                copySelectedMessages();
            return true;
        }
        if (event->type() == QEvent::ShortcutOverride)
            return false;
        if (key->matches(QKeySequence::Find)) {
            showFind();
            return true;
        }
        if (key->matches(QKeySequence::FindNext)) {
            findNext(false);
            return true;
        }
        if (key->matches(QKeySequence::FindPrevious)) {
            findNext(true);
            return true;
        }
        if (key->key() == Qt::Key_Escape && findBar_ && findBar_->isVisible()) {
            findBar_->closeBar();
            return true;
        }
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            if (locateVisibleRow(listView_->currentIndex().row()))
                return true;
        }
    } else if (watched == listView_->viewport()) {
        if (event->type() == QEvent::MouseMove) {
            auto *me = static_cast<QMouseEvent *>(event);
            const QModelIndex idx = listView_->indexAt(me->pos());
            const bool linked = idx.isValid() && idx.row() < visibleRows_.size() &&
                                entries_[visibleRows_[idx.row()]].hasLink();
            listView_->viewport()->setCursor(linked ? Qt::PointingHandCursor : Qt::ArrowCursor);
        } else if (event->type() == QEvent::Paint && visibleRows_.isEmpty()) {
            QPainter p(listView_->viewport());
            const auto &c = quesail::activeThemeSpec().colors;
            p.setPen(QColor(c.textMuted));
            const QString msg = entries_.isEmpty()
                ? quesail::trText(QStringLiteral("执行与预查语句、耗时和错误会显示在这里。"))
                : quesail::trText(QStringLiteral("当前筛选条件下无匹配消息。"));
            p.drawText(listView_->viewport()->rect().adjusted(24, 24, -24, -24),
                       Qt::AlignCenter | Qt::TextWordWrap, msg);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

int QueryMessages::visibleMessageCount() const {
    return int(visibleRows_.size());
}

int QueryMessages::totalMessageCount() const {
    return int(entries_.size());
}

int QueryMessages::serverOutputCount() const {
    int count = 0;
    for (const auto &e : entries_)
        count += int(e.serverMessages.size());
    return count;
}

QString QueryMessages::toPlainText() const {
    QStringList out;
    for (int idx : visibleRows_)
        out << entries_[idx].plainText();
    return out.join(QStringLiteral("\n\n"));
}

QueryMessages *focusedQueryMessages() {
    for (QWidget *w = QApplication::focusWidget(); w; w = w->parentWidget()) {
        if (auto *msgs = qobject_cast<QueryMessages *>(w))
            return msgs;
    }
    return nullptr;
}
