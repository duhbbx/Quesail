// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "er_model.hpp"

#include <QByteArray>
#include <QString>

namespace quesail::er {

enum class ErSvgNotation { CrowFootTable, Chen };

struct ErSvgOptions {
    ErSvgNotation notation = ErSvgNotation::CrowFootTable;
    bool darkTheme = false;
    int maxEntities = 400;
    int padding = 36;
};

/**
 * @brief Renders an ER project diagram into a self-contained UTF-8 SVG document.
 */
QByteArray renderErProjectSvg(const Project &project, const Graph &graph,
                              const Arrangement &arrangement,
                              const ErSvgOptions &options = {});

/**
 * @brief Computes graph/arrangement for an ER project and writes the rendered SVG file atomically.
 */
void exportErProjectSvgFile(const QString &filePath, const Project &project,
                            const ErSvgOptions &options = {},
                            const Cancellation &cancel = cancellation());

QString renderErProjectMermaid(const Project &project, const Graph &graph, int maxEntities = 400);
QString renderErProjectDot(const Project &project, const Graph &graph, int maxEntities = 400);

} // namespace quesail::er
