// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cell_smart_decode.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocale>
#include <QRegularExpression>
#include <QTimeZone>
#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

constexpr qint64 kMinReasonableEpochSec = 0LL;               // 1970-01-01
constexpr qint64 kMaxReasonableEpochSec = 4102444800LL;      // 2100-01-01
constexpr qint64 kMinHintedEpochSec = -2208988800LL;         // 1900-01-01
constexpr int kMaxHoverInputChars = 65536;
constexpr int kMaxGeoInputChars = 4 * 1024 * 1024;
constexpr int kMaxGeoDepth = 16;

QDateTime utcDateTimeFromMs(qint64 epochMs) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QDateTime::fromMSecsSinceEpoch(epochMs, QTimeZone::UTC);
#else
    return QDateTime::fromMSecsSinceEpoch(epochMs, Qt::UTC);
#endif
}

qint64 currentEpochMsOr(qint64 nowEpochMs) {
    return nowEpochMs >= 0 ? nowEpochMs : QDateTime::currentMSecsSinceEpoch();
}

bool columnHintSuggestsTimestamp(const QString &columnTypeHint) {
    if (columnTypeHint.isEmpty())
        return false;
    const QString lower = columnTypeHint.toLower();
    return lower.contains(QLatin1String("time")) ||
           lower.contains(QLatin1String("date")) ||
           lower.contains(QLatin1String("epoch")) ||
           lower.contains(QLatin1String("stamp")) ||
           lower.contains(QLatin1String("_at")) ||
           lower.contains(QLatin1String("created")) ||
           lower.contains(QLatin1String("updated")) ||
           lower.contains(QLatin1String("expire"));
}

QString formatRelativeDuration(qint64 epochMs, qint64 nowEpochMs) {
    const qint64 diffSec = (epochMs - nowEpochMs) / 1000LL;
    const qint64 absSec = diffSec < 0 ? -diffSec : diffSec;
    if (absSec < 5)
        return quesail::trText(QStringLiteral("刚刚"));

    const bool future = diffSec > 0;
    QString unit;
    qint64 amount = 0;
    if (absSec < 60) {
        amount = absSec;
        unit = quesail::trText(QStringLiteral("秒"));
    } else if (absSec < 3600) {
        amount = absSec / 60;
        unit = quesail::trText(QStringLiteral("分钟"));
    } else if (absSec < 86400) {
        amount = absSec / 3600;
        unit = quesail::trText(QStringLiteral("小时"));
    } else if (absSec < 86400LL * 30) {
        amount = absSec / 86400;
        unit = quesail::trText(QStringLiteral("天"));
    } else if (absSec < 86400LL * 365) {
        amount = absSec / (86400LL * 30);
        unit = quesail::trText(QStringLiteral("个月"));
    } else {
        amount = absSec / (86400LL * 365);
        unit = quesail::trText(QStringLiteral("年"));
    }
    return future
        ? quesail::trText(QStringLiteral("%1 %2后")).arg(amount).arg(unit)
        : quesail::trText(QStringLiteral("%1 %2前")).arg(amount).arg(unit);
}

bool isBase64UrlSegment(const QString &seg) {
    if (seg.isEmpty())
        return false;
    for (int i = 0; i < seg.size(); ++i) {
        const ushort u = seg.at(i).unicode();
        const bool ok = (u >= 'A' && u <= 'Z') ||
                        (u >= 'a' && u <= 'z') ||
                        (u >= '0' && u <= '9') ||
                        u == '-' || u == '_' || u == '=';
        if (!ok)
            return false;
    }
    return true;
}

QByteArray decodeBase64UrlBytes(const QString &segment, bool *ok = nullptr) {
    QByteArray b64 = segment.toLatin1();
    b64.replace('-', '+');
    b64.replace('_', '/');
    const int rem = b64.size() % 4;
    if (rem == 1) {
        if (ok) *ok = false;
        return {};
    }
    if (rem == 2)
        b64.append("==");
    else if (rem == 3)
        b64.append('=');

    const auto decoded = QByteArray::fromBase64Encoding(b64, QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) {
        if (ok) *ok = false;
        return {};
    }
    if (ok) *ok = true;
    return decoded.decoded;
}

bool extractEpochSecondsFromJson(const QJsonValue &val, qint64 &outSec) {
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d))
            return false;
        const qint64 s = static_cast<qint64>(std::llround(d));
        if (s >= kMinHintedEpochSec && s <= kMaxReasonableEpochSec) {
            outSec = s;
            return true;
        }
    }
    return false;
}

QString formatIsoSec(qint64 sec) {
    return utcDateTimeFromMs(sec * 1000LL).toString(Qt::ISODate);
}

bool isMostlyPrintableUtf8(const QByteArray &bytes) {
    if (bytes.isEmpty())
        return false;
    const QString text = QString::fromUtf8(bytes);
    // Reject invalid UTF-8 sequences that produce replacement chars.
    if (text.contains(QChar(0xFFFD)) && !bytes.contains("\xEF\xBF\xBD"))
        return false;
    int controlCount = 0;
    int nonAsciiCount = 0;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        const ushort u = ch.unicode();
        if (u > 127)
            ++nonAsciiCount;
        if (u < 32 && u != '\n' && u != '\r' && u != '\t')
            ++controlCount;
    }
    if (controlCount > 0)
        return false;
    if (text.trimmed().isEmpty())
        return false;
    // Accept printable text, noting multi-byte UTF-8 is strong evidence.
    Q_UNUSED(nonAsciiCount);
    return true;
}

bool looksLikeXmlPayload(const QByteArray &bytes) {
    const QByteArray trimmed = bytes.trimmed();
    return trimmed.startsWith('<') && trimmed.endsWith('>') && trimmed.size() >= 7 &&
           (trimmed.contains("</") || trimmed.contains("/>") || trimmed.startsWith("<?xml"));
}

void updateBounds(SmartGeoScene &scene, const QPointF &pt, bool &hasPoint) {
    if (!hasPoint) {
        scene.minX = scene.maxX = pt.x();
        scene.minY = scene.maxY = pt.y();
        hasPoint = true;
    } else {
        scene.minX = qMin(scene.minX, pt.x());
        scene.maxX = qMax(scene.maxX, pt.x());
        scene.minY = qMin(scene.minY, pt.y());
        scene.maxY = qMax(scene.maxY, pt.y());
    }
}

bool addGeoVertex(SmartGeoScene &scene,
                  QVector<QPointF> &target,
                  double x,
                  double y,
                  int maxVertices,
                  bool &hasPoint) {
    if (!std::isfinite(x) || !std::isfinite(y))
        return false;
    if (scene.totalVertices >= maxVertices) {
        scene.truncated = true;
        return false;
    }
    const QPointF pt(x, y);
    target.append(pt);
    updateBounds(scene, pt, hasPoint);
    ++scene.totalVertices;
    return true;
}

QString summarizeJsonProperties(const QJsonObject &props) {
    if (props.isEmpty())
        return {};
    QStringList parts;
    for (auto it = props.constBegin(); it != props.constEnd() && parts.size() < 4; ++it) {
        const QString v = it.value().isString() ? it.value().toString()
                        : it.value().isDouble() ? QString::number(it.value().toDouble())
                        : it.value().isBool() ? (it.value().toBool() ? QStringLiteral("true") : QStringLiteral("false"))
                        : QString{};
        if (!v.isEmpty())
            parts.append(it.key() + QLatin1Char('=') + v.left(32));
    }
    return parts.join(QStringLiteral(", "));
}

bool parseGeoJsonCoordinate(const QJsonValue &val, double &x, double &y) {
    if (!val.isArray())
        return false;
    const QJsonArray arr = val.toArray();
    if (arr.size() < 2 || !arr.at(0).isDouble() || !arr.at(1).isDouble())
        return false;
    x = arr.at(0).toDouble();
    y = arr.at(1).toDouble();
    return std::isfinite(x) && std::isfinite(y);
}

void parseGeoJsonGeometryObject(const QJsonObject &obj,
                                SmartGeoScene &scene,
                                bool &hasPoint,
                                int maxVertices,
                                int depth,
                                const QString &label,
                                const QString &propSummary) {
    if (depth > kMaxGeoDepth || scene.truncated)
        return;
    const QString type = obj.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("FeatureCollection")) {
        if (scene.geometryType.isEmpty())
            scene.geometryType = type;
        const QJsonArray features = obj.value(QStringLiteral("features")).toArray();
        for (int i = 0; i < features.size() && !scene.truncated; ++i) {
            if (features.at(i).isObject())
                parseGeoJsonGeometryObject(features.at(i).toObject(), scene, hasPoint, maxVertices, depth + 1, {}, {});
        }
        return;
    }
    if (type == QLatin1String("Feature")) {
        if (scene.geometryType.isEmpty())
            scene.geometryType = type;
        const QJsonObject props = obj.value(QStringLiteral("properties")).toObject();
        QString featLabel = props.value(QStringLiteral("name")).toString();
        if (featLabel.isEmpty())
            featLabel = props.value(QStringLiteral("title")).toString();
        if (featLabel.isEmpty())
            featLabel = props.value(QStringLiteral("id")).toString();
        if (featLabel.isEmpty() && obj.contains(QStringLiteral("id")))
            featLabel = obj.value(QStringLiteral("id")).toVariant().toString();
        const QString summary = summarizeJsonProperties(props);
        if (obj.value(QStringLiteral("geometry")).isObject()) {
            ++scene.featureCount;
            parseGeoJsonGeometryObject(obj.value(QStringLiteral("geometry")).toObject(), scene, hasPoint, maxVertices, depth + 1, featLabel, summary);
        }
        return;
    }
    if (type == QLatin1String("GeometryCollection")) {
        if (scene.geometryType.isEmpty())
            scene.geometryType = type;
        const QJsonArray geoms = obj.value(QStringLiteral("geometries")).toArray();
        for (int i = 0; i < geoms.size() && !scene.truncated; ++i) {
            if (geoms.at(i).isObject())
                parseGeoJsonGeometryObject(geoms.at(i).toObject(), scene, hasPoint, maxVertices, depth + 1, label, propSummary);
        }
        return;
    }

    const QJsonValue coordsVal = obj.value(QStringLiteral("coordinates"));
    if (!coordsVal.isArray())
        return;
    if (scene.geometryType.isEmpty())
        scene.geometryType = type;
    if (depth == 0)
        scene.featureCount = qMax(1, scene.featureCount);

    const QJsonArray coords = coordsVal.toArray();
    auto parseLine = [&](const QJsonArray &lineArr, SmartGeoShapeKind kind) {
        SmartGeoShape shape;
        shape.kind = kind;
        shape.label = label;
        shape.propertiesSummary = propSummary;
        QVector<QPointF> pts;
        pts.reserve(lineArr.size());
        for (int i = 0; i < lineArr.size(); ++i) {
            double x = 0.0, y = 0.0;
            if (parseGeoJsonCoordinate(lineArr.at(i), x, y)) {
                if (!addGeoVertex(scene, pts, x, y, maxVertices, hasPoint))
                    break;
            }
        }
        if (!pts.isEmpty()) {
            shape.rings.append(std::move(pts));
            scene.shapes.append(std::move(shape));
        }
    };

    auto parsePolygon = [&](const QJsonArray &polyArr) {
        SmartGeoShape shape;
        shape.kind = SmartGeoShapeKind::Polygon;
        shape.label = label;
        shape.propertiesSummary = propSummary;
        for (int r = 0; r < polyArr.size() && !scene.truncated; ++r) {
            if (!polyArr.at(r).isArray())
                continue;
            const QJsonArray ringArr = polyArr.at(r).toArray();
            QVector<QPointF> pts;
            pts.reserve(ringArr.size());
            for (int i = 0; i < ringArr.size(); ++i) {
                double x = 0.0, y = 0.0;
                if (parseGeoJsonCoordinate(ringArr.at(i), x, y)) {
                    if (!addGeoVertex(scene, pts, x, y, maxVertices, hasPoint))
                        break;
                }
            }
            if (!pts.isEmpty())
                shape.rings.append(std::move(pts));
        }
        if (!shape.rings.isEmpty())
            scene.shapes.append(std::move(shape));
    };

    if (type == QLatin1String("Point")) {
        double x = 0.0, y = 0.0;
        if (parseGeoJsonCoordinate(coordsVal, x, y)) {
            SmartGeoShape shape;
            shape.kind = SmartGeoShapeKind::Point;
            shape.label = label;
            shape.propertiesSummary = propSummary;
            QVector<QPointF> pts;
            if (addGeoVertex(scene, pts, x, y, maxVertices, hasPoint)) {
                shape.rings.append(std::move(pts));
                scene.shapes.append(std::move(shape));
            }
        }
    } else if (type == QLatin1String("MultiPoint")) {
        for (int i = 0; i < coords.size() && !scene.truncated; ++i) {
            double x = 0.0, y = 0.0;
            if (parseGeoJsonCoordinate(coords.at(i), x, y)) {
                SmartGeoShape shape;
                shape.kind = SmartGeoShapeKind::Point;
                shape.label = label;
                shape.propertiesSummary = propSummary;
                QVector<QPointF> pts;
                if (addGeoVertex(scene, pts, x, y, maxVertices, hasPoint)) {
                    shape.rings.append(std::move(pts));
                    scene.shapes.append(std::move(shape));
                }
            }
        }
    } else if (type == QLatin1String("LineString")) {
        parseLine(coords, SmartGeoShapeKind::Polyline);
    } else if (type == QLatin1String("MultiLineString")) {
        for (int i = 0; i < coords.size() && !scene.truncated; ++i) {
            if (coords.at(i).isArray())
                parseLine(coords.at(i).toArray(), SmartGeoShapeKind::Polyline);
        }
    } else if (type == QLatin1String("Polygon")) {
        parsePolygon(coords);
    } else if (type == QLatin1String("MultiPolygon")) {
        for (int i = 0; i < coords.size() && !scene.truncated; ++i) {
            if (coords.at(i).isArray())
                parsePolygon(coords.at(i).toArray());
        }
    }
}

class WktCursor final {
public:
    explicit WktCursor(const QString &src) : s_(src) {}

    void skipWs() {
        while (pos_ < s_.size() && s_.at(pos_).isSpace())
            ++pos_;
    }

    bool consumeChar(QChar expected) {
        skipWs();
        if (pos_ < s_.size() && s_.at(pos_) == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    QChar peek() {
        skipWs();
        return pos_ < s_.size() ? s_.at(pos_) : QChar();
    }

    QString readWord() {
        skipWs();
        const int start = pos_;
        while (pos_ < s_.size() && (s_.at(pos_).isLetter() || s_.at(pos_) == QLatin1Char('_')))
            ++pos_;
        return s_.mid(start, pos_ - start).toUpper();
    }

    bool readNumber(double &out) {
        skipWs();
        const int start = pos_;
        if (pos_ < s_.size() && (s_.at(pos_) == QLatin1Char('-') || s_.at(pos_) == QLatin1Char('+')))
            ++pos_;
        bool hasDigit = false;
        while (pos_ < s_.size() && s_.at(pos_).isDigit()) {
            hasDigit = true;
            ++pos_;
        }
        if (pos_ < s_.size() && s_.at(pos_) == QLatin1Char('.')) {
            ++pos_;
            while (pos_ < s_.size() && s_.at(pos_).isDigit()) {
                hasDigit = true;
                ++pos_;
            }
        }
        if (pos_ < s_.size() && (s_.at(pos_) == QLatin1Char('e') || s_.at(pos_) == QLatin1Char('E'))) {
            ++pos_;
            if (pos_ < s_.size() && (s_.at(pos_) == QLatin1Char('-') || s_.at(pos_) == QLatin1Char('+')))
                ++pos_;
            while (pos_ < s_.size() && s_.at(pos_).isDigit())
                ++pos_;
        }
        if (!hasDigit)
            return false;
        bool ok = false;
        out = s_.mid(start, pos_ - start).toDouble(&ok);
        return ok && std::isfinite(out);
    }

    bool readPointCoords(double &x, double &y) {
        if (!readNumber(x) || !readNumber(y))
            return false;
        // Skip optional Z / M dimensions
        double dummy = 0.0;
        const int saved = pos_;
        if (readNumber(dummy)) {
            const int saved2 = pos_;
            if (!readNumber(dummy))
                pos_ = saved2;
        } else {
            pos_ = saved;
        }
        return true;
    }

    int pos() const { return pos_; }
    void setPos(int p) { pos_ = p; }
    bool atEnd() {
        skipWs();
        return pos_ >= s_.size();
    }

private:
    const QString &s_;
    int pos_ = 0;
};

bool parseWktGeometry(WktCursor &cur,
                      SmartGeoScene &scene,
                      bool &hasPoint,
                      int maxVertices,
                      int depth) {
    if (depth > kMaxGeoDepth || scene.truncated)
        return false;
    const QString kw = cur.readWord();
    if (kw.isEmpty())
        return false;
    if (scene.geometryType.isEmpty())
        scene.geometryType = kw;

    // Optional Z / M / ZM dimension modifiers
    const int afterKw = cur.pos();
    const QString maybeMod = cur.readWord();
    if (maybeMod == QLatin1String("EMPTY")) {
        return true;
    }
    if (maybeMod != QLatin1String("Z") && maybeMod != QLatin1String("M") && maybeMod != QLatin1String("ZM")) {
        cur.setPos(afterKw);
    } else {
        const int afterMod = cur.pos();
        if (cur.readWord() == QLatin1String("EMPTY"))
            return true;
        cur.setPos(afterMod);
    }

    auto readPointSeq = [&](QVector<QPointF> &pts) -> bool {
        if (!cur.consumeChar(QLatin1Char('(')))
            return false;
        do {
            double x = 0.0, y = 0.0;
            if (!cur.readPointCoords(x, y))
                return false;
            if (!addGeoVertex(scene, pts, x, y, maxVertices, hasPoint))
                return true;
        } while (cur.consumeChar(QLatin1Char(',')));
        return cur.consumeChar(QLatin1Char(')'));
    };

    auto readPolygonRings = [&](SmartGeoShape &shape) -> bool {
        if (!cur.consumeChar(QLatin1Char('(')))
            return false;
        do {
            QVector<QPointF> ring;
            if (!readPointSeq(ring))
                return false;
            if (!ring.isEmpty())
                shape.rings.append(std::move(ring));
            if (scene.truncated)
                return true;
        } while (cur.consumeChar(QLatin1Char(',')));
        return cur.consumeChar(QLatin1Char(')'));
    };

    if (kw == QLatin1String("POINT")) {
        if (!cur.consumeChar(QLatin1Char('(')))
            return false;
        double x = 0.0, y = 0.0;
        if (!cur.readPointCoords(x, y))
            return false;
        if (!cur.consumeChar(QLatin1Char(')')))
            return false;
        SmartGeoShape shape;
        shape.kind = SmartGeoShapeKind::Point;
        QVector<QPointF> pts;
        if (addGeoVertex(scene, pts, x, y, maxVertices, hasPoint)) {
            shape.rings.append(std::move(pts));
            scene.shapes.append(std::move(shape));
        }
        return true;
    }
    if (kw == QLatin1String("MULTIPOINT")) {
        if (!cur.consumeChar(QLatin1Char('(')))
            return false;
        do {
            const bool wrapped = cur.consumeChar(QLatin1Char('('));
            double x = 0.0, y = 0.0;
            if (!cur.readPointCoords(x, y))
                return false;
            if (wrapped && !cur.consumeChar(QLatin1Char(')')))
                return false;
            SmartGeoShape shape;
            shape.kind = SmartGeoShapeKind::Point;
            QVector<QPointF> pts;
            if (addGeoVertex(scene, pts, x, y, maxVertices, hasPoint)) {
                shape.rings.append(std::move(pts));
                scene.shapes.append(std::move(shape));
            }
            if (scene.truncated)
                return true;
        } while (cur.consumeChar(QLatin1Char(',')));
        return cur.consumeChar(QLatin1Char(')'));
    }
    if (kw == QLatin1String("LINESTRING")) {
        QVector<QPointF> pts;
        if (!readPointSeq(pts))
            return false;
        if (!pts.isEmpty()) {
            SmartGeoShape shape;
            shape.kind = SmartGeoShapeKind::Polyline;
            shape.rings.append(std::move(pts));
            scene.shapes.append(std::move(shape));
        }
        return true;
    }
    if (kw == QLatin1String("MULTILINESTRING")) {
        if (!cur.consumeChar(QLatin1Char('(')))
            return false;
        do {
            QVector<QPointF> pts;
            if (!readPointSeq(pts))
                return false;
            if (!pts.isEmpty()) {
                SmartGeoShape shape;
                shape.kind = SmartGeoShapeKind::Polyline;
                shape.rings.append(std::move(pts));
                scene.shapes.append(std::move(shape));
            }
            if (scene.truncated)
                return true;
        } while (cur.consumeChar(QLatin1Char(',')));
        return cur.consumeChar(QLatin1Char(')'));
    }
    if (kw == QLatin1String("POLYGON")) {
        SmartGeoShape shape;
        shape.kind = SmartGeoShapeKind::Polygon;
        if (!readPolygonRings(shape))
            return false;
        if (!shape.rings.isEmpty())
            scene.shapes.append(std::move(shape));
        return true;
    }
    if (kw == QLatin1String("MULTIPOLYGON")) {
        if (!cur.consumeChar(QLatin1Char('(')))
            return false;
        do {
            SmartGeoShape shape;
            shape.kind = SmartGeoShapeKind::Polygon;
            if (!readPolygonRings(shape))
                return false;
            if (!shape.rings.isEmpty())
                scene.shapes.append(std::move(shape));
            if (scene.truncated)
                return true;
        } while (cur.consumeChar(QLatin1Char(',')));
        return cur.consumeChar(QLatin1Char(')'));
    }
    if (kw == QLatin1String("GEOMETRYCOLLECTION")) {
        if (!cur.consumeChar(QLatin1Char('(')))
            return false;
        do {
            if (!parseWktGeometry(cur, scene, hasPoint, maxVertices, depth + 1))
                return false;
            if (scene.truncated)
                return true;
        } while (cur.consumeChar(QLatin1Char(',')));
        return cur.consumeChar(QLatin1Char(')'));
    }
    return false;
}

} // namespace

SmartTimestampDecode decodeSmartTimestamp(const QVariant &value,
                                          const QString &columnTypeHint,
                                          qint64 nowEpochMs) {
    SmartTimestampDecode out;
    if (!value.isValid() || value.isNull())
        return out;

    const int type = value.userType();
    if (type == QMetaType::Bool || type == QMetaType::QByteArray ||
        type == QMetaType::QDate || type == QMetaType::QTime || type == QMetaType::QDateTime) {
        return out;
    }

    qint64 raw = 0;
    bool parsed = false;
    if (type == QMetaType::Int || type == QMetaType::UInt ||
        type == QMetaType::Long || type == QMetaType::LongLong ||
        type == QMetaType::ULong || type == QMetaType::ULongLong) {
        raw = value.toLongLong(&parsed);
    } else if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = value.toDouble(&parsed);
        if (parsed && std::isfinite(d) && std::floor(d) == d &&
            d >= -9e18 && d <= 9e18) {
            raw = static_cast<qint64>(d);
        } else {
            parsed = false;
        }
    } else {
        const QString s = value.toString().trimmed();
        if (s.isEmpty() || s.size() > 21)
            return out;
        int start = 0;
        if (s.at(0) == QLatin1Char('-'))
            start = 1;
        if (start >= s.size())
            return out;
        for (int i = start; i < s.size(); ++i) {
            if (!s.at(i).isDigit())
                return out;
        }
        raw = s.toLongLong(&parsed);
    }
    if (!parsed)
        return out;

    const bool hinted = columnHintSuggestsTimestamp(columnTypeHint);
    const qint64 absVal = raw < 0 ? -raw : raw;
    qint64 epochMs = 0;
    QString unitLabel;
    if (absVal >= 100000000000000000LL) { // 18-19 digits: nanoseconds
        epochMs = raw / 1000000LL;
        unitLabel = quesail::trText(QStringLiteral("纳秒"));
    } else if (absVal >= 100000000000000LL) { // 15-17 digits: microseconds
        epochMs = raw / 1000LL;
        unitLabel = quesail::trText(QStringLiteral("微秒"));
    } else if (absVal >= 100000000000LL) { // 12-14 digits: milliseconds
        epochMs = raw;
        unitLabel = quesail::trText(QStringLiteral("毫秒"));
    } else if (absVal >= 1000000000LL || (hinted && absVal >= 100000000LL)) { // 10 digits (or 9 when hinted): seconds
        epochMs = raw * 1000LL;
        unitLabel = quesail::trText(QStringLiteral("秒"));
    } else {
        return out;
    }

    const qint64 epochSec = epochMs / 1000LL;
    const qint64 minSec = hinted ? kMinHintedEpochSec : kMinReasonableEpochSec;
    if (epochSec < minSec || epochSec > kMaxReasonableEpochSec)
        return out;

    const QDateTime utc = utcDateTimeFromMs(epochMs);
    if (!utc.isValid())
        return out;

    out.valid = true;
    out.rawValue = raw;
    out.epochMs = epochMs;
    out.unitLabel = unitLabel;
    out.utcIso = utc.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss.zzzZ"));
    out.localIso = utc.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    out.rfc2822 = utc.toString(Qt::RFC2822Date);
    out.relativeText = formatRelativeDuration(epochMs, currentEpochMsOr(nowEpochMs));
    return out;
}

SmartJwtDecode decodeSmartJwt(const QString &text, qint64 nowEpochMs) {
    SmartJwtDecode out;
    QString raw = text.trimmed();
    if (raw.size() < 20 || raw.size() > 65536)
        return out;
    if (raw.startsWith(QLatin1String("Bearer "), Qt::CaseInsensitive))
        raw = raw.mid(7).trimmed();

    const QStringList parts = raw.split(QLatin1Char('.'));
    if (parts.size() != 3)
        return out;
    if (!isBase64UrlSegment(parts.at(0)) || !isBase64UrlSegment(parts.at(1)) ||
        !isBase64UrlSegment(parts.at(2))) {
        return out;
    }

    bool headerOk = false;
    bool payloadOk = false;
    bool sigOk = false;
    const QByteArray headerBytes = decodeBase64UrlBytes(parts.at(0), &headerOk);
    const QByteArray payloadBytes = decodeBase64UrlBytes(parts.at(1), &payloadOk);
    const QByteArray sigBytes = decodeBase64UrlBytes(parts.at(2), &sigOk);
    if (!headerOk || !payloadOk || headerBytes.isEmpty() || payloadBytes.isEmpty())
        return out;

    QJsonParseError hErr{};
    QJsonParseError pErr{};
    const QJsonDocument hDoc = QJsonDocument::fromJson(headerBytes, &hErr);
    const QJsonDocument pDoc = QJsonDocument::fromJson(payloadBytes, &pErr);
    if (hErr.error != QJsonParseError::NoError || !hDoc.isObject() ||
        pErr.error != QJsonParseError::NoError || !pDoc.isObject()) {
        return out;
    }

    const QJsonObject hObj = hDoc.object();
    const QJsonObject pObj = pDoc.object();
    if (!hObj.contains(QStringLiteral("alg")) && !hObj.contains(QStringLiteral("typ")))
        return out;

    out.valid = true;
    out.headerJson = QString::fromUtf8(hDoc.toJson(QJsonDocument::Indented));
    out.payloadJson = QString::fromUtf8(pDoc.toJson(QJsonDocument::Indented));
    out.algorithm = hObj.value(QStringLiteral("alg")).toString();
    out.tokenType = hObj.value(QStringLiteral("typ")).toString();
    out.keyId = hObj.value(QStringLiteral("kid")).toString();
    out.issuer = pObj.value(QStringLiteral("iss")).toString();
    out.subject = pObj.value(QStringLiteral("sub")).toString();
    const QJsonValue audVal = pObj.value(QStringLiteral("aud"));
    if (audVal.isString()) {
        out.audience = audVal.toString();
    } else if (audVal.isArray()) {
        QStringList auds;
        const QJsonArray arr = audVal.toArray();
        for (int i = 0; i < arr.size(); ++i)
            auds.append(arr.at(i).toString());
        out.audience = auds.join(QStringLiteral(", "));
    }
    out.signatureBytes = sigOk ? sigBytes.size() : 0;

    const qint64 nowSec = currentEpochMsOr(nowEpochMs) / 1000LL;
    qint64 iat = 0;
    qint64 nbf = 0;
    qint64 exp = 0;
    if (extractEpochSecondsFromJson(pObj.value(QStringLiteral("iat")), iat))
        out.issuedAtIso = formatIsoSec(iat);
    if (extractEpochSecondsFromJson(pObj.value(QStringLiteral("nbf")), nbf))
        out.notBeforeIso = formatIsoSec(nbf);
    if (extractEpochSecondsFromJson(pObj.value(QStringLiteral("exp")), exp)) {
        out.expiresAtIso = formatIsoSec(exp);
        if (exp <= nowSec) {
            out.expiryState = JwtExpiryState::Expired;
            out.expirySummary = quesail::trText(QStringLiteral("已过期（%1）"))
                                    .arg(formatRelativeDuration(exp * 1000LL, nowSec * 1000LL));
        } else if (nbf > 0 && nbf > nowSec) {
            out.expiryState = JwtExpiryState::NotYetValid;
            out.expirySummary = quesail::trText(QStringLiteral("尚未生效（%1）"))
                                    .arg(formatRelativeDuration(nbf * 1000LL, nowSec * 1000LL));
        } else {
            out.expiryState = JwtExpiryState::Valid;
            out.expirySummary = quesail::trText(QStringLiteral("有效（%1过期）"))
                                    .arg(formatRelativeDuration(exp * 1000LL, nowSec * 1000LL));
        }
    } else if (nbf > 0 && nbf > nowSec) {
        out.expiryState = JwtExpiryState::NotYetValid;
        out.expirySummary = quesail::trText(QStringLiteral("尚未生效（%1）"))
                                .arg(formatRelativeDuration(nbf * 1000LL, nowSec * 1000LL));
    } else {
        out.expiryState = JwtExpiryState::NoExpiry;
        out.expirySummary = quesail::trText(QStringLiteral("无过期时间"));
    }
    return out;
}

SmartBase64Decode decodeSmartBase64(const QString &text, int maxDecodedBytes) {
    SmartBase64Decode out;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return out;

    QString payload = trimmed;
    bool isDataUri = false;
    QString declaredMime;
    if (trimmed.startsWith(QLatin1String("data:"), Qt::CaseInsensitive)) {
        const int comma = trimmed.indexOf(QLatin1Char(','));
        if (comma > 5) {
            const QString meta = trimmed.mid(5, comma - 5);
            if (meta.endsWith(QLatin1String(";base64"), Qt::CaseInsensitive)) {
                isDataUri = true;
                declaredMime = meta.left(meta.size() - 7).trimmed();
                payload = trimmed.mid(comma + 1);
            }
        }
    }

    // Remove whitespace inside Base64 payload.
    QString compact;
    compact.reserve(payload.size());
    bool hasUrlChars = false;
    bool hasStdChars = false;
    bool hasPadding = false;
    for (int i = 0; i < payload.size(); ++i) {
        const QChar ch = payload.at(i);
        if (ch.isSpace())
            continue;
        const ushort u = ch.unicode();
        if (u == '-' || u == '_') {
            hasUrlChars = true;
        } else if (u == '+' || u == '/') {
            hasStdChars = true;
        } else if (u == '=') {
            hasPadding = true;
        } else if (!((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9'))) {
            return out;
        }
        compact.append(ch);
    }

    if (hasUrlChars && hasStdChars)
        return out;
    if (!isDataUri && compact.size() < 16)
        return out;
    const int capChars = qMax(1024, (maxDecodedBytes / 3 + 2) * 4);
    if (compact.size() > capChars) {
        compact = compact.left(capChars - (capChars % 4));
        out.truncated = true;
    }

    bool ok = false;
    QByteArray decoded;
    if (hasUrlChars) {
        decoded = decodeBase64UrlBytes(compact, &ok);
    } else {
        QByteArray rawB64 = compact.toLatin1();
        if (rawB64.size() % 4 == 1)
            return out;
        while (rawB64.size() % 4 != 0)
            rawB64.append('=');
        const auto res = QByteArray::fromBase64Encoding(rawB64, QByteArray::AbortOnBase64DecodingErrors);
        if (res) {
            decoded = res.decoded;
            ok = true;
        }
    }
    if (!ok || decoded.isEmpty())
        return out;

    if (decoded.size() > maxDecodedBytes) {
        decoded.truncate(maxDecodedBytes);
        out.truncated = true;
    }

    const QString imageMime = detectBlobImageMimeType(decoded);
    const bool hasJsonStructure = [&decoded] {
        const QByteArray t = decoded.trimmed();
        if (!((t.startsWith('{') && t.endsWith('}')) || (t.startsWith('[') && t.endsWith(']'))))
            return false;
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(t, &err);
        return err.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray());
    }();
    const bool hasXml = looksLikeXmlPayload(decoded);
    const bool isUtf8 = isMostlyPrintableUtf8(decoded);

    // False-positive guard for plain ASCII words / snake_case identifiers / hashes without Base64 structure.
    if (!isDataUri && !hasPadding && !hasStdChars &&
        imageMime.isEmpty() && !hasJsonStructure && !hasXml) {
        if (!isUtf8)
            return out;
        bool hasNonWordChar = false;
        const QString decodedStr = QString::fromUtf8(decoded);
        for (int i = 0; i < decodedStr.size(); ++i) {
            const QChar ch = decodedStr.at(i);
            if (!ch.isLetterOrNumber() || ch.unicode() > 127) {
                hasNonWordChar = true;
                break;
            }
        }
        if (!hasNonWordChar)
            return out;
    }

    out.valid = true;
    out.isDataUri = isDataUri;
    out.isBase64Url = hasUrlChars;
    out.decodedBytes = decoded.size();
    out.rawBytes = decoded;

    if (!imageMime.isEmpty()) {
        out.kind = SmartBase64Kind::Image;
        out.mimeType = imageMime;
        out.summary = quesail::trText(QStringLiteral("Base64 图片 · %1 · %2 字节"))
                          .arg(imageMime)
                          .arg(out.decodedBytes);
    } else if (hasJsonStructure) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(decoded.trimmed(), &err);
        out.kind = SmartBase64Kind::Json;
        out.mimeType = declaredMime.isEmpty() ? QStringLiteral("application/json") : declaredMime;
        out.prettyText = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
        out.summary = quesail::trText(QStringLiteral("Base64 JSON · %1 字节")).arg(out.decodedBytes);
    } else if (hasXml) {
        out.kind = SmartBase64Kind::Xml;
        out.mimeType = declaredMime.isEmpty() ? QStringLiteral("application/xml") : declaredMime;
        out.prettyText = QString::fromUtf8(decoded);
        out.summary = quesail::trText(QStringLiteral("Base64 XML/HTML · %1 字节")).arg(out.decodedBytes);
    } else if (isUtf8) {
        out.kind = SmartBase64Kind::Utf8Text;
        out.mimeType = declaredMime.isEmpty() ? QStringLiteral("text/plain") : declaredMime;
        out.prettyText = QString::fromUtf8(decoded);
        out.summary = quesail::trText(QStringLiteral("Base64 文本 · %1 字节")).arg(out.decodedBytes);
    } else {
        out.kind = SmartBase64Kind::Binary;
        out.mimeType = declaredMime.isEmpty() ? QStringLiteral("application/octet-stream") : declaredMime;
        out.summary = quesail::trText(QStringLiteral("Base64 二进制 · %1 字节")).arg(out.decodedBytes);
    }
    return out;
}

SmartGeoScene parseSmartGeoGeometry(const QString &text, int maxVertices) {
    SmartGeoScene scene;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > kMaxGeoInputChars || maxVertices <= 0)
        return scene;

    // 1. GeoJSON check
    if (trimmed.startsWith(QLatin1Char('{')) && trimmed.endsWith(QLatin1Char('}'))) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject root = doc.object();
            const QString type = root.value(QStringLiteral("type")).toString();
            static const QStringList kGeoTypes = {
                QStringLiteral("Point"), QStringLiteral("MultiPoint"),
                QStringLiteral("LineString"), QStringLiteral("MultiLineString"),
                QStringLiteral("Polygon"), QStringLiteral("MultiPolygon"),
                QStringLiteral("GeometryCollection"), QStringLiteral("Feature"),
                QStringLiteral("FeatureCollection")
            };
            if (kGeoTypes.contains(type)) {
                bool hasPoint = false;
                parseGeoJsonGeometryObject(root, scene, hasPoint, maxVertices, 0, {}, {});
                if (!scene.shapes.isEmpty()) {
                    scene.valid = true;
                    scene.formatLabel = QStringLiteral("GeoJSON");
                    return scene;
                }
            }
        }
    }

    // 2. WKT / EWKT check
    QString wkt = trimmed;
    if (wkt.startsWith(QLatin1String("SRID="), Qt::CaseInsensitive)) {
        const int semi = wkt.indexOf(QLatin1Char(';'));
        if (semi > 5) {
            bool sridOk = false;
            const int srid = wkt.mid(5, semi - 5).trimmed().toInt(&sridOk);
            if (sridOk)
                scene.srid = srid;
            wkt = wkt.mid(semi + 1).trimmed();
        }
    }
    const QString upperPrefix = wkt.left(20).toUpper();
    if (upperPrefix.startsWith(QLatin1String("POINT")) ||
        upperPrefix.startsWith(QLatin1String("MULTIPOINT")) ||
        upperPrefix.startsWith(QLatin1String("LINESTRING")) ||
        upperPrefix.startsWith(QLatin1String("MULTILINESTRING")) ||
        upperPrefix.startsWith(QLatin1String("POLYGON")) ||
        upperPrefix.startsWith(QLatin1String("MULTIPOLYGON")) ||
        upperPrefix.startsWith(QLatin1String("GEOMETRYCOLLECTION"))) {
        bool hasPoint = false;
        WktCursor cur(wkt);
        if (parseWktGeometry(cur, scene, hasPoint, maxVertices, 0) && cur.atEnd() && !scene.shapes.isEmpty()) {
            scene.valid = true;
            scene.formatLabel = scene.srid >= 0 ? QStringLiteral("EWKT") : QStringLiteral("WKT");
            scene.featureCount = qMax(1, scene.shapes.size());
            return scene;
        }
    }

    return SmartGeoScene{};
}

std::optional<QString> formatSmartCellHoverPreview(const QVariant &value,
                                                   const QString &columnTypeHint,
                                                   qint64 nowEpochMs) {
    if (!value.isValid() || value.isNull())
        return std::nullopt;
    const int type = value.userType();
    if (type == QMetaType::QByteArray || type == QMetaType::QDateTime ||
        type == QMetaType::QDate || type == QMetaType::QTime || type == QMetaType::Bool) {
        return std::nullopt;
    }

    // Numeric / timestamp string check first (very cheap).
    const SmartTimestampDecode ts = decodeSmartTimestamp(value, columnTypeHint, nowEpochMs);
    if (ts.valid) {
        return quesail::trText(QStringLiteral("时间戳（%1）\n本地: %2（%3）\nUTC:  %4"))
            .arg(ts.unitLabel, ts.localIso, ts.relativeText, ts.utcIso);
    }

    if (type != QMetaType::QString)
        return std::nullopt;
    const QString text = value.toString();
    if (text.size() < 12 || text.size() > kMaxHoverInputChars)
        return std::nullopt;

    const SmartJwtDecode jwt = decodeSmartJwt(text, nowEpochMs);
    if (jwt.valid) {
        QStringList lines;
        QString head = quesail::trText(QStringLiteral("JWT 令牌"));
        if (!jwt.algorithm.isEmpty())
            head += QStringLiteral(" · %1").arg(jwt.algorithm);
        lines.append(head);
        if (!jwt.subject.isEmpty())
            lines.append(quesail::trText(QStringLiteral("主体: %1")).arg(jwt.subject.left(48)));
        lines.append(quesail::trText(QStringLiteral("状态: %1")).arg(jwt.expirySummary));
        return lines.join(QLatin1Char('\n'));
    }

    const SmartGeoScene geo = parseSmartGeoGeometry(text, 2000);
    if (geo.valid) {
        QString line1 = QStringLiteral("%1 · %2").arg(geo.formatLabel, geo.geometryType);
        if (geo.srid >= 0)
            line1 += QStringLiteral(" (SRID %1)").arg(geo.srid);
        const QString line2 = quesail::trText(QStringLiteral("要素 %1 · 顶点 %2%3"))
                                  .arg(geo.featureCount)
                                  .arg(geo.totalVertices)
                                  .arg(geo.truncated ? QStringLiteral("+") : QString{});
        const QString line3 = quesail::trText(QStringLiteral("双击打开侧栏查看地理预览"));
        return line1 + QLatin1Char('\n') + line2 + QLatin1Char('\n') + line3;
    }

    const SmartBase64Decode b64 = decodeSmartBase64(text, 4096);
    if (b64.valid) {
        QStringList lines;
        lines.append(b64.summary);
        if (!b64.prettyText.isEmpty()) {
            const QString snippet = b64.prettyText.simplified().left(120);
            lines.append(snippet + (b64.prettyText.size() > 120 ? QStringLiteral(" …") : QString{}));
        }
        return lines.join(QLatin1Char('\n'));
    }

    return std::nullopt;
}

} // namespace quesail
