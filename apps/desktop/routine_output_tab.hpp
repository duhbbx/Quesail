// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/types.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"

#include <QStringList>
#include <QTabWidget>

namespace quesail::ui {

inline void appendRoutineResultTab(QTabWidget *results, quesail::QueryResult part, bool isTrace) {
    if (!results || part.columns.isEmpty())
        return;
    auto *grid = new ObjectGrid;
    auto *model = new ResultModel(grid);
    model->setResult(std::move(part));
    grid->setModel(model);
    configureResultGrid(grid);
    results->addTab(grid, isTrace ? quesail::trText(QStringLiteral("会话跟踪"))
                                  : quesail::trText(QStringLiteral("结果 %1")).arg(results->count() + 1));
}

inline void appendRoutineServerOutputTab(QTabWidget *results,
                                         const QStringList &messages,
                                         bool truncated) {
    if (!results || (messages.isEmpty() && !truncated))
        return;
    quesail::QueryResult out;
    out.columns = QStringList{quesail::trText(QStringLiteral("服务端输出"))};
    out.columnTypes = QStringList{QStringLiteral("VARCHAR")};
    out.rows.reserve(messages.size());
    for (const QString &line : messages)
        out.rows.append(QVector<QVariant>{line});
    out.truncated = truncated;
    auto *grid = new ObjectGrid;
    auto *model = new ResultModel(grid);
    model->setResult(std::move(out));
    grid->setModel(model);
    configureResultGrid(grid);
    results->addTab(grid, quesail::trText(QStringLiteral("服务端输出")));
}

} // namespace quesail::ui
