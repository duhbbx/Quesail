// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/schema_payload_codec.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

namespace {

void appendVarint(QByteArray &out, quint64 value) {
    do {
        unsigned char b = static_cast<unsigned char>(value & 0x7FU);
        value >>= 7;
        if (value != 0)
            b |= 0x80U;
        out.append(static_cast<char>(b));
    } while (value != 0);
}

void appendZigzag(QByteArray &out, qint64 value) {
    const quint64 encoded = (static_cast<quint64>(value) << 1) ^
                            (value < 0 ? ~0ULL : 0ULL);
    appendVarint(out, encoded);
}

void appendProtoTag(QByteArray &out, int fieldNo, int wireType) {
    appendVarint(out, static_cast<quint64>((fieldNo << 3) | wireType));
}

void appendProtoBytes(QByteArray &out, int fieldNo, const QByteArray &data) {
    appendProtoTag(out, fieldNo, 2);
    appendVarint(out, static_cast<quint64>(data.size()));
    out.append(data);
}

void appendAvroString(QByteArray &out, const QByteArray &utf8) {
    appendZigzag(out, utf8.size());
    out.append(utf8);
}

void appendBeUint32(QByteArray &out, quint32 v) {
    out.append(static_cast<char>((v >> 24) & 0xFFU));
    out.append(static_cast<char>((v >> 16) & 0xFFU));
    out.append(static_cast<char>((v >> 8) & 0xFFU));
    out.append(static_cast<char>(v & 0xFFU));
}

void appendBeUint64(QByteArray &out, quint64 v) {
    appendBeUint32(out, static_cast<quint32>(v >> 32));
    appendBeUint32(out, static_cast<quint32>(v & 0xFFFFFFFFULL));
}

QByteArray makeOrderProtoBytes() {
    QByteArray addr;
    appendProtoBytes(addr, 1, QByteArray("Beijing"));

    QByteArray packedScores;
    appendVarint(packedScores, 10);
    appendVarint(packedScores, 20);
    appendVarint(packedScores, 30);

    QByteArray mapEntry1;
    appendProtoBytes(mapEntry1, 1, QByteArray("apple"));
    appendProtoTag(mapEntry1, 2, 0);
    appendVarint(mapEntry1, 3);

    QByteArray msg;
    appendProtoBytes(msg, 1, QByteArray("ORD-1001"));
    appendProtoTag(msg, 2, 0);
    appendVarint(msg, 2); // PAID
    appendProtoTag(msg, 3, 0);
    appendZigzag(msg, -42); // sint32 delta
    appendProtoBytes(msg, 4, addr); // nested message
    appendProtoBytes(msg, 5, packedScores); // repeated packed int32
    appendProtoBytes(msg, 6, mapEntry1); // map<string, int32>
    return msg;
}

} // namespace

class SchemaPayloadCodecTest final : public QObject {
    Q_OBJECT

private slots:
    void init() {
        quesail::SchemaPayloadRegistry::instance().clear();
    }

    void decodesProto3WithNestedEnumPackedZigzagAndMap() {
        const QString proto = QStringLiteral(R"(
            syntax = "proto3";
            package demo.v1;

            enum OrderStatus {
                UNKNOWN = 0;
                PENDING = 1;
                PAID = 2;
            }

            message Order {
                message Address {
                    string city = 1;
                }
                string id = 1;
                OrderStatus status = 2;
                sint32 delta = 3;
                Address address = 4;
                repeated int32 scores = 5;
                map<string, int32> counts = 6;
            }
        )");

        quesail::SchemaDecodeRequest req;
        req.format = quesail::SchemaPayloadFormat::ProtobufSchema;
        req.inlineSchema = proto;
        const auto res = quesail::decodeBinaryPayloadWithSchema(makeOrderProtoBytes(), req);
        QVERIFY2(res.ok, qPrintable(res.error));
        QCOMPARE(res.format, QStringLiteral("protobuf-schema"));

        const QJsonObject obj = QJsonDocument::fromJson(res.jsonText.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("id")).toString(), QStringLiteral("ORD-1001"));
        QCOMPARE(obj.value(QStringLiteral("status")).toString(), QStringLiteral("PAID"));
        QCOMPARE(obj.value(QStringLiteral("delta")).toInt(), -42);
        QCOMPARE(obj.value(QStringLiteral("address")).toObject().value(QStringLiteral("city")).toString(),
                 QStringLiteral("Beijing"));
        const QJsonArray scores = obj.value(QStringLiteral("scores")).toArray();
        QCOMPARE(int(scores.size()), 3);
        QCOMPARE(scores.at(0).toInt(), 10);
        QCOMPARE(scores.at(2).toInt(), 30);
        QCOMPARE(obj.value(QStringLiteral("counts")).toObject().value(QStringLiteral("apple")).toInt(), 3);
    }

    void decodesAvroBinaryRecordUnionArrayAndEnum() {
        const QString avsc = QStringLiteral(R"({
            "type": "record",
            "name": "UserEvent",
            "namespace": "com.quesail",
            "fields": [
                {"name": "id", "type": "long"},
                {"name": "note", "type": ["null", "string"]},
                {"name": "role", "type": {"type": "enum", "name": "Role", "symbols": ["GUEST", "ADMIN"]}},
                {"name": "tags", "type": {"type": "array", "items": "string"}},
                {"name": "active", "type": "boolean"}
            ]
        })");

        QByteArray payload;
        appendZigzag(payload, 9001);
        appendZigzag(payload, 1); // union branch index 1 = "string"
        appendAvroString(payload, QByteArray("hello avro"));
        appendZigzag(payload, 1); // ADMIN
        appendZigzag(payload, 2); // array block count = 2
        appendAvroString(payload, QByteArray("alpha"));
        appendAvroString(payload, QByteArray("beta"));
        appendZigzag(payload, 0); // end of array
        payload.append(char(1));  // boolean true

        quesail::SchemaDecodeRequest req;
        req.format = quesail::SchemaPayloadFormat::AvroSchema;
        req.inlineSchema = avsc;
        const auto res = quesail::decodeBinaryPayloadWithSchema(payload, req);
        QVERIFY2(res.ok, qPrintable(res.error));

        const QJsonObject obj = QJsonDocument::fromJson(res.jsonText.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("id")).toInt(), 9001);
        QCOMPARE(obj.value(QStringLiteral("note")).toString(), QStringLiteral("hello avro"));
        QCOMPARE(obj.value(QStringLiteral("role")).toString(), QStringLiteral("ADMIN"));
        QCOMPARE(int(obj.value(QStringLiteral("tags")).toArray().size()), 2);
        QCOMPARE(obj.value(QStringLiteral("active")).toBool(), true);
    }

    void decodesAvroOcfNullCodecBlocks() {
        const QByteArray schemaJson = R"({"type":"record","name":"Item","fields":[{"name":"name","type":"string"},{"name":"qty","type":"int"}]})";
        const QByteArray sync("0123456789ABCDEF", 16);

        QByteArray ocf("Obj\x01", 4);
        appendZigzag(ocf, 2); // 2 metadata entries
        appendAvroString(ocf, QByteArray("avro.schema"));
        appendAvroString(ocf, schemaJson);
        appendAvroString(ocf, QByteArray("avro.codec"));
        appendAvroString(ocf, QByteArray("null"));
        appendZigzag(ocf, 0); // end metadata map
        ocf.append(sync);

        QByteArray block;
        appendAvroString(block, QByteArray("widget"));
        appendZigzag(block, 4);
        appendAvroString(block, QByteArray("gadget"));
        appendZigzag(block, 7);

        appendZigzag(ocf, 2); // 2 objects
        appendZigzag(ocf, block.size());
        ocf.append(block);
        ocf.append(sync);

        const auto res = quesail::decodeBinaryPayloadWithSchema(ocf);
        QVERIFY2(res.ok, qPrintable(res.error));
        QCOMPARE(res.format, QStringLiteral("avro-ocf"));

        const QJsonArray arr = QJsonDocument::fromJson(res.jsonText.toUtf8()).array();
        QCOMPARE(int(arr.size()), 2);
        QCOMPARE(arr.at(0).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("widget"));
        QCOMPARE(arr.at(1).toObject().value(QStringLiteral("qty")).toInt(), 7);
    }

    void decodesRfc8949CborTypesAndIndefiniteContainers() {
        // {"n": -5, "h": 1.5 (float16), "arr": [1, "hi"] (indefinite), "ok": true}
        QByteArray cbor;
        cbor.append(char(0xA4)); // map(4)
        cbor.append(char(0x61)); cbor.append('n');
        cbor.append(char(0x24)); // -1 - 4 = -5
        cbor.append(char(0x61)); cbor.append('h');
        cbor.append(char(0xF9)); cbor.append(char(0x3E)); cbor.append(char(0x00)); // float16 1.5
        cbor.append(char(0x63)); cbor.append("arr", 3);
        cbor.append(char(0x9F)); // indefinite array
        cbor.append(char(0x01)); // 1
        cbor.append(char(0x62)); cbor.append("hi", 2);
        cbor.append(char(0xFF)); // break
        cbor.append(char(0x62)); cbor.append("ok", 2);
        cbor.append(char(0xF5)); // true

        QString err;
        const QString json = quesail::decodeCborPreview(cbor, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        const QJsonObject obj = QJsonDocument::fromJson(json.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("n")).toInt(), -5);
        QCOMPARE(obj.value(QStringLiteral("h")).toDouble(), 1.5);
        QCOMPARE(obj.value(QStringLiteral("ok")).toBool(), true);
        const QJsonArray arr = obj.value(QStringLiteral("arr")).toArray();
        QCOMPARE(int(arr.size()), 2);
        QCOMPARE(arr.at(1).toString(), QStringLiteral("hi"));
    }

    void resolvesConfluentHeaderAndApicurioHeaderAndRegistryRoundTrip() {
        quesail::SchemaEntry entry;
        entry.name = QStringLiteral("metric-v1");
        entry.format = quesail::SchemaPayloadFormat::AvroSchema;
        entry.registryId = 42;
        entry.subject = QStringLiteral("metrics-value");
        entry.sourceText = QStringLiteral(
            R"({"type":"record","name":"Metric","fields":[{"name":"k","type":"string"},{"name":"v","type":"int"}]})");
        quesail::SchemaPayloadRegistry::instance().addOrUpdate(entry);

        const QJsonObject exported = quesail::SchemaPayloadRegistry::instance().exportJson();
        quesail::SchemaPayloadRegistry::instance().clear();
        QVERIFY(quesail::SchemaPayloadRegistry::instance().list().isEmpty());
        QVERIFY(quesail::SchemaPayloadRegistry::instance().importJson(exported));

        QByteArray wire;
        wire.append('\x00');
        appendBeUint32(wire, 42);
        appendAvroString(wire, QByteArray("cpu"));
        appendZigzag(wire, 88);

        const auto hdr = quesail::parseConfluentWireHeader(wire);
        QVERIFY(hdr.present);
        QCOMPARE(hdr.schemaId, 42);
        QCOMPARE(hdr.payloadOffset, 5);

        const auto res = quesail::decodeBinaryPayloadWithSchema(wire);
        QVERIFY2(res.ok, qPrintable(res.error));
        QCOMPARE(res.schemaId, 42);
        QCOMPARE(res.schemaName, QStringLiteral("metric-v1"));
        const QJsonObject obj = QJsonDocument::fromJson(res.jsonText.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("k")).toString(), QStringLiteral("cpu"));
        QCOMPARE(obj.value(QStringLiteral("v")).toInt(), 88);

        QByteArray apicurio;
        apicurio.append('\x00');
        appendBeUint64(apicurio, 1234567890123ULL);
        apicurio.append("payload", 7);
        const auto ahdr = quesail::parseApicurioWireHeader(apicurio);
        QVERIFY(ahdr.present);
        QCOMPARE(ahdr.globalId, quint64(1234567890123ULL));
        QCOMPARE(ahdr.payloadOffset, 9);
    }

    void rejectsMalformedTruncatedAndDeeplyNestedInputsSafely() {
        // Truncated CBOR string
        QString err;
        const QString truncatedCbor = quesail::decodeCborPreview(QByteArray::fromHex("656162"), &err);
        QVERIFY(truncatedCbor.isEmpty());
        QVERIFY(!err.isEmpty());

        // Deeply nested CBOR arrays beyond maxDepth
        QByteArray deep(40, char(0x81)); // array(1) * 40
        deep.append(char(0x00));
        err.clear();
        QVERIFY(quesail::decodeCborPreview(deep, &err, 8).isEmpty());
        QVERIFY(!err.isEmpty());

        // Unterminated indefinite CBOR array
        err.clear();
        QVERIFY(quesail::decodeCborPreview(QByteArray::fromHex("9F0102"), &err).isEmpty());
        QVERIFY(!err.isEmpty());

        // Invalid Avro OCF magic
        quesail::SchemaDecodeRequest ocfReq;
        ocfReq.format = quesail::SchemaPayloadFormat::AvroOcf;
        QVERIFY(!quesail::decodeBinaryPayloadWithSchema(QByteArray("BAD\x01"), ocfReq).ok);

        // Truncated Protobuf varint
        quesail::SchemaDecodeRequest pReq;
        pReq.format = quesail::SchemaPayloadFormat::ProtobufSchema;
        pReq.inlineSchema = QStringLiteral("syntax = \"proto3\"; message M { int32 a = 1; }");
        QVERIFY(!quesail::decodeBinaryPayloadWithSchema(QByteArray::fromHex("088080"), pReq).ok);
    }
};

QTEST_MAIN(SchemaPayloadCodecTest)
#include "schema_payload_codec_test.moc"
