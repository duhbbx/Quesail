// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_ast_parser.hpp"
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {

std::string wordUpper(const Token &tok) {
  return tok.kind == TokenKind::End ? std::string{} : asciiUpper(tok.value);
}

bool isWordLike(const Token &tok) {
  return tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier;
}

void appendText(std::string &out, const Token &tok, std::string_view prev) {
  const std::string t = DialectAstParser::tokenText(tok);
  if (out.empty()) {
    out = t;
    return;
  }
  const bool noBefore = t == "." || t == "," || t == ")" || t == ";" || t == "::" || t == ":";
  const bool noAfter = prev == "." || prev == "(" || prev == "::";
  if (!noBefore && !noAfter) out.push_back(' ');
  out += t;
}

} // namespace

std::vector<DialectRoutineParam> DialectAstParser::parseRoutineParameters(Parser &p) {
  std::vector<DialectRoutineParam> params;
  if (!p.eat("(")) return params;
  int depth = 1;
  DialectRoutineParam cur;
  cur.origin.begin = p.current().range.begin;
  std::vector<Token> toks;
  auto flush = [&]() {
    if (toks.empty()) return;
    cur.origin.begin = toks.front().range.begin;
    cur.origin.end = toks.back().range.end;
    std::size_t idx = 0;
    cur.name = tokenText(toks[idx++]);
    if (idx < toks.size()) {
      const auto m1 = asciiUpper(toks[idx].value);
      if (m1 == "IN" || m1 == "OUT" || m1 == "INOUT") {
        cur.mode = m1;
        ++idx;
        if (m1 == "IN" && idx < toks.size() && asciiUpper(toks[idx].value) == "OUT") {
          cur.mode = "IN OUT";
          ++idx;
        }
      }
    }
    std::string prev;
    bool inDefault = false;
    for (; idx < toks.size(); ++idx) {
      const auto u = asciiUpper(toks[idx].value);
      if (!inDefault && (u == "DEFAULT" || toks[idx].value == ":=")) {
        inDefault = true;
        prev.clear();
        continue;
      }
      if (inDefault) appendText(cur.defaultText, toks[idx], prev);
      else appendText(cur.typeText, toks[idx], prev);
      prev = toks[idx].value;
    }
    params.push_back(std::move(cur));
    cur = {};
    toks.clear();
  };
  while (depth > 0 && p.current().kind != TokenKind::End) {
    if (p.at("(")) ++depth;
    else if (p.at(")")) {
      --depth;
      if (depth == 0) {
        p.take();
        flush();
        break;
      }
    } else if (depth == 1 && p.at(",")) {
      p.take();
      flush();
      continue;
    }
    toks.push_back(p.take());
  }
  flush();
  return params;
}

ModelStatement DialectAstParser::parseGrantRevoke(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectGrant;
  ModelDialectPrivilege ast;
  ast.origin.begin = p.current().range.begin;

  if (p.eat("GRANT")) ast.action = DialectPrivilegeAction::Grant;
  else if (p.eat("REVOKE")) ast.action = DialectPrivilegeAction::Revoke;
  else if (p.eat("DENY")) ast.action = DialectPrivilegeAction::Deny;

  if (p.at("GRANT") && p.at("OPTION", 1) && p.at("FOR", 2)) {
    p.take(); p.take(); p.take();
    ast.grantOptionFor = true;
  } else if (p.at("ADMIN") && p.at("OPTION", 1) && p.at("FOR", 2)) {
    p.take(); p.take(); p.take();
    ast.adminOptionFor = true;
  }

  // Parse privilege list up to ON / TO / FROM / ';'
  std::string curPriv;
  std::string prev;
  int depth = 0;
  while (p.current().kind != TokenKind::End && !(depth == 0 && p.at(";"))) {
    if (depth == 0 && (p.at("ON") || p.at("TO") || p.at("FROM"))) break;
    if (depth == 0 && p.at(",")) {
      if (!curPriv.empty()) ast.privileges.push_back(std::move(curPriv));
      curPriv.clear();
      prev.clear();
      p.take();
      continue;
    }
    if (p.at("(")) ++depth;
    else if (p.at(")") && depth > 0) --depth;
    auto tok = p.take();
    appendText(curPriv, tok, prev);
    prev = tok.value;
  }
  if (!curPriv.empty()) ast.privileges.push_back(std::move(curPriv));

  if (p.eat("ON")) {
    if (p.eat("CLUSTER")) {
      ast.onCluster = p.canon(parseQualifiedTarget(p));
    } else {
      const auto wAt = [&](std::size_t off) -> std::string {
        return (p.cursor_ + off < p.tokens_.size()) ? wordUpper(p.tokens_[p.cursor_ + off]) : std::string{};
      };
      std::size_t consumed = 0;
      std::string canonical;
      auto kind = classifyObjectWords(wAt(0), wAt(1), wAt(2), consumed, canonical);
      if (kind != DialectObjectKind::Unknown &&
          p.cursor_ + consumed < p.tokens_.size() &&
          !p.at("TO", consumed) && !p.at("FROM", consumed) && !p.at(";", consumed)) {
        ast.objectKind = kind;
        ast.objectKeyword = std::move(canonical);
        for (std::size_t i = 0; i < consumed; ++i) p.take();
      }
      const auto rawObjectName = parseQualifiedTarget(p);
      if (!rawObjectName.empty()) {
        ast.objectOrigin = {rawObjectName.front().range.begin, rawObjectName.back().range.end};
        ast.objectName = p.canon(rawObjectName);
      }
    }
  }

  if (p.eat("TO") || p.eat("FROM")) {
    std::string principal;
    prev.clear();
    depth = 0;
    while (p.current().kind != TokenKind::End && !(depth == 0 && p.at(";"))) {
      if (depth == 0 && (p.at("WITH") || p.at("CASCADE") || p.at("RESTRICT") ||
                         (p.at("ON") && p.at("CLUSTER", 1)))) {
        break;
      }
      if (depth == 0 && p.at(",")) {
        if (!principal.empty()) ast.principals.push_back(std::move(principal));
        principal.clear();
        prev.clear();
        p.take();
        continue;
      }
      if (p.at("(")) ++depth;
      else if (p.at(")") && depth > 0) --depth;
      auto tok = p.take();
      appendText(principal, tok, prev);
      prev = tok.value;
    }
    if (!principal.empty()) ast.principals.push_back(std::move(principal));
  }

  while (p.current().kind != TokenKind::End && !p.at(";")) {
    if (p.at("WITH") && p.at("GRANT", 1) && p.at("OPTION", 2)) {
      p.take(); p.take(); p.take();
      ast.withGrantOption = true;
    } else if (p.at("WITH") && p.at("ADMIN", 1) && p.at("OPTION", 2)) {
      p.take(); p.take(); p.take();
      ast.withAdminOption = true;
    } else if (p.eat("CASCADE")) {
      ast.cascade = true;
    } else if (p.at("ON") && p.at("CLUSTER", 1)) {
      p.take(); p.take();
      ast.onCluster = p.canon(parseQualifiedTarget(p));
    } else {
      auto more = parseStructuredClauses(p);
      ast.clauses.insert(ast.clauses.end(), more.begin(), more.end());
      break;
    }
  }

  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectGrantStatement, stmt.origin);
  stmt.setExt<ModelDialectPrivilege>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseMaintenance(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectMaintenance;
  ModelDialectMaintenance ast;
  ast.origin.begin = p.current().range.begin;

  if (p.eat("ANALYZE")) {
    ast.command = DialectMaintenanceCommand::Analyze;
    if (p.eat("TABLE") || p.eat("TABLES")) {}
  } else if (p.eat("OPTIMIZE")) {
    ast.command = DialectMaintenanceCommand::Optimize;
    p.eat("TABLE");
  } else if (p.eat("FLUSH")) {
    ast.command = DialectMaintenanceCommand::Flush;
    if (p.eat("LOCAL")) ast.local = true;
    else if (p.eat("NO_WRITE_TO_BINLOG")) ast.noWriteToBinlog = true;
  } else if (p.eat("CHECK")) {
    ast.command = DialectMaintenanceCommand::CheckTable;
    p.eat("TABLE");
  } else if (p.eat("REPAIR")) {
    ast.command = DialectMaintenanceCommand::RepairTable;
    p.eat("TABLE");
  } else if (p.eat("KILL")) {
    ast.command = DialectMaintenanceCommand::Kill;
    if (p.eat("QUERY")) ast.killScope = "QUERY";
    else if (p.eat("CONNECTION")) ast.killScope = "CONNECTION";
    if (p.current().kind != TokenKind::End && !p.at(";")) {
      ast.killTarget = tokenText(p.take());
    }
  } else if (p.eat("CHECKPOINT")) {
    ast.command = DialectMaintenanceCommand::Checkpoint;
  } else if (p.eat("FLASHBACK")) {
    if (p.eat("DATABASE")) ast.command = DialectMaintenanceCommand::FlashbackDatabase;
    else { p.eat("TABLE"); ast.command = DialectMaintenanceCommand::FlashbackTable; }
  } else if (p.eat("TRUNCATE")) {
    p.eat("ALL");
    if (p.eat("TABLES")) ast.command = DialectMaintenanceCommand::TruncateTables;
    else if (p.eat("DATABASE")) ast.command = DialectMaintenanceCommand::TruncateDatabase;
    else { p.eat("TABLE"); ast.command = DialectMaintenanceCommand::TruncateTable; }
    p.eat("FROM");
    if (p.at("IF") && p.at("EXISTS", 1)) { p.take(); p.take(); }
  } else if (p.eat("BACKUP") || p.eat("RESTORE")) {
    ast.command = DialectMaintenanceCommand::Checkpoint;
    DialectDdlClause kindClause;
    kindClause.kind = DialectClauseKind::KeywordClause;
    kindClause.keyword = wordUpper(p.previous());
    kindClause.origin = p.previous().range;
    if (p.eat("DATABASE") || p.eat("LOG") || p.eat("LOCK") || p.eat("UNLOCK") || p.eat("STAGE")) {
      kindClause.value = wordUpper(p.previous());
      kindClause.origin.end = p.previous().range.end;
    }
    ast.clauses.push_back(std::move(kindClause));
    auto more = parseStructuredClauses(p);
    ast.clauses.insert(ast.clauses.end(), more.begin(), more.end());
    ast.origin.end = p.previous().range.end;
    stmt.origin = ast.origin;
    if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectMaintenanceStatement, stmt.origin);
    stmt.setExt<ModelDialectMaintenance>(std::move(ast));
    return stmt;
  }

  // Parse targets when applicable
  if (ast.command != DialectMaintenanceCommand::Kill &&
      ast.command != DialectMaintenanceCommand::Checkpoint &&
      ast.command != DialectMaintenanceCommand::Flush) {
    do {
      if (p.at("ON") && p.at("CLUSTER", 1)) break;
      if (p.at("PARTITION") || p.at("SYNC") || p.at("COMPUTE") || p.at("TO") ||
          p.at("FOR") || p.at(";") || p.current().kind == TokenKind::End) break;
      auto t = parseQualifiedTarget(p);
      if (t.empty()) break;
      ast.targets.push_back(p.canon(t));
    } while (p.eat(","));
  }

  while (p.current().kind != TokenKind::End && !p.at(";")) {
    if (p.at("ON") && p.at("CLUSTER", 1)) {
      p.take(); p.take();
      ast.onCluster = p.canon(parseQualifiedTarget(p));
    } else if (p.eat("SYNC")) {
      ast.sync = true;
    } else if (p.at("COMPUTE") && p.at("STATISTICS", 1)) {
      p.take(); p.take();
      ast.computeStatistics = true;
    } else {
      auto more = parseStructuredClauses(p);
      ast.clauses.insert(ast.clauses.end(), more.begin(), more.end());
      break;
    }
  }

  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectMaintenanceStatement, stmt.origin);
  stmt.setExt<ModelDialectMaintenance>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseSession(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectSession;
  ModelDialectSession ast;
  ast.origin.begin = p.current().range.begin;

  if (p.eat("ALTER") && p.eat("SESSION")) {
    ast.scopeKind = "SESSION";
    ast.command = DialectSessionCommand::Set;
    p.eat("SET");
  } else if (p.eat("SET")) {
    if (p.eat("ROLE")) ast.command = DialectSessionCommand::SetRole;
    else {
      ast.command = DialectSessionCommand::Set;
      if (p.eat("GLOBAL") || p.eat("LOCAL") || p.eat("SESSION")) {
        ast.scopeKind = wordUpper(p.previous());
        if (p.eat("VARIABLE")) ast.scopeKind += " VARIABLE";
      } else if (p.eat("VARIABLE")) {
        ast.scopeKind = "VARIABLE";
      }
    }
  } else if (p.eat("RESET")) {
    ast.command = DialectSessionCommand::Set;
    ast.scopeKind = "RESET";
  } else if (p.eat("DECLARE")) {
    ast.command = DialectSessionCommand::Set;
    ast.scopeKind = "DECLARE";
    if (p.at("OR") && p.at("REPLACE", 1)) { p.take(); p.take(); }
    p.eat("VARIABLE");
  } else if (p.eat("PREPARE") || p.eat("DEALLOCATE") || p.eat("EXECUTE") || p.eat("XA")) {
    ast.command = DialectSessionCommand::Call;
    ast.scopeKind = wordUpper(p.previous());
  } else if (p.eat("USE")) {
    ast.command = DialectSessionCommand::Use;
    if (p.at("WAREHOUSE") || p.at("ROLE") || p.at("DATABASE") || p.at("SCHEMA") ||
        p.at("SECONDARY")) {
      ast.scopeKind = wordUpper(p.take());
    }
  } else if (p.eat("ATTACH")) {
    ast.command = DialectSessionCommand::Attach;
    p.eat("DATABASE");
    if (p.at("IF") && p.at("NOT", 1) && p.at("EXISTS", 2)) { p.take(); p.take(); p.take(); }
    if (p.current().kind == TokenKind::String) {
      ast.sourcePath = p.take().value;
    }
    if (p.eat("AS") && p.current().kind != TokenKind::End && !p.at(";")) {
      ast.alias = tokenText(p.take());
    }
  } else if (p.eat("DETACH")) {
    ast.command = DialectSessionCommand::Detach;
    p.eat("DATABASE");
    if (p.at("IF") && p.at("EXISTS", 1)) { p.take(); p.take(); }
  } else if (p.eat("INSTALL")) {
    ast.command = DialectSessionCommand::Install;
  } else if (p.eat("LOAD")) {
    ast.command = DialectSessionCommand::Load;
  } else if (p.eat("PRAGMA")) {
    ast.command = DialectSessionCommand::Pragma;
  } else if (p.eat("CALL")) {
    ast.command = DialectSessionCommand::Call;
  }

  if (ast.command != DialectSessionCommand::Attach) {
    ast.target = p.canon(parseQualifiedTarget(p));
  }
  if ((p.eat("=") || p.eat("TO")) && p.current().kind != TokenKind::End && !p.at(";")) {
    ast.assignedValue = p.at("(") ? collectParenText(p) : tokenText(p.take());
  }
  ast.clauses = parseStructuredClauses(p);
  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectSessionStatement, stmt.origin);
  stmt.setExt<ModelDialectSession>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseDataTransfer(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectDataTransfer;
  ModelDialectDataTransfer ast;
  ast.origin.begin = p.current().range.begin;

  if (p.eat("LOAD")) {
    ast.kind = DialectDataTransferKind::HiveLoadData;
    p.eat("DATA");
    if (p.eat("LOCAL")) {
      DialectDdlClause loc;
      loc.kind = DialectClauseKind::KeywordClause;
      loc.keyword = "LOCAL";
      ast.options.push_back(std::move(loc));
    }
    if (p.eat("INPATH") && p.current().kind == TokenKind::String) {
      ast.sourceUri = p.take().value;
    }
    if (p.eat("OVERWRITE")) {
      DialectDdlClause ow;
      ow.kind = DialectClauseKind::KeywordClause;
      ow.keyword = "OVERWRITE";
      ast.options.push_back(std::move(ow));
    }
    p.eat("INTO");
    p.eat("TABLE");
    ast.target = p.canon(parseQualifiedTarget(p));
    auto more = parseStructuredClauses(p);
    ast.options.insert(ast.options.end(), more.begin(), more.end());
    ast.origin.end = p.previous().range.end;
    stmt.origin = ast.origin;
    if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectDataTransferStatement, stmt.origin);
    stmt.setExt<ModelDialectDataTransfer>(std::move(ast));
    return stmt;
  }

  p.eat("COPY");
  if (p.eat("INTO")) {
    ast.kind = DialectDataTransferKind::SnowflakeCopyInto;
    if (p.current().kind == TokenKind::String) ast.targetUri = p.take().value;
    else ast.target = p.canon(parseQualifiedTarget(p));
    if (p.eat("FROM")) {
      if (p.current().kind == TokenKind::String) ast.sourceUri = p.take().value;
      else if (p.at("(")) {
        DialectDdlClause q;
        q.kind = DialectClauseKind::OptionGroup;
        q.keyword = "FROM";
        q.value = collectParenText(p);
        ast.options.push_back(std::move(q));
      } else {
        auto src = parseQualifiedTarget(p);
        if (!src.empty()) {
          std::string s;
          for (std::size_t i = 0; i < src.size(); ++i) {
            if (i) s.push_back('.');
            s += src[i].text;
          }
          ast.sourceUri = std::move(s);
        }
      }
    }
  } else {
    ast.kind = DialectDataTransferKind::DuckDbCopy;
    if (p.at("(")) {
      DialectDdlClause q;
      q.kind = DialectClauseKind::OptionGroup;
      q.keyword = "QUERY";
      q.value = collectParenText(p);
      ast.options.push_back(std::move(q));
    } else {
      ast.target = p.canon(parseQualifiedTarget(p));
    }
    if (p.eat("TO")) {
      ast.isExport = true;
      if (p.current().kind == TokenKind::String) ast.targetUri = p.take().value;
    } else if (p.eat("FROM")) {
      ast.isExport = false;
      if (p.current().kind == TokenKind::String) ast.sourceUri = p.take().value;
    }
  }
  auto more = parseStructuredClauses(p);
  ast.options.insert(ast.options.end(), more.begin(), more.end());
  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectDataTransferStatement, stmt.origin);
  stmt.setExt<ModelDialectDataTransfer>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseExtendedInsert(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectDml;
  ModelDialectDml ast;
  ast.origin.begin = p.current().range.begin;

  p.eat("INSERT");
  if (p.eat("OR")) {
    if (p.current().kind != TokenKind::End) p.take();
  }
  if (p.eat("OVERWRITE")) {
    ast.kind = DialectDmlKind::InsertOverwrite;
    ast.overwrite = true;
    if (p.eat("LOCAL")) ast.localDirectory = true;
    if (p.eat("DIRECTORY")) {
      ast.isDirectory = true;
      if (p.current().kind == TokenKind::String) ast.directoryPath = p.take().value;
    } else {
      p.eat("TABLE");
      const auto rawTarget = parseQualifiedTarget(p);
      if (!rawTarget.empty()) {
        ast.targetOrigin = {rawTarget.front().range.begin, rawTarget.back().range.end};
        ast.target = p.canon(rawTarget);
      }
    }
  } else if (p.eat("INTO")) {
    ast.kind = DialectDmlKind::InsertPartition;
    p.eat("TABLE");
    const auto rawTarget = parseQualifiedTarget(p);
    if (!rawTarget.empty()) {
      ast.targetOrigin = {rawTarget.front().range.begin, rawTarget.back().range.end};
      ast.target = p.canon(rawTarget);
    }
  }
  while (p.current().kind != TokenKind::End && !p.at(";")) {
    if (p.at("BY") && p.at("NAME", 1)) {
      p.take(); p.take();
      ast.byName = true;
      if (!ast.overwrite) ast.kind = DialectDmlKind::InsertByName;
      continue;
    }
    if (p.at("PARTITION") && p.at("(", 1)) {
      DialectDdlClause part;
      part.kind = DialectClauseKind::PartitionSpec;
      part.keyword = "PARTITION";
      part.origin.begin = p.take().range.begin;
      part.entries = parseOptionEntries(p);
      part.origin.end = p.previous().range.end;
      ast.partitionSpecs.push_back(std::move(part));
      continue;
    }
    auto more = parseStructuredClauses(p);
    ast.clauses.insert(ast.clauses.end(), more.begin(), more.end());
    break;
  }
  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectDmlStatement, stmt.origin);
  stmt.setExt<ModelDialectDml>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseExtendedUpdate(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectDml;
  ModelDialectDml ast;
  ast.kind = DialectDmlKind::UpdateRemoteSource;
  ast.origin.begin = p.current().range.begin;
  p.eat("UPDATE");
  if (p.at("OPENQUERY") || p.at("OPENDATASOURCE")) {
    ast.remoteSourceFunction = wordUpper(p.take());
    if (p.at("(")) {
      DialectDdlClause arg;
      arg.kind = DialectClauseKind::OptionGroup;
      arg.keyword = ast.remoteSourceFunction;
      arg.value = collectParenText(p);
      ast.clauses.push_back(std::move(arg));
    }
  }
  auto more = parseStructuredClauses(p);
  ast.clauses.insert(ast.clauses.end(), more.begin(), more.end());
  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectDmlStatement, stmt.origin);
  stmt.setExt<ModelDialectDml>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseDialectDelete(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectDml;
  ModelDialectDml ast;
  ast.kind = DialectDmlKind::DeleteOnCluster;
  ast.origin.begin = p.current().range.begin;
  p.eat("DELETE");
  p.eat("FROM");
  const auto rawTarget = parseQualifiedTarget(p);
  if (!rawTarget.empty()) {
    ast.targetOrigin = {rawTarget.front().range.begin, rawTarget.back().range.end};
    ast.target = p.canon(rawTarget);
  }
  ast.clauses = parseStructuredClauses(p);
  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectDmlStatement, stmt.origin);
  stmt.setExt<ModelDialectDml>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseDynamicExec(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectDynamicExec;
  ModelDialectDynamicExec ast;
  ast.origin.begin = p.current().range.begin;
  p.eat("EXECUTE");
  p.eat("IMMEDIATE");

  std::string prev;
  int depth = 0;
  while (p.current().kind != TokenKind::End && !(depth == 0 && p.at(";"))) {
    if (depth == 0 && (p.at("INTO") || p.at("USING"))) break;
    if (p.at("(")) ++depth;
    else if (p.at(")") && depth > 0) --depth;
    auto tok = p.take();
    appendText(ast.commandText, tok, prev);
    prev = tok.value;
  }
  if (p.eat("INTO")) {
    do {
      auto t = parseQualifiedTarget(p);
      if (t.empty()) break;
      ast.intoTargets.push_back(p.canon(t));
    } while (p.eat(","));
  }
  if (p.eat("USING")) {
    DialectDdlClause bind;
    bind.kind = DialectClauseKind::KeywordClause;
    bind.keyword = "USING";
    bind.origin.begin = p.previous().range.begin;
    prev.clear();
    depth = 0;
    while (p.current().kind != TokenKind::End && !(depth == 0 && p.at(";"))) {
      if (p.at("(")) ++depth;
      else if (p.at(")") && depth > 0) --depth;
      auto tok = p.take();
      bind.tokens.push_back(tokenText(tok));
      appendText(bind.value, tok, prev);
      prev = tok.value;
    }
    bind.origin.end = p.previous().range.end;
    ast.usingBindings.push_back(std::move(bind));
  }
  auto more = parseStructuredClauses(p);
  ast.clauses.insert(ast.clauses.end(), more.begin(), more.end());
  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectDynamicExecStatement, stmt.origin);
  stmt.setExt<ModelDialectDynamicExec>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseDialectExplain(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectExplain;
  ModelDialectExplain ast;
  ast.origin.begin = p.current().range.begin;

  if (p.eat("DESCRIBE") || p.eat("DESC")) {
    ast.isDescribe = true;
  } else {
    p.eat("EXPLAIN");
  }
  while (p.current().kind != TokenKind::End && !p.at(";")) {
    if (p.eat("ANALYZE")) ast.analyze = true;
    else if (p.eat("EXTENDED")) ast.extended = true;
    else if (p.eat("PARTITIONS")) ast.partitions = true;
    else if (p.eat("FORMATTED")) ast.formatted = true;
    else if (p.eat("COST")) ast.cost = true;
    else break;
  }
  if (ast.isDescribe && (p.at("TABLE") || p.at("DATABASE") || p.at("SCHEMA") || p.at("FUNCTION"))) {
    ast.targetKeyword = wordUpper(p.take());
    ast.target = p.canon(parseQualifiedTarget(p));
  } else if (ast.isDescribe && isWordLike(p.current()) && !p.at("SELECT") && !p.at("WITH")) {
    ast.target = p.canon(parseQualifiedTarget(p));
  }
  ast.clauses = parseStructuredClauses(p);
  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectExplainStatement, stmt.origin);
  stmt.setExt<ModelDialectExplain>(std::move(ast));
  return stmt;
}

ModelStatement DialectAstParser::parseRoutineBlock(Parser &p, bool isPackage) {
  ModelStatement stmt;
  stmt.kind = StatementKind::RoutineBlock;
  ModelDialectRoutine ast;
  ast.origin.begin = p.current().range.begin;

  if (p.at("DECLARE")) {
    ast.action = DialectRoutineAction::Execute;
    ast.kind = DialectRoutineKind::AnonymousBlock;
    ast.hasDeclare = true;
  } else if (p.at("BEGIN")) {
    ast.action = DialectRoutineAction::Execute;
    ast.kind = DialectRoutineKind::AnonymousBlock;
  } else if (p.at("DROP")) {
    ast.action = DialectRoutineAction::Drop;
    p.take();
    if (p.eat("PACKAGE")) {
      ast.kind = p.eat("BODY") ? DialectRoutineKind::PackageBody : DialectRoutineKind::PackageSpec;
    } else if (p.eat("FUNCTION")) {
      ast.kind = DialectRoutineKind::Function;
    } else if (p.eat("PROCEDURE") || p.eat("PROC")) {
      ast.kind = DialectRoutineKind::Procedure;
    } else if (p.eat("TRIGGER")) {
      ast.kind = DialectRoutineKind::Trigger;
    }
    if (p.at("IF") && p.at("EXISTS", 1)) { p.take(); p.take(); ast.ifExists = true; }
    const auto rawName = parseQualifiedTarget(p);
    if (!rawName.empty()) {
      ast.nameOrigin = {rawName.front().range.begin, rawName.back().range.end};
      ast.name = p.canon(rawName);
    }
    while (p.current().kind != TokenKind::End && !p.at(";")) p.take();
    ast.origin.end = p.previous().range.end;
    stmt.origin = ast.origin;
    if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::RoutineBlockStatement, stmt.origin);
    stmt.setExt<ModelDialectRoutine>(std::move(ast));
    return stmt;
  } else if (p.at("CREATE") || p.at("ALTER")) {
    ast.action = DialectRoutineAction::Create;
    p.take();
    if (p.at("OR") && (p.at("REPLACE", 1) || p.at("ALTER", 1))) { p.take(); p.take(); ast.orReplace = true; }
    if (p.eat("EDITIONABLE") || p.eat("NONEDITIONABLE")) {}
    if (p.eat("PACKAGE")) {
      ast.kind = p.eat("BODY") ? DialectRoutineKind::PackageBody : DialectRoutineKind::PackageSpec;
      isPackage = true;
    } else if (p.eat("FUNCTION")) {
      ast.kind = DialectRoutineKind::Function;
    } else if (p.eat("PROCEDURE") || p.eat("PROC")) {
      ast.kind = DialectRoutineKind::Procedure;
    } else if (p.eat("TRIGGER")) {
      ast.kind = DialectRoutineKind::Trigger;
    }
    if (p.at("IF") && p.at("NOT", 1) && p.at("EXISTS", 2)) { p.take(); p.take(); p.take(); }
    const auto rawName = parseQualifiedTarget(p);
    if (!rawName.empty()) {
      ast.nameOrigin = {rawName.front().range.begin, rawName.back().range.end};
      ast.name = p.canon(rawName);
    }
    if (p.at("(")) ast.parameters = parseRoutineParameters(p);
    if (p.eat("RETURN") || p.eat("RETURNS")) {
      std::string prev;
      int depth = 0;
      while (p.current().kind != TokenKind::End && !(depth == 0 && p.at(";"))) {
        if (depth == 0 && (p.at("AS") || p.at("IS") || p.at("LANGUAGE") || p.at("BEGIN") ||
                           p.at("DETERMINISTIC") || p.at("PIPELINED") || p.at("RESULT_CACHE"))) {
          break;
        }
        if (p.at("(")) ++depth;
        else if (p.at(")") && depth > 0) --depth;
        auto tok = p.take();
        appendText(ast.returnType, tok, prev);
        prev = tok.value;
      }
    }
    if (p.eat("LANGUAGE") && p.current().kind != TokenKind::End && !p.at(";")) {
      ast.language = wordUpper(p.take());
    }
  }

  // Scan declarations & body statements using exact balanced BEGIN/END + CASE tracking.
  bool hasBegin = false;
  for (std::size_t i = 0; p.cursor_ + i < p.tokens_.size(); ++i) {
    if (p.at("BEGIN", i)) { hasBegin = true; break; }
    if (i > 0 && (p.at("CREATE", i) || p.at("DROP", i))) break;
  }

  ast.bodyRange.begin = p.current().range.begin;
  int parenDepth = 0;
  int blockDepth = isPackage ? 1 : 0;
  int caseDepth = 0;
  bool sawEnd = false;
  bool inBody = false;
  std::vector<std::size_t> beginStarts;
  bool recordedBeginEnd = false;
  DialectRoutineStmt curStmt;
  std::string prev;

  auto flushStmt = [&]() {
    if (curStmt.kind.empty() && curStmt.summary.empty()) return;
    curStmt.origin.end = p.previous().range.end;
    if (inBody) ast.bodyStatements.push_back(std::move(curStmt));
    else ast.declarations.push_back(std::move(curStmt));
    curStmt = {};
    prev.clear();
  };

  while (p.current().kind != TokenKind::End) {
    if (p.at("(")) {
      ++parenDepth;
    } else if (p.at(")") && parenDepth > 0) {
      --parenDepth;
    } else if (parenDepth == 0) {
      if (p.at("BEGIN")) {
        flushStmt();
        inBody = true;
        ++blockDepth;
        auto tok = p.take();
        if (p.cstRecorder_) beginStarts.push_back(tok.range.begin);
        curStmt.origin.begin = tok.range.begin;
        curStmt.kind = "BEGIN";
        prev = tok.value;
        continue;
      } else if (p.at("CASE")) {
        ++caseDepth;
      } else if (p.at("END")) {
        if (p.at("CASE", 1)) {
          if (caseDepth > 0) --caseDepth;
          p.take();
        } else if (!p.at("IF", 1) && !p.at("LOOP", 1) && !p.at("WHILE", 1) && !p.at("FOR", 1) && !p.at("REPEAT", 1)) {
          if (caseDepth > 0) {
            --caseDepth;
          } else {
            if (blockDepth > 0) --blockDepth;
            if (blockDepth == 0) sawEnd = true;
            if (p.cstRecorder_ && !beginStarts.empty()) {
              const std::size_t bStart = beginStarts.back();
              beginStarts.pop_back();
              if (p.current().range.end > bStart) {
                p.cstRecorder_->recordSpan(cst::SyntaxKind::BeginEndBlock, {bStart, p.current().range.end});
                recordedBeginEnd = true;
              }
            }
          }
        }
      } else if (p.at(";")) {
        if (blockDepth == 0 && ((!hasBegin && !isPackage) || sawEnd)) {
          flushStmt();
          break;
        }
        flushStmt();
        p.take();
        continue;
      }
    }
    auto tok = p.take();
    if (curStmt.kind.empty() && tok.kind != TokenKind::End) {
      curStmt.origin.begin = tok.range.begin;
      curStmt.kind = isWordLike(tok) ? asciiUpper(tok.value) : tokenText(tok);
    }
    if (curStmt.summary.size() < 120) appendText(curStmt.summary, tok, prev);
    prev = tok.value;
  }
  flushStmt();
  ast.bodyRange.end = p.previous().range.end;
  ast.origin.end = ast.bodyRange.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && !recordedBeginEnd && stmt.origin.end > stmt.origin.begin)
    p.cstRecorder_->recordSpan(cst::SyntaxKind::RoutineBlockStatement, stmt.origin);
  stmt.setExt<ModelDialectRoutine>(std::move(ast));
  return stmt;
}

} // namespace quesail::sql::compiler
