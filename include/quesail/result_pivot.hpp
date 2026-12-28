// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

enum class PivotAggregation {
    Count,
    CountDistinct,
    Sum,
    Avg,
    Min,
    Max,
};

struct PivotSpec {
    QVector<int> rowColumns;
    int pivotColumn = -1;
    int valueColumn = -1;
    PivotAggregation agg = PivotAggregation::Sum;
    bool showRowTotals = true;
    bool showColumnTotals = true;
    bool sortByValueDesc = true;
    int maxPivotColumns = 64;
};

struct PivotResult {
    QueryResult table;
    QString equivalentSql;
    int sourceRowCount = 0;
    int groupCount = 0;
    bool pivotColumnsTruncated = false;
    QString summary;
};

QString pivotAggregationLabel(PivotAggregation agg);
PivotSpec recommendPivotSpec(const QueryResult &source);
PivotResult computeResultPivot(const QueryResult &source,
                               const PivotSpec &spec,
                               const QString &tableName = {});
QString pivotTableToMarkdown(const QueryResult &table);
QString pivotTableToCsv(const QueryResult &table);

} // namespace quesail
