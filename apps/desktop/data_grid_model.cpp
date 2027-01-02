#include "data_pane.hpp"
#include "result_grid_appearance.hpp"

#include <algorithm>

namespace {
bool isNullCell(const QVariant &v) { return !v.isValid() || v.isNull(); }
} // namespace

void DataGridModel::rebuildColumnFormatCache() {
    const int cols = schema.columns.size();
    indexedColumnFormats_.resize(cols);
    columnTypeIsTemporal_.resize(cols);
    columnTypeIsNumeric_.resize(cols);
    for (int c = 0; c < cols; ++c) {
        indexedColumnFormats_[c] = columnFormats_.value(schema.columns.at(c).name, ResultModel::ColumnDisplayFormat::Default);
        columnTypeIsTemporal_[c] = ResultModel::isTemporalColumnType(schema.columns.at(c).type);
        columnTypeIsNumeric_[c] = quesail::ui::isNumericSqlColumnType(schema.columns.at(c).type);
    }
}

void DataGridModel::setColumnFormat(int column, ResultModel::ColumnDisplayFormat format) {
    if (column < 0 || column >= schema.columns.size())
        return;
    const QString name = schema.columns.at(column).name;
    if (format == ResultModel::ColumnDisplayFormat::Default)
        columnFormats_.remove(name);
    else
        columnFormats_.insert(name, format);
    if (column < indexedColumnFormats_.size())
        indexedColumnFormats_[column] = format;
    if (rowCount() > 0)
        emit dataChanged(index(0, column), index(rowCount() - 1, column),
                         {Qt::DisplayRole, Qt::ToolTipRole, Qt::ForegroundRole});
}

ResultModel::ColumnDisplayFormat DataGridModel::columnFormat(int column) const {
    if (column < 0 || column >= schema.columns.size())
        return ResultModel::ColumnDisplayFormat::Default;
    return indexedColumnFormats_.value(column, ResultModel::ColumnDisplayFormat::Default);
}

void DataGridModel::setHighlightMatchingValues(bool enabled) {
    if (highlightMatchingValues_ == enabled)
        return;
    highlightMatchingValues_ = enabled;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::BackgroundRole});
}

void DataGridModel::setHighlightedMatchValue(std::optional<QVariant> value, int firstVisibleRow, int lastVisibleRow) {
    if (value && isNullCell(*value))
        value.reset();
    const bool unchanged = (!value.has_value() && !highlightedMatchValue_.has_value()) ||
        (value.has_value() && highlightedMatchValue_.has_value() &&
         ResultModel::sameHighlightValue(*value, *highlightedMatchValue_));
    if (unchanged)
        return;
    highlightedMatchValue_ = std::move(value);
    if (highlightMatchingValues_ && rowCount() > 0 && columnCount() > 0) {
        const int startRow = (firstVisibleRow >= 0 && lastVisibleRow >= firstVisibleRow)
            ? std::clamp(firstVisibleRow, 0, rowCount() - 1)
            : 0;
        const int endRow = (firstVisibleRow >= 0 && lastVisibleRow >= firstVisibleRow)
            ? std::clamp(lastVisibleRow, startRow, rowCount() - 1)
            : (rowCount() - 1);
        emit dataChanged(index(startRow, 0), index(endRow, columnCount() - 1), {Qt::BackgroundRole});
    }
}

void DataGridModel::setShowColumnComments(bool show) {
    if (showColumnComments_ == show)
        return;
    showColumnComments_ = show;
    if (columnCount() > 0)
        emit headerDataChanged(Qt::Horizontal, 0, columnCount() - 1);
}

void DataGridModel::setShowInvisibleChars(bool show) {
    if (showInvisibleChars_ == show)
        return;
    showInvisibleChars_ = show;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1),
                         {Qt::DisplayRole, Qt::ToolTipRole});
}

void DataGridModel::setTypeColorCodingEnabled(bool enabled) {
    if (typeColorCoding_ == enabled)
        return;
    typeColorCoding_ = enabled;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::ForegroundRole});
    emit typeColorCodingChanged(enabled);
}

void DataGridModel::setNumericRightAligned(bool rightAligned) {
    if (numericRightAligned_ == rightAligned)
        return;
    numericRightAligned_ = rightAligned;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::TextAlignmentRole});
}

void DataPane::setTypeColorCodingEnabled(bool enabled) {
    model->setTypeColorCodingEnabled(enabled);
}

QVector<quesail::DataRowChange> DataGridModel::changesForRows(const QSet<int>& modelRows) const {
    QVector<quesail::DataRowChange> out;
    for (int i = 0; i < rows.size(); ++i) {
        if (modelRows.contains(i) && rows.at(i).state != quesail::DataRowState::Clean)
            out.append(rows.at(i));
    }
    return out;
}

int DataGridModel::discardRows(const QSet<int>& modelRows) {
    if (modelRows.isEmpty())
        return 0;
    QVector<int> insertedToRemove;
    int reverted = 0;
    for (int i = 0; i < rows.size(); ++i) {
        if (!modelRows.contains(i))
            continue;
        auto& row = rows[i];
        if (row.state == quesail::DataRowState::Inserted) {
            insertedToRemove.append(i);
            ++reverted;
        } else if (row.state == quesail::DataRowState::Modified || row.state == quesail::DataRowState::Deleted) {
            row.state = quesail::DataRowState::Clean;
            row.values = row.original;
            row.touched.clear();
            row.defaulted.clear();
            emit dataChanged(index(i, 0), index(i, qMax(0, columnCount() - 1)));
            ++reverted;
        }
    }
    if (!insertedToRemove.isEmpty()) {
        std::sort(insertedToRemove.begin(), insertedToRemove.end(), std::greater<int>());
        for (int r : insertedToRemove) {
            beginRemoveRows({}, r, r);
            rows.removeAt(r);
            endRemoveRows();
        }
    }
    if (reverted > 0) {
        if (!searchHighlightQuery_.isEmpty())
            rebuildSearchMatches();
        emit pendingChanged();
    }
    return reverted;
}

void DataGridModel::acceptCommittedSubset(const QSet<int>& committedModelRows) {
    if (committedModelRows.isEmpty())
        return;
    QVector<int> deletedToRemove;
    bool changed = false;
    for (int i = 0; i < rows.size(); ++i) {
        if (!committedModelRows.contains(i))
            continue;
        auto& row = rows[i];
        if (row.state == quesail::DataRowState::Deleted) {
            deletedToRemove.append(i);
            changed = true;
        } else if (row.state == quesail::DataRowState::Inserted || row.state == quesail::DataRowState::Modified) {
            row.state = quesail::DataRowState::Clean;
            row.original = row.values;
            row.touched.clear();
            row.defaulted.clear();
            emit dataChanged(index(i, 0), index(i, qMax(0, columnCount() - 1)));
            changed = true;
        }
    }
    if (!deletedToRemove.isEmpty()) {
        std::sort(deletedToRemove.begin(), deletedToRemove.end(), std::greater<int>());
        for (int r : deletedToRemove) {
            beginRemoveRows({}, r, r);
            rows.removeAt(r);
            endRemoveRows();
        }
    }
    if (changed) {
        if (!searchHighlightQuery_.isEmpty())
            rebuildSearchMatches();
        emit pendingChanged();
    }
}
