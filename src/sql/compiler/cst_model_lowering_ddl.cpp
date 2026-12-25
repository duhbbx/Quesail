// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"

namespace quesail::sql::compiler::cst_model_detail {

std::optional<QueryId> ModelLoweringCtx::lowerCreateDdl(const std::vector<TokenSlice> &tokens) {
  if (tokens.size() < 3) return std::nullopt;
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // CREATE

  bool orReplace = false;
  bool temp = false;
  bool unique = false;
  if (cur.atWord("OR") && cur.atWord("REPLACE", 1)) {
    cur.take();
    cur.take();
    orReplace = true;
  }
  if (cur.eatWord("TEMP") || cur.eatWord("TEMPORARY")) temp = true;
  if (cur.eatWord("UNIQUE")) unique = true;

  if (cur.atWord("TABLE")) {
    if (orReplace || unique) return std::nullopt;
    TokenCursor probe = cur;
    probe.take(); // TABLE
    bool ifNotExists = false;
    if (probe.atWord("IF") && probe.atWord("NOT", 1) && probe.atWord("EXISTS", 2)) {
      probe.take();
      probe.take();
      probe.take();
      ifNotExists = true;
    }
    SourceRange nameRange{};
    auto tblName = parseQualifiedName(probe, nameRange);
    if (!tblName.empty() && probe.eatWord("AS") &&
        (probe.atWord("SELECT") || probe.atWord("WITH"))) {
      std::vector<TokenSlice> queryToks(tokens.begin() + static_cast<std::ptrdiff_t>(probe.pos),
                                        tokens.end());
      const QueryId qid = allocateQuery(StatementKind::Create,
                                        {startTok.range.begin, tokens.back().range.end});
      const QueryId srcQuery = lowerSelectOrWith(queryToks, {}, {}, 1);
      if (srcQuery == 0) {
        program.queries.pop_back();
        return std::nullopt;
      }
      auto &q = program.queries[qid - 1];
      q.source = srcQuery;
      ModelDdl ddl;
      ddl.object = ObjectKind::Table;
      ddl.name = std::move(tblName);
      ddl.ifNotExists = ifNotExists;
      ddl.temporary = temp;
      q.ddl = std::move(ddl);
      bindingOrder.push_back(qid);
      return qid;
    }
    return lowerCreateTable(tokens);
  }

  if (cur.eatWord("VIEW")) {
    if (unique) return std::nullopt;
    bool ifNotExists = false;
    if (cur.atWord("IF") && cur.atWord("NOT", 1) && cur.atWord("EXISTS", 2)) {
      cur.take();
      cur.take();
      cur.take();
      ifNotExists = true;
    }
    SourceRange nameRange{};
    auto viewName = parseQualifiedName(cur, nameRange);
    if (viewName.empty()) return std::nullopt;

    std::vector<std::string> colNames;
    if (cur.atSym("(")) {
      const auto colToks = extractBalancedParens(cur);
      for (const auto &item : splitTopLevelCommas(colToks)) {
        if (item.size() != 1 || !isIdentToken(item.front())) return std::nullopt;
        colNames.push_back(stripIdentQuotes(item.front().text));
      }
    }
    if (!cur.eatWord("AS") || cur.eof()) return std::nullopt;
    if (!cur.atWord("SELECT") && !cur.atWord("WITH")) return std::nullopt;

    std::vector<TokenSlice> queryToks(tokens.begin() + static_cast<std::ptrdiff_t>(cur.pos),
                                      tokens.end());
    const QueryId qid = allocateQuery(StatementKind::Create,
                                      {startTok.range.begin, tokens.back().range.end});
    const QueryId srcQuery = lowerSelectOrWith(queryToks, {}, {}, 1);
    if (srcQuery == 0) {
      program.queries.pop_back();
      return std::nullopt;
    }
    auto &q = program.queries[qid - 1];
    q.source = srcQuery;
    ModelDdl ddl;
    ddl.object = ObjectKind::View;
    ddl.name = std::move(viewName);
    ddl.columns = std::move(colNames);
    ddl.orReplace = orReplace;
    ddl.temporary = temp;
    ddl.ifNotExists = ifNotExists;
    q.ddl = std::move(ddl);
    bindingOrder.push_back(qid);
    return qid;
  }

  if (cur.eatWord("INDEX")) {
    if (orReplace || temp) return std::nullopt;
    bool ifNotExists = false;
    if (cur.atWord("IF") && cur.atWord("NOT", 1) && cur.atWord("EXISTS", 2)) {
      cur.take();
      cur.take();
      cur.take();
      ifNotExists = true;
    }
    SourceRange idxRange{};
    auto idxName = parseQualifiedName(cur, idxRange);
    if (idxName.empty() || !cur.eatWord("ON")) return std::nullopt;
    SourceRange tblRange{};
    auto tblName = parseQualifiedName(cur, tblRange);
    if (tblName.empty() || !cur.atSym("(")) return std::nullopt;
    const auto keyToks = extractBalancedParens(cur);
    if (!cur.eof()) return std::nullopt; // Reject WHERE/INCLUDE/WITH/TABLESPACE for fallback.

    const QueryId qid = allocateQuery(StatementKind::Create,
                                      {startTok.range.begin, tokens.back().range.end});
    ModelDdl ddl;
    ddl.object = ObjectKind::Index;
    ddl.name = std::move(idxName);
    ddl.indexedTable = std::move(tblName);
    ddl.unique = unique;
    ddl.ifNotExists = ifNotExists;

    auto &q = program.queries[qid - 1];
    ModelTable idxTbl;
    idxTbl.name = ddl.indexedTable;
    idxTbl.sourceNameOrigin = tblRange;
    if (catalog) {
      if (auto def = catalog->findTable(names, idxTbl.name)) {
        idxTbl.definition = std::make_shared<TableDefinition>(std::move(*def));
      }
    }
    q.tables.push_back(std::move(idxTbl));
    const auto items = splitTopLevelCommas(keyToks);
    if (items.empty()) {
      program.queries.pop_back();
      return std::nullopt;
    }
    for (const auto &item : items) {
      if (item.empty() || !isIdentToken(item.front())) {
        program.queries.pop_back();
        return std::nullopt;
      }
      TokenCursor kc{item, 0};
      const auto colTok = kc.take();
      bool desc = false;
      if (kc.eatWord("DESC")) desc = true;
      else kc.eatWord("ASC");
      if (!kc.eof()) {
        program.queries.pop_back();
        return std::nullopt;
      }
      ModelExpression keyExpr;
      keyExpr.kind = ModelExprKind::Name;
      keyExpr.origin = colTok.range;
      keyExpr.name.push_back(stripIdentQuotes(colTok.text));
      bindColumnName(q, keyExpr, {});
      StandaloneIndexElement<std::vector<std::string>> elem;
      elem.expression = addExpr(q, std::move(keyExpr));
      elem.descending = desc;
      ddl.keys.push_back(std::move(elem));
    }
    q.ddl = std::move(ddl);
    bindingOrder.push_back(qid);
    return qid;
  }

  if (cur.eatWord("SCHEMA") || cur.eatWord("DATABASE")) {
    if (orReplace || temp || unique) return std::nullopt;
    const ObjectKind objKind = eqUpper(cur.previous().text, "SCHEMA")
                                   ? ObjectKind::Schema
                                   : ObjectKind::Database;
    bool ifNotExists = false;
    if (cur.atWord("IF") && cur.atWord("NOT", 1) && cur.atWord("EXISTS", 2)) {
      cur.take();
      cur.take();
      cur.take();
      ifNotExists = true;
    }
    SourceRange nameRange{};
    auto objName = parseQualifiedName(cur, nameRange);
    if (objName.empty() || !cur.eof()) return std::nullopt;

    const QueryId qid = allocateQuery(StatementKind::Create,
                                      {startTok.range.begin, tokens.back().range.end});
    ModelDdl ddl;
    ddl.object = objKind;
    ddl.name = std::move(objName);
    ddl.ifNotExists = ifNotExists;
    program.queries[qid - 1].ddl = std::move(ddl);
    bindingOrder.push_back(qid);
    return qid;
  }

  return std::nullopt;
}

std::optional<QueryId> ModelLoweringCtx::lowerDrop(const std::vector<TokenSlice> &tokens) {
  if (tokens.size() < 3) return std::nullopt;
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // DROP

  ObjectKind objKind = ObjectKind::Table;
  if (cur.eatWord("TABLE")) {
    objKind = ObjectKind::Table;
  } else if (cur.eatWord("VIEW")) {
    objKind = ObjectKind::View;
  } else if (cur.atWord("MATERIALIZED") && cur.atWord("VIEW", 1)) {
    cur.take();
    cur.take();
    objKind = ObjectKind::MaterializedView;
  } else if (cur.eatWord("INDEX")) {
    objKind = ObjectKind::Index;
  } else if (cur.eatWord("SCHEMA")) {
    objKind = ObjectKind::Schema;
  } else if (cur.eatWord("DATABASE")) {
    objKind = ObjectKind::Database;
  } else {
    return std::nullopt;
  }

  bool ifExists = false;
  if (cur.atWord("IF") && cur.atWord("EXISTS", 1)) {
    cur.take();
    cur.take();
    ifExists = true;
  }

  SourceRange nameRange{};
  auto targetName = parseQualifiedName(cur, nameRange);
  if (targetName.empty()) return std::nullopt;

  DropBehavior behavior = DropBehavior::Default;
  if (cur.eatWord("CASCADE")) behavior = DropBehavior::Cascade;
  else if (cur.eatWord("RESTRICT")) behavior = DropBehavior::Restrict;
  if (!cur.eof()) return std::nullopt;

  const QueryId qid = allocateQuery(StatementKind::Drop,
                                    {startTok.range.begin, tokens.back().range.end});
  ModelDdl ddl;
  ddl.object = objKind;
  ddl.name = targetName;
  ddl.names.push_back(std::move(targetName));
  ddl.ifExists = ifExists;
  ddl.dropBehavior = behavior;
  program.queries[qid - 1].ddl = std::move(ddl);
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerTruncate(const std::vector<TokenSlice> &tokens) {
  if (tokens.size() < 2) return std::nullopt;
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // TRUNCATE
  cur.eatWord("TABLE");

  SourceRange nameRange{};
  auto targetName = parseQualifiedName(cur, nameRange);
  if (targetName.empty()) return std::nullopt;

  DropBehavior behavior = DropBehavior::Default;
  if (cur.eatWord("CASCADE")) behavior = DropBehavior::Cascade;
  else if (cur.eatWord("RESTRICT")) behavior = DropBehavior::Restrict;
  if (!cur.eof()) return std::nullopt;

  const QueryId qid = allocateQuery(StatementKind::Truncate,
                                    {startTok.range.begin, tokens.back().range.end});
  ModelDdl ddl;
  ddl.object = ObjectKind::Table;
  ddl.name = targetName;
  ddl.names.push_back(targetName);
  ddl.truncateTargets.push_back({std::move(targetName), false, false});
  ddl.dropBehavior = behavior;
  program.queries[qid - 1].ddl = std::move(ddl);
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerAlterTable(const std::vector<TokenSlice> &tokens) {
  if (tokens.size() < 5) return std::nullopt;
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // ALTER
  if (!cur.eatWord("TABLE")) return std::nullopt;

  bool ifExists = false;
  if (cur.atWord("IF") && cur.atWord("EXISTS", 1)) {
    cur.take();
    cur.take();
    ifExists = true;
  }

  SourceRange tblRange{};
  auto tblName = parseQualifiedName(cur, tblRange);
  if (tblName.empty() || cur.eof()) return std::nullopt;

  std::vector<TokenSlice> rest(tokens.begin() + static_cast<std::ptrdiff_t>(cur.pos),
                               tokens.end());
  const auto actionGroups = splitTopLevelCommas(rest);
  if (actionGroups.empty()) return std::nullopt;

  ModelDdl ddl;
  ddl.object = ObjectKind::Table;
  ddl.name = std::move(tblName);
  ddl.ifExists = ifExists;

  for (const auto &group : actionGroups) {
    if (group.empty()) return std::nullopt;
    TokenCursor ac{group, 0};
    BasicAlterAction<std::string, std::vector<std::string>> action;

    if (ac.eatWord("ADD")) {
      const bool hadColumn = ac.eatWord("COLUMN");
      if (!hadColumn && (ac.atWord("CONSTRAINT") || ac.atWord("PRIMARY") ||
                         ac.atWord("UNIQUE") || ac.atWord("FOREIGN") ||
                         ac.atWord("CHECK") || ac.atWord("INDEX"))) {
        return std::nullopt;
      }
      if (ac.atWord("IF") && ac.atWord("NOT", 1) && ac.atWord("EXISTS", 2)) {
        ac.take();
        ac.take();
        ac.take();
        action.ifNotExists = true;
      }
      if (!isIdentToken(ac.peek())) return std::nullopt;
      BasicColumnSpec<std::string, std::vector<std::string>> col;
      col.origin = {group.front().range.begin, group.back().range.end};
      col.name = stripIdentQuotes(ac.take().text);
      auto spec = parseTypeSpec(ac);
      if (!spec) return std::nullopt;
      col.type = *spec;
      while (!ac.eof()) {
        if (ac.atWord("NOT") && ac.atWord("NULL", 1)) {
          ac.take();
          ac.take();
          col.nullable = false;
        } else if (ac.eatWord("NULL")) {
          col.nullable = true;
        } else {
          return std::nullopt;
        }
      }
      action.kind = AlterKind::AddColumn;
      action.name = col.name;
      action.column = std::move(col);
      ddl.actions.push_back(std::move(action));
      continue;
    }

    if (ac.eatWord("DROP")) {
      if (!ac.eatWord("COLUMN") && (ac.atWord("CONSTRAINT") || ac.atWord("PRIMARY") ||
                                    ac.atWord("INDEX") || ac.atWord("FOREIGN"))) {
        return std::nullopt;
      }
      if (ac.atWord("IF") && ac.atWord("EXISTS", 1)) {
        ac.take();
        ac.take();
        action.ifExists = true;
      }
      if (!isIdentToken(ac.peek())) return std::nullopt;
      action.kind = AlterKind::DropColumn;
      action.name = stripIdentQuotes(ac.take().text);
      if (ac.eatWord("CASCADE")) action.dropBehavior = DropBehavior::Cascade;
      else if (ac.eatWord("RESTRICT")) action.dropBehavior = DropBehavior::Restrict;
      if (!ac.eof()) return std::nullopt;
      ddl.actions.push_back(std::move(action));
      continue;
    }

    if (ac.eatWord("RENAME")) {
      if (ac.eatWord("TO")) {
        if (!isIdentToken(ac.peek())) return std::nullopt;
        action.kind = AlterKind::RenameTable;
        action.newName = stripIdentQuotes(ac.take().text);
        if (!ac.eof()) return std::nullopt;
        ddl.actions.push_back(std::move(action));
        continue;
      }
      if (ac.eatWord("COLUMN") || isIdentToken(ac.peek())) {
        if (!isIdentToken(ac.peek())) return std::nullopt;
        action.name = stripIdentQuotes(ac.take().text);
        if (!ac.eatWord("TO") || !isIdentToken(ac.peek())) return std::nullopt;
        action.newName = stripIdentQuotes(ac.take().text);
        if (!ac.eof()) return std::nullopt;
        action.kind = AlterKind::RenameColumn;
        ddl.actions.push_back(std::move(action));
        continue;
      }
      return std::nullopt;
    }

    return std::nullopt;
  }

  const QueryId qid = allocateQuery(StatementKind::Alter,
                                    {startTok.range.begin, tokens.back().range.end});
  auto &q = program.queries[qid - 1];
  ModelTable tbl;
  tbl.name = ddl.name;
  tbl.sourceNameOrigin = tblRange;
  if (catalog) {
    if (auto def = catalog->findTable(names, tbl.name)) {
      tbl.definition = std::make_shared<TableDefinition>(std::move(*def));
    }
  }
  q.tables.push_back(std::move(tbl));
  q.ddl = std::move(ddl);
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerCreateTable(const std::vector<TokenSlice> &tokens) {
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // CREATE
  bool temp = false;
  if (cur.eatWord("TEMP") || cur.eatWord("TEMPORARY")) temp = true;
  if (!cur.eatWord("TABLE")) return std::nullopt;

  bool ifNotExists = false;
  if (cur.atWord("IF") && cur.atWord("NOT", 1) && cur.atWord("EXISTS", 2)) {
    cur.take();
    cur.take();
    cur.take();
    ifNotExists = true;
  }

  SourceRange nameRange{};
  auto tblName = parseQualifiedName(cur, nameRange);
  if (tblName.empty()) return std::nullopt;

  const QueryId qid = allocateQuery(StatementKind::Create,
                                    {startTok.range.begin, tokens.back().range.end});
  auto &q = program.queries[qid - 1];
  ModelDdl ddl;
  ddl.object = ObjectKind::Table;
  ddl.name = std::move(tblName);
  ddl.ifNotExists = ifNotExists;
  ddl.temporary = temp;

  if (cur.atSym("(")) {
    const auto bodyToks = extractBalancedParens(cur);
    for (const auto &item : splitTopLevelCommas(bodyToks)) {
      if (item.empty()) continue;
      TokenCursor cc{item, 0};
      if (cc.atWord("PRIMARY") || cc.atWord("UNIQUE") || cc.atWord("FOREIGN") ||
          cc.atWord("CONSTRAINT") || cc.atWord("CHECK")) {
        BasicConstraint<std::string, std::vector<std::string>> con;
        con.origin = {item.front().range.begin, item.back().range.end};
        if (cc.eatWord("CONSTRAINT") && isIdentToken(cc.peek())) {
          con.name = stripIdentQuotes(cc.take().text);
        }
        if (cc.eatWord("PRIMARY")) {
          cc.eatWord("KEY");
          con.kind = ConstraintKind::PrimaryKey;
        } else if (cc.eatWord("UNIQUE")) {
          con.kind = ConstraintKind::Unique;
        } else if (cc.eatWord("FOREIGN")) {
          cc.eatWord("KEY");
          con.kind = ConstraintKind::ForeignKey;
        } else {
          con.kind = ConstraintKind::Check;
        }
        if (cc.atSym("(")) {
          const auto cols = extractBalancedParens(cc);
          for (const auto &cPart : splitTopLevelCommas(cols)) {
            if (!cPart.empty() && isIdentToken(cPart.front())) {
              con.columns.push_back(stripIdentQuotes(cPart.front().text));
            }
          }
        }
        ddl.constraints.push_back(std::move(con));
        continue;
      }
      if (!isIdentToken(cc.peek())) continue;
      BasicColumnSpec<std::string, std::vector<std::string>> col;
      col.origin = {item.front().range.begin, item.back().range.end};
      col.name = stripIdentQuotes(cc.take().text);
      if (auto spec = parseTypeSpec(cc)) {
        col.type = *spec;
      }
      while (!cc.eof()) {
        if (cc.atWord("NOT") && cc.atWord("NULL", 1)) {
          cc.take();
          cc.take();
          col.nullable = false;
        } else if (cc.eatWord("NULL")) {
          col.nullable = true;
        } else if (cc.atWord("PRIMARY") && cc.atWord("KEY", 1)) {
          cc.take();
          cc.take();
          BasicConstraint<std::string, std::vector<std::string>> pk;
          pk.kind = ConstraintKind::PrimaryKey;
          pk.origin = col.origin;
          col.constraints.push_back(std::move(pk));
        } else if (cc.eatWord("UNIQUE")) {
          BasicConstraint<std::string, std::vector<std::string>> uq;
          uq.kind = ConstraintKind::Unique;
          uq.origin = col.origin;
          col.constraints.push_back(std::move(uq));
        } else {
          cc.take();
        }
      }
      ddl.definitions.push_back(std::move(col));
    }
  }
  q.ddl = std::move(ddl);
  bindingOrder.push_back(qid);
  return qid;
}

} // namespace quesail::sql::compiler::cst_model_detail
