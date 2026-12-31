// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/chart_model.hpp"
#include <QWidget>
#include <functional>

class QCheckBox;
class QLabel;
class QMenu;

namespace quesail::ui {
class Button;
class NumberInput;
class Select;
struct ExportContext;
} // namespace quesail::ui

class ChartViewWidget final : public QWidget {
    Q_OBJECT

public:
    explicit ChartViewWidget(QWidget *parent = nullptr);

    void setResult(const quesail::QueryResult &result);
    void clear();
    void setExportContext(const quesail::ui::ExportContext &context, const QString &purpose = {});
    void setSpec(const quesail::ChartSpec &spec);
    quesail::ChartSpec spec() const;
    void setCompactMode(bool compact);
    void setPinToDashboardHandler(
        std::function<void(const quesail::ChartSpec &, const quesail::QueryResult &)> handler);
    void setPresetsPath(const QString &filePath);
    void applyRecommendation();

    quesail::ui::Select *xColumnSelect() const { return xColumnSelect_; }
    quesail::ui::Select *yColumnSelect() const { return yColumnSelect_; }
    void exportPng();
    void exportSvg();
    void copyImageToClipboard();

signals:
    void categoryClicked(const QString &category);
    void specChanged(const quesail::ChartSpec &spec);

private:
    class ChartCanvas;

    void populateColumns();
    void rebuildSeries();
    void refreshPresetsMenu();
    void saveCurrentPreset();
    quesail::ChartSpec currentSpec() const;
    void updateExportState();
    void updateContextualControls();

    quesail::QueryResult result_;
    quesail::ChartSeriesData series_;
    QString exportConnection_;
    QString exportDatabase_;
    QString exportSchema_;
    QString exportPurpose_;
    QString presetsPath_;
    bool compactMode_ = false;
    QString lastRecommendationReason_;
    std::function<void(const quesail::ChartSpec &, const quesail::QueryResult &)> pinHandler_;

    QWidget *primaryBar_ = nullptr;
    QWidget *advancedBar_ = nullptr;
    quesail::ui::Select *chartKindSelect_ = nullptr;
    quesail::ui::Select *xColumnSelect_ = nullptr;
    quesail::ui::Select *yColumnSelect_ = nullptr;
    quesail::ui::Select *seriesColumnSelect_ = nullptr;
    quesail::ui::Select *y2ColumnSelect_ = nullptr;
    QLabel *y2Label_ = nullptr;
    quesail::ui::Select *aggregationSelect_ = nullptr;
    quesail::ui::Select *sortOrderSelect_ = nullptr;
    quesail::ui::Select *numberFormatSelect_ = nullptr;
    quesail::ui::NumberInput *topNSpin_ = nullptr;
    QCheckBox *groupOtherCheck_ = nullptr;
    QCheckBox *dataLabelsCheck_ = nullptr;
    QCheckBox *gridCheck_ = nullptr;
    QCheckBox *smoothCheck_ = nullptr;
    quesail::ui::Button *recommendButton_ = nullptr;
    quesail::ui::Button *advancedToggleButton_ = nullptr;
    quesail::ui::Button *presetButton_ = nullptr;
    quesail::ui::Button *pinButton_ = nullptr;
    quesail::ui::Button *exportButton_ = nullptr;
    QMenu *presetMenu_ = nullptr;
    QMenu *exportMenu_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    ChartCanvas *canvas_ = nullptr;
};
