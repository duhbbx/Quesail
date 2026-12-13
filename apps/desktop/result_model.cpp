#include "result_model.hpp"
#include <QApplication>
#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QPalette>
#include <QRegularExpression>
#include <QTime>
#include <algorithm>
#include <cmath>

namespace {
using Operator = ResultModel::FilterOperator;

bool isNull(const QVariant& cell) { return !cell.isValid() || cell.isNull(); }

bool matches(const QVariant& value, const ResultModel::Filter& filter) {
    if (filter.op == Operator::IsNull) return isNull(value);
    if (filter.op == Operator::IsNotNull) return !isNull(value);
    if (isNull(value)) return false;
    const auto text = value.userType() == QMetaType::QByteArray
        ? QString::fromLatin1(value.toByteArray().toHex()) : value.toString();
    switch (filter.op) {
    case Operator::Contains: return text.contains(filter.text, Qt::CaseInsensitive);
    case Operator::Equals: return text.compare(filter.text, Qt::CaseInsensitive) == 0;
    case Operator::StartsWith: return text.startsWith(filter.text, Qt::CaseInsensitive);
    default: return false;
    }
}

struct Number {
    bool negative = false;
    quint64 whole = 0;
    std::optional<double> real;
};

std::optional<Number> number(const QVariant& value) {
    switch (value.userType()) {
    case QMetaType::Bool:
    case QMetaType::UChar:
    case QMetaType::UShort:
    case QMetaType::UInt:
    case QMetaType::ULong:
    case QMetaType::ULongLong:
        return Number{false, value.toULongLong(), {}};
    case QMetaType::SChar:
    case QMetaType::Char:
    case QMetaType::Short:
    case QMetaType::Int:
    case QMetaType::Long:
    case QMetaType::LongLong: {
        const auto signedValue = value.toLongLong();
        return Number{signedValue < 0, signedValue < 0 ? 0 - quint64(signedValue) : quint64(signedValue), {}};
    }
    case QMetaType::Double:
    case QMetaType::Float: {
        const auto real = value.toDouble();
        if (std::isnan(real)) return {};
        return Number{real < 0, 0, std::abs(real)};
    }
    default:
        return {};
    }
}

template <typename T>
int compare(T a, T b) { return a < b ? -1 : a > b ? 1 : 0; }

int compareMagnitude(const Number& a, const Number& b) {
    if (!a.real && !b.real) return compare(a.whole, b.whole);
    if (a.real && b.real) return compare(*a.real, *b.real);
    if (b.real) return -compareMagnitude(b, a);
    // Compare the integer part without rounding a 64-bit SQL integer to double.
    if (*a.real >= 0x1p64) return 1;
    const auto floor = quint64(*a.real);
    const auto order = compare(floor, b.whole);
    return order != 0 ? order : (*a.real > double(floor) ? 1 : 0);
}

int compareValues(const QVariant& a, const QVariant& b, Qt::SortOrder direction) {
    // Missing values remain last for either direction.
    if (isNull(a) || isNull(b)) return compare(isNull(a), isNull(b));
    const auto left = number(a), right = number(b);
    int order;
    if (left && right) {
        order = left->negative != right->negative ? compare(right->negative, left->negative)
            : (left->negative ? -1 : 1) * compareMagnitude(*left, *right);
    } else if (left || right) {
        order = compare(bool(right), bool(left));
    } else if (a.userType() == QMetaType::QByteArray || b.userType() == QMetaType::QByteArray) {
        if (a.userType() == b.userType()) order = a.toByteArray().compare(b.toByteArray());
        else order = compare(a.userType() == QMetaType::QByteArray, b.userType() == QMetaType::QByteArray);
    } else {
        const auto first = a.toString(), second = b.toString();
        order = first.compare(second, Qt::CaseInsensitive);
        if (order == 0) order = first.compare(second, Qt::CaseSensitive);
    }
    return direction == Qt::AscendingOrder ? (order < 0 ? -1 : order > 0 ? 1 : 0) :
        (order < 0 ? 1 : order > 0 ? -1 : 0);
}

std::optional<QString> formatUnixTimestamp(const QVariant& value, ResultModel::ColumnDisplayFormat format) {
    if (format == ResultModel::ColumnDisplayFormat::Default || isNull(value))
        return {};
    bool ok = false;
    qint64 raw = 0;
    if (value.userType() == QMetaType::LongLong || value.userType() == QMetaType::Int ||
        value.userType() == QMetaType::UInt || value.userType() == QMetaType::ULongLong) {
        raw = value.toLongLong(&ok);
    } else if (value.userType() == QMetaType::Double) {
        const double d = value.toDouble(&ok);
        if (ok && std::isfinite(d) && std::abs(d) < 9e15)
            raw = static_cast<qint64>(d);
        else
            ok = false;
    } else if (value.userType() == QMetaType::QString) {
        raw = value.toString().trimmed().toLongLong(&ok);
    }
    if (!ok)
        return {};
    constexpr qint64 minSec = -62135596800LL;
    constexpr qint64 maxSec = 253402300799LL;
    if (format == ResultModel::ColumnDisplayFormat::UnixSeconds) {
        if (raw < minSec || raw > maxSec)
            return {};
        return QDateTime::fromSecsSinceEpoch(raw).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
    if (raw < minSec * 1000LL || raw > maxSec * 1000LL)
        return {};
    return QDateTime::fromMSecsSinceEpoch(raw).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}

bool looksLikeTemporalValue(const QVariant& value, const QString& columnType) {
    const auto t = value.userType();
    if (t == QMetaType::QDate || t == QMetaType::QTime || t == QMetaType::QDateTime)
        return true;
    if (t == QMetaType::QString) {
        static const QRegularExpression isoDate(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}(?:[T ]\\d{2}:\\d{2}:\\d{2}.*)?$"));
        if (isoDate.match(value.toString().trimmed()).hasMatch())
            return true;
    }
    const auto upperType = columnType.toUpper();
    return upperType.contains(QLatin1String("DATE")) || upperType.contains(QLatin1String("TIME"));
}
} // namespace

QVariant ResultModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rowCount() || index.column() >= columnCount()) return {};
    const auto row = sourceRow(index.row());
    const auto value = result_.rows[row].value(index.column());
    if(role==Qt::UserRole)return value;
    const bool null = !value.isValid() || value.isNull();
    const auto fmt = columnFormat(index.column());
    const auto tsText = formatUnixTimestamp(value, fmt);
    if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
        if (null) return QString("NULL");
        if (tsText) {
            if (role == Qt::ToolTipRole)
                return *tsText + QStringLiteral("\n原始值: ") + value.toString();
            return *tsText;
        }
        if (value.userType() == QMetaType::QByteArray) return QString("[BLOB: %1 bytes]").arg(value.toByteArray().size());
        auto text = value.toString();
        const int max = role == Qt::ToolTipRole ? 1024 : 150;
        return text.size() > max ? text.left(max) + "…" : text;
    }
    if (role == Qt::ForegroundRole) {
        const bool dark = QApplication::instance() &&
            QApplication::palette().color(QPalette::Window).lightness() < 128;
        if (null) return QColor(dark ? "#8b9bb0" : "#8291a1");
        if (!typeColorCoding_) return {};
        if (tsText || looksLikeTemporalValue(value, result_.columnTypes.value(index.column())))
            return QColor(dark ? "#7ee2a8" : "#1f6e43");
        const auto type = value.userType();
        if (type == QMetaType::Bool)
            return QColor(dark ? "#c4b5fd" : "#6d28d9");
        if (type == QMetaType::QByteArray)
            return QColor(dark ? "#f5c26b" : "#8a5a18");
        if (number(value))
            return QColor(dark ? "#67c6e3" : "#0f5c7a");
        return {};
    }
    if (role == Qt::TextAlignmentRole) {
        const auto type = value.userType();
        const bool numeric = !tsText && (type == QMetaType::LongLong || type == QMetaType::Int || type == QMetaType::Double ||
                                         type == QMetaType::UInt || type == QMetaType::ULongLong);
        return int((numeric ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    }
    return {};
}
QVariant ResultModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if(orientation==Qt::Horizontal && role==Qt::UserRole)return result_.columns.value(section);
    if(orientation==Qt::Horizontal && role==Qt::ToolTipRole)return result_.columns.value(section)+(result_.columnTypes.value(section).isEmpty()?QString{}:"\n"+result_.columnTypes.value(section));
    if (role != Qt::DisplayRole) return {};
    return orientation == Qt::Horizontal ? QVariant(result_.columns.value(section)+(result_.columnTypes.value(section).isEmpty()?QString{}:"\n"+result_.columnTypes.value(section))) : QVariant(section + 1);
}
void ResultModel::setResult(quesail::QueryResult result) {
    beginResetModel();
    result_ = std::move(result);
    filter_.reset();
    whereFilter_.clear();
    whereRows_.clear();
    sort_.clear();
    displayRows_.clear();
    endResetModel();
}

void ResultModel::setResultPreservingView(quesail::QueryResult result) {
    if (result.columns != result_.columns) {
        setResult(std::move(result));
        return;
    }
    beginResetModel();
    result_ = std::move(result);
    whereFilter_.clear();
    whereRows_.clear();
    rebuildView();
    endResetModel();
}

void ResultModel::setColumnFormat(int column, ColumnDisplayFormat format) {
    if (column < 0 || column >= result_.columns.size())
        return;
    const QString name = result_.columns.at(column);
    if (format == ColumnDisplayFormat::Default)
        columnFormats_.remove(name);
    else
        columnFormats_.insert(name, format);
    if (rowCount() > 0)
        emit dataChanged(index(0, column), index(rowCount() - 1, column),
                         {Qt::DisplayRole, Qt::ToolTipRole, Qt::ForegroundRole, Qt::TextAlignmentRole});
}

ResultModel::ColumnDisplayFormat ResultModel::columnFormat(int column) const {
    if (column < 0 || column >= result_.columns.size())
        return ColumnDisplayFormat::Default;
    return columnFormats_.value(result_.columns.at(column), ColumnDisplayFormat::Default);
}

void ResultModel::setTypeColorCodingEnabled(bool enabled) {
    if (typeColorCoding_ == enabled)
        return;
    typeColorCoding_ = enabled;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::ForegroundRole});
}

quesail::QueryResult ResultModel::displayedResult() const {
    if (!hasView()) return result_;
    auto result = result_;
    result.rows.clear();
    result.rows.reserve(displayRows_.size());
    for (const int row : displayRows_)
        result.rows << result_.rows[row];
    return result;
}

void ResultModel::setSortColumn(int column, Qt::SortOrder order, bool append) {
    if (column < -1 || column >= columnCount()) return;
    beginResetModel();
    if (!append || column == -1) sort_.clear();
    if (column >= 0) {
        const auto previous = std::find_if(sort_.begin(), sort_.end(), [column](const auto& entry) {
            return entry.column == column;
        });
        if (previous == sort_.end()) sort_ << SortColumn{column, order};
        else previous->order = order;
    }
    rebuildView();
    endResetModel();
}

void ResultModel::setFilter(std::optional<Filter> filter) {
    if (filter && (filter->column < 0 || filter->column >= columnCount())) return;
    beginResetModel();
    filter_ = std::move(filter);
    whereFilter_.clear();
    whereRows_.clear();
    rebuildView();
    endResetModel();
}

void ResultModel::setWhereFilter(QString expression, QVector<int> rows) {
    if (std::any_of(rows.cbegin(), rows.cend(), [&](int row) { return row < 0 || row >= result_.rows.size(); }))
        return;
    beginResetModel();
    filter_.reset();
    whereFilter_ = std::move(expression);
    whereRows_ = std::move(rows);
    rebuildView();
    endResetModel();
}

void ResultModel::rebuildView() {
    displayRows_.clear();
    if (!hasView()) return;
    if (!whereFilter_.isEmpty()) {
        displayRows_ = whereRows_;
    } else {
        displayRows_.reserve(result_.rows.size());
        for (int row = 0; row < result_.rows.size(); ++row)
            if (!filter_ || matches(result_.rows[row].value(filter_->column), *filter_))
                displayRows_ << row;
    }
    if (sort_.isEmpty()) return;
    std::stable_sort(displayRows_.begin(), displayRows_.end(), [&](int a, int b) {
        for (const auto& sort : sort_) {
            const auto order = compareValues(result_.rows[a].value(sort.column),
                                             result_.rows[b].value(sort.column), sort.order);
            if (order != 0) return order < 0;
        }
        return false;
    });
}

void ResultModel::appendPreview(const quesail::QueryResult &batch) {
    if (batch.rows.isEmpty()) return;
    if (hasView()) {
        beginResetModel();
        result_.rows += batch.rows;
        result_.cachedBytes += batch.cachedBytes;
        rebuildView();
        endResetModel();
        return;
    }
    const auto first = rowCount();
    beginInsertRows({}, first, first + int(batch.rows.size()) - 1);
    result_.rows += batch.rows;
    result_.cachedBytes += batch.cachedBytes;
    endInsertRows();
}

void ResultModel::finishPreview(const quesail::QueryResult &result) {
    const auto oldCount = result_.rows.size();
    if (result_.columns != result.columns || oldCount > result.rows.size()) {
        setResult(result);
        return;
    }
    if (hasView()) {
        beginResetModel();
        result_ = result;
        whereFilter_.clear();
        whereRows_.clear();
        rebuildView();
        endResetModel();
        return;
    }
    if (oldCount < result.rows.size())
        beginInsertRows({}, oldCount, int(result.rows.size()) - 1);
    result_ = result;
    if (oldCount < result.rows.size())
        endInsertRows();
}
