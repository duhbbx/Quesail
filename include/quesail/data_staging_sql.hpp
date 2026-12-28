// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "data_edit.hpp"
#include "database_types.hpp"
#include <QString>
#include <QVector>

namespace quesail {

struct StagedFieldDiff {
    QString columnName;
    QString oldValueText;
    QString newValueText;
};

struct StagedRowPreview {
    int modelRow = -1;
    DataRowState state = DataRowState::Clean;
    QString keySummary;
    QString sql;
    QVector<StagedFieldDiff> fieldDiffs;
};

struct StagedChangesPreview {
    QVector<StagedRowPreview> items;
    QString combinedSql;
    int insertedCount = 0;
    int updatedCount = 0;
    int deletedCount = 0;
    bool truncated = false;
};

StagedChangesPreview buildStagedChangesPreview(DatabaseKind dialect,
                                               const TableDefinition &schema,
                                               const QVector<DataRowChange> &rows,
                                               int maxStatements = 500);

} // namespace quesail
