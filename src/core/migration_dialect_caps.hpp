// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/migration_engine.hpp"
#include "quesail/migration_ir.hpp"
#include "quesail/table_design.hpp"

#include <QString>
#include <QStringList>

namespace quesail {
namespace migration_proc {
struct ProceduralConversionContext;
}
namespace migration_caps {

enum class ParamModeStyle {
    AfterName,       // Oracle / Dameng / YashanDb / Db2: p_id IN INT
    BeforeName,      // MySQL / PG / Kingbase / SQL-PSM: IN p_id INT
    TsqlSuffixOutput // SQL Server: @p_id INT OUTPUT
};

struct MigrationDialectCapabilities {
    bool supportsNativeSequences = false;
    bool usesSerialForAutoIncrement = false;
    bool requiresInlineKeyForAutoIncrement = false;
    bool inlineConstraintsOnly = false;
    bool dateTypeCarriesTimeComponent = false;
    bool dateAllowsCurrentTimestampDefault = true;
    bool requiresParensForFunctionDefaults = false;

    ParamModeStyle paramModeStyle = ParamModeStyle::BeforeName;
    bool functionAllowsParamModes = true;
    bool functionAllowsParamDefaults = true;
    bool procedureAllowsParamDefaults = true;
    bool functionRequiresReturnsClause = true;
    bool functionUsesReturnNotReturns = false;

    bool triggerSupportsUpdateOfColumns = true;
    bool triggerSupportsMultiEvent = true;
    bool triggerSupportsWhenClause = true;
    bool triggerDeclareInsideBegin = false;

    bool usesSqlPsmProceduralFamily = false;
    bool usesPlSqlProceduralFamily = false;
    bool supportsPackages = false;
    bool usesPlPgSqlProceduralFamily = false;
    bool usesTsqlProceduralFamily = false;
    bool constraintNamesCaseSensitive = true;
    bool schemaScopedIndexNames = false;
};

MigrationDialectCapabilities capabilitiesFor(DatabaseKind kind);

bool isCanonicalUtcTimestampExpr(const QString &expr, DatabaseKind sourceKind);

void reconcileColumnTypeAndDefaultForTarget(TableColumn &col,
                                            DatabaseKind sourceKind,
                                            DatabaseKind targetKind,
                                            const QString &qualifiedColName,
                                            QStringList &warnings);

QString normalizeSourceTableDdlDefaultsForTarget(const QString &ddl,
                                                  DatabaseKind sourceKind,
                                                  DatabaseKind targetKind);

enum class UniqueNullSemantics {
    Unknown,
    AllDistinct,
    CompositePartialNullCollides,
    SingleNullOnly
};

UniqueNullSemantics uniqueNullSemanticsFor(DatabaseKind kind);
bool hasCompatibleUniqueNullSemantics(DatabaseKind sourceKind, DatabaseKind targetKind, int keyColumnCount);

QString normalizeConvertedTableDdlForTarget(const QString &ddl,
                                            DatabaseKind sourceKind,
                                            DatabaseKind targetKind);

bool splitTableShouldKeepPrimaryKeyInline(const TableDefinition &workDef, DatabaseKind targetKind);
void ensureInlineAutoIncrementKeySql(QString &baseTableSql,
                                     const TableDefinition &workDef,
                                     DatabaseKind targetKind);

QString renderSequenceUnsupportedNote(DatabaseKind targetKind);

QString renderRoutineFromIrWithCapabilities(const RoutineHeaderIR &ir,
                                            DatabaseKind targetKind,
                                            QStringList &notes,
                                            DdlConversionStatus &status,
                                            const QString &preRenderedBody = {},
                                            const migration_proc::ProceduralConversionContext *procCtx = nullptr);

QString sanitizeTriggerForTargetCapabilities(const QString &ddl,
                                             const TriggerHeaderIR *irOpt,
                                             DatabaseKind sourceKind,
                                             DatabaseKind targetKind,
                                             QStringList &notes,
                                             DdlConversionStatus &status,
                                             const migration_proc::ProceduralConversionContext *procCtx = nullptr);

QString renderTriggerSqlPsmWithContext(const TriggerHeaderIR &ir,
                                       DatabaseKind targetKind,
                                       const migration_proc::ProceduralConversionContext *procCtx,
                                       QStringList &notes,
                                       DdlConversionStatus &status);

bool tryConvertProceduralViaCompiler(const QString &sourceDdl,
                                     MigrationObjectKind kind,
                                     DatabaseKind sourceKind,
                                     DatabaseKind targetKind,
                                     QString &outSql,
                                     QStringList &notes,
                                     DdlConversionStatus &status);

} // namespace migration_caps
} // namespace quesail
