// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/metadata_cache.hpp"
#include <cstddef>
#include <string>

namespace quesail::sql::compiler {
struct SymbolInfo;
}

namespace quesail::ui {

DiagnosticCard::ObjectPreview buildMetadataObjectHoverPreview(const quesail::MetadataObject &obj);
DiagnosticCard::ObjectPreview buildLocalSymbolObjectHoverPreview(const quesail::sql::compiler::SymbolInfo &info);
DiagnosticCard::ObjectPreview buildColumnHoverPreview(const quesail::sql::compiler::SymbolInfo &info,
                                                      const quesail::MetadataSnapshotPtr &primary,
                                                      const QVector<quesail::MetadataSnapshotPtr> &related = {},
                                                      int line = 0,
                                                      int column = 0);
QString formatLocalSymbolHoverHeading(const quesail::sql::compiler::SymbolInfo &info);
bool enrichHoverPreviewFromLspSession(DiagnosticCard::ObjectPreview &preview,
                                      const std::string &uri,
                                      std::size_t byteOffset);

} // namespace quesail::ui
