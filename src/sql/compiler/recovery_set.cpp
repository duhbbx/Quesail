// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/recovery_set.hpp"

namespace quesail::sql::compiler {

RecoveryAnchor recoveryAnchorFor(std::string_view upperWordOrSym) noexcept {
  if (upperWordOrSym.empty()) return RecoveryAnchor::End;
  if (upperWordOrSym == ";") return RecoveryAnchor::Semicolon;
  if (upperWordOrSym == ")") return RecoveryAnchor::RightParen;
  if (upperWordOrSym == ",") return RecoveryAnchor::Comma;
  if (upperWordOrSym == "SELECT") return RecoveryAnchor::Select;
  if (upperWordOrSym == "FROM") return RecoveryAnchor::From;
  if (upperWordOrSym == "WHERE") return RecoveryAnchor::Where;
  if (upperWordOrSym == "GROUP") return RecoveryAnchor::Group;
  if (upperWordOrSym == "HAVING") return RecoveryAnchor::Having;
  if (upperWordOrSym == "ORDER") return RecoveryAnchor::Order;
  if (upperWordOrSym == "LIMIT" || upperWordOrSym == "OFFSET" || upperWordOrSym == "FETCH") {
    return RecoveryAnchor::Limit;
  }
  if (upperWordOrSym == "UNION" || upperWordOrSym == "INTERSECT" ||
      upperWordOrSym == "EXCEPT" || upperWordOrSym == "MINUS") {
    return RecoveryAnchor::Union;
  }
  if (upperWordOrSym == "QUALIFY") return RecoveryAnchor::Qualify;
  if (upperWordOrSym == "WINDOW") return RecoveryAnchor::Window;
  if (upperWordOrSym == "SET") return RecoveryAnchor::Set;
  if (upperWordOrSym == "VALUES") return RecoveryAnchor::Values;
  if (upperWordOrSym == "INTO") return RecoveryAnchor::Into;
  if (upperWordOrSym == "RETURNING") return RecoveryAnchor::Returning;
  return RecoveryAnchor::None;
}

bool RecoverySet::matches(std::string_view upperWordOrSym) const noexcept {
  const RecoveryAnchor anchor = recoveryAnchorFor(upperWordOrSym);
  return anchor != RecoveryAnchor::None && has(anchor);
}

} // namespace quesail::sql::compiler
