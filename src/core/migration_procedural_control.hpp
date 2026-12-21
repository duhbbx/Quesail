// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/migration_engine.hpp"

#include <QString>
#include <QStringList>

namespace quesail {
namespace migration_proc {
struct ProceduralConversionContext;
}

namespace migration_proc_ctrl {

/**
 * Lowers control flow, explicit (including parameterized) cursors, numeric FOR loops,
 * EXIT/CONTINUE [WHEN], EXCEPTION WHEN NO_DATA_FOUND, ROWNUM pagination, DBMS_OUTPUT.PUT_LINE,
 * and T-SQL procedural constructs into standard SQL-PSM form.
 * Runs before embedded-query and statement lowering passes so lowered inner queries inherit them.
 */
QString lowerControlFlowAndCursorsForSqlPsm(const QString &body,
                                            MigrationObjectKind kind,
                                            DatabaseKind sourceKind,
                                            DatabaseKind targetKind,
                                            const migration_proc::ProceduralConversionContext *ctx,
                                            QStringList &extraVars,
                                            QStringList &extraCursors,
                                            QStringList &extraHandlers,
                                            QStringList &notes,
                                            DdlConversionStatus &status);

/**
 * Symmetric procedural body lowering for PL/pgSQL targets (PostgreSQL / Kingbase / OpenGauss / Vastbase / HighGo / GaussDB)
 * from PL/SQL, SQL-PSM, or T-SQL sources.
 */
QString lowerProceduralBodyForPlPgSql(const QString &body,
                                      MigrationObjectKind kind,
                                      DatabaseKind sourceKind,
                                      DatabaseKind targetKind,
                                      const migration_proc::ProceduralConversionContext *ctx,
                                      QStringList &notes,
                                      DdlConversionStatus &status);

/**
 * Hoists non-trivial expressions in SQL-PSM `SIGNAL ... SET MESSAGE_TEXT = <expr>;`
 * into a local VARCHAR(128) variable using `LEFT(COALESCE(<expr>, ''), 128)`.
 */
QString hoistComplexSignalExpressionsForSqlPsm(const QString &body,
                                               DatabaseKind targetKind,
                                               QStringList &extraVars);

} // namespace migration_proc_ctrl
} // namespace quesail
