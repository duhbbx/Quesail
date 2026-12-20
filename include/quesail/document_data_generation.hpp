// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_generation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/safe_result.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class DataGenerationTargetKind {
    Relational,
    Elasticsearch,
    MongoDb
};

DataGenerationTargetKind dataGenerationTargetKind(DatabaseKind kind);
bool supportsUnifiedDataGeneration(DatabaseKind kind);

enum class DocumentIdStrategy {
    ServerAuto,
    UuidV4,
    Ulid,
    SequentialInt,
    SequentialPrefix
};

enum class DocumentOutputMode {
    DirectWrite,
    ScriptOnly
};

struct DocumentFieldSpec {
    QString name;
    QString fieldType;
    QString ruleKind;
    QString ruleParam;
    int nullPercent = 0;

    bool operator==(const DocumentFieldSpec &other) const {
        return name == other.name && fieldType == other.fieldType &&
               ruleKind == other.ruleKind && ruleParam == other.ruleParam &&
               nullPercent == other.nullPercent;
    }
    bool operator!=(const DocumentFieldSpec &other) const { return !(*this == other); }
};

struct DocumentGenerationSpec {
    DataGenerationTargetKind targetKind = DataGenerationTargetKind::Elasticsearch;
    QString database;
    QString targetObject;
    qint64 count = 100;
    quint64 seed = 1;
    int batchSize = 500;
    DocumentIdStrategy idStrategy = DocumentIdStrategy::ServerAuto;
    QString idPrefix = QStringLiteral("doc_");
    QString esRefreshPolicy = QStringLiteral("wait_for");
    QString esRoutingField;
    bool mongoOrdered = true;
    DocumentOutputMode outputMode = DocumentOutputMode::DirectWrite;
    QVector<DocumentFieldSpec> fields;
};

struct DocumentGenerationResult {
    bool applied = false;
    bool cancelled = false;
    qint64 generatedCount = 0;
    qint64 writtenCount = 0;
    int batches = 0;
    QString report;
    QString error;
    QString samplePreview;
    QString fullOutputScript;
};

QStringList documentGenerationRuleKeys();
QStringList documentGenerationRuleLabels();
QString documentGenerationRuleExample(const QString &ruleKind, const QString &fieldType = {});

QVector<DocumentFieldSpec> inferElasticsearchFieldsFromMapping(const QJsonObject &mappingJson,
                                                               const QString &indexName = {});
QVector<DocumentFieldSpec> inferMongoFieldsFromSample(const QVector<QJsonObject> &sampleDocs);
QVector<DocumentFieldSpec> defaultDocumentFieldSpecs(DatabaseKind kind);

QVector<QJsonObject> generateDocumentBatch(const DocumentGenerationSpec &spec,
                                           qint64 startIndex,
                                           int count);
QString formatElasticsearchBulkNdjson(const QString &index,
                                      const QVector<QJsonObject> &docs,
                                      const DocumentGenerationSpec &spec,
                                      qint64 startIndex = 0);
QString formatMongoInsertScript(const QString &collection,
                                const QVector<QJsonObject> &docs,
                                bool ordered = true,
                                bool mongoshStyle = false);
QString formatRelationalInsertSql(DatabaseKind driver,
                                  const CatalogNode &table,
                                  const TableDefinition &def,
                                  const QueryResult &rows,
                                  int maxRows = 5000);
SafeResult<QString> tryFormatRelationalInsertSql(DatabaseKind driver,
                                                 const CatalogNode &table,
                                                 const TableDefinition &def,
                                                 const QueryResult &rows,
                                                 int maxRows = 5000) noexcept;

DocumentGenerationResult executeDocumentDataGeneration(const ConnectionProfile &profile,
                                                       const DocumentGenerationSpec &spec,
                                                       Cancellation cancel = {},
                                                       GenerationProgress progress = {});

QJsonObject serializeDocumentGenerationSpec(const DocumentGenerationSpec &spec);
DocumentGenerationSpec parseDocumentGenerationSpec(const QJsonObject &json);

} // namespace quesail
