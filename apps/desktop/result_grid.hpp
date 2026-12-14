#pragma once
#include "result_model.hpp"
#include "quesail/database_types.hpp"
#include <QString>
#include <QVariant>
#include <Qt>
#include <functional>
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
};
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
}
