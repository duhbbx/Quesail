// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

inline constexpr qint64 kMaxSchemaRegistryBodyBytes = 8 * 1024 * 1024;
inline constexpr int kDefaultSchemaRegistryRequestTimeoutMs = 12000;

struct SchemaVersionRecord {
    QString subject;
    int version = 0;
    int schemaId = 0;
    QString schemaType;
    QString schemaText;
};

struct SchemaCompatibilityResult {
    bool ok = false;
    bool compatible = false;
    QStringList messages;
    QString error;
};

enum class SchemaDiffLineKind {
    Context,
    Added,
    Removed
};

struct SchemaDiffLine {
    SchemaDiffLineKind kind = SchemaDiffLineKind::Context;
    QString text;
};

struct SchemaOpResult {
    bool ok = false;
    int schemaId = 0;
    QString message;
    QString error;
};

// Pure helpers
QString buildSchemaRegistryBaseUrl(const ConnectionProfile &profile);
QString prettyFormatSchemaText(const QString &schemaType, const QString &rawText);
QVector<SchemaDiffLine> computeSchemaLineDiff(const QString &oldText,
                                              const QString &newText,
                                              int maxLines = 2000);
SchemaVersionRecord parseSchemaVersionJson(const QByteArray &json);
SchemaCompatibilityResult parseCompatibilityJson(const QByteArray &json);

// Runtime REST operations (Confluent / Apicurio ccompat / Karapace compatible)
bool testSchemaRegistryConnection(const ConnectionProfile &profile,
                                  QString *infoOut = nullptr,
                                  QString *errorOut = nullptr,
                                  int timeoutMs = 6000);
QStringList listSchemaSubjects(const ConnectionProfile &profile,
                               QString *errorOut = nullptr);
QVector<int> listSubjectVersions(const ConnectionProfile &profile,
                                 const QString &subject,
                                 QString *errorOut = nullptr);
SchemaVersionRecord fetchSchemaVersion(const ConnectionProfile &profile,
                                       const QString &subject,
                                       int version,
                                       QString *errorOut = nullptr);
QString fetchSubjectCompatibilityLevel(const ConnectionProfile &profile,
                                       const QString &subject,
                                       QString *errorOut = nullptr);
SchemaCompatibilityResult checkSchemaCompatibility(
    const ConnectionProfile &profile,
    const QString &subject,
    const QString &schemaType,
    const QString &schemaText,
    const QString &targetVersion = QStringLiteral("latest"));
SchemaOpResult registerSchemaVersion(const ConnectionProfile &profile,
                                     const QString &subject,
                                     const QString &schemaType,
                                     const QString &schemaText);
SchemaOpResult deleteSubjectVersion(const ConnectionProfile &profile,
                                    const QString &subject,
                                    int version);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::SchemaVersionRecord)
Q_DECLARE_METATYPE(quesail::SchemaCompatibilityResult)
Q_DECLARE_METATYPE(quesail::SchemaDiffLine)
Q_DECLARE_METATYPE(quesail::SchemaOpResult)
