// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QString>
#include <functional>

class QHBoxLayout;
class QWidget;

namespace quesail {

void attachTimeSeriesToolbarControl(
    QWidget *toolbar,
    QHBoxLayout *tools,
    const std::function<void(const QString &range)> &onRangeSelected,
    const std::function<void(int intervalSec)> &onAutoRefreshChanged);

void syncTimeSeriesToolbarControl(QWidget *pane, DatabaseKind driver, bool show);

QString applyTimeSeriesRangeToQuery(DatabaseKind driver,
                                    const QString &query,
                                    const QString &range);

} // namespace quesail
