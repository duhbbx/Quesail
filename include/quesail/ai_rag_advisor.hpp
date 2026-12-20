// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/chart_model.hpp"
#include "quesail/table_design.hpp"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

namespace quesail {

/// Metadata record for a single table or view indexed for Schema RAG retrieval.
struct SchemaRagEntry {
    QString qualifiedName;
    QString schema;
    QString tableName;
    QString comment;
    QStringList columns;
    QStringList foreignKeyTargets;
};

/// Ranked retrieval match returned by SchemaRagIndex::search().
struct SchemaRagHit {
    SchemaRagEntry entry;
    double score = 0.0;
    QStringList matchedTerms;
};

/// Fast inverted-index Schema RAG retriever scaling to 1000+ tables.
class SchemaRagIndex {
public:
    void addTable(const SchemaRagEntry &entry);
    void addTableDefinition(const TableDefinition &def);
    qsizetype size() const;
    void clear();
    QVector<SchemaRagHit> search(const QString &query, int topK = 8) const;

private:
    struct Posting {
        int entryIndex = 0;
        quint8 fieldMask = 0;
    };

    void addEntryInternal(const SchemaRagEntry &entry, const QStringList &extraCommentTexts);

    QVector<SchemaRagEntry> entries_;
    QHash<QString, QVector<Posting>> postings_;
};

/// Formats top RAG schema hits into a bounded prompt context block.
QString formatRagContextForPrompt(const QVector<SchemaRagHit> &hits, int maxChars = 8192);

/// Actionable optimization recommendation produced by analyzeSlowSql().
struct SlowSqlSuggestion {
    QString severity;
    QString title;
    QString rationale;
    QString recommendedSql;
};

/// Analyzes SQL text, EXPLAIN plan output, and elapsed latency to detect slow-query anti-patterns.
QVector<SlowSqlSuggestion> analyzeSlowSql(const QString &sql,
                                          const QString &explainPlanText,
                                          qint64 elapsedMs,
                                          DatabaseKind dialect);

/// Infers a ChartSpec (kind, aggregation, X/Y columns, title) from natural language prompt and sample rows.
ChartSpec inferChartSpecFromPrompt(const QString &prompt,
                                   const QStringList &columns,
                                   const QVector<QVector<QVariant>> &sampleRows);

} // namespace quesail
