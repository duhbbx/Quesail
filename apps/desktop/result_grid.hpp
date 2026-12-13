#pragma once
#include <QString>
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
QString resultSelectionSqlInsert(QTableView*);
QStringList currentGridColumnOrder(const QTableView&);
QStringList loadSavedGridColumnOrder(const QString& tableKey);
bool applySavedGridColumnOrder(QTableView&, const QString& tableKey);
void saveGridColumnOrder(const QTableView&, const QString& tableKey);
void resetGridColumnOrder(QTableView&, const QString& tableKey);
void showColumnValueFrequencyDialog(QTableView* grid, int column,
                                    const std::function<void(const QString&, bool)>& onFilter = {});
// Throws before expanding very large selections; does not touch the clipboard.
QString resultSelectionText(QTableView*,bool includeHeaders=false,int valueRole=Qt::UserRole);
}
