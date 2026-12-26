// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/model_ir.hpp"
#include "quesail/sql/cst/doc_ir.hpp"
#include <string>

namespace quesail::sql::compiler {

struct DocPrintOptions {
  cst::fmt_doc::DocLayoutOptions layout{};
  bool uppercaseKeywords = true;
  unsigned indentWidth = 2;
};

/**
 * Capability-driven Wadler-Lindig Doc IR pretty-printer over ModelProgram.
 * Reads pagination, quoting, and DUAL rules solely from dialectSpecFor(profile)
 * with zero raw Dialect:: branches.
 */
std::string printQueryWithDocIr(const ModelProgram &program,
                                DialectProfile targetProfile,
                                const DocPrintOptions &options = {});

} // namespace quesail::sql::compiler
