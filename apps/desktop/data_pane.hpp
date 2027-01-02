#pragma once
#include "quesail/cql_table_design.hpp"
#include "export_paths.hpp"
#include "result_model.hpp"
#include "workspace_pane.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/fk_navigation.hpp"
#include "quesail/table_actions.hpp"
#include <QAbstractTableModel>
#include <QPointer>
#include <functional>
#include <optional>

namespace quesail { class QueryService; }
namespace quesail::ui {
class CellInspectorDrawer;
class ObjectGrid;
}

class QAction;
class QComboBox;
class QEvent;
class QLineEdit;
class QSplitter;
class QStackedWidget;
class QToolButton;
class QTimer;
class QLabel;
class QMenu;
class DataJsonSurfaceWidget;
namespace quesail::ui { class DataPanePartitionBar; }
class DataGridModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    quesail::TableDefinition schema;
    quesail::DatabaseKind driver = quesail::DatabaseKind::Unknown;
    QVector<quesail::DataRowChange> rows;
    int rowNumberOffset = 0;
    bool editable=false, canInsertSingleRow=false, canModifyCqlRow=false, canUpdateSingleRow=false;
    using QAbstractTableModel::QAbstractTableModel;
    int rowCount(const QModelIndex& p={})const override{return p.isValid()?0:rows.size();}
    int columnCount(const QModelIndex& p={})const override{return p.isValid()?0:schema.columns.size();}
    QVariant data(const QModelIndex&,int role)const override;
    QVariant headerData(int,Qt::Orientation,int role)const override;
    Qt::ItemFlags flags(const QModelIndex&)const override;
    bool setData(const QModelIndex&,const QVariant&,int role=Qt::EditRole)override;
    void setPage(const quesail::DataPageResult&);
    bool canAddRow() const;
    void addRow();
    int duplicateRows(const QVector<int>& sourceRows);
    static QVector<QStringList> parseTabularClipboardRows(const QString &text);
    int pasteRowsAsNew(const QVector<QStringList> &tabularRows, bool firstRowIsHeader = false);
    bool canDeleteStagedRows(const QVector<int>&) const;
    void deleteRows(QVector<int>);
    bool isCellModified(const QModelIndex&) const;
    void restoreCell(const QModelIndex&);
    int restoreCells(const QModelIndexList&);
    void useDefault(const QModelIndex&);
    bool canUseDefault(const QModelIndex&) const;
    void discard();
    int pendingCount()const;
    QVector<quesail::DataRowChange> changes()const;
    QVector<quesail::DataRowChange> changesForRows(const QSet<int>& modelRows) const;
    int discardRows(const QSet<int>& modelRows);
    void acceptCommittedSubset(const QSet<int>& committedModelRows);
    bool requiresServerRefreshAfterCommit() const;
    void acceptCommittedChanges(QVector<int>& sourceRows, int baseRowCountBeforeApply);
    void applyCommittedChangesToResult(quesail::QueryResult& base, const QVector<int>& sourceRows) const;
    quesail::QueryResult exportResult()const;
    void setColumnFormat(int column, ResultModel::ColumnDisplayFormat format);
    ResultModel::ColumnDisplayFormat columnFormat(int column) const;
    void setHighlightMatchingValues(bool enabled);
    bool highlightMatchingValuesEnabled() const { return highlightMatchingValues_; }
    void setHighlightedMatchValue(std::optional<QVariant> value, int firstVisibleRow = -1, int lastVisibleRow = -1);
    void setShowColumnComments(bool show);
    bool showColumnComments() const { return showColumnComments_; }
    void setShowInvisibleChars(bool show);
    bool showInvisibleChars() const { return showInvisibleChars_; }
    void setTypeColorCodingEnabled(bool enabled);
    bool typeColorCodingEnabled() const { return typeColorCoding_; }
    void setNumericRightAligned(bool rightAligned);
    bool numericRightAligned() const { return numericRightAligned_; }
    void setSearchHighlight(const QString& query, bool caseSensitive = false);
    const QString& searchHighlightQuery() const { return searchHighlightQuery_; }
    const QVector<ResultModel::SearchMatch>& searchMatches() const { return searchMatches_; }
    int currentSearchMatchIndex() const { return currentSearchMatchIndex_; }
    std::optional<ResultModel::SearchMatch> navigateSearchMatch(int delta);
    bool hasForeignKeyAtColumn(int column) const;
    bool hasAnyForeignKey() const;
    QString foreignKeySummaryAtColumn(int column) const;
signals:
    void pendingChanged();
    void typeColorCodingChanged(bool enabled);
private:
    QHash<QString, ResultModel::ColumnDisplayFormat> columnFormats_;
    QVector<ResultModel::ColumnDisplayFormat> indexedColumnFormats_;
    QVector<bool> columnTypeIsTemporal_;
    QVector<bool> columnTypeIsNumeric_;
    QVector<QString> fkColumnLabels_;
    bool highlightMatchingValues_ = false;
    std::optional<QVariant> highlightedMatchValue_;
    bool showColumnComments_ = true;
    bool showInvisibleChars_ = false;
    bool typeColorCoding_ = false;
    bool numericRightAligned_ = true;
    QString searchHighlightQuery_;
    bool searchCaseSensitive_ = false;
    QVector<ResultModel::SearchMatch> searchMatches_;
    QSet<quint64> searchMatchKeys_;
    int currentSearchMatchIndex_ = -1;
    void rebuildColumnFormatCache();
    void rebuildForeignKeyCache();
    void rebuildSearchMatches();
};

class CachedQueryRowsEditor final : public QWidget {
    Q_OBJECT
public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;
    CachedQueryRowsEditor(quesail::ui::ObjectGrid&, const ResultModel&, quesail::QueryService&,
                          const quesail::ConnectionProfile&, const quesail::EditableQuerySnapshot&, ResolveProfile);
    DataGridModel* model() const { return model_; }
    void attach();
    void appendCellActions(QMenu&, const QModelIndex&);
    void finishCellEditing();
    void invalidate();
    bool dirty() const { return model_->pendingCount() > 0; }
    bool busy() const { return preparing_ || refreshing_ || !requestId_.isEmpty(); }
    const QString& statusText() const { return statusText_; }
    void setCommittedStatus(const QString& text);
    void setRefreshing(bool refreshing, const QString& status = {});
    void updateActions();
    void applyCommittedTo(quesail::QueryResult& base) const;
signals:
    void closed(const QString& status, bool stale);
    void statusTextChanged(const QString& text);
    void committed(const quesail::DataCommitResult& result);
    void refreshAfterCommitRequested(const quesail::DataCommitResult& result);
    void refreshRequested();
    void openSourceTableRequested();
    void activityChanged();
protected:
    void changeEvent(QEvent* event) override;
private:
    quesail::ui::ObjectGrid& grid_;
    quesail::QueryService& service_;
    quesail::DatabaseKind driver_;
    ResolveProfile resolveProfile_;
    DataGridModel* model_;
    QString tableName_;
    QVector<int> sourceRows_;
    int baseRowCount_ = 0;
    bool hasVersions_ = false;
    QToolButton *insert_, *duplicate_ = nullptr, *paste_ = nullptr, *remove_, *commit_, *discard_,
        *inspectCell_ = nullptr, *refresh_ = nullptr, *openSource_ = nullptr, *stop_;
    QString statusText_;
    QString requestId_;
    bool preparing_ = false, refreshing_ = false, stale_ = false, preserveStatusMessage_ = false;
    void setStatusText(const QString& text);
    QVector<int> selectedRows() const;
    void focusNewInsertedRow(int firstRow);
    void pasteClipboardRows();
    void updateStatusSummary();
    void commit();
    void finish(const QString&, const quesail::DataCommitResult&);
};

class DataPane final : public WorkspacePane {
    Q_OBJECT
    friend class WorkbenchRegressionTest;
    friend class DataPaneEnhancements;
public:
    struct FilterHistoryEntry {
        QString column;
        quesail::DataFilter op = quesail::DataFilter::None;
        QString value;
        bool operator==(const FilterHistoryEntry &other) const {
            return column == other.column && op == other.op && value == other.value;
        }
    };
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;
    DataPane(const quesail::ConnectionProfile &, const quesail::CatalogNode &,
             quesail::QueryService &, ResolveProfile, QWidget *parent = nullptr);
    bool dirty() const { return model->pendingCount() > 0; }
    bool isLoaded() const { return loaded; }
    const quesail::CatalogNode& tableNode() const { return genericTableStructure_ && loaded ? page.schema.node : node; }
    bool isCommitting() const { return operation_ == Operation::Commit; }
    bool matchesTable(const QString &id, const quesail::CatalogNode &table,
                      bool wholeSchema = false) const;
    QString tabTitle() const;
    QJsonObject viewSettings() const;
    quesail::QueryResult cachedRows() const { return model->exportResult(); }
    qint64 cachedDataBytes() const;
    int cachedRowCount() const { return model->rowCount(); }
    quesail::ui::ExportContext exportContext() const { return exportContext_; }
    void setBusy(bool) override;
    void updateWorkspaceActivity(Activity activity) override { setBusy(activity.exclusiveOperation); }
    void finishCellEditing();
    void cancelLoad();
    void preventEditingAfterSchemaChange();
    void preventEditingAfterConnectionChange();
    void requestRefresh();
    void stopAutomaticRefresh();
    void setDefaultPkSortDescending(bool descending);
    void setShowColumnComments(bool show);
    void setTypeColorCodingEnabled(bool enabled);
    void setFreezeTransposedFieldColumns(bool freeze);
    bool freezeTransposedFieldColumns() const { return freezeTransposedFieldColumns_; }
    void setMaxGridColumnWidth(int px);
    int maxGridColumnWidth() const { return maxGridColumnWidth_; }
    void setInitialFocusMode(const QString &mode);
    QString initialFocusMode() const { return initialFocusMode_; }
    QWidget *preferredInitialFocusWidget() const;
    bool hasActiveFilter() const;
    static quesail::DataFilter defaultFilterOperator();
    static void setDefaultFilterOperator(quesail::DataFilter op);
    static QVector<QPair<QString, quesail::DataFilter>> orderedFilterOperations();
    static QString filterOperatorLabel(quesail::DataFilter op);
    static QVector<FilterHistoryEntry> loadFilterHistory(const QString &tableKey);
    static void recordFilterHistory(const QString &tableKey, const FilterHistoryEntry &entry);
    static void clearFilterHistory(const QString &tableKey);
    static QString formatPageProgressLabel(int pageNumber, int pageSize, qint64 knownTotalRows);
    QString buildPreviewSelectSql() const;
    void linkColumnToFilterBar(int column, const QVariant &initialValue = {});
    void applyInitialFilter(const QString &columnName, quesail::DataFilter op, const QVariant &value);
    void openSavedView(const QJsonObject &);
    void invalidateTable(const QString &replacementName = {});
    void exportData();
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);

signals:
    void activityChanged();
    void operationFinished();
    void statusChanged(const QString &message);
    void errorOccurred(const QString &title, const QString &detail);
    void tabTitleChanged(const QString &title);
    void tableDesignRequested();
    void cqlTableEditRequested(const quesail::CatalogNode&, quesail::CqlTableAction);
    void tablePropertiesRequested();
    void managePartitionsRequested(const QString &activePartition);
    void tableTaskRequested(quesail::TableAction);
    void foreignKeyJumpRequested(const quesail::FkJumpTarget &target, const QVariant &value);
    void newTableQueryRequested(const QString &sql);

protected:
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class Operation { Idle, Load, Commit };
    quesail::QueryService &service_;
    ResolveProfile resolveProfile_;
    quesail::ui::ExportContext exportContext_;
    quesail::DatabaseKind driver_;
    bool connectionReadOnly_ = false;
    QString connectionName_;
    quesail::ConnectionEnvironment connectionEnvironment_ = quesail::ConnectionEnvironment::Unspecified;
    quesail::CatalogNode node;
    quesail::DataPageResult page;
    quesail::DataPageRequest pending;
    QString requestId_;
    Operation operation_ = Operation::Idle;
    bool busy_ = false, loaded = false, blocked = false;
    bool automaticRead_ = false;
    QTimer *autoRefresh_;
    QAction *autoRefreshOff_;
    QToolButton *autoRefreshButton_, *columns_, *columnJump_, *advancedCriteria_;
    QToolButton *filterHistory_ = nullptr;
    QToolButton *viewSqlButton_ = nullptr;
    quesail::ui::DataPanePartitionBar *partitionBar_ = nullptr;
    QToolButton *fkPreviewButton_ = nullptr, *fkJumpButton_ = nullptr;
    QPersistentModelIndex fkPressIndex_;
    QVector<QToolButton*> objectButtons_;
    QToolButton* genericTableStructure_ = nullptr;
    QToolButton* cqlTableStructure_ = nullptr;
    QVector<QAction*> writeTools_;
    std::optional<quesail::ConnectionProfile> autoRefreshProfile_;
    std::optional<quesail::DataFilterTerm> pendingInitialFilter_;

    DataGridModel *model;
    quesail::ui::ObjectGrid *grid;
    QSplitter *bodySplitter_ = nullptr;
    QStackedWidget *dataViewStack_ = nullptr;
    DataJsonSurfaceWidget *jsonView_ = nullptr;
    QToolButton *jsonViewToggle_ = nullptr;
    quesail::ui::ObjectGrid *transposedGrid_ = nullptr;
    QPointer<QAbstractTableModel> transposedModel_;
    quesail::ui::CellInspectorDrawer *inspectorDrawer_ = nullptr;
    QToolButton *inspectorBtn_ = nullptr;
    bool freezeTransposedFieldColumns_ = true;
    int maxGridColumnWidth_ = 360;
    QStringList lastAutoFitSignature_;
    bool lastAutoFitHadRows_ = false;
    QToolButton *refresh, *add, *remove, *commit, *discard, *stop, *first,
        *previous, *next, *apply;
    QComboBox *filterColumn, *filterOp, *sortColumn, *direction, *pageSize;
    QLineEdit *filterValue;
    QLabel *pageProgressLabel_ = nullptr;
    QLabel *summary, *transaction;
    QString initialFocusMode_ = QStringLiteral("grid");
    bool initialFocusApplied_ = false;

    std::optional<quesail::ConnectionProfile> targetProfile();
    bool loadPage(bool automatic = false);
    void setAutoRefreshInterval(int seconds);
    void refreshAutomatically();
    QVector<int> selectedRowsForDeletion() const;
    void commitChanges();
    void finishPage(const QString &, const quesail::DataPageResult &);
    void finishCommit(const QString &, const quesail::DataCommitResult &);
    void startOperation(Operation, const QString &id, const QString &message);
    void finishOperation();
    QString applyPageResult(const quesail::DataPageResult &);
    QString applyCommitResult(const quesail::DataCommitResult &);
    void updateActions();
    void showCell();
    void editDataCriteria();
    void showColumnSortMenu(const QPoint&);
    void updateSortIndicator();
    void acceptPage(const quesail::DataPageResult&);
    void prepareFirstPage();
    QVector<quesail::DataPageRequest> history_,pendingHistory_;
    bool confirmDiscard();
    quesail::DataPageRequest controlsRequest()const;
    void queue(const quesail::DataPageRequest&,QVector<quesail::DataPageRequest>);
    void applyQuickCellFilter(int column, quesail::DataFilter op, const QVariant &value);
    void clearQuickFilter();
    void rebuildFilterOperatorItems();
    QVector<quesail::FkJumpTarget> currentCellForeignKeyTargets(QVariant *cellValueOut = nullptr) const;
    void previewForeignKeyRow(const quesail::FkJumpTarget &target, const QVariant &value);
    void triggerForeignKeyAtCurrentCell(bool previewOnly);
    void syncTransposedGrid();
    void ensureInspectorViews();
    void updateSelectionInspector();
};
