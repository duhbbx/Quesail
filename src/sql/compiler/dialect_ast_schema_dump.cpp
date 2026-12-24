// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"
#include "dialect_ast_schema_gen.hpp"
#include <algorithm>
#include <sstream>
#include <unordered_map>

namespace quesail::sql::compiler {

SchemaDumpResult dumpDialectAstBySchema(
    std::string_view nameOrTag,
    const std::vector<std::pair<std::string, std::string>> &slots) {
  using namespace schema_gen;
  SchemaDumpResult out;
  const DialectAstStatementDescriptor *desc = findDialectAstStatement(nameOrTag);
  if (!desc) {
    out.errors.push_back("unknown DialectAst schema statement: " + std::string(nameOrTag));
    return out;
  }

  std::unordered_map<std::string_view, std::string_view> provided;
  provided.reserve(slots.size());
  for (const auto &[k, v] : slots) {
    bool known = false;
    for (std::size_t i = 0; i < desc->slotCount; ++i) {
      if (kDialectAstSlots[desc->slotOffset + i].name == k) {
        known = true;
        break;
      }
    }
    if (!known) {
      out.errors.push_back("unknown slot '" + k + "' for " + std::string(desc->name));
    } else {
      provided[k] = v;
    }
  }

  std::ostringstream os;
  os << desc->dumpTag << '(';
  bool first = true;
  for (std::size_t i = 0; i < desc->slotCount; ++i) {
    const auto &slot = kDialectAstSlots[desc->slotOffset + i];
    const auto it = provided.find(slot.name);
    if (it == provided.end() || it->second.empty()) {
      if (!slot.optional) {
        out.errors.push_back("missing required slot '" + std::string(slot.name) +
                             "' for " + std::string(desc->name));
      }
      continue;
    }
    if (!first) os << ", ";
    first = false;
    os << slot.name << '=' << it->second;
  }
  os << ')';

  out.ok = out.errors.empty();
  if (out.ok) out.dump = os.str();
  return out;
}

} // namespace quesail::sql::compiler
