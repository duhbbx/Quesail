// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"

namespace quesail::sql::compiler::routine_detail {

void checkCursorRuntime(RoutineCompilation &out, const LanguageOptions &options) {
  if (!out.ok() || (!mysql(out.model.dialect) && !out.model.decl.isFirebirdModule) || out.model.cursors.size() <= 1)
    return;
  using Kind = ProceduralKind;
  auto warn = [&](SourceRange origin, std::string reason) {
    if (out.runtimeDiagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
      out.runtimeDiagnostics.push_back({DiagnosticCode::CursorRuntime, origin, std::move(reason)});
  };
  std::vector<std::optional<std::size_t>> widths(out.model.cursors.size());
  for (const auto &node : out.model.nodes) {
    if (node.syntax.kind == Kind::CursorDeclare)
      widths.at(node.syntax.cursor->cursor) = node.cursorArity;
    if (node.syntax.kind == Kind::CursorFetch && !out.model.decl.isFirebirdModule) {
      const auto &use = *node.syntax.cursor;
      std::optional<std::size_t> targets = use.targets.size();
      const bool row = dialectSemanticTraits(out.model.dialect).isMariaDb && use.targets.size() == 1 &&
          out.model.symbols.at(use.targets.front()).record;
      if (row) {
        const auto record = proceduralRecordType(out, node.syntax.scope, use.targets.front());
        targets = record && record->complete ? std::optional<std::size_t>{record->columns.size()} : std::nullopt;
      }
      if (const auto width = widths.at(use.cursor); width && targets && *width != *targets)
        warn(use.origin, "FETCH expects " + std::to_string(*width) +
             (row ? " target fields for this cursor, found " : " target variables for this cursor, found ") +
             std::to_string(*targets));
    }
  }

  // Facts describe execution reaching a node. An absent cursor state is unknown.
  // Drop facts at operations or control-flow joins that could change them.
  enum class State { Closed, Open };
  using States = std::map<ProceduralCursorId, State>;
  const auto &nodes = out.model.nodes;
  std::size_t budget = 250000;
  const auto charge = [&](std::size_t count = 1) {
    if (options.shouldStop && options.shouldStop())
      throw CompilationAborted{};
    if (count > budget) {
      budget = 0;
      return false;
    }
    budget -= count;
    return true;
  };
  const auto affectsSession = [&](std::uint32_t id) {
    for (const auto &q : nodes.at(id).code.queries)
      if (q.transaction || q.kind == StatementKind::Call ||
          q.transactionEffect == TransactionEffect::ImplicitCommit ||
          q.transactionEffect == TransactionEffect::Dynamic)
        return true;
    return false;
  };
  // Exception handlers can run implicitly, so exclude any cursor they can change.
  const auto invalidate = [&](auto &&self, std::uint32_t id, States &states) -> bool {
    if (!charge()) return false;
    const auto &node = nodes.at(id).syntax;
    if (affectsSession(id)) states.clear();
    if (node.kind == Kind::CursorOpen || node.kind == Kind::CursorClose)
      states.erase(node.cursor->cursor);
    for (auto child : node.children)
      if (!self(self, child, states)) return false;
    for (auto child : node.otherwise)
      if (!self(self, child, states)) return false;
    return true;
  };
  States trackable;
  for (const auto &cursor : out.model.cursors)
    if (cursor.id) trackable.emplace(cursor.id, State::Closed);
  std::vector<bool> hasContinueHandler(out.model.scopes.size());
  std::vector<bool> hasExitHandler(out.model.scopes.size());
  for (std::uint32_t id = 1; id < nodes.size(); ++id) {
    const auto &node = nodes[id].syntax;
    if (node.kind != Kind::MySqlHandler) continue;
    if (!invalidate(invalidate, id, trackable))
      return;
    if (node.mysqlHandlerMode == MySqlHandlerMode::Continue)
      hasContinueHandler[node.scope] = true;
    else
      hasExitHandler[node.scope] = true;
  }
  for (const auto &scope : out.model.scopes)
    if (hasContinueHandler[scope.parent]) hasContinueHandler[scope.id] = true;

  const auto intersect = [](States &left, const States &right) {
    for (auto it = left.begin(); it != left.end();) {
      auto other = right.find(it->first);
      if (other == right.end() || other->second != it->second)
        it = left.erase(it);
      else
        ++it;
    }
  };
  std::vector<std::optional<States>> blockExits(out.model.scopes.size());
  const auto visit = [&](auto &&self, std::uint32_t id, States &states) -> bool {
    if (!charge()) return false;
    const auto &node = nodes.at(id).syntax;
    const auto list = [&](const auto &children, States &facts) {
      for (auto child : children)
        if (!self(self, child, facts)) return false;
      return true;
    };
    if (node.cursor) {
      const auto &use = *node.cursor;
      if (!trackable.count(use.cursor)) return true;
      const auto current = states.find(use.cursor);
      const auto &name = out.model.cursors.at(use.cursor).name;
      if (node.kind == Kind::CursorDeclare) {
        states[use.cursor] = State::Closed;
      } else if (node.kind == Kind::CursorOpen) {
        if (current != states.end() && current->second == State::Open)
          warn(use.origin, "cursor is already open: " + name);
        else if (hasContinueHandler[node.scope])
          // Control could resume at the next statement after a failed OPEN.
          states.erase(use.cursor);
        else
          states[use.cursor] = State::Open;
      } else {
        if (current != states.end() && current->second == State::Closed)
          warn(use.origin, "cursor is not open: " + name);
        if (node.kind == Kind::CursorClose)
          states[use.cursor] = State::Closed;
      }
      return true;
    }
    switch (node.kind) {
    case Kind::Block: {
      bool next=list(node.children,states);
      if (auto &exit=blockExits.at(node.scope);exit) {
        if (next) intersect(states,*exit);
        else states=std::move(*exit);
        exit.reset();
        next=true;
      }
      for (auto cursor : out.model.scopes.at(node.scope).cursors) states.erase(cursor);
      // An EXIT handler can bypass any cursor operations left in this block.
      return next && (!hasExitHandler[node.scope] || invalidate(invalidate, id, states));
    }
    case Kind::If:
    case Kind::Case: {
      if (!charge(states.size())) return false;
      auto joined = states;
      bool reachable = list(node.otherwise, joined);
      const auto merge = [&](const auto &branch) {
        if (!charge(states.size())) return;
        auto path = states;
        if (!branch(path)) return;
        if (reachable) intersect(joined, path);
        else joined = std::move(path);
        reachable = true;
      };
      if (node.kind == Kind::If)
        merge([&](States &path) { return list(node.children, path); });
      else
        for (auto child : node.children)
          merge([&](States &path) { return self(self, child, path); });
      states = std::move(joined);
      return reachable && budget != 0;
    }
    case Kind::CaseWhen:
      return list(node.children, states);
    case Kind::Loop: case Kind::While: case Kind::Repeat: {
      for (auto child : node.children)
        if (!invalidate(invalidate, child, states)) return false;
      if (!charge(states.size())) return false;
      auto iteration = states;
      list(node.children, iteration);
      return budget != 0;
    }
    case Kind::MySqlHandler:
      return true;
    case Kind::MySqlSignal: case Kind::MySqlResignal:
      states.clear();
      return true;
    case Kind::Exit:
      if (node.blockTarget) {
        if (!charge(states.size()+1)) return false;
        auto &exit=blockExits.at(node.blockTarget);
        if (exit) intersect(*exit,states);
        else exit=states;
      }
      return false;
    case Kind::Return: case Kind::Continue: case Kind::FirebirdExit:
      return false;
    default:
      if (affectsSession(id)) states.clear();
      return true;
    }
  };
  States initial;
  visit(visit, out.model.rootBody, initial);
}

void checkPreparedRuntime(RoutineCompilation &out,const LanguageOptions &options) {
  using Kind=ProceduralKind;
  if (!out.ok() || !dialectSemanticTraits(out.model.dialect).isMySqlOrMariaDb)
    return;
  const auto rootStatement=[](const ProceduralModelNode &node)->const ModelStatement * {
    return node.code.roots.empty()?nullptr:&node.code.at(node.code.roots.front()-1);
  };
  const auto containsPrepare=std::any_of(out.model.nodes.begin(),out.model.nodes.end(),[&](const auto &node) {
    const auto *query=rootStatement(node);
    return query && bool(query->prepared);
  });
  if (!containsPrepare) return;
  ScriptContext context(out.model.dialect,nullptr);
  // Session handles can survive CALL, but the details are unknowable if
  // branches, loops or handlers reach an instruction by different paths.
  const auto visit=[&](auto &&self,std::uint32_t id)->bool {
    if (options.shouldStop && options.shouldStop()) throw CompilationAborted{};
    const auto &node=out.model.nodes.at(id);
    const auto &syntax=node.syntax;
    if (syntax.kind==Kind::Block) {
      const bool handlers=std::any_of(syntax.children.begin(),syntax.children.end(),[&](auto child) {
        return out.model.nodes.at(child).syntax.kind==Kind::MySqlHandler;
      });
      if (handlers) context.invalidate();
      else
        for (auto child:syntax.children)
          if (!self(self,child)) return false;
    } else if (syntax.kind==Kind::Sql) {
      const auto *query=rootStatement(node);
      if (!query) return true;
      if (query->prepared) {
        if (auto diagnostic=context.observe(node.code,query->id)) {
          if (diagnostic->code==DiagnosticCode::InvalidQueryShape &&
              out.runtimeDiagnostics.size()<std::max<std::size_t>(1,options.limits.diagnostics)) {
            diagnostic->code=DiagnosticCode::PreparedRuntime;
            diagnostic->range=syntax.expression;
            out.runtimeDiagnostics.push_back(std::move(*diagnostic));
          }
          context.invalidate();
        }
      } else if (query->kind==StatementKind::Call) context.invalidate();
    } else if (syntax.kind==Kind::Return || syntax.kind==Kind::Exit || syntax.kind==Kind::Continue) {
      return false;
    } else if (syntax.kind==Kind::If || syntax.kind==Kind::Case || syntax.kind==Kind::Loop ||
               syntax.kind==Kind::While || syntax.kind==Kind::Repeat ||
               syntax.kind==Kind::MySqlSignal || syntax.kind==Kind::MySqlResignal) {
      context.invalidate();
    }
    return true;
  };
  visit(visit,out.model.rootBody);
}

void observeRoutineLocalTableDdl(ScriptContext &script, const Compilation &compilation) {
  for (auto root : compilation.model.roots) {
    if (root < 1 || root > compilation.model.size()) continue;
    const auto &stmt = compilation.model.at(root - 1);
    if (stmt.ddl && stmt.ddl->object == ObjectKind::Table &&
        (stmt.ddl->temporary || stmt.ddl->globalTemporary) &&
        (stmt.kind == StatementKind::Create || stmt.kind == StatementKind::Drop)) {
      (void)script.observe(compilation.model, root);
    }
  }
}

void observeRoutineNodeDdl(ScriptContext &script, Dialect dialect, const std::string &source,
                           SourceRange expression, const LanguageOptions &opts,
                           const NameResolutionContext &names) {
  if (expression.end <= expression.begin || expression.end > source.size()) return;
  std::size_t pos = expression.begin;
  while (pos < expression.end) {
    const unsigned char ch = static_cast<unsigned char>(source[pos]);
    if (ch <= ' ') {
      ++pos;
    } else if (source[pos] == '-' && pos + 1 < expression.end && source[pos + 1] == '-') {
      pos += 2;
      while (pos < expression.end && source[pos] != '\n') ++pos;
    } else if (source[pos] == '/' && pos + 1 < expression.end && source[pos + 1] == '*') {
      pos += 2;
      while (pos + 1 < expression.end && !(source[pos] == '*' && source[pos + 1] == '/')) ++pos;
      pos = std::min(expression.end, pos + 2);
    } else {
      break;
    }
  }
  std::size_t end = pos;
  while (end < expression.end && std::isalpha(static_cast<unsigned char>(source[end]))) ++end;
  std::string word = source.substr(pos, end - pos);
  for (char &ch : word) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  if (word != "CREATE" && word != "DROP") return;
  auto ddlOpts = opts;
  ddlOpts.limits.diagnostics = 1;
  auto c = compile(dialect, source.substr(expression.begin, expression.end - expression.begin),
                   ddlOpts, &script, names);
  if (c && c->ok()) observeRoutineLocalTableDdl(script, *c);
}

void syncRoutineModelMetadata(RoutineModel &model) {
    auto &d = model.decl;
  d.action = model.action;
  d.extension = model.extension;
  d.name = model.name;
  d.scriptEnd = model.scriptEnd();
  d.parameters = model.parameters;
  d.function = model.function;
  d.ifNotExists = model.ifNotExists;
  d.anonymousBlock = model.anonymousBlock;
  d.edbSpl = model.edbSpl;
  d.damengTrigger = model.damengTrigger.has_value();
  d.sqlServerInlineTable = model.sqlServerInlineTable;
  d.isTrigger = model.mySqlTrigger.has_value() || model.sqlServerTrigger.has_value();
  d.isMySqlEvent = model.mysqlEvent.has_value();
  d.isFirebirdModule = model.firebirdModule.has_value();
  d.isTriggerOrEvent =
      model.mysqlEvent || model.mySqlTrigger || model.damengTrigger || model.sqlServerTrigger ||
      (model.firebirdModule && model.firebirdModule->trigger);
  d.isPlPgSqlBody = (model.postgresBody == PostgresRoutineBody::PlPgSql);
  d.isSqlBody = (model.postgresBody == PostgresRoutineBody::SqlString ||
                 model.postgresBody == PostgresRoutineBody::SqlAtomic ||
                 model.postgresBody == PostgresRoutineBody::SqlReturn);
  d.hasSqlServerTrigger = model.sqlServerTrigger.has_value();
  d.hasDamengEncryption = model.damengEncryption.has_value();
  d.hasDamengCalculate = model.damengCalculate.has_value();
  d.hasDefiner = model.definer.has_value();
  d.isSecurityDefiner = model.securityDefiner;
  d.isSqlServerSchemaBound = model.sqlServerSchemaBinding.has_value();
  d.isServerScopedSqlServerTrigger =
      (model.sqlServerTrigger && model.sqlServerTrigger->scope == SqlServerTriggerScope::Server);
  d.hasFirebirdOutputs = (model.firebirdModule && !model.firebirdModule->outputs.empty());
  d.isFirebirdRelationTrigger =
      (model.firebirdModule && model.firebirdModule->trigger &&
       !model.firebirdModule->trigger->databaseEvent);
  d.hasSqlServerTriggerEvents =
      (model.sqlServerTrigger && !model.sqlServerTrigger->events.empty());
  d.mySqlTriggerTarget = model.mySqlTrigger ? model.mySqlTrigger->header.target : std::vector<std::string>{};
  d.mySqlEventRenameTo = model.mysqlEvent ? model.mysqlEvent->renameTo : std::vector<std::string>{};
  d.damengTriggerRelation = model.damengTrigger ? model.damengTrigger->relation : std::vector<std::string>{};
  d.sqlServerTriggerSubjectTable = model.sqlServerTrigger ? model.sqlServerTrigger->subjectTable : std::shared_ptr<const TableDefinition>{};
  d.resultType = model.result;
}
void collectCstIdentifierRanges(const cst::GreenNode &node, std::size_t offset,
                                bool inIdent, bool inAlias, std::vector<SourceRange> &out) {
  const auto k = node.kind;
  const bool nextIdent = inIdent || k == cst::SyntaxKind::QualifiedName ||
                         k == cst::SyntaxKind::NameExpr || k == cst::SyntaxKind::TypeSpec ||
                         k == cst::SyntaxKind::ParameterExpr;
  const bool nextAlias = inAlias || k == cst::SyntaxKind::AliasClause ||
                         k == cst::SyntaxKind::TableAliasClause;
  std::size_t cur = offset;
  for (const auto &ch : node.children) {
    if (const auto *tkPtr = std::get_if<std::shared_ptr<const cst::GreenToken>>(&ch)) {
      const auto &tk = *tkPtr;
      if (tk && tk->kind != cst::SyntaxKind::EndOfFile && !tk->text.empty() &&
          (tk->tokenKind == TokenKind::Word || tk->tokenKind == TokenKind::Identifier)) {
        const bool isAs = nextAlias && asciiUpper(tk->text) == "AS";
        if (nextIdent || (nextAlias && !isAs)) {
          const std::size_t b = cur + tk->leadingWidthBytes();
          out.push_back({b, b + tk->text.size()});
        }
      }
      cur += tk ? tk->widthBytes() : 0;
    } else if (const auto *ndPtr = std::get_if<std::shared_ptr<const cst::GreenNode>>(&ch)) {
      if (*ndPtr) {
        collectCstIdentifierRanges(**ndPtr, cur, nextIdent, nextAlias, out);
        cur += (*ndPtr)->widthBytes;
      }
    }
  }
}
} // namespace quesail::sql::compiler::routine_detail
