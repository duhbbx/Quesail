// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

inline constexpr int kMaxSchemaPayloadOutputBytes = 1024 * 1024;
inline constexpr int kMaxSchemaPayloadDepth = 16;
inline constexpr int kMaxSchemaRegistryResponseBytes = 2 * 1024 * 1024;
inline constexpr int kDefaultSchemaRegistryTimeoutMs = 5000;

enum class SchemaPayloadFormat {
    Auto,
    ProtobufSchema,
    ProtobufRaw,
    AvroSchema,
    AvroOcf,
    Cbor,
    MsgPack,
    Utf8Json
};

enum class SchemaRegistryKind {
    Confluent,
    Apicurio
};

struct SchemaEntry {
    QString name;
    SchemaPayloadFormat format = SchemaPayloadFormat::ProtobufSchema;
    int registryId = -1;
    QString subject;
    QString sourceText;
};

struct SchemaDecodeRequest {
    SchemaPayloadFormat format = SchemaPayloadFormat::Auto;
    QString schemaName;
    QString inlineSchema;
    int maxOutputBytes = kMaxSchemaPayloadOutputBytes;
    int maxDepth = kMaxSchemaPayloadDepth;
};

struct SchemaDecodeResult {
    bool ok = false;
    QString format;
    QString schemaName;
    int schemaId = -1;
    QString jsonText;
    QString error;
    bool truncated = false;
};

struct ConfluentHeaderInfo {
    bool present = false;
    int schemaId = -1;
    QVector<int> messageIndexes;
    int payloadOffset = 0;
};

struct ApicurioHeaderInfo {
    bool present = false;
    quint64 globalId = 0;
    int payloadOffset = 0;
};

struct SchemaRegistryFetchResult {
    bool ok = false;
    int schemaId = -1;
    QString subject;
    SchemaPayloadFormat format = SchemaPayloadFormat::ProtobufSchema;
    QString schemaText;
    QString error;
};

/// Returns a stable display/serialization name for the payload format.
QString schemaPayloadFormatName(SchemaPayloadFormat format);

/// Parses a format string produced by schemaPayloadFormatName (case-insensitive).
SchemaPayloadFormat schemaPayloadFormatFromName(const QString &name);

/// Extracts the Confluent Schema Registry wire header (0x00 + big-endian uint32 schemaId).
/// When expectMessageIndexes is true, also consumes Protobuf's varint message-index array.
ConfluentHeaderInfo parseConfluentWireHeader(const QByteArray &raw,
                                             bool expectMessageIndexes = false);

/// Extracts the Apicurio v2 wire header (0x00 + big-endian uint64 globalId).
ApicurioHeaderInfo parseApicurioWireHeader(const QByteArray &raw);

/// Bounds-checked RFC 8949 CBOR decoder returning pretty-printed JSON text.
QString decodeCborPreview(const QByteArray &data,
                          QString *errorOut = nullptr,
                          int maxDepth = kMaxSchemaPayloadDepth);

/// Decodes a binary payload using an explicit or auto-detected schema/format.
/// Resolves named schemas and Confluent/Apicurio schema IDs from SchemaPayloadRegistry::instance().
SchemaDecodeResult decodeBinaryPayloadWithSchema(const QByteArray &raw,
                                                 const SchemaDecodeRequest &req = {});

/// Bounded synchronous HTTP fetch for Confluent or Apicurio schema registries.
/// Call from a worker thread when invoked from the desktop GUI.
SchemaRegistryFetchResult fetchSchemaFromRegistry(SchemaRegistryKind kind,
                                                  const QString &baseUrl,
                                                  int schemaId = -1,
                                                  const QString &subject = {},
                                                  int timeoutMs = kDefaultSchemaRegistryTimeoutMs);

/// Lists subjects (Confluent) or artifacts (Apicurio) from a schema registry.
QStringList listSubjectsFromRegistry(SchemaRegistryKind kind,
                                     const QString &baseUrl,
                                     QString *errorOut = nullptr,
                                     int timeoutMs = kDefaultSchemaRegistryTimeoutMs);

/// Thread-safe in-memory store for non-secret .proto and .avsc schemas.
class SchemaPayloadRegistry {
public:
    SchemaPayloadRegistry() = default;
    SchemaPayloadRegistry(const SchemaPayloadRegistry &) = delete;
    SchemaPayloadRegistry &operator=(const SchemaPayloadRegistry &) = delete;

    static SchemaPayloadRegistry &instance();

    void addOrUpdate(const SchemaEntry &entry);
    bool remove(const QString &name);
    void clear();
    QVector<SchemaEntry> list() const;
    bool findByName(const QString &name, SchemaEntry &out) const;
    bool findByRegistryId(int registryId, SchemaEntry &out) const;

    QJsonObject exportJson() const;
    bool importJson(const QJsonObject &obj, QString *errorOut = nullptr);

private:
    mutable QMutex mutex_;
    QVector<SchemaEntry> entries_;
};

} // namespace quesail
