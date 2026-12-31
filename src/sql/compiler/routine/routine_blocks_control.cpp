#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler::routine_detail {

void RoutineParser::numericFor(ProceduralAstNode &n) {
    n.kind = ProceduralKind::NumericFor;
    const bool oracle = dialectRoutineTraits(lexed.dialect).isOracleEngine;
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
      out.model.scopes[scope].label = n.loopLabel;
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
      const auto cursorType = ref ? out.model.symbols.at(ref).oracleRefCursorType : 0;
      const auto *cursor = cursorType ? &out.model.oracleRefCursorTypes.at(out.model.oracleRefCursorTypes.at(cursorType).shape) : nullptr;
      const bool strongRef = cursor && cursor->result;
      const bool runtimeRow = dynamic || (ref && !strongRef);
      const bool pair = control.kind == ForIterationKind::Pairs;
      const bool indices = control.kind == ForIterationKind::Indices;
      if (pair || indices) {
        auto &key = out.model.symbols.at(n.target);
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
        auto &record = out.model.symbols.at(query.target);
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
        if (*collection != ForIterationKind::Values && out.model.symbols.at(n.target).oracleIterandMutable == true)
          failAt(out.model.symbols.at(n.target).origin, "a collection index iterand cannot be MUTABLE",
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
          auto &value = out.model.nodes.at(control.first).syntax;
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
        auto &symbol = out.model.symbols.at(id);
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
    const bool positionalParameter = dialectRoutineTraits(lexed.dialect).isPostgresEngine &&
        token().kind == TokenKind::Parameter && !token().value.empty() && token().value.front() == '$';
    const bool triggerParam = out.model.damengTrigger && token().kind == TokenKind::Parameter &&
        !token().value.empty() && token().value.front() == ':';
    const bool triggerSpaced = out.model.damengTrigger && is(":") &&
        (token(1).kind == TokenKind::Word || token(1).kind == TokenKind::Identifier) && is(".", 2);
    const bool triggerField = triggerParam || triggerSpaced;
    std::string spelling;
    if (positionalParameter) spelling = take().value;
    else if (triggerParam) spelling = asciiUpper(take().value);
    else if (triggerSpaced) { take(); spelling = ":" + asciiUpper(take().value); }
    else spelling = name();
    const auto *mySqlTrigger = out.model.mySqlTrigger ? &*out.model.mySqlTrigger : nullptr;
    if (mySqlTrigger && is(".") && (spelling == "old" || spelling == "new")) {
      const auto receiver = SourceRange{start, tokens[at - 1].range.end};
      const auto row = spelling == "old" ? mySqlTrigger->oldRow : mySqlTrigger->newRow;
      if (completionSite && token(1).range.begin == completionSite->offset)
        completionSite->variableTarget = true;
      if (!row)
        failAt(receiver, "this trigger event has no " + asciiUpper(spelling) + " row",
               DiagnosticCode::InvalidQueryShape);
      if (!mySqlSet || !assignment || !routineSymbolWritable(lexed.model.sourceProfile(), out.model.symbols.at(row)))
        failAt(receiver, "this trigger row is read-only in " + std::string(action),
               DiagnosticCode::InvalidQueryShape);
      need(".");
      assignment->targetFieldOrigin = token().range;
      assignment->targetField = name(false);
      return row;
    }
    const auto direct = positionalParameter ? 0 : find(spelling);
    if (isMySqlTriggerRow(out.model, direct))
      failAt({start, tokens[at - 1].range.end}, "trigger rows require an explicit OLD or NEW column",
             DiagnosticCode::InvalidQueryShape);
    const bool pg = dialectRoutineTraits(lexed.dialect).isPostgresEngine;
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
        forEachPostgresParameter(out.model, [&](std::size_t position, ProceduralSymbolId symbol) {
          if (position == ordinal) id = symbol;
        });
    } else if (assignment && direct && (out.model.symbols[direct].record || postgresMember)) {
      id = direct;
    } else if ((dialectRoutineTraits(lexed.dialect).isPostgresEngine || dialectRoutineTraits(lexed.dialect).isOracleEngine) && eat(".")) {
      const auto label = std::move(spelling);
      spelling = name();
      id = qualifiedLocal(label, spelling);
    } else id = direct;
    if (!triggerField && assignment && id && (out.model.symbols[id].record || pg) && eat(".")) {
      const auto field = token().range;
      assignment->targetField = name(false);
      assignment->targetFieldOrigin = field;
      if (dialectRoutineTraits(lexed.dialect).isOracleEngine || pg) {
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
    const auto &symbol = out.model.symbols[id];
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
    const bool stackedAllowed=dialectRoutineTraits(lexed.dialect).supportsStackedDiagnostics;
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
    if (out.model.function)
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
    const auto id = static_cast<ProceduralCursorId>(out.model.cursors.size());
    const auto &symbols = out.model.scopes[scope].symbols;
    if (dialectRoutineTraits(lexed.dialect).isOracleEngine &&
        std::any_of(symbols.begin(), symbols.end(), [&](auto symbol) {
          return out.model.symbols[symbol].name == cursor.name;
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
    out.model.cursors.push_back(std::move(cursor));
    out.model.scopes[scope].cursors.push_back(id);
    return id;
  }

auto RoutineParser::oracleCursorDeclaration() -> std::uint32_t {
    CstSpanGuard cursorGuard(*this, cst::SyntaxKind::CursorDecl, token().range.begin);
    ProceduralAstNode n;
    n.kind = ProceduralKind::CursorDeclare;
    n.origin.begin = take().range.begin;
    const auto enclosing = scope;
    ProceduralCursor cursor;
    cursor.origin = token().range;
    cursor.name = name();
    n.scope = enter();
    if (eat("(")) {
      CstSpanGuard paramGuard(*this, cst::SyntaxKind::ParameterList, tokens[at - 1].range.begin);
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
           visible = out.model.scopes[visible].parent) {
        if (const auto found = cursors.find({visible, spelling}); found != cursors.end())
          use.cursor = found->second;
        for (auto id : out.model.scopes[visible].symbols)
          if (out.model.symbols[id].name == spelling) {
            use.variable = id;
            break;
          }
      }
    }
    if (use.variable) {
      const auto &symbol = out.model.symbols.at(use.variable);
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
                        std::string(out.model.edbSpl ? "undeclared SPL cursor: " : "undeclared Oracle cursor: ") + spelling});
    if (argumentsAllowed) cursorArguments(n);
  }

void RoutineParser::cursorArguments(ProceduralAstNode &n) {
    const bool pg = dialectRoutineTraits(lexed.dialect).isPostgresEngine;
    auto &use = *n.cursor;
    const auto &formals = out.model.cursors[use.cursor].parameters;
    std::set<ProceduralSymbolId> bound;
    bool namedSeen = false;
    if (eat("(") && !eat(")")) {
      CstSpanGuard paramGuard(*this, cst::SyntaxKind::ArgumentList, tokens[at - 1].range.begin);
      do {
        if (use.arguments.size() >= lexed.options.limits.columnsPerQuery)
          fail("cursor argument count exceeds the column limit", DiagnosticCode::ResourceLimit);
        if (completionSite && completionSite->offset == token().range.begin) {
          completionSite->cursorAssociationPresent = is("=>", 1) || (pg && is(":=", 1));
          if (!mariaOracle()) for (const auto &formal : formals)
            if (!bound.count(formal.symbol))
              completionSite->cursorArguments.push_back(out.model.symbols[formal.symbol].name);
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
            return out.model.symbols[candidate.symbol].name == argument.name;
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
             "missing cursor parameter: " + out.model.symbols[formal.symbol].name});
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
      const auto &symbol = out.model.symbols.at(n.cursor->variable);
      if (!routineSymbolWritable({lexed.dialect, lexed.options.extension}, symbol))
        failAt(n.cursor->origin, "OPEN FOR needs a writable cursor variable",
               DiagnosticCode::InvalidQueryShape);
      need("FOR");
      const bool strong = symbol.oracleRefCursorType &&
          out.model.oracleRefCursorTypes[symbol.oracleRefCursorType].result.has_value();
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
      if (routineTraits().supportsOracleCompatCollections)
        completionKeywords({"INTO", "BULK COLLECT INTO"});
      if (eat("BULK")) {
        if (!routineTraits().supportsOracleCompatCollections)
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
    CstSpanGuard cursorGuard(*this, cst::SyntaxKind::CursorDecl, token().range.begin);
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
      CstSpanGuard paramGuard(*this, cst::SyntaxKind::ParameterList, tokens[at - 1].range.begin);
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
      forEachPostgresParameter(out.model, [&](std::size_t ordinal, ProceduralSymbolId id) {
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
      for (auto visible = scope; visible && !use.cursor; visible = out.model.scopes[visible].parent) {
        const auto found = cursors.find({visible, spelling});
        if (found != cursors.end() &&
            out.model.cursors[found->second].postgresVariable == use.variable)
          use.cursor = found->second;
      }
    }
    if (!use.variable ||
        (!postgresRefcursor(out.model.symbols[use.variable]) &&
         out.model.symbols[use.variable].type.anchor != TypeAnchor::Type))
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
                                  (routineTraits().supportsOpenGaussPlSqlCompat && is("BULK", 1)) ||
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
        if (routineTraits().supportsOpenGaussPlSqlCompat && eat("BULK")) {
          oracleBulkFetchTargets(statement.cursor->oracleBulkFetch.emplace());
        } else {
          need("INTO");
          dynamicDestinationList(statement.cursor->destinations, "FETCH INTO");
        }
      }
    }
    need(";");
  }

auto RoutineParser::cursorDeclaration() -> std::uint32_t {
    CstSpanGuard cursorGuard(*this, cst::SyntaxKind::CursorDecl, token().range.begin);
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
    CstSpanGuard cursorGuard(*this, cst::SyntaxKind::CursorDecl, token().range.begin);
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
    out.model.cursors.at(id).firebirdRecord = declare(std::move(record));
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
    if (cursor.cursor && out.model.cursors.at(cursor.cursor).firebirdImplicit)
      failAt(cursor.origin, "FOR SELECT cursors cannot be opened, fetched, or closed explicitly",
             DiagnosticCode::InvalidQueryShape);
    if (!cursor.cursor)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, cursor.origin, "undeclared Firebird cursor: " + spelling});
    if (cursor.cursor && cursor.movement && cursor.movement->direction != PgCursorDirection::Next &&
        out.model.cursors.at(cursor.cursor).scroll != PgCursorScroll::Yes)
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
      if (is("GROUP") && is("NEXT", 1) && is("ROW", 2) &&
          (mariaOracle() || dialectRoutineTraits(lexed.dialect).isMariaDbEngine)) {
        take(); take(); take();
        n.kind = ProceduralKind::Null;
        need(";");
        return;
      }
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
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine || (!is("SELECT") && !is("WITH"))) return;
    if (dialectRoutineTraits({lexed.dialect, lexed.options.extension}).isExactMySqlProfile) return;
    const auto [select, into] = selectIntoTokens(begin, end);
    if (into == end) {
      if (firebird()) fail("Firebird PSQL SELECT requires INTO destinations");
      return;
    }
    if (routineTraits().supportsOracleCompatBulkSelect &&
        into > select + 2 && structuralSpelling(tokens[into - 2]) == "BULK" &&
        structuralSpelling(tokens[into - 1]) == "COLLECT") {
      n.oracleBulkSelect = true;
      return;
    }
    at = into + 1;
    if (dialectRoutineTraits(lexed.dialect).isMySqlEngine && (is("OUTFILE") || is("DUMPFILE"))) return;
    auto &assignment = n.selectInto.emplace();
    assignment.origin.begin = tokens[into].range.begin;
    assignment.mode = (firebird() || mysql(lexed.dialect)) ? SelectIntoMode::SingleRowOrUnchanged :
        (dialectRoutineTraits(lexed.dialect).isOracleEngine || out.model.edbSpl) ? SelectIntoMode::ExactlyOne : SelectIntoMode::FirstRowOrNull;
    if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && !out.model.edbSpl && eat("STRICT"))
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
      const auto id = scalarTarget("SELECT INTO", !mysql(lexed.dialect) || dialectRoutineTraits(lexed.dialect).isMariaDbEngine
                                                   ? &destination : nullptr);
      if (destination.targetField) {
        SelectIntoAssignment::Field field{assignment.targets.size(), {}, destination.targetFieldOrigin};
        field.path.push_back(std::move(*destination.targetField));
        for (auto &part : destination.targetFieldPath) field.path.push_back(std::move(part));
        assignment.fields.push_back(std::move(field));
      } else if (id && out.model.symbols[id].record) {
        wholeRecord = true;
      }
      assignment.targets.push_back(id);
    } while (eat(","));
    assignment.recordTarget = assignment.targets.size() == 1 && wholeRecord;
    if (wholeRecord && !assignment.recordTarget)
      fail("a record must be the sole SELECT INTO target", DiagnosticCode::InvalidQueryShape);
    assignment.origin.end = tokens[at - 1].range.end;
    if (firebird() && at < end) fail("Firebird SELECT INTO must follow the query clauses");
    const bool beforeProjection = dialectRoutineTraits(lexed.dialect).isPostgresEngine && into == select + 1;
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
    if (!returning || (!firebird() && at == end)) {
      at = start;
      return;
    }
    auto &into = statement.firebirdReturningInto.emplace();
    into.origin.begin = token().range.begin;
    need("INTO");
    if (!firebird() && eat("STRICT")) into.strict = true;
    dynamicDestinationList(into.targets, "RETURNING INTO");
    if (at != end)
      fail(firebird() ? "Firebird RETURNING INTO must end the write statement"
                      : "PL/pgSQL RETURNING INTO must end the write statement");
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
    if (!dialectRoutineTraits(lexed.dialect).isOracleEngine && !out.model.edbSpl) return false;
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
    if (dialectRoutineTraits({lexed.dialect, lexed.options.extension}).isExactOracleProfile && is("@", part)) {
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
    CstSpanGuard callGuard(*this, cst::SyntaxKind::CallStatement, token().range.begin);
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
      const bool supportsDefault = dialectRoutineTraits(lexed.dialect).supportsMySqlDefaultInSet && item.kind == ProceduralKind::Assign;
      if (atCompletionSite()) {
        using Default = RoutineCompletionSite::AssignmentDefault;
        if (!supportsDefault) completionSite->mysqlAssignmentDefault = Default::Unavailable;
        else completionSite->mysqlAssignmentDefault = isMySqlTriggerRow(out.model, item.target)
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
        if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::AssignStatement, item.origin);
        return node(std::move(item));
      }
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::AssignStatement, item.origin);
      n.children.push_back(node(std::move(item)));
    } while (eat(","));
    if (!eventBody || token().kind != TokenKind::End) statementEnd();
    n.origin.end = tokens[at - 1].range.end;
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::AssignStatement, n.origin);
    return node(std::move(n));
  }

} // namespace quesail::sql::compiler::routine_detail
