#pragma once

#include "quesail/migration_engine.hpp"

#include <QVector>
#include <QWidget>

class QLabel;
class QTableWidget;

namespace quesail::ui {
class Button;
}

class MigrationReportDashboard final : public QWidget {
    Q_OBJECT
public:
    explicit MigrationReportDashboard(QWidget *parent = nullptr);

    void setReport(const quesail::MigrationTaskReport &report);
    void clear();
    void setExportActionsEnabled(bool enabled);

signals:
    void exportHtmlRequested();
    void exportPdfRequested();
    void exportDocxRequested();
    void exportCsvRequested();

private:
    class HealthGaugeChart;
    class StatusDonutChart;
    class HorizontalBarChart;
    class ObjectKindStackedChart;

    struct KpiCardWidgets {
        QLabel *valueLabel = nullptr;
        QLabel *subLabel = nullptr;
    };

    quesail::ui::Button *exportHtmlBtn_ = nullptr;
    quesail::ui::Button *exportPdfBtn_ = nullptr;
    quesail::ui::Button *exportDocxBtn_ = nullptr;
    quesail::ui::Button *exportCsvBtn_ = nullptr;

    HealthGaugeChart *healthGauge_ = nullptr;
    QLabel *routeMetaLabel_ = nullptr;
    QLabel *healthGradeBadge_ = nullptr;
    QLabel *executiveSummaryLabel_ = nullptr;

    KpiCardWidgets kpiObjects_;
    KpiCardWidgets kpiRows_;
    KpiCardWidgets kpiSuccessRate_;
    KpiCardWidgets kpiTotalTime_;
    KpiCardWidgets kpiIndexFkTime_;
    KpiCardWidgets kpiStorage_;

    StatusDonutChart *statusDonut_ = nullptr;
    HorizontalBarChart *phaseBarChart_ = nullptr;
    ObjectKindStackedChart *kindStackedChart_ = nullptr;
    HorizontalBarChart *slowestBarChart_ = nullptr;
    HorizontalBarChart *storageBarChart_ = nullptr;

    QLabel *issuesStatusBanner_ = nullptr;
    QTableWidget *issuesTable_ = nullptr;
    QTableWidget *objectTimingTable_ = nullptr;
};
