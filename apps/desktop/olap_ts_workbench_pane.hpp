#pragma once

#include "workspace_pane.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QPointF>
#include <QPointer>
#include <QQueue>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QMouseEvent;
class QPaintEvent;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QTreeWidget;
class QTreeWidgetItem;
class SqlEditor;

namespace quesail {
class QueryService;
struct QueryOutcome;
} // namespace quesail

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * Custom theme-aware painted multi-series time-series line chart widget with
 * axes, gridlines, legend, and interactive hover crosshair tooltip.
 */
class TimeSeriesChartWidget final : public QWidget {
    Q_OBJECT

public:
    explicit TimeSeriesChartWidget(QWidget *parent = nullptr);

    void setPlotData(const quesail::TimeSeriesPlotData &data);
    void clear();
    const quesail::TimeSeriesPlotData &plotData() const { return plotData_; }
    int hoveredIndex() const { return hoveredIndex_; }
    QString hoveredTooltipText() const { return hoveredTooltip_; }
    void refreshTheme();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QRectF plotRectForSize(const QSize &sz) const;
    void updateHoverAt(const QPointF &pos);

    quesail::TimeSeriesPlotData plotData_;
    bool hovering_ = false;
    QPointF hoverPos_;
    int hoveredIndex_ = -1;
    QString hoveredTooltip_;
};

/**
 * Dedicated multi-tab OLAP & Time-Series Deep Workbench pane.
 * Adapts automatically to OlapTsWorkbenchMode::OlapAnalytics (ClickHouse, Doris,
 * StarRocks, SelectDB) or OlapTsWorkbenchMode::TimeSeries (TDengine, IoTDB,
 * QuestDB, CnosDB, KWDB).
 */
class OlapTsWorkbenchPane final : public WorkspacePane {
    Q_OBJECT

public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;

    OlapTsWorkbenchPane(const quesail::ConnectionProfile &profile,
                        quesail::QueryService &service,
                        ResolveProfile resolveProfile,
                        std::function<void(const QString &database, const QString &sql)> openQueryDraft,
                        QWidget *parent = nullptr);
    ~OlapTsWorkbenchPane() override;

    quesail::OlapTsWorkbenchMode mode() const { return mode_; }
    quesail::DatabaseKind databaseKind() const { return driver_; }
    QString currentSectionKey() const;
    TimeSeriesChartWidget *chartWidget() const { return tsChartWidget_; }

    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &state);
    void openSection(const QString &section,
                     const QString &database = QString(),
                     const QString &table = QString());
    void disconnect();

private:
    enum class TaskKind {
        OlapDatabases,
        OlapTables,
        OlapPartitions,
        OlapSlowQueries,
        OlapMerges,
        OlapMutations,
        OlapAlterJobs,
        OlapLoadJobs,
        OlapReplicas,
        OlapBackends,
        OlapTopology,
        TsDatabases,
        TsStables,
        TsCatalogTables,
        TsDescribeObject,
        TsRunQuery,
        TsStorageOverview
    };

    struct QueuedTask {
        TaskKind kind = TaskKind::OlapPartitions;
        QString sql;
        QString targetDatabase;
        QString targetObject;
        int maxRows = 1000;
        quint64 generation = 0;
    };

    void setupUi();
    QWidget *buildOlapPartitionsTab();
    QWidget *buildOlapSlowQueriesTab();
    QWidget *buildOlapMergesTab();
    QWidget *buildOlapReplicasTab();
    QWidget *buildTsCatalogTab();
    QWidget *buildTsSeriesTab();
    QWidget *buildTsStorageTab();

    void enqueueTask(TaskKind kind,
                     const QString &sql,
                     const QString &targetDatabase = QString(),
                     const QString &targetObject = QString(),
                     int maxRows = 1000);
    void pumpQueue();
    void handleOutcome(const quesail::QueryOutcome &outcome);
    void refreshThemeStyles();
    void updateControls();
    void loadInitialForTab(int index);
    void refreshCurrentTab();

    // OLAP actions & rendering
    void loadOlapDatabases();
    void loadOlapTables(const QString &db);
    void loadOlapPartitions();
    void renderOlapPartitions();
    void loadOlapSlowQueries();
    void renderOlapSlowQueries();
    void showSelectedSlowQueryDetail();
    void loadOlapMergesAndMutations();
    void renderOlapMerges();
    void showSelectedMergeDetail();
    void loadOlapReplicasAndTopology();
    void renderOlapReplicasAndTopology();

    // Time-Series actions & rendering
    void loadTsDatabases();
    void loadTsCatalog();
    void renderTsCatalogTree();
    void describeTsObject(const QString &db, const QString &name);
    void syncTsSqlFromControls(bool force = false);
    void runTsQuery();
    void renderTsQueryResult(const quesail::QueryResult &result);
    void loadTsStorageOverview();
    void jumpToTsSeriesForTarget(const QString &db, const QString &target, const QStringList &valueCols = QStringList());
    void openTsOverlayDialog();

    QString sectionKeyForTab(int index) const;
    int tabIndexForSection(const QString &section) const;

    QPointer<quesail::QueryService> service_;
    ResolveProfile resolveProfile_;
    std::function<void(const QString &database, const QString &sql)> openQueryDraft_;
    const QString sessionId_;
    const quesail::DatabaseKind driver_;
    const quesail::OlapTsWorkbenchMode mode_;
    const bool iotdbTable_ = false;
    bool readOnly_ = false;
    QString connectionName_;
    QString activeDatabase_;
    QString activeTable_;
    quint64 requestGeneration_ = 1;
    int pumpRetryCount_ = 0;

    QQueue<QueuedTask> queue_;
    std::optional<QueuedTask> activeTask_;
    int tabLoadedMask_ = 0;

    // Header
    QLabel *titleLabel_ = nullptr;
    QLabel *modeBadge_ = nullptr;
    QLabel *readOnlyBadge_ = nullptr;
    quesail::ui::Button *openQueryBtn_ = nullptr;
    quesail::ui::Button *refreshTabBtn_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    // OLAP Tab 0: Partitions & Compression
    quesail::ui::Select *olapDbSelect_ = nullptr;
    quesail::ui::Select *olapTableSelect_ = nullptr;
    quesail::ui::TextInput *olapPartFilterInput_ = nullptr;
    quesail::ui::CheckBox *olapActiveOnlyCheck_ = nullptr;
    quesail::ui::Button *olapPartRefreshBtn_ = nullptr;
    QLabel *cardPartCountVal_ = nullptr;
    QLabel *cardPartRowsVal_ = nullptr;
    QLabel *cardPartUncompressedVal_ = nullptr;
    QLabel *cardPartCompressedVal_ = nullptr;
    QLabel *cardPartRatioVal_ = nullptr;
    QTableWidget *olapPartitionsTable_ = nullptr;
    QVector<quesail::OlapPartitionEntry> olapPartitions_;
    bool syncingOlapSelectors_ = false;

    // OLAP Tab 1: Slow Queries & Memory
    quesail::ui::Select *slowWindowSelect_ = nullptr;
    quesail::ui::NumberInput *slowMinMsInput_ = nullptr;
    quesail::ui::TextInput *slowFilterInput_ = nullptr;
    quesail::ui::Button *slowRefreshBtn_ = nullptr;
    QTableWidget *slowQueriesTable_ = nullptr;
    quesail::ui::Button *slowCopySqlBtn_ = nullptr;
    quesail::ui::Button *slowOpenQueryBtn_ = nullptr;
    SqlEditor *slowSqlPreview_ = nullptr;
    QVector<quesail::OlapSlowQueryEntry> olapSlowQueries_;
    QVector<int> visibleSlowQueryRows_;

    // OLAP Tab 2: Merges & Mutations / Alter & Load
    quesail::ui::CheckBox *mergesOnlyActiveCheck_ = nullptr;
    quesail::ui::Button *mergesRefreshBtn_ = nullptr;
    QTableWidget *mergesTable_ = nullptr;
    SqlEditor *mergeDetailPreview_ = nullptr;
    QVector<quesail::OlapBackgroundJobEntry> olapJobs_;

    // OLAP Tab 3: Replicas / Backends & Topology
    quesail::ui::TextInput *replicasFilterInput_ = nullptr;
    quesail::ui::Button *replicasRefreshBtn_ = nullptr;
    QTableWidget *replicasTable_ = nullptr;
    QTableWidget *topologyTable_ = nullptr;
    QVector<quesail::OlapReplicaOrBackendEntry> olapReplicas_;
    QVector<quesail::OlapTopologyEntry> olapTopology_;

    // Time-Series Tab 0: Catalog (Supertables / Devices & Measurements)
    quesail::ui::Select *tsDbSelect_ = nullptr;
    quesail::ui::TextInput *tsCatalogFilterInput_ = nullptr;
    quesail::ui::Button *tsCatalogRefreshBtn_ = nullptr;
    quesail::ui::Button *tsJumpToChartBtn_ = nullptr;
    QTreeWidget *tsCatalogTree_ = nullptr;
    QLabel *tsSelectedObjectLabel_ = nullptr;
    QTableWidget *tsSchemaTable_ = nullptr;
    struct TsCatalogObject {
        QString database;
        QString name;
        QString parentName;
        QString kind;
        QString detail;
    };
    QVector<TsCatalogObject> tsStables_;
    QVector<TsCatalogObject> tsObjects_;
    QStringList tsSelectedNumericCols_;
    QString tsSelectedTimestampCol_;
    bool syncingTsSelectors_ = false;

    // Time-Series Tab 1: Time Window & Trend Chart
    quesail::ui::Select *tsTargetSelect_ = nullptr;
    quesail::ui::Select *tsRangeSelect_ = nullptr;
    quesail::ui::Select *tsIntervalSelect_ = nullptr;
    quesail::ui::Select *tsAggSelect_ = nullptr;
    quesail::ui::Button *tsSyncSqlBtn_ = nullptr;
    quesail::ui::Button *tsRunBtn_ = nullptr;
    quesail::ui::Button *tsToggleViewBtn_ = nullptr;
    quesail::ui::Button *tsOpenQueryBtn_ = nullptr;
    SqlEditor *tsSqlEditor_ = nullptr;
    QLabel *tsChartSummaryLabel_ = nullptr;
    QStackedWidget *tsResultStack_ = nullptr;
    TimeSeriesChartWidget *tsChartWidget_ = nullptr;
    QTableWidget *tsResultTable_ = nullptr;
    bool tsSqlEditedManually_ = false;
    bool syncingTsSql_ = false;

    // Time-Series Tab 2: Storage & Compression Overview
    quesail::ui::Button *tsStorageRefreshBtn_ = nullptr;
    QLabel *tsCardDbsVal_ = nullptr;
    QLabel *tsCardTablesVal_ = nullptr;
    QLabel *tsCardRetentionVal_ = nullptr;
    QTableWidget *tsStorageTable_ = nullptr;
};
