#include "olap_ts_workbench_pane.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "nosql_specialized_dialogs.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "query_session_controller.hpp"
#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kOlapTabPartitions = 0;
constexpr int kOlapTabSlowQueries = 1;
constexpr int kOlapTabMerges = 2;
constexpr int kOlapTabReplicas = 3;

constexpr int kTsTabCatalog = 0;
constexpr int kTsTabSeries = 1;
constexpr int kTsTabStorage = 2;

QTableWidget *makeReadOnlyTable(const QStringList &headers, QWidget *parent = nullptr) {
    auto *table = new QTableWidget(0, headers.size(), parent);
    QStringList translated;
    translated.reserve(headers.size());
    for (const QString &h : headers)
        translated << quesail::trText(h);
    table->setHorizontalHeaderLabels(translated);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

QFrame *makeKpiCard(const QString &objectName, const QString &title, QLabel **valueOut, QWidget *parent = nullptr) {
    auto *card = new QFrame(parent);
    card->setObjectName(objectName);
    card->setProperty("olapStatCard", true);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 8, 12, 8);
    layout->setSpacing(3);
    auto *titleLbl = new QLabel(quesail::trText(title), card);
    titleLbl->setProperty("olapCardTitle", true);
    auto *valueLbl = new QLabel(QStringLiteral("-"), card);
    valueLbl->setProperty("olapCardValue", true);
    valueLbl->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(valueLbl, 4, true);
    layout->addWidget(titleLbl);
    layout->addWidget(valueLbl);
    *valueOut = valueLbl;
    return card;
}

SqlEditor *makeSqlEditor(quesail::DatabaseKind driver, bool readOnly, QWidget *parent = nullptr) {
    auto *editor = new SqlEditor(parent);
    editor->setDiagnosticContext(driver);
    editor->setReadOnly(readOnly);
    return editor;
}

QString compactSqlPreview(const QString &sql, int maxLen = 160) {
    QString s = sql;
    s.replace(QLatin1Char('\r'), QLatin1Char(' '));
    s.replace(QLatin1Char('\n'), QLatin1Char(' '));
    s = s.simplified();
    if (s.size() > maxLen)
        return s.left(maxLen) + QStringLiteral("...");
    return s;
}

QString formatAxisValue(double v) {
    if (!std::isfinite(v))
        return QStringLiteral("0");
    const double av = std::abs(v);
    if (av == 0.0)
        return QStringLiteral("0");
    if (av >= 1e9)
        return QString::number(v / 1e9, 'f', 1) + QLatin1Char('B');
    if (av >= 1e6)
        return QString::number(v / 1e6, 'f', 1) + QLatin1Char('M');
    if (av >= 1e4)
        return QString::number(v / 1e3, 'f', 1) + QLatin1Char('K');
    if (std::abs(v - std::round(v)) < 1e-6 && av < 1e12)
        return QString::number(static_cast<qlonglong>(std::llround(v)));
    QString s = QString::number(v, 'f', 2);
    while (s.contains(QLatin1Char('.')) && s.endsWith(QLatin1Char('0')))
        s.chop(1);
    if (s.endsWith(QLatin1Char('.')))
        s.chop(1);
    return s;
}

QVector<QColor> chartSeriesPalette(const quesail::ThemeSpec &spec) {
    return {
        QColor(spec.colors.accent),
        QColor(spec.colors.success),
        QColor(spec.colors.warning),
        QColor(spec.colors.danger),
        QColor(spec.editor.identifierSchema),
        QColor(spec.editor.functionName),
        QColor(spec.editor.stringLiteral),
        QColor(spec.editor.keyword),
        QColor(spec.editor.identifierAlias),
        QColor(spec.editor.variableName)
    };
}

bool looksNumericTypeName(const QString &typeName) {
    const QString u = typeName.trimmed().toUpper();
    if (u.isEmpty())
        return false;
    return u.contains(QLatin1String("INT")) || u.contains(QLatin1String("FLOAT")) ||
           u.contains(QLatin1String("DOUBLE")) || u.contains(QLatin1String("DEC")) ||
           u.contains(QLatin1String("NUM")) || u.contains(QLatin1String("REAL")) ||
           u == QLatin1String("SHORT") || u == QLatin1String("LONG") ||
           u == QLatin1String("BYTE");
}

} // namespace

TimeSeriesChartWidget::TimeSeriesChartWidget(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("tsChartWidget"));
    setMinimumHeight(240);
    setMouseTracking(true);
    bindThemeRefresh(this, [this] { refreshTheme(); });
}

void TimeSeriesChartWidget::setPlotData(const quesail::TimeSeriesPlotData &data) {
    plotData_ = data;
    hovering_ = false;
    hoveredIndex_ = -1;
    hoveredTooltip_.clear();
    update();
}

void TimeSeriesChartWidget::clear() {
    plotData_ = quesail::TimeSeriesPlotData{};
    hovering_ = false;
    hoveredIndex_ = -1;
    hoveredTooltip_.clear();
    update();
}

void TimeSeriesChartWidget::refreshTheme() {
    update();
}

QRectF TimeSeriesChartWidget::plotRectForSize(const QSize &sz) const {
    return QRectF(66.0, 36.0, qMax(20.0, sz.width() - 88.0), qMax(20.0, sz.height() - 72.0));
}

void TimeSeriesChartWidget::updateHoverAt(const QPointF &pos) {
    const QRectF plot = plotRectForSize(size());
    if (!plot.contains(pos) || plotData_.series.isEmpty()) {
        if (hovering_ || hoveredIndex_ != -1) {
            hovering_ = false;
            hoveredIndex_ = -1;
            hoveredTooltip_.clear();
            update();
        }
        return;
    }

    const qint64 minTs = plotData_.minTimestampMs;
    const qint64 maxTs = plotData_.maxTimestampMs;
    const qint64 tsSpan = maxTs - minTs;

    double bestDist = 1e18;
    int bestPointIdx = -1;
    qint64 bestTs = minTs;
    QString bestLabel;

    for (const auto &s : plotData_.series) {
        for (int i = 0; i < s.points.size(); ++i) {
            const auto &pt = s.points.at(i);
            const qreal px = tsSpan > 0
                ? plot.left() + (static_cast<double>(pt.timestampMs - minTs) / static_cast<double>(tsSpan)) * plot.width()
                : (s.points.size() > 1 ? plot.left() + (static_cast<double>(i) / static_cast<double>(s.points.size() - 1)) * plot.width() : plot.center().x());
            const double d = std::abs(px - pos.x());
            if (d < bestDist) {
                bestDist = d;
                bestPointIdx = i;
                bestTs = pt.timestampMs;
                bestLabel = pt.label;
            }
        }
    }

    hovering_ = bestPointIdx >= 0;
    hoverPos_ = pos;
    hoveredIndex_ = bestPointIdx;

    if (hovering_) {
        QStringList lines;
        lines << bestLabel;
        for (const auto &s : plotData_.series) {
            if (s.points.isEmpty())
                continue;
            int nearestIdx = 0;
            qint64 nearestDelta = std::numeric_limits<qint64>::max();
            for (int i = 0; i < s.points.size(); ++i) {
                const qint64 delta = std::abs(s.points.at(i).timestampMs - bestTs);
                if (delta < nearestDelta) {
                    nearestDelta = delta;
                    nearestIdx = i;
                }
            }
            lines << QStringLiteral("%1: %2").arg(s.name, formatAxisValue(s.points.at(nearestIdx).value));
        }
        hoveredTooltip_ = lines.join(QLatin1Char('\n'));
    } else {
        hoveredTooltip_.clear();
    }
    update();
}

void TimeSeriesChartWidget::mouseMoveEvent(QMouseEvent *event) {
    if (!event)
        return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    updateHoverAt(event->position());
#else
    updateHoverAt(event->localPos());
#endif
    QWidget::mouseMoveEvent(event);
}

void TimeSeriesChartWidget::leaveEvent(QEvent *event) {
    hovering_ = false;
    hoveredIndex_ = -1;
    hoveredTooltip_.clear();
    update();
    QWidget::leaveEvent(event);
}

void TimeSeriesChartWidget::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;

    const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(QColor(c.borderSubtle), 1.0));
    painter.setBrush(QColor(c.bgSurface));
    painter.drawRoundedRect(frameRect, 3.0, 3.0);

    const QRectF plot = plotRectForSize(size());
    if (plot.width() <= 20.0 || plot.height() <= 20.0)
        return;

    if (plotData_.series.isEmpty()) {
        painter.setPen(QColor(c.textMuted));
        const QString emptyText = quesail::trText(QStringLiteral("暂无趋势数据，请选择测点并运行时间窗聚合查询"));
        painter.drawText(rect(), Qt::AlignCenter, emptyText);
        return;
    }

    const QVector<QColor> palette = chartSeriesPalette(spec);

    // Legend strip
    const QFont legendFont = quesail::ui::adjustedFont(painter.font(), -1.0, 9.0); painter.setFont(legendFont);
    qreal lx = plot.left();
    const qreal ly = 12.0;
    for (int sIdx = 0; sIdx < plotData_.series.size(); ++sIdx) {
        const auto &series = plotData_.series.at(sIdx);
        const QColor col = palette.at(sIdx % palette.size());
        const int textW = painter.fontMetrics().horizontalAdvance(series.name) + 6;
        if (lx + 16.0 + textW > width() - 12.0)
            break;
        painter.setPen(Qt::NoPen);
        painter.setBrush(col);
        painter.drawRoundedRect(QRectF(lx, ly + 3.0, 10.0, 4.0), 2.0, 2.0);
        painter.setPen(QColor(c.textPrimary));
        painter.drawText(QRectF(lx + 14.0, ly - 3.0, textW, 18.0), Qt::AlignLeft | Qt::AlignVCenter, series.name);
        lx += 14.0 + textW + 12.0;
    }

    // Y range
    double minVal = plotData_.globalMinValue;
    double maxVal = plotData_.globalMaxValue;
    if (!std::isfinite(minVal) || !std::isfinite(maxVal)) {
        minVal = 0.0;
        maxVal = 1.0;
    }
    if (std::abs(maxVal - minVal) < 1e-12) {
        const double pad = std::abs(maxVal) > 1e-6 ? std::abs(maxVal) * 0.1 : 1.0;
        minVal -= pad;
        maxVal += pad;
    } else {
        const double pad = (maxVal - minVal) * 0.08;
        minVal -= pad;
        maxVal += pad;
    }
    const double valSpan = maxVal - minVal;

    const qint64 minTs = plotData_.minTimestampMs;
    const qint64 maxTs = plotData_.maxTimestampMs;
    const qint64 tsSpan = maxTs - minTs;

    // Grid & Y ticks
    constexpr int kYTicks = 4;
    painter.setFont(legendFont);
    for (int t = 0; t <= kYTicks; ++t) {
        const double frac = static_cast<double>(t) / static_cast<double>(kYTicks);
        const qreal y = plot.bottom() - frac * plot.height();
        painter.setPen(QPen(QColor(c.borderSubtle), 1.0, t == 0 ? Qt::SolidLine : Qt::DashLine));
        painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));

        const double v = minVal + frac * valSpan;
        painter.setPen(QColor(c.textMuted));
        painter.drawText(QRectF(4.0, y - 9.0, plot.left() - 10.0, 18.0),
                         Qt::AlignRight | Qt::AlignVCenter,
                         formatAxisValue(v));
    }

    // Y axis & X ticks
    painter.setPen(QPen(QColor(c.border), 1.0));
    painter.drawLine(QPointF(plot.left(), plot.top()), QPointF(plot.left(), plot.bottom()));

    const auto &refSeries = plotData_.series.first();
    const int refCount = refSeries.points.size();
    if (refCount > 0) {
        const int xTickCount = qMin(5, refCount);
        for (int i = 0; i < xTickCount; ++i) {
            const int ptIdx = xTickCount == 1
                ? 0
                : static_cast<int>(std::llround(static_cast<double>(i) * (refCount - 1) / (xTickCount - 1)));
            const auto &pt = refSeries.points.at(ptIdx);
            const qreal x = tsSpan > 0
                ? plot.left() + (static_cast<double>(pt.timestampMs - minTs) / static_cast<double>(tsSpan)) * plot.width()
                : (refCount > 1 ? plot.left() + (static_cast<double>(ptIdx) / static_cast<double>(refCount - 1)) * plot.width() : plot.center().x());
            painter.setPen(QPen(QColor(c.borderSubtle), 1.0, Qt::DotLine));
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));

            QString shortLbl = pt.label;
            if (shortLbl.size() > 16)
                shortLbl = shortLbl.mid(5, 11); // MM-dd HH:mm
            painter.setPen(QColor(c.textMuted));
            const int align = (i == 0) ? Qt::AlignLeft : (i == xTickCount - 1 ? Qt::AlignRight : Qt::AlignHCenter);
            const qreal lblX = (i == 0) ? x : (i == xTickCount - 1 ? x - 110.0 : x - 55.0);
            painter.drawText(QRectF(lblX, plot.bottom() + 6.0, 110.0, 18.0),
                             align | Qt::AlignVCenter, shortLbl);
        }
    }

    // Draw series lines
    const bool singleSeries = plotData_.series.size() == 1;
    for (int sIdx = 0; sIdx < plotData_.series.size(); ++sIdx) {
        const auto &s = plotData_.series.at(sIdx);
        if (s.points.isEmpty())
            continue;
        const QColor col = palette.at(sIdx % palette.size());
        QPainterPath linePath;
        QPainterPath areaPath;
        QVector<QPointF> screenPts;
        screenPts.reserve(s.points.size());

        for (int i = 0; i < s.points.size(); ++i) {
            const auto &pt = s.points.at(i);
            const qreal x = tsSpan > 0
                ? plot.left() + (static_cast<double>(pt.timestampMs - minTs) / static_cast<double>(tsSpan)) * plot.width()
                : (s.points.size() > 1 ? plot.left() + (static_cast<double>(i) / static_cast<double>(s.points.size() - 1)) * plot.width() : plot.center().x());
            const qreal y = plot.bottom() - ((pt.value - minVal) / valSpan) * plot.height();
            const QPointF p(x, qBound(plot.top(), y, plot.bottom()));
            screenPts.append(p);
            if (i == 0) {
                linePath.moveTo(p);
                areaPath.moveTo(p.x(), plot.bottom());
                areaPath.lineTo(p);
            } else {
                linePath.lineTo(p);
                areaPath.lineTo(p);
            }
        }

        if (singleSeries && screenPts.size() > 1) {
            areaPath.lineTo(screenPts.last().x(), plot.bottom());
            areaPath.closeSubpath();
            QColor fill = col;
            fill.setAlpha(30);
            painter.setPen(Qt::NoPen);
            painter.setBrush(fill);
            painter.drawPath(areaPath);
        }

        painter.setPen(QPen(col, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(linePath);

        if (screenPts.size() <= 60) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(col);
            for (const QPointF &pt : std::as_const(screenPts))
                painter.drawEllipse(pt, 2.5, 2.5);
        }
    }

    // Hover crosshair & tooltip
    if (hovering_ && hoveredIndex_ >= 0 && !hoveredTooltip_.isEmpty()) {
        qint64 anchorTs = minTs;
        if (hoveredIndex_ < refSeries.points.size())
            anchorTs = refSeries.points.at(hoveredIndex_).timestampMs;
        const qreal crossX = tsSpan > 0
            ? plot.left() + (static_cast<double>(anchorTs - minTs) / static_cast<double>(tsSpan)) * plot.width()
            : hoverPos_.x();

        painter.setPen(QPen(QColor(c.textSecondary), 1.0, Qt::DashLine));
        painter.drawLine(QPointF(crossX, plot.top()), QPointF(crossX, plot.bottom()));

        for (int sIdx = 0; sIdx < plotData_.series.size(); ++sIdx) {
            const auto &s = plotData_.series.at(sIdx);
            if (s.points.isEmpty())
                continue;
            int nearestIdx = 0;
            qint64 nearestDelta = std::numeric_limits<qint64>::max();
            for (int i = 0; i < s.points.size(); ++i) {
                const qint64 d = std::abs(s.points.at(i).timestampMs - anchorTs);
                if (d < nearestDelta) {
                    nearestDelta = d;
                    nearestIdx = i;
                }
            }
            const auto &pt = s.points.at(nearestIdx);
            const qreal px = tsSpan > 0
                ? plot.left() + (static_cast<double>(pt.timestampMs - minTs) / static_cast<double>(tsSpan)) * plot.width()
                : crossX;
            const qreal py = qBound(plot.top(),
                                    plot.bottom() - ((pt.value - minVal) / valSpan) * plot.height(),
                                    plot.bottom());
            const QColor col = palette.at(sIdx % palette.size());
            painter.setPen(QPen(QColor(c.bgSurface), 1.5));
            painter.setBrush(col);
            painter.drawEllipse(QPointF(px, py), 4.0, 4.0);
        }

        const QRect textBounds = painter.fontMetrics().boundingRect(
            QRect(0, 0, 260, 220), Qt::AlignLeft | Qt::TextWordWrap, hoveredTooltip_);
        const QSize boxSize(textBounds.width() + 18, textBounds.height() + 12);
        qreal bx = crossX + 12.0;
        if (bx + boxSize.width() > plot.right())
            bx = crossX - 12.0 - boxSize.width();
        bx = qMax(plot.left() + 4.0, bx);
        qreal by = qBound(plot.top() + 4.0, hoverPos_.y() - boxSize.height() * 0.5,
                          qMax(plot.top() + 4.0, plot.bottom() - boxSize.height() - 4.0));
        const QRectF tipRect(bx, by, boxSize.width(), boxSize.height());

        painter.setPen(QPen(QColor(c.border), 1.0));
        painter.setBrush(QColor(c.menuPopupBg));
        painter.drawRoundedRect(tipRect, 5.0, 5.0);
        painter.setPen(QColor(c.textPrimary));
        painter.drawText(tipRect.adjusted(9.0, 6.0, -9.0, -6.0), Qt::AlignLeft | Qt::AlignVCenter, hoveredTooltip_);
    }
}

OlapTsWorkbenchPane::OlapTsWorkbenchPane(const quesail::ConnectionProfile &profile,
                                         quesail::QueryService &service,
                                         ResolveProfile resolveProfile,
                                         std::function<void(const QString &database, const QString &sql)> openQueryDraft,
                                         QWidget *parent)
    : WorkspacePane(parent),
      service_(&service),
      resolveProfile_(std::move(resolveProfile)),
      openQueryDraft_(std::move(openQueryDraft)),
      sessionId_(QuerySessionController::createLocalResultSessionId()),
      driver_(profile.driver),
      mode_(quesail::olapTsWorkbenchMode(profile.driver)),
      iotdbTable_(profile.iotdbTable),
      readOnly_(profile.readOnly),
      connectionName_(profile.name),
      activeDatabase_(profile.database) {
    profileId = profile.id;
    database = profile.database;
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("olapTsWorkbenchPane"));

    setupUi();

    connect(service_, &quesail::QueryService::completed,
            this, &OlapTsWorkbenchPane::handleOutcome);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    updateControls();
}

OlapTsWorkbenchPane::~OlapTsWorkbenchPane() {
    queue_.clear();
    activeTask_.reset();
    ++requestGeneration_;
}

void OlapTsWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *header = new QHBoxLayout;
    compactToolbarRow(header, 0, 0, 0);

    titleLabel_ = new QLabel(connectionName_, this);
    titleLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(titleLabel_, 1, true);
    header->addWidget(titleLabel_);

    const QString driverLabel = quesail::databaseKindName(driver_);
    modeBadge_ = new QLabel(
        mode_ == quesail::OlapTsWorkbenchMode::TimeSeries
            ? quesail::trText(QStringLiteral("%1 · 时序洞察")).arg(driverLabel)
            : quesail::trText(QStringLiteral("%1 · OLAP 分析")).arg(driverLabel),
        this);
    modeBadge_->setObjectName(QStringLiteral("olapModeBadge"));
    header->addWidget(modeBadge_);

    readOnlyBadge_ = new QLabel(quesail::trText(QStringLiteral("只读连接")), this);
    readOnlyBadge_->setObjectName(QStringLiteral("olapReadOnlyBadge"));
    readOnlyBadge_->setVisible(readOnly_);
    header->addWidget(readOnlyBadge_);

    header->addStretch(1);

    openQueryBtn_ = new Button(QStringLiteral("打开 SQL 查询"), QStringLiteral("olapWorkbenchOpenQuery"), Icon::Query, this);
    connect(openQueryBtn_, &QToolButton::clicked, this, [this] {
        if (!openQueryDraft_)
            return;
        QString db = activeDatabase_;
        QString sql;
        if (mode_ == quesail::OlapTsWorkbenchMode::TimeSeries) {
            if (tsDbSelect_ && !tsDbSelect_->currentText().trimmed().isEmpty())
                db = tsDbSelect_->currentText().trimmed();
            if (tsSqlEditor_)
                sql = tsSqlEditor_->toPlainText().trimmed();
            if (sql.isEmpty())
                sql = quesail::buildTimeSeriesStorageSql(driver_, db, iotdbTable_);
        } else {
            if (olapDbSelect_ && !olapDbSelect_->currentText().trimmed().isEmpty())
                db = olapDbSelect_->currentText().trimmed();
            if (slowSqlPreview_ && !slowSqlPreview_->toPlainText().trimmed().isEmpty())
                sql = slowSqlPreview_->toPlainText().trimmed();
            else
                sql = quesail::buildOlapTablesSql(driver_, db);
        }
        openQueryDraft_(db, sql);
    });
    header->addWidget(openQueryBtn_);

    if (mode_ == quesail::OlapTsWorkbenchMode::TimeSeries) {
        auto *ovBtn = new Button(QStringLiteral("叠加与保留策略"), QStringLiteral("tsOpenOverlayDialogBtn"), Icon::Bi, this);
        connect(ovBtn, &QToolButton::clicked, this, &OlapTsWorkbenchPane::openTsOverlayDialog);
        header->addWidget(ovBtn);
    }
    refreshTabBtn_ = new Button(QStringLiteral("刷新当前页"), QStringLiteral("olapWorkbenchRefresh"), Icon::Refresh, this);
    connect(refreshTabBtn_, &QToolButton::clicked, this, &OlapTsWorkbenchPane::refreshCurrentTab);
    header->addWidget(refreshTabBtn_);

    root->addLayout(header);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("olapTsWorkbenchTabs"));
    if (mode_ == quesail::OlapTsWorkbenchMode::OlapAnalytics) {
        tabs_->addTab(buildOlapPartitionsTab(), quesail::trText(QStringLiteral("分区与压缩")));
        tabs_->addTab(buildOlapSlowQueriesTab(), quesail::trText(QStringLiteral("慢查询与内存")));
        tabs_->addTab(buildOlapMergesTab(), quesail::trText(QStringLiteral("合并与变更")));
        tabs_->addTab(buildOlapReplicasTab(), quesail::trText(QStringLiteral("副本与拓扑")));
    } else {
        tabs_->addTab(buildTsCatalogTab(), quesail::trText(QStringLiteral("超级表与测点树")));
        tabs_->addTab(buildTsSeriesTab(), quesail::trText(QStringLiteral("时间窗与趋势图")));
        tabs_->addTab(buildTsStorageTab(), quesail::trText(QStringLiteral("存储与压缩概览")));
    }
    root->addWidget(tabs_, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("olapWorkbenchStatus"));
    root->addWidget(statusLabel_);

    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        loadInitialForTab(index);
    });
}

QWidget *OlapTsWorkbenchPane::buildOlapPartitionsTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);

    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("数据库"))));
    olapDbSelect_ = new Select;
    olapDbSelect_->setObjectName(QStringLiteral("olapDbSelect"));
    olapDbSelect_->setEditable(true);
    olapDbSelect_->setMinimumWidth(160);
    if (!activeDatabase_.isEmpty())
        olapDbSelect_->addItem(activeDatabase_, activeDatabase_);
    bar->addWidget(olapDbSelect_);

    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("表名"))));
    olapTableSelect_ = new Select;
    olapTableSelect_->setObjectName(QStringLiteral("olapTableSelect"));
    olapTableSelect_->setEditable(true);
    olapTableSelect_->setMinimumWidth(180);
    olapTableSelect_->addItem(quesail::trText(QStringLiteral("全部表")), QString());
    bar->addWidget(olapTableSelect_);

    olapPartFilterInput_ = new TextInput;
    olapPartFilterInput_->setObjectName(QStringLiteral("olapPartitionFilterInput"));
    olapPartFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("按表名或分区名称过滤")));
    bar->addWidget(olapPartFilterInput_, 1);

    olapActiveOnlyCheck_ = new CheckBox(quesail::trText(QStringLiteral("仅活跃分片")), this);
    olapActiveOnlyCheck_->setObjectName(QStringLiteral("olapActiveOnlyCheck"));
    olapActiveOnlyCheck_->setChecked(true);
    bar->addWidget(olapActiveOnlyCheck_);
    olapActiveOnlyCheck_->setVisible(driver_ == quesail::DatabaseKind::ClickHouse);

    olapPartRefreshBtn_ = new Button(QStringLiteral("加载分区"), QStringLiteral("olapLoadPartitionsBtn"), Icon::Refresh);
    bar->addWidget(olapPartRefreshBtn_);
    layout->addLayout(bar);

    auto *cardsRow = new QHBoxLayout;
    cardsRow->addWidget(makeKpiCard(QStringLiteral("olapCardPartCount"), QStringLiteral("分区 / 项数"), &cardPartCountVal_));
    cardsRow->addWidget(makeKpiCard(QStringLiteral("olapCardPartRows"), QStringLiteral("总行数"), &cardPartRowsVal_));
    cardsRow->addWidget(makeKpiCard(QStringLiteral("olapCardPartUncomp"), QStringLiteral("原始大小"), &cardPartUncompressedVal_));
    cardsRow->addWidget(makeKpiCard(QStringLiteral("olapCardPartComp"), QStringLiteral("存储大小"), &cardPartCompressedVal_));
    cardsRow->addWidget(makeKpiCard(QStringLiteral("olapCardPartRatio"), QStringLiteral("平均压缩比"), &cardPartRatioVal_));
    layout->addLayout(cardsRow);

    olapPartitionsTable_ = makeReadOnlyTable({
        QStringLiteral("数据库"), QStringLiteral("表名"), QStringLiteral("分区"),
        QStringLiteral("分片 / 副本"), QStringLiteral("行数"), QStringLiteral("原始大小"),
        QStringLiteral("压缩大小"), QStringLiteral("压缩比"), QStringLiteral("状态")
    });
    olapPartitionsTable_->setObjectName(QStringLiteral("olapPartitionsTable"));
    layout->addWidget(olapPartitionsTable_, 1);

    connect(olapDbSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (syncingOlapSelectors_)
            return;
        activeDatabase_ = olapDbSelect_->currentText().trimmed();
        loadOlapTables(activeDatabase_);
        loadOlapPartitions();
    });
    connect(olapTableSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (syncingOlapSelectors_)
            return;
        activeTable_ = olapTableSelect_->currentData().isValid() && olapTableSelect_->currentData().toString().isEmpty()
            ? QString()
            : olapTableSelect_->currentText().trimmed();
        loadOlapPartitions();
    });
    connect(olapPartFilterInput_, &QLineEdit::textChanged, this, &OlapTsWorkbenchPane::renderOlapPartitions);
    connect(olapActiveOnlyCheck_, &QCheckBox::toggled, this, &OlapTsWorkbenchPane::loadOlapPartitions);
    connect(olapPartRefreshBtn_, &QToolButton::clicked, this, &OlapTsWorkbenchPane::loadOlapPartitions);

    return page;
}

QWidget *OlapTsWorkbenchPane::buildOlapSlowQueriesTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("时间窗口"))));
    slowWindowSelect_ = new Select;
    slowWindowSelect_->setObjectName(QStringLiteral("olapSlowWindowSelect"));
    slowWindowSelect_->addItem(quesail::trText(QStringLiteral("最近 15 分钟")), 15);
    slowWindowSelect_->addItem(quesail::trText(QStringLiteral("最近 1 小时")), 60);
    slowWindowSelect_->addItem(quesail::trText(QStringLiteral("最近 6 小时")), 360);
    slowWindowSelect_->addItem(quesail::trText(QStringLiteral("最近 24 小时")), 1440);
    slowWindowSelect_->addItem(quesail::trText(QStringLiteral("最近 7 天")), 10080);
    slowWindowSelect_->setCurrentIndex(1);
    bar->addWidget(slowWindowSelect_);

    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("最小耗时 (ms)"))));
    slowMinMsInput_ = new NumberInput;
    slowMinMsInput_->setObjectName(QStringLiteral("olapSlowMinMsInput"));
    slowMinMsInput_->setRange(0, 3600000);
    slowMinMsInput_->setSingleStep(100);
    slowMinMsInput_->setValue(100);
    bar->addWidget(slowMinMsInput_);

    slowFilterInput_ = new TextInput;
    slowFilterInput_->setObjectName(QStringLiteral("olapSlowFilterInput"));
    slowFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("过滤用户或 SQL 关键字")));
    bar->addWidget(slowFilterInput_, 1);

    slowRefreshBtn_ = new Button(QStringLiteral("查询慢日志"), QStringLiteral("olapSlowRefreshBtn"), Icon::Search);
    bar->addWidget(slowRefreshBtn_);
    layout->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Vertical);
    slowQueriesTable_ = makeReadOnlyTable({
        QStringLiteral("时间"), QStringLiteral("耗时 (ms)"), QStringLiteral("内存占用"),
        QStringLiteral("读取行数"), QStringLiteral("读取字节"), QStringLiteral("用户"),
        QStringLiteral("状态"), QStringLiteral("SQL 摘要")
    });
    slowQueriesTable_->setObjectName(QStringLiteral("olapSlowQueriesTable"));
    splitter->addWidget(slowQueriesTable_);

    auto *detailPane = new QWidget;
    auto *detailLayout = new QVBoxLayout(detailPane);
    detailLayout->setContentsMargins(0, 4, 0, 0);
    detailLayout->setSpacing(4);
    auto *detailBar = new QHBoxLayout;
    compactToolbarRow(detailBar, 0, 0, 0);
    detailBar->addWidget(new QLabel(quesail::trText(QStringLiteral("SQL 详情"))));
    detailBar->addStretch(1);
    slowCopySqlBtn_ = new Button(QStringLiteral("复制 SQL"), QStringLiteral("olapSlowCopyBtn"), Icon::Copy);
    slowOpenQueryBtn_ = new Button(QStringLiteral("在查询页打开"), QStringLiteral("olapSlowOpenQueryBtn"), Icon::Query);
    detailBar->addWidget(slowCopySqlBtn_);
    detailBar->addWidget(slowOpenQueryBtn_);
    detailLayout->addLayout(detailBar);

    slowSqlPreview_ = makeSqlEditor(driver_, true);
    slowSqlPreview_->setObjectName(QStringLiteral("olapSlowSqlPreview"));
    detailLayout->addWidget(slowSqlPreview_, 1);

    splitter->addWidget(detailPane);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter, 1);

    connect(slowRefreshBtn_, &QToolButton::clicked, this, &OlapTsWorkbenchPane::loadOlapSlowQueries);
    connect(slowFilterInput_, &QLineEdit::textChanged, this, &OlapTsWorkbenchPane::renderOlapSlowQueries);
    connect(slowQueriesTable_, &QTableWidget::itemSelectionChanged,
            this, &OlapTsWorkbenchPane::showSelectedSlowQueryDetail);
    connect(slowCopySqlBtn_, &QToolButton::clicked, this, [this] {
        const QString sql = slowSqlPreview_->toPlainText();
        if (sql.isEmpty())
            return;
        if (auto *clip = QApplication::clipboard())
            clip->setText(sql);
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制 SQL 到剪贴板")));
    });
    connect(slowOpenQueryBtn_, &QToolButton::clicked, this, [this] {
        const QString sql = slowSqlPreview_->toPlainText().trimmed();
        if (!sql.isEmpty() && openQueryDraft_)
            openQueryDraft_(activeDatabase_, sql);
    });

    return page;
}

QWidget *OlapTsWorkbenchPane::buildOlapMergesTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    mergesOnlyActiveCheck_ = new CheckBox(quesail::trText(QStringLiteral("仅显示未完成任务")));
    mergesOnlyActiveCheck_->setObjectName(QStringLiteral("olapMergesOnlyActive"));
    mergesOnlyActiveCheck_->setChecked(true);
    mergesRefreshBtn_ = new Button(QStringLiteral("刷新合并与变更"), QStringLiteral("olapMergesRefreshBtn"), Icon::Refresh);
    bar->addWidget(mergesOnlyActiveCheck_);
    bar->addStretch(1);
    bar->addWidget(mergesRefreshBtn_);
    layout->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Vertical);
    mergesTable_ = makeReadOnlyTable({
        QStringLiteral("类型"), QStringLiteral("数据库"), QStringLiteral("表 / 标签"),
        QStringLiteral("任务 ID"), QStringLiteral("进度"), QStringLiteral("耗时 / 创建时间"),
        QStringLiteral("状态"), QStringLiteral("命令 / 失败信息")
    });
    mergesTable_->setObjectName(QStringLiteral("olapMergesTable"));
    splitter->addWidget(mergesTable_);

    mergeDetailPreview_ = makeSqlEditor(driver_, true);
    mergeDetailPreview_->setObjectName(QStringLiteral("olapMergeDetailPreview"));
    splitter->addWidget(mergeDetailPreview_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    connect(mergesOnlyActiveCheck_, &QCheckBox::toggled, this, &OlapTsWorkbenchPane::loadOlapMergesAndMutations);
    connect(mergesRefreshBtn_, &QToolButton::clicked, this, &OlapTsWorkbenchPane::loadOlapMergesAndMutations);
    connect(mergesTable_, &QTableWidget::itemSelectionChanged,
            this, &OlapTsWorkbenchPane::showSelectedMergeDetail);

    return page;
}

QWidget *OlapTsWorkbenchPane::buildOlapReplicasTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    replicasFilterInput_ = new TextInput;
    replicasFilterInput_->setObjectName(QStringLiteral("olapReplicasFilterInput"));
    replicasFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("按数据库、表名或节点过滤")));
    replicasRefreshBtn_ = new Button(QStringLiteral("刷新副本与拓扑"), QStringLiteral("olapReplicasRefreshBtn"), Icon::Refresh);
    bar->addWidget(replicasFilterInput_, 1);
    bar->addWidget(replicasRefreshBtn_);
    layout->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Vertical);

    auto *repBox = new QWidget;
    auto *repLayout = new QVBoxLayout(repBox);
    repLayout->setContentsMargins(0, 0, 0, 0);
    repLayout->addWidget(new QLabel(quesail::trText(
        driver_ == quesail::DatabaseKind::ClickHouse
            ? QStringLiteral("副本健康与同步延迟")
            : QStringLiteral("Backend 节点状态"))));
    replicasTable_ = makeReadOnlyTable({
        QStringLiteral("类型"), QStringLiteral("数据库 / ID"), QStringLiteral("表 / 节点"),
        QStringLiteral("状态"), QStringLiteral("副本 / Tablet"), QStringLiteral("队列 / 延迟"),
        QStringLiteral("容量 / 详情"), QStringLiteral("异常信息")
    });
    replicasTable_->setObjectName(QStringLiteral("olapReplicasTable"));
    repLayout->addWidget(replicasTable_, 1);
    splitter->addWidget(repBox);

    auto *topoBox = new QWidget;
    auto *topoLayout = new QVBoxLayout(topoBox);
    topoLayout->setContentsMargins(0, 4, 0, 0);
    topoLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("表 / 分布式 / 物化视图拓扑"))));
    topologyTable_ = makeReadOnlyTable({
        QStringLiteral("数据库"), QStringLiteral("对象名称"), QStringLiteral("引擎"),
        QStringLiteral("类型"), QStringLiteral("行数"), QStringLiteral("大小"),
        QStringLiteral("依赖目标"), QStringLiteral("定义摘要")
    });
    topologyTable_->setObjectName(QStringLiteral("olapTopologyTable"));
    topoLayout->addWidget(topologyTable_, 1);
    splitter->addWidget(topoBox);

    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    connect(replicasFilterInput_, &QLineEdit::textChanged, this, &OlapTsWorkbenchPane::renderOlapReplicasAndTopology);
    connect(replicasRefreshBtn_, &QToolButton::clicked, this, &OlapTsWorkbenchPane::loadOlapReplicasAndTopology);

    return page;
}

QWidget *OlapTsWorkbenchPane::buildTsCatalogTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("数据库"))));
    tsDbSelect_ = new Select;
    tsDbSelect_->setObjectName(QStringLiteral("tsDbSelect"));
    tsDbSelect_->setEditable(true);
    tsDbSelect_->setMinimumWidth(160);
    if (!activeDatabase_.isEmpty())
        tsDbSelect_->addItem(activeDatabase_, activeDatabase_);
    bar->addWidget(tsDbSelect_);

    tsCatalogFilterInput_ = new TextInput;
    tsCatalogFilterInput_->setObjectName(QStringLiteral("tsCatalogFilterInput"));
    tsCatalogFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("过滤超级表、设备或表名")));
    bar->addWidget(tsCatalogFilterInput_, 1);

    tsCatalogRefreshBtn_ = new Button(QStringLiteral("刷新目录"), QStringLiteral("tsCatalogRefreshBtn"), Icon::Refresh);
    tsJumpToChartBtn_ = new Button(QStringLiteral("打开时间窗趋势图"), QStringLiteral("tsJumpToChartBtn"), Icon::Bi);
    bar->addWidget(tsCatalogRefreshBtn_);
    bar->addWidget(tsJumpToChartBtn_);
    layout->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Horizontal);

    tsCatalogTree_ = new QTreeWidget;
    tsCatalogTree_->setObjectName(QStringLiteral("tsCatalogTree"));
    tsCatalogTree_->setHeaderLabels({
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("所属 / 详情"))
    });
    tsCatalogTree_->setAlternatingRowColors(true);
    splitter->addWidget(tsCatalogTree_);

    auto *rightPane = new QWidget;
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(4, 0, 0, 0);
    rightLayout->setSpacing(4);
    tsSelectedObjectLabel_ = new QLabel(quesail::trText(QStringLiteral("选择一个超级表、子表或设备以预览测点与标签")));
    tsSelectedObjectLabel_->setProperty("i18nSkip", true);
    rightLayout->addWidget(tsSelectedObjectLabel_);

    tsSchemaTable_ = makeReadOnlyTable({
        QStringLiteral("测点 / 字段名"), QStringLiteral("数据类型"),
        QStringLiteral("角色 / 类别"), QStringLiteral("备注 / 属性")
    });
    tsSchemaTable_->setObjectName(QStringLiteral("tsSchemaTable"));
    rightLayout->addWidget(tsSchemaTable_, 1);
    splitter->addWidget(rightPane);

    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    layout->addWidget(splitter, 1);

    connect(tsDbSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (syncingTsSelectors_)
            return;
        activeDatabase_ = tsDbSelect_->currentText().trimmed();
        loadTsCatalog();
    });
    connect(tsCatalogFilterInput_, &QLineEdit::textChanged, this, &OlapTsWorkbenchPane::renderTsCatalogTree);
    connect(tsCatalogRefreshBtn_, &QToolButton::clicked, this, &OlapTsWorkbenchPane::loadTsCatalog);
    connect(tsCatalogTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *cur, QTreeWidgetItem *) {
        if (!cur)
            return;
        const QString objName = cur->data(0, Qt::UserRole).toString();
        const QString objDb = cur->data(0, Qt::UserRole + 1).toString();
        if (objName.isEmpty())
            return;
        activeTable_ = objName;
        describeTsObject(objDb.isEmpty() ? activeDatabase_ : objDb, objName);
    });
    connect(tsCatalogTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item, int) {
        if (!item)
            return;
        const QString objName = item->data(0, Qt::UserRole).toString();
        const QString objDb = item->data(0, Qt::UserRole + 1).toString();
        if (!objName.isEmpty())
            jumpToTsSeriesForTarget(objDb.isEmpty() ? activeDatabase_ : objDb, objName, tsSelectedNumericCols_);
    });
    connect(tsJumpToChartBtn_, &QToolButton::clicked, this, [this] {
        QString target = activeTable_;
        QString db = activeDatabase_;
        if (auto *cur = tsCatalogTree_->currentItem()) {
            const QString n = cur->data(0, Qt::UserRole).toString();
            const QString d = cur->data(0, Qt::UserRole + 1).toString();
            if (!n.isEmpty())
                target = n;
            if (!d.isEmpty())
                db = d;
        }
        jumpToTsSeriesForTarget(db, target, tsSelectedNumericCols_);
    });

    return page;
}

QWidget *OlapTsWorkbenchPane::buildTsSeriesTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);

    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("表 / 设备"))));
    tsTargetSelect_ = new Select;
    tsTargetSelect_->setObjectName(QStringLiteral("tsTargetSelect"));
    tsTargetSelect_->setEditable(true);
    tsTargetSelect_->setMinimumWidth(180);
    bar->addWidget(tsTargetSelect_);

    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("时间范围"))));
    tsRangeSelect_ = new Select;
    tsRangeSelect_->setObjectName(QStringLiteral("tsRangeSelect"));
    for (const QString &r : {QStringLiteral("15m"), QStringLiteral("1h"), QStringLiteral("6h"),
                             QStringLiteral("24h"), QStringLiteral("7d")}) {
        tsRangeSelect_->addItem(r, r);
    }
    tsRangeSelect_->setCurrentIndex(1);
    bar->addWidget(tsRangeSelect_);

    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("聚合窗口"))));
    tsIntervalSelect_ = new Select;
    tsIntervalSelect_->setObjectName(QStringLiteral("tsIntervalSelect"));
    for (const QString &iv : {QStringLiteral("10s"), QStringLiteral("1m"), QStringLiteral("5m"), QStringLiteral("1h")}) {
        tsIntervalSelect_->addItem(iv, iv);
    }
    tsIntervalSelect_->setCurrentIndex(1);
    bar->addWidget(tsIntervalSelect_);

    bar->addWidget(new QLabel(quesail::trText(QStringLiteral("聚合函数"))));
    tsAggSelect_ = new Select;
    tsAggSelect_->setObjectName(QStringLiteral("tsAggSelect"));
    for (const QString &agg : {QStringLiteral("AVG"), QStringLiteral("MAX"), QStringLiteral("MIN"),
                               QStringLiteral("SUM"), QStringLiteral("COUNT")}) {
        tsAggSelect_->addItem(agg, agg);
    }
    bar->addWidget(tsAggSelect_);

    tsSyncSqlBtn_ = new Button(QStringLiteral("生成模板"), QStringLiteral("tsSyncSqlBtn"), Icon::Format);
    tsRunBtn_ = new Button(QStringLiteral("运行趋势查询"), QStringLiteral("runQuery"), Icon::Run);
    tsToggleViewBtn_ = new Button(QStringLiteral("表格视图"), QStringLiteral("tsToggleViewBtn"), Icon::Tables);
    tsToggleViewBtn_->setCheckable(true);
    tsOpenQueryBtn_ = new Button(QStringLiteral("在查询页打开"), QStringLiteral("tsOpenQueryBtn"), Icon::Query);

    bar->addWidget(tsSyncSqlBtn_);
    bar->addWidget(tsRunBtn_);
    bar->addWidget(tsToggleViewBtn_);
    bar->addWidget(tsOpenQueryBtn_);
    bar->addStretch(1);
    layout->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Vertical);
    tsSqlEditor_ = makeSqlEditor(driver_, false);
    tsSqlEditor_->setObjectName(QStringLiteral("tsSqlEditor"));
    tsSqlEditor_->setMaximumHeight(120);
    splitter->addWidget(tsSqlEditor_);

    auto *bottomBox = new QWidget;
    auto *bottomLayout = new QVBoxLayout(bottomBox);
    bottomLayout->setContentsMargins(0, 4, 0, 0);
    bottomLayout->setSpacing(4);

    tsChartSummaryLabel_ = new QLabel(quesail::trText(QStringLiteral("等待运行时间窗查询")));
    tsChartSummaryLabel_->setObjectName(QStringLiteral("tsChartSummaryLabel"));
    tsChartSummaryLabel_->setProperty("i18nSkip", true);
    bottomLayout->addWidget(tsChartSummaryLabel_);

    tsResultStack_ = new QStackedWidget;
    tsResultStack_->setObjectName(QStringLiteral("tsResultStack"));
    tsChartWidget_ = new TimeSeriesChartWidget;
    tsResultTable_ = makeReadOnlyTable({});
    tsResultTable_->setObjectName(QStringLiteral("tsResultTable"));
    tsResultStack_->addWidget(tsChartWidget_);
    tsResultStack_->addWidget(tsResultTable_);
    bottomLayout->addWidget(tsResultStack_, 1);

    splitter->addWidget(bottomBox);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 3);
    layout->addWidget(splitter, 1);

    connect(tsSqlEditor_, &QPlainTextEdit::textChanged, this, [this] {
        if (!syncingTsSql_)
            tsSqlEditedManually_ = true;
    });
    for (auto *combo : {tsTargetSelect_, tsRangeSelect_, tsIntervalSelect_, tsAggSelect_}) {
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
            if (syncingTsSelectors_)
                return;
            if (!tsSqlEditedManually_)
                syncTsSqlFromControls(true);
        });
    }
    connect(tsTargetSelect_, &QComboBox::editTextChanged, this, [this](const QString &) {
        if (!syncingTsSelectors_ && !tsSqlEditedManually_)
            syncTsSqlFromControls(true);
    });
    connect(tsSyncSqlBtn_, &QToolButton::clicked, this, [this] {
        tsSqlEditedManually_ = false;
        syncTsSqlFromControls(true);
    });
    connect(tsRunBtn_, &QToolButton::clicked, this, &OlapTsWorkbenchPane::runTsQuery);
    connect(tsToggleViewBtn_, &QToolButton::toggled, this, [this](bool tableMode) {
        if (tsResultStack_)
            tsResultStack_->setCurrentIndex(tableMode ? 1 : 0);
    });
    connect(tsOpenQueryBtn_, &QToolButton::clicked, this, [this] {
        if (openQueryDraft_)
            openQueryDraft_(activeDatabase_, tsSqlEditor_->toPlainText());
    });

    return page;
}

QWidget *OlapTsWorkbenchPane::buildTsStorageTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    tsStorageRefreshBtn_ = new Button(QStringLiteral("刷新存储概览"), QStringLiteral("tsStorageRefreshBtn"), Icon::Refresh);
    bar->addStretch(1);
    bar->addWidget(tsStorageRefreshBtn_);
    layout->addLayout(bar);

    auto *cardsRow = new QHBoxLayout;
    cardsRow->addWidget(makeKpiCard(QStringLiteral("tsCardDbs"), QStringLiteral("库 / 存储组数"), &tsCardDbsVal_));
    cardsRow->addWidget(makeKpiCard(QStringLiteral("tsCardTables"), QStringLiteral("已知表 / 设备数"), &tsCardTablesVal_));
    cardsRow->addWidget(makeKpiCard(QStringLiteral("tsCardRetention"), QStringLiteral("保留策略 / 摘要"), &tsCardRetentionVal_));
    layout->addLayout(cardsRow);

    tsStorageTable_ = makeReadOnlyTable({});
    tsStorageTable_->setObjectName(QStringLiteral("tsStorageTable"));
    layout->addWidget(tsStorageTable_, 1);

    connect(tsStorageRefreshBtn_, &QToolButton::clicked, this, &OlapTsWorkbenchPane::loadTsStorageOverview);

    return page;
}

void OlapTsWorkbenchPane::enqueueTask(TaskKind kind,
                                      const QString &sql,
                                      const QString &targetDatabase,
                                      const QString &targetObject,
                                      int maxRows) {
    if (sql.trimmed().isEmpty())
        return;
    queue_.enqueue({kind, sql, targetDatabase, targetObject, maxRows, requestGeneration_});
    pumpQueue();
}

void OlapTsWorkbenchPane::pumpQueue() {
    if (activeTask_ || queue_.isEmpty() || !service_) {
        updateControls();
        return;
    }
    auto profile = resolveProfile_ ? resolveProfile_() : std::nullopt;
    if (!profile) {
        queue_.clear();
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("无法解析连接配置，请重新连接")));
        updateControls();
        return;
    }
    const QueuedTask task = queue_.dequeue();
    if (task.generation != requestGeneration_) {
        pumpQueue();
        return;
    }
    profile->readOnly |= readOnly_;

    quesail::QueryExecutionOptions options;
    options.sessionId = sessionId_;
    quesail::QueryLimits limits;
    limits.maxRows = qBound(1, task.maxRows, 2000);
    limits.maxCellBytes = 256 * 1024;
    limits.maxBytes = 8 * 1024 * 1024;

    if (!service_->run(*profile, task.sql, limits, options)) {
        queue_.prepend(task);
        if (pumpRetryCount_ < 30) {
            ++pumpRetryCount_;
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("服务通道正忙，等待重试")));
            QPointer<OlapTsWorkbenchPane> guard(this);
            QTimer::singleShot(60, this, [guard] {
                if (guard)
                    guard->pumpQueue();
            });
        } else {
            queue_.clear();
            pumpRetryCount_ = 0;
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("服务通道持续繁忙，请稍后手动刷新")));
        }
        updateControls();
        return;
    }

    pumpRetryCount_ = 0;
    activeTask_ = task;
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("正在执行查询任务")));
    updateControls();
}

void OlapTsWorkbenchPane::handleOutcome(const quesail::QueryOutcome &outcome) {
    if (outcome.sessionId != sessionId_ || !activeTask_)
        return;
    const QueuedTask task = *activeTask_;
    activeTask_.reset();

    if (task.generation != requestGeneration_) {
        pumpQueue();
        return;
    }

    if (outcome.result.cancelled || !outcome.result.error.isEmpty()) {
        if (statusLabel_) {
            statusLabel_->setText(outcome.result.cancelled
                ? quesail::trText(QStringLiteral("操作已取消"))
                : outcome.result.error);
        }
        pumpQueue();
        return;
    }

    const quesail::QueryResult &res = outcome.result;
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("就绪 · 耗时 %1 ms")).arg(res.elapsedMs));

    switch (task.kind) {
    case TaskKind::OlapDatabases: {
        QStringList dbs;
        for (const auto &row : res.rows) {
            const QString d = row.value(0).toString().trimmed();
            if (!d.isEmpty() && !dbs.contains(d))
                dbs << d;
        }
        if (!activeDatabase_.isEmpty() && !dbs.contains(activeDatabase_))
            dbs.prepend(activeDatabase_);
        if (olapDbSelect_) {
            const QSignalBlocker blocker(olapDbSelect_);
            syncingOlapSelectors_ = true;
            olapDbSelect_->clear();
            for (const QString &d : std::as_const(dbs))
                olapDbSelect_->addItem(d, d);
            const int idx = olapDbSelect_->findData(activeDatabase_);
            if (idx >= 0)
                olapDbSelect_->setCurrentIndex(idx);
            else if (!activeDatabase_.isEmpty())
                olapDbSelect_->setCurrentText(activeDatabase_);
            syncingOlapSelectors_ = false;
        }
        if (activeDatabase_.isEmpty() && olapDbSelect_ && olapDbSelect_->count() > 0)
            activeDatabase_ = olapDbSelect_->currentText().trimmed();
        loadOlapTables(activeDatabase_);
        break;
    }
    case TaskKind::OlapTables: {
        QStringList tbls;
        for (const auto &row : res.rows) {
            const QString t = row.size() >= 2 ? row.value(1).toString().trimmed() : row.value(0).toString().trimmed();
            if (!t.isEmpty() && !tbls.contains(t))
                tbls << t;
        }
        if (olapTableSelect_) {
            const QSignalBlocker blocker(olapTableSelect_);
            syncingOlapSelectors_ = true;
            olapTableSelect_->clear();
            olapTableSelect_->addItem(quesail::trText(QStringLiteral("全部表")), QString());
            for (const QString &t : std::as_const(tbls))
                olapTableSelect_->addItem(t, t);
            if (!activeTable_.isEmpty()) {
                const int idx = olapTableSelect_->findData(activeTable_);
                if (idx >= 0)
                    olapTableSelect_->setCurrentIndex(idx);
                else
                    olapTableSelect_->setCurrentText(activeTable_);
            }
            syncingOlapSelectors_ = false;
        }
        break;
    }
    case TaskKind::OlapPartitions: {
        if (driver_ == quesail::DatabaseKind::ClickHouse) {
            olapPartitions_ = quesail::parseClickHousePartitions(res);
        } else if (!task.targetObject.isEmpty()) {
            olapPartitions_ = quesail::parseDorisPartitions(res, task.targetDatabase, task.targetObject);
        } else {
            olapPartitions_ = quesail::parseDorisShowData(res, task.targetDatabase);
        }
        renderOlapPartitions();
        break;
    }
    case TaskKind::OlapSlowQueries: {
        olapSlowQueries_ = quesail::parseOlapSlowQueries(driver_, res);
        renderOlapSlowQueries();
        break;
    }
    case TaskKind::OlapMerges: {
        olapJobs_ = quesail::parseClickHouseMerges(res);
        renderOlapMerges();
        break;
    }
    case TaskKind::OlapMutations: {
        olapJobs_ += quesail::parseClickHouseMutations(res);
        renderOlapMerges();
        break;
    }
    case TaskKind::OlapAlterJobs: {
        olapJobs_ = quesail::parseDorisAlterJobs(res, task.targetDatabase);
        renderOlapMerges();
        break;
    }
    case TaskKind::OlapLoadJobs: {
        olapJobs_ += quesail::parseDorisLoadJobs(res, task.targetDatabase);
        renderOlapMerges();
        break;
    }
    case TaskKind::OlapReplicas: {
        olapReplicas_ = quesail::parseClickHouseReplicas(res);
        renderOlapReplicasAndTopology();
        break;
    }
    case TaskKind::OlapBackends: {
        olapReplicas_ = quesail::parseDorisBackends(res);
        renderOlapReplicasAndTopology();
        break;
    }
    case TaskKind::OlapTopology: {
        olapTopology_ = quesail::parseOlapTopology(driver_, res);
        renderOlapReplicasAndTopology();
        break;
    }
    case TaskKind::TsDatabases: {
        QStringList dbs;
        for (const auto &row : res.rows) {
            const QString d = row.value(0).toString().trimmed();
            if (!d.isEmpty() && !dbs.contains(d))
                dbs << d;
        }
        if (!activeDatabase_.isEmpty() && !dbs.contains(activeDatabase_))
            dbs.prepend(activeDatabase_);
        if (tsDbSelect_) {
            const QSignalBlocker blocker(tsDbSelect_);
            syncingTsSelectors_ = true;
            tsDbSelect_->clear();
            for (const QString &d : std::as_const(dbs))
                tsDbSelect_->addItem(d, d);
            if (!activeDatabase_.isEmpty()) {
                const int idx = tsDbSelect_->findData(activeDatabase_);
                if (idx >= 0)
                    tsDbSelect_->setCurrentIndex(idx);
                else
                    tsDbSelect_->setCurrentText(activeDatabase_);
            } else if (tsDbSelect_->count() > 0) {
                activeDatabase_ = tsDbSelect_->currentText().trimmed();
            }
            syncingTsSelectors_ = false;
        }
        break;
    }
    case TaskKind::TsStables: {
        tsStables_.clear();
        for (const auto &row : res.rows) {
            TsCatalogObject obj;
            if (res.columns.size() >= 5 && res.columns.at(0).compare(QLatin1String("db_name"), Qt::CaseInsensitive) == 0) {
                obj.database = row.value(0).toString().trimmed();
                obj.name = row.value(1).toString().trimmed();
                obj.detail = quesail::trText(QStringLiteral("%1 列 · %2 标签 · %3 子表"))
                                 .arg(row.value(2).toString(), row.value(3).toString(), row.value(4).toString());
            } else {
                obj.database = task.targetDatabase;
                obj.name = row.value(0).toString().trimmed();
                obj.detail = quesail::trText(QStringLiteral("%1 列 · %2 标签 · %3 子表"))
                                 .arg(row.value(2).toString(), row.value(3).toString(), row.value(4).toString());
            }
            obj.kind = QStringLiteral("SUPER_TABLE");
            if (!obj.name.isEmpty())
                tsStables_.append(std::move(obj));
        }
        renderTsCatalogTree();
        break;
    }
    case TaskKind::TsCatalogTables: {
        tsObjects_.clear();
        for (const auto &row : res.rows) {
            TsCatalogObject obj;
            if (driver_ == quesail::DatabaseKind::Tdengine) {
                const bool hasDbCol = res.columns.size() >= 5 &&
                                      res.columns.at(0).compare(QLatin1String("db_name"), Qt::CaseInsensitive) == 0;
                const int off = hasDbCol ? 1 : 0;
                obj.database = hasDbCol ? row.value(0).toString().trimmed() : task.targetDatabase;
                obj.name = row.value(off).toString().trimmed();
                obj.parentName = row.value(off + 1).toString().trimmed();
                obj.kind = row.value(off + 2).toString().trimmed();
                obj.detail = row.value(off + 3).toString().trimmed();
            } else if (driver_ == quesail::DatabaseKind::IoTDb) {
                obj.database = task.targetDatabase;
                obj.name = row.value(0).toString().trimmed();
                obj.kind = iotdbTable_ ? QStringLiteral("TABLE") : QStringLiteral("DEVICE");
                obj.detail = row.value(1).toString().trimmed();
            } else if (driver_ == quesail::DatabaseKind::QuestDb) {
                obj.database = task.targetDatabase;
                obj.name = row.value(0).toString().trimmed();
                obj.kind = QStringLiteral("TABLE");
                obj.detail = row.value(1).toString().trimmed();
            } else {
                obj.database = task.targetDatabase;
                obj.name = row.value(0).toString().trimmed();
                obj.kind = row.value(1).toString().trimmed();
                if (obj.kind.isEmpty())
                    obj.kind = QStringLiteral("TABLE");
            }
            if (!obj.name.isEmpty())
                tsObjects_.append(std::move(obj));
        }
        renderTsCatalogTree();

        if (tsTargetSelect_) {
            const QSignalBlocker blocker(tsTargetSelect_);
            syncingTsSelectors_ = true;
            const QString prev = tsTargetSelect_->currentText().trimmed();
            tsTargetSelect_->clear();
            for (const auto &st : std::as_const(tsStables_))
                tsTargetSelect_->addItem(st.name, st.name);
            for (const auto &obj : std::as_const(tsObjects_)) {
                if (tsTargetSelect_->findText(obj.name) < 0)
                    tsTargetSelect_->addItem(obj.name, obj.name);
            }
            if (!activeTable_.isEmpty())
                tsTargetSelect_->setCurrentText(activeTable_);
            else if (!prev.isEmpty())
                tsTargetSelect_->setCurrentText(prev);
            else if (tsTargetSelect_->count() > 0)
                activeTable_ = tsTargetSelect_->currentText().trimmed();
            syncingTsSelectors_ = false;
            if (!tsSqlEditedManually_)
                syncTsSqlFromControls(true);
        }
        break;
    }
    case TaskKind::TsDescribeObject: {
        tsSelectedNumericCols_.clear();
        tsSelectedTimestampCol_.clear();
        if (tsSelectedObjectLabel_) {
            tsSelectedObjectLabel_->setText(quesail::trText(QStringLiteral("对象：%1")).arg(task.targetObject));
        }
        if (tsSchemaTable_) {
            tsSchemaTable_->setRowCount(0);
            for (const auto &row : res.rows) {
                const int r = tsSchemaTable_->rowCount();
                tsSchemaTable_->insertRow(r);
                const QString colName = row.value(0).toString().trimmed();
                const QString colType = res.columns.size() > 3 && driver_ == quesail::DatabaseKind::IoTDb && !iotdbTable_
                    ? row.value(3).toString().trimmed()
                    : row.value(1).toString().trimmed();
                const QString colRole = row.size() > 2 ? row.value(2).toString().trimmed() : QString();
                const QString colNote = row.size() > 3 ? row.value(3).toString().trimmed() : QString();
                tsSchemaTable_->setItem(r, 0, new QTableWidgetItem(colName));
                tsSchemaTable_->setItem(r, 1, new QTableWidgetItem(colType));
                tsSchemaTable_->setItem(r, 2, new QTableWidgetItem(colRole));
                tsSchemaTable_->setItem(r, 3, new QTableWidgetItem(colNote));

                const bool isTag = colRole.contains(QLatin1String("TAG"), Qt::CaseInsensitive) ||
                                   colNote.contains(QLatin1String("TAG"), Qt::CaseInsensitive);
                const bool isTs = colType.contains(QLatin1String("TIMESTAMP"), Qt::CaseInsensitive) ||
                                  colRole.compare(QLatin1String("TIME"), Qt::CaseInsensitive) == 0;
                if (isTs && tsSelectedTimestampCol_.isEmpty()) {
                    tsSelectedTimestampCol_ = colName;
                } else if (!isTag && !isTs && !colName.isEmpty() &&
                           (looksNumericTypeName(colType) || colType.isEmpty())) {
                    if (tsSelectedNumericCols_.size() < 4)
                        tsSelectedNumericCols_.append(colName);
                }
            }
        }
        break;
    }
    case TaskKind::TsRunQuery: {
        renderTsQueryResult(res);
        break;
    }
    case TaskKind::TsStorageOverview: {
        if (tsStorageTable_) {
            tsStorageTable_->setRowCount(0);
            tsStorageTable_->setColumnCount(res.columns.size());
            tsStorageTable_->setHorizontalHeaderLabels(res.columns);
            for (const auto &row : res.rows) {
                const int r = tsStorageTable_->rowCount();
                tsStorageTable_->insertRow(r);
                for (int c = 0; c < res.columns.size(); ++c) {
                    tsStorageTable_->setItem(r, c, new QTableWidgetItem(row.value(c).toString()));
                }
            }
        }
        if (tsCardDbsVal_)
            tsCardDbsVal_->setText(QString::number(res.rows.size()));
        if (tsCardTablesVal_)
            tsCardTablesVal_->setText(QString::number(tsObjects_.size() + tsStables_.size()));
        if (tsCardRetentionVal_) {
            QString retentionSummary = QStringLiteral("-");
            for (int c = 0; c < res.columns.size(); ++c) {
                const QString h = res.columns.at(c).toLower();
                if ((h == QLatin1String("keep") || h == QLatin1String("ttl") || h == QLatin1String("partitionby")) &&
                    !res.rows.isEmpty()) {
                    retentionSummary = res.rows.first().value(c).toString().trimmed();
                    break;
                }
            }
            tsCardRetentionVal_->setText(retentionSummary.isEmpty() ? QStringLiteral("-") : retentionSummary);
        }
        break;
    }
    }

    pumpQueue();
}

void OlapTsWorkbenchPane::refreshThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
                      "QFrame[olapStatCard=\"true\"] { background:%1; border:1px solid %2; border-radius:3px; }"
                      "QLabel[olapCardTitle=\"true\"] { color:%3; font-size:12px; }"
                      "QLabel[olapCardValue=\"true\"] { color:%4; }"
                      "QLabel#olapModeBadge { background:%5; color:%6; border:1px solid %2; border-radius:4px; padding:2px 8px; font-weight:600; }"
                      "QLabel#olapReadOnlyBadge { background:%7; color:%8; border:1px solid %2; border-radius:4px; padding:2px 8px; font-weight:600; }"
                      "QLabel#olapWorkbenchStatus, QLabel#tsChartSummaryLabel { color:%3; }")
                      .arg(c.bgSurface, c.borderSubtle, c.textSecondary, c.textPrimary,
                           c.accentSoft, c.accentText, c.badgeProdBg, c.badgeProdFg));
    if (tsChartWidget_)
        tsChartWidget_->refreshTheme();
}

void OlapTsWorkbenchPane::updateControls() {
    const bool busy = activeTask_.has_value();
    if (refreshTabBtn_)
        refreshTabBtn_->setEnabled(!busy);
    if (olapPartRefreshBtn_)
        olapPartRefreshBtn_->setEnabled(!busy);
    if (slowRefreshBtn_)
        slowRefreshBtn_->setEnabled(!busy);
    if (mergesRefreshBtn_)
        mergesRefreshBtn_->setEnabled(!busy);
    if (replicasRefreshBtn_)
        replicasRefreshBtn_->setEnabled(!busy);
    if (tsCatalogRefreshBtn_)
        tsCatalogRefreshBtn_->setEnabled(!busy);
    if (tsRunBtn_)
        tsRunBtn_->setEnabled(!busy);
    if (tsStorageRefreshBtn_)
        tsStorageRefreshBtn_->setEnabled(!busy);

    const bool hasSlowSel = slowSqlPreview_ && !slowSqlPreview_->toPlainText().trimmed().isEmpty();
    if (slowCopySqlBtn_)
        slowCopySqlBtn_->setEnabled(hasSlowSel);
    if (slowOpenQueryBtn_)
        slowOpenQueryBtn_->setEnabled(hasSlowSel);
}

void OlapTsWorkbenchPane::loadInitialForTab(int index) {
    const int bit = 1 << index;
    if (tabLoadedMask_ & bit)
        return;
    tabLoadedMask_ |= bit;
    if (mode_ == quesail::OlapTsWorkbenchMode::OlapAnalytics) {
        switch (index) {
        case kOlapTabPartitions:
            loadOlapDatabases();
            loadOlapPartitions();
            break;
        case kOlapTabSlowQueries:
            loadOlapSlowQueries();
            break;
        case kOlapTabMerges:
            loadOlapMergesAndMutations();
            break;
        case kOlapTabReplicas:
            loadOlapReplicasAndTopology();
            break;
        default:
            break;
        }
    } else {
        switch (index) {
        case kTsTabCatalog:
            loadTsDatabases();
            loadTsCatalog();
            break;
        case kTsTabSeries:
            if (tsObjects_.isEmpty() && tsStables_.isEmpty())
                loadTsCatalog();
            syncTsSqlFromControls(false);
            break;
        case kTsTabStorage:
            loadTsStorageOverview();
            break;
        default:
            break;
        }
    }
}

void OlapTsWorkbenchPane::refreshCurrentTab() {
    if (!tabs_)
        return;
    const int idx = tabs_->currentIndex();
    if (mode_ == quesail::OlapTsWorkbenchMode::OlapAnalytics) {
        switch (idx) {
        case kOlapTabPartitions: loadOlapPartitions(); break;
        case kOlapTabSlowQueries: loadOlapSlowQueries(); break;
        case kOlapTabMerges: loadOlapMergesAndMutations(); break;
        case kOlapTabReplicas: loadOlapReplicasAndTopology(); break;
        default: break;
        }
    } else {
        switch (idx) {
        case kTsTabCatalog: loadTsCatalog(); break;
        case kTsTabSeries: runTsQuery(); break;
        case kTsTabStorage: loadTsStorageOverview(); break;
        default: break;
        }
    }
}

void OlapTsWorkbenchPane::loadOlapDatabases() { enqueueTask(TaskKind::OlapDatabases, quesail::buildOlapDatabasesSql(driver_), {}, {}, 500); }
void OlapTsWorkbenchPane::loadOlapTables(const QString &db) { enqueueTask(TaskKind::OlapTables, quesail::buildOlapTablesSql(driver_, db), db, {}, 1000); }

void OlapTsWorkbenchPane::loadOlapPartitions() {
    const QString db = olapDbSelect_ ? olapDbSelect_->currentText().trimmed() : activeDatabase_;
    QString tbl;
    if (olapTableSelect_) {
        const QVariant data = olapTableSelect_->currentData();
        if (!data.isValid() || !data.toString().isEmpty())
            tbl = olapTableSelect_->currentText().trimmed();
    }
    if (tbl == quesail::trText(QStringLiteral("全部表")))
        tbl.clear();

    if (driver_ == quesail::DatabaseKind::ClickHouse) {
        const bool activeOnly = olapActiveOnlyCheck_ ? olapActiveOnlyCheck_->isChecked() : true;
        enqueueTask(TaskKind::OlapPartitions,
                    quesail::buildClickHousePartitionsSql(db, tbl, activeOnly),
                    db, tbl, 500);
    } else if (!tbl.isEmpty()) {
        enqueueTask(TaskKind::OlapPartitions,
                    quesail::buildDorisShowPartitionsSql(driver_, db, tbl),
                    db, tbl, 500);
    } else {
        enqueueTask(TaskKind::OlapPartitions,
                    quesail::buildDorisShowDataSql(driver_, db),
                    db, QString(), 500);
    }
}

void OlapTsWorkbenchPane::renderOlapPartitions() {
    if (!olapPartitionsTable_)
        return;
    const QString filter = olapPartFilterInput_ ? olapPartFilterInput_->text().trimmed() : QString();
    olapPartitionsTable_->setRowCount(0);

    qint64 count = 0;
    qint64 totalRows = 0;
    qint64 totalUncomp = 0;
    qint64 totalComp = 0;

    for (const auto &e : std::as_const(olapPartitions_)) {
        if (!filter.isEmpty() &&
            !e.table.contains(filter, Qt::CaseInsensitive) &&
            !e.partition.contains(filter, Qt::CaseInsensitive) &&
            !e.database.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        ++count;
        totalRows += e.rows;
        if (e.uncompressedBytes > 0)
            totalUncomp += e.uncompressedBytes;
        if (e.compressedBytes > 0)
            totalComp += e.compressedBytes;

        const int r = olapPartitionsTable_->rowCount();
        olapPartitionsTable_->insertRow(r);
        olapPartitionsTable_->setItem(r, 0, new QTableWidgetItem(e.database));
        olapPartitionsTable_->setItem(r, 1, new QTableWidgetItem(e.table));
        olapPartitionsTable_->setItem(r, 2, new QTableWidgetItem(e.partition));
        olapPartitionsTable_->setItem(r, 3, new QTableWidgetItem(QString::number(e.partsCount)));
        olapPartitionsTable_->setItem(r, 4, new QTableWidgetItem(QString::number(e.rows)));
        olapPartitionsTable_->setItem(r, 5, new QTableWidgetItem(
            e.uncompressedBytes > 0 ? quesail::formatByteSize(e.uncompressedBytes) : QStringLiteral("-")));
        olapPartitionsTable_->setItem(r, 6, new QTableWidgetItem(quesail::formatByteSize(e.compressedBytes)));
        olapPartitionsTable_->setItem(r, 7, new QTableWidgetItem(quesail::formatCompressionRatio(e.compressionRatio)));
        olapPartitionsTable_->setItem(r, 8, new QTableWidgetItem(
            e.state.isEmpty()
                ? (e.active ? quesail::trText(QStringLiteral("活跃")) : quesail::trText(QStringLiteral("历史")))
                : e.state));
    }

    if (cardPartCountVal_)
        cardPartCountVal_->setText(QString::number(count));
    if (cardPartRowsVal_)
        cardPartRowsVal_->setText(QString::number(totalRows));
    if (cardPartUncompressedVal_)
        cardPartUncompressedVal_->setText(totalUncomp > 0 ? quesail::formatByteSize(totalUncomp) : QStringLiteral("-"));
    if (cardPartCompressedVal_)
        cardPartCompressedVal_->setText(quesail::formatByteSize(totalComp));
    if (cardPartRatioVal_)
        cardPartRatioVal_->setText(quesail::formatCompressionRatio(
            quesail::computeCompressionRatio(totalUncomp, totalComp)));
}

void OlapTsWorkbenchPane::loadOlapSlowQueries() {
    const int winMins = slowWindowSelect_ ? slowWindowSelect_->currentData().toInt() : 60;
    const qint64 minMs = slowMinMsInput_ ? slowMinMsInput_->value() : 100;
    enqueueTask(TaskKind::OlapSlowQueries,
                quesail::buildOlapSlowQueriesSql(driver_, winMins, minMs, 200),
                activeDatabase_, {}, 200);
}

void OlapTsWorkbenchPane::renderOlapSlowQueries() {
    if (!slowQueriesTable_)
        return;
    const QString filter = slowFilterInput_ ? slowFilterInput_->text().trimmed() : QString();
    slowQueriesTable_->setRowCount(0);
    visibleSlowQueryRows_.clear();

    for (int i = 0; i < olapSlowQueries_.size(); ++i) {
        const auto &e = olapSlowQueries_.at(i);
        if (!filter.isEmpty() &&
            !e.user.contains(filter, Qt::CaseInsensitive) &&
            !e.query.contains(filter, Qt::CaseInsensitive) &&
            !e.queryId.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        const int r = slowQueriesTable_->rowCount();
        slowQueriesTable_->insertRow(r);
        visibleSlowQueryRows_.append(i);
        slowQueriesTable_->setItem(r, 0, new QTableWidgetItem(e.eventTime));
        slowQueriesTable_->setItem(r, 1, new QTableWidgetItem(QString::number(e.durationMs)));
        slowQueriesTable_->setItem(r, 2, new QTableWidgetItem(
            e.memoryBytes > 0 ? quesail::formatByteSize(e.memoryBytes) : QStringLiteral("-")));
        slowQueriesTable_->setItem(r, 3, new QTableWidgetItem(QString::number(e.readRows)));
        slowQueriesTable_->setItem(r, 4, new QTableWidgetItem(
            e.readBytes > 0 ? quesail::formatByteSize(e.readBytes) : QStringLiteral("-")));
        slowQueriesTable_->setItem(r, 5, new QTableWidgetItem(e.user));
        slowQueriesTable_->setItem(r, 6, new QTableWidgetItem(e.type));
        slowQueriesTable_->setItem(r, 7, new QTableWidgetItem(compactSqlPreview(e.query)));
    }

    if (!visibleSlowQueryRows_.isEmpty())
        slowQueriesTable_->selectRow(0);
    else if (slowSqlPreview_)
        slowSqlPreview_->clear();
    updateControls();
}

void OlapTsWorkbenchPane::showSelectedSlowQueryDetail() {
    if (!slowQueriesTable_ || !slowSqlPreview_)
        return;
    const int row = slowQueriesTable_->currentRow();
    if (row < 0 || row >= visibleSlowQueryRows_.size()) {
        slowSqlPreview_->clear();
        updateControls();
        return;
    }
    const auto &e = olapSlowQueries_.at(visibleSlowQueryRows_.at(row));
    slowSqlPreview_->setPlainText(e.query);
    updateControls();
}

void OlapTsWorkbenchPane::loadOlapMergesAndMutations() {
    olapJobs_.clear();
    if (driver_ == quesail::DatabaseKind::ClickHouse) {
        const bool onlyUnfinished = mergesOnlyActiveCheck_ ? mergesOnlyActiveCheck_->isChecked() : true;
        enqueueTask(TaskKind::OlapMerges, quesail::buildClickHouseMergesSql(200), {}, {}, 200);
        enqueueTask(TaskKind::OlapMutations, quesail::buildClickHouseMutationsSql(onlyUnfinished, 200), {}, {}, 200);
    } else {
        const QString db = olapDbSelect_ ? olapDbSelect_->currentText().trimmed() : activeDatabase_;
        enqueueTask(TaskKind::OlapAlterJobs, quesail::buildDorisShowAlterColumnSql(driver_, db), db, {}, 200);
        enqueueTask(TaskKind::OlapLoadJobs, quesail::buildDorisShowLoadSql(driver_, db, 200), db, {}, 200);
    }
}

void OlapTsWorkbenchPane::renderOlapMerges() {
    if (!mergesTable_)
        return;
    const bool onlyActive = mergesOnlyActiveCheck_ ? mergesOnlyActiveCheck_->isChecked() : false;
    mergesTable_->setRowCount(0);
    for (const auto &job : std::as_const(olapJobs_)) {
        if (onlyActive && job.state == QLatin1String("FINISHED"))
            continue;
        const int r = mergesTable_->rowCount();
        mergesTable_->insertRow(r);
        mergesTable_->setItem(r, 0, new QTableWidgetItem(job.jobKind));
        mergesTable_->setItem(r, 1, new QTableWidgetItem(job.database));
        mergesTable_->setItem(r, 2, new QTableWidgetItem(job.table));
        mergesTable_->setItem(r, 3, new QTableWidgetItem(job.jobId));
        mergesTable_->setItem(r, 4, new QTableWidgetItem(QStringLiteral("%1%").arg(QString::number(job.progressPercent, 'f', 1))));
        const QString timing = job.elapsedSeconds > 0.0
            ? QStringLiteral("%1 s").arg(QString::number(job.elapsedSeconds, 'f', 2))
            : job.createTime;
        mergesTable_->setItem(r, 5, new QTableWidgetItem(timing));
        mergesTable_->setItem(r, 6, new QTableWidgetItem(job.state));
        const QString detail = job.errorMessage.isEmpty() ? job.commandOrDetail : job.errorMessage;
        mergesTable_->setItem(r, 7, new QTableWidgetItem(compactSqlPreview(detail)));
    }
    if (mergesTable_->rowCount() > 0)
        mergesTable_->selectRow(0);
    else if (mergeDetailPreview_)
        mergeDetailPreview_->clear();
}

void OlapTsWorkbenchPane::showSelectedMergeDetail() {
    if (!mergesTable_ || !mergeDetailPreview_)
        return;
    const int r = mergesTable_->currentRow();
    if (r < 0 || r >= mergesTable_->rowCount()) {
        mergeDetailPreview_->clear();
        return;
    }
    const QString kindStr = mergesTable_->item(r, 0) ? mergesTable_->item(r, 0)->text() : QString();
    const QString jobIdStr = mergesTable_->item(r, 3) ? mergesTable_->item(r, 3)->text() : QString();
    for (const auto &job : std::as_const(olapJobs_)) {
        if (job.jobKind == kindStr && job.jobId == jobIdStr) {
            QString text = job.commandOrDetail;
            if (!job.errorMessage.isEmpty())
                text += QStringLiteral("\n-- Error: ") + job.errorMessage;
            mergeDetailPreview_->setPlainText(text);
            return;
        }
    }
}

void OlapTsWorkbenchPane::loadOlapReplicasAndTopology() {
    const QString db = olapDbSelect_ ? olapDbSelect_->currentText().trimmed() : activeDatabase_;
    if (driver_ == quesail::DatabaseKind::ClickHouse) {
        enqueueTask(TaskKind::OlapReplicas, quesail::buildClickHouseReplicasSql(db, 500), db, {}, 500);
        enqueueTask(TaskKind::OlapTopology, quesail::buildClickHouseTopologySql(db, 500), db, {}, 500);
    } else {
        enqueueTask(TaskKind::OlapBackends, quesail::buildDorisShowBackendsSql(), db, {}, 200);
        enqueueTask(TaskKind::OlapTopology, quesail::buildOlapTopologySql(driver_, db), db, {}, 500);
    }
}

void OlapTsWorkbenchPane::renderOlapReplicasAndTopology() {
    const QString filter = replicasFilterInput_ ? replicasFilterInput_->text().trimmed() : QString();

    if (replicasTable_) {
        replicasTable_->setRowCount(0);
        for (const auto &e : std::as_const(olapReplicas_)) {
            if (!filter.isEmpty() &&
                !e.database.contains(filter, Qt::CaseInsensitive) &&
                !e.table.contains(filter, Qt::CaseInsensitive) &&
                !e.nodeNameOrHost.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
            const int r = replicasTable_->rowCount();
            replicasTable_->insertRow(r);
            replicasTable_->setItem(r, 0, new QTableWidgetItem(e.kind));
            replicasTable_->setItem(r, 1, new QTableWidgetItem(e.database));
            replicasTable_->setItem(r, 2, new QTableWidgetItem(e.table));
            replicasTable_->setItem(r, 3, new QTableWidgetItem(e.status));
            replicasTable_->setItem(r, 4, new QTableWidgetItem(QStringLiteral("%1 / %2").arg(e.activeReplicas).arg(e.totalReplicas)));
            replicasTable_->setItem(r, 5, new QTableWidgetItem(QStringLiteral("%1 / %2s").arg(e.queueSize).arg(e.delaySeconds)));
            replicasTable_->setItem(r, 6, new QTableWidgetItem(e.capacityInfo));
            replicasTable_->setItem(r, 7, new QTableWidgetItem(e.errorMessage));
        }
    }

    if (topologyTable_) {
        topologyTable_->setRowCount(0);
        for (const auto &t : std::as_const(olapTopology_)) {
            if (!filter.isEmpty() &&
                !t.database.contains(filter, Qt::CaseInsensitive) &&
                !t.name.contains(filter, Qt::CaseInsensitive) &&
                !t.engine.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
            const int r = topologyTable_->rowCount();
            topologyTable_->insertRow(r);
            topologyTable_->setItem(r, 0, new QTableWidgetItem(t.database));
            topologyTable_->setItem(r, 1, new QTableWidgetItem(t.name));
            topologyTable_->setItem(r, 2, new QTableWidgetItem(t.engine));
            topologyTable_->setItem(r, 3, new QTableWidgetItem(t.kind));
            topologyTable_->setItem(r, 4, new QTableWidgetItem(QString::number(t.rows)));
            topologyTable_->setItem(r, 5, new QTableWidgetItem(quesail::formatByteSize(t.bytes)));
            topologyTable_->setItem(r, 6, new QTableWidgetItem(t.dependencies));
            topologyTable_->setItem(r, 7, new QTableWidgetItem(compactSqlPreview(t.definition)));
        }
    }
}

void OlapTsWorkbenchPane::loadTsDatabases() { enqueueTask(TaskKind::TsDatabases, quesail::buildTimeSeriesDatabasesSql(driver_, iotdbTable_), {}, {}, 500); }

void OlapTsWorkbenchPane::loadTsCatalog() {
    const QString db = tsDbSelect_ ? tsDbSelect_->currentText().trimmed() : activeDatabase_;
    if (driver_ == quesail::DatabaseKind::Tdengine) {
        enqueueTask(TaskKind::TsStables,
                    quesail::buildTimeSeriesCatalogSql(driver_, db, true, iotdbTable_), db, {}, 1000);
    }
    enqueueTask(TaskKind::TsCatalogTables,
                quesail::buildTimeSeriesCatalogSql(driver_, db, false, iotdbTable_), db, {}, 1000);
}

void OlapTsWorkbenchPane::renderTsCatalogTree() {
    if (!tsCatalogTree_)
        return;
    const QString filter = tsCatalogFilterInput_ ? tsCatalogFilterInput_->text().trimmed() : QString();
    tsCatalogTree_->clear();

    QMap<QString, QTreeWidgetItem *> stableNodes;
    for (const auto &st : std::as_const(tsStables_)) {
        if (!filter.isEmpty() && !st.name.contains(filter, Qt::CaseInsensitive))
            continue;
        auto *item = new QTreeWidgetItem(tsCatalogTree_);
        item->setText(0, st.name);
        item->setText(1, quesail::trText(QStringLiteral("超级表")));
        item->setText(2, st.detail);
        item->setData(0, Qt::UserRole, st.name);
        item->setData(0, Qt::UserRole + 1, st.database);
        stableNodes.insert(st.name, item);
    }

    QTreeWidgetItem *normalGroup = nullptr;
    for (const auto &obj : std::as_const(tsObjects_)) {
        if (!filter.isEmpty() &&
            !obj.name.contains(filter, Qt::CaseInsensitive) &&
            !obj.parentName.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        QTreeWidgetItem *parentItem = nullptr;
        if (!obj.parentName.isEmpty() && stableNodes.contains(obj.parentName)) {
            parentItem = stableNodes.value(obj.parentName);
        } else if (driver_ == quesail::DatabaseKind::Tdengine) {
            if (!normalGroup) {
                normalGroup = new QTreeWidgetItem(tsCatalogTree_);
                normalGroup->setText(0, quesail::trText(QStringLiteral("普通表 / 独立子表")));
                normalGroup->setText(1, QStringLiteral("GROUP"));
            }
            parentItem = normalGroup;
        }
        auto *item = parentItem ? new QTreeWidgetItem(parentItem) : new QTreeWidgetItem(tsCatalogTree_);
        item->setText(0, obj.name);
        item->setText(1, obj.kind);
        item->setText(2, obj.parentName.isEmpty() ? obj.detail : obj.parentName);
        item->setData(0, Qt::UserRole, obj.name);
        item->setData(0, Qt::UserRole + 1, obj.database);
    }
    tsCatalogTree_->expandAll();
}

void OlapTsWorkbenchPane::describeTsObject(const QString &db, const QString &name) {
    const QString sql = quesail::buildTimeSeriesDescribeSql(driver_, db, name, iotdbTable_);
    if (!sql.isEmpty())
        enqueueTask(TaskKind::TsDescribeObject, sql, db, name, 500);
}

void OlapTsWorkbenchPane::syncTsSqlFromControls(bool force) {
    if (!tsSqlEditor_ || !tsTargetSelect_)
        return;
    if (!force && tsSqlEditedManually_)
        return;
    const QString target = tsTargetSelect_->currentText().trimmed();
    if (target.isEmpty())
        return;

    quesail::TimeSeriesQueryOptions opts;
    opts.kind = driver_;
    opts.iotdbTable = iotdbTable_;
    opts.database = tsDbSelect_ ? tsDbSelect_->currentText().trimmed() : activeDatabase_;
    opts.tableOrDevice = target;
    opts.timestampColumn = tsSelectedTimestampCol_;
    opts.valueColumns = tsSelectedNumericCols_;
    opts.aggregation = tsAggSelect_ ? tsAggSelect_->currentData().toString() : QStringLiteral("AVG");
    opts.timeRange = tsRangeSelect_ ? tsRangeSelect_->currentData().toString() : QStringLiteral("1h");
    opts.interval = tsIntervalSelect_ ? tsIntervalSelect_->currentData().toString() : QStringLiteral("1m");
    opts.limit = 2000;

    const QString sql = quesail::buildTimeSeriesQuerySql(opts);
    syncingTsSql_ = true;
    tsSqlEditor_->setPlainText(sql);
    syncingTsSql_ = false;
}

void OlapTsWorkbenchPane::runTsQuery() {
    if (!tsSqlEditor_)
        return;
    const QString sql = tsSqlEditor_->toPlainText().trimmed();
    if (sql.isEmpty()) {
        syncTsSqlFromControls(true);
    }
    const QString finalSql = tsSqlEditor_->toPlainText().trimmed();
    if (finalSql.isEmpty())
        return;
    const QString db = tsDbSelect_ ? tsDbSelect_->currentText().trimmed() : activeDatabase_;
    enqueueTask(TaskKind::TsRunQuery, finalSql, db, activeTable_, 2000);
}

void OlapTsWorkbenchPane::renderTsQueryResult(const quesail::QueryResult &result) {
    const quesail::TimeSeriesPlotData plot = quesail::extractTimeSeriesPlot(result, 2000);
    if (tsChartWidget_)
        tsChartWidget_->setPlotData(plot);

    if (tsChartSummaryLabel_) {
        if (plot.series.isEmpty()) {
            tsChartSummaryLabel_->setText(
                plot.note.isEmpty() ? quesail::trText(QStringLiteral("查询返回 %1 行，无可用数值序列")).arg(result.rows.size()) : plot.note);
        } else {
            const auto &first = plot.series.first();
            tsChartSummaryLabel_->setText(
                quesail::trText(QStringLiteral("序列数：%1 · 采样点：%2 · 首序列范围 [%3 ~ %4] · 均值 %5 · 最新 %6"))
                    .arg(plot.series.size())
                    .arg(plot.sampledRows)
                    .arg(formatAxisValue(first.minValue), formatAxisValue(first.maxValue),
                         formatAxisValue(first.avgValue), formatAxisValue(first.lastValue)));
        }
    }

    if (tsResultTable_) {
        tsResultTable_->setRowCount(0);
        tsResultTable_->setColumnCount(result.columns.size());
        tsResultTable_->setHorizontalHeaderLabels(result.columns);
        const int rowLimit = qMin(result.rows.size(), 2000);
        for (int r = 0; r < rowLimit; ++r) {
            tsResultTable_->insertRow(r);
            const auto &row = result.rows.at(r);
            for (int c = 0; c < result.columns.size(); ++c) {
                tsResultTable_->setItem(r, c, new QTableWidgetItem(row.value(c).toString()));
            }
        }
    }
}

void OlapTsWorkbenchPane::loadTsStorageOverview() {
    const QString db = tsDbSelect_ ? tsDbSelect_->currentText().trimmed() : activeDatabase_;
    enqueueTask(TaskKind::TsStorageOverview,
                quesail::buildTimeSeriesStorageSql(driver_, db, iotdbTable_),
                db, {}, 500);
}

void OlapTsWorkbenchPane::jumpToTsSeriesForTarget(const QString &db, const QString &target, const QStringList &valueCols) {
    if (mode_ != quesail::OlapTsWorkbenchMode::TimeSeries || !tabs_)
        return;
    if (!db.isEmpty())
        activeDatabase_ = db;
    if (!target.isEmpty())
        activeTable_ = target;
    if (!valueCols.isEmpty())
        tsSelectedNumericCols_ = valueCols;

    if (tsTargetSelect_ && !target.isEmpty()) {
        const QSignalBlocker blocker(tsTargetSelect_);
        syncingTsSelectors_ = true;
        if (tsTargetSelect_->findText(target) < 0)
            tsTargetSelect_->addItem(target, target);
        tsTargetSelect_->setCurrentText(target);
        syncingTsSelectors_ = false;
    }

    tsSqlEditedManually_ = false;
    syncTsSqlFromControls(true);
    tabLoadedMask_ |= (1 << kTsTabSeries);
    tabs_->setCurrentIndex(kTsTabSeries);
    if (!target.isEmpty())
        runTsQuery();
}

QString OlapTsWorkbenchPane::sectionKeyForTab(int index) const {
    if (mode_ == quesail::OlapTsWorkbenchMode::OlapAnalytics) {
        switch (index) {
        case kOlapTabPartitions: return QStringLiteral("partitions");
        case kOlapTabSlowQueries: return QStringLiteral("slowQueries");
        case kOlapTabMerges: return QStringLiteral("merges");
        case kOlapTabReplicas: return QStringLiteral("replicas");
        default: return QStringLiteral("partitions");
        }
    }
    switch (index) {
    case kTsTabCatalog: return QStringLiteral("catalog");
    case kTsTabSeries: return QStringLiteral("timeseries");
    case kTsTabStorage: return QStringLiteral("storage");
    default: return QStringLiteral("catalog");
    }
}

int OlapTsWorkbenchPane::tabIndexForSection(const QString &section) const {
    const QString s = section.trimmed();
    if (mode_ == quesail::OlapTsWorkbenchMode::OlapAnalytics) {
        if (s == QLatin1String("slowQueries")) return kOlapTabSlowQueries;
        if (s == QLatin1String("merges")) return kOlapTabMerges;
        if (s == QLatin1String("replicas")) return kOlapTabReplicas;
        return kOlapTabPartitions;
    }
    if (s == QLatin1String("timeseries")) return kTsTabSeries;
    if (s == QLatin1String("storage")) return kTsTabStorage;
    return kTsTabCatalog;
}

QString OlapTsWorkbenchPane::currentSectionKey() const {
    return sectionKeyForTab(tabs_ ? tabs_->currentIndex() : 0);
}

void OlapTsWorkbenchPane::openSection(const QString &section, const QString &databaseName, const QString &tableName) {
    if (!databaseName.isEmpty())
        activeDatabase_ = databaseName;
    if (!tableName.isEmpty())
        activeTable_ = tableName;

    if (mode_ == quesail::OlapTsWorkbenchMode::OlapAnalytics) {
        if (olapDbSelect_ && !activeDatabase_.isEmpty()) {
            const QSignalBlocker blocker(olapDbSelect_);
            syncingOlapSelectors_ = true;
            if (olapDbSelect_->findData(activeDatabase_) < 0)
                olapDbSelect_->addItem(activeDatabase_, activeDatabase_);
            olapDbSelect_->setCurrentText(activeDatabase_);
            syncingOlapSelectors_ = false;
        }
        if (olapTableSelect_ && !activeTable_.isEmpty()) {
            const QSignalBlocker blocker(olapTableSelect_);
            syncingOlapSelectors_ = true;
            if (olapTableSelect_->findData(activeTable_) < 0)
                olapTableSelect_->addItem(activeTable_, activeTable_);
            olapTableSelect_->setCurrentText(activeTable_);
            syncingOlapSelectors_ = false;
        }
    } else {
        if (tsDbSelect_ && !activeDatabase_.isEmpty()) {
            const QSignalBlocker blocker(tsDbSelect_);
            syncingTsSelectors_ = true;
            if (tsDbSelect_->findData(activeDatabase_) < 0)
                tsDbSelect_->addItem(activeDatabase_, activeDatabase_);
            tsDbSelect_->setCurrentText(activeDatabase_);
            syncingTsSelectors_ = false;
        }
        if (tsTargetSelect_ && !activeTable_.isEmpty()) {
            const QSignalBlocker blocker(tsTargetSelect_);
            syncingTsSelectors_ = true;
            if (tsTargetSelect_->findText(activeTable_) < 0)
                tsTargetSelect_->addItem(activeTable_, activeTable_);
            tsTargetSelect_->setCurrentText(activeTable_);
            syncingTsSelectors_ = false;
        }
    }

    const int targetTab = tabIndexForSection(section);
    tabLoadedMask_ |= (1 << targetTab);
    if (tabs_)
        tabs_->setCurrentIndex(targetTab);

    if (mode_ == quesail::OlapTsWorkbenchMode::OlapAnalytics) {
        if (olapDbSelect_ && olapDbSelect_->count() <= 1)
            loadOlapDatabases();
        switch (targetTab) {
        case kOlapTabPartitions: loadOlapPartitions(); break;
        case kOlapTabSlowQueries: loadOlapSlowQueries(); break;
        case kOlapTabMerges: loadOlapMergesAndMutations(); break;
        case kOlapTabReplicas: loadOlapReplicasAndTopology(); break;
        default: break;
        }
    } else {
        if (tsDbSelect_ && tsDbSelect_->count() <= 1)
            loadTsDatabases();
        switch (targetTab) {
        case kTsTabCatalog:
            loadTsCatalog();
            if (!activeTable_.isEmpty())
                describeTsObject(activeDatabase_, activeTable_);
            break;
        case kTsTabSeries:
            if (tsObjects_.isEmpty() && tsStables_.isEmpty())
                loadTsCatalog();
            if (!tsSqlEditedManually_)
                syncTsSqlFromControls(true);
            if (!activeTable_.isEmpty())
                runTsQuery();
            break;
        case kTsTabStorage:
            loadTsStorageOverview();
            break;
        default:
            break;
        }
    }
}

QJsonObject OlapTsWorkbenchPane::sessionState() const {
    QJsonObject state{
        {QStringLiteral("kind"), QStringLiteral("olapTsWorkbench")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("mode"), quesail::olapTsWorkbenchModeKey(mode_)},
        {QStringLiteral("activeSection"), currentSectionKey()},
        {QStringLiteral("activeTab"), tabs_ ? tabs_->currentIndex() : 0},
        {QStringLiteral("database"), activeDatabase_},
        {QStringLiteral("table"), activeTable_}
    };
    if (mode_ == quesail::OlapTsWorkbenchMode::TimeSeries) {
        if (tsRangeSelect_)
            state.insert(QStringLiteral("timeRange"), tsRangeSelect_->currentData().toString());
        if (tsIntervalSelect_)
            state.insert(QStringLiteral("interval"), tsIntervalSelect_->currentData().toString());
        if (tsAggSelect_)
            state.insert(QStringLiteral("aggregation"), tsAggSelect_->currentData().toString());
        if (tsSqlEditor_)
            state.insert(QStringLiteral("sql"), tsSqlEditor_->toPlainText());
        state.insert(QStringLiteral("sqlEditedManually"), tsSqlEditedManually_);
    } else {
        if (olapActiveOnlyCheck_)
            state.insert(QStringLiteral("activeOnly"), olapActiveOnlyCheck_->isChecked());
        if (slowWindowSelect_)
            state.insert(QStringLiteral("slowWindowMinutes"), slowWindowSelect_->currentData().toInt());
        if (slowMinMsInput_)
            state.insert(QStringLiteral("slowMinMs"), slowMinMsInput_->value());
    }
    return state;
}

void OlapTsWorkbenchPane::restoreView(const QJsonObject &state) {
    const QString db = state.value(QStringLiteral("database")).toString();
    const QString tbl = state.value(QStringLiteral("table")).toString();
    QString section = state.value(QStringLiteral("activeSection")).toString();
    if (section.isEmpty()) {
        const int tabIdx = state.value(QStringLiteral("activeTab")).toInt(0);
        section = sectionKeyForTab(tabIdx);
    }

    if (mode_ == quesail::OlapTsWorkbenchMode::TimeSeries) {
        syncingTsSelectors_ = true;
        if (tsRangeSelect_) {
            const int idx = tsRangeSelect_->findData(state.value(QStringLiteral("timeRange")).toString());
            if (idx >= 0) tsRangeSelect_->setCurrentIndex(idx);
        }
        if (tsIntervalSelect_) {
            const int idx = tsIntervalSelect_->findData(state.value(QStringLiteral("interval")).toString());
            if (idx >= 0) tsIntervalSelect_->setCurrentIndex(idx);
        }
        if (tsAggSelect_) {
            const int idx = tsAggSelect_->findData(state.value(QStringLiteral("aggregation")).toString());
            if (idx >= 0) tsAggSelect_->setCurrentIndex(idx);
        }
        syncingTsSelectors_ = false;
        const QString savedSql = state.value(QStringLiteral("sql")).toString();
        const bool manual = state.value(QStringLiteral("sqlEditedManually")).toBool(false);
        if (tsSqlEditor_ && !savedSql.isEmpty()) {
            syncingTsSql_ = true;
            tsSqlEditor_->setPlainText(savedSql);
            syncingTsSql_ = false;
            tsSqlEditedManually_ = manual;
        }
    } else {
        if (olapActiveOnlyCheck_ && state.contains(QStringLiteral("activeOnly")))
            olapActiveOnlyCheck_->setChecked(state.value(QStringLiteral("activeOnly")).toBool(true));
        if (slowWindowSelect_ && state.contains(QStringLiteral("slowWindowMinutes"))) {
            const int idx = slowWindowSelect_->findData(state.value(QStringLiteral("slowWindowMinutes")).toInt(60));
            if (idx >= 0) slowWindowSelect_->setCurrentIndex(idx);
        }
        if (slowMinMsInput_ && state.contains(QStringLiteral("slowMinMs")))
            slowMinMsInput_->setValue(state.value(QStringLiteral("slowMinMs")).toInt(100));
    }

    openSection(section, db, tbl);
}

void OlapTsWorkbenchPane::disconnect() {
    ++requestGeneration_; queue_.clear(); activeTask_.reset(); pumpRetryCount_ = 0;
    if (service_) service_->disconnectSession(profileId, database, sessionId_);
    updateControls();
}
void OlapTsWorkbenchPane::openTsOverlayDialog() {
    auto *dlg = new TimeSeriesOverlayDialog(driver_, activeTable_.isEmpty() ? activeDatabase_ : activeTable_,
        [this](const QString &sql) { if (openQueryDraft_) openQueryDraft_(activeDatabase_, sql); }, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose); dlg->show();
}
