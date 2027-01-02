#pragma once
#include "result_model.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"
#include "quesail/catalog.hpp"
#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVector>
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
inline constexpr int kDefaultMaxGridColumnWidth = 360;
inline constexpr int kMinMaxGridColumnWidth = 120;
inline constexpr int kMaxMaxGridColumnWidth = 1200;
// Read-only query grids share native cell inspection, menus and bounded copy.
void configureResultGrid(ObjectGrid*, std::function<void(QMenu&, const QModelIndex&)> = {});
void installResultHeader(QTableView* grid);
void autoFitGridColumns(QTableView* grid,
                        int maxColumnWidth = kDefaultMaxGridColumnWidth,
                        int minColumnWidth = 64,
                        int maxSampleRows = 120);
void installAdaptiveGridColumns(QTableView* grid,
                                int maxColumnWidth = kDefaultMaxGridColumnWidth,
                                int minColumnWidth = 56,
                                int maxSampleRows = 120);
void ensureGridHeaderColumnWidths(QTableView* grid, int maxColumnWidth = -1);
// Both browse and edit grids use the same presentation controls.
void inspectCell(QTableView* grid, const QModelIndex& index);
void retainResultColumnVisibility(QTableView&);
void editResultColumns(QTableView&);
void jumpToResultColumn(QTableView&);
void selectFilteredColumnItems(QTreeWidget&, bool checked);
void invertFilteredColumnItems(QTreeWidget&);
QString columnCommentAt(const QAbstractItemModel&, int column);
QAbstractTableModel* createTransposedResultModel(const QAbstractItemModel* source, int maxRows = 50,
                                                 QObject* parent = nullptr);
ObjectGrid* createTransposedResultGrid(QWidget* parent = nullptr);
void setTransposedResultGridFreezeFieldColumns(QTableView* grid, bool freeze);
bool transposedResultGridFreezeFieldColumns(const QTableView* grid);
void syncTransposedResultGridFrozenColumns(QTableView* grid);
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

int computeAlternatingRowGroupBand(int rowIndex, int groupSize);

QVector<int> computeFitToViewportColumnWidths(const QVector<int>& naturalWidthsPx,
                                              int viewportWidthPx,
                                              int minColWidthPx = 64);
QStringList buildVisibleColumnsProjection(const QStringList& allColumns,
                                          const QSet<QString>& selectedVisibleColumns);

QString formatGridCopyWithOptionalHeader(const QStringList& headers,
                                         const QVector<QStringList>& selectedRows,
                                         bool includeHeaderRow = true,
                                         QChar delimiter = QLatin1Char('\t'));
QString formatColumnValuesForClipboard(const QStringList& values,
                                       bool quoteAsSqlInList = false);

struct DataEditorNavState {
    QStringList historyFilters;
    int currentIndex = -1;
};
DataEditorNavState navigateDataEditorHistory(const DataEditorNavState& state, int delta);
QString elideExportTableNameMiddle(const QString& tableName, int maxChars = 48);

QVector<QPair<QString, QString>> buildVerticalRecordViewPairs(const QStringList& columnNames,
                                                              const QStringList& rowValues);
QString formatUnformattedIntegerCellSafely(qint64 value);
struct VerticalRecordFormField {
    QString fieldName;
    QString displayValue;
    int originalColumnIndex = -1;
};
QVector<VerticalRecordFormField> buildSortedVerticalRecordFormFields(const QStringList& columnNames,
                                                                     const QStringList& rowValues,
                                                                     bool sortAlphabetically = false,
                                                                     const QString& fieldFilter = {});
bool shouldShowFilterDropHint(bool hideFilterDropHintPreference, bool hasActiveFilter);
enum class SelectAllScope { ActiveTextInput = 0, ResultGrid, None };
SelectAllScope resolveScopedSelectAllTarget(bool textInputHasFocus, bool resultGridHasFocus);
QString buildQuickSelectAllTableSql(DatabaseKind kind,
                                      const QString& schemaName,
                                      const QString& tableName,
                                      int limit = 1000);
int computeBindVariablesDialogMinHeightPx(int fontPointSize, int variableCount);
QStringList preserveTableColumnOrderForFilterDialog(const QStringList& originalColumns,
                                                    const QStringList& selectedColumns);
Qt::SortOrder alignFilterDialogSortArrow(Qt::SortOrder gridSortOrder);
bool shouldApplyFilterDialogOnKey(int qtKey, Qt::KeyboardModifiers modifiers);
int recommendedFilterDebounceMs(int cachedRowCount);
struct GridPaginationState {
    int currentPage = 1;
    int totalPages = 1;
    int pageSize = 100;
    qint64 offset = 0;
    bool hasPrev = false;
    bool hasNext = false;
};
GridPaginationState computeGridPaginationState(qint64 totalRows,
                                               int requestedPage,
                                               int pageSize = 100);
bool shouldAutoOpenEnumComboOnFocus(bool isEnumColumn, bool focusedViaTabKey);
QVector<QStringList> parseTabularClipboardTextForNewRows(const QString& clipboardText,
                                                        QChar delimiter = QLatin1Char('\t'));
int resolveHorizontalWheelDelta(int angleDeltaX,
                                int angleDeltaY,
                                Qt::KeyboardModifiers modifiers);
int computeScaledGridHeaderHeightPx(int fontPixelHeight,
                                    double devicePixelRatio = 1.0,
                                    int headerLines = 1);
QStringList preserveResultColumnDisplayOrder(const QStringList& statementProjectionOrder,
                                            const QStringList& returnedColumns);
QString formatBinary16AsUuidIfApplicable(const QVariant& cellValue,
                                         const QString& columnTypeName,
                                         bool autoFormatBinary16Uuid = true);
struct GridFindMatch {
    int row = -1;
    int column = -1;
    QString columnHeader;
};
QVector<GridFindMatch> findTextInResultGridByColumnIndex(const QStringList& headers,
                                                          const QVector<QVariantList>& rows,
                                                          const QString& needle,
                                                          bool caseSensitive = false);
QString preparePastedCellValue(const QString& rawClipboardText, bool trimWhitespace);
QString resolveResultColumnThemeRole(bool isForeignKey,
                                     bool isPrimaryKey,
                                     const QString& columnTypeName);
bool shouldClearCellSelectionOverlayAfterEditorClose(bool editorClosed,
                                                   bool wasJsonOrDetailDialog);
int resolvePaginatedTableOpenLimit(int configuredPageSize);
}
