// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "generation_rules.hpp"
#include "quesail/database.hpp"

#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

namespace quesail::generation {

struct UniqueKeySpec {
    QString name;
    QVector<int> columns;
    bool primaryKey = false;
    bool nullsNotDistinct = false;
};

// Collects PRIMARY KEY and all enabled non-partial UNIQUE constraints/indexes.
QVector<UniqueKeySpec> collectUniqueKeys(const TableDefinition& table, DatabaseKind driver);

QSet<int> singleColumnUniqueFields(const QVector<UniqueKeySpec>& keys);
QSet<int> anyUniqueFields(const QVector<UniqueKeySpec>& keys);

// Returns a column-aware unique series prefix/template (supporting {n} placeholder)
// that fits inside the column width when constrained.
QString suggestUniqueSeriesTemplate(const TableColumn& column, const FieldType& type);

// Upgrades single-column unique keys (including non-PK UNIQUE constraints/indexes)
// in suggested rules to collision-safe defaults (sequence:auto / series / uuid).
void applyUniqueRuleDefaults(const TableDefinition& table,
                             DatabaseKind driver,
                             const QSet<int>& skipColumns,
                             QJsonObject& rules);

// Formats a series value using start + row and safely clamps prefix/suffix length.
QString formatSeriesValue(const QString& pattern, qint64 seqNumber, const FieldType& type);

// Queries the starting sequence number for a unique series column so repeated
// runs continue past existing data without colliding.
qint64 querySeriesStartOffset(Database& db,
                              const ConnectionProfile& profile,
                              const TableDefinition& table,
                              const TableColumn& column,
                              const QString& pattern,
                              const Cancellation& cancel,
                              bool inTransaction = false);

// Tracks both single-column and composite unique key tuples within a bounded memory budget.
class CompositeUniqueTracker {
public:
    CompositeUniqueTracker(QVector<UniqueKeySpec> keys,
                           DatabaseKind driver,
                           qsizetype maxBytes = 32 * 1024 * 1024);

    const QVector<UniqueKeySpec>& keys() const { return keys_; }
    bool baselineIncomplete() const { return baselineIncomplete_; }
    bool hasCompositeKeys() const;

    bool contains(const QVector<QVariant>& row, int* conflictKeyIndex = nullptr) const;
    bool record(const QVector<QVariant>& row);

    // Preloads bounded existing unique tuples from the target table.
    // Gracefully sets baselineIncomplete_ on permission errors or when exceeding budgets.
    void preloadExistingBaselines(Database& db,
                                  const ConnectionProfile& profile,
                                  const TableDefinition& table,
                                  const QVector<int>& activeFieldIndices,
                                  const QSet<int>& sequenceAutoColumns,
                                  const Cancellation& cancel,
                                  bool inTransaction = false);

private:
    QString tupleKey(const UniqueKeySpec& spec, const QVector<QVariant>& row, bool& skipNull) const;

    QVector<UniqueKeySpec> keys_;
    QVector<QSet<QString>> seen_;
    DatabaseKind driver_ = DatabaseKind::Unknown;
    qsizetype usedBytes_ = 0;
    qsizetype maxBytes_ = 32 * 1024 * 1024;
    bool baselineIncomplete_ = false;
};

} // namespace quesail::generation
