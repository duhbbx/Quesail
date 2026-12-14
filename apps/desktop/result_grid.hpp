#pragma once
#include "result_model.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"
#include <QHash>
#include <QSet>
#include <QString>
#include <QVariant>
#include <Qt>
#include <functional>
#include <optional>
class QAbstractItemModel;
class QAbstractTableModel;
class QMenu;
class QModelIndex;
class QObject;
class QTableView;
class QTreeWidget;
namespace quesail::ui {
class ObjectGrid;
inline constexpr int kColumnCommentRole = Qt::UserRole + 4;
// Read-only query grids share native cell inspection, menus and bounded copy.
void configureResultGrid(ObjectGrid*, std::function<void(QMenu&, const QModelIndex&)> = {});
// Both browse and edit grids use the same presentation controls.
void retainResultColumnVisibility(QTableView&);
void editResultColumns(QTableView&);
void jumpToResultColumn(QTableView&);
void selectFilteredColumnItems(QTreeWidget&, bool checked);
void invertFilteredColumnItems(QTreeWidget&);
QString columnCommentAt(const QAbstractItemModel&, int column);
QAbstractTableModel* createTransposedResultModel(const QAbstractItemModel* source, int maxRows = 50,
                                                 QObject* parent = nullptr);
void showTransposedResultDialog(QTableView* grid);

struct RecordFormField {
    QString name;
    QString type;
    QString comment;
    QString displayValue;
    QString rawText;
    bool isNull = false;
    bool isHtml = false;
    bool isJson = false;
    int rawCharLength = 0;
    bool summaryTruncated = false;
};
struct RecordFormColumnWidths {
    int nameWidth = 160;
    int typeWidth = 100;
    int commentWidth = 0;
    int summaryWidth = 220;
};
RecordFormColumnWidths computeRecordFormColumnWidths(const QVector<RecordFormField>& fields,
                                                     int availableWidth = 520);
QString formatRecordFormSummaryValue(const RecordFormField& field, int maxChars = 240);
QVector<RecordFormField> extractRecordFormFields(const QAbstractItemModel* model, int row);
void showRecordFormDialog(QTableView* grid, int initialRow = -1);

struct GridSearchMatch {
    int row = -1;
    int column = -1;
};
QVector<GridSearchMatch> findGridMatches(const QAbstractItemModel* model,
                                         const QString& query,
                                         bool caseSensitive = false,
                                         bool wholeCell = false,
                                         int maxMatches = 10000);

QString resultSelectionSqlInsert(QTableView*);
QString formatGridSqlLiteral(const QVariant& value, quesail::DatabaseKind dialect,
                             const QString& columnType = {});
QStringList currentGridColumnOrder(const QTableView&);
QStringList loadSavedGridColumnOrder(const QString& tableKey);
bool applySavedGridColumnOrder(QTableView&, const QString& tableKey);
void saveGridColumnOrder(const QTableView&, const QString& tableKey);
void resetGridColumnOrder(QTableView&, const QString& tableKey);
void showColumnValueFrequencyDialog(QTableView* grid, int column,
                                    const std::function<void(const QString&, bool)>& onFilter = {});
// Throws before expanding very large selections; does not touch the clipboard.
QString resultSelectionText(QTableView*,bool includeHeaders=false,int valueRole=Qt::UserRole);

struct TreeScrollAnchor {
    int scrollValue = 0;
    QString currentItemKey;
};
TreeScrollAnchor captureTreeScrollAnchor(const QTreeWidget& tree, int keyRole = Qt::UserRole);
void restoreTreeScrollAnchor(QTreeWidget& tree, const TreeScrollAnchor& anchor, int keyRole = Qt::UserRole);

struct ResultViewStateSnapshot {
    std::optional<ResultModel::Filter> filter;
    QString whereFilter;
    QVector<ResultModel::SortColumn> sortColumns;
    int verticalScroll = 0;
    int horizontalScroll = 0;
    int currentRow = -1;
    int currentColumn = -1;
};
ResultViewStateSnapshot captureResultViewState(const ResultModel& model, const QTableView& grid);
void restoreResultViewState(ResultModel& model, QTableView& grid,
                            const ResultViewStateSnapshot& snapshot,
                            const QVector<int>& matchedWhereRows = {});
int computeTrailingColumnExtraWidth(int contentWidth, int headerWidth, int padding = 24, int maxExtra = 120);

struct TableViewPreferences {
    int sortColumn = -1;
    Qt::SortOrder sortOrder = Qt::AscendingOrder;
    bool valuePanelWordWrap = true;
};
void saveTableViewPreferences(const QString& tableKey, const TableViewPreferences& prefs);
TableViewPreferences loadTableViewPreferences(const QString& tableKey);
void resetTableViewPreferences(const QString& tableKey);
int computeBoundedHeaderColumnWidth(int nameWidthPx, int commentWidthPx, int sampleDataWidthPx,
                                    bool showComments, int minWidthPx = 64, int maxWidthPx = 320);
QStringList loadTableFilterHistory(const QString& tableKey);
void recordTableFilterHistory(const QString& tableKey, const QString& filterExpr, int maxEntries = 20);
void clearTableFilterHistory(const QString& tableKey);
Qt::SortOrder nextGridColumnSortOrder(int currentSortColumn,
                                      Qt::SortOrder currentOrder,
                                      int clickedColumn,
                                      Qt::SortOrder defaultInitialOrder = Qt::AscendingOrder);
struct GridVisibleRowRange {
    int firstRow = 0;
    int lastRow = -1;
    bool atBottom = false;
};
GridVisibleRowRange computeVirtualGridRowRange(int totalRows,
                                               int scrollOffsetPx,
                                               int viewportHeightPx,
                                               int rowHeightPx,
                                               int overscanRows = 5);
struct CopySelectionBudgetCheck {
    bool allowed = true;
    qint64 estimatedBytes = 0;
    QString warning;
};
CopySelectionBudgetCheck checkGridCopySelectionBudget(int selectedCellCount,
                                                      qint64 accumulatedBytes,
                                                      int maxCells = 100000,
                                                      qint64 maxBytes = 16LL * 1024 * 1024);
QString formatGridRowsAsSqlUpdate(quesail::DatabaseKind dialect,
                                  const QString& tableName,
                                  const QStringList& columns,
                                  const QStringList& columnTypes,
                                  const QVector<QVector<std::optional<QVariant>>>& rows,
                                  const QStringList& keyColumns = {},
                                  quesail::IdentifierQuoting quoting = quesail::IdentifierQuoting::Always);
QString formatResultTabTooltip(const QString& sql, bool enabled, int maxChars = 240);
bool shouldEnterCellEditOnKey(int qtKey, Qt::KeyboardModifiers modifiers, bool gridEditable);
QString formatFixedPrecisionDecimal(const QString& rawNumericText,
                                    int minFractionDigits = 2,
                                    int maxFractionDigits = 8,
                                    bool trimTrailingZeros = false);

class GridFilterRestoreHistory {
public:
    void recordClearedFilter(const QString& filterExpr);
    bool canRestore() const { return !stack_.isEmpty(); }
    QString popLastClearedFilter();
    QString peekLastClearedFilter() const { return stack_.isEmpty() ? QString() : stack_.last(); }
private:
    QStringList stack_;
};
QVector<int> findAllNullColumnIndices(const QAbstractItemModel* model, int maxScanRows = 5000);

struct GridCellReplacement {
    int row = 0;
    int column = 0;
    QString beforeText;
    QString afterText;
    bool isNullInput = false;
};

struct GridFindReplacePlan {
    int scannedCells = 0;
    int matchedCount = 0;
    bool capped = false;
    QVector<GridCellReplacement> previewEdits;
};

GridFindReplacePlan planGridFindAndReplace(const QAbstractItemModel* model,
                                           const QString& findText,
                                           const QString& replaceWith,
                                           bool caseSensitive = false,
                                           bool wholeCell = false,
                                           int targetColumn = -1,
                                           int maxEdits = 5000);

QStringList generateExcelDragFillSeries(const QStringList& seedValues, int targetCount);

struct GridColumnMatch {
    int columnIndex = -1;
    QString columnName;
    int score = 0;
};

QVector<GridColumnMatch> searchGridColumnsForJump(const QAbstractItemModel* model,
                                                    const QString& query,
                                                    int maxResults = 50);

GridFindReplacePlan planSelectedRowsBatchEdit(const QAbstractItemModel* model,
                                              const QVector<int>& selectedRows,
                                              int targetColumn,
                                              const QString& newValue,
                                              int maxEdits = 5000);

QVariant retainPendingNewRowDraftEdit(const QVariant& editedValue,
                                      const QVariant& columnDefaultValue,
                                      bool userModifiedCell);

int computeAutoFitColumnPixelWidth(const QString& headerText,
                                   const QStringList& sampledCellTexts,
                                   int avgCharWidthPx = 8,
                                   int minWidthPx = 64,
                                   int maxWidthPx = 640);

QVector<int> filterStructureRowsByQuery(const QStringList& names,
                                        const QStringList& types,
                                        const QStringList& comments,
                                        const QString& query);

struct GridColumnLayoutState {
    QStringList orderedColumns;
    QSet<QString> hiddenColumns;
    QHash<QString, int> columnWidthsPx;
};

GridColumnLayoutState reconcileGridColumnLayoutOnRefresh(const GridColumnLayoutState& savedLayout,
                                                         const QStringList& refreshedColumns);
}
