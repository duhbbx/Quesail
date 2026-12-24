// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "table_design.hpp"

#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <optional>

namespace quesail {

/**
 * Semantic editor kind for a table column cell.
 * Independent from Qt Widgets so core/tests can classify columns without a GUI.
 */
enum class CellEditorKind {
    PlainText,
    Boolean,
    Date,
    Time,
    DateTime,
    Enum,
    Set,
    Json,
    MultilineText,
    Uuid,
    ForeignKey,
    Numeric
};

/**
 * Quick value actions offered by inline typed cell editors.
 */
enum class CellQuickValueKind {
    Null,
    NowUtc,
    NowLocal,
    TodayDate,
    UuidV4,
    EmptyString
};

/**
 * Metadata driving which inline editor widget and quick actions are shown for a column.
 */
struct CellEditorSpec {
    CellEditorKind kind = CellEditorKind::PlainText;
    QStringList enumValues;
    bool nullable = true;
    bool supportsNow = false;
    bool supportsUuid = false;
    bool hasForeignKey = false;
    QString formatHint;

    bool operator==(const CellEditorSpec &other) const {
        return kind == other.kind &&
               enumValues == other.enumValues &&
               nullable == other.nullable &&
               supportsNow == other.supportsNow &&
               supportsUuid == other.supportsUuid &&
               hasForeignKey == other.hasForeignKey &&
               formatHint == other.formatHint;
    }

    bool operator!=(const CellEditorSpec &other) const {
        return !(*this == other);
    }
};

/**
 * Returns the stable English serialization key for a CellEditorKind.
 */
QString cellEditorKindKey(CellEditorKind kind);

/**
 * Returns a localized display label for a CellEditorKind.
 */
QString cellEditorKindDisplayName(CellEditorKind kind);

/**
 * Parses MySQL-family ENUM('a','b') or SET('x','y') member values,
 * supporting both doubled single quotes ('') and backslash escapes (\', \\, \n, \r, \t).
 * Tolerates trailing column modifiers such as CHARACTER SET / COLLATE.
 */
QStringList parseEnumValuesFromColumnType(const QString &typeDecl);

/**
 * Classifies a TableColumn into a CellEditorSpec based on its declared SQL type,
 * database dialect, nullability, and whether it participates in an outgoing foreign key.
 */
CellEditorSpec classifyColumnEditorSpec(const TableColumn &col,
                                        DatabaseKind dialect,
                                        bool hasOutgoingFk = false);

/**
 * Generates a quick value suitable for inserting into a cell for the given dialect.
 */
QVariant generateCellQuickValue(CellQuickValueKind kind, DatabaseKind dialect);

/**
 * Formats an edited QDateTime into the canonical string representation for Date/Time/DateTime cells.
 */
QString formatEditedDateTimeValue(const QDateTime &dt, CellEditorKind kind);

/**
 * Parses an existing cell value into a QDateTime for initializing Date/Time/DateTime editors.
 */
bool parseCellDateTimeValue(const QVariant &value, CellEditorKind kind, QDateTime *out);

/**
 * Parses a cell value as a boolean when possible (bool, 0/1, "true"/"false", "t"/"f", "yes"/"no").
 */
std::optional<bool> parseCellBooleanValue(const QVariant &value);

/**
 * Formats a boolean value according to dialect conventions ("true"/"false" or "1"/"0").
 */
QString formatCellBooleanValue(bool value, DatabaseKind dialect);

/**
 * Validates raw JSON text and optionally writes a pretty-printed version or localized error message.
 * Supports top-level objects, arrays, and RFC 8259 scalar primitives (string, number, boolean, null).
 */
bool validateAndFormatJsonCell(const QString &raw,
                               QString *prettyOut = nullptr,
                               QString *errorOut = nullptr);

} // namespace quesail
