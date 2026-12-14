#include "chart_view_widget.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"

#include <QColor>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;

const QVector<QColor> &seriesColors() {
    static const QVector<QColor> colors = {
        QColor("#295f9b"), QColor("#2b908f"), QColor("#d97706"),
        QColor("#7c3aed"), QColor("#dc2626"), QColor("#059669"),
        QColor("#0284c7"), QColor("#db2777"), QColor("#4f46e5"),
        QColor("#65a30d")
    };
    return colors;
}

QString formatNumber(double value) {
    if (!std::isfinite(value))
        return QStringLiteral("0");
    const double absVal = std::abs(value);
    if (absVal == 0.0)
        return QStringLiteral("0");
    if (absVal >= 1e9)
        return QString::number(value / 1e9, 'f', 1) + QLatin1Char('B');
    if (absVal >= 1e6)
        return QString::number(value / 1e6, 'f', 1) + QLatin1Char('M');
    if (absVal >= 1e4)
        return QString::number(value / 1e3, 'f', 1) + QLatin1Char('K');
    if (std::abs(value - std::round(value)) < 1e-9 && absVal < 1e12)
        return QString::number(static_cast<qlonglong>(std::llround(value)));
    QString text = QString::number(value, 'f', 2);
    while (text.contains(QLatin1Char('.')) && text.endsWith(QLatin1Char('0')))
        text.chop(1);
    if (text.endsWith(QLatin1Char('.')))
        text.chop(1);
    return text;
}

QString formatExactValue(double value) {
    if (!std::isfinite(value))
        return QStringLiteral("0");
    if (std::abs(value - std::round(value)) < 1e-9 && std::abs(value) < 1e14)
        return QString::number(static_cast<qlonglong>(std::llround(value)));
    QString text = QString::number(value, 'f', 4);
    while (text.contains(QLatin1Char('.')) && text.endsWith(QLatin1Char('0')))
        text.chop(1);
    if (text.endsWith(QLatin1Char('.')))
        text.chop(1);
    return text;
}

bool looksNumericColumn(const quesail::QueryResult &result, int col) {
    if (col < 0 || col >= result.columns.size())
        return false;
    const QString declared = result.columnTypes.value(col).toUpper();
    if (!declared.isEmpty()) {
        if (declared.contains(QLatin1String("INT")) || declared.contains(QLatin1String("NUM")) ||
            declared.contains(QLatin1String("DEC")) || declared.contains(QLatin1String("FLOAT")) ||
            declared.contains(QLatin1String("DOUBLE")) || declared.contains(QLatin1String("REAL")) ||
            declared.contains(QLatin1String("BIGSERIAL")) || declared.contains(QLatin1String("SERIAL"))) {
            return true;
        }
        if (declared.contains(QLatin1String("CHAR")) || declared.contains(QLatin1String("TEXT")) ||
            declared.contains(QLatin1String("DATE")) || declared.contains(QLatin1String("TIME")) ||
            declared.contains(QLatin1String("BOOL"))) {
            return false;
        }
    }
    int checked = 0;
    int numericHits = 0;
    for (int r = 0; r < result.rows.size() && checked < 20; ++r) {
        const auto &row = result.rows.at(r);
        if (col >= row.size())
            continue;
        const auto &cell = row.at(col);
        if (!cell.isValid() || cell.isNull())
            continue;
        ++checked;
        switch (cell.userType()) {
        case QMetaType::SChar:
        case QMetaType::Short:
        case QMetaType::Int:
        case QMetaType::Long:
        case QMetaType::LongLong:
        case QMetaType::UChar:
        case QMetaType::UShort:
        case QMetaType::UInt:
        case QMetaType::ULong:
        case QMetaType::ULongLong:
        case QMetaType::Float:
        case QMetaType::Double:
            ++numericHits;
            break;
        case QMetaType::QString: {
            bool ok = false;
            const double val = cell.toString().trimmed().toDouble(&ok);
            if (ok && std::isfinite(val))
                ++numericHits;
            break;
        }
        default:
            break;
        }
    }
    return checked > 0 && numericHits == checked;
}

struct HitTarget {
    int pointIndex = -1;
    bool isBar = false;
    bool isPie = false;
    QRectF rect;
    QPointF center;
    double radius = 0.0;
    double startAngleDeg = 0.0; // clockwise from 12 o'clock, [0, 360)
    double spanAngleDeg = 0.0;
    QString tooltip;
};

struct YAxisRange {
    double minVal = 0.0;
    double maxVal = 1.0;
    int tickCount = 5;
};

YAxisRange computeYAxisRange(const quesail::ChartSeriesData &data, quesail::ChartKind kind) {
    if (data.points.isEmpty())
        return {0.0, 1.0, 5};
    double lo = data.minY;
    double hi = data.maxY;
    if (kind == quesail::ChartKind::Bar || kind == quesail::ChartKind::Area) {
        if (lo > 0.0)
            lo = 0.0;
        if (hi < 0.0)
            hi = 0.0;
    }
    if (lo == hi) {
        const double pad = lo == 0.0 ? 1.0 : std::abs(lo) * 0.2;
        lo -= (kind == quesail::ChartKind::Bar || kind == quesail::ChartKind::Area) && lo > 0.0 ? 0.0 : pad;
        hi += pad;
    } else {
        const double span = hi - lo;
        if (kind == quesail::ChartKind::Line || kind == quesail::ChartKind::Scatter) {
            lo -= span * 0.08;
            hi += span * 0.08;
        } else {
            if (hi > 0.0)
                hi += span * 0.08;
            if (lo < 0.0)
                lo -= span * 0.08;
        }
    }
    return {lo, hi, 5};
}

void paintChart(QPainter &painter, const QRectF &bounds,
                const quesail::ChartSeriesData &data, const quesail::ChartSpec &spec,
                const quesail::ui::ThemePalette &palette, int hoveredIndex,
                QVector<HitTarget> *hitTargets) {
    if (hitTargets)
        hitTargets->clear();

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    const QColor bgColor(palette.bgSurface);
    const QColor gridColor(palette.border);
    const QColor textPrimary(palette.textPrimary);
    const QColor textSecondary(palette.textSecondary);
    const QColor textMuted(palette.textMuted);
    const QColor accentColor(palette.accent);

    painter.fillRect(bounds, bgColor);

    QFont titleFont = painter.font();
    titleFont.setPointSizeF(std::max(10.0, titleFont.pointSizeF() + 1.5));
    titleFont.setWeight(QFont::DemiBold);

    QFont axisFont = painter.font();
    axisFont.setPointSizeF(std::max(9.0, axisFont.pointSizeF() - 0.5));

    const QString titleText = data.title.isEmpty() ? spec.title : data.title;
    if (!titleText.isEmpty()) {
        painter.setFont(titleFont);
        painter.setPen(textPrimary);
        const QRectF titleRect(bounds.left() + 20.0, bounds.top() + 10.0, bounds.width() - 180.0, 24.0);
        const QString elided = painter.fontMetrics().elidedText(titleText, Qt::ElideRight, int(titleRect.width()));
        painter.drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, elided);
    }

    if (data.truncated) {
        painter.setFont(axisFont);
        painter.setPen(textMuted);
        const QRectF noteRect(bounds.right() - 180.0, bounds.top() + 10.0, 160.0, 24.0);
        painter.drawText(noteRect, Qt::AlignRight | Qt::AlignVCenter, quesail::trText(QStringLiteral("已按 Top-N 截断")));
    }

    if (data.points.isEmpty()) {
        painter.setFont(titleFont);
        painter.setPen(textMuted);
        painter.drawText(bounds, Qt::AlignCenter, quesail::trText(QStringLiteral("暂无可绘制数据，请调整列映射或聚合方式")));
        painter.restore();
        return;
    }

    const auto &colors = seriesColors();

    if (spec.kind == quesail::ChartKind::Pie) {
        double total = 0.0;
        for (const auto &pt : data.points)
            total += std::max(0.0, pt.yValue);

        if (total <= 0.0) {
            painter.setFont(titleFont);
            painter.setPen(textMuted);
            painter.drawText(bounds, Qt::AlignCenter, quesail::trText(QStringLiteral("饼图需要正数值")));
            painter.restore();
            return;
        }

        const double legendW = std::min(240.0, bounds.width() * 0.36);
        const QRectF pieArea(bounds.left() + 20.0, bounds.top() + 44.0,
                             std::max(80.0, bounds.width() - legendW - 36.0),
                             std::max(80.0, bounds.height() - 60.0));
        const double radius = std::max(28.0, std::min(pieArea.width(), pieArea.height()) * 0.42);
        const QPointF center = pieArea.center();
        const QRectF circleRect(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0);

        double curStartClockDeg = 0.0; // clockwise from 12 o'clock
        int qtStartAngle = 90 * 16;    // Qt 0 deg is 3 o'clock, counter-clockwise

        for (int i = 0; i < data.points.size(); ++i) {
            const auto &pt = data.points.at(i);
            const double val = std::max(0.0, pt.yValue);
            if (val <= 0.0)
                continue;
            const double frac = val / total;
            const double sweepDeg = frac * 360.0;
            const int qtSpan = -static_cast<int>(std::round(sweepDeg * 16.0));
            const QColor sliceColor = colors.at(i % colors.size());

            QRectF sliceRect = circleRect;
            if (i == hoveredIndex) {
                const double midRad = (curStartClockDeg + sweepDeg * 0.5 - 90.0) * kPi / 180.0;
                sliceRect.translate(std::cos(midRad) * 6.0, std::sin(midRad) * 6.0);
            }

            painter.setPen(QPen(bgColor, 1.5));
            painter.setBrush(i == hoveredIndex ? sliceColor.lighter(112) : sliceColor);
            painter.drawPie(sliceRect, qtStartAngle, qtSpan);

            if (hitTargets) {
                HitTarget target;
                target.pointIndex = i;
                target.isPie = true;
                target.center = center;
                target.radius = radius + 8.0;
                target.startAngleDeg = curStartClockDeg;
                target.spanAngleDeg = sweepDeg;
                target.tooltip = QStringLiteral("%1\n%2: %3 (%4%)")
                                     .arg(pt.label, data.yLabel, formatExactValue(pt.yValue),
                                          QString::number(frac * 100.0, 'f', 1));
                hitTargets->push_back(std::move(target));
            }

            curStartClockDeg += sweepDeg;
            qtStartAngle += qtSpan;
        }

        // Legend on the right
        painter.setFont(axisFont);
        const double lx = bounds.right() - legendW - 8.0;
        double ly = bounds.top() + 54.0;
        const int maxItems = std::min<int>(static_cast<int>(data.points.size()),
                                           std::max(1, static_cast<int>((bounds.height() - 72.0) / 22.0)));
        for (int i = 0; i < maxItems; ++i) {
            const auto &pt = data.points.at(i);
            const double pct = std::max(0.0, pt.yValue) * 100.0 / total;
            const QColor swatch = colors.at(i % colors.size());
            painter.setPen(Qt::NoPen);
            painter.setBrush(swatch);
            painter.drawRoundedRect(QRectF(lx, ly + 3.0, 11.0, 11.0), 2.0, 2.0);

            painter.setPen(i == hoveredIndex ? textPrimary : textSecondary);
            const QString labelText = QStringLiteral("%1 (%2%)").arg(pt.label, QString::number(pct, 'f', 1));
            const QString elided = painter.fontMetrics().elidedText(labelText, Qt::ElideRight, int(legendW - 22.0));
            painter.drawText(QRectF(lx + 17.0, ly, legendW - 20.0, 18.0), Qt::AlignLeft | Qt::AlignVCenter, elided);
            ly += 22.0;
        }

        painter.restore();
        return;
    }

    // Cartesian area
    painter.setFont(axisFont);
    const YAxisRange yRange = computeYAxisRange(data, spec.kind);
    const double ySpan = std::max(1e-9, yRange.maxVal - yRange.minVal);

    int maxYTickWidth = 44;
    for (int t = 0; t <= yRange.tickCount; ++t) {
        const double val = yRange.minVal + (static_cast<double>(t) / yRange.tickCount) * ySpan;
        maxYTickWidth = std::max(maxYTickWidth, painter.fontMetrics().horizontalAdvance(formatNumber(val)) + 12);
    }

    const double padLeft = std::clamp(static_cast<double>(maxYTickWidth) + 12.0, 56.0, 110.0);
    const double padRight = 24.0;
    const double padTop = 52.0;
    const double padBottom = 52.0;
    const QRectF plot(bounds.left() + padLeft, bounds.top() + padTop,
                      std::max(60.0, bounds.width() - padLeft - padRight),
                      std::max(50.0, bounds.height() - padTop - padBottom));

    const auto yToPixel = [&](double y) {
        return plot.bottom() - ((y - yRange.minVal) / ySpan) * plot.height();
    };

    // Legend pill top-right (below title or next to Y label)
    if (!data.yLabel.isEmpty()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(accentColor);
        painter.drawRoundedRect(QRectF(plot.left(), bounds.top() + 34.0, 10.0, 10.0), 2.0, 2.0);
        painter.setPen(textSecondary);
        const QString legendText = painter.fontMetrics().elidedText(data.yLabel, Qt::ElideRight, int(plot.width() * 0.6));
        painter.drawText(QRectF(plot.left() + 15.0, bounds.top() + 30.0, plot.width() * 0.6, 18.0),
                         Qt::AlignLeft | Qt::AlignVCenter, legendText);
    }

    // Gridlines and Y ticks
    for (int t = 0; t <= yRange.tickCount; ++t) {
        const double frac = static_cast<double>(t) / yRange.tickCount;
        const double val = yRange.minVal + frac * ySpan;
        const double py = plot.bottom() - frac * plot.height();
        QPen gridPen(gridColor, 1.0);
        if (t > 0)
            gridPen.setStyle(Qt::DashLine);
        painter.setPen(gridPen);
        painter.drawLine(QPointF(plot.left(), py), QPointF(plot.right(), py));

        painter.setPen(textMuted);
        painter.drawText(QRectF(bounds.left() + 4.0, py - 9.0, padLeft - 12.0, 18.0),
                         Qt::AlignRight | Qt::AlignVCenter, formatNumber(val));
    }

    // Axes lines
    painter.setPen(QPen(gridColor, 1.2));
    painter.drawLine(plot.topLeft(), plot.bottomLeft());
    painter.drawLine(plot.bottomLeft(), plot.bottomRight());

    const int n = static_cast<int>(data.points.size());

    if (spec.kind == quesail::ChartKind::Bar) {
        const double slotW = plot.width() / std::max(1, n);
        const double barW = std::max(4.0, std::min(52.0, slotW * 0.62));
        const double baseY = std::clamp(yToPixel(0.0), plot.top(), plot.bottom());
        const int labelStep = std::max(1, static_cast<int>(std::ceil(static_cast<double>(n) / std::max(1.0, plot.width() / 76.0))));

        for (int i = 0; i < n; ++i) {
            const auto &pt = data.points.at(i);
            const double cx = plot.left() + (i + 0.5) * slotW;
            const double py = yToPixel(pt.yValue);
            const double topY = std::min(baseY, py);
            const double barH = std::max(2.0, std::abs(baseY - py));
            const QRectF barRect(cx - barW / 2.0, topY, barW, barH);

            painter.setPen(Qt::NoPen);
            painter.setBrush(i == hoveredIndex ? accentColor.lighter(118) : accentColor);
            painter.drawRoundedRect(barRect, 2.5, 2.5);

            if (i == hoveredIndex) {
                painter.setPen(QPen(textPrimary, 1.2));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(barRect, 2.5, 2.5);
            }

            if (hitTargets) {
                HitTarget target;
                target.pointIndex = i;
                target.isBar = true;
                target.rect = QRectF(cx - slotW / 2.0, plot.top(), slotW, plot.height());
                target.tooltip = QStringLiteral("%1\n%2: %3").arg(pt.label, data.yLabel, formatExactValue(pt.yValue));
                hitTargets->push_back(std::move(target));
            }

            if (i % labelStep == 0) {
                painter.setPen(textSecondary);
                const double labelW = std::max(48.0, slotW * labelStep - 4.0);
                const QString elided = painter.fontMetrics().elidedText(pt.label, Qt::ElideRight, int(labelW));
                painter.drawText(QRectF(cx - labelW / 2.0, plot.bottom() + 4.0, labelW, 20.0),
                                 Qt::AlignHCenter | Qt::AlignTop, elided);
            }
        }
    } else if (spec.kind == quesail::ChartKind::Scatter) {
        bool allNumericX = true;
        double minX = 0.0, maxX = std::max(1, n - 1);
        for (const auto &pt : data.points) {
            if (!pt.numericX) {
                allNumericX = false;
                break;
            }
        }
        if (allNumericX && !data.points.isEmpty()) {
            minX = data.points.first().xValue;
            maxX = data.points.first().xValue;
            for (const auto &pt : data.points) {
                minX = std::min(minX, pt.xValue);
                maxX = std::max(maxX, pt.xValue);
            }
            if (minX == maxX) {
                minX -= 1.0;
                maxX += 1.0;
            }
        }
        const double xSpan = std::max(1e-9, maxX - minX);

        for (int i = 0; i < n; ++i) {
            const auto &pt = data.points.at(i);
            const double xv = allNumericX ? pt.xValue : static_cast<double>(i);
            const double px = plot.left() + ((xv - minX) / xSpan) * plot.width();
            const double py = yToPixel(pt.yValue);
            const bool hovered = (i == hoveredIndex);

            QColor fill = accentColor;
            fill.setAlpha(hovered ? 245 : 210);
            painter.setPen(QPen(bgColor, hovered ? 2.0 : 1.2));
            painter.setBrush(fill);
            painter.drawEllipse(QPointF(px, py), hovered ? 7.0 : 5.0, hovered ? 7.0 : 5.0);

            if (hitTargets) {
                HitTarget target;
                target.pointIndex = i;
                target.center = QPointF(px, py);
                target.radius = 12.0;
                target.tooltip = QStringLiteral("%1: %2\n%3: %4")
                                     .arg(data.xLabel, pt.label, data.yLabel, formatExactValue(pt.yValue));
                hitTargets->push_back(std::move(target));
            }
        }

        const int xTicks = 5;
        painter.setPen(textSecondary);
        for (int t = 0; t <= xTicks; ++t) {
            const double frac = static_cast<double>(t) / xTicks;
            const double px = plot.left() + frac * plot.width();
            const QString tickLabel = allNumericX
                                          ? formatNumber(minX + frac * xSpan)
                                          : data.points.at(std::clamp(static_cast<int>(std::round(frac * (n - 1))), 0, n - 1)).label;
            const QString elided = painter.fontMetrics().elidedText(tickLabel, Qt::ElideRight, 72);
            painter.drawText(QRectF(px - 36.0, plot.bottom() + 4.0, 72.0, 20.0),
                             Qt::AlignHCenter | Qt::AlignTop, elided);
        }
    } else {
        // Line or Area
        QVector<QPointF> coords;
        coords.reserve(n);
        for (int i = 0; i < n; ++i) {
            const double px = n == 1 ? plot.center().x()
                                     : plot.left() + (static_cast<double>(i) / static_cast<double>(n - 1)) * plot.width();
            const double py = yToPixel(data.points.at(i).yValue);
            coords.push_back(QPointF(px, py));
        }

        if (spec.kind == quesail::ChartKind::Area && n >= 2) {
            const double baseY = std::clamp(yToPixel(0.0), plot.top(), plot.bottom());
            QPainterPath areaPath;
            areaPath.moveTo(coords.first().x(), baseY);
            for (const auto &pt : coords)
                areaPath.lineTo(pt);
            areaPath.lineTo(coords.last().x(), baseY);
            areaPath.closeSubpath();

            QColor topCol = accentColor;
            topCol.setAlpha(76);
            QColor botCol = accentColor;
            botCol.setAlpha(10);
            QLinearGradient grad(0.0, plot.top(), 0.0, baseY);
            grad.setColorAt(0.0, topCol);
            grad.setColorAt(1.0, botCol);
            painter.setPen(Qt::NoPen);
            painter.setBrush(grad);
            painter.drawPath(areaPath);
        }

        if (n >= 2) {
            painter.setPen(QPen(accentColor, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPolyline(coords.constData(), coords.size());
        }

        const int labelStep = std::max(1, static_cast<int>(std::ceil(static_cast<double>(n) / std::max(1.0, plot.width() / 78.0))));
        for (int i = 0; i < n; ++i) {
            const QPointF p = coords.at(i);
            const bool hovered = (i == hoveredIndex);
            if (hovered) {
                QPen guide(gridColor, 1.0, Qt::DashLine);
                painter.setPen(guide);
                painter.drawLine(QPointF(p.x(), plot.top()), QPointF(p.x(), plot.bottom()));
            }
            painter.setPen(QPen(accentColor, hovered ? 2.4 : 1.8));
            painter.setBrush(hovered ? accentColor : bgColor);
            painter.drawEllipse(p, hovered ? 5.5 : 3.6, hovered ? 5.5 : 3.6);

            if (hitTargets) {
                HitTarget target;
                target.pointIndex = i;
                target.center = p;
                target.radius = 12.0;
                target.tooltip = QStringLiteral("%1\n%2: %3")
                                     .arg(data.points.at(i).label, data.yLabel, formatExactValue(data.points.at(i).yValue));
                hitTargets->push_back(std::move(target));
            }

            if (i % labelStep == 0) {
                painter.setPen(textSecondary);
                const QString elided = painter.fontMetrics().elidedText(data.points.at(i).label, Qt::ElideRight, 72);
                painter.drawText(QRectF(p.x() - 36.0, plot.bottom() + 4.0, 72.0, 20.0),
                                 Qt::AlignHCenter | Qt::AlignTop, elided);
            }
        }
    }

    if (!data.xLabel.isEmpty()) {
        painter.setPen(textMuted);
        const QString xCaption = painter.fontMetrics().elidedText(data.xLabel, Qt::ElideRight, int(plot.width() * 0.7));
        painter.drawText(QRectF(plot.left(), bounds.bottom() - 22.0, plot.width(), 18.0),
                         Qt::AlignHCenter | Qt::AlignVCenter, xCaption);
    }

    painter.restore();
}

} // namespace

class ChartViewWidget::ChartCanvas final : public QWidget {
public:
    explicit ChartCanvas(QWidget *parent = nullptr) : QWidget(parent) {
        setMouseTracking(true);
        setMinimumSize(320, 220);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void setData(const quesail::ChartSeriesData &data, const quesail::ChartSpec &spec) {
        data_ = data;
        spec_ = spec;
        hoveredIndex_ = -1;
        hitTargets_.clear();
        QToolTip::hideText();
        update();
    }

    void clear() {
        data_ = {};
        hoveredIndex_ = -1;
        hitTargets_.clear();
        QToolTip::hideText();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());
        paintChart(painter, QRectF(rect()), data_, spec_, palette, hoveredIndex_, &hitTargets_);
    }

    void mouseMoveEvent(QMouseEvent *event) override {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPointF pos = event->position();
        const QPoint globalPos = event->globalPosition().toPoint();
#else
        const QPointF pos = event->localPos();
        const QPoint globalPos = event->globalPos();
#endif
        int found = -1;
        QString tip;

        // First check direct hit targets (bars, pie slices, points)
        double bestDist = 1e9;
        for (const auto &target : hitTargets_) {
            if (target.isBar) {
                if (target.rect.contains(pos)) {
                    found = target.pointIndex;
                    tip = target.tooltip;
                    break;
                }
            } else if (target.isPie) {
                const double dx = pos.x() - target.center.x();
                const double dy = pos.y() - target.center.y();
                const double dist = std::hypot(dx, dy);
                if (dist <= target.radius) {
                    // Angle clockwise from 12 o'clock: atan2(dx, -dy)
                    double deg = std::atan2(dx, -dy) * 180.0 / kPi;
                    if (deg < 0.0)
                        deg += 360.0;
                    if (deg >= target.startAngleDeg && deg <= target.startAngleDeg + target.spanAngleDeg) {
                        found = target.pointIndex;
                        tip = target.tooltip;
                        break;
                    }
                }
            } else {
                const double dist = std::hypot(pos.x() - target.center.x(), pos.y() - target.center.y());
                if (dist <= target.radius && dist < bestDist) {
                    bestDist = dist;
                    found = target.pointIndex;
                    tip = target.tooltip;
                }
            }
        }

        if (found != hoveredIndex_) {
            hoveredIndex_ = found;
            update();
        }
        if (found >= 0 && !tip.isEmpty()) {
            QToolTip::showText(globalPos, tip, this);
        } else {
            QToolTip::hideText();
        }
        QWidget::mouseMoveEvent(event);
    }

    void leaveEvent(QEvent *event) override {
        if (hoveredIndex_ != -1) {
            hoveredIndex_ = -1;
            update();
        }
        QToolTip::hideText();
        QWidget::leaveEvent(event);
    }

private:
    quesail::ChartSeriesData data_;
    quesail::ChartSpec spec_;
    QVector<HitTarget> hitTargets_;
    int hoveredIndex_ = -1;
};

ChartViewWidget::ChartViewWidget(QWidget *parent) : QWidget(parent) {
    setObjectName("chartViewWidget");

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *toolbar = new QWidget(this);
    toolbar->setObjectName("queryViewToolbar");
    toolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *row = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(row, 4, 4, 8);
    row->setSpacing(6);

    auto addFieldLabel = [&](const QString &text) {
        auto *lbl = new QLabel(text, toolbar);
        lbl->setObjectName("muted");
        row->addWidget(lbl);
    };

    addFieldLabel(QStringLiteral("类型"));
    chartKindSelect_ = new quesail::ui::Select(toolbar);
    chartKindSelect_->addItem(QStringLiteral("柱状图"), static_cast<int>(quesail::ChartKind::Bar));
    chartKindSelect_->addItem(QStringLiteral("折线图"), static_cast<int>(quesail::ChartKind::Line));
    chartKindSelect_->addItem(QStringLiteral("面积图"), static_cast<int>(quesail::ChartKind::Area));
    chartKindSelect_->addItem(QStringLiteral("饼图"), static_cast<int>(quesail::ChartKind::Pie));
    chartKindSelect_->addItem(QStringLiteral("散点图"), static_cast<int>(quesail::ChartKind::Scatter));
    row->addWidget(chartKindSelect_);

    addFieldLabel(QStringLiteral("X 轴"));
    xColumnSelect_ = new quesail::ui::Select(toolbar);
    xColumnSelect_->setMinimumWidth(110);
    row->addWidget(xColumnSelect_);

    addFieldLabel(QStringLiteral("Y 轴"));
    yColumnSelect_ = new quesail::ui::Select(toolbar);
    yColumnSelect_->setMinimumWidth(110);
    row->addWidget(yColumnSelect_);

    addFieldLabel(QStringLiteral("聚合"));
    aggregationSelect_ = new quesail::ui::Select(toolbar);
    aggregationSelect_->addItem(QStringLiteral("原始值"), static_cast<int>(quesail::ChartAggregation::Raw));
    aggregationSelect_->addItem(QStringLiteral("求和"), static_cast<int>(quesail::ChartAggregation::Sum));
    aggregationSelect_->addItem(QStringLiteral("计数"), static_cast<int>(quesail::ChartAggregation::Count));
    aggregationSelect_->addItem(QStringLiteral("均值"), static_cast<int>(quesail::ChartAggregation::Avg));
    aggregationSelect_->addItem(QStringLiteral("最小值"), static_cast<int>(quesail::ChartAggregation::Min));
    aggregationSelect_->addItem(QStringLiteral("最大值"), static_cast<int>(quesail::ChartAggregation::Max));
    aggregationSelect_->setCurrentIndex(1); // default Sum
    row->addWidget(aggregationSelect_);

    addFieldLabel(QStringLiteral("Top-N"));
    topNSpin_ = new quesail::ui::NumberInput(toolbar);
    topNSpin_->setRange(5, 100);
    topNSpin_->setValue(25);
    topNSpin_->setFixedWidth(68);
    row->addWidget(topNSpin_);

    row->addStretch(1);

    summaryLabel_ = new QLabel(toolbar);
    summaryLabel_->setObjectName("muted");
    row->addWidget(summaryLabel_);

    exportPngButton_ = new quesail::ui::Button(QStringLiteral("导出 PNG"), QStringLiteral("exportChartPng"),
                                               quesail::ui::QuickActionIcon::Export, toolbar);
    exportSvgButton_ = new quesail::ui::Button(QStringLiteral("导出 SVG"), QStringLiteral("exportChartSvg"),
                                               quesail::ui::QuickActionIcon::Export, toolbar);
    row->addWidget(exportPngButton_);
    row->addWidget(exportSvgButton_);

    root->addWidget(toolbar);

    canvas_ = new ChartCanvas(this);
    root->addWidget(canvas_, 1);

    connect(chartKindSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { rebuildSeries(); });
    connect(xColumnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { rebuildSeries(); });
    connect(yColumnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { rebuildSeries(); });
    connect(aggregationSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { rebuildSeries(); });
    connect(topNSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { rebuildSeries(); });
    connect(exportPngButton_, &QToolButton::clicked, this, [this] { exportPng(); });
    connect(exportSvgButton_, &QToolButton::clicked, this, [this] { exportSvg(); });

    updateExportState();
}

void ChartViewWidget::setResult(const quesail::QueryResult &result) {
    result_ = result;
    populateColumns();
    rebuildSeries();
}

void ChartViewWidget::clear() {
    result_ = {};
    series_ = {};
    {
        QSignalBlocker bx(xColumnSelect_);
        QSignalBlocker by(yColumnSelect_);
        xColumnSelect_->clear();
        yColumnSelect_->clear();
    }
    summaryLabel_->clear();
    canvas_->clear();
    updateExportState();
}

void ChartViewWidget::populateColumns() {
    QSignalBlocker bx(xColumnSelect_);
    QSignalBlocker by(yColumnSelect_);
    xColumnSelect_->clear();
    yColumnSelect_->clear();

    const int cols = result_.columns.size();
    for (int i = 0; i < cols; ++i) {
        const QString &name = result_.columns.at(i);
        xColumnSelect_->addItem(name, i);
        yColumnSelect_->addItem(name, i);
    }

    if (cols == 0)
        return;

    // Pick a numeric column as default Y, and a non-Y (ideally text/category) column as default X.
    int defaultY = -1;
    int defaultX = -1;
    for (int i = 0; i < cols; ++i) {
        const bool numeric = looksNumericColumn(result_, i);
        if (numeric && defaultY < 0)
            defaultY = i;
        if (!numeric && defaultX < 0)
            defaultX = i;
    }
    if (defaultX < 0)
        defaultX = 0;
    if (defaultY < 0)
        defaultY = cols > 1 ? (defaultX == 0 ? 1 : 0) : 0;
    if (defaultX == defaultY && cols > 1)
        defaultX = (defaultY == 0) ? 1 : 0;

    xColumnSelect_->setCurrentIndex(defaultX);
    yColumnSelect_->setCurrentIndex(defaultY);
}

quesail::ChartSpec ChartViewWidget::currentSpec() const {
    quesail::ChartSpec spec;
    spec.kind = static_cast<quesail::ChartKind>(chartKindSelect_->currentData().toInt());
    spec.aggregation = static_cast<quesail::ChartAggregation>(aggregationSelect_->currentData().toInt());
    spec.xColumn = xColumnSelect_->count() > 0 ? xColumnSelect_->currentData().toInt() : -1;
    spec.yColumn = yColumnSelect_->count() > 0 ? yColumnSelect_->currentData().toInt() : -1;
    spec.maxCategories = topNSpin_->value();
    return spec;
}

void ChartViewWidget::rebuildSeries() {
    const auto spec = currentSpec();
    series_ = quesail::buildChartSeries(result_, spec);
    canvas_->setData(series_, spec);
    if (series_.points.isEmpty()) {
        summaryLabel_->clear();
    } else {
        summaryLabel_->setText(series_.truncated
                                   ? quesail::trText(QStringLiteral("%1 项（已截断）")).arg(series_.points.size())
                                   : quesail::trText(QStringLiteral("%1 项")).arg(series_.points.size()));
    }
    updateExportState();
}

void ChartViewWidget::updateExportState() {
    const bool hasPoints = !series_.points.isEmpty();
    exportPngButton_->setEnabled(hasPoints);
    exportSvgButton_->setEnabled(hasPoints);
}

void ChartViewWidget::exportPng() {
    if (series_.points.isEmpty())
        return;

    quesail::ui::ExportContext ctx;
    ctx.connection = QStringLiteral("Quesail");
    ctx.database = QStringLiteral("chart");
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出图表 PNG"), ctx, QStringLiteral("chart"),
        QStringLiteral("PNG 图片 (*.png)"));
    if (path.isEmpty())
        return;

    const int logicalW = std::max(900, canvas_->width());
    const int logicalH = std::max(500, canvas_->height());
    constexpr int scale = 2;
    QImage image(logicalW * scale, logicalH * scale, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(scale);
    image.fill(Qt::white);

    QPainter painter(&image);
    const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    paintChart(painter, QRectF(0, 0, logicalW, logicalH), series_, currentSpec(), palette, -1, nullptr);
    painter.end();

    if (!image.save(path, "PNG")) {
        quesail::ui::MessageDialog::warning(
            this, QStringLiteral("导出 PNG 失败"),
            quesail::trText(QStringLiteral("无法写入图片文件：\n%1")).arg(path));
    }
}

void ChartViewWidget::exportSvg() {
    if (series_.points.isEmpty())
        return;

    quesail::ui::ExportContext ctx;
    ctx.connection = QStringLiteral("Quesail");
    ctx.database = QStringLiteral("chart");
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出图表 SVG"), ctx, QStringLiteral("chart"),
        QStringLiteral("SVG 矢量图 (*.svg)"));
    if (path.isEmpty())
        return;

    const int w = std::max(900, canvas_->width());
    const int h = std::max(500, canvas_->height());
    const QByteArray svg = quesail::renderChartSvg(series_, currentSpec(), w, h);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(svg) != svg.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(
            this, QStringLiteral("导出 SVG 失败"),
            quesail::trText(QStringLiteral("无法写入矢量文件：\n%1")).arg(file.errorString()));
    }
}
