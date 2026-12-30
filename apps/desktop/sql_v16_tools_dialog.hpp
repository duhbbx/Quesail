// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <QString>

class QWidget;

namespace quesail::ui {

void openSqlEquivalenceWitnessDialog(QWidget *parent,
                                     const QString &activeUri,
                                     const QString &initialSql = {});

void openSqlStyleAndPatternDslDialog(QWidget *parent,
                                     const QString &activeUri,
                                     sql::compiler::Dialect dialect,
                                     const QString &activeSql = {});

} // namespace quesail::ui
