// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/migration_engine.hpp"
#include "quesail/migration_ir.hpp"

#include <QString>
#include <QStringList>

namespace quesail {
namespace migration_proc {
struct ProceduralConversionContext;
}

namespace migration_seq {

inline constexpr const char *kSequenceTableName = "_quesail_sequences";
inline constexpr const char *kNextValFuncName = "_quesail_nextval";
inline constexpr const char *kCurrValFuncName = "_quesail_currval";

/** True iff the target lacks native CREATE SEQUENCE yet supports SQL-PSM stored functions for table-backed emulation. */
bool supportsEmulatedSequenceFunctions(DatabaseKind targetKind);

/** Resolves a sequence identifier against the migration plan's target sequence rename map (respecting caseSensitivity). */
QString resolveEmulatedSequenceKey(const QString &seqName,
                                   const migration_proc::ProceduralConversionContext *ctx);

/**
 * Renders idempotent sequence-table emulation DDL when target lacks native CREATE SEQUENCE.
 * - For SQL-PSM / MySQL family (excluding TiDB): emits _quesail_sequences table + seed row + _quesail_nextval + _quesail_currval.
 * - For targets without stored functions (SQLite, TiDB, etc.): emits table + seed row only with guidance note.
 */
QString renderEmulatedSequenceDdl(const SequenceSpecIR &spec,
                                  DatabaseKind targetKind,
                                  const migration_proc::ProceduralConversionContext *ctx,
                                  QStringList &notes,
                                  DdlConversionStatus &status);

/**
 * Rewrites sequence invocations outside strings/comments:
 * - [schema.]seq.NEXTVAL / .CURRVAL
 * - NEXT VALUE FOR [schema.]seq
 * - nextval('[schema.]seq') / currval('[schema.]seq')
 * into [_quesail_targetSchema.]_quesail_nextval('<key>') / _quesail_currval('<key>').
 */
QString rewriteSequenceCallsInProceduralBody(const QString &body,
                                             DatabaseKind sourceKind,
                                             DatabaseKind targetKind,
                                             const migration_proc::ProceduralConversionContext *ctx,
                                             int &rewrittenCount);

/**
 * Splits a MySQL-family SQL script that mixes simple statements (CREATE TABLE / INSERT / DROP FUNCTION)
 * with compound routine definitions (CREATE FUNCTION ... BEGIN ... END;) without breaking at inner semicolons.
 */
bool trySplitMixedMySqlScript(const QString &block,
                              DatabaseKind targetKind,
                              QStringList &outStmts);

/** Guidance warning when a table column DEFAULT references a sequence on a target with sequence-table emulation enabled. */
QString formatTableSequenceDefaultGuidance(DatabaseKind targetKind,
                                           const QString &targetSchema,
                                           const QString &tableName,
                                           const QString &columnName,
                                           const QString &resolvedSeqName,
                                           bool notNull);

} // namespace migration_seq
} // namespace quesail
