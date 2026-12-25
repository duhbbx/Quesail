// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"

namespace quesail::sql::compiler::cst_model_detail {

namespace {

ReferenceAction parseRefActionTok(TokenCursor &c) {
  if (c.eatWord("CASCADE")) return ReferenceAction::Cascade;
  if (c.eatWord("RESTRICT")) return ReferenceAction::Restrict;
  if (c.atWord("SET") && c.atWord("NULL", 1)) { c.take(); c.take(); return ReferenceAction::SetNull; }
  if (c.atWord("SET") && c.atWord("DEFAULT", 1)) { c.take(); c.take(); return ReferenceAction::SetDefault; }
  if (c.atWord("NO") && c.atWord("ACTION", 1)) { c.take(); c.take(); return ReferenceAction::NoAction; }
  return ReferenceAction::None;
}

void parseReferencesClause(BasicConstraint<std::string, std::vector<std::string>> &fk, TokenCursor &c) {
  SourceRange refRange{};
  fk.referencedTable = parseQualifiedName(c, refRange);
  if (c.atSym("(")) {
    const auto rcols = extractBalancedParens(c);
    for (const auto &cp : splitTopLevelCommas(rcols)) {
      if (!cp.empty() && isIdentToken(cp.front())) {
        fk.referencedColumns.push_back(stripIdentQuotes(cp.front().text));
      }
    }
  }
  while (c.atWord("ON") && (c.atWord("DELETE", 1) || c.atWord("UPDATE", 1))) {
    c.take();
    const bool isDel = c.eatWord("DELETE");
    if (!isDel) c.eatWord("UPDATE");
    const auto act = parseRefActionTok(c);
    if (isDel) fk.onDelete = act;
    else fk.onUpdate = act;
  }
}

bool parseTableConstraintClause(ModelLoweringCtx &ctx,
                                QueryId qid,
                                TokenCursor &cc,
                                SourceRange origin,
                                BasicConstraint<std::string, std::vector<std::string>> &con) {
  con.origin = origin;
  if (cc.eatWord("CONSTRAINT")) {
    if (!isIdentToken(cc.peek())) return false;
    con.name = stripIdentQuotes(cc.take().text);
  }
  if (cc.eatWord("PRIMARY")) {
    if (!cc.eatWord("KEY")) return false;
    con.kind = ConstraintKind::PrimaryKey;
  } else if (cc.eatWord("UNIQUE")) {
    con.kind = ConstraintKind::Unique;
  } else if (cc.eatWord("FOREIGN")) {
    if (!cc.eatWord("KEY")) return false;
    con.kind = ConstraintKind::ForeignKey;
  } else if (cc.eatWord("CHECK")) {
    con.kind = ConstraintKind::Check;
  } else {
    return false;
  }
  if (con.kind == ConstraintKind::Check) {
    if (!cc.atSym("(")) return false;
    const auto exprToks = extractBalancedParens(cc);
    con.check = ctx.lowerExprTokens(qid, exprToks);
    if (!con.check) return false;
  } else {
    if (!cc.atSym("(")) return false;
    const auto cols = extractBalancedParens(cc);
    for (const auto &cPart : splitTopLevelCommas(cols)) {
      if (!cPart.empty() && isIdentToken(cPart.front())) {
        con.columns.push_back(stripIdentQuotes(cPart.front().text));
      }
    }
    if (con.columns.empty()) return false;
  }
  if (con.kind == ConstraintKind::ForeignKey) {
    if (!cc.eatWord("REFERENCES")) return false;
    parseReferencesClause(con, cc);
    if (con.referencedTable.empty()) return false;
  }
  return true;
}

} // namespace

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
    bool concurrently = false;
    if (cur.eatWord("CONCURRENTLY")) {
      if (!dialectSpecFor(dialect).isFamily(DialectFamily::Postgres)) return std::nullopt;
      concurrently = true;
    }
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
    ddl.postgresIndexConcurrently = concurrently;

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
  if (dialectParserTraits(dialect).unquotedIdentFoldsUpper) {
    for (auto &part : targetName) part = upperCopy(part);
  }

  DropBehavior behavior = DropBehavior::Default;
  if (cur.eatWord("CASCADE")) behavior = DropBehavior::Cascade;
  else if (cur.eatWord("RESTRICT")) behavior = DropBehavior::Restrict;
  if (!cur.eof()) return std::nullopt;

  const QueryId qid = allocateQuery(StatementKind::Drop,
                                    {startTok.range.begin, tokens.back().range.end});
  ModelDdl ddl;
  ddl.object = objKind;
  ddl.name = targetName;
  ddl.nameOrigin = nameRange;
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
  if (dialectParserTraits(dialect).unquotedIdentFoldsUpper) {
    for (auto &part : targetName) part = upperCopy(part);
  }

  DropBehavior behavior = DropBehavior::Default;
  if (cur.eatWord("CASCADE")) behavior = DropBehavior::Cascade;
  else if (cur.eatWord("RESTRICT")) behavior = DropBehavior::Restrict;
  if (!cur.eof()) return std::nullopt;

  const QueryId qid = allocateQuery(StatementKind::Truncate,
                                    {startTok.range.begin, tokens.back().range.end});
  ModelDdl ddl;
  ddl.object = ObjectKind::Table;
  ddl.name = targetName;
  ddl.nameOrigin = nameRange;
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
                         ac.atWord("CHECK"))) {
        const QueryId tmpQid = allocateQuery(StatementKind::Alter,
                                             {startTok.range.begin, tokens.back().range.end});
        BasicConstraint<std::string, std::vector<std::string>> con;
        const bool ok = parseTableConstraintClause(
            *this, tmpQid, ac, {group.front().range.begin, group.back().range.end}, con) && ac.eof();
        // Move any CHECK expressions into the main ALTER query below; for simplicity only inline when ok.
        if (!ok) {
          program.queries.pop_back();
          return std::nullopt;
        }
        // Record via shared ALTER query by committing on first constraint or rejecting multi-action CHECK.
        if (actionGroups.size() > 1) {
          program.queries.pop_back();
          return std::nullopt;
        }
        auto &q = program.queries[tmpQid - 1];
        if (catalog) {
          if (auto def = catalog->findTable(names, ddl.name)) {
            ModelTable tbl;
            tbl.name = ddl.name;
            tbl.sourceNameOrigin = tblRange;
            tbl.definition = std::make_shared<TableDefinition>(std::move(*def));
            q.tables.push_back(std::move(tbl));
          }
        }
        // Re-lower CHECK against populated q.tables so column refs bind!
        if (con.kind == ConstraintKind::Check) {
          TokenCursor re{group, 0};
          re.eatWord("ADD");
          con = {};
          if (!parseTableConstraintClause(
                  *this, tmpQid, re, {group.front().range.begin, group.back().range.end}, con) || !re.eof()) {
            program.queries.pop_back();
            return std::nullopt;
          }
        }
        action.kind = AlterKind::AddConstraint;
        action.name = con.name;
        action.constraint = std::move(con);
        ddl.actions.push_back(std::move(action));
        q.ddl = std::move(ddl);
        bindingOrder.push_back(tmpQid);
        return tmpQid;
      }
      if (!hadColumn && ac.atWord("INDEX")) {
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
  if (dialectParserTraits(dialect).unquotedIdentFoldsUpper) {
    for (auto &part : tblName) part = upperCopy(part);
  }

  const QueryId qid = allocateQuery(StatementKind::Create,
                                    {startTok.range.begin, tokens.back().range.end});
  auto &q = program.queries[qid - 1];
  ModelDdl ddl;
  ddl.object = ObjectKind::Table;
  ddl.name = std::move(tblName);
  ddl.ifNotExists = ifNotExists;
  ddl.temporary = temp;

  if (cur.atSym("(")) {
    const auto parseRefAction = [](TokenCursor &c) -> ReferenceAction {
      if (c.eatWord("CASCADE")) return ReferenceAction::Cascade;
      if (c.eatWord("RESTRICT")) return ReferenceAction::Restrict;
      if (c.atWord("SET") && c.atWord("NULL", 1)) { c.take(); c.take(); return ReferenceAction::SetNull; }
      if (c.atWord("SET") && c.atWord("DEFAULT", 1)) { c.take(); c.take(); return ReferenceAction::SetDefault; }
      if (c.atWord("NO") && c.atWord("ACTION", 1)) { c.take(); c.take(); return ReferenceAction::NoAction; }
      return ReferenceAction::None;
    };
    const auto parseReferences = [&](BasicConstraint<std::string, std::vector<std::string>> &fk, TokenCursor &c) {
      SourceRange refRange{};
      fk.referencedTable = parseQualifiedName(c, refRange);
      if (c.atSym("(")) {
        const auto rcols = extractBalancedParens(c);
        for (const auto &cp : splitTopLevelCommas(rcols)) {
          if (!cp.empty() && isIdentToken(cp.front())) {
            fk.referencedColumns.push_back(stripIdentQuotes(cp.front().text));
          }
        }
      }
      while (c.atWord("ON") && (c.atWord("DELETE", 1) || c.atWord("UPDATE", 1))) {
        c.take();
        const bool isDel = c.eatWord("DELETE");
        if (!isDel) c.eatWord("UPDATE");
        const auto act = parseRefAction(c);
        if (isDel) fk.onDelete = act;
        else fk.onUpdate = act;
      }
    };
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
          cc.eatWord("CHECK");
          con.kind = ConstraintKind::Check;
        }
        if (con.kind == ConstraintKind::Check && cc.atSym("(")) {
          const auto exprToks = extractBalancedParens(cc);
          con.check = lowerExprTokens(qid, exprToks);
        } else if (cc.atSym("(")) {
          const auto cols = extractBalancedParens(cc);
          for (const auto &cPart : splitTopLevelCommas(cols)) {
            if (!cPart.empty() && isIdentToken(cPart.front())) {
              con.columns.push_back(stripIdentQuotes(cPart.front().text));
            }
          }
        }
        if (con.kind == ConstraintKind::ForeignKey && cc.eatWord("REFERENCES")) {
          parseReferences(con, cc);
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
          pk.columns.push_back(col.name);
          pk.origin = col.origin;
          col.constraints.push_back(std::move(pk));
        } else if (cc.eatWord("UNIQUE")) {
          BasicConstraint<std::string, std::vector<std::string>> uq;
          uq.kind = ConstraintKind::Unique;
          uq.columns.push_back(col.name);
          uq.origin = col.origin;
          col.constraints.push_back(std::move(uq));
        } else if (cc.eatWord("DEFAULT")) {
          std::vector<TokenSlice> defToks;
          int pd = 0;
          while (!cc.eof()) {
            const auto &pk = cc.peek();
            if (pd == 0 && pk.kind == TokenKind::Word &&
                (eqUpper(pk.text, "NOT") || eqUpper(pk.text, "NULL") ||
                 eqUpper(pk.text, "PRIMARY") || eqUpper(pk.text, "UNIQUE") ||
                 eqUpper(pk.text, "CHECK") || eqUpper(pk.text, "REFERENCES") ||
                 eqUpper(pk.text, "CONSTRAINT") || eqUpper(pk.text, "GENERATED") ||
                 eqUpper(pk.text, "AUTO_INCREMENT") || eqUpper(pk.text, "IDENTITY"))) {
              break;
            }
            if (pk.kind == TokenKind::Symbol && pk.text == "(") ++pd;
            else if (pk.kind == TokenKind::Symbol && pk.text == ")" && pd > 0) --pd;
            defToks.push_back(cc.take());
          }
          col.defaultValue = lowerExprTokens(qid, defToks);
        } else if (cc.eatWord("CHECK")) {
          BasicConstraint<std::string, std::vector<std::string>> ck;
          ck.kind = ConstraintKind::Check;
          ck.origin = col.origin;
          if (cc.atSym("(")) {
            ck.check = lowerExprTokens(qid, extractBalancedParens(cc));
          }
          col.constraints.push_back(std::move(ck));
        } else if (cc.eatWord("REFERENCES")) {
          BasicConstraint<std::string, std::vector<std::string>> fk;
          fk.kind = ConstraintKind::ForeignKey;
          fk.origin = col.origin;
          fk.columns.push_back(col.name);
          parseReferences(fk, cc);
          col.constraints.push_back(std::move(fk));
        } else if (cc.eatWord("AUTO_INCREMENT")) {
          col.identity = IdentityKind::AutoIncrement;
        } else if (cc.eatWord("GENERATED")) {
          bool byDefault = false;
          if (cc.eatWord("ALWAYS")) {
            byDefault = false;
          } else if (cc.atWord("BY") && cc.atWord("DEFAULT", 1)) {
            cc.take();
            cc.take();
            byDefault = true;
          }
          if (cc.eatWord("AS")) {
            if (cc.eatWord("IDENTITY")) {
              col.identity = byDefault ? IdentityKind::GeneratedByDefault
                                       : IdentityKind::GeneratedAlways;
            } else if (cc.atSym("(")) {
              col.generated = lowerExprTokens(qid, extractBalancedParens(cc));
              if (cc.eatWord("STORED")) col.stored = true;
              else if (cc.eatWord("VIRTUAL")) col.stored = false;
            }
          }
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

void ModelLoweringCtx::lowerInsertConflictsRef(QueryId qid,
                                               const SmallRefVec<16> &kids,
                                               std::size_t &idx) {
  if (idx >= kids.size() || !isWordRef(kids[idx], "ON")) return;
  auto directKids = [](cst::SyntaxRef node) {
    std::vector<cst::SyntaxRef> out;
    if (!node.isNode()) return out;
    for (const auto c : node.children()) {
      if (!c || c.isMissing() || c.kind() == cst::SyntaxKind::Semicolon ||
          c.kind() == cst::SyntaxKind::EndOfFile) {
        continue;
      }
      if (c.isToken()) {
        const auto *gt = c.greenToken();
        if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) {
          continue;
        }
      }
      out.push_back(c);
    }
    return out;
  };
  auto lowerSetAssignments = [&](cst::SetClauseRef setClause,
                                 std::vector<Assignment> &outAsgns) {
    for (const auto asgnRef : setClause.assignments()) {
      const auto aKids = directKids(asgnRef);
      if (aKids.size() < 3 || !isSymRef(aKids[1], "=")) continue;
      ModelExpression targetExpr;
      targetExpr.kind = ModelExprKind::Name;
      if (auto qn = aKids[0].as<cst::QualifiedNameRef>()) {
        std::vector<bool> quoted;
        bool star = false;
        readQualifiedNameRef(*qn, targetExpr.name, quoted, star);
        targetExpr.nameQuoted = std::move(quoted);
      } else if (isIdentRef(aKids[0])) {
        targetExpr.name.push_back(stripIdentQuotes(aKids[0].text()));
      }
      if (targetExpr.name.empty()) continue;
      targetExpr.value = targetExpr.name.back();
      targetExpr.origin = shiftedRange(aKids[0]);
      bindColumnName(program.queries[qid - 1], targetExpr, {});
      const ExprId tid = addExpr(qid, std::move(targetExpr));
      const ExprId vid = lowerExprRef(qid, aKids[2], {}, {}, 1);
      if (vid) {
        Assignment asgn;
        asgn.targets.push_back(tid);
        asgn.value = vid;
        outAsgns.push_back(std::move(asgn));
      }
    }
  };

  if (idx + 1 < kids.size() && isWordRef(kids[idx + 1], "CONFLICT")) {
    const SourceRange startOrigin = shiftedRange(kids[idx]);
    idx += 2;
    ModelConflict conflict;
    conflict.origin = startOrigin;

    if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::ParenthesizedGroup) {
      const bool isSqlite = dialectSpecFor(dialect).isFamily(DialectFamily::Sqlite);
      for (const auto item : kids[idx++].children()) {
        if (!item || isSymRef(item, "(") || isSymRef(item, ")") || isSymRef(item, ",")) {
          continue;
        }
        if (isSqlite && isWordRef(item, "NULLS")) {
          diagnostics.push_back({DiagnosticCode::ExpectedToken, shiftedRange(item),
                                 "SQLite conflict target does not support NULLS ordering", {}, {}});
          return;
        }
        if (isWordRef(item, "ASC") || isWordRef(item, "DESC") ||
            isWordRef(item, "NULLS") || isWordRef(item, "FIRST") || isWordRef(item, "LAST")) {
          continue;
        }
        const ExprId tid = lowerExprRef(qid, item, {}, {}, 1);
        if (tid) {
          ConflictTarget<std::vector<std::string>> tgt;
          tgt.expression = tid;
          conflict.targets.push_back(std::move(tgt));
        }
      }
    } else if (idx + 2 < kids.size() && isWordRef(kids[idx], "ON") &&
               isWordRef(kids[idx + 1], "CONSTRAINT")) {
      if (dialectSpecFor(dialect).isFamily(DialectFamily::Sqlite)) {
        diagnostics.push_back({DiagnosticCode::ExpectedToken, shiftedRange(kids[idx]),
                               "SQLite does not support ON CONFLICT ON CONSTRAINT", {}, {}});
        return;
      }
      idx += 2;
      std::string cname;
      if (auto qn = kids[idx].as<cst::QualifiedNameRef>()) {
        std::vector<std::string> parts;
        std::vector<bool> quoted;
        bool star = false;
        readQualifiedNameRef(*qn, parts, quoted, star);
        if (parts.size() == 1) cname = std::move(parts.front());
      } else if (isIdentRef(kids[idx])) {
        cname = stripIdentQuotes(kids[idx].text());
      }
      if (cname.empty()) { hadUnsupportedFeature = true; return; }
      conflict.constraint = std::move(cname);
      ++idx;
    }

    if (idx < kids.size() && isWordRef(kids[idx], "DO")) ++idx;
    if (idx < kids.size() && isWordRef(kids[idx], "NOTHING")) {
      conflict.action = ConflictClause::Action::Nothing;
      conflict.actionRange = shiftedRange(kids[idx++]);
      conflict.origin.end = conflict.actionRange.end;
      program.queries[qid - 1].conflicts.push_back(std::move(conflict));
    } else if (idx < kids.size() && isWordRef(kids[idx], "UPDATE")) {
      conflict.action = ConflictClause::Action::Update;
      conflict.actionRange = shiftedRange(kids[idx++]);
      auto &q = program.queries[qid - 1];
      if (q.target) {
        ModelTable excluded = *q.target;
        excluded.name = {"excluded"};
        excluded.alias = "excluded";
        excluded.pseudo = true;
        const std::size_t exclIdx = q.tables.size();
        q.scope.tables.push_back({"excluded", exclIdx});
        q.tables.push_back(std::move(excluded));
        conflict.incomingTable = exclIdx;
      }
      if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::SetClause) {
        lowerSetAssignments(cst::SetClauseRef(kids[idx++]), conflict.assignments);
      }
      if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::WhereClause) {
        for (const auto c : directKids(kids[idx++])) {
          if (isWordRef(c, "WHERE")) continue;
          conflict.where = lowerExprRef(qid, c, {}, {}, 1);
          break;
        }
      }
      conflict.origin.end = shiftedRange(kids[idx - 1]).end;
      program.queries[qid - 1].conflicts.push_back(std::move(conflict));
    }
    return;
  }

  if (idx + 3 < kids.size() && isWordRef(kids[idx + 1], "DUPLICATE") &&
      isWordRef(kids[idx + 2], "KEY") && isWordRef(kids[idx + 3], "UPDATE")) {
    ModelConflict conflict;
    conflict.action = ConflictClause::Action::DuplicateKey;
    conflict.origin = {shiftedRange(kids[idx]).begin, shiftedRange(kids[idx + 3]).end};
    conflict.actionRange = shiftedRange(kids[idx + 3]);
    idx += 4;
    if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::SetClause) {
      lowerSetAssignments(cst::SetClauseRef(kids[idx++]), conflict.assignments);
      conflict.origin.end = shiftedRange(kids[idx - 1]).end;
    }
    program.queries[qid - 1].conflicts.push_back(std::move(conflict));
  }
}

std::optional<QueryId> ModelLoweringCtx::lowerTransaction(const std::vector<TokenSlice> &tokens) {
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take();
  ModelTransaction tx;
  if (eqUpper(startTok.text, "BEGIN") || eqUpper(startTok.text, "START")) {
    tx.action = TransactionAction::Begin;
  } else if (eqUpper(startTok.text, "COMMIT")) {
    tx.action = TransactionAction::Commit;
  } else if (eqUpper(startTok.text, "SAVEPOINT")) {
    tx.action = TransactionAction::Savepoint;
    if (isIdentToken(cur.peek())) tx.name = stripIdentQuotes(cur.take().text);
  } else if (eqUpper(startTok.text, "RELEASE")) {
    tx.action = TransactionAction::Release;
    cur.eatWord("SAVEPOINT");
    if (isIdentToken(cur.peek())) tx.name = stripIdentQuotes(cur.take().text);
  } else if (eqUpper(startTok.text, "ROLLBACK")) {
    cur.eatWord("TRANSACTION");
    cur.eatWord("WORK");
    if (cur.eatWord("TO")) {
      cur.eatWord("SAVEPOINT");
      tx.action = TransactionAction::RollbackTo;
      if (isIdentToken(cur.peek())) tx.name = stripIdentQuotes(cur.take().text);
    } else {
      tx.action = TransactionAction::Rollback;
    }
  } else {
    return std::nullopt;
  }
  const QueryId qid = allocateQuery(StatementKind::Transaction,
                                    {startTok.range.begin, tokens.back().range.end});
  program.queries[qid - 1].transaction = std::move(tx);
  bindingOrder.push_back(qid);
  return qid;
}

} // namespace quesail::sql::compiler::cst_model_detail
