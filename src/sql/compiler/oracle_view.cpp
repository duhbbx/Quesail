#include "oracle_view.hpp"
#include "parser.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace quesail::sql::compiler {

std::string_view oracleViewActionName(OracleViewAction action) {
  switch (action) {
  case OracleViewAction::Definition: return "CREATE";
  case OracleViewAction::Compile: return "COMPILE";
  case OracleViewAction::ReadOnly: return "READ ONLY";
  case OracleViewAction::ReadWrite: return "READ WRITE";
  case OracleViewAction::ModifyMaterialized: return "ALTER";
  case OracleViewAction::ConsiderFresh: return "CONSIDER FRESH";
  case OracleViewAction::AddKey: return "ADD";
  case OracleViewAction::ModifyReliance: return "MODIFY CONSTRAINT";
  case OracleViewAction::DropNamed: return "DROP CONSTRAINT";
  case OracleViewAction::DropPrimary: return "DROP PRIMARY KEY";
  case OracleViewAction::DropUnique: return "DROP UNIQUE";
  case OracleViewAction::Editionable: return "EDITIONABLE";
  case OracleViewAction::Noneditionable: return "NONEDITIONABLE";
  case OracleViewAction::PreserveTable: return "PRESERVE TABLE";
  }
  return {};
}

std::string_view oracleMaterializedBuildName(OracleMaterializedBuild build) {
  switch (build) {
  case OracleMaterializedBuild::Immediate: return "IMMEDIATE";
  case OracleMaterializedBuild::Deferred: return "DEFERRED";
  case OracleMaterializedBuild::Prebuilt: return "PREBUILT";
  }
  return {};
}

std::string_view oracleMaterializedRefreshName(OracleMaterializedRefresh refresh) {
  switch (refresh) {
  case OracleMaterializedRefresh::Fast: return "FAST";
  case OracleMaterializedRefresh::Complete: return "COMPLETE";
  case OracleMaterializedRefresh::Force: return "FORCE";
  case OracleMaterializedRefresh::Never: return "NEVER";
  }
  return {};
}

std::string_view oracleRefreshTimingName(OracleRefreshTiming timing) {
  switch (timing) {
  case OracleRefreshTiming::Commit: return "COMMIT";
  case OracleRefreshTiming::Demand: return "DEMAND";
  case OracleRefreshTiming::Statement: return "STATEMENT";
  }
  return {};
}

void Parser::offerOracleViewKeywords(std::initializer_list<std::string_view> choices) {
  if (!completionNameAhead()) return;
  for (const auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
  nameCompletionProbe_->keywordPunctuation = true;
}

void Parser::oracleViewHeader(ModelDdl &ddl) {
  offerOracleViewKeywords({"FORCE VIEW", "NOFORCE VIEW"});
  if (context_.options.oracleAtLeast(11)) offerOracleViewKeywords({"EDITIONING VIEW"});
  if (context_.options.oracleAtLeast(12)) offerOracleViewKeywords({"EDITIONABLE VIEW", "NONEDITIONABLE VIEW"});
  if (!at("FORCE") && !at("NOFORCE") && !(at("NO") && at("FORCE", 1)) && !at("EDITIONING") &&
      !at("EDITIONABLE") && !at("NONEDITIONABLE")) return;
  auto view = std::make_shared<ModelOracleView>();
  view->origin.begin = current().range.begin;
  if (eat("FORCE")) view->force = true;
  else if (eat("NOFORCE")) view->force = false;
  else if (eat("NO")) {
    expect("FORCE");
    view->force = false;
  }
  if (view->force) {
    offerOracleViewKeywords({"VIEW"});
    if (context_.options.oracleAtLeast(11)) offerOracleViewKeywords({"EDITIONING VIEW"});
    if (context_.options.oracleAtLeast(12)) offerOracleViewKeywords({"EDITIONABLE VIEW", "NONEDITIONABLE VIEW"});
  }
  if (at("EDITIONABLE") || at("NONEDITIONABLE")) {
    if (!context_.options.oracleAtLeast(12))
      fail("the explicit Oracle view editionability property requires Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
    view->editionable = eat("EDITIONABLE");
    if (!*view->editionable) expect("NONEDITIONABLE");
  }
  offerOracleViewKeywords({"VIEW"});
  if (view->editionable.value_or(true) && context_.options.oracleAtLeast(11))
    offerOracleViewKeywords({"EDITIONING VIEW"});
  if (eat("EDITIONING")) {
    if (!context_.options.oracleAtLeast(11))
      fail("editioning views require Oracle 11g or later", DiagnosticCode::UnsupportedVersion);
    if (view->editionable == false) fail("NONEDITIONABLE cannot modify an editioning view");
    view->editioning = true;
    offerOracleViewKeywords({"VIEW"});
  }
  if (!at("VIEW")) fail("expected VIEW after Oracle view modifiers");
  view->origin.end = previous().range.end;
  if (cstRecorder_ && view->origin.end > view->origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, view->origin);
  ddl.oracleView = std::move(view);
}

bool Parser::oracleMaterializedOptions(ModelDdl &ddl, ModelOracleView &view, bool altering) {
  CstSpanGuard mvOptGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  using Build = OracleMaterializedBuild;
  using Refresh = OracleMaterializedRefresh;
  using Timing = OracleRefreshTiming;
  const bool statementRefresh = !altering && context_.options.oracleAtLeast(12) &&
      !(context_.options.oracleMajor == 12 && context_.options.oracleReleaseUpdate == 1);
  bool sawPhysicalOption = false;
  const auto consumeUsingIndexOptions = [&] {
    ModelDdl scratch;
    scratch.object = ObjectKind::Index;
    for (;;) {
      if (eat("TABLESPACE")) {
        CstSpanGuard tsGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
        (void)namePart();
      } else if (customTableOption(scratch)) {
      } else break;
    }
  };
  const auto consumeRefresh = [&] {
    if (eat("NEVER")) {
      expect("REFRESH");
      view.refresh = Refresh::Never;
      view.refreshClause = true;
      return true;
    }
    if (!eat("REFRESH")) return false;
    const auto begin = current().range.begin;
    view.refreshClause = true;
    offerOracleViewKeywords({"FAST", "COMPLETE", "FORCE", "ON COMMIT", "ON DEMAND"});
    if (statementRefresh) offerOracleViewKeywords({"ON STATEMENT"});
    if (eat("FAST")) view.refresh = Refresh::Fast;
    else if (eat("COMPLETE")) view.refresh = Refresh::Complete;
    else if (eat("FORCE")) view.refresh = Refresh::Force;
    if (eat("ON")) {
      offerOracleViewKeywords({"COMMIT", "DEMAND"});
      if (statementRefresh) offerOracleViewKeywords({"STATEMENT"});
      if (eat("COMMIT")) view.timing = Timing::Commit;
      else if (eat("DEMAND")) view.timing = Timing::Demand;
      else if (!altering && eat("STATEMENT")) {
        if (!statementRefresh)
          fail("ON STATEMENT requires Oracle 12.2 or later", DiagnosticCode::UnsupportedVersion);
        if (view.refresh != Refresh::Fast)
          fail("Oracle refresh ON STATEMENT requires the FAST method", DiagnosticCode::InvalidQueryShape);
        view.timing = Timing::Statement;
      } else fail(altering ? "expected COMMIT or DEMAND" : "expected COMMIT, DEMAND or STATEMENT");
    }
    if (!altering) {
      offerOracleViewKeywords({"WITH PRIMARY KEY", "WITH ROWID"});
      if (eat("WITH")) {
        offerOracleViewKeywords({"PRIMARY KEY", "ROWID"});
        if (eat("PRIMARY")) {
          expect("KEY");
          view.refreshIdentity = OracleMaterializedIdentity::PrimaryKey;
        } else {
          expect("ROWID");
          view.refreshIdentity = OracleMaterializedIdentity::RowId;
        }
      }
    }
    if (begin == current().range.begin)
      fail("REFRESH requires a method, timing or refresh identity");
    return true;
  };
  const auto consumeQueryRewrite = [&] {
    if (!at("ENABLE") && !at("DISABLE")) return false;
    view.queryRewrite = eat("ENABLE");
    if (!*view.queryRewrite) expect("DISABLE");
    offerOracleViewKeywords({"QUERY REWRITE"});
    expect("QUERY");
    expect("REWRITE");
    return true;
  };
  if (!altering) {
    offerOracleViewKeywords({"ON PREBUILT TABLE", "TABLESPACE", "BUILD IMMEDIATE", "BUILD DEFERRED",
                             "STORAGE", "USING INDEX", "USING NO INDEX", "REFRESH", "NEVER REFRESH",
                             "ENABLE QUERY REWRITE", "DISABLE QUERY REWRITE", "AS"});
    for (;;) {
      if (!view.build && !view.tablespace && at("ON")) {
        take();
        offerOracleViewKeywords({"PREBUILT TABLE"});
        expect("PREBUILT");
        expect("TABLE");
        view.build = Build::Prebuilt;
        offerOracleViewKeywords({"WITH REDUCED PRECISION", "WITHOUT REDUCED PRECISION"});
        if (at("WITH") || at("WITHOUT")) {
          view.reducedPrecision = eat("WITH");
          if (!*view.reducedPrecision) expect("WITHOUT");
          expect("REDUCED");
          expect("PRECISION");
        }
      } else if (!view.tablespace && view.build != Build::Prebuilt && eat("TABLESPACE")) {
        CstSpanGuard tsGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
        view.tablespace = canon(namePart());
      } else if (!view.build && view.build != Build::Prebuilt && eat("BUILD")) {
        offerOracleViewKeywords({"IMMEDIATE", "DEFERRED"});
        if (eat("IMMEDIATE")) view.build = Build::Immediate;
        else {
          expect("DEFERRED");
          view.build = Build::Deferred;
        }
      } else if (!view.usingIndex && eat("USING")) {
        offerOracleViewKeywords({"INDEX", "NO INDEX"});
        view.usingIndex = !eat("NO");
        expect("INDEX");
        if (*view.usingIndex) consumeUsingIndexOptions();
      } else if (!view.refreshClause && (at("NEVER") || at("REFRESH"))) {
        consumeRefresh();
      } else if (!view.queryRewrite && (at("ENABLE") || at("DISABLE"))) {
        consumeQueryRewrite();
      } else if (customTableOption(ddl)) {
        sawPhysicalOption = true;
      } else {
        break;
      }
    }
    return sawPhysicalOption;
  }
  offerOracleViewKeywords({"REFRESH", "NEVER REFRESH", "ENABLE QUERY REWRITE",
                           "DISABLE QUERY REWRITE", "STORAGE"});
  for (;;) {
    if (!view.refreshClause && (at("NEVER") || at("REFRESH"))) {
      consumeRefresh();
    } else if (!view.queryRewrite && (at("ENABLE") || at("DISABLE"))) {
      consumeQueryRewrite();
    } else if (customTableOption(ddl)) {
      sawPhysicalOption = true;
    } else {
      break;
    }
  }
  return sawPhysicalOption;
}

void Parser::oracleViewFields(const ModelDdl &ddl, std::vector<NamePart> &columns, const QualifiedName *parent) {
  expect("(");
  do {
    syntaxNode();
    if (columns.size() >= context_.options.limits.columnsPerQuery)
      fail("too many columns in Oracle view key", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) {
      auto &probe = *nameCompletionProbe_;
      if (parent || ddl.columns.empty()) {
        if (parent) noteTableColumn(*parent);
        else if (!ddl.name.empty()) {
          probe.kind = NameCompletionKind::TableColumn;
          probe.columnTable = ddl.name;
          probe.columnAlias = ddl.name.back();
        }
        if (probe.columnTable.size() == 1 && ddl.name.size() == 2)
          probe.columnTable.insert(probe.columnTable.begin(), ddl.name.front());
      } else {
        probe.oracleViewAliases = ddl.columns;
      }
      for (const auto &prior : columns) probe.oracleViewKeyColumns.push_back(canon(prior));
    }
    columns.push_back(namePart());
  } while (eat(","));
  expect(")");
}

// Unlike a table constraint, a view key must be disabled. Keep it out
// of the physical constraints used for nullability, FDs and write plans.
void Parser::oracleViewKey(const ModelDdl &ddl, ModelOracleView &view, std::optional<NamePart> inlineAlias) {
  syntaxNode();
  auto &key = view.keys.emplace_back();
  key.origin.begin = current().range.begin;
  key.aliasesBefore = ddl.columns.size();
  key.inlineColumn = inlineAlias.has_value();
  if (eat("CONSTRAINT")) {
    const auto name = namePart();
    key.name = canon(name);
    key.nameOrigin = name.range;
    offerOracleViewKeywords({"PRIMARY KEY", "UNIQUE"});
    if (inlineAlias) offerOracleViewKeywords({"REFERENCES"});
    else offerOracleViewKeywords({"FOREIGN KEY"});
  }
  if (eat("PRIMARY")) {
    offerOracleViewKeywords({"KEY"});
    expect("KEY");
    key.kind = ConstraintKind::PrimaryKey;
  } else if (eat("UNIQUE")) {
    key.kind = ConstraintKind::Unique;
  } else if (!inlineAlias && eat("FOREIGN")) {
    offerOracleViewKeywords({"KEY"});
    expect("KEY");
    key.kind = ConstraintKind::ForeignKey;
  } else if (inlineAlias && at("REFERENCES")) {
    key.kind = ConstraintKind::ForeignKey;
  } else {
    fail("an Oracle view accepts only PRIMARY KEY, UNIQUE and REFERENCES constraints");
  }
  if (inlineAlias) {
    key.columns.push_back(canon(*inlineAlias));
    key.columnOrigins.push_back(inlineAlias->range);
  } else {
    std::vector<NamePart> cols;
    oracleViewFields(ddl, cols);
    for (const auto &col : cols) {
      key.columns.push_back(canon(col));
      key.columnOrigins.push_back(col.range);
    }
  }
  if (key.kind == ConstraintKind::ForeignKey) {
    offerOracleViewKeywords({"REFERENCES"});
    expect("REFERENCES");
    const auto ref = referencedName(NameCompletionKind::Relation);
    key.referencedTable = canon(ref);
    if (key.referencedTable.size() > 2) fail("Oracle REFERENCES expects [schema.]table or view");
    if (at("(")) {
      std::vector<NamePart> refCols;
      oracleViewFields(ddl, refCols, &ref);
      for (const auto &col : refCols) {
        key.referencedColumns.push_back(canon(col));
        key.referencedColumnOrigins.push_back(col.range);
      }
    }
    if (!key.referencedColumns.empty() && key.referencedColumns.size() != key.columns.size())
      fail("Oracle view foreign key column counts differ", DiagnosticCode::InvalidQueryShape);
  }
  offerOracleViewKeywords({"RELY DISABLE", "NORELY DISABLE", "DISABLE"});
  if (at("RELY") || at("NORELY")) {
    key.rely = eat("RELY");
    if (!*key.rely) expect("NORELY");
    offerOracleViewKeywords({"DISABLE"});
  }
  expect("DISABLE");
  offerOracleViewKeywords({"NOVALIDATE"});
  key.explicitNovalidate = eat("NOVALIDATE");
  key.origin.end = previous().range.end;
  if (cstRecorder_ && key.origin.end > key.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::ConstraintDef, key.origin);
}

void Parser::oracleViewColumns(ModelDdl &ddl, ModelOracleView &view) {
  CstSpanGuard colListGuard(*this, cst::SyntaxKind::ColumnDefList, current().range.begin);
  expect("(");
  do {
    checkStop(context_);
    if (!ddl.columns.empty())
      offerOracleViewKeywords({"CONSTRAINT", "PRIMARY KEY", "UNIQUE", "FOREIGN KEY"});
    if (constraintStart()) {
      if (ddl.columns.empty()) fail("expected an Oracle view column alias before its keys");
      oracleViewKey(ddl, view);
      continue;
    }
    syntaxNode();
    if (ddl.columns.size() >= context_.options.limits.columnsPerQuery)
      fail("too many Oracle view columns", DiagnosticCode::ResourceLimit);
    const auto alias = namePart();
    ddl.columns.push_back(canon(alias));
    ddl.parseOrigins.ensure().columns.push_back(alias.range);
    if (context_.options.oracleAtLeast(12)) offerOracleViewKeywords({"VISIBLE", "INVISIBLE"});
    if (at("VISIBLE") || at("INVISIBLE"))
      view.visibility.emplace_back(ddl.columns.size() - 1, columnVisibility());
    do {
      offerOracleViewKeywords({"CONSTRAINT", "PRIMARY KEY", "UNIQUE", "REFERENCES"});
      if (!constraintStart()) break;
      oracleViewKey(ddl, view, alias);
    } while (true);
  } while (eat(","));
  expect(")");
}

void Parser::oracleViewDefinition(ModelStatement &statement, ModelDdl &ddl) {
  if (ddl.name.size() > 2) fail("Oracle view names permit at most a schema qualifier");
  auto view = ddl.oracleView ? std::make_shared<ModelOracleView>(*ddl.oracleView)
                             : std::make_shared<ModelOracleView>();
  if (!ddl.oracleView) view->origin.begin = current().range.begin;
  const bool materialized = ddl.object == ObjectKind::MaterializedView;
  if (at("(")) {
    if (materialized) {
      std::vector<NamePart> cols;
      columnList(cols);
      auto &origins = ddl.parseOrigins.ensure().columns;
      for (const auto &col : cols) {
        ddl.columns.push_back(canon(col));
        origins.push_back(col.range);
      }
    } else oracleViewColumns(ddl, *view);
  }
  if (materialized) {
    (void)oracleMaterializedOptions(ddl, *view, false);
  } else if (!view->editioning) {
    if (context_.options.oracleAtLeast(12)) offerOracleViewKeywords({"BEQUEATH"});
    if (eat("BEQUEATH")) {
      CstSpanGuard beqGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      if (!context_.options.oracleAtLeast(12))
        fail("BEQUEATH requires Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
      offerOracleViewKeywords({"CURRENT_USER", "DEFINER"});
      view->bequeathCurrentUser = eat("CURRENT_USER");
      if (!*view->bequeathCurrentUser) expect("DEFINER");
    }
  }
  offerOracleViewKeywords({"AS"});
  expect("AS");
  offerOracleViewKeywords({"SELECT", "WITH"});
  auto query = select(false, true);
  if (view->editioning) {
    if (query.tables.size() != 1 || !query.ctes.empty() || query.distinct || query.setOperation ||
        query.where || query.having || query.hierarchy || !query.groupBy.empty() || !query.groupingSets.empty() ||
        !query.orderBy.empty() || query.limitSyntax != LimitSyntax::None || !query.rowLocks.empty())
      fail("an Oracle editioning view must select directly from one table without filtering or grouping",
           DiagnosticCode::InvalidQueryShape);
    const auto &table = query.tables.front();
    if (table.name.empty() || table.query || table.sampling || table.oracleFlashback ||
        !table.partitionSelection.empty() || table.pivot || table.unpivot || table.rowMatch)
      fail("an Oracle editioning view requires one unmodified base table", DiagnosticCode::InvalidQueryShape);
    std::set<std::string> columns;
    for (const auto &item : query.projections) {
      checkStop(context_);
      const auto &expr = astExpr(item.expression);
      if (expr.kind == ExprKind::Star && query.projections.size() == 1) continue;
      if (expr.kind != ExprKind::Name || expr.name.empty()) {
        context_.report(DiagnosticCode::InvalidQueryShape, expr.origin, "editioning view columns must directly reference base columns");
        throw ParseFailure{};
      }
      const auto last = expr.name.size() - 1;
      if (!columns.insert(canonicalIdentifier(context_.dialect, expr.name[last],
                                              last < expr.nameQuoted.size() && expr.nameQuoted[last])).second) {
        context_.report(DiagnosticCode::InvalidQueryShape, expr.nameRange(last), "duplicate base column in an editioning view");
        throw ParseFailure{};
      }
    }
  }
  statement.source = storeQuery(std::move(query));
  if (!materialized) {
    offerOracleViewKeywords({"WITH READ ONLY"});
    if (!view->editioning) offerOracleViewKeywords({"WITH CHECK OPTION"});
    if (eat("WITH")) {
      CstSpanGuard resGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      offerOracleViewKeywords({"READ ONLY"});
      if (!view->editioning) offerOracleViewKeywords({"CHECK OPTION"});
      if (eat("READ")) {
        expect("ONLY");
        view->restriction = OracleViewRestriction::ReadOnly;
      } else if (!view->editioning) {
        expect("CHECK");
        expect("OPTION");
        view->restriction = OracleViewRestriction::CheckOption;
        ddl.viewCheck = "DEFAULT";
      } else fail("editioning views only accept WITH READ ONLY");
      offerOracleViewKeywords({"CONSTRAINT"});
      if (eat("CONSTRAINT")) view->constraint = canon(namePart());
    }
  }
  view->origin.end = previous().range.end;
  if (ddl.oracleView || !view->keys.empty() || !view->visibility.empty() || view->bequeathCurrentUser || view->constraint ||
      view->restriction == OracleViewRestriction::ReadOnly ||
      view->build || view->tablespace || view->usingIndex || view->refreshClause || view->queryRewrite)
    ddl.oracleView = std::move(view);
}

void Parser::oracleAlterView(ModelDdl &ddl) {
  if (ddl.name.size() > 2) fail("Oracle view names permit at most a schema qualifier");
  auto view = std::make_shared<ModelOracleView>();
  view->origin.begin = current().range.begin;
  CstSpanGuard viewGuard(*this, cst::SyntaxKind::ViewClause, view->origin.begin);
  CstSpanGuard actionGuard(*this, cst::SyntaxKind::AlterAction, view->origin.begin);
  offerOracleViewKeywords({"COMPILE"});
  const bool materialized = ddl.object == ObjectKind::MaterializedView;
  if (materialized) {
    if (ddl.ifExists && context_.options.oracleMajor == 23 && context_.options.oracleReleaseUpdate == 26)
      fail("Oracle 23.26 rejects IF EXISTS on ALTER MATERIALIZED VIEW", DiagnosticCode::UnsupportedVersion);
    offerOracleViewKeywords({"CONSIDER FRESH"});
  } else {
    offerOracleViewKeywords({"RECOMPILE", "READ ONLY", "READ WRITE", "ADD CONSTRAINT",
                             "MODIFY CONSTRAINT", "DROP CONSTRAINT", "DROP PRIMARY KEY", "DROP UNIQUE"});
    if (context_.options.oracleAtLeast(12)) offerOracleViewKeywords({"EDITIONABLE", "NONEDITIONABLE"});
  }
  const auto constraintName = [&] {
    if (completionNameAhead())
      nameCompletionProbe_->oracleViewConstraintTarget = ddl.name;
    view->constraint = canon(namePart());
  };
  if (eat("COMPILE") || (!materialized && eat("RECOMPILE"))) {
    view->action = OracleViewAction::Compile;
  } else if (!materialized && eat("ADD")) {
    view->action = OracleViewAction::AddKey;
    offerOracleViewKeywords({"CONSTRAINT", "PRIMARY KEY", "FOREIGN KEY", "UNIQUE"});
    oracleViewKey(ddl, *view);
  } else if (!materialized && eat("MODIFY")) {
    view->action = OracleViewAction::ModifyReliance;
    offerOracleViewKeywords({"CONSTRAINT"});
    expect("CONSTRAINT");
    constraintName();
    offerOracleViewKeywords({"RELY", "NORELY"});
    view->alteredReliance = eat("RELY");
    if (!*view->alteredReliance) expect("NORELY");
  } else if (!materialized && eat("DROP")) {
    offerOracleViewKeywords({"CONSTRAINT", "PRIMARY KEY", "UNIQUE"});
    if (eat("CONSTRAINT")) {
      view->action = OracleViewAction::DropNamed;
      constraintName();
    } else if (eat("PRIMARY")) {
      view->action = OracleViewAction::DropPrimary;
      offerOracleViewKeywords({"KEY"});
      expect("KEY");
    } else {
      expect("UNIQUE");
      view->action = OracleViewAction::DropUnique;
      std::vector<NamePart> cols;
      oracleViewFields(ddl, cols);
      for (const auto &col : cols) {
        view->uniqueColumns.push_back(canon(col));
        view->uniqueColumnOrigins.push_back(col.range);
      }
    }
  } else if (!materialized && (at("EDITIONABLE") || at("NONEDITIONABLE"))) {
    if (!context_.options.oracleAtLeast(12))
      fail("the explicit Oracle view editionability property requires Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
    if (eat("EDITIONABLE")) view->action = OracleViewAction::Editionable;
    else {
      expect("NONEDITIONABLE");
      view->action = OracleViewAction::Noneditionable;
    }
  } else if (!materialized && eat("READ")) {
    offerOracleViewKeywords({"ONLY", "WRITE"});
    if (eat("ONLY")) view->action = OracleViewAction::ReadOnly;
    else {
      expect("WRITE");
      view->action = OracleViewAction::ReadWrite;
    }
  } else if (materialized) {
    if (eat("CONSIDER")) {
      expect("FRESH");
      view->action = OracleViewAction::ConsiderFresh;
    } else {
      view->action = OracleViewAction::ModifyMaterialized;
      const bool sawPhysicalOption = oracleMaterializedOptions(ddl, *view, true);
      if (!view->refreshClause && !view->queryRewrite && !sawPhysicalOption)
        fail("expected Oracle materialized view maintenance options", DiagnosticCode::UnsupportedSyntax);
    }
  } else fail("expected an Oracle view maintenance operation", DiagnosticCode::UnsupportedSyntax);
  view->origin.end = previous().range.end;
  ddl.oracleView = std::move(view);
}

void retainOracleViewBindingDiagnostics(Compilation &c, ModelDdl &ddl, std::size_t first) {
  if (!ddl.oracleView || ddl.oracleView->force != true || first == c.diagnostics.size()) return;
  // A FORCE view with constraints must still resolve its base objects.
  // Editioning views additionally require an existing base table.
  if (!ddl.oracleView->keys.empty() || ddl.oracleView->editioning || ddl.oracleView->restriction) return;
  const auto runtimeFailure = [](DiagnosticCode code) {
    switch (code) {
    case DiagnosticCode::UnknownTable:
    case DiagnosticCode::UnknownColumn:
    case DiagnosticCode::AmbiguousColumn:
    case DiagnosticCode::UnknownRoutine:
    case DiagnosticCode::RoutineArgumentCount:
    case DiagnosticCode::RoutineArgumentName: return true;
    default: return false;
    }
  };
  auto view = std::make_shared<ModelOracleView>(*ddl.oracleView);
  auto output = c.diagnostics.begin() + first;
  for (auto input = output; input != c.diagnostics.end(); ++input) {
    if (runtimeFailure(input->code)) view->deferredDiagnostics.push_back(std::move(*input));
    else {
      if (input != output) *output = std::move(*input);
      ++output;
    }
  }
  c.diagnostics.erase(output, c.diagnostics.end());
  ddl.oracleView = std::move(view);
}

namespace {
using ViewConstraints = std::vector<OracleConstraintDefinition>;

OracleConstraintDefinition viewConstraint(const BasicOracleViewKey<std::string> &key) {
  return {key.name, key.kind, key.columns, false, key.rely, false};
}
} // namespace

void rememberOracleViewConstraints(TableDefinition &table, const ModelDdl &ddl) {
  const auto &view = ddl.oracleView;
  auto known = std::make_shared<ViewConstraints>();
  if (view) {
    for (const auto &key : view->keys) known->push_back(viewConstraint(key));
    if (view->restriction)
      known->push_back({view->constraint, ConstraintKind::Check, {}, false, {},
                        view->restriction == OracleViewRestriction::ReadOnly});
  }
  // An unnamed CHECK OPTION can be represented entirely by the
  // portable view node, without any Oracle-specific clauses.
  if (!ddl.viewCheck.empty() && (!view || !view->restriction))
    known->push_back({{}, ConstraintKind::Check, {}, false, {}, false});
  table.oracleViewConstraintsComplete = true;
  if (known->empty()) table.oracleConstraints.reset();
  else table.oracleConstraints = std::move(known);
  table.oracleViewEditionable = view ? view->editionable : std::nullopt;
}

std::optional<Diagnostic> alterOracleViewConstraints(TableDefinition &table, const ModelOracleView &view) {
  using Action = OracleViewAction;
  if (view.action == Action::Editionable || view.action == Action::Noneditionable) {
    table.oracleViewEditionable = view.action == Action::Editionable;
    return {};
  }
  const auto invalid = [&](std::string message) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, view.origin, std::move(message)};
  };
  ViewConstraints known = table.oracleConstraints ? *table.oracleConstraints : ViewConstraints{};
  if (view.action == Action::AddKey) {
    if (view.keys.size() != 1) return invalid("ALTER VIEW ADD requires one constraint");
    const auto &key = view.keys.front();
    for (const auto &other : known) {
      if (key.name && key.name == other.name) return invalid("duplicate Oracle view constraint: " + *key.name);
      if (key.kind == ConstraintKind::PrimaryKey && other.kind == key.kind)
        return invalid("multiple primary keys on an Oracle view");
    }
    known.push_back(viewConstraint(key));
  } else {
    bool unknownName = false;
    const bool named = view.action == Action::DropNamed || view.action == Action::ModifyReliance;
    const auto match = std::find_if(known.begin(), known.end(), [&](const auto &item) {
      if (named) {
        if (!item.name) unknownName = true;
        return item.name && item.name == view.constraint;
      }
      if (view.action == Action::DropPrimary) return item.kind == ConstraintKind::PrimaryKey;
      return view.action == Action::DropUnique && item.kind == ConstraintKind::Unique && item.columns == view.uniqueColumns;
    });
    if (match == known.end()) {
      if (table.oracleViewConstraintsComplete && !unknownName)
        return invalid("constraint not found on Oracle view");
      // A generated name may designate any unnamed constraint. Avoid
      // retaining facts about a key which may just have been dropped.
      if (unknownName && view.action == Action::DropNamed) {
        known.erase(std::remove_if(known.begin(), known.end(), [&](const auto &item) {
          if (item.name) return false;
          if (item.readOnly) table.oracleViewReadOnly.reset();
          return true;
        }), known.end());
        table.oracleViewConstraintsComplete = false;
      }
    } else if (view.action == Action::ModifyReliance) {
      match->rely = view.alteredReliance;
    } else {
      if (match->readOnly) table.oracleViewReadOnly = false;
      known.erase(match);
    }
  }
  table.oracleConstraints = known.empty() ? nullptr : std::make_shared<const ViewConstraints>(std::move(known));
  return {};
}

void validateOracleViewKeys(Compilation &c, const ModelDdl &ddl,
                            const NameResolutionContext &names, const CatalogSnapshot *catalog,
                            const TableDefinition *existing) {
  std::set<std::string_view> aliases, constraints;
  if (existing && existing->complete && ddl.oracleView &&
      (!ddl.oracleView->keys.empty() || !ddl.oracleView->uniqueColumns.empty())) {
    for (const auto &column : existing->columns) {
      checkStop(c);
      aliases.insert(column.name);
    }
  }
  for (std::size_t i = 0; i < ddl.columns.size(); ++i) {
    checkStop(c);
    const auto &alias = ddl.columns[i];
    const auto range = ddl.parseOrigins && i < ddl.parseOrigins->columns.size()
        ? ddl.parseOrigins->columns[i] : ddl.nameOrigin;
    if (!aliases.insert(alias).second)
      c.report(DiagnosticCode::DuplicateAlias, range, "duplicate Oracle view alias: " + alias);
  }
  if (!ddl.oracleView) return;
  const auto &view = *ddl.oracleView;
  const bool complete = view.action == OracleViewAction::Definition || (existing && existing->complete);
  std::set<std::string_view> dropped;
  for (std::size_t i = 0; i < view.uniqueColumns.size(); ++i) {
    const auto &field = view.uniqueColumns[i];
    const auto range = i < view.uniqueColumnOrigins.size() ? view.uniqueColumnOrigins[i] : view.origin;
    if (!dropped.insert(field).second)
      c.report(DiagnosticCode::InvalidQueryShape, range, "repeated Oracle UNIQUE column: " + field);
    else if (complete && !aliases.count(field))
      c.report(DiagnosticCode::UnknownColumn, range, "unknown Oracle view column: " + field);
  }
  std::size_t hidden = 0;
  for (const auto &column : view.visibility) hidden += !column.second.visible;
  if (hidden && hidden == ddl.columns.size())
    c.report(DiagnosticCode::InvalidQueryShape, view.visibility.back().second.origin,
             "an Oracle view must expose a visible column");
  if (view.constraint) constraints.insert(*view.constraint);
  bool primary = false;
  // Resolve each parent once. The pending set only holds columns explicitly
  // named in this statement, even for a very wide referenced relation.
  std::map<std::vector<std::string>, std::vector<std::size_t>> parents;
  for (std::size_t index = 0; index < view.keys.size(); ++index) {
    checkStop(c);
    const auto &key = view.keys[index];
    if (key.name && !constraints.insert(*key.name).second)
      c.report(DiagnosticCode::InvalidQueryShape, key.nameOrigin.end ? key.nameOrigin : key.origin,
               "duplicate Oracle view constraint: " + *key.name);
    if (key.kind == ConstraintKind::PrimaryKey) {
      if (primary) c.report(DiagnosticCode::InvalidQueryShape, key.origin, "multiple primary keys on an Oracle view");
      primary = true;
    }
    std::set<std::string_view> used;
    for (std::size_t i = 0; i < key.columns.size(); ++i) {
      const auto &field = key.columns[i];
      const auto range = i < key.columnOrigins.size() ? key.columnOrigins[i] : key.origin;
      if (!used.insert(field).second)
        c.report(DiagnosticCode::InvalidQueryShape, range, "repeated Oracle view key column: " + field);
      else if (complete && !aliases.count(field))
        c.report(DiagnosticCode::UnknownColumn, range, "unknown Oracle view key column: " + field);
    }
    if (key.referencedTable.empty()) continue;
    used.clear();
    const auto &target = key.referencedTable;
    const bool self = !ddl.name.empty() && target.back() == ddl.name.back() &&
                      (target.size() == 1 || target.front() == names.schema);
    for (std::size_t i = 0; i < key.referencedColumns.size(); ++i) {
      const auto &field = key.referencedColumns[i];
      const auto range = i < key.referencedColumnOrigins.size() ? key.referencedColumnOrigins[i] : key.origin;
      if (!used.insert(field).second)
        c.report(DiagnosticCode::InvalidQueryShape, range, "repeated referenced column: " + field);
      else if (self && complete && !aliases.count(field))
        c.report(DiagnosticCode::UnknownColumn, range, "unknown referenced view column: " + field);
    }
    if (!self) parents[target].push_back(index);
  }
  if (!catalog || !catalog->current()) return;
  for (const auto &[target, keys] : parents) {
    checkStop(c);
    const auto table = catalog->findTable(names, target);
    if (!table) {
      if (catalog->tableLookupComplete(names, target) && !catalog->findOracleSynonym(names, target))
        c.report(DiagnosticCode::UnknownTable, view.keys[keys.front()].origin,
                 "unknown referenced table or view: " + target.back());
      continue;
    }
    if (!table->complete) continue;
    if (table->primaryKeyKnown && !table->primaryKey.empty()) {
      for (const auto index : keys) {
        const auto &key = view.keys[index];
        if (key.referencedColumns.empty() && key.columns.size() != table->primaryKey.size())
          c.report(DiagnosticCode::InvalidQueryShape, key.origin,
                   "Oracle view foreign key width differs from the referenced primary key");
      }
    }
    std::map<std::string_view, SourceRange> missing;
    for (const auto index : keys) {
      const auto &key = view.keys[index];
      const auto &fields = key.referencedColumns;
      for (std::size_t i = 0; i < fields.size(); ++i)
        missing.emplace(fields[i], i < key.referencedColumnOrigins.size() ? key.referencedColumnOrigins[i] : key.origin);
    }
    for (const auto &column : table->columns) {
      if (missing.empty()) break;
      checkStop(c);
      missing.erase(column.name);
    }
    for (const auto &[field, range] : missing)
      c.report(DiagnosticCode::UnknownColumn, range, "unknown referenced column: " + std::string(field));
  }
}

void validateOracleViewSource(Compilation &c, const ModelDdl &ddl, const ModelStatement &source) {
  if (!ddl.oracleView || !ddl.oracleView->editioning || source.tables.empty()) return;
  const auto &base = source.tables.front();
  if (base.oracleSynonym != OracleSynonymResolution::None ||
      (base.definition && base.definition->kindKnown && base.definition->kind != ObjectKind::Table))
    c.report(DiagnosticCode::InvalidQueryShape, base.sourceNameOrigin,
             "an Oracle editioning view requires a base table");
  if (ddl.name.size() == 2 && base.name.size() == 2 && ddl.name.front() != base.name.front())
    c.report(DiagnosticCode::InvalidQueryShape, base.sourceNameOrigin,
             "an Oracle editioning view and its base table must have the same owner");
  else if (ddl.name.size() == 1 && base.name.size() == 2 && !source.context.schema.empty() &&
           source.context.schema != base.name.front())
    c.report(DiagnosticCode::InvalidQueryShape, base.sourceNameOrigin,
             "an Oracle editioning view and its base table must have the same owner");
}

void validateOracleViewWrite(Compilation &c, const ModelStatement &statement) {
  if (!statement.target || !statement.target->definition) return;
  const auto kind = statement.kind;
  if (kind != StatementKind::Insert && kind != StatementKind::Update &&
      kind != StatementKind::Delete && kind != StatementKind::Merge) return;
  if (statement.target->definition->oracleViewReadOnly == true)
    c.report(DiagnosticCode::InvalidQueryShape, statement.target->sourceNameOrigin,
             "an Oracle read-only view cannot be changed with DML");
}

} // namespace quesail::sql::compiler
