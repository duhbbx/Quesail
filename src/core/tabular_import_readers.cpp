// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tabular_import.hpp"

#include "quesail/i18n.hpp"
#include "quesail/xlsx_codec.hpp"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QTextCodec>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kEncodingProbeBytes = 65536;
constexpr int kDelimiterProbeBytes = 32768;

bool isValidUtf8Prefix(const QByteArray &bytes) {
    const int n = int(bytes.size());
    int i = 0;
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(bytes.at(i));
        if (c < 0x80) {
            ++i;
            continue;
        }
        int needed = 0;
        if ((c & 0xE0) == 0xC0) {
            if (c < 0xC2) return false;
            needed = 1;
        } else if ((c & 0xF0) == 0xE0) {
            needed = 2;
        } else if ((c & 0xF8) == 0xF0 && c <= 0xF4) {
            needed = 3;
        } else {
            return false;
        }
        if (i + needed >= n)
            return true; // Truncated multi-byte sequence at sample boundary is OK.
        for (int k = 1; k <= needed; ++k) {
            const unsigned char cont = static_cast<unsigned char>(bytes.at(i + k));
            if ((cont & 0xC0) != 0x80)
                return false;
        }
        if (needed == 2 && c == 0xE0 && static_cast<unsigned char>(bytes.at(i + 1)) < 0xA0)
            return false;
        if (needed == 3 && c == 0xF0 && static_cast<unsigned char>(bytes.at(i + 1)) < 0x90)
            return false;
        if (needed == 3 && c == 0xF4 && static_cast<unsigned char>(bytes.at(i + 1)) > 0x8F)
            return false;
        i += needed + 1;
    }
    return true;
}

QTextCodec *resolveCodec(const QString &encodingName, const QString &path) {
    QString effective = encodingName.trimmed();
    if (effective.isEmpty() || effective.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0)
        effective = detectTextFileEncoding(path);
    const QString lower = effective.toLower();
    if (lower == QLatin1String("utf-8") || lower == QLatin1String("utf8") || lower == QLatin1String("utf-8-bom"))
        return QTextCodec::codecForName("UTF-8");
    if (lower == QLatin1String("gbk") || lower == QLatin1String("cp936")) {
        if (auto *c = QTextCodec::codecForName("GBK")) return c;
        return QTextCodec::codecForName("GB18030");
    }
    if (lower == QLatin1String("gb2312")) {
        if (auto *c = QTextCodec::codecForName("GB2312")) return c;
        return QTextCodec::codecForName("GB18030");
    }
    if (lower == QLatin1String("gb18030"))
        return QTextCodec::codecForName("GB18030");
    if (lower == QLatin1String("latin1") || lower == QLatin1String("iso-8859-1"))
        return QTextCodec::codecForName("ISO-8859-1");
    if (auto *c = QTextCodec::codecForName(effective.toLatin1()))
        return c;
    return QTextCodec::codecForName("UTF-8");
}

QString decodeBytes(const QByteArray &raw, QTextCodec *codec) {
    return codec ? codec->toUnicode(raw) : QString::fromUtf8(raw);
}

QString decodeLine(QByteArray raw, QTextCodec *codec) {
    while (raw.endsWith('\n') || raw.endsWith('\r'))
        raw.chop(1);
    return decodeBytes(raw, codec);
}

QString resolveDelimiterCharString(const QString &spec, const QString &path, const QString &encoding, QChar *outChar) {
    const QString trimmed = spec.trimmed();
    QChar delim = QLatin1Char(',');
    if (trimmed.isEmpty() || trimmed.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0) {
        delim = detectTabularCsvDelimiter(path, encoding);
    } else if (trimmed == QLatin1String("\\t") || trimmed.compare(QLatin1String("tab"), Qt::CaseInsensitive) == 0) {
        delim = QLatin1Char('\t');
    } else {
        delim = trimmed.at(0);
    }
    if (outChar)
        *outChar = delim;
    return QString(delim);
}

bool streamCsvAllRows(const QString &path,
                      const TabularSourceOptions &options,
                      const TabularRowCallback &onRow,
                      const Cancellation &cancel) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(quesail::trText(QStringLiteral("无法打开文件：%1")).arg(file.errorString()).toStdString());

    QTextCodec *codec = resolveCodec(options.encoding, path);
    std::unique_ptr<QTextDecoder> decoder(codec ? codec->makeDecoder() : nullptr);

    QChar delim = QLatin1Char(',');
    resolveDelimiterCharString(options.csvDelimiter, path, options.encoding, &delim);
    const QChar quote = options.csvQuote.isNull() ? QLatin1Char('"') : options.csvQuote;

    bool firstChunk = true;
    bool inQuotes = false;
    bool pendingQuote = false;
    bool atFieldStart = true;
    bool skipNextLf = false;
    bool sawAnyInRow = false;
    QString field;
    QVector<QVariant> row;

    auto emitRow = [&]() -> bool {
        if (!sawAnyInRow && row.isEmpty())
            return true;
        row.push_back(field);
        field.clear();
        atFieldStart = true;
        sawAnyInRow = false;
        const bool cont = onRow ? onRow(row) : true;
        row.clear();
        return cont;
    };

    while (!file.atEnd()) {
        if (cancel && cancel->load())
            return false;
        const QByteArray raw = file.read(16384);
        if (raw.isEmpty())
            break;
        QString chunk = decoder ? decoder->toUnicode(raw) : QString::fromUtf8(raw);
        if (firstChunk) {
            firstChunk = false;
            if (!chunk.isEmpty() && chunk.front().unicode() == 0xFEFF)
                chunk.remove(0, 1);
        }
        for (int i = 0; i < int(chunk.size()); ++i) {
            const QChar ch = chunk.at(i);
            if (skipNextLf) {
                skipNextLf = false;
                if (ch == QLatin1Char('\n'))
                    continue;
            }
            if (inQuotes) {
                if (pendingQuote) {
                    pendingQuote = false;
                    if (ch == quote) {
                        field += quote;
                        continue;
                    }
                    inQuotes = false;
                } else {
                    if (ch == quote)
                        pendingQuote = true;
                    else
                        field += ch;
                    continue;
                }
            }
            if (atFieldStart && ch == quote) {
                inQuotes = true;
                atFieldStart = false;
                sawAnyInRow = true;
            } else if (ch == delim) {
                row.push_back(field);
                field.clear();
                atFieldStart = true;
                sawAnyInRow = true;
            } else if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
                if (ch == QLatin1Char('\r'))
                    skipNextLf = true;
                if (!emitRow())
                    return true;
            } else {
                field += ch;
                atFieldStart = false;
                sawAnyInRow = true;
            }
        }
    }
    if (cancel && cancel->load())
        return false;
    if (sawAnyInRow || !row.isEmpty() || !field.isEmpty())
        emitRow();
    return true;
}

QVariant jsonScalarToVariant(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined()) return QVariant{};
    if (val.isBool()) return val.toBool();
    if (val.isDouble()) {
        const double d = val.toDouble();
        const double truncated = static_cast<double>(static_cast<qint64>(d));
        if (d >= -9.0e15 && d <= 9.0e15 && d == truncated)
            return static_cast<qint64>(d);
        return d;
    }
    if (val.isString()) return val.toString();
    if (val.isObject())
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

void flattenJsonObject(const QJsonObject &obj,
                       const QString &prefix,
                       TabularJsonNestingMode mode,
                       QVector<QPair<QString, QVariant>> &out,
                       int depth = 0) {
    if (depth > 8) {
        out.append(qMakePair(prefix, QVariant(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)))));
        return;
    }
    const QString sep = (mode == TabularJsonNestingMode::FlattenDot) ? QStringLiteral(".") : QStringLiteral("_");
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString key = prefix.isEmpty() ? it.key() : (prefix + sep + it.key());
        const QJsonValue &v = it.value();
        if (v.isObject() && mode != TabularJsonNestingMode::KeepJsonString) {
            flattenJsonObject(v.toObject(), key, mode, out, depth + 1);
        } else {
            out.append(qMakePair(key, jsonScalarToVariant(v)));
        }
    }
}

QJsonValue navigateJsonPath(const QJsonValue &root, const QString &pathSpec) {
    QString path = pathSpec.trimmed();
    if (path.isEmpty() || path == QLatin1String("$"))
        return root;
    if (path.startsWith(QLatin1String("$.")))
        path = path.mid(2);
    else if (path.startsWith(QLatin1Char('$')))
        path = path.mid(1);
    const QStringList segments = path.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    QJsonValue current = root;
    for (int i = 0; i < int(segments.size()); ++i) {
        const QString seg = segments.at(i).trimmed();
        if (seg.isEmpty()) continue;
        if (current.isObject()) {
            current = current.toObject().value(seg);
        } else if (current.isArray()) {
            bool ok = false;
            const int idx = seg.toInt(&ok);
            if (!ok || idx < 0 || idx >= int(current.toArray().size()))
                return QJsonValue::Undefined;
            current = current.toArray().at(idx);
        } else {
            return QJsonValue::Undefined;
        }
    }
    return current;
}

TabularSourceFormat probeJsonFormat(const QString &path, const QString &encoding) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return TabularSourceFormat::JsonArray;
    QTextCodec *codec = resolveCodec(encoding, path);
    const QByteArray head = file.read(8192);
    QString text = codec ? codec->toUnicode(head) : QString::fromUtf8(head);
    if (!text.isEmpty() && text.front().unicode() == 0xFEFF)
        text.remove(0, 1);
    const QString trimmed = text.trimmed();
    if (trimmed.startsWith(QLatin1Char('[')))
        return TabularSourceFormat::JsonArray;
    if (trimmed.startsWith(QLatin1Char('{'))) {
        const int nl = trimmed.indexOf(QLatin1Char('\n'));
        if (nl > 0) {
            const QByteArray firstLine = trimmed.left(nl).trimmed().toUtf8();
            const QByteArray rest = trimmed.mid(nl + 1).trimmed().toUtf8();
            QJsonParseError err;
            const QJsonDocument doc = QJsonDocument::fromJson(firstLine, &err);
            if (err.error == QJsonParseError::NoError && doc.isObject() && rest.startsWith('{'))
                return TabularSourceFormat::JsonLines;
        }
        return TabularSourceFormat::JsonArray;
    }
    return TabularSourceFormat::JsonLines;
}

QVector<QPair<QString, QVariant>> jsonValueToPairs(const QJsonValue &item, TabularJsonNestingMode mode) {
    QVector<QPair<QString, QVariant>> pairs;
    if (item.isObject()) {
        flattenJsonObject(item.toObject(), QString{}, mode, pairs);
    } else if (!item.isUndefined()) {
        pairs.append(qMakePair(QStringLiteral("value"), jsonScalarToVariant(item)));
    }
    return pairs;
}

QVector<QVariant> pairsToOrderedRow(const QVector<QPair<QString, QVariant>> &pairs,
                                    const QHash<QString, int> &headerIndex,
                                    int width) {
    QVector<QVariant> row(width);
    for (int i = 0; i < int(pairs.size()); ++i) {
        const auto it = headerIndex.constFind(pairs.at(i).first);
        if (it != headerIndex.constEnd())
            row[it.value()] = pairs.at(i).second;
    }
    return row;
}

QStringList normalizeRowHeaders(const QVector<QVariant> &rawHeaders, int fallbackCount) {
    QStringList out;
    const int count = rawHeaders.isEmpty() ? fallbackCount : int(rawHeaders.size());
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QString h = i < int(rawHeaders.size()) ? rawHeaders.at(i).toString().trimmed() : QString{};
        out.append(h.isEmpty() ? QStringLiteral("col_%1").arg(i + 1) : h);
    }
    return out;
}

void resolveRowBounds(const TabularSourceOptions &opts, int &headerRowOut, int &dataStartOut) {
    headerRowOut = qMax(0, opts.headerRow);
    dataStartOut = qMax(1, opts.dataStartRow);
    if (headerRowOut > 0 && dataStartOut <= headerRowOut)
        dataStartOut = headerRowOut + 1;
}

bool streamJsonArrayRows(const QString &path,
                         const TabularSourceOptions &options,
                         const QStringList &knownHeaders,
                         const TabularRowCallback &onRow,
                         const Cancellation &cancel,
                         QStringList *discoveredHeaders = nullptr,
                         int *totalCountOut = nullptr) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(quesail::trText(QStringLiteral("无法打开 JSON 文件：%1")).arg(file.errorString()).toStdString());
    QTextCodec *codec = resolveCodec(options.encoding, path);
    const QByteArray raw = file.readAll();
    QString text = codec ? codec->toUnicode(raw) : QString::fromUtf8(raw);
    if (!text.isEmpty() && text.front().unicode() == 0xFEFF)
        text.remove(0, 1);

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError) {
        throw std::runtime_error(
            quesail::trText(QStringLiteral("JSON 解析失败：%1")).arg(parseErr.errorString()).toStdString());
    }

    QJsonValue rootVal = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
    if (!options.jsonRootPath.trimmed().isEmpty()) {
        rootVal = navigateJsonPath(rootVal, options.jsonRootPath);
    } else if (rootVal.isObject()) {
        const QJsonObject obj = rootVal.toObject();
        if (obj.size() == 1 && obj.begin().value().isArray())
            rootVal = obj.begin().value();
    }

    QJsonArray arr;
    if (rootVal.isArray()) {
        arr = rootVal.toArray();
    } else if (rootVal.isObject()) {
        arr.append(rootVal.toObject());
    } else {
        throw std::runtime_error(quesail::trText(QStringLiteral("JSON 根路径未指向对象或数组。")).toStdString());
    }

    if (totalCountOut)
        *totalCountOut = int(arr.size());

    QStringList headers = knownHeaders;
    QHash<QString, int> headerIndex;
    for (int i = 0; i < int(headers.size()); ++i)
        headerIndex.insert(headers.at(i), i);

    if (headers.isEmpty()) {
        const int sampleLimit = qMin(int(arr.size()), qMax(1, options.schemaSampleRows));
        for (int i = 0; i < sampleLimit; ++i) {
            const auto pairs = jsonValueToPairs(arr.at(i), options.jsonNesting);
            for (int p = 0; p < int(pairs.size()); ++p) {
                const QString &k = pairs.at(p).first;
                if (!headerIndex.contains(k)) {
                    headerIndex.insert(k, int(headers.size()));
                    headers.append(k);
                }
            }
        }
        if (discoveredHeaders)
            *discoveredHeaders = headers;
    }

    const int width = int(headers.size());
    for (int i = 0; i < int(arr.size()); ++i) {
        if (cancel && cancel->load())
            return false;
        const auto pairs = jsonValueToPairs(arr.at(i), options.jsonNesting);
        if (onRow && !onRow(pairsToOrderedRow(pairs, headerIndex, width)))
            return true;
    }
    return true;
}

bool streamJsonLinesRows(const QString &path,
                         const TabularSourceOptions &options,
                         const QStringList &knownHeaders,
                         const TabularRowCallback &onRow,
                         const Cancellation &cancel,
                         QStringList *discoveredHeaders = nullptr,
                         int *totalCountOut = nullptr) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(quesail::trText(QStringLiteral("无法打开 JSONL 文件：%1")).arg(file.errorString()).toStdString());
    QTextCodec *codec = resolveCodec(options.encoding, path);

    QStringList headers = knownHeaders;
    QHash<QString, int> headerIndex;
    for (int i = 0; i < int(headers.size()); ++i)
        headerIndex.insert(headers.at(i), i);

    if (headers.isEmpty()) {
        int sampled = 0;
        const int sampleLimit = qMax(1, options.schemaSampleRows);
        bool firstLine = true;
        while (!file.atEnd() && sampled < sampleLimit) {
            if (cancel && cancel->load())
                return false;
            QString line = decodeLine(file.readLine(), codec);
            if (firstLine) {
                firstLine = false;
                if (!line.isEmpty() && line.front().unicode() == 0xFEFF)
                    line.remove(0, 1);
            }
            line = line.trimmed();
            if (line.isEmpty()) continue;
            QJsonParseError err;
            const QJsonDocument doc = QJsonDocument::fromJson(line.toUtf8(), &err);
            if (err.error != QJsonParseError::NoError) continue;
            QJsonValue val = doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array());
            if (!options.jsonRootPath.trimmed().isEmpty())
                val = navigateJsonPath(val, options.jsonRootPath);
            const auto pairs = jsonValueToPairs(val, options.jsonNesting);
            for (int p = 0; p < int(pairs.size()); ++p) {
                const QString &k = pairs.at(p).first;
                if (!headerIndex.contains(k)) {
                    headerIndex.insert(k, int(headers.size()));
                    headers.append(k);
                }
            }
            ++sampled;
        }
        if (discoveredHeaders)
            *discoveredHeaders = headers;
        file.seek(0);
    }

    const int width = int(headers.size());
    int count = 0;
    bool firstLine = true;
    int lineNo = 0;
    while (!file.atEnd()) {
        if (cancel && cancel->load())
            return false;
        QString line = decodeLine(file.readLine(), codec);
        ++lineNo;
        if (firstLine) {
            firstLine = false;
            if (!line.isEmpty() && line.front().unicode() == 0xFEFF)
                line.remove(0, 1);
        }
        line = line.trimmed();
        if (line.isEmpty()) continue;
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(line.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError) {
            throw std::runtime_error(
                quesail::trText(QStringLiteral("JSONL 第 %1 行解析失败：%2")).arg(lineNo).arg(err.errorString()).toStdString());
        }
        QJsonValue val = doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array());
        if (!options.jsonRootPath.trimmed().isEmpty())
            val = navigateJsonPath(val, options.jsonRootPath);
        const auto pairs = jsonValueToPairs(val, options.jsonNesting);
        ++count;
        if (onRow && !onRow(pairsToOrderedRow(pairs, headerIndex, width)))
            break;
    }
    if (totalCountOut)
        *totalCountOut = count;
    return true;
}

} // namespace

TabularSourceFormat detectTabularSourceFormat(const QString &path, TabularSourceFormat hint) {
    if (hint != TabularSourceFormat::Auto)
        return hint;
    const QString lower = path.trimmed().toLower();
    if (lower.endsWith(QLatin1String(".xlsx")))
        return TabularSourceFormat::Xlsx;
    if (lower.endsWith(QLatin1String(".tsv")))
        return TabularSourceFormat::Tsv;
    if (lower.endsWith(QLatin1String(".jsonl")) || lower.endsWith(QLatin1String(".ndjson")))
        return TabularSourceFormat::JsonLines;
    if (lower.endsWith(QLatin1String(".json")))
        return probeJsonFormat(path, QStringLiteral("auto"));
    return TabularSourceFormat::Csv;
}

QString tabularSourceFormatLabel(TabularSourceFormat format) {
    switch (format) {
    case TabularSourceFormat::Auto: return QStringLiteral("AUTO");
    case TabularSourceFormat::Csv: return QStringLiteral("CSV");
    case TabularSourceFormat::Tsv: return QStringLiteral("TSV");
    case TabularSourceFormat::Xlsx: return QStringLiteral("Excel (XLSX)");
    case TabularSourceFormat::JsonArray: return QStringLiteral("JSON Array");
    case TabularSourceFormat::JsonLines: return QStringLiteral("JSONL / NDJSON");
    }
    return QStringLiteral("CSV");
}

QString detectTextFileEncoding(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QStringLiteral("UTF-8");
    const QByteArray sample = file.read(kEncodingProbeBytes);
    if (sample.size() >= 3 && sample.startsWith(QByteArray::fromHex("efbbbf")))
        return QStringLiteral("UTF-8");
    if (sample.size() >= 2 && sample.startsWith(QByteArray::fromHex("fffe")))
        return QStringLiteral("UTF-16LE");
    if (sample.size() >= 2 && sample.startsWith(QByteArray::fromHex("feff")))
        return QStringLiteral("UTF-16BE");
    if (isValidUtf8Prefix(sample))
        return QStringLiteral("UTF-8");
    return QStringLiteral("GB18030");
}

QChar detectTabularCsvDelimiter(const QString &path, const QString &encoding) {
    if (path.endsWith(QLatin1String(".tsv"), Qt::CaseInsensitive))
        return QLatin1Char('\t');
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QLatin1Char(',');
    QTextCodec *codec = resolveCodec(encoding, path);
    const QString sample = decodeBytes(file.read(kDelimiterProbeBytes), codec);
    int commas = 0, tabs = 0, semicolons = 0, pipes = 0;
    bool inQuotes = false;
    int lines = 0;
    for (int i = 0; i < int(sample.size()) && lines < 20; ++i) {
        const QChar ch = sample.at(i);
        if (ch == QLatin1Char('"')) {
            if (inQuotes && i + 1 < int(sample.size()) && sample.at(i + 1) == QLatin1Char('"'))
                ++i;
            else
                inQuotes = !inQuotes;
        } else if (!inQuotes) {
            if (ch == QLatin1Char(',')) ++commas;
            else if (ch == QLatin1Char('\t')) ++tabs;
            else if (ch == QLatin1Char(';')) ++semicolons;
            else if (ch == QLatin1Char('|')) ++pipes;
            else if (ch == QLatin1Char('\n')) ++lines;
        }
    }
    if (tabs > commas && tabs >= semicolons && tabs >= pipes) return QLatin1Char('\t');
    if (semicolons > commas && semicolons > tabs && semicolons >= pipes) return QLatin1Char(';');
    if (pipes > commas && pipes > tabs && pipes > semicolons) return QLatin1Char('|');
    return QLatin1Char(',');
}

QStringList supportedImportEncodings() {
    return QStringList{
        QStringLiteral("auto"),
        QStringLiteral("UTF-8"),
        QStringLiteral("GB18030"),
        QStringLiteral("GBK"),
        QStringLiteral("GB2312"),
        QStringLiteral("UTF-16LE"),
        QStringLiteral("UTF-16BE"),
        QStringLiteral("ISO-8859-1"),
    };
}

QStringList supportedDateInputFormats() {
    return QStringList{
        QString{},
        QStringLiteral("yyyy-MM-dd"),
        QStringLiteral("yyyy/MM/dd"),
        QStringLiteral("MM/dd/yyyy"),
        QStringLiteral("dd.MM.yyyy"),
        QStringLiteral("dd/MM/yyyy"),
        QStringLiteral("yyyy-MM-dd HH:mm:ss"),
        QStringLiteral("yyyy/MM/dd HH:mm:ss"),
        QStringLiteral("unix_s"),
        QStringLiteral("unix_ms"),
        QStringLiteral("excel_serial"),
    };
}

TabularPreviewResult loadTabularPreview(const QString &path,
                                        const TabularSourceOptions &options,
                                        int maxRows,
                                        int maxCols) {
    TabularPreviewResult out;
    const QString cleanPath = path.trimmed();
    if (cleanPath.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("请选择源数据文件。"));
        return out;
    }
    out.resolvedFormat = detectTabularSourceFormat(cleanPath, options.format);
    const int rowLimit = qMax(1, maxRows);
    const int colLimit = qMax(1, maxCols);
    int headerRow = 1;
    int dataStartRow = 2;
    resolveRowBounds(options, headerRow, dataStartRow);

    try {
        if (out.resolvedFormat == TabularSourceFormat::Xlsx) {
            out.sheets = readXlsxSheetNames(cleanPath);
            out.selectedSheet = out.sheets.isEmpty() ? 0 : qBound(0, options.sheetIndex, int(out.sheets.size()) - 1);
            out.detectedEncoding = QStringLiteral("UTF-8");
            int rawIdx = 0;
            int maxWidth = 0;
            QVector<QVariant> rawHeader;
            streamXlsxRows(cleanPath, out.selectedSheet, [&](const QVector<QVariant> &r) {
                ++rawIdx;
                maxWidth = qMax(maxWidth, int(r.size()));
                if (headerRow > 0 && rawIdx == headerRow) {
                    rawHeader = r;
                    return true;
                }
                if (rawIdx < dataStartRow)
                    return true;
                if (int(out.rows.size()) < rowLimit) {
                    out.rows.push_back(r.size() > colLimit ? r.mid(0, colLimit) : r);
                    return true;
                }
                out.truncated = true;
                return false;
            });
            out.headers = normalizeRowHeaders(rawHeader, qMin(maxWidth, colLimit));
            if (int(out.headers.size()) > colLimit)
                out.headers = out.headers.mid(0, colLimit);
            out.totalRowsEstimate = int(out.rows.size());
            return out;
        }

        out.detectedEncoding = (options.encoding.isEmpty() ||
                                options.encoding.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0)
                                   ? detectTextFileEncoding(cleanPath)
                                   : options.encoding;

        if (out.resolvedFormat == TabularSourceFormat::JsonArray ||
            out.resolvedFormat == TabularSourceFormat::JsonLines) {
            QStringList discovered;
            int total = 0;
            auto collect = [&](const QVector<QVariant> &r) {
                if (int(out.rows.size()) < rowLimit) {
                    out.rows.push_back(r.size() > colLimit ? r.mid(0, colLimit) : r);
                    return true;
                }
                out.truncated = true;
                return false;
            };
            if (out.resolvedFormat == TabularSourceFormat::JsonArray)
                streamJsonArrayRows(cleanPath, options, {}, collect, cancellation(), &discovered, &total);
            else
                streamJsonLinesRows(cleanPath, options, {}, collect, cancellation(), &discovered, &total);
            out.headers = discovered.size() > colLimit ? discovered.mid(0, colLimit) : discovered;
            out.totalRowsEstimate = total > 0 ? total : int(out.rows.size());
            return out;
        }

        // CSV / TSV
        TabularSourceOptions effective = options;
        effective.encoding = out.detectedEncoding;
        if (out.resolvedFormat == TabularSourceFormat::Tsv &&
            (effective.csvDelimiter.isEmpty() ||
             effective.csvDelimiter.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0)) {
            effective.csvDelimiter = QStringLiteral("\\t");
        }
        resolveDelimiterCharString(effective.csvDelimiter, cleanPath, out.detectedEncoding, &out.detectedDelimiter);

        int rawIdx = 0;
        int maxWidth = 0;
        QVector<QVariant> rawHeader;
        streamCsvAllRows(cleanPath, effective, [&](const QVector<QVariant> &r) {
            ++rawIdx;
            maxWidth = qMax(maxWidth, int(r.size()));
            if (headerRow > 0 && rawIdx == headerRow) {
                rawHeader = r;
                return true;
            }
            if (rawIdx < dataStartRow)
                return true;
            if (int(out.rows.size()) < rowLimit) {
                out.rows.push_back(r.size() > colLimit ? r.mid(0, colLimit) : r);
                return true;
            }
            out.truncated = true;
            return false;
        }, cancellation());
        out.headers = normalizeRowHeaders(rawHeader, qMin(maxWidth, colLimit));
        if (int(out.headers.size()) > colLimit)
            out.headers = out.headers.mid(0, colLimit);
        out.totalRowsEstimate = int(out.rows.size());
    } catch (const std::exception &ex) {
        out.error = QString::fromUtf8(ex.what());
    }
    return out;
}

bool streamTabularRows(const QString &path,
                       const TabularSourceOptions &options,
                       const QStringList &knownHeaders,
                       const TabularRowCallback &onRow,
                       const Cancellation &cancel,
                       QString *errorOut) {
    try {
        const TabularSourceFormat fmt = detectTabularSourceFormat(path, options.format);
        int headerRow = 1;
        int dataStartRow = 2;
        resolveRowBounds(options, headerRow, dataStartRow);

        if (fmt == TabularSourceFormat::Xlsx) {
            int rawIdx = 0;
            return streamXlsxRows(path, qMax(0, options.sheetIndex), [&](const QVector<QVariant> &r) {
                ++rawIdx;
                if (rawIdx < dataStartRow)
                    return true;
                return onRow ? onRow(r) : true;
            }, cancel);
        }
        if (fmt == TabularSourceFormat::JsonArray)
            return streamJsonArrayRows(path, options, knownHeaders, onRow, cancel);
        if (fmt == TabularSourceFormat::JsonLines)
            return streamJsonLinesRows(path, options, knownHeaders, onRow, cancel);

        TabularSourceOptions effective = options;
        if (fmt == TabularSourceFormat::Tsv &&
            (effective.csvDelimiter.isEmpty() ||
             effective.csvDelimiter.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0)) {
            effective.csvDelimiter = QStringLiteral("\\t");
        }
        int rawIdx = 0;
        return streamCsvAllRows(path, effective, [&](const QVector<QVariant> &r) {
            ++rawIdx;
            if (rawIdx < dataStartRow)
                return true;
            return onRow ? onRow(r) : true;
        }, cancel);
    } catch (const std::exception &ex) {
        if (errorOut)
            *errorOut = QString::fromUtf8(ex.what());
        return false;
    }
}

} // namespace quesail
