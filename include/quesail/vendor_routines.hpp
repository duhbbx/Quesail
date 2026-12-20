// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "source_design.hpp"
namespace quesail {
bool usesVendorRoutines(DatabaseKind);
QString snowflakeCatalogSignature(const QString&);
CatalogResult loadVendorRoutines(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readVendorRoutine(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString vendorRoutineTemplate(const ConnectionProfile&,const CatalogNode&);
QString vendorRoutineDropSql(const ConnectionProfile&,const CatalogNode&);
QString vendorRoutineCompileSql(const ConnectionProfile&,const CatalogNode&);
QString trinoRoutineValidationSql(const SourceDefinition&);
QString trinoRoutineTrialSql(const SourceDefinition&);
void validateTrinoRoutine(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString rewriteVendorRoutine(const QString&,const ConnectionProfile&,const CatalogNode&);
QString vendorRoutineCallSql(const ConnectionProfile&,const SourceDefinition&);
QString vendorRoutineChangeSql(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool);
SourceDesignResult applyVendorRoutine(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,
                                     const QString&,bool,const Cancellation&);
}
