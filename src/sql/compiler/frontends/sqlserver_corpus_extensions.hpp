// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../parser.hpp"

namespace quesail::sql::compiler {

struct SqlServerCorpusExtensions {
  static void tableRevision(Parser &p, TableSource &table, bool rowSource);
  static bool inlineIndexAhead(const Parser &p, std::size_t offset);
  static BasicTableIndex<NamePart> inlineIndex(Parser &p, const DdlSyntax &ddl);
  static bool extendedDdl(Parser &p, std::optional<Statement> &out);
  static void constraintTail(Parser &p, BasicConstraint<NamePart, QualifiedName> &constraint);
  static bool tableOption(Parser &p, DdlSyntax &ddl);
  static bool extraQueryHint(Parser &p);
};

} // namespace quesail::sql::compiler
