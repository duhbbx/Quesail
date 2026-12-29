// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/routine_test_profiler.hpp"

#include <QAbstractTableModel>
#include <QWidget>

class QLabel;
class QTableView;
class QToolButton;

class RoutineProfilerTableModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column {
        ColLine = 0,
        ColExecutions,
        ColTotalMs,
        ColAvgUs,
        ColPercent,
        ColPreview,
        ColCount
    };

    explicit RoutineProfilerTableModel(QObject *parent = nullptr);
    void setReport(const quesail::RoutineProfileReport &report);
    const quesail::RoutineProfileReport &report() const { return report_; }

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    int lineNumberAt(int row) const;

private:
    quesail::RoutineProfileReport report_;
};

class RoutineProfilerPanel final : public QWidget {
    Q_OBJECT
public:
    explicit RoutineProfilerPanel(QWidget *parent = nullptr);
    void setReport(const quesail::RoutineProfileReport &report);
    void clear();
    const quesail::RoutineProfileReport &report() const;

signals:
    void sourceLineSelected(int lineNumber);

private:
    void refreshThemeStyles();
    void updateSummary();
    void exportMarkdown();
    void exportCsv();

    QWidget *kpiBar_ = nullptr;
    QLabel *totalTimeLabel_ = nullptr;
    QLabel *executedLinesLabel_ = nullptr;
    QLabel *hotspotCountLabel_ = nullptr;
    QLabel *guidanceLabel_ = nullptr;
    QToolButton *exportMdButton_ = nullptr;
    QToolButton *exportCsvButton_ = nullptr;
    QTableView *table_ = nullptr;
    RoutineProfilerTableModel *model_ = nullptr;
};
