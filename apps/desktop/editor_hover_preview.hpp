// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"

namespace quesail {
struct MetadataObject;
}
namespace quesail::sql::compiler {
struct SymbolInfo;
}

namespace quesail::ui {

DiagnosticCard::ObjectPreview buildMetadataObjectHoverPreview(const quesail::MetadataObject &obj);
DiagnosticCard::ObjectPreview buildLocalSymbolObjectHoverPreview(const quesail::sql::compiler::SymbolInfo &info);
QString formatLocalSymbolHoverHeading(const quesail::sql::compiler::SymbolInfo &info);

} // namespace quesail::ui
