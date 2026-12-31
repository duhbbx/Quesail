// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "object_dependencies.hpp"

namespace quesail {

enum class DropImpactRole {
    ContainedInSchema,
    CascadeDropped,
    ConstraintRemoved,
    ReferenceBroken
};

struct DropImpactItem {
    CatalogDependencyObject object;
    DropImpactRole role = DropImpactRole::CascadeDropped;
    int depth = 1;
    QString viaLabel;
    bool crossSchema = false;
};

struct DropImpactResult {
    QVector<DropImpactItem> items;
    bool supported = true;
    bool truncated = false;
    bool cancelled = false;
    bool metadataBacked = false;
    QString warning;
    QString error;
};

// Pure graph traversal helper (unit-testable without a database connection).
DropImpactResult computeDropImpactFromGraph(
    DatabaseKind driver,
    const QVector<CatalogNode> &targets,
    bool cascade,
    const QVector<CatalogDependencyEdge> &edges,
    const QVector<CatalogDependencyObject> &schemaContainedObjects = {});

// Reads database-wide dependencies and computes objects affected by dropping targets.
DropImpactResult analyzeDropImpact(
    Database &database,
    const ConnectionProfile &profile,
    const QVector<CatalogNode> &targets,
    bool cascade,
    const Cancellation &cancel);

// Returns true when a DROP error/diagnostics indicates dependent objects blocked
// the non-cascade DROP (checks structured SQLSTATE/vendor codes first, then
// multi-language error message patterns as fallback).
bool isDependencyBlockingDropError(
    DatabaseKind driver,
    const QString &error,
    const QString &diagnostics = {});

} // namespace quesail

Q_DECLARE_METATYPE(quesail::DropImpactItem)
Q_DECLARE_METATYPE(quesail::DropImpactResult)
