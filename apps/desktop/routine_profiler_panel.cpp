// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_profiler_panel.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QSaveFile>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QVBoxLayout>

namespace {

constexpr int kHeatRatioRole = Qt::UserRole + 10;
constexpr int kHotspotFlagRole = Qt::UserRole + 11;

class HeatRatioDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        if (!painter)
            return;
        painter->save();
        const auto &c = quesail::activeThemeSpec().colors;

        if (option.state & QStyle::State_Selected) {
            painter->fillRect(option.rect, QColor(c.bgSelected));
        }

        const double ratio = qBound(0.0, index.data(kHeatRatioRole).toDouble() / 100.0, 1.0);
        const bool isHot = index.data(kHotspotFlagRole).toBool();

        const QRect track = option.rect.adjusted(6, 5, -6, -5);
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(c.bgSubtle));
        painter->drawRoundedRect(track, 3, 3);

        if (ratio > 0.001) {
            QRect bar = track;
            bar.setWidth(qMax(4, qRound(double(track.width()) * ratio)));
            QColor fill = isHot ? QColor(c.danger)
                                : (ratio >= 0.10 ? QColor(c.warning) : QColor(c.accent));
            fill.setAlpha(185);
            painter->setBrush(fill);
            painter->drawRoundedRect(bar, 3, 3);
        }

        painter->setPen(QColor(c.textPrimary));
        painter->drawText(track.adjusted(4, 0, -4, 0),
                          Qt::AlignCenter,
                          index.data(Qt::DisplayRole).toString());
        painter->restore();
    }
};

} // namespace

RoutineProfilerTableModel::RoutineProfilerTableModel(QObject *parent)
    : QAbstractTableModel(parent) {}

void RoutineProfilerTableModel::setReport(const quesail::RoutineProfileReport &report) {
    beginResetModel();
    report_ = report;
    endResetModel();
}

int RoutineProfilerTableModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : int(report_.lines.size());
}

int RoutineProfilerTableModel::columnCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : int(ColCount);
}

QVariant RoutineProfilerTableModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= int(report_.lines.size()))
        return {};
    const auto &line = report_.lines.at(index.row());
    if (role == kHeatRatioRole)
        return line.percentOfTotal;
    if (role == kHotspotFlagRole)
        return line.isHotspot;
    if (role == Qt::TextAlignmentRole) {
        if (index.column() == ColPreview)
            return int(Qt::AlignLeft | Qt::AlignVCenter);
        return int(Qt::AlignRight | Qt::AlignVCenter);
    }
    if (role == Qt::ForegroundRole && line.isHotspot && index.column() == ColTotalMs) {
        return QColor(quesail::activeThemeSpec().colors.danger);
    }
    if (role == Qt::DisplayRole) {
        switch (index.column()) {
        case ColLine:
            return line.lineNumber > 0 ? QVariant(line.lineNumber) : QVariant(QStringLiteral("-"));
        case ColExecutions:
            return line.executions;
        case ColTotalMs:
            return QString::number(double(line.totalTimeUs) / 1000.0, 'f', 3);
        case ColAvgUs: {
            const double avg = line.executions > 0
                                   ? double(line.totalTimeUs) / double(line.executions)
                                   : 0.0;
            return QString::number(avg, 'f', 1);
        }
        case ColPercent:
            return QStringLiteral("%1%").arg(QString::number(line.percentOfTotal, 'f', 1));
        case ColPreview:
            return line.sourcePreview;
        default:
            break;
        }
    }
    if (role == Qt::ToolTipRole) {
        return quesail::trText(QStringLiteral("行 %1 · 执行 %2 次 · 总耗时 %3 ms · 占比 %4%"))
            .arg(line.lineNumber)
            .arg(line.executions)
            .arg(QString::number(double(line.totalTimeUs) / 1000.0, 'f', 3))
            .arg(QString::number(line.percentOfTotal, 'f', 1));
    }
    return {};
}

QVariant RoutineProfilerTableModel::headerData(int section,
                                               Qt::Orientation orientation,
                                               int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    switch (section) {
    case ColLine: return quesail::trText(QStringLiteral("行号"));
    case ColExecutions: return quesail::trText(QStringLiteral("执行次数"));
    case ColTotalMs: return quesail::trText(QStringLiteral("总耗时 (ms)"));
    case ColAvgUs: return quesail::trText(QStringLiteral("均耗时 (μs)"));
    case ColPercent: return quesail::trText(QStringLiteral("耗时占比"));
    case ColPreview: return quesail::trText(QStringLiteral("源码预览"));
    default: break;
    }
    return {};
}

int RoutineProfilerTableModel::lineNumberAt(int row) const {
    if (row < 0 || row >= int(report_.lines.size()))
        return 0;
    return report_.lines.at(row).lineNumber;
}

RoutineProfilerPanel::RoutineProfilerPanel(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("routineProfilerPanel"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    kpiBar_ = new QWidget(this);
    kpiBar_->setObjectName(QStringLiteral("routineProfilerKpiBar"));
    auto *kpiLayout = new QHBoxLayout(kpiBar_);
    kpiLayout->setContentsMargins(10, 6, 10, 6);
    kpiLayout->setSpacing(16);

    totalTimeLabel_ = new QLabel(kpiBar_);
    totalTimeLabel_->setObjectName(QStringLiteral("profilerTotalTime"));
    executedLinesLabel_ = new QLabel(kpiBar_);
    executedLinesLabel_->setObjectName(QStringLiteral("profilerExecutedLines"));
    hotspotCountLabel_ = new QLabel(kpiBar_);
    hotspotCountLabel_->setObjectName(QStringLiteral("profilerHotspotCount"));

    kpiLayout->addWidget(totalTimeLabel_);
    kpiLayout->addWidget(executedLinesLabel_);
    kpiLayout->addWidget(hotspotCountLabel_);
    kpiLayout->addStretch(1);

    exportMdButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("导出 Markdown")),
        QStringLiteral("exportProfilerMarkdown"),
        quesail::ui::QuickActionIcon::Export,
        kpiBar_);
    exportCsvButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("导出 CSV")),
        QStringLiteral("exportProfilerCsv"),
        quesail::ui::QuickActionIcon::Export,
        kpiBar_);
    kpiLayout->addWidget(exportMdButton_);
    kpiLayout->addWidget(exportCsvButton_);
    layout->addWidget(kpiBar_);

    guidanceLabel_ = new QLabel(this);
    guidanceLabel_->setObjectName(QStringLiteral("routineProfilerGuidance"));
    guidanceLabel_->setWordWrap(true);
    guidanceLabel_->setTextFormat(Qt::PlainText);
    guidanceLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(guidanceLabel_);

    model_ = new RoutineProfilerTableModel(this);
    table_ = new QTableView(this);
    table_->setObjectName(QStringLiteral("routineProfilerTable"));
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(RoutineProfilerTableModel::ColLine, 68);
    table_->setColumnWidth(RoutineProfilerTableModel::ColExecutions, 90);
    table_->setColumnWidth(RoutineProfilerTableModel::ColTotalMs, 110);
    table_->setColumnWidth(RoutineProfilerTableModel::ColAvgUs, 100);
    table_->setColumnWidth(RoutineProfilerTableModel::ColPercent, 140);
    table_->setItemDelegateForColumn(RoutineProfilerTableModel::ColPercent,
                                     new HeatRatioDelegate(table_));
    layout->addWidget(table_, 1);

    connect(table_, &QTableView::clicked, this, [this](const QModelIndex &idx) {
        const int lineNo = model_->lineNumberAt(idx.row());
        if (lineNo > 0)
            emit sourceLineSelected(lineNo);
    });
    connect(table_, &QTableView::doubleClicked, this, [this](const QModelIndex &idx) {
        const int lineNo = model_->lineNumberAt(idx.row());
        if (lineNo > 0)
            emit sourceLineSelected(lineNo);
    });
    connect(exportMdButton_, &QToolButton::clicked, this, &RoutineProfilerPanel::exportMarkdown);
    connect(exportCsvButton_, &QToolButton::clicked, this, &RoutineProfilerPanel::exportCsv);

    quesail::ui::bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    clear();
}

void RoutineProfilerPanel::setReport(const quesail::RoutineProfileReport &report) {
    model_->setReport(report);
    updateSummary();
}

void RoutineProfilerPanel::clear() {
    model_->setReport(quesail::RoutineProfileReport{});
    updateSummary();
}

const quesail::RoutineProfileReport &RoutineProfilerPanel::report() const {
    return model_->report();
}

void RoutineProfilerPanel::updateSummary() {
    const auto &r = model_->report();
    totalTimeLabel_->setText(
        quesail::trText(QStringLiteral("总耗时：%1 ms"))
            .arg(QString::number(double(r.totalTimeUs) / 1000.0, 'f', 3)));
    executedLinesLabel_->setText(
        quesail::trText(QStringLiteral("执行行数：%1")).arg(r.totalLinesExecuted));
    hotspotCountLabel_->setText(
        quesail::trText(QStringLiteral("热点行数：%1")).arg(r.hotspotLineCount));

    if (!r.guidance.isEmpty()) {
        guidanceLabel_->setText(r.guidance);
        guidanceLabel_->setVisible(true);
    } else if (!r.available) {
        guidanceLabel_->setText(quesail::trText(
            QStringLiteral("尚未运行剖析。点击“带 Profiler 运行”采集 DBMS_PROFILER 或 pg_stat_user_functions 数据。")));
        guidanceLabel_->setVisible(true);
    } else {
        guidanceLabel_->clear();
        guidanceLabel_->setVisible(false);
    }

    const bool hasLines = !r.lines.isEmpty();
    exportMdButton_->setEnabled(hasLines || r.available);
    exportCsvButton_->setEnabled(hasLines);
}

void RoutineProfilerPanel::refreshThemeStyles() {
    if (property("_quesailRefreshingTheme").toBool())
        return;
    setProperty("_quesailRefreshingTheme", true);
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
                      "#routineProfilerKpiBar { background: %1; border: 1px solid %2; border-radius: 6px; }"
                      "#routineProfilerGuidance { color: %3; padding: 2px 4px; }"
                      "#profilerTotalTime, #profilerExecutedLines { color: %4; }"
                      "#profilerHotspotCount { color: %5; }")
                      .arg(c.bgSubtle, c.borderSubtle, c.textSecondary, c.textPrimary, c.danger));
    setProperty("_quesailRefreshingTheme", false);
    if (table_ && table_->viewport())
        table_->viewport()->update();
}

void RoutineProfilerPanel::exportMarkdown() {
    const auto &r = model_->report();
    const QString stem = r.unitName.isEmpty() ? QStringLiteral("routine_profile") : r.unitName;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出剖析报告")),
        quesail::ui::defaultSaveFilePath(this, stem + QStringLiteral("_profile.md")),
        quesail::trText(QStringLiteral("Markdown 文件 (*.md);;所有文件 (*)")));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text) ||
        file.write(quesail::exportRoutineProfileMarkdown(r).toUtf8()) == -1 ||
        !file.commit()) {
        guidanceLabel_->setText(
            quesail::trText(QStringLiteral("导出失败：%1")).arg(file.errorString()));
        guidanceLabel_->setVisible(true);
        return;
    }
    guidanceLabel_->setText(quesail::trText(QStringLiteral("已导出 Markdown：%1")).arg(path));
    guidanceLabel_->setVisible(true);
}

void RoutineProfilerPanel::exportCsv() {
    const auto &r = model_->report();
    const QString stem = r.unitName.isEmpty() ? QStringLiteral("routine_profile") : r.unitName;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出剖析数据")),
        quesail::ui::defaultSaveFilePath(this, stem + QStringLiteral("_profile.csv")),
        quesail::trText(QStringLiteral("CSV 文件 (*.csv);;所有文件 (*)")));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text) ||
        file.write(quesail::exportRoutineProfileCsv(r).toUtf8()) == -1 ||
        !file.commit()) {
        guidanceLabel_->setText(
            quesail::trText(QStringLiteral("导出失败：%1")).arg(file.errorString()));
        guidanceLabel_->setVisible(true);
        return;
    }
    guidanceLabel_->setText(quesail::trText(QStringLiteral("已导出 CSV：%1")).arg(path));
    guidanceLabel_->setVisible(true);
}
