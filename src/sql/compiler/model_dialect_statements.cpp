// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "model_internal.hpp"
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
#include "quesail/sql/cst/pure_cst_views.hpp"
#include <cctype>

namespace quesail::sql::compiler::model_detail {
namespace {

bool isDialectLowerKind(cst::SyntaxKind k) noexcept {
  return cst::DialectAdminDdlStmtRef::canCast(k) ||
         cst::DialectGrantStmtRef::canCast(k) ||
         cst::DialectMaintenanceStmtRef::canCast(k) ||
         cst::DialectSessionStmtRef::canCast(k) ||
         cst::DialectDataTransferStmtRef::canCast(k) ||
         cst::DialectDmlStmtRef::canCast(k) ||
         cst::DialectDynamicExecStmtRef::canCast(k) ||
         cst::DialectExplainStmtRef::canCast(k);
}

cst::SyntaxRef findDialectStmtNode(cst::StatementRef stmt) noexcept {
  if (!stmt) return {};
  if (isDialectLowerKind(stmt.kind())) return stmt;
  if (!stmt.isNode()) return {};
  for (const auto ch : stmt.children()) {
    if (ch && ch.isNode() && isDialectLowerKind(ch.kind())) return ch;
  }
  return {};
}

std::string upperCopy(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char ch : text) out.push_back(static_cast<char>(std::toupper(ch)));
  return out;
}

bool eqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i])
      return false;
  }
  return true;
}

struct TokCursor {
  std::vector<cst::SyntaxRef> tokens;
  std::size_t pos = 0;

  explicit TokCursor(cst::SyntaxRef node) {
    const auto all = cst::collectSignificantTokens(node);
    tokens.reserve(all.size());
    for (const auto &tk : all) {
      const auto *gt = tk.greenToken();
      if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) continue;
      tokens.push_back(tk);
    }
  }

  bool eof() const noexcept { return pos >= tokens.size(); }
  cst::SyntaxRef peek(std::size_t off = 0) const noexcept {
    return (pos + off < tokens.size()) ? tokens[pos + off] : cst::SyntaxRef{};
  }
  cst::SyntaxRef take() noexcept { return eof() ? cst::SyntaxRef{} : tokens[pos++]; }
  bool atWord(std::string_view upper, std::size_t off = 0) const noexcept {
    const auto tk = peek(off);
    const auto *gt = tk.greenToken();
    if (!gt || gt->tokenKind != TokenKind::Word) return false;
    return eqUpper(tk.text(), upper);
  }
  bool atSym(std::string_view sym, std::size_t off = 0) const noexcept {
    const auto tk = peek(off);
    const auto *gt = tk.greenToken();
    return gt && gt->tokenKind == TokenKind::Symbol && tk.text() == sym;
  }
  bool atString(std::size_t off = 0) const noexcept {
    const auto tk = peek(off);
    const auto *gt = tk.greenToken();
    return gt && gt->tokenKind == TokenKind::String;
  }
  bool eatWord(std::string_view upper) noexcept {
    if (!atWord(upper)) return false;
    ++pos;
    return true;
  }
  bool eatSym(std::string_view sym) noexcept {
    if (!atSym(sym)) return false;
    ++pos;
    return true;
  }
  std::string takeStringValue() {
    const auto tk = take();
    if (!tk) return {};
    if (const auto *gt = tk.greenToken(); gt && !gt->value.empty()) return gt->value;
    return std::string(tk.unquotedText());
  }
  std::vector<std::string> takeQualified(SourceRange *outOrigin = nullptr) {
    std::vector<std::string> parts;
    SourceRange orig{};
    while (!eof()) {
      const auto tk = peek();
      const auto *gt = tk.greenToken();
      if (!gt || (gt->tokenKind != TokenKind::Word && gt->tokenKind != TokenKind::Identifier))
        break;
      if (parts.empty()) orig.begin = tk.textRange().begin;
      orig.end = tk.textRange().end;
      parts.push_back(cst::extractUnquotedIdentifier(take()));
      if (!eatSym(".")) break;
    }
    if (outOrigin && !parts.empty()) *outOrigin = orig;
    return parts;
  }
  std::vector<DialectDdlClause> takeRemainingClauses() {
    std::vector<DialectDdlClause> out;
    if (eof() || atSym(";")) return out;
    DialectDdlClause cur;
    bool hasCur = false;
    auto flush = [&]() {
      if (hasCur) {
        out.push_back(std::move(cur));
        cur = DialectDdlClause{};
        hasCur = false;
      }
    };
    while (!eof() && !atSym(";")) {
      const auto tk = take();
      const auto *gt = tk.greenToken();
      if (!gt) continue;
      if (gt->tokenKind == TokenKind::Word && !hasCur) {
        cur.kind = DialectClauseKind::KeywordClause;
        cur.keyword = upperCopy(tk.text());
        cur.origin = tk.textRange();
        hasCur = true;
      } else {
        if (!hasCur) {
          cur.kind = DialectClauseKind::KeywordClause;
          cur.origin = tk.textRange();
          hasCur = true;
        }
        if (!cur.value.empty()) cur.value.push_back(' ');
        cur.value.append(tk.text().data(), tk.text().size());
        cur.tokens.emplace_back(tk.text());
        cur.origin.end = tk.textRange().end;
      }
      if (gt->tokenKind == TokenKind::Symbol && tk.text() == ",") flush();
    }
    flush();
    return out;
  }
  std::string takeParenText() {
    if (!atSym("(")) return {};
    int depth = 0;
    std::string out;
    while (!eof()) {
      const auto tk = take();
      if (!out.empty()) out.push_back(' ');
      out.append(tk.text().data(), tk.text().size());
      if (tk.text() == "(") ++depth;
      else if (tk.text() == ")" && --depth == 0) break;
    }
    return out;
  }
};

DialectObjectKind simpleObjectKind(std::string_view kw) noexcept {
  if (eqUpper(kw, "TABLE")) return DialectObjectKind::Table;
  if (eqUpper(kw, "VIEW")) return DialectObjectKind::View;
  if (eqUpper(kw, "INDEX")) return DialectObjectKind::Index;
  if (eqUpper(kw, "SCHEMA")) return DialectObjectKind::Schema;
  if (eqUpper(kw, "DATABASE")) return DialectObjectKind::Database;
  if (eqUpper(kw, "CATALOG")) return DialectObjectKind::Catalog;
  if (eqUpper(kw, "DICTIONARY")) return DialectObjectKind::Dictionary;
  if (eqUpper(kw, "WAREHOUSE")) return DialectObjectKind::Warehouse;
  if (eqUpper(kw, "STAGE")) return DialectObjectKind::Stage;
  if (eqUpper(kw, "PIPE")) return DialectObjectKind::Pipe;
  if (eqUpper(kw, "STREAM")) return DialectObjectKind::Stream;
  if (eqUpper(kw, "TASK")) return DialectObjectKind::Task;
  if (eqUpper(kw, "USER")) return DialectObjectKind::User;
  if (eqUpper(kw, "ROLE")) return DialectObjectKind::Role;
  if (eqUpper(kw, "FUNCTION")) return DialectObjectKind::Function;
  if (eqUpper(kw, "PROCEDURE")) return DialectObjectKind::Procedure;
  if (eqUpper(kw, "TYPE")) return DialectObjectKind::Type;
  if (eqUpper(kw, "SYNONYM")) return DialectObjectKind::Synonym;
  if (eqUpper(kw, "TABLESPACE")) return DialectObjectKind::Tablespace;
  return DialectObjectKind::Unknown;
}

template <class ExtT>
void backfillOriginFromCst(const Compilation &c, SourceRange stmtRange, ModelSelect &m) {
  if (!m.hasExt<ExtT>()) return;
  auto &ext = m.extMut<ExtT>();
  if (ext.origin.end > ext.origin.begin) return;
  if (auto cstStmt = findCstStatementByRange(c, stmtRange)) {
    if (auto node = findDialectStmtNode(cstStmt)) ext.origin = node.fullRange();
    else ext.origin = cstStmt.fullRange();
  }
}

} // namespace

bool lowerDialectStatementFromCst(Compilation &c, cst::StatementRef cstStmt, ModelSelect &m) {
  const auto node = findDialectStmtNode(cstStmt);
  if (!node) return false;
  if (m.origin.end <= m.origin.begin) m.origin = node.fullRange();
  if (m.sourceFile.empty()) m.sourceFile = c.source.name();
  TokCursor cur(node);
  const auto range = node.fullRange();

  if (cst::DialectAdminDdlStmtRef::canCast(node.kind())) {
    ModelDialectAdminDdl out;
    out.origin = range;
    if (cur.eatWord("CREATE")) out.verb = DialectDdlVerb::Create;
    else if (cur.eatWord("ALTER")) out.verb = DialectDdlVerb::Alter;
    else if (cur.eatWord("DROP")) out.verb = DialectDdlVerb::Drop;
    else if (cur.eatWord("ADD")) out.verb = DialectDdlVerb::Add;
    else if (cur.eatWord("ENABLE")) out.verb = DialectDdlVerb::Enable;
    else if (cur.eatWord("DISABLE")) out.verb = DialectDdlVerb::Disable;
    else if (cur.eatWord("RENAME")) out.verb = DialectDdlVerb::Rename;
    while (!cur.eof() && !cur.atSym(";")) {
      if (cur.atWord("OR") && cur.atWord("REPLACE", 1)) { cur.take(); cur.take(); out.orReplace = true; }
      else if (cur.atWord("OR") && cur.atWord("ALTER", 1)) { cur.take(); cur.take(); out.orAlter = true; }
      else if (cur.atWord("IF") && cur.atWord("NOT", 1) && cur.atWord("EXISTS", 2)) {
        cur.take(); cur.take(); cur.take(); out.ifNotExists = true;
      } else if (cur.atWord("IF") && cur.atWord("EXISTS", 1)) { cur.take(); cur.take(); out.ifExists = true; }
      else if (cur.eatWord("TEMPORARY") || cur.eatWord("TEMP")) out.temporary = true;
      else if (cur.eatWord("EXTERNAL")) out.external = true;
      else if (cur.eatWord("TRANSIENT")) out.transient = true;
      else if (cur.eatWord("PUBLIC")) out.publicScope = true;
      else if (cur.eatWord("EDITIONABLE")) out.editionable = true;
      else if (cur.eatWord("NONEDITIONABLE")) out.nonEditionable = true;
      else if (cur.eatWord("TRUSTED")) out.trusted = true;
      else if (cur.eatWord("PROCEDURAL")) out.procedural = true;
      else if (cur.eatWord("REMOTE")) out.remote = true;
      else if (cur.eatWord("CLUSTERED")) out.clustered = true;
      else if (cur.eatWord("NONCLUSTERED")) out.nonClustered = true;
      else if (cur.eatWord("PRIMARY")) out.primary = true;
      else break;
    }
    if (auto kw = cur.peek(); kw && kw.greenToken() && kw.greenToken()->tokenKind == TokenKind::Word) {
      out.objectKeyword = upperCopy(kw.text());
      out.objectKind = simpleObjectKind(out.objectKeyword);
      cur.take();
    }
    out.name = cur.takeQualified(&out.nameOrigin);
    if (cur.atWord("ON") && cur.atWord("CLUSTER", 1)) {
      cur.take(); cur.take();
      out.onCluster = cur.takeQualified();
    }
    out.clauses = cur.takeRemainingClauses();
    m.kind = StatementKind::DialectAdminDdl;
    m.setExt<ModelDialectAdminDdl>(std::move(out));
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    return true;
  }

  if (cst::DialectGrantStmtRef::canCast(node.kind())) {
    ModelDialectPrivilege out;
    out.origin = range;
    if (cur.eatWord("GRANT")) out.action = DialectPrivilegeAction::Grant;
    else if (cur.eatWord("REVOKE")) out.action = DialectPrivilegeAction::Revoke;
    else if (cur.eatWord("DENY")) out.action = DialectPrivilegeAction::Deny;
    if (cur.atWord("GRANT") && cur.atWord("OPTION", 1) && cur.atWord("FOR", 2)) {
      cur.take(); cur.take(); cur.take(); out.grantOptionFor = true;
    } else if (cur.atWord("ADMIN") && cur.atWord("OPTION", 1) && cur.atWord("FOR", 2)) {
      cur.take(); cur.take(); cur.take(); out.adminOptionFor = true;
    }
    std::string priv;
    int depth = 0;
    while (!cur.eof() && !(depth == 0 && cur.atSym(";"))) {
      if (depth == 0 && (cur.atWord("ON") || cur.atWord("TO") || cur.atWord("FROM"))) break;
      if (depth == 0 && cur.eatSym(",")) {
        if (!priv.empty()) out.privileges.push_back(std::move(priv));
        priv.clear();
        continue;
      }
      const auto tk = cur.take();
      if (tk.text() == "(") ++depth;
      else if (tk.text() == ")" && depth > 0) --depth;
      if (!priv.empty()) priv.push_back(' ');
      priv.append(tk.text().data(), tk.text().size());
    }
    if (!priv.empty()) out.privileges.push_back(std::move(priv));
    if (cur.eatWord("ON")) {
      if (cur.eatWord("CLUSTER")) out.onCluster = cur.takeQualified();
      else {
        if (auto kw = cur.peek(); kw && kw.greenToken() && kw.greenToken()->tokenKind == TokenKind::Word) {
          const auto kind = simpleObjectKind(kw.text());
          if (kind != DialectObjectKind::Unknown && !cur.atWord("TO", 1) && !cur.atWord("FROM", 1)) {
            out.objectKind = kind;
            out.objectKeyword = upperCopy(kw.text());
            cur.take();
          }
        }
        out.objectName = cur.takeQualified(&out.objectOrigin);
      }
    }
    if (cur.eatWord("TO") || cur.eatWord("FROM")) {
      std::string principal;
      depth = 0;
      while (!cur.eof() && !(depth == 0 && cur.atSym(";"))) {
        if (depth == 0 && (cur.atWord("WITH") || cur.atWord("CASCADE") || cur.atWord("RESTRICT") ||
                           (cur.atWord("ON") && cur.atWord("CLUSTER", 1)))) break;
        if (depth == 0 && cur.eatSym(",")) {
          if (!principal.empty()) out.principals.push_back(std::move(principal));
          principal.clear();
          continue;
        }
        const auto tk = cur.take();
        if (tk.text() == "(") ++depth;
        else if (tk.text() == ")" && depth > 0) --depth;
        if (!principal.empty()) principal.push_back(' ');
        principal.append(tk.text().data(), tk.text().size());
      }
      if (!principal.empty()) out.principals.push_back(std::move(principal));
    }
    while (!cur.eof() && !cur.atSym(";")) {
      if (cur.atWord("WITH") && cur.atWord("GRANT", 1) && cur.atWord("OPTION", 2)) {
        cur.take(); cur.take(); cur.take(); out.withGrantOption = true;
      } else if (cur.atWord("WITH") && cur.atWord("ADMIN", 1) && cur.atWord("OPTION", 2)) {
        cur.take(); cur.take(); cur.take(); out.withAdminOption = true;
      } else if (cur.eatWord("CASCADE")) {
        out.cascade = true;
      } else if (cur.atWord("ON") && cur.atWord("CLUSTER", 1)) {
        cur.take(); cur.take(); out.onCluster = cur.takeQualified();
      } else {
        out.clauses = cur.takeRemainingClauses();
        break;
      }
    }
    m.kind = StatementKind::DialectGrant;
    m.setExt<ModelDialectPrivilege>(std::move(out));
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    return true;
  }

  if (cst::DialectMaintenanceStmtRef::canCast(node.kind())) {
    ModelDialectMaintenance out;
    out.origin = range;
    if (cur.eatWord("ANALYZE")) { out.command = DialectMaintenanceCommand::Analyze; if (cur.eatWord("TABLE") || cur.eatWord("TABLES")) {} }
    else if (cur.eatWord("OPTIMIZE")) { out.command = DialectMaintenanceCommand::Optimize; cur.eatWord("TABLE"); }
    else if (cur.eatWord("FLUSH")) {
      out.command = DialectMaintenanceCommand::Flush;
      if (cur.eatWord("LOCAL")) out.local = true;
      else if (cur.eatWord("NO_WRITE_TO_BINLOG")) out.noWriteToBinlog = true;
    } else if (cur.eatWord("CHECK")) { out.command = DialectMaintenanceCommand::CheckTable; cur.eatWord("TABLE"); }
    else if (cur.eatWord("REPAIR")) { out.command = DialectMaintenanceCommand::RepairTable; cur.eatWord("TABLE"); }
    else if (cur.eatWord("KILL")) {
      out.command = DialectMaintenanceCommand::Kill;
      if (cur.eatWord("QUERY")) out.killScope = "QUERY";
      else if (cur.eatWord("CONNECTION")) out.killScope = "CONNECTION";
      if (!cur.eof() && !cur.atSym(";")) out.killTarget = std::string(cur.take().text());
    } else if (cur.eatWord("CHECKPOINT")) {
      out.command = DialectMaintenanceCommand::Checkpoint;
    } else if (cur.eatWord("FLASHBACK")) {
      out.command = cur.eatWord("DATABASE") ? DialectMaintenanceCommand::FlashbackDatabase : DialectMaintenanceCommand::FlashbackTable;
      if (out.command == DialectMaintenanceCommand::FlashbackTable) cur.eatWord("TABLE");
    } else if (cur.eatWord("TRUNCATE")) {
      cur.eatWord("ALL");
      if (cur.eatWord("TABLES")) out.command = DialectMaintenanceCommand::TruncateTables;
      else if (cur.eatWord("DATABASE")) out.command = DialectMaintenanceCommand::TruncateDatabase;
      else { cur.eatWord("TABLE"); out.command = DialectMaintenanceCommand::TruncateTable; }
      cur.eatWord("FROM");
      if (cur.atWord("IF") && cur.atWord("EXISTS", 1)) { cur.take(); cur.take(); }
    } else if (cur.eatWord("BACKUP") || cur.eatWord("RESTORE")) {
      out.command = DialectMaintenanceCommand::Checkpoint;
    }
    if (out.command != DialectMaintenanceCommand::Kill &&
        out.command != DialectMaintenanceCommand::Checkpoint &&
        out.command != DialectMaintenanceCommand::Flush) {
      do {
        if ((cur.atWord("ON") && cur.atWord("CLUSTER", 1)) || cur.atWord("SYNC") ||
            cur.atWord("COMPUTE") || cur.atWord("PARTITION") || cur.atSym(";")) break;
        auto target = cur.takeQualified();
        if (target.empty()) break;
        out.targets.push_back(std::move(target));
      } while (cur.eatSym(","));
    }
    while (!cur.eof() && !cur.atSym(";")) {
      if (cur.atWord("ON") && cur.atWord("CLUSTER", 1)) { cur.take(); cur.take(); out.onCluster = cur.takeQualified(); }
      else if (cur.eatWord("SYNC")) out.sync = true;
      else if (cur.atWord("COMPUTE") && cur.atWord("STATISTICS", 1)) { cur.take(); cur.take(); out.computeStatistics = true; }
      else { out.clauses = cur.takeRemainingClauses(); break; }
    }
    m.kind = StatementKind::DialectMaintenance;
    m.setExt<ModelDialectMaintenance>(std::move(out));
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    return true;
  }

  if (cst::DialectSessionStmtRef::canCast(node.kind())) {
    ModelDialectSession out;
    out.origin = range;
    if (cur.eatWord("ALTER") && cur.eatWord("SESSION")) {
      out.scopeKind = "SESSION"; out.command = DialectSessionCommand::Set; cur.eatWord("SET");
    } else if (cur.eatWord("SET")) {
      if (cur.eatWord("ROLE")) out.command = DialectSessionCommand::SetRole;
      else {
        out.command = DialectSessionCommand::Set;
        if (cur.eatWord("GLOBAL")) out.scopeKind = "GLOBAL";
        else if (cur.eatWord("LOCAL")) out.scopeKind = "LOCAL";
        else if (cur.eatWord("SESSION")) out.scopeKind = "SESSION";
        if (cur.eatWord("VARIABLE")) out.scopeKind = out.scopeKind.empty() ? "VARIABLE" : out.scopeKind + " VARIABLE";
      }
    } else if (cur.eatWord("RESET")) { out.command = DialectSessionCommand::Set; out.scopeKind = "RESET"; }
    else if (cur.eatWord("DECLARE")) {
      out.command = DialectSessionCommand::Set; out.scopeKind = "DECLARE";
      if (cur.atWord("OR") && cur.atWord("REPLACE", 1)) { cur.take(); cur.take(); }
      cur.eatWord("VARIABLE");
    } else if (cur.atWord("PREPARE") || cur.atWord("DEALLOCATE") || cur.atWord("EXECUTE") || cur.atWord("XA")) {
      out.command = DialectSessionCommand::Call; out.scopeKind = upperCopy(cur.take().text());
    } else if (cur.eatWord("USE")) {
      out.command = DialectSessionCommand::Use;
      if (cur.atWord("WAREHOUSE") || cur.atWord("ROLE") || cur.atWord("DATABASE") ||
          cur.atWord("SCHEMA") || cur.atWord("SECONDARY")) out.scopeKind = upperCopy(cur.take().text());
    } else if (cur.eatWord("ATTACH")) {
      out.command = DialectSessionCommand::Attach; cur.eatWord("DATABASE");
      if (cur.atWord("IF") && cur.atWord("NOT", 1) && cur.atWord("EXISTS", 2)) { cur.take(); cur.take(); cur.take(); }
      if (cur.atString()) out.sourcePath = cur.takeStringValue();
      if (cur.eatWord("AS") && !cur.eof() && !cur.atSym(";")) out.alias = std::string(cur.take().text());
    } else if (cur.eatWord("DETACH")) {
      out.command = DialectSessionCommand::Detach; cur.eatWord("DATABASE");
      if (cur.atWord("IF") && cur.atWord("EXISTS", 1)) { cur.take(); cur.take(); }
    } else if (cur.eatWord("INSTALL")) out.command = DialectSessionCommand::Install;
    else if (cur.eatWord("LOAD")) out.command = DialectSessionCommand::Load;
    else if (cur.eatWord("PRAGMA")) out.command = DialectSessionCommand::Pragma;
    else if (cur.eatWord("CALL")) out.command = DialectSessionCommand::Call;
    if (out.command != DialectSessionCommand::Attach) out.target = cur.takeQualified();
    if ((cur.eatSym("=") || cur.eatWord("TO")) && !cur.eof() && !cur.atSym(";"))
      out.assignedValue = cur.atSym("(") ? cur.takeParenText() : std::string(cur.take().text());
    out.clauses = cur.takeRemainingClauses();
    m.kind = StatementKind::DialectSession;
    m.setExt<ModelDialectSession>(std::move(out));
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    return true;
  }

  if (cst::DialectDataTransferStmtRef::canCast(node.kind())) {
    ModelDialectDataTransfer out;
    out.origin = range;
    if (cur.eatWord("LOAD")) {
      out.kind = DialectDataTransferKind::HiveLoadData;
      cur.eatWord("DATA");
      if (cur.eatWord("LOCAL")) out.options.push_back({DialectClauseKind::KeywordClause, "LOCAL", {}, {}, {}, {}});
      if (cur.eatWord("INPATH") && cur.atString()) out.sourceUri = cur.takeStringValue();
      if (cur.eatWord("OVERWRITE")) out.options.push_back({DialectClauseKind::KeywordClause, "OVERWRITE", {}, {}, {}, {}});
      cur.eatWord("INTO"); cur.eatWord("TABLE");
      out.target = cur.takeQualified();
    } else {
      cur.eatWord("COPY");
      if (cur.eatWord("INTO")) {
        out.kind = DialectDataTransferKind::SnowflakeCopyInto;
        if (cur.atString()) out.targetUri = cur.takeStringValue();
        else out.target = cur.takeQualified();
        if (cur.eatWord("FROM")) {
          if (cur.atString()) out.sourceUri = cur.takeStringValue();
          else if (!cur.atSym("(")) {
            const auto src = cur.takeQualified();
            for (std::size_t i = 0; i < src.size(); ++i) { if (i) out.sourceUri.push_back('.'); out.sourceUri += src[i]; }
          }
        }
      } else {
        out.kind = DialectDataTransferKind::DuckDbCopy;
        if (cur.atSym("(")) {
          DialectDdlClause q;
          q.kind = DialectClauseKind::OptionGroup;
          q.keyword = "QUERY";
          q.value = cur.takeParenText();
          out.options.push_back(std::move(q));
        } else out.target = cur.takeQualified();
        if (cur.eatWord("TO")) { out.isExport = true; if (cur.atString()) out.targetUri = cur.takeStringValue(); }
        else if (cur.eatWord("FROM")) { out.isExport = false; if (cur.atString()) out.sourceUri = cur.takeStringValue(); }
      }
    }
    auto more = cur.takeRemainingClauses();
    out.options.insert(out.options.end(), more.begin(), more.end());
    m.kind = StatementKind::DialectDataTransfer;
    m.setExt<ModelDialectDataTransfer>(std::move(out));
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    return true;
  }

  if (cst::DialectDmlStmtRef::canCast(node.kind())) {
    ModelDialectDml out;
    out.origin = range;
    if (cur.eatWord("INSERT")) {
      if (cur.eatWord("OR") && !cur.eof()) cur.take();
      if (cur.eatWord("OVERWRITE")) {
        out.kind = DialectDmlKind::InsertOverwrite;
        out.overwrite = true;
        if (cur.eatWord("LOCAL")) out.localDirectory = true;
        if (cur.eatWord("DIRECTORY")) {
          out.isDirectory = true;
          if (cur.atString()) out.directoryPath = cur.takeStringValue();
        } else { cur.eatWord("TABLE"); out.target = cur.takeQualified(&out.targetOrigin); }
      } else if (cur.eatWord("INTO")) {
        out.kind = DialectDmlKind::InsertPartition;
        cur.eatWord("TABLE");
        out.target = cur.takeQualified(&out.targetOrigin);
      }
      while (!cur.eof() && !cur.atSym(";")) {
        if (cur.atWord("BY") && cur.atWord("NAME", 1)) {
          cur.take(); cur.take(); out.byName = true;
          if (!out.overwrite) out.kind = DialectDmlKind::InsertByName;
        } else if (cur.atWord("PARTITION") && cur.atSym("(", 1)) {
          DialectDdlClause part;
          part.kind = DialectClauseKind::PartitionSpec;
          part.keyword = "PARTITION";
          part.origin.begin = cur.take().textRange().begin;
          part.value = cur.takeParenText();
          if (cur.pos > 0) part.origin.end = cur.tokens[cur.pos - 1].textRange().end;
          out.partitionSpecs.push_back(std::move(part));
        } else { out.clauses = cur.takeRemainingClauses(); break; }
      }
    } else if (cur.eatWord("UPDATE")) {
      out.kind = DialectDmlKind::UpdateRemoteSource;
      if (cur.atWord("OPENQUERY") || cur.atWord("OPENDATASOURCE")) {
        out.remoteSourceFunction = upperCopy(cur.take().text());
        if (cur.atSym("(")) {
          DialectDdlClause arg;
          arg.kind = DialectClauseKind::OptionGroup;
          arg.keyword = out.remoteSourceFunction;
          arg.value = cur.takeParenText();
          out.clauses.push_back(std::move(arg));
        }
      }
      auto more = cur.takeRemainingClauses();
      out.clauses.insert(out.clauses.end(), more.begin(), more.end());
    } else if (cur.eatWord("DELETE")) {
      out.kind = DialectDmlKind::DeleteOnCluster;
      cur.eatWord("FROM");
      out.target = cur.takeQualified(&out.targetOrigin);
      out.clauses = cur.takeRemainingClauses();
    }
    m.kind = StatementKind::DialectDml;
    m.setExt<ModelDialectDml>(std::move(out));
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    return true;
  }

  if (cst::DialectDynamicExecStmtRef::canCast(node.kind())) {
    ModelDialectDynamicExec out;
    out.origin = range;
    cur.eatWord("EXECUTE"); cur.eatWord("IMMEDIATE");
    int depth = 0;
    while (!cur.eof() && !(depth == 0 && cur.atSym(";"))) {
      if (depth == 0 && (cur.atWord("INTO") || cur.atWord("USING"))) break;
      const auto tk = cur.take();
      if (tk.text() == "(") ++depth;
      else if (tk.text() == ")" && depth > 0) --depth;
      if (!out.commandText.empty()) out.commandText.push_back(' ');
      out.commandText.append(tk.text().data(), tk.text().size());
    }
    if (cur.eatWord("INTO")) {
      do {
        auto t = cur.takeQualified();
        if (t.empty()) break;
        out.intoTargets.push_back(std::move(t));
      } while (cur.eatSym(","));
    }
    if (cur.eatWord("USING")) {
      DialectDdlClause bind;
      bind.kind = DialectClauseKind::KeywordClause;
      bind.keyword = "USING";
      bind.origin.begin = cur.tokens[cur.pos - 1].textRange().begin;
      depth = 0;
      while (!cur.eof() && !(depth == 0 && cur.atSym(";"))) {
        const auto tk = cur.take();
        if (tk.text() == "(") ++depth;
        else if (tk.text() == ")" && depth > 0) --depth;
        bind.tokens.emplace_back(tk.text());
        if (!bind.value.empty()) bind.value.push_back(' ');
        bind.value.append(tk.text().data(), tk.text().size());
        bind.origin.end = tk.textRange().end;
      }
      out.usingBindings.push_back(std::move(bind));
    }
    auto more = cur.takeRemainingClauses();
    out.clauses.insert(out.clauses.end(), more.begin(), more.end());
    m.kind = StatementKind::DialectDynamicExec;
    m.setExt<ModelDialectDynamicExec>(std::move(out));
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    return true;
  }

  if (cst::DialectExplainStmtRef::canCast(node.kind())) {
    ModelDialectExplain out;
    out.origin = range;
    if (cur.eatWord("DESCRIBE") || cur.eatWord("DESC")) out.isDescribe = true;
    else cur.eatWord("EXPLAIN");
    while (!cur.eof() && !cur.atSym(";")) {
      if (cur.eatWord("ANALYZE")) out.analyze = true;
      else if (cur.eatWord("EXTENDED")) out.extended = true;
      else if (cur.eatWord("PARTITIONS")) out.partitions = true;
      else if (cur.eatWord("FORMATTED")) out.formatted = true;
      else if (cur.eatWord("COST")) out.cost = true;
      else break;
    }
    if (out.isDescribe && (cur.atWord("TABLE") || cur.atWord("DATABASE") ||
                           cur.atWord("SCHEMA") || cur.atWord("FUNCTION"))) {
      out.targetKeyword = upperCopy(cur.take().text());
      out.target = cur.takeQualified();
    } else if (out.isDescribe && !cur.atWord("SELECT") && !cur.atWord("WITH")) {
      out.target = cur.takeQualified();
    }
    out.clauses = cur.takeRemainingClauses();
    m.kind = StatementKind::DialectExplain;
    m.setExt<ModelDialectExplain>(std::move(out));
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    return true;
  }

  return false;
}

void lowerDialectStatement(Compilation &c, const SelectStatement &s, ModelSelect &m) {
  auto lowerList = [&](const std::vector<QualifiedName> &src) {
    std::vector<std::vector<std::string>> out;
    out.reserve(src.size());
    for (const auto &q : src) out.push_back(qualified(c, q));
    return out;
  };
  switch (s.kind) {
  case StatementKind::DialectAdminDdl: {
    if (const auto *in = s.ext<DialectAdminDdlSyntax>()) {
      ModelDialectAdminDdl out;
      out.verb = in->verb;
      out.objectKind = in->objectKind;
      out.objectKeyword = in->objectKeyword;
      out.orReplace = in->orReplace;
      out.orAlter = in->orAlter;
      out.ifExists = in->ifExists;
      out.ifNotExists = in->ifNotExists;
      out.temporary = in->temporary;
      out.external = in->external;
      out.transient = in->transient;
      out.publicScope = in->publicScope;
      out.editionable = in->editionable;
      out.nonEditionable = in->nonEditionable;
      out.trusted = in->trusted;
      out.procedural = in->procedural;
      out.remote = in->remote;
      out.clustered = in->clustered;
      out.nonClustered = in->nonClustered;
      out.primary = in->primary;
      out.name = qualified(c, in->name);
      out.nameOrigin = in->nameOrigin;
      out.targetTable = qualified(c, in->targetTable);
      out.onCluster = qualified(c, in->onCluster);
      out.definer = in->definer;
      out.sqlSecurity = in->sqlSecurity;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectAdminDdl>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    backfillOriginFromCst<ModelDialectAdminDdl>(c, s.range, m);
    break;
  }
  case StatementKind::DialectGrant: {
    if (const auto *in = s.ext<DialectPrivilegeSyntax>()) {
      ModelDialectPrivilege out;
      out.action = in->action;
      out.grantOptionFor = in->grantOptionFor;
      out.adminOptionFor = in->adminOptionFor;
      out.privileges = in->privileges;
      out.objectKind = in->objectKind;
      out.objectKeyword = in->objectKeyword;
      out.objectName = qualified(c, in->objectName);
      out.objectOrigin = in->objectOrigin;
      out.principals = in->principals;
      out.withGrantOption = in->withGrantOption;
      out.withAdminOption = in->withAdminOption;
      out.cascade = in->cascade;
      out.onCluster = qualified(c, in->onCluster);
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectPrivilege>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    backfillOriginFromCst<ModelDialectPrivilege>(c, s.range, m);
    break;
  }
  case StatementKind::DialectMaintenance: {
    if (const auto *in = s.ext<DialectMaintenanceSyntax>()) {
      ModelDialectMaintenance out;
      out.command = in->command;
      out.targets = lowerList(in->targets);
      out.onCluster = qualified(c, in->onCluster);
      out.sync = in->sync;
      out.local = in->local;
      out.noWriteToBinlog = in->noWriteToBinlog;
      out.computeStatistics = in->computeStatistics;
      out.killScope = in->killScope;
      out.killTarget = in->killTarget;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectMaintenance>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    backfillOriginFromCst<ModelDialectMaintenance>(c, s.range, m);
    break;
  }
  case StatementKind::DialectSession: {
    if (const auto *in = s.ext<DialectSessionSyntax>()) {
      ModelDialectSession out;
      out.command = in->command;
      out.scopeKind = in->scopeKind;
      out.target = qualified(c, in->target);
      out.sourcePath = in->sourcePath;
      out.alias = in->alias;
      out.assignedValue = in->assignedValue;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectSession>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    backfillOriginFromCst<ModelDialectSession>(c, s.range, m);
    break;
  }
  case StatementKind::DialectDataTransfer: {
    if (const auto *in = s.ext<DialectDataTransferSyntax>()) {
      ModelDialectDataTransfer out;
      out.kind = in->kind;
      out.target = qualified(c, in->target);
      out.targetUri = in->targetUri;
      out.sourceUri = in->sourceUri;
      out.isExport = in->isExport;
      out.options = in->options;
      out.origin = in->origin;
      m.setExt<ModelDialectDataTransfer>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    backfillOriginFromCst<ModelDialectDataTransfer>(c, s.range, m);
    break;
  }
  case StatementKind::DialectDml: {
    if (const auto *in = s.ext<DialectDmlSyntax>()) {
      ModelDialectDml out;
      out.kind = in->kind;
      out.target = qualified(c, in->target);
      out.targetOrigin = in->targetOrigin;
      out.overwrite = in->overwrite;
      out.localDirectory = in->localDirectory;
      out.isDirectory = in->isDirectory;
      out.directoryPath = in->directoryPath;
      out.byName = in->byName;
      out.remoteSourceFunction = in->remoteSourceFunction;
      out.partitionSpecs = in->partitionSpecs;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectDml>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    backfillOriginFromCst<ModelDialectDml>(c, s.range, m);
    break;
  }
  case StatementKind::DialectDynamicExec: {
    if (const auto *in = s.ext<DialectDynamicExecSyntax>()) {
      ModelDialectDynamicExec out;
      out.commandText = in->commandText;
      out.intoTargets = lowerList(in->intoTargets);
      out.usingBindings = in->usingBindings;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectDynamicExec>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    backfillOriginFromCst<ModelDialectDynamicExec>(c, s.range, m);
    break;
  }
  case StatementKind::DialectExplain: {
    if (const auto *in = s.ext<DialectExplainSyntax>()) {
      ModelDialectExplain out;
      out.isDescribe = in->isDescribe;
      out.analyze = in->analyze;
      out.extended = in->extended;
      out.partitions = in->partitions;
      out.formatted = in->formatted;
      out.cost = in->cost;
      out.targetKeyword = in->targetKeyword;
      out.target = qualified(c, in->target);
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectExplain>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    backfillOriginFromCst<ModelDialectExplain>(c, s.range, m);
    break;
  }
  case StatementKind::RoutineBlock: {
    if (const auto *in = s.ext<DialectRoutineSyntax>()) {
      ModelDialectRoutine out;
      out.action = in->action;
      out.kind = in->kind;
      out.orReplace = in->orReplace;
      out.ifExists = in->ifExists;
      out.hasDeclare = in->hasDeclare;
      out.name = qualified(c, in->name);
      out.nameOrigin = in->nameOrigin;
      out.parameters = in->parameters;
      out.returnType = in->returnType;
      out.language = in->language;
      out.declarations = in->declarations;
      out.bodyStatements = in->bodyStatements;
      out.bodyRange = in->bodyRange;
      out.origin = in->origin;
      m.setExt<ModelDialectRoutine>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  default:
    break;
  }
}

} // namespace quesail::sql::compiler::model_detail
