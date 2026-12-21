// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QStringList>

namespace quesail {

struct ScriptErrorCollector {
    bool enabled = false;
    int firstFailed = -1;
    int failedCount = 0;
    QStringList messages;

    void recordFailure(int index, const QString &error) {
        if (firstFailed < 0)
            firstFailed = index;
        ++failedCount;
        if (messages.size() < 20) {
            messages.append(
                quesail::trText(QStringLiteral("第 %1 条语句失败：%2"))
                    .arg(index + 1)
                    .arg(error));
        }
    }

    bool hasFailures() const { return firstFailed >= 0; }

    void finalize(QueryOutcome &outcome) const {
        if (firstFailed < 0 || outcome.result.cancelled)
            return;
        outcome.failedStatement = firstFailed;
        outcome.failedStatements = failedCount;
        QStringList out = messages;
        if (failedCount > messages.size()) {
            out.append(
                quesail::trText(QStringLiteral("其余 %1 条错误已省略。"))
                    .arg(failedCount - messages.size()));
        }
        outcome.result.error = out.join(QStringLiteral("\n\n"));
    }
};

} // namespace quesail
