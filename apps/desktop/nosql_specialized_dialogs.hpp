// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/database_types.hpp"
#include "quesail/nosql_specialized_ops.hpp"

#include <QPointF>
#include <QVector>
#include <QWidget>
#include <functional>

class QLabel;
class QMouseEvent;
class QPaintEvent;
class QTableWidget;
class QTabWidget;
class QTreeWidget;
class QVBoxLayout;

namespace quesail::ui {
class CheckBox;
class MultiLineInput;
class NumberInput;
class Select;
class TextInput;
} // namespace quesail::ui

// ---------------------------------------------------------------------------
// DynamoDB Query Dialog (AWS JSON + PartiQL preview)
// ---------------------------------------------------------------------------

class DynamoDbQueryDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    using ExecuteCallback = std::function<void(const QString &command)>;

    explicit DynamoDbQueryDialog(const QString &initialTable = QString(),
                                 ExecuteCallback onExecute = ExecuteCallback(),
                                 QWidget *parent = nullptr);
    ~DynamoDbQueryDialog() override;

    QString awsJsonPreview() const;
    QString partiQlPreview() const;
    void setTableAndKeys(const QString &table,
                         const QString &partitionKey,
                         const QString &sortKey = QString());

signals:
    void executeCommandRequested(const QString &command);

protected:
    void changeEvent(QEvent *event) override;

private:
    void updatePreviews();
    void updateSortControls();
    void applyTheme();

    ExecuteCallback onExecute_;
    bool applyingTheme_ = false;

    quesail::ui::TextInput *tableEdit_ = nullptr;
    quesail::ui::Select *indexSelect_ = nullptr;
    quesail::ui::TextInput *pkNameEdit_ = nullptr;
    quesail::ui::TextInput *pkValueEdit_ = nullptr;
    quesail::ui::TextInput *skNameEdit_ = nullptr;
    quesail::ui::Select *skOpSelect_ = nullptr;
    quesail::ui::TextInput *skValueEdit_ = nullptr;
    quesail::ui::TextInput *skValueEndEdit_ = nullptr;
    quesail::ui::NumberInput *limitSpin_ = nullptr;
    quesail::ui::Select *scanDirSelect_ = nullptr;
    quesail::ui::MultiLineInput *jsonPreview_ = nullptr;
    quesail::ui::MultiLineInput *partiQlPreview_ = nullptr;
};

// ---------------------------------------------------------------------------
// HBase Multi-Version Cell Scanner Dialog
// ---------------------------------------------------------------------------

class HBaseScannerDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    using ExecuteCallback = std::function<void(const QString &command)>;

    explicit HBaseScannerDialog(const QString &initialTable = QString(),
                                ExecuteCallback onExecute = ExecuteCallback(),
                                QWidget *parent = nullptr);
    ~HBaseScannerDialog() override;

    QString scanCommandPreview() const;
    QTreeWidget *versionTree() const { return versionTree_; }
    void setVersions(const QVector<quesail::HBaseScannedCellVersion> &versions);
    bool loadVersionsJson(const QByteArray &json, QString *error = nullptr);

signals:
    void executeCommandRequested(const QString &command);

protected:
    void changeEvent(QEvent *event) override;

private:
    void updateCommandPreview();
    void applyTheme();

    ExecuteCallback onExecute_;
    bool applyingTheme_ = false;

    quesail::ui::TextInput *tableEdit_ = nullptr;
    quesail::ui::TextInput *rowPrefixEdit_ = nullptr;
    quesail::ui::TextInput *startRowEdit_ = nullptr;
    quesail::ui::TextInput *stopRowEdit_ = nullptr;
    quesail::ui::TextInput *columnFamilyEdit_ = nullptr;
    quesail::ui::NumberInput *maxVersionsSpin_ = nullptr;
    quesail::ui::NumberInput *limitSpin_ = nullptr;
    quesail::ui::MultiLineInput *scanCmdPreview_ = nullptr;
    QTreeWidget *versionTree_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
};

// ---------------------------------------------------------------------------
// Meilisearch Ranking & Synonyms Tuning Dialog
// ---------------------------------------------------------------------------

class MeilisearchTuningDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    using ExecuteCallback = std::function<void(const QString &settingsJson)>;

    explicit MeilisearchTuningDialog(const QString &initialIndex = QString(),
                                     ExecuteCallback onExecute = ExecuteCallback(),
                                     QWidget *parent = nullptr);
    ~MeilisearchTuningDialog() override;

    QString settingsJsonPreview() const;
    bool isValidSynonyms() const { return validSynonyms_; }

signals:
    void applySettingsRequested(const QString &settingsJson);

protected:
    void changeEvent(QEvent *event) override;

private:
    void updatePreview();
    void applyTheme();

    ExecuteCallback onExecute_;
    bool applyingTheme_ = false;
    bool validSynonyms_ = true;

    quesail::ui::TextInput *indexEdit_ = nullptr;
    quesail::ui::MultiLineInput *searchableEdit_ = nullptr;
    quesail::ui::MultiLineInput *filterableEdit_ = nullptr;
    quesail::ui::MultiLineInput *sortableEdit_ = nullptr;
    quesail::ui::MultiLineInput *rankingRulesEdit_ = nullptr;
    quesail::ui::MultiLineInput *synonymsJsonEdit_ = nullptr;
    QLabel *validationLabel_ = nullptr;
    quesail::ui::MultiLineInput *previewEdit_ = nullptr;
};

// ---------------------------------------------------------------------------
// Theme-aware Multi-Metric Time-Series Overlay Chart Widget
// ---------------------------------------------------------------------------

class TimeSeriesMetricChartWidget final : public QWidget {
    Q_OBJECT

public:
    explicit TimeSeriesMetricChartWidget(QWidget *parent = nullptr);

    void setSeries(const QVector<quesail::TsSeries> &series);
    const QVector<quesail::TsSeries> &series() const { return series_; }
    void setSeriesVisible(int index, bool visible);
    bool isSeriesVisible(int index) const;
    QString hoveredTooltip() const { return hoveredTooltip_; }
    void refreshTheme();

signals:
    void seriesVisibilityChanged(int index, bool visible);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    struct LegendChip {
        int seriesIndex = -1;
        QRectF rect;
    };

    QRectF plotRectForSize(const QSize &sz) const;
    void updateHoverAt(const QPointF &pos);
    void applyTheme();

    QVector<quesail::TsSeries> series_;
    QVector<bool> visible_;
    QVector<LegendChip> legendChips_;
    bool hovering_ = false;
    QPointF hoverPos_;
    QString hoveredTooltip_;
    qint64 hoverAnchorTs_ = 0;
    bool applyingTheme_ = false;
};

// ---------------------------------------------------------------------------
// Time-Series Multi-Metric Overlay & Retention Policy Dialog
// ---------------------------------------------------------------------------

class TimeSeriesOverlayDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    using ExecuteCallback = std::function<void(const QString &sql)>;

    explicit TimeSeriesOverlayDialog(quesail::DatabaseKind initialKind = quesail::DatabaseKind::Tdengine,
                                     const QString &initialTarget = QString(),
                                     ExecuteCallback onExecute = ExecuteCallback(),
                                     QWidget *parent = nullptr);
    ~TimeSeriesOverlayDialog() override;

    QTabWidget *tabWidget() const { return tabs_; }
    TimeSeriesMetricChartWidget *chartWidget() const { return chartWidget_; }
    QTableWidget *statsTable() const { return statsTable_; }
    QString retentionSqlPreview() const;

    void setSeriesData(const QVector<quesail::TsSeries> &series);
    void loadFromTable(const QVector<QString> &cols,
                       const QVector<QVector<QString>> &rows);

signals:
    void executeSqlRequested(const QString &sql);

protected:
    void changeEvent(QEvent *event) override;

private:
    QWidget *buildOverlayTab();
    QWidget *buildRetentionTab();
    void rebuildLegendCheckboxes();
    void refreshStatsTable();
    void updateRetentionSql();
    void applyTheme();

    ExecuteCallback onExecute_;
    bool applyingTheme_ = false;

    QTabWidget *tabs_ = nullptr;
    TimeSeriesMetricChartWidget *chartWidget_ = nullptr;
    QWidget *legendHost_ = nullptr;
    QVector<quesail::ui::CheckBox *> legendChecks_;
    QTableWidget *statsTable_ = nullptr;

    quesail::ui::Select *engineSelect_ = nullptr;
    quesail::ui::TextInput *targetEdit_ = nullptr;
    quesail::ui::NumberInput *daysSpin_ = nullptr;
    quesail::ui::MultiLineInput *retentionSqlView_ = nullptr;
};
