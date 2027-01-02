// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

class QApplication;
class QTableView;

namespace quesail::ui {

struct TableAutoFitOptions {
    int minColumnWidth = 56;
    int maxColumnWidth = 380;
    int maxSampleRows = 120;
    bool respectUserResized = true;
};

void autoFitTableColumns(QTableView *view, const TableAutoFitOptions &options = {});
void attachTableAutoFit(QTableView *view, const TableAutoFitOptions &options = {});
void installGlobalTableAutoFit(QApplication *app);

} // namespace quesail::ui
