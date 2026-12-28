// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_profile_charts.hpp"

#include "components.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>
#include <algorithm>

namespace quesail::ui {

ResultProfileOverviewDelegate::ResultProfileOverviewDelegate(QObject *parent)
    : QStyledItemDelegate(parent) {}

QSize ResultProfileOverviewDelegate::sizeHint(const QStyleOptionViewItem &option,
                                               const QModelIndex &index) const {
    QSize sz = QStyledItemDelegate::sizeHint(option, index);
    sz.setHeight(qMax(sz.height(), 28));
    return sz;
}

void ResultProfileOverviewDelegate::paint(QPainter *painter,
                                          const QStyleOptionViewItem &option,
                                          const QModelIndex &index) const {
    const int col = index.column();
    if (col != fillCol_ && col != sparkCol_ && col != qualityCol_) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const auto &colors = quesail::activeThemeSpec().colors;
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const bool hovered = (option.state & QStyle::State_MouseOver) != 0;
    if (selected)
        painter->fillRect(option.rect, QColor(colors.bgSelected));
    else if (hovered)
        painter->fillRect(option.rect, QColor(colors.bgHover));

    const QRect r = option.rect.adjusted(6, 0, -6, 0);

    if (col == fillCol_) {
        const double fillPct = index.data(kProfileFillRole).toDouble();
        const double emptyRatio = qBound(0.0, index.data(kProfileEmptyRatioRole).toDouble(), 1.0);
        const double nullRatio = qBound(0.0, index.data(kProfileNullRatioRole).toDouble(), 1.0);
        const double validRatio = qBound(0.0, 1.0 - emptyRatio - nullRatio, 1.0);

        const QString pctText = QString::number(fillPct, 'f', 1) + QLatin1Char('%');
        QFontMetrics fm(option.font);
        const int textW = qMax(42, fm.horizontalAdvance(QStringLiteral("100.0%")) + 4);
        const int barW = qMax(16, r.width() - textW - 6);
        const int barH = 8;
        const int barY = r.center().y() - barH / 2;
        const QRectF barRect(r.left(), barY, barW, barH);

        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(colors.borderSubtle));
        painter->drawRoundedRect(barRect, 3.0, 3.0);

        double curX = barRect.left();
        if (validRatio > 0.0) {
            const double w = barRect.width() * validRatio;
            painter->setBrush(QColor(colors.success));
            painter->drawRoundedRect(QRectF(curX, barY, w, barH), 2.5, 2.5);
            curX += w;
        }
        if (emptyRatio > 0.0) {
            const double w = barRect.width() * emptyRatio;
            painter->setBrush(QColor(colors.warning));
            painter->drawRect(QRectF(curX, barY, w, barH));
            curX += w;
        }
        if (nullRatio > 0.0) {
            const double w = barRect.right() - curX;
            if (w > 0.5) {
                QColor nullCol(colors.danger);
                nullCol.setAlphaF(0.45);
                painter->setBrush(nullCol);
                painter->drawRect(QRectF(curX, barY, w, barH));
            }
        }

        painter->setFont(option.font);
        painter->setPen(QColor(fillPct < 50.0 ? colors.danger : (selected ? colors.textSelected : colors.textPrimary)));
        painter->drawText(QRect(r.right() - textW, r.top(), textW, r.height()),
                          Qt::AlignRight | Qt::AlignVCenter, pctText);
    } else if (col == sparkCol_) {
        const QVariantList vals = index.data(kProfileSparklineRole).toList();
        if (!vals.isEmpty()) {
            double maxV = 0.0;
            for (const auto &v : vals)
                maxV = qMax(maxV, v.toDouble());
            if (maxV > 0.0) {
                const int count = int(vals.size());
                const qreal gap = 1.5;
                const qreal usableW = qMax<qreal>(8.0, r.width() - gap * (count - 1));
                const qreal bw = qMax<qreal>(2.0, usableW / qreal(count));
                const qreal maxH = qMax<qreal>(8.0, r.height() - 10.0);
                const qreal baseY = r.center().y() + maxH / 2.0;
                QColor barCol(colors.accent);
                barCol.setAlphaF(0.82);
                painter->setPen(Qt::NoPen);
                painter->setBrush(barCol);
                for (int i = 0; i < count; ++i) {
                    const double ratio = qBound(0.0, vals.at(i).toDouble() / maxV, 1.0);
                    const qreal h = qMax<qreal>(ratio > 0.0 ? 2.0 : 0.0, maxH * ratio);
                    const qreal x = r.left() + qreal(i) * (bw + gap);
                    if (x + bw > r.right() + 0.5)
                        break;
                    if (h > 0.0)
                        painter->drawRoundedRect(QRectF(x, baseY - h, bw, h), 1.0, 1.0);
                }
            }
        } else {
            painter->setPen(QColor(colors.textMuted));
            painter->drawText(r, Qt::AlignCenter, QStringLiteral("—"));
        }
    } else if (col == qualityCol_) {
        const int sev = index.data(kProfileQualitySeverityRole).toInt();
        const QString badge = index.data(kProfileQualityBadgeTextRole).toString();
        QColor fg(colors.success);
        if (sev == int(quesail::ProfileQualitySeverity::Critical))
            fg = QColor(colors.danger);
        else if (sev == int(quesail::ProfileQualitySeverity::Warning))
            fg = QColor(colors.warning);
        QColor bg = fg;
        bg.setAlphaF(0.14);

        QFont bf = quesail::ui::adjustedFont(option.font, -1, true);
        painter->setFont(bf);
        QFontMetrics fm(bf);
        const int pillW = qMin(r.width(), qMax(36, fm.horizontalAdvance(badge) + 14));
        const int pillH = 18;
        const QRectF pillRect(r.center().x() - pillW / 2.0, r.center().y() - pillH / 2.0, pillW, pillH);
        painter->setPen(Qt::NoPen);
        painter->setBrush(bg);
        painter->drawRoundedRect(pillRect, pillH / 2.0, pillH / 2.0);
        painter->setPen(fg);
        painter->drawText(pillRect, Qt::AlignCenter, fm.elidedText(badge, Qt::ElideRight, int(pillRect.width()) - 8));
    }

    painter->restore();
}

ResultProfileDistributionCanvas::ResultProfileDistributionCanvas(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("resultProfileDistributionCanvas"));
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMinimumHeight(156);
    setMaximumHeight(200);
    bindThemeRefresh(this, [this] { update(); });
}

void ResultProfileDistributionCanvas::setColumnProfile(const quesail::ColumnProfile &profile,
                                                       Mode preferredMode) {
    profile_ = profile;
    mode_ = preferredMode;
    if (mode_ == Mode::Histogram && profile_.histogram.isEmpty())
        mode_ = profile_.temporalBuckets.isEmpty() ? Mode::TopValues : Mode::Temporal;
    if (mode_ == Mode::Temporal && profile_.temporalBuckets.isEmpty())
        mode_ = Mode::TopValues;
    if (mode_ == Mode::TopValues && profile_.topValues.isEmpty())
        mode_ = Mode::Empty;
    hoveredIndex_ = -1;
    rebuildBars();
    update();
}

void ResultProfileDistributionCanvas::clear() {
    profile_ = {};
    mode_ = Mode::Empty;
    bars_.clear();
    hoveredIndex_ = -1;
    update();
}

void ResultProfileDistributionCanvas::rebuildBars() {
    bars_.clear();
    if (mode_ == Mode::Histogram) {
        for (const auto &bin : profile_.histogram) {
            Bar b;
            b.label = bin.label;
            b.count = bin.count;
            b.percent = bin.percent;
            b.isOutlier = bin.hasOutliers;
            b.tooltip = quesail::trText(QStringLiteral("%1\n数量: %2 (%3%)%4"))
                            .arg(bin.label)
                            .arg(bin.count)
                            .arg(QString::number(bin.percent, 'f', 1))
                            .arg(bin.hasOutliers ? quesail::trText(QStringLiteral("\n包含异常值区间")) : QString());
            bars_.push_back(b);
        }
    } else if (mode_ == Mode::Temporal) {
        for (const auto &tb : profile_.temporalBuckets) {
            Bar b;
            b.label = tb.label;
            b.count = tb.count;
            b.percent = tb.percent;
            b.tooltip = quesail::trText(QStringLiteral("%1\n数量: %2 (%3%)"))
                            .arg(tb.label)
                            .arg(tb.count)
                            .arg(QString::number(tb.percent, 'f', 1));
            bars_.push_back(b);
        }
    } else if (mode_ == Mode::TopValues) {
        const int take = qMin(int(profile_.topValues.size()), 12);
        for (int i = 0; i < take; ++i) {
            const auto &tv = profile_.topValues.at(i);
            Bar b;
            b.label = tv.displayValue;
            b.count = tv.count;
            b.percent = tv.percent;
            b.isNull = tv.isNull;
            b.tooltip = quesail::trText(QStringLiteral("%1\n数量: %2 (%3%)"))
                            .arg(tv.displayValue)
                            .arg(tv.count)
                            .arg(QString::number(tv.percent, 'f', 1));
            bars_.push_back(b);
        }
    }
}

int ResultProfileDistributionCanvas::hitBar(const QPointF &pos) const {
    for (int i = 0; i < int(bars_.size()); ++i) {
        if (bars_.at(i).rect.contains(pos))
            return i;
    }
    return -1;
}

void ResultProfileDistributionCanvas::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &colors = quesail::activeThemeSpec().colors;

    p.fillRect(rect(), QColor(colors.bgSubtle));
    p.setPen(QColor(colors.borderSubtle));
    p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 6.0, 6.0);

    if (bars_.isEmpty()) {
        p.setPen(QColor(colors.textMuted));
        p.drawText(rect(), Qt::AlignCenter, quesail::trText(QStringLiteral("暂无分布数据")));
        return;
    }

    qint64 maxCnt = 0;
    for (const auto &b : bars_)
        maxCnt = qMax(maxCnt, b.count);
    if (maxCnt <= 0)
        maxCnt = 1;

    const qreal padL = 12.0, padR = 12.0, padT = 14.0, padB = 26.0;
    const QRectF plot(padL, padT, qMax<qreal>(20.0, width() - padL - padR), qMax<qreal>(20.0, height() - padT - padB));

    p.setPen(QColor(colors.border));
    p.drawLine(QPointF(plot.left(), plot.bottom()), QPointF(plot.right(), plot.bottom()));

    const int n = int(bars_.size());
    const qreal gap = n > 12 ? 3.0 : 6.0;
    const qreal slotW = plot.width() / qreal(n);
    const qreal barW = qMax<qreal>(4.0, slotW - gap);

    QFont lblFont = quesail::ui::adjustedFont(font(), -2, false);
    p.setFont(lblFont);
    QFontMetrics fm(lblFont);

    for (int i = 0; i < n; ++i) {
        auto &b = bars_[i];
        const qreal ratio = qBound(0.0, double(b.count) / double(maxCnt), 1.0);
        const qreal h = qMax<qreal>(b.count > 0 ? 3.0 : 0.0, plot.height() * ratio);
        const qreal x = plot.left() + qreal(i) * slotW + (slotW - barW) / 2.0;
        const qreal y = plot.bottom() - h;
        b.rect = QRectF(x, plot.top(), barW, plot.height());

        QColor fill(b.isOutlier ? colors.warning : (b.isNull ? colors.textMuted : colors.accent));
        fill.setAlphaF(i == hoveredIndex_ ? 1.0 : 0.78);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        if (h > 0.0)
            p.drawRoundedRect(QRectF(x, y, barW, h), 2.5, 2.5);

        // X label for sparse bars or first/mid/last
        const bool drawLabel = (n <= 6) || (i == 0) || (i == n - 1) || (i == n / 2);
        if (drawLabel) {
            p.setPen(QColor(colors.textMuted));
            const int lblW = qMax(36, int(slotW) + 24);
            const QString elided = fm.elidedText(b.label, Qt::ElideRight, lblW);
            p.drawText(QRectF(x + barW / 2.0 - lblW / 2.0, plot.bottom() + 4.0, lblW, 18.0),
                       Qt::AlignCenter | Qt::TextSingleLine, elided);
        }
    }
}

void ResultProfileDistributionCanvas::mouseMoveEvent(QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointF pos = event->position();
    const QPoint gpos = event->globalPosition().toPoint();
#else
    const QPointF pos = event->localPos();
    const QPoint gpos = event->globalPos();
#endif
    const int idx = hitBar(pos);
    if (idx != hoveredIndex_) {
        hoveredIndex_ = idx;
        setCursor(idx >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
    if (idx >= 0 && idx < int(bars_.size()))
        QToolTip::showText(gpos, bars_.at(idx).tooltip, this);
    else
        QToolTip::hideText();
}

void ResultProfileDistributionCanvas::leaveEvent(QEvent *) {
    if (hoveredIndex_ != -1) {
        hoveredIndex_ = -1;
        unsetCursor();
        update();
    }
}

void ResultProfileDistributionCanvas::mousePressEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton)
        return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointF pos = event->position();
#else
    const QPointF pos = event->localPos();
#endif
    const int idx = hitBar(pos);
    if (idx >= 0)
        emit barClicked(idx);
}

} // namespace quesail::ui
