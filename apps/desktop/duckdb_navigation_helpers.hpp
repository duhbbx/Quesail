// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <functional>

class QMenu;
class QMimeData;
class QWidget;

bool extractSupportedDuckDbDropFiles(const QMimeData *mime, QStringList *outFiles = nullptr);

void appendDuckDbContextMenuActions(
    QMenu &menu,
    QWidget *parent,
    const quesail::ConnectionProfile &profile,
    const quesail::CatalogNode &node,
    bool idle,
    bool readOnly,
    bool connected,
    const std::function<void(const QString &sql, const QString &db, const QString &schema)> &openAndRunQuery,
    const std::function<void()> &refreshTree);

void openDuckDbDropFileDialog(
    QWidget *parent,
    const quesail::ConnectionProfile &profile,
    const quesail::CatalogNode &targetNode,
    const QStringList &filePaths,
    const std::function<void()> &refreshTree);
