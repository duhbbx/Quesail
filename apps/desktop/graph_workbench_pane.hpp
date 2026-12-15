#pragma once

#include "workspace_pane.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/types.hpp"

#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QPointer>
#include <QQueue>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <QWidget>
#include <functional>
#include <optional>

class QFrame;
class QHBoxLayout;
class QLabel;
class QScrollArea;
class QSplitter;
class QTabWidget;
class QTableWidget;
class SqlEditor;

namespace quesail {
class QueryService;
struct QueryOutcome;
}

namespace quesail::ui {
class Button;
class Select;
}

/**
 * @brief Interactive, theme-aware 2D graph canvas supporting zoom, pan, node dragging,
 * neighborhood & path highlighting, label filtering, and PNG/SVG export.
 */
class GraphCanvasWidget final : public QWidget {
    Q_OBJECT

public:
    explicit GraphCanvasWidget(QWidget *parent = nullptr);

    void setGraph(const quesail::GraphDocument &doc, bool relayout = true);
    void clear();

    const quesail::GraphDocument &document() const { return doc_; }
    quesail::GraphLayoutMode layoutMode() const { return layoutMode_; }
    void setLayoutMode(quesail::GraphLayoutMode mode);

    double zoomScale() const { return scale_; }
    QPointF panOffset() const { return origin_; }
    void setZoomScale(double scale);
    void zoomIn();
    void zoomOut();
    void fitToView();

    void selectNode(const QString &nodeId);
    void selectEdge(const QString &edgeId);
    void clearSelection();
    QString selectedNodeId() const { return selectedNodeId_; }
    QString selectedEdgeId() const { return selectedEdgeId_; }

    void setHighlightedPath(const QSet<QString> &nodeIds, const QSet<QString> &edgeIds);
    void clearHighlightedPath();

    void setHiddenLabels(const QSet<QString> &labels);
    const QSet<QString> &hiddenLabels() const { return hiddenLabels_; }
    bool isNodeVisible(const quesail::GraphNode &node) const;

    QImage renderPng(const QSize &size = {}) const;
    QByteArray exportSvgBytes() const;

    QPointF worldToScreen(const QPointF &worldPoint) const;
    QPointF screenToWorld(const QPointF &screenPoint) const;
    int hitTestNode(const QPointF &screenPoint) const;
    int hitTestEdge(const QPointF &screenPoint) const;

signals:
    void selectionChanged();
    void nodeExpandRequested(const QString &nodeId, const QStringList &labels);
    void zoomChanged(double scale);

protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    double nodeRadius(const quesail::GraphNode &node) const;
    QRectF visibleContentBounds() const;
    QSet<QString> connectedNodeIds() const;
    QSet<QString> connectedEdgeIds() const;
    void paintScene(QPainter &painter, const QSize &viewportSize) const;

    quesail::GraphDocument doc_;
    quesail::GraphLayoutMode layoutMode_ = quesail::GraphLayoutMode::ForceDirected;
    QSet<QString> hiddenLabels_;
    QSet<QString> pathNodeIds_;
    QSet<QString> pathEdgeIds_;
    QString selectedNodeId_;
    QString selectedEdgeId_;
    QString hoveredNodeId_;

    QPointF origin_;
    QPointF lastMousePos_;
    QPointF pressMousePos_;
    double scale_ = 1.0;
    int draggedNodeIndex_ = -1;
    bool panning_ = false;
    bool movedDuringPress_ = false;
    bool fitted_ = true;
};

/**
 * @brief Dedicated visual workbench pane for Neo4j (Cypher) and NebulaGraph (nGQL).
 */
class GraphWorkbenchPane final : public WorkspacePane {
    Q_OBJECT

public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;

    GraphWorkbenchPane(const quesail::ConnectionProfile &profile,
                       quesail::QueryService &service,
                       ResolveProfile resolveProfile,
                       std::function<void(const QString &)> openQueryDraft,
                       QWidget *parent = nullptr);
    ~GraphWorkbenchPane() override;

    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &state);
    void openDatabase(const QString &databaseName, bool loadSample = true);
    void setInitialQuery(const QString &query, const QString &databaseName = {}, bool autoRun = false);
    void disconnect();

    void runQuery();
    void stopQuery();
    void formatQuery();
    void expandNodeNeighbors(const QString &nodeId, const QStringList &labels = {});
    void setGraphDocument(const quesail::GraphDocument &doc);
    void applyQueryResult(const quesail::QueryResult &result, bool mergeNeighbors = false);

    quesail::DatabaseKind databaseKind() const { return driver_; }
    QString currentDatabase() const;
    const quesail::GraphDocument &graphDocument() const { return doc_; }
    GraphCanvasWidget *canvas() const { return canvas_; }
    QTabWidget *resultTabs() const { return resultTabs_; }
    SqlEditor *queryEditor() const { return queryEditor_; }
    QTableWidget *resultTable() const { return resultTable_; }
    QTableWidget *inspectorTable() const { return inspectorTable_; }
    SqlEditor *jsonViewEditor() const { return jsonViewEditor_; }

private:
    enum class TaskKind {
        RunQuery,
        ExpandNeighbors,
        ListDatabases
    };

    struct QueuedTask {
        TaskKind kind = TaskKind::RunQuery;
        QString database;
        QString query;
        quint64 generation = 0;
    };

    void setupUi();
    QWidget *buildGraphTab();
    QWidget *buildTableTab();
    QWidget *buildJsonTab();

    void populateDatabaseChoices(const QStringList &items, const QString &selectDb = {});
    void loadTemplates();
    void enqueueTask(TaskKind kind, const QString &databaseName, const QString &query);
    void pumpQueue();
    void handleOutcome(const quesail::QueryOutcome &outcome);
    void refreshThemeStyles();
    void updateControls();
    void updateSummaryBadges();
    void rebuildLabelFilters();
    void updateInspector();
    void populateResultTable(const quesail::QueryResult &result);
    void updateJsonView();
    void exportPng();
    void exportSvg();
    void exportJson();
    void copySelectedId();
    void copySelectedJson();

    QPointer<quesail::QueryService> service_;
    ResolveProfile resolveProfile_;
    std::function<void(const QString &)> openQueryDraft_;
    const QString sessionId_;
    quesail::DatabaseKind driver_ = quesail::DatabaseKind::Neo4j;
    bool readOnly_ = false;
    QString connectionName_;
    quint64 requestGeneration_ = 0;
    QSet<QString> openedDatabases_;
    QQueue<QueuedTask> queue_;
    std::optional<QueuedTask> activeTask_;
    bool databasesLoaded_ = false;

    quesail::GraphDocument doc_;
    quesail::QueryResult lastResult_;
    bool suppressingTemplateApply_ = false;
    bool suppressingDatabaseRun_ = false;

    // Header
    QLabel *titleLabel_ = nullptr;
    QLabel *engineBadge_ = nullptr;
    QLabel *readOnlyBadge_ = nullptr;
    QLabel *countsBadge_ = nullptr;
    QLabel *truncatedBadge_ = nullptr;
    quesail::ui::Button *openInQueryTabBtn_ = nullptr;

    // Query bar
    quesail::ui::Select *databaseSelect_ = nullptr;
    quesail::ui::Select *templateSelect_ = nullptr;
    quesail::ui::Button *runBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    quesail::ui::Button *formatBtn_ = nullptr;
    SqlEditor *queryEditor_ = nullptr;

    // Result tabs
    QTabWidget *resultTabs_ = nullptr;

    // Graph tab
    quesail::ui::Select *layoutSelect_ = nullptr;
    quesail::ui::Button *fitBtn_ = nullptr;
    quesail::ui::Button *zoomInBtn_ = nullptr;
    quesail::ui::Button *zoomOutBtn_ = nullptr;
    quesail::ui::Button *exportPngBtn_ = nullptr;
    quesail::ui::Button *exportSvgBtn_ = nullptr;
    quesail::ui::Button *exportJsonBtn_ = nullptr;
    QScrollArea *labelFilterScroll_ = nullptr;
    QWidget *labelFilterHost_ = nullptr;
    QHBoxLayout *labelFilterLayout_ = nullptr;
    QVector<quesail::ui::Button *> labelFilterButtons_;
    QSplitter *graphSplitter_ = nullptr;
    GraphCanvasWidget *canvas_ = nullptr;

    // Inspector drawer
    QFrame *inspectorPanel_ = nullptr;
    QLabel *inspectorTitleLabel_ = nullptr;
    QLabel *inspectorSubtitleLabel_ = nullptr;
    quesail::ui::Button *copyIdBtn_ = nullptr;
    quesail::ui::Button *copyJsonBtn_ = nullptr;
    quesail::ui::Button *expandNeighborsBtn_ = nullptr;
    QTableWidget *inspectorTable_ = nullptr;

    // Table & JSON views
    QTableWidget *resultTable_ = nullptr;
    quesail::ui::Button *copyJsonViewBtn_ = nullptr;
    SqlEditor *jsonViewEditor_ = nullptr;

    // Status bar
    QLabel *statusLabel_ = nullptr;
};
