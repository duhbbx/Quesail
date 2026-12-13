#include "quesail/grid_analytics.hpp"
#include "quesail/catalog.hpp"

#include <QDate>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QTime>
#include <QTimeZone>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <cmath>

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
    parts << QStringLiteral("选中 %1 格").arg(summary.totalCells)
          << QStringLiteral("非空 %1").arg(summary.nonNullCells);
    if (summary.hasNumeric) {
        parts << QStringLiteral("求和 %1").arg(formatStatNumber(summary.sum))
              << QStringLiteral("均值 %1").arg(formatStatNumber(summary.average))
              << QStringLiteral("最小 %1").arg(formatStatNumber(summary.minValue))
              << QStringLiteral("最大 %1").arg(formatStatNumber(summary.maxValue));
    }
    parts << (distinctCapped
                  ? QStringLiteral("去重 %1+").arg(summary.distinctValues)
                  : QStringLiteral("去重 %1").arg(summary.distinctValues));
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
            out.kindLabel = QStringLiteral("图片 (%1)").arg(imgFormat);
            out.summary = QStringLiteral("图片字节 · %1 B").arg(bytes.size());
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

        out.kind = CellContentKind::HexBinary;
        out.kindLabel = QStringLiteral("二进制");
        out.summary = QStringLiteral("二进制 · %1 B").arg(bytes.size());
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
        const QString fullText = QStringLiteral("原始值: %1 (%2)\n本地时间: %3\nUTC 时间: %4")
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
        out.extraMeta = QStringLiteral("%1 · %2 字符").arg(geomType).arg(trimmed.size());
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
                                  ? QStringLiteral("JSON 对象 · %1 个键").arg(doc.object().size())
                                  : QStringLiteral("JSON 数组 · %1 项").arg(doc.array().size());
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
        out.summary = QStringLiteral("XML/HTML · %1 字符").arg(trimmed.size());
        out.extraMeta = columnTypeHint.isEmpty()
                            ? QStringLiteral("%1 字符").arg(trimmed.size())
                            : QStringLiteral("%1 字符 · %2").arg(trimmed.size()).arg(columnTypeHint);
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
        out.summary = QStringLiteral("%1 · %2 字符").arg(out.kindLabel).arg(text.size());
    else if (singleLine.isEmpty())
        out.summary = QStringLiteral("空字符串");
    else
        out.summary = singleLine;

    out.extraMeta = columnTypeHint.isEmpty()
                        ? QStringLiteral("%1 字符").arg(text.size())
                        : QStringLiteral("%1 字符 · %2").arg(text.size()).arg(columnTypeHint);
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

} // namespace quesail
