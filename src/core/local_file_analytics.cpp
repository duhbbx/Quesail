#include "quesail/local_file_analytics.hpp"
#include "quesail/i18n.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/sql.hpp"
#include "quesail/xlsx_codec.hpp"

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr qint64 kMaxFallbackFileBytes = 128LL * 1024 * 1024;
constexpr qint64 kMaxFallbackMemoryBytes = 64LL * 1024 * 1024;
constexpr int kMaxSqliteLoadRows = 50000;
constexpr int kMaxAnalyticsColumns = 512;
constexpr int kDefaultCellLimit = 64 * 1024;

struct ParsedTable {
    QStringList columns;
    QStringList columnTypes;
    QVector<QVector<QVariant>> rows;
    qint64 cachedBytes = 0;
    bool truncated = false;
    bool cellTruncated = false;
    bool cancelled = false;
    QString error;
};

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

LocalFileFormat effectiveFormat(const LocalFileSource &source) {
    return source.format == LocalFileFormat::Auto ? detectLocalFileFormat(source.path) : source.format;
}

bool isValidSqlAlias(const QString &alias) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    return !alias.isEmpty() && alias.size() <= 128 && pattern.match(alias).hasMatch();
}

QString truncateCellText(const QString &text, int maxCellBytes, bool &cellTruncated) {
    const int maxChars = qMax(1, maxCellBytes / 2);
    if (text.size() <= maxChars)
        return text;
    cellTruncated = true;
    QString cut = text.left(maxChars);
    if (!cut.isEmpty() && cut.at(cut.size() - 1).isHighSurrogate())
        cut.chop(1);
    cut += QStringLiteral("… [已截断]");
    return cut;
}

qint64 estimateRowBytes(const QVector<QVariant> &row) {
    qint64 bytes = 64 + row.size() * 48;
    for (const auto &v : row) {
        if (v.userType() == QMetaType::QByteArray)
            bytes += v.toByteArray().size();
        else
            bytes += v.toString().size() * 2;
    }
    return bytes;
}

QStringList normalizeHeaders(const QStringList &rawHeaders) {
    QStringList out;
    out.reserve(rawHeaders.size());
    QSet<QString> usedLower;
    for (int i = 0; i < rawHeaders.size(); ++i) {
        QString base = rawHeaders.at(i).trimmed();
        base.remove(QChar(0));
        if (base.isEmpty())
            base = QStringLiteral("col_%1").arg(i + 1);
        if (base.size() > 128)
            base.truncate(128);
        QString candidate = base;
        int suffix = 2;
        while (usedLower.contains(candidate.toLower())) {
            candidate = QStringLiteral("%1_%2").arg(base).arg(suffix++);
        }
        usedLower.insert(candidate.toLower());
        out.append(candidate);
    }
    return out;
}

bool looksLikeLeadingZeroNumber(const QString &trimmed) {
    if (trimmed.size() <= 1)
        return false;
    if (trimmed.at(0) == QLatin1Char('0') && trimmed.at(1).isDigit())
        return true;
    if ((trimmed.at(0) == QLatin1Char('-') || trimmed.at(0) == QLatin1Char('+')) &&
        trimmed.size() > 2 && trimmed.at(1) == QLatin1Char('0') && trimmed.at(2).isDigit())
        return true;
    return false;
}

enum class InferredKind { Unknown, Integer, Double, Boolean, Text };

InferredKind mergeKind(InferredKind current, InferredKind next) {
    if (next == InferredKind::Unknown)
        return current;
    if (current == InferredKind::Unknown)
        return next;
    if (current == next)
        return current;
    if ((current == InferredKind::Integer && next == InferredKind::Double) ||
        (current == InferredKind::Double && next == InferredKind::Integer))
        return InferredKind::Double;
    return InferredKind::Text;
}

QString typeNameForKind(InferredKind kind) {
    switch (kind) {
    case InferredKind::Integer: return QStringLiteral("BIGINT");
    case InferredKind::Double: return QStringLiteral("DOUBLE");
    case InferredKind::Boolean: return QStringLiteral("BOOLEAN");
    case InferredKind::Text:
    case InferredKind::Unknown:
        return QStringLiteral("VARCHAR");
    }
    return QStringLiteral("VARCHAR");
}

QString sqliteAffinityForType(const QString &typeName) {
    const QString upper = typeName.trimmed().toUpper();
    if (upper.contains(QLatin1String("INT")) || upper == QLatin1String("BOOLEAN"))
        return QStringLiteral("INTEGER");
    if (upper == QLatin1String("DOUBLE") || upper == QLatin1String("FLOAT") ||
        upper == QLatin1String("REAL") || upper.startsWith(QLatin1String("DECIMAL")) ||
        upper.startsWith(QLatin1String("NUMERIC")))
        return QStringLiteral("REAL");
    return QStringLiteral("TEXT");
}

InferredKind classifyVariant(const QVariant &value, bool parseStrings) {
    if (!value.isValid() || value.isNull())
        return InferredKind::Unknown;
    const int type = value.userType();
    if (type == QMetaType::Bool)
        return InferredKind::Boolean;
    if (type == QMetaType::Int || type == QMetaType::UInt ||
        type == QMetaType::LongLong || type == QMetaType::ULongLong)
        return InferredKind::Integer;
    if (type == QMetaType::Double || type == QMetaType::Float)
        return InferredKind::Double;
    if (type == QMetaType::QDate || type == QMetaType::QDateTime || type == QMetaType::QTime)
        return InferredKind::Text;

    const QString text = value.toString();
    if (!parseStrings)
        return InferredKind::Text;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return InferredKind::Unknown;

    if (!looksLikeLeadingZeroNumber(trimmed)) {
        bool intOk = false;
        trimmed.toLongLong(&intOk);
        if (intOk)
            return InferredKind::Integer;

        bool dblOk = false;
        const double d = trimmed.toDouble(&dblOk);
        if (dblOk && std::isfinite(d))
            return InferredKind::Double;
    }
    return InferredKind::Text;
}

void inferAndNormalizeTable(ParsedTable &table, bool convertTextNumbers) {
    const int cols = table.columns.size();
    QVector<InferredKind> kinds(cols, InferredKind::Unknown);
    for (const auto &row : table.rows) {
        for (int c = 0; c < cols && c < row.size(); ++c) {
            if (kinds[c] != InferredKind::Text)
                kinds[c] = mergeKind(kinds[c], classifyVariant(row.at(c), convertTextNumbers));
        }
    }

    table.columnTypes.clear();
    table.columnTypes.reserve(cols);
    for (int c = 0; c < cols; ++c)
        table.columnTypes.append(typeNameForKind(kinds[c]));

    for (auto &row : table.rows) {
        if (row.size() < cols)
            row.resize(cols);
        for (int c = 0; c < cols; ++c) {
            const QVariant &cell = row.at(c);
            if (!cell.isValid() || cell.isNull())
                continue;
            const auto kind = kinds[c];
            if (kind == InferredKind::Integer) {
                if (cell.userType() == QMetaType::QString) {
                    const QString trimmed = cell.toString().trimmed();
                    if (trimmed.isEmpty()) {
                        row[c] = QVariant{};
                    } else {
                        bool ok = false;
                        const qlonglong v = trimmed.toLongLong(&ok);
                        if (ok)
                            row[c] = v;
                    }
                }
            } else if (kind == InferredKind::Double) {
                if (cell.userType() == QMetaType::QString) {
                    const QString trimmed = cell.toString().trimmed();
                    if (trimmed.isEmpty()) {
                        row[c] = QVariant{};
                    } else {
                        bool ok = false;
                        const double d = trimmed.toDouble(&ok);
                        if (ok && std::isfinite(d))
                            row[c] = d;
                    }
                } else if (cell.userType() == QMetaType::LongLong || cell.userType() == QMetaType::Int) {
                    row[c] = static_cast<double>(cell.toLongLong());
                }
            } else if (kind == InferredKind::Text && cell.userType() == QMetaType::QDate) {
                row[c] = cell.toDate().toString(Qt::ISODate);
            } else if (kind == InferredKind::Text && cell.userType() == QMetaType::QDateTime) {
                row[c] = cell.toDateTime().toString(Qt::ISODate);
            }
        }
    }
}

QVariant jsonValueToVariant(const QJsonValue &val, int maxCellBytes, bool &cellTruncated) {
    switch (val.type()) {
    case QJsonValue::Null:
    case QJsonValue::Undefined:
        return {};
    case QJsonValue::Bool:
        return val.toBool();
    case QJsonValue::Double: {
        const double d = val.toDouble();
        if (std::isfinite(d) && std::trunc(d) == d && d >= -9007199254740991.0 && d <= 9007199254740991.0)
            return static_cast<qlonglong>(d);
        return d;
    }
    case QJsonValue::String:
        return truncateCellText(val.toString(), maxCellBytes, cellTruncated);
    case QJsonValue::Array: {
        const QString text = QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
        return truncateCellText(text, maxCellBytes, cellTruncated);
    }
    case QJsonValue::Object: {
        const QString text = QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
        return truncateCellText(text, maxCellBytes, cellTruncated);
    }
    }
    return {};
}

int utf8CarryoverBytes(const QByteArray &chunk) {
    if (chunk.isEmpty())
        return 0;
    const int len = chunk.size();
    int cont = 0;
    while (cont < 3 && cont < len && (static_cast<unsigned char>(chunk.at(len - 1 - cont)) & 0xC0) == 0x80)
        ++cont;
    if (cont >= len)
        return cont;
    const unsigned char lead = static_cast<unsigned char>(chunk.at(len - 1 - cont));
    if (lead < 0x80)
        return 0;
    int expected = 0;
    if ((lead & 0xE0) == 0xC0)
        expected = 2;
    else if ((lead & 0xF0) == 0xE0)
        expected = 3;
    else if ((lead & 0xF8) == 0xF0)
        expected = 4;
    else
        return 0;
    const int available = cont + 1;
    return available < expected ? available : 0;
}

ParsedTable parseDelimitedFile(const QString &path, QChar delimiter, int maxRows,
                               int maxCellBytes, qint64 maxMemoryBytes,
                               const Cancellation &cancel) {
    ParsedTable out;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        out.error = quesail::trText(QStringLiteral("无法打开文件 %1：%2")).arg(path, file.errorString());
        return out;
    }

    struct RawCell {
        QString text;
        bool quoted = false;
    };

    QVector<RawCell> currentRow;
    QString currentField;
    bool inQuotes = false;
    bool fieldQuoted = false;
    bool fieldStarted = false;
    bool pendingQuote = false;
    bool pendingCr = false;
    bool firstByte = true;
    bool headerParsed = false;

    auto finishField = [&] {
        currentRow.append({currentField, fieldQuoted});
        currentField.clear();
        fieldQuoted = false;
        fieldStarted = false;
        pendingQuote = false;
    };

    auto commitRow = [&]() -> bool {
        if (currentRow.size() == 1 && !currentRow.at(0).quoted && currentRow.at(0).text.isEmpty()) {
            currentRow.clear();
            return true;
        }
        if (!headerParsed) {
            if (currentRow.size() > kMaxAnalyticsColumns) {
                out.error = quesail::trText(QStringLiteral("文件列数超过分析上限（%1 列）")).arg(kMaxAnalyticsColumns);
                return false;
            }
            QStringList rawHeaders;
            rawHeaders.reserve(currentRow.size());
            for (const auto &cell : currentRow)
                rawHeaders.append(cell.text);
            out.columns = normalizeHeaders(rawHeaders);
            headerParsed = true;
            currentRow.clear();
            return true;
        }
        if (out.rows.size() >= maxRows) {
            out.truncated = true;
            currentRow.clear();
            return false;
        }
        const int colCount = out.columns.size();
        QVector<QVariant> row;
        row.reserve(colCount);
        for (int c = 0; c < colCount; ++c) {
            if (c >= currentRow.size()) {
                row.append(QVariant{});
                continue;
            }
            const auto &cell = currentRow.at(c);
            if (!cell.quoted && cell.text.isEmpty()) {
                row.append(QVariant{});
            } else {
                row.append(truncateCellText(cell.text, maxCellBytes, out.cellTruncated));
            }
        }
        const qint64 rowBytes = estimateRowBytes(row);
        if (out.cachedBytes + rowBytes > maxMemoryBytes) {
            out.truncated = true;
            currentRow.clear();
            return false;
        }
        out.cachedBytes += rowBytes;
        out.rows.push_back(std::move(row));
        currentRow.clear();
        return true;
    };

    QByteArray carryover;
    constexpr qint64 kChunkBytes = 64 * 1024;
    bool stop = false;
    while (!stop && (!file.atEnd() || !carryover.isEmpty())) {
        if (isCancelled(cancel)) {
            out.cancelled = true;
            return out;
        }
        QByteArray chunk = carryover + file.read(kChunkBytes);
        carryover.clear();
        if (firstByte) {
            firstByte = false;
            if (chunk.startsWith("\xEF\xBB\xBF"))
                chunk.remove(0, 3);
        }
        if (!file.atEnd()) {
            const int carry = utf8CarryoverBytes(chunk);
            if (carry > 0) {
                carryover = chunk.right(carry);
                chunk.chop(carry);
            }
        }
        const QString text = QString::fromUtf8(chunk);
        for (int i = 0; i < text.size() && !stop; ++i) {
            const QChar ch = text.at(i);
            if (pendingCr) {
                pendingCr = false;
                if (ch == QLatin1Char('\n'))
                    continue;
            }
            if (inQuotes) {
                if (pendingQuote) {
                    if (ch == QLatin1Char('"')) {
                        currentField.append(QLatin1Char('"'));
                        pendingQuote = false;
                        continue;
                    }
                    inQuotes = false;
                    pendingQuote = false;
                    // Fall through to handle delimiter/newline after closing quote.
                } else if (ch == QLatin1Char('"')) {
                    pendingQuote = true;
                    continue;
                } else {
                    currentField.append(ch);
                    continue;
                }
            }
            if (!fieldStarted && ch == QLatin1Char('"')) {
                inQuotes = true;
                fieldQuoted = true;
                fieldStarted = true;
                continue;
            }
            if (ch == delimiter) {
                finishField();
                continue;
            }
            if (ch == QLatin1Char('\r')) {
                pendingCr = true;
                finishField();
                if (!commitRow())
                    stop = true;
                continue;
            }
            if (ch == QLatin1Char('\n')) {
                finishField();
                if (!commitRow())
                    stop = true;
                continue;
            }
            fieldStarted = true;
            currentField.append(ch);
        }
    }

    if (!stop && (fieldStarted || !currentRow.isEmpty())) {
        finishField();
        commitRow();
    }

    if (out.cancelled || !out.error.isEmpty())
        return out;

    if (!headerParsed) {
        out.error = QStringLiteral("文件为空或缺少列标题");
        return out;
    }

    inferAndNormalizeTable(out, true);
    return out;
}

ParsedTable parseNdjsonBytesOrFile(QIODevice &device, int maxRows, int maxCellBytes,
                                   qint64 maxMemoryBytes, const Cancellation &cancel) {
    ParsedTable out;
    QVector<QHash<QString, QVariant>> objectRows;
    QStringList columnOrder;
    QHash<QString, int> columnLookup;
    bool scalarFallback = false;
    QVector<QVariant> scalarRows;

    auto registerColumn = [&](const QString &key) {
        if (!columnLookup.contains(key)) {
            if (columnOrder.size() >= kMaxAnalyticsColumns)
                return false;
            columnLookup.insert(key, columnOrder.size());
            columnOrder.append(key);
        }
        return true;
    };

    int lineNumber = 0;
    qint64 approxBytes = 0;
    bool firstLine = true;
    while (!device.atEnd()) {
        if (isCancelled(cancel)) {
            out.cancelled = true;
            return out;
        }
        QByteArray line = device.readLine();
        ++lineNumber;
        if (firstLine) {
            firstLine = false;
            if (line.startsWith("\xEF\xBB\xBF"))
                line.remove(0, 3);
        }
        const QByteArray trimmed = line.trimmed();
        if (trimmed.isEmpty())
            continue;

        if (objectRows.size() >= maxRows || scalarRows.size() >= maxRows) {
            out.truncated = true;
            break;
        }

        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error != QJsonParseError::NoError) {
            out.error = quesail::trText(QStringLiteral("NDJSON 第 %1 行解析失败：%2")).arg(lineNumber).arg(err.errorString());
            return out;
        }

        if (doc.isObject()) {
            const QJsonObject obj = doc.object();
            QHash<QString, QVariant> rowMap;
            for (auto it = obj.begin(); it != obj.end(); ++it) {
                if (!registerColumn(it.key())) {
                    out.error = quesail::trText(QStringLiteral("JSON 字段数超过分析上限（%1 列）")).arg(kMaxAnalyticsColumns);
                    return out;
                }
                const QVariant val = jsonValueToVariant(it.value(), maxCellBytes, out.cellTruncated);
                approxBytes += 48 + val.toString().size() * 2;
                rowMap.insert(it.key(), val);
            }
            if (approxBytes > maxMemoryBytes && !objectRows.isEmpty()) {
                out.truncated = true;
                break;
            }
            objectRows.push_back(std::move(rowMap));
        } else {
            scalarFallback = true;
            const QVariant val = doc.isArray()
                ? QVariant(truncateCellText(QString::fromUtf8(doc.toJson(QJsonDocument::Compact)), maxCellBytes, out.cellTruncated))
                : QVariant{};
            scalarRows.push_back(val);
        }
    }

    if (scalarFallback && objectRows.isEmpty()) {
        out.columns = QStringList{QStringLiteral("value")};
        out.rows.reserve(scalarRows.size());
        for (const auto &v : scalarRows) {
            QVector<QVariant> r{v};
            out.cachedBytes += estimateRowBytes(r);
            out.rows.push_back(std::move(r));
        }
        inferAndNormalizeTable(out, false);
        return out;
    }

    if (columnOrder.isEmpty()) {
        out.error = QStringLiteral("NDJSON 文件未包含有效记录");
        return out;
    }

    out.columns = normalizeHeaders(columnOrder);
    out.rows.reserve(objectRows.size());
    for (const auto &map : objectRows) {
        QVector<QVariant> row;
        row.reserve(columnOrder.size());
        for (const auto &key : columnOrder)
            row.append(map.value(key));
        out.cachedBytes += estimateRowBytes(row);
        out.rows.push_back(std::move(row));
    }
    inferAndNormalizeTable(out, false);
    return out;
}

ParsedTable parseJsonFile(const QString &path, int maxRows, int maxCellBytes,
                          qint64 maxMemoryBytes, const Cancellation &cancel) {
    ParsedTable out;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        out.error = quesail::trText(QStringLiteral("无法打开文件 %1：%2")).arg(path, file.errorString());
        return out;
    }
    if (file.size() > kMaxFallbackFileBytes) {
        out.error = quesail::trText(QStringLiteral("JSON 文件大小超过上限（128 MiB）：%1")).arg(QFileInfo(path).fileName());
        return out;
    }

    QByteArray raw = file.readAll();
    if (isCancelled(cancel)) {
        out.cancelled = true;
        return out;
    }
    if (raw.startsWith("\xEF\xBB\xBF"))
        raw.remove(0, 3);

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError) {
        // Fallback to NDJSON when a .json file actually stores newline-delimited objects.
        file.seek(0);
        auto nd = parseNdjsonBytesOrFile(file, maxRows, maxCellBytes, maxMemoryBytes, cancel);
        if (nd.error.isEmpty() || nd.cancelled)
            return nd;
        out.error = quesail::trText(QStringLiteral("JSON 解析失败：%1")).arg(err.errorString());
        return out;
    }

    QJsonArray records;
    if (doc.isArray()) {
        records = doc.array();
    } else if (doc.isObject()) {
        records.append(doc.object());
    } else {
        out.error = QStringLiteral("JSON 根节点必须是数组或对象");
        return out;
    }

    if (records.isEmpty()) {
        out.error = QStringLiteral("JSON 数据为空");
        return out;
    }

    QStringList columnOrder;
    QHash<QString, int> columnLookup;
    QVector<QHash<QString, QVariant>> objectRows;
    bool nonObjectSeen = false;
    QVector<QVariant> scalarRows;

    const int take = qMin(int(records.size()), maxRows);
    if (records.size() > maxRows)
        out.truncated = true;

    for (int i = 0; i < take; ++i) {
        if (isCancelled(cancel)) {
            out.cancelled = true;
            return out;
        }
        const QJsonValue item = records.at(i);
        if (item.isObject()) {
            const QJsonObject obj = item.toObject();
            QHash<QString, QVariant> rowMap;
            for (auto it = obj.begin(); it != obj.end(); ++it) {
                if (!columnLookup.contains(it.key())) {
                    if (columnOrder.size() >= kMaxAnalyticsColumns) {
                        out.error = quesail::trText(QStringLiteral("JSON 字段数超过分析上限（%1 列）")).arg(kMaxAnalyticsColumns);
                        return out;
                    }
                    columnLookup.insert(it.key(), columnOrder.size());
                    columnOrder.append(it.key());
                }
                rowMap.insert(it.key(), jsonValueToVariant(it.value(), maxCellBytes, out.cellTruncated));
            }
            objectRows.push_back(std::move(rowMap));
        } else {
            nonObjectSeen = true;
            scalarRows.push_back(jsonValueToVariant(item, maxCellBytes, out.cellTruncated));
        }
    }

    if (nonObjectSeen && objectRows.isEmpty()) {
        out.columns = QStringList{QStringLiteral("value")};
        for (const auto &v : scalarRows) {
            QVector<QVariant> row{v};
            const qint64 bytes = estimateRowBytes(row);
            if (out.cachedBytes + bytes > maxMemoryBytes) {
                out.truncated = true;
                break;
            }
            out.cachedBytes += bytes;
            out.rows.push_back(std::move(row));
        }
        inferAndNormalizeTable(out, false);
        return out;
    }

    if (columnOrder.isEmpty()) {
        out.error = QStringLiteral("JSON 记录未包含有效字段");
        return out;
    }

    out.columns = normalizeHeaders(columnOrder);
    out.rows.reserve(objectRows.size());
    for (const auto &map : objectRows) {
        QVector<QVariant> row;
        row.reserve(columnOrder.size());
        for (const auto &key : columnOrder)
            row.append(map.value(key));
        const qint64 bytes = estimateRowBytes(row);
        if (out.cachedBytes + bytes > maxMemoryBytes) {
            out.truncated = true;
            break;
        }
        out.cachedBytes += bytes;
        out.rows.push_back(std::move(row));
    }
    inferAndNormalizeTable(out, false);
    return out;
}

ParsedTable parseNdjsonFile(const QString &path, int maxRows, int maxCellBytes,
                            qint64 maxMemoryBytes, const Cancellation &cancel) {
    ParsedTable out;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        out.error = quesail::trText(QStringLiteral("无法打开文件 %1：%2")).arg(path, file.errorString());
        return out;
    }
    return parseNdjsonBytesOrFile(file, maxRows, maxCellBytes, maxMemoryBytes, cancel);
}

ParsedTable parseXlsxFile(const QString &path, int maxRows, int maxCellBytes,
                          qint64 maxMemoryBytes, const Cancellation &cancel) {
    ParsedTable out;
    try {
        bool hasHeader = false;
        int colCount = 0;
        streamXlsxRows(
            path,
            0,
            [&](const QVector<QVariant> &rawRow) {
                if (isCancelled(cancel)) {
                    out.cancelled = true;
                    return false;
                }
                if (!hasHeader) {
                    hasHeader = true;
                    if (rawRow.size() > kMaxAnalyticsColumns) {
                        out.error = quesail::trText(QStringLiteral("工作表列数超过分析上限（%1 列）")).arg(kMaxAnalyticsColumns);
                        return false;
                    }
                    QStringList headers;
                    headers.reserve(rawRow.size());
                    for (const auto &cell : rawRow)
                        headers.append(cell.toString());
                    out.columns = normalizeHeaders(headers);
                    colCount = out.columns.size();
                    return true;
                }
                if (out.rows.size() >= maxRows) {
                    out.truncated = true;
                    return false;
                }
                QVector<QVariant> row;
                row.reserve(colCount);
                for (int c = 0; c < colCount; ++c) {
                    if (c >= rawRow.size()) {
                        row.append(QVariant{});
                        continue;
                    }
                    const QVariant &v = rawRow.at(c);
                    if (!v.isValid() || v.isNull()) {
                        row.append(QVariant{});
                    } else if (v.userType() == QMetaType::QString) {
                        row.append(truncateCellText(v.toString(), maxCellBytes, out.cellTruncated));
                    } else {
                        row.append(v);
                    }
                }
                const qint64 rowBytes = estimateRowBytes(row);
                if (out.cachedBytes + rowBytes > maxMemoryBytes) {
                    out.truncated = true;
                    return false;
                }
                out.cachedBytes += rowBytes;
                out.rows.push_back(std::move(row));
                return true;
            },
            cancel);
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        return out;
    }

    if (isCancelled(cancel) || out.cancelled) {
        out.cancelled = true;
        return out;
    }
    if (!out.error.isEmpty())
        return out;
    if (out.columns.isEmpty()) {
        out.error = QStringLiteral("Excel 工作表为空或缺少表头");
        return out;
    }
    inferAndNormalizeTable(out, false);
    return out;
}

ParsedTable parseSourceForFallback(const LocalFileSource &source, int maxRows,
                                   int maxCellBytes, qint64 maxMemoryBytes,
                                   const Cancellation &cancel) {
    ParsedTable out;
    const QFileInfo info(source.path);
    if (!info.exists() || !info.isFile()) {
        out.error = quesail::trText(QStringLiteral("文件不存在或不可读取：%1")).arg(source.path);
        return out;
    }
    if (info.size() > kMaxFallbackFileBytes) {
        out.error = quesail::trText(QStringLiteral("文件大小超过 SQLite 分析上限（128 MiB）：%1")).arg(info.fileName());
        return out;
    }

    switch (effectiveFormat(source)) {
    case LocalFileFormat::Csv:
        return parseDelimitedFile(source.path, QLatin1Char(','), maxRows, maxCellBytes, maxMemoryBytes, cancel);
    case LocalFileFormat::Tsv:
        return parseDelimitedFile(source.path, QLatin1Char('\t'), maxRows, maxCellBytes, maxMemoryBytes, cancel);
    case LocalFileFormat::Json:
        return parseJsonFile(source.path, maxRows, maxCellBytes, maxMemoryBytes, cancel);
    case LocalFileFormat::Ndjson:
        return parseNdjsonFile(source.path, maxRows, maxCellBytes, maxMemoryBytes, cancel);
    case LocalFileFormat::Xlsx:
        return parseXlsxFile(source.path, maxRows, maxCellBytes, maxMemoryBytes, cancel);
    case LocalFileFormat::Parquet:
        out.error = QStringLiteral("Parquet 文件需要启用 DuckDB 分析引擎");
        return out;
    case LocalFileFormat::Auto:
        out.error = quesail::trText(QStringLiteral("无法识别的本地文件格式：%1")).arg(info.fileName());
        return out;
    }
    return out;
}

QueryLimits normalizedLimits(QueryLimits limits) {
    limits.maxRows = qBound(1, limits.maxRows, 100000);
    limits.maxBytes = qMax<qint64>(128, limits.maxBytes);
    limits.maxCellBytes = qBound(1, limits.maxCellBytes, 1048576);
    return limits;
}

QString validateAnalyticsSql(const QString &sql) {
    if (sql.trimmed().isEmpty())
        return QStringLiteral("请先输入 SQL");
    if (sql.contains(QChar(0)))
        return QStringLiteral("SQL 包含无效的空字符");

    const QByteArray utf8 = sql.toUtf8();
    const std::string_view view(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    std::string err;
    if (!sql::isSingleStatement(view, sql::Dialect::PostgreSQL, err))
        return QString::fromStdString(err);

    const auto parsed = sql::lex(view, sql::Dialect::PostgreSQL);
    if (!parsed.diagnostics.empty())
        return QString::fromStdString(parsed.diagnostics.front().message);

    QString firstWord;
    for (const auto &token : parsed.tokens) {
        if (token.kind == sql::TokenKind::Comment)
            continue;
        if (token.kind == sql::TokenKind::Symbol &&
            view.substr(token.begin, token.end - token.begin) == "(") {
            continue;
        }
        if (token.kind == sql::TokenKind::Word) {
            firstWord = QString::fromUtf8(view.data() + token.begin, int(token.end - token.begin)).toUpper();
        }
        break;
    }

    static const QSet<QString> allowedKeywords{
        QStringLiteral("SELECT"),
        QStringLiteral("WITH"),
        QStringLiteral("EXPLAIN"),
        QStringLiteral("DESCRIBE"),
        QStringLiteral("DESC"),
        QStringLiteral("SHOW"),
        QStringLiteral("SUMMARIZE"),
        QStringLiteral("VALUES"),
        QStringLiteral("FROM"),
        QStringLiteral("TABLE"),
    };
    if (!allowedKeywords.contains(firstWord)) {
        return QStringLiteral("本地文件分析工作区仅允许单条只读分析查询（SELECT / WITH / EXPLAIN / DESCRIBE / SHOW）");
    }
    return {};
}

bool loadTableIntoSqlite(Database &db, const QString &alias, const ParsedTable &table,
                         const Cancellation &cancel, QString &errorOut) {
    if (table.columns.isEmpty()) {
        errorOut = quesail::trText(QStringLiteral("数据源 %1 未包含有效列")).arg(alias);
        return false;
    }

    const QString quotedTable = quoteIdentifier(alias, DatabaseKind::SQLite);
    QStringList colDefs;
    colDefs.reserve(table.columns.size());
    for (int i = 0; i < table.columns.size(); ++i) {
        const QString colName = quoteIdentifier(table.columns.at(i), DatabaseKind::SQLite);
        const QString affinity = sqliteAffinityForType(table.columnTypes.value(i));
        colDefs.append(colName + QLatin1Char(' ') + affinity);
    }

    const auto ddl = db.execute(
        QStringLiteral("CREATE TEMP TABLE %1 (%2)").arg(quotedTable, colDefs.join(QStringLiteral(", "))),
        {}, cancel);
    if (ddl.cancelled)
        return false;
    if (!ddl.error.isEmpty()) {
        errorOut = ddl.error;
        return false;
    }

    if (table.rows.isEmpty())
        return true;

    const auto beginRes = db.execute(QStringLiteral("BEGIN"), {}, cancel);
    if (!beginRes.error.isEmpty()) {
        errorOut = beginRes.error;
        return false;
    }

    const int colCount = table.columns.size();
    const int rowsPerBatch = qBound(1, 900 / qMax(1, colCount), 200);
    QStringList placeholders;
    placeholders.reserve(colCount);
    for (int i = 0; i < colCount; ++i)
        placeholders.append(QStringLiteral("?"));
    const QString rowPlaceholder = QLatin1Char('(') +
                                   placeholders.join(QStringLiteral(",")) +
                                   QLatin1Char(')');

    for (int offset = 0; offset < table.rows.size(); offset += rowsPerBatch) {
        if (isCancelled(cancel)) {
            db.execute(QStringLiteral("ROLLBACK"), {}, cancellation());
            return false;
        }
        const int count = qMin(rowsPerBatch, table.rows.size() - offset);
        QStringList tuples;
        tuples.reserve(count);
        QVector<QVariant> bindings;
        bindings.reserve(count * colCount);
        for (int r = 0; r < count; ++r) {
            tuples.append(rowPlaceholder);
            const auto &row = table.rows.at(offset + r);
            for (int c = 0; c < colCount; ++c)
                bindings.append(c < row.size() ? row.at(c) : QVariant{});
        }
        const QString insertSql = QStringLiteral("INSERT INTO %1 VALUES %2")
                                      .arg(quotedTable, tuples.join(QStringLiteral(", ")));
        const auto ins = db.executeBound(insertSql, bindings, {}, cancel);
        if (ins.cancelled) {
            db.execute(QStringLiteral("ROLLBACK"), {}, cancellation());
            return false;
        }
        if (!ins.error.isEmpty()) {
            db.execute(QStringLiteral("ROLLBACK"), {}, cancellation());
            errorOut = ins.error;
            return false;
        }
    }

    const auto commitRes = db.execute(QStringLiteral("COMMIT"), {}, cancel);
    if (!commitRes.error.isEmpty()) {
        errorOut = commitRes.error;
        return false;
    }
    return true;
}

} // namespace

LocalFileFormat detectLocalFileFormatFromHeader(const QByteArray &headerBytes, const QString &fallbackPath) {
    if (headerBytes.startsWith("PAR1"))
        return LocalFileFormat::Parquet;
    if (headerBytes.startsWith(QByteArray("\x50\x4b\x03\x04", 4)))
        return LocalFileFormat::Xlsx;

    QByteArray trimmed = headerBytes;
    if (trimmed.startsWith(QByteArray("\xef\xbb\xbf", 3)))
        trimmed.remove(0, 3);
    int lead = 0;
    while (lead < trimmed.size() &&
           (trimmed.at(lead) == ' ' || trimmed.at(lead) == '\t' ||
            trimmed.at(lead) == '\r' || trimmed.at(lead) == '\n')) {
        ++lead;
    }
    if (lead > 0)
        trimmed.remove(0, lead);

    if (trimmed.startsWith('['))
        return LocalFileFormat::Json;
    if (trimmed.startsWith('{')) {
        const QList<QByteArray> rawLines = trimmed.split('\n');
        QList<QByteArray> nonEmptyLines;
        for (const QByteArray &raw : rawLines) {
            const QByteArray cleaned = raw.trimmed();
            if (!cleaned.isEmpty())
                nonEmptyLines.append(cleaned);
        }
        if (nonEmptyLines.size() >= 2 && nonEmptyLines.at(1).startsWith('{')) {
            QJsonParseError err;
            const auto doc1 = QJsonDocument::fromJson(nonEmptyLines.at(0), &err);
            if (err.error == QJsonParseError::NoError && doc1.isObject())
                return LocalFileFormat::Ndjson;
        }
        return LocalFileFormat::Json;
    }

    if (!trimmed.isEmpty()) {
        const int nlPos = trimmed.indexOf('\n');
        const QByteArray firstLine = (nlPos >= 0 ? trimmed.left(nlPos) : trimmed).trimmed();
        const int tabCount = firstLine.count('\t');
        const int commaCount = firstLine.count(',');
        if (tabCount > 0 && (commaCount == 0 || tabCount > commaCount))
            return LocalFileFormat::Tsv;
        if (commaCount > 0)
            return LocalFileFormat::Csv;
    }

    if (!fallbackPath.trimmed().isEmpty()) {
        const QString ext = QFileInfo(fallbackPath.trimmed()).suffix().toLower();
        if (ext == QLatin1String("parquet"))
            return LocalFileFormat::Parquet;
        if (ext == QLatin1String("csv"))
            return LocalFileFormat::Csv;
        if (ext == QLatin1String("tsv"))
            return LocalFileFormat::Tsv;
        if (ext == QLatin1String("json"))
            return LocalFileFormat::Json;
        if (ext == QLatin1String("ndjson") || ext == QLatin1String("jsonl"))
            return LocalFileFormat::Ndjson;
        if (ext == QLatin1String("xlsx"))
            return LocalFileFormat::Xlsx;
    }
    return LocalFileFormat::Auto;
}

LocalFileFormat detectLocalFileFormat(const QString &path) {
    const QString trimmed = path.trimmed();
    const QString ext = QFileInfo(trimmed).suffix().toLower();
    if (ext == QLatin1String("parquet"))
        return LocalFileFormat::Parquet;
    if (ext == QLatin1String("csv"))
        return LocalFileFormat::Csv;
    if (ext == QLatin1String("tsv"))
        return LocalFileFormat::Tsv;
    if (ext == QLatin1String("json"))
        return LocalFileFormat::Json;
    if (ext == QLatin1String("ndjson") || ext == QLatin1String("jsonl"))
        return LocalFileFormat::Ndjson;
    if (ext == QLatin1String("xlsx"))
        return LocalFileFormat::Xlsx;

    QFileInfo info(trimmed);
    if (info.exists() && info.isFile()) {
        QFile file(trimmed);
        if (file.open(QIODevice::ReadOnly))
            return detectLocalFileFormatFromHeader(file.read(2048), trimmed);
    }
    return LocalFileFormat::Auto;
}

DatabaseKind detectLocalDatabaseFileKind(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty())
        return DatabaseKind::Unknown;

    QFileInfo info(trimmed);
    if (info.exists() && info.isFile()) {
        QFile file(trimmed);
        if (file.open(QIODevice::ReadOnly)) {
            const QByteArray head = file.read(64);
            static const QByteArray kSqliteMagic("SQLite format 3\0", 16);
            if (head.startsWith(kSqliteMagic))
                return DatabaseKind::SQLite;
            if (head.size() >= 12 && head.mid(8, 4) == QByteArrayLiteral("DUCK"))
                return DatabaseKind::DuckDb;
        }
    }

    const QString ext = info.suffix().toLower();
    if (ext == QLatin1String("sqlite") || ext == QLatin1String("sqlite3") || ext == QLatin1String("db"))
        return DatabaseKind::SQLite;
    if (ext == QLatin1String("duckdb"))
        return DatabaseKind::DuckDb;
    return DatabaseKind::Unknown;
}

QString localFileFormatLabel(LocalFileFormat format) {
    switch (format) {
    case LocalFileFormat::Auto: return QStringLiteral("Auto");
    case LocalFileFormat::Parquet: return QStringLiteral("Parquet");
    case LocalFileFormat::Csv: return QStringLiteral("CSV");
    case LocalFileFormat::Tsv: return QStringLiteral("TSV");
    case LocalFileFormat::Json: return QStringLiteral("JSON");
    case LocalFileFormat::Ndjson: return QStringLiteral("NDJSON");
    case LocalFileFormat::Xlsx: return QStringLiteral("XLSX");
    }
    return QStringLiteral("Auto");
}

QString sanitizeFileAlias(const QString &fileName) {
    const QFileInfo info(fileName.trimmed());
    QString stem = info.completeBaseName();
    if (stem.isEmpty())
        stem = info.fileName();

    QString out;
    out.reserve(stem.size() + 4);
    for (int i = 0; i < stem.size(); ++i) {
        const QChar ch = stem.at(i);
        const bool asciiAlnum =
            (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) ||
            (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) ||
            (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'));
        if (asciiAlnum || ch == QLatin1Char('_')) {
            out.append(ch);
        } else if (!out.endsWith(QLatin1Char('_'))) {
            out.append(QLatin1Char('_'));
        }
    }

    while (out.size() > 1 && out.endsWith(QLatin1Char('_')))
        out.chop(1);

    if (out.isEmpty())
        out = QStringLiteral("dataset");
    if (out.at(0).isDigit())
        out.prepend(QStringLiteral("t_"));
    if (out.startsWith(QLatin1String("sqlite_"), Qt::CaseInsensitive))
        out.prepend(QStringLiteral("t_"));
    if (out.size() > 64)
        out.truncate(64);
    return out;
}

QString duckDbReadExpression(const LocalFileSource &source) {
    const LocalFileFormat fmt = effectiveFormat(source);
    QString escaped = source.path;
    escaped.remove(QChar(0));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));

    switch (fmt) {
    case LocalFileFormat::Parquet:
        return QStringLiteral("read_parquet('%1')").arg(escaped);
    case LocalFileFormat::Csv:
        return QStringLiteral("read_csv_auto('%1')").arg(escaped);
    case LocalFileFormat::Tsv:
        return QStringLiteral("read_csv_auto('%1', delim='\\t')").arg(escaped);
    case LocalFileFormat::Json:
    case LocalFileFormat::Ndjson:
        return QStringLiteral("read_json_auto('%1')").arg(escaped);
    case LocalFileFormat::Xlsx:
    case LocalFileFormat::Auto:
        return {};
    }
    return {};
}

QString buildDuckDbCopyToParquetSql(const QString &selectSql,
                                    const QString &outputPath,
                                    ParquetCompression compression) {
    QString cleanSql = selectSql.trimmed();
    while (cleanSql.endsWith(QLatin1Char(';')))
        cleanSql.chop(1);
    cleanSql = cleanSql.trimmed();
    QString cleanPath = outputPath.trimmed();
    cleanPath.remove(QChar(0));
    if (cleanSql.isEmpty() || cleanPath.isEmpty())
        return {};
    cleanPath.replace(QLatin1Char('\''), QStringLiteral("''"));

    QString codec;
    switch (compression) {
    case ParquetCompression::Zstd: codec = QStringLiteral("ZSTD"); break;
    case ParquetCompression::Snappy: codec = QStringLiteral("SNAPPY"); break;
    case ParquetCompression::Gzip: codec = QStringLiteral("GZIP"); break;
    case ParquetCompression::Uncompressed: codec = QStringLiteral("UNCOMPRESSED"); break;
    }
    return QStringLiteral("COPY (%1) TO '%2' (FORMAT PARQUET, COMPRESSION %3)")
        .arg(cleanSql, cleanPath, codec);
}

LocalFileSource inspectLocalFile(const QString &path, int previewRows, const Cancellation &cancel) {
    LocalFileSource source;
    const QFileInfo info(path);
    source.path = info.exists() ? info.absoluteFilePath() : path;
    source.format = detectLocalFileFormat(source.path);
    source.alias = sanitizeFileAlias(info.fileName());
    source.fileSizeBytes = (info.exists() && info.isFile()) ? info.size() : 0;

    if (isCancelled(cancel)) {
        source.preview.cancelled = true;
        return source;
    }
    if (!info.exists() || !info.isFile()) {
        source.preview.error = quesail::trText(QStringLiteral("文件不存在或不是有效文件：%1")).arg(path);
        return source;
    }
    if (source.format == LocalFileFormat::Auto) {
        source.preview.error = quesail::trText(QStringLiteral("不支持的本地文件格式：%1")).arg(info.fileName());
        return source;
    }

    const int boundedPreviewRows = qBound(0, previewRows, 10000);
    const int queryRowCount = qMax(1, boundedPreviewRows);

    if (source.format != LocalFileFormat::Xlsx && availableDrivers().contains(DatabaseKind::DuckDb)) {
        const QString readExpr = duckDbReadExpression(source);
        if (!readExpr.isEmpty()) {
            try {
                ConnectionProfile profile;
                profile.driver = DatabaseKind::DuckDb;
                profile.database = QStringLiteral(":memory:");
                profile.readOnly = false;
                auto db = connectDatabase(profile);
                QueryLimits limits;
                limits.maxRows = queryRowCount;
                auto res = db->execute(
                    QStringLiteral("SELECT * FROM %1 LIMIT %2").arg(readExpr).arg(queryRowCount),
                    limits, cancel);
                if (boundedPreviewRows == 0)
                    res.rows.clear();
                source.columns = res.columns;
                source.columnTypes = res.columnTypes;
                source.preview = std::move(res);
                return source;
            } catch (const std::exception &e) {
                if (source.format == LocalFileFormat::Parquet) {
                    source.preview.error = QString::fromUtf8(e.what());
                    return source;
                }
                // Fall back to built-in inspection when DuckDB cannot open an in-memory session.
            }
        }
    }

    if (source.format == LocalFileFormat::Parquet) {
        source.preview.error = QStringLiteral("当前环境未启用 DuckDB 内存分析引擎，无法预览 Parquet 文件");
        return source;
    }

    const int rowsToRead = boundedPreviewRows == 0 ? 50 : boundedPreviewRows;
    ParsedTable parsed = parseSourceForFallback(source, rowsToRead, kDefaultCellLimit, kMaxFallbackMemoryBytes, cancel);
    if (parsed.cancelled) {
        source.preview.cancelled = true;
        return source;
    }
    if (!parsed.error.isEmpty()) {
        source.preview.error = parsed.error;
        return source;
    }

    source.columns = parsed.columns;
    source.columnTypes = parsed.columnTypes;
    source.preview.columns = parsed.columns;
    source.preview.columnTypes = parsed.columnTypes;
    if (boundedPreviewRows > 0)
        source.preview.rows = std::move(parsed.rows);
    source.preview.cachedBytes = parsed.cachedBytes;
    source.preview.truncated = parsed.truncated;
    source.preview.cellTruncated = parsed.cellTruncated;
    return source;
}

LocalFileQueryResult queryLocalFiles(const QVector<LocalFileSource> &sources,
                                     const QString &sql,
                                     QueryLimits limits,
                                     const Cancellation &cancel) {
    LocalFileQueryResult out;
    QElapsedTimer timer;
    timer.start();

    if (isCancelled(cancel)) {
        out.cancelled = true;
        out.result.cancelled = true;
        return out;
    }

    const QString sqlError = validateAnalyticsSql(sql);
    if (!sqlError.isEmpty()) {
        out.error = sqlError;
        out.result.error = sqlError;
        return out;
    }

    QVector<LocalFileSource> normalizedSources;
    normalizedSources.reserve(sources.size());
    QSet<QString> usedAliases;
    bool hasXlsx = false;
    bool hasParquet = false;

    for (const auto &raw : sources) {
        LocalFileSource src = raw;
        src.format = effectiveFormat(src);
        if (src.alias.trimmed().isEmpty())
            src.alias = sanitizeFileAlias(src.path);
        else
            src.alias = src.alias.trimmed();

        if (!isValidSqlAlias(src.alias)) {
            out.error = quesail::trText(QStringLiteral("无效的数据源别名：%1")).arg(src.alias);
            out.result.error = out.error;
            return out;
        }
        const QString aliasKey = src.alias.toLower();
        if (usedAliases.contains(aliasKey)) {
            out.error = quesail::trText(QStringLiteral("数据源别名重复：%1")).arg(src.alias);
            out.result.error = out.error;
            return out;
        }
        usedAliases.insert(aliasKey);

        const QFileInfo info(src.path);
        if (!info.exists() || !info.isFile()) {
            out.error = quesail::trText(QStringLiteral("文件不存在或不可读取：%1")).arg(src.path);
            out.result.error = out.error;
            return out;
        }
        if (src.format == LocalFileFormat::Auto) {
            out.error = quesail::trText(QStringLiteral("不支持的本地文件格式：%1")).arg(info.fileName());
            out.result.error = out.error;
            return out;
        }
        if (src.format == LocalFileFormat::Xlsx)
            hasXlsx = true;
        if (src.format == LocalFileFormat::Parquet)
            hasParquet = true;
        normalizedSources.push_back(std::move(src));
    }

    const QueryLimits effectiveLimits = normalizedLimits(limits);

    if (!hasXlsx && availableDrivers().contains(DatabaseKind::DuckDb)) {
        std::unique_ptr<Database> db;
        bool connected = false;
        try {
            ConnectionProfile profile;
            profile.driver = DatabaseKind::DuckDb;
            profile.database = QStringLiteral(":memory:");
            profile.readOnly = false;
            db = connectDatabase(profile);
            connected = true;
        } catch (const std::exception &e) {
            if (hasParquet) {
                out.engineUsed = QStringLiteral("DuckDB");
                out.error = QString::fromUtf8(e.what());
                out.result.error = out.error;
                out.result.elapsedMs = timer.elapsed();
                return out;
            }
            // Fall through to SQLite when DuckDB cannot open an in-memory instance.
        }

        if (connected && db) {
            out.engineUsed = QStringLiteral("DuckDB");
            try {
                for (const auto &src : normalizedSources) {
                    if (isCancelled(cancel)) {
                        out.cancelled = true;
                        out.result.cancelled = true;
                        out.result.elapsedMs = timer.elapsed();
                        return out;
                    }
                    const QString expr = duckDbReadExpression(src);
                    const QString quotedAlias = quoteIdentifier(src.alias, DatabaseKind::DuckDb);
                    const auto viewRes = db->execute(
                        QStringLiteral("CREATE TEMP VIEW %1 AS SELECT * FROM %2").arg(quotedAlias, expr),
                        {}, cancel);
                    if (viewRes.cancelled) {
                        out.cancelled = true;
                        out.result.cancelled = true;
                        out.result.elapsedMs = timer.elapsed();
                        return out;
                    }
                    if (!viewRes.error.isEmpty()) {
                        out.error = viewRes.error;
                        out.result.error = viewRes.error;
                        out.result.elapsedMs = timer.elapsed();
                        return out;
                    }
                }
                out.result = db->execute(sql, effectiveLimits, cancel);
                out.result.elapsedMs = timer.elapsed();
                out.cancelled = out.result.cancelled;
                out.error = out.result.error;
                return out;
            } catch (const std::exception &e) {
                out.error = QString::fromUtf8(e.what());
                out.result.error = out.error;
                out.result.elapsedMs = timer.elapsed();
                return out;
            }
        }
    }

    if (hasParquet) {
        out.engineUsed = QStringLiteral("SQLite");
        out.error = QStringLiteral("当前环境未启用 DuckDB 内存分析引擎，无法查询 Parquet 文件");
        out.result.error = out.error;
        out.result.elapsedMs = timer.elapsed();
        return out;
    }

    out.engineUsed = QStringLiteral("SQLite");
    try {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = QStringLiteral(":memory:");
        profile.readOnly = false;
        auto db = connectDatabase(profile);

        for (const auto &src : normalizedSources) {
            if (isCancelled(cancel)) {
                out.cancelled = true;
                out.result.cancelled = true;
                out.result.elapsedMs = timer.elapsed();
                return out;
            }
            const ParsedTable parsed = parseSourceForFallback(
                src, kMaxSqliteLoadRows, effectiveLimits.maxCellBytes, kMaxFallbackMemoryBytes, cancel);
            if (parsed.cancelled) {
                out.cancelled = true;
                out.result.cancelled = true;
                out.result.elapsedMs = timer.elapsed();
                return out;
            }
            if (!parsed.error.isEmpty()) {
                out.error = parsed.error;
                out.result.error = parsed.error;
                out.result.elapsedMs = timer.elapsed();
                return out;
            }
            QString loadError;
            if (!loadTableIntoSqlite(*db, src.alias, parsed, cancel, loadError)) {
                if (isCancelled(cancel)) {
                    out.cancelled = true;
                    out.result.cancelled = true;
                } else {
                    out.error = loadError;
                    out.result.error = loadError;
                }
                out.result.elapsedMs = timer.elapsed();
                return out;
            }
        }

        out.result = db->execute(sql, effectiveLimits, cancel);
        out.result.elapsedMs = timer.elapsed();
        out.cancelled = out.result.cancelled;
        out.error = out.result.error;
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        out.result.error = out.error;
        out.result.elapsedMs = timer.elapsed();
    }
    return out;
}

DetectedTextEncoding detectTextEncoding(const QByteArray &sampleBytes) {
    DetectedTextEncoding out{QStringLiteral("UTF-8"), false, 0};
    if (sampleBytes.size() >= 3 &&
        static_cast<quint8>(sampleBytes.at(0)) == 0xEF &&
        static_cast<quint8>(sampleBytes.at(1)) == 0xBB &&
        static_cast<quint8>(sampleBytes.at(2)) == 0xBF) {
        out.codecName = QStringLiteral("UTF-8");
        out.hasBom = true;
        out.bomLength = 3;
        return out;
    }
    if (sampleBytes.size() >= 2) {
        const quint8 b0 = static_cast<quint8>(sampleBytes.at(0));
        const quint8 b1 = static_cast<quint8>(sampleBytes.at(1));
        if (b0 == 0xFF && b1 == 0xFE) {
            out.codecName = QStringLiteral("UTF-16LE");
            out.hasBom = true;
            out.bomLength = 2;
            return out;
        }
        if (b0 == 0xFE && b1 == 0xFF) {
            out.codecName = QStringLiteral("UTF-16BE");
            out.hasBom = true;
            out.bomLength = 2;
            return out;
        }
    }

    int i = 0;
    const int n = sampleBytes.size();
    while (i < n) {
        const quint8 c = static_cast<quint8>(sampleBytes.at(i));
        if (c <= 0x7F) {
            ++i;
            continue;
        }
        int seqLen = 0;
        quint32 cp = 0;
        if ((c & 0xE0) == 0xC0) {
            seqLen = 2;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            seqLen = 3;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            seqLen = 4;
            cp = c & 0x07;
        } else {
            out.codecName = QStringLiteral("GB18030");
            return out;
        }
        if (i + seqLen > n) {
            if (n >= 4096)
                return out;
            out.codecName = QStringLiteral("GB18030");
            return out;
        }
        for (int k = 1; k < seqLen; ++k) {
            const quint8 cont = static_cast<quint8>(sampleBytes.at(i + k));
            if ((cont & 0xC0) != 0x80) {
                out.codecName = QStringLiteral("GB18030");
                return out;
            }
            cp = (cp << 6) | (cont & 0x3F);
        }
        if ((seqLen == 2 && cp < 0x80) || (seqLen == 3 && cp < 0x800) ||
            (seqLen == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            out.codecName = QStringLiteral("GB18030");
            return out;
        }
        i += seqLen;
    }
    return out;
}

QString buildDuckDbSearchPathSql(const QString &directoryPath) {
    const QString trimmed = directoryPath.trimmed();
    if (trimmed.isEmpty())
        return {};
    for (const QChar ch : trimmed) {
        if (ch.unicode() < 32)
            return {};
    }
    const QString normalized = QDir::cleanPath(QString(trimmed).replace(QLatin1Char('\\'), QLatin1Char('/')));
    const QString escaped = QString(normalized).replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("SET file_search_path = '%1';").arg(escaped);
}

bool isMotherDuckConnectionTarget(const QString &hostOrPath) {
    const QString s = hostOrPath.trimmed().toLower();
    return s.startsWith(QLatin1String("md:")) ||
           s.contains(QLatin1String("motherduck.com"));
}

QString buildMotherDuckTablesCatalogSql(const QString &database, const QString &schema) {
    const QString db = database.trimmed();
    const QString sch = schema.trimmed();
    const auto escLit = [](const QString &v) {
        return QString(v).replace(QLatin1Char('\''), QStringLiteral("''"));
    };
    QStringList whereParts;
    if (!db.isEmpty())
        whereParts << QStringLiteral("table_catalog = '%1'").arg(escLit(db));
    if (!sch.isEmpty())
        whereParts << QStringLiteral("table_schema = '%1'").arg(escLit(sch));
    const QString whereClause = whereParts.isEmpty()
        ? QString()
        : QStringLiteral(" WHERE %1").arg(whereParts.join(QStringLiteral(" AND ")));
    return QStringLiteral(
               "SELECT table_catalog, table_schema, table_name, table_type "
               "FROM information_schema.tables%1 ORDER BY table_schema, table_name")
        .arg(whereClause);
}

QStringList buildDuckDbIcebergSetupSql(bool allowUnsignedExtensions) {
    QStringList stmts;
    if (allowUnsignedExtensions)
        stmts << QStringLiteral("SET allow_unsigned_extensions = true;");
    stmts << QStringLiteral("INSTALL iceberg;")
          << QStringLiteral("LOAD iceberg;");
    return stmts;
}

QString buildDuckDbIcebergQuerySql(const QString &icebergPathOrUri,
                                   DuckDbIcebergQueryKind queryKind,
                                   int limit,
                                   QString *error) {
    const QString target = icebergPathOrUri.trimmed();
    if (target.isEmpty()) {
        if (error) *error = QStringLiteral("Iceberg 表路径或对象存储 URI 不能为空。");
        return {};
    }
    for (const QChar ch : target) {
        if (ch.unicode() < 32) {
            if (error) *error = QStringLiteral("Iceberg 路径包含无效控制字符。");
            return {};
        }
    }
    const QString slashed = QString(target).replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (slashed.split(QLatin1Char('/'), Qt::SkipEmptyParts).contains(QStringLiteral(".."))) {
        if (error) *error = QStringLiteral("Iceberg 路径禁止包含 '..' 目录穿越片段。");
        return {};
    }

    QString escaped = target;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    const int cappedLimit = qBound(1, limit, 100000);

    switch (queryKind) {
    case DuckDbIcebergQueryKind::Snapshots:
        return QStringLiteral("SELECT * FROM iceberg_snapshots('%1') LIMIT %2;")
            .arg(escaped)
            .arg(cappedLimit);
    case DuckDbIcebergQueryKind::Metadata:
        return QStringLiteral("SELECT * FROM iceberg_metadata('%1') LIMIT %2;")
            .arg(escaped)
            .arg(cappedLimit);
    case DuckDbIcebergQueryKind::ScanData:
    default:
        return QStringLiteral("SELECT * FROM iceberg_scan('%1') LIMIT %2;")
            .arg(escaped)
            .arg(cappedLimit);
    }
}

JsonBulkImportPreview parseJsonBulkImportPreview(const QByteArray &jsonBytes,
                                                 int maxRows,
                                                 int maxColumns) {
    JsonBulkImportPreview out;
    const QByteArray trimmed = jsonBytes.trimmed();
    if (trimmed.isEmpty()) {
        out.error = QStringLiteral("JSON 导入内容为空。");
        return out;
    }

    const int rowCap = qBound(1, maxRows, 50000);
    const int colCap = qBound(1, maxColumns, 1024);

    QVector<QJsonObject> objects;
    if (trimmed.startsWith('[')) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error != QJsonParseError::NoError || !doc.isArray()) {
            out.error = quesail::trText(QStringLiteral("JSON 数组解析失败：%1")).arg(err.errorString());
            return out;
        }
        const QJsonArray arr = doc.array();
        for (const QJsonValue &v : arr) {
            if (!v.isObject())
                continue;
            if (objects.size() >= rowCap) {
                out.truncated = true;
                break;
            }
            objects.append(v.toObject());
        }
    } else {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            objects.append(doc.object());
        } else {
            out.isNdjson = true;
            const QList<QByteArray> lines = trimmed.split('\n');
            for (const QByteArray &rawLine : lines) {
                const QByteArray line = rawLine.trimmed();
                if (line.isEmpty())
                    continue;
                QJsonParseError lineErr;
                const QJsonDocument lineDoc = QJsonDocument::fromJson(line, &lineErr);
                if (lineErr.error != QJsonParseError::NoError || !lineDoc.isObject()) {
                    out.error = quesail::trText(QStringLiteral("NDJSON 行解析失败：%1")).arg(lineErr.errorString());
                    return out;
                }
                if (objects.size() >= rowCap) {
                    out.truncated = true;
                    break;
                }
                objects.append(lineDoc.object());
            }
        }
    }

    if (objects.isEmpty()) {
        out.error = QStringLiteral("未在 JSON 中检测到有效的对象记录。");
        return out;
    }

    QSet<QString> colSet;
    for (const QJsonObject &obj : objects) {
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (colSet.contains(it.key()))
                continue;
            if (out.columns.size() >= colCap) {
                out.truncated = true;
                break;
            }
            colSet.insert(it.key());
            out.columns.append(it.key());
        }
    }

    QStringList types;
    types.reserve(out.columns.size());
    for (int i = 0; i < out.columns.size(); ++i)
        types.append(QString());
    auto mergeType = [](const QString &cur, const QString &next) -> QString {
        if (next.isEmpty())
            return cur;
        if (cur.isEmpty())
            return next;
        if (cur == next)
            return cur;
        if ((cur == QLatin1String("INTEGER") && next == QLatin1String("DOUBLE")) ||
            (cur == QLatin1String("DOUBLE") && next == QLatin1String("INTEGER"))) {
            return QStringLiteral("DOUBLE");
        }
        return QStringLiteral("TEXT");
    };

    out.rows.reserve(objects.size());
    for (const QJsonObject &obj : objects) {
        QVector<QVariant> row;
        row.reserve(out.columns.size());
        for (int c = 0; c < out.columns.size(); ++c) {
            const QJsonValue v = obj.value(out.columns.at(c));
            if (v.isUndefined() || v.isNull()) {
                row.append(QVariant());
            } else if (v.isBool()) {
                types[c] = mergeType(types[c], QStringLiteral("BOOLEAN"));
                row.append(v.toBool());
            } else if (v.isDouble()) {
                const double d = v.toDouble();
                const bool isInt = std::isfinite(d) && std::floor(d) == d &&
                                   d >= -9007199254740991.0 && d <= 9007199254740991.0;
                types[c] = mergeType(types[c], isInt ? QStringLiteral("INTEGER") : QStringLiteral("DOUBLE"));
                row.append(isInt ? QVariant(static_cast<qint64>(d)) : QVariant(d));
            } else if (v.isObject() || v.isArray()) {
                types[c] = mergeType(types[c], QStringLiteral("JSON"));
                const QByteArray compact = v.isArray()
                    ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact)
                    : QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact);
                row.append(QString::fromUtf8(compact));
            } else {
                types[c] = mergeType(types[c], QStringLiteral("TEXT"));
                row.append(v.toString());
            }
        }
        out.rows.append(std::move(row));
    }

    for (QString &t : types) {
        if (t.isEmpty())
            t = QStringLiteral("TEXT");
    }
    out.inferredTypes = types;
    out.valid = true;
    return out;
}

DbfTablePreview parseDbfPreview(const QByteArray &dbfBytes, int maxRows, int maxFields) {
    DbfTablePreview out;
    if (dbfBytes.size() < 32) {
        out.error = QStringLiteral("DBF 文件头长度不足 32 字节。");
        return out;
    }

    const int ver = static_cast<unsigned char>(dbfBytes.at(0));
    static const QSet<int> kValidVersions{
        0x02, 0x03, 0x04, 0x05, 0x30, 0x31, 0x32, 0x43, 0x83, 0x8B, 0xCB, 0xF5, 0xFB
    };
    if (!kValidVersions.contains(ver)) {
        out.error = QStringLiteral("无法识别的 dBase/xBase 版本标识。");
        return out;
    }

    const quint32 declaredRecords = qFromLittleEndian<quint32>(
        reinterpret_cast<const uchar *>(dbfBytes.constData() + 4));
    const quint16 headerBytes = qFromLittleEndian<quint16>(
        reinterpret_cast<const uchar *>(dbfBytes.constData() + 8));
    const quint16 recordBytes = qFromLittleEndian<quint16>(
        reinterpret_cast<const uchar *>(dbfBytes.constData() + 10));

    if (headerBytes < 33 || headerBytes > dbfBytes.size() || recordBytes < 1) {
        out.error = QStringLiteral("DBF 文件头大小或记录长度无效。");
        return out;
    }

    out.version = ver;
    out.declaredRecordCount = int(qMin<quint32>(declaredRecords, 10000000U));
    out.headerBytes = int(headerBytes);
    out.recordBytes = int(recordBytes);

    const int boundedMaxFields = qBound(1, maxFields, 512);
    int offset = 32;
    while (offset < int(headerBytes)) {
        if (static_cast<unsigned char>(dbfBytes.at(offset)) == 0x0D)
            break;
        if (offset + 32 > int(headerBytes)) {
            out.error = QStringLiteral("DBF 字段描述符截断。");
            return out;
        }
        if (out.fields.size() >= boundedMaxFields) {
            out.truncated = true;
            break;
        }
        const char *f = dbfBytes.constData() + offset;
        int nameLen = 0;
        while (nameLen < 11 && f[nameLen] != '\0')
            ++nameLen;
        DbfFieldDescriptor desc;
        desc.name = QString::fromUtf8(f, nameLen).trimmed();
        desc.typeCode = QLatin1Char(f[11]);
        desc.length = static_cast<unsigned char>(f[16]);
        desc.decimalCount = static_cast<unsigned char>(f[17]);
        if (desc.length <= 0) {
            out.error = QStringLiteral("DBF 字段长度无效。");
            return out;
        }
        out.fields.append(desc);
        offset += 32;
    }

    if (out.fields.isEmpty()) {
        out.error = QStringLiteral("DBF 文件未包含任何有效字段定义。");
        return out;
    }

    const int boundedMaxRows = qBound(1, maxRows, 50000);
    int pos = int(headerBytes);
    quint32 parsedRecordIndex = 0;
    while (pos < dbfBytes.size() && parsedRecordIndex < declaredRecords) {
        const uchar marker = static_cast<uchar>(dbfBytes.at(pos));
        if (marker == 0x1A)
            break;
        if (pos + int(recordBytes) > dbfBytes.size())
            break;
        ++parsedRecordIndex;

        if (marker == 0x2A) {
            // Deleted record marker '*' in dBase format
            pos += int(recordBytes);
            continue;
        }

        if (out.rows.size() >= boundedMaxRows) {
            out.truncated = true;
            break;
        }

        QStringList row;
        row.reserve(out.fields.size());
        int fieldPos = pos + 1;
        for (const DbfFieldDescriptor &fd : out.fields) {
            if (fieldPos + fd.length > pos + int(recordBytes)) {
                row.append(QString());
                break;
            }
            const QString rawField = QString::fromUtf8(
                dbfBytes.constData() + fieldPos, fd.length).trimmed();
            if (fd.typeCode == QLatin1Char('L')) {
                const QString upper = rawField.toUpper();
                if (upper == QLatin1String("T") || upper == QLatin1String("Y"))
                    row.append(QStringLiteral("true"));
                else if (upper == QLatin1String("F") || upper == QLatin1String("N"))
                    row.append(QStringLiteral("false"));
                else
                    row.append(QString());
            } else if (fd.typeCode == QLatin1Char('D') && rawField.size() == 8) {
                row.append(rawField.left(4) + QLatin1Char('-') +
                           rawField.mid(4, 2) + QLatin1Char('-') +
                           rawField.right(2));
            } else {
                row.append(rawField);
            }
            fieldPos += fd.length;
        }
        out.rows.append(std::move(row));
        pos += int(recordBytes);
    }

    out.valid = true;
    return out;
}

QString generateCreateTableDdlFromPreview(DatabaseKind kind,
                                          const QString &schema,
                                          const QString &tableName,
                                          const QStringList &columnNames,
                                          const QStringList &inferredTypes) {
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || columnNames.isEmpty() || tbl.contains(QChar::Null))
        throw std::runtime_error("生成建表 DDL 需要有效的表名与列定义。");

    auto mapColumnType = [&](const QString &rawType) -> QString {
        const QString up = rawType.trimmed().toUpper();
        const bool isPg = (kind == DatabaseKind::PostgreSQL || usesPostgresCompatibleSql(kind) ||
                           isDistributedPostgres(kind));
        const bool isMysql = isMySqlFamily(kind);
        const bool isMssql = (kind == DatabaseKind::SQLServer);
        const bool isOracle = (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng ||
                               kind == DatabaseKind::OceanBaseOracle);

        if (up == QLatin1String("INTEGER") || up == QLatin1String("INT")) {
            return isOracle ? QStringLiteral("NUMBER(10)") : QStringLiteral("INTEGER");
        }
        if (up == QLatin1String("BIGINT")) {
            return isOracle ? QStringLiteral("NUMBER(19)") : QStringLiteral("BIGINT");
        }
        if (up == QLatin1String("REAL") || up == QLatin1String("DOUBLE") || up == QLatin1String("FLOAT")) {
            if (isPg) return QStringLiteral("DOUBLE PRECISION");
            if (isMssql) return QStringLiteral("FLOAT");
            if (isOracle) return QStringLiteral("BINARY_DOUBLE");
            return QStringLiteral("DOUBLE");
        }
        if (up == QLatin1String("BOOLEAN") || up == QLatin1String("BOOL")) {
            if (isMssql) return QStringLiteral("BIT");
            if (isOracle) return QStringLiteral("NUMBER(1)");
            return QStringLiteral("BOOLEAN");
        }
        if (up == QLatin1String("DATE"))
            return QStringLiteral("DATE");
        if (up == QLatin1String("TIMESTAMP") || up == QLatin1String("DATETIME")) {
            if (isMssql) return QStringLiteral("DATETIME2");
            if (isMysql) return QStringLiteral("DATETIME");
            return QStringLiteral("TIMESTAMP");
        }
        if (isMysql) return QStringLiteral("VARCHAR(255)");
        if (isMssql) return QStringLiteral("NVARCHAR(MAX)");
        if (isOracle) return QStringLiteral("VARCHAR2(4000)");
        return QStringLiteral("TEXT");
    };

    const QString s = schema.trimmed();
    const QString qualified = s.isEmpty()
                                  ? quoteIdentifier(tbl, kind)
                                  : (quoteIdentifier(s, kind) + QLatin1Char('.') + quoteIdentifier(tbl, kind));

    QStringList cols;
    cols.reserve(columnNames.size());
    for (int i = 0; i < columnNames.size(); ++i) {
        QString col = columnNames.at(i).trimmed();
        if (col.isEmpty())
            col = QStringLiteral("col_%1").arg(i + 1);
        const QString rawType = (i < inferredTypes.size()) ? inferredTypes.at(i) : QStringLiteral("TEXT");
        cols << QStringLiteral("  %1 %2").arg(quoteIdentifier(col, kind), mapColumnType(rawType));
    }
    return QStringLiteral("CREATE TABLE %1 (\n%2\n);").arg(qualified, cols.join(QStringLiteral(",\n")));
}

QStringList wrapImportStatementsInTransaction(DatabaseKind kind,
                                              const QStringList &statements,
                                              bool useTransaction) {
    QStringList cleaned;
    cleaned.reserve(statements.size() + 2);
    for (const QString &stmt : statements) {
        const QString s = stmt.trimmed();
        if (!s.isEmpty())
            cleaned << s;
    }
    if (cleaned.isEmpty() || !useTransaction)
        return cleaned;

    QString beginStmt = QStringLiteral("BEGIN;");
    if (kind == DatabaseKind::SQLServer)
        beginStmt = QStringLiteral("BEGIN TRANSACTION;");
    else if (isMySqlFamily(kind))
        beginStmt = QStringLiteral("START TRANSACTION;");

    QStringList wrapped;
    wrapped.reserve(cleaned.size() + 2);
    wrapped << beginStmt;
    wrapped << cleaned;
    wrapped << QStringLiteral("COMMIT;");
    return wrapped;
}

FlatFileUpdatePlan buildUpdateFromFlatFileSql(DatabaseKind kind,
                                              const QString &schema,
                                              const QString &tableName,
                                              const QStringList &headers,
                                              const QVector<QStringList> &rows,
                                              const QStringList &keyColumns,
                                              bool skipEmptyValues,
                                              int maxRows) {
    FlatFileUpdatePlan plan;
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || tbl.contains(QChar::Null)) {
        plan.error = QStringLiteral("目标表名不能为空。");
        return plan;
    }
    if (headers.isEmpty() || keyColumns.isEmpty()) {
        plan.error = QStringLiteral("更新操作需要提供表头列与至少一个匹配主键列。");
        return plan;
    }

    QHash<QString, int> headerIndex;
    for (int i = 0; i < headers.size(); ++i) {
        const QString h = headers.at(i).trimmed();
        if (!h.isEmpty() && !headerIndex.contains(h))
            headerIndex.insert(h, i);
    }

    QVector<int> keyIndices;
    QSet<int> keyIndexSet;
    for (const QString &k : keyColumns) {
        const QString kt = k.trimmed();
        if (!headerIndex.contains(kt)) {
            plan.error = quesail::trText(QStringLiteral("文件中找不到匹配键列: %1")).arg(kt);
            return plan;
        }
        const int idx = headerIndex.value(kt);
        if (!keyIndexSet.contains(idx)) {
            keyIndexSet.insert(idx);
            keyIndices.append(idx);
        }
    }

    QVector<int> updateIndices;
    for (int i = 0; i < headers.size(); ++i) {
        if (!keyIndexSet.contains(i) && !headers.at(i).trimmed().isEmpty())
            updateIndices.append(i);
    }
    if (updateIndices.isEmpty()) {
        plan.error = QStringLiteral("文件中没有除匹配键以外的可更新字段。");
        return plan;
    }

    const QString s = schema.trimmed();
    const QString qualified = s.isEmpty()
                                  ? quoteIdentifier(tbl, kind)
                                  : (quoteIdentifier(s, kind) + QLatin1Char('.') + quoteIdentifier(tbl, kind));

    auto quoteLit = [](QString val) {
        val.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QLatin1Char('\'') + val + QLatin1Char('\'');
    };

    const int rowCap = qBound(1, maxRows, 50000);
    for (int r = 0; r < rows.size(); ++r) {
        if (plan.statements.size() >= rowCap) {
            plan.truncated = true;
            break;
        }
        const QStringList &row = rows.at(r);
        QStringList whereParts;
        bool missingKey = false;
        for (const int ki : keyIndices) {
            const QString val = (ki < row.size()) ? row.at(ki).trimmed() : QString();
            if (val.isEmpty()) {
                missingKey = true;
                break;
            }
            whereParts << QStringLiteral("%1 = %2")
                              .arg(quoteIdentifier(headers.at(ki).trimmed(), kind), quoteLit(val));
        }
        if (missingKey) {
            ++plan.skippedRowsMissingKey;
            continue;
        }

        QStringList setParts;
        for (const int ui : updateIndices) {
            const QString rawVal = (ui < row.size()) ? row.at(ui) : QString();
            if (skipEmptyValues && rawVal.trimmed().isEmpty())
                continue;
            setParts << QStringLiteral("%1 = %2")
                            .arg(quoteIdentifier(headers.at(ui).trimmed(), kind), quoteLit(rawVal));
        }
        if (setParts.isEmpty())
            continue;

        plan.statements << QStringLiteral("UPDATE %1 SET %2 WHERE %3;")
                               .arg(qualified, setParts.join(QStringLiteral(", ")),
                                    whereParts.join(QStringLiteral(" AND ")));
    }

    plan.generatedStatements = plan.statements.size();
    return plan;
}

QStringList buildBatchedMultiRowInsertSql(DatabaseKind kind,
                                          const QString &schema,
                                          const QString &tableName,
                                          const QStringList &columns,
                                          const QVector<QStringList> &rows,
                                          int rowsPerInsert) {
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || columns.isEmpty() || rows.isEmpty() || tbl.contains(QChar::Null))
        return {};

    const QString s = schema.trimmed();
    const QString qualified = s.isEmpty()
                                  ? quoteIdentifier(tbl, kind)
                                  : (quoteIdentifier(s, kind) + QLatin1Char('.') + quoteIdentifier(tbl, kind));

    QStringList quotedCols;
    quotedCols.reserve(columns.size());
    for (int i = 0; i < columns.size(); ++i) {
        const QString c = columns.at(i).trimmed();
        quotedCols << quoteIdentifier(c.isEmpty() ? QStringLiteral("col_%1").arg(i + 1) : c, kind);
    }
    const QString colsClause = quotedCols.join(QStringLiteral(", "));
    const int batchCap = qBound(1, rowsPerInsert, 5000);
    const bool oracleInsertAll = (kind == DatabaseKind::Oracle);

    auto formatTuple = [&](const QStringList &row) {
        QStringList vals;
        vals.reserve(columns.size());
        for (int c = 0; c < columns.size(); ++c) {
            QString val = (c < row.size()) ? row.at(c) : QString();
            val.replace(QLatin1Char('\''), QStringLiteral("''"));
            vals << (QLatin1Char('\'') + val + QLatin1Char('\''));
        }
        return QLatin1Char('(') + vals.join(QStringLiteral(", ")) + QLatin1Char(')');
    };

    QStringList statements;
    for (int i = 0; i < rows.size(); i += batchCap) {
        const int end = qMin(rows.size(), i + batchCap);
        if (oracleInsertAll) {
            QStringList intoParts;
            for (int r = i; r < end; ++r)
                intoParts << QStringLiteral("INTO %1 (%2) VALUES %3").arg(qualified, colsClause, formatTuple(rows.at(r)));
            statements << QStringLiteral("INSERT ALL\n%1\nSELECT 1 FROM DUAL;")
                              .arg(intoParts.join(QLatin1Char('\n')));
        } else {
            QStringList tuples;
            for (int r = i; r < end; ++r)
                tuples << formatTuple(rows.at(r));
            statements << QStringLiteral("INSERT INTO %1 (%2) VALUES\n%3;")
                              .arg(qualified, colsClause, tuples.join(QStringLiteral(",\n")));
        }
    }
    return statements;
}

QStringList sanitizeCsvRecordTrailingLineEndings(const QStringList &fields) {
    QStringList out = fields;
    if (out.isEmpty())
        return out;
    QString &last = out.last();
    while (last.endsWith(QLatin1Char('\n')) || last.endsWith(QLatin1Char('\r')))
        last.chop(1);
    return out;
}

QVector<QStringList> projectImportRowsWithDefaults(const QVector<QStringList> &sourceRows,
                                                   const QVector<ImportColumnMappingEntry> &mappings,
                                                   int maxRows) {
    QVector<QStringList> projected;
    if (sourceRows.isEmpty() || mappings.isEmpty())
        return projected;

    const int rowCap = qBound(1, maxRows, 50000);
    const int limit = qMin(sourceRows.size(), rowCap);
    projected.reserve(limit);

    for (int r = 0; r < limit; ++r) {
        const QStringList &src = sourceRows.at(r);
        QStringList dst;
        dst.reserve(mappings.size());
        for (const ImportColumnMappingEntry &m : mappings) {
            QString val;
            if (m.sourceColumnIndex >= 0 && m.sourceColumnIndex < src.size())
                val = src.at(m.sourceColumnIndex);
            if (val.isEmpty() && !m.defaultFallbackValue.isEmpty())
                val = m.defaultFallbackValue;
            dst.append(val);
        }
        projected.append(std::move(dst));
    }
    return projected;
}

CsvImportRowIntegrityReport auditCsvRecordStreamIntegrity(const QString &csvContent,
                                                          QChar delimiter) {
    Q_UNUSED(delimiter);
    CsvImportRowIntegrityReport report;
    if (csvContent.isEmpty())
        return report;

    bool inQuotes = false;
    bool currentRecordHasContent = false;
    const int n = csvContent.size();

    for (int i = 0; i < n; ++i) {
        const QChar ch = csvContent.at(i);
        const QChar next = (i + 1 < n) ? csvContent.at(i + 1) : QChar();

        if (inQuotes) {
            currentRecordHasContent = true;
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"')) {
                    ++i; // Escaped quote inside quoted field
                } else {
                    inQuotes = false;
                }
            }
            continue;
        }

        if (ch == QLatin1Char('"')) {
            inQuotes = true;
            currentRecordHasContent = true;
            continue;
        }

        if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            if (ch == QLatin1Char('\r') && next == QLatin1Char('\n'))
                ++i;
            if (currentRecordHasContent)
                ++report.parsedRows;
            else
                ++report.skippedBlankRows;
            currentRecordHasContent = false;
            continue;
        }

        if (!ch.isSpace())
            currentRecordHasContent = true;
    }

    if (inQuotes) {
        report.malformedQuoteRows += 1;
        report.consistent = false;
    }
    if (currentRecordHasContent)
        ++report.parsedRows;

    return report;
}

} // namespace quesail
