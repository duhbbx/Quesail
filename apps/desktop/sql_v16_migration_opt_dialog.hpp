// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <QString>

class QWidget;

namespace quesail::ui {

void openSqlWorkloadAndSqoDialog(QWidget *parent,
                                 const QString &activeUri,
                                 sql::compiler::Dialect dialect,
                                 const QString &initialSql = {});

void openSqlMigrationAndDiffDialog(QWidget *parent,
                                   const QString &activeUri,
                                   sql::compiler::Dialect sourceDialect,
                                   const QString &initialSql = {});

} // namespace quesail::ui
