// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <functional>

class QHBoxLayout;
class QWidget;

namespace quesail {

void attachQueryDialectControl(QWidget *pane, QWidget *toolbar, QHBoxLayout *tools);
void syncQueryDialectControl(QWidget *pane,
                             const ConnectionProfile &profile,
                             bool visible,
                             std::function<void()> onChanged = {});
void hideQueryDialectControl(QWidget *pane);
QString currentQueryDialectOverride(const QWidget *pane);
void resetQueryDialectOverride(QWidget *pane);

} // namespace quesail
