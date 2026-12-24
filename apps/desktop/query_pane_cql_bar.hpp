// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QString>

class QHBoxLayout;
class QWidget;

namespace quesail {

void attachCqlConsistencyControl(QWidget *toolbar, QHBoxLayout *tools);
void syncCqlConsistencyControl(QWidget *pane, DatabaseKind driver, const QString &profileDefault = {});
QString currentCqlConsistency(const QWidget *pane);

} // namespace quesail
