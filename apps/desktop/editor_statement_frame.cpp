// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_statement_frame.hpp"

#include "editor.hpp"
#include "theme_style.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/sql/statement_cursor.hpp"
#include "quesail/ui_theme.hpp"

#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QRect>
#include <QRectF>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QVector>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <exception>

namespace {

constexpr qreal kFrameLeftInset = 1.0;
constexpr qreal kFrameRightInset = 4.0;
constexpr qreal kFrameCompactPadLeft = 5.0;
constexpr qreal kFrameCompactPadRight = 5.0;
constexpr qreal kFrameMinWidth = 48.0;
constexpr qreal kFrameRadius = 3.0;
constexpr qreal kFrameBadgeRightPad = 6.0;
constexpr qreal kFrameBadgeMinGap = 14.0;
constexpr qreal kFrameBadgeReserve = kFrameBadgeRightPad + kFrameBadgeMinGap + 4.0; // >0.5px snap margin

QColor blendColor(const QColor &a, const QColor &b, qreal t) {
    const qreal k = qBound(0.0, t, 1.0);
    return QColor::fromRgbF(
        a.redF() * (1.0 - k) + b.redF() * k,
        a.greenF() * (1.0 - k) + b.greenF() * k,
        a.blueF() * (1.0 - k) + b.blueF() * k);
}

QVector<int> buildUtf16Map(const QByteArray &utf8) {
    QVector<int> map;
    map.resize(utf8.size() + 1);
    int utf16 = 0;
    for (int i = 0; i < utf8.size(); ++i) {
        const auto lead = static_cast<unsigned char>(utf8.at(i));
        map[i] = utf16;
        if ((lead & 0xc0) != 0x80)
            utf16 += lead >= 0xf0 ? 2 : 1;
    }
    map[utf8.size()] = utf16;
    return map;
}

int utf16AtByte(const QVector<int> &map, std::size_t bytePos) {
    if (map.isEmpty())
        return 0;
    const int idx = int(std::min<std::size_t>(bytePos, std::size_t(map.size() - 1)));
    return map.at(idx);
}

int countNewlinesInRange(const QString &text, int begin, int end) {
    const int hi = qBound(0, end, int(text.size()));
    const int lo = qBound(0, begin, hi);
    int lines = 0;
    for (int i = lo; i < hi; ++i) {
        if (text.at(i) == QLatin1Char('\n'))
            ++lines;
    }
    return lines;
}

quesail::sql::Dialect resolveEditorScriptDialect(const SqlEditor &editor) {
    const auto kind = editor.databaseKind();
    if (kind == quesail::DatabaseKind::Unknown)
        return quesail::sql::Dialect::PostgreSQL;
    return quesail::scriptDialect(kind, editor.serverVersions());
}

QColor pickValidColor(const QString &primary, const QString &fallback) {
    QColor color(primary);
    if (!color.isValid())
        color = QColor(fallback);
    return color;
}

struct FrameGeometry {
    bool visible = false;
    bool topClipped = false;
    bool bottomClipped = false;
    QRectF rect;
    qreal firstLineRight = 0.0;
    qreal firstLineTop = 0.0;
    qreal firstLineBottom = 0.0;
};

void drawOpenOrClosedFrame(QPainter &painter,
                           const QRectF &rect,
                           qreal radius,
                           bool topOpen,
                           bool bottomOpen,
                           const StatementFramePalette &pal) {
    QPainterPath path;
    const qreal l = rect.left();
    const qreal t = rect.top();
    const qreal r = rect.right();
    const qreal b = rect.bottom();
    const qreal rad = qMin(radius, qMin(rect.width(), rect.height()) * 0.5);

    if (!topOpen && !bottomOpen) {
        path.addRoundedRect(rect, rad, rad);
        painter.fillPath(path, pal.fill);
        QPen pen(pal.border, 1.0);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    } else {
        // Fill the clipped interior cleanly.
        painter.fillRect(rect, pal.fill);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(pal.border, 1.0));

        QPainterPath borderPath;
        if (topOpen && bottomOpen) {
            borderPath.moveTo(l, t);
            borderPath.lineTo(l, b);
            borderPath.moveTo(r, t);
            borderPath.lineTo(r, b);
        } else if (topOpen) {
            borderPath.moveTo(l, t);
            borderPath.lineTo(l, b - rad);
            borderPath.quadTo(l, b, l + rad, b);
            borderPath.lineTo(r - rad, b);
            borderPath.quadTo(r, b, r, b - rad);
            borderPath.lineTo(r, t);
        } else {
            borderPath.moveTo(l, b);
            borderPath.lineTo(l, t + rad);
            borderPath.quadTo(l, t, l + rad, t);
            borderPath.lineTo(r - rad, t);
            borderPath.quadTo(r, t, r, t + rad);
            borderPath.lineTo(r, b);
        }
        painter.drawPath(borderPath);
    }
}

QString riskBadgeLabel(StatementFrameRisk risk) {
    if (risk == StatementFrameRisk::Danger)
        return quesail::trText(QStringLiteral("高危 SQL"));
    if (risk == StatementFrameRisk::Warning)
        return quesail::trText(QStringLiteral("DDL 变更"));
    return {};
}

QFont makeRiskBadgeFont(const QFont &baseFont) {
    QFont badgeFont = quesail::ui::adjustedFont(baseFont, -2.0, 8.0);
    badgeFont.setBold(true);
    return badgeFont;
}

qreal riskBadgeWidth(StatementFrameRisk risk, const QFont &baseFont) {
    if (risk == StatementFrameRisk::Normal)
        return 0.0;
    const QFontMetricsF fm(makeRiskBadgeFont(baseFont));
    return fm.horizontalAdvance(riskBadgeLabel(risk)) + 10.0;
}

void drawRiskBadge(QPainter &painter,
                   const QRectF &frameRect,
                   qreal vpWidth,
                   qreal firstLineRight,
                   qreal firstLineTop,
                   qreal firstLineBottom,
                   StatementFrameRisk risk,
                   const StatementFramePalette &pal,
                   const QFont &baseFont) {
    if (risk == StatementFrameRisk::Normal)
        return;
    const QString label = riskBadgeLabel(risk);
    const QFont badgeFont = makeRiskBadgeFont(baseFont);
    const qreal badgeW = riskBadgeWidth(risk, baseFont);
    const qreal lineH = qMax(14.0, firstLineBottom - firstLineTop);
    const qreal badgeH = qMin(16.0, qMax(12.0, lineH - 2.0));
    const qreal badgeRight = qMin(frameRect.right(), vpWidth - kFrameRightInset) - kFrameBadgeRightPad;
    const qreal badgeLeft = badgeRight - badgeW;
    if (badgeLeft <= firstLineRight + kFrameBadgeMinGap)
        return;
    const qreal badgeTop = firstLineTop + (lineH - badgeH) * 0.5;
    const QRectF badgeRect(badgeLeft, badgeTop, badgeW, badgeH);

    painter.save();
    painter.setPen(QPen(pal.border, 0.8));
    painter.setBrush(pal.badgeBg);
    painter.drawRoundedRect(badgeRect, 3.0, 3.0);
    painter.setFont(badgeFont);
    painter.setPen(pal.badgeFg);
    painter.drawText(badgeRect, Qt::AlignCenter, label);
    painter.restore();
}

} // namespace

StatementFramePalette resolveStatementFramePalette(StatementFrameRisk risk,
                                                   const quesail::ThemeSpec &spec) {
    StatementFramePalette pal;
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    if (risk == StatementFrameRisk::Danger) {
        pal.border = pickValidColor(c.danger, ed.errorUnderline);
        pal.border.setAlpha(spec.isDark ? 195 : 180);
        pal.accentBar = pickValidColor(c.danger, ed.errorUnderline);
        pal.fill = pickValidColor(ed.errorBg, c.bgSubtle);
        pal.fill.setAlpha(spec.isDark ? 30 : 22);
        pal.badgeBg = pickValidColor(ed.errorBg, c.bgSubtle);
        pal.badgeFg = pickValidColor(ed.errorText, c.danger);
        return pal;
    }

    if (risk == StatementFrameRisk::Warning) {
        pal.border = pickValidColor(c.warning, ed.warningUnderline);
        pal.border.setAlpha(spec.isDark ? 185 : 170);
        pal.accentBar = pickValidColor(c.warning, ed.warningUnderline);
        pal.fill = pickValidColor(ed.warningBg, c.bgSubtle);
        pal.fill.setAlpha(spec.isDark ? 26 : 18);
        pal.badgeBg = pickValidColor(ed.warningBg, c.bgSubtle);
        pal.badgeFg = pickValidColor(ed.warningUnderline, c.warning);
        return pal;
    }

    const QColor neutralBorder = pickValidColor(c.border, ed.statementFrameBorder);
    const QColor accentBorder = pickValidColor(ed.statementFrameBorder, c.accentBorder);
    pal.border = blendColor(neutralBorder, accentBorder, 0.35);
    pal.border.setAlpha(spec.isDark ? 155 : 140);
    pal.accentBar = pickValidColor(c.accent, ed.statementFrameBorder);
    pal.accentBar.setAlpha(spec.isDark ? 175 : 150);
    pal.fill = pickValidColor(ed.statementFrameBg, c.accentSoft);
    pal.fill.setAlpha(spec.isDark ? 14 : 9);
    pal.badgeBg = pickValidColor(c.accentSoft, ed.statementFrameBg);
    pal.badgeFg = pickValidColor(c.accentText, c.textPrimary);
    return pal;
}

StatementFrameRisk classifyStatementFrameRisk(quesail::DatabaseKind kind,
                                              quesail::sql::Dialect dialect,
                                              const QString &statementSql,
                                              QString *reasonOut) {
    if (reasonOut)
        reasonOut->clear();
    if (statementSql.trimmed().isEmpty())
        return StatementFrameRisk::Normal;
    if (quesail::isCommandDatabase(kind) && !quesail::isRedisFamily(kind))
        return StatementFrameRisk::Normal;

    const quesail::DatabaseKind safetyKind =
        kind == quesail::DatabaseKind::Unknown ? quesail::DatabaseKind::PostgreSQL : kind;
    if (!quesail::mightNeedQuerySafety(safetyKind, statementSql))
        return StatementFrameRisk::Normal;

    quesail::QuerySafetyPolicy policy;
    policy.enabled = true;
    policy.confirm = true;
    policy.warnings = true;
    policy.ddlGuard = quesail::DdlGuardMode::Confirm;

    QVector<quesail::QuerySafetyFinding> findings;
    try {
        findings = quesail::inspectQuerySafety(safetyKind, statementSql, policy, {}, dialect);
    } catch (const std::exception &) {
        return StatementFrameRisk::Normal;
    }

    StatementFrameRisk worst = StatementFrameRisk::Normal;
    quesail::QueryRisk worstQueryRisk = quesail::QueryRisk::None;
    for (const auto &finding : findings) {
        StatementFrameRisk current = StatementFrameRisk::Normal;
        switch (finding.risk) {
        case quesail::QueryRisk::Destructive:
        case quesail::QueryRisk::NoFilter:
        case quesail::QueryRisk::AlwaysTrue:
            current = StatementFrameRisk::Danger;
            break;
        case quesail::QueryRisk::DdlRestricted: {
            const QString opUpper = finding.operation.trimmed().toUpper();
            if (opUpper.startsWith(QStringLiteral("DROP")) ||
                opUpper.startsWith(QStringLiteral("TRUNCATE"))) {
                current = StatementFrameRisk::Danger;
            } else {
                current = StatementFrameRisk::Warning;
            }
            break;
        }
        case quesail::QueryRisk::Unverified:
            current = StatementFrameRisk::Warning;
            break;
        case quesail::QueryRisk::None:
            break;
        }
        if (int(current) > int(worst)) {
            worst = current;
            worstQueryRisk = finding.risk;
        }
    }
    if (reasonOut && worst != StatementFrameRisk::Normal)
        *reasonOut = quesail::queryRiskMessage(worstQueryRisk);
    return worst;
}

ActiveStatementFrame resolveStatementFrame(const QString &source,
                                           quesail::DatabaseKind kind,
                                           quesail::sql::Dialect dialect,
                                           int cursorUtf16,
                                           bool evaluateRisk) {
    ActiveStatementFrame frame;
    if (source.isEmpty())
        return frame;
    if (quesail::isCommandDatabase(kind) && !quesail::isRedisFamily(kind))
        return frame;

    const QByteArray bytes = source.toUtf8();
    if (bytes.isEmpty() || bytes.size() > kMaxStatementFrameBytes)
        return frame;

    const int clampedCursor = qBound(0, cursorUtf16, int(source.size()));
    const QByteArray prefixBytes = source.left(clampedCursor).toUtf8();
    const std::string_view view(bytes.constData(), std::size_t(bytes.size()));
    const std::size_t cursorByte = std::size_t(prefixBytes.size());

    quesail::sql::StatementTarget target;
    try {
        target = quesail::sql::statementAtOffset(
            view, dialect, cursorByte,
            {quesail::sql::ScriptLimits{}.bytes, quesail::sql::maxQueryStatements});
    } catch (const std::exception &) {
        return frame;
    }

    if (!target.span)
        return frame;

    const auto &span = *target.span;
    if (span.begin >= span.end || span.end > view.size())
        return frame;

    const QVector<int> map = buildUtf16Map(bytes);
    const int spanBegin = utf16AtByte(map, span.begin);
    const int spanEnd = utf16AtByte(map, span.end);

    int visBegin = spanBegin;
    int visEnd = spanEnd;
    while (visBegin < visEnd && source.at(visBegin).isSpace())
        ++visBegin;
    while (visEnd > visBegin && source.at(visEnd - 1).isSpace())
        --visEnd;
    if (visEnd <= visBegin)
        return frame;

    const int startLine = countNewlinesInRange(source, 0, visBegin);
    const int endLine = startLine + countNewlinesInRange(source, visBegin, qMax(visBegin, visEnd - 1));
    if (endLine - startLine > kMaxStatementFrameBlocks)
        return frame;

    frame.valid = true;
    frame.dialectValue = int(dialect);
    frame.databaseKindValue = int(kind);
    frame.riskEvaluated = evaluateRisk;
    frame.spanBeginUtf16 = spanBegin;
    frame.spanEndUtf16 = spanEnd;
    frame.visualBeginUtf16 = visBegin;
    frame.visualEndUtf16 = visEnd;
    frame.startBlock = startLine;
    frame.endBlock = endLine;

    if (evaluateRisk) {
        const auto stmtDialect = quesail::sql::statementLexicalDialect(dialect, span);
        const QString stmtText = source.mid(visBegin, visEnd - visBegin);
        frame.risk = classifyStatementFrameRisk(kind, stmtDialect, stmtText, &frame.riskReason);
    }
    return frame;
}

void paintStatementFrameMockup(QPainter &painter,
                               const QRectF &cardRect,
                               StatementFrameStyle style,
                               bool enabled,
                               bool riskHighlight,
                               bool selected,
                               const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    // Card shell
    QColor cardBg(selected ? c.accentSoft : c.bgSurface);
    if (selected)
        cardBg.setAlpha(spec.isDark ? 95 : 105);
    const QColor cardBorder(selected ? c.accent : c.borderSubtle);
    painter.setPen(QPen(cardBorder, selected ? 1.6 : 1.0));
    painter.setBrush(cardBg);
    painter.drawRoundedRect(cardRect.adjusted(0.8, 0.8, -0.8, -0.8), 3.0, 3.0);

    // Inner miniature SQL editor surface
    const QRectF editorRect = cardRect.adjusted(10.0, 10.0, -10.0, -52.0);
    painter.setPen(QPen(QColor(c.borderSubtle), 0.9));
    painter.setBrush(QColor(ed.background));
    painter.drawRoundedRect(editorRect, 2.0, 2.0);

    // Gutter strip
    const qreal gutterW = 24.0;
    const QRectF gutterRect(editorRect.left() + 0.5, editorRect.top() + 0.5,
                            gutterW, editorRect.height() - 1.0);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(ed.gutterBg));
    painter.drawRect(gutterRect);
    painter.setPen(QPen(QColor(c.borderSubtle), 0.8));
    painter.drawLine(QPointF(gutterRect.right(), editorRect.top() + 1.0),
                     QPointF(gutterRect.right(), editorRect.bottom() - 1.0));

    // Typography metrics for mock SQL code
    QFont codeFont = sqlTextFont({}, 9);
    const QFontMetricsF cfm(codeFont);
    const qreal lineH = 15.5;
    const qreal codeLeft = gutterRect.right() + 8.0;
    const qreal contentTop = editorRect.top() + 8.0;
    const qreal fullRight = editorRect.right() - 6.0;

    auto lineY = [&](int idx) { return contentTop + idx * lineH; };
    auto drawLineNum = [&](int idx) {
        painter.setFont(codeFont);
        painter.setPen(QColor(ed.gutterText));
        painter.drawText(QRectF(editorRect.left() + 2.0, lineY(idx), gutterW - 5.0, lineH),
                         Qt::AlignRight | Qt::AlignVCenter, QString::number(idx + 1));
    };

    struct Span {
        QString text;
        QColor color;
    };
    auto drawTokenLine = [&](int idx, const QVector<Span> &spans) -> qreal {
        qreal x = codeLeft;
        painter.setFont(codeFont);
        for (const Span &s : spans) {
            painter.setPen(s.color);
            painter.drawText(QRectF(x, lineY(idx), 400.0, lineH),
                             Qt::AlignLeft | Qt::AlignVCenter, s.text);
            x += cfm.horizontalAdvance(s.text);
        }
        return x;
    };

    const QColor kwColor(ed.keyword);
    const QColor fgColor(ed.foreground);
    const QColor strColor(ed.stringLiteral);
    const QColor opColor(ed.operatorSymbol);

    const qreal l0Right = cfm.horizontalAdvance(QStringLiteral("SELECT id, name")) + codeLeft;
    const qreal l1Right = cfm.horizontalAdvance(QStringLiteral("FROM orders")) + codeLeft;
    const qreal l2Right = cfm.horizontalAdvance(QStringLiteral("WHERE status = 'paid';")) + codeLeft;
    const qreal l4Right = cfm.horizontalAdvance(QStringLiteral("DELETE FROM orders;")) + codeLeft;
    const qreal selectMaxRight = qMax(l0Right, qMax(l1Right, l2Right));

    if (enabled) {
        const StatementFramePalette normalPal =
            resolveStatementFramePalette(StatementFrameRisk::Normal, spec);
        const qreal selRight = style == StatementFrameStyle::Compact
                                   ? qMin(fullRight, selectMaxRight + 10.0)
                                   : fullRight;
        const QRectF selRect(codeLeft - 4.0, lineY(0) - 1.5,
                             qMax(40.0, selRight - (codeLeft - 4.0)), lineH * 3.0 + 3.0);
        drawOpenOrClosedFrame(painter, selRect, 2.0, false, false, normalPal);

        const StatementFrameRisk dmlRisk =
            riskHighlight ? StatementFrameRisk::Danger : StatementFrameRisk::Normal;
        const StatementFramePalette dmlPal = resolveStatementFramePalette(dmlRisk, spec);
        const qreal mockBadgePad =
            riskHighlight ? (riskBadgeWidth(StatementFrameRisk::Danger, codeFont) + 18.0) : 10.0;
        const qreal dmlRight = style == StatementFrameStyle::Compact
                                   ? qMin(fullRight, l4Right + qMax<qreal>(10.0, mockBadgePad))
                                   : fullRight;
        const QRectF dmlRect(codeLeft - 4.0, lineY(4) - 1.5,
                             qMax(40.0, dmlRight - (codeLeft - 4.0)), lineH + 3.0);
        drawOpenOrClosedFrame(painter, dmlRect, 2.0, false, false, dmlPal);
        if (riskHighlight) {
            drawRiskBadge(painter, dmlRect, dmlRect.right() + kFrameRightInset, l4Right, lineY(4), lineY(4) + lineH,
                          StatementFrameRisk::Danger, dmlPal, codeFont);
        }
    }

    // Draw mock SQL text above the frames
    for (int i = 0; i < 5; ++i)
        drawLineNum(i);
    drawTokenLine(0, {{QStringLiteral("SELECT "), kwColor}, {QStringLiteral("id, name"), fgColor}});
    drawTokenLine(1, {{QStringLiteral("FROM "), kwColor}, {QStringLiteral("orders"), fgColor}});
    drawTokenLine(2, {{QStringLiteral("WHERE "), kwColor},
                      {QStringLiteral("status "), fgColor},
                      {QStringLiteral("= "), opColor},
                      {QStringLiteral("'paid'"), strColor},
                      {QStringLiteral(";"), opColor}});
    drawTokenLine(4, {{QStringLiteral("DELETE FROM "), kwColor},
                      {QStringLiteral("orders"), fgColor},
                      {QStringLiteral(";"), opColor}});

    // Dim preview if feature is globally disabled
    if (!enabled) {
        QColor veil(ed.background);
        veil.setAlpha(spec.isDark ? 125 : 135);
        painter.setPen(Qt::NoPen);
        painter.setBrush(veil);
        painter.drawRoundedRect(editorRect, 2.0, 2.0);
    }

    // Footer title, subtitle & selected checkmark
    const QString title = style == StatementFrameStyle::FullWidth
                              ? quesail::trText(QStringLiteral("整行等宽（DataGrip 风格）"))
                              : quesail::trText(QStringLiteral("紧凑贴合（按语句宽度）"));
    const QString subtitle = style == StatementFrameStyle::FullWidth
                                 ? quesail::trText(QStringLiteral("边框贯穿编辑区全宽，多行 SQL 视觉规整"))
                                 : quesail::trText(QStringLiteral("边框紧贴语句最长行，更聚焦当前内容"));

    const qreal textLeft = cardRect.left() + 12.0;
    const qreal textWidth = cardRect.width() - 40.0;
    QFont titleFont = quesail::ui::adjustedFont(painter.font(), 0.0, 10.0);
    titleFont.setBold(true);
    painter.setFont(titleFont);
    painter.setPen(QColor(selected ? c.accentText : c.textPrimary));
    painter.drawText(QRectF(textLeft, cardRect.bottom() - 44.0, textWidth, 18.0),
                     Qt::AlignLeft | Qt::AlignVCenter, title);

    QFont subFont = quesail::ui::adjustedFont(painter.font(), -1.5, 8.5);
    subFont.setBold(false);
    painter.setFont(subFont);
    painter.setPen(QColor(c.textSecondary));
    painter.drawText(QRectF(textLeft, cardRect.bottom() - 25.0, textWidth + 16.0, 16.0),
                     Qt::AlignLeft | Qt::AlignVCenter, subtitle);

    // Radio indicator circle on bottom-right corner
    const QPointF radioCenter(cardRect.right() - 20.0, cardRect.bottom() - 34.0);
    painter.setPen(QPen(QColor(selected ? c.accent : c.border), 1.5));
    painter.setBrush(selected ? QColor(c.accent) : Qt::NoBrush);
    painter.drawEllipse(radioCenter, 7.0, 7.0);
    if (selected) {
        const QColor checkColor = spec.isDark ? QColor(ed.background) : QColor(c.bgSurface);
        painter.setPen(QPen(checkColor, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        QPainterPath check;
        check.moveTo(radioCenter + QPointF(-3.0, 0.2));
        check.lineTo(radioCenter + QPointF(-0.8, 2.5));
        check.lineTo(radioCenter + QPointF(3.3, -2.3));
        painter.drawPath(check);
    }

    painter.restore();
}

void SqlEditor::setStatementFrameEnabled(bool enabled) {
    if (statementFrameEnabled_ == enabled)
        return;
    statementFrameEnabled_ = enabled;
    statementFrameCache_.reset();
    lastStatementFrameBlocks_ = {-1, -1};
    lastStatementFrameRisk_ = 0;
    lastStatementFrameHadSelection_ = false;
    if (auto *vp = viewport())
        vp->update();
}

void SqlEditor::setStatementFrameStyle(StatementFrameStyle style) {
    if (statementFrameStyle_ == style)
        return;
    statementFrameStyle_ = style;
    if (auto *vp = viewport())
        vp->update();
}

void SqlEditor::setStatementFrameRiskHighlightEnabled(bool enabled) {
    if (statementFrameRiskHighlight_ == enabled)
        return;
    statementFrameRiskHighlight_ = enabled;
    statementFrameCache_.reset();
    if (auto *vp = viewport())
        vp->update();
}

const ActiveStatementFrame &ensureEditorStatementFrame(const SqlEditor &editor) {
    if (!editor.statementFrameCache_)
        editor.statementFrameCache_ = std::make_unique<ActiveStatementFrame>();
    ActiveStatementFrame &cache = *editor.statementFrameCache_;

    const QTextDocument *doc = editor.document();
    if (!editor.statementFrameEnabled_ || editor.largeDocument_ || editor.isJsonContext() ||
        !doc || editor.textCursor().hasSelection()) {
        cache = {};
        return cache;
    }

    const int rev = doc->revision();
    const quesail::DatabaseKind kind = editor.databaseKind();
    const quesail::sql::Dialect dialect = resolveEditorScriptDialect(editor);
    const int cursorPos = editor.textCursor().position();
    const bool evalRisk = editor.statementFrameRiskHighlight_;

    if (cache.revision == rev && cache.dialectValue == int(dialect) &&
        cache.databaseKindValue == int(kind) && cache.riskEvaluated == evalRisk &&
        cache.valid && cursorPos >= cache.spanBeginUtf16 && cursorPos <= cache.spanEndUtf16) {
        return cache;
    }

    const QString source = editor.textSnapshot();
    ActiveStatementFrame next = resolveStatementFrame(source, kind, dialect, cursorPos, evalRisk);
    next.revision = rev;
    if (next.valid) {
        next.startBlock = doc->findBlock(next.visualBeginUtf16).blockNumber();
        next.endBlock = doc->findBlock(qMax(next.visualBeginUtf16, next.visualEndUtf16 - 1)).blockNumber();
    }
    cache = std::move(next);
    return cache;
}

bool measureUnlaidBlockHorizontalSpan(const QString &text,
                                      const QFontMetricsF &fm,
                                      qreal tabStop,
                                      qreal &leftOut,
                                      qreal &rightOut) {
    const int textLen = int(text.size());
    int firstNonSpace = 0;
    while (firstNonSpace < textLen && text.at(firstNonSpace).isSpace())
        ++firstNonSpace;
    int trimmedEnd = textLen;
    while (trimmedEnd > firstNonSpace && text.at(trimmedEnd - 1).isSpace())
        --trimmedEnd;
    if (trimmedEnd <= firstNonSpace)
        return false;

    const qreal safeTab = tabStop > 1.0 ? tabStop : qMax(1.0, fm.horizontalAdvance(QLatin1Char(' ')) * 4.0);
    qreal x = 0.0;
    int segStart = 0;
    auto advanceSegment = [&](int endPos) {
        if (endPos > segStart) {
            x += fm.horizontalAdvance(text.mid(segStart, endPos - segStart));
            segStart = endPos;
        }
    };

    leftOut = 0.0;
    for (int i = 0; i < trimmedEnd; ++i) {
        if (i == firstNonSpace) {
            advanceSegment(i);
            leftOut = x;
        }
        if (text.at(i) == QLatin1Char('\t')) {
            advanceSegment(i);
            const qreal nextTab = (std::floor(x / safeTab) + 1.0) * safeTab;
            x = nextTab;
            segStart = i + 1;
        }
    }
    advanceSegment(trimmedEnd);
    rightOut = qMax(leftOut, x);
    return true;
}

void ensureStatementHorizontalBounds(const SqlEditor &editor, const ActiveStatementFrame &frame) {
    const QTextDocument *doc = editor.document();
    const QWidget *vp = editor.viewport();
    if (!doc || !vp || !frame.valid)
        return;

    const int wrapMode = int(editor.lineWrapMode());
    const qreal docMargin = doc->documentMargin();
    const qreal wrapWidth = wrapMode == int(QPlainTextEdit::NoWrap)
                                ? -1.0
                                : qMax(1.0, qreal(vp->width()) - docMargin * 2.0);
    const qreal tabStop = editor.tabStopDistance();
    const QFont measureFont = doc->defaultFont();
    const QString fontKey = measureFont.key();

    if (frame.horizontalBoundsComputed &&
        frame.cachedFontKey == fontKey &&
        frame.cachedLineWrapMode == wrapMode &&
        qFuzzyCompare(frame.cachedWrapWidth + 1.0, wrapWidth + 1.0) &&
        qFuzzyCompare(frame.cachedTabStopDistance + 1.0, tabStop + 1.0)) {
        return;
    }

    const QFontMetricsF fm(measureFont);
    bool hasNonBlank = false;
    qreal minDocLeft = 0.0;
    qreal maxDocRight = 0.0;

    QTextBlock block = doc->findBlockByNumber(frame.startBlock);
    for (; block.isValid() && block.blockNumber() <= frame.endBlock; block = block.next()) {
        if (!block.isVisible())
            continue;
        const QString blockText = block.text();
        const int textLen = int(blockText.size());
        const QTextLayout *layout = block.layout();
        if (layout && layout->lineCount() > 0) {
            const int lineCount = layout->lineCount();
            for (int i = 0; i < lineCount; ++i) {
                const QTextLine line = layout->lineAt(i);
                const int segStart = qBound(0, line.textStart(), textLen);
                const int segEnd = qBound(segStart, segStart + line.textLength(), textLen);
                int firstNonSpace = segStart;
                while (firstNonSpace < segEnd && blockText.at(firstNonSpace).isSpace())
                    ++firstNonSpace;
                int trimmedEnd = segEnd;
                while (trimmedEnd > firstNonSpace && blockText.at(trimmedEnd - 1).isSpace())
                    --trimmedEnd;
                if (trimmedEnd <= firstNonSpace)
                    continue;
                const qreal leftEdge = docMargin + line.cursorToX(firstNonSpace);
                const qreal rightEdge = docMargin + line.cursorToX(trimmedEnd);
                const qreal lineLo = qMin(leftEdge, rightEdge);
                const qreal lineHi = qMax(leftEdge, rightEdge);
                if (!hasNonBlank) {
                    hasNonBlank = true;
                    minDocLeft = lineLo;
                    maxDocRight = lineHi;
                } else {
                    minDocLeft = qMin(minDocLeft, lineLo);
                    maxDocRight = qMax(maxDocRight, lineHi);
                }
            }
        } else {
            qreal spanLo = 0.0;
            qreal spanHi = 0.0;
            if (measureUnlaidBlockHorizontalSpan(blockText, fm, tabStop, spanLo, spanHi)) {
                qreal lineLo = docMargin + spanLo;
                qreal lineHi = docMargin + spanHi;
                if (wrapWidth > 0.0) {
                    lineLo = qMin(lineLo, docMargin + wrapWidth);
                    lineHi = qMin(lineHi, docMargin + wrapWidth);
                }
                if (!hasNonBlank) {
                    hasNonBlank = true;
                    minDocLeft = lineLo;
                    maxDocRight = lineHi;
                } else {
                    minDocLeft = qMin(minDocLeft, lineLo);
                    maxDocRight = qMax(maxDocRight, lineHi);
                }
            }
        }
    }

    frame.horizontalBoundsComputed = true;
    frame.hasNonBlankHorizontalBounds = hasNonBlank;
    frame.minDocLeft = hasNonBlank ? minDocLeft : docMargin;
    frame.maxDocRight = hasNonBlank ? maxDocRight : docMargin;
    frame.cachedFontKey = fontKey;
    frame.cachedLineWrapMode = wrapMode;
    frame.cachedWrapWidth = wrapWidth;
    frame.cachedTabStopDistance = tabStop;
}

struct StatementFrameHelper {
    static FrameGeometry compute(const SqlEditor &editor, const ActiveStatementFrame &frame);
    static QRectF computeActiveRect(const SqlEditor &editor);
};

FrameGeometry StatementFrameHelper::compute(const SqlEditor &editor, const ActiveStatementFrame &frame) {
    FrameGeometry geom;
    const QTextDocument *doc = editor.document();
    const QWidget *vp = editor.viewport();
    if (!doc || !vp || !frame.valid)
        return geom;

    const QPointF offset = editor.contentOffset();
    const qreal vpHeight = qreal(vp->height());
    const qreal vpWidth = qreal(vp->width());
    const qreal docMargin = doc->documentMargin();

    bool foundAny = false;
    qreal minTop = 0.0;
    qreal maxBottom = 0.0;
    int firstVisibleNum = -1;
    int lastVisibleNum = -1;

    QTextBlock block = editor.firstVisibleBlock();
    for (; block.isValid(); block = editor.nextVisibleBlock(block)) {
        const int num = block.blockNumber();
        if (num > frame.endBlock)
            break;
        const QRectF bounds = editor.blockBoundingGeometry(block).translated(offset);
        if (bounds.top() > vpHeight + 2.0)
            break;
        if (num < frame.startBlock || !block.isVisible())
            continue;
        if (bounds.bottom() < -2.0)
            continue;

        if (!foundAny) {
            foundAny = true;
            minTop = bounds.top();
            firstVisibleNum = num;
            geom.firstLineTop = bounds.top();
            geom.firstLineBottom = bounds.bottom();
            geom.firstLineRight = offset.x() + docMargin;
            if (const QTextLayout *layout = block.layout(); layout && layout->lineCount() > 0) {
                const QString blockText = block.text();
                const int textLen = int(blockText.size());
                const QTextLine line = layout->lineAt(0);
                const int segStart = qBound(0, line.textStart(), textLen);
                const int segEnd = qBound(segStart, segStart + line.textLength(), textLen);
                int firstNonSpace = segStart;
                while (firstNonSpace < segEnd && blockText.at(firstNonSpace).isSpace())
                    ++firstNonSpace;
                int trimmedEnd = segEnd;
                while (trimmedEnd > firstNonSpace && blockText.at(trimmedEnd - 1).isSpace())
                    --trimmedEnd;
                if (trimmedEnd > firstNonSpace) {
                    const qreal leftEdge = offset.x() + docMargin + line.cursorToX(firstNonSpace);
                    const qreal rightEdge = offset.x() + docMargin + line.cursorToX(trimmedEnd);
                    geom.firstLineRight = qMax(leftEdge, rightEdge);
                }
                geom.firstLineTop = bounds.top() + line.y();
                geom.firstLineBottom = geom.firstLineTop + line.height();
            }
        }
        maxBottom = qMax(maxBottom, bounds.bottom());
        lastVisibleNum = num;
    }

    if (!foundAny)
        return geom;

    ensureStatementHorizontalBounds(editor, frame);
    const qreal minLineLeft = offset.x() + frame.minDocLeft;
    const qreal maxLineRight = offset.x() + frame.maxDocRight;

    const QTextBlock startBlk = doc->findBlockByNumber(frame.startBlock);
    const QTextBlock endBlk = doc->findBlockByNumber(frame.endBlock);
    geom.topClipped = firstVisibleNum > frame.startBlock ||
                      (startBlk.isValid() &&
                       editor.blockBoundingGeometry(startBlk).translated(offset).top() < -1.0);
    geom.bottomClipped = lastVisibleNum < frame.endBlock ||
                         (endBlk.isValid() &&
                          editor.blockBoundingGeometry(endBlk).translated(offset).bottom() > vpHeight + 1.0);

    const qreal top = geom.topClipped ? -2.0 : qMax(0.0, std::floor(minTop - 1.0));
    const qreal bottom = geom.bottomClipped ? (vpHeight + 2.0) : qMin(vpHeight, std::ceil(maxBottom - 0.5));
    if (bottom <= top)
        return geom;

    const qreal maxRight = qMax(kFrameLeftInset + kFrameMinWidth, vpWidth - kFrameRightInset);
    qreal left = kFrameLeftInset;
    qreal right = maxRight;
    if (editor.statementFrameStyle() == StatementFrameStyle::Compact) {
        const qreal desiredLeft = minLineLeft - kFrameCompactPadLeft;
        const bool atOriginX = (!editor.horizontalScrollBar() || editor.horizontalScrollBar()->value() == 0);
        if (atOriginX && desiredLeft < 0.0 && minLineLeft >= 0.0) {
            // Allow symmetric left cap to sit cleanly inside the right edge of the gutter margin.
            left = qMax(-kFrameCompactPadLeft, desiredLeft);
        } else if (desiredLeft < 0.0) {
            left = -2.0;
        } else {
            left = desiredLeft;
        }
        qreal contentRight = maxLineRight + kFrameCompactPadRight;
        if (editor.statementFrameRiskHighlight_ &&
            frame.risk != StatementFrameRisk::Normal &&
            !geom.topClipped) {
            contentRight = qMax(contentRight,
                                geom.firstLineRight + riskBadgeWidth(frame.risk, editor.font()) + kFrameBadgeReserve);
        }
        const QScrollBar *hbar = editor.horizontalScrollBar();
        const bool atMaxHScroll = hbar && hbar->maximum() > 0 && hbar->value() >= hbar->maximum();
        contentRight = qMax(contentRight, left + kFrameMinWidth);
        if (contentRight > maxRight && (maxLineRight <= vpWidth + 1.0 || atMaxHScroll))
            right = maxRight;
        else
            right = contentRight > maxRight ? (vpWidth + 2.0) : contentRight;
        if (right <= 0.0 || left >= vpWidth)
            return geom;
    }

    const qreal snappedLeft = std::floor(left) + 0.5;
    const qreal snappedTop = std::floor(top) + 0.5;
    const qreal snappedRight = std::ceil(right) - 0.5;
    const qreal snappedBottom = std::ceil(bottom) - 0.5;

    geom.visible = true;
    geom.rect = QRectF(snappedLeft,
                       snappedTop,
                       qMax(12.0, snappedRight - snappedLeft),
                       qMax(6.0, snappedBottom - snappedTop));
    return geom;
}

QRectF StatementFrameHelper::computeActiveRect(const SqlEditor &editor) {
    if (!editor.statementFrameEnabled_ || editor.largeDocument_ || editor.isJsonContext() ||
        !editor.document() || !editor.viewport() || editor.textCursor().hasSelection()) {
        return {};
    }
    const ActiveStatementFrame &frame = ensureEditorStatementFrame(editor);
    if (!frame.valid)
        return {};
    const FrameGeometry geom = compute(editor, frame);
    return geom.visible ? geom.rect : QRectF{};
}

QRectF computeEditorStatementFrameRect(const SqlEditor &editor) {
    return StatementFrameHelper::computeActiveRect(editor);
}

void paintEditorStatementFrame(const SqlEditor &editor, const QRect &clipRect) {
    if (!editor.statementFrameEnabled_ || editor.largeDocument_ || editor.isJsonContext() ||
        !editor.document() || !editor.viewport() || clipRect.isEmpty() ||
        editor.textCursor().hasSelection()) {
        return;
    }

    const ActiveStatementFrame &frame = ensureEditorStatementFrame(editor);
    if (!frame.valid)
        return;

    const FrameGeometry geom = StatementFrameHelper::compute(editor, frame);
    if (!geom.visible)
        return;
    const qreal clipTop = qreal(clipRect.top()) - 2.0;
    const qreal clipBottom = qreal(clipRect.bottom()) + 2.0;
    if (geom.rect.bottom() < clipTop || geom.rect.top() > clipBottom)
        return;

    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const StatementFramePalette pal = resolveStatementFramePalette(frame.risk, spec);

    QPainter painter(editor.viewport());
    painter.setClipRect(clipRect);
    painter.setRenderHint(QPainter::Antialiasing, true);

    drawOpenOrClosedFrame(painter, geom.rect, kFrameRadius,
                          geom.topClipped, geom.bottomClipped, pal);

    if (editor.statementFrameRiskHighlight_ && frame.risk != StatementFrameRisk::Normal &&
        !geom.topClipped) {
        drawRiskBadge(painter, geom.rect, qreal(editor.viewport()->width()), geom.firstLineRight,
                      geom.firstLineTop, geom.firstLineBottom, frame.risk, pal, editor.font());
    }
}

void paintEditorStatementFrameGutterCap(const SqlEditor &editor, QPainter &painter, const QRect &clipRect) {
    if (!editor.statementFrameEnabled_ || editor.largeDocument_ || editor.isJsonContext() ||
        !editor.document() || !editor.viewport() || !editor.sqlGutter() || clipRect.isEmpty() ||
        editor.textCursor().hasSelection() ||
        (editor.horizontalScrollBar() && editor.horizontalScrollBar()->value() != 0)) {
        return;
    }
    const ActiveStatementFrame &frame = ensureEditorStatementFrame(editor);
    if (!frame.valid)
        return;
    const FrameGeometry geom = StatementFrameHelper::compute(editor, frame);
    if (!geom.visible || geom.rect.left() >= 0.0)
        return;

    const qreal gutterW = qreal(editor.sqlGutter()->width());
    const QRectF shifted = geom.rect.translated(gutterW, 0.0);
    if (shifted.right() < qreal(clipRect.left()) - 1.0 ||
        shifted.bottom() < qreal(clipRect.top()) - 2.0 ||
        shifted.top() > qreal(clipRect.bottom()) + 2.0) {
        return;
    }

    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const StatementFramePalette pal = resolveStatementFramePalette(frame.risk, spec);
    painter.save();
    painter.setClipRect(QRectF(qMax(0.0, gutterW - kFrameCompactPadLeft - 2.0),
                               qreal(clipRect.top()),
                               kFrameCompactPadLeft + 2.0,
                               qreal(clipRect.height())));
    painter.setRenderHint(QPainter::Antialiasing, true);
    drawOpenOrClosedFrame(painter, shifted, kFrameRadius,
                          geom.topClipped, geom.bottomClipped, pal);
    painter.restore();
}

void onEditorStatementFrameCursorMoved(SqlEditor &editor) {
    if (!editor.statementFrameEnabled_ || editor.largeDocument_ || editor.isJsonContext())
        return;
    const bool hasSelection = editor.textCursor().hasSelection();
    if (hasSelection) {
        if (!editor.lastStatementFrameHadSelection_ || editor.lastStatementFrameBlocks_.first >= 0) {
            editor.lastStatementFrameHadSelection_ = true;
            editor.lastStatementFrameBlocks_ = {-1, -1};
            editor.lastStatementFrameRisk_ = 0;
            if (auto *vp = editor.viewport())
                vp->update();
            if (auto *g = editor.sqlGutter())
                g->update();
        }
        return;
    }

    const ActiveStatementFrame &frame = ensureEditorStatementFrame(editor);
    const QPair<int, int> nextBlocks = frame.valid
                                           ? QPair<int, int>{frame.startBlock, frame.endBlock}
                                           : QPair<int, int>{-1, -1};
    const int nextRisk = frame.valid ? int(frame.risk) : 0;
    if (!editor.lastStatementFrameHadSelection_ &&
        nextBlocks == editor.lastStatementFrameBlocks_ &&
        nextRisk == editor.lastStatementFrameRisk_) {
        return;
    }
    editor.lastStatementFrameHadSelection_ = false;
    editor.lastStatementFrameBlocks_ = nextBlocks;
    editor.lastStatementFrameRisk_ = nextRisk;
    if (auto *vp = editor.viewport())
        vp->update();
    if (auto *g = editor.sqlGutter())
        g->update();
}

void onEditorStatementFrameDocumentChanged(SqlEditor &editor) {
    editor.statementFrameCache_.reset();
    editor.lastStatementFrameBlocks_ = {-1, -1};
    editor.lastStatementFrameRisk_ = 0;
    if (editor.statementFrameEnabled_ && !editor.largeDocument_) {
        if (auto *vp = editor.viewport())
            vp->update();
        if (auto *g = editor.sqlGutter())
            g->update();
    }
}
