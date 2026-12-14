#include "quesail/grid_analytics.hpp"
#include "quesail/i18n.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"

#include <QDate>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QLocale>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QTime>
#include <QTimeZone>
#include <QtEndian>
#include <cstring>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QStringDecoder>
#endif
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#if __has_include(<zlib.h>)
#include <zlib.h>
#endif

namespace quesail {
namespace {

constexpr int kMaxTrackedDistinctValues = 50000;
constexpr int kMaxDistinctKeyChars = 4096;
constexpr int kMaxImageHexPreviewBytes = 16384;
constexpr int kMaxStructuredParseBytes = 4 * 1024 * 1024;

bool isNullVariant(const QVariant &value) {
    return !value.isValid() || value.isNull();
}

bool isNumericVariantType(int type) {
    return type == QMetaType::Int || type == QMetaType::UInt ||
           type == QMetaType::LongLong || type == QMetaType::ULongLong ||
           type == QMetaType::Short || type == QMetaType::UShort ||
           type == QMetaType::SChar || type == QMetaType::UChar ||
           type == QMetaType::Float || type == QMetaType::Double;
}

bool isIntegerVariantType(int type) {
    return type == QMetaType::Int || type == QMetaType::UInt ||
           type == QMetaType::LongLong || type == QMetaType::ULongLong ||
           type == QMetaType::Short || type == QMetaType::UShort ||
           type == QMetaType::SChar || type == QMetaType::UChar;
}

bool tryParseNumber(const QVariant &value, double &out) {
    if (isNullVariant(value))
        return false;
    const int type = value.userType();
    if (type == QMetaType::Bool || type == QMetaType::QByteArray ||
        type == QMetaType::QDate || type == QMetaType::QTime ||
        type == QMetaType::QDateTime) {
        return false;
    }
    if (isNumericVariantType(type)) {
        bool ok = false;
        const double d = value.toDouble(&ok);
        if (ok && std::isfinite(d)) {
            out = d;
            return true;
        }
        return false;
    }
    const QString text = value.toString().trimmed();
    if (text.isEmpty())
        return false;
    bool ok = false;
    const double d = QLocale::c().toDouble(text, &ok);
    if (ok && std::isfinite(d)) {
        out = d;
        return true;
    }
    return false;
}

QString formatStatNumber(double value) {
    if (std::abs(value) < 1e-12)
        value = 0.0;
    return QString::number(value, 'g', 12);
}

QString distinctKeyForVariant(const QVariant &value) {
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        return QStringLiteral("bytes:") + QString::number(bytes.size()) + QLatin1Char(':') +
               QString::fromLatin1(bytes.left(kMaxDistinctKeyChars / 2).toHex());
    }
    QString text = value.toString();
    if (text.size() > kMaxDistinctKeyChars)
        text = text.left(kMaxDistinctKeyChars) + QLatin1Char('#') + QString::number(text.size());
    return text;
}

QString truncateUtf8Text(const QString &text, int maxBytes, bool &truncated) {
    if (maxBytes <= 0) {
        truncated = !text.isEmpty();
        return {};
    }
    const QByteArray utf8 = text.toUtf8();
    if (utf8.size() <= maxBytes) {
        truncated = false;
        return text;
    }
    truncated = true;
    int end = maxBytes;
    // Back up across UTF-8 continuation bytes (10xxxxxx) to avoid splitting a code point.
    while (end > 0 && (static_cast<unsigned char>(utf8.at(end)) & 0xC0) == 0x80)
        --end;
    return QString::fromUtf8(utf8.constData(), end);
}

QString formatHexDump(const QByteArray &bytes, int maxBytes, bool &truncated) {
    if (bytes.isEmpty()) {
        truncated = false;
        return QStringLiteral("<empty 0 B>");
    }
    const int limit = maxBytes > 0 ? qMin(bytes.size(), maxBytes) : 0;
    truncated = bytes.size() > limit;
    if (limit == 0)
        return {};

    QString out;
    out.reserve(limit * 4);
    for (int offset = 0; offset < limit; offset += 16) {
        if (offset > 0)
            out += QLatin1Char('\n');
        out += QStringLiteral("%1: ").arg(offset, 8, 16, QLatin1Char('0'));
        const int rowLen = qMin(16, limit - offset);
        QString ascii;
        ascii.reserve(rowLen);
        for (int i = 0; i < 16; ++i) {
            if (i == 8)
                out += QLatin1Char(' ');
            if (i < rowLen) {
                const unsigned char b = static_cast<unsigned char>(bytes.at(offset + i));
                out += QStringLiteral("%1 ").arg(b, 2, 16, QLatin1Char('0'));
                ascii += (b >= 32 && b <= 126) ? QChar(b) : QLatin1Char('.');
            } else {
                out += QStringLiteral("   ");
            }
        }
        out += QLatin1String(" |") + ascii + QLatin1Char('|');
    }
    return out;
}

QString detectImageFormat(const QByteArray &bytes) {
    static const char kPngMagic[] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1a', '\n'};
    if (bytes.size() >= 8 && bytes.startsWith(QByteArray(kPngMagic, 8)))
        return QStringLiteral("PNG");
    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes.at(0)) == 0xFF &&
        static_cast<unsigned char>(bytes.at(1)) == 0xD8 &&
        static_cast<unsigned char>(bytes.at(2)) == 0xFF) {
        return QStringLiteral("JPEG");
    }
    if (bytes.size() >= 6 &&
        (bytes.startsWith("GIF87a") || bytes.startsWith("GIF89a"))) {
        return QStringLiteral("GIF");
    }
    if (bytes.size() >= 12 &&
        bytes.startsWith("RIFF") &&
        bytes.mid(8, 4) == "WEBP") {
        return QStringLiteral("WebP");
    }
    const QByteArray lowerHead = bytes.left(1024).trimmed().toLower();
    if (lowerHead.startsWith("<svg") ||
        (lowerHead.startsWith("<?xml") && lowerHead.contains("<svg"))) {
        return QStringLiteral("SVG");
    }
    return {};
}

bool hasTimeColumnHint(const QString &hint) {
    if (hint.isEmpty())
        return false;
    const QString lower = hint.toLower();
    if (lower.contains(QLatin1String("time")) ||
        lower.contains(QLatin1String("date")) ||
        lower.contains(QLatin1String("epoch")) ||
        lower.contains(QLatin1String("created")) ||
        lower.contains(QLatin1String("updated")) ||
        lower.contains(QLatin1String("expire"))) {
        return true;
    }
    static const QRegularExpression tokenHint(
        QStringLiteral("(?:^|[_\\-.\\s])(at|ts)(?:$|[_\\-.\\s])"));
    if (tokenHint.match(lower).hasMatch())
        return true;
    // Also match camelCase suffixes like createdAt / eventTs
    static const QRegularExpression camelHint(
        QStringLiteral("[a-z0-9](At|Ts)(?:$|[A-Z0-9_])"));
    return camelHint.match(hint).hasMatch();
}

bool tryParseUnixTimestamp(const QVariant &value,
                           const QString &columnTypeHint,
                           qint64 &outRaw,
                           bool &outIsMillis) {
    if (isNullVariant(value))
        return false;
    const int type = value.userType();
    if (type == QMetaType::Bool || type == QMetaType::QByteArray ||
        type == QMetaType::QDate || type == QMetaType::QTime ||
        type == QMetaType::QDateTime) {
        return false;
    }

    qint64 candidate = 0;
    if (type == QMetaType::ULongLong) {
        const quint64 u = value.toULongLong();
        if (u > 9999999999999ULL)
            return false;
        candidate = static_cast<qint64>(u);
    } else if (isIntegerVariantType(type)) {
        candidate = value.toLongLong();
    } else if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = value.toDouble();
        if (!std::isfinite(d) || d < 0.0 || d > 9999999999999.0 || d != std::trunc(d))
            return false;
        candidate = static_cast<qint64>(d);
    } else {
        const QString text = value.toString().trimmed();
        if (text.size() < 9 || text.size() > 13)
            return false;
        for (const QChar ch : text) {
            if (!ch.isDigit())
                return false;
        }
        bool ok = false;
        candidate = text.toLongLong(&ok);
        if (!ok)
            return false;
    }

    const bool hasHint = hasTimeColumnHint(columnTypeHint);
    // Modern epoch range: 2001-09-09 (1000000000) .. 2100-01-01 (4102444800)
    if (candidate >= 1000000000000LL && candidate <= 4102444800000LL) {
        outRaw = candidate;
        outIsMillis = true;
        return true;
    }
    if (candidate >= 1000000000LL && candidate <= 4102444800LL) {
        outRaw = candidate;
        outIsMillis = false;
        return true;
    }
    if (hasHint) {
        if (candidate >= 100000000000LL && candidate <= 9999999999999LL) {
            outRaw = candidate;
            outIsMillis = true;
            return true;
        }
        if (candidate >= 100000000LL && candidate <= 9999999999LL) {
            outRaw = candidate;
            outIsMillis = false;
            return true;
        }
    }
    return false;
}

bool tryDetectWkt(const QString &trimmed, QString &geomType, QString &srid) {
    if (trimmed.size() < 6)
        return false;
    static const QRegularExpression wktPrefix(
        QStringLiteral("^(?:SRID\\s*=\\s*(\\d+)\\s*;\\s*)?"
                       "(POINT|LINESTRING|POLYGON|MULTIPOINT|MULTILINESTRING|"
                       "MULTIPOLYGON|GEOMETRYCOLLECTION|CIRCULARSTRING|"
                       "COMPOUNDCURVE|CURVEPOLYGON|MULTICURVE|MULTISURFACE|"
                       "TRIANGLE|POLYHEDRALSURFACE|TIN)"
                       "(?:\\s+(?:ZM|Z|M))?\\s*(\\(|EMPTY\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = wktPrefix.match(trimmed.left(160));
    if (!match.hasMatch())
        return false;
    const QString tailMarker = match.captured(3);
    if (tailMarker == QLatin1String("(")) {
        if (!trimmed.endsWith(QLatin1Char(')')))
            return false;
    } else {
        if (!trimmed.endsWith(QLatin1String("EMPTY"), Qt::CaseInsensitive))
            return false;
    }
    srid = match.captured(1);
    geomType = match.captured(2).toUpper();
    return true;
}

bool tryFormatXml(const QString &trimmed, int maxPreviewBytes, QString &formatted, bool &truncated) {
    if (!trimmed.startsWith(QLatin1Char('<')) || !trimmed.contains(QLatin1Char('>')))
        return false;
    if (trimmed.size() < 3)
        return false;
    const QChar second = trimmed.at(1);
    if (!(second.isLetter() || second == QLatin1Char('?') || second == QLatin1Char('!') || second == QLatin1Char('_')))
        return false;

    if (trimmed.toUtf8().size() <= kMaxStructuredParseBytes) {
        QXmlStreamReader reader(trimmed);
        QString out;
        QXmlStreamWriter writer(&out);
        writer.setAutoFormatting(true);
        writer.setAutoFormattingIndent(2);
        bool sawElement = false;
        bool rejected = false;
        while (!reader.atEnd()) {
            const auto token = reader.readNext();
            if (token == QXmlStreamReader::DTD || token == QXmlStreamReader::EntityReference) {
                rejected = true;
                break;
            }
            if (token == QXmlStreamReader::StartElement)
                sawElement = true;
            if (token == QXmlStreamReader::Characters && reader.isWhitespace())
                continue;
            if (!reader.hasError())
                writer.writeCurrentToken(reader);
            if (out.size() > qMax(maxPreviewBytes, 4096) * 2)
                break;
        }
        if (!rejected && !reader.hasError() && sawElement && !out.isEmpty()) {
            formatted = truncateUtf8Text(out.trimmed(), maxPreviewBytes, truncated);
            return true;
        }
    }

    // Lenient HTML fallback (without DTD/entity expansion) for unclosed HTML tags like <br>, <img>, <!DOCTYPE html>
    const QString lowerHead = trimmed.left(512).toLower();
    const bool looksHtml = lowerHead.startsWith(QLatin1String("<!doctype html")) ||
                           lowerHead.contains(QLatin1String("<html")) ||
                           lowerHead.contains(QLatin1String("<div")) ||
                           lowerHead.contains(QLatin1String("<span")) ||
                           lowerHead.contains(QLatin1String("<p>")) ||
                           lowerHead.contains(QLatin1String("<p ")) ||
                           lowerHead.contains(QLatin1String("<table")) ||
                           lowerHead.contains(QLatin1String("<body")) ||
                           trimmed.contains(QLatin1String("</"));
    if (!looksHtml)
        return false;

    static const QSet<QString> voidTags = {
        QStringLiteral("area"), QStringLiteral("base"), QStringLiteral("br"), QStringLiteral("col"),
        QStringLiteral("embed"), QStringLiteral("hr"), QStringLiteral("img"), QStringLiteral("input"),
        QStringLiteral("link"), QStringLiteral("meta"), QStringLiteral("param"), QStringLiteral("source"),
        QStringLiteral("track"), QStringLiteral("wbr")
    };
    QString out;
    int indent = 0;
    int pos = 0;
    const int len = trimmed.size();
    const int softCap = qMax(maxPreviewBytes, 4096) * 2;
    while (pos < len && out.size() < softCap) {
        if (trimmed.at(pos) == QLatin1Char('<')) {
            const int close = trimmed.indexOf(QLatin1Char('>'), pos);
            if (close < 0) {
                out += trimmed.mid(pos);
                break;
            }
            const QString tag = trimmed.mid(pos, close - pos + 1);
            const bool isEnd = tag.startsWith(QLatin1String("</"));
            const bool isSpecial = tag.startsWith(QLatin1String("<!")) || tag.startsWith(QLatin1String("<?"));
            const bool selfClosing = tag.endsWith(QLatin1String("/>"));
            QString tagName;
            int nameStart = isEnd ? 2 : 1;
            while (nameStart < tag.size() && (tag.at(nameStart).isLetterOrNumber() || tag.at(nameStart) == QLatin1Char('-'))) {
                tagName += tag.at(nameStart).toLower();
                ++nameStart;
            }
            if (isEnd && indent > 0)
                --indent;
            if (!out.isEmpty() && !out.endsWith(QLatin1Char('\n')))
                out += QLatin1Char('\n');
            out += QString(indent * 2, QLatin1Char(' ')) + tag + QLatin1Char('\n');
            if (!isEnd && !isSpecial && !selfClosing && !voidTags.contains(tagName))
                ++indent;
            pos = close + 1;
        } else {
            const int nextTag = trimmed.indexOf(QLatin1Char('<'), pos);
            const QString text = (nextTag < 0 ? trimmed.mid(pos) : trimmed.mid(pos, nextTag - pos)).trimmed();
            if (!text.isEmpty())
                out += QString(indent * 2, QLatin1Char(' ')) + text + QLatin1Char('\n');
            pos = nextTag < 0 ? len : nextTag;
        }
    }
    formatted = truncateUtf8Text(out.trimmed(), maxPreviewBytes, truncated);
    return true;
}

QString formatStringSqlLiteral(QString text, DatabaseKind dialect) {
    if (isMySqlFamily(dialect) || dialect == DatabaseKind::ClickHouse)
        text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + text + QLatin1Char('\'');
}

QString formatValueSqlLiteral(const QVariant &value, DatabaseKind dialect) {
    if (isNullVariant(value))
        return QStringLiteral("NULL");
    const int type = value.userType();
    if (type == QMetaType::Bool) {
        if (dialect == DatabaseKind::SQLServer || usesOracleSql(dialect))
            return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    }
    if (type == QMetaType::ULongLong)
        return QString::number(value.toULongLong());
    if (isIntegerVariantType(type))
        return QString::number(value.toLongLong());
    if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = value.toDouble();
        if (std::isfinite(d)) {
            if (dialect == DatabaseKind::ClickHouse && type == QMetaType::Float)
                return QStringLiteral("toFloat32(%1)").arg(QString::number(value.toFloat(), 'g', 9));
            return QString::number(d, 'g', 17);
        }
        return formatStringSqlLiteral(value.toString(), dialect);
    }
    if (type == QMetaType::QByteArray) {
        const QByteArray hex = value.toByteArray().toHex();
        if (dialect == DatabaseKind::SQLServer)
            return QStringLiteral("0x") + QString::fromLatin1(hex);
        if (usesPostgresCompatibleSql(dialect) || isDistributedPostgres(dialect))
            return QStringLiteral("'\\x") + QString::fromLatin1(hex) + QLatin1Char('\'');
        if (isFileDatabase(dialect) || isMySqlFamily(dialect))
            return QStringLiteral("X'") + QString::fromLatin1(hex) + QLatin1Char('\'');
        return QLatin1Char('\'') + QString::fromLatin1(hex) + QLatin1Char('\'');
    }
    if (type == QMetaType::QDateTime)
        return formatStringSqlLiteral(value.toDateTime().toString(Qt::ISODate), dialect);
    if (type == QMetaType::QDate)
        return formatStringSqlLiteral(value.toDate().toString(Qt::ISODate), dialect);
    if (type == QMetaType::QTime)
        return formatStringSqlLiteral(value.toTime().toString(Qt::ISODate), dialect);
    return formatStringSqlLiteral(value.toString(), dialect);
}

} // namespace

SelectionSummary computeSelectionSummary(const QVector<QVariant> &values, int maxCells) {
    SelectionSummary summary;
    const int effectiveMax = qMax(0, maxCells);
    const int limit = qMin(values.size(), effectiveMax);
    summary.truncated = values.size() > effectiveMax;
    summary.totalCells = limit;

    if (limit == 0) {
        summary.formattedStatus = QStringLiteral("选中 0 格");
        return summary;
    }

    QSet<QString> distinct;
    distinct.reserve(qMin(limit, 1024));
    bool distinctCapped = false;
    double kahanC = 0.0;

    for (int i = 0; i < limit; ++i) {
        const QVariant &v = values.at(i);
        if (isNullVariant(v))
            continue;

        ++summary.nonNullCells;

        if (!distinctCapped) {
            distinct.insert(distinctKeyForVariant(v));
            if (distinct.size() >= kMaxTrackedDistinctValues)
                distinctCapped = true;
        }

        double num = 0.0;
        if (tryParseNumber(v, num)) {
            if (!summary.hasNumeric) {
                summary.hasNumeric = true;
                summary.minValue = num;
                summary.maxValue = num;
            } else {
                if (num < summary.minValue)
                    summary.minValue = num;
                if (num > summary.maxValue)
                    summary.maxValue = num;
            }
            const double y = num - kahanC;
            const double t = summary.sum + y;
            kahanC = (t - summary.sum) - y;
            summary.sum = t;
            ++summary.numericCount;
        }
    }

    summary.distinctValues = distinct.size();
    if (summary.numericCount > 0)
        summary.average = summary.sum / static_cast<double>(summary.numericCount);

    QStringList parts;
    parts << quesail::trText(QStringLiteral("选中 %1 格")).arg(summary.totalCells)
          << quesail::trText(QStringLiteral("非空 %1")).arg(summary.nonNullCells);
    if (summary.hasNumeric) {
        parts << quesail::trText(QStringLiteral("求和 %1")).arg(formatStatNumber(summary.sum))
              << quesail::trText(QStringLiteral("均值 %1")).arg(formatStatNumber(summary.average))
              << quesail::trText(QStringLiteral("最小 %1")).arg(formatStatNumber(summary.minValue))
              << quesail::trText(QStringLiteral("最大 %1")).arg(formatStatNumber(summary.maxValue));
    }
    parts << (distinctCapped
                  ? quesail::trText(QStringLiteral("去重 %1+")).arg(summary.distinctValues)
                  : quesail::trText(QStringLiteral("去重 %1")).arg(summary.distinctValues));
    if (summary.truncated)
        parts << QStringLiteral("已截断");

    summary.formattedStatus = parts.join(QStringLiteral(" · "));
    return summary;
}

CellInspection inspectCellValue(const QVariant &value,
                                const QString &columnTypeHint,
                                int maxPreviewBytes) {
    CellInspection out;
    const int previewLimit = qMax(0, maxPreviewBytes);

    if (isNullVariant(value)) {
        out.kind = CellContentKind::Null;
        out.kindLabel = QStringLiteral("NULL");
        out.formattedText = QStringLiteral("NULL");
        out.summary = QStringLiteral("空值");
        out.extraMeta = columnTypeHint;
        return out;
    }

    const int type = value.userType();
    if (type == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        const QString imgFormat = detectImageFormat(bytes);
        if (!imgFormat.isEmpty()) {
            out.kind = CellContentKind::ImageBytes;
            out.kindLabel = quesail::trText(QStringLiteral("图片 (%1)")).arg(imgFormat);
            out.summary = quesail::trText(QStringLiteral("图片字节 · %1 B")).arg(bytes.size());
            out.extraMeta = columnTypeHint.isEmpty()
                                ? QStringLiteral("%1 · %2 B").arg(imgFormat).arg(bytes.size())
                                : QStringLiteral("%1 · %2 B · %3").arg(imgFormat).arg(bytes.size()).arg(columnTypeHint);
            if (imgFormat == QLatin1String("SVG")) {
                out.formattedText = truncateUtf8Text(QString::fromUtf8(bytes), previewLimit, out.truncated);
            } else {
                out.formattedText = formatHexDump(bytes, qMin(previewLimit, kMaxImageHexPreviewBytes), out.truncated);
            }
            return out;
        }

        const auto decompressed = decompressBlobPayload(bytes, qMax(65536, previewLimit));
        if (decompressed.decompressed && !decompressed.data.isEmpty()) {
            const QString prefixMeta = quesail::trText(QStringLiteral("%1 解压 (%2 B → %3 B%4)"))
                                           .arg(decompressed.algorithm)
                                           .arg(bytes.size())
                                           .arg(decompressed.data.size())
                                           .arg(decompressed.truncated ? QStringLiteral("·已截断") : QString());
            QJsonParseError jsonErr;
            const auto doc = QJsonDocument::fromJson(decompressed.data, &jsonErr);
            if (jsonErr.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
                out.kind = CellContentKind::Json;
                out.kindLabel = QStringLiteral("%1 / JSON").arg(decompressed.algorithm);
                out.formattedText = truncateUtf8Text(QString::fromUtf8(doc.toJson(QJsonDocument::Indented)),
                                                     previewLimit, out.truncated);
                out.truncated = out.truncated || decompressed.truncated;
                out.summary = QStringLiteral("%1 · %2 B JSON").arg(decompressed.algorithm).arg(decompressed.data.size());
                out.extraMeta = columnTypeHint.isEmpty()
                                    ? prefixMeta
                                    : QStringLiteral("%1 · %2").arg(prefixMeta, columnTypeHint);
                return out;
            }
            out.kind = CellContentKind::Plain;
            out.kindLabel = quesail::trText(QStringLiteral("%1 解压文本")).arg(decompressed.algorithm);
            out.formattedText = truncateUtf8Text(QString::fromUtf8(decompressed.data), previewLimit, out.truncated);
            out.truncated = out.truncated || decompressed.truncated;
            out.summary = prefixMeta;
            out.extraMeta = columnTypeHint.isEmpty()
                                ? prefixMeta
                                : QStringLiteral("%1 · %2").arg(prefixMeta, columnTypeHint);
            return out;
        }

        out.kind = CellContentKind::HexBinary;
        out.kindLabel = QStringLiteral("二进制");
        out.summary = quesail::trText(QStringLiteral("二进制 · %1 B")).arg(bytes.size());
        out.extraMeta = columnTypeHint.isEmpty()
                            ? QStringLiteral("%1 B").arg(bytes.size())
                            : QStringLiteral("%1 B · %2").arg(bytes.size()).arg(columnTypeHint);
        out.formattedText = formatHexDump(bytes, previewLimit, out.truncated);
        return out;
    }

    if (type == QMetaType::QDateTime || type == QMetaType::QDate || type == QMetaType::QTime) {
        out.kind = CellContentKind::Plain;
        out.kindLabel = QStringLiteral("日期时间");
        const QString iso = type == QMetaType::QDateTime ? value.toDateTime().toString(Qt::ISODate)
                          : type == QMetaType::QDate     ? value.toDate().toString(Qt::ISODate)
                                                         : value.toTime().toString(Qt::ISODate);
        out.formattedText = truncateUtf8Text(iso, previewLimit, out.truncated);
        out.summary = iso;
        out.extraMeta = columnTypeHint;
        return out;
    }

    qint64 rawEpoch = 0;
    bool isMillis = false;
    if (tryParseUnixTimestamp(value, columnTypeHint, rawEpoch, isMillis)) {
        const qint64 ms = isMillis ? rawEpoch : rawEpoch * 1000LL;
        const QDateTime utc = QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc());
        const QDateTime local = utc.toLocalTime();
        const Qt::DateFormat isoFmt = isMillis ? Qt::ISODateWithMs : Qt::ISODate;

        out.kind = CellContentKind::UnixTimestamp;
        out.kindLabel = QStringLiteral("时间戳");
        const QString fullText = quesail::trText(QStringLiteral("原始值: %1 (%2)\n本地时间: %3\nUTC 时间: %4"))
                                     .arg(rawEpoch)
                                     .arg(isMillis ? QStringLiteral("毫秒") : QStringLiteral("秒"))
                                     .arg(local.toString(isoFmt), utc.toString(isoFmt));
        out.formattedText = truncateUtf8Text(fullText, previewLimit, out.truncated);
        out.summary = local.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        const QString unitLabel = isMillis ? QStringLiteral("Unix 毫秒时间戳 (13位)")
                                           : QStringLiteral("Unix 秒时间戳 (10位)");
        out.extraMeta = columnTypeHint.isEmpty()
                            ? unitLabel
                            : QStringLiteral("%1 · %2").arg(unitLabel, columnTypeHint);
        return out;
    }

    const QString text = value.toString();
    const QString trimmed = text.trimmed();

    QString geomType;
    QString srid;
    if (tryDetectWkt(trimmed, geomType, srid)) {
        out.kind = CellContentKind::GeometryWkt;
        out.kindLabel = QStringLiteral("WKT 几何");
        out.formattedText = truncateUtf8Text(trimmed, previewLimit, out.truncated);
        out.summary = srid.isEmpty()
                          ? QStringLiteral("WKT · %1").arg(geomType)
                          : QStringLiteral("WKT · %1 (SRID %2)").arg(geomType, srid);
        out.extraMeta = quesail::trText(QStringLiteral("%1 · %2 字符")).arg(geomType).arg(trimmed.size());
        if (!columnTypeHint.isEmpty())
            out.extraMeta += QStringLiteral(" · %1").arg(columnTypeHint);
        return out;
    }

    if ((trimmed.startsWith(QLatin1Char('{')) && trimmed.endsWith(QLatin1Char('}'))) ||
        (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']')))) {
        const QByteArray utf8 = trimmed.toUtf8();
        if (utf8.size() <= kMaxStructuredParseBytes) {
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(utf8, &err);
            if (err.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
                out.kind = CellContentKind::Json;
                out.kindLabel = QStringLiteral("JSON");
                const QString pretty = QString::fromUtf8(doc.toJson(QJsonDocument::Indented)).trimmed();
                out.formattedText = truncateUtf8Text(pretty, previewLimit, out.truncated);
                out.summary = doc.isObject()
                                  ? quesail::trText(QStringLiteral("JSON 对象 · %1 个键")).arg(doc.object().size())
                                  : quesail::trText(QStringLiteral("JSON 数组 · %1 项")).arg(doc.array().size());
                out.extraMeta = columnTypeHint.isEmpty()
                                    ? QStringLiteral("%1 B").arg(utf8.size())
                                    : QStringLiteral("%1 B · %2").arg(utf8.size()).arg(columnTypeHint);
                return out;
            }
        }
    }

    QString xmlFormatted;
    bool xmlTruncated = false;
    if (tryFormatXml(trimmed, previewLimit, xmlFormatted, xmlTruncated)) {
        out.kind = CellContentKind::XmlHtml;
        out.kindLabel = QStringLiteral("XML/HTML");
        out.formattedText = xmlFormatted;
        out.truncated = xmlTruncated;
        out.summary = quesail::trText(QStringLiteral("XML/HTML · %1 字符")).arg(trimmed.size());
        out.extraMeta = columnTypeHint.isEmpty()
                            ? quesail::trText(QStringLiteral("%1 字符")).arg(trimmed.size())
                            : quesail::trText(QStringLiteral("%1 字符 · %2")).arg(trimmed.size()).arg(columnTypeHint);
        return out;
    }

    out.kind = CellContentKind::Plain;
    if (type == QMetaType::Bool)
        out.kindLabel = QStringLiteral("布尔");
    else if (isNumericVariantType(type))
        out.kindLabel = QStringLiteral("数值");
    else
        out.kindLabel = QStringLiteral("文本");

    out.formattedText = truncateUtf8Text(text, previewLimit, out.truncated);
    QString singleLine = text;
    singleLine.replace(QLatin1Char('\r'), QLatin1Char(' '));
    singleLine.replace(QLatin1Char('\n'), QLatin1Char(' '));
    singleLine = singleLine.trimmed();
    if (singleLine.size() > 64)
        out.summary = quesail::trText(QStringLiteral("%1 · %2 字符")).arg(out.kindLabel).arg(text.size());
    else if (singleLine.isEmpty())
        out.summary = QStringLiteral("空字符串");
    else
        out.summary = singleLine;

    out.extraMeta = columnTypeHint.isEmpty()
                        ? quesail::trText(QStringLiteral("%1 字符")).arg(text.size())
                        : quesail::trText(QStringLiteral("%1 字符 · %2")).arg(text.size()).arg(columnTypeHint);
    return out;
}

QString buildQuickFilterSql(const QString &columnName,
                            const QVariant &value,
                            QuickFilterOp op,
                            DatabaseKind dialect,
                            IdentifierQuoting quoting) {
    const QString col = quoteIdentifier(columnName, dialect, quoting);
    if (op == QuickFilterOp::IsNull)
        return col + QStringLiteral(" IS NULL");
    if (op == QuickFilterOp::IsNotNull)
        return col + QStringLiteral(" IS NOT NULL");

    if (isNullVariant(value)) {
        if (op == QuickFilterOp::NotEquals)
            return col + QStringLiteral(" IS NOT NULL");
        return col + QStringLiteral(" IS NULL");
    }

    if (op == QuickFilterOp::Contains) {
        QString text = value.toString();
        if (isMySqlFamily(dialect) || dialect == DatabaseKind::ClickHouse)
            text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        text.replace(QLatin1Char('\''), QStringLiteral("''"));
        const QString target = (usesPostgresCompatibleSql(dialect) || isDistributedPostgres(dialect)) &&
                               value.userType() != QMetaType::QString
                                   ? QStringLiteral("CAST(%1 AS TEXT)").arg(col)
                                   : col;
        return target + QStringLiteral(" LIKE '%") + text + QStringLiteral("%'");
    }

    const QString literal = formatValueSqlLiteral(value, dialect);
    if (op == QuickFilterOp::NotEquals)
        return col + QStringLiteral(" <> ") + literal;
    return col + QStringLiteral(" = ") + literal;
}

ValueFrequencyResult computeValueFrequencies(const QVector<QVariant> &values,
                                             int maxRows,
                                             int maxDistinct) {
    ValueFrequencyResult out;
    const int rowCap = qMax(0, maxRows);
    const int distinctCap = qMax(1, maxDistinct);
    const int countLimit = qMin(values.size(), rowCap);
    out.truncated = values.size() > rowCap;
    out.totalRows = countLimit;
    if (countLimit == 0)
        return out;

    QHash<QString, int> bucketIndex;
    bucketIndex.reserve(qMin(countLimit, 1024));
    for (int i = 0; i < countLimit; ++i) {
        const QVariant &v = values.at(i);
        const bool nullVal = isNullVariant(v);
        const QString display = nullVal
            ? QStringLiteral("(NULL)")
            : (v.userType() == QMetaType::QByteArray
                   ? QStringLiteral("0x") + QString::fromLatin1(v.toByteArray().left(kMaxDistinctKeyChars / 2).toHex())
                   : v.toString());
        const QString key = nullVal ? QStringLiteral("\x01__NULL__") : QStringLiteral("v:") + distinctKeyForVariant(v);
        auto it = bucketIndex.constFind(key);
        if (it != bucketIndex.cend()) {
            out.entries[it.value()].count += 1;
            continue;
        }
        if (out.entries.size() >= distinctCap) {
            out.truncated = true;
            continue;
        }
        bucketIndex.insert(key, out.entries.size());
        ValueFrequencyEntry entry;
        entry.displayValue = display;
        entry.isNull = nullVal;
        entry.count = 1;
        out.entries.push_back(std::move(entry));
    }
    out.distinctCount = out.entries.size();
    for (auto &entry : out.entries) {
        entry.percent = (static_cast<double>(entry.count) * 100.0) / static_cast<double>(out.totalRows);
    }
    sortValueFrequencies(out.entries, ValueFrequencySort::CountDesc);
    return out;
}

void sortValueFrequencies(QVector<ValueFrequencyEntry> &entries, ValueFrequencySort sort) {
    const auto parseDouble = [](const ValueFrequencyEntry &e, double &num) {
        if (e.isNull)
            return false;
        bool ok = false;
        const double parsed = QLocale::c().toDouble(e.displayValue.trimmed(), &ok);
        if (ok && std::isfinite(parsed)) {
            num = parsed;
            return true;
        }
        return false;
    };
    const auto compareValueAsc = [&](const ValueFrequencyEntry &a, const ValueFrequencyEntry &b) {
        if (a.isNull != b.isNull)
            return a.isNull;
        double da = 0.0, db = 0.0;
        if (parseDouble(a, da) && parseDouble(b, db) && da != db)
            return da < db;
        const int cmp = QString::compare(a.displayValue, b.displayValue, Qt::CaseInsensitive);
        if (cmp != 0)
            return cmp < 0;
        return a.displayValue < b.displayValue;
    };

    std::stable_sort(entries.begin(), entries.end(), [&](const ValueFrequencyEntry &a, const ValueFrequencyEntry &b) {
        switch (sort) {
        case ValueFrequencySort::CountDesc:
            if (a.count != b.count)
                return a.count > b.count;
            return compareValueAsc(a, b);
        case ValueFrequencySort::CountAsc:
            if (a.count != b.count)
                return a.count < b.count;
            return compareValueAsc(a, b);
        case ValueFrequencySort::ValueAsc:
            if (a.displayValue != b.displayValue || a.isNull != b.isNull)
                return compareValueAsc(a, b);
            return a.count > b.count;
        case ValueFrequencySort::ValueDesc:
            if (a.isNull != b.isNull)
                return !a.isNull;
            if (a.displayValue != b.displayValue)
                return compareValueAsc(b, a);
            return a.count > b.count;
        }
        return false;
    });
}

ColumnProfileSummary computeColumnProfile(const QueryResult &result,
                                          int columnIndex,
                                          int topLimit,
                                          int maxRows) {
    ColumnProfileSummary profile;
    if (columnIndex < 0 || columnIndex >= result.columns.size())
        return profile;
    profile.columnName = result.columns.at(columnIndex);
    const int rowCap = qBound(1, maxRows, 100000);
    const int sampledRows = qMin(result.rows.size(), rowCap);
    profile.truncated = result.rows.size() > rowCap;

    QVector<QVariant> colValues;
    colValues.reserve(sampledRows);
    QVector<double> numericVals;
    bool hasTextBounds = false;

    for (int r = 0; r < sampledRows; ++r) {
        const auto &row = result.rows.at(r);
        const QVariant v = columnIndex < row.size() ? row.at(columnIndex) : QVariant{};
        colValues.push_back(v);
        if (!v.isValid() || v.isNull())
            continue;
        const QString text = v.toString();
        if (!hasTextBounds) {
            profile.minText = text;
            profile.maxText = text;
            hasTextBounds = true;
        } else {
            if (text < profile.minText)
                profile.minText = text;
            if (text > profile.maxText)
                profile.maxText = text;
        }
        double num = 0.0;
        if (v.userType() == QMetaType::Bool)
            continue;
        bool ok = false;
        if (v.userType() == QMetaType::Int || v.userType() == QMetaType::UInt ||
            v.userType() == QMetaType::LongLong || v.userType() == QMetaType::ULongLong ||
            v.userType() == QMetaType::Double || v.userType() == QMetaType::Float) {
            num = v.toDouble(&ok);
        } else if (!text.trimmed().isEmpty()) {
            num = QLocale::c().toDouble(text.trimmed(), &ok);
        }
        if (ok && std::isfinite(num))
            numericVals.push_back(num);
    }

    const auto summary = computeSelectionSummary(colValues, rowCap);
    const auto freq = computeValueFrequencies(colValues, rowCap, 10000);
    profile.totalRows = summary.totalCells;
    profile.nonNullCount = summary.nonNullCells;
    profile.nullCount = qMax<qint64>(0, profile.totalRows - profile.nonNullCount);
    if (profile.totalRows > 0) {
        profile.fillRatePercent = (static_cast<double>(profile.nonNullCount) * 100.0) / static_cast<double>(profile.totalRows);
        profile.nullRatePercent = 100.0 - profile.fillRatePercent;
    }
    profile.distinctCount = summary.distinctValues;
    if (profile.nonNullCount > 0) {
        profile.cardinalityPercent =
            (static_cast<double>(profile.distinctCount) * 100.0) / static_cast<double>(profile.nonNullCount);
    }
    profile.numericCount = summary.numericCount;
    profile.sum = summary.sum;
    profile.average = summary.average;
    profile.hasNumeric = summary.hasNumeric;
    if (!numericVals.isEmpty()) {
        std::sort(numericVals.begin(), numericVals.end());
        const int mid = numericVals.size() / 2;
        profile.median = (numericVals.size() % 2 == 1)
            ? numericVals.at(mid)
            : 0.5 * (numericVals.at(mid - 1) + numericVals.at(mid));
    }
    profile.truncated = profile.truncated || summary.truncated || freq.truncated;
    const int cappedTop = qBound(1, topLimit, 50);
    for (int i = 0; i < freq.entries.size() && i < cappedTop; ++i)
        profile.topValues.push_back(freq.entries.at(i));
    return profile;
}

BlobDecompressionResult decompressBlobPayload(const QByteArray &raw, int maxOutputBytes) {
    BlobDecompressionResult result;
    const int cap = qBound(1024, maxOutputBytes, 16 * 1024 * 1024);
    if (raw.size() < 2)
        return result;

    const unsigned char b0 = static_cast<unsigned char>(raw.at(0));
    const unsigned char b1 = static_cast<unsigned char>(raw.at(1));
    const bool isGzip = (b0 == 0x1Fu && b1 == 0x8Bu);
    const bool isZlib = (b0 == 0x78u && (b1 == 0x01u || b1 == 0x5Eu || b1 == 0x9Cu || b1 == 0xDAu));
    if (!isGzip && !isZlib)
        return result;

    result.algorithm = isGzip ? QStringLiteral("GZIP") : QStringLiteral("ZLIB");
#if __has_include(<zlib.h>)
    z_stream zs{};
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(raw.constData()));
    zs.avail_in = static_cast<uInt>(raw.size());
    if (inflateInit2(&zs, 15 + 32) != Z_OK) {
        result.error = quesail::trText(QStringLiteral("无法初始化 %1 解压器")).arg(result.algorithm);
        return result;
    }
    const auto endGuard = qScopeGuard([&] { inflateEnd(&zs); });

    QByteArray out;
    char chunk[16384];
    int status = Z_OK;
    while (status == Z_OK) {
        zs.next_out = reinterpret_cast<Bytef *>(chunk);
        zs.avail_out = static_cast<uInt>(sizeof(chunk));
        status = inflate(&zs, Z_NO_FLUSH);
        const int produced = int(sizeof(chunk)) - int(zs.avail_out);
        if (produced > 0) {
            const int remaining = cap - out.size();
            if (produced > remaining) {
                if (remaining > 0)
                    out.append(chunk, remaining);
                result.truncated = true;
                break;
            }
            out.append(chunk, produced);
        }
        if (status == Z_STREAM_END)
            break;
        if (status != Z_OK) {
            result.error = quesail::trText(QStringLiteral("%1 数据流损坏或不受支持")).arg(result.algorithm);
            return result;
        }
    }
    if (!out.isEmpty() || status == Z_STREAM_END) {
        result.decompressed = true;
        result.data = std::move(out);
    }
#else
    result.error = quesail::trText(QStringLiteral("当前构建未启用 ZLIB，无法解压 %1 数据")).arg(result.algorithm);
#endif
    return result;
}

QString decodeBase64IfPrintableUtf8(const QByteArray &raw, bool *decodedOut) {
    if (decodedOut)
        *decodedOut = false;
    const QByteArray trimmed = raw.trimmed();
    if (trimmed.isEmpty() || (trimmed.size() % 4) != 0)
        return {};
    static const QRegularExpression base64Re(QStringLiteral("\\A[A-Za-z0-9+/]+={0,2}\\z"));
    if (!base64Re.match(QString::fromLatin1(trimmed)).hasMatch())
        return {};
    const QByteArray decoded = QByteArray::fromBase64(trimmed, QByteArray::AbortOnBase64DecodingErrors);
    if (decoded.isEmpty())
        return {};

    // Reject control bytes other than standard whitespace (\t, \n, \r)
    for (const unsigned char ch : decoded) {
        if (ch < 0x20u && ch != '\t' && ch != '\n' && ch != '\r')
            return {};
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString text = utf8.decode(decoded);
    if (utf8.hasError())
        return {};
#else
    const QString text = QString::fromUtf8(decoded);
    if (text.toUtf8() != decoded)
        return {};
#endif
    if (decodedOut)
        *decodedOut = true;
    return text;
}

MultiResultSummary summarizeMultiResultBatch(const QVector<QueryResult> &frames) {
    MultiResultSummary summary;
    summary.totalFrames = frames.size();
    for (int i = 0; i < frames.size(); ++i) {
        const auto &frame = frames.at(i);
        if (!frame.error.trimmed().isEmpty())
            ++summary.errorFrames;
        if (frame.affectedRows > 0)
            summary.totalAffectedRows += frame.affectedRows;
        summary.totalReturnedRows += frame.rows.size();
        if (!frame.columns.isEmpty()) {
            ++summary.tabularFrames;
            summary.tabularIndices.push_back(i);
        }
    }
    return summary;
}

QString formatMultiResultTabTitle(int index, const QueryResult &result, int maxLabelChars) {
    const int oneBased = qMax(0, index) + 1;
    const QString customTitle = result.title.trimmed();
    QString body;
    if (!result.error.trimmed().isEmpty()) {
        body = customTitle.isEmpty()
            ? QStringLiteral("Error")
            : QStringLiteral("%1 (Error)").arg(customTitle);
    } else if (!result.columns.isEmpty()) {
        const QString countStr = QString::number(result.rows.size()) +
                                 (result.truncated ? QStringLiteral("+") : QString());
        const QString base = customTitle.isEmpty() ? QStringLiteral("Result") : customTitle;
        body = QStringLiteral("%1 (%2 rows)").arg(base, countStr);
    } else {
        const QString base = customTitle.isEmpty() ? QStringLiteral("OK") : customTitle;
        body = QStringLiteral("%1 (%2 affected)").arg(base, QString::number(result.affectedRows));
    }
    QString title = QStringLiteral("[%1] %2").arg(QString::number(oneBased), body);
    const int limit = qBound(12, maxLabelChars, 256);
    if (title.size() > limit) {
        title = title.left(limit - 3) + QStringLiteral("...");
    }
    return title;
}

namespace {

struct DecimalNumberParts {
    bool valid = false;
    bool negative = false;
    QString intDigits;
    QString fracDigits;
};

DecimalNumberParts parsePlainDecimal(const QString &raw) {
    DecimalNumberParts out;
    QString s = raw.trimmed();
    if (s.isEmpty())
        return out;
    if (s.startsWith(QLatin1Char('-'))) {
        out.negative = true;
        s.remove(0, 1);
    } else if (s.startsWith(QLatin1Char('+'))) {
        s.remove(0, 1);
    }
    if (s.isEmpty())
        return out;

    const int dotIdx = s.indexOf(QLatin1Char('.'));
    QString intPart = dotIdx >= 0 ? s.left(dotIdx) : s;
    QString fracPart = dotIdx >= 0 ? s.mid(dotIdx + 1) : QString();
    if (intPart.isEmpty() && fracPart.isEmpty())
        return out;
    auto allDigits = [](const QString &str) {
        for (const QChar ch : str) {
            if (!ch.isDigit())
                return false;
        }
        return true;
    };
    if (!allDigits(intPart) || !allDigits(fracPart))
        return out;

    int nz = 0;
    while (nz < intPart.size() && intPart.at(nz) == QLatin1Char('0'))
        ++nz;
    intPart = intPart.mid(nz);
    if (intPart.isEmpty())
        intPart = QStringLiteral("0");

    while (fracPart.endsWith(QLatin1Char('0')))
        fracPart.chop(1);

    if (intPart == QLatin1String("0") && fracPart.isEmpty())
        out.negative = false;

    out.intDigits = intPart;
    out.fracDigits = fracPart;
    out.valid = true;
    return out;
}

int compareAbsDecimalParts(const DecimalNumberParts &a, const DecimalNumberParts &b) {
    if (a.intDigits.size() != b.intDigits.size())
        return a.intDigits.size() < b.intDigits.size() ? -1 : 1;
    const int intCmp = QString::compare(a.intDigits, b.intDigits, Qt::CaseSensitive);
    if (intCmp != 0)
        return intCmp < 0 ? -1 : 1;
    const int maxFrac = qMax(a.fracDigits.size(), b.fracDigits.size());
    for (int i = 0; i < maxFrac; ++i) {
        const QChar ca = i < a.fracDigits.size() ? a.fracDigits.at(i) : QLatin1Char('0');
        const QChar cb = i < b.fracDigits.size() ? b.fracDigits.at(i) : QLatin1Char('0');
        if (ca != cb)
            return ca < cb ? -1 : 1;
    }
    return 0;
}

bool isNumericColumnTypeHint(const QString &hint) {
    static const QRegularExpression numTypeRe(
        QStringLiteral("\\b(?:NUMBER|NUMERIC|DECIMAL|DEC|INT|INTEGER|BIGINT|SMALLINT|TINYINT|"
                       "FLOAT|DOUBLE|REAL|MONEY|SMALLMONEY|BINARY_DOUBLE|BINARY_FLOAT)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return numTypeRe.match(hint).hasMatch();
}

bool isVariantNumeric(const QVariant &v) {
    const int t = v.userType();
    return t == QMetaType::Int || t == QMetaType::UInt ||
           t == QMetaType::LongLong || t == QMetaType::ULongLong ||
           t == QMetaType::Double || t == QMetaType::Float ||
           t == QMetaType::Short || t == QMetaType::UShort;
}

} // namespace

int compareGridSortValues(const QVariant &lhs,
                          const QVariant &rhs,
                          const QString &columnTypeHint,
                          bool nullsLast) {
    const bool lNull = isNullVariant(lhs);
    const bool rNull = isNullVariant(rhs);
    if (lNull && rNull)
        return 0;
    if (lNull != rNull) {
        if (lNull)
            return nullsLast ? 1 : -1;
        return nullsLast ? -1 : 1;
    }

    const QString lText = lhs.toString().trimmed();
    const QString rText = rhs.toString().trimmed();
    const DecimalNumberParts lDec = parsePlainDecimal(lText);
    const DecimalNumberParts rDec = parsePlainDecimal(rText);
    const bool bothNumericVariants = isVariantNumeric(lhs) && isVariantNumeric(rhs);
    const bool preferNumeric = bothNumericVariants || isNumericColumnTypeHint(columnTypeHint);

    if (preferNumeric && lDec.valid && rDec.valid) {
        if (lDec.negative != rDec.negative)
            return lDec.negative ? -1 : 1;
        const int mag = compareAbsDecimalParts(lDec, rDec);
        return lDec.negative ? -mag : mag;
    }

    if (bothNumericVariants || preferNumeric) {
        bool okL = false, okR = false;
        const double dl = lhs.toDouble(&okL);
        const double dr = rhs.toDouble(&okR);
        if (okL && okR && std::isfinite(dl) && std::isfinite(dr)) {
            if (dl < dr) return -1;
            if (dl > dr) return 1;
            return 0;
        }
    }

    const QDateTime dtL = QDateTime::fromString(lText, Qt::ISODateWithMs);
    const QDateTime dtR = QDateTime::fromString(rText, Qt::ISODateWithMs);
    if (dtL.isValid() && dtR.isValid()) {
        if (dtL < dtR) return -1;
        if (dtL > dtR) return 1;
        return 0;
    }

    const int ci = QString::compare(lhs.toString(), rhs.toString(), Qt::CaseInsensitive);
    if (ci != 0)
        return ci < 0 ? -1 : 1;
    const int cs = QString::compare(lhs.toString(), rhs.toString(), Qt::CaseSensitive);
    return cs < 0 ? -1 : (cs > 0 ? 1 : 0);
}

QString formatDmlExecutionMessage(const QString &statementVerb, const QueryResult &result) {
    const QString verb = statementVerb.trimmed().isEmpty()
        ? QStringLiteral("SQL")
        : statementVerb.trimmed().toUpper();
    if (result.cancelled)
        return QStringLiteral("%1 cancelled (%2 ms)").arg(verb).arg(result.elapsedMs);
    const QString err = result.error.trimmed();
    if (!err.isEmpty())
        return QStringLiteral("%1 failed (%2 ms): %3").arg(verb).arg(result.elapsedMs).arg(err);
    if (!result.columns.isEmpty())
        return QStringLiteral("%1 returned %2 row(s) (%3 ms)").arg(verb).arg(result.rows.size()).arg(result.elapsedMs);
    return QStringLiteral("%1 OK, %2 row(s) affected (%3 ms)").arg(verb).arg(result.affectedRows).arg(result.elapsedMs);
}

TimestampPreview formatUnixTimestampPreview(const QVariant &value) {
    TimestampPreview preview;
    if (isNullVariant(value))
        return preview;

    bool ok = false;
    qint64 raw = 0;
    const int typeId = value.userType();
    if (typeId == QMetaType::Int || typeId == QMetaType::LongLong ||
        typeId == QMetaType::UInt || typeId == QMetaType::ULongLong) {
        raw = value.toLongLong(&ok);
    } else {
        const QString s = value.toString().trimmed();
        static const QRegularExpression intRe(QStringLiteral("\\A-?\\d+\\z"));
        if (intRe.match(s).hasMatch())
            raw = s.toLongLong(&ok);
    }
    if (!ok)
        return preview;

    const quint64 absVal = raw < 0 ? static_cast<quint64>(-(raw + 1)) + 1ULL : static_cast<quint64>(raw);
    qint64 ms = 0;
    if (absVal >= 100000000ULL && absVal <= 99999999999ULL) {
        preview.unitLabel = QStringLiteral("seconds");
        ms = raw * 1000LL;
    } else if (absVal >= 100000000000ULL && absVal <= 99999999999999ULL) {
        preview.unitLabel = QStringLiteral("milliseconds");
        ms = raw;
    } else if (absVal >= 100000000000000ULL && absVal <= 99999999999999999ULL) {
        preview.unitLabel = QStringLiteral("microseconds");
        ms = raw / 1000LL;
    } else if (absVal >= 100000000000000000ULL) {
        preview.unitLabel = QStringLiteral("nanoseconds");
        ms = raw / 1000000LL;
    } else {
        return preview;
    }

    const QDateTime utcDt = QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc());
    if (!utcDt.isValid())
        return preview;
    preview.valid = true;
    preview.utcIso = utcDt.toString(Qt::ISODateWithMs);
    preview.localIso = utcDt.toLocalTime().toString(Qt::ISODateWithMs);
    return preview;
}

QString formatEpochMillisUtc(qint64 epochMs) {
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(epochMs, QTimeZone::utc()).toUTC();
    if (!dt.isValid())
        return {};
    return dt.toString(Qt::ISODateWithMs);
}

WktGeometryCheck inspectWktGeometryComplexity(const QString &wkt,
                                              int maxAllowedDepth,
                                              int maxAllowedPoints) {
    WktGeometryCheck check;
    const int depthLimit = qBound(1, maxAllowedDepth, 256);
    const int pointLimit = qBound(10, maxAllowedPoints, 500000);
    int depth = 0;
    int commas = 0;
    for (const QChar ch : wkt) {
        if (ch == QLatin1Char('(')) {
            ++depth;
            if (depth > check.maxDepth)
                check.maxDepth = depth;
            if (depth > depthLimit) {
                check.safe = false;
                check.error = QStringLiteral("Geometry nesting depth %1 exceeds safe limit %2.")
                                  .arg(depth)
                                  .arg(depthLimit);
                return check;
            }
        } else if (ch == QLatin1Char(')')) {
            --depth;
            if (depth < 0) {
                check.safe = false;
                check.error = QStringLiteral("Malformed WKT geometry: unmatched closing parenthesis.");
                return check;
            }
        } else if (ch == QLatin1Char(',')) {
            ++commas;
            check.coordinatePairs = commas + 1;
            if (check.coordinatePairs > pointLimit) {
                check.safe = false;
                check.error = QStringLiteral("Geometry coordinate count %1 exceeds safe preview limit %2.")
                                  .arg(check.coordinatePairs)
                                  .arg(pointLimit);
                return check;
            }
        }
    }
    if (depth != 0) {
        check.safe = false;
        check.error = QStringLiteral("Malformed WKT geometry: unclosed parenthesis.");
        return check;
    }
    if (commas > 0 && check.coordinatePairs == 0)
        check.coordinatePairs = commas + 1;
    else if (check.maxDepth > 0 && commas == 0)
        check.coordinatePairs = 1;
    return check;
}

QString detectBlobImageMimeType(const QByteArray &bytes) {
    if (bytes.size() < 4)
        return {};
    const QString fmt = detectImageFormat(bytes);
    if (fmt == QLatin1String("PNG"))
        return QStringLiteral("image/png");
    if (fmt == QLatin1String("JPEG"))
        return QStringLiteral("image/jpeg");
    if (fmt == QLatin1String("GIF"))
        return QStringLiteral("image/gif");
    if (fmt == QLatin1String("WebP"))
        return QStringLiteral("image/webp");
    if (fmt == QLatin1String("SVG"))
        return QStringLiteral("image/svg+xml");
    if (fmt == QLatin1String("BMP"))
        return QStringLiteral("image/bmp");
    if (fmt == QLatin1String("ICO"))
        return QStringLiteral("image/x-icon");
    if (bytes.size() >= 12 && bytes.mid(4, 4) == "ftyp" &&
        (bytes.mid(8, 4) == "avif" || bytes.mid(8, 4) == "avis")) {
        return QStringLiteral("image/avif");
    }
    return {};
}

QStringList splitAndWrapServerNoticeLines(const QString &noticeText,
                                          int maxLineWidth,
                                          int maxLines) {
    QString normalized = noticeText;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const int widthCap = qBound(80, maxLineWidth, 16384);
    const int lineCap = qBound(10, maxLines, 10000);
    QStringList out;
    const QStringList rawLines = normalized.split(QLatin1Char('\n'));
    for (const QString &line : rawLines) {
        if (out.size() >= lineCap)
            break;
        if (line.size() <= widthCap) {
            out.append(line);
            continue;
        }
        int offset = 0;
        while (offset < line.size() && out.size() < lineCap) {
            out.append(line.mid(offset, widthCap));
            offset += widthCap;
        }
    }
    return out;
}

std::optional<QString> formatRaw16AsGuid(const QByteArray &bytes,
                                           RawGuidByteOrder order,
                                           bool uppercase) {
    if (bytes.size() != 16)
        return std::nullopt;
    QByteArray reordered = bytes;
    if (order == RawGuidByteOrder::DotNetMixedEndian) {
        std::swap(reordered[0], reordered[3]);
        std::swap(reordered[1], reordered[2]);
        std::swap(reordered[4], reordered[5]);
        std::swap(reordered[6], reordered[7]);
    }
    QString hex = QString::fromLatin1(reordered.toHex());
    if (uppercase)
        hex = hex.toUpper();
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(hex.mid(0, 8), hex.mid(8, 4), hex.mid(12, 4), hex.mid(16, 4), hex.mid(20, 12));
}

QStringList deduplicateResultColumnNames(const QStringList &rawColumns) {
    QStringList out;
    out.reserve(rawColumns.size());
    QHash<QString, int> counts;
    for (int i = 0; i < rawColumns.size(); ++i) {
        const QString base = rawColumns.at(i).isEmpty()
            ? QStringLiteral("column_%1").arg(i + 1)
            : rawColumns.at(i);
        const QString key = base.toCaseFolded();
        const int seen = counts.value(key, 0) + 1;
        counts.insert(key, seen);
        out.append(seen == 1 ? base : QStringLiteral("%1 (%2)").arg(base).arg(seen));
    }
    return out;
}

QString formatBoundedSpatialCellPreview(const QString &wktOrHex, int maxPreviewChars) {
    const QString trimmed = wktOrHex.trimmed();
    const int cap = qBound(24, maxPreviewChars, 2048);
    if (trimmed.size() <= cap)
        return trimmed;
    return QStringLiteral("%1... (%2 chars)").arg(trimmed.left(cap)).arg(trimmed.size());
}

QString formatInlineJsonPreview(const QString &rawJson, int maxOutputBytes, bool *truncated) {
    if (truncated)
        *truncated = false;
    const QString s = rawJson.trimmed();
    if (s.isEmpty() || (!s.startsWith(QLatin1Char('{')) && !s.startsWith(QLatin1Char('['))))
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(s.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray()))
        return {};
    QString formatted = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    const int cap = qBound(256, maxOutputBytes, 1048576);
    if (formatted.size() > cap) {
        if (truncated)
            *truncated = true;
        formatted = formatted.left(cap) + QStringLiteral("\n...");
    }
    return formatted;
}

std::optional<QStringList> parseSerializedArrayPreview(const QString &rawText, int maxItems) {
    const QString s = rawText.trimmed();
    const int cap = qBound(1, maxItems, 2000);
    if (s.isEmpty())
        return std::nullopt;

    // 1. PostgreSQL array literal: {elem1,"elem,2",NULL}
    if (s.startsWith(QLatin1Char('{')) && s.endsWith(QLatin1Char('}')) && !s.contains(QStringLiteral(":{"))) {
        const QString inner = s.mid(1, s.size() - 2);
        QStringList items;
        if (inner.trimmed().isEmpty())
            return items;
        bool inQuotes = false;
        QString cur;
        for (int i = 0; i < inner.size(); ++i) {
            const QChar ch = inner.at(i);
            if (!inQuotes) {
                if (ch == QLatin1Char('"')) {
                    inQuotes = true;
                } else if (ch == QLatin1Char(',')) {
                    items.append(cur.trimmed());
                    cur.clear();
                    if (items.size() >= cap)
                        return items;
                } else {
                    cur.append(ch);
                }
            } else {
                if (ch == QLatin1Char('\\') && i + 1 < inner.size()) {
                    cur.append(inner.at(++i));
                } else if (ch == QLatin1Char('"')) {
                    inQuotes = false;
                } else {
                    cur.append(ch);
                }
            }
        }
        if (inQuotes)
            return std::nullopt;
        items.append(cur.trimmed());
        return items;
    }

    // 2. PHP serialized array: a:N:{...;s:LEN:"val";...} or integers i:NUM;
    static const QRegularExpression phpArrayRe(
        QStringLiteral("\\Aa:\\d+:\\{(.*)\\}\\z"), QRegularExpression::DotMatchesEverythingOption);
    const auto phpMatch = phpArrayRe.match(s);
    if (phpMatch.hasMatch()) {
        const QString body = phpMatch.captured(1);
        static const QRegularExpression tokenRe(
            QStringLiteral("(?:i:\\d+;|s:\\d+:\"([^\"]*)\";)(?:s:\\d+:\"([^\"]*)\";|i:(-?\\d+);|d:([^;]+);|b:([01]);|N;)"));
        QStringList items;
        auto it = tokenRe.globalMatch(body);
        while (it.hasNext() && items.size() < cap) {
            const auto m = it.next();
            if (!m.captured(2).isNull())
                items.append(m.captured(2));
            else if (!m.captured(3).isNull())
                items.append(m.captured(3));
            else if (!m.captured(4).isNull())
                items.append(m.captured(4));
            else if (!m.captured(5).isNull())
                items.append(m.captured(5) == QLatin1String("1") ? QStringLiteral("true") : QStringLiteral("false"));
            else
                items.append(QStringLiteral("NULL"));
        }
        if (!items.isEmpty())
            return items;
    }

    return std::nullopt;
}

QString formatExactGridIntegerOrDecimal(const QVariant &value) {
    if (isNullVariant(value))
        return {};
    const int typeId = value.userType();
    if (typeId == QMetaType::LongLong)
        return QString::number(value.toLongLong());
    if (typeId == QMetaType::ULongLong)
        return QString::number(value.toULongLong());
    if (typeId == QMetaType::Int)
        return QString::number(value.toInt());
    if (typeId == QMetaType::UInt)
        return QString::number(value.toUInt());
    if (typeId == QMetaType::Double || typeId == QMetaType::Float)
        return QString::number(value.toDouble(), 'g', 17);
    if (typeId == QMetaType::Bool)
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    return value.toString();
}

bool shouldOpenResultGridTab(const QueryResult &result, bool openForDmlOnly) {
    if (!result.columns.isEmpty())
        return true;
    return openForDmlOnly;
}

bool shouldAutoShowServerOutputPanel(const QStringList &notices, bool hasQueryError) {
    if (hasQueryError)
        return false;
    for (const QString &n : notices) {
        if (!n.trimmed().isEmpty())
            return true;
    }
    return false;
}

bool isBcEraTemporalString(const QString &text) {
    static const QRegularExpression bcRe(
        QStringLiteral("(?:^|\\s)(?:BC|B\\.C\\.)\\s*\\z"),
        QRegularExpression::CaseInsensitiveOption);
    return bcRe.match(text.trimmed()).hasMatch();
}

QString formatTemporalCellDisplay(const QVariant &value, bool verbatimServerText) {
    if (isNullVariant(value))
        return {};
    if (value.userType() == QMetaType::QString) {
        const QString text = value.toString();
        if (verbatimServerText || isBcEraTemporalString(text))
            return text.trimmed();
    }
    if (value.userType() == QMetaType::QDateTime) {
        const QDateTime dt = value.toDateTime();
        return dt.isValid() ? dt.toString(Qt::ISODateWithMs) : value.toString();
    }
    if (value.userType() == QMetaType::QDate) {
        const QDate d = value.toDate();
        return d.isValid() ? d.toString(Qt::ISODate) : value.toString();
    }
    if (value.userType() == QMetaType::QTime) {
        const QTime t = value.toTime();
        return t.isValid() ? t.toString(Qt::ISODateWithMs) : value.toString();
    }
    return value.toString();
}

SpatiaLiteGeometryInfo decodeSpatiaLiteBlobGeometry(const QByteArray &blob) {
    SpatiaLiteGeometryInfo info;
    if (blob.size() < 44) {
        info.error = QStringLiteral("SpatiaLite geometry BLOB is shorter than the 44-byte minimum header.");
        return info;
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(blob.constData());
    if (bytes[0] != 0x00) {
        info.error = QStringLiteral("Invalid SpatiaLite BLOB start marker (expected 0x00).");
        return info;
    }
    if (bytes[1] != 0x00 && bytes[1] != 0x01) {
        info.error = QStringLiteral("Invalid SpatiaLite BLOB endianness byte.");
        return info;
    }
    const bool littleEndian = (bytes[1] == 0x01);
    if (bytes[38] != 0x7C) {
        info.error = QStringLiteral("Invalid SpatiaLite BLOB MBR end marker (expected 0x7C).");
        return info;
    }
    if (bytes[blob.size() - 1] != 0xFE) {
        info.error = QStringLiteral("Invalid SpatiaLite BLOB terminator (expected 0xFE).");
        return info;
    }

    auto readU32 = [&](int offset) -> quint32 {
        quint32 raw = 0;
        std::memcpy(&raw, bytes + offset, sizeof(raw));
        return littleEndian ? qFromLittleEndian(raw) : qFromBigEndian(raw);
    };
    auto readI32 = [&](int offset) -> qint32 {
        return static_cast<qint32>(readU32(offset));
    };
    auto readF64 = [&](int offset) -> double {
        quint64 raw = 0;
        std::memcpy(&raw, bytes + offset, sizeof(raw));
        raw = littleEndian ? qFromLittleEndian(raw) : qFromBigEndian(raw);
        double out = 0.0;
        std::memcpy(&out, &raw, sizeof(out));
        return out;
    };

    info.srid = readI32(2);
    info.minX = readF64(6);
    info.minY = readF64(14);
    info.maxX = readF64(22);
    info.maxY = readF64(30);

    const quint32 rawType = readU32(39);
    const quint32 dims = rawType / 1000u;
    const quint32 baseType = rawType % 1000u;

    QString baseName;
    switch (baseType) {
    case 1: baseName = QStringLiteral("POINT"); break;
    case 2: baseName = QStringLiteral("LINESTRING"); break;
    case 3: baseName = QStringLiteral("POLYGON"); break;
    case 4: baseName = QStringLiteral("MULTIPOINT"); break;
    case 5: baseName = QStringLiteral("MULTILINESTRING"); break;
    case 6: baseName = QStringLiteral("MULTIPOLYGON"); break;
    case 7: baseName = QStringLiteral("GEOMETRYCOLLECTION"); break;
    default:
        info.error = QStringLiteral("Unsupported SpatiaLite geometry type code: %1.").arg(rawType);
        return info;
    }

    QString dimSuffix;
    if (dims == 1) dimSuffix = QStringLiteral(" Z");
    else if (dims == 2) dimSuffix = QStringLiteral(" M");
    else if (dims == 3) dimSuffix = QStringLiteral(" ZM");
    info.geometryType = baseName + dimSuffix;

    const int payloadOffset = 43;
    const int payloadEnd = blob.size() - 1;
    QString bodyPreview;
    if (baseType == 1 && payloadEnd - payloadOffset >= ((dims == 1 || dims == 3) ? 24 : 16)) {
        const double x = readF64(payloadOffset);
        const double y = readF64(payloadOffset + 8);
        if (dims == 1) {
            const double z = readF64(payloadOffset + 16);
            bodyPreview = QStringLiteral("%1 (%2 %3 %4)")
                              .arg(info.geometryType,
                                   QString::number(x, 'g', 12),
                                   QString::number(y, 'g', 12),
                                   QString::number(z, 'g', 12));
        } else {
            bodyPreview = QStringLiteral("%1 (%2 %3)")
                              .arg(info.geometryType,
                                   QString::number(x, 'g', 12),
                                   QString::number(y, 'g', 12));
        }
    } else {
        bodyPreview = QStringLiteral("%1 [BBOX(%2 %3, %4 %5)]")
                          .arg(info.geometryType,
                               QString::number(info.minX, 'g', 12),
                               QString::number(info.minY, 'g', 12),
                               QString::number(info.maxX, 'g', 12),
                               QString::number(info.maxY, 'g', 12));
    }

    info.wktPreview = info.srid > 0
        ? QStringLiteral("SRID=%1; %2").arg(info.srid).arg(bodyPreview)
        : bodyPreview;
    info.valid = true;
    return info;
}

DecodedBase64Image decodeBase64ImageCell(const QString &cellText, int maxDecodedBytes) {
    DecodedBase64Image res;
    QString s = cellText.trimmed();
    if (s.isEmpty())
        return res;

    const int cap = qBound(1024, maxDecodedBytes, 32 * 1024 * 1024);
    static const QRegularExpression dataUriRe(
        QStringLiteral("^data:(image/[a-z0-9.+-]+);base64,"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch uriMatch = dataUriRe.match(s);
    if (uriMatch.hasMatch()) {
        res.hadDataUriPrefix = true;
        s = s.mid(uriMatch.capturedLength());
    }

    QByteArray cleanBase64;
    cleanBase64.reserve(s.size());
    for (const QChar ch : s) {
        if (ch.isSpace())
            continue;
        const ushort u = ch.unicode();
        const bool validChar = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
                               (u >= '0' && u <= '9') || u == '+' || u == '/' || u == '=';
        if (!validChar) {
            res.error = QStringLiteral("单元格包含非法的 Base64 字符。");
            return res;
        }
        cleanBase64.append(char(u));
    }

    if (cleanBase64.isEmpty()) {
        res.error = QStringLiteral("Base64 图片载荷为空。");
        return res;
    }

    const qint64 estimatedBytes = (qint64(cleanBase64.size()) * 3) / 4;
    if (estimatedBytes > qint64(cap) + 4) {
        res.error = quesail::trText(QStringLiteral("Base64 解码体积超过预览上限（%1 字节）。")).arg(cap);
        return res;
    }

    const QByteArray decoded = QByteArray::fromBase64(cleanBase64);
    if (decoded.isEmpty()) {
        res.error = QStringLiteral("无法将 Base64 文本解码为有效二进制内容。");
        return res;
    }
    if (decoded.size() > cap) {
        res.error = quesail::trText(QStringLiteral("解码后的图片大小超过上限（%1 字节）。")).arg(cap);
        return res;
    }

    QString mime = detectBlobImageMimeType(decoded);
    if (mime.isEmpty()) {
        const QString utf8Head = QString::fromUtf8(decoded.left(512)).trimmed().toLower();
        if (utf8Head.startsWith(QLatin1String("<svg")) ||
            (utf8Head.startsWith(QLatin1String("<?xml")) && utf8Head.contains(QLatin1String("<svg")))) {
            mime = QStringLiteral("image/svg+xml");
        }
    }

    if (mime.isEmpty()) {
        res.error = QStringLiteral("Base64 内容不是受支持的图片格式。");
        return res;
    }

    res.valid = true;
    res.mimeType = mime;
    res.imageBytes = decoded;
    return res;
}

QString buildXmlColumnReadProjection(DatabaseKind kind,
                                     const QString &columnName,
                                     const QString &columnType) {
    const QString col = columnName.trimmed();
    if (col.isEmpty())
        return {};
    const QString qCol = quoteIdentifier(col, kind);
    const QString typeLower = columnType.trimmed().toLower();
    if (!typeLower.contains(QLatin1String("xml")))
        return qCol;

    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("CAST(%1 AS NVARCHAR(MAX)) AS %1").arg(qCol);
    if (usesOracleSql(kind))
        return QStringLiteral("CASE WHEN %1 IS NULL THEN NULL ELSE (%1).getClobVal() END AS %1").arg(qCol);
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL)
        return QStringLiteral("CAST(%1 AS TEXT) AS %1").arg(qCol);
    return qCol;
}

QString formatBoundedXmlPreview(const QString &rawXml, int maxOutputBytes, bool *truncated) {
    if (truncated)
        *truncated = false;
    const QString trimmed = rawXml.trimmed();
    if (trimmed.isEmpty())
        return {};

    const int cap = qBound(256, maxOutputBytes, 4 * 1024 * 1024);

    QString formatted;
    QXmlStreamReader reader(trimmed);
    QXmlStreamWriter writer(&formatted);
    writer.setAutoFormatting(true);
    writer.setAutoFormattingIndent(2);

    bool budgetExceeded = false;
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.hasError())
            break;
        switch (reader.tokenType()) {
        case QXmlStreamReader::StartDocument:
            writer.writeStartDocument();
            break;
        case QXmlStreamReader::EndDocument:
            writer.writeEndDocument();
            break;
        case QXmlStreamReader::StartElement:
            writer.writeStartElement(reader.qualifiedName().toString());
            writer.writeAttributes(reader.attributes());
            break;
        case QXmlStreamReader::EndElement:
            writer.writeEndElement();
            break;
        case QXmlStreamReader::Characters:
            if (reader.isCDATA())
                writer.writeCDATA(reader.text().toString());
            else if (!reader.isWhitespace())
                writer.writeCharacters(reader.text().toString());
            break;
        case QXmlStreamReader::Comment:
            writer.writeComment(reader.text().toString());
            break;
        default:
            break;
        }
        if (formatted.toUtf8().size() > cap) {
            budgetExceeded = true;
            break;
        }
    }

    QString result = (!reader.hasError() && !formatted.trimmed().isEmpty())
        ? formatted.trimmed()
        : trimmed;

    QByteArray utf8 = result.toUtf8();
    if (budgetExceeded || utf8.size() > cap) {
        if (truncated)
            *truncated = true;
        int cut = cap;
        while (cut > 0 && (static_cast<unsigned char>(utf8.at(cut - 1)) & 0xC0) == 0x80)
            --cut;
        if (cut > 0 && (static_cast<unsigned char>(utf8.at(cut - 1)) & 0x80) != 0) {
            // Avoid slicing an incomplete multi-byte UTF-8 sequence
            int lead = cut - 1;
            while (lead > 0 && (static_cast<unsigned char>(utf8.at(lead)) & 0xC0) == 0x80)
                --lead;
            const unsigned char first = static_cast<unsigned char>(utf8.at(lead));
            int seqLen = 1;
            if ((first & 0xE0) == 0xC0) seqLen = 2;
            else if ((first & 0xF0) == 0xE0) seqLen = 3;
            else if ((first & 0xF8) == 0xF0) seqLen = 4;
            if (lead + seqLen > cap)
                cut = lead;
        }
        result = QString::fromUtf8(utf8.constData(), cut);
    }
    return result;
}

QStringList extractUrlsFromStructuredCell(const QString &cellText, int maxUrls) {
    const QString bounded = cellText.left(262144);
    if (bounded.isEmpty())
        return {};

    QString normalized = bounded;
    normalized.replace(QStringLiteral("\\/"), QStringLiteral("/"));

    static const QRegularExpression urlRe(
        QStringLiteral("https?://[^\\s\"'<>\\]\\}\\),;]+"),
        QRegularExpression::CaseInsensitiveOption);

    const int cap = qBound(1, maxUrls, 200);
    QStringList urls;
    QSet<QString> seen;
    auto it = urlRe.globalMatch(normalized);
    while (it.hasNext()) {
        QString candidate = it.next().captured(0).trimmed();
        while (!candidate.isEmpty() &&
               (candidate.endsWith(QLatin1Char('.')) || candidate.endsWith(QLatin1Char(':')) ||
                candidate.endsWith(QLatin1Char('\\')))) {
            candidate.chop(1);
        }
        if (candidate.size() < 10 || seen.contains(candidate))
            continue;
        seen.insert(candidate);
        urls.append(candidate);
        if (urls.size() >= cap)
            break;
    }
    return urls;
}

NonPrintableUnicodeReport visualizeNonPrintableUnicode(const QString &text, int maxChars) {
    NonPrintableUnicodeReport report;
    const int cap = qBound(64, maxChars, 512 * 1024);
    const QString slice = (text.size() > cap) ? text.left(cap) : text;
    report.visualizedText.reserve(slice.size() + 32);

    for (const QChar ch : slice) {
        const ushort u = ch.unicode();
        if (u == 0x200B) {
            report.hasHiddenChars = true;
            ++report.zeroWidthCharCount;
            report.visualizedText.append(QStringLiteral("<ZWSP>"));
        } else if (u == 0x200C) {
            report.hasHiddenChars = true;
            ++report.zeroWidthCharCount;
            report.visualizedText.append(QStringLiteral("<ZWNJ>"));
        } else if (u == 0x200D) {
            report.hasHiddenChars = true;
            ++report.zeroWidthCharCount;
            report.visualizedText.append(QStringLiteral("<ZWJ>"));
        } else if (u == 0xFEFF) {
            report.hasHiddenChars = true;
            ++report.zeroWidthCharCount;
            report.visualizedText.append(QStringLiteral("<BOM>"));
        } else if (u == 0x00A0) {
            report.hasHiddenChars = true;
            ++report.zeroWidthCharCount;
            report.visualizedText.append(QStringLiteral("<NBSP>"));
        } else if (u == 0x202E) {
            report.hasHiddenChars = true;
            ++report.zeroWidthCharCount;
            report.visualizedText.append(QStringLiteral("<RLO>"));
        } else if (u == 0x007F) {
            report.hasHiddenChars = true;
            ++report.controlCharCount;
            report.visualizedText.append(QStringLiteral("<DEL>"));
        } else if (u < 0x0020 && u != '\n' && u != '\r' && u != '\t') {
            report.hasHiddenChars = true;
            ++report.controlCharCount;
            report.visualizedText.append(
                QStringLiteral("<0x%1>").arg(QString::number(u, 16).rightJustified(2, QLatin1Char('0')).toUpper()));
        } else {
            report.visualizedText.append(ch);
        }
    }
    if (text.size() > cap)
        report.visualizedText.append(QStringLiteral("...[truncated]"));
    return report;
}

QString buildPostGisSpatialReadProjection(const QString &columnName,
                                          const QString &columnType,
                                          bool includeSrid) {
    const QString quotedCol = quoteIdentifier(columnName, DatabaseKind::PostgreSQL);
    const QString typeLower = columnType.trimmed().toLower();
    const bool isGeography = (typeLower == QLatin1String("geography") ||
                              typeLower.endsWith(QLatin1String(".geography")) ||
                              typeLower.startsWith(QLatin1String("geography(")));
    const bool isGeometry = (typeLower == QLatin1String("geometry") ||
                             typeLower.endsWith(QLatin1String(".geometry")) ||
                             typeLower.startsWith(QLatin1String("geometry(")));
    if (!isGeography && !isGeometry)
        return quotedCol;

    const QString castExpr = isGeography ? (quotedCol + QStringLiteral("::geometry")) : quotedCol;
    if (includeSrid)
        return QStringLiteral("ST_AsEWKT(%1) AS %2").arg(castExpr, quotedCol);
    return QStringLiteral("ST_AsText(%1) AS %2").arg(castExpr, quotedCol);
}

bool looksLikeMarkdownCell(const QString &text) {
    const QString s = text.trimmed();
    if (s.size() < 4)
        return false;

    static const QRegularExpression kHeadingRe(QStringLiteral("(?m)^#{1,6}\\s+\\S+"));
    static const QRegularExpression kFenceRe(QStringLiteral("```[A-Za-z0-9_-]*\\n"));
    static const QRegularExpression kLinkRe(QStringLiteral("\\[[^\\]\\r\\n]+\\]\\(https?://[^)\\s]+\\)"));
    static const QRegularExpression kBoldRe(QStringLiteral("\\*\\*[^*\\r\\n]+\\*\\*"));
    static const QRegularExpression kListRe(QStringLiteral("(?m)^[-*]\\s+\\S+"));
    static const QRegularExpression kTableRe(QStringLiteral("(?m)^\\|?(?:\\s*:?-{3,}:?\\s*\\|)+"));

    int signalCount = 0;
    if (kHeadingRe.match(s).hasMatch()) ++signalCount;
    if (kFenceRe.match(s).hasMatch()) signalCount += 2;
    if (kLinkRe.match(s).hasMatch()) signalCount += 2;
    if (kBoldRe.match(s).hasMatch()) ++signalCount;
    if (kListRe.match(s).hasMatch()) ++signalCount;
    if (kTableRe.match(s).hasMatch()) signalCount += 2;
    return signalCount >= 2;
}

ParsedDateTimeComponents parseDateTimeForPicker(const QString &rawValue) {
    ParsedDateTimeComponents out;
    const QString s = rawValue.trimmed();
    if (s.isEmpty())
        return out;

    static const QRegularExpression kIsoRe(
        QStringLiteral("^(\\d{4})-(\\d{2})-(\\d{2})(?:[T ](\\d{2}):(\\d{2}):(\\d{2})(?:\\.(\\d{1,6}))?(Z|[+-]\\d{2}:?\\d{2})?)?$"));
    const auto m = kIsoRe.match(s);
    if (!m.hasMatch())
        return out;

    const int y = m.captured(1).toInt();
    const int mo = m.captured(2).toInt();
    const int d = m.captured(3).toInt();
    if (!QDate::isValid(y, mo, d))
        return out;

    out.year = y;
    out.month = mo;
    out.day = d;
    if (!m.captured(4).isEmpty()) {
        const int h = m.captured(4).toInt();
        const int mi = m.captured(5).toInt();
        const int sec = m.captured(6).toInt();
        if (!QTime::isValid(h, mi, sec))
            return out;
        out.hour = h;
        out.minute = mi;
        out.second = sec;
        const QString frac = m.captured(7);
        if (!frac.isEmpty()) {
            const QString ms3 = (frac + QStringLiteral("000")).left(3);
            out.millisecond = ms3.toInt();
        }
        out.timezoneOffset = m.captured(8);
    }

    out.valid = true;
    return out;
}

QString formatByteaForSafeClipboardCopy(const QByteArray &rawBytes,
                                        bool postgresHexFormat,
                                        int maxBytes) {
    const int cap = qBound(64, maxBytes, 16 * 1024 * 1024);
    const QByteArray slice = (rawBytes.size() > cap) ? rawBytes.left(cap) : rawBytes;
    const QString hexLower = QString::fromLatin1(slice.toHex());
    if (postgresHexFormat)
        return QStringLiteral("\\x") + hexLower;
    return hexLower.toUpper();
}

FetchBatchBudget computeSafeFetchBatchBudget(int avgRowEstimatedBytes,
                                             qint64 maxMemoryBudgetBytes,
                                             int requestedRows) {
    FetchBatchBudget budget;
    const int safeRowBytes = qBound(64, avgRowEstimatedBytes, 16 * 1024 * 1024);
    const qint64 safeBudgetBytes = qBound<qint64>(64 * 1024, maxMemoryBudgetBytes, 256LL * 1024 * 1024);
    const int boundedRequested = qBound(10, requestedRows, 50000);
    const qint64 maxByMem = safeBudgetBytes / qint64(safeRowBytes);
    const int rec = qBound(10, int(qMin<qint64>(boundedRequested, maxByMem)), 50000);
    budget.recommendedRowsPerFetch = rec;
    budget.reducedForWideRow = (rec < boundedRequested);
    return budget;
}

QString resolveWinningRowColorToken(const QVector<RowColorizationRule> &rules,
                                    const QHash<QString, QString> &rowValues) {
    const RowColorizationRule *winner = nullptr;
    for (const RowColorizationRule &rule : rules) {
        if (rule.columnName.trimmed().isEmpty() || rule.semanticToken.trimmed().isEmpty())
            continue;
        if (!rowValues.contains(rule.columnName))
            continue;
        if (rowValues.value(rule.columnName) != rule.matchValue)
            continue;
        if (!winner || rule.priority < winner->priority ||
            (rule.priority == winner->priority &&
             QString::compare(rule.ruleId, winner->ruleId, Qt::CaseInsensitive) < 0)) {
            winner = &rule;
        }
    }
    return winner ? winner->semanticToken : QString();
}

DistinctFilterValuesPage collectBoundedDistinctColumnValues(
    const QStringList &columnValues,
    const QString &searchFilter,
    int maxDistinct) {
    DistinctFilterValuesPage page;
    page.totalScanned = columnValues.size();
    const int cap = qBound(1, maxDistinct, 5000);
    const QString filter = searchFilter.trimmed();

    QSet<QString> seen;
    QStringList matched;
    for (const QString &val : columnValues) {
        if (!filter.isEmpty() && !val.contains(filter, Qt::CaseInsensitive))
            continue;
        if (!seen.contains(val)) {
            seen.insert(val);
            matched.append(val);
        }
    }

    std::sort(matched.begin(), matched.end(), [](const QString &a, const QString &b) {
        const int cmp = QString::compare(a, b, Qt::CaseInsensitive);
        return cmp != 0 ? (cmp < 0) : (a < b);
    });

    if (matched.size() > cap) {
        page.truncated = true;
        page.values = matched.mid(0, cap);
    } else {
        page.values = matched;
    }
    return page;
}

QString sanitizeNumericGroupingSeparators(const QString &formattedNumber) {
    QString out = formattedNumber;
    out.replace(QChar(0x00A0), QLatin1Char(' ')); // NBSP
    out.replace(QChar(0x202F), QLatin1Char(' ')); // NNBSP
    out.replace(QChar(0x2009), QLatin1Char(' ')); // Thin space
    // Repair stray non-ASCII grouping characters appearing strictly between ASCII digits
    static const QRegularExpression kCorruptGroupSep(
        QStringLiteral("(?<=\\d)[^\\d\\s.,+-](?=\\d{3}\\b)"));
    out.replace(kCorruptGroupSep, QStringLiteral(" "));
    return out;
}

BoundedJsonCellPreview formatBoundedJsonCellPreview(const QString &rawJson,
                                                    int maxPreviewChars) {
    BoundedJsonCellPreview out;
    out.fullByteLength = rawJson.toUtf8().size();
    const int cap = qBound(32, maxPreviewChars, 262144);
    if (rawJson.size() <= cap) {
        out.previewText = rawJson;
        out.truncated = false;
    } else {
        out.previewText = rawJson.left(cap) + QStringLiteral("...");
        out.truncated = true;
    }
    return out;
}

QString formatNumericCellWithSeparators(const QString &rawNumericText,
                                        QChar decimalPoint,
                                        QChar thousandSeparator) {
    const QString s = rawNumericText.trimmed();
    static const QRegularExpression kPlainNumRe(
        QStringLiteral("^([+-]?)(\\d+)(?:\\.(\\d+))?$"));
    const QRegularExpressionMatch m = kPlainNumRe.match(s);
    if (!m.hasMatch())
        return s;

    const QString sign = m.captured(1);
    const QString intDigits = m.captured(2);
    const QString fracDigits = m.captured(3);

    QString groupedInt;
    groupedInt.reserve(intDigits.size() + intDigits.size() / 3);
    int digitCount = 0;
    for (int i = intDigits.size() - 1; i >= 0; --i) {
        if (digitCount > 0 && digitCount % 3 == 0 && !thousandSeparator.isNull())
            groupedInt.prepend(thousandSeparator);
        groupedInt.prepend(intDigits.at(i));
        ++digitCount;
    }

    QString out = sign + groupedInt;
    if (!fracDigits.isEmpty())
        out += decimalPoint + fracDigits;
    return out;
}

QString formatTimestampPreservingPrecision(const QString &rawIsoTimestamp, int fractionalDigits) {
    QString s = rawIsoTimestamp.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    static const QRegularExpression tsRe(
        QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})[T ](\\d{2}:\\d{2}:\\d{2})(?:\\.(\\d+))?(.*)$"));
    const auto m = tsRe.match(s);
    if (!m.hasMatch())
        return s;
    const int digits = qBound(0, fractionalDigits, 9);
    QString frac = m.captured(3);
    if (digits == 0)
        return QStringLiteral("%1 %2%3").arg(m.captured(1), m.captured(2), m.captured(4));
    if (frac.size() < digits)
        frac += QString(digits - frac.size(), QLatin1Char('0'));
    else if (frac.size() > digits)
        frac.truncate(digits);
    return QStringLiteral("%1 %2.%3%4").arg(m.captured(1), m.captured(2), frac, m.captured(4));
}

QString formatUtcOffsetLabel(int offsetSeconds) {
    const int bounded = qBound(-14 * 3600, offsetSeconds, 14 * 3600);
    if (bounded == 0)
        return QStringLiteral("UTC");
    const QChar sign = (bounded < 0) ? QLatin1Char('-') : QLatin1Char('+');
    const int absSec = qAbs(bounded);
    const int hrs = absSec / 3600;
    const int mins = (absSec % 3600) / 60;
    return QStringLiteral("UTC%1%2:%3")
        .arg(sign)
        .arg(hrs, 2, 10, QLatin1Char('0'))
        .arg(mins, 2, 10, QLatin1Char('0'));
}

QString formatUtf8JsonValueForInspector(const QByteArray &rawBytes, int maxPrettyBytes) {
    if (rawBytes.isEmpty())
        return {};
    const QString text = QString::fromUtf8(rawBytes);
    const int cap = qBound(256, maxPrettyBytes, 1024 * 1024);
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(rawBytes, &err);
    if (err.error == QJsonParseError::NoError && !doc.isNull()) {
        if (rawBytes.size() <= cap)
            return QString::fromUtf8(doc.toJson(QJsonDocument::Indented)).trimmed();
        const QString compact = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
        return compact.left(cap - 3) + QStringLiteral("...");
    }
    if (text.size() > cap)
        return text.left(cap - 3) + QStringLiteral("...");
    return text;
}

bool isTextCellSafelyEditableWithoutTruncation(qint64 byteLength, qint64 maxEditableBytes) {
    return byteLength >= 0 && byteLength <= qMax<qint64>(1024, maxEditableBytes);
}

QString formatLazyBlobGridPlaceholder(qint64 byteLength, const QString &mimeHint) {
    const qint64 n = qMax<qint64>(0, byteLength);
    QString sizeLabel;
    if (n < 1024)
        sizeLabel = QStringLiteral("%1 B").arg(n);
    else if (n < 1024 * 1024)
        sizeLabel = QStringLiteral("%1 KB").arg(QString::number(static_cast<double>(n) / 1024.0, 'f', 1));
    else
        sizeLabel = QStringLiteral("%1 MB").arg(QString::number(static_cast<double>(n) / (1024.0 * 1024.0), 'f', 1));
    const QString mime = mimeHint.trimmed();
    if (mime.isEmpty())
        return QStringLiteral("[BLOB %1]").arg(sizeLabel);
    return QStringLiteral("[BLOB %1 (%2)]").arg(sizeLabel, mime);
}

GridNullClassification classifyGridCellNullState(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return GridNullClassification::SqlNull;
    const QString s = value.toString();
    if (s.isEmpty())
        return GridNullClassification::EmptyString;
    if (s.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0)
        return GridNullClassification::LiteralNullText;
    return GridNullClassification::NonEmptyValue;
}

QString formatQueryManagerMetric(double value, int decimals, QChar groupSep) {
    const int d = qBound(0, decimals, 6);
    return formatNumericCellWithSeparators(QString::number(value, 'f', d), QLatin1Char('.'), groupSep);
}

QString formatArrayCellWithLengthBadge(const QStringList &elements, int maxPreviewChars) {
    const int cap = qBound(24, maxPreviewChars, 4096);
    const QString joined = QLatin1Char('[') + elements.join(QStringLiteral(", ")) + QLatin1Char(']');
    const QString body = (joined.size() > cap) ? (joined.left(cap - 3) + QStringLiteral("...]")) : joined;
    return QStringLiteral("[%1] %2").arg(elements.size()).arg(body);
}

QString formatExactNumericGridValue(const QVariant &cellValue) {
    if (!cellValue.isValid() || cellValue.isNull())
        return {};
    const int ut = cellValue.userType();
    if (ut == QMetaType::LongLong)
        return QString::number(cellValue.toLongLong());
    if (ut == QMetaType::ULongLong)
        return QString::number(cellValue.toULongLong());
    if (ut == QMetaType::Int)
        return QString::number(cellValue.toInt());
    if (ut == QMetaType::UInt)
        return QString::number(cellValue.toUInt());
    if (ut == QMetaType::Double)
        return QString::number(cellValue.toDouble(), 'g', 15);
    return cellValue.toString().trimmed();
}

int compareAdaptiveOrderValues(const QVariant &left,
                               const QVariant &right,
                               const QString &columnType) {
    const bool leftNull = !left.isValid() || left.isNull();
    const bool rightNull = !right.isValid() || right.isNull();
    if (leftNull != rightNull)
        return leftNull ? -1 : 1;
    if (leftNull)
        return 0;

    const QString t = columnType.trimmed().toLower();
    const bool integerFamily = t.contains(QLatin1String("int")) ||
                               t.contains(QLatin1String("serial")) ||
                               t == QLatin1String("number");
    if (integerFamily) {
        bool okL = false, okR = false;
        const qint64 li = left.toString().trimmed().toLongLong(&okL);
        const qint64 ri = right.toString().trimmed().toLongLong(&okR);
        if (okL && okR) {
            if (li < ri) return -1;
            if (li > ri) return 1;
            return 0;
        }
    }
    return QString::compare(left.toString(), right.toString(), Qt::CaseSensitive);
}

QString formatConsistentGeometryPreview(const QVariant &rawGeometry,
                                        const QString &fallbackWkt) {
    const QString wkt = fallbackWkt.trimmed();
    if (!wkt.isEmpty())
        return wkt;
    if (!rawGeometry.isValid() || rawGeometry.isNull())
        return {};
    if (rawGeometry.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = rawGeometry.toByteArray();
        if (bytes.isEmpty())
            return {};
        const QString utf8 = QString::fromUtf8(bytes).trimmed();
        if (utf8.startsWith(QLatin1String("POINT"), Qt::CaseInsensitive) ||
            utf8.startsWith(QLatin1String("LINESTRING"), Qt::CaseInsensitive) ||
            utf8.startsWith(QLatin1String("POLYGON"), Qt::CaseInsensitive) ||
            utf8.startsWith(QLatin1String("MULTI"), Qt::CaseInsensitive) ||
            utf8.startsWith(QLatin1String("SRID="), Qt::CaseInsensitive) ||
            utf8.startsWith(QLatin1Char('{'))) {
            return utf8;
        }
        return QStringLiteral("WKB(0x%1)").arg(QString::fromLatin1(bytes.left(32).toHex().toUpper()));
    }
    return rawGeometry.toString().trimmed();
}

QString formatWideBitColumnValue(const QByteArray &rawBytes, int bitWidth) {
    if (rawBytes.isEmpty())
        return QStringLiteral("b'0'");
    QString bits;
    bits.reserve(rawBytes.size() * 8);
    for (unsigned char byteVal : rawBytes) {
        for (int b = 7; b >= 0; --b)
            bits.append(((byteVal >> b) & 1) ? QLatin1Char('1') : QLatin1Char('0'));
    }
    const int width = qBound(1, bitWidth, bits.size());
    return QStringLiteral("b'%1'").arg(bits.right(width));
}

QString previewSerializedValueText(const QByteArray &rawBytes) {
    if (rawBytes.isEmpty())
        return {};
    if (rawBytes.size() >= 2 &&
        static_cast<unsigned char>(rawBytes.at(0)) == 0xAC &&
        static_cast<unsigned char>(rawBytes.at(1)) == 0xED) {
        return QStringLiteral("[Java Serialized Object (%1 bytes)]").arg(rawBytes.size());
    }
    const QString utf8 = QString::fromUtf8(rawBytes).trimmed();
    static const QRegularExpression phpSerRe(QStringLiteral("^(?:a|O|s|i|d|b):\\d+[:;]"));
    if (phpSerRe.match(utf8).hasMatch()) {
        return QStringLiteral("[PHP Serialized] %1").arg(utf8.left(256));
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(rawBytes, &err);
    if (err.error == QJsonParseError::NoError && !doc.isNull())
        return QString::fromUtf8(doc.toJson(QJsonDocument::Indented)).trimmed();
    return utf8;
}

QString buildPostGisTransformToWgs84Expr(const QString &columnName, int sourceSrid) {
    QString col = columnName.trimmed();
    if (col.isEmpty() || col.contains(QChar::Null))
        return {};
    col.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    const QString qCol = QLatin1Char('"') + col + QLatin1Char('"');
    if (sourceSrid == 4326)
        return QStringLiteral("ST_AsGeoJSON(%1) AS %1").arg(qCol);
    if (sourceSrid > 0)
        return QStringLiteral("ST_AsGeoJSON(ST_Transform(ST_SetSRID(%1, %2), 4326)) AS %1").arg(qCol).arg(sourceSrid);
    return QStringLiteral("ST_AsGeoJSON(ST_Transform(%1, 4326)) AS %1").arg(qCol);
}

QVector<DuplicateGroupSummary> findDuplicateGroupsInGrid(
    const QVector<QVariantList> &rows,
    const QVector<int> &groupColumnIndices) {
    QVector<DuplicateGroupSummary> out;
    if (rows.isEmpty() || groupColumnIndices.isEmpty())
        return out;
    QHash<QString, int> keyToIndex;
    QVector<DuplicateGroupSummary> buckets;
    for (int r = 0; r < rows.size(); ++r) {
        const QVariantList &row = rows.at(r);
        QStringList keyParts;
        keyParts.reserve(groupColumnIndices.size());
        for (int colIdx : groupColumnIndices) {
            if (colIdx < 0 || colIdx >= row.size() || !row.at(colIdx).isValid() || row.at(colIdx).isNull())
                keyParts << QStringLiteral("<NULL>");
            else
                keyParts << row.at(colIdx).toString();
        }
        const QString key = keyParts.join(QLatin1Char('\x1f'));
        auto it = keyToIndex.constFind(key);
        if (it == keyToIndex.constEnd()) {
            DuplicateGroupSummary bucket;
            bucket.groupKey = keyParts.join(QStringLiteral(" | "));
            bucket.count = 1;
            bucket.rowIndices.append(r);
            keyToIndex.insert(key, buckets.size());
            buckets.append(bucket);
        } else {
            DuplicateGroupSummary &bucket = buckets[it.value()];
            bucket.count += 1;
            bucket.rowIndices.append(r);
        }
    }
    for (const DuplicateGroupSummary &b : buckets) {
        if (b.count > 1)
            out.append(b);
    }
    return out;
}

QVector<int> findEmptyOrNullColumnIndices(const QVector<QVariantList> &rows,
                                          int columnCount,
                                          bool treatEmptyStringAsNoData) {
    QVector<int> emptyCols;
    if (columnCount <= 0)
        return emptyCols;
    if (rows.isEmpty()) {
        for (int c = 0; c < columnCount; ++c)
            emptyCols.append(c);
        return emptyCols;
    }
    for (int c = 0; c < columnCount; ++c) {
        bool hasAnyValue = false;
        for (const QVariantList &row : rows) {
            if (c >= row.size())
                continue;
            const QVariant &cell = row.at(c);
            if (!cell.isValid() || cell.isNull())
                continue;
            if (treatEmptyStringAsNoData && cell.userType() == QMetaType::QString && cell.toString().isEmpty())
                continue;
            hasAnyValue = true;
            break;
        }
        if (!hasAnyValue)
            emptyCols.append(c);
    }
    return emptyCols;
}

bool isRightAlignedNumericColumnType(const QString &columnTypeName) {
    const QString t = columnTypeName.trimmed().toLower();
    if (t.isEmpty())
        return false;
    return t.contains(QLatin1String("int")) || t.contains(QLatin1String("decimal")) ||
           t.contains(QLatin1String("numeric")) || t.contains(QLatin1String("number")) ||
           t.contains(QLatin1String("float")) || t.contains(QLatin1String("double")) ||
           t.contains(QLatin1String("real")) || t.contains(QLatin1String("money")) ||
           t == QLatin1String("serial") || t == QLatin1String("bigserial");
}

qint64 computeResultRowDisplayNumber(qint64 zeroBasedRowIndex, qint64 pageOffset) {
    return qMax<qint64>(0, pageOffset) + qMax<qint64>(0, zeroBasedRowIndex) + 1;
}

QString formatLocalizedDecimalNumber(double value, int decimals, const QString &localeCode) {
    const int d = qBound(0, decimals, 12);
    const QString locName = localeCode.trimmed();
    if (locName.isEmpty())
        return QString::number(value, 'f', d);
    const QLocale locale(locName);
    return locale.toString(value, 'f', d);
}

} // namespace quesail
