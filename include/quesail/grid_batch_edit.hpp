// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "fk_navigation.hpp"
#include "types.hpp"

#include <QString>
#include <QVariant>
#include <QVector>

namespace quesail {

/**
 * Transformation modes supported by multi-cell batch editing in the data grid.
 */
enum class GridBatchEditMode {
    SetLiteral,
    SetNull,
    FindReplace,
    PrefixSuffix,
    CaseTransform,
    FillNumberSequence,
    FillDateSequence,
    FillUuid,
    FillCurrentTimestamp
};

/**
 * Case and whitespace transformations applied to non-null text cells.
 */
enum class GridCaseTransform {
    Upper,
    Lower,
    Trim
};

/**
 * Single selected grid cell snapshot passed to computeGridBatchEditPlan().
 */
struct GridBatchCellInput {
    int row = -1;
    int column = -1;
    QVariant currentValue;
    QString columnName;
};

/**
 * Parameters describing a multi-cell batch edit operation.
 */
struct GridBatchEditOptions {
    GridBatchEditMode mode = GridBatchEditMode::SetLiteral;
    QString literalValue;
    QString findText;
    QString replaceText;
    bool useRegex = false;
    bool caseSensitive = true;
    QString prefix;
    QString suffix;
    GridCaseTransform caseTransform = GridCaseTransform::Upper;
    double numberStart = 1.0;
    double numberStep = 1.0;
    bool numberIntegerFormat = true;
    QString dateStartIso;
    int dateStepAmount = 1;
    bool dateStepHours = false;
    bool useUtcTimestamp = false;
    int maxCells = 10000;
};

/**
 * Computed before/after delta for a single grid cell.
 */
struct GridBatchCellDiff {
    int row = -1;
    int column = -1;
    QString columnName;
    QVariant beforeValue;
    QVariant afterValue;
    bool changed = false;
    bool skipped = false;
};

/**
 * Bounded batch edit plan produced before mutating grid state.
 */
struct GridBatchEditPlan {
    QVector<GridBatchCellDiff> diffs;
    int changedCount = 0;
    int skippedCount = 0;
    bool truncated = false;
    QString error;
};

/**
 * Formatted key-value field entry for inline foreign-key popover preview.
 */
struct FkPreviewField {
    QString name;
    QString displayValue;
    bool isNull = false;
};

QString gridBatchEditModeLabel(GridBatchEditMode mode);

GridBatchEditPlan computeGridBatchEditPlan(const QVector<GridBatchCellInput> &cells,
                                           const GridBatchEditOptions &opts,
                                           DatabaseKind dialect);

QString buildFkInlinePreviewSql(const FkJumpTarget &target, DatabaseKind dialect);

QVector<FkPreviewField> formatFkPreviewSummary(const QueryResult &result,
                                               int maxFields = 12,
                                               int maxValueChars = 160);

} // namespace quesail
