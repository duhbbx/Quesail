// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/observability_workbench.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <QWidget>

class QButtonGroup;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTableWidget;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {

class Button;
class Select;
class SingleLineStatusLabel;
class TextInput;

class SparklineChartWidget final : public QWidget {
    Q_OBJECT

public:
    explicit SparklineChartWidget(QWidget *parent = nullptr);

    void setSeries(const QVector<quesail::ObservabilitySeries> &series);
    void clear();
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    QVector<quesail::ObservabilitySeries> series_;
};

class ObservabilityWorkbenchPane final : public QWidget {
    Q_OBJECT

public:
    explicit ObservabilityWorkbenchPane(const quesail::ConnectionProfile &profile,
                                        QWidget *parent = nullptr);
    ~ObservabilityWorkbenchPane() override;

    void refreshMetadata();
    void runQuery();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QPlainTextEdit *queryEditor() const { return queryEditor_; }
    QTreeWidget *metadataTree() const { return metadataTree_; }
    QTableWidget *resultTable() const { return resultTable_; }
    SparklineChartWidget *sparklineChart() const { return sparklineChart_; }

private:
    void setupUi();
    void buildMetricsView(QWidget *container);
    void buildLogsView(QWidget *container);
    void applyThemeStyles();
    void populateMetadataTree(const quesail::ObservabilityMetadataResult &meta);
    void filterMetadataTree(const QString &keyword);
    void insertSnippetForItem(QTreeWidgetItem *item);
    void applyQueryResult(const quesail::ObservabilityQueryResult &result);
    void populateSeriesTable(const QVector<quesail::ObservabilitySeries> &series);
    void populateLogTable();
    void updateLogDetailFromSelection();
    void setBusyState(bool busy, const QString &message);

    quesail::ObservabilityTimeRange selectedTimeRange() const;
    int selectedStepSec() const;
    bool isMetricsEngine() const;
    QString engineDisplayName() const;
    QString queryPlaceholder() const;

    quesail::ConnectionProfile profile_;
    bool metadataLoading_ = false;
    bool queryRunning_ = false;
    quint64 metadataGen_ = 0;
    quint64 queryGen_ = 0;

    quesail::ObservabilityMetadataResult lastMetadata_;
    QVector<quesail::ObservabilityLogEntry> allLogs_;
    QString activeSeverityFilter_;

    // Top bar
    QLabel *engineBadge_ = nullptr;
    Select *timeRangeSelect_ = nullptr;
    QLabel *stepLabel_ = nullptr;
    Select *stepSelect_ = nullptr;
    Button *refreshMetaBtn_ = nullptr;
    Button *runQueryBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    // Main splitter
    QSplitter *mainSplitter_ = nullptr;
    TextInput *metadataSearch_ = nullptr;
    QTreeWidget *metadataTree_ = nullptr;

    // Right side
    QPlainTextEdit *queryEditor_ = nullptr;
    SparklineChartWidget *sparklineChart_ = nullptr;
    QButtonGroup *severityGroup_ = nullptr;
    QWidget *detailHeader_ = nullptr;
    Button *toggleDetailBtn_ = nullptr;
    QPlainTextEdit *rawDetailView_ = nullptr;
    QTableWidget *resultTable_ = nullptr;
};

} // namespace quesail::ui
