#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

// Type names are canonicalized by the PostgreSQL frontend. A quoted
// mixed-case type or an array of vectors is a different operand.
enum class PostgresVectorKind { None, Dense, Half, Sparse, Bit };
inline PostgresVectorKind postgresVectorKind(const SqlType &type) {
  if (type.arrayDimensions || type.opaqueName.empty() || type.opaqueName.size() > 2)
    return PostgresVectorKind::None;
  const auto &name = type.opaqueName.back();
  const bool catalog = type.opaqueName.size() == 2 && type.opaqueName.front() == "pg_catalog";
  if ((type.opaqueName.size() == 1 || catalog) && (name == "bit" || name == "varbit"))
    return PostgresVectorKind::Bit;
  if (!catalog) {
    if (name == "vector") return PostgresVectorKind::Dense;
    if (name == "halfvec") return PostgresVectorKind::Half;
    if (name == "sparsevec") return PostgresVectorKind::Sparse;
  }
  return PostgresVectorKind::None;
}
inline std::optional<std::uint64_t> postgresBitLiteralWidth(std::string_view spelling) {
  if (spelling.size() < 3 || spelling[1] != '\'' || spelling.back() != '\'') return {};
  const bool hex = spelling.front() == 'X';
  if (!hex && spelling.front() != 'B') return {};
  const auto digits = spelling.substr(2, spelling.size() - 3);
  if (digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "01") != std::string_view::npos) return {};
  return std::uint64_t(digits.size()) * (hex ? 4 : 1);
}

struct PostgresVectorClass {
  std::string_view name;
  PostgresVectorKind kind;
  bool ivfflat;
};
inline constexpr PostgresVectorClass postgresVectorClasses[] = {
    {"vector_l2_ops", PostgresVectorKind::Dense, true},
    {"vector_ip_ops", PostgresVectorKind::Dense, true},
    {"vector_cosine_ops", PostgresVectorKind::Dense, true},
    {"vector_l1_ops", PostgresVectorKind::Dense, false},
    {"halfvec_l2_ops", PostgresVectorKind::Half, true},
    {"halfvec_ip_ops", PostgresVectorKind::Half, true},
    {"halfvec_cosine_ops", PostgresVectorKind::Half, true},
    {"halfvec_l1_ops", PostgresVectorKind::Half, false},
    {"sparsevec_l2_ops", PostgresVectorKind::Sparse, false},
    {"sparsevec_ip_ops", PostgresVectorKind::Sparse, false},
    {"sparsevec_cosine_ops", PostgresVectorKind::Sparse, false},
    {"sparsevec_l1_ops", PostgresVectorKind::Sparse, false},
    {"bit_hamming_ops", PostgresVectorKind::Bit, true},
    {"bit_jaccard_ops", PostgresVectorKind::Bit, false},
};
void validatePostgresVectorIndex(Compilation &, const ModelStatement &);

struct PostgresVectorLiteral {
  std::optional<std::uint64_t> dimensions;
  const char *error = nullptr;
};
PostgresVectorLiteral postgresVectorLiteral(Compilation &, const std::string &, PostgresVectorKind);
} // namespace quesail::sql::compiler
