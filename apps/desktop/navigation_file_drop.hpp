// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/relational_quick_ops.hpp"

#include <QString>
#include <QStringList>

class QMimeData;
class QWidget;

namespace quesail::ui {

bool extractSupportedNavDropFiles(const QMimeData *mimeData, QStringList *outFiles = nullptr);
QString formatNavDropHint(const quesail::ClassifiedNavDropFiles &classified);
void openRelationalDropFileDialog(QWidget *parent,
                                  const ConnectionProfile &profile,
                                  const CatalogNode &node,
                                  const QStringList &files);

} // namespace quesail::ui
