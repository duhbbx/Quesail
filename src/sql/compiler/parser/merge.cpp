#include "parser.hpp"
#include "db2_merge.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <array>
#include <set>
namespace quesail::sql::compiler {
bool Parser::h2MergeUsingAhead() const {
  if (!at("INTO", 1)) return false;
  std::size_t afterTable = 3;
  while (afterTable <= 9 && at(".", afterTable)) afterTable += 2;
  return at("USING", afterTable) ||
         (!at("KEY", afterTable) && !queryAhead(afterTable) && !at("(", afterTable) &&
          at("USING", afterTable + (at("AS", afterTable) ? 2 : 1)));
}

ModelStatement Parser::h2MergeInto(bool replace) {
  expect(replace ? "REPLACE" : "MERGE");
  const auto verb = previous().range;
  CstSpanGuard mergeGuard(*this, cst::SyntaxKind::MergeClause, verb.begin);
  if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
    nameCompletionProbe_->keywords.emplace_back("INTO");
    nameCompletionProbe_->keywordPunctuation = true;
  }
  expect("INTO");
  ModelStatement statement;
  statement.kind = StatementKind::Merge;
  if (replace) statement.mutExt().h2Replace = verb;
  auto &keys = statement.mutExt().h2MergeKeys.emplace();
  auto &target = statement.target.emplace();
  target.sourceRange.begin = current().range.begin;
  setTableName(target, context_.dialect, referencedName(NameCompletionKind::Table));
  if (target.name.size() > 2) fail("H2 MERGE requires a table with at most one schema qualifier");
  target.sourceRange.end = previous().range.end;
  if (cstRecorder_ && target.sourceRange.end > target.sourceRange.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.sourceRange);
  const auto columnList = [&](std::vector<std::string> &columns, std::vector<SourceRange> *origins, cst::SyntaxKind listKind) {
    CstSpanGuard listGuard(*this, listKind, current().range.begin);
    expect("(");
    do {
      syntaxNode();
      if (columns.size() >= context_.options.limits.columnsPerQuery)
        fail("MERGE column limit exceeded", DiagnosticCode::ResourceLimit);
      noteTableColumn(target);
      const auto col = namePart();
      columns.push_back(canon(col));
      if (origins) origins->push_back(col.range);
    } while (eat(","));
    expect(")");
  };
  if (at("(") && !queryAhead(1)) columnList(statement.columns, &statement.parseOrigins.ensure().columns, cst::SyntaxKind::InsertColumnList);
  const auto offer = [&](std::initializer_list<const char *> options) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.keywords.insert(site.keywords.end(), options.begin(), options.end());
    site.keywordPunctuation = true;
  };
  if (!replace) {
    offer({"KEY"});
    if (statement.columns.empty()) offer({"USING"});
    if (eat("KEY")) {
      CstSpanGuard keyGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      columnList(keys, nullptr, cst::SyntaxKind::ParenthesizedGroup);
    }
  }
  offer({"VALUES", "SELECT", "WITH", "TABLE"});
  if (eat("VALUES")) {
    CstSpanGuard valuesGuard(*this, cst::SyntaxKind::ValuesClause, previous().range.begin);
    writeValues(statement, false, true);
  } else if (queryAhead()) {
    statement.insertSource = InsertSource::Query;
    const auto parenthesized = eat("(");
    statement.source = storeQuery(select(parenthesized, true));
    if (parenthesized) expect(")");
  } else {
    fail(replace ? "expected H2 REPLACE VALUES, SELECT, WITH or TABLE"
                 : "expected H2 MERGE VALUES, SELECT, WITH or TABLE");
  }
  return statement;
}

ModelStatement Parser::merge() {
  const auto grammar = ddlGrammar();
  const bool db2 = syntaxDialectTraits(context_.dialect).isDb2;
  const bool spark = lexerDialectTraits(context_.dialect).isSparkSql;
  const bool snowflake = dialectParserTraits(context_.dialect).hasSnowflakeParserRules;
  const bool trino = dialectParserTraits(context_.dialect).hasTrinoParserRules;
  const bool googleSql = dialectParserTraits(context_.dialect).hasGoogleSqlParserRules;
  const bool nativeOracle = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativeOracle;
  const bool openGaussMerge = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsOracleStyleMergeConditions;
  const bool derby = syntaxDialectTraits(context_.dialect).isDerby;
  const bool postgresModern = grammar.postgres && usesCoreSqlGrammar(context_.options.extension);
  const bool h2MergeWhere = grammar.h2 && supportsH2ModeFeature(context_.options.extension, H2ModeFeature::MergeWhere);
  const bool firebird = syntaxDialectTraits(context_.dialect).isFirebird;
  if (!grammar.postgres && !grammar.oracle && !grammar.sqlserver && !grammar.h2 && !db2 && !derby && !spark && !snowflake && !googleSql && !trino && !firebird)
    fail("MERGE is unavailable in this dialect baseline");
  ModelStatement s;
  s.kind = StatementKind::Merge;
  if (postgresModern && !context_.options.postgresAtLeast(15))
    fail("MERGE requires PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
  const auto &version = context_.options.nativeProductVersion;
  if (derby && version && !version->couldMeet(10, 11))
    fail("Derby MERGE requires 10.11 or later", DiagnosticCode::UnsupportedVersion);
  const auto offer = [&](std::initializer_list<const char *> options) {
    if ((!grammar.h2 && !db2 && !derby && !nativeOracle) || !nameCompletionProbe_ ||
        current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.keywords.insert(site.keywords.end(), options.begin(), options.end());
    site.keywordPunctuation = true;
  };
  const auto afterRelation = [&](const char *keyword) {
    // The marker may already have been parsed as a bare table alias. At
    // the end of the input it can instead start a mandatory delimiter.
    if (nativeOracle && nameCompletionProbe_ && nameCompletionProbe_->implicitAlias &&
        previous().range.begin == nameCompletionProbe_->offset &&
        (current().kind == TokenKind::End || at(";"))) {
      nameCompletionProbe_->implicitAlias = false;
      nameCompletionProbe_->keywords.emplace_back(keyword);
      nameCompletionProbe_->keywordPunctuation = true;
    } else {
      offer({keyword});
    }
  };
  const auto mergeBegin = current().range.begin;
  expect("MERGE");
  offer({"INTO"});
  if (grammar.sqlserver) {
    dmlTop(s);
    eat("INTO");
  } else if (googleSql)
    eat("INTO");
  else
    expect("INTO");
  s.target = table(JoinKind::First, false, false, SqlServerHintSite::Merge);
  if (cstRecorder_ && s.target->sourceRange.end > s.target->sourceRange.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, s.target->sourceRange);
  if (s.target->query)
    fail("MERGE target must be a named relation");
  if (grammar.h2 && s.target->name.size() > 2)
    fail("H2 MERGE requires a table with at most one schema qualifier");
  if (derby && !s.target->columnAliases.empty())
    fail("Derby MERGE does not allow derived column names on its target");
  afterRelation("USING");
  expect("USING");
  {
    CstSpanGuard usingGuard(*this, cst::SyntaxKind::UsingClause, previous().range.begin);
    if (derby && completionNameAhead())
      nameCompletionProbe_->expressionKeywords = {"TABLE"};
    s.from = db2 ? joinedTable(s) : tableFactor(s);
    if (!db2 && s.relations.at(s.from - 1).left)
      fail("MERGE joined sources require an explicit source subquery",
           DiagnosticCode::UnsupportedSyntax);
    if (derby) {
      const auto &source = s.tables.at(s.relations.at(s.from - 1).table);
      if (source.query)
        fail("Derby MERGE requires a base table or a TABLE(function) source", DiagnosticCode::UnsupportedSyntax);
      if (!source.columnAliases.empty())
        fail("Derby MERGE does not allow derived column names on its source");
    }
  }
  afterRelation("ON");
  expect("ON");
  const auto onBegin = previous().range.begin;
  // A cursor in a partial predicate or VALUES list still needs the real
  // USING and target scopes. Only offer a bounded tail to the completion
  // retry at a statement boundary, after a complete expression.
  const auto editingLastOperand = [&](ExprId id, bool acceptClosing = false) {
    if (!nativeOracle || !nameCompletionProbe_ || !id) return false;
    const bool autoClosed = acceptClosing && at(")") && cursor_ + 1 < tokens_.size() &&
        (tokens_[cursor_ + 1].kind == TokenKind::End || at(";", 1));
    if (!autoClosed && current().kind != TokenKind::End && !at(";")) return false;
    const auto span = astExpr(id).origin;
    return span.begin <= nameCompletionProbe_->offset && nameCompletionProbe_->offset < span.end;
  };
  {
    CstSpanGuard onGuard(*this, cst::SyntaxKind::OnClause, onBegin);
    if (grammar.oracle) {
      expect("(");
      s.mergeOn = expression();
      if (editingLastOperand(s.mergeOn))
        nameCompletionProbe_->oracleMergeTail.emplace(previous().range.end, ") WHEN NOT MATCHED THEN INSERT VALUES (NULL)");
      expect(")");
      if (editingLastOperand(s.mergeOn))
        nameCompletionProbe_->oracleMergeTail.emplace(previous().range.end, " WHEN NOT MATCHED THEN INSERT VALUES (NULL)");
    } else
      s.mergeOn = expression();
    requireScalar(s.mergeOn);
  }
  std::array<bool, 3> exhausted{};
  std::array<std::size_t, 3> counts{};
  std::array<MergeAction, 3> firstAction{};
  std::array<bool, 3> firstConditional{};
  const auto offerBranches = [&](bool afterWhen) {
    if (!nativeOracle || !counts[std::size_t(MergeMatch::Matched)])
      offer({afterWhen ? "MATCHED" : "WHEN MATCHED"});
    if (!nativeOracle || !counts[std::size_t(MergeMatch::NotMatchedTarget)])
      offer({afterWhen ? "NOT MATCHED" : "WHEN NOT MATCHED"});
  };
  offerBranches(false);
  while (eat("WHEN")) {
    if (s.mergeClauses.size() >= 256)
      fail("MERGE clause count exceeds budget", DiagnosticCode::ResourceLimit);
    ModelMergeClause clause;
    clause.origin.begin = previous().range.begin;
    CstSpanGuard actionGuard(*this, cst::SyntaxKind::MergeActionClause, clause.origin.begin);
    offerBranches(true);
    if (eat("NOT")) {
      offer({"MATCHED"});
      expect("MATCHED");
      clause.match = MergeMatch::NotMatchedTarget;
      if (at("BY")) {
        if (grammar.h2) fail("H2 MERGE uses WHEN NOT MATCHED without BY SOURCE or BY TARGET");
        if (db2) fail("Db2 LUW MERGE uses WHEN NOT MATCHED without BY SOURCE or BY TARGET");
        if (derby) fail("Derby MERGE uses WHEN NOT MATCHED without BY SOURCE or BY TARGET");
        if (postgresModern && !context_.options.postgresAtLeast(17))
          fail("MERGE BY SOURCE / BY TARGET requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
        take();
        if (!grammar.sqlserver && !postgresModern && !spark && !googleSql)
          fail("BY SOURCE/TARGET requires PostgreSQL 17 or SQL Server syntax",
               DiagnosticCode::UnsupportedSyntax);
        if (eat("SOURCE"))
          clause.match = MergeMatch::NotMatchedSource;
        else
          expect("TARGET");
      }
    } else
      expect("MATCHED");
    const auto category = std::size_t(clause.match);
    if (!grammar.oracle) offer({"AND", "THEN"});
    if (eat("AND")) {
      if (grammar.oracle)
        fail(
            "Oracle MERGE puts branch predicates after UPDATE/INSERT as WHERE");
      clause.condition = expression();
      requireScalar(clause.condition);
    }
    offer({"THEN"});
    if (cstRecorder_ && previous().range.end > clause.origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::WhenClause, {clause.origin.begin, previous().range.end});
    expect("THEN");
    if (clause.match == MergeMatch::NotMatchedTarget)
      offer({"INSERT"});
    else if (nativeOracle)
      offer({"UPDATE SET"});
    else
      offer({"UPDATE SET", "DELETE"});
    if (db2) offer({"SIGNAL SQLSTATE"});
    if (eat("UPDATE")) {
      if (clause.match == MergeMatch::NotMatchedTarget)
        fail("unmatched target branch cannot UPDATE");
      clause.action = MergeAction::Update;
      if (snowflake && eat("ALL")) { expect("BY"); expect("NAME"); continue; }
      offer({"SET"});
      expect("SET");
      {
        CstSpanGuard setGuard(*this, cst::SyntaxKind::SetClause, previous().range.begin);
        if (spark && eat("*")) {
        } else {
          assignments(clause.assignments, (!grammar.postgres || openGaussMerge) && !db2, &*s.target);
        }
      }
      if (derby && std::any_of(clause.assignments.begin(), clause.assignments.end(),
                              [](const auto &a) { return a.targets.size() != 1; }))
        fail("Derby MERGE UPDATE requires one target column per SET assignment");
      if (grammar.oracle || openGaussMerge) {
        if (grammar.oracle) {
          for (const auto &a : clause.assignments)
            if (a.targets.size() != 1)
              fail("Oracle MERGE tuple assignments are not covered",
                   DiagnosticCode::UnsupportedSyntax);
        }
        offer({"WHERE"});
        if (eat("WHERE")) {
          CstSpanGuard whereGuard(*this, cst::SyntaxKind::WhereClause, previous().range.begin);
          clause.condition = expression();
          requireScalar(clause.condition);
        }
        offer({"DELETE WHERE"});
        if (eat("DELETE")) {
          CstSpanGuard delGuard(*this, cst::SyntaxKind::DeleteClause, previous().range.begin);
          offer({"WHERE"});
          expect("WHERE");
          CstSpanGuard whereGuard(*this, cst::SyntaxKind::WhereClause, previous().range.begin);
          clause.deleteWhere = expression();
          requireScalar(clause.deleteWhere);
        }
      }
    } else if (eat("DELETE")) {
      if (grammar.oracle || clause.match == MergeMatch::NotMatchedTarget)
        fail("DELETE is invalid for this MERGE branch/dialect");
      clause.action = MergeAction::Delete;
    } else if (eat("INSERT")) {
      if (clause.match != MergeMatch::NotMatchedTarget)
        fail("INSERT requires WHEN NOT MATCHED [BY TARGET]");
      clause.action = MergeAction::Insert;
      if (snowflake && eat("ALL")) { expect("BY"); expect("NAME"); s.mergeClauses.push_back(std::move(clause)); continue; }
      if (spark && eat("*")) {
        s.mergeClauses.push_back(std::move(clause));
        continue;
      }
      if (eat("(")) {
        CstSpanGuard colListGuard(*this, cst::SyntaxKind::InsertColumnList, previous().range.begin);
        std::set<std::string> seen;
        do {
          if (!s.target->oracleDatabaseLink) {
            noteTableColumn(*s.target);
            if (nativeOracle && completionNameAhead())
              nameCompletionProbe_->oracleMergeInsertColumns.assign(seen.begin(), seen.end());
          }
          auto name = qualifiedName();
          if (name.size() > 1) {
            if (!grammar.oracle || name.size() != 2)
              fail("MERGE INSERT columns must be unqualified");
            const auto &target = *s.target;
            const auto prefix = canonicalIdentifier(
                context_.dialect, name[0].text,
                name[0].quoted);
            const auto &symbol =
                target.alias.empty() ? target.name.back() : target.alias;
            if (prefix != symbol)
              fail("MERGE INSERT column qualifier must name its target");
          }
          auto col = name.back();
          auto key = canonicalIdentifier(
              context_.dialect, col.text,
              col.quoted);
          if (!seen.insert(key).second)
            fail("duplicate MERGE INSERT column");
          clause.columns.push_back(canon(col)); clause.columnOrigins.push_back(col.range);
        } while (eat(","));
        expect(")");
      }
      clause.identityOverride = identityOverrideClause();
      if (eat("DEFAULT")) {
        if (grammar.oracle || grammar.h2 || db2 || derby)
          fail("MERGE requires an explicit VALUES list in this dialect");
        expect("VALUES");
        clause.defaultValues = true;
      } else {
        offer({"VALUES"});
        expect("VALUES");
        {
          CstSpanGuard valuesGuard(*this, cst::SyntaxKind::ValuesClause, previous().range.begin);
          CstSpanGuard rowGuard(*this, cst::SyntaxKind::ParenthesizedGroup, current().range.begin);
          expect("(");
          do {
            clause.values.push_back(assignmentValue());
          } while (eat(","));
          if (editingLastOperand(clause.values.back(), true) && clause.columns.size() <= clause.values.size() + 64) {
            std::string suffix;
            for (auto i = clause.values.size(); i < clause.columns.size(); ++i) suffix += ", NULL";
            if (!at(")")) suffix += ")";
            if (!suffix.empty()) nameCompletionProbe_->oracleMergeTail.emplace(previous().range.end, std::move(suffix));
          }
          expect(")");
        }
        if (derby && at(",")) fail("Derby MERGE INSERT accepts one VALUES tuple");
        if (!clause.columns.empty() &&
            clause.columns.size() != clause.values.size())
          fail("MERGE INSERT column/value counts differ");
      }
      if (nativeOracle) offer({"WHERE"});
      if ((grammar.oracle || openGaussMerge) && eat("WHERE")) {
        CstSpanGuard whereGuard(*this, cst::SyntaxKind::WhereClause, previous().range.begin);
        clause.condition = expression();
        requireScalar(clause.condition);
      }
    } else if (db2 && eat("SIGNAL")) {
      CstSpanGuard sigGuard(*this, cst::SyntaxKind::DialectClause, previous().range.begin);
      clause.action = MergeAction::Signal;
      offer({"SQLSTATE"});
      expect("SQLSTATE");
      offer({"VALUE"});
      eat("VALUE");
      if (current().kind != TokenKind::String)
        fail("Db2 MERGE SIGNAL requires a five-character SQLSTATE literal");
      const auto state = take();
      if (!validDb2MergeSqlState(state.value)) {
        failAt(DiagnosticCode::InvalidQueryShape, state.range, "invalid SQLSTATE for Db2 MERGE SIGNAL");
      }
      auto &signal = clause.db2Signal.emplace(Db2MergeSignal{state.value, state.range, 0});
      offer({"SET MESSAGE_TEXT"});
      if (eat("SET")) {
        offer({"MESSAGE_TEXT"});
        expect("MESSAGE_TEXT");
        expect("=");
        signal.message = expression();
        requireScalar(signal.message);
      }
    } else if (eat("DO")) {
      if (!grammar.postgres)
        fail("MERGE DO NOTHING is only enabled for PostgreSQL");
      expect("NOTHING");
      clause.action = MergeAction::Nothing;
    } else if (db2)
      fail("expected Db2 MERGE UPDATE, DELETE, INSERT or SIGNAL");
    else
      fail("expected MERGE UPDATE, DELETE, INSERT or DO NOTHING");
    if (db2 && context_.options.extension == SqlExtension::None) {
      if (clause.action == MergeAction::Update || clause.action == MergeAction::Delete)
        clause.db2BusinessPortion = db2WritePortion();
      else if (at("FOR") && at("PORTION", 1))
        fail("Db2 MERGE period clauses apply to UPDATE and DELETE actions");
    }
    if (grammar.h2) {
      const bool matchedWrite = clause.match == MergeMatch::Matched &&
          (clause.action == MergeAction::Update || clause.action == MergeAction::Delete);
      if (h2MergeWhere && matchedWrite && !clause.condition) offer({"WHERE"});
      if (at("WHERE")) {
        if (!h2MergeWhere || !matchedWrite)
          fail("H2 MERGE permits an action WHERE only for matched UPDATE or DELETE in Oracle mode",
               DiagnosticCode::UnsupportedSyntax);
        if (clause.condition) fail("use either WHEN MATCHED AND or an action WHERE in H2 Oracle mode");
        take();
        CstSpanGuard whereGuard(*this, cst::SyntaxKind::WhereClause, previous().range.begin);
        clause.condition = expression();
        requireScalar(clause.condition);
      }
    }
    if (grammar.postgres && exhausted[category])
      fail("unreachable MERGE branch follows an unconditional branch",
           DiagnosticCode::InvalidQueryShape);
    if (!clause.condition)
      exhausted[category] = true;
    if (!counts[category]) {
      firstAction[category] = clause.action;
      firstConditional[category] = clause.condition != 0;
    }
    ++counts[category];
    if (grammar.oracle && counts[category] > 1)
      fail("Oracle MERGE accepts one branch of each kind");
    if (grammar.sqlserver) {
      if (counts[category] >
          (clause.match == MergeMatch::NotMatchedTarget ? 1u : 2u))
        fail("too many SQL Server MERGE branches");
      if (counts[category] == 2 && (!firstConditional[category] ||
                                    firstAction[category] == clause.action))
        fail("two SQL Server MERGE branches need an initial predicate and "
             "different UPDATE/DELETE actions");
    }
    if (derby) {
      auto roots = clause.values;
      if (clause.condition) roots.push_back(clause.condition);
      for (const auto &assignment : clause.assignments) roots.push_back(assignment.value);
      while (!roots.empty()) {
        checkStop(context_);
        const auto &value = astExpr(roots.back());
        roots.pop_back();
        if (value.query) {
          failAt(DiagnosticCode::InvalidQueryShape, value.origin,
                          "Derby MERGE WHEN branches do not support subqueries");
        }
        roots.insert(roots.end(), value.operands.begin(), value.operands.end());
      }
    }
    clause.origin.end = previous().range.end;
    s.mergeClauses.push_back(std::move(clause));
    offerBranches(false);
  }
  if (s.mergeClauses.empty())
    fail("MERGE requires at least one WHEN branch");
  if (db2) {
    offer({"ELSE IGNORE"});
    if (eat("ELSE")) {
      const auto begin = previous().range.begin;
      offer({"IGNORE"});
      expect("IGNORE");
      s.mutExt().db2MergeElseIgnore = SourceRange{begin, previous().range.end};
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::ElseClause, *s.ext().db2MergeElseIgnore);
    }
    writeStatementTail(s);
  }
  if (postgresModern && !context_.options.postgresAtLeast(17) && at("RETURNING"))
    fail("MERGE RETURNING requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
  if (nativeOracle) oracleErrorLogging(s);
  const auto oracleReturning = featureStatus(context_.dialect, context_.options, SqlFeature::OracleMergeReturning);
  if (nativeOracle && oracleReturning == FeatureStatus::Available &&
      std::none_of(s.mergeClauses.begin(), s.mergeClauses.end(), [](const auto &branch) { return branch.deleteWhere; }))
    offer({"RETURNING"});
  if (oracleReturning != FeatureStatus::Unavailable && (at("RETURNING") || at("RETURN"))) {
    if (oracleReturning == FeatureStatus::RequiresNewerVersion)
      fail("MERGE RETURNING requires Oracle 23ai or later", DiagnosticCode::UnsupportedVersion);
    if (std::any_of(s.mergeClauses.begin(), s.mergeClauses.end(), [](const auto &branch) { return branch.deleteWhere != 0; }))
      fail("Oracle MERGE RETURNING is unavailable with a DELETE WHERE branch", DiagnosticCode::UnsupportedSyntax);
  }
  if (grammar.sqlserver || postgresModern || oracleReturning == FeatureStatus::Available || firebird) returning(s);
  if (at("OUTPUT") || at("RETURNING"))
    fail("MERGE output clauses require additional pseudo-column/version rules",
         DiagnosticCode::UnsupportedSyntax);
  if (grammar.sqlserver) sqlServerQueryHints(s);
  if (grammar.sqlserver && !at(";"))
    fail("SQL Server MERGE requires a terminating semicolon");
  if (cstRecorder_ && previous().range.end > mergeBegin) {
    cstRecorder_->recordSpan(cst::SyntaxKind::MergeClause,
                             {mergeBegin, previous().range.end});
  }
  return s;
}
} // namespace quesail::sql::compiler
