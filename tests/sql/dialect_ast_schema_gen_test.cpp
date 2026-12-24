// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_ast_schema_gen.hpp"
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"
#include <cassert>
#include <iostream>
#include <unordered_set>

int main() {
  using namespace quesail::sql::compiler;
  using namespace quesail::sql::compiler::schema_gen;
  static_assert(kDialectAstStatements.size() >= 8, "Expected at least 8 schema descriptors");
  static_assert(kDialectAstSlots.size() >= 20, "Expected flattened slot descriptors");
  static_assert(kDialectAstKeywords.size() >= 16, "Expected flattened keyword descriptors");
  static_assert(findDialectAstStatement("CreateTablespace") != nullptr, "Compile-time lookup by name");
  static_assert(findDialectAstStatement("create_tablespace") != nullptr, "Compile-time lookup by dumpTag");

  std::unordered_set<std::string_view> names;
  std::unordered_set<std::string_view> tags;
  for (const auto &st : kDialectAstStatements) {
    assert(!st.name.empty());
    assert(!st.kind.empty());
    assert(!st.dumpTag.empty());
    assert(st.slotCount > 0);
    assert(st.slotOffset + st.slotCount <= kDialectAstSlots.size());
    assert(st.keywordCount > 0);
    assert(st.keywordOffset + st.keywordCount <= kDialectAstKeywords.size());
    assert(names.insert(st.name).second);
    assert(tags.insert(st.dumpTag).second);
  }

  // Schema-driven canonical dump: valid with optional slot omitted
  {
    const auto r = dumpDialectAstBySchema("CreateTablespace", {{"name", "ts_fast"}});
    assert(r.ok);
    assert(r.dump == "create_tablespace(name=ts_fast)");
  }
  // Valid with optional slot included
  {
    const auto r = dumpDialectAstBySchema("create_extension",
                                          {{"name", "pg_trgm"}, {"ifNotExists", "true"}, {"schema", "ext"}});
    assert(r.ok);
    assert(r.dump == "create_extension(name=pg_trgm, ifNotExists=true, schema=ext)");
  }
  // Missing required slot produces error
  {
    const auto r = dumpDialectAstBySchema("CreateSubscription", {{"name", "sub1"}});
    assert(!r.ok && !r.errors.empty());
  }
  // Unknown slot produces error
  {
    const auto r = dumpDialectAstBySchema("DropTablespace", {{"name", "ts1"}, {"bogus", "1"}});
    assert(!r.ok && !r.errors.empty());
  }

  std::cout << "quesail-sql-dialect-ast-schema-cpp passed ("
            << kDialectAstStatements.size() << " descriptors, "
            << kDialectAstSlots.size() << " slots)\n";
  return 0;
}
