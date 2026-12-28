// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <optional>

namespace quesail {

struct SmartTimestampDecode {
    bool valid = false;
    qint64 rawValue = 0;
    qint64 epochMs = 0;
    QString unitLabel;
    QString utcIso;
    QString localIso;
    QString rfc2822;
    QString relativeText;
};

SmartTimestampDecode decodeSmartTimestamp(const QVariant &value,
                                          const QString &columnTypeHint = {},
                                          qint64 nowEpochMs = -1);

enum class JwtExpiryState {
    NoExpiry,
    Valid,
    Expired,
    NotYetValid
};

struct SmartJwtDecode {
    bool valid = false;
    QString headerJson;
    QString payloadJson;
    QString algorithm;
    QString tokenType;
    QString issuer;
    QString subject;
    QString audience;
    QString keyId;
    QString issuedAtIso;
    QString notBeforeIso;
    QString expiresAtIso;
    JwtExpiryState expiryState = JwtExpiryState::NoExpiry;
    QString expirySummary;
    int signatureBytes = 0;
};

SmartJwtDecode decodeSmartJwt(const QString &text, qint64 nowEpochMs = -1);

enum class SmartBase64Kind {
    Invalid,
    Json,
    Xml,
    Utf8Text,
    Image,
    Binary
};

struct SmartBase64Decode {
    bool valid = false;
    SmartBase64Kind kind = SmartBase64Kind::Invalid;
    bool isDataUri = false;
    bool isBase64Url = false;
    bool truncated = false;
    QString mimeType;
    int decodedBytes = 0;
    QByteArray rawBytes;
    QString prettyText;
    QString summary;
};

SmartBase64Decode decodeSmartBase64(const QString &text, int maxDecodedBytes = 1048576);

enum class SmartGeoShapeKind {
    Point,
    Polyline,
    Polygon
};

struct SmartGeoShape {
    SmartGeoShapeKind kind = SmartGeoShapeKind::Point;
    QVector<QVector<QPointF>> rings; // For Point/Polyline: single vector at rings[0]. For Polygon: outer + holes.
    QString label;
    QString propertiesSummary;
};

struct SmartGeoScene {
    bool valid = false;
    QString formatLabel;
    QString geometryType;
    int srid = -1;
    QVector<SmartGeoShape> shapes;
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    int featureCount = 0;
    int totalVertices = 0;
    bool truncated = false;
    QString error;
};

SmartGeoScene parseSmartGeoGeometry(const QString &text, int maxVertices = 50000);

std::optional<QString> formatSmartCellHoverPreview(const QVariant &value,
                                                   const QString &columnTypeHint = {},
                                                   qint64 nowEpochMs = -1);

} // namespace quesail
