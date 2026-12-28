// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QObject>

class QLabel;
class QTableView;

namespace quesail::ui {

/**
 * Computes debounced selection summary stats (count/non-null/sum/avg/min/max/distinct)
 * on label and attaches a click-to-copy popup menu for each individual metric.
 */
void attachGridSelectionStats(QTableView *grid, QLabel *label, int maxCells = 50000);

/**
 * Attaches a click-to-copy stats menu onto an already-managed summary label
 * using the current selection of grid.
 */
void installSelectionStatsCopyMenu(QTableView *grid, QLabel *label, int maxCells = 50000);

/**
 * Installs a lightweight tooltip filter on grid->viewport() that shows smart decoded
 * previews for Unix timestamps, JWTs, Base64 payloads, and GeoJSON/WKT cells.
 */
void installSmartCellHoverPreview(QTableView *grid);

} // namespace quesail::ui
