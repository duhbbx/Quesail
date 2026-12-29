#include "server_dashboard_pane.hpp"
#include "background_job.hpp"
#include "components.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "search_highlights.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStyle>
#include <QTableView>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

constexpr int kMaxChartPoints = 60;
constexpr int kMaxStatusDisplayChars = 200;

quesail::ui::QuickActionIcon kpiActionIcon(quesail::DashboardKpiIcon icon) {
    using K = quesail::DashboardKpiIcon;
    using I = quesail::ui::QuickActionIcon;
    switch (icon) {
    case K::Qps: return I::Dashboard;
    case K::Connections: return I::Users;
    case K::Threads: return I::Run;
    case K::NetworkIn: return I::Import;
    case K::NetworkOut: return I::Export;
    case K::SlowQuery: return I::Info;
    case K::Uptime: return I::Events;
    case K::CacheHit: return I::Database;
    case K::Storage: return I::Tables;
    case K::Latency: return I::Refresh;
    case K::Lock: return I::Protection;
    case K::Transactions: return I::Compare;
    }
    return I::Bi;
}

QColor seriesColorForSlot(int slot, const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const auto &e = spec.editor;
    switch (slot % 5) {
    case 0: return QColor(c.accent);
    case 1: return QColor(c.success);
    case 2: return QColor(e.keyword.isEmpty() ? c.accentText : e.keyword);
    case 3: return QColor(c.warning);
    case 4: return QColor(c.danger);
    }
    return QColor(c.accent);
}

QString formatAxisTick(double val, quesail::DashboardUnit unit) {
    if (unit == quesail::DashboardUnit::BytesPerSec || unit == quesail::DashboardUnit::Bytes)
        return quesail::formatDashboardBytes(val);
    if (unit == quesail::DashboardUnit::Milliseconds)
        return QString::number(val, 'f', val < 10.0 ? 1 : 0) + QStringLiteral("ms");
    if (unit == quesail::DashboardUnit::Percent)
        return QString::number(val, 'f', 0) + QLatin1Char('%');
    if (val >= 1000.0)
        return QString::number(val / 1000.0, 'f', 1) + QLatin1Char('k');
    if (val < 1.0 && val > 0.0)
        return QString::number(val, 'f', 1);
    return QString::number(val < 10.0 && std::abs(val - std::round(val)) > 0.05 ? val : qRound64(val),
                           'f', val < 10.0 && std::abs(val - std::round(val)) > 0.05 ? 1 : 0);
}

double niceMax(double maxVal) {
    if (!std::isfinite(maxVal) || maxVal <= 0.0)
        return 1.0;
    const double exp = std::floor(std::log10(maxVal));
    const double base = std::pow(10.0, exp);
    const double frac = maxVal / base;
    if (frac <= 1.0) return 1.0 * base;
    if (frac <= 2.0) return 2.0 * base;
    if (frac <= 3.0) return 3.0 * base;
    if (frac <= 5.0) return 5.0 * base;
    if (frac <= 8.0) return 8.0 * base;
    return 10.0 * base;
}

class DashboardWorkerThread final : public QThread {
public:
    DashboardWorkerThread(quesail::ConnectionProfile profile,
                          quesail::ServerDashboardCounters prev,
                          quesail::Cancellation cancel,
                          std::function<void(quesail::ServerDashboardSnapshot)> onDone,
                          QObject *parent)
        : QThread(parent), profile_(std::move(profile)), prev_(std::move(prev)),
          cancel_(std::move(cancel)), onDone_(std::move(onDone)) {}

    void run() override {
        quesail::ui::safeRunWorker(
            "server-dashboard",
            [this] {
                auto snap = quesail::collectServerDashboardSnapshot(profile_, prev_, cancel_);
                if (onDone_)
                    onDone_(std::move(snap));
            },
            [this](const QString &errorMessage) {
                quesail::ServerDashboardSnapshot snap;
                snap.error = errorMessage;
                if (onDone_)
                    onDone_(std::move(snap));
            });
    }

private:
    quesail::ConnectionProfile profile_;
    quesail::ServerDashboardCounters prev_;
    quesail::Cancellation cancel_;
    std::function<void(quesail::ServerDashboardSnapshot)> onDone_;
};

} // namespace

class ServerDashboardPane::StatusVariableModel final : public QAbstractTableModel {
public:
    explicit StatusVariableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setVariables(const QVector<quesail::DashboardStatusVariable> &vars) {
        beginResetModel();
        all_ = vars;
        rebuildFilter();
        endResetModel();
    }

    void setFilter(const QString &text) {
        const QString trimmed = text.trimmed();
        if (trimmed == filter_)
            return;
        beginResetModel();
        filter_ = trimmed;
        rebuildFilter();
        endResetModel();
    }

    int totalCount() const { return all_.size(); }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : visible_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 2;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        return section == 0 ? quesail::trText(QStringLiteral("变量名"))
                            : quesail::trText(QStringLiteral("值"));
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= visible_.size())
            return {};
        const auto &item = all_[visible_[index.row()]];
        if (role == Qt::DisplayRole) {
            const QString &raw = index.column() == 0 ? item.name : item.value;
            return raw.size() > kMaxStatusDisplayChars
                       ? raw.left(kMaxStatusDisplayChars) + QStringLiteral("…")
                       : raw;
        }
        if (role == Qt::ToolTipRole)
            return (index.column() == 0 ? item.name : item.value).left(1024);
        if (role == Qt::FontRole)
            return QFontDatabase::systemFont(QFontDatabase::FixedFont);
        return {};
    }

private:
    void rebuildFilter() {
        visible_.clear();
        visible_.reserve(all_.size());
        for (int i = 0; i < all_.size(); ++i) {
            if (filter_.isEmpty() ||
                all_[i].name.contains(filter_, Qt::CaseInsensitive) ||
                all_[i].value.contains(filter_, Qt::CaseInsensitive)) {
                visible_.push_back(i);
            }
        }
    }

    QVector<quesail::DashboardStatusVariable> all_;
    QVector<int> visible_;
    QString filter_;
};

class ServerDashboardPane::DashboardLineChart final : public QFrame {
public:
    explicit DashboardLineChart(QWidget *parent = nullptr) : QFrame(parent) {
        setObjectName(QStringLiteral("dashboardChartCard"));
        setMouseTracking(true);
        setMinimumHeight(210);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    void configure(const quesail::DashboardChartSpec &spec) {
        if (chartId_ != spec.id || seriesMeta_.size() != spec.series.size()) {
            chartId_ = spec.id;
            points_.clear();
        }
        title_ = spec.title;
        unit_ = spec.unit;
        seriesMeta_ = spec.series;
        update();
    }

    void pushSample(const quesail::DashboardChartSpec &spec, qint64 utcMs) {
        if (chartId_ != spec.id || seriesMeta_.size() != spec.series.size())
            configure(spec);
        title_ = spec.title;
        unit_ = spec.unit;
        seriesMeta_ = spec.series;
        Point pt;
        pt.utcMs = utcMs;
        pt.values.reserve(spec.series.size());
        for (const auto &s : spec.series)
            pt.values.push_back(std::isfinite(s.value) && s.value >= 0.0 ? s.value : 0.0);
        points_.push_back(std::move(pt));
        while (points_.size() > kMaxChartPoints)
            points_.removeFirst();
        update();
    }

    QString chartId() const { return chartId_; }

protected:
    void leaveEvent(QEvent *event) override {
        if (hoverIndex_ >= 0) {
            hoverIndex_ = -1;
            update();
        }
        QFrame::leaveEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (points_.size() < 2) {
            hoverIndex_ = points_.isEmpty() ? -1 : 0;
            update();
            return;
        }
        const QRectF plot = plotRect();
        if (!plot.contains(event->pos())) {
            if (hoverIndex_ >= 0) {
                hoverIndex_ = -1;
                update();
            }
            return;
        }
        const double ratio = qBound(0.0, (event->pos().x() - plot.left()) / qMax(1.0, plot.width()), 1.0);
        const int idx = qBound(0, qRound(ratio * (points_.size() - 1)), points_.size() - 1);
        if (idx != hoverIndex_) {
            hoverIndex_ = idx;
            update();
        }
    }

    void paintEvent(QPaintEvent *) override {
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        // Card surface & subtle border
        const QRectF cardRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(QColor(c.border), 1.0));
        p.setBrush(QColor(c.bgSurface));
        p.drawRoundedRect(cardRect, 10.0, 10.0);

        // Header title
        QFont titleFont = quesail::ui::adjustedFont(font(), 0, 9.0);
        titleFont.setBold(true);
        p.setFont(titleFont);
        p.setPen(QColor(c.textPrimary));
        p.drawText(QRectF(16, 12, width() - 32, 20), Qt::AlignLeft | Qt::AlignVCenter, title_);

        // Multi-series hollow circle legend centered below title
        const bool showLegend = seriesMeta_.size() > 1;
        if (showLegend) {
            QFont legFont = quesail::ui::adjustedFont(font(), -1, 8.0);
            p.setFont(legFont);
            const QFontMetrics fm(legFont);
            double totalW = 0.0;
            for (const auto &s : seriesMeta_)
                totalW += 16.0 + fm.horizontalAdvance(s.label) + 14.0;
            totalW -= 14.0;
            double x = (width() - totalW) * 0.5;
            const double y = 42.0;
            for (const auto &s : seriesMeta_) {
                const QColor col = seriesColorForSlot(s.colorSlot, spec);
                p.setPen(QPen(col, 1.8));
                p.setBrush(QColor(c.bgSurface));
                p.drawEllipse(QPointF(x + 5.0, y), 3.6, 3.6);
                p.setPen(QColor(c.textSecondary));
                p.drawText(QRectF(x + 13.0, y - 8.0, fm.horizontalAdvance(s.label) + 2.0, 16.0),
                           Qt::AlignLeft | Qt::AlignVCenter, s.label);
                x += 16.0 + fm.horizontalAdvance(s.label) + 14.0;
            }
        }

        const double yMax = computeYMax();
        const QRectF plot = plotRect(yMax);

        // Horizontal gridlines & Y ticks
        QFont tickFont = quesail::ui::adjustedFont(font(), -2, 8.0);
        p.setFont(tickFont);
        const QFontMetrics tickFm(tickFont);
        constexpr int kTicks = 4;
        for (int t = 0; t <= kTicks; ++t) {
            const double frac = static_cast<double>(t) / kTicks;
            const double y = plot.bottom() - frac * plot.height();
            p.setPen(QPen(QColor(c.borderSubtle), 1.0));
            p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            p.setPen(QColor(c.textMuted));
            p.drawText(QRectF(10.0, y - 8.0, plot.left() - 18.0, 16.0),
                       Qt::AlignRight | Qt::AlignVCenter, formatAxisTick(yMax * frac, unit_));
        }

        // X time axis labels
        if (!points_.isEmpty()) {
            const int count = points_.size();
            const int labelCount = qMin(count, qMax(2, static_cast<int>(plot.width() / 82.0)));
            p.setPen(QColor(c.textMuted));
            for (int i = 0; i < labelCount; ++i) {
                const int idx = (labelCount == 1) ? 0 : qRound(static_cast<double>(i) * (count - 1) / (labelCount - 1));
                const double x = (count == 1)
                                     ? plot.center().x()
                                     : plot.left() + (static_cast<double>(idx) / (count - 1)) * plot.width();
                const QString ts = QDateTime::fromMSecsSinceEpoch(points_[idx].utcMs).toString(QStringLiteral("HH:mm:ss"));
                const int tw = tickFm.horizontalAdvance(ts) + 4;
                const double lx = qBound(8.0, x - tw * 0.5, qMax(8.0, width() - tw - 8.0));
                p.drawText(QRectF(lx, plot.bottom() + 6.0, tw, 16.0),
                           Qt::AlignCenter, ts);
            }
        }

        if (points_.isEmpty())
            return;

        // Draw smooth cubic curves for each series
        const int nPts = points_.size();
        const auto xAt = [&](int i) {
            if (nPts == 1) return plot.center().x();
            return plot.left() + (static_cast<double>(i) / (nPts - 1)) * plot.width();
        };
        const auto yAt = [&](double v) {
            const double norm = qBound(0.0, v / yMax, 1.0);
            return plot.bottom() - norm * plot.height();
        };

        for (int sIdx = 0; sIdx < seriesMeta_.size(); ++sIdx) {
            const QColor col = seriesColorForSlot(seriesMeta_[sIdx].colorSlot, spec);
            if (nPts == 1) {
                p.setPen(QPen(col, 1.8));
                p.setBrush(col);
                p.drawEllipse(QPointF(xAt(0), yAt(points_[0].values.value(sIdx))), 3.5, 3.5);
                continue;
            }
            QPainterPath linePath;
            linePath.moveTo(xAt(0), yAt(points_[0].values.value(sIdx)));
            for (int i = 1; i < nPts; ++i) {
                const QPointF prev(xAt(i - 1), yAt(points_[i - 1].values.value(sIdx)));
                const QPointF curr(xAt(i), yAt(points_[i].values.value(sIdx)));
                const double midX = (prev.x() + curr.x()) * 0.5;
                linePath.cubicTo(QPointF(midX, prev.y()), QPointF(midX, curr.y()), curr);
            }
            if (seriesMeta_.size() == 1) {
                QPainterPath area = linePath;
                area.lineTo(xAt(nPts - 1), plot.bottom());
                area.lineTo(xAt(0), plot.bottom());
                area.closeSubpath();
                QLinearGradient grad(0, plot.top(), 0, plot.bottom());
                QColor topCol = col;
                topCol.setAlpha(46);
                QColor botCol = col;
                botCol.setAlpha(4);
                grad.setColorAt(0.0, topCol);
                grad.setColorAt(1.0, botCol);
                p.setPen(Qt::NoPen);
                p.setBrush(grad);
                p.drawPath(area);
            }
            p.setPen(QPen(col, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(linePath);
        }

        // Hover crosshair & floating tooltip readout
        if (hoverIndex_ >= 0 && hoverIndex_ < nPts) {
            const double hx = xAt(hoverIndex_);
            p.setPen(QPen(QColor(c.borderFocus), 1.0, Qt::DashLine));
            p.drawLine(QPointF(hx, plot.top()), QPointF(hx, plot.bottom()));

            QStringList lines;
            lines.push_back(QDateTime::fromMSecsSinceEpoch(points_[hoverIndex_].utcMs).toString(QStringLiteral("HH:mm:ss")));
            for (int sIdx = 0; sIdx < seriesMeta_.size(); ++sIdx) {
                const QColor col = seriesColorForSlot(seriesMeta_[sIdx].colorSlot, spec);
                const double val = points_[hoverIndex_].values.value(sIdx);
                p.setPen(QPen(QColor(c.bgSurface), 1.6));
                p.setBrush(col);
                p.drawEllipse(QPointF(hx, yAt(val)), 4.0, 4.0);
                lines.push_back(QStringLiteral("%1: %2")
                                    .arg(seriesMeta_[sIdx].label, quesail::formatDashboardRate(val, unit_)));
            }

            const QFontMetrics fm(tickFont);
            double boxW = 0.0;
            for (const QString &ln : lines)
                boxW = qMax(boxW, static_cast<double>(fm.horizontalAdvance(ln)) + 18.0);
            const double boxH = lines.size() * 16.0 + 10.0;
            double bx = hx + 10.0;
            if (bx + boxW > plot.right())
                bx = hx - boxW - 10.0;
            bx = qMax(plot.left(), bx);
            const double by = plot.top() + 4.0;
            const QRectF tipRect(bx, by, boxW, boxH);
            p.setPen(QPen(QColor(c.border), 1.0));
            p.setBrush(QColor(c.bgCanvas));
            p.drawRoundedRect(tipRect, 6.0, 6.0);
            p.setPen(QColor(c.textPrimary));
            for (int i = 0; i < lines.size(); ++i) {
                p.drawText(QRectF(bx + 9.0, by + 5.0 + i * 16.0, boxW - 18.0, 16.0),
                           Qt::AlignLeft | Qt::AlignVCenter, lines[i]);
            }
        }
    }

private:
    struct Point {
        qint64 utcMs = 0;
        QVector<double> values;
    };

    double computeYMax() const {
        double maxVal = 0.0;
        for (const auto &pt : points_)
            for (double v : pt.values)
                if (v > maxVal) maxVal = v;
        return niceMax(maxVal * 1.12);
    }

    QRectF plotRect() const {
        return plotRect(computeYMax());
    }

    QRectF plotRect(double yMax) const {
        const double top = seriesMeta_.size() > 1 ? 58.0 : 42.0;
        const QFont tickFont = quesail::ui::adjustedFont(font(), -2, 8.0);
        const QFontMetrics tickFm(tickFont);
        double maxTickWidth = 0.0;
        for (int t = 0; t <= 4; ++t) {
            const double frac = static_cast<double>(t) / 4.0;
            const double w = static_cast<double>(tickFm.horizontalAdvance(formatAxisTick(yMax * frac, unit_)));
            if (w > maxTickWidth)
                maxTickWidth = w;
        }
        const double left = qMax(56.0, std::ceil(maxTickWidth) + 22.0);
        constexpr double rightMargin = 20.0;
        return QRectF(left, top, qMax(80.0, width() - left - rightMargin), qMax(70.0, height() - top - 28.0));
    }

    QString chartId_;
    QString title_;
    quesail::DashboardUnit unit_ = quesail::DashboardUnit::Number;
    QVector<quesail::DashboardSeriesSample> seriesMeta_;
    QVector<Point> points_;
    int hoverIndex_ = -1;
};

ServerDashboardPane::ServerDashboardPane(quesail::ConnectionProfile profile,
                                         AuthProvider authenticate,
                                         QWidget *parent)
    : WorkspacePane(parent), profile_(std::move(profile)), authenticate_(std::move(authenticate)) {
    qRegisterMetaType<quesail::ServerDashboardSnapshot>();
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = profile_.database;
    setObjectName(QStringLiteral("serverDashboardPane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top Header Toolbar
    auto *header = new QFrame(this);
    header->setObjectName(QStringLiteral("serverDashboardHeader"));
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(14, 9, 14, 9);
    headerLayout->setSpacing(8);

    auto *dbIcon = new QLabel(header);
    dbIcon->setPixmap(quesail::ui::databaseIcon(profile_.driver).pixmap(18, 18));
    headerLayout->addWidget(dbIcon);

    connNameLabel_ = new QLabel(profile_.name, header);
    connNameLabel_->setObjectName(QStringLiteral("serverDashboardConnName"));
    connNameLabel_->setProperty("i18nSkip", true);
    connNameLabel_->setTextFormat(Qt::PlainText);
    headerLayout->addWidget(connNameLabel_);

    versionBadge_ = new QLabel(quesail::databaseKindName(profile_.driver), header);
    versionBadge_->setObjectName(QStringLiteral("serverDashboardVersionBadge"));
    versionBadge_->setProperty("i18nSkip", true);
    versionBadge_->setTextFormat(Qt::PlainText);
    headerLayout->addWidget(versionBadge_);

    headerLayout->addStretch();

    openMonitorBtn_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("会话与锁监控")),
        QStringLiteral("serverDashboardOpenMonitor"),
        quesail::ui::QuickActionIcon::Bi, header);
    openMonitorBtn_->setToolTip(quesail::trText(QStringLiteral("打开当前连接的会话、锁等待与慢查询监控")));
    headerLayout->addWidget(openMonitorBtn_);
    openMonitorBtn_->setVisible(quesail::supportsDbMonitor(profile_.driver));

    intervalSelect_ = new quesail::ui::Select(header);
    intervalSelect_->setObjectName(QStringLiteral("serverDashboardInterval"));
    intervalSelect_->setAccessibleName(quesail::trText(QStringLiteral("自动刷新间隔")));
    intervalSelect_->setToolTip(quesail::trText(QStringLiteral("设置服务器仪表盘自动采样频率（切到后台标签页时自动暂停）")));
    intervalSelect_->addItem(quesail::trText(QStringLiteral("关闭")), 0);
    intervalSelect_->addItem(QStringLiteral("2s"), 2000);
    intervalSelect_->addItem(QStringLiteral("5s"), 5000);
    intervalSelect_->addItem(QStringLiteral("10s"), 10000);
    intervalSelect_->addItem(QStringLiteral("30s"), 30000);
    intervalSelect_->setCurrentIndex(2); // Default 5s
    headerLayout->addWidget(intervalSelect_);

    refreshBtn_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("刷新")),
        QStringLiteral("serverDashboardRefresh"),
        quesail::ui::QuickActionIcon::Refresh, header);
    refreshBtn_->setToolTip(quesail::trText(QStringLiteral("立即采集一次最新服务器指标")));
    headerLayout->addWidget(refreshBtn_);
    root->addWidget(header);

    // Scrollable main area
    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("serverDashboardScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto *body = new QWidget(scroll);
    body->setObjectName(QStringLiteral("serverDashboardBody"));
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(16, 14, 16, 16);
    bodyLayout->setSpacing(14);

    // Warning banner
    warningBanner_ = new QFrame(body);
    warningBanner_->setObjectName(QStringLiteral("serverDashboardWarningBanner"));
    auto *warnLayout = new QHBoxLayout(warningBanner_);
    warnLayout->setContentsMargins(12, 8, 12, 8);
    warningText_ = new QLabel(warningBanner_);
    warningText_->setObjectName(QStringLiteral("serverDashboardWarningText"));
    warningText_->setWordWrap(true);
    warningText_->setTextFormat(Qt::PlainText);
    warnLayout->addWidget(warningText_, 1);
    bodyLayout->addWidget(warningBanner_);
    warningBanner_->setVisible(false);

    // KPI Cards grid
    kpiContainer_ = new QWidget(body);
    kpiGrid_ = new QGridLayout(kpiContainer_);
    kpiGrid_->setContentsMargins(0, 0, 0, 0);
    kpiGrid_->setHorizontalSpacing(12);
    kpiGrid_->setVerticalSpacing(12);
    bodyLayout->addWidget(kpiContainer_);

    // 2x2 Charts grid
    chartContainer_ = new QWidget(body);
    chartGrid_ = new QGridLayout(chartContainer_);
    chartGrid_->setContentsMargins(0, 0, 0, 0);
    chartGrid_->setHorizontalSpacing(12);
    chartGrid_->setVerticalSpacing(12);
    bodyLayout->addWidget(chartContainer_);

    // Collapsible Status Variables section
    auto *statusCard = new QFrame(body);
    statusCard->setObjectName(QStringLiteral("serverDashboardStatusCard"));
    auto *statusLayout = new QVBoxLayout(statusCard);
    statusLayout->setContentsMargins(14, 10, 14, 12);
    statusLayout->setSpacing(8);

    auto *statusHeader = new QHBoxLayout;
    statusHeader->setSpacing(8);
    statusSectionTitle_ = quesail::trText(QStringLiteral("状态变量"));
    statusToggleBtn_ = new quesail::ui::Button(
        statusSectionTitle_,
        QStringLiteral("serverDashboardStatusToggle"),
        quesail::ui::QuickActionIcon::Down, statusCard);
    statusToggleBtn_->setCheckable(true);
    statusToggleBtn_->setChecked(true);
    statusCountBadge_ = new QLabel(QStringLiteral("0"), statusCard);
    statusCountBadge_->setObjectName(QStringLiteral("serverDashboardStatusCount"));
    statusCountBadge_->setProperty("i18nSkip", true);
    statusHeader->addWidget(statusToggleBtn_);
    statusHeader->addWidget(statusCountBadge_);
    statusHeader->addStretch();
    statusLayout->addLayout(statusHeader);

    statusPanel_ = new QWidget(statusCard);
    statusPanel_->setObjectName(QStringLiteral("serverDashboardStatusPanel"));
    auto *panelLayout = new QVBoxLayout(statusPanel_);
    panelLayout->setContentsMargins(0, 0, 0, 0);
    panelLayout->setSpacing(8);

    statusFilter_ = new quesail::ui::TextInput(statusPanel_);
    statusFilter_->setObjectName(QStringLiteral("serverDashboardStatusFilter"));
    statusFilter_->setPlaceholderText(quesail::trText(QStringLiteral("筛选状态变量")));
    statusFilter_->setClearButtonEnabled(true);
    statusFilter_->addAction(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false),
                             QLineEdit::LeadingPosition);
    panelLayout->addWidget(statusFilter_);

    statusModel_ = new StatusVariableModel(this);
    statusTable_ = new QTableView(statusPanel_);
    statusTable_->setObjectName(QStringLiteral("serverDashboardStatusTable"));
    statusTable_->setModel(statusModel_);
    statusTable_->verticalHeader()->setVisible(false);
    statusTable_->setAlternatingRowColors(true);
    statusTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    statusTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    statusTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    statusTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    statusTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    statusTable_->setColumnWidth(0, 320);
    statusTable_->setMinimumHeight(240);
    statusTable_->setMaximumHeight(420);
    quesail::ui::bindViewSearchHighlight(statusTable_, statusFilter_);
    panelLayout->addWidget(statusTable_);
    statusLayout->addWidget(statusPanel_);
    bodyLayout->addWidget(statusCard);
    bodyLayout->addStretch();

    scroll->setWidget(body);
    root->addWidget(scroll, 1);

    refreshTimer_ = new QTimer(this);
    refreshTimer_->setInterval(5000);

    connect(refreshTimer_, &QTimer::timeout, this, [this] {
        if (isVisible() && !autoPausedByErrors_)
            startRefresh();
    });
    connect(intervalSelect_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &ServerDashboardPane::onIntervalChanged);
    connect(refreshBtn_, &QToolButton::clicked, this, [this] {
        consecutiveErrors_ = 0;
        autoPausedByErrors_ = false;
        startRefresh();
        updateIntervalTimerState();
    });
    connect(openMonitorBtn_, &QToolButton::clicked, this, [this] {
        emit openSessionMonitorRequested(profile_.id);
    });
    connect(statusToggleBtn_, &QToolButton::toggled, this, [this](bool expanded) {
        statusPanel_->setVisible(expanded);
        quesail::ui::setButtonIcon(statusToggleBtn_, expanded ? quesail::ui::QuickActionIcon::Down
                                                              : quesail::ui::QuickActionIcon::Next);
    });
    connect(statusFilter_, &QLineEdit::textChanged, this, [this](const QString &text) {
        statusModel_->setFilter(text);
    });
    auto *copyShortcut = new QShortcut(QKeySequence::Copy, statusTable_);
    copyShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(copyShortcut, &QShortcut::activated, this, &ServerDashboardPane::copySelectedStatusRows);

    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    applyThemeStyles();
}

ServerDashboardPane::~ServerDashboardPane() {
    if (refreshTimer_)
        refreshTimer_->stop();
    stopActiveWorker();
}

void ServerDashboardPane::applyThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(
        QStringLiteral(R"(
            QFrame#serverDashboardHeader { background:%1; border-bottom:1px solid %2; }
            QLabel#serverDashboardConnName { color:%3; font-weight:650; }
            QLabel#serverDashboardVersionBadge { color:%4; background:%5; border:1px solid %2; border-radius:6px; padding:2px 8px; }
            QScrollArea#serverDashboardScroll, QWidget#serverDashboardBody { background:%6; border:0; }
            QFrame#dashboardKpiCard, QFrame#serverDashboardStatusCard { background:%7; border:1px solid %8; border-radius:10px; }
            QLabel#dashboardKpiTitle { color:%4; font-size:12px; background:transparent; border:0; }
            QLabel#dashboardKpiValue { color:%3; font-size:20px; font-weight:700; background:transparent; border:0; }
            QLabel#dashboardKpiSub { color:%9; font-size:11px; background:transparent; border:0; }
            QLabel#serverDashboardStatusCount { color:%4; background:%5; border:1px solid %2; border-radius:9px; padding:1px 8px; font-size:11px; }
            QFrame#serverDashboardWarningBanner { background:%10; border:1px solid %11; border-radius:8px; }
            QLabel#serverDashboardWarningText { color:%11; background:transparent; border:0; }
            QFrame#serverDashboardWarningBanner[error="true"] { background:%12; border-color:%13; }
            QLabel#serverDashboardWarningText[error="true"] { color:%13; }
            QTableView#serverDashboardStatusTable { background:%7; border:1px solid %2; border-radius:6px; gridline-color:%2; color:%3; }
            QTableView#serverDashboardStatusTable QHeaderView::section { background:%5; color:%4; border:0; border-bottom:1px solid %2; padding:5px 8px; }
        )")
            .arg(c.bgPanelHeader, c.borderSubtle, c.textPrimary, c.textSecondary, c.bgSubtle,
                 c.bgCanvas, c.bgSurface, c.border, c.textMuted, c.badgeTestBg)
            .arg(c.badgeTestFg, c.badgeProdBg, c.badgeProdFg));
    for (auto *chart : charts_)
        chart->update();
}

void ServerDashboardPane::hideEvent(QHideEvent *event) {
    WorkspacePane::hideEvent(event);
    if (refreshTimer_->isActive()) {
        refreshTimer_->stop();
        pausedByVisibility_ = true;
    }
}

void ServerDashboardPane::showEvent(QShowEvent *event) {
    WorkspacePane::showEvent(event);
    if (pausedByVisibility_) {
        pausedByVisibility_ = false;
        updateIntervalTimerState();
        if (!autoPausedByErrors_)
            startRefresh();
    } else if (!initialRefreshDone_) {
        initialRefreshDone_ = true;
        QTimer::singleShot(0, this, [this] {
            if (isVisible()) {
                startRefresh();
                updateIntervalTimerState();
            }
        });
    }
}

void ServerDashboardPane::onIntervalChanged() {
    autoPausedByErrors_ = false;
    consecutiveErrors_ = 0;
    updateIntervalTimerState();
}

void ServerDashboardPane::updateIntervalTimerState() {
    const int ms = refreshIntervalMs();
    if (ms <= 0 || autoPausedByErrors_ || !isVisible()) {
        refreshTimer_->stop();
        return;
    }
    refreshTimer_->setInterval(ms);
    if (!refreshTimer_->isActive())
        refreshTimer_->start();
}

int ServerDashboardPane::refreshIntervalMs() const {
    return intervalSelect_ ? intervalSelect_->currentData().toInt() : 0;
}

bool ServerDashboardPane::isRefreshTimerActive() const {
    return refreshTimer_ && refreshTimer_->isActive();
}

int ServerDashboardPane::kpiCardCount() const {
    return kpiIds_.size();
}

int ServerDashboardPane::chartCount() const {
    return charts_.size();
}

void ServerDashboardPane::stopActiveWorker() {
    if (cancel_)
        cancel_->store(true);
    if (activeThread_) {
        activeThread_->wait(2000);
        activeThread_ = nullptr;
    }
    cancel_.reset();
}

void ServerDashboardPane::startRefresh() {
    if (activeThread_ && activeThread_->isRunning())
        return;
    quesail::ConnectionProfile target = profile_;
    if (authenticate_) {
        const auto resolved = authenticate_(profile_.id);
        if (!resolved)
            return;
        target = *resolved;
        profile_ = *resolved;
    }
    cancel_ = quesail::cancellation();
    refreshBtn_->setEnabled(false);

    auto *thread = new DashboardWorkerThread(
        target, lastCounters_, cancel_,
        [guard = QPointer<ServerDashboardPane>(this)](quesail::ServerDashboardSnapshot snap) {
            if (!guard)
                return;
            QMetaObject::invokeMethod(guard, [guard, snap = std::move(snap)]() mutable {
                if (!guard)
                    return;
                guard->refreshBtn_->setEnabled(true);
                if (!snap.cancelled)
                    guard->applySnapshot(snap);
            }, Qt::QueuedConnection);
        },
        this);
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void ServerDashboardPane::setWarningBanner(const QString &text, bool isError) {
    const QString prop = isError ? QStringLiteral("true") : QStringLiteral("false");
    if (warningBanner_->property("error").toString() != prop) {
        warningBanner_->setProperty("error", prop);
        warningText_->setProperty("error", prop);
        warningBanner_->style()->unpolish(warningBanner_);
        warningBanner_->style()->polish(warningBanner_);
        warningText_->style()->unpolish(warningText_);
        warningText_->style()->polish(warningText_);
    }
    warningText_->setText(text);
    warningBanner_->setVisible(!text.isEmpty());
}

void ServerDashboardPane::rebuildKpiCards(const QVector<quesail::DashboardKpiCard> &cards) {
    QStringList nextIds;
    nextIds.reserve(cards.size());
    for (const auto &card : cards)
        nextIds.push_back(card.id);

    if (nextIds == kpiIds_ && kpiValues_.size() == cards.size()) {
        for (int i = 0; i < cards.size(); ++i) {
            kpiValues_[i]->setText(cards[i].value);
            kpiSubtitles_[i]->setText(cards[i].subtitle);
            kpiSubtitles_[i]->setVisible(!cards[i].subtitle.isEmpty());
        }
        return;
    }

    while (auto *item = kpiGrid_->takeAt(0)) {
        if (auto *w = item->widget())
            w->deleteLater();
        delete item;
    }
    kpiIds_ = nextIds;
    kpiValues_.clear();
    kpiSubtitles_.clear();

    const int cols = 4;
    for (int i = 0; i < cards.size(); ++i) {
        const auto &c = cards[i];
        auto *card = new QFrame(kpiContainer_);
        card->setObjectName(QStringLiteral("dashboardKpiCard"));
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(14, 12, 14, 12);
        layout->setSpacing(6);

        auto *top = new QHBoxLayout;
        top->setSpacing(6);
        auto *icon = new QLabel(card);
        icon->setPixmap(quesail::ui::quickActionIcon(kpiActionIcon(c.icon), false).pixmap(15, 15));
        auto *title = new QLabel(c.title, card);
        title->setObjectName(QStringLiteral("dashboardKpiTitle"));
        title->setTextFormat(Qt::PlainText);
        top->addWidget(icon);
        top->addWidget(title, 1);
        layout->addLayout(top);

        auto *value = new QLabel(c.value, card);
        value->setObjectName(QStringLiteral("dashboardKpiValue"));
        value->setProperty("i18nSkip", true);
        value->setTextFormat(Qt::PlainText);
        layout->addWidget(value);

        auto *sub = new QLabel(c.subtitle, card);
        sub->setObjectName(QStringLiteral("dashboardKpiSub"));
        sub->setProperty("i18nSkip", true);
        sub->setTextFormat(Qt::PlainText);
        layout->addWidget(sub);
        sub->setVisible(!c.subtitle.isEmpty());

        kpiGrid_->addWidget(card, i / cols, i % cols);
        kpiValues_.push_back(value);
        kpiSubtitles_.push_back(sub);
    }
}

void ServerDashboardPane::updateCharts(const QVector<quesail::DashboardChartSpec> &specs, qint64 utcMs) {
    bool needsRebuild = charts_.size() != specs.size();
    if (!needsRebuild) {
        for (int i = 0; i < specs.size(); ++i) {
            if (charts_[i]->chartId() != specs[i].id) {
                needsRebuild = true;
                break;
            }
        }
    }
    if (needsRebuild) {
        while (auto *item = chartGrid_->takeAt(0)) {
            if (auto *w = item->widget())
                w->deleteLater();
            delete item;
        }
        charts_.clear();
        for (int i = 0; i < specs.size(); ++i) {
            auto *chart = new DashboardLineChart(chartContainer_);
            chart->configure(specs[i]);
            chartGrid_->addWidget(chart, i / 2, i % 2);
            charts_.push_back(chart);
        }
    }
    for (int i = 0; i < specs.size(); ++i)
        charts_[i]->pushSample(specs[i], utcMs);
}

void ServerDashboardPane::applySnapshot(const quesail::ServerDashboardSnapshot &snapshot) {
    if (!snapshot.error.isEmpty()) {
        ++consecutiveErrors_;
        QString msg = snapshot.error;
        if (quesail::shouldPauseMonitorAutoRefresh(true, snapshot.error, consecutiveErrors_, 3)) {
            autoPausedByErrors_ = true;
            refreshTimer_->stop();
            msg = quesail::isAuthenticationFailureError(snapshot.error)
                ? quesail::trText(QStringLiteral("认证失败，已自动暂停刷新以避免触发安全风控：%1")).arg(snapshot.error)
                : quesail::trText(QStringLiteral("连续采样失败 3 次，已自动暂停刷新：%1")).arg(snapshot.error);
        }
        setWarningBanner(msg, true);
        return;
    }
    consecutiveErrors_ = 0;
    lastCounters_ = snapshot.nextCounters;

    if (!snapshot.serverVersion.isEmpty())
        versionBadge_->setText(snapshot.serverVersion);

    if (!snapshot.warnings.isEmpty())
        setWarningBanner(snapshot.warnings.join(QLatin1Char('\n')), false);
    else
        setWarningBanner({}, false);

    rebuildKpiCards(snapshot.kpiCards);
    updateCharts(snapshot.charts, snapshot.capturedAtUtcMs);

    if (!snapshot.statusSectionTitle.isEmpty()) {
        statusSectionTitle_ = snapshot.statusSectionTitle;
        statusToggleBtn_->setText(statusSectionTitle_);
    }
    statusModel_->setVariables(snapshot.statusVariables);
    statusCountBadge_->setText(QString::number(statusModel_->totalCount()));
}

void ServerDashboardPane::copySelectedStatusRows() {
    auto *sel = statusTable_->selectionModel();
    if (!sel)
        return;
    const auto rows = sel->selectedRows();
    if (rows.isEmpty())
        return;
    QStringList out;
    for (const auto &idx : rows) {
        out.push_back(statusModel_->data(statusModel_->index(idx.row(), 0), Qt::ToolTipRole).toString() +
                      QLatin1Char('\t') +
                      statusModel_->data(statusModel_->index(idx.row(), 1), Qt::ToolTipRole).toString());
    }
    QApplication::clipboard()->setText(out.join(QLatin1Char('\n')));
}
