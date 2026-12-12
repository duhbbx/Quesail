#pragma once

#include "quesail/chart_model.hpp"
#include <QWidget>

class QLabel;

namespace quesail::ui {
class Button;
class NumberInput;
class Select;
} // namespace quesail::ui

class ChartViewWidget final : public QWidget {
    Q_OBJECT

public:
    explicit ChartViewWidget(QWidget *parent = nullptr);

    void setResult(const quesail::QueryResult &result);
    void clear();

private:
    class ChartCanvas;

    void populateColumns();
    void rebuildSeries();
    quesail::ChartSpec currentSpec() const;
    void exportPng();
    void exportSvg();
    void updateExportState();

    quesail::QueryResult result_;
    quesail::ChartSeriesData series_;

    quesail::ui::Select *chartKindSelect_ = nullptr;
    quesail::ui::Select *xColumnSelect_ = nullptr;
    quesail::ui::Select *yColumnSelect_ = nullptr;
    quesail::ui::Select *aggregationSelect_ = nullptr;
    quesail::ui::NumberInput *topNSpin_ = nullptr;
    quesail::ui::Button *exportPngButton_ = nullptr;
    quesail::ui::Button *exportSvgButton_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    ChartCanvas *canvas_ = nullptr;
};
