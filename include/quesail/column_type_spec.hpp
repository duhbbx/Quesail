// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include <QString>
#include <QStringList>

namespace quesail {

/**
 * Capability category for parenthesized dimension modifiers on a SQL column type.
 */
enum class ColumnDimensionKind {
    None,
    LengthOnly,
    LengthOrMax,
    PrecisionOptionalScale,
    FractionalSeconds,
    LegacyDisplayWidth,
    ChoiceMembers,
};

struct ColumnTypeDimensionSpec {
    ColumnDimensionKind kind = ColumnDimensionKind::None;
    bool allowsLength = false;
    bool allowsScale = false;
    bool allowsMax = false;
    bool allowsSizeUnit = false;
    bool isChoiceMembers = false;
    bool isKnownBuiltin = false;
};

struct ColumnDimensionParts {
    bool hasDimensions = false;
    QString length;
    QString scale;
    QString unit;
    int start = -1;
    int lengthSpan = 0;
};

QString defaultColumnType(DatabaseKind kind);
QStringList commonColumnTypes(DatabaseKind kind);
ColumnTypeDimensionSpec columnTypeDimensionSpec(DatabaseKind kind, const QString &type);
bool columnTypeHasChoiceMembers(const QString &type);
bool columnTypeSupportsLength(DatabaseKind kind, const QString &type);
bool columnTypeSupportsScale(DatabaseKind kind, const QString &type);
bool columnTypeAllowsMaxLength(DatabaseKind kind, const QString &type);
ColumnDimensionParts extractColumnTypeDimensions(const QString &type);
QString columnTypeDisplayBase(const QString &type);
QString normalizeColumnTypeDimensions(DatabaseKind kind, const QString &type);
QString normalizeMySqlColumnDimensions(const QString &type);
QString applyColumnTypeDimensionEdit(DatabaseKind kind,
                                     const QString &currentType,
                                     const QString &newLength,
                                     const QString &newScale,
                                     bool editingScale,
                                     bool *accepted = nullptr);

} // namespace quesail
