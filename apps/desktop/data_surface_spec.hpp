// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_edit.hpp"
#include "quesail/database_types.hpp"
#include "quesail/table_design.hpp"

#include <QList>
#include <QString>

namespace quesail {

enum class DataResultViewMode {
    TableOnly,
    TableOrJson,
};

enum class DataPagingStyle {
    OffsetOrKeyset,
    CqlCursor,
    NativeCursor,
};

struct DataSurfaceSpec {
    DataResultViewMode resultViewMode = DataResultViewMode::TableOnly;
    DataPagingStyle pagingStyle = DataPagingStyle::OffsetOrKeyset;
    bool supportsNewTableQuery = true;
    bool hideBasicFilterBar = false;
    bool hideWriteButtons = false;
    bool toolsInResultBar = false;
    QString criteriaButtonLabelKey;
    QString filterPlaceholderKey;
    QString viewQueryButtonLabelKey;
    QList<int> pageSizes;
};

DataSurfaceSpec dataSurfaceSpec(DatabaseKind driver,
                                const CatalogNode &node,
                                bool readOnly,
                                bool httpEnabled);

QString formatDataPageResultJson(const DataPageResult &page);

QString formatDataPageProgressText(int pageNumber,
                                   int pageSize,
                                   qint64 knownTotalRows,
                                   bool hasCursor);

} // namespace quesail
