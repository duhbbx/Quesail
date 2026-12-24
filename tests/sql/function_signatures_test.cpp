// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/function_signatures.hpp"
#include "quesail/sql/compiler/signature_help.hpp"
#include <cassert>
#include <iostream>
#include <string>

using namespace quesail::sql::compiler;

int main() {
  const auto &all = allFunctionSignatures();
  assert(all.size() >= 60);

  // Canonical cross-dialect mapping
  assert(canonicalFunctionName("NVL") == "COALESCE");
  assert(canonicalFunctionName("IFNULL") == "COALESCE");
  assert(canonicalFunctionName("ISNULL") == "COALESCE");
  assert(canonicalFunctionName("SUBSTR") == "SUBSTRING");
  assert(canonicalFunctionName("LEN") == "LENGTH");
  assert(canonicalFunctionName("GROUP_CONCAT") == "STRING_AGG");
  assert(canonicalFunctionName("LISTAGG") == "STRING_AGG");

  // Family-preferred function selection
  assert(preferredFunctionNameForFamily("COALESCE", DialectFamily::Postgres) == "COALESCE");
  assert(preferredFunctionNameForFamily("COALESCE", DialectFamily::Oracle) == "COALESCE");
  assert(preferredFunctionNameForFamily("STRING_AGG", DialectFamily::Postgres) == "STRING_AGG");
  assert(preferredFunctionNameForFamily("STRING_AGG", DialectFamily::MySql) == "GROUP_CONCAT");
  assert(preferredFunctionNameForFamily("STRING_AGG", DialectFamily::Oracle) == "LISTAGG");
  assert(preferredFunctionNameForFamily("LENGTH", DialectFamily::SqlServer) == "LEN");

  // Null propagation invariants
  const auto *coalesce = findFunctionSignature("COALESCE");
  assert(coalesce != nullptr);
  assert(coalesce->nullPropagation == NullPropagation::NonNullIfAnyArgNonNull);
  const auto *count = findFunctionSignature("COUNT");
  assert(count != nullptr);
  assert(count->nullPropagation == NullPropagation::NeverNull);
  const auto *sum = findFunctionSignature("SUM");
  assert(sum != nullptr);
  assert(sum->nullPropagation == NullPropagation::AlwaysNullable);

  // Multiple overloads (DATEDIFF 2-arg MySQL & 3-arg SQL Server)
  const auto datediffs = findFunctionSignatures("DATEDIFF");
  assert(datediffs.size() == 2);
  const auto *msDiff = findFunctionSignature("DATEDIFF", DialectFamily::SqlServer);
  assert(msDiff != nullptr && msDiff->minArgs == 3);
  const auto *myDiff = findFunctionSignature("DATEDIFF", DialectFamily::MySql);
  assert(myDiff != nullptr && myDiff->minArgs == 2);

  // Signature help consumes the shared registry cleanly
  const std::string sql = "SELECT COALESCE(a, ";
  const auto help = sqlSignatureHelp(Dialect::PostgreSQL, sql, sql.size());
  assert(!help.signatures.empty());
  assert(help.signatures.front().label.find("COALESCE(") == 0);
  assert(help.activeParameter == 1);

  // Declarative type evaluation from registry
  SqlType intNotNull{TypeFamily::Integer, Nullability::NotNull};
  SqlType intNull{TypeFamily::Integer, Nullability::Nullable};
  SqlType strNotNull{TypeFamily::VarCharacter, Nullability::NotNull};
  SqlType nullLit{TypeFamily::Null, Nullability::Nullable};

  const auto coalT = inferCallTypeFromRegistry("COALESCE", DialectFamily::Postgres, {intNull, intNotNull});
  assert(coalT && coalT->family == TypeFamily::Integer && coalT->nullability == Nullability::NotNull);

  const auto cntT = inferCallTypeFromRegistry("COUNT", DialectFamily::Postgres, {intNull});
  assert(cntT && cntT->family == TypeFamily::Integer && cntT->nullability == Nullability::NotNull);

  const auto sumT = inferCallTypeFromRegistry("SUM", DialectFamily::Postgres, {intNotNull});
  assert(sumT && sumT->family == TypeFamily::Decimal && sumT->nullability == Nullability::Nullable);

  const auto lenT = inferCallTypeFromRegistry("LENGTH", DialectFamily::Postgres, {strNotNull});
  assert(lenT && lenT->family == TypeFamily::Integer && lenT->nullability == Nullability::NotNull);

  const auto lenNull = inferCallTypeFromRegistry("LENGTH", DialectFamily::Postgres, {nullLit});
  assert(lenNull && lenNull->nullability == Nullability::Nullable);

  const auto reLike = inferCallTypeFromRegistry("REGEXP_LIKE", DialectFamily::Postgres, {strNotNull, strNotNull});
  assert(reLike && reLike->family == TypeFamily::Boolean);

  const auto nowT = inferCallTypeFromRegistry("CURRENT_TIMESTAMP", DialectFamily::Postgres, {});
  assert(nowT && nowT->family == TypeFamily::Timestamp && nowT->nullability == Nullability::NotNull);

  // Arity mismatch returns nullopt
  assert(!inferCallTypeFromRegistry("LENGTH", DialectFamily::Postgres, {}).has_value());
  assert(!inferCallTypeFromRegistry("LENGTH", DialectFamily::Postgres, {strNotNull, strNotNull}).has_value());
  assert(!inferCallTypeFromRegistry("NONEXISTENT_FN", DialectFamily::Postgres, {}).has_value());

  // End-to-end compile uses registry-backed return type / nullability fallback
  {
    const auto comp = compile(Dialect::PostgreSQL, "SELECT COALESCE(NULL, 42), REGEXP_LIKE('abc', 'a')");
    assert(comp && comp->syntaxValid);
    assert(!comp->model.queries.empty());
    assert(comp->model.queries[0].projections.size() == 2);
  }

  std::cout << "quesail-sql-function-signatures passed\n";
  return 0;
}
