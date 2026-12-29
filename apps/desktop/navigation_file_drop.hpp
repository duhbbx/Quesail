// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/relational_quick_ops.hpp"

#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class QMimeData;
class QWidget;

namespace quesail::ui {

QStringList extractDroppedLocalFiles(const QMimeData *mimeData);
bool extractSupportedNavDropFiles(const QMimeData *mimeData, QStringList *outFiles = nullptr);
bool handleNavTreeFileDrop(
    QWidget *parent,
    const QVector<ConnectionProfile> &profiles,
    const QString &profileId,
    const CatalogNode &node,
    const QStringList &files,
    bool execute,
    const std::function<void(const QString &, const CatalogNode &, const QStringList &)> &onRunSqlFiles,
    const std::function<void(const ConnectionProfile &, const CatalogNode &, const QStringList &)> &onDuckDbDrop);
QString formatNavDropHint(const quesail::ClassifiedNavDropFiles &classified);
void openRelationalDropFileDialog(QWidget *parent,
                                  const ConnectionProfile &profile,
                                  const CatalogNode &node,
                                  const QStringList &files);

} // namespace quesail::ui
