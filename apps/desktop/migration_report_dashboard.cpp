#include "migration_report_dashboard.hpp"
#include "quesail/i18n.hpp"

#include "components.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/migration_assessment.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

QString formatElapsedDuration(qint64 ms) {
    if (ms < 0)
        ms = 0;
    if (ms < 1000)
        return QStringLiteral("%1 ms").arg(ms);
    if (ms < 60000)
        return QStringLiteral("%1 s").arg(QString::number(static_cast<double>(ms) / 1000.0, 'f', 2));
    const qint64 totalSec = ms / 1000;
    const qint64 min = totalSec / 60;
    const qint64 sec = totalSec % 60;
    if (min < 60)
        return QStringLiteral("%1m %2s").arg(min).arg(sec);
    const qint64 hr = min / 60;
    return QStringLiteral("%1h %2m %3s").arg(hr).arg(min % 60).arg(sec);
}

class NumericSortTableItem final : public QTableWidgetItem {
public:
    explicit NumericSortTableItem(const QString &text, double sortValue)
        : QTableWidgetItem(text) {
        setData(Qt::UserRole, sortValue);
    }

    bool operator<(const QTableWidgetItem &other) const override {
        const QVariant a = data(Qt::UserRole);
        const QVariant b = other.data(Qt::UserRole);
        if (a.isValid() && b.isValid())
            return a.toDouble() < b.toDouble();
        return QTableWidgetItem::operator<(other);
    }
};

QIcon iconForMigrationKind(quesail::MigrationObjectKind kind, const QColor &tint) {
    using K = quesail::MigrationObjectKind;
    using I = quesail::ui::QuickActionIcon;
    switch (kind) {
    case K::Table: return quesail::ui::quickActionIcon(I::Tables, true, tint);
    case K::TableData: return quesail::ui::quickActionIcon(I::Database, true, tint);
    case K::View:
    case K::MaterializedView: return quesail::ui::quickActionIcon(I::Views, true, tint);
    case K::Function: return quesail::ui::quickActionIcon(I::Functions, true, tint);
    case K::Procedure:
    case K::Package: return quesail::ui::quickActionIcon(I::Procedures, true, tint);
    case K::Sequence: return quesail::ui::quickActionIcon(I::Sequence, true, tint);
    case K::Index: return quesail::ui::quickActionIcon(I::Key, true, tint);
    case K::Constraint: return quesail::ui::quickActionIcon(I::Protection, true, tint);
    case K::ForeignKey: return quesail::ui::quickActionIcon(I::Link, true, tint);
    case K::Trigger: return quesail::ui::quickActionIcon(I::Automation, true, tint);
    case K::DbLink: return quesail::ui::quickActionIcon(I::Network, true, tint);
    case K::Type: return quesail::ui::quickActionIcon(I::Columns, true, tint);
    }
    return quesail::ui::quickActionIcon(I::Info, true, tint);
}

QString statusDisplayText(const QString &rawStatus) {
    if (rawStatus == QLatin1String("success")) return QStringLiteral("成功");
    if (rawStatus == QLatin1String("warning")) return QStringLiteral("告警");
    if (rawStatus == QLatin1String("failed")) return QStringLiteral("失败");
    if (rawStatus == QLatin1String("skipped")) return QStringLiteral("跳过");
    if (rawStatus == QLatin1String("resolved")) return QStringLiteral("已修复");
    if (rawStatus == QLatin1String("paused")) return QStringLiteral("已暂停");
    if (rawStatus == QLatin1String("cancelled")) return QStringLiteral("已取消");
    if (rawStatus == QLatin1String("pending")) return QStringLiteral("待执行");
    return rawStatus;
}

} // namespace

// ============================================================================
// Custom QPainter Chart Widgets
// ============================================================================
class MigrationReportDashboard::HealthGaugeChart final : public QWidget {
public:
    explicit HealthGaugeChart(QWidget *parent = nullptr) : QWidget(parent) {
        setObjectName(QStringLiteral("transferReportHealthGauge"));
        setFixedSize(128, 128);
    }

    void setScore(int score, const QString &grade, bool hasData) {
        score_ = qBound(0, score, 100);
        grade_ = grade;
        hasData_ = hasData;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());

        const qreal stroke = 11.0;
        const QRectF arcRect(stroke, stroke, width() - 2.0 * stroke, height() - 2.0 * stroke);

        QColor ringColor(pal.border);
        ringColor.setAlpha(120);
        p.setPen(QPen(ringColor, stroke, Qt::SolidLine, Qt::RoundCap));
        p.drawEllipse(arcRect);

        QColor fgColor(pal.textMuted);
        if (hasData_) {
            if (score_ >= 90)
                fgColor = QColor(pal.success);
            else if (score_ >= 75)
                fgColor = QColor(pal.accent);
            else if (score_ >= 50)
                fgColor = QColor(pal.warning);
            else
                fgColor = QColor(pal.danger);

            p.setPen(QPen(fgColor, stroke, Qt::SolidLine, Qt::RoundCap));
            const int spanAngle = -static_cast<int>(std::lround((score_ / 100.0) * 360.0 * 16.0));
            p.drawArc(arcRect, 90 * 16, spanAngle);
        }

        QFont scoreFont = font();
        scoreFont.setPointSize(21);
        scoreFont.setBold(true);
        p.setFont(scoreFont);
        p.setPen(hasData_ ? fgColor : QColor(pal.textMuted));
        p.drawText(QRectF(0, 26, width(), 44), Qt::AlignCenter,
                   hasData_ ? QString::number(score_) : QStringLiteral("--"));

        QFont subFont = font();
        subFont.setPointSize(10);
        subFont.setBold(true);
        p.setFont(subFont);
        p.setPen(QColor(pal.textSecondary));
        p.drawText(QRectF(0, 68, width(), 26), Qt::AlignCenter,
                   hasData_ ? grade_ : QStringLiteral("暂无数据"));
    }

private:
    int score_ = 0;
    QString grade_;
    bool hasData_ = false;
};

class MigrationReportDashboard::StatusDonutChart final : public QWidget {
public:
    struct Slice {
        QString label;
        int count = 0;
        QColor color;
    };

    explicit StatusDonutChart(QWidget *parent = nullptr) : QWidget(parent) {
        setObjectName(QStringLiteral("transferReportStatusDonut"));
        setMinimumSize(280, 185);
    }

    void setSlices(QVector<Slice> slices) {
        slices_ = std::move(slices);
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());

        int total = 0;
        for (const auto &s : slices_)
            total += qMax(0, s.count);

        const int diameter = qMin(height() - 20, qMin(160, width() / 2));
        const QRectF ringRect(12, (height() - diameter) / 2.0, diameter, diameter);

        if (total <= 0) {
            p.setPen(QPen(QColor(pal.border), 14.0));
            p.drawEllipse(ringRect.adjusted(10, 10, -10, -10));
            p.setPen(QColor(pal.textMuted));
            p.drawText(rect(), Qt::AlignCenter, quesail::trText(QStringLiteral("暂无对象状态数据")));
            return;
        }

        const QRectF arcRect = ringRect.adjusted(14, 14, -14, -14);
        int startAngle = 90 * 16;
        for (const auto &s : slices_) {
            if (s.count <= 0)
                continue;
            const int span = -static_cast<int>(std::lround((static_cast<double>(s.count) / total) * 360.0 * 16.0));
            if (span == 0)
                continue;
            p.setPen(QPen(s.color, 22.0, Qt::SolidLine, Qt::FlatCap));
            p.drawArc(arcRect, startAngle, span);
            startAngle += span;
        }

        QFont bigFont = font();
        bigFont.setPointSize(15);
        bigFont.setBold(true);
        p.setFont(bigFont);
        p.setPen(QColor(pal.textPrimary));
        p.drawText(arcRect, Qt::AlignCenter, QString::number(total));

        QFont legendFont = font();
        legendFont.setPointSize(11);
        const int legendX = static_cast<int>(ringRect.right()) + 22;
        const int rowH = 26;
        int y = qMax(14, (height() - slices_.size() * rowH) / 2);

        for (const auto &s : slices_) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.color);
            p.drawRoundedRect(QRectF(legendX, y + 6, 10, 10), 3, 3);

            const double pct = (100.0 * s.count) / total;
            p.setFont(legendFont);
            p.setPen(QColor(pal.textPrimary));
            const QString txt = QStringLiteral("%1: %2 (%3%)")
                                    .arg(s.label)
                                    .arg(s.count)
                                    .arg(QString::number(pct, 'f', 1));
            p.drawText(QRectF(legendX + 18, y, qMax(60, width() - legendX - 24), rowH),
                       Qt::AlignVCenter | Qt::AlignLeft, txt);
            y += rowH;
        }
    }

private:
    QVector<Slice> slices_;
};

class MigrationReportDashboard::HorizontalBarChart final : public QWidget {
public:
    struct BarItem {
        QString label;
        double value = 0.0;
        QString valueText;
        QColor color;
    };

    explicit HorizontalBarChart(const QString &objectName, const QString &emptyMessage, QWidget *parent = nullptr)
        : QWidget(parent), emptyMessage_(emptyMessage) {
        setObjectName(objectName);
        setMinimumSize(300, 185);
    }

    void setItems(QVector<BarItem> items) {
        items_ = std::move(items);
        const int neededH = qMax(185, static_cast<int>(items_.size()) * 28 + 18);
        setMinimumHeight(neededH);
        updateGeometry();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());

        if (items_.isEmpty()) {
            p.setPen(QColor(pal.textMuted));
            p.drawText(rect(), Qt::AlignCenter, emptyMessage_);
            return;
        }

        double maxVal = 0.0;
        for (const auto &it : items_)
            maxVal = qMax(maxVal, it.value);
        if (maxVal <= 0.0)
            maxVal = 1.0;

        const int leftColW = qMin(160, qMax(108, width() / 3));
        const int rightColW = 112;
        const int barX = leftColW + 8;
        const int barW = qMax(40, width() - barX - rightColW - 12);
        const int rowH = 26;
        int y = 10;

        QFont labelFont = font();
        labelFont.setPointSize(11);
        const QFontMetrics fm(labelFont);

        QColor trackColor(pal.border);
        trackColor.setAlpha(65);

        for (const auto &it : items_) {
            p.setFont(labelFont);
            p.setPen(QColor(pal.textPrimary));
            const QString elidedLbl = fm.elidedText(it.label, Qt::ElideRight, leftColW - 6);
            p.drawText(QRectF(4, y, leftColW - 6, rowH), Qt::AlignVCenter | Qt::AlignLeft, elidedLbl);

            const QRectF trackRect(barX, y + 7, barW, 12);
            p.setPen(Qt::NoPen);
            p.setBrush(trackColor);
            p.drawRoundedRect(trackRect, 5, 5);

            const qreal fillRatio = qBound(0.0, it.value / maxVal, 1.0);
            if (it.value > 0.0) {
                const qreal fillW = qMax<qreal>(4.0, barW * fillRatio);
                p.setBrush(it.color);
                p.drawRoundedRect(QRectF(barX, y + 7, fillW, 12), 5, 5);
            }

            p.setPen(QColor(pal.textSecondary));
            p.drawText(QRectF(barX + barW + 8, y, rightColW, rowH),
                       Qt::AlignVCenter | Qt::AlignRight, it.valueText);
            y += rowH;
        }
    }

private:
    QString emptyMessage_;
    QVector<BarItem> items_;
};

class MigrationReportDashboard::ObjectKindStackedChart final : public QWidget {
public:
    explicit ObjectKindStackedChart(QWidget *parent = nullptr) : QWidget(parent) {
        setObjectName(QStringLiteral("transferReportKindStackedChart"));
        setMinimumSize(300, 185);
    }

    void setKindStats(QVector<quesail::MigrationObjectKindStat> stats) {
        stats_ = std::move(stats);
        const int neededH = qMax(185, static_cast<int>(stats_.size()) * 26 + 34);
        setMinimumHeight(neededH);
        updateGeometry();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());

        if (stats_.isEmpty()) {
            p.setPen(QColor(pal.textMuted));
            p.drawText(rect(), Qt::AlignCenter, quesail::trText(QStringLiteral("暂无对象分类统计")));
            return;
        }

        int maxTotal = 1;
        for (const auto &s : stats_)
            maxTotal = qMax(maxTotal, s.total);

        const QColor cSuccess(pal.success);
        const QColor cWarning(pal.warning);
        const QColor cFailed(pal.danger);
        const QColor cSkipped(pal.textMuted);

        // Top compact legend
        QFont smallFont = font();
        smallFont.setPointSize(10);
        p.setFont(smallFont);
        int lx = 6;
        for (const auto &pair : {qMakePair(QStringLiteral("成功"), cSuccess),
                                qMakePair(QStringLiteral("告警"), cWarning),
                                qMakePair(QStringLiteral("失败"), cFailed),
                                qMakePair(QStringLiteral("跳过"), cSkipped)}) {
            p.setPen(Qt::NoPen);
            p.setBrush(pair.second);
            p.drawRoundedRect(QRectF(lx, 5, 9, 9), 2, 2);
            p.setPen(QColor(pal.textSecondary));
            p.drawText(QRectF(lx + 13, 0, 38, 20), Qt::AlignVCenter | Qt::AlignLeft, pair.first);
            lx += 52;
        }

        const int leftColW = 104;
        const int rightColW = 68;
        const int barX = leftColW + 6;
        const int barW = qMax(40, width() - barX - rightColW - 8);
        const int rowH = 24;
        int y = 24;

        QFont labelFont = font();
        labelFont.setPointSize(11);
        const QFontMetrics fm(labelFont);

        QColor trackColor(pal.border);
        trackColor.setAlpha(55);

        for (const auto &s : stats_) {
            p.setFont(labelFont);
            p.setPen(QColor(pal.textPrimary));
            const QString kindLbl = fm.elidedText(quesail::migrationObjectKindLabel(s.kind), Qt::ElideRight, leftColW - 4);
            p.drawText(QRectF(4, y, leftColW - 4, rowH), Qt::AlignVCenter | Qt::AlignLeft, kindLbl);

            const QRectF track(barX, y + 6, barW, 12);
            p.setPen(Qt::NoPen);
            p.setBrush(trackColor);
            p.drawRoundedRect(track, 4, 4);

            const qreal totalW = barW * (static_cast<qreal>(s.total) / maxTotal);
            qreal curX = barX;
            const int okCnt = s.success + s.resolved;
            auto drawSegment = [&](int cnt, const QColor &col) {
                if (cnt <= 0 || s.total <= 0)
                    return;
                const qreal segW = totalW * (static_cast<qreal>(cnt) / s.total);
                p.setBrush(col);
                p.drawRect(QRectF(curX, y + 6, segW, 12));
                curX += segW;
            };
            drawSegment(okCnt, cSuccess);
            drawSegment(s.warning, cWarning);
            drawSegment(s.failed, cFailed);
            drawSegment(s.skipped, cSkipped);

            p.setPen(QColor(pal.textSecondary));
            p.drawText(QRectF(barX + barW + 6, y, rightColW, rowH),
                       Qt::AlignVCenter | Qt::AlignRight,
                       QStringLiteral("%1/%2").arg(okCnt + s.warning).arg(s.total));
            y += rowH;
        }
    }

private:
    QVector<quesail::MigrationObjectKindStat> stats_;
};

// ============================================================================
// MigrationReportDashboard Implementation
// ============================================================================
MigrationReportDashboard::MigrationReportDashboard(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("transferReportDashboard"));
    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 6, 0, 0);
    rootLayout->setSpacing(6);

    const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    // 1. Header Toolbar
    auto *topRow = new QHBoxLayout;
    topRow->setSpacing(6);
    auto *titleIconLbl = new QLabel(this);
    titleIconLbl->setPixmap(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Bi, true, QColor(pal.accent)).pixmap(20, 20));
    auto *titleLbl = new QLabel(QStringLiteral("迁移过程综合分析与详细报告"), this);
    titleLbl->setStyleSheet(QStringLiteral("font-weight:600;font-size:13px;"));

    exportHtmlBtn_ = new quesail::ui::Button(QStringLiteral("导出报告 HTML"),
                                             QStringLiteral("transferDashboardExportHtml"),
                                             quesail::ui::QuickActionIcon::Export,
                                             this);
    exportPdfBtn_ = new quesail::ui::Button(QStringLiteral("导出报告 PDF"),
                                            QStringLiteral("transferDashboardExportPdf"),
                                            quesail::ui::QuickActionIcon::Export,
                                            this);
    exportDocxBtn_ = new quesail::ui::Button(QStringLiteral("导出报告 Word"),
                                             QStringLiteral("transferDashboardExportDocx"),
                                             quesail::ui::QuickActionIcon::Export,
                                             this);
    exportCsvBtn_ = new quesail::ui::Button(QStringLiteral("导出明细 CSV"),
                                            QStringLiteral("transferDashboardExportCsv"),
                                            quesail::ui::QuickActionIcon::Export,
                                            this);

    topRow->addWidget(titleIconLbl);
    topRow->addWidget(titleLbl);
    topRow->addStretch();
    topRow->addWidget(exportHtmlBtn_);
    topRow->addWidget(exportPdfBtn_);
    topRow->addWidget(exportDocxBtn_);
    topRow->addWidget(exportCsvBtn_);
    rootLayout->addLayout(topRow);

    connect(exportHtmlBtn_, &QToolButton::clicked, this, &MigrationReportDashboard::exportHtmlRequested);
    connect(exportPdfBtn_, &QToolButton::clicked, this, &MigrationReportDashboard::exportPdfRequested);
    connect(exportDocxBtn_, &QToolButton::clicked, this, &MigrationReportDashboard::exportDocxRequested);
    connect(exportCsvBtn_, &QToolButton::clicked, this, &MigrationReportDashboard::exportCsvRequested);

    // 2. Scrollable Dashboard Canvas
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *canvas = new QWidget(scroll);
    auto *canvasLayout = new QVBoxLayout(canvas);
    canvasLayout->setContentsMargins(2, 2, 6, 8);
    canvasLayout->setSpacing(10);

    // A. Health & Executive Evaluation Card
    auto *heroCard = new QFrame(canvas);
    quesail::ui::styleCardPanel(heroCard);
    auto *heroRow = new QHBoxLayout(heroCard);
    heroRow->setContentsMargins(14, 12, 14, 12);
    heroRow->setSpacing(14);

    healthGauge_ = new HealthGaugeChart(heroCard);
    heroRow->addWidget(healthGauge_, 0, Qt::AlignVCenter);

    auto *heroRight = new QVBoxLayout;
    heroRight->setSpacing(6);
    auto *heroMetaRow = new QHBoxLayout;
    heroMetaRow->setSpacing(8);
    routeMetaLabel_ = new QLabel(QStringLiteral("暂无已完成的迁移报告，执行迁移后自动生成详细诊断分析。"), heroCard);
    routeMetaLabel_->setStyleSheet(QStringLiteral("font-weight:600;"));
    routeMetaLabel_->setWordWrap(true);
    healthGradeBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未评估"), QStringLiteral("neutral"), heroCard);
    healthGradeBadge_->setObjectName(QStringLiteral("transferReportHealthGradeBadge"));
    heroMetaRow->addWidget(routeMetaLabel_, 1);
    heroMetaRow->addWidget(healthGradeBadge_);

    executiveSummaryLabel_ = new QLabel(heroCard);
    executiveSummaryLabel_->setObjectName(QStringLiteral("transferReportExecutiveSummary"));
    executiveSummaryLabel_->setWordWrap(true);
    executiveSummaryLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    executiveSummaryLabel_->setStyleSheet(QStringLiteral("line-height:1.45;"));

    heroRight->addLayout(heroMetaRow);
    heroRight->addWidget(executiveSummaryLabel_);
    heroRow->addLayout(heroRight, 1);
    canvasLayout->addWidget(heroCard);

    // B. Six Rich-Icon KPI Cards Grid (2x3)
    auto *kpiGrid = new QGridLayout;
    kpiGrid->setHorizontalSpacing(8);
    kpiGrid->setVerticalSpacing(8);

    auto makeKpiCard = [&](int row, int col, const QString &objName,
                           quesail::ui::QuickActionIcon icon, const QColor &tint,
                           const QString &title) -> KpiCardWidgets {
        auto *card = new QFrame(canvas);
        card->setObjectName(objName);
        quesail::ui::styleCardPanel(card);
        auto *h = new QHBoxLayout(card);
        h->setContentsMargins(12, 10, 12, 10);
        h->setSpacing(10);

        auto *iconLbl = new QLabel(card);
        iconLbl->setFixedSize(34, 34);
        iconLbl->setAlignment(Qt::AlignCenter);
        iconLbl->setPixmap(quesail::ui::quickActionIcon(icon, true, tint).pixmap(28, 28));

        auto *v = new QVBoxLayout;
        v->setSpacing(2);
        auto *kLbl = new QLabel(title, card);
        kLbl->setObjectName(QStringLiteral("muted"));
        auto *valLbl = new QLabel(QStringLiteral("-"), card);
        valLbl->setStyleSheet(QStringLiteral("font-size:15px;font-weight:700;"));
        valLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        auto *subLbl = new QLabel(QStringLiteral("-"), card);
        subLbl->setObjectName(QStringLiteral("muted"));
        subLbl->setWordWrap(true);
        subLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);

        v->addWidget(kLbl);
        v->addWidget(valLbl);
        v->addWidget(subLbl);
        h->addWidget(iconLbl, 0, Qt::AlignTop);
        h->addLayout(v, 1);
        kpiGrid->addWidget(card, row, col);
        return {valLbl, subLbl};
    };

    kpiObjects_ = makeKpiCard(0, 0, QStringLiteral("transferKpiObjects"),
                              quesail::ui::QuickActionIcon::Tables, QColor(pal.accent),
                              QStringLiteral("迁移与创建对象"));
    kpiRows_ = makeKpiCard(0, 1, QStringLiteral("transferKpiRows"),
                           quesail::ui::QuickActionIcon::Database, QColor(pal.success),
                           QStringLiteral("数据迁移量与吞吐"));
    kpiSuccessRate_ = makeKpiCard(0, 2, QStringLiteral("transferKpiSuccessRate"),
                                  quesail::ui::QuickActionIcon::Check, QColor(pal.success),
                                  QStringLiteral("成功率与状态分布"));
    kpiTotalTime_ = makeKpiCard(1, 0, QStringLiteral("transferKpiTotalTime"),
                                quesail::ui::QuickActionIcon::Run, QColor(pal.accent),
                                QStringLiteral("总耗时 / 对象 / 数据"));
    kpiIndexFkTime_ = makeKpiCard(1, 1, QStringLiteral("transferKpiIndexFkTime"),
                                  quesail::ui::QuickActionIcon::Key, QColor(pal.warning),
                                  QStringLiteral("加索引 / 约束 / 外键耗时"));
    kpiStorage_ = makeKpiCard(1, 2, QStringLiteral("transferKpiStorage"),
                              quesail::ui::QuickActionIcon::Outline, QColor(pal.accent),
                              QStringLiteral("迁移后目标库占用空间"));
    canvasLayout->addLayout(kpiGrid);

    // C. Visual Charts 2x2 Grid
    auto *chartsGrid = new QGridLayout;
    chartsGrid->setHorizontalSpacing(8);
    chartsGrid->setVerticalSpacing(8);

    auto wrapChartCard = [&](int row, int col, quesail::ui::QuickActionIcon icon, const QColor &tint,
                             const QString &title, QWidget *chartWidget) {
        auto *card = new QFrame(canvas);
        quesail::ui::styleCardPanel(card);
        auto *vbox = new QVBoxLayout(card);
        vbox->setContentsMargins(12, 10, 12, 10);
        vbox->setSpacing(6);

        auto *hdr = new QHBoxLayout;
        hdr->setSpacing(6);
        auto *ic = new QLabel(card);
        ic->setPixmap(quesail::ui::quickActionIcon(icon, true, tint).pixmap(16, 16));
        auto *lbl = new QLabel(title, card);
        lbl->setStyleSheet(QStringLiteral("font-weight:600;"));
        hdr->addWidget(ic);
        hdr->addWidget(lbl);
        hdr->addStretch();

        vbox->addLayout(hdr);
        vbox->addWidget(chartWidget, 1);
        chartsGrid->addWidget(card, row, col);
    };

    statusDonut_ = new StatusDonutChart(canvas);
    phaseBarChart_ = new HorizontalBarChart(
        QStringLiteral("transferReportPhaseBarChart"), QStringLiteral("暂无阶段耗时数据"), canvas);
    kindStackedChart_ = new ObjectKindStackedChart(canvas);
    slowestBarChart_ = new HorizontalBarChart(
        QStringLiteral("transferReportSlowestBarChart"), QStringLiteral("暂无对象耗时数据"), canvas);

    wrapChartCard(0, 0, quesail::ui::QuickActionIcon::Check, QColor(pal.success),
                  QStringLiteral("迁移状态分布图"), statusDonut_);
    wrapChartCard(0, 1, quesail::ui::QuickActionIcon::Run, QColor(pal.accent),
                  QStringLiteral("各阶段耗时拆解（结构 / 数据 / 索引 / 约束 / 外键 / 校验）"), phaseBarChart_);
    wrapChartCard(1, 0, quesail::ui::QuickActionIcon::Tables, QColor(pal.accent),
                  QStringLiteral("各类对象迁移结果统计图"), kindStackedChart_);
    wrapChartCard(1, 1, quesail::ui::QuickActionIcon::Tasks, QColor(pal.warning),
                  QStringLiteral("最慢对象耗时排行（Top 10）"), slowestBarChart_);
    canvasLayout->addLayout(chartsGrid);

    // Storage comparison chart card
    {
        auto *storageCard = new QFrame(canvas);
        quesail::ui::styleCardPanel(storageCard);
        auto *sv = new QVBoxLayout(storageCard);
        sv->setContentsMargins(12, 10, 12, 10);
        sv->setSpacing(6);
        auto *sh = new QHBoxLayout;
        sh->setSpacing(6);
        auto *sic = new QLabel(storageCard);
        sic->setPixmap(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Database, true, QColor(pal.accent)).pixmap(16, 16));
        auto *slbl = new QLabel(QStringLiteral("空间占用对比图（源库 vs 迁移后目标库）"), storageCard);
        slbl->setStyleSheet(QStringLiteral("font-weight:600;"));
        sh->addWidget(sic);
        sh->addWidget(slbl);
        sh->addStretch();
        storageBarChart_ = new HorizontalBarChart(
            QStringLiteral("transferReportStorageBarChart"), QStringLiteral("暂未采集到两端空间占用"), storageCard);
        storageBarChart_->setMinimumHeight(88);
        sv->addLayout(sh);
        sv->addWidget(storageBarChart_);
        canvasLayout->addWidget(storageCard);
    }

    // D. Potential Issues & Risk Analysis Card
    {
        auto *issuesCard = new QFrame(canvas);
        quesail::ui::styleCardPanel(issuesCard);
        auto *iv = new QVBoxLayout(issuesCard);
        iv->setContentsMargins(12, 10, 12, 10);
        iv->setSpacing(6);

        auto *ih = new QHBoxLayout;
        ih->setSpacing(6);
        auto *iic = new QLabel(issuesCard);
        iic->setPixmap(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Protection, true, QColor(pal.warning)).pixmap(16, 16));
        auto *ilbl = new QLabel(QStringLiteral("可能存在的问题与改进建议"), issuesCard);
        ilbl->setStyleSheet(QStringLiteral("font-weight:600;"));
        issuesStatusBanner_ = quesail::ui::makeBadgeLabel(QStringLiteral("待评估"), QStringLiteral("neutral"), issuesCard);
        ih->addWidget(iic);
        ih->addWidget(ilbl);
        ih->addWidget(issuesStatusBanner_);
        ih->addStretch();
        iv->addLayout(ih);

        issuesTable_ = new QTableWidget(0, 5, issuesCard);
        issuesTable_->setObjectName(QStringLiteral("transferReportIssuesTable"));
        issuesTable_->setHorizontalHeaderLabels(
            {QStringLiteral("级别"), QStringLiteral("分类"), QStringLiteral("问题描述"),
             QStringLiteral("详细分析"), QStringLiteral("改进建议")});
        issuesTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        issuesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
        issuesTable_->setAlternatingRowColors(true);
        issuesTable_->setWordWrap(true);
        issuesTable_->verticalHeader()->setVisible(false);
        issuesTable_->horizontalHeader()->setStretchLastSection(true);
        issuesTable_->setColumnWidth(0, 78);
        issuesTable_->setColumnWidth(1, 110);
        issuesTable_->setColumnWidth(2, 210);
        issuesTable_->setColumnWidth(3, 280);
        issuesTable_->setMinimumHeight(140);
        iv->addWidget(issuesTable_);
        canvasLayout->addWidget(issuesCard);
    }

    // E. Per-Object Timing & Status Table
    {
        auto *timingCard = new QFrame(canvas);
        quesail::ui::styleCardPanel(timingCard);
        auto *tv = new QVBoxLayout(timingCard);
        tv->setContentsMargins(12, 10, 12, 10);
        tv->setSpacing(6);

        auto *th = new QHBoxLayout;
        th->setSpacing(6);
        auto *tic = new QLabel(timingCard);
        tic->setPixmap(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Sequence, true, QColor(pal.accent)).pixmap(16, 16));
        auto *tlbl = new QLabel(QStringLiteral("每个对象迁移与耗时明细（支持点击列头排序，默认按耗时降序）"), timingCard);
        tlbl->setStyleSheet(QStringLiteral("font-weight:600;"));
        th->addWidget(tic);
        th->addWidget(tlbl);
        th->addStretch();
        tv->addLayout(th);

        objectTimingTable_ = new QTableWidget(0, 8, timingCard);
        objectTimingTable_->setObjectName(QStringLiteral("transferReportObjectTimingTable"));
        objectTimingTable_->setHorizontalHeaderLabels(
            {QStringLiteral("阶段"), QStringLiteral("对象名"), QStringLiteral("目标对象"),
             QStringLiteral("类型"), QStringLiteral("状态"), QStringLiteral("写入行数"),
             QStringLiteral("耗时"), QStringLiteral("耗时占比 / 说明")});
        objectTimingTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        objectTimingTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
        objectTimingTable_->setAlternatingRowColors(true);
        objectTimingTable_->setSortingEnabled(true);
        objectTimingTable_->verticalHeader()->setVisible(false);
        objectTimingTable_->horizontalHeader()->setStretchLastSection(true);
        objectTimingTable_->setColumnWidth(0, 96);
        objectTimingTable_->setColumnWidth(1, 180);
        objectTimingTable_->setColumnWidth(2, 180);
        objectTimingTable_->setColumnWidth(3, 96);
        objectTimingTable_->setColumnWidth(4, 72);
        objectTimingTable_->setColumnWidth(5, 86);
        objectTimingTable_->setColumnWidth(6, 92);
        objectTimingTable_->setMinimumHeight(230);
        tv->addWidget(objectTimingTable_);
        canvasLayout->addWidget(timingCard);
    }

    scroll->setWidget(canvas);
    rootLayout->addWidget(scroll, 1);

    clear();
}

void MigrationReportDashboard::setExportActionsEnabled(bool enabled) {
    if (exportHtmlBtn_) exportHtmlBtn_->setEnabled(enabled);
    if (exportPdfBtn_) exportPdfBtn_->setEnabled(enabled);
    if (exportDocxBtn_) exportDocxBtn_->setEnabled(enabled);
    if (exportCsvBtn_) exportCsvBtn_->setEnabled(enabled);
}

void MigrationReportDashboard::clear() {
    healthGauge_->setScore(0, QString{}, false);
    routeMetaLabel_->setText(QStringLiteral("暂无已完成的迁移报告，执行迁移后自动生成详细诊断分析。"));
    healthGradeBadge_->setText(QStringLiteral("未评估"));
    executiveSummaryLabel_->setText(QStringLiteral("请先完成一次跨库迁移或在任务列表中打开历史已完成任务。"));

    for (auto *kw : {&kpiObjects_, &kpiRows_, &kpiSuccessRate_, &kpiTotalTime_, &kpiIndexFkTime_, &kpiStorage_}) {
        if (kw->valueLabel) kw->valueLabel->setText(QStringLiteral("-"));
        if (kw->subLabel) kw->subLabel->setText(QStringLiteral("-"));
    }
    statusDonut_->setSlices({});
    phaseBarChart_->setItems({});
    kindStackedChart_->setKindStats({});
    slowestBarChart_->setItems({});
    storageBarChart_->setItems({});
    issuesTable_->setRowCount(0);
    objectTimingTable_->setRowCount(0);
    issuesStatusBanner_->setText(QStringLiteral("待评估"));
}

void MigrationReportDashboard::setReport(const quesail::MigrationTaskReport &report) {
    if (report.objects.isEmpty() && report.errors.isEmpty() && report.elapsedMs == 0) {
        clear();
        return;
    }

    const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    const quesail::MigrationReportAnalysis a = quesail::analyzeMigrationReport(report);

    healthGauge_->setScore(a.healthScore, a.healthGrade, true);

    const QString srcName = report.sourceName.trimmed().isEmpty() ? quesail::databaseKindName(report.sourceDriver) : report.sourceName.trimmed();
    const QString dstName = report.targetName.trimmed().isEmpty() ? quesail::databaseKindName(report.targetDriver) : report.targetName.trimmed();
    routeMetaLabel_->setText(quesail::trText(QStringLiteral("%1 (%2) → %3 (%4) · 模式：%5 · 开始：%6 · 结束：%7"))
                                 .arg(srcName,
                                      quesail::databaseKindName(report.sourceDriver),
                                      dstName,
                                      quesail::databaseKindName(report.targetDriver),
                                      report.modeSummary.trimmed().isEmpty() ? QStringLiteral("默认") : report.modeSummary.trimmed(),
                                      report.startedAt,
                                      report.finishedAt));

    const QString gradeColorHex = (a.healthScore >= 90) ? pal.success
                                                        : ((a.healthScore >= 75) ? pal.accent
                                                                                 : ((a.healthScore >= 50) ? pal.warning : pal.danger));
    healthGradeBadge_->setText(quesail::trText(QStringLiteral("健康度 %1 分 · %2")).arg(a.healthScore).arg(a.healthGrade));
    healthGradeBadge_->setStyleSheet(
        QStringLiteral("padding:3px 10px;border-radius:10px;font-weight:700;color:#ffffff;background:%1;")
            .arg(gradeColorHex));

    QString summaryText = a.executiveSummary;
    if (!report.aiHealthSummary.trimmed().isEmpty()) {
        summaryText += quesail::trText(QStringLiteral("\n\n[AI 迁移总结] %1")).arg(report.aiHealthSummary.trimmed());
        if (!report.aiResidualRisks.isEmpty()) {
            summaryText += quesail::trText(QStringLiteral("\n• 遗留风险：%1"))
                               .arg(report.aiResidualRisks.mid(0, 2).join(QStringLiteral("；")));
        }
        if (!report.aiIndexRecommendations.isEmpty()) {
            summaryText += quesail::trText(QStringLiteral("\n• 索引建议：%1"))
                               .arg(report.aiIndexRecommendations.mid(0, 2).join(QStringLiteral("；")));
        }
    }
    executiveSummaryLabel_->setText(summaryText);

    kpiObjects_.valueLabel->setText(quesail::trText(QStringLiteral("已创建 %1 / %2 个结构对象")).arg(a.createdObjectCount).arg(a.schemaObjectCount));
    kpiObjects_.subLabel->setText(quesail::trText(QStringLiteral("迁移总条目 %1 · 数据表 %2 张")).arg(a.totalItems).arg(a.dataTableCount));

    kpiRows_.valueLabel->setText(quesail::trText(QStringLiteral("%1 行")).arg(a.migratedRows));
    kpiRows_.subLabel->setText(quesail::trText(QStringLiteral("失败 %1 行 · 均速 %2 行/秒"))
                                   .arg(a.failedRows)
                                   .arg(a.throughputRowsPerSec > 0.0 ? QString::number(a.throughputRowsPerSec, 'f', 1) : QStringLiteral("0")));

    kpiSuccessRate_.valueLabel->setText(quesail::trText(QStringLiteral("%1%（成功 %2）")).arg(QString::number(a.objectSuccessRatePercent, 'f', 1)).arg(a.successCount + a.resolvedCount));
    kpiSuccessRate_.subLabel->setText(quesail::trText(QStringLiteral("失败 %1 · 告警 %2 · 跳过 %3 · 未修复错误 %4"))
                                          .arg(a.failedCount).arg(a.warningCount).arg(a.skippedCount).arg(a.unresolvedErrorCount));

    kpiTotalTime_.valueLabel->setText(formatElapsedDuration(a.totalElapsedMs));
    kpiTotalTime_.subLabel->setText(quesail::trText(QStringLiteral("对象结构 %1 · 数据迁移 %2 · 校验 %3"))
                                        .arg(formatElapsedDuration(a.schemaElapsedMs),
                                             formatElapsedDuration(a.dataElapsedMs),
                                             formatElapsedDuration(a.verifyElapsedMs)));

    kpiIndexFkTime_.valueLabel->setText(quesail::trText(QStringLiteral("索引 %1 · 外键 %2"))
                                            .arg(formatElapsedDuration(a.indexElapsedMs),
                                                 formatElapsedDuration(a.foreignKeyElapsedMs)));
    kpiIndexFkTime_.subLabel->setText(quesail::trText(QStringLiteral("约束 %1 · 后置补全阶段(S6) %2"))
                                          .arg(formatElapsedDuration(a.constraintElapsedMs),
                                               formatElapsedDuration(a.postConstraintsElapsedMs)));

    const QString tgtSpace = a.targetTotalBytes > 0 ? quesail::formatMigrationBytes(a.targetTotalBytes) : QStringLiteral("未采集");
    const QString srcSpace = a.sourceTotalBytes > 0 ? quesail::formatMigrationBytes(a.sourceTotalBytes) : QStringLiteral("未采集");
    kpiStorage_.valueLabel->setText(tgtSpace);
    kpiStorage_.subLabel->setText(a.storageRatio > 0.0
                                      ? quesail::trText(QStringLiteral("源库约 %1 · 空间比率 %2x")).arg(srcSpace, QString::number(a.storageRatio, 'f', 2))
                                      : quesail::trText(QStringLiteral("源库约 %1")).arg(srcSpace));

    // Charts
    statusDonut_->setSlices({
        {QStringLiteral("成功"), a.successCount + a.resolvedCount, QColor(pal.success)},
        {QStringLiteral("告警"), a.warningCount, QColor(pal.warning)},
        {QStringLiteral("失败"), a.failedCount, QColor(pal.danger)},
        {QStringLiteral("跳过"), a.skippedCount, QColor(pal.textMuted)},
    });

    QVector<HorizontalBarChart::BarItem> phaseBars;
    const QHash<QString, QColor> phaseColors{
        {QStringLiteral("S4"), QColor(pal.accent)},
        {QStringLiteral("S5"), QColor(pal.success)},
        {QStringLiteral("S6_INDEX"), QColor(QStringLiteral("#9333ea"))},
        {QStringLiteral("S6_CONSTRAINT"), QColor(QStringLiteral("#0891b2"))},
        {QStringLiteral("S6_FK"), QColor(pal.warning)},
        {QStringLiteral("S7"), QColor(QStringLiteral("#4f46e5"))},
    };
    for (const auto &pt : a.phaseTimings) {
        phaseBars.push_back({
            pt.label,
            static_cast<double>(pt.elapsedMs),
            QStringLiteral("%1 (%2%)").arg(formatElapsedDuration(pt.elapsedMs)).arg(QString::number(pt.sharePercent, 'f', 1)),
            phaseColors.value(pt.key, QColor(pal.accent)),
        });
    }
    phaseBarChart_->setItems(std::move(phaseBars));

    kindStackedChart_->setKindStats(a.kindStats);

    QVector<HorizontalBarChart::BarItem> slowBars;
    const int slowCap = qMin(10, static_cast<int>(a.slowestObjects.size()));
    for (int i = 0; i < slowCap; ++i) {
        const auto &o = a.slowestObjects[i];
        const QColor barColor = (o.status == QLatin1String("failed"))
                                    ? QColor(pal.danger)
                                    : (o.status == QLatin1String("warning") ? QColor(pal.warning) : QColor(pal.accent));
        slowBars.push_back({
            QStringLiteral("[%1] %2").arg(quesail::migrationObjectKindLabel(o.kind), o.objectName),
            static_cast<double>(qMax<qint64>(0, o.elapsedMs)),
            formatElapsedDuration(o.elapsedMs),
            barColor,
        });
    }
    slowestBarChart_->setItems(std::move(slowBars));

    QVector<HorizontalBarChart::BarItem> storageBars;
    if (a.sourceTotalBytes > 0 || a.targetTotalBytes > 0) {
        storageBars.push_back({QStringLiteral("源库数据规模"), static_cast<double>(a.sourceTotalBytes), srcSpace, QColor(pal.accent)});
        storageBars.push_back({QStringLiteral("迁移后目标占用空间"), static_cast<double>(a.targetTotalBytes), tgtSpace, QColor(pal.success)});
    }
    storageBarChart_->setItems(std::move(storageBars));

    // Issues table
    issuesTable_->setRowCount(a.issues.size());
    if (a.issues.isEmpty()) {
        issuesStatusBanner_->setText(QStringLiteral("未发现潜在问题"));
        issuesStatusBanner_->setStyleSheet(
            QStringLiteral("padding:2px 8px;border-radius:8px;font-weight:600;color:#ffffff;background:%1;").arg(pal.success));
    } else {
        issuesStatusBanner_->setText(quesail::trText(QStringLiteral("发现 %1 项问题与分析")).arg(a.issues.size()));
        issuesStatusBanner_->setStyleSheet(
            QStringLiteral("padding:2px 8px;border-radius:8px;font-weight:600;color:#ffffff;background:%1;").arg(pal.warning));
    }
    for (int r = 0; r < a.issues.size(); ++r) {
        const auto &iss = a.issues[r];
        QString sevText = QStringLiteral("分析建议");
        QColor sevColor(pal.accent);
        if (iss.severity == QLatin1String("high")) {
            sevText = QStringLiteral("高风险");
            sevColor = QColor(pal.danger);
        } else if (iss.severity == QLatin1String("medium")) {
            sevText = QStringLiteral("警告");
            sevColor = QColor(pal.warning);
        }
        auto *sevItem = new QTableWidgetItem(
            quesail::ui::quickActionIcon(
                iss.severity == QLatin1String("high") ? quesail::ui::QuickActionIcon::Protection : quesail::ui::QuickActionIcon::Info,
                true, sevColor),
            sevText);
        sevItem->setForeground(sevColor);
        issuesTable_->setItem(r, 0, sevItem);
        issuesTable_->setItem(r, 1, new QTableWidgetItem(iss.category));
        issuesTable_->setItem(r, 2, new QTableWidgetItem(iss.title));
        issuesTable_->setItem(r, 3, new QTableWidgetItem(iss.detail));
        issuesTable_->setItem(r, 4, new QTableWidgetItem(iss.suggestion));
    }
    if (issuesTable_->rowCount() <= 200) issuesTable_->resizeRowsToContents(); // perf-allow: capped at <=200 migration issues

    // Per-object timing table
    objectTimingTable_->setSortingEnabled(false);
    objectTimingTable_->setRowCount(report.objects.size());
    const qint64 timeDenom = qMax<qint64>(1, a.totalElapsedMs);
    for (int r = 0; r < report.objects.size(); ++r) {
        const auto &obj = report.objects[r];
        const quesail::MigrationStage st = obj.stageOrder > 0
                                               ? static_cast<quesail::MigrationStage>(qBound(1, obj.stageOrder, 7))
                                               : quesail::migrationStageForKind(obj.kind);
        QColor stColor(pal.success);
        if (obj.status == QLatin1String("failed"))
            stColor = QColor(pal.danger);
        else if (obj.status == QLatin1String("warning"))
            stColor = QColor(pal.warning);
        else if (obj.status == QLatin1String("skipped") || obj.status == QLatin1String("pending"))
            stColor = QColor(pal.textMuted);

        const QIcon objIcon = iconForMigrationKind(obj.kind, stColor);
        const QString fullSrc = obj.schema.isEmpty() ? obj.objectName : QStringLiteral("%1.%2").arg(obj.schema, obj.objectName);
        const QString tgtName = obj.targetName.isEmpty() ? obj.objectName : obj.targetName;
        const double sharePct = qBound(0.0, (100.0 * static_cast<double>(qMax<qint64>(0, obj.elapsedMs))) / timeDenom, 100.0);

        objectTimingTable_->setItem(r, 0, new NumericSortTableItem(quesail::migrationStageShortLabel(st), static_cast<double>(st)));
        objectTimingTable_->setItem(r, 1, new QTableWidgetItem(objIcon, fullSrc));
        objectTimingTable_->setItem(r, 2, new QTableWidgetItem(tgtName));
        objectTimingTable_->setItem(r, 3, new QTableWidgetItem(quesail::migrationObjectKindLabel(obj.kind)));

        auto *stItem = new QTableWidgetItem(statusDisplayText(obj.status));
        stItem->setForeground(stColor);
        objectTimingTable_->setItem(r, 4, stItem);

        objectTimingTable_->setItem(r, 5, new NumericSortTableItem(QString::number(obj.migratedRows), static_cast<double>(obj.migratedRows)));
        objectTimingTable_->setItem(r, 6, new NumericSortTableItem(formatElapsedDuration(obj.elapsedMs), static_cast<double>(obj.elapsedMs)));

        const QString shareText = obj.errorSummary.trimmed().isEmpty()
                                      ? quesail::trText(QStringLiteral("占比 %1%")).arg(QString::number(sharePct, 'f', 1))
                                      : quesail::trText(QStringLiteral("占比 %1% · %2")).arg(QString::number(sharePct, 'f', 1), obj.errorSummary.trimmed());
        objectTimingTable_->setItem(r, 7, new NumericSortTableItem(shareText, sharePct));
    }
    objectTimingTable_->setSortingEnabled(true);
    objectTimingTable_->sortByColumn(6, Qt::DescendingOrder);
}
