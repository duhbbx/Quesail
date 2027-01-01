#pragma once

#include "quesail/types.hpp"
#include "quesail/visual_query_builder.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QPointer>
#include <atomic>
#include <functional>
#include <thread>
#include <vector>

class QFrame;
class QGraphicsScene;
class QLabel;
class QSplitter;
class QTabWidget;
class QTableView;
class SqlReadOnlyView;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class Select;
class TextInput;
} // namespace quesail::ui

class VisualQueryBuilderPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit VisualQueryBuilderPane(QWidget *parent = nullptr);
    ~VisualQueryBuilderPane() override;

    std::function<QVector<quesail::ConnectionProfile>()> connectionsProvider;
    std::function<void(const QString &connectionId, const QString &database, const QString &schema, const QString &sql)> openInQueryRequested;

    void setConnection(const quesail::ConnectionProfile &profile, const QString &schema = {}, const QString &database = {});
    void refreshConnections();
    void setBusy(bool busy) override;
    QJsonObject sessionState() const override;

    const quesail::VisualQueryModel &queryModel() const { return model_; }
    void addTableDefinition(const quesail::TableDefinition &definition, const QPointF &pos = {});

private:
    class PaletteListWidget;
    class CanvasView;
    class TableCardItem;
    class JoinEdgeItem;
    class OutputColumnsModel;
    class JoinsTableModel;
    class FiltersTableModel;
    class OrdersTableModel;

    void setupUi();
    void applyPaneTheme();
    void onConnectionChanged();
    void onDatabaseChanged();
    void onSchemaChanged();
    bool usesDatabaseSelector() const;
    QString selectedDatabase() const;
    quesail::ConnectionProfile effectiveProfile() const;
    void syncDatabaseControl(const QString &preferredDatabase = {});
    void fetchDatabasesAsync();
    void startLoadSchemasAndTables(const quesail::ConnectionProfile &profile, const QString &preferredSchema);
    void startLoadTablesForSchema(const quesail::ConnectionProfile &profile, const QString &schema);
    void populateTablePalette();
    void requestAddPaletteTable(const QString &tableName, const QPointF &scenePos, bool hasExplicitPos);
    void removeTableById(const QString &tableId);
    void toggleColumnSelected(const QString &tableId, const QString &columnName);
    void updateTableCanvasPos(const QString &tableId, const QPointF &pos);
    void rebuildCanvas();
    void updateCanvasEdgePaths();
    void refreshAllConfigModels();
    void refreshFieldPickers();
    void rebuildSqlPreview();
    void inferJoins();
    void clearCanvas();
    void runInQueryPage();
    void addJoinFromBar();
    void removeSelectedJoin();
    void addFilterFromBar();
    void removeSelectedFilter();
    void addOrderFromBar();
    void removeSelectedOrder();
    void moveSelectedOutputColumn(int delta);
    void removeSelectedOutputColumn();
    void updateActionStates();
    quesail::DatabaseKind currentDialect() const;
    void cancelPendingLoads();
    void launchBackgroundTask(std::function<void(const quesail::Cancellation &)> work);

    quesail::ConnectionProfile currentProfile_;
    QString currentDatabase_;
    QString currentSchema_;
    QStringList discoveredDatabases_;
    quint64 dbFetchGen_ = 0;
    QVector<quesail::ConnectionProfile> profiles_;
    QVector<quesail::CatalogNode> availableTables_;
    QHash<QString, quesail::TableDefinition> cachedDefinitions_;
    quesail::VisualQueryModel model_;
    int nextTableSeq_ = 1;
    quint64 loadGeneration_ = 0;

    bool externalBusy_ = false;
    bool loading_ = false;
    bool syncingUi_ = false;
    QString needsAuthProfileId_;
    quesail::Cancellation activeCancel_;

    struct BackgroundWorker {
        std::thread thread;
        std::shared_ptr<std::atomic_bool> finished;
    };
    std::vector<BackgroundWorker> workers_;

    // Toolbar controls
    quesail::ui::Select *connectionSelect_ = nullptr;
    quesail::ui::Select *databaseSelect_ = nullptr;
    quesail::ui::Select *schemaSelect_ = nullptr;
    quesail::ui::Button *inferJoinsButton_ = nullptr;
    quesail::ui::Button *generateSqlButton_ = nullptr;
    quesail::ui::Button *runInQueryButton_ = nullptr;
    quesail::ui::Button *clearCanvasButton_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    // Left palette
    quesail::ui::TextInput *tableFilterInput_ = nullptr;
    PaletteListWidget *tablePalette_ = nullptr;
    quesail::ui::Button *addTableButton_ = nullptr;

    // Center canvas
    QGraphicsScene *scene_ = nullptr;
    CanvasView *canvasView_ = nullptr;
    QHash<QString, TableCardItem *> cardItems_;
    QVector<JoinEdgeItem *> edgeItems_;

    // Bottom configuration + SQL preview
    QTabWidget *configTabs_ = nullptr;
    QTableView *outputColumnsView_ = nullptr;
    OutputColumnsModel *outputColumnsModel_ = nullptr;
    quesail::ui::CheckBox *distinctCheck_ = nullptr;
    quesail::ui::NumberInput *limitSpin_ = nullptr;

    QTableView *joinsView_ = nullptr;
    JoinsTableModel *joinsModel_ = nullptr;
    quesail::ui::Select *joinLeftPicker_ = nullptr;
    quesail::ui::Select *joinKindPicker_ = nullptr;
    quesail::ui::Select *joinRightPicker_ = nullptr;

    QTableView *filtersView_ = nullptr;
    FiltersTableModel *filtersModel_ = nullptr;
    quesail::ui::Select *filterLogicPicker_ = nullptr;
    quesail::ui::Select *filterColumnPicker_ = nullptr;
    quesail::ui::Select *filterOpPicker_ = nullptr;
    quesail::ui::TextInput *filterValueInput_ = nullptr;

    QTableView *ordersView_ = nullptr;
    OrdersTableModel *ordersModel_ = nullptr;
    quesail::ui::Select *orderColumnPicker_ = nullptr;
    quesail::ui::Select *orderDirPicker_ = nullptr;

    QFrame *sqlPreviewCard_ = nullptr;
    SqlReadOnlyView *sqlPreview_ = nullptr;
};
