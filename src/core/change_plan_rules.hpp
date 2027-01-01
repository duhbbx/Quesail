// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/change_plan.hpp"

#include <QStringList>

namespace quesail {

void assessStaticLockRisks(DatabaseKind driver,
                           bool isProduction,
                           const QStringList &statements,
                           ChangePlan &plan);

void buildDialectRollbackSkeleton(DatabaseKind driver,
                                  const QStringList &statements,
                                  ChangePlan &plan);

} // namespace quesail
