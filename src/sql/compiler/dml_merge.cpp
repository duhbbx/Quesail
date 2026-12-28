// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "parser.hpp"
#include <algorithm>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {
void Parser::conflict(ModelStatement &s) {
  if (h2MySqlFamilyMode(context_.options.extension)) {
    const auto offer = [&](std::string_view keyword) {
      if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    };
    offer("ON DUPLICATE KEY UPDATE");
    if (!eat("ON")) return;
    const auto begin = previous().range.begin;
    offer("DUPLICATE KEY UPDATE");
    expect("DUPLICATE");
    offer("KEY UPDATE");
    expect("KEY");
    offer("UPDATE");
    expect("UPDATE");
    auto &arm = s.conflicts.emplace_back();
    arm.action = ConflictAction::DuplicateKey;
    arm.actionRange.begin = previous().range.begin;
    struct RestoreTarget {
      const ModelTable *&target;
      const ModelTable *previous;
      ~RestoreTarget() { target = previous; }
    } restore{h2DuplicateKeyTarget_, h2DuplicateKeyTarget_};
    h2DuplicateKeyTarget_ = &*s.target;
    do {
      syntaxNode();
      const auto aBegin = current().range.begin;
      noteTableColumn(*s.target);
      const auto name = qualifiedName();
      if (name.size() > 3) fail("H2 duplicate-key update accepts up to three column name parts");
      Assignment assignment;
      assignment.targets.push_back(node(ExprKind::Name, {name.front().range.begin, name.back().range.end}, {}, name, {}));
      expect("=");
      assignment.value = assignmentValue();
      if (cstRecorder_ && previous().range.end > aBegin) cstRecorder_->recordSpan(cst::SyntaxKind::Assignment, {aBegin, previous().range.end});
      arm.assignments.push_back(std::move(assignment));
    } while (eat(","));
    arm.actionRange.end = previous().range.end;
    arm.origin = {begin, arm.actionRange.end};
    if (cstRecorder_ && arm.origin.end > arm.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConflictClause, arm.origin);
    return;
  }
  if (context_.options.extension == SqlExtension::H2Postgres) {
    const auto offer = [&](std::string_view keyword) {
      if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    };
    offer("ON CONFLICT DO NOTHING");
    if (!eat("ON")) return;
    const auto begin = previous().range.begin;
    offer("CONFLICT DO NOTHING");
    expect("CONFLICT");
    offer("DO NOTHING");
    expect("DO");
    offer("NOTHING");
    expect("NOTHING");
    syntaxNode();
    auto &arm = s.conflicts.emplace_back();
    arm.action = ConflictAction::Nothing;
    arm.origin = {begin, previous().range.end};
    if (cstRecorder_ && arm.origin.end > arm.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConflictClause, arm.origin);
    return;
  }
  if (!at("ON")) return;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool sqlite = syn.isSqlite;
  if (sqlite && s.insertSource == InsertSource::DefaultValues)
    fail("SQLite DEFAULT VALUES cannot have an UPSERT clause");
  if (sqlite && s.source) {
    const auto &source = astQuery(s.source);
    const auto *query = &source;
    while (query->setOperation) query = &astQuery(query->setOperation->right);
    if (query->from && !query->where && query->groupBy.empty() && !query->having &&
        source.orderBy.empty() && query->orderBy.empty() && !source.limit &&
        !query->limit && query->namedWindows.empty()) {
      const auto &lastRelation = query->relations.at(query->from - 1);
      if (!lastRelation.condition && lastRelation.usingColumns.empty())
        fail("ambiguous SQLite INSERT SELECT before ON CONFLICT; add a WHERE clause to the SELECT");
    }
  }
  const auto grammar = dmlGrammar();
  const bool openGauss = grammar.openGaussDuplicateKey && at("DUPLICATE", 1);
  const bool damengDup = context_.options.extension == SqlExtension::Dameng && at("DUPLICATE", 1);
  if (grammar.mysql || openGauss || damengDup) {
    if (s.conflicts.empty()) s.conflicts.emplace_back();
    auto &arm = s.conflicts.back();
    arm.origin.begin = take().range.begin;
    if (at("CONFLICT"))
      fail("ON CONFLICT / EXCLUDED is PostgreSQL syntax; MySQL requires ON "
           "DUPLICATE KEY UPDATE");
    expect("DUPLICATE");
    expect("KEY");
    expect("UPDATE");
    arm.actionRange.begin = previous().range.begin;
    arm.action = ConflictAction::DuplicateKey;
    if (openGauss && eat("NOTHING")) {
      arm.action = ConflictAction::DuplicateKeyNothing;
    } else {
      OpenGaussConflictScope incoming{*s.target, {}};
      struct RestoreConflictScope {
        OpenGaussConflictScope *&active;
        OpenGaussConflictScope *previous;
        bool &damengActive;
        bool damengPrevious;
        ~RestoreConflictScope() { active = previous; damengActive = damengPrevious; }
      } scope{openGaussConflict_, openGaussConflict_, damengDuplicateKey_, damengDuplicateKey_};
      if (openGauss) openGaussConflict_ = &incoming;
      if (damengDup) damengDuplicateKey_ = true;
      assignments(arm.assignments, true);
      if (openGauss && eat("WHERE")) {
        const auto wb = previous().range.begin;
        arm.where = expression();
        requireScalar(arm.where);
        if (cstRecorder_ && previous().range.end > wb) cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {wb, previous().range.end});
      }
      const auto mode = context_.options.openGaussMode;
      if (!incoming.values.empty() && mode && mode != OpenGaussMode::MySql) {
        std::unordered_set<ExprId> assigned;
        for (const auto &assignment : arm.assignments) assigned.insert(assignment.value);
        for (const auto id : incoming.values) {
          checkStop(context_);
          if (assigned.count(id)) continue;
          const auto &value = astExpr(id);
          context_.report(DiagnosticCode::InvalidQueryShape, value.origin,
                          "VALUES(column) must stand alone in this openGauss compatibility mode");
          throw ParseFailure{};
        }
      }
    }
    if (openGauss && at("RETURNING"))
      fail("openGauss ON DUPLICATE KEY UPDATE does not accept RETURNING");
    arm.actionRange.end = arm.origin.end = previous().range.end;
    if (cstRecorder_ && arm.origin.end > arm.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConflictClause, arm.origin);
    return;
  }
  if (grammar.openGaussDuplicateKey && at("CONFLICT", 1) && !grammar.conflict)
    fail("ON CONFLICT requires openGauss 7 or later; this release supports ON DUPLICATE KEY UPDATE",
         DiagnosticCode::UnsupportedVersion);
  if (!grammar.conflict)
    fail("ON CONFLICT is not available in this dialect",
         DiagnosticCode::UnsupportedSyntax);
  do {
    syntaxNode();
    auto &arm = s.conflicts.emplace_back();
    conflictArm(arm);
    if (!at("ON")) return;
    if (!sqlite) fail("only SQLite supports multiple ON CONFLICT clauses");
    if (arm.targets.empty()) fail("only the final SQLite ON CONFLICT clause may omit its target");
  } while (true);
}
void Parser::conflictArm(ModelConflict &arm) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  expect("ON");
  arm.origin.begin = previous().range.begin;
  expect("CONFLICT");
  if (eat("(")) {
    do {
      syntaxNode();
      auto &target = arm.targets.emplace_back();
      const bool pg = syn.isPostgres;
      target.parenthesized = pg && at("(");
      target.expression = expression(0, false, true);
      requireScalar(target.expression);
      if (pg) {
        const auto &key = astExpr(target.expression);
        if (!target.parenthesized && !(key.kind == ExprKind::Call || key.kind == ExprKind::Cast ||
              key.kind == ExprKind::Extract || (key.kind == ExprKind::Name && key.name.size() == 1)))
          fail("PostgreSQL conflict target expressions require parentheses");
        if (eat("COLLATE")) target.collation = canon(collationName());
        if (nameToken()) {
          target.operatorClass = canon(qualifiedName());
          if (at("(")) for (auto &o : postgresIndexOptions(false)) target.operatorClassOptions.push_back({canon(o.name), std::move(o.argument)});
        }
        if (at("ASC") || at("DESC") || at("NULLS")) fail("ordering is not allowed on a PostgreSQL conflict target");
      } else if (syn.isSqlite) {
        if (eat("COLLATE")) target.collation = canon(collationName());
        if (eat("ASC")) target.sort = ConflictSort::Ascending;
        else if (eat("DESC")) target.sort = ConflictSort::Descending;
        if (at("NULLS")) fail("NULLS FIRST/LAST is not supported on a SQLite conflict target");
      }
    } while (eat(","));
    expect(")");
    if (eat("WHERE")) {
      const auto wb = previous().range.begin;
      arm.targetWhere = expression();
      requireScalar(arm.targetWhere);
      if (cstRecorder_ && previous().range.end > wb) cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {wb, previous().range.end});
    }
  } else if (eat("ON")) {
    if (!syn.isPostgres)
      fail("ON CONSTRAINT is PostgreSQL-specific");
    expect("CONSTRAINT");
    arm.constraint = canon(namePart());
  }
  expect("DO");
  if (eat("NOTHING"))
    arm.action = ConflictAction::Nothing;
  else {
    const auto selectStatus = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresConflictSelect);
    if (at("SELECT") && selectStatus != FeatureStatus::Unavailable) {
      if (selectStatus == FeatureStatus::RequiresNewerVersion)
        fail("ON CONFLICT DO SELECT requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
      arm.action = ConflictAction::Select;
      arm.actionRange.begin = take().range.begin;
      if (eat("FOR")) arm.selectLock = postgresRowLockStrength();
    } else {
      expect("UPDATE");
      arm.actionRange.begin = previous().range.begin;
      expect("SET"); const auto setBegin = previous().range.begin;
      arm.action = ConflictAction::Update;
      if (syn.isPostgres && arm.targets.empty() && arm.constraint.empty())
        fail("PostgreSQL DO UPDATE requires a conflict target");
      assignments(arm.assignments, false); if (cstRecorder_ && previous().range.end > setBegin) cstRecorder_->recordSpan(cst::SyntaxKind::SetClause, {setBegin, previous().range.end});
    }
    if (eat("WHERE")) {
      const auto wb = previous().range.begin;
      arm.where = expression();
      requireScalar(arm.where);
      if (cstRecorder_ && previous().range.end > wb) cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {wb, previous().range.end});
    }
    arm.actionRange.end = previous().range.end;
  }
  arm.origin.end = previous().range.end;
  if (cstRecorder_ && arm.origin.end > arm.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConflictClause, arm.origin);
}
RowLockStrength Parser::postgresRowLockStrength() {
  if (eat("NO")) {
    expect("KEY");
    expect("UPDATE");
    return RowLockStrength::NoKeyUpdate;
  }
  if (eat("KEY")) {
    expect("SHARE");
    return RowLockStrength::KeyShare;
  }
  if (eat("SHARE")) return RowLockStrength::Share;
  expect("UPDATE");
  return RowLockStrength::Update;
}
IdentityOverride Parser::identityOverrideClause() {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (!at("OVERRIDING") || !(usesCoreSqlGrammar(context_.options.extension) || context_.options.extension == SqlExtension::YugabyteDb) ||
      !syn.supportsInsertConflictTargets)
    return IdentityOverride::None;
  if (syn.isPostgres && !context_.options.postgresAtLeast(10))
    fail("OVERRIDING requires PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  take();
  const bool system = eat("SYSTEM");
  if (!system) expect("USER");
  expect("VALUE");
  if (syn.isHsqlDb && !at("VALUES"))
    fail("HyperSQL OVERRIDING requires an INSERT VALUES source");
  if (at("DEFAULT")) fail("OVERRIDING requires VALUES or an INSERT source query");
  return system ? IdentityOverride::System : IdentityOverride::User;
}
ModelStatement Parser::defaultUpdate() {
  ModelStatement s;
  s.kind = StatementKind::Update;
  CstSpanGuard updateGuard(*this, cst::SyntaxKind::UpdateClause, current().range.begin);
  expect("UPDATE");
  const auto g = dmlGrammar();
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (g.mysql) {
    if (eat("LOW_PRIORITY"))
      s.modifiers.push_back("LOW_PRIORITY");
    else if (syn.isTiDb && eat("HIGH_PRIORITY"))
      s.modifiers.push_back("HIGH_PRIORITY");
    if (eat("IGNORE"))
      s.modifiers.push_back("IGNORE");
  }
  if (syn.isSqlite && eat("OR")) {
    if (!at("ROLLBACK") && !at("ABORT") && !at("REPLACE") && !at("FAIL") &&
        !at("IGNORE"))
      fail("expected SQLite conflict algorithm");
    s.modifiers.push_back("OR " + take().value);
  }
  dmlTop(s);
  if (g.mysql) {
    fromClause(s);
    s.target = s.tables.front();
    s.targetInTables = true;
  } else
    s.target = table(JoinKind::First,true,false,SqlServerHintSite::Update); if (cstRecorder_ && s.target->sourceRange.end > s.target->sourceRange.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, s.target->sourceRange);
  if (syn.isCorePostgres &&
      at("FOR") && at("PORTION", 1))
    fail("PostgreSQL does not support FOR PORTION OF in released versions", DiagnosticCode::UnsupportedSyntax);
  s.mutExt().db2BusinessPortion = db2WritePortion();
  expect("SET");
  const bool oracle = syn.isOracle;
  {
    CstSpanGuard setGuard(*this, cst::SyntaxKind::SetClause, previous().range.begin);
    assignments(s.assignments, g.qualifiedAssignment, oracle ? &*s.target : nullptr, /*updateSet=*/true);
  }
  if (g.output)
    returning(s);
  if (g.updateFrom && at("FROM")) {
    if (oracle && context_.options.extension != SqlExtension::Dameng && !context_.options.oracleAtLeast(23))
      fail("UPDATE FROM requires Oracle Database 23ai or later", DiagnosticCode::UnsupportedVersion);
    {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, current().range.begin);
      take();
      fromClause(s);
    }
    if (context_.options.extension == SqlExtension::H2Postgres && s.tables.size() != 1)
      fail("H2 PostgreSQL mode UPDATE FROM supports only one source", DiagnosticCode::UnsupportedSyntax);
  }
  dmlTail(s, s.tables.size() <= 1);
  return s;
}
ModelStatement Parser::deleteStatement() {
  ModelStatement s;
  s.kind = StatementKind::Delete;
  CstSpanGuard deleteGuard(*this, cst::SyntaxKind::DeleteClause, current().range.begin);
  expect("DELETE");
  const auto g = dmlGrammar();
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool oracle = syn.isOracle;
  if (g.mysql) {
    bool low=false,quick=false,ignore=false,high=false;
    if (syn.isTiDb) {
      low=eat("LOW_PRIORITY"); high=!low && eat("HIGH_PRIORITY");
      quick=eat("QUICK");
      ignore=eat("IGNORE");
    } else {
      // MySQL/MariaDB accept these flags in any order, including duplicates.
      // OceanBase places IGNORE before its repeatable QUICK/LOW_PRIORITY list.
      if (syn.isOceanBase) ignore=eat("IGNORE");
      while (at("LOW_PRIORITY") || at("QUICK") ||
             (!syn.isOceanBase && at("IGNORE"))) {
        if (eat("LOW_PRIORITY")) low=true;
        else if (eat("QUICK")) quick=true;
        else { expect("IGNORE"); ignore=true; }
      }
    }
    if (low) s.modifiers.push_back("LOW_PRIORITY");
    if (high) s.modifiers.push_back("HIGH_PRIORITY");
    if (quick) s.modifiers.push_back("QUICK");
    if (ignore) s.modifiers.push_back("IGNORE");
  }
  dmlTop(s);
  if (syn.isAccess && eat("*")) s.modifiers.push_back("ACCESS DELETE STAR");
  if (g.mysql && !at("FROM")) {
    QualifiedName firstTarget;
    do {
      auto target = qualifiedName(true);
      if (!target.back().quoted && target.back().text == "*") target.pop_back();
      if (firstTarget.empty()) firstTarget = target;
      s.parseOrigins.ensure().deleteTargets.push_back({target.front().range.begin, target.back().range.end});
      s.deleteTargets.push_back(canon(target));
    } while (eat(","));
    expect("FROM");
    fromClause(s);
    s.targetInTables = true;
    ModelTable target;
    setTableName(target, context_.dialect, firstTarget);
    target.sourceRange = target.sourceNameOrigin; if (cstRecorder_ && target.sourceRange.end > target.sourceRange.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.sourceRange);
    s.target = target;
  } else {
    {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, current().range.begin);
      if (!g.output && !oracle && !g.deleteFromOptional) expect("FROM");
      else eat("FROM");
      if (g.mysql && at("(")) fail("DELETE requires a named target table");
      s.target = table(JoinKind::First,false,g.mysql,SqlServerHintSite::Delete); if (cstRecorder_ && s.target->sourceRange.end > s.target->sourceRange.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, s.target->sourceRange);
    }
    if (syn.isCorePostgres &&
        at("FOR") && at("PORTION", 1))
      fail("PostgreSQL does not support FOR PORTION OF in released versions", DiagnosticCode::UnsupportedSyntax);
    s.mutExt().db2BusinessPortion = db2WritePortion();
    const auto oracleDirect = featureStatus(context_.dialect, context_.options, SqlFeature::OracleDirectDelete);
    if (oracleDirect == FeatureStatus::Available && nameCompletionProbe_ &&
        (completionNameAhead() || (!s.target->alias.empty() && s.target->aliasOrigin.begin == nameCompletionProbe_->offset))) {
      nameCompletionProbe_->keywords = {"FROM", "USING", "WHERE", "RETURNING"};
    }
    const bool wildcard=g.mysql && s.target->name.back()=="*" && !(s.target->name.size()==1 && s.target->nameFrontQuoted);
    if (wildcard) s.target->name.pop_back();
    if (g.mysql && (at(",") || at("USING")) && !s.target->alias.empty())
      fail("multi-table DELETE targets name existing aliases; they cannot declare aliases");
    if (g.mysql && (at(",") || at("USING") || wildcard) && !s.target->partitionSelection.empty())
      fail("partition selection belongs to the source table in a multi-table DELETE");
    if (g.mysql && (at(",") || at("USING") || wildcard) && !s.target->indexHints.empty())
      fail("index hints belong to the source table in a multi-table DELETE");
    if (wildcard && !at(",") && !at("USING"))
      fail("a DELETE target wildcard requires a multi-table DELETE form");
    if (g.output)
      returning(s);
    if (g.mysql && at(",")) {
      s.deleteTargets.push_back(s.target->name); s.parseOrigins.ensure().deleteTargets.push_back(s.target->sourceNameOrigin);
      while (eat(",")) {
        auto target = qualifiedName(true);
        if (!target.back().quoted &&
            target.back().text == "*")
          target.pop_back();
        s.parseOrigins.ensure().deleteTargets.push_back({target.front().range.begin, target.back().range.end}); s.deleteTargets.push_back(canon(target));
      }
      expect("USING"); const auto ub = previous().range.begin;
      fromClause(s); if (cstRecorder_ && previous().range.end > ub) cstRecorder_->recordSpan(cst::SyntaxKind::UsingClause, {ub, previous().range.end});
      s.targetInTables = true;
    } else if ((g.output || g.deleteSecondFrom) && eat("FROM")) {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, previous().range.begin);
      fromClause(s);
    } else if (oracle && (at("FROM") || at("USING"))) {
      if (oracleDirect == FeatureStatus::Unavailable)
        fail("direct joined DELETE is unavailable for this Oracle-compatible dialect", DiagnosticCode::UnsupportedSyntax);
      if (oracleDirect != FeatureStatus::Available)
        fail("DELETE with a direct join requires Oracle Database 23ai or later", DiagnosticCode::UnsupportedVersion);
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, current().range.begin);
      take();
      fromClause(s);
    } else if (g.deleteUsing && eat("USING")) {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::UsingClause, previous().range.begin);
      fromClause(s);
    } else if (g.mysql && eat("USING")) {
      CstSpanGuard fromGuard(*this, cst::SyntaxKind::UsingClause, previous().range.begin);
      s.deleteTargets.push_back(s.target->name); s.parseOrigins.ensure().deleteTargets.push_back(s.target->sourceNameOrigin);
      fromClause(s);
      s.targetInTables = true;
    }
    if (syn.isMariaDb && s.deleteTargets.empty() && !s.target->alias.empty() &&
        !context_.options.mariaDbAtLeast(11, 6)) {
      if (nameCompletionProbe_ && s.target->aliasOrigin.begin == nameCompletionProbe_->offset &&
          previous().range.begin == nameCompletionProbe_->offset)
        returning(s);
      fail("single-table DELETE aliases require MariaDB 11.6 or later");
    }
  }
  dmlTail(s, s.deleteTargets.empty() || syn.isMariaDb);
  return s;
}
} // namespace quesail::sql::compiler
