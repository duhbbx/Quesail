// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "parser.hpp"
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"

namespace quesail::sql::compiler {

struct DialectAstParser {
  static ModelStatement parseAdminDdl(Parser &p);
  static SchemaParseResult tryParseSchemaBackedDdl(const std::vector<Token> &tokens, std::size_t startIdx = 0);
  static void parseAlterDialectDdl(Parser &p, ModelStatement &s, const ModelDdl &d);
  static ModelStatement parseGrantRevoke(Parser &p);
  static ModelStatement parseMaintenance(Parser &p);
  static ModelStatement parseSession(Parser &p);
  static ModelStatement parseDataTransfer(Parser &p);
  static ModelStatement parseExtendedInsert(Parser &p);
  static ModelStatement parseExtendedUpdate(Parser &p);
  static ModelStatement parseDialectDelete(Parser &p);
  static ModelStatement parseDynamicExec(Parser &p);
  static ModelStatement parseDialectExplain(Parser &p);
  static ModelStatement parseRoutineBlock(Parser &p, bool isPackage = false);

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
  static bool tryMatchPrefixModifier(Parser &p, ModelDialectAdminDdl &ast);
  static std::vector<DialectRoutineParam> parseRoutineParameters(Parser &p);
};

} // namespace quesail::sql::compiler
