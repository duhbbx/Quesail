// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/database_types.hpp"
#include "quesail/sql_olap_lakehouse_ops.hpp"

#include <QVector>
#include <QWidget>

class QFrame;
class QLabel;
class QTimer;
class QTableWidget;
class QTreeWidget;

namespace quesail::ui {

class Select;

// ---------------------------------------------------------------------------
// 1. OLAP Partition / Tablet Skew & Compaction Health Widget
// ---------------------------------------------------------------------------

class OlapPartitionSkewWidget final : public QWidget {
    Q_OBJECT

public:
    explicit OlapPartitionSkewWidget(DatabaseKind kind = DatabaseKind::ClickHouse,
                                     QWidget *parent = nullptr);

    void setDatabaseKind(DatabaseKind kind);
    void setPartitionData(const QVector<OlapPartitionHealth> &raw);
    void setOnlyAnomalies(bool enabled);

    int visibleRowCount() const;
    int totalPartitionCount() const;
    double maxSkewRatio() const;
    int warningPartitionCount() const;
    void applyTheme();

signals:
    void copySqlRequested(const QString &sql);

private:
    void buildUi();
    void rebuildTable();
    void updateKpis();
    void styleCellWidgets();

    DatabaseKind kind_ = DatabaseKind::ClickHouse;
    QVector<OlapPartitionHealth> analyzed_;
    bool applyingTheme_ = false;

    QVector<QFrame *> cards_;
    QLabel *kpiCountVal_ = nullptr;
    QLabel *kpiBytesVal_ = nullptr;
    QLabel *kpiSkewVal_ = nullptr;
    QLabel *kpiWarnVal_ = nullptr;

    TextInput *filterInput_ = nullptr;
    CheckBox *onlyAnomaliesCheck_ = nullptr;
    PushButton *copySqlBtn_ = nullptr;
    QTableWidget *table_ = nullptr;
};

// ---------------------------------------------------------------------------
// 2. OLAP Load / Merge / Mutation Job Monitor Widget
// ---------------------------------------------------------------------------

class OlapLoadJobMonitorWidget final : public QWidget {
    Q_OBJECT

public:
    explicit OlapLoadJobMonitorWidget(DatabaseKind kind = DatabaseKind::Doris,
                                      QWidget *parent = nullptr);

    void setDatabaseKind(DatabaseKind kind);
    void setJobs(const QVector<OlapLoadJobEntry> &jobs);
    void loadJobsFromResult(const QVector<QString> &cols,
                            const QVector<QVector<QString>> &rows);
    void setAutoRefreshEnabled(bool enabled, int intervalSeconds = 10);
    bool isAutoRefreshEnabled() const;
    int visibleRowCount() const;
    void applyTheme();

signals:
    void refreshRequested();

private:
    void buildUi();
    void rebuildTable();
    void updateDetailPane();
    void styleCellWidgets();

    DatabaseKind kind_ = DatabaseKind::Doris;
    QVector<OlapLoadJobEntry> allJobs_;
    QVector<OlapLoadJobEntry> visibleJobs_;
    bool applyingTheme_ = false;

    QVector<QFrame *> cards_;
    Select *stateFilter_ = nullptr;
    TextInput *searchInput_ = nullptr;
    CheckBox *autoRefreshCheck_ = nullptr;
    NumberInput *intervalSpin_ = nullptr;
    PushButton *refreshBtn_ = nullptr;
    QTimer *refreshTimer_ = nullptr;

    QTableWidget *table_ = nullptr;
    MultiLineInput *detailOutput_ = nullptr;
    PushButton *copyDetailBtn_ = nullptr;
};

// ---------------------------------------------------------------------------
// 3. Distributed Explain Plan Normalizer & Viewer Widget
// ---------------------------------------------------------------------------

class DistributedPlanViewerWidget final : public QWidget {
    Q_OBJECT

public:
    explicit DistributedPlanViewerWidget(DatabaseKind initialKind = DatabaseKind::Trino,
                                         QWidget *parent = nullptr);

    void setEngine(DatabaseKind kind);
    DatabaseKind selectedEngine() const;
    void setRawPlan(const QString &raw);
    void parseCurrentPlan();
    int parsedNodeCount() const;
    void applyTheme();

private:
    void buildUi();
    void populateNodes(const QVector<DistPlanNode> &nodes, int &count);

    bool applyingTheme_ = false;
    int lastNodeCount_ = 0;

    QVector<QFrame *> cards_;
    Select *engineSelect_ = nullptr;
    PushButton *parseBtn_ = nullptr;
    PushButton *clearBtn_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    MultiLineInput *rawInput_ = nullptr;
    QTreeWidget *planTree_ = nullptr;
};

// ---------------------------------------------------------------------------
// 4. Lakehouse & Cloud DW DDL Decompiler / Formatter Widget
// ---------------------------------------------------------------------------

class LakehouseDdlDecompilerWidget final : public QWidget {
    Q_OBJECT

public:
    explicit LakehouseDdlDecompilerWidget(DatabaseKind initialKind = DatabaseKind::Trino,
                                          QWidget *parent = nullptr);

    void setTableMeta(DatabaseKind kind, const LakehouseTableMeta &meta);
    QString generatedDdl() const;
    void applyTheme();

private:
    void buildUi();
    void regenerateDdl();
    LakehouseTableMeta collectMeta() const;

    bool applyingTheme_ = false;
    bool updatingForm_ = false;

    QVector<QFrame *> cards_;
    Select *engineSelect_ = nullptr;
    TextInput *catalogInput_ = nullptr;
    TextInput *schemaInput_ = nullptr;
    TextInput *tableInput_ = nullptr;
    Select *formatSelect_ = nullptr;
    TextInput *partitionKeysInput_ = nullptr;
    TextInput *bucketKeysInput_ = nullptr;
    NumberInput *bucketCountSpin_ = nullptr;
    TextInput *locationInput_ = nullptr;
    MultiLineInput *columnsInput_ = nullptr;
    MultiLineInput *ddlOutput_ = nullptr;
    PushButton *copyBtn_ = nullptr;
};

} // namespace quesail::ui
