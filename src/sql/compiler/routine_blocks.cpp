#include "routine_internal.hpp"

namespace quesail::sql::compiler::routine_detail {

void RoutineParser::numericFor(ProceduralAstNode &n) {
    n.kind = ProceduralKind::NumericFor;
    const bool oracle = lexed.dialect == Dialect::Oracle;
    const auto extended = oracle ? featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleExtendedIterators)
                                 : FeatureStatus::Unavailable;
    const auto requireExtended = [&](SourceRange origin) {
      if (extended == FeatureStatus::RequiresNewerVersion)
        failAt(origin, "extended Oracle FOR iterators require Oracle Database 21c or later",
               DiagnosticCode::UnsupportedVersion);
      if (extended != FeatureStatus::Available)
        failAt(origin, "extended FOR iterators are unavailable in this product profile",
               DiagnosticCode::UnsupportedSyntax);
      if (!n.oracleExtendedIterator) n.oracleExtendedIterator = origin;
    };
    const auto readIterand = [&](bool &explicitType) {
      ProceduralSymbol iterand;
      iterand.kind = SymbolKind::LoopIndex;
      iterand.origin = token().range;
      iterand.name = name();
      iterand.type.name = {oracle ? "PLS_INTEGER" : mariaOracle() ? "BIGINT" : "integer"};
      iterand.type.origin = iterand.origin;
      if (oracle) {
        if (extended == FeatureStatus::Available) completionKeywords({"MUTABLE", "IMMUTABLE", "IN"});
        if (is("MUTABLE") || is("IMMUTABLE")) {
          const auto modifier = take();
          requireExtended(modifier.range);
          iterand.oracleIterandMutable = asciiUpper(modifier.value) == "MUTABLE";
        }
        if (!is("IN") && !is(",") && token().kind != TokenKind::End) {
          requireExtended(token().range);
          iterand.type = type(iterand.typeSource, TypeUse::Declaration, &iterand.typeCursor, &iterand.typeSourceFields);
          iterand.record = recordType(iterand.type, iterand.typeSource);
          resolveOracleVariableType(iterand);
          explicitType = true;
        }
      }
      return iterand;
    };
    auto index = readIterand(n.explicitIterandType);
    std::optional<ProceduralSymbol> second;
    if (oracle && eat(",")) {
      requireExtended(tokens[at - 1].range);
      n.secondaryIterand.emplace();
      second = readIterand(n.secondaryIterand->explicitType);
      if (!n.secondaryIterand->explicitType) second->type.name.clear();
    }
    need("IN");
    const auto collectionKind = [&](std::size_t ahead) -> std::optional<ForIterationKind> {
      if (!oracle || !is("OF", ahead + 1)) return {};
      if (is("VALUES", ahead)) return ForIterationKind::Values;
      if (is("INDICES", ahead)) return ForIterationKind::Indices;
      if (is("PAIRS", ahead)) return ForIterationKind::Pairs;
      return {};
    };
    if (!n.explicitIterandType && collectionKind(is("REVERSE") ? 1 : 0)) index.type.name.clear();
    const auto declareIndex = [&] {
      n.scope = enter();
      out.ast.scopes[scope].label = n.loopLabel;
      n.target = declare(std::move(index));
      if (second) n.secondaryIterand->symbol = declare(std::move(*second));
    };
    // Oracle binds the index in its own range. Releases before 21c reject
    // references there, whereas extended iterators may read the current value.
    // PostgreSQL range bounds are evaluated in the outer scope.
    if (oracle && lexed.options.extension == SqlExtension::None) declareIndex();
    using Words = std::initializer_list<const char *>;
    const auto expressionNode = [&](ProceduralKind kind, const std::set<std::string> &ends, Words tails = {}) {
      ProceduralAstNode expression;
      expression.kind = kind;
      expression.scope = scope;
      expression.origin = expression.expression = expressionUntil(ends, false, tails);
      if (expression.expression.begin == expression.expression.end && !completionRecovery)
        fail("expected a FOR iteration expression");
      if (kind == ProceduralKind::RangeStep || kind == ProceduralKind::RangeBound)
        expression.target = n.target;
      if (completionSite && kind == ProceduralKind::RangeBound && n.target &&
          extended == FeatureStatus::RequiresNewerVersion &&
          completionSite->offset >= expression.expression.begin && completionSite->offset < expression.expression.end)
        completionSite->unreadableIterationIndex = n.target;
      return node(std::move(expression));
    };
    const std::set<std::string> lowerEnd{"..", "BY", "WHILE", "WHEN", ",", "LOOP", ";"};
    const std::set<std::string> upperEnd{"BY", "WHILE", "WHEN", ",", "LOOP", ";"};
    const std::set<std::string> stepEnd{"WHILE", "WHEN", ",", "LOOP", ";"};
    const auto cursorCompletion = [&](bool collection, bool indices) {
      if (!completionSite || extended != FeatureStatus::Available) return;
      const bool knownType = n.explicitIterandType || (n.secondaryIterand && n.secondaryIterand->explicitType) ||
          !n.iterationControls.empty();
      if (atCompletionSite() || (is("(") && token(1).range.begin == completionSite->offset) ||
          (is(".", 1) && token(2).range.begin == completionSite->offset)) {
        completionSite->oracleIterationRefCursor = knownType && !indices;
        completionSite->oracleCollectionIterationCursor = collection;
      }
      if (knownType && !indices && is("(") && token(1).range.begin == completionSite->offset)
        completionSite->oracleDynamicIteratorStart = true;
    };
    const auto cursorSource = [&](ForIterationControl &control, SourceRange reverse) {
      requireExtended(token().range);
      if (control.reverse)
        failAt(reverse, "REVERSE cannot be used with an Oracle query or cursor source",
               DiagnosticCode::InvalidQueryShape);
      ProceduralAstNode query;
      query.kind = ProceduralKind::QueryForSource;
      query.scope = query.loopBodyScope = scope;
      using Source = OracleCursorIterationKind;
      const auto ref = oracleIterationRefCursorAhead(at);
      const bool dynamic = oracleDynamicIterationAhead();
      const bool parens = is("(");
      const auto kind = dynamic ? Source::DynamicQuery : ref ? Source::RefCursor :
          parens ? Source::Query : Source::ExplicitCursor;
      const auto cursorType = ref ? out.ast.symbols.at(ref).oracleRefCursorType : 0;
      const auto *cursor = cursorType ? &out.ast.oracleRefCursorTypes.at(out.ast.oracleRefCursorTypes.at(cursorType).shape) : nullptr;
      const bool strongRef = cursor && cursor->result;
      const bool runtimeRow = dynamic || (ref && !strongRef);
      const bool pair = control.kind == ForIterationKind::Pairs;
      const bool indices = control.kind == ForIterationKind::Indices;
      if (pair || indices) {
        auto &key = out.ast.symbols.at(n.target);
        if (key.type.name.empty()) key.type.name = {"PLS_INTEGER"};
      }
      const bool explicitType = pair ? n.secondaryIterand->explicitType : n.explicitIterandType;
      const bool first = n.iterationControls.empty();
      if (indices && runtimeRow)
        fail("INDICES OF requires a static row shape for this Oracle cursor source", DiagnosticCode::UnsupportedSyntax);
      if (first && runtimeRow && !explicitType)
        fail("the first dynamic or weak REF CURSOR control requires an explicit iterand type",
             DiagnosticCode::InvalidQueryShape);
      if (!indices) {
        query.target = pair ? n.secondaryIterand->symbol : n.target;
        auto &record = out.ast.symbols.at(query.target);
        if (!runtimeRow && ((explicitType && !record.record) ||
                            (!first && n.iterationControls.front().kind == ForIterationKind::Range)))
          failAt(record.origin, "an Oracle cursor iteration control requires a record iterand",
                 DiagnosticCode::InvalidQueryShape);
        if (strongRef && explicitType && cursor->resultRecord && record.oracleRecordType &&
            cursor->resultRecord != record.oracleRecordType)
          failAt(record.origin, "a strong REF CURSOR iterand must use the cursor's declared record type",
                 DiagnosticCode::InvalidQueryShape);
        record.oracleCursorIterand = true;
        if (!runtimeRow || record.record) {
          record.kind = SymbolKind::LoopRecord;
          record.record = true;
          if (!explicitType) record.type.name = {"RECORD"};
        }
      }
      query.oracleCursorIteration = OracleCursorIterationSource{first, explicitType, kind, parens};
      if (dynamic) {
        need("(");
        query.origin.begin = token().range.begin;
        need("EXECUTE");
        need("IMMEDIATE");
        oracleDynamicCommand(query, true);
        query.origin.end = tokens[at - 1].range.end;
        need(")");
      } else if (kind == Source::Query) {
        need("(");
        query.origin = query.expression = expressionUntil({")"});
        need(")");
      } else {
        if (parens) need("(");
        query.origin.begin = token().range.begin;
        oracleCursorCall(query);
        query.origin.end = tokens[at - 1].range.end;
        if (parens) need(")");
      }
      control.first = node(std::move(query));
      completionKeywords({"WHILE", "WHEN", "LOOP"});
    };
    for (;;) {
      ForIterationControl control;
      const auto reverse = token().range;
      control.reverse = eat("REVERSE");
      if (extended == FeatureStatus::Available && atCompletionSite())
        completionSite->oracleIterationControlStart = bool(n.secondaryIterand);
      if (const auto collection = collectionKind(0)) {
        const auto keyword = take();
        requireExtended(keyword.range);
        need("OF");
        if ((*collection == ForIterationKind::Pairs) != bool(n.secondaryIterand))
          failAt(keyword.range, *collection == ForIterationKind::Pairs ? "PAIRS OF requires two iterands" :
              "two iterands require PAIRS OF for every iteration control", DiagnosticCode::InvalidQueryShape);
        if (*collection != ForIterationKind::Values && out.ast.symbols.at(n.target).oracleIterandMutable == true)
          failAt(out.ast.symbols.at(n.target).origin, "a collection index iterand cannot be MUTABLE",
                 DiagnosticCode::InvalidQueryShape);
        control.kind = *collection;
        if (!control.reverse) cursorCompletion(true, control.kind == ForIterationKind::Indices);
        if (oracleStaticIterationQueryAhead() || oracleDynamicIterationAhead() || oracleIterationRefCursorAhead(at) ||
            oracleNamedCursorAhead(at))
          cursorSource(control, reverse);
        else control.first = expressionNode(ProceduralKind::IterationCollection, stepEnd, {"WHILE", "WHEN", "LOOP"});
      } else if (oracle && (oracleStaticIterationQueryAhead() || oracleDynamicIterationAhead() ||
                            oracleIterationRefCursorAhead(at) || oracleNamedCursorAhead(at))) {
        if (!control.reverse) cursorCompletion(false, false);
        if (n.secondaryIterand)
          fail("two iterands require PAIRS OF for every iteration control", DiagnosticCode::InvalidQueryShape);
        control.kind = ForIterationKind::Cursor;
        cursorSource(control, reverse);
      } else {
        if (oracle && !control.reverse) cursorCompletion(false, false);
        if (n.secondaryIterand)
          fail("two iterands require PAIRS OF for every iteration control", DiagnosticCode::InvalidQueryShape);
        const auto repeated = token().range;
        const bool repeat = oracle && !is("..", 1) && eat("REPEAT");
        if (repeat) requireExtended(repeated);
        control.first = expressionNode(ProceduralKind::RangeBound, lowerEnd,
            extended == FeatureStatus::Available ? Words{"..", "WHILE", "WHEN", "LOOP"} : Words{".."});
        if (eat("..")) {
          if (repeat)
            failAt(repeated, "REPEAT requires a single iteration expression", DiagnosticCode::ExpectedToken);
          control.upper = expressionNode(ProceduralKind::RangeBound, upperEnd,
              extended == FeatureStatus::Available ? Words{"BY", "WHILE", "WHEN", "LOOP"}
                                                    : oracle ? Words{"LOOP"} : Words{"BY", "LOOP"});
          if (eat("BY")) {
            if (oracle) requireExtended(tokens[at - 1].range);
            control.step = expressionNode(ProceduralKind::RangeStep, stepEnd,
                                          oracle ? Words{"WHILE", "WHEN", "LOOP"} : Words{"LOOP"});
          }
        } else {
          if (!oracle)
            fail("FOR iteration source requires a supported numeric range, cursor, or query",
                 DiagnosticCode::UnsupportedSyntax);
          auto &value = out.ast.nodes.at(control.first);
          requireExtended(repeat ? repeated : value.origin);
          if (control.reverse)
            failAt(reverse, "REVERSE requires a range or a reversible collection",
                   DiagnosticCode::InvalidQueryShape);
          value.kind = ProceduralKind::IterationValue;
          control.kind = repeat ? ForIterationKind::RepeatExpression : ForIterationKind::Expression;
        }
      }
      if (oracle && eat("WHILE")) {
        requireExtended(tokens[at - 1].range);
        control.stoppingPredicate = expressionNode(ProceduralKind::RangePredicate, {"WHEN", ",", "LOOP", ";"},
                                                 {"WHEN", "LOOP", "AND", "OR"});
      }
      if (oracle && eat("WHEN")) {
        requireExtended(tokens[at - 1].range);
        control.skippingPredicate = expressionNode(ProceduralKind::RangePredicate, {",", "LOOP", ";"},
                                                 {"LOOP", "AND", "OR"});
      }
      n.iterationControls.push_back(control);
      if (!oracle || !eat(",")) break;
      requireExtended(tokens[at - 1].range);
    }
    need("LOOP");
    if (!n.target) declareIndex();
    if (oracle) {
      const auto allCursor = std::all_of(n.iterationControls.begin(), n.iterationControls.end(), [](const auto &control) {
        return control.kind == ForIterationKind::Cursor;
      });
      const auto setRecordMutability = [&](ProceduralSymbolId id) {
        auto &symbol = out.ast.symbols.at(id);
        if (symbol.oracleCursorIterand)
          symbol.constant = !symbol.oracleIterandMutable.value_or(allCursor);
      };
      setRecordMutability(n.target);
      if (n.secondaryIterand) setRecordMutability(n.secondaryIterand->symbol);
    }
    beginLoop(n);
    n.children = list({"END"}, RoutineEnd::Loop);
    if (oracle && n.children.empty()) fail("Oracle FOR requires a body statement");
    endLoop(n, "LOOP");
    leave();
  }

auto RoutineParser::scalarTarget(std::string_view action, ProceduralAstNode *assignment,
                                  bool mySqlSet) -> ProceduralSymbolId {
    const auto start = token().range.begin;
    if (firebird()) eat(":");
    ProceduralSymbolId id = 0;
    const bool positionalParameter = lexed.dialect == Dialect::PostgreSQL &&
        token().kind == TokenKind::Parameter && !token().value.empty() && token().value.front() == '$';
    const bool triggerField = out.ast.damengTrigger && token().kind == TokenKind::Parameter &&
        !token().value.empty() && token().value.front() == ':';
    auto spelling = positionalParameter ? take().value : triggerField ? asciiUpper(take().value) : name();
    const auto *mySqlTrigger = out.ast.mySqlTrigger ? &*out.ast.mySqlTrigger : nullptr;
    if (mySqlTrigger && is(".") && (spelling == "old" || spelling == "new")) {
      const auto receiver = SourceRange{start, tokens[at - 1].range.end};
      const auto row = spelling == "old" ? mySqlTrigger->oldRow : mySqlTrigger->newRow;
      if (completionSite && token(1).range.begin == completionSite->offset)
        completionSite->variableTarget = true;
      if (!row)
        failAt(receiver, "this trigger event has no " + asciiUpper(spelling) + " row",
               DiagnosticCode::InvalidQueryShape);
      if (!mySqlSet || !assignment || !routineSymbolWritable(lexed.model.sourceProfile(), out.ast.symbols.at(row)))
        failAt(receiver, "this trigger row is read-only in " + std::string(action),
               DiagnosticCode::InvalidQueryShape);
      need(".");
      assignment->targetFieldOrigin = token().range;
      assignment->targetField = name(false);
      return row;
    }
    const auto direct = positionalParameter ? 0 : find(spelling);
    if (isMySqlTriggerRow(out.ast, direct))
      failAt({start, tokens[at - 1].range.end}, "trigger rows require an explicit OLD or NEW column",
             DiagnosticCode::InvalidQueryShape);
    const bool pg = lexed.dialect == Dialect::PostgreSQL;
    const bool postgresMember = assignment && pg && direct && is(".") &&
        !qualifiedLocal(spelling, canonicalIdentifier(lexed.dialect, token(1).value,
                                                     token(1).kind == TokenKind::Identifier));
    if (triggerField) {
      id = direct;
      need(".");
      if (atCompletionSite()) completionSite->variableTarget = true;
      const auto field = token().range;
      const auto column = name(false);
      if (assignment) {
        assignment->targetField = column;
        assignment->targetFieldOrigin = field;
      } else {
        failAt(field, "trigger field requires a field-aware destination", DiagnosticCode::UnsupportedSyntax);
      }
    } else if (positionalParameter) {
      std::size_t ordinal = 0;
      const auto end = spelling.data() + spelling.size();
      const auto parsed = std::from_chars(spelling.data() + 1, end, ordinal);
      if (parsed.ec == std::errc{} && parsed.ptr == end && ordinal > 0)
        forEachPostgresParameter(out.ast, [&](std::size_t position, ProceduralSymbolId symbol) {
          if (position == ordinal) id = symbol;
        });
    } else if (assignment && direct && (out.ast.symbols[direct].record || postgresMember)) {
      id = direct;
    } else if ((lexed.dialect == Dialect::PostgreSQL || lexed.dialect == Dialect::Oracle) && eat(".")) {
      const auto label = std::move(spelling);
      spelling = name();
      id = qualifiedLocal(label, spelling);
    } else id = direct;
    if (!triggerField && assignment && id && (out.ast.symbols[id].record || pg) && eat(".")) {
      const auto field = token().range;
      assignment->targetField = name(false);
      assignment->targetFieldOrigin = field;
      if (lexed.dialect == Dialect::Oracle || pg) {
        while (eat(".")) {
          if (assignment->targetFieldPath.size() >= std::min<std::size_t>(62, lexed.options.limits.nesting))
            fail("procedural record target exceeds the identifier depth limit", DiagnosticCode::ResourceLimit);
          assignment->targetFieldPath.push_back(name(false));
          assignment->targetFieldOrigin.end = tokens[at - 1].range.end;
        }
      }
    }
    const SourceRange position{start, tokens[at - 1].range.end};
    if (assignment && (id || is(":=") || is("=")) && completionSite && completionSite->offset >= position.begin &&
        completionSite->offset < position.end)
      completionSite->variableTarget = true;
    if (!id) {
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::UnknownColumn, position,
           std::string(triggerField ? "unavailable trigger row: " : "undeclared procedural variable: ") +
               std::string(lexed.source.slice(position))});
      return 0;
    }
    const auto &symbol = out.ast.symbols[id];
    if (!routineSymbolWritable({lexed.dialect, lexed.options.extension}, symbol)) {
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, position,
           std::string(action) + " cannot write to read-only variable: " + spelling});
      return 0;
    }
    return id;
  }

void RoutineParser::getMySqlDiagnostics(ProceduralAstNode &n) {
    need("GET");
    n.kind=ProceduralKind::MySqlGetDiagnostics;
    auto &read=n.mysqlDiagnostics.emplace();
    const bool stackedAllowed=lexed.dialect!=Dialect::MariaDB;
    if (stackedAllowed) completionKeywords({"DIAGNOSTICS","CURRENT","STACKED"});
    else completionKeywords({"DIAGNOSTICS","CURRENT"});
    if (eat("STACKED")) {
      if (!stackedAllowed)
        failAt(tokens[at-1].range,"MariaDB supports only the current diagnostics area",
               DiagnosticCode::UnsupportedSyntax);
      read.stacked=true;
      completionKeywords({"DIAGNOSTICS"});
    } else if (eat("CURRENT")) completionKeywords({"DIAGNOSTICS"});
    need("DIAGNOSTICS");
    completionKeywords({"CONDITION"});
    const bool condition=eat("CONDITION");
    if (condition) n.expression=mysqlDiagnosticValue("GET DIAGNOSTICS CONDITION").range;
    do {
      const auto start=token().range;
      if (read.targets.size()>=lexed.options.limits.columnsPerQuery)
        fail("diagnostic target count exceeds the column limit",DiagnosticCode::ResourceLimit);
      if (atCompletionSite()) completionSite->variableTarget=true;
      MySqlDiagnosticTarget target{};
      if (token().kind==TokenKind::Variable) {
        const auto session=take();
        if (!isCanonicalMySqlUserVariable(session.value))
          failAt(session.range,"GET DIAGNOSTICS requires a local or user variable target",
                 DiagnosticCode::InvalidQueryShape);
        target.destination=session.value;
      } else target.destination=scalarTarget("GET DIAGNOSTICS");
      need("=");
      if (atCompletionSite())
        for (const auto &field:mysqlDiagnosticFields)
          if (field.readable(lexed.dialect,condition)) completionSite->keywords.push_back(field.spelling);
      const auto field=std::find_if(std::begin(mysqlDiagnosticFields),std::end(mysqlDiagnosticFields),
          [&](const auto &candidate) { return candidate.readable(lexed.dialect,condition) && is(candidate.spelling); });
      if (field==std::end(mysqlDiagnosticFields))
        fail("unknown field for this GET DIAGNOSTICS form");
      target.field=field->id;
      target.origin={start.begin,take().range.end};
      read.targets.push_back(std::move(target));
    } while (eat(","));
    statementEnd();
  }

void RoutineParser::getDiagnostics(ProceduralAstNode &n) {
    need("GET");
    n.kind = ProceduralKind::GetDiagnostics;
    auto &read = n.pgDiagnostics.emplace();
    if (eat("STACKED")) {
      read.area = PgDiagnosticArea::Stacked;
      if (!handlerDepth)
        failAt(tokens[at - 1].range, "STACKED DIAGNOSTICS requires an active exception handler",
               DiagnosticCode::InvalidQueryShape);
    } else eat("CURRENT");
    need("DIAGNOSTICS");
    do {
      const auto position = token().range;
      if (read.targets.size() >= lexed.options.limits.columnsPerQuery)
        failAt(position, "diagnostic target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto target = scalarTarget("GET DIAGNOSTICS");
      if (!eat("=")) need(":=");
      const auto fieldToken = token();
      const auto field = std::find_if(std::begin(pgDiagnosticFields), std::end(pgDiagnosticFields),
          [&](const auto &item) { return is(item.spelling); });
      if (field == std::end(pgDiagnosticFields))
        fail("unknown PL/pgSQL diagnostic field");
      if (!field->available(read.area))
        failAt(fieldToken.range, "diagnostic field is unavailable in this area: " + std::string(field->spelling),
               DiagnosticCode::InvalidQueryShape);
      take();
      read.targets.push_back({target, field->id, {position.begin, fieldToken.range.end}});
    } while (eat(","));
    need(";");
  }

void RoutineParser::tsqlThrow(ProceduralAstNode &n) {
    if (out.ast.function)
      fail("THROW is unavailable in a T-SQL function", DiagnosticCode::InvalidQueryShape);
    const auto keyword = take();
    if (is(";") || is("END")) {
      if (!handlerDepth)
        failAt(keyword.range, "parameterless THROW requires an active CATCH block", DiagnosticCode::InvalidQueryShape);
      n.kind = ProceduralKind::Rethrow;
      statementEnd();
      return;
    }
    n.kind = ProceduralKind::TsqlThrow;
    auto &args = n.throwArguments.emplace();
    for (std::size_t i = 0; i < args.size(); ++i) {
      if (i) need(",");
      const auto argument = token();
      auto &arg = args[i];
      arg.origin = argument.range;
      if (argument.kind == TokenKind::Parameter && !argument.value.empty() && argument.value[0] == '@') {
        arg.value = scalarTarget("THROW");
      } else if (i == 1 && argument.kind == TokenKind::String) {
        arg.value = take().value;
        arg.unicode = lexed.source.text()[argument.range.begin] != '\'';
      } else if (i != 1 && argument.kind == TokenKind::Number) {
        std::int64_t number = 0;
        const auto end = argument.value.data() + argument.value.size();
        const auto parsed = std::from_chars(argument.value.data(), end, number);
        const auto low = i == 0 ? 50000 : 0;
        const auto high = i == 0 ? std::int64_t{2147483647} : 255;
        if (parsed.ec != std::errc{} || parsed.ptr != end || number < low || number > high)
          failAt(argument.range, i == 0 ? "THROW error number must be an integer from 50000 through 2147483647"
                                       : "THROW state must be an integer from 0 through 255",
                 DiagnosticCode::InvalidQueryShape);
        take();
        arg.value = number;
      } else {
        fail(i == 1 ? "THROW message requires a string literal or local variable"
                    : "THROW requires an integer literal or local variable");
      }
    }
    statementEnd();
  }

auto RoutineParser::selectIntoTokens(std::size_t begin, std::size_t end) -> std::pair<std::size_t, std::size_t> {
    int parens = 0, cases = 0;
    auto select = end;
    auto into = end;
    for (auto i = begin; i < end; ++i) {
      if ((i & 255u) == 0) checkStop(lexed);
      const auto word = structuralSpelling(tokens[i]);
      if (word == "(") ++parens;
      else if (word == ")") --parens;
      else if (word == "CASE") ++cases;
      else if (word == "END" && cases) --cases;
      else if (!parens && !cases) {
        if (select == end && (word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE"))
          return {end, end};
        if (word == "SELECT" && select == end) select = i;
        if (select != end && word == "INTO" && i > begin &&
            structuralSpelling(tokens[i - 1]) != "AS" && structuralSpelling(tokens[i - 1]) != ".") {
          if (into != end)
            failAt(tokens[i].range, "SELECT contains several INTO clauses", DiagnosticCode::InvalidQueryShape);
          into = i;
        }
      }
    }
    return {select, into};
  }

auto RoutineParser::declareCursor(ProceduralCursor cursor) -> ProceduralCursorId {
    const auto id = static_cast<ProceduralCursorId>(out.ast.cursors.size());
    const auto &symbols = out.ast.scopes[scope].symbols;
    if (lexed.dialect == Dialect::Oracle &&
        std::any_of(symbols.begin(), symbols.end(), [&](auto symbol) {
          return out.ast.symbols[symbol].name == cursor.name;
        }))
      failAt(cursor.origin, "a PL/SQL identifier cannot declare both a variable and a cursor",
             DiagnosticCode::DuplicateAlias);
    if (oracleTypes.count({scope, cursor.name}))
      failAt(cursor.origin, "a PL/SQL cursor cannot share a name with a local type",
             DiagnosticCode::DuplicateAlias);
    if (firebird() && findCursor(cursor.name))
      failAt(cursor.origin, "duplicate active Firebird cursor: " + cursor.name, DiagnosticCode::DuplicateAlias);
    if (!cursors.emplace(std::make_pair(scope, cursor.name), id).second)
      failAt(cursor.origin, "duplicate cursor: " + cursor.name, DiagnosticCode::DuplicateAlias);
    cursor.id = id;
    cursor.scope = scope;
    out.ast.cursors.push_back(std::move(cursor));
    out.ast.scopes[scope].cursors.push_back(id);
    return id;
  }

auto RoutineParser::oracleCursorDeclaration() -> std::uint32_t {
    ProceduralAstNode n;
    n.kind = ProceduralKind::CursorDeclare;
    n.origin.begin = take().range.begin;
    const auto enclosing = scope;
    ProceduralCursor cursor;
    cursor.origin = token().range;
    cursor.name = name();
    n.scope = enter();
    if (eat("(")) {
      do {
        if (cursor.parameters.size() >= lexed.options.limits.columnsPerQuery)
          fail("cursor parameter count exceeds the column limit", DiagnosticCode::ResourceLimit);
        ProceduralSymbol parameter;
        parameter.kind = SymbolKind::CursorParameter;
        parameter.origin.begin = token().range.begin;
        parameter.name = name();
        eat("IN");
        parameter.type = type(parameter.typeSource, TypeUse::Signature);
        if (!mariaOracle() && (!parameter.type.arguments.empty() || parameter.type.lengthSemantics))
          failAt(parameter.type.origin, "Oracle cursor parameters require unconstrained types",
                 DiagnosticCode::InvalidQueryShape);
        std::uint32_t initializer = 0;
        if (eat("DEFAULT") || eat(":=")) {
          if (mariaOracle()) fail("MariaDB Oracle-mode cursor parameters require explicit arguments");
          ProceduralAstNode value;
          value.kind = ProceduralKind::CursorExpression;
          value.scope = enclosing;
          value.origin = value.expression = expressionUntil({",", ")"});
          parameter.initializer = value.origin;
          initializer = node(std::move(value));
        }
        parameter.origin.end = tokens[at - 1].range.end;
        cursor.parameters.push_back({declare(std::move(parameter)), initializer});
      } while (eat(","));
      need(")");
    }
    if (is("RETURN"))
      fail("cursor declarations with an explicit return type require a row-type model",
           DiagnosticCode::UnsupportedSyntax);
    need("IS");
    const auto first = at;
    n.expression = statementExpression();
    const auto into = selectIntoTokens(first, at).second;
    if (into != at)
      failAt(tokens[into].range, "an Oracle cursor query cannot contain INTO",
             DiagnosticCode::InvalidQueryShape);
    n.origin.end = token().range.end;
    leave();
    statementEnd();
    const auto position = cursor.origin;
    n.cursor = CursorUse{declareCursor(std::move(cursor)), position, {}, {}, {}};
    return node(std::move(n));
  }

void RoutineParser::oracleCursorCall(ProceduralAstNode &n, bool argumentsAllowed) {
    auto &use = n.cursor.emplace();
    use.origin = token().range;
    if (completionSite && completionSite->offset == use.origin.begin &&
        n.kind != ProceduralKind::QueryForSource)
      completionSite->cursorName = true;
    auto spelling = name();
    if (eat(".")) {
      if (completionSite && completionSite->offset == token().range.begin &&
          n.kind != ProceduralKind::QueryForSource)
        completionSite->cursorName = true;
      const auto owner = std::exchange(spelling, name());
      use.origin.end = tokens[at - 1].range.end;
      use.cursor = oracleVisibleCursor(spelling, owner);
      if (use.cursor) use.oracleQualifier = owner;
      else use.variable = qualifiedLocal(owner, spelling);
    } else {
      for (auto visible = scope; visible && !use.cursor && !use.variable;
           visible = out.ast.scopes[visible].parent) {
        if (const auto found = cursors.find({visible, spelling}); found != cursors.end())
          use.cursor = found->second;
        for (auto id : out.ast.scopes[visible].symbols)
          if (out.ast.symbols[id].name == spelling) {
            use.variable = id;
            break;
          }
      }
    }
    if (use.variable) {
      const auto &symbol = out.ast.symbols.at(use.variable);
      const bool legacyFor = n.kind == ProceduralKind::QueryForSource && !n.oracleCursorIteration;
      if (!oracleRefcursor(symbol) || legacyFor)
        failAt(use.origin, legacyFor
            ? "cursor FOR requires an explicit Oracle cursor"
            : "expected an Oracle REF CURSOR variable", DiagnosticCode::InvalidQueryShape);
      return;
    }
    if (!use.cursor)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
                       {DiagnosticCode::InvalidQueryShape, use.origin,
                        std::string(out.ast.edbSpl ? "undeclared SPL cursor: " : "undeclared Oracle cursor: ") + spelling});
    if (argumentsAllowed) cursorArguments(n);
  }

void RoutineParser::cursorArguments(ProceduralAstNode &n) {
    const bool pg = lexed.dialect == Dialect::PostgreSQL;
    auto &use = *n.cursor;
    const auto &formals = out.ast.cursors[use.cursor].parameters;
    std::set<ProceduralSymbolId> bound;
    bool namedSeen = false;
    if (eat("(") && !eat(")")) {
      do {
        if (use.arguments.size() >= lexed.options.limits.columnsPerQuery)
          fail("cursor argument count exceeds the column limit", DiagnosticCode::ResourceLimit);
        if (completionSite && completionSite->offset == token().range.begin) {
          completionSite->cursorAssociationPresent = is("=>", 1) || (pg && is(":=", 1));
          if (!mariaOracle()) for (const auto &formal : formals)
            if (!bound.count(formal.symbol))
              completionSite->cursorArguments.push_back(out.ast.symbols[formal.symbol].name);
        }
        const auto start = token().range;
        ProceduralCursorArgument argument;
        auto formal = formals.end();
        if (mariaOracle() && (is("=>", 1) || (is("=", 1) && is(">", 2))))
          fail("MariaDB cursor arguments are positional");
        if (is("=>", 1) || (pg && is(":=", 1))) {
          argument.name = name();
          take();
          namedSeen = true;
          formal = std::find_if(formals.begin(), formals.end(), [&](const auto &candidate) {
            return out.ast.symbols[candidate.symbol].name == argument.name;
          });
        } else {
          if (namedSeen)
            failAt(start, "positional cursor arguments must precede named arguments",
                   DiagnosticCode::InvalidQueryShape);
          if (use.arguments.size() < formals.size()) formal = formals.begin() + use.arguments.size();
        }
        if (use.cursor) {
          if (formal == formals.end())
            recordDiagnostic(out, lexed.options.limits.diagnostics,
                {DiagnosticCode::InvalidQueryShape, start, argument.name.empty()
                    ? "too many cursor arguments" : "unknown cursor parameter: " + argument.name});
          else if (!bound.insert(formal->symbol).second)
            recordDiagnostic(out, lexed.options.limits.diagnostics,
                {DiagnosticCode::InvalidQueryShape, start, "cursor parameter is supplied more than once"});
        }
        ProceduralAstNode value;
        value.kind = ProceduralKind::CursorExpression;
        value.scope = scope;
        value.origin = value.expression = expressionUntil({",", ")"});
        argument.expression = node(std::move(value));
        use.arguments.push_back(std::move(argument));
      } while (eat(","));
      need(")");
    }
    for (const auto &formal : formals)
      if (!formal.initializer && !bound.count(formal.symbol))
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::InvalidQueryShape, use.origin,
             "missing cursor parameter: " + out.ast.symbols[formal.symbol].name});
  }

void RoutineParser::oracleBulkFetchTargets(OracleBulkFetch &fetch) {
    fetch.origin.begin = tokens[at - 1].range.begin;
    completionKeywords({"COLLECT INTO"});
    need("COLLECT");
    completionKeywords({"INTO"});
    need("INTO");
    const auto namePart = [&] {
      if (atCompletionSite()) {
        completionSite->variableTarget = true;
        completionSite->oracleBulkDestination = true;
      }
      name(false);
    };
    do {
      if (fetch.targets.size() >= lexed.options.limits.columnsPerQuery)
        fail("FETCH target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      ProceduralAstNode target;
      target.kind = ProceduralKind::CursorExpression;
      target.scope = scope;
      target.expression.begin = token().range.begin;
      if (token().kind == TokenKind::Parameter && !token().value.empty() && token().value.front() == ':') {
        take();
      } else {
        namePart();
        for (std::size_t depth = 0; is(".") || is("("); ++depth) {
          if (depth >= lexed.options.limits.nesting)
            fail("FETCH target exceeds the collection access depth limit", DiagnosticCode::ResourceLimit);
          if (eat(".")) {
            namePart();
          } else {
            need("(");
            expressionUntil({",", ")", ";"});
            need(")");
          }
        }
      }
      target.expression.end = tokens[at - 1].range.end;
      target.origin = target.expression;
      fetch.targets.push_back(node(std::move(target)));
    } while (eat(","));
    completionKeywords({"LIMIT"});
    if (eat("LIMIT")) {
      ProceduralAstNode limit;
      limit.kind = ProceduralKind::CursorExpression;
      limit.scope = scope;
      limit.origin = limit.expression = expressionUntil({";"});
      fetch.limit = node(std::move(limit));
    }
    fetch.origin.end = tokens[at - 1].range.end;
  }

void RoutineParser::oracleCursorStatement(ProceduralAstNode &n) {
    const auto operation = structuralSpelling(take());
    n.kind = operation == "OPEN" ? ProceduralKind::CursorOpen
           : operation == "FETCH" ? ProceduralKind::CursorFetch
                                  : ProceduralKind::CursorClose;
    oracleCursorCall(n, n.kind == ProceduralKind::CursorOpen);
    if (n.kind == ProceduralKind::CursorOpen && n.cursor->variable) {
      const auto &symbol = out.ast.symbols.at(n.cursor->variable);
      if (!routineSymbolWritable({lexed.dialect, lexed.options.extension}, symbol))
        failAt(n.cursor->origin, "OPEN FOR needs a writable cursor variable",
               DiagnosticCode::InvalidQueryShape);
      need("FOR");
      const bool strong = symbol.oracleRefCursorType &&
          out.ast.oracleRefCursorTypes[symbol.oracleRefCursorType].result.has_value();
      if (completionSite && completionSite->offset == token().range.begin) {
        completionSite->cursorOpenQueryStart = true;
        completionSite->oracleCursorOpenStatic = strong;
      }
      std::size_t parens = 0;
      while (is("(", parens)) {
        checkStop(lexed);
        ++parens;
      }
      if (is("SELECT", parens) || is("WITH", parens)) {
        if (parens) fail("OPEN FOR expects an unparenthesized SELECT or WITH query");
        n.expression = statementExpression();
      } else {
        if (strong)
          failAt(n.cursor->origin, "a strong Oracle REF CURSOR requires a static OPEN FOR query",
                 DiagnosticCode::InvalidQueryShape);
        oracleDynamicCommand(n, true);
      }
    }
    if (n.kind == ProceduralKind::CursorFetch) {
      if (lexed.options.extension == SqlExtension::None)
        completionKeywords({"INTO", "BULK COLLECT INTO"});
      if (eat("BULK")) {
        if (lexed.options.extension != SqlExtension::None)
          fail("FETCH BULK COLLECT requires native Oracle PL/SQL", DiagnosticCode::UnsupportedSyntax);
        oracleBulkFetchTargets(n.cursor->oracleBulkFetch.emplace());
      } else {
        need("INTO");
        dynamicDestinationList(n.cursor->destinations, "FETCH INTO");
      }
    }
    statementEnd();
  }

auto RoutineParser::postgresBoundCursorDeclaration() -> std::uint32_t {
    ProceduralAstNode declaration;
    declaration.kind = ProceduralKind::CursorDeclare;
    declaration.origin.begin = token().range.begin;
    ProceduralCursor cursor;
    cursor.origin = token().range;
    cursor.name = name();
    cursor.scroll = postgresCursorScroll();
    need("CURSOR");
    declaration.scope = enter();
    if (eat("(") && !eat(")")) {
      do {
        if (cursor.parameters.size() >= lexed.options.limits.columnsPerQuery)
          fail("cursor parameter count exceeds the column limit", DiagnosticCode::ResourceLimit);
        ProceduralSymbol parameter;
        parameter.kind = SymbolKind::CursorParameter;
        parameter.origin.begin = token().range.begin;
        parameter.name = name();
        parameter.type = type(parameter.typeSource, TypeUse::Declaration);
        parameter.origin.end = tokens[at - 1].range.end;
        cursor.parameters.push_back({declare(std::move(parameter)), 0});
      } while (eat(","));
      need(")");
    }
    if (!eat("FOR")) need("IS");
    if (completionSite && completionSite->offset == token().range.begin)
      completionSite->cursorOpenQueryStart = true;
    declaration.expression = statementExpression();
    need(";");
    declaration.origin.end = tokens[at - 1].range.end;
    leave();
    ProceduralSymbol variable;
    variable.name = cursor.name;
    variable.origin = cursor.origin;
    variable.type.name = {"refcursor"};
    variable.type.origin = cursor.origin;
    cursor.postgresVariable = declare(std::move(variable));
    const auto origin = cursor.origin;
    declaration.cursor = CursorUse{declareCursor(std::move(cursor)), origin, {}, {}, {}};
    return node(std::move(declaration));
  }

auto RoutineParser::postgresCursorForAhead(std::size_t i) -> bool {
    if (i >= tokens.size() ||
        (tokens[i].kind != TokenKind::Word && tokens[i].kind != TokenKind::Identifier) ||
        structuralSpelling(tokens[i]) == "REVERSE") return false;
    const auto second = i + 1 < tokens.size() ? structuralSpelling(tokens[i + 1]) : std::string{};
    if (second != "LOOP" && second != "(" && second != ".") return false;
    std::size_t parens = 0;
    for (; i < tokens.size(); ++i) {
      checkStop(lexed);
      const auto word = structuralSpelling(tokens[i]);
      if (word == "(") ++parens;
      else if (word == ")" && parens) --parens;
      else if (!parens && word == "LOOP") return true;
      else if (!parens && (word == ".." || word == ";" || word == "END")) break;
    }
    return false;
  }

void RoutineParser::postgresCursorVariable(ProceduralAstNode &node, bool boundRequired) {
    auto &use = node.cursor.emplace();
    use.origin = token().range;
    if (completionSite && completionSite->offset == use.origin.begin)
      completionSite->cursorName = true;
    if (token().kind == TokenKind::Parameter) {
      const auto positional = take().value;
      forEachPostgresParameter(out.ast, [&](std::size_t ordinal, ProceduralSymbolId id) {
        if (positional == "$" + std::to_string(ordinal)) use.variable = id;
      });
    } else {
      auto spelling = name();
      std::string label;
      if (eat(".")) {
        label = std::exchange(spelling, name());
        use.origin.end = tokens[at - 1].range.end;
        use.variable = qualifiedLocal(label, spelling);
      } else {
        use.variable = find(spelling);
      }
      for (auto visible = scope; visible && !use.cursor; visible = out.ast.scopes[visible].parent) {
        const auto found = cursors.find({visible, spelling});
        if (found != cursors.end() &&
            out.ast.cursors[found->second].postgresVariable == use.variable)
          use.cursor = found->second;
      }
    }
    if (!use.variable ||
        (!postgresRefcursor(out.ast.symbols[use.variable]) &&
         out.ast.symbols[use.variable].type.anchor != TypeAnchor::Type))
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, use.origin, "expected a PL/pgSQL refcursor variable"});
    if (boundRequired) {
      if (!use.cursor)
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::InvalidQueryShape, use.origin, "cursor FOR requires a bound cursor"});
      cursorArguments(node);
    }
  }

void RoutineParser::postgresCursorStatement(ProceduralAstNode &statement) {
    const auto command = structuralSpelling(take());
    if (command == "OPEN") {
      statement.kind = ProceduralKind::CursorOpen;
      postgresCursorVariable(statement);
      auto &use = *statement.cursor;
      if (use.cursor) {
        cursorArguments(statement);
      } else {
        use.openScroll = postgresCursorScroll();
        need("FOR");
        if (completionSite && completionSite->offset == token().range.begin)
          completionSite->cursorOpenQueryStart = true;
        if (eat("EXECUTE")) postgresDynamicCommand(statement, false);
        else statement.expression = statementExpression();
      }
    } else if (command == "CLOSE") {
      statement.kind = ProceduralKind::CursorClose;
      postgresCursorVariable(statement);
    } else {
      const bool fetch = command == "FETCH";
      statement.kind = fetch ? ProceduralKind::CursorFetch : ProceduralKind::CursorMove;
      std::optional<ProceduralCursorMovement> move;
      if (completionSite && completionSite->offset == token().range.begin) {
        completionSite->cursorKeywords = {"NEXT", "PRIOR", "FIRST", "LAST", "ABSOLUTE",
            "RELATIVE", "FORWARD", "BACKWARD", "FROM", "IN"};
        if (!fetch) completionSite->cursorKeywords.push_back("ALL");
      }
      for (const auto direction : {PgCursorDirection::Next, PgCursorDirection::Prior,
            PgCursorDirection::First, PgCursorDirection::Last, PgCursorDirection::Absolute,
            PgCursorDirection::Relative, PgCursorDirection::Forward, PgCursorDirection::Backward}) {
        if (!eat(pgCursorDirectionName(direction))) continue;
        move.emplace().direction = direction;
        break;
      }
      if (!move && eat("ALL")) move.emplace().all = true;
      const bool countRequired = move && (move->direction == PgCursorDirection::Absolute ||
                                         move->direction == PgCursorDirection::Relative);
      const bool countPossible = !move || move->direction == PgCursorDirection::Forward ||
                                        move->direction == PgCursorDirection::Backward;
      const auto cursorSpelling = token(1).kind == TokenKind::End || is("INTO", 1) ||
                                  is(";", 1) || is(".", 1);
      if (move && !move->all && countPossible && eat("ALL")) move->all = true;
      if (countRequired || ((!move || !move->all) && countPossible &&
          !cursorSpelling && !is("FROM") && !is("IN"))) {
        if (!move) move.emplace().direction = PgCursorDirection::Forward;
        ProceduralAstNode count;
        count.kind = ProceduralKind::CursorExpression;
        count.scope = scope;
        count.origin = count.expression = expressionUntil({"FROM", "IN", ";"});
        move->count = node(std::move(count));
        if (!eat("FROM")) need("IN");
      } else if (!eat("FROM")) {
        eat("IN");
      }
      if (fetch && move && (move->all || (move->count &&
          (move->direction == PgCursorDirection::Forward || move->direction == PgCursorDirection::Backward))))
        fail("PL/pgSQL FETCH cannot request multiple rows", DiagnosticCode::InvalidQueryShape);
      postgresCursorVariable(statement);
      statement.cursor->movement = move;
      if (fetch) {
        need("INTO");
        dynamicDestinationList(statement.cursor->destinations, "FETCH INTO");
      }
    }
    need(";");
  }

auto RoutineParser::cursorDeclaration() -> std::uint32_t {
    ProceduralAstNode n;
    n.kind = ProceduralKind::CursorDeclare;
    n.scope = scope;
    n.origin.begin = take().range.begin;
    const auto position = token().range;
    auto spelling = name();
    need("CURSOR");
    need("FOR");
    const auto first = at;
    n.expression = statementExpression();
    if (n.expression.begin == n.expression.end)
      fail("DECLARE CURSOR requires a SELECT query");
    const auto into = selectIntoTokens(first, at).second;
    if (into != at)
      failAt(tokens[into].range, "a MySQL cursor query cannot contain INTO",
             DiagnosticCode::InvalidQueryShape);
    statementEnd();
    n.cursor = CursorUse{declareCursor({0, 0, std::move(spelling), position, {}}), position, {}, {}, {}};
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }

auto RoutineParser::firebirdCursorDeclaration() -> std::uint32_t {
    const auto start = take().range.begin;
    ProceduralCursor cursor;
    cursor.origin.begin = token().range.begin;
    cursor.name = name();
    if (find(cursor.name))
      failAt(cursor.origin, "Firebird cursor duplicates a variable or parameter", DiagnosticCode::DuplicateAlias);
    if (eat("NO")) {
      need("SCROLL");
      cursor.scroll = PgCursorScroll::No;
    } else if (eat("SCROLL")) {
      cursor.scroll = PgCursorScroll::Yes;
    }
    need("CURSOR");
    need("FOR");
    need("(");
    if (!is("SELECT") && !is("WITH") && !is("(")) fail("Firebird cursor requires a SELECT query");
    ProceduralAstNode declaration;
    declaration.kind = ProceduralKind::CursorDeclare;
    declaration.scope = scope;
    declaration.expression = expressionUntil({")"});
    need(")");
    need(";");
    cursor.origin.end = tokens[at - 1].range.end;
    const auto id = declareCursor(cursor);
    ProceduralSymbol record;
    record.name = cursor.name;
    record.origin = cursor.origin;
    record.type.name = {"record"};
    record.type.origin = cursor.origin;
    record.typeCursor = id;
    record.constant = record.record = true;
    out.ast.cursors.at(id).firebirdRecord = declare(std::move(record));
    declaration.cursor = CursorUse{id, cursor.origin};
    declaration.origin = {start, cursor.origin.end};
    return node(std::move(declaration));
  }

void RoutineParser::firebirdCursorStatement(ProceduralAstNode &statement) {
    const auto operation = structuralSpelling(take());
    statement.kind = operation == "OPEN" ? ProceduralKind::CursorOpen :
        operation == "CLOSE" ? ProceduralKind::CursorClose : ProceduralKind::CursorFetch;
    auto &cursor = statement.cursor.emplace();
    if (operation == "FETCH") {
      static constexpr std::pair<const char *, PgCursorDirection> directions[] = {
          {"NEXT", PgCursorDirection::Next}, {"PRIOR", PgCursorDirection::Prior},
          {"FIRST", PgCursorDirection::First}, {"LAST", PgCursorDirection::Last},
          {"RELATIVE", PgCursorDirection::Relative}, {"ABSOLUTE", PgCursorDirection::Absolute}};
      for (const auto &[keyword, direction] : directions) {
        if (!eat(keyword)) continue;
        auto &movement = cursor.movement.emplace();
        movement.direction = direction;
        if (direction == PgCursorDirection::Relative || direction == PgCursorDirection::Absolute) {
          ProceduralAstNode count;
          count.scope = scope;
          count.kind = ProceduralKind::CursorExpression;
          count.origin = count.expression = expressionUntil({"FROM", ";"});
          movement.count = node(std::move(count));
        }
        need("FROM");
        break;
      }
      if (atCompletionSite() && !cursor.movement)
        completionSite->cursorKeywords = {"NEXT FROM", "PRIOR FROM", "FIRST FROM", "LAST FROM", "RELATIVE", "ABSOLUTE"};
    }
    cursor.origin = token().range;
    if (atCompletionSite()) completionSite->cursorName = true;
    const auto spelling = name();
    cursor.cursor = findCursor(spelling);
    if (cursor.cursor && out.ast.cursors.at(cursor.cursor).firebirdImplicit)
      failAt(cursor.origin, "FOR SELECT cursors cannot be opened, fetched, or closed explicitly",
             DiagnosticCode::InvalidQueryShape);
    if (!cursor.cursor)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, cursor.origin, "undeclared Firebird cursor: " + spelling});
    if (cursor.cursor && cursor.movement && cursor.movement->direction != PgCursorDirection::Next &&
        out.ast.cursors.at(cursor.cursor).scroll != PgCursorScroll::Yes)
      failAt(cursor.origin, "this Firebird FETCH direction requires a SCROLL cursor", DiagnosticCode::InvalidQueryShape);
    if (operation == "FETCH" && eat("INTO"))
      dynamicDestinationList(cursor.destinations, "FETCH INTO");
    need(";");
  }

void RoutineParser::cursorStatement(ProceduralAstNode &n) {
    const auto operation = structuralSpelling(take());
    n.kind = operation == "OPEN" ? ProceduralKind::CursorOpen
           : operation == "FETCH" ? ProceduralKind::CursorFetch
                                  : ProceduralKind::CursorClose;
    if (n.kind == ProceduralKind::CursorFetch) {
      if (eat("NEXT"))
        need("FROM");
      else
        eat("FROM");
    }
    if (mariaOracle()) {
      mariaPlCursorCall(n, n.kind == ProceduralKind::CursorOpen);
    } else {
      auto &use = n.cursor.emplace();
      use.origin = token().range;
      if (completionSite && completionSite->offset == use.origin.begin) completionSite->cursorName = true;
      const auto spelling = name();
      use.cursor = findCursor(spelling);
      if (!use.cursor)
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::InvalidQueryShape, use.origin, "undeclared MySQL cursor: " + spelling});
    }
    if (n.kind == ProceduralKind::CursorFetch) {
      auto &use = *n.cursor;
      need("INTO");
      do {
        if (use.targets.size() >= lexed.options.limits.columnsPerQuery)
          fail("FETCH target count exceeds the column limit", DiagnosticCode::ResourceLimit);
        if (atCompletionSite()) completionSite->variableTarget = true;
        const auto origin = token().range;
        const auto target = scalarTarget("FETCH INTO");
        use.targets.push_back(target);
        if (mariaOracle()) use.destinations.push_back({target, {}, origin, {}});
      } while (eat(","));
    }
    statementEnd();
  }

void RoutineParser::selectTargets(ProceduralAstNode &n, std::size_t begin, std::size_t end) {
    if (lexed.dialect == Dialect::SQLServer || (!is("SELECT") && !is("WITH"))) return;
    if (lexed.dialect == Dialect::MySQL && lexed.options.extension == SqlExtension::None) return;
    const auto [select, into] = selectIntoTokens(begin, end);
    if (into == end) {
      if (firebird()) fail("Firebird PSQL SELECT requires INTO destinations");
      return;
    }
    if (lexed.dialect == Dialect::Oracle && lexed.options.extension == SqlExtension::None &&
        into > select + 2 && structuralSpelling(tokens[into - 2]) == "BULK" &&
        structuralSpelling(tokens[into - 1]) == "COLLECT") {
      n.oracleBulkSelect = true;
      return;
    }
    at = into + 1;
    if (lexed.dialect == Dialect::MySQL && (is("OUTFILE") || is("DUMPFILE"))) return;
    auto &assignment = n.selectInto.emplace();
    assignment.origin.begin = tokens[into].range.begin;
    assignment.mode = (firebird() || mysql(lexed.dialect)) ? SelectIntoMode::SingleRowOrUnchanged :
        (lexed.dialect == Dialect::Oracle || out.ast.edbSpl) ? SelectIntoMode::ExactlyOne : SelectIntoMode::FirstRowOrNull;
    if (lexed.dialect == Dialect::PostgreSQL && !out.ast.edbSpl && eat("STRICT"))
      assignment.mode = SelectIntoMode::ExactlyOne;
    if (mysql(lexed.dialect) && (is("OUTFILE") || is("DUMPFILE") || token().kind == TokenKind::Variable))
      fail("SELECT INTO file or session variable needs its own execution policy", DiagnosticCode::UnsupportedSyntax);
    bool wholeRecord = false;
    do {
      if (assignment.targets.size() >= lexed.options.limits.columnsPerQuery)
        fail("SELECT INTO target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      if (firebird() && completionSite && (atCompletionSite() ||
          (is(":") && token(1).range.begin == completionSite->offset))) completionSite->variableTarget = true;
      ProceduralAstNode destination;
      const auto id = scalarTarget("SELECT INTO", !mysql(lexed.dialect) || lexed.dialect == Dialect::MariaDB
                                                   ? &destination : nullptr);
      if (destination.targetField) {
        SelectIntoAssignment::Field field{assignment.targets.size(), {}, destination.targetFieldOrigin};
        field.path.push_back(std::move(*destination.targetField));
        for (auto &part : destination.targetFieldPath) field.path.push_back(std::move(part));
        assignment.fields.push_back(std::move(field));
      } else if (id && out.ast.symbols[id].record) {
        wholeRecord = true;
      }
      assignment.targets.push_back(id);
    } while (eat(","));
    assignment.recordTarget = assignment.targets.size() == 1 && wholeRecord;
    if (wholeRecord && !assignment.recordTarget)
      fail("a record must be the sole SELECT INTO target", DiagnosticCode::InvalidQueryShape);
    assignment.origin.end = tokens[at - 1].range.end;
    if (firebird() && at < end) fail("Firebird SELECT INTO must follow the query clauses");
    const bool beforeProjection = lexed.dialect == Dialect::PostgreSQL && into == select + 1;
    if (at < end && !beforeProjection && !is("FROM") && !is("WHERE") && !is("GROUP") && !is("HAVING") &&
        !is("WINDOW") && !is("ORDER") && !is("LIMIT") && !is("OFFSET") && !is("FETCH") &&
        !is("FOR") && !is("UNION") && !is("EXCEPT") && !is("INTERSECT") && !is("MINUS"))
      fail("expected SELECT clause after INTO targets");
    at = end;
  }

void RoutineParser::firebirdReturningTargets(ProceduralAstNode &statement, std::size_t end) {
    const auto start = at;
    int parens = 0;
    bool returning = false;
    while (at < end) {
      if (!parens && is("RETURNING")) returning = true;
      if (!parens && returning && is("INTO")) break;
      if (is("(")) ++parens;
      else if (is(")")) --parens;
      take();
    }
    if (!returning) {
      at = start;
      return;
    }
    auto &into = statement.firebirdReturningInto.emplace();
    into.origin.begin = token().range.begin;
    need("INTO");
    dynamicDestinationList(into.targets, "RETURNING INTO");
    if (at != end) fail("Firebird RETURNING INTO must end the write statement");
    into.origin.end = tokens[at - 1].range.end;
    at = start;
  }

void RoutineParser::firebirdProcedureTargets(ProceduralAstNode &statement, std::size_t end) {
    const auto start = at;
    int parens = 0;
    while (at < end && (parens || !is("RETURNING_VALUES"))) {
      if (is("(")) ++parens;
      else if (is(")")) --parens;
      take();
    }
    if (at < end) {
      auto &output = statement.firebirdReturningInto.emplace();
      output.procedure = true;
      output.origin.begin = take().range.begin;
      const bool parenthesized = eat("(");
      dynamicDestinationList(output.targets, "RETURNING_VALUES");
      if (parenthesized) need(")");
      if (at != end) fail("Firebird RETURNING_VALUES must end the procedure invocation");
      output.origin.end = tokens[at - 1].range.end;
    }
    at = start;
  }

void RoutineParser::preparedCompletion(std::size_t first,std::size_t end) {
    if (!completionSite) return;
    const auto keyword=structuralSpelling(tokens[first]);
    const bool prepare=keyword=="PREPARE", execute=keyword=="EXECUTE";
    const auto nameAt=first+(prepare || execute?1:2);
    const auto follows=[&](std::size_t i) {
      return i<end && tokens[i].range.begin==completionSite->offset;
    };
    const auto isName=[&](std::size_t i) {
      return i<end && (tokens[i].kind==TokenKind::Word || tokens[i].kind==TokenKind::Identifier);
    };
    if (!(prepare || execute) && follows(first+1)) {
      completionSite->keywords={"PREPARE"};
      return;
    }
    if (!prepare && follows(nameAt)) {
      completionSite->preparedNameTarget=true;
      completionSite->preparedNames.assign(seenPrepared.begin(),seenPrepared.end());
    }
    if ((prepare || execute) && isName(nameAt) && follows(nameAt+1))
      completionSite->keywords={prepare?"FROM":"USING"};
    if (prepare && isName(nameAt) && end==nameAt+3 &&
        structuralSpelling(tokens[nameAt+1])=="FROM" &&
        (tokens[nameAt+2].kind==TokenKind::String || tokens[nameAt+2].kind==TokenKind::Variable)) {
      completionSite->preparedSqlLiteral |= follows(nameAt+2) &&
                                           tokens[nameAt+2].kind==TokenKind::String;
      const auto &name=tokens[nameAt];
      if (seenPrepared.size()<1024)
        seenPrepared.insert(canonicalIdentifier(lexed.dialect,name.value,name.kind==TokenKind::Identifier));
    } else if (!prepare && !execute && isName(nameAt) && end==nameAt+1 &&
               structuralSpelling(tokens[nameAt-1])=="PREPARE" && !follows(nameAt)) {
      const auto &name=tokens[nameAt];
      seenPrepared.erase(canonicalIdentifier(lexed.dialect,name.value,name.kind==TokenKind::Identifier));
    }
  }

auto RoutineParser::oracleProcedureInvocation(ProceduralAstNode &n) -> bool {
    if (lexed.dialect != Dialect::Oracle && !out.ast.edbSpl) return false;
    std::size_t part = 0;
    bool completingName = false;
    for (;;) {
      const auto &t = token(part);
      if (t.kind != TokenKind::Word && t.kind != TokenKind::Identifier) return false;
      completingName |= completionSite && t.range.begin == completionSite->offset;
      ++part;
      if (!is(".", part)) break;
      if (part >= 5) return false;
      ++part;
    }
    if (dameng() && is("@", part)) {
      ++part;
      if (token(part).kind != TokenKind::Word && token(part).kind != TokenKind::Identifier) return false;
      ++part;
    }
    if (lexed.dialect == Dialect::Oracle && lexed.options.extension == SqlExtension::None && is("@", part)) {
      // Locate the end of the link for the PL/SQL statement boundary only.
      // The nested CALL parser validates its spelling and the actual arguments.
      ++part;
      while (token(part).kind == TokenKind::Word || token(part).kind == TokenKind::Identifier) {
        ++part;
        if (!is(".", part) && !is("@", part)) break;
        if (part > 260) return false; // A database link is limited to 128 bytes.
        ++part;
      }
    }
    const bool parenthesized = is("(", part);
    if (completingName && !is(":=", part) && !is("=", part))
      completionSite->oracleProcedureName = true;
    if (!parenthesized && !is(";", part) &&
        !(completionRecovery && token(part).kind == TokenKind::End))
      return false;
    n.kind = ProceduralKind::Sql;
    n.oracleProcedureInvocation = parenthesized ? OracleProcedureInvocation::Parenthesized
                                                : OracleProcedureInvocation::Bare;
    n.expression = statementExpression();
    if (!completionRecovery || token().kind != TokenKind::End) need(";");
    return true;
  }

auto RoutineParser::mysqlSetAssignments(ProceduralAstNode n, bool eventBody) -> std::uint32_t {
    static const std::set<std::string> assignmentEnd{",", ";"};
    n.kind = ProceduralKind::MySqlSetAssignments;
    ProceduralAstNode item;
    do {
      if (n.children.size() >= lexed.options.limits.columnsPerQuery)
        fail("SET assignment count exceeds the list limit", DiagnosticCode::ResourceLimit);
      item = {};
      item.scope = scope;
      item.origin.begin = token().range.begin;
      if (token().kind == TokenKind::Variable) {
        const auto variable = take();
        if (!isCanonicalMySqlUserVariable(variable.value))
          failAt(variable.range, "setting a MySQL system variable requires an explicit session policy",
                 DiagnosticCode::UnsupportedSyntax);
        item.kind = ProceduralKind::MySqlSessionAssignment;
        item.sessionVariable = variable.value;
      } else {
        if (completionSite && token().range.begin == completionSite->offset)
          completionSite->variableTarget = true;
        item.kind = ProceduralKind::Assign;
        item.target = scalarTarget("assignment", &item, true);
      }
      if (!eat(":=") && !eat("=")) fail("expected assignment operator");
      const bool supportsDefault = lexed.dialect == Dialect::MariaDB && item.kind == ProceduralKind::Assign;
      if (atCompletionSite()) {
        using Default = RoutineCompletionSite::AssignmentDefault;
        if (!supportsDefault) completionSite->mysqlAssignmentDefault = Default::Unavailable;
        else completionSite->mysqlAssignmentDefault = isMySqlTriggerRow(out.ast, item.target)
            ? Default::MariaDbTriggerField : Default::MariaDbLocal;
      }
      if (is("DEFAULT") && (is(",", 1) || is(";", 1) || token(1).kind == TokenKind::End)) {
        if (!supportsDefault)
          fail("DEFAULT is unavailable for this MySQL-family variable assignment");
        item.mariaDbAssignmentDefault = take().range;
      } else {
        item.expression = expressionUntil(assignmentEnd);
      }
      item.origin.end = tokens[at - 1].range.end;
      if (!is(",") && n.children.empty()) {
        // Keep the established single-assignment node and its full span.
        if (!eventBody || token().kind != TokenKind::End) statementEnd();
        item.origin = {n.origin.begin, tokens[at - 1].range.end};
        return node(std::move(item));
      }
      n.children.push_back(node(std::move(item)));
    } while (eat(","));
    if (!eventBody || token().kind != TokenKind::End) statementEnd();
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }

auto RoutineParser::statement(bool eventBody, ProceduralSymbolId bulkIndex) -> std::uint32_t {
    if (++depth > lexed.options.limits.nesting)
      fail("procedural statement nesting exceeded",
           DiagnosticCode::ResourceLimit);
    struct DepthGuard {
      std::size_t &depth;
      ~DepthGuard() { --depth; }
    } guard{depth};
    const auto begin = token().range.begin;
    const bool my = mysql(lexed.dialect);
    const bool mariaPl = mariaOracle();
    const bool mysqlPsm = my && !mariaPl;
    const bool plLoop = lexed.dialect == Dialect::PostgreSQL || lexed.dialect == Dialect::Oracle || mariaPl;
    const bool tsqlBeginTransaction = lexed.dialect == Dialect::SQLServer && is("BEGIN") &&
        (is("TRAN", 1) || is("TRANSACTION", 1) || is("DISTRIBUTED", 1));
    if (lexed.dialect == Dialect::SQLServer && !jumpTargets.empty() && atCompletionSite()) {
      completionSite->statement = true;
      completionSite->sqlServerLoopJump = true;
    }
    const bool firebirdSession = firebird() &&
        ((is("SET") && (is("DECFLOAT", 1) || is("TIME", 1))) || (is("ALTER") && is("SESSION", 1)));
    ProceduralAstNode n;
    n.scope = scope;
    n.origin.begin = begin;
    if (firebird()) {
      n.loopLabel = loopLabel(false, false);
      if (is("BEGIN")) return block();
      if (eat("IN")) {
        need("AUTONOMOUS");
        need("TRANSACTION");
        completionKeywords({"DO"});
        need("DO");
        n.kind = ProceduralKind::FirebirdAutonomousTransaction;
        n.children.push_back(statement());
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (eat("EXCEPTION")) {
        firebirdRaise(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (eat("DECLARE")) fail("Firebird declarations belong before the module BEGIN");
      if (eat("FOR")) {
        firebirdQueryFor(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("EXECUTE") && (is("STATEMENT", 1) ||
          (completionSite && token(1).range.begin == completionSite->offset && !is("PROCEDURE", 1)))) {
        take();
        n.kind = ProceduralKind::ExecuteDynamic;
        firebirdDynamicCommand(n, false);
        need(";");
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("OPEN") || is("FETCH") || is("CLOSE")) {
        firebirdCursorStatement(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("LEAVE") || is("BREAK") || is("CONTINUE")) {
        loopJump(n, false);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("IF") || is("WHILE")) {
        n.kind = eat("IF") ? ProceduralKind::If : ProceduralKind::While;
        if (n.kind == ProceduralKind::While) need("WHILE");
        need("(");
        n.expression = expressionUntil({")"});
        need(")");
        if (n.kind == ProceduralKind::If) {
          completionKeywords({"THEN"});
          need("THEN");
          n.children.push_back(statement());
          completionKeywords({"ELSE"});
          if (eat("ELSE")) n.otherwise.push_back(statement());
        } else {
          completionKeywords({"DO"});
          need("DO");
          beginLoop(n);
          n.children.push_back(statement());
          jumpTargets.pop_back();
        }
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("SUSPEND") || is("EXIT")) {
        if (eat("SUSPEND")) {
          if (out.ast.function || out.ast.firebirdModule->outputs.empty())
            fail("Firebird SUSPEND requires a procedure or block with output parameters",
                 DiagnosticCode::InvalidQueryShape);
          n.kind = ProceduralKind::FirebirdSuspend;
        } else {
          need("EXIT");
          n.kind = ProceduralKind::FirebirdExit;
        }
        need(";");
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("RETURN") && !out.ast.function) fail("use EXIT to leave a Firebird procedure or block");
      if (is("NULL") || is("DO") || is("CALL") || is("CASE") || (is("SET") && !firebirdSession))
        fail("this construct is unavailable as a Firebird PSQL statement");
    }
    n.loopLabel = loopLabel(mysqlPsm, plLoop && !mariaPl);
    if ((is("BEGIN") && !tsqlBeginTransaction) || (!mariaPl && (mysqlBlockLabelAhead() || hasLabel())) ||
        (is("DECLARE") && lexed.dialect != Dialect::SQLServer)) {
      auto id = block();
      if (lexed.dialect == Dialect::SQLServer)
        eat(";");
      else
        need(";");
      return id;
    }
    const bool tsqlCursorDeclaration = lexed.dialect == Dialect::SQLServer && is("DECLARE") &&
        token(1).kind != TokenKind::Parameter &&
        (is("CURSOR", 2) || is("INSENSITIVE", 2) || is("SCROLL", 2));
    if (tsqlCursorDeclaration && completionSite && begin < completionSite->offset &&
        completionSite->sqlServerDeclaredCursors.size() < 1024)
      completionSite->sqlServerDeclaredCursors.emplace(token(1).value, is("GLOBAL", 3));
    const bool tsqlCursor = lexed.dialect == Dialect::SQLServer &&
        (tsqlCursorDeclaration || is("OPEN") || is("FETCH") || is("CLOSE") || is("DEALLOCATE") ||
         (is("SET") && token(1).kind == TokenKind::Parameter && is("=", 2) && is("CURSOR", 3)));
    if (lexed.dialect == Dialect::SQLServer && is("DECLARE") &&
        token(1).kind == TokenKind::Parameter &&
        (is("TABLE", 2) || (is("AS", 2) && is("TABLE", 3)))) {
      n.kind = ProceduralKind::SqlServerTableDeclaration;
      n.expression = statementExpression();
      statementEnd();
      n.origin.end = tokens[at - 1].range.end;
      return node(std::move(n));
    }
    if (lexed.dialect == Dialect::SQLServer && is("DECLARE") && !tsqlCursorDeclaration) {
      const auto old = pendingDeclarations.size();
      variableDeclaration(true);
      while (eat(",")) variableDeclaration(false);
      const auto first = pendingDeclarations.begin() + old;
      if (first + 1 == pendingDeclarations.end()) {
        const auto id = *first;
        pendingDeclarations.resize(old);
        return id;
      }
      n.kind = ProceduralKind::Block;
      n.children.assign(first, pendingDeclarations.end());
      pendingDeclarations.resize(old);
      n.origin.end = tokens[at - 1].range.end;
      for (const auto id : n.children)
        out.ast.symbols[out.ast.nodes[id].target].origin.end = token().range.begin;
      return node(std::move(n));
    }
    if (my && is("HANDLER"))
      fail("HANDLER is not permitted inside MySQL or MariaDB stored programs", DiagnosticCode::InvalidQueryShape);
    if (my && (is("LOCK") || is("UNLOCK")) && (is("TABLES", 1) || is("TABLE", 1)))
      fail("LOCK TABLES and UNLOCK TABLES are unavailable in MySQL-family stored programs",
           DiagnosticCode::InvalidQueryShape);
    const bool nativeMySql = lexed.dialect == Dialect::MySQL || lexed.dialect == Dialect::MariaDB;
    const bool restrictedMySql = nativeMySql && (out.ast.function || out.ast.mySqlTrigger);
    const bool mysqlStandaloneQuery = [&] {
      if (lexed.dialect != Dialect::MySQL || lexed.options.extension != SqlExtension::None) return false;
      std::size_t lead = 0;
      while (lead < lexed.options.limits.nesting && is("(", lead)) ++lead;
      return is("TABLE", lead) || (is("VALUES", lead) && is("ROW", lead + 1)) ||
             (lead && (is("SELECT", lead) || is("WITH", lead)));
    }();
    if (nativeMySql && (is("USE") || (is("ALTER") && is("VIEW", 1)) ||
                        (is("LOAD") && (is("DATA", 1) || is("XML", 1)))))
      fail(token().value + " is unavailable in MySQL-family stored programs", DiagnosticCode::InvalidQueryShape);
    const bool mysqlAlterTable = nativeMySql && is("ALTER") && is("TABLE", 1);
    const bool triggerDdl = out.ast.mySqlTrigger &&
        (((is("CREATE") || (is("DROP") && !is("PREPARE", 1))) && !is("TEMPORARY", 1)) ||
         is("ALTER") || is("RENAME"));
    if (restrictedMySql && (is("TRUNCATE") || is("FLUSH") || mysqlAlterTable || triggerDdl))
      fail("implicit commit is unavailable inside a MySQL-family stored function or trigger",
           DiagnosticCode::InvalidQueryShape);
    const bool mysqlInspection = nativeMySql && (is("SHOW") || is("DESCRIBE") || is("DESC") || is("EXPLAIN"));
    const bool mysqlDo = is("DO") &&
        hasFeatureGrammar({lexed.dialect, lexed.options.extension}, SqlFeature::MySqlDo);
    const bool tsqlTransaction = lexed.dialect == Dialect::SQLServer &&
        (tsqlBeginTransaction || is("COMMIT") || is("ROLLBACK") || is("SAVE"));
    // Keep the bare procedure commands as SQL nodes so transaction
    // lowering owns their semantics and original source positions.
    const bool gaussTransaction = out.ast.gaussProcedure && (is("COMMIT") || is("ROLLBACK")) && is(";", 1);
    const bool splTransaction = out.ast.edbSpl && (is("COMMIT") || is("ROLLBACK") || is("SAVEPOINT"));
    // Keep Oracle control statements as nested SQL nodes. The transaction
    // parser validates the control form and owns the savepoint identifier.
    if (lexed.dialect == Dialect::Oracle && is("SET") && completionSite &&
        token(1).range.begin == completionSite->offset)
      completionSite->keywords = {"TRANSACTION"};
    const bool oracleTransaction = lexed.dialect == Dialect::Oracle &&
        (is("COMMIT") || is("ROLLBACK") || is("SAVEPOINT") || (is("SET") && is("TRANSACTION", 1)));
    const bool transaction = tsqlTransaction || splTransaction || gaussTransaction || oracleTransaction ||
        (my && ((is("START") && is("TRANSACTION", 1)) || is("COMMIT") || is("ROLLBACK")));
    if (transaction && restrictedMySql)
      fail("transaction control is unavailable in stored functions and triggers", DiagnosticCode::InvalidQueryShape);
    if (tsqlTransaction && out.ast.function)
      fail("transaction control is unavailable in a T-SQL function", DiagnosticCode::InvalidQueryShape);
    const bool tsqlExec = lexed.dialect == Dialect::SQLServer && (is("EXEC") || is("EXECUTE"));
    const bool tsqlXmlWrite = lexed.dialect == Dialect::SQLServer && is("SET") &&
                              token(1).kind == TokenKind::Parameter && is(".", 2);
    const bool tsqlSet = lexed.dialect == Dialect::SQLServer && is("SET") &&
        (out.ast.anonymousBlock || sqlServerSetSpelling(structuralSpelling(token(1)), false) ||
         (is("STATISTICS", 1) && sqlServerSetSpelling(structuralSpelling(token(2)), true)));
    const bool pgCursor = lexed.dialect == Dialect::PostgreSQL && !out.ast.edbSpl &&
        (is("OPEN") || is("FETCH") || is("CLOSE") || is("MOVE")) &&
        !is(":=", 1) && !is("=", 1) && !is(".", 1);
    const bool pgNotification = lexed.dialect == Dialect::PostgreSQL &&
        (is("LISTEN") || is("NOTIFY") || is("UNLISTEN")) &&
        (token(1).kind == TokenKind::Word || token(1).kind == TokenKind::Identifier || is("*", 1));
    const bool cursor = pgCursor || ((my || lexed.dialect == Dialect::Oracle || out.ast.edbSpl) &&
                        (is("OPEN") || is("FETCH") || is("CLOSE")));
    const bool signal = my && (is("SIGNAL") || is("RESIGNAL"));
    const bool preparedDialect=lexed.dialect==Dialect::MySQL || lexed.dialect==Dialect::MariaDB;
    const bool prepared=preparedDialect && (is("PREPARE") || is("EXECUTE") || is("DEALLOCATE") ||
        (is("DROP") && (is("PREPARE",1) || (completionSite && token(1).range.begin==completionSite->offset))));
    if (prepared && restrictedMySql)
      fail("dynamic prepared statements are unavailable in stored functions and triggers", DiagnosticCode::InvalidQueryShape);
    const bool pgExecute = lexed.dialect == Dialect::PostgreSQL && !out.ast.edbSpl && is("EXECUTE") &&
                           !is(":=", 1) && !is("=", 1) && !is(".", 1);
    const bool oracleExecute = (lexed.dialect == Dialect::Oracle || out.ast.edbSpl) && is("EXECUTE") &&
        (is("IMMEDIATE", 1) || (completionSite && token(1).range.begin == completionSite->offset));
    const bool firebirdExecuteProcedure = firebird() && is("EXECUTE") && is("PROCEDURE", 1);
    if (mariaPl && (is("REPEAT") || is("LEAVE") || is("ITERATE")))
      fail("MariaDB Oracle-mode loops use LOOP, EXIT and CONTINUE");
    if ((!plLoop && (is("FOR") || is("EXIT") ||
                     (lexed.dialect != Dialect::SQLServer && is("CONTINUE")))) ||
        (!plLoop && !my && is("LOOP")) || (!my && (is("REPEAT") || is("LEAVE") || is("ITERATE"))) ||
        (!prepared && !tsqlExec && !pgExecute && !oracleExecute && !firebirdExecuteProcedure &&
         (is("EXECUTE") || is("EXEC"))) || (!cursor && !tsqlCursor && (is("OPEN") || is("FETCH") || is("CLOSE"))) ||
        (lexed.dialect != Dialect::PostgreSQL && !mariaPl && is("RAISE") && !is(";", 1)) ||
        (!signal && (is("SIGNAL") || is("RESIGNAL"))) ||
        (!transaction && (is("COMMIT") || is("ROLLBACK"))))
      fail("procedural construct " + token().value +
               " requires a dedicated control-flow/exception/transaction "
               "mapping",
           DiagnosticCode::UnsupportedSyntax);
    if (cursor) {
      if (my) cursorStatement(n);
      else if (pgCursor) postgresCursorStatement(n);
      else oracleCursorStatement(n);
    } else if (signal) {
      mysqlSignal(n);
    } else if (my && is("GET")) {
      getMySqlDiagnostics(n);
    } else if (lexed.dialect == Dialect::SQLServer && token().kind == TokenKind::Word &&
        token(1).kind == TokenKind::Word && is("SET") && is("NOCOUNT", 1)) {
      if (out.ast.function)
        fail("SET NOCOUNT is unavailable in T-SQL functions");
      take();
      take();
      if (token().kind != TokenKind::Word || (!is("ON") && !is("OFF")))
        fail("SET NOCOUNT requires ON or OFF");
      n.kind = eat("ON") ? ProceduralKind::SetNoCountOn : ProceduralKind::SetNoCountOff;
      if (n.kind == ProceduralKind::SetNoCountOff)
        need("OFF");
      eat(";");
    } else if (eat("IF")) {
      n.kind = ProceduralKind::If;
      const bool tsql = lexed.dialect == Dialect::SQLServer;
      n.expression = tsql ? sqlServerControlPredicate() : expressionUntil({"THEN"});
      if (completionRecovery && (lexed.dialect == Dialect::Oracle || mariaPl || out.ast.mySqlTrigger ||
                                 out.ast.sqlServerTrigger) && token().kind == TokenKind::End) {
        n.origin.end = n.expression.end;
        return node(std::move(n));
      }
      if (tsql) {
        n.children.push_back(statement());
        if (eat("ELSE"))
          n.otherwise.push_back(statement());
        eat(";");
      } else {
        need("THEN");
        n.children = list({"ELSE", "ELSEIF", "ELSIF", "END"}, RoutineEnd::If);
        std::vector<ProceduralAstNode> alternatives;
        while (is("ELSIF") || is("ELSEIF")) {
          if ((mysqlPsm && !is("ELSEIF")) ||
              ((lexed.dialect == Dialect::Oracle || mariaPl) && !is("ELSIF")))
            fail("this dialect uses a different ELSIF/ELSEIF spelling");
          if (alternatives.size() >=
              std::min<std::size_t>(256, lexed.options.limits.nesting))
            fail("conditional alternative budget exceeded",
                 DiagnosticCode::ResourceLimit);
          ProceduralAstNode branch;
          branch.kind = ProceduralKind::If;
          branch.scope = scope;
          branch.origin.begin = take().range.begin;
          branch.expression = expressionUntil({"THEN"});
          need("THEN");
          branch.children = list({"ELSE", "ELSIF", "ELSEIF", "END"}, RoutineEnd::If);
          alternatives.push_back(std::move(branch));
        }
        if (eat("ELSE"))
          n.otherwise = list({"END"}, RoutineEnd::If);
        need("END");
        need("IF");
        need(";");
        for (auto it = alternatives.rbegin(); it != alternatives.rend(); ++it) {
          it->otherwise = std::move(n.otherwise);
          it->origin.end = tokens[at - 1].range.end;
          n.otherwise = {node(std::move(*it))};
        }
      }
    } else if (eat("CASE")) {
      caseStatement(n);
    } else if (eat("FOR")) {
      if (queryForAhead()) queryFor(n);
      else numericFor(n);
    } else if (lexed.dialect == Dialect::Oracle && is("FORALL") && !is(":=", 1) && !is("=", 1)) {
      n.origin.end = take().range.end;
      oracleForall(n);
    } else if (lexed.dialect == Dialect::PostgreSQL && eat("FOREACH")) {
      postgresArrayFor(n);
    } else if (lexed.dialect == Dialect::PostgreSQL && is("GET") &&
               (is("DIAGNOSTICS", 1) || is("CURRENT", 1) || is("STACKED", 1))) {
      getDiagnostics(n);
    } else if (postgresDiagnosticWord("ASSERT")) {
      take();
      postgresAssert(n);
    } else if (mariaPl && eat("RAISE")) {
      if (is(";")) {
        n.kind = ProceduralKind::Rethrow;
      } else {
        n.kind = ProceduralKind::MySqlSignal;
        n.conditions.push_back(mariaPlCondition(false));
      }
      need(";");
    } else if (postgresDiagnosticWord("RAISE") || (lexed.dialect == Dialect::Oracle && is("RAISE"))) {
      take();
      if (lexed.dialect == Dialect::PostgreSQL && !is(";")) {
        postgresRaise(n);
      } else {
        if (!handlerDepth) fail("bare RAISE requires an active exception handler", DiagnosticCode::InvalidQueryShape);
        n.kind = ProceduralKind::Rethrow;
        need(";");
      }
    } else if (lexed.dialect == Dialect::SQLServer && token().kind == TokenKind::Word && eat("PRINT")) {
      if (out.ast.function)
        failAt(tokens[at - 1].range, "PRINT is not allowed in SQL Server functions",
               DiagnosticCode::InvalidQueryShape);
      n.kind = ProceduralKind::TsqlPrint;
      n.expression = statementExpression(true);
      statementEnd(true);
    } else if (lexed.dialect == Dialect::SQLServer && is("THROW")) {
      tsqlThrow(n);
    } else if (eat("REPEAT")) {
      n.kind = ProceduralKind::Repeat;
      beginLoop(n);
      n.children = list({"UNTIL", "END"});
      if (n.children.empty()) fail("REPEAT requires at least one body statement");
      need("UNTIL");
      n.expression = expressionUntil({"END"});
      endLoop(n, "REPEAT");
    } else if (eat("LOOP")) {
      n.kind = ProceduralKind::Loop;
      beginLoop(n);
      n.children = list({"END"}, RoutineEnd::Loop);
      if (my && n.children.empty()) fail("MySQL LOOP requires a body statement");
      endLoop(n, "LOOP");
    } else if (is("EXIT") || is("CONTINUE") || is("LEAVE") || is("ITERATE") ||
               (lexed.dialect == Dialect::SQLServer && is("BREAK"))) {
      loopJump(n, mysqlPsm);
    } else if (eat("WHILE")) {
      n.kind = ProceduralKind::While;
      beginLoop(n);
      const bool tsql = lexed.dialect == Dialect::SQLServer;
      n.expression = tsql ? sqlServerControlPredicate() :
          expressionUntil({mysqlPsm ? "DO" : "LOOP"});
      if (tsql) {
        if (completionRecovery && out.ast.sqlServerTrigger && token().kind == TokenKind::End) {
          jumpTargets.pop_back();
          n.origin.end = n.expression.end;
          return node(std::move(n));
        }
        n.children.push_back(statement());
        eat(";");
        jumpTargets.pop_back();
      } else {
        need(mysqlPsm ? "DO" : "LOOP");
        const auto closingKeyword = mysqlPsm ? RoutineEnd::While : RoutineEnd::Loop;
        n.children = list({"END"}, closingKeyword);
        endLoop(n, std::string(routineEndKeyword(closingKeyword)));
      }
    } else if (oracleExecute) {
      take();
      completionKeywords({"IMMEDIATE"});
      need("IMMEDIATE");
      n.kind = ProceduralKind::ExecuteDynamic;
      oracleDynamicCommand(n, false, bulkIndex != 0);
      statementEnd();
    } else if (pgExecute) {
      need("EXECUTE");
      n.kind = ProceduralKind::ExecuteDynamic;
      postgresDynamicCommand(n, true);
      need(";");
    } else if (eat("RETURN")) {
      if (out.ast.mySqlTrigger)
        failAt(tokens[at - 1].range, "RETURN is unavailable in MySQL triggers; use LEAVE for a labeled block",
               DiagnosticCode::InvalidQueryShape);
      const bool pg = lexed.dialect == Dialect::PostgreSQL;
      n.kind = ProceduralKind::Return;
      if (pg && completionSite && completionSite->offset == token().range.begin && out.ast.postgresSetReturning)
        completionSite->keywords = {"NEXT", "QUERY"};
      if (pg && (is("NEXT") || is("QUERY"))) {
        if (!out.ast.postgresSetReturning)
          fail("RETURN NEXT and RETURN QUERY require a set-returning function", DiagnosticCode::InvalidQueryShape);
        n.kind = eat("NEXT") ? ProceduralKind::ReturnNext : ProceduralKind::ReturnQuery;
        if (n.kind == ProceduralKind::ReturnQuery) {
          need("QUERY");
          if (completionSite && completionSite->offset == token().range.begin)
            completionSite->returnQueryStart = true;
        }
      }
      if (my && out.ast.function && (is("SELECT") || is("WITH")))
        fail("a query in RETURN must be parenthesized as a scalar subquery");
      if (n.kind == ProceduralKind::ReturnQuery && eat("EXECUTE"))
        postgresDynamicCommand(n, false);
      else if (!is(";") && !(lexed.dialect == Dialect::SQLServer &&
               (sqlServerScalarStops().count(structuralSpelling(token())) ||
                token().kind == TokenKind::End)))
        n.expression = statementExpression(true);
      statementEnd(true);
      const bool value = n.expression.begin != n.expression.end;
      if (pg && n.kind == ProceduralKind::ReturnQuery && !value)
        fail("RETURN QUERY requires a row-producing SQL statement");
      if (pg && n.kind == ProceduralKind::ReturnNext &&
          value == postgresRoutineHasOutputParameters(out.ast))
        fail(value ? "RETURN NEXT with output parameters takes no expression"
                   : "RETURN NEXT requires a value without output parameters",
             DiagnosticCode::InvalidQueryShape);
      if (n.kind == ProceduralKind::Return && functionContext()) {
        const bool bare = pg && postgresFunctionAllowsBareReturn(out.ast);
        if (bare == value)
          fail(bare ? "this PostgreSQL function requires RETURN without an expression"
                    : "scalar function RETURN requires a value",
               bare ? DiagnosticCode::InvalidQueryShape : DiagnosticCode::ExpectedToken);
      }
      if (!functionContext() && value && lexed.dialect != Dialect::SQLServer)
        fail("procedure RETURN values are dialect-specific", DiagnosticCode::UnsupportedSyntax);
    } else if (my && is("DO") && is("0", 1) && (is(";", 2) || (eventBody && token(2).kind == TokenKind::End))) {
      n.kind = ProceduralKind::Null;
      need("DO");
      need("0");
      if (!eventBody || token().kind != TokenKind::End) need(";");
    } else if (eat("NULL")) {
      n.kind = ProceduralKind::Null;
      need(";");
    } else if (lexed.dialect == Dialect::PostgreSQL && eat("PERFORM")) {
      n.kind = ProceduralKind::Sql;
      n.discardRows = true;
      n.expression = statementExpression();
      if (n.expression.begin == n.expression.end) fail("PERFORM requires a query expression");
      statementEnd();
    } else if (is("SELECT") || is("INSERT") || is("UPDATE") || is("DELETE") ||
               (mysql(lexed.dialect) && is("REPLACE")) ||
               ((out.ast.mysqlEvent || nativeMySql) && is("TRUNCATE")) || mysqlDo || mysqlInspection ||
               mysqlStandaloneQuery || mysqlAlterTable ||
               is("WITH") || is("CALL") || is("MERGE") || firebirdExecuteProcedure || firebirdSession ||
               (lexed.dialect == Dialect::PostgreSQL &&
                ((is("WAIT") && is("FOR", 1)) ||
                 (is("REFRESH") && is("MATERIALIZED", 1) && is("VIEW", 2) &&
                  !is(":=", 3) && !is("=", 3)) ||
                 (is("ALTER") && is("SYSTEM", 1) && usesCoreSqlGrammar(lexed.options.extension)) ||
                 ((is("REPACK") || is("REINDEX")) && !is(":=", 1) && !is("=", 1) && !is(".", 1)))) ||
               ((lexed.dialect == Dialect::Oracle || lexed.dialect == Dialect::PostgreSQL) &&
                is("LOCK") && (is("TABLE", 1) || (lexed.dialect == Dialect::PostgreSQL &&
                     !is(":=", 1) && !is("=", 1) && !is(".", 1)))) ||
               transaction || prepared || tsqlExec || tsqlCursor || pgNotification || tsqlXmlWrite || tsqlSet) {
      n.kind = ProceduralKind::Sql;
      if (dameng() && is("CALL")) n.oracleProcedureInvocation = OracleProcedureInvocation::ExplicitCall;
      if (tsqlXmlWrite) n.sqlServerOperation = SqlServerScalarOperator::XmlModify;
      const auto first = at;
      n.expression = statementExpression();
      const auto end = at;
      if (prepared) preparedCompletion(first,end);
      at = first;
      if (firebirdExecuteProcedure) {
        n.firebirdProcedureCall = true;
        firebirdProcedureTargets(n, end);
      } else if (firebird() && (is("INSERT") || is("UPDATE") || is("DELETE") || is("MERGE")))
        firebirdReturningTargets(n, end);
      else
        selectTargets(n, first, end);
      at = end;
      if (!eventBody || token().kind != TokenKind::End) statementEnd();
    } else if (oracleIndexedFieldWrite(n) || oracleCollectionWrite(n) || oracleProcedureInvocation(n)) {
      // Its arguments are bound with the enclosing procedural scope.
    } else if (my && eat("SET")) {
      return mysqlSetAssignments(std::move(n), eventBody);
    } else {
      const bool set = eat("SET");
      const bool tsql = lexed.dialect == Dialect::SQLServer;
      if (!set && (mysqlPsm || tsql))
        fail("use SET for a variable assignment");
      if (tsql && token().kind != TokenKind::Parameter)
        fail("expected a local SQL Server variable beginning with @");
      n.target = scalarTarget("assignment", &n);
      if (tsql) {
        const auto operation = token().kind == TokenKind::Symbol ? sqlServerScalarOperator(token().value) : std::nullopt;
        if (!operation) fail("expected a SQL Server assignment operator");
        n.sqlServerOperation = *operation;
        take();
      } else if (mariaPl && !set) {
        need(":=");
      } else if (!eat("=") && (firebird() || !eat(":="))) {
        fail("expected assignment operator");
      }
      n.kind = ProceduralKind::Assign;
      n.expression = statementExpression(true);
      statementEnd(true);
    }
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }

auto RoutineParser::oracleIndexedFieldWrite(ProceduralAstNode &n) -> bool {
    if (lexed.dialect != Dialect::Oracle || lexed.options.extension != SqlExtension::None) return false;
    const auto isName = [&](std::size_t i) {
      return token(i).kind == TokenKind::Word || token(i).kind == TokenKind::Identifier;
    };
    if (!isName(0)) return false;
    std::size_t next = 1;
    while (is(".", next) && isName(next + 1)) {
      if ((next & 255u) == 1) checkStop(lexed);
      next += 2;
    }
    if (!is("(", next)) return false;
    bool complex = next > 3;
    std::size_t depth = 0;
    for (; token(next).kind != TokenKind::End; ++next) {
      if ((next & 255u) == 0) checkStop(lexed);
      if (is(";", next)) return false;
      if (!depth && is(":=", next)) break;
      if (is("(", next)) {
        ++depth;
      } else if (is(")", next)) {
        if (!depth) return false;
        if (--depth == 0 && (is(".", next + 1) || is("(", next + 1))) complex = true;
      }
    }
    if (!complex && is(".", 1)) {
      const auto &name = token();
      const auto local = find(canonicalIdentifier(lexed.dialect, name.value, name.kind == TokenKind::Identifier));
      complex = local && out.ast.symbols.at(local).record;
    }
    if (!complex || !is(":=", next)) return false;
    ProceduralAstNode destination;
    destination.kind = ProceduralKind::OracleAssignmentTarget;
    destination.scope = scope;
    destination.origin = destination.expression = expressionUntil({":=", ";"});
    need(":=");
    n.kind = ProceduralKind::Assign;
    n.oracleAssignmentTarget = node(std::move(destination));
    n.expression = statementExpression(true);
    statementEnd(true);
    return true;
  }

auto RoutineParser::oracleCollectionWrite(ProceduralAstNode &n) -> bool {
    if (lexed.dialect != Dialect::Oracle || lexed.options.extension != SqlExtension::None) return false;
    const auto isName = [&](std::size_t index) {
      return token(index).kind == TokenKind::Word || token(index).kind == TokenKind::Identifier;
    };
    const bool qualified = is(".", 1) && isName(2);
    if (!isName(0) || !is("(", qualified ? 3 : 1)) return false;
    const auto spelling = [&](std::size_t index) {
      const auto &part = token(index);
      return canonicalIdentifier(lexed.dialect, part.value, part.kind == TokenKind::Identifier);
    };
    const auto id = qualified ? qualifiedLocal(spelling(0), spelling(2)) : find(spelling(0));
    if (!id) return false;
    const auto &target = out.ast.symbols.at(id);
    const auto *declared = &target;
    while (!declared->oracleCollectionType && declared->typeSource && declared->typeSourceFields.empty())
      declared = &out.ast.symbols.at(declared->typeSource);
    if (!declared->oracleCollectionType && !oracleSystemCollection(declared->type.name)) return false;
    const auto destination = token().range;
    take();
    if (qualified) {
      need(".");
      take();
    }
    need("(");
    ProceduralAstNode index;
    index.kind = ProceduralKind::OracleCollectionIndex;
    index.scope = scope;
    index.target = id;
    index.origin = index.expression = expressionUntil({",", ")"});
    if (is(",")) fail("a collection subscript requires one index", DiagnosticCode::InvalidQueryShape);
    need(")");
    need(":=");
    if (!routineSymbolWritable({lexed.dialect, lexed.options.extension}, target))
      failAt(destination, "assignment cannot write to a read-only collection", DiagnosticCode::InvalidQueryShape);
    n.kind = ProceduralKind::Assign;
    n.target = id;
    n.oracleCollectionIndex = node(std::move(index));
    n.expression = statementExpression(true);
    statementEnd(true);
    return true;
  }

void RoutineParser::postgresParameter(ProceduralSymbol &parameter) {
    const bool explicitMode = postgresArgumentMode(parameter);
    const auto start = at;
    parameter.type = type(parameter.typeSource, TypeUse::Signature);
    if (is(",") || is(")") || is("DEFAULT") || is("=") ||
        token().kind == TokenKind::End)
      return;
    // A type parser consumes native multiword or qualified types before
    // deciding whether the first token was a parameter name.
    at = start;
    parameter.name = name();
    if (!explicitMode) postgresArgumentMode(parameter);
    parameter.type = type(parameter.typeSource, TypeUse::Signature);
  }

void RoutineParser::postgresResult() {
    if (eat("SETOF")) {
      out.ast.postgresSetReturning = true;
    } else if (eat("TABLE")) {
      out.ast.postgresSetReturning = true;
      for (const auto id : out.ast.parameters)
        if (out.ast.symbols[id].mode != ParameterMode::In)
          fail("RETURNS TABLE cannot be combined with OUT or INOUT arguments",
               DiagnosticCode::InvalidQueryShape);
      const auto start = tokens[at - 1].range.begin;
      need("(");
      std::set<std::string> columns;
      do {
        if (columns.size() >= lexed.options.limits.columnsPerQuery)
          fail("RETURNS TABLE column budget exceeded", DiagnosticCode::ResourceLimit);
        RoutineOutputColumn column;
        column.origin.begin = token().range.begin;
        column.name = name(false);
        if (!columns.insert(column.name).second || find(column.name))
          failAt({column.origin.begin, tokens[at - 1].range.end},
                 "duplicate result column: " + column.name, DiagnosticCode::DuplicateAlias);
        ProceduralSymbolId localType = 0;
        column.type = type(localType, TypeUse::Signature);
        column.origin.end = column.type.origin.end;
        out.ast.postgresOutputColumns.push_back(std::move(column));
      } while (eat(","));
      need(")");
      out.ast.result.name = {"record"};
      out.ast.result.origin = {start, tokens[at - 1].range.end};
      return;
    }
    out.ast.result = type(out.ast.resultTypeSource, TypeUse::Signature);
  }

auto RoutineParser::damengParameterMode(bool inputOnly) -> ParameterMode {
    if (atCompletionSite()) {
      if (inputOnly) completionSite->damengParameterModes = {"IN"};
      else completionSite->damengParameterModes = {"IN", "OUT", "IN OUT", "OUT IN"};
    }
    if (eat("IN")) {
      if (!inputOnly && atCompletionSite()) completionSite->damengParameterModes = {"OUT"};
      return eat("OUT") ? ParameterMode::InOut : ParameterMode::In;
    }
    if (eat("OUT")) {
      if (!inputOnly && atCompletionSite()) completionSite->damengParameterModes = {"IN"};
      return eat("IN") ? ParameterMode::InOut : ParameterMode::Out;
    }
    return ParameterMode::In;
  }

void RoutineParser::parameters(std::vector<ProceduralSymbolId> &parameters, bool oracleLocal) {
    const bool tsql = lexed.dialect == Dialect::SQLServer;
    const bool parens = eat("(");
    if (tsql && !parens && !out.ast.function && atCompletionSite() && token().kind != TokenKind::Parameter)
      return; // WITH / AS are legal here on a parameterless procedure.
    if (!parens && (!tsql || is("AS") || is("WITH")))
      return;
    if (parens && eat(")")) {
      if (lexed.dialect == Dialect::Oracle)
        failAt(tokens[at - 1].range, "omit the parameter list for an Oracle routine without parameters",
               DiagnosticCode::ExpectedToken);
      return;
    }
    bool variadicInputSeen = false;
    while (token().kind != TokenKind::End) {
      if (dameng() && parameters.size() >= damengModuleParameterLimit)
        fail("a Dameng module accepts at most 2100 parameters", DiagnosticCode::InvalidQueryShape);
      ProceduralSymbol p;
      p.kind = SymbolKind::Parameter;
      p.origin.begin = token().range.begin;
      if (lexed.dialect == Dialect::PostgreSQL) {
        postgresParameter(p);
        if (variadicInputSeen && p.mode != ParameterMode::Out)
          failAt({p.origin.begin, p.type.origin.end}, "VARIADIC must be the last input parameter",
                 DiagnosticCode::InvalidQueryShape);
        if (p.postgresVariadic) {
          variadicInputSeen = true;
          const auto &parts = p.type.name;
          const auto name = parts.empty() ? std::string_view{} : std::string_view(parts.back());
          const bool polymorphic = (parts.size() == 1 || (parts.size() == 2 && parts.front() == "pg_catalog")) &&
              (name == "any" || name == "anyarray" || name == "anycompatiblearray");
          const auto type = resolveDeclaredType(p.type, lexed.dialect, TypeUse::Signature).type;
          if (!p.type.arrayDimensions && !polymorphic && type.family != TypeFamily::Unknown)
            failAt(p.type.origin, "VARIADIC requires an array type", DiagnosticCode::InvalidQueryShape);
        }
      } else {
        if (!tsql && lexed.dialect != Dialect::Oracle && !mariaOracle()) {
          if (eat("INOUT"))
            p.mode = ParameterMode::InOut;
          else if (eat("OUT"))
            p.mode = ParameterMode::Out;
          else
            eat("IN");
        }
        if (lexed.dialect == Dialect::SQLServer && atCompletionSite())
          completionSite->sqlServerDeclarationName = true;
        if (lexed.dialect == Dialect::SQLServer && token().kind != TokenKind::Parameter)
          fail("expected a Transact-SQL parameter beginning with @");
        p.name = name();
        if (tsql) {
          eat("AS");
          // The type parser consumes both parts in one operation. Remember
          // the parameter slot even when the caret follows the owner dot.
          if (completionSite && (atCompletionSite() ||
              (is(".", 1) && token(2).range.begin == completionSite->offset))) {
            completionSite->sqlServerParameterType = true;
            completionSite->declarationType = true;
          }
        }
        if (dameng()) {
          p.mode = damengParameterMode();
          if (atCompletionSite()) completionSite->declarationType = true;
        } else if (lexed.dialect == Dialect::Oracle || mariaOracle()) {
          if (eat("IN")) {
            if (eat("OUT")) p.mode = ParameterMode::InOut;
          } else if (eat("OUT"))
            p.mode = ParameterMode::Out;
        }
        if ((out.ast.oraclePackageBody || oracleLocal) && p.mode != ParameterMode::In) p.nocopy = eat("NOCOPY");
        p.type = type(p.typeSource, TypeUse::Signature, nullptr, &p.typeSourceFields, false, &p.mariaDbRowType);
        if (lexed.dialect == Dialect::SQLServer) {
          const auto declared = resolveDeclaredType(p.type, Dialect::SQLServer, TypeUse::Signature);
          const bool tableTypeCandidate = declared.type.family == TypeFamily::Unknown &&
              p.type.name.size() <= 2 && p.type.arguments.empty() && p.type.modifiers.empty();
          if (atCompletionSite()) {
            // Only narrow the alternatives with positive catalog evidence.
            // Unknown user types still need useful offline completions.
            const auto known = tableTypeCandidate && catalog && resolution
                ? catalog->findSqlServerType(*resolution, p.type.name) : std::nullopt;
            const bool table = known && known->sqlServerTableType;
            const bool allowReadOnly = tableTypeCandidate && lexed.options.sqlServerAtLeast(10) &&
                                       (!known || table);
            if (allowReadOnly) completionKeywords({"READONLY"});
            completionSite->sqlServerNeedsReadOnly = table && allowReadOnly;
            if (!table && !out.ast.function) completionSite->keywords.emplace_back("OUTPUT");
          }
          if (eat("READONLY")) {
            if (!lexed.options.sqlServerAtLeast(10))
              failAt(tokens[at - 1].range, "table-valued parameters require SQL Server 2008 or later",
                     DiagnosticCode::UnsupportedVersion);
            if (!tableTypeCandidate || p.mode != ParameterMode::In)
              failAt(tokens[at - 1].range, "READONLY requires a named table type and an input parameter",
                     DiagnosticCode::InvalidQueryShape);
            p.sqlServerReadOnly = p.sqlServerTableVariable = true;
            if (is("OUTPUT") || is("OUT"))
              fail("a table-valued parameter cannot be declared OUTPUT", DiagnosticCode::InvalidQueryShape);
          }
        }
        if (!tsql && (eat("OUTPUT") || eat("OUT"))) p.mode = ParameterMode::InOut;
      }
      p.record = p.mariaDbRowType || (p.typeSourceFields.empty() && recordType(p.type, p.typeSource));
      resolveOracleVariableType(p);
      if ((!tsql && (eat("DEFAULT") || eat(":="))) || (!mariaOracle() && eat("="))) {
        if (mariaOracle() && !lexed.options.mariaDbAtLeast(11, 8))
          failAt(tokens[at - 1].range, "MariaDB routine parameter defaults require 11.8", DiagnosticCode::UnsupportedVersion);
        if (p.sqlServerReadOnly)
          fail("a table-valued parameter cannot have a scalar default", DiagnosticCode::InvalidQueryShape);
        p.initializer = expressionUntil(lexed.dialect == Dialect::SQLServer ?
            std::set<std::string>{",", ")", "AS", "WITH", "READONLY", "OUT", "OUTPUT"} : std::set<std::string>{",", ")"});
        if (lexed.dialect == Dialect::SQLServer && is("READONLY"))
          fail("a table-valued parameter cannot have a scalar default", DiagnosticCode::InvalidQueryShape);
      }
      // In @p INT = 0 OUTPUT, OUTPUT qualifies the formal, not the
      // default expression. WITH starts a separate module option list.
      if (tsql && (is("OUTPUT") || is("OUT"))) {
        if (out.ast.function)
          fail("T-SQL function parameters cannot be OUTPUT", DiagnosticCode::InvalidQueryShape);
        take();
        p.mode = ParameterMode::InOut;
        if (is("READONLY")) fail("a table-valued parameter cannot be declared OUTPUT", DiagnosticCode::InvalidQueryShape);
      }
      p.origin.end = token().range.begin;
      parameters.push_back(declare(p));
      if (!eat(","))
        break;
    }
    if (parens)
      need(")");
  }

auto RoutineParser::sqlRoutineLanguage() -> bool {
    if (out.ast.anonymousBlock && !edbProfile())
      completionKeywords({"plpgsql"});
    else if (edbProfile())
      completionKeywords({"SQL", "plpgsql", "edbspl"});
    else
      completionKeywords({"SQL", "plpgsql"});
    postgresLanguageWritten = true;
    if (edbProfile() && (is("EDBSPL") ||
        ((token().kind == TokenKind::Identifier || token().kind == TokenKind::String) &&
         asciiUpper(token().value) == "EDBSPL"))) {
      take();
      out.ast.edbSpl = true;
      return false;
    }
    if (eat("SQL")) return true;
    if (eat("PLPGSQL")) return false;
    if (token().kind == TokenKind::String || token().kind == TokenKind::Identifier) {
      const auto language = asciiUpper(token().value);
      if (language == "SQL" || language == "PLPGSQL") {
        take();
        return language == "SQL";
      }
    }
    fail("this routine compiler supports LANGUAGE SQL and LANGUAGE plpgsql",
         DiagnosticCode::UnsupportedSyntax);
  }

void RoutineParser::dynamicDestinationList(std::vector<ProceduralWriteTarget> &targets, std::string_view action,
                              bool oracleBulk) {
    do {
      if (targets.size() >= lexed.options.limits.columnsPerQuery)
        fail("dynamic SQL target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      targets.push_back(dynamicDestination(action));
      const auto range = targets.back().origin;
      if (oracleBulk && completionSite && range.begin <= completionSite->offset && completionSite->offset < range.end)
        completionSite->oracleBulkDestination = true;
    } while (eat(","));
    if (targets.size() > 1)
      for (const auto &target : targets)
        if (target.symbol && out.ast.symbols[target.symbol].record && !target.field)
          failAt(target.origin, "a record must be the sole " + std::string(action) + " target",
                 DiagnosticCode::InvalidQueryShape);
  }

void RoutineParser::firebirdDynamicCommand(ProceduralAstNode &n, bool loop) {
    completionKeywords({"STATEMENT"});
    need("STATEMENT");
    auto &command = n.firebirdDynamicSql.emplace();
    static const std::set<std::string> clauses{"WITH", "AS", "PASSWORD", "ROLE", "ON", "INTO", "DO", ";"};
    bool parameterized = false;
    if (is("(")) {
      if (completionSite && token(1).range.begin == completionSite->offset &&
          token(1).kind == TokenKind::String && (is(")", 2) || token(2).kind == TokenKind::End))
        completionSite->dynamicSqlLiteral = true;
      std::size_t parens = 1;
      for (std::size_t ahead = 1; token(ahead).kind != TokenKind::End && !is(";", ahead); ++ahead) {
        if ((ahead & 255u) == 0) checkStop(lexed);
        if (is("(", ahead)) ++parens;
        else if (is(")", ahead) && --parens == 0) {
          parameterized = is("(", ahead + 1);
          break;
        }
      }
    }
    const auto argument = [&](const std::set<std::string> &stops) {
      ProceduralAstNode value;
      value.kind = ProceduralKind::DynamicSqlArgument;
      value.scope = scope;
      value.origin = value.expression = expressionUntil(stops);
      return node(std::move(value));
    };
    if (parameterized) {
      need("(");
      n.expression = dynamicCommandExpression({")"});
      need(")");
      need("(");
      std::set<std::string> names;
      do {
        if (command.bindings.size() >= lexed.options.limits.columnsPerQuery)
          fail("Firebird EXECUTE STATEMENT argument count exceeds the limit", DiagnosticCode::ResourceLimit);
        FirebirdDynamicBinding binding;
        binding.excess = is("EXCESS") && !is(":=", 1) && eat("EXCESS");
        const bool named = binding.excess || is(":=", 1);
        if (!command.bindings.empty() && named != command.bindings.front().name.has_value())
          fail("Firebird EXECUTE STATEMENT cannot mix positional and named arguments", DiagnosticCode::InvalidQueryShape);
        if (named) {
          const auto origin = token().range;
          if (token().kind != TokenKind::Word)
            fail("Firebird dynamic parameter names must be unquoted identifiers");
          binding.name = name(false);
          if (!names.insert(*binding.name).second)
            failAt(origin, "Firebird dynamic parameter is assigned more than once", DiagnosticCode::InvalidQueryShape);
          need(":=");
        }
        binding.value = argument({",", ")"});
        command.bindings.push_back(std::move(binding));
      } while (eat(","));
      need(")");
    } else {
      n.expression = dynamicCommandExpression(clauses);
    }
    for (;;) {
      if (atCompletionSite()) {
        completionSite->keywords = {"WITH COMMON TRANSACTION", "WITH AUTONOMOUS TRANSACTION",
            "WITH CALLER PRIVILEGES", "AS USER", "PASSWORD", "ROLE", "ON EXTERNAL", "INTO"};
      }
      if (eat("WITH")) {
        if (eat("CALLER")) {
          need("PRIVILEGES");
          if (command.callerPrivileges) fail("duplicate WITH CALLER PRIVILEGES");
          command.callerPrivileges = true;
        } else {
          if (command.transaction != FirebirdDynamicTransaction::Default)
            fail("duplicate Firebird EXECUTE STATEMENT transaction option");
          command.transaction = eat("AUTONOMOUS") ? FirebirdDynamicTransaction::Autonomous
                                                  : FirebirdDynamicTransaction::Common;
          if (command.transaction == FirebirdDynamicTransaction::Common) need("COMMON");
          need("TRANSACTION");
        }
      } else if (eat("ON")) {
        need("EXTERNAL");
        if (eat("DATA")) need("SOURCE");
        if (command.dataSource) fail("duplicate ON EXTERNAL DATA SOURCE");
        command.dataSource = argument(clauses);
      } else if (eat("AS")) {
        need("USER");
        if (command.user) fail("duplicate AS USER");
        command.user = argument(clauses);
      } else if (eat("PASSWORD")) {
        if (command.password) fail("duplicate PASSWORD");
        command.password = argument(clauses);
      } else if (eat("ROLE")) {
        if (command.role) fail("duplicate ROLE");
        command.role = argument(clauses);
      } else {
        break;
      }
    }
    if (eat("INTO")) dynamicDestinationList(command.targets, "EXECUTE STATEMENT INTO");
    if (loop && command.targets.empty()) fail("FOR EXECUTE STATEMENT requires INTO targets");
  }

void RoutineParser::oracleDynamicCommand(ProceduralAstNode &n, bool openCursor, bool bulk) {
    using Destination = OracleDynamicDestination;
    using Words = std::initializer_list<const char *>;
    n.expression = dynamicCommandExpression({"INTO", "BULK", "USING", "RETURN", "RETURNING", ";"},
        openCursor ? Words{"USING"} : Words{"INTO", "BULK COLLECT INTO", "USING", "RETURNING"});
    auto &command = n.oracleDynamicSql.emplace();
    const auto directSubscript = [&](std::size_t begin) {
      // Parentheses around the array input or around its index stop Oracle
      // from treating it as a native bulk bind.
      const auto qualifiedNameAt = [&](std::size_t &i) {
        while (i < at && (tokens[i].kind == TokenKind::Word || tokens[i].kind == TokenKind::Identifier)) {
          ++i;
          if (i == at || structuralSpelling(tokens[i]) != ".") return true;
          ++i;
        }
        return false;
      };
      if (!qualifiedNameAt(begin)) return false;
      bool direct = false;
      while (begin < at && structuralSpelling(tokens[begin]) == "(") {
        const auto first = ++begin;
        std::size_t depth = 1;
        for (; begin < at; ++begin) {
          if ((begin & 255u) == 0) checkStop(lexed);
          const auto word = structuralSpelling(tokens[begin]);
          if (word == "(") ++depth;
          if (word == ")" && !--depth) break;
        }
        if (begin == at) return false;
        auto index = first;
        direct = qualifiedNameAt(index) && index == begin;
        ++begin;
        if (begin < at && structuralSpelling(tokens[begin]) == ".") {
          ++begin;
          if (!qualifiedNameAt(begin)) return false;
        }
      }
      return direct && begin == at;
    };
    const auto into = [&](bool returning) {
      const bool collect = eat("BULK");
      if (collect) {
        completionKeywords({"COLLECT"});
        need("COLLECT");
      }
      completionKeywords({"INTO"});
      need("INTO");
      command.destination = returning ? (collect ? Destination::ReturningBulk : Destination::Returning)
                                      : (collect ? Destination::SelectBulk : Destination::Select);
      dynamicDestinationList(command.targets, returning ? "RETURNING INTO" : "EXECUTE IMMEDIATE INTO", collect);
    };
    if (!openCursor && (is("INTO") || is("BULK"))) into(false);
    if (eat("USING")) {
      do {
        if (command.binds.size() >= lexed.options.limits.columnsPerQuery)
          fail("EXECUTE IMMEDIATE USING argument budget exceeded", DiagnosticCode::ResourceLimit);
        OracleDynamicBind bind;
        bind.origin.begin = token().range.begin;
        if (dameng()) {
          bind.mode = damengParameterMode(openCursor);
        } else if (eat("IN")) {
          if (eat("OUT")) bind.mode = ParameterMode::InOut;
        } else if (eat("OUT")) {
          bind.mode = ParameterMode::Out;
        }
        if (openCursor && bind.mode != ParameterMode::In)
          failAt({bind.origin.begin, tokens[at - 1].range.end},
                 n.oracleCursorIteration ? "a dynamic Oracle iterator requires input-only bind variables" :
                                           "OPEN FOR SELECT requires input-only bind variables",
                 DiagnosticCode::InvalidQueryShape);
        if (bind.mode == ParameterMode::In || out.ast.edbSpl) {
          const auto argument = at;
          ProceduralAstNode value;
          value.kind = ProceduralKind::DynamicSqlArgument;
          value.scope = scope;
          value.origin = value.expression = expressionUntil({",", "RETURN", "RETURNING", ";"}, false,
              openCursor ? Words{} : bulk ? Words{"RETURNING BULK COLLECT INTO", "RETURNING INTO"}
                                          : Words{"RETURNING", "RETURNING BULK COLLECT INTO"});
          if (argument == at) fail("USING requires a bind argument");
          if (!out.ast.edbSpl && at == argument + 1 && structuralSpelling(tokens[argument]) == "NULL")
            failAt(value.origin, "USING NULL requires a typed variable or expression", DiagnosticCode::InvalidQueryShape);
          if (bulk) bind.directSubscriptSyntax = directSubscript(argument);
          bind.value = node(std::move(value));
        } else {
          bind.value = dynamicDestination("EXECUTE IMMEDIATE USING");
        }
        bind.origin.end = tokens[at - 1].range.end;
        command.binds.push_back(std::move(bind));
      } while (eat(","));
    }
    if (!openCursor && !out.ast.edbSpl && (eat("RETURN") || eat("RETURNING"))) {
      completionKeywords({"INTO", "BULK COLLECT INTO"});
      if (command.destination != Destination::None)
        fail("EXECUTE IMMEDIATE cannot combine SELECT INTO and RETURNING INTO", DiagnosticCode::InvalidQueryShape);
      const auto outputBind = std::find_if(command.binds.begin(), command.binds.end(),
          [](const auto &bind) { return bind.mode != ParameterMode::In; });
      if (outputBind != command.binds.end())
        failAt(outputBind->origin, "RETURNING INTO requires input-only USING arguments", DiagnosticCode::InvalidQueryShape);
      into(true);
    }
  }

void RoutineParser::postgresDynamicCommand(ProceduralAstNode &n, bool intoAllowed, const char *terminator) {
    // FOR ... IN EXECUTE and RETURN QUERY EXECUTE cannot take INTO.
    const bool loop = std::string_view(terminator) == "LOOP";
    const std::set<std::string> commandStops{"INTO", "USING", terminator};
    if (intoAllowed)
      n.expression = dynamicCommandExpression(commandStops, {"INTO", "USING"});
    else if (loop)
      n.expression = dynamicCommandExpression(commandStops, {"USING", "LOOP"});
    else
      n.expression = dynamicCommandExpression(commandStops, {"USING"});
    auto &arguments = n.dynamicSqlArguments.emplace();
    bool hasUsing = false;
    while (is("INTO") || is("USING")) {
      if (eat("INTO")) {
        if (!intoAllowed)
          fail(n.kind == ProceduralKind::QueryForSource ? "FOR IN EXECUTE cannot include INTO"
                                                       : "RETURN QUERY EXECUTE cannot have an INTO destination",
               DiagnosticCode::InvalidQueryShape);
        if (n.postgresDynamicInto)
          fail("EXECUTE can specify INTO only once", DiagnosticCode::InvalidQueryShape);
        auto &destination = n.postgresDynamicInto.emplace();
        destination.origin.begin = tokens[at - 1].range.begin;
        destination.strict = eat("STRICT");
        dynamicDestinationList(destination.targets, "EXECUTE INTO");
        destination.origin.end = tokens[at - 1].range.end;
        if (!hasUsing) completionKeywords({"USING"});
        continue;
      }
      if (hasUsing)
        fail("EXECUTE can specify USING only once", DiagnosticCode::InvalidQueryShape);
      need("USING");
      hasUsing = true;
      const std::set<std::string> stops{",", "INTO", "USING", terminator};
      do {
        if (arguments.size() >= lexed.options.limits.columnsPerQuery)
          fail("EXECUTE USING argument budget exceeded", DiagnosticCode::ResourceLimit);
        ProceduralAstNode value;
        value.kind = ProceduralKind::DynamicSqlArgument;
        value.scope = scope;
        if (intoAllowed && !n.postgresDynamicInto)
          value.expression = expressionUntil(stops, false, {"INTO"});
        else if (loop)
          value.expression = expressionUntil(stops, false, {"LOOP"});
        else
          value.expression = expressionUntil(stops);
        value.origin = value.expression;
        if (value.expression.begin == value.expression.end)
          fail("EXECUTE USING requires an argument expression");
        arguments.push_back(node(std::move(value)));
      } while (eat(","));
    }
  }

auto RoutineParser::sqlRoutineStatement(bool atomic) -> std::uint32_t {
    ProceduralAstNode n;
    n.scope = scope;
    n.origin.begin = token().range.begin;
    if (atomic && eat("RETURN")) {
      if (!out.ast.function) fail("SQL procedure bodies cannot use a RETURN expression");
      n.kind = ProceduralKind::Return;
    } else {
      n.kind = ProceduralKind::Sql;
    }
    n.expression = expressionUntil(atomic ? std::set<std::string>{";", "END"}
                                          : std::set<std::string>{";"});
    n.origin.end = n.expression.end;
    if (atomic || token().kind != TokenKind::End) {
      need(";");
      n.origin.end = tokens[at - 1].range.end;
    }
    return node(std::move(n));
  }

auto RoutineParser::sqlRoutineBlock(bool atomic) -> std::uint32_t {
    ProceduralAstNode block;
    block.kind = ProceduralKind::Block;
    block.scope = scope;
    block.origin.begin = token().range.begin;
    while (token().kind != TokenKind::End && (!atomic || !is("END"))) {
      if (!atomic && eat(";")) continue;
      if (block.children.size() >= lexed.options.limits.statements)
        fail("SQL routine statement budget exceeded", DiagnosticCode::ResourceLimit);
      block.children.push_back(sqlRoutineStatement(atomic));
    }
    if (atomic) need("END");
    block.origin.end = at ? tokens[at - 1].range.end : block.origin.begin;
    return node(std::move(block));
  }

void RoutineParser::postgresRoutine() {
    if (edbProfile()) completionKeywords({"AS", "IS", "LANGUAGE"});
    if (gaussProcedureProfile() && (is("AS") || is("IS")) && token(1).kind != TokenKind::String) {
      auto &body = out.ast.gaussProcedure.emplace();
      body.isClause = is("IS");
      body.introducer = take().range;
      body.explicitDeclare = is("DECLARE");
      completionKeywords({"DECLARE", "BEGIN"});
      declareImplicit("found", "boolean");
      // Reuse the PL/pgSQL scope, handler and expression binder. No
      // dollar decoding, synthetic language clause or SPL defaults.
      out.ast.body = block(!is("BEGIN") && !hasLabel(), out.ast.name.back());
      return;
    }
    std::optional<bool> sqlLanguage;
    if (eat("LANGUAGE")) {
      sqlLanguage = sqlRoutineLanguage();
      attributes();
    }
    if (edbProfile() && (is("IS") || (is("AS") && token(1).kind != TokenKind::String))) {
      if (sqlLanguage && !out.ast.edbSpl)
        fail("an unquoted EDB procedure body requires SPL", DiagnosticCode::InvalidQueryShape);
      take();
      out.ast.edbSpl = true;
      prepareEdbSplRoutine();
      completionKeywords({"BEGIN", "DECLARE", "CURSOR"});
      out.ast.body = block(!is("BEGIN") && !hasLabel(), out.ast.name.back());
      return;
    }
    if (!eat("AS")) {
      const auto start = token().range.begin;
      if (!is("RETURN") && !(is("BEGIN") && is("ATOMIC", 1)))
        fail("expected AS, RETURN, or BEGIN ATOMIC for the PostgreSQL routine body");
      if (!lexed.options.postgresAtLeast(14))
        fail("SQL standard routines require PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
      if (sqlLanguage == false)
        fail("a SQL standard routine body requires LANGUAGE SQL", DiagnosticCode::InvalidQueryShape);
      if (eat("RETURN")) {
        if (!out.ast.function) fail("SQL procedures require a BEGIN ATOMIC body");
        out.ast.postgresBody = PostgresRoutineBody::SqlReturn;
        ProceduralAstNode returned;
        returned.kind = ProceduralKind::Return;
        returned.scope = scope;
        returned.expression = statementExpression();
        returned.origin = {start, returned.expression.end};
        out.ast.body = node(std::move(returned));
      } else {
        need("BEGIN");
        need("ATOMIC");
        out.ast.postgresBody = PostgresRoutineBody::SqlAtomic;
        out.ast.body = sqlRoutineBlock(true);
        out.ast.nodes[out.ast.body].origin.begin = start;
      }
      if (out.ast.postgresTrigger || out.ast.postgresEventTrigger)
        fail("SQL-language functions cannot return trigger or event_trigger", DiagnosticCode::InvalidQueryShape);
      return;
    }
    auto body = take();
    if (body.kind != TokenKind::String || lexed.source.text()[body.range.begin] != '$')
      failAt(body.range, "quoted PostgreSQL routine bodies require a dollar delimiter",
             DiagnosticCode::UnsupportedSyntax);
    postgresBodyWritten = true;
    attributes();
    if (eat("LANGUAGE")) {
      if (sqlLanguage) fail("LANGUAGE was specified twice");
      sqlLanguage = sqlRoutineLanguage();
      attributes();
    }
    if (!sqlLanguage && !completionRecovery) fail("quoted routines require LANGUAGE");
    if (sqlLanguage.value_or(false)) {
      if (out.ast.postgresTrigger || out.ast.postgresEventTrigger)
        failAt(body.range, "SQL-language functions cannot return trigger or event_trigger", DiagnosticCode::InvalidQueryShape);
      out.ast.postgresBody = PostgresRoutineBody::SqlString;
    } else {
      for (auto &column : out.ast.postgresOutputColumns) {
        ProceduralSymbol symbol;
        symbol.kind = SymbolKind::OutputParameter;
        symbol.mode = ParameterMode::Out;
        symbol.name = column.name;
        symbol.type = column.type;
        symbol.origin = column.origin;
        symbol.record = recordType(symbol.type, 0);
        column.symbol = declare(std::move(symbol));
      }
      if (!out.ast.edbSpl) declareImplicit("found", "boolean");
      if (out.ast.postgresTrigger) declareTriggerVariables();
      if (out.ast.postgresEventTrigger) {
        declareImplicit("tg_event", "text");
        declareImplicit("tg_tag", "text");
      }
    }
    prepareEdbSplRoutine();
    postgresQuotedBody(body);
  }

void RoutineParser::postgresDirectives() {
    while (is("#")) {
      if (out.ast.postgresDirectives.size() >= lexed.options.limits.statements)
        fail("PL/pgSQL compilation directive limit exceeded", DiagnosticCode::ResourceLimit);
      const auto start = take().range.begin;
      PgRoutineDirective directive;
      completionKeywords({"VARIABLE_CONFLICT", "PRINT_STRICT_PARAMS", "OPTION"});
      if (eat("VARIABLE_CONFLICT")) {
        completionKeywords({"ERROR", "USE_VARIABLE", "USE_COLUMN"});
        if (eat("ERROR")) directive.option = LocalNamePolicy::ErrorOnConflict;
        else if (eat("USE_VARIABLE")) directive.option = LocalNamePolicy::PreferLocals;
        else if (eat("USE_COLUMN")) directive.option = LocalNamePolicy::PreferColumns;
        else fail("expected ERROR, USE_VARIABLE or USE_COLUMN after #variable_conflict");
      } else if (eat("PRINT_STRICT_PARAMS")) {
        completionKeywords({"ON", "OFF"});
        if (eat("ON")) directive.option = PgPrintStrictParams{true};
        else if (eat("OFF")) directive.option = PgPrintStrictParams{false};
        else fail("expected ON or OFF after #print_strict_params");
      } else if (eat("OPTION")) {
        completionKeywords({"DUMP"});
        need("DUMP");
        directive.option = PgRoutineDebugDump{};
      } else {
        fail("expected a PL/pgSQL compilation directive after '#'");
      }
      directive.origin = {start, tokens[at - 1].range.end};
      out.ast.postgresDirectives.push_back(std::move(directive));
    }
    completionKeywords({"#VARIABLE_CONFLICT", "#PRINT_STRICT_PARAMS", "#OPTION", "DECLARE", "BEGIN"});
  }

void RoutineParser::postgresQuotedBody(const Token &body) {
    const auto bodyBegin = lexed.source.text().find('$', body.range.begin + 1) + 1;
    Compilation inner(lexed.dialect, body.value, lexed.options, "<routine body>");
    lex(inner, true, true);
    if (!inner.diagnostics.empty()) {
      for (auto diagnostic : inner.diagnostics) {
        diagnostic.range.begin += bodyBegin;
        diagnostic.range.end += bodyBegin;
        recordDiagnostic(out, lexed.options.limits.diagnostics, std::move(diagnostic));
      }
      throw Failure{};
    }
    auto outerTokens = std::move(tokens);
    auto outerAt = at;
    tokens.clear();
    for (auto token : inner.tokens)
      if (token.kind != TokenKind::Comment) {
        token.range.begin += bodyBegin;
        token.range.end += bodyBegin;
        tokens.push_back(std::move(token));
      }
    at = 0;
    if (typeParser) typeParser->setTypeTokenStream(tokens);
    if (out.ast.postgresBody == PostgresRoutineBody::SqlString) {
      out.ast.body = sqlRoutineBlock(false);
    } else {
      if (!out.ast.edbSpl) postgresDirectives();
      const bool splDeclarations = out.ast.edbSpl && !is("BEGIN") && !hasLabel();
      const std::string_view endName = out.ast.edbSpl && !out.ast.name.empty() ? std::string_view(out.ast.name.back())
                                                                             : std::string_view{};
      out.ast.body = block(splDeclarations, endName);
      eat(";");
      if (token().kind != TokenKind::End) fail("trailing tokens in routine body");
    }
    tokens = std::move(outerTokens);
    at = outerAt;
    if (typeParser) typeParser->setTypeTokenStream(tokens);
  }

void RoutineParser::postgresDo() {
    const auto begin = take().range.begin;
    out.ast.anonymousBlock = true;
    const auto language = [&] {
      if (sqlRoutineLanguage())
        fail("LANGUAGE SQL does not support an anonymous DO block", DiagnosticCode::UnsupportedSyntax);
    };
    completionKeywords({"LANGUAGE plpgsql"});
    const bool leadingLanguage = eat("LANGUAGE");
    if (leadingLanguage) language();
    const auto body = take();
    if (body.kind != TokenKind::String || lexed.source.text()[body.range.begin] != '$')
      failAt(body.range, "PostgreSQL DO requires a dollar-quoted PL/pgSQL body in this parser",
             DiagnosticCode::UnsupportedSyntax);
    if (!leadingLanguage) completionKeywords({"LANGUAGE plpgsql"});
    if (eat("LANGUAGE")) {
      if (leadingLanguage) fail("DO can specify LANGUAGE only once");
      language();
    }
    if (token().kind != TokenKind::End) need(";");
    out.ast.origin = {begin, tokens[at - 1].range.end};
    enter();
    if (!out.ast.edbSpl) declareImplicit("found", "boolean");
    postgresQuotedBody(body);
    leave();
    out.model.syntax = out.ast;
  }

auto RoutineParser::oracleSqlMacro(const Token &attribute) -> OracleSqlMacro {
    const auto checkVersion = [&](SqlFeature feature, SourceRange where,
                                  const char *requirement) {
      const auto status = featureStatus(lexed.dialect, lexed.options, feature);
      if (status == FeatureStatus::RequiresNewerVersion)
        failAt(where, requirement, DiagnosticCode::UnsupportedVersion);
      if (status == FeatureStatus::Unavailable)
        failAt(where, "SQL_MACRO is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
    };
    checkVersion(SqlFeature::OracleTableMacro, attribute.range, "SQL_MACRO requires Oracle 19.7 or later");
    OracleSqlMacro macro;
    macro.origin = attribute.range;
    if (is("(")) {
      checkVersion(SqlFeature::OracleExplicitMacroKind, token().range,
                   "explicit SQL_MACRO kind requires Oracle 21c or later");
      take();
      completionKeywords({"TABLE", "SCALAR", "TYPE =>"});
      if (eat("TYPE")) {
        need("=>");
        completionKeywords({"TABLE", "SCALAR"});
      }
      if (eat("SCALAR"))
        macro.kind = OracleSqlMacroKind::Scalar;
      else
        need("TABLE");
      need(")");
      macro.explicitKind = true;
      macro.origin.end = tokens[at - 1].range.end;
    }
    return macro;
  }

// Inline table-valued functions have a narrower option set and no execution context.
bool RoutineParser::sqlServerModuleOptions() {
    if (!eat("WITH")) return false;
    auto &ast = out.ast;
    auto *trigger = ast.sqlServerTrigger ? &*ast.sqlServerTrigger : nullptr;
    const bool dml = trigger && trigger->scope == SqlServerTriggerScope::Relation;
    const bool procedure = !trigger && !ast.function;
    const bool ownerAllowed = !trigger || dml;
    do {
      if (atCompletionSite()) {
        auto &words = completionSite->keywords;
        words.clear();
        if (!ast.sqlServerEncryption && !(dml && (trigger->nativeCompilation || ast.sqlServerSchemaBinding)))
          words.emplace_back("ENCRYPTION");
        if (procedure && !ast.sqlServerRecompile) words.emplace_back("RECOMPILE");
        if (!ast.sqlServerExecuteAs) words.emplace_back("EXECUTE AS");
        if ((ast.function || (dml && !ast.sqlServerEncryption)) && !ast.sqlServerSchemaBinding)
          words.emplace_back("SCHEMABINDING");
        if (dml && !trigger->nativeCompilation && !ast.sqlServerEncryption)
          words.emplace_back("NATIVE_COMPILATION");
        if (ast.function && !ast.sqlServerReturnsNullOnNullInput)
          words.insert(words.end(), {"RETURNS NULL ON NULL INPUT", "CALLED ON NULL INPUT"});
      }
      const auto start = token().range;
      const auto duplicate = [&] {
        failAt(start, "duplicate or conflicting SQL Server module option", DiagnosticCode::InvalidQueryShape);
      };
      if (eat("ENCRYPTION")) {
        if (ast.sqlServerEncryption || (dml && (trigger->nativeCompilation || ast.sqlServerSchemaBinding))) duplicate();
        ast.sqlServerEncryption = start;
      } else if (procedure && eat("RECOMPILE")) {
        if (ast.sqlServerRecompile) duplicate();
        ast.sqlServerRecompile = start;
      } else if ((ast.function || dml) && eat("SCHEMABINDING")) {
        if (ast.sqlServerSchemaBinding || (dml && ast.sqlServerEncryption)) duplicate();
        ast.sqlServerSchemaBinding = start;
      } else if (dml && eat("NATIVE_COMPILATION")) {
        if (trigger->nativeCompilation || ast.sqlServerEncryption) duplicate();
        trigger->nativeCompilation = true;
      } else if (ast.function && (is("RETURNS") || is("CALLED"))) {
        if (ast.sqlServerReturnsNullOnNullInput) duplicate();
        ast.sqlServerReturnsNullOnNullInput = eat("RETURNS");
        if (*ast.sqlServerReturnsNullOnNullInput) {
          completionKeywords({"NULL ON NULL INPUT"});
          need("NULL");
        } else need("CALLED");
        completionKeywords({"ON NULL INPUT"});
        need("ON");
        completionKeywords({"NULL INPUT"});
        need("NULL");
        completionKeywords({"INPUT"});
        need("INPUT");
      } else if (eat("EXECUTE") || eat("EXEC")) {
        if (ast.sqlServerExecuteAs) duplicate();
        completionKeywords({"AS"});
        need("AS");
        if (ownerAllowed) completionKeywords({"CALLER", "SELF", "OWNER"});
        else completionKeywords({"CALLER", "SELF"});
        SqlServerModuleExecution execution;
        using Mode = SqlServerModuleExecution::Mode;
        if (eat("CALLER")) execution.mode = Mode::Caller;
        else if (eat("SELF")) execution.mode = Mode::Self;
        else if (ownerAllowed && eat("OWNER")) execution.mode = Mode::Owner;
        else if (token().kind == TokenKind::String) {
          const auto principal = take();
          if (principal.value.empty() || principal.value.find('\0') != std::string::npos)
            failAt(principal.range, "expected a non-empty SQL Server principal", DiagnosticCode::InvalidQueryShape);
          execution.mode = Mode::Principal;
          const char prefix = lexed.source.text()[principal.range.begin];
          execution.unicode = prefix == 'N' || prefix == 'n';
          execution.principal = principal.value;
        } else if (!ownerAllowed && is("OWNER")) {
          fail("EXECUTE AS OWNER is unavailable for database and server triggers", DiagnosticCode::InvalidQueryShape);
        } else fail("expected an execution context or a quoted SQL Server principal");
        execution.origin = {start.begin, tokens[at - 1].range.end};
        ast.sqlServerExecuteAs = std::move(execution);
      } else fail("expected a SQL Server module option");
    } while (eat(","));
    return true;
  }

void RoutineParser::sqlServerInlineBody() {
    completionKeywords({"WITH", "AS", "RETURN"});
    if (eat("WITH")) {
      auto &binding = out.ast.sqlServerSchemaBinding;
      auto &encryption = out.ast.sqlServerEncryption;
      do {
        if (atCompletionSite()) {
          completionSite->keywords.clear();
          if (!binding) completionSite->keywords.emplace_back("SCHEMABINDING");
          if (!encryption) completionSite->keywords.emplace_back("ENCRYPTION");
        }
        if (!is("SCHEMABINDING") && !is("ENCRYPTION"))
          fail("expected SCHEMABINDING or ENCRYPTION for an inline table-valued function");
        auto &option = is("SCHEMABINDING") ? binding : encryption;
        if (option) fail("repeated inline function option");
        option = take().range;
      } while (eat(","));
      completionKeywords({"AS", "RETURN"});
    }
    if (eat("AS")) completionKeywords({"RETURN"});
    ProceduralAstNode body;
    body.kind = ProceduralKind::ReturnQuery;
    body.scope = scope;
    body.origin.begin = token().range.begin;
    need("RETURN");
    const bool wrapped = eat("(");
    if (atCompletionSite()) completionSite->returnQueryStart = true;
    if (!is("SELECT") && !is("WITH") && !atCompletionSite())
      fail("an inline table-valued function must return a SELECT query");
    body.expression = expressionUntil({";"});
    if (wrapped && !(completionSite && token().kind == TokenKind::End))
      need(")");
    body.origin.end = tokens[at - 1].range.end;
    out.ast.body = node(std::move(body));
  }

void RoutineParser::attributes(bool offerDamengEncryption) {
    const bool nativePg = lexed.dialect == Dialect::PostgreSQL && lexed.options.extension == SqlExtension::None;
    std::optional<SourceRange> incompatibleOracleAttribute;
    while (token().kind != TokenKind::End) {
      if (lexed.dialect == Dialect::Oracle && atCompletionSite()) {
        if (out.ast.oracleSqlMacro)
          completionKeywords({"AS", "IS"});
        else {
          completionKeywords({"AS", "IS", "AUTHID"});
          if (offerDamengEncryption) completionSite->keywords.emplace_back("WITH ENCRYPTION");
          if (out.ast.function && !incompatibleOracleAttribute &&
              featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleTableMacro) == FeatureStatus::Available)
            completionSite->keywords.emplace_back("SQL_MACRO");
        }
      }
      if (mysql(lexed.dialect) && atCompletionSite()) {
        completionKeywords({"COMMENT", "LANGUAGE SQL", "DETERMINISTIC", "NOT DETERMINISTIC",
                        "SQL SECURITY", "CONTAINS SQL", "NO SQL", "READS SQL DATA",
                        "MODIFIES SQL DATA", "BEGIN"});
        auto &words = completionSite->keywords;
        if (out.ast.function) words.push_back("RETURN");
        else words.insert(words.end(), {"SELECT", "SET", "CALL", "INSERT", "UPDATE", "DELETE"});
      }
      if (lexed.dialect == Dialect::PostgreSQL && atCompletionSite()) {
        auto &choices = completionSite->keywords;
        choices.clear();
        if (!postgresBodyWritten) {
          choices.emplace_back("AS");
          if (gaussProcedureProfile() && !postgresLanguageWritten) choices.emplace_back("IS");
        }
        if (!postgresLanguageWritten) choices.emplace_back("LANGUAGE");
        if (!securityModeWritten) choices.emplace_back("SECURITY");
        if (out.ast.function && !postgresVolatilityWritten)
          choices.insert(choices.end(), {"IMMUTABLE", "STABLE", "VOLATILE"});
        if (out.ast.function && !out.ast.postgresStrict) {
          auto &words = completionSite->keywords;
          words.insert(words.end(), {"STRICT", "CALLED ON NULL INPUT", "RETURNS NULL ON NULL INPUT"});
        }
      }
      const auto &attribute = token();
      // PostgreSQL attributes may precede or follow LANGUAGE and the body.
      // Check all three positions together, including explicit VOLATILE.
      if (nativePg) {
        if (is("VOLATILE") || is("IMMUTABLE") || is("STABLE")) {
          if (!out.ast.function)
            failAt(attribute.range, "volatility attributes apply to functions", DiagnosticCode::InvalidQueryShape);
          if (postgresVolatilityWritten)
            failAt(attribute.range, "duplicate or conflicting volatility attribute", DiagnosticCode::InvalidQueryShape);
          postgresVolatilityWritten = true;
        }
        if (securityModeWritten && is("SECURITY"))
          failAt(attribute.range, "duplicate or conflicting SECURITY attribute", DiagnosticCode::InvalidQueryShape);
        if (is("AUTHID") || is("DETERMINISTIC") || (is("NOT") && is("DETERMINISTIC", 1)) ||
            (is("SQL") && is("SECURITY", 1)) || is("READS") || is("MODIFIES") || is("CONTAINS") || is("NO"))
          failAt(attribute.range, "invalid PostgreSQL routine attribute", DiagnosticCode::InvalidQueryShape);
      }
      if (lexed.dialect == Dialect::PostgreSQL &&
          (is("STRICT") || is("CALLED") || (is("RETURNS") && is("NULL", 1)))) {
        if (!out.ast.function)
          failAt(attribute.range, "null-input attributes apply to functions", DiagnosticCode::InvalidQueryShape);
        if (out.ast.postgresStrict)
          failAt(attribute.range, "duplicate or conflicting null-input attribute", DiagnosticCode::InvalidQueryShape);
        out.ast.postgresStrict = !is("CALLED");
        if (!eat("STRICT")) {
          if (eat("RETURNS")) need("NULL");
          else need("CALLED");
          need("ON");
          need("NULL");
          need("INPUT");
        }
        continue;
      }
      if (lexed.dialect == Dialect::Oracle && eat("SQL_MACRO")) {
        if (!out.ast.function)
          failAt(attribute.range, "SQL_MACRO applies to Oracle functions", DiagnosticCode::InvalidQueryShape);
        if (out.ast.oracleSqlMacro)
          failAt(attribute.range, "a function can specify SQL_MACRO only once", DiagnosticCode::InvalidQueryShape);
        out.ast.oracleSqlMacro = oracleSqlMacro(attribute);
        continue;
      }
      if (mysql(lexed.dialect) && eat("COMMENT")) {
        if (token().kind != TokenKind::String) fail("routine COMMENT requires a string literal");
        out.ast.comment = take().value;
      } else if (mysql(lexed.dialect) && eat("LANGUAGE")) {
        completionKeywords({"SQL"});
        need("SQL");
        out.ast.explicitLanguageSql = true;
      } else if (eat("DETERMINISTIC")) {
        out.ast.deterministic = true;
        out.ast.volatility = "IMMUTABLE";
      } else if (eat("NOT")) {
        completionKeywords({"DETERMINISTIC"});
        need("DETERMINISTIC");
      } else if (eat("SQL")) {
        completionKeywords({"SECURITY"});
        need("SECURITY");
        completionKeywords({"DEFINER", "INVOKER"});
        if (eat("DEFINER"))
          out.ast.securityDefiner = true;
        else {
          need("INVOKER");
          out.ast.securityDefiner = false;
        }
      } else if (eat("AUTHID")) {
        securityModeWritten = true;
        if (eat("CURRENT_USER")) {
          out.ast.securityDefiner = false;
        } else {
          need("DEFINER");
          out.ast.securityDefiner = true;
        }
      } else if (is("SECURITY") || (edbProfile() && is("EXTERNAL") && is("SECURITY", 1))) {
        eat("EXTERNAL");
        need("SECURITY");
        completionKeywords({"DEFINER", "INVOKER"});
        securityModeWritten = true;
        if (eat("DEFINER"))
          out.ast.securityDefiner = true;
        else {
          need("INVOKER");
          out.ast.securityDefiner = false;
        }
      } else if (eat("VOLATILE"))
        out.ast.volatility = "VOLATILE";
      else if (eat("IMMUTABLE")) {
        out.ast.volatility = "IMMUTABLE";
        out.ast.deterministic = true;
      } else if (eat("STABLE"))
        out.ast.volatility = "STABLE";
      else if (is("READS") || is("MODIFIES")) {
        out.ast.dataAccess = is("READS") ? RoutineDataAccess::ReadsSqlData
                                        : RoutineDataAccess::ModifiesSqlData;
        take();
        completionKeywords({"SQL DATA"});
        need("SQL");
        completionKeywords({"DATA"});
        need("DATA");
      } else if (eat("CONTAINS")) {
        completionKeywords({"SQL"});
        need("SQL");
        out.ast.dataAccess = RoutineDataAccess::ContainsSql;
      } else if (eat("NO")) {
        completionKeywords({"SQL"});
        need("SQL");
        out.ast.dataAccess = RoutineDataAccess::NoSql;
      } else
        break;
      if (lexed.dialect == Dialect::Oracle && !incompatibleOracleAttribute)
        incompatibleOracleAttribute = attribute.range;
    }
    if (!out.ast.oracleSqlMacro) return;
    if (incompatibleOracleAttribute)
      failAt(*incompatibleOracleAttribute, "SQL_MACRO cannot be combined with routine attributes such as AUTHID or DETERMINISTIC",
             DiagnosticCode::InvalidQueryShape);
    const auto &result = out.ast.result;
    const auto type = resolveDeclaredType(result, Dialect::Oracle, TypeUse::Signature).type;
    if (!oracleMacroResultTypeAllowed(result, type))
      failAt(result.origin, "SQL_MACRO must return a character type", DiagnosticCode::InvalidQueryShape);
    if (out.ast.oracleSqlMacro->kind == OracleSqlMacroKind::Scalar) {
      for (const auto id : out.ast.parameters) {
        const auto &param = out.ast.symbols.at(id);
        if (oracleMacroOperandKind(param.type.name) == OracleMacroOperandKind::Relation)
          failAt(param.type.origin, "a scalar SQL macro cannot take DBMS_TF.TABLE_T", DiagnosticCode::InvalidQueryShape);
      }
    }
  }

void RoutineParser::edbPackageOptions(EdbPackageOptions &options) {
    static const std::set<std::string> optionEnds{
        ";", "AS", "IS", "STRICT", "LEAKPROOF", "PARALLEL", "COST", "ROWS", "SET"};
    std::set<std::vector<std::string>> settingNames;
    const auto duplicate = [&](bool present, std::string_view option) {
      if (present) fail("duplicate EDB package member option: " + std::string(option));
    };
    while (token().kind != TokenKind::End) {
      completionKeywords({"STRICT", "LEAKPROOF", "PARALLEL", "COST", "ROWS", "SET", "AS", "IS"});
      if (is("STRICT") || is("LEAKPROOF")) {
        const auto name = structuralSpelling(take());
        auto &value = name == "STRICT" ? options.strict : options.leakproof;
        duplicate(value, name);
        value = true;
      } else if (eat("PARALLEL")) {
        duplicate(options.parallel.has_value(), "PARALLEL");
        completionKeywords({"UNSAFE", "RESTRICTED", "SAFE"});
        if (eat("UNSAFE")) options.parallel = EdbPackageParallelism::Unsafe;
        else if (eat("RESTRICTED")) options.parallel = EdbPackageParallelism::Restricted;
        else {
          need("SAFE");
          options.parallel = EdbPackageParallelism::Safe;
        }
      } else if (is("COST") || is("ROWS")) {
        const auto name = structuralSpelling(take());
        auto &bound = name == "COST" ? options.cost : options.rows;
        duplicate(bound.has_value(), name);
        if (token().kind != TokenKind::Number) fail("EDB package member " + name + " requires a positive number");
        const auto number = take();
        char *end = nullptr;
        const auto value = std::strtod(number.value.c_str(), &end);
        if (*end || !std::isfinite(value) || value <= 0)
          failAt(number.range, "EDB package member " + name + " requires a positive number",
                 DiagnosticCode::InvalidQueryShape);
        bound = number.range;
      } else if (eat("SET")) {
        EdbPackageSetting setting;
        setting.origin.begin = tokens[at - 1].range.begin;
        setting.name = qualified();
        if (!settingNames.insert(setting.name).second)
          fail("duplicate configuration parameter in EDB package member SET");
        if (eat("FROM")) need("CURRENT");
        else {
          if (!eat("TO")) need("=");
          setting.value = expressionUntil(optionEnds);
          if (setting.value->begin == setting.value->end) fail("EDB package member SET requires a value");
        }
        setting.origin.end = tokens[at - 1].range.end;
        options.settings.push_back(std::move(setting));
      } else {
        break;
      }
    }
  }

void RoutineParser::oraclePackageBody() {
    auto &package = out.ast.oraclePackageBody.emplace();
    const bool edition = !edbProfile();
    if (edition && eat("EDITIONABLE")) package.edition = PackageEdition::Editionable;
    else if (edition && eat("NONEDITIONABLE")) package.edition = PackageEdition::NonEditionable;
    need("PACKAGE");
    need("BODY");
    if (mariaOracle() && eat("IF")) {
      need("NOT");
      need("EXISTS");
    }
    if (completionSite) {
      for (std::size_t i = 0; i < 2; ++i) {
        if (token(i * 2).range.begin == completionSite->offset)
          completionSite->oraclePackageName = true;
        if (!is(".", i * 2 + 1)) break;
      }
    }
    out.ast.name = qualified();
    if (out.ast.name.size() > 2)
      fail("package names support a single schema qualifier");
    if (!eat("AS")) need("IS");
    package.scope = enter();
    out.ast.scopes.at(scope).label = out.ast.name.back();
    if (out.ast.edbSpl && catalog && resolution) {
      const auto source = tokens[at - 1].range.end;
      importEdbPackageTypes(out.ast.name, {source, source}, true);
      const auto variables = catalog->findEdbPackageVariables(*resolution, out.ast.name);
      for (const auto &entry : variables) {
        checkStop(lexed);
        ProceduralSymbol symbol;
        symbol.name = entry.name;
        symbol.type = entry.type;
        symbol.constant = entry.constant;
        symbol.edbPackagePublic = true;
        symbol.origin = symbol.type.origin = {source, source};
        resolveOracleVariableType(symbol);
        declare(std::move(symbol));
      }
    }
    ProceduralAstNode root;
    root.kind = ProceduralKind::Block;
    root.scope = scope;
    root.origin.begin = token().range.begin;
    while (!is("BEGIN") && !is("END") && token().kind != TokenKind::End) {
      const auto first = token().range;
      if (is("FUNCTION") || is("PROCEDURE")) {
        auto &element = package.declarations.emplace_back(OraclePackageMember{});
        auto &member = std::get<OraclePackageMember>(element);
        member.origin.begin = first.begin;
        member.function = eat("FUNCTION");
        if (!member.function) need("PROCEDURE");
        member.name = name(false);
        member.scope = enter();
        out.ast.scopes.at(scope).label = member.name;
        parameters(member.parameters);
        if (out.ast.edbSpl)
          for (const auto id : member.parameters)
            out.ast.symbols.at(id).constant = out.ast.symbols.at(id).mode == ParameterMode::In;
        if (member.function) {
          need("RETURN");
          member.result = type(member.resultTypeSource, TypeUse::Signature);
          const bool deterministic = eat("DETERMINISTIC");
          if (out.ast.edbSpl) member.edbOptions.emplace().deterministic = deterministic;
          if (!out.ast.edbSpl && atCompletionSite() && !deterministic &&
              featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleTableMacro) == FeatureStatus::Available)
            completionKeywords({"AS", "IS", "SQL_MACRO"});
          const auto &attribute = token();
          if (!out.ast.edbSpl && eat("SQL_MACRO")) {
            if (deterministic)
              failAt(attribute.range, "SQL_MACRO cannot be combined with DETERMINISTIC", DiagnosticCode::InvalidQueryShape);
            member.oracleSqlMacro = oracleSqlMacro(attribute);
          }
        }
        if (out.ast.edbSpl) {
          if (!member.edbOptions) member.edbOptions.emplace();
          edbPackageOptions(*member.edbOptions);
        }
        member.header = {first.begin, tokens[at - 1].range.end};
        member.heading = std::string(lexed.source.slice(member.header));
        if (!is(";")) {
          if (!eat("AS")) need("IS");
          member.body = oracleSubprogramBody(member.function, member.name);
        }
        need(";");
        member.origin.end = tokens[at - 1].range.end;
        leave();
      } else {
        if (is("CURSOR")) pendingDeclarations.push_back(oracleCursorDeclaration());
        else if (is("TYPE")) pendingDeclarations.push_back(oracleTypeDeclaration());
        else variableDeclaration(false);
        for (auto id : pendingDeclarations) package.declarations.emplace_back(id);
        pendingDeclarations.clear();
      }
      if (package.declarations.size() >= lexed.options.limits.nodes)
        fail("package declaration limit exceeded", DiagnosticCode::ResourceLimit);
    }
    if (is("BEGIN"))
      package.initialization = block(false, out.ast.name.back());
    else {
      need("END");
      if (!is(";") && name(false) != out.ast.name.back())
        failAt(tokens[at - 1].range, "package end name does not match its declaration",
               DiagnosticCode::InvalidQueryShape);
    }
    need(";");
    root.origin.end = tokens[at - 1].range.end;
    out.ast.body = node(std::move(root));
    out.ast.origin = {0, tokens[at - 1].range.end};
    leave();
  }

auto RoutineParser::eventSchedule() -> MySqlEventSchedule {
    MySqlEventSchedule schedule;
    const std::set<std::string> endOfSchedule{"ON", "RENAME", "ENABLE", "DISABLE", "COMMENT", "DO", ";"};
    completionKeywords({"AT", "EVERY"});
    if (eat("AT")) {
      schedule.at = eventTime(endOfSchedule);
      return schedule;
    }
    need("EVERY");
    auto ends = endOfSchedule;
    ends.insert({"STARTS", "ENDS"});
    std::vector<std::string> units;
    for (int i = 1; i <= static_cast<int>(IntervalUnit::MinuteSecond); ++i) {
      const auto unit = static_cast<IntervalUnit>(i);
      if (!supportedEventUnit(unit)) continue;
      units.emplace_back(intervalUnitName(unit));
    }
    ends.insert(units.begin(), units.end());
    if (completionSite) {
      // If a completed quantity precedes the replacement token, offer interval units.
      for (auto i = at + 1; i < tokens.size(); ++i) {
        if (ends.count(structuralSpelling(tokens[i])) || tokens[i].kind == TokenKind::End) break;
        if (tokens[i].range.begin != completionSite->offset) continue;
        const auto &previous = tokens[i - 1];
        if (previous.kind == TokenKind::Number || previous.kind == TokenKind::String ||
            structuralSpelling(previous) == ")") {
          completionSite->keywords = units;
        }
        break;
      }
    }
    schedule.every = eventTime(ends);
    const auto word = structuralSpelling(token());
    for (int i = 1; i <= static_cast<int>(IntervalUnit::MinuteSecond); ++i) {
      const auto unit = static_cast<IntervalUnit>(i);
      if (supportedEventUnit(unit) && word == intervalUnitName(unit)) {
        schedule.unit = unit;
        break;
      }
    }
    if (schedule.unit == IntervalUnit::None)
      fail("expected a supported event interval unit after EVERY quantity");
    take();
    if (eat("STARTS")) {
      auto beforeEnd = endOfSchedule;
      beforeEnd.insert("ENDS");
      schedule.starts = eventTime(beforeEnd);
    }
    if (eat("ENDS")) schedule.ends = eventTime(endOfSchedule);
    return schedule;
  }

void RoutineParser::mysqlEventDefinition(bool currentRole) {
    auto &event = out.ast.mysqlEvent.emplace();
    event.currentRole = currentRole;
    const bool alter = out.ast.action == RoutineDefinitionAction::Alter;
    const bool replace = out.ast.action == RoutineDefinitionAction::CreateOrReplace;
    if (replace && lexed.dialect != Dialect::MariaDB)
      fail("MySQL CREATE EVENT does not support OR REPLACE", DiagnosticCode::UnsupportedSyntax);
    if (!alter && !replace) {
      completionKeywords({"IF NOT EXISTS"});
      if (is("IF")) routineIfNotExists();
    }
    out.ast.name = qualified();
    if (out.ast.name.size() > 2)
      fail("an event name accepts at most a database qualifier");
    enter();
    completionKeywords(alter ? std::initializer_list<const char *>{
        "ON SCHEDULE", "ON COMPLETION", "RENAME TO", "ENABLE", "DISABLE", "COMMENT", "DO"}
        : std::initializer_list<const char *>{"ON SCHEDULE"});
    if (!alter || (is("ON") && is("SCHEDULE", 1))) {
      need("ON");
      completionKeywords({"SCHEDULE"});
      need("SCHEDULE");
      event.schedule = eventSchedule();
    }
    if (is("ON") && is("COMPLETION", 1)) {
      take();
      take();
      completionKeywords({"PRESERVE", "NOT PRESERVE"});
      event.preserve = !eat("NOT");
      completionKeywords({"PRESERVE"});
      need("PRESERVE");
    }
    if (alter && eat("RENAME")) {
      completionKeywords({"TO"});
      need("TO");
      event.renameTo = qualified();
      if (event.renameTo.size() > 2) fail("an event name accepts at most a database qualifier");
    }
    if (eat("ENABLE")) {
      event.status = MySqlEventStatus::Enabled;
    } else if (eat("DISABLE")) {
      event.status = MySqlEventStatus::Disabled;
      if (eat("ON")) {
        if (lexed.dialect == Dialect::MySQL) completionKeywords({"REPLICA", "SLAVE"});
        else completionKeywords({"SLAVE"});
        if (lexed.dialect == Dialect::MySQL && eat("REPLICA"))
          event.status = MySqlEventStatus::DisabledOnReplica;
        else {
          need("SLAVE");
          event.status = MySqlEventStatus::DisabledOnSlave;
        }
      }
    }
    if (eat("COMMENT")) {
      if (token().kind != TokenKind::String) fail("expected a quoted event comment");
      out.ast.comment = take().value;
    }
    if (!alter || is("DO")) {
      completionKeywords({"DO"});
      need("DO");
      if (atCompletionSite()) completionSite->statement = true;
      event.compoundBody = is("BEGIN") || mysqlBlockLabelAhead();
      if (event.compoundBody) {
        out.ast.body = block();
      } else {
        ProceduralAstNode body;
        body.kind = ProceduralKind::Block;
        body.scope = scope;
        body.origin.begin = token().range.begin;
        body.children.push_back(statement(true));
        body.origin.end = tokens[at - 1].range.end;
        out.ast.body = node(std::move(body));
      }
    }
    if (alter && !event.schedule && !event.preserve && !event.status &&
        event.renameTo.empty() && !out.ast.comment && !out.ast.body)
      fail("ALTER EVENT requires at least one event attribute");
    // With no DO clause there must still be a statement boundary.
    if ((!out.ast.body || event.compoundBody) && !eat(";") && token().kind != TokenKind::End)
      fail("expected the end of the event definition");
    out.ast.origin = {0, tokens[at - 1].range.end};
    leave();
    out.model.syntax = out.ast;
  }

void RoutineParser::firebirdParameters(std::vector<ProceduralSymbolId> &parameters, bool output) {
    need("(");
    if (!out.ast.anonymousBlock && !output && eat(")")) return;
    bool defaults = false;
    do {
      if (parameters.size() >= lexed.options.limits.columnsPerQuery)
        fail("Firebird parameter limit exceeded", DiagnosticCode::ResourceLimit);
      ProceduralSymbol parameter;
      parameter.kind = output ? SymbolKind::OutputParameter : SymbolKind::Parameter;
      parameter.mode = output ? ParameterMode::Out : ParameterMode::In;
      parameter.origin.begin = token().range.begin;
      parameter.name = name();
      firebirdDeclarationType(parameter, TypeUse::Signature);
      if (!output && out.ast.anonymousBlock) {
        need("=");
        if (token().kind != TokenKind::Parameter || token().value != "?")
          fail("EXECUTE BLOCK input parameters require a ? marker");
        out.ast.firebirdModule->inputMarkers.push_back(take().range);
      } else if (!output && (eat("DEFAULT") || eat("="))) {
        parameter.initializer = firebirdInitializer({",", ")"});
        defaults = true;
      } else if (!output && defaults) {
        fail("Firebird input parameters with defaults must be last", DiagnosticCode::InvalidQueryShape);
      }
      parameter.origin.end = token().range.begin;
      parameters.push_back(declare(std::move(parameter)));
      if (!output) {
        const auto &input = out.ast.symbols[parameters.back()];
        std::uint32_t initializer = 0;
        if (input.initializer.end > input.initializer.begin) {
          ProceduralAstNode declaration;
          declaration.kind = ProceduralKind::FirebirdParameterDefault;
          declaration.scope = scope;
          declaration.target = input.id;
          declaration.origin = input.origin;
          declaration.expression = input.initializer;
          initializer = node(std::move(declaration));
        }
        out.ast.firebirdModule->inputDefaults.push_back(initializer);
      }
    } while (eat(","));
    need(")");
  }

void RoutineParser::firebirdTriggerHeader(FirebirdTrigger &trigger) {
    const bool altering = out.ast.action == RoutineDefinitionAction::Alter;
    const auto relation = [&] {
      if (atCompletionSite()) completionSite->triggerRelation = true;
      trigger.relationOrigin = token().range;
      trigger.relation = name(false);
    };
    const bool legacy = !altering && eat("FOR");
    if (legacy) relation();
    if (eat("ACTIVE")) trigger.active = true;
    else if (eat("INACTIVE")) trigger.active = false;
    if (atCompletionSite() && !altering) {
      auto &words = completionSite->keywords;
      words = {"BEFORE", "AFTER"};
      if (!legacy) words.emplace_back("ON");
      if (!trigger.active.has_value()) {
        if (!legacy) words.emplace_back("FOR");
        words.emplace_back("ACTIVE");
        words.emplace_back("INACTIVE");
      }
    }
    if (!altering && trigger.relation.empty() && eat("ON")) {
      using Event = FirebirdDatabaseEvent;
      completionKeywords({"CONNECT", "DISCONNECT", "TRANSACTION START", "TRANSACTION COMMIT", "TRANSACTION ROLLBACK"});
      if (eat("CONNECT")) trigger.databaseEvent = Event::Connect;
      else if (eat("DISCONNECT")) trigger.databaseEvent = Event::Disconnect;
      else {
        need("TRANSACTION");
        completionKeywords({"START", "COMMIT", "ROLLBACK"});
        if (eat("START")) trigger.databaseEvent = Event::TransactionStart;
        else if (eat("COMMIT")) trigger.databaseEvent = Event::TransactionCommit;
        else {
          need("ROLLBACK");
          trigger.databaseEvent = Event::TransactionRollback;
        }
      }
    } else if (!altering || is("BEFORE") || is("AFTER")) {
      if (eat("BEFORE")) trigger.timing = TriggerTiming::Before;
      else {
        need("AFTER");
        trigger.timing = TriggerTiming::After;
      }
      do {
        if (atCompletionSite()) {
          auto &words = completionSite->keywords;
          words.clear();
          const auto offer = [&](TriggerEvent event, const char *word) {
            if (std::find(trigger.events.begin(), trigger.events.end(), event) == trigger.events.end())
              words.emplace_back(word);
          };
          offer(TriggerEvent::Insert, "INSERT");
          offer(TriggerEvent::Update, "UPDATE");
          offer(TriggerEvent::Delete, "DELETE");
        }
        const auto origin = token().range;
        TriggerEvent event;
        if (eat("INSERT")) event = TriggerEvent::Insert;
        else if (eat("UPDATE")) event = TriggerEvent::Update;
        else if (eat("DELETE")) event = TriggerEvent::Delete;
        else fail("expected a Firebird DML trigger event", DiagnosticCode::UnsupportedSyntax);
        if (std::find(trigger.events.begin(), trigger.events.end(), event) != trigger.events.end())
          failAt(origin, "duplicate Firebird trigger event", DiagnosticCode::InvalidQueryShape);
        trigger.events.push_back(event);
      } while (eat("OR"));
      if (!altering && trigger.relation.empty()) {
        completionKeywords({"ON"});
        if (atCompletionSite() && trigger.events.size() < 3) completionSite->keywords.emplace_back("OR");
        need("ON");
        relation();
      }
    }
    if (eat("POSITION")) {
      const auto &number = token();
      unsigned position = 0;
      if (number.kind != TokenKind::Number) fail("Firebird trigger POSITION requires an unsigned integer");
      const auto end = number.value.data() + number.value.size();
      const auto parsed = std::from_chars(number.value.data(), end, position);
      if (parsed.ec != std::errc() || parsed.ptr != end || position > 32767)
        fail("Firebird trigger POSITION must be between 0 and 32767", DiagnosticCode::InvalidQueryShape);
      take();
      trigger.position = position;
    }
    if (atCompletionSite()) {
      auto &words = completionSite->keywords;
      words = {"SQL SECURITY", "AS"};
      if (altering) words.emplace_back("DROP SQL SECURITY");
      if (!trigger.position) {
        words.emplace_back("POSITION");
        if ((legacy || altering) && !trigger.events.empty() && trigger.events.size() < 3)
          words.emplace_back("OR");
        if (altering && !trigger.timing) {
          words.emplace_back("BEFORE");
          words.emplace_back("AFTER");
          if (!trigger.active.has_value()) {
            words.emplace_back("ACTIVE");
            words.emplace_back("INACTIVE");
          }
        }
      }
    }
    if (altering && eat("DROP")) {
      completionKeywords({"SQL SECURITY"});
      need("SQL");
      completionKeywords({"SECURITY"});
      need("SECURITY");
      trigger.dropSecurity = true;
    }
  }

void RoutineParser::mySqlTriggerDefinition(bool currentRole) {
    if (out.ast.action != RoutineDefinitionAction::Create &&
        !(lexed.dialect == Dialect::MariaDB && out.ast.action == RoutineDefinitionAction::CreateOrReplace))
      fail("trigger definitions require CREATE TRIGGER", DiagnosticCode::InvalidQueryShape);
    if (!typeParser) typeParser = createParser(lexed);
    NameCompletionProbe probe{completionSite ? completionSite->offset : std::string::npos};
    if (completionSite) typeParser->setNameCompletionProbe(&probe);
    const auto collectCompletion = [&] {
      typeParser->setNameCompletionProbe(nullptr);
      if (!completionSite) return;
      completionSite->triggerRelation = probe.kind == NameCompletionKind::Table;
      if (!probe.keywords.empty()) completionSite->keywords = std::move(probe.keywords);
    };
    TriggerSyntax syntax;
    std::size_t bodyAt = 0;
    const auto diagnosticStart = lexed.diagnostics.size();
    try {
      std::tie(syntax, bodyAt) = typeParser->parseMySqlTriggerHeaderAt(token().range.begin);
    } catch (const ParseFailure &) {
      collectCompletion();
      for (auto i = diagnosticStart; i < lexed.diagnostics.size(); ++i)
        recordDiagnostic(out, lexed.options.limits.diagnostics, lexed.diagnostics[i]);
      throw Failure{};
    }
    collectCompletion();
    if (out.ast.action == RoutineDefinitionAction::CreateOrReplace && syntax.ifGuard)
      failAt(syntax.name.front().range, "OR REPLACE and IF NOT EXISTS cannot be combined",
             DiagnosticCode::InvalidQueryShape);
    while (token().range.begin < bodyAt) take();
    const auto part = [&](const NamePart &name) {
      return canonicalIdentifier(lexed.dialect, lexed.ast.identifier(name.identifier), name.quoted);
    };
    auto &trigger = out.ast.mySqlTrigger.emplace();
    trigger.currentRole = currentRole;
    auto &header = trigger.header;
    for (const auto &name : syntax.name) header.name.push_back(part(name));
    for (const auto &name : syntax.target) header.target.push_back(part(name));
    for (const auto &name : syntax.updateColumns) header.updateColumns.push_back(part(name));
    if (completionSite && probe.mariaDbTriggerUpdateColumn)
      completionSite->mariaDbTriggerUpdateColumnTable = header.target;
    header.targetOrigin = syntax.targetOrigin;
    header.event = syntax.event;
    header.additionalEvents = std::move(syntax.additionalEvents);
    header.timing = syntax.timing;
    header.explicitRow = syntax.explicitRow;
    header.ifGuard = syntax.ifGuard;
    header.order = syntax.order;
    if (syntax.relativeTrigger) header.relativeTrigger = part(*syntax.relativeTrigger);
    out.ast.name = header.name;
    enter();
    const auto events = header.eventMask();
    if (events & (triggerEventBit(TriggerEvent::Update) | triggerEventBit(TriggerEvent::Delete)))
      trigger.oldRow = declareImplicit("old", "record", 0, true);
    if (events & (triggerEventBit(TriggerEvent::Insert) | triggerEventBit(TriggerEvent::Update)))
      trigger.newRow = declareImplicit("new", "record", 0, header.timing != TriggerTiming::Before ||
          (events & triggerEventBit(TriggerEvent::Delete)));
    header.compound = is("BEGIN") || mysqlBlockLabelAhead();
    if (header.compound) {
      out.ast.body = block();
      eat(";");
    } else {
      ProceduralAstNode body;
      body.kind = ProceduralKind::Block;
      body.scope = scope;
      body.origin.begin = token().range.begin;
      if (atCompletionSite()) completionSite->statement = true;
      body.children.push_back(statement(true));
      body.origin.end = tokens[at - 1].range.end;
      out.ast.body = node(std::move(body));
    }
    out.ast.origin = {tokens.front().range.begin, tokens[at - 1].range.end};
    leave();
    out.model.syntax = out.ast;
  }

void RoutineParser::damengTriggerDefinition() {
    auto &trigger = out.ast.damengTrigger.emplace();
    const bool damengProfile = dameng();
    const auto relationName = [&] {
      const auto start = token().range.begin;
      auto parts = qualified();
      if (parts.size() > 2)
        failAt({start, tokens[at - 1].range.end},
               damengProfile ? "Dameng trigger names accept only a schema qualifier"
                             : "Oracle trigger names accept only a schema qualifier",
               DiagnosticCode::InvalidQueryShape);
      return parts;
    };
    out.ast.name = relationName();
    if (damengProfile) damengEncryption();
    completionKeywords({"BEFORE", "AFTER", "INSTEAD OF"});
    if (eat("BEFORE")) trigger.timing = TriggerTiming::Before;
    else if (eat("AFTER")) trigger.timing = TriggerTiming::After;
    else if (eat("INSTEAD")) {
      need("OF");
      trigger.timing = TriggerTiming::InsteadOf;
    } else fail(damengProfile ? "expected BEFORE, AFTER, or INSTEAD OF in a Dameng DML trigger"
                              : "expected BEFORE, AFTER, or INSTEAD OF in an Oracle DML trigger");
    do {
      completionKeywords({"INSERT", "UPDATE", "DELETE"});
      const auto origin = token().range;
      TriggerEvent event;
      if (eat("INSERT")) event = TriggerEvent::Insert;
      else if (eat("UPDATE")) event = TriggerEvent::Update;
      else if (eat("DELETE")) event = TriggerEvent::Delete;
      else fail("expected INSERT, UPDATE, or DELETE in a trigger");
      if (std::find(trigger.events.begin(), trigger.events.end(), event) != trigger.events.end())
        failAt(origin, "duplicate trigger event", DiagnosticCode::InvalidQueryShape);
      trigger.events.push_back(event);
      if (event == TriggerEvent::Update && eat("OF")) {
        if (trigger.timing == TriggerTiming::InsteadOf)
          failAt(origin, "INSTEAD OF triggers do not accept UPDATE OF", DiagnosticCode::InvalidQueryShape);
        std::set<std::string> unique;
        do {
          if (trigger.updateColumns.size() >= std::min<std::size_t>(128, lexed.options.limits.columnsPerQuery))
            fail("trigger UPDATE OF column limit exceeded", DiagnosticCode::ResourceLimit);
          const auto field = token().range;
          auto column = name(false);
          if (!unique.insert(column).second)
            failAt(field, "duplicate trigger column", DiagnosticCode::DuplicateAlias);
          trigger.updateColumns.push_back({std::move(column), field});
        } while (eat(","));
      }
      completionKeywords({"OR", "ON"});
    } while (eat("OR"));
    if (damengProfile && is("LOCAL"))
      fail("LOCAL triggers require Dameng MPP execution semantics", DiagnosticCode::UnsupportedSyntax);
    need("ON");
    if (atCompletionSite()) completionSite->triggerRelation = true;
    trigger.relationOrigin.begin = token().range.begin;
    trigger.relation = relationName();
    trigger.relationOrigin.end = tokens[at - 1].range.end;
    if (eat("REFERENCING")) {
      const auto alias = [&] {
        eat("ROW");
        eat("AS");
        if (token().kind != TokenKind::Word)
          fail("expected an unquoted trigger row alias");
        return name(false);
      };
      if (eat("OLD")) {
        trigger.oldAlias = alias();
        if (eat("NEW")) trigger.newAlias = alias();
      } else {
        need("NEW");
        trigger.newAlias = alias();
        if (eat("OLD")) trigger.oldAlias = alias();
      }
    }
    completionKeywords({"FOR EACH ROW", "FOR EACH STATEMENT", "DECLARE", "BEGIN"});
    if (eat("FOR")) {
      need("EACH");
      completionKeywords({"ROW", "STATEMENT"});
      trigger.eachRow = eat("ROW");
      if (!*trigger.eachRow) need("STATEMENT");
    }
    if (trigger.timing == TriggerTiming::InsteadOf && trigger.eachRow == false)
      fail("INSTEAD OF triggers must be row level", DiagnosticCode::InvalidQueryShape);
    if ((trigger.oldAlias || trigger.newAlias) && !trigger.rowLevel())
      fail("REFERENCING requires a row-level trigger", DiagnosticCode::InvalidQueryShape);
    enter();
    if (trigger.rowLevel()) {
      const auto oldName = trigger.oldAlias.value_or("OLD");
      const auto newName = trigger.newAlias.value_or("NEW");
      if (oldName == newName)
        fail("OLD and NEW trigger aliases must be distinct", DiagnosticCode::DuplicateAlias);
      const bool onlyDelete = trigger.events.size() == 1 && trigger.events.front() == TriggerEvent::Delete;
      trigger.oldRow = declareImplicit(":" + oldName, "record", 0, true);
      trigger.newRow = declareImplicit(":" + newName, "record", 0, trigger.timing != TriggerTiming::Before || onlyDelete);
    }
    if (!damengProfile) {
      while (true) {
        if (eat("ENABLE") || eat("DISABLE")) continue;
        if (eat("FOLLOWS") || eat("PRECEDES")) {
          do {
            qualified();
          } while (eat(","));
          continue;
        }
        break;
      }
    } else if (is("FOLLOWS") || is("PRECEDES")) {
      fail("Dameng trigger ordering requires an ordering dependency model", DiagnosticCode::UnsupportedSyntax);
    }
    if (trigger.rowLevel()) completionKeywords({"WHEN", "DECLARE", "BEGIN"});
    if (is("WHEN")) {
      const auto start = take().range.begin;
      if (!trigger.rowLevel())
        fail("WHEN requires a row-level trigger", DiagnosticCode::InvalidQueryShape);
      need("(");
      const auto conditionStart = tokens[at - 1].range.end;
      ProceduralAstNode condition;
      condition.kind = ProceduralKind::DamengTriggerCondition;
      condition.scope = scope;
      condition.expression = expressionUntil({")"});
      if (completionSite && completionSite->offset >= conditionStart && completionSite->offset <= token().range.begin)
        completionSite->damengTriggerCondition = true;
      if (condition.expression.begin == condition.expression.end && !completionRecovery)
        fail("expected a trigger WHEN condition");
      need(")");
      condition.origin = {start, tokens[at - 1].range.end};
      trigger.condition = node(std::move(condition));
    }
    completionKeywords({"DECLARE", "BEGIN"});
    out.ast.body = block(false, out.ast.name.back());
    need(";");
    out.ast.origin = {0, tokens[at - 1].range.end};
    leave();
    out.model.syntax = out.ast;
  }

void RoutineParser::sqlServerTriggerDefinition() {
    auto &trigger = out.ast.sqlServerTrigger.emplace();
    const auto relationName = [&] {
      const auto start = token().range.begin;
      std::vector<std::string> parts;
      do {
        if (parts.size() == 2)
          failAt({start, token().range.end}, "SQL Server trigger names accept only a schema qualifier",
                 DiagnosticCode::InvalidQueryShape);
        if (token().kind == TokenKind::Parameter)
          fail("a SQL Server trigger or its target cannot be a variable", DiagnosticCode::InvalidQueryShape);
        parts.push_back(name(false));
      } while (eat("."));
      return parts;
    };
    const auto nameBegin = token().range.begin;
    out.ast.name = relationName();
    const SourceRange nameOrigin{nameBegin, tokens[at - 1].range.end};
    completionKeywords({"ON"});
    need("ON");
    completionKeywords({"DATABASE", "ALL SERVER"});
    if (atCompletionSite()) completionSite->triggerRelation = true;
    trigger.relationOrigin.begin = token().range.begin;
    if (eat("DATABASE")) {
      trigger.scope = SqlServerTriggerScope::Database;
    } else if (eat("ALL")) {
      completionKeywords({"SERVER"});
      need("SERVER");
      trigger.scope = SqlServerTriggerScope::Server;
    } else {
      trigger.relation = relationName();
    }
    trigger.relationOrigin.end = tokens[at - 1].range.end;
    const bool dml = trigger.scope == SqlServerTriggerScope::Relation;
    if (!dml && out.ast.name.size() != 1)
      failAt(nameOrigin, "database and server triggers cannot have a schema qualifier", DiagnosticCode::InvalidQueryShape);
    const bool withOptions = sqlServerModuleOptions();
    const bool native = trigger.nativeCompilation || out.ast.sqlServerSchemaBinding.has_value();
    if (native && (!trigger.nativeCompilation || !out.ast.sqlServerSchemaBinding || !out.ast.sqlServerExecuteAs))
      fail("native SQL Server triggers require NATIVE_COMPILATION, SCHEMABINDING and EXECUTE AS",
           DiagnosticCode::InvalidQueryShape);
    if (dml && !native) completionKeywords({"FOR", "AFTER", "INSTEAD OF"});
    else completionKeywords({"FOR", "AFTER"});
    if (!withOptions && atCompletionSite()) completionSite->keywords.emplace_back("WITH");
    trigger.forKeyword = eat("FOR");
    if (trigger.forKeyword || eat("AFTER")) trigger.timing = TriggerTiming::After;
    else if (dml && !native && eat("INSTEAD")) {
      completionKeywords({"OF"});
      need("OF");
      trigger.timing = TriggerTiming::InsteadOf;
    } else fail(dml && !native ? "expected FOR, AFTER, or INSTEAD OF in a SQL Server trigger" :
                                "expected FOR or AFTER in this SQL Server trigger");
    if (!dml) {
      std::set<std::string> seen;
      const bool server = trigger.scope == SqlServerTriggerScope::Server;
      do {
        if (server && seen.empty())
          completionKeywords({"LOGON", "DDL_SERVER_LEVEL_EVENTS", "CREATE_DATABASE", "ALTER_DATABASE",
                              "DROP_DATABASE", "CREATE_LOGIN", "ALTER_LOGIN", "DROP_LOGIN"});
        else if (server)
          completionKeywords({"DDL_SERVER_LEVEL_EVENTS", "CREATE_DATABASE", "ALTER_DATABASE", "DROP_DATABASE",
                              "CREATE_LOGIN", "ALTER_LOGIN", "DROP_LOGIN"});
        else
          completionKeywords({"DDL_DATABASE_LEVEL_EVENTS", "DDL_TABLE_EVENTS", "CREATE_TABLE", "ALTER_TABLE",
                              "DROP_TABLE", "CREATE_VIEW", "ALTER_VIEW", "DROP_VIEW"});
        if (token().kind != TokenKind::Word || is("AS") || is("NOT"))
          fail("expected a SQL Server trigger event or event group");
        const auto event = take();
        const auto name = asciiUpper(event.value);
        if (name == "LOGON" && (!server || !seen.empty() || is(",")))
          failAt(event.range, "LOGON must be the only event of an ALL SERVER trigger", DiagnosticCode::InvalidQueryShape);
        if (name == "INSERT" || name == "UPDATE" || name == "DELETE")
          failAt(event.range, "row events require a table or view trigger", DiagnosticCode::InvalidQueryShape);
        if (!seen.insert(name).second)
          failAt(event.range, "duplicate SQL Server trigger event", DiagnosticCode::InvalidQueryShape);
        trigger.namedEvents.push_back({name, event.range});
      } while (eat(","));
    } else {
      do {
        completionKeywords({"INSERT", "UPDATE", "DELETE"});
        const auto origin = token().range;
        TriggerEvent event;
        if (eat("INSERT")) event = TriggerEvent::Insert;
        else if (eat("UPDATE")) event = TriggerEvent::Update;
        else if (eat("DELETE")) event = TriggerEvent::Delete;
        else fail("expected INSERT, UPDATE, or DELETE in a SQL Server DML trigger");
        if (std::find(trigger.events.begin(), trigger.events.end(), event) != trigger.events.end())
          failAt(origin, "duplicate SQL Server trigger event", DiagnosticCode::InvalidQueryShape);
        trigger.events.push_back(event);
      } while (eat(","));
    }
    if (dml && !native) completionKeywords({"NOT FOR REPLICATION", "AS"});
    if (dml && !native && eat("NOT")) {
      completionKeywords({"FOR REPLICATION"});
      need("FOR");
      completionKeywords({"REPLICATION"});
      need("REPLICATION");
      trigger.notForReplication = true;
    }
    if (!dml || native || trigger.notForReplication) completionKeywords({"AS"});
    need("AS");
    enter();
    ProceduralAstNode root;
    root.kind = ProceduralKind::Block;
    root.scope = scope;
    root.origin.begin = token().range.begin;
    root.children = list({});
    if (root.children.empty() && !completionSite) fail("expected a SQL Server trigger body");
    root.origin.end = at ? tokens[at - 1].range.end : token().range.end;
    out.ast.body = node(std::move(root));
    eat(";");
    out.ast.origin = {0, completionRecovery ? token().range.end : (at ? tokens[at - 1].range.end : 0)};
    leave();
    out.model.syntax = out.ast;
  }

void RoutineParser::firebirdRoutine() {
    const auto begin = token().range.begin;
    auto &module = out.ast.firebirdModule.emplace();
    if (eat("EXECUTE")) {
      need("BLOCK");
      out.ast.anonymousBlock = true;
    } else {
      if (eat("ALTER")) {
        out.ast.action = RoutineDefinitionAction::Alter;
      } else if (eat("RECREATE")) {
        out.ast.action = RoutineDefinitionAction::Recreate;
      } else {
        need("CREATE");
        if (eat("OR")) {
          need("ALTER");
          out.ast.action = RoutineDefinitionAction::CreateOrAlter;
        }
      }
      if (eat("FUNCTION")) out.ast.function = true;
      else if (eat("TRIGGER")) module.trigger.emplace();
      else need("PROCEDURE");
      out.ast.name = {name(false)};
    }
    enter();
    if (module.trigger) firebirdTriggerHeader(*module.trigger);
    else if (is("(")) firebirdParameters(out.ast.parameters, false);
    if (out.ast.function) {
      completionKeywords({"RETURNS"});
      need("RETURNS");
      ProceduralSymbol result;
      firebirdDeclarationType(result, TypeUse::Signature);
      if (result.firebirdNotNull) fail("Firebird function result types do not accept NOT NULL");
      out.ast.result = std::move(result.type);
      module.resultCollation = std::move(result.firebirdCollation);
      out.ast.deterministic = eat("DETERMINISTIC");
    } else if (!module.trigger && eat("RETURNS")) {
      firebirdParameters(module.outputs, true);
    }
    if (!out.ast.anonymousBlock && !(module.trigger && module.trigger->dropSecurity) && eat("SQL")) {
      completionKeywords({"SECURITY"});
      need("SECURITY");
      completionKeywords({"DEFINER", "INVOKER"});
      if (eat("DEFINER")) module.securityDefiner = true;
      else {
        need("INVOKER");
        module.securityDefiner = false;
      }
    }
    // Preserve the alternatives recorded at the end of the trigger
    // header unless the optional security clause has been consumed.
    if (!module.trigger || module.securityDefiner.has_value() || module.trigger->dropSecurity)
      completionKeywords({"AS"});
    if (module.trigger && out.ast.action == RoutineDefinitionAction::Alter && !is("AS")) {
      const auto &trigger = *module.trigger;
      if (!trigger.active && !trigger.timing && !trigger.position && !trigger.dropSecurity && !module.securityDefiner)
        fail("ALTER TRIGGER requires a header or body change");
    } else {
      need("AS");
      if (module.trigger && !module.trigger->databaseEvent) {
        auto &trigger = *module.trigger;
        if (trigger.events.size() != 1 || trigger.events.front() != TriggerEvent::Insert)
          trigger.oldRow = declareImplicit("OLD", "record", 0, true);
        if (trigger.events.size() != 1 || trigger.events.front() != TriggerEvent::Delete)
          trigger.newRow = declareImplicit("NEW", "record", 0, trigger.timing == TriggerTiming::After);
      }
      out.ast.body = block(true);
    }
    eat(";");
    out.ast.origin = {begin, tokens[at - 1].range.end};
    leave();
    out.model.syntax = out.ast;
  }

RoutineParser::RoutineParser(Dialect d, std::string text, LanguageOptions opts, bool recovery,
                RoutineCompletionSite *site, const CatalogSnapshot *catalog,
                const NameResolutionContext *resolution)
    : lexed(d, std::move(text), std::move(opts), "<routine>"),
        completionRecovery(recovery), completionSite(site), catalog(catalog), resolution(resolution) {
    out.ast.dialect = d;
    out.ast.extension = lexed.options.extension;
    out.ast.securityDefiner = mysql(d) || d == Dialect::Oracle;
    out.ast.scopes.emplace_back();
    out.ast.symbols.emplace_back();
    out.ast.cursors.emplace_back();
    out.ast.oracleRefCursorTypes.emplace_back();
    out.ast.oracleRecordTypes.emplace_back();
    out.ast.oracleCollectionTypes.emplace_back();
    out.ast.oracleSubprograms.emplace_back();
    out.ast.nodes.emplace_back();
    lex(lexed, true, true);
    for (const auto &t : lexed.tokens)
      if (t.kind != TokenKind::Comment)
        tokens.push_back(t);
  }

} // namespace quesail::sql::compiler::routine_detail
