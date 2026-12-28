// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"

#include <QJsonObject>
#include <QString>
#include <functional>
#include <optional>

class QMenu;
class QWidget;

namespace quesail::ui {

struct SearchTreeActionCallbacks {
    std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile;
    std::function<void(const QString &draftJson)> openQueryDraft;
    std::function<void()> onMutated;
    std::function<void(const QString &status)> notifyStatus;
};

void appendSearchIndexTreeActions(QMenu &menu,
                                  QWidget *parent,
                                  quesail::DatabaseKind driver,
                                  const quesail::CatalogNode &node,
                                  bool enabled,
                                  const SearchTreeActionCallbacks &callbacks);

} // namespace quesail::ui
