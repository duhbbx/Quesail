// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../parser/parser.hpp"

namespace quesail::sql::compiler {

struct SqlServerCorpusExtensions {
  static void tableRevision(Parser &p, ModelTable &table, bool rowSource);
  static bool inlineIndexAhead(const Parser &p, std::size_t offset);
  static BasicTableIndex<std::string> inlineIndex(Parser &p, const ModelDdl &ddl);
  static bool extendedDdl(Parser &p, std::optional<ModelStatement> &out);
  static void constraintTail(Parser &p, BasicConstraint<std::string, std::vector<std::string>> &constraint);
  static bool tableOption(Parser &p, ModelDdl &ddl);
  static bool extraQueryHint(Parser &p);
};

} // namespace quesail::sql::compiler
