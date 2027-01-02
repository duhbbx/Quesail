// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"
#include "source_design.hpp"
#include <QMap>
#include <QString>
#include <QVariant>
#include <QVector>

namespace quesail {

struct DebugInputPreset {
    QString label;
    QString reason;
    QMap<QString, QVariant> values;
    int targetLine = 0;
};

struct DebugColumnReference {
    QString paramName;
    QString schema;
    QString table;
    QString column;
};

struct DebugInputSuggestions {
    QVector<DebugInputPreset> presets;
    QVector<DebugColumnReference> tableRefs;
};

// Bounded lexical/pattern branch analyzer for routine input suggestions.
// Not a complete SQL parser or SMT solver.
DebugInputSuggestions analyzeRoutineDebugInputs(const SourceDefinition &definition,
                                                DatabaseKind driver);

// Executes strictly read-only bounded DISTINCT sampling queries against
// tables referenced in routine predicates.
QMap<QString, QVector<QVariant>> sampleDebugInputValues(
    Database &db, const ConnectionProfile &profile, const QString &defaultSchema,
    const QVector<DebugColumnReference> &refs, const Cancellation &cancel,
    int maxPerParam = 5);

} // namespace quesail
