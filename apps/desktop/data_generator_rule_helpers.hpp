// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/table_design.hpp"

#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <functional>

class QTableWidget;

namespace quesail::ui {

struct MultiTableFkRelationSummary {
    QSet<QString> relatedKeys;
    QHash<QString, QStringList> referencedBy;
};

// Identifies tables participating in at least one enabled foreign-key relationship
// (both referencing child tables and referenced parent tables) and reverse-reference labels.
MultiTableFkRelationSummary analyzeMultiTableFkRelations(
    const QVector<quesail::TableDefinition> &defs,
    bool caseSensitive);

// Validates every relational rule row in real time, highlights invalid rule/param cells
// using theme danger color, and attaches expanded type metadata tooltips.
void decorateRelationalRuleRows(QTableWidget *tableWidget,
                                const quesail::TableDefinition &def,
                                quesail::DatabaseKind driver);

// Attaches right-click context menu for resetting a single column or all columns
// back to recommended generation rules.
void attachRuleTableContextMenu(QTableWidget *tableWidget,
                                std::function<bool()> isRelationalLoaded,
                                std::function<void(int row)> resetRow,
                                std::function<void()> resetAll);

} // namespace quesail::ui
