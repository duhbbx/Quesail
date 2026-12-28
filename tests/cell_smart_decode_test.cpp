// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cell_smart_decode.hpp"
#include "quesail/grid_analytics.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

class CellSmartDecodeTest final : public QObject {
    Q_OBJECT

private slots:
    void decodesUnixTimestampsAllUnits() {
        const qint64 fixedNowMs = 1700000000000LL; // 2023-11-14T22:13:20.000Z

        const auto sec = quesail::decodeSmartTimestamp(QVariant(qint64(1700000000LL)), {}, fixedNowMs);
        QVERIFY(sec.valid);
        QCOMPARE(sec.epochMs, 1700000000000LL);
        QCOMPARE(sec.unitLabel, QStringLiteral("秒"));
        QVERIFY(sec.utcIso.startsWith(QStringLiteral("2023-11-14T22:13:20")));

        const auto ms = quesail::decodeSmartTimestamp(QVariant(QStringLiteral("1699996400000")), {}, fixedNowMs);
        QVERIFY(ms.valid);
        QCOMPARE(ms.epochMs, 1699996400000LL);
        QCOMPARE(ms.unitLabel, QStringLiteral("毫秒"));
        QVERIFY(ms.relativeText.contains(QStringLiteral("1")));

        const auto us = quesail::decodeSmartTimestamp(QVariant(qint64(1700000000123000LL)), {}, fixedNowMs);
        QVERIFY(us.valid);
        QCOMPARE(us.epochMs, 1700000000123LL);
        QCOMPARE(us.unitLabel, QStringLiteral("微秒"));

        const auto ns = quesail::decodeSmartTimestamp(QVariant(qint64(1700000000123456789LL)), {}, fixedNowMs);
        QVERIFY(ns.valid);
        QCOMPARE(ns.epochMs, 1700000000123LL);
        QCOMPARE(ns.unitLabel, QStringLiteral("纳秒"));

        // Plain small integers should not falsely trigger timestamp decoding.
        QVERIFY(!quesail::decodeSmartTimestamp(QVariant(42)).valid);
        QVERIFY(!quesail::decodeSmartTimestamp(QVariant(QStringLiteral("hello"))).valid);
    }

    void decodesJwtAndExpiryStates() {
        const auto toB64Url = [](const QByteArray &raw) {
            return QString::fromLatin1(raw.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
        };
        const QByteArray header = QJsonDocument(QJsonObject{
            {QStringLiteral("alg"), QStringLiteral("HS256")},
            {QStringLiteral("typ"), QStringLiteral("JWT")}
        }).toJson(QJsonDocument::Compact);
        const QByteArray payload = QJsonDocument(QJsonObject{
            {QStringLiteral("sub"), QStringLiteral("alice")},
            {QStringLiteral("iss"), QStringLiteral("quesail-auth")},
            {QStringLiteral("iat"), 1700000000},
            {QStringLiteral("exp"), 1700003600}
        }).toJson(QJsonDocument::Compact);
        const QString token = QStringLiteral("Bearer %1.%2.%3")
                                  .arg(toB64Url(header), toB64Url(payload), toB64Url(QByteArray("signature123456")));

        const auto validJwt = quesail::decodeSmartJwt(token, 1700001000000LL);
        QVERIFY(validJwt.valid);
        QCOMPARE(validJwt.algorithm, QStringLiteral("HS256"));
        QCOMPARE(validJwt.subject, QStringLiteral("alice"));
        QCOMPARE(validJwt.issuer, QStringLiteral("quesail-auth"));
        QCOMPARE(validJwt.expiryState, quesail::JwtExpiryState::Valid);

        const auto expiredJwt = quesail::decodeSmartJwt(token, 1700009000000LL);
        QVERIFY(expiredJwt.valid);
        QCOMPARE(expiredJwt.expiryState, quesail::JwtExpiryState::Expired);
        QVERIFY(expiredJwt.expirySummary.contains(QStringLiteral("过期")));

        QVERIFY(!quesail::decodeSmartJwt(QStringLiteral("not.a.jwt")).valid);
    }

    void decodesBase64WithFalsePositiveGuard() {
        const QByteArray jsonPayload = R"({"user":"bob","role":"dba"})";
        const QString encoded = QString::fromLatin1(jsonPayload.toBase64());
        const auto dec = quesail::decodeSmartBase64(encoded);
        QVERIFY(dec.valid);
        QCOMPARE(dec.kind, quesail::SmartBase64Kind::Json);
        QVERIFY(dec.prettyText.contains(QStringLiteral("bob")));

        // Data URI PNG magic
        const QByteArray pngMagic("\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR", 16);
        const QString dataUri = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngMagic.toBase64());
        const auto imgDec = quesail::decodeSmartBase64(dataUri);
        QVERIFY(imgDec.valid);
        QVERIFY(imgDec.isDataUri);
        QCOMPARE(imgDec.kind, quesail::SmartBase64Kind::Image);

        // Short plain identifiers must NOT decode.
        QVERIFY(!quesail::decodeSmartBase64(QStringLiteral("short")).valid);
        QVERIFY(!quesail::decodeSmartBase64(QStringLiteral("plain_identifier")).valid);
    }

    void parsesGeoJsonAndWkt() {
        const QString geoJson = QStringLiteral(R"({
            "type": "FeatureCollection",
            "features": [
                {"type":"Feature","properties":{"name":"HQ"},"geometry":{"type":"Point","coordinates":[116.397,39.908]}},
                {"type":"Feature","properties":{},"geometry":{"type":"Polygon","coordinates":[[[0,0],[10,0],[10,10],[0,10],[0,0]]]}}
            ]
        })");
        const auto scene = quesail::parseSmartGeoGeometry(geoJson);
        QVERIFY(scene.valid);
        QCOMPARE(scene.formatLabel, QStringLiteral("GeoJSON"));
        QCOMPARE(scene.featureCount, 2);
        QCOMPARE(scene.shapes.size(), 2);
        QVERIFY(scene.maxX >= 116.39);
        QVERIFY(scene.minY <= 0.0);

        const auto ewkt = quesail::parseSmartGeoGeometry(
            QStringLiteral("SRID=4326;LINESTRING(120.1 30.2, 121.4 31.2)"));
        QVERIFY(ewkt.valid);
        QCOMPARE(ewkt.formatLabel, QStringLiteral("EWKT"));
        QCOMPARE(ewkt.srid, 4326);
        QCOMPARE(ewkt.geometryType, QStringLiteral("LINESTRING"));
        QCOMPARE(ewkt.totalVertices, 2);
    }

    void formatsHoverPreviewsAndSelectionDistinct() {
        const auto tsTip = quesail::formatSmartCellHoverPreview(QVariant(qint64(1700000000LL)), {}, 1700000000000LL);
        QVERIFY(tsTip.has_value());
        QVERIFY(tsTip->contains(QStringLiteral("UTC")));

        const auto stats = quesail::computeSelectionSummary(QVector<QVariant>{10, 20, 10, QVariant()});
        QCOMPARE(stats.nonNullCells, qint64(3));
        QCOMPARE(stats.distinctValues, qint64(2));
        QCOMPARE(stats.sum, 40.0);
        QVERIFY(stats.formattedStatus.contains(QStringLiteral("去重 2")));
    }
};

QTEST_MAIN(CellSmartDecodeTest)
#include "cell_smart_decode_test.moc"
