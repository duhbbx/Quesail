// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include <functional>
#include <optional>

class QAction;
class QMenu;
class QWidget;

namespace quesail::ui {

struct RedisFlushConfirmation {
    QString title;
    QString message;
    QString command;
    QString dbIndex;
};

QString normalizeRedisDbIndex(const QString &raw,
                              const QString &fallback = QStringLiteral("0"));

RedisFlushConfirmation buildRedisFlushConfirmation(const quesail::ConnectionProfile &profile,
                                                   bool flushAll,
                                                   const QString &dbIndex = {});

QAction *addRedisFlushContextAction(
    QMenu &menu,
    QWidget *parent,
    bool flushAll,
    const QString &profileId,
    const quesail::CatalogNode &node,
    bool enabled,
    std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
    std::function<void(const QString &dbIndex)> onSucceeded,
    std::function<void(const QString &status)> notifyStatus);

} // namespace quesail::ui
