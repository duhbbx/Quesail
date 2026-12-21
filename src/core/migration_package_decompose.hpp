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

namespace migration_pkg {

/**
 * Decomposes PL/SQL-style CREATE [OR REPLACE] PACKAGE [BODY] scripts into standalone
 * <pkg>__<member> PROCEDURE/FUNCTION routines for targets where !supportsPackages.
 * Delegates each member to convertObjectDdlWithContext so all M+N lowering and validation apply.
 */
QString decomposePackageForTarget(const QString &sourceDdl,
                                  DatabaseKind sourceKind,
                                  DatabaseKind targetKind,
                                  const migration_proc::ProceduralConversionContext *procCtx,
                                  QStringList &notes,
                                  DdlConversionStatus &status);

} // namespace migration_pkg
} // namespace quesail
