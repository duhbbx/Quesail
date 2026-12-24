// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "parser.hpp"
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"

namespace quesail::sql::compiler {

struct DialectAstParser {
  static Statement parseAdminDdl(Parser &p);
  static SchemaParseResult tryParseSchemaBackedDdl(const std::vector<Token> &tokens, std::size_t startIdx = 0);
  static void parseAlterDialectDdl(Parser &p, Statement &s, const DdlSyntax &d);
  static Statement parseGrantRevoke(Parser &p);
  static Statement parseMaintenance(Parser &p);
  static Statement parseSession(Parser &p);
  static Statement parseDataTransfer(Parser &p);
  static Statement parseExtendedInsert(Parser &p);
  static Statement parseExtendedUpdate(Parser &p);
  static Statement parseDialectDelete(Parser &p);
  static Statement parseDynamicExec(Parser &p);
  static Statement parseDialectExplain(Parser &p);
  static Statement parseRoutineBlock(Parser &p, bool isPackage = false);

  static QualifiedName parseQualifiedTarget(Parser &p);
  static std::vector<DialectDdlClause> parseStructuredClauses(Parser &p);
  static DialectObjectKind classifyObjectWords(std::string_view w1,
                                               std::string_view w2,
                                               std::string_view w3,
                                               std::size_t &consumed,
                                               std::string &canonical);
  static DialectObjectKind fromDdlObjectKind(ObjectKind kind);
  static std::string collectParenText(Parser &p);
  static std::vector<std::pair<std::string, std::string>> parseOptionEntries(Parser &p);
  static std::string tokenText(const Token &tok);
  static bool tryMatchPrefixModifier(Parser &p, DialectAdminDdlSyntax &ast);
  static std::vector<DialectRoutineParam> parseRoutineParameters(Parser &p);
};

} // namespace quesail::sql::compiler
