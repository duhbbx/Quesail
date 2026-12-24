// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "object_management.hpp"
#include <optional>

namespace quesail {
enum class CqlIndexKind { Secondary, StorageAttached, LocalSecondary };

struct CqlIndexRequest {
    QString name, column;
    bool drop = false;
    CqlIndexKind kind = CqlIndexKind::Secondary;
    QStringList partitionFields;
    QString saiSimilarityFunction; // "", "cosine", "dot_product", "euclidean"
    std::optional<bool> saiCaseSensitive;
    std::optional<bool> saiNormalize;
    std::optional<bool> saiAscii;
};

CatalogResult loadCqlIndexes(Database&, const CatalogNode&, const Cancellation&);
CatalogObjectDetails readCqlIndexDetails(Database&, const CatalogNode&, const Cancellation&);
QString cqlIndexSql(const ConnectionProfile&, const CatalogNode&, const CqlIndexRequest&);
CatalogObjectChangeResult applyCqlIndex(const ConnectionProfile&, const CatalogNode&, const CqlIndexRequest&, const Cancellation&);
}
