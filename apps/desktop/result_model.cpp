#include "result_model.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QApplication>
#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QPalette>
#include <QTime>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace {
using Operator = ResultModel::FilterOperator;

bool isNull(const QVariant& cell) { return !cell.isValid() || cell.isNull(); }

bool containsCjk(const QString& text) {
    for (const QChar ch : text) {
        const ushort code = ch.unicode();
        if (code >= 0x4E00 && code <= 0x9FFF)
            return true;
    }
    return false;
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

std::optional<QVariant> parseNumericFilterText(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return std::nullopt;
    bool ok = false;
    const qlonglong signedVal = trimmed.toLongLong(&ok);
    if (ok)
        return QVariant::fromValue(signedVal);
    const qulonglong unsignedVal = trimmed.toULongLong(&ok);
    if (ok)
        return QVariant::fromValue(unsignedVal);
    const double doubleVal = trimmed.toDouble(&ok);
    if (ok && std::isfinite(doubleVal))
        return QVariant::fromValue(doubleVal);
    return std::nullopt;
}

bool matches(const QVariant& value, const ResultModel::Filter& filter) {
    if (filter.op == Operator::IsNull) return isNull(value);
    if (filter.op == Operator::IsNotNull) return !isNull(value);
    if (filter.op == Operator::NotEquals) {
        if (isNull(value)) return true;
        const auto text = value.userType() == QMetaType::QByteArray
            ? QString::fromLatin1(value.toByteArray().toHex()) : value.toString();
        return text.compare(filter.text, Qt::CaseInsensitive) != 0;
    }
    if (isNull(value)) return false;
    const auto text = value.userType() == QMetaType::QByteArray
        ? QString::fromLatin1(value.toByteArray().toHex()) : value.toString();
    switch (filter.op) {
    case Operator::Contains: return text.contains(filter.text, Qt::CaseInsensitive);
    case Operator::Equals: return text.compare(filter.text, Qt::CaseInsensitive) == 0;
    case Operator::StartsWith: return text.startsWith(filter.text, Qt::CaseInsensitive);
    case Operator::Less:
    case Operator::AtMost:
    case Operator::Greater:
    case Operator::AtLeast: {
        int cmp = 0;
        const auto parsedNum = number(value) ? parseNumericFilterText(filter.text) : std::nullopt;
        if (parsedNum) {
            cmp = compareValues(value, *parsedNum, Qt::AscendingOrder);
        } else {
            cmp = text.compare(filter.text, Qt::CaseInsensitive);
            if (cmp == 0)
                cmp = text.compare(filter.text, Qt::CaseSensitive);
        }
        if (filter.op == Operator::Less) return cmp < 0;
        if (filter.op == Operator::AtMost) return cmp <= 0;
        if (filter.op == Operator::Greater) return cmp > 0;
        return cmp >= 0;
    }
    default: return false;
    }
}

bool looksLikeIsoDatePrefix(QStringView sv) {
    if (sv.size() < 10)
        return false;
    const auto isDig = [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); };
    if (!isDig(sv[0]) || !isDig(sv[1]) || !isDig(sv[2]) || !isDig(sv[3]) ||
        sv[4] != QLatin1Char('-') ||
        !isDig(sv[5]) || !isDig(sv[6]) ||
        sv[7] != QLatin1Char('-') ||
        !isDig(sv[8]) || !isDig(sv[9]))
        return false;
    if (sv.size() == 10)
        return true;
    const QChar sep = sv[10];
    return sep == QLatin1Char(' ') || sep == QLatin1Char('T');
}

bool looksLikeTemporalValue(const QVariant& value, bool columnIsTemporal) {
    if (columnIsTemporal)
        return true;
    const auto t = value.userType();
    if (t == QMetaType::QDate || t == QMetaType::QTime || t == QMetaType::QDateTime)
        return true;
    if (t == QMetaType::QString)
        return looksLikeIsoDatePrefix(value.toString().trimmed());
    return false;
}
} // namespace

bool ResultModel::isDarkPalette() const {
    if (!QApplication::instance())
        return false;
    const auto &pal = QApplication::palette();
    const qint64 key = pal.cacheKey();
    if (key != cachedPaletteKey_) {
        cachedPaletteKey_ = key;
        cachedDark_ = pal.color(QPalette::Window).lightness() < 128;
    }
    return cachedDark_;
}

bool ResultModel::isTemporalColumnType(const QString& columnType) {
    return columnType.contains(QLatin1String("DATE"), Qt::CaseInsensitive) ||
           columnType.contains(QLatin1String("TIME"), Qt::CaseInsensitive);
}

QVariant ResultModel::cellTypeForeground(const QVariant& value, bool columnIsTemporal, ColumnDisplayFormat format) {
    if (isNull(value))
        return {};
    if (format == ColumnDisplayFormat::Uuid && formatUuidValue(value).has_value())
        return {};
    const auto spec = quesail::activeThemeSpec();
    if ((format != ColumnDisplayFormat::Default &&
         (formatUnixTimestamp(value, format).has_value() || formatDateDmyValue(value, format).has_value())) ||
        looksLikeTemporalValue(value, columnIsTemporal)) {
        return QColor(spec.editor.stringLiteral);
    }
    const auto type = value.userType();
    if (type == QMetaType::Bool)
        return QColor(spec.editor.identifierSchema);
    if (type == QMetaType::QByteArray)
        return QColor(spec.editor.number);
    if (number(value))
        return QColor(spec.editor.functionName);
    return {};
}

void ResultModel::rebuildColumnCache() {
    const int cols = result_.columns.size();
    indexedColumnFormats_.resize(cols);
    columnTypeIsTemporal_.resize(cols);
    for (int c = 0; c < cols; ++c) {
        indexedColumnFormats_[c] = columnFormats_.value(result_.columns.at(c), ColumnDisplayFormat::Default);
        columnTypeIsTemporal_[c] = isTemporalColumnType(result_.columnTypes.value(c));
    }
}

QVariant ResultModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rowCount() || index.column() >= columnCount()) return {};
    const auto row = sourceRow(index.row());
    const auto value = result_.rows[row].value(index.column());
    if(role==Qt::UserRole)return value;
    const bool null = !value.isValid() || value.isNull();
    const auto fmt = indexedColumnFormats_.value(index.column(), ColumnDisplayFormat::Default);
    const auto tsText = formatUnixTimestamp(value, fmt);
    const auto uuidText = fmt == ColumnDisplayFormat::Uuid ? formatUuidValue(value) : std::nullopt;
    const auto dmyText = formatDateDmyValue(value, fmt);
    if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
        if (null) return QStringLiteral("NULL");
        if (tsText) {
            if (role == Qt::ToolTipRole)
                return quesail::trText(QStringLiteral("%1\n原始值: %2")).arg(*tsText, value.toString());
            return *tsText;
        }
        if (uuidText) {
            if (role == Qt::ToolTipRole) {
                const QString raw = value.userType() == QMetaType::QByteArray
                    ? QStringLiteral("0x") + QString::fromLatin1(value.toByteArray().toHex())
                    : value.toString();
                return quesail::trText(QStringLiteral("UUID: %1\n原始值: %2")).arg(*uuidText, raw);
            }
            return *uuidText;
        }
        if (dmyText) {
            if (role == Qt::ToolTipRole)
                return quesail::trText(QStringLiteral("%1\n原始值: %2")).arg(*dmyText, value.toString());
            return *dmyText;
        }
        if (value.userType() == QMetaType::QByteArray) return QString("[BLOB: %1 bytes]").arg(value.toByteArray().size());
        auto text = value.toString();
        if (showInvisibleChars_)
            text = visualizeInvisibleChars(text);
        if (role == Qt::ToolTipRole)
            return formatHoverTooltip(text);
        constexpr int kMaxDisplayChars = 150;
        return text.size() > kMaxDisplayChars ? text.left(kMaxDisplayChars) + QStringLiteral("…") : text;
    }
    if (role == Qt::ForegroundRole) {
        if (null)
            return QColor(quesail::activeThemeSpec().colors.textMuted);
        if (!typeColorCoding_)
            return {};
        return cellTypeForeground(value, columnTypeIsTemporal_.value(index.column(), false), fmt);
    }
    if (role == Qt::BackgroundRole) {
        if (!searchHighlightQuery_.isEmpty() && !searchMatches_.isEmpty()) {
            const quint64 cellKey = (quint64(index.row()) << 32) | quint32(index.column());
            if (searchMatchKeys_.contains(cellKey)) {
                const bool dark = isDarkPalette();
                const bool focused = currentSearchMatchIndex_ >= 0 &&
                    currentSearchMatchIndex_ < searchMatches_.size() &&
                    searchMatches_.at(currentSearchMatchIndex_).row == index.row() &&
                    searchMatches_.at(currentSearchMatchIndex_).column == index.column();
                if (focused)
                    return dark ? QColor("#854d0e") : QColor("#fde047");
                return dark ? QColor("#422006") : QColor("#fef9c3");
            }
        }
        if (highlightMatchingValues_ && highlightedMatchValue_.has_value() && !null &&
            sameHighlightValue(value, *highlightedMatchValue_))
            return matchingCellBackground(isDarkPalette());
        return {};
    }
    if (role == Qt::TextAlignmentRole) {
        const auto type = value.userType();
        const bool numeric = !tsText && !uuidText && !dmyText && (type == QMetaType::LongLong || type == QMetaType::Int || type == QMetaType::Double ||
                                         type == QMetaType::UInt || type == QMetaType::ULongLong);
        return int((numeric ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    }
    return {};
}
QVariant ResultModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation == Qt::Horizontal && role == Qt::UserRole)
        return result_.columns.value(section);
    if (orientation == Qt::Horizontal && role == Qt::UserRole + 4)
        return columnComments_.value(section);
    const auto displayColumnTitle = [this](int col) -> QString {
        const QString raw = result_.columns.value(col);
        // Only translate synthetic CJK UI headers when columnTypes is empty; real SQL columns keep verbatim names.
        if (quesail::currentUiLanguage() == quesail::UiLanguage::ZhCn ||
            !result_.columnTypes.value(col).isEmpty() || !containsCjk(raw)) {
            return raw;
        }
        return quesail::trText(raw);
    };
    if (orientation == Qt::Horizontal && role == Qt::ToolTipRole) {
        QString tip = displayColumnTitle(section);
        const QString type = result_.columnTypes.value(section);
        if (!type.isEmpty())
            tip += QLatin1Char('\n') + type;
        const QString comment = columnComments_.value(section);
        if (!comment.isEmpty())
            tip += QLatin1Char('\n') + comment;
        return tip;
    }
    if (role != Qt::DisplayRole)
        return {};
    if (orientation != Qt::Horizontal)
        return QVariant(pageStartRow() + section + 1);
    QString text = displayColumnTitle(section);
    const QString type = result_.columnTypes.value(section);
    if (!type.isEmpty())
        text += QLatin1Char('\n') + type;
    if (showColumnComments_) {
        const QString comment = columnComments_.value(section).simplified();
        if (!comment.isEmpty()) {
            constexpr int kMaxCommentHeaderChars = 40;
            text += QLatin1Char('\n') + (comment.size() > kMaxCommentHeaderChars
                ? comment.left(kMaxCommentHeaderChars) + QStringLiteral("…")
                : comment);
        }
    }
    return text;
}
void ResultModel::setResult(quesail::QueryResult result) {
    beginResetModel();
    result_ = std::move(result);
    columnComments_.clear();
    filters_.clear();
    matchAny_ = false;
    whereFilter_.clear();
    whereRows_.clear();
    sort_.clear();
    displayRows_.clear();
    pageIndex_ = 0;
    highlightedMatchValue_.reset();
    rebuildColumnCache();
    rebuildSearchMatches();
    endResetModel();
}

void ResultModel::setColumnComments(QStringList comments) {
    if (columnComments_ == comments)
        return;
    columnComments_ = std::move(comments);
    if (columnCount() > 0)
        emit headerDataChanged(Qt::Horizontal, 0, columnCount() - 1);
}

void ResultModel::setShowColumnComments(bool show) {
    if (showColumnComments_ == show)
        return;
    showColumnComments_ = show;
    if (columnCount() > 0)
        emit headerDataChanged(Qt::Horizontal, 0, columnCount() - 1);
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
    rebuildColumnCache();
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
    if (column < indexedColumnFormats_.size())
        indexedColumnFormats_[column] = format;
    if (rowCount() > 0)
        emit dataChanged(index(0, column), index(rowCount() - 1, column),
                         {Qt::DisplayRole, Qt::ToolTipRole, Qt::ForegroundRole, Qt::TextAlignmentRole});
}

ResultModel::ColumnDisplayFormat ResultModel::columnFormat(int column) const {
    if (column < 0 || column >= result_.columns.size())
        return ColumnDisplayFormat::Default;
    return indexedColumnFormats_.value(column, ColumnDisplayFormat::Default);
}

void ResultModel::setTypeColorCodingEnabled(bool enabled) {
    if (typeColorCoding_ == enabled)
        return;
    typeColorCoding_ = enabled;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::ForegroundRole});
}

void ResultModel::setShowInvisibleChars(bool show) {
    if (showInvisibleChars_ == show)
        return;
    showInvisibleChars_ = show;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1),
                         {Qt::DisplayRole, Qt::ToolTipRole});
}

std::optional<QString> ResultModel::formatUnixTimestamp(const QVariant& value, ColumnDisplayFormat format) {
    if ((format != ColumnDisplayFormat::UnixSeconds &&
         format != ColumnDisplayFormat::UnixMilliseconds &&
         format != ColumnDisplayFormat::UnixSecondsUtc &&
         format != ColumnDisplayFormat::UnixMillisecondsUtc) ||
        isNull(value))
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
    if (format == ColumnDisplayFormat::UnixSeconds || format == ColumnDisplayFormat::UnixSecondsUtc) {
        if (raw < minSec || raw > maxSec)
            return {};
        const auto dt = QDateTime::fromSecsSinceEpoch(raw);
        return format == ColumnDisplayFormat::UnixSecondsUtc
            ? dt.toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'"))
            : dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
    if (raw < minSec * 1000LL || raw > maxSec * 1000LL)
        return {};
    const auto dt = QDateTime::fromMSecsSinceEpoch(raw);
    return format == ColumnDisplayFormat::UnixMillisecondsUtc
        ? dt.toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz 'UTC'"))
        : dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}

std::optional<QString> ResultModel::formatDateDmyValue(const QVariant& value, ColumnDisplayFormat format) {
    if ((format != ColumnDisplayFormat::DateDmy && format != ColumnDisplayFormat::DateTimeDmy) || isNull(value))
        return std::nullopt;
    const auto type = value.userType();
    if (type == QMetaType::QByteArray)
        return std::nullopt;
    if (type == QMetaType::QDate) {
        const QDate date = value.toDate();
        return date.isValid() ? std::optional<QString>(date.toString(QStringLiteral("dd/MM/yyyy"))) : std::nullopt;
    }
    if (type == QMetaType::QDateTime) {
        const QDateTime dt = value.toDateTime();
        if (!dt.isValid())
            return std::nullopt;
        return format == ColumnDisplayFormat::DateDmy
            ? dt.date().toString(QStringLiteral("dd/MM/yyyy"))
            : dt.toString(QStringLiteral("dd/MM/yyyy HH:mm:ss"));
    }
    const QString text = value.toString().trimmed();
    if (text.size() < 10)
        return std::nullopt;
    const QDate date = QDate::fromString(text.left(10), Qt::ISODate);
    if (!date.isValid())
        return std::nullopt;
    if (format == ColumnDisplayFormat::DateDmy || text.size() == 10)
        return date.toString(QStringLiteral("dd/MM/yyyy"));
    const QChar sep = text.at(10);
    if (sep != QLatin1Char(' ') && sep != QLatin1Char('T'))
        return std::nullopt;
    if (text.size() >= 19) {
        const QTime time = QTime::fromString(text.mid(11, 8), QStringLiteral("HH:mm:ss"));
        if (time.isValid())
            return date.toString(QStringLiteral("dd/MM/yyyy")) + QLatin1Char(' ') +
                   time.toString(QStringLiteral("HH:mm:ss"));
    }
    return date.toString(QStringLiteral("dd/MM/yyyy"));
}

std::optional<QString> ResultModel::formatUuidValue(const QVariant& value) {
    if (isNull(value))
        return std::nullopt;

    const auto format32Hex = [](const QString& hexLower) -> QString {
        return hexLower.mid(0, 8) + QLatin1Char('-') +
               hexLower.mid(8, 4) + QLatin1Char('-') +
               hexLower.mid(12, 4) + QLatin1Char('-') +
               hexLower.mid(16, 4) + QLatin1Char('-') +
               hexLower.mid(20, 12);
    };
    const auto isHexChar = [](QChar ch) {
        const ushort u = ch.unicode();
        return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
    };

    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        if (bytes.size() != 16)
            return std::nullopt;
        return format32Hex(QString::fromLatin1(bytes.toHex()));
    }

    if (value.userType() == QMetaType::QUuid)
        return value.toUuid().toString(QUuid::WithoutBraces).toLower();

    if (value.userType() != QMetaType::QString)
        return std::nullopt;

    QString text = value.toString().trimmed();
    if (text.isEmpty())
        return std::nullopt;

    bool hadPrefix = false;
    if (text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ||
        text.startsWith(QLatin1String("\\x"), Qt::CaseInsensitive)) {
        text = text.mid(2);
        hadPrefix = true;
    }

    if (text.size() == 32) {
        for (int i = 0; i < 32; ++i) {
            if (!isHexChar(text.at(i)))
                return std::nullopt;
        }
        return format32Hex(text.toLower());
    }

    if (!hadPrefix && text.size() == 36) {
        if (text.at(8) != QLatin1Char('-') || text.at(13) != QLatin1Char('-') ||
            text.at(18) != QLatin1Char('-') || text.at(23) != QLatin1Char('-'))
            return std::nullopt;
        for (int i = 0; i < 36; ++i) {
            if (i == 8 || i == 13 || i == 18 || i == 23)
                continue;
            if (!isHexChar(text.at(i)))
                return std::nullopt;
        }
        return text.toLower();
    }

    return std::nullopt;
}

QString ResultModel::visualizeInvisibleChars(const QString& text) {
    const auto markerFor = [](ushort u) -> QLatin1String {
        switch (u) {
        case 0x200B: return QLatin1String("[ZWSP]");
        case 0x200C: return QLatin1String("[ZWNJ]");
        case 0x200D: return QLatin1String("[ZWJ]");
        case 0xFEFF: return QLatin1String("[BOM]");
        case 0x2060: return QLatin1String("[WJ]");
        case 0x00AD: return QLatin1String("[SHY]");
        case 0x00A0: return QLatin1String("[NBSP]");
        case 0x200E: return QLatin1String("[LRM]");
        case 0x200F: return QLatin1String("[RLM]");
        default: return QLatin1String();
        }
    };

    int firstSpecial = -1;
    for (int i = 0; i < text.size(); ++i) {
        if (!markerFor(text.at(i).unicode()).isEmpty()) {
            firstSpecial = i;
            break;
        }
    }
    if (firstSpecial < 0)
        return text;

    QString out = text.left(firstSpecial);
    out.reserve(text.size() + 16);
    for (int i = firstSpecial; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        const QLatin1String marker = markerFor(ch.unicode());
        if (!marker.isEmpty())
            out.append(marker);
        else
            out.append(ch);
    }
    return out;
}

QString ResultModel::formatHoverTooltip(const QString& fullText, int maxChars, int maxLines) {
    if (fullText.isEmpty())
        return fullText;

    QString normalized = fullText;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const int charLimit = qMax(1, maxChars);
    const int lineLimit = qMax(1, maxLines);
    const int totalChars = normalized.size();

    int lines = 1;
    int cutPos = totalChars;
    bool truncated = false;
    for (int i = 0; i < totalChars; ++i) {
        if (i >= charLimit) {
            cutPos = charLimit;
            truncated = true;
            break;
        }
        if (normalized.at(i) == QLatin1Char('\n')) {
            if (lines >= lineLimit) {
                cutPos = i;
                truncated = true;
                break;
            }
            ++lines;
        }
    }

    if (!truncated)
        return normalized;

    if (cutPos > 0 && normalized.at(cutPos - 1).isHighSurrogate())
        --cutPos;

    return normalized.left(cutPos) +
           quesail::trText(QStringLiteral("\n（仅预览前 %1 个字符 / 共 %2 个字符）")).arg(cutPos).arg(totalChars);
}

bool ResultModel::sameHighlightValue(const QVariant& a, const QVariant& b) {
    if (isNull(a) || isNull(b))
        return false;
    if (a.userType() == QMetaType::QByteArray && b.userType() == QMetaType::QByteArray)
        return a.toByteArray() == b.toByteArray();
    if (number(a) && number(b))
        return compareValues(a, b, Qt::AscendingOrder) == 0;
    if (a.userType() == b.userType())
        return a == b;
    return a.toString() == b.toString();
}

QColor ResultModel::matchingCellBackground(bool dark) {
    return dark ? QColor(180, 140, 20, 90) : QColor(254, 240, 138, 125);
}

void ResultModel::setHighlightMatchingValues(bool enabled) {
    if (highlightMatchingValues_ == enabled)
        return;
    highlightMatchingValues_ = enabled;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::BackgroundRole});
}

void ResultModel::setHighlightedMatchValue(std::optional<QVariant> value) {
    if (value && isNull(*value))
        value.reset();
    const bool unchanged = (!value.has_value() && !highlightedMatchValue_.has_value()) ||
        (value.has_value() && highlightedMatchValue_.has_value() &&
         sameHighlightValue(*value, *highlightedMatchValue_));
    if (unchanged)
        return;
    highlightedMatchValue_ = std::move(value);
    if (highlightMatchingValues_ && rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::BackgroundRole});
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

quesail::QueryResult ResultModel::currentPageResult() const {
    if (pageSize_ <= 0 && !hasView())
        return result_;
    auto result = result_;
    result.rows.clear();
    const int n = rowCount();
    result.rows.reserve(n);
    for (int row = 0; row < n; ++row)
        result.rows << result_.rows[sourceRow(row)];
    return result;
}

void ResultModel::clampPageIndex() {
    const int count = pageCount();
    if (pageIndex_ >= count)
        pageIndex_ = qMax(0, count - 1);
    if (pageIndex_ < 0)
        pageIndex_ = 0;
}

void ResultModel::setPageSize(int size) {
    const int normalized = size > 0 ? size : 0;
    if (pageSize_ == normalized)
        return;
    beginResetModel();
    pageSize_ = normalized;
    pageIndex_ = 0;
    rebuildSearchMatches();
    endResetModel();
}

void ResultModel::setPageIndex(int page) {
    const int clamped = qBound(0, page, qMax(0, pageCount() - 1));
    if (pageIndex_ == clamped)
        return;
    beginResetModel();
    pageIndex_ = clamped;
    rebuildSearchMatches();
    endResetModel();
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
    pageIndex_ = 0;
    rebuildView();
    endResetModel();
}

void ResultModel::setSortColumns(QVector<SortColumn> order) {
    const int cols = columnCount();
    QVector<SortColumn> cleaned;
    cleaned.reserve(order.size());
    for (const auto& entry : order) {
        if (entry.column < 0 || entry.column >= cols)
            continue;
        const bool dup = std::any_of(cleaned.cbegin(), cleaned.cend(), [&](const auto& existing) {
            return existing.column == entry.column;
        });
        if (!dup)
            cleaned << entry;
    }
    beginResetModel();
    sort_ = std::move(cleaned);
    pageIndex_ = 0;
    rebuildView();
    endResetModel();
}

void ResultModel::setFilter(std::optional<Filter> filter) {
    if (filter && (filter->column < 0 || filter->column >= columnCount())) return;
    QVector<Filter> next;
    if (filter)
        next << *filter;
    setFilters(std::move(next), false);
}

void ResultModel::setFilters(QVector<Filter> filters, bool matchAny) {
    const int cols = columnCount();
    for (const auto& f : filters) {
        if (f.column < 0 || f.column >= cols)
            return;
    }
    beginResetModel();
    filters_ = std::move(filters);
    matchAny_ = matchAny;
    whereFilter_.clear();
    whereRows_.clear();
    pageIndex_ = 0;
    rebuildView();
    endResetModel();
}

void ResultModel::setWhereFilter(QString expression, QVector<int> rows) {
    if (std::any_of(rows.cbegin(), rows.cend(), [&](int row) { return row < 0 || row >= result_.rows.size(); }))
        return;
    beginResetModel();
    filters_.clear();
    matchAny_ = false;
    whereFilter_ = std::move(expression);
    whereRows_ = std::move(rows);
    pageIndex_ = 0;
    rebuildView();
    endResetModel();
}

void ResultModel::rebuildView() {
    displayRows_.clear();
    if (!hasView()) {
        clampPageIndex();
        rebuildSearchMatches();
        return;
    }
    if (!whereFilter_.isEmpty()) {
        displayRows_ = whereRows_;
    } else if (filters_.isEmpty()) {
        displayRows_.reserve(result_.rows.size());
        for (int row = 0; row < result_.rows.size(); ++row)
            displayRows_ << row;
    } else {
        displayRows_.reserve(result_.rows.size());
        for (int row = 0; row < result_.rows.size(); ++row) {
            const auto& cells = result_.rows[row];
            bool ok = matchAny_ ? false : true;
            for (const auto& f : filters_) {
                const bool m = matches(cells.value(f.column), f);
                if (matchAny_) {
                    if (m) {
                        ok = true;
                        break;
                    }
                } else {
                    if (!m) {
                        ok = false;
                        break;
                    }
                }
            }
            if (ok)
                displayRows_ << row;
        }
    }
    if (sort_.isEmpty()) {
        clampPageIndex();
        rebuildSearchMatches();
        return;
    }
    std::stable_sort(displayRows_.begin(), displayRows_.end(), [&](int a, int b) {
        for (const auto& sort : sort_) {
            const auto order = compareValues(result_.rows[a].value(sort.column),
                                             result_.rows[b].value(sort.column), sort.order);
            if (order != 0) return order < 0;
        }
        return false;
    });
    clampPageIndex();
    rebuildSearchMatches();
}

void ResultModel::rebuildSearchMatches() {
    searchMatches_.clear();
    searchMatchKeys_.clear();
    currentSearchMatchIndex_ = -1;
    if (searchHighlightQuery_.isEmpty())
        return;
    const int rows = rowCount();
    const int cols = columnCount();
    const Qt::CaseSensitivity cs = searchCaseSensitive_ ? Qt::CaseSensitive : Qt::CaseInsensitive;
    constexpr int kMaxSearchMatches = 10000;
    for (int r = 0; r < rows && searchMatches_.size() < kMaxSearchMatches; ++r) {
        for (int c = 0; c < cols && searchMatches_.size() < kMaxSearchMatches; ++c) {
            const QString cellText = data(index(r, c), Qt::DisplayRole).toString();
            if (cellText.contains(searchHighlightQuery_, cs)) {
                searchMatches_.append({r, c});
                searchMatchKeys_.insert((quint64(r) << 32) | quint32(c));
            }
        }
    }
    if (!searchMatches_.isEmpty())
        currentSearchMatchIndex_ = 0;
}

void ResultModel::setSearchHighlight(const QString& query, bool caseSensitive) {
    if (searchHighlightQuery_ == query && searchCaseSensitive_ == caseSensitive)
        return;
    searchHighlightQuery_ = query;
    searchCaseSensitive_ = caseSensitive;
    rebuildSearchMatches();
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::BackgroundRole});
}

std::optional<ResultModel::SearchMatch> ResultModel::navigateSearchMatch(int delta) {
    if (searchMatches_.isEmpty())
        return std::nullopt;
    const int previous = currentSearchMatchIndex_;
    const int n = searchMatches_.size();
    int next = previous < 0 ? 0 : (previous + delta) % n;
    if (next < 0)
        next += n;
    currentSearchMatchIndex_ = next;
    if (previous >= 0 && previous < n) {
        const auto& m = searchMatches_.at(previous);
        const QModelIndex idx = index(m.row, m.column);
        if (idx.isValid())
            emit dataChanged(idx, idx, {Qt::BackgroundRole});
    }
    const auto& cur = searchMatches_.at(currentSearchMatchIndex_);
    const QModelIndex curIdx = index(cur.row, cur.column);
    if (curIdx.isValid())
        emit dataChanged(curIdx, curIdx, {Qt::BackgroundRole});
    return cur;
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
    if (pageSize_ > 0) {
        const int oldVisible = rowCount();
        const int newTotal = result_.rows.size() + batch.rows.size();
        const int newVisible = qMax(0, qMin(pageSize_, newTotal - pageStartRow()));
        if (newVisible > oldVisible)
            beginInsertRows({}, oldVisible, newVisible - 1);
        result_.rows += batch.rows;
        result_.cachedBytes += batch.cachedBytes;
        if (newVisible > oldVisible)
            endInsertRows();
    } else {
        const auto first = rowCount();
        beginInsertRows({}, first, first + int(batch.rows.size()) - 1);
        result_.rows += batch.rows;
        result_.cachedBytes += batch.cachedBytes;
        endInsertRows();
    }
    if (!searchHighlightQuery_.isEmpty()) {
        rebuildSearchMatches();
        if (rowCount() > 0 && columnCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::BackgroundRole});
    }
}

void ResultModel::finishPreview(const quesail::QueryResult &result) {
    const auto oldCount = result_.rows.size();
    if (result_.columns != result.columns || oldCount > result.rows.size()) {
        setResult(result);
        return;
    }
    if (hasView() || pageSize_ > 0) {
        beginResetModel();
        result_ = result;
        whereFilter_.clear();
        whereRows_.clear();
        rebuildColumnCache();
        rebuildView();
        endResetModel();
        return;
    }
    if (oldCount < result.rows.size())
        beginInsertRows({}, oldCount, int(result.rows.size()) - 1);
    result_ = result;
    rebuildColumnCache();
    if (oldCount < result.rows.size())
        endInsertRows();
    if (!searchHighlightQuery_.isEmpty()) {
        rebuildSearchMatches();
        if (rowCount() > 0 && columnCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::BackgroundRole});
    }
}
