#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"
#include "../../oracle_script.hpp"
#include "postgres_block.hpp"
#include "quesail/sql/client_line.hpp"

namespace quesail::sql::compiler {
void applyMySqlRoutineScope(const RoutineModel &ast, NameResolutionContext &names) {
  if (!dialectRoutineTraits({ast.dialect, ast.extension}).allowsMySqlRoutineScope ||
      names.separateMySqlSchema) return;
  const auto &owner = ast.mySqlTrigger && ast.mySqlTrigger->header.target.size() == 2
      ? ast.mySqlTrigger->header.target : ast.name;
  // A trigger's subject determines the namespace for both OLD and NEW.
  // Keep an omitted schema empty, but never use an unrelated editor schema.
  if (ast.mySqlTrigger && !names.schema.empty()) names.schema = names.database;
  if (owner.size() == 2 && owner.front() != names.database) {
    if (!names.database.empty() && names.schema == names.database) names.schema = owner.front();
    else names.schema.clear();
    names.database = owner.front();
    names.routines.clear();
  }
}

const char *firebirdDatabaseEventName(FirebirdDatabaseEvent event) {
  switch (event) {
  case FirebirdDatabaseEvent::Connect: return "CONNECT";
  case FirebirdDatabaseEvent::Disconnect: return "DISCONNECT";
  case FirebirdDatabaseEvent::TransactionStart: return "TRANSACTION START";
  case FirebirdDatabaseEvent::TransactionCommit: return "TRANSACTION COMMIT";
  case FirebirdDatabaseEvent::TransactionRollback: return "TRANSACTION ROLLBACK";
  }
  return "";
}
} // namespace quesail::sql::compiler

namespace quesail::sql::compiler::routine_detail {

bool oracleIterationNumeric(ValueType type) {
  return type == ValueType::Integer || type == ValueType::Decimal;
}
bool containsOracleIteratorClause(std::string_view sql) {
  constexpr std::string_view keyword = "FOR";
  return std::search(sql.begin(), sql.end(), keyword.begin(), keyword.end(),
      [](char input, char word) { return input == word || input == word + ('a' - 'A'); }) != sql.end();
}
bool mySqlTriggerExtensionSupported(SqlExtension extension) {
  return usesCoreSqlGrammar(extension) || extension == SqlExtension::MariaDbOracle;
}
bool supportsOracleCompatPackage(DialectProfile profile, bool postgresPackages) {
  const auto traits = dialectRoutineTraits(profile);
  return traits.supportsOracleCompatPackage || (traits.isPostgresEngine && postgresPackages);
}
std::optional<Diagnostic> unavailableRoutine(Dialect dialect, const LanguageOptions &options,
                                             std::size_t sourceBytes) {
  if (hasFeatureGrammar({dialect, options.extension}, SqlFeature::RoutineSqlBody)) return {};
  return Diagnostic{DiagnosticCode::UnsupportedSyntax, {0, sourceBytes},
      dialectRoutineTraits(dialect).rejectsStoredRoutines ? "TiDB does not support stored procedures or stored functions" :
      "Quesail has no SQL routine body compiler for this dialect profile"};
}
void recordDiagnostic(RoutineCompilation &out, std::size_t limit, Diagnostic diagnostic) {
  if (out.diagnostics.size() < std::max<std::size_t>(1, limit)) {
    out.diagnostics.push_back(std::move(diagnostic));
    return;
  }
  // Body parsing and binding can discover errors in different source orders.
  auto last = std::max_element(out.diagnostics.rbegin(), out.diagnostics.rend(),
      [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
  if (diagnostic.range.begin < last->range.begin)
    *last = std::move(diagnostic);
}
std::optional<std::string> firebirdLiteralBindingError(
    const ModelExpression &expression, const FirebirdDynamicSql &command,
    const LanguageOptions &options) {
  if (expression.kind != ExprKind::String || expression.value.empty()) return {};
  Compilation payload(firebirdRoutineDialect(), expression.value, options, "<dynamic SQL>");
  lex(payload);
  if (!payload.diagnostics.empty()) return {};
  const auto start = std::find_if(payload.tokens.begin(), payload.tokens.end(), [](const auto &token) {
    return token.kind != TokenKind::Comment;
  });
  if (start == payload.tokens.end() || start->kind != TokenKind::Word) return {};
  const auto operation = asciiUpper(start->value);
  if (operation != "SELECT" && operation != "WITH" && operation != "INSERT" &&
      operation != "UPDATE" && operation != "DELETE" && operation != "MERGE") return {};
  std::size_t positional = 0;
  std::set<std::string> named;
  for (auto token = start; token != payload.tokens.end(); ++token) {
    if (token->kind == TokenKind::Parameter && token->value == "?") ++positional;
    if (token->kind != TokenKind::Symbol || token->value != ":") continue;
    const auto next = std::next(token);
    if (next == payload.tokens.end() || next->range.begin != token->range.end) continue;
    if (next->kind == TokenKind::Identifier)
      return "Firebird dynamic SQL placeholder names must be unquoted identifiers";
    if (next->kind == TokenKind::Word) named.insert(asciiUpper(next->value));
  }
  const bool namedBindings = !command.bindings.empty() && command.bindings.front().name.has_value();
  if (positional && !named.empty())
    return "Firebird dynamic SQL cannot mix named and positional placeholders";
  if (positional && namedBindings)
    return "Firebird dynamic SQL uses positional placeholders but received named arguments";
  if (!named.empty() && (!namedBindings && !command.bindings.empty()))
    return "Firebird dynamic SQL uses named placeholders but received positional arguments";
  if (!namedBindings) {
    if (!named.empty()) return "Firebird dynamic SQL is missing a binding for :" + *named.begin();
    if (positional != command.bindings.size())
      return "Firebird dynamic SQL positional argument count does not match the command text";
    return {};
  }
  for (const auto &binding : command.bindings) {
    if (!named.erase(*binding.name) && !binding.excess)
      return "Firebird dynamic SQL has no placeholder for " + *binding.name;
  }
  if (!named.empty()) return "Firebird dynamic SQL is missing a binding for :" + *named.begin();
  return {};
}
bool mysql(Dialect d) { return dialectRoutineTraits(d).isMySqlFamilyEngine; }
bool mysqlEventDialect(Dialect dialect) { return dialectRoutineTraits(dialect).isMySqlEventDialect; }
bool supportedEventUnit(IntervalUnit unit) {
  return unit != IntervalUnit::None && unit != IntervalUnit::Microsecond &&
         unit <= IntervalUnit::MinuteSecond;
}
std::string structuralSpelling(const Token &token) {
  if (token.kind == TokenKind::Word)
    return asciiUpper(token.value);
  if (token.kind == TokenKind::Symbol || token.kind == TokenKind::Number)
    return token.value;
  return {};
}

auto RoutineParser::name(bool variable) -> std::string {
    auto t = token();
    if (t.value.empty() ||
        (t.kind != TokenKind::Word && t.kind != TokenKind::Identifier &&
         !(dialectRoutineTraits(lexed.dialect).isSqlServerEngine && t.kind == TokenKind::Parameter)))
      fail("expected routine identifier");
    take();
    auto value = t.value;
    if (t.kind == TokenKind::Parameter && !value.empty() && value[0] == '@')
      value.erase(0, 1);
    auto key = canonicalIdentifier(lexed.dialect, value,
                                   t.kind == TokenKind::Identifier);
    if (variable && (mysql(lexed.dialect) || (dialectRoutineTraits(lexed.dialect).isSqlServerEngine &&
         lexed.options.sqlServerCaseSensitiveIdentifiers != true)))
      for (auto &ch : key)
        if (ch >= 'A' && ch <= 'Z')
          ch += 32;
    return key;
  }

auto RoutineParser::declare(ProceduralSymbol v) -> ProceduralSymbolId {
    if (!v.name.empty() && findInScope(scope, v.name))
      fail("duplicate symbol in the same scope: " + v.name, DiagnosticCode::DuplicateAlias);
    if (dialectRoutineTraits(lexed.dialect).isOracleEngine &&
        (cursors.count({scope, v.name}) || oracleTypes.count({scope, v.name})))
      failAt(v.origin, "a PL/SQL variable cannot share a name with a cursor or local type",
             DiagnosticCode::DuplicateAlias);
    v.id = std::uint32_t(out.model.symbols.size());
    v.scope = dialectRoutineTraits(lexed.dialect).isSqlServerEngine ? 1 : scope;
    if (v.scope != scope && !v.name.empty() && findInScope(v.scope, v.name))
      fail("duplicate routine variable: " + v.name, DiagnosticCode::DuplicateAlias);
    const auto id = v.id;
    if (!v.name.empty()) symbolsByScope[v.scope].emplace(v.name, id);
    out.model.scopes[v.scope].symbols.push_back(id);
    out.model.symbols.push_back(std::move(v));
    return id;
  }

auto RoutineParser::declareImplicit(std::string name, std::string type, unsigned dimensions,
                                     bool readOnly) -> ProceduralSymbolId {
    ProceduralSymbol symbol;
    symbol.id = static_cast<ProceduralSymbolId>(out.model.symbols.size());
    symbol.scope = scope;
    symbol.kind = SymbolKind::Implicit;
    symbol.record = type == "record";
    symbol.constant = readOnly;
    symbol.name = std::move(name);
    symbol.type.name.push_back(std::move(type));
    symbol.type.arrayDimensions = dimensions;
    symbol.origin = symbol.type.origin = {token().range.begin, token().range.begin};
    out.model.symbols.push_back(std::move(symbol));
    // The hidden outer block also contains the parameters. FOUND takes
    // precedence even when a parameter has the same name.
    auto &symbols = out.model.scopes[scope].symbols;
    symbols.insert(symbols.begin(), out.model.symbols.back().id);
    symbolsByScope[scope].insert_or_assign(out.model.symbols.back().name, out.model.symbols.back().id);
    return out.model.symbols.back().id;
  }

auto RoutineParser::expressionUntil(const std::set<std::string> &stops, bool stopAtFirebirdCursor,
                              std::initializer_list<const char *> tailKeywords,
                              std::pair<std::string_view, std::string_view> stopPhrase) -> SourceRange {
    const auto begin = token().range.begin;
    std::size_t end = begin;
    int parens = 0, cases = 0, brackets = 0;
    while (token().kind != TokenKind::End) {
      const auto word = structuralSpelling(token());
      if (tailKeywords.size() && !parens && !cases && !brackets && end > begin &&
          end < token().range.begin && atCompletionSite()) {
        const auto &before = tokens[at - 1];
        const auto previous = structuralSpelling(before);
        if (before.kind == TokenKind::Number || before.kind == TokenKind::String ||
            before.kind == TokenKind::Parameter || before.kind == TokenKind::Identifier ||
            previous == ")" || previous == "]" ||
            (before.kind == TokenKind::Word && previous != "AND" && previous != "OR" &&
             previous != "NOT" && previous != "IS" && previous != "LIKE" && previous != "BETWEEN" &&
             previous != "IN" && previous != "THEN" && previous != "ELSE"))
          completionKeywords(tailKeywords);
      }
      // IF UPDATE(col) UPDATE dbo.t ... has two unrelated UPDATE tokens.
      // Keep the second one as the beginning of the statement body.
      const bool triggerPredicate = out.model.sqlServerTrigger && word == "UPDATE" && is("(", 1);
      if (!parens && !cases && !brackets && !triggerPredicate &&
          (stops.count(word) || (stopAtFirebirdCursor && word == "AS" && is("CURSOR", 1)) ||
           (!stopPhrase.first.empty() && word == stopPhrase.first &&
            (is(stopPhrase.second, 1) || (completionSite && token(1).range.begin == completionSite->offset)))))
        break;
      if (word == "(")
        ++parens;
      else if (word == ")") {
        if (!parens)
          break;
        --parens;
      } else if (word == "[")
        ++brackets;
      else if (word == "]" && brackets)
        --brackets;
      else if (word == "CASE")
        ++cases;
      else if (word == "END" && cases)
        --cases;
      end = take().range.end;
    }
    if (end == begin)
      fail("expected expression in routine");
    if (completionSite && (dialectRoutineTraits(lexed.dialect).isOracleEngine || out.model.mySqlTrigger || out.model.sqlServerTrigger) &&
        parens > 0 && token().kind == TokenKind::End && begin <= completionSite->offset && completionSite->offset < end) {
      completionSite->openExpression = {begin, end};
      completionSite->missingParentheses = static_cast<std::size_t>(parens);
    }
    return {begin, end};
  }

auto RoutineParser::qualifiedLocal(const std::string &label, const std::string &spelling) const -> ProceduralSymbolId {
    for (auto visible = scope; visible; visible = out.model.scopes[visible].parent) {
      const auto &block = out.model.scopes[visible];
      const auto id = findInScope(visible, spelling);
      if (id) {
        const auto &status = out.model.symbols[id];
        if (status.kind == SymbolKind::ExceptionStatus &&
            routineSymbolLabel(out.model, status) == label)
          return id;
      }
      if (block.label == label) return id;
    }
    return 0;
  }

void RoutineParser::importEdbPackageTypes(const std::vector<std::string> &package, SourceRange use, bool ownPackage) {
    if (!catalog || !resolution || !loadedEdbTypePackages.insert(package).second) return;
    const auto origin = SourceRange{use.begin, use.begin};
    const auto qualifiedType = [&](const auto &type) -> std::optional<OracleTypeReference> {
      if (type.anchor != TypeAnchor::None || type.name.empty()) return {};
      auto name = type.name;
      if (name.size() == 1) name.insert(name.begin(), package.begin(), package.end());
      const auto found = edbPackageTypes.find(name);
      return found == edbPackageTypes.end() ? std::nullopt : std::optional{found->second};
    };
    for (const auto &type : catalog->findEdbPackageTypes(*resolution, package)) {
      checkStop(lexed);
      if (out.model.oracleRecordTypes.size() + out.model.oracleRefCursorTypes.size() >= lexed.options.limits.types)
        failAt(use, "EDB package type budget exceeded", DiagnosticCode::ResourceLimit);
      OracleTypeReference reference{};
      if (type.kind == PackageDeclarationKind::RecordType) {
        OracleRecordType record;
        record.name = type.name;
        record.scope = scope;
        record.origin = origin;
        for (const auto &field : type.recordFields) {
          checkStop(lexed);
          auto &bound = record.fields.emplace_back();
          bound.name = field.name;
          bound.type = field.type;
          bound.type.origin = bound.origin = origin;
          bound.notNull = field.notNull;
          bound.catalogDefault = field.catalogDefault;
          const auto nested = qualifiedType(bound.type);
          if (nested && nested->kind == OracleTypeKind::Record) bound.recordType = nested->id;
        }
        const auto id = static_cast<OracleRecordTypeId>(out.model.oracleRecordTypes.size());
        reference = {OracleTypeKind::Record, id};
        out.model.oracleRecordTypes.push_back(std::move(record));
        if (ownPackage) out.model.scopes[scope].oracleRecordTypes.push_back(id);
      } else if (type.kind == PackageDeclarationKind::RefCursorType) {
        const auto id = static_cast<OracleRefCursorTypeId>(out.model.oracleRefCursorTypes.size());
        OracleRefCursorType cursor;
        cursor.name = type.name;
        cursor.scope = scope;
        cursor.origin = origin;
        cursor.result = type.cursorResult;
        if (cursor.result) {
          cursor.result->origin = origin;
          cursor.shape = id;
          const auto row = qualifiedType(*cursor.result);
          if (row && row->kind == OracleTypeKind::Record) cursor.resultRecord = row->id;
        }
        reference = {OracleTypeKind::RefCursor, id};
        out.model.oracleRefCursorTypes.push_back(std::move(cursor));
        if (ownPackage) out.model.scopes[scope].oracleRefCursorTypes.push_back(id);
      } else {
        continue;
      }
      auto name = package;
      name.push_back(type.name);
      edbPackageTypes.emplace(std::move(name), reference);
      if (ownPackage) oracleTypes.emplace(std::make_pair(scope, type.name), reference);
    }
  }

auto RoutineParser::findOracleType(const std::vector<std::string> &name) const -> std::optional<OracleTypeReference> {
    if (name.empty()) return {};
    if (out.model.edbSpl && name.size() > 1) {
      const auto found = edbPackageTypes.find(name);
      if (found != edbPackageTypes.end()) return found->second;
    }
    if (name.size() > 2) return {};
    for (auto visible = scope; visible; visible = out.model.scopes[visible].parent) {
      const auto &block = out.model.scopes[visible];
      if (name.size() == 2 && block.label != name.front()) continue;
      const auto key = std::make_pair(visible, name.back());
      const auto found = oracleTypes.find(key);
      if (found != oracleTypes.end()) return found->second;
      if (name.size() == 2 || cursors.count(key) || findInScope(visible, name.back())) return {};
    }
    return {};
  }

auto RoutineParser::mariaDbAnchor(ProceduralSymbolId &typeSource,
                                                        ProceduralCursorId *rowCursor, bool routineResult) -> BasicTypeSpec<std::vector<std::string>> {
    BasicTypeSpec<std::vector<std::string>> result;
    result.origin.begin = token().range.begin;
    const auto feature = routineResult ? SqlFeature::MariaDbRowAndAnchoredResults : SqlFeature::MariaDbRowAndAnchoredTypes;
    if (featureStatus(lexed.dialect, lexed.options, feature) != FeatureStatus::Available)
      fail(routineResult ? "anchored function return types require MariaDB 11.7 or later" :
                          "anchored declarations require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
    const bool row = eat("ROW");
    need("TYPE");
    need("OF");
    const auto reference = token().range.begin;
    result.name = qualified();
    result.origin.end = tokens[at - 1].range.end;
    result.anchor = row ? TypeAnchor::RowType : TypeAnchor::Type;
    if (completionSite && completionSite->offset >= reference && completionSite->offset < result.origin.end) {
      completionSite->mariaDbAnchorReference = result.anchor;
      completionSite->anchorLocalAllowed = !row && !routineResult;
      completionSite->anchorCursorAllowed = row && rowCursor;
    }
    if ((row && result.name.size() > 2) || (!row && routineResult && result.name.size() == 1))
      failAt(result.origin, row ? "ROW TYPE OF needs a table, view or visible cursor" :
                                  "an anchored function result needs a table column", DiagnosticCode::InvalidQueryShape);
    if (result.name.size() == 1) {
      auto local = result.name.front();
      for (auto &ch : local)
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
      if (row) {
        if (rowCursor) *rowCursor = findCursor(local);
      } else if (!(typeSource = find(local))) {
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::UnknownColumn, result.origin, "undeclared variable in TYPE OF reference: " + result.name.front()});
      }
    }
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, result.origin); return result;
  }

auto RoutineParser::mariaDbRow(std::shared_ptr<const MariaDbRowType> &output,
                                                   bool routineResult) -> BasicTypeSpec<std::vector<std::string>> {
    const auto feature = routineResult ? SqlFeature::MariaDbRowAndAnchoredResults : SqlFeature::MariaDbRowAndAnchoredTypes;
    if (featureStatus(lexed.dialect, lexed.options, feature) != FeatureStatus::Available)
      fail(routineResult ? "ROW function results require MariaDB 11.7 or later" :
                          "ROW declarations require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
    auto row = std::make_shared<MariaDbRowType>();
    row->origin.begin = token().range.begin;
    need("ROW");
    need("(");
    std::set<std::string> columnNames;
    do {
      if (row->fields.size() >= lexed.options.limits.columnsPerQuery)
        fail("ROW declaration exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto nameOrigin = token().range;
      MariaDbRowField field;
      field.name = name(false);
      if (!columnNames.insert(asciiUpper(field.name)).second)
        failAt(nameOrigin, "duplicate field in a ROW declaration: " + field.name, DiagnosticCode::DuplicateAlias);
      if ((is("TYPE") && is("OF", 1)) || (is("ROW") && is("TYPE", 1) && is("OF", 2)))
        fail("a ROW field requires a declared scalar type");
      const bool completingType = atCompletionSite();
      ProceduralSymbolId unused = 0;
      field.type = type(unused, TypeUse::Declaration, nullptr, nullptr, false, nullptr, false);
      if (completingType) {
        completionSite->mariaDbAnchorType = false;
        completionSite->declarationType = true;
      }
      if (eat("CHARACTER")) {
        need("SET");
        field.characterSet = name(false);
      } else if (eat("CHARSET")) {
        field.characterSet = name(false);
      }
      if (eat("COLLATE")) field.collation = name(false);
      row->fields.push_back(std::move(field));
    } while (eat(","));
    need(")");
    row->origin.end = tokens[at - 1].range.end;
    BasicTypeSpec<std::vector<std::string>> syntax;
    syntax.name = {"ROW"};
    syntax.origin = row->origin;
    output = std::move(row);
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, syntax.origin); return syntax;
  }

auto RoutineParser::type(ProceduralSymbolId &typeSource,
                                               TypeUse use,
                                               ProceduralCursorId *rowCursor,
                                               std::vector<std::string> *sourceFields,
                                               bool routineResult,
                                               std::shared_ptr<const MariaDbRowType> *rowType,
                                               bool consumeMysqlCharset) -> BasicTypeSpec<std::vector<std::string>> {
    if (dialectRoutineTraits(lexed.dialect).isMariaDbEngine) {
      const auto feature = routineResult ? SqlFeature::MariaDbRowAndAnchoredResults : SqlFeature::MariaDbRowAndAnchoredTypes;
      if (completionSite && featureStatus(lexed.dialect, lexed.options, feature) == FeatureStatus::Available) {
        if (atCompletionSite()) completionSite->mariaDbAnchorType = true;
        else if ((is("TYPE") && token(1).range.begin == completionSite->offset) ||
                 (is("ROW") && is("TYPE", 1) && token(2).range.begin == completionSite->offset))
          completionSite->keywords = {"OF"};
        else if (is("ROW") && token(1).range.begin == completionSite->offset)
          completionSite->keywords = {"TYPE OF"};
      }
      if ((is("TYPE") && is("OF", 1)) || (is("ROW") && is("TYPE", 1) && is("OF", 2)))
        return mariaDbAnchor(typeSource, rowCursor, routineResult);
      if (is("ROW") && is("(", 1)) {
        if (!rowType) fail("a nested ROW declaration requires a scalar field type");
        return mariaDbRow(*rowType, routineResult);
      }
    }
    // The procedural type parser has its own token stream. Record the
    // type slot even when the rest of the routine is still incomplete.
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && atCompletionSite())
      completionSite->declarationType = true;
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && use == TypeUse::Declaration && is("CURSOR")) {
      BasicTypeSpec<std::vector<std::string>> result;
      result.name = {"CURSOR"};
      result.origin = take().range;
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, result.origin); return result;
    }
    const auto begin=token().range.begin, diagnostics=lexed.diagnostics.size();
    if(!typeParser){typeParser=createParser(lexed);typeParser->setTypeTokenStream(tokens);}
    try {
      auto syntax=typeParser->parseTypeAt(begin);
      auto result=syntax;
      const bool pg = dialectRoutineTraits(lexed.dialect).isPostgresEngine;
      const bool oracle = dialectRoutineTraits(lexed.dialect).isOracleEngine;
      const bool supportsCursorAnchor = oracle || mariaOracle() || out.model.edbSpl;
      const bool anchored = pg || supportsCursorAnchor;
      const bool rowAllowed = oracle || use == TypeUse::Declaration;
      const bool localAllowed = oracle || use == TypeUse::Declaration;
      if (anchored && completionSite && completionSite->offset >= begin &&
          completionSite->offset < result.origin.end) {
        completionSite->declarationType = true;
        completionSite->anchorCanBeRow = rowAllowed;
        completionSite->anchorLocalAllowed = localAllowed;
        completionSite->anchorCursorAllowed = supportsCursorAnchor && rowCursor;
      }
      while (token().kind != TokenKind::End && token().range.begin < result.origin.end) take();
      if (anchored && eat("%")) {
        if (!result.arguments.empty() || !result.modifiers.empty() || result.intervalType ||
            result.arrayDimensions || result.lengthSemantics)
          failAt(result.origin, "an anchored declaration requires a plain reference name", DiagnosticCode::ExpectedToken);
        const auto local = !localAllowed ? 0 : result.name.size() == 1 ? find(result.name.front()) :
            result.name.size() == 2 ? qualifiedLocal(result.name[0], result.name[1]) : 0;
        const auto cursor = !supportsCursorAnchor || local ? 0 : result.name.size() == 1 ? oracleVisibleCursor(result.name.front()) :
            result.name.size() == 2 ? oracleVisibleCursor(result.name[1], result.name[0]) : 0;
        if (completionSite && completionSite->offset == token().range.begin) {
          completionSite->anchorSuffix = true;
          completionSite->anchorCanBeRow = rowAllowed && result.name.size() <= 2;
          if (supportsCursorAnchor && cursor) completionSite->anchorCanBeColumn = false;
          if (oracle && local)
            completionSite->anchorCanBeRow = out.model.symbols[local].oracleRefCursorType &&
                out.model.oracleRefCursorTypes[out.model.symbols[local].oracleRefCursorType].result.has_value();
          if (oracle && completionSite->oracleRefCursorReturn) {
            completionSite->anchorCanBeColumn = local && out.model.symbols[local].record;
          }
        }
        if (eat("TYPE")) {
          result.anchor = TypeAnchor::Type;
          if (localAllowed) {
            typeSource = local;
            if ((oracle || out.model.edbSpl) && sourceFields && !typeSource && result.name.size() >= 2) {
              const auto scoped = result.name.size() >= 3 ? qualifiedLocal(result.name[0], result.name[1]) : 0;
              const auto owner = scoped ? scoped : find(result.name[0]);
              if (owner && out.model.symbols[owner].record) {
                typeSource = owner;
                sourceFields->assign(result.name.begin() + (scoped ? 2 : 1), result.name.end());
              }
            }
          }
          if (supportsCursorAnchor && !typeSource &&
              (cursor || oracleVisibleCursor(result.name.front()) ||
               (result.name.size() > 2 && oracleVisibleCursor(result.name[1], result.name[0]))))
            failAt(result.origin, "%TYPE needs a variable or record field; an explicit cursor has %ROWTYPE",
                   DiagnosticCode::InvalidQueryShape);
          if (result.name.size() == 1 && !typeSource)
            recordDiagnostic(out, lexed.options.limits.diagnostics,
                {DiagnosticCode::UnknownColumn, result.origin,
                 "undeclared variable in %TYPE reference: " + result.name.front()});
        } else {
          need("ROWTYPE");
          if ((!rowAllowed && lexed.options.extension != SqlExtension::MariaDbOracle) || result.name.size() > 2)
            failAt(result.origin, "%ROWTYPE requires a table or view in a local declaration", DiagnosticCode::ExpectedToken);
          result.anchor = TypeAnchor::RowType;
          if (supportsCursorAnchor && rowCursor) {
            *rowCursor = cursor;
            if (local) {
              if (!oracleRefcursor(out.model.symbols[local]))
                failAt(result.origin, "%ROWTYPE requires a table, view or cursor; this name is a local variable",
                       DiagnosticCode::InvalidQueryShape);
              const auto typeId = out.model.symbols[local].oracleRefCursorType;
              if (!typeId || !out.model.oracleRefCursorTypes[typeId].result)
                failAt(result.origin, "a weak cursor variable does not have a %ROWTYPE",
                       DiagnosticCode::InvalidQueryShape);
              typeSource = local;
            }
          }
        }
        if (pg && (is("ARRAY") || is("["))) {
          if (use != TypeUse::Declaration)
            fail("array decoration on %TYPE is only valid in PL/pgSQL declarations");
          if (!lexed.options.postgresAtLeast(17))
            fail("array decoration on %TYPE or %ROWTYPE requires PostgreSQL 17 or later",
                 DiagnosticCode::UnsupportedVersion);
          const bool array = eat("ARRAY");
          while (eat("[")) {
            if (token().kind == TokenKind::Number) take();
            need("]");
            if (++result.arrayDimensions > 6)
              fail("too many array dimensions", DiagnosticCode::InvalidQueryShape);
          }
          if (array && !result.arrayDimensions) result.arrayDimensions = 1;
        }
        result.origin.end = tokens[at - 1].range.end;
        if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, result.origin); return result;
      }
      if (out.model.edbSpl && result.name.size() >= 2 && result.name.size() <= 3) {
        const std::vector<std::string> package(result.name.begin(), result.name.end() - 1);
        importEdbPackageTypes(package, result.origin, false);
      }
      const auto resolved = resolveDeclaredType(result, lexed.model.sourceProfile(), use);
      if (!resolved.error.empty()) { out.diagnostics.push_back({DiagnosticCode::InvalidQueryShape, result.origin, resolved.error}); throw Failure{}; }
      if (consumeMysqlCharset) consumeMySqlTypeAttributes(result.origin);
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, result.origin); return result;
    }catch(const ParseFailure &) {
      for(std::size_t i=diagnostics;i<lexed.diagnostics.size();++i)out.diagnostics.push_back(lexed.diagnostics[i]);
      throw Failure{};
    }
  }

void RoutineParser::resolveOracleVariableType(ProceduralSymbol &symbol) const {
    if (!routineTraits().isOracleEngine && !out.model.edbSpl && !routineTraits().supportsOpenGaussPlSqlCompat) return;
    if (!symbol.typeSourceFields.empty()) {
      const auto &source = out.model.symbols[symbol.typeSource];
      auto id = source.oracleRecordType;
      bool anchoredRow = false;
      if (!id && source.oracleCursorRowType) {
        const auto shape = out.model.oracleRefCursorTypes[source.oracleCursorRowType].shape;
        id = out.model.oracleRefCursorTypes[shape].resultRecord;
      }
      for (std::size_t i = 0; i < symbol.typeSourceFields.size(); ++i) {
        if (!id) break;
        const auto &fields = out.model.oracleRecordTypes[id].fields;
        const auto field = std::find_if(fields.begin(), fields.end(),
            [&](const auto &candidate) { return candidate.name == symbol.typeSourceFields[i]; });
        if (field == fields.end()) {
          id = 0;
          break;
        }
        id = field->recordType;
        anchoredRow = i + 1 == symbol.typeSourceFields.size() && field->type.anchor == TypeAnchor::RowType;
        symbol.oracleCollectionType = field->collectionType;
      }
      symbol.oracleRecordType = id;
      symbol.record = id != 0 || anchoredRow;
      return;
    }
    symbol.oracleRefCursorType = cursorVariableType(symbol.type, symbol.typeSource);
    symbol.oracleRecordType = oraclePlainType(symbol.type, OracleTypeKind::Record);
    symbol.oracleCollectionType = oraclePlainType(symbol.type, OracleTypeKind::Collection);
    if (symbol.oracleRecordType) symbol.record = true;
    if (!symbol.typeSource) return;
    const auto &source = out.model.symbols[symbol.typeSource];
    if (symbol.type.anchor == TypeAnchor::RowType) {
      symbol.oracleCursorRowType = source.oracleRefCursorType;
    } else if (symbol.type.anchor == TypeAnchor::Type) {
      symbol.oracleCursorRowType = source.oracleCursorRowType;
      symbol.oracleRecordType = source.oracleRecordType;
      symbol.oracleCollectionType = source.oracleCollectionType;
      symbol.inheritedOracleCursor = !symbol.oracleRefCursorType && oracleRefcursor(source);
    }
  }

void RoutineParser::variableDeclaration(bool hasDeclare) {
    const auto begin = token().range.begin; CstSpanGuard varGuard(*this, cst::SyntaxKind::VarDecl, begin);
    if (hasDeclare)
      need("DECLARE");
    ProceduralSymbol v;
    if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && is("FOREACH"))
      fail("quote FOREACH when using it as a PL/pgSQL variable name");
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && atCompletionSite())
      completionSite->sqlServerDeclarationName = true;
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && token().kind != TokenKind::Parameter)
      fail("expected a local SQL Server variable beginning with @");
    std::vector<std::string> names{name()};
    while (mysql(lexed.dialect) && eat(",")) {
      if (names.size() >= lexed.options.limits.columnsPerQuery)
        fail("variable declaration exceeds the column limit", DiagnosticCode::ResourceLimit);
      names.push_back(name());
    }
    v.kind = SymbolKind::Variable;
    v.origin = {begin, token().range.begin};
    v.constant = dialectRoutineTraits(lexed.dialect).isOracleEngine && eat("CONSTANT");
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine) eat("AS");
    v.type = type(v.typeSource, TypeUse::Declaration, &v.typeCursor, &v.typeSourceFields, false, &v.mariaDbRowType);
    v.record = v.mariaDbRowType || (v.typeSourceFields.empty() && recordType(v.type, v.typeSource));
    resolveOracleVariableType(v);
    if (v.typeSource && v.record) v.typeCursor = out.model.symbols[v.typeSource].typeCursor;
    if (dialectRoutineTraits(lexed.dialect).isOracleEngine) {
      oracleTypeKeywords({"NOT NULL", "DEFAULT"});
      if (eat("NOT")) {
        oracleTypeKeywords({"NULL"});
        need("NULL");
        v.oracleNotNull = true;
        oracleTypeKeywords({"DEFAULT"});
      }
    }
    const bool sqlServer = dialectRoutineTraits(lexed.dialect).isSqlServerEngine;
    if (eat("DEFAULT") || eat(":=") || (!mariaOracle() && eat("=")))
      v.initializer = sqlServer ? expressionUntil(sqlServerDeclarationStops()) : statementExpression(true);
    const bool completingOracleInitializer = dialectRoutineTraits(lexed.dialect).isOracleEngine && completionSite &&
        completionSite->offset >= v.initializer.begin && completionSite->offset < v.initializer.end;
    if (completingOracleInitializer) completionSite->oracleScalarInitializer = true;
    if (v.constant && v.initializer.begin == v.initializer.end)
      fail("a PL/SQL constant requires an initializer");
    v.origin.end = token().range.begin;
    if (!sqlServer || !is(",")) statementEnd(true);
    for (auto &spelling : names) {
      v.name = std::move(spelling);
      ProceduralAstNode n;
      n.kind = ProceduralKind::Declare;
      n.scope = scope;
      n.target = declare(v);
      n.expression = v.initializer;
      n.origin = {begin, tokens[at - 1].range.end};
      pendingDeclarations.push_back(node(std::move(n)));
    }
  }

void RoutineParser::firebirdDeclarationType(ProceduralSymbol &symbol, TypeUse use) {
    if (is("TYPE") && is("OF", 1)) {
      symbol.type.origin.begin = take().range.begin; take();
      if (eat("COLUMN")) { symbol.type.name = qualified(); if (symbol.type.name.size() != 2) fail("TYPE OF COLUMN requires relation.column"); }
      else { eat("DOMAIN"); symbol.type.name = qualified(); }
      symbol.type.anchor = TypeAnchor::Type; symbol.type.origin.end = tokens[at - 1].range.end; if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, symbol.type.origin);
    } else {
      symbol.type = type(symbol.typeSource, use);
    }
    if (eat("NOT")) {
      need("NULL");
      symbol.firebirdNotNull = true;
    }
    if (eat("COLLATE")) symbol.firebirdCollation = name(false);
  }

auto RoutineParser::firebirdInitializer(const std::set<std::string> &stops) -> SourceRange {
    const auto first = at;
    const auto range = expressionUntil(stops);
    std::size_t literal = first;
    const auto leading = structuralSpelling(tokens[first]);
    if (leading == "+" || leading == "-") ++literal;
    if (literal + 1 == at && tokens[literal].kind == TokenKind::Number) return range;
    if (first + 2 == at && (leading == "DATE" || leading == "TIME" || leading == "TIMESTAMP") &&
        tokens[first + 1].kind == TokenKind::String) return range;
    if (first + 1 == at && (tokens[first].kind == TokenKind::String || leading == "NULL" ||
        leading == "TRUE" || leading == "FALSE" || firebirdContextVariable(leading))) return range;
    failAt(range, "Firebird defaults require a literal or a context variable", DiagnosticCode::InvalidQueryShape);
  }

void RoutineParser::firebirdVariable() {
    const auto begin = take().range.begin; CstSpanGuard varGuard(*this, cst::SyntaxKind::VarDecl, begin);
    eat("VARIABLE");
    ProceduralSymbol symbol;
    symbol.name = name();
    symbol.origin.begin = begin;
    firebirdDeclarationType(symbol, TypeUse::Declaration);
    if (eat("DEFAULT") || eat("=")) symbol.initializer = firebirdInitializer({";"});
    symbol.origin.end = token().range.begin;
    need(";");
    if (findInScope(out.model.scopes[scope].parent, symbol.name))
      failAt(symbol.origin, "Firebird local variable duplicates a module parameter", DiagnosticCode::DuplicateAlias);
    ProceduralAstNode declaration;
    declaration.kind = ProceduralKind::Declare;
    declaration.scope = scope;
    declaration.origin = {begin, tokens[at - 1].range.end};
    declaration.expression = symbol.initializer;
    declaration.target = declare(std::move(symbol));
    pendingDeclarations.push_back(node(std::move(declaration)));
  }

auto RoutineParser::oracleRecordDeclaration(ProceduralAstNode declaration, std::string name, SourceRange origin) -> std::uint32_t {
    OracleRecordType record;
    record.scope = scope;
    record.name = std::move(name);
    record.origin = origin;
    declaration.kind = ProceduralKind::OracleRecordDeclaration;
    need("(");
    std::set<std::string> fields;
    do {
      if (record.fields.size() >= lexed.options.limits.columnsPerQuery)
        fail("RECORD field count exceeds the column limit", DiagnosticCode::ResourceLimit);
      OracleRecordField field;
      field.origin = token().range;
      field.name = this->name();
      if (!fields.insert(field.name).second)
        failAt(field.origin, "duplicate PL/SQL record field: " + field.name, DiagnosticCode::DuplicateAlias);
      field.type = type(field.typeSource, TypeUse::Declaration, &field.typeCursor, &field.typeSourceFields);
      ProceduralSymbol typed;
      typed.type = field.type;
      typed.typeSource = field.typeSource;
      typed.typeSourceFields = field.typeSourceFields;
      resolveOracleVariableType(typed);
      field.recordType = typed.oracleRecordType;
      field.collectionType = typed.oracleCollectionType;
      oracleTypeKeywords({"NOT NULL", "DEFAULT"});
      if (eat("NOT")) {
        oracleTypeKeywords({"NULL"});
        need("NULL");
        field.notNull = true;
        oracleTypeKeywords({"DEFAULT"});
      }
      if (eat("DEFAULT") || eat(":=")) {
        ProceduralAstNode initializer;
        initializer.kind = ProceduralKind::OracleRecordFieldDefault;
        initializer.scope = scope;
        const bool nullOnly = is("NULL") && (is(",", 1) || is(")", 1));
        initializer.origin = initializer.expression = expressionUntil({",", ")"});
        if (field.notNull && nullOnly)
          failAt(initializer.origin, "a NOT NULL record field cannot default to NULL",
                 DiagnosticCode::InvalidQueryShape);
        field.initializer = node(std::move(initializer));
      } else if (field.notNull) {
        failAt(field.origin, "a NOT NULL record field requires an initializer",
               DiagnosticCode::InvalidQueryShape);
      }
      field.origin.end = tokens[at - 1].range.end;
      record.fields.push_back(std::move(field));
    } while (eat(","));
    need(")");
    need(";");
    record.origin.end = declaration.origin.end = tokens[at - 1].range.end;
    const auto id = static_cast<OracleRecordTypeId>(out.model.oracleRecordTypes.size());
    oracleTypes.emplace(std::make_pair(scope, record.name), OracleTypeReference{OracleTypeKind::Record, id});
    out.model.oracleRecordTypes.push_back(std::move(record));
    out.model.scopes[scope].oracleRecordTypes.push_back(id);
    declaration.oracleRecord = id;
    return node(std::move(declaration));
  }

auto RoutineParser::oracleCollectionDeclaration(ProceduralAstNode declaration, std::string name, SourceRange origin) -> std::uint32_t {
    OracleCollectionType collection;
    collection.scope = scope;
    collection.name = std::move(name);
    collection.origin = origin;
    const bool varying = eat("VARYING");
    if (varying || eat("VARRAY")) {
      if (varying) need("ARRAY");
      need("(");
      const auto size = token();
      std::int32_t maximum = 0;
      const auto end = size.value.data() + size.value.size();
      const auto parsed = std::from_chars(size.value.data(), end, maximum);
      if (size.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end || maximum <= 0)
        failAt(size.range, "VARRAY capacity must be an integer from 1 through 2147483647",
               DiagnosticCode::InvalidQueryShape);
      take();
      collection.varrayLimit = static_cast<std::uint32_t>(maximum);
      need(")");
    } else need("TABLE");
    oracleTypeKeywords({"OF"});
    need("OF");
    collection.element = type(collection.elementSource, TypeUse::Declaration, &collection.elementCursor,
                              &collection.elementSourceFields);
    ProceduralSymbol element;
    element.type = collection.element;
    element.typeSource = collection.elementSource;
    element.typeSourceFields = collection.elementSourceFields;
    resolveOracleVariableType(element);
    if (oracleRefcursor(element))
      failAt(collection.element.origin, "PL/SQL collections cannot contain REF CURSOR variables",
             DiagnosticCode::InvalidQueryShape);
    collection.elementRecord = element.oracleRecordType;
    collection.elementCollection = element.oracleCollectionType;
    oracleTypeKeywords(collection.varrayLimit ? std::initializer_list<const char *>{"NOT NULL"} :
                                                std::initializer_list<const char *>{"NOT NULL", "INDEX BY"});
    if (eat("NOT")) {
      oracleTypeKeywords({"NULL"});
      need("NULL");
      collection.elementNotNull = true;
    }
    if (!collection.varrayLimit && eat("INDEX")) {
      oracleTypeKeywords({"BY"});
      need("BY");
      collection.index = type(collection.indexSource, TypeUse::Declaration, nullptr,
                              &collection.indexSourceFields);
      const auto &index = *collection.index;
      if (index.anchor == TypeAnchor::None) {
        const auto name = index.name.size() == 1 ? asciiUpper(index.name.front()) : std::string{};
        const bool integer = name == "PLS_INTEGER" || name == "BINARY_INTEGER" || (dameng() && (name == "INT" || name == "INTEGER")) || (routineTraits().supportsOpenGaussPlSqlCompat && (name == "INT" || name == "INTEGER" || name == "BIGINT"));
        const bool sizedString = name == "VARCHAR2" || name == "VARCHAR" || name == "STRING";
        const bool valid = integer ? index.arguments.empty() : sizedString ? index.arguments.size() == 1 :
            (name == "LONG" || (routineTraits().supportsOpenGaussPlSqlCompat && name == "TEXT")) && index.arguments.empty();
        if (!valid)
          failAt(index.origin, "INDEX BY requires PLS_INTEGER, BINARY_INTEGER, or a supported string type",
                 DiagnosticCode::InvalidQueryShape);
      }
    }
    need(";");
    collection.origin.end = declaration.origin.end = tokens[at - 1].range.end;
    const auto id = static_cast<OracleCollectionTypeId>(out.model.oracleCollectionTypes.size());
    oracleTypes.emplace(std::make_pair(scope, collection.name), OracleTypeReference{OracleTypeKind::Collection, id});
    out.model.scopes[scope].oracleCollectionTypes.push_back(id);
    out.model.oracleCollectionTypes.push_back(std::move(collection));
    declaration.kind = ProceduralKind::OracleCollectionDeclaration;
    declaration.oracleCollection = id;
    return node(std::move(declaration));
  }

auto RoutineParser::oracleTypeDeclaration() -> std::uint32_t {
    ProceduralAstNode declaration;
    declaration.scope = scope;
    declaration.origin.begin = take().range.begin; CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, declaration.origin.begin);
    const auto origin = token().range;
    auto spelling = name();
    const auto key = std::make_pair(scope, spelling);
    const auto &symbols = out.model.scopes[scope].symbols;
    if (oracleTypes.count(key) || cursors.count(key) ||
        std::any_of(symbols.begin(), symbols.end(), [&](auto id) {
          return out.model.symbols[id].name == spelling;
        }))
      failAt(origin, "duplicate PL/SQL identifier: " + spelling, DiagnosticCode::DuplicateAlias);
    oracleTypeKeywords({"IS"});
    need("IS");
    if (routineTraits().supportsOracleCompatCollections)
      oracleTypeKeywords({"REF CURSOR", "RECORD", "TABLE OF", "VARRAY", "VARYING ARRAY"});
    else oracleTypeKeywords({"REF CURSOR", "RECORD"});
    if (eat("RECORD")) return oracleRecordDeclaration(std::move(declaration), std::move(spelling), origin);
    if (routineTraits().supportsOracleCompatCollections && (is("VARRAY") || is("VARYING") || is("TABLE")))
      return oracleCollectionDeclaration(std::move(declaration), std::move(spelling), origin);
    declaration.kind = ProceduralKind::OracleRefCursorDeclaration;
    OracleRefCursorType definition;
    definition.scope = scope;
    definition.origin = origin;
    definition.name = std::move(spelling);
    need("REF");
    oracleTypeKeywords({"CURSOR"});
    need("CURSOR");
    oracleTypeKeywords({"RETURN"});
    const auto id = static_cast<OracleRefCursorTypeId>(out.model.oracleRefCursorTypes.size());
    if (eat("RETURN")) {
      if (completionSite && completionSite->offset >= token().range.begin) {
        // A RETURN row reference is a name with at most two qualifiers
        // and an optional %TYPE or %ROWTYPE suffix.
        for (std::size_t i = 0; i < 7; ++i) {
          const auto &part = token(i);
          if (part.kind == TokenKind::End || is(";", i) || part.range.begin > completionSite->offset) break;
          if (part.range.begin == completionSite->offset) {
            completionSite->oracleRefCursorReturn = true;
            break;
          }
        }
      }
      definition.result = type(definition.resultSymbol, TypeUse::Declaration, &definition.resultCursor);
      const auto &result = *definition.result;
      if (result.anchor == TypeAnchor::None) {
        definition.resultRecord = oraclePlainType(result, OracleTypeKind::Record);
        ProceduralSymbol builtin;
        builtin.type = result;
        const auto resolved = resolveDeclaredType(result, referenceEngineDialect(CoreReferenceEngine::Oracle), TypeUse::Declaration);
        if (!definition.resultRecord && (cursorVariableType(result, 0) || oracleRefcursor(builtin) ||
            !result.arguments.empty() || resolved.type.family != TypeFamily::Unknown))
          failAt(result.origin, "REF CURSOR RETURN requires a record type", DiagnosticCode::InvalidQueryShape);
      }
      definition.shape = id;
      if (definition.resultSymbol) {
        const auto &source = out.model.symbols[definition.resultSymbol];
        if (result.anchor == TypeAnchor::Type && !source.record)
          failAt(result.origin, "REF CURSOR RETURN %TYPE requires a record variable",
                 DiagnosticCode::InvalidQueryShape);
        const auto row = result.anchor == TypeAnchor::Type ? source.oracleCursorRowType
                                                           : source.oracleRefCursorType;
        if (row) definition.shape = out.model.oracleRefCursorTypes[row].shape;
        if (result.anchor == TypeAnchor::Type) definition.resultCursor = source.typeCursor;
      } else if (result.anchor == TypeAnchor::Type) {
        failAt(result.origin, "REF CURSOR RETURN %TYPE requires a record variable",
               DiagnosticCode::InvalidQueryShape);
      }
    }
    need(";");
    definition.origin.end = declaration.origin.end = tokens[at - 1].range.end;
    declaration.oracleRefCursor = id;
    oracleTypes.emplace(key, OracleTypeReference{OracleTypeKind::RefCursor, id});
    out.model.oracleRefCursorTypes.push_back(std::move(definition));
    out.model.scopes[scope].oracleRefCursorTypes.push_back(id);
    return node(std::move(declaration));
  }

auto RoutineParser::mysqlConditionValue(MySqlConditionUse use) -> ExceptionCondition {
    using Kind = ExceptionConditionKind;
    ExceptionCondition condition;
    condition.origin.begin = token().range.begin;
    if (eat("SQLSTATE")) {
      if (use==MySqlConditionUse::Signal) completionKeywords({"VALUE"});
      eat("VALUE");
      if (token().kind != TokenKind::String || !validMySqlSignalState(token().value))
        fail("MySQL SQLSTATE needs a five-character uppercase error or warning code",
             DiagnosticCode::InvalidQueryShape);
      condition.kind = Kind::SqlState;
      condition.sqlState = take().value;
    } else if (use!=MySqlConditionUse::Signal && token().kind == TokenKind::Number) {
      const auto &spelling = token().value;
      const auto *end = spelling.data() + spelling.size();
      const auto converted = std::from_chars(spelling.data(), end, condition.errorCode);
      if (converted.ec != std::errc{} || converted.ptr != end || !condition.errorCode)
        fail("MySQL handler requires a positive integer error code", DiagnosticCode::InvalidQueryShape);
      condition.kind = Kind::MySqlErrorCode;
      take();
    } else {
      if (use==MySqlConditionUse::Declaration)
        fail("expected a SQLSTATE or MySQL error code after CONDITION FOR");
      if (use==MySqlConditionUse::Handler && eat("SQLWARNING")) condition.kind = Kind::SqlWarning;
      else if (use==MySqlConditionUse::Handler && eat("SQLEXCEPTION")) condition.kind = Kind::SqlException;
      else if (use==MySqlConditionUse::Handler && eat("NOT")) {
        need("FOUND");
        condition.kind = Kind::NotFound;
      } else {
        condition.kind = Kind::Named;
        condition.name = {name()};
      }
    }
    condition.origin.end = tokens[at - 1].range.end;
    return condition;
  }

auto RoutineParser::mysqlConditionDeclaration(bool header) -> std::uint32_t {
    ProceduralAstNode declaration;
    declaration.origin.begin = token().range.begin; CstSpanGuard condGuard(*this, cst::SyntaxKind::DialectStatement, declaration.origin.begin);
    if (!header) need("DECLARE");
    declaration.kind = ProceduralKind::MySqlCondition;
    declaration.scope = scope;
    declaration.conditionName = name();
    need("CONDITION");
    need("FOR");
    auto condition = mysqlConditionValue(MySqlConditionUse::Declaration);
    const auto key = std::make_pair(scope, declaration.conditionName);
    if (!mysqlConditions.emplace(key, condition).second)
      failAt({declaration.origin.begin, condition.origin.end},
             "duplicate MySQL condition declaration: " + declaration.conditionName,
             DiagnosticCode::DuplicateAlias);
    declaration.conditions.push_back(std::move(condition));
    statementEnd();
    declaration.origin.end = tokens[at - 1].range.end;
    return node(std::move(declaration));
  }

auto RoutineParser::mariaPlCondition(bool handler) -> ExceptionCondition {
    using Kind = ExceptionConditionKind;
    static constexpr std::pair<std::string_view, std::uint32_t> predefined[]{
        {"no_data_found", 1329}, {"too_many_rows", 1172},
        {"dup_val_on_index", 1062}, {"invalid_cursor", 1326}};
    if (atCompletionSite()) {
      completionSite->keywords = {"SQLSTATE"};
      if (handler)
        completionSite->keywords.insert(completionSite->keywords.end(),
            {"OTHERS", "NOT FOUND", "SQLWARNING", "SQLEXCEPTION"});
      for (const auto &[name, code] : predefined)
        completionSite->conditionNames.emplace_back(name);
      std::set<std::string> seen;
      for (auto block = scope; block; block = out.model.scopes[block].parent)
        for (auto entry = mysqlConditions.lower_bound({block, {}});
             entry != mysqlConditions.end() && entry->first.first == block; ++entry) {
          checkStop(lexed);
          if (seen.insert(entry->first.second).second && completionSite->conditionNames.size() < 1024)
            completionSite->conditionNames.push_back(entry->first.second);
        }
    }
    if (handler && is("OTHERS")) {
      ExceptionCondition condition;
      condition.kind = Kind::Others;
      condition.origin = take().range;
      return condition;
    }
    if (!handler && is("OTHERS")) fail("RAISE requires a named condition or SQLSTATE");
    auto condition = mysqlConditionValue(handler ? MySqlConditionUse::Handler : MySqlConditionUse::Signal);
    if (condition.kind != Kind::Named) return condition;
    const auto origin = condition.origin;
    const auto spelling = condition.name.front();
    for (auto block = scope; block; block = out.model.scopes[block].parent)
      if (auto found = mysqlConditions.find({block, spelling}); found != mysqlConditions.end()) {
        condition = found->second;
        condition.name = {spelling};
        condition.origin = origin;
        return condition;
      }
    for (const auto &[name, code] : predefined)
      if (name == spelling) {
        condition.kind = Kind::MySqlErrorCode;
        condition.errorCode = code;
        return condition;
      }
    failAt(origin, "undeclared MariaDB condition: " + spelling, DiagnosticCode::InvalidQueryShape);
  }

void RoutineParser::mysqlSignal(ProceduralAstNode &n) {
    const bool resignal=eat("RESIGNAL");
    if (!resignal) need("SIGNAL");
    n.kind=resignal?ProceduralKind::MySqlResignal:ProceduralKind::MySqlSignal;
    if (atCompletionSite()) {
      completionSite->keywords={"SQLSTATE"};
      if (resignal) completionSite->keywords.push_back("SET");
      std::set<std::string> seen;
      for (auto block=scope;block;block=out.model.scopes[block].parent) {
        for (auto it=mysqlConditions.lower_bound({block,{}});
             it!=mysqlConditions.end() && it->first.first==block;++it) {
          checkStop(lexed);
          if (seen.insert(it->first.second).second && it->second.kind==ExceptionConditionKind::SqlState &&
              completionSite->conditionNames.size()<1024)
            completionSite->conditionNames.push_back(it->first.second);
        }
      }
    }
    if (!resignal || (!is("SET") && !is(";"))) {
      auto condition=mysqlConditionValue(MySqlConditionUse::Signal);
      if (condition.kind==ExceptionConditionKind::Named &&
          namedMySqlCondition(condition).kind!=ExceptionConditionKind::SqlState)
        failAt(condition.origin,"SIGNAL and RESIGNAL require a condition declared with SQLSTATE",
               DiagnosticCode::InvalidQueryShape);
      n.conditions.push_back(std::move(condition));
      completionKeywords({"SET"});
    }
    if (eat("SET")) {
      std::set<MySqlDiagnosticField> seen;
      do {
        if (atCompletionSite()) {
          completionSite->keywords.clear();
          for (const auto &field:mysqlDiagnosticFields)
            if (field.use==MySqlDiagnosticUse::SignalAndCondition && !seen.count(field.id))
              completionSite->keywords.push_back(field.spelling);
        }
        const auto field=std::find_if(std::begin(mysqlDiagnosticFields),std::end(mysqlDiagnosticFields),
            [&](const auto &candidate) {
              return candidate.use==MySqlDiagnosticUse::SignalAndCondition && is(candidate.spelling);
            });
        if (field==std::end(mysqlDiagnosticFields)) fail("unknown SIGNAL condition information field");
        const auto fieldToken=take();
        if (!seen.insert(field->id).second)
          failAt(fieldToken.range,"duplicate SIGNAL condition information field",DiagnosticCode::InvalidQueryShape);
        need("=");
        if (is("NULL"))
          fail("SIGNAL condition information cannot be NULL",DiagnosticCode::InvalidQueryShape);
        const auto value=mysqlDiagnosticValue("SIGNAL field");
        if (!is(",") && !is(";"))
          fail("SIGNAL requires a simple literal or variable",DiagnosticCode::UnsupportedSyntax);
        ProceduralAstNode item;
        item.kind=ProceduralKind::MySqlSignalValue;
        item.scope=scope;
        item.origin={fieldToken.range.begin,value.range.end};
        item.expression=value.range;
        item.mysqlSignalField=field->id;
        n.children.push_back(node(std::move(item)));
      } while (eat(","));
    }
    statementEnd();
  }

auto RoutineParser::mysqlHandlerDeclaration(std::set<HandlerKey> &registered) -> std::uint32_t {
    ProceduralAstNode handler;
    handler.origin.begin = take().range.begin; CstSpanGuard hGuard(*this, cst::SyntaxKind::ExceptionBlock, handler.origin.begin);
    handler.kind = ProceduralKind::MySqlHandler;
    handler.scope = scope;
    if (eat("CONTINUE")) handler.mysqlHandlerMode = MySqlHandlerMode::Continue;
    else if (eat("EXIT")) handler.mysqlHandlerMode = MySqlHandlerMode::Exit;
    else fail("MySQL handlers support CONTINUE or EXIT", DiagnosticCode::UnsupportedSyntax);
    need("HANDLER");
    need("FOR");
    do {
      auto condition = mysqlConditionValue(MySqlConditionUse::Handler);
      if (!registered.insert(mysqlHandlerKey(condition)).second)
        failAt(condition.origin, "duplicate handler condition in the same block", DiagnosticCode::InvalidQueryShape);
      if (registered.size() > 1024)
        failAt(condition.origin, "MySQL handler condition budget exceeded", DiagnosticCode::ResourceLimit);
      handler.conditions.push_back(std::move(condition));
    } while (eat(","));
    // Handler bodies see enclosing declarations. Their jump labels start
    // in a new scope and any labels they declare stay local to the handler.
    auto enclosingTargets=std::move(jumpTargets);
    jumpTargets.clear();
    handler.children.push_back(statement());
    jumpTargets=std::move(enclosingTargets);
    handler.origin.end = tokens[at - 1].range.end;
    return node(std::move(handler));
  }

void RoutineParser::endLoop(const ProceduralAstNode &node, const std::string &keyword) {
    need("END");
    need(keyword);
    if (completionSite && token().range.begin == completionSite->offset) {
      completionSite->labelTarget = true;
      if (!node.loopLabel.empty()) completionSite->labels.emplace_back(node.loopLabel, true);
    }
    if (!is(";")) {
      const auto at = token().range;
      if (node.loopLabel.empty() || name() != node.loopLabel)
        failAt(at, "end loop label does not match its declaration", DiagnosticCode::InvalidQueryShape);
    }
    need(";");
    jumpTargets.pop_back();
  }

auto RoutineParser::readLabel() -> std::string {
    if (dialectRoutineTraits(lexed.dialect).isPostgresEngine) {
      need("<<");
      auto label = name();
      need(">>");
      return label;
    }
    need("<");
    need("<");
    auto label = name();
    need(">");
    need(">");
    return label;
  }

auto RoutineParser::loopLabel(bool my, bool pl) -> std::string {
    auto loopAt = [&](std::size_t n) {
      return is("LOOP", n) || is("WHILE", n) || (my && is("REPEAT", n)) || ((pl || firebird()) && is("FOR", n)) ||
             (dialectRoutineTraits(lexed.dialect).isPostgresEngine && is("FOREACH", n)) ||
             (routineTraits().supportsOracleCompatForall && is("FORALL", n));
    };
    if ((my || firebird()) && is(":", 1) && loopAt(2)) {
      auto label = name();
      need(":");
      return label;
    }
    if (pl && hasLabel()) {
      const bool pg = dialectRoutineTraits(lexed.dialect).isPostgresEngine;
      if ((pg && is(">>", 2) && loopAt(3)) ||
          (!pg && is(">", 3) && is(">", 4) && loopAt(5)))
        return readLabel();
    }
    return {};
  }

void RoutineParser::loopJump(ProceduralAstNode &node, bool my) {
    const auto jumpToken = take();
    const auto jump = structuralSpelling(jumpToken);
    node.kind = jump == "CONTINUE" || jump == "ITERATE" ? ProceduralKind::Continue : ProceduralKind::Exit;
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine) {
      if (jumpTargets.empty())
        failAt(jumpToken.range, jump + " requires an enclosing WHILE", DiagnosticCode::InvalidQueryShape);
      node.loop = jumpTargets.back().id;
      statementEnd(true);
      return;
    }
    const auto labelRange = token().range;
    const bool iterate=node.kind==ProceduralKind::Continue;
    const bool breaks = firebird() && jump == "BREAK";
    if (!breaks && completionSite && labelRange.begin == completionSite->offset) {
      completionSite->labelTarget = true;
      if (!my && !firebird()) completionSite->keywords = {"WHEN"};
      for (auto it=jumpTargets.rbegin();it!=jumpTargets.rend();++it)
        if (!it->label.empty() && (!iterate || it->id))
          completionSite->labels.emplace_back(it->label,it->id!=0);
    }
    std::string label;
    if (my || (!breaks && !is(";") && (firebird() || !is("WHEN")))) label=name();
    const auto target=std::find_if(jumpTargets.rbegin(),jumpTargets.rend(),[&](const auto &candidate) {
      return (!iterate || candidate.id) && (label.empty() || candidate.label==label);
    });
    if (!label.empty() && !my && !firebird()) {
      const auto stop=target==jumpTargets.rend()?0:target->scope;
      for (auto visible = scope; visible && visible != stop; visible = out.model.scopes[visible].parent) {
        if (out.model.scopes[visible].label != label) continue;
        if (node.kind == ProceduralKind::Exit)
          failAt(labelRange, "EXIT to a block label needs a block-control mapping", DiagnosticCode::UnsupportedSyntax);
        failAt(labelRange, "CONTINUE requires a loop label", DiagnosticCode::InvalidQueryShape);
      }
    }
    if (target==jumpTargets.rend()) {
      failAt(label.empty()?jumpToken.range:labelRange,label.empty()
          ?"unlabeled jump requires an enclosing loop"
          :my?jump+" has no matching active label: "+label:"loop label is outside the active scope: "+label,
          DiagnosticCode::InvalidQueryShape);
    }
    if (target->id) node.loop=target->id;
    else node.blockTarget=target->scope;
    node.loopLabel = std::move(label);
    if (!my && !firebird() && eat("WHEN")) node.expression = expressionUntil({";"});
    need(";");
  }

auto RoutineParser::list(const std::set<std::string> &ends,
                                  std::optional<RoutineEnd> closingKeyword) -> std::vector<std::uint32_t> {
    std::vector<std::uint32_t> result;
    while (token().kind != TokenKind::End) {
      if (completionSite && token().range.begin == completionSite->offset) {
        completionSite->statement = true;
        completionSite->closingKeyword = closingKeyword;
        if (out.model.gaussProcedure) {
          completionSite->gaussExceptionSection = ends.count("EXCEPTION") != 0;
          completionSite->gaussRethrow = handlerDepth != 0;
        }
      }
      if (ends.count(structuralSpelling(token())))
        break;
      if (!firebird() && eat(";"))
        continue;
      if (!completionRecovery) {
        result.push_back(statement());
        continue;
      }
      const auto start = at, scopeCount = out.model.scopes.size(), targetCount = jumpTargets.size();
      try {
        result.push_back(statement());
      } catch (const Failure &) {
        if (out.model.scopes.size() != scopeCount || jumpTargets.size() != targetCount ||
            out.diagnostics.empty() ||
            out.diagnostics.size() >= std::min<std::size_t>(32, lexed.options.limits.diagnostics) ||
            out.diagnostics.back().code == DiagnosticCode::ResourceLimit)
          throw;
        // Recover only across a flat statement. Leave control markers to
        // the enclosing block and never infer declarations past a broken block.
        at = start;
        static const std::set<std::string> control{
            "BEGIN", "DECLARE", "IF", "THEN", "ELSE", "ELSIF", "ELSEIF",
            "EXCEPTION", "FOR", "WHILE", "LOOP", "REPEAT", "UNTIL", "CASE"};
        while (token().kind != TokenKind::End && !is(";") && !is("END") &&
               !ends.count(structuralSpelling(token()))) {
          if (control.count(structuralSpelling(token())))
            throw;
          take();
        }
        if (!eat(";") && at == start)
          throw;
      }
    }
    return result;
  }

void RoutineParser::firebirdExceptionHandlers(ProceduralAstNode &block, bool hasStatements) { if (!is("WHEN")) return; CstSpanGuard excGuard(*this, cst::SyntaxKind::ExceptionBlock, token().range.begin);
    while (is("WHEN")) {
      if (!hasStatements) fail("Firebird WHEN requires an executable statement before the handler");
      ProceduralAstNode handler;
      handler.kind = ProceduralKind::ExceptionHandler;
      handler.origin.begin = take().range.begin;
      completionKeywords({"ANY", "EXCEPTION", "SQLSTATE", "SQLCODE", "GDSCODE"});
      if (eat("ANY")) {
        ExceptionCondition condition;
        condition.kind = ExceptionConditionKind::Others;
        condition.origin = tokens[at - 1].range;
        handler.conditions.push_back(std::move(condition));
      } else {
        do {
          if (handler.conditions.size() >= lexed.options.limits.columnsPerQuery)
            fail("Firebird exception condition count exceeds the list limit", DiagnosticCode::ResourceLimit);
          completionKeywords({"EXCEPTION", "SQLSTATE", "SQLCODE", "GDSCODE"});
          ExceptionCondition condition;
          condition.origin.begin = token().range.begin;
          if (eat("EXCEPTION")) {
            condition.name = {name(false)};
          } else if (eat("SQLSTATE")) {
            condition.kind = ExceptionConditionKind::SqlState;
            condition.sqlState = sqlStateCode();
          } else if (eat("SQLCODE")) {
            condition.kind = ExceptionConditionKind::FirebirdSqlCode;
            const bool negative = eat("-");
            const auto &number = token();
            if (number.kind != TokenKind::Number) fail("Firebird SQLCODE requires a signed integer");
            unsigned magnitude = 0;
            const auto end = number.value.data() + number.value.size();
            const auto parsed = std::from_chars(number.value.data(), end, magnitude);
            if (parsed.ec != std::errc() || parsed.ptr != end || magnitude > (negative ? 32768u : 32767u))
              fail("Firebird SQLCODE is outside the signed 16-bit range", DiagnosticCode::InvalidQueryShape);
            condition.firebirdSqlCode = negative ? -static_cast<int>(magnitude) : static_cast<int>(magnitude);
            take();
          } else {
            need("GDSCODE");
            condition.kind = ExceptionConditionKind::FirebirdGdsCode;
            condition.name = {name(false)};
          }
          condition.origin.end = tokens[at - 1].range.end;
          handler.conditions.push_back(std::move(condition));
        } while (eat(","));
      }
      completionKeywords({"DO"});
      need("DO");
      handler.scope = enter();
      ++handlerDepth;
      handler.children.push_back(statement());
      --handlerDepth;
      leave();
      handler.origin.end = tokens[at - 1].range.end;
      block.handlers.push_back(node(std::move(handler)));
    }
  }

void RoutineParser::firebirdRaise(ProceduralAstNode &n) {
    if (eat(";")) {
      // Firebird permits the bare form outside a handler, where it has no effect.
      n.kind = ProceduralKind::Rethrow;
      return;
    }
    n.kind = ProceduralKind::FirebirdRaise;
    n.conditionName = name(false);
    completionKeywords({"USING"});
    if (eat("USING")) {
      need("(");
      do {
        if (n.children.size() >= 9)
          fail("Firebird EXCEPTION accepts at most nine substitution values", DiagnosticCode::InvalidQueryShape);
        ProceduralAstNode value;
        value.kind = ProceduralKind::DynamicSqlArgument;
        value.scope = scope;
        value.origin = value.expression = expressionUntil({",", ")"});
        n.children.push_back(node(std::move(value)));
      } while (eat(","));
      need(")");
    } else if (!is(";")) {
      n.expression = expressionUntil({";"});
    }
    need(";");
  }

void RoutineParser::exceptionHandlers(ProceduralAstNode &block) {
    CstSpanGuard excGuard(*this, cst::SyntaxKind::ExceptionBlock, at > 0 ? tokens[at - 1].range.begin : token().range.begin);
    const bool pg = dialectRoutineTraits(lexed.dialect).isPostgresEngine;
    const bool oracle = dialectRoutineTraits(lexed.dialect).isOracleEngine;
    const bool mariaPl = mariaOracle();
    if (!pg && !oracle && !mariaPl)
      fail("EXCEPTION blocks require a procedural language with exception sections", DiagnosticCode::UnsupportedSyntax);
    if (out.model.gaussProcedure) completionKeywords({"WHEN", "WHEN OTHERS THEN"});
    if (!is("WHEN")) fail("EXCEPTION requires a WHEN handler");
    bool othersSeen = false;
    std::set<HandlerKey> mariaConditions;
    while (is("WHEN")) {
      if (othersSeen && oracle) fail("Oracle WHEN OTHERS must be the last exception handler");
      ProceduralAstNode handler;
      handler.kind = ProceduralKind::ExceptionHandler;
      handler.origin.begin = take().range.begin;
      do {
        if (out.model.gaussProcedure) completionKeywords({"OTHERS", "SQLSTATE"});
        ExceptionCondition condition;
        condition.origin.begin = token().range.begin;
        if (mariaPl) {
          condition = mariaPlCondition(true);
          if (!mariaConditions.insert(mysqlHandlerKey(condition)).second)
            failAt(condition.origin, "duplicate handler condition in the same block", DiagnosticCode::InvalidQueryShape);
          if (mariaConditions.size() > 1024)
            failAt(condition.origin, "MariaDB handler condition budget exceeded", DiagnosticCode::ResourceLimit);
        } else if (eat("OTHERS")) {
          condition.kind = ExceptionConditionKind::Others;
          othersSeen = true;
        } else if (pg && eat("SQLSTATE")) {
          condition.kind = ExceptionConditionKind::SqlState;
          condition.sqlState = sqlStateCode();
        } else {
          condition.name = qualified();
          if (pg && condition.name.size() != 1) fail("PL/pgSQL exception condition must be unqualified");
        }
        condition.origin.end = tokens[at - 1].range.end;
        handler.conditions.push_back(std::move(condition));
      } while (!mariaPl && eat("OR"));
      if (oracle && othersSeen && handler.conditions.size() != 1)
        fail("Oracle WHEN OTHERS must be a separate exception handler");
      if (out.model.gaussProcedure) completionKeywords({"THEN"});
      need("THEN");
      handler.scope = enter();
      out.model.scopes[scope].origin.begin = tokens[at - 1].range.end;
      if (pg) for (const auto name : {"sqlstate", "sqlerrm"}) {
        ProceduralSymbol status;
        status.kind = SymbolKind::ExceptionStatus;
        status.name = name;
        status.type.name = {"text"};
        status.origin = status.type.origin = {handler.origin.begin, handler.origin.begin};
        declare(std::move(status));
      }
      ++handlerDepth;
      handler.children = list({"WHEN", "END"});
      --handlerDepth;
      if (!pg && handler.children.empty()) fail("exception handler requires a statement");
      handler.origin.end = token().range.begin;
      leave();
      block.handlers.push_back(node(std::move(handler)));
    }
  }

auto RoutineParser::tryCatch() -> std::uint32_t {
    const auto begin = token().range.begin;
    if (out.model.function) fail("TRY/CATCH is unavailable in a T-SQL function", DiagnosticCode::InvalidQueryShape);
    ProceduralAstNode n;
    n.kind = ProceduralKind::TsqlTryCatch;
    n.scope = scope;
    n.origin.begin = begin;
    need("BEGIN"); need("TRY"); std::optional<CstSpanGuard> tryGuard; tryGuard.emplace(*this, cst::SyntaxKind::BeginEndBlock, tokens[at - 2].range.begin);
    out.model.scopes[enter()].origin.begin = tokens[at - 1].range.end;
    n.children = list({"END"});
    leave();
    if (n.children.empty()) fail("BEGIN TRY requires a statement");
    need("END"); need("TRY"); tryGuard.reset();
    need("BEGIN"); need("CATCH"); CstSpanGuard catchGuard(*this, cst::SyntaxKind::ExceptionBlock, tokens[at - 2].range.begin);
    out.model.scopes[enter()].origin.begin = tokens[at - 1].range.end;
    ++handlerDepth;
    n.otherwise = list({"END"});
    --handlerDepth;
    leave();
    need("END");
    need("CATCH");
    n.hasElse = true;
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }

auto RoutineParser::oracleLocalSubprogram() -> std::uint32_t {
    ProceduralAstNode nodeSyntax;
    nodeSyntax.kind = ProceduralKind::OracleLocalSubprogram;
    nodeSyntax.scope = scope;
    nodeSyntax.origin.begin = token().range.begin;
    OracleLocalSubprogram local;
    local.enclosingScope = scope;
    auto &definition = local.declaration;
    definition.origin.begin = nodeSyntax.origin.begin;
    definition.function = eat("FUNCTION");
    if (!definition.function) need("PROCEDURE");
    definition.name = name(false);
    definition.scope = enter();
    out.model.scopes[scope].label = definition.name;
    parameters(definition.parameters, true);
    if (definition.function) {
      need("RETURN");
      definition.result = type(definition.resultTypeSource, TypeUse::Signature, nullptr, &local.resultTypeFields);
      local.deterministic = eat("DETERMINISTIC");
    }
    definition.header = {definition.origin.begin, tokens[at - 1].range.end};
    definition.heading = std::string(lexed.source.slice(definition.header)); if (cstRecorder_ && definition.header.end > definition.header.begin) cstRecorder_->recordSpan(cst::SyntaxKind::RoutineHeader, definition.header);
    for (auto id : definition.parameters) {
      const auto &formal = out.model.symbols[id];
      std::uint32_t initializer = 0;
      if (formal.initializer.end > formal.initializer.begin) {
        ProceduralAstNode value;
        value.kind = ProceduralKind::OracleParameterDefault;
        value.scope = local.enclosingScope;
        value.expression = value.origin = formal.initializer;
        initializer = node(std::move(value));
      }
      local.defaults.push_back(initializer);
    }
    const auto localId = static_cast<std::uint32_t>(out.model.oracleSubprograms.size());
    const auto memberName = definition.name;
    const bool function = definition.function;
    const auto enclosing = local.enclosingScope;
    out.model.oracleSubprograms.push_back(std::move(local));
    out.model.scopes[enclosing].oracleSubprograms.push_back(localId);
    std::uint32_t body = 0;
    if (!is(";")) {
      if (!eat("AS")) need("IS");
      body = oracleSubprogramBody(function, memberName);
    }
    need(";");
    auto &parsed = out.model.oracleSubprograms[localId].declaration;
    parsed.body = body;
    nodeSyntax.origin.end = parsed.origin.end = tokens[at - 1].range.end;
    nodeSyntax.oracleSubprogram = localId;
    leave();
    return node(std::move(nodeSyntax));
  }

void RoutineParser::oracleCheckForwardDeclarations(const ProceduralScope &enclosing) {
    if (completionRecovery || enclosing.oracleSubprograms.empty()) return;
    using Formal = std::tuple<std::string, ParameterMode, std::vector<std::string>, TypeAnchor>;
    using Heading = std::tuple<std::string, bool, std::vector<std::string>, TypeAnchor, std::vector<Formal>>;
    std::map<Heading, SourceRange> forwards;
    for (auto id : enclosing.oracleSubprograms) {
      checkStop(lexed);
      const auto &member = out.model.oracleSubprograms[id].declaration;
      std::vector<Formal> formals;
      formals.reserve(member.parameters.size());
      for (auto symbol : member.parameters) {
        const auto &formal = out.model.symbols[symbol];
        formals.emplace_back(formal.name, formal.mode, formal.type.name, formal.type.anchor);
      }
      Heading heading{member.name, member.function, member.result.name, member.result.anchor, std::move(formals)};
      if (member.body) forwards.erase(heading);
      else if (!forwards.emplace(std::move(heading), member.header).second)
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::DuplicateAlias, member.header, "duplicate local subprogram forward declaration: " + member.name});
    }
    for (const auto &[heading, origin] : forwards)
      recordDiagnostic(out, lexed.options.limits.diagnostics,
          {DiagnosticCode::InvalidQueryShape, origin,
           "local subprogram needs a matching definition: " + std::get<0>(heading)});
  }

auto RoutineParser::block(bool oracleHeader, std::string_view oracleEndName) -> std::uint32_t {
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("BEGIN") && is("TRY", 1)) return tryCatch();
    const auto begin = token().range.begin;
    CstSpanGuard blockGuard(*this, cst::SyntaxKind::BeginEndBlock, begin);
    const bool my=mysql(lexed.dialect);
    std::string label;
    if (!mariaOracle() && mysqlBlockLabelAhead()) {
      label=name();
      need(":");
      requireUnusedLoopLabel(label,begin);
    } else if (!mariaOracle() && hasLabel()) label=readLabel();
    const auto id=enter();
    if (my && !label.empty()) jumpTargets.push_back({0,id,label});
    out.model.scopes[id].label = label;
    ProceduralAstNode n;
    n.kind = ProceduralKind::Block;
    n.scope = id;
    n.origin.begin = begin;
    auto old = std::move(pendingDeclarations);
    pendingDeclarations.clear();
    if (firebird()) {
      CstSpanGuard declGuard(*this, cst::SyntaxKind::DeclareSection, token().range.begin);
      while (oracleHeader && is("DECLARE")) {
        const auto suffix = is("NO", 2) && is("SCROLL", 3) ? 4u : is("SCROLL", 2) ? 3u : 2u;
        if (is("CURSOR", suffix)) pendingDeclarations.push_back(firebirdCursorDeclaration());
        else firebirdVariable();
      }
      if (oracleHeader) completionKeywords({"DECLARE", "BEGIN"});
    } else if (eat("DECLARE") || oracleHeader) {
      CstSpanGuard declGuard(*this, cst::SyntaxKind::DeclareSection, oracleHeader ? token().range.begin : tokens[at - 1].range.begin);
      if (out.model.edbSpl) {
        completionKeywords({"PRAGMA", "BEGIN"});
        if (eat("PRAGMA")) {
          const auto pragma = tokens[at - 1].range;
          completionKeywords({"AUTONOMOUS_TRANSACTION"}); need("AUTONOMOUS_TRANSACTION"); need(";");
          n.edbAutonomousPragma = SourceRange{pragma.begin, tokens[at - 1].range.end};
          out.model.scopes[id].edbAutonomous = true;
        }
      }
      bool localSubprogramsStarted = false;
      while (!is("BEGIN") && token().kind != TokenKind::End) {
        // AS/IS already offers DECLARE and BEGIN.
        if (out.model.gaussProcedure && at && atCompletionSite() &&
            (structuralSpelling(tokens[at - 1]) == "DECLARE" || structuralSpelling(tokens[at - 1]) == ";"))
          completionKeywords({"BEGIN"});
        if (out.model.edbSpl && is("PRAGMA"))
          fail("EDB AUTONOMOUS_TRANSACTION must appear once at the start of the declaration section", DiagnosticCode::InvalidQueryShape);
        if (localSubprogramsStarted && !is("FUNCTION") && !is("PROCEDURE"))
          fail("local subprograms must follow the other PL/SQL declarations");
        if ((dialectRoutineTraits(lexed.dialect).isOracleEngine || mariaOracle() || out.model.edbSpl) && is("CURSOR"))
          pendingDeclarations.push_back(oracleCursorDeclaration());
        else if (mariaOracle() && is("CONDITION", 1)) pendingDeclarations.push_back(mysqlConditionDeclaration(true));
        else if (routineTraits().supportsOracleCompatForall && is("TYPE")) pendingDeclarations.push_back(oracleTypeDeclaration());
        else if (dialectRoutineTraits(lexed.dialect).isOracleEngine && (is("FUNCTION") || is("PROCEDURE"))) {
          localSubprogramsStarted = true; pendingDeclarations.push_back(oracleLocalSubprogram());
        } else if (routineTraits().supportsOpenGaussPlSqlCompat && eat("PRAGMA")) {
          const auto pragma = tokens[at - 1].range;
          if (eat("EXCEPTION_INIT")) { need("("); (void)name(); need(","); (void)eat("-"); (void)eat("+"); if (token().kind != TokenKind::Number) fail("PRAGMA EXCEPTION_INIT requires an integer error code", DiagnosticCode::ExpectedToken); take(); need(")"); need(";"); }
          else { if (out.model.scopes[id].edbAutonomous) fail("duplicate PRAGMA AUTONOMOUS_TRANSACTION", DiagnosticCode::InvalidQueryShape); completionKeywords({"AUTONOMOUS_TRANSACTION"}); need("AUTONOMOUS_TRANSACTION"); need(";"); n.edbAutonomousPragma = SourceRange{pragma.begin, tokens[at - 1].range.end}; out.model.scopes[id].edbAutonomous = true; }
        } else if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && !out.model.edbSpl && postgresBoundCursorAhead())
          pendingDeclarations.push_back(postgresBoundCursorDeclaration());
        else variableDeclaration(false);
      }
    }
    if (dialectRoutineTraits(lexed.dialect).isOracleEngine) oracleCheckForwardDeclarations(out.model.scopes[scope]);
    need("BEGIN");
    if (mariaOracle() && eat("NOT")) need("ATOMIC");
    if (mysql(lexed.dialect) && !mariaOracle()) {
      CstSpanGuard declGuard(*this, cst::SyntaxKind::DeclareSection, token().range.begin);
      std::set<HandlerKey> handlerKeys;
      enum class DeclarationPhase { Variables, Cursors, Handlers };
      auto phase = DeclarationPhase::Variables;
      while (is("DECLARE")) {
        if (is("HANDLER", 2)) {
          phase = DeclarationPhase::Handlers;
          pendingDeclarations.push_back(mysqlHandlerDeclaration(handlerKeys));
        } else if (is("CURSOR", 2)) {
          if (phase == DeclarationPhase::Handlers)
            fail("MySQL cursor declarations must precede handlers", DiagnosticCode::InvalidQueryShape);
          phase = DeclarationPhase::Cursors;
          pendingDeclarations.push_back(cursorDeclaration());
        } else {
          if (phase != DeclarationPhase::Variables)
            fail("MySQL variable and condition declarations must precede cursors and handlers", DiagnosticCode::InvalidQueryShape);
          if (is("CONDITION", 2)) pendingDeclarations.push_back(mysqlConditionDeclaration());
          else variableDeclaration(true);
        }
      }
    }
    n.children = std::move(pendingDeclarations);
    pendingDeclarations = std::move(old);
    auto body = firebird() ? list({"END", "WHEN"}) : list({"END", "EXCEPTION"});
    if (body.empty() && (dialectRoutineTraits(lexed.dialect).isOracleEngine || out.model.edbSpl))
      fail("BEGIN requires an executable statement");
    n.children.insert(n.children.end(), body.begin(), body.end());
    if (firebird()) {
      if (!body.empty()) completionKeywords({"WHEN", "END"});
      firebirdExceptionHandlers(n, !body.empty());
    } else if (eat("EXCEPTION")) {
      exceptionHandlers(n);
    }
    need("END");
    if (my) {
      if (token().kind==TokenKind::Word || token().kind==TokenKind::Identifier) {
        const auto endLabel=token().range;
        const auto expected = mariaOracle() && label.empty() ? oracleEndName : std::string_view(label);
        if (expected.empty() || (mariaOracle() ? asciiUpper(name(false)) != asciiUpper(expected) : name() != expected))
          failAt(endLabel,"block end label does not match its declaration",DiagnosticCode::InvalidQueryShape);
      }
      if (!label.empty()) jumpTargets.pop_back();
    } else if (!label.empty() && (token().kind == TokenKind::Word || token().kind == TokenKind::Identifier) &&
               canonicalIdentifier(lexed.dialect, token().value, token().kind == TokenKind::Identifier) == label) {
      take();
    } else if (!oracleEndName.empty() && !is(";") &&
               (token().kind == TokenKind::Word || token().kind == TokenKind::Identifier)) {
      const auto endName = token().range;
      if (name(false) != oracleEndName)
        failAt(endName, "routine end name does not match its declaration", DiagnosticCode::InvalidQueryShape);
    }
    if (!my && !firebird() && !dialectRoutineTraits(lexed.dialect).isSqlServerEngine &&
        token().kind == TokenKind::Word && !is("IF") && !is("LOOP") &&
        !is("WHILE") && !is("ELSE") && !is("LANGUAGE"))
      fail("named block endings are not covered",
           DiagnosticCode::UnsupportedSyntax);
    n.origin.end = tokens[at - 1].range.end;
    leave();
    return node(std::move(n));
  }

void RoutineParser::caseStatement(ProceduralAstNode &n) { CstSpanGuard caseGuard(*this, cst::SyntaxKind::DialectStatement, at ? tokens[at - 1].range.begin : token().range.begin);
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine)
      fail("T-SQL CASE is an expression, not a procedural statement",
           DiagnosticCode::UnsupportedSyntax);
    n.kind = ProceduralKind::Case;
    const bool simple = !is("WHEN");
    if (simple)
      n.expression = expressionUntil({"WHEN"});
    if (!is("WHEN"))
      fail("procedural CASE requires at least one WHEN");
    do {
      ProceduralAstNode branch;
      branch.kind = ProceduralKind::CaseWhen;
      branch.scope = scope;
      branch.origin.begin = take().range.begin;
      if (simple) {
        do {
          ProceduralAstNode operand;
          operand.kind = ProceduralKind::CaseOperand;
          operand.scope = scope;
          operand.origin = operand.expression = expressionUntil({",", "THEN"});
          branch.caseOperands.push_back(node(std::move(operand)));
          if (!eat(","))
            break;
          if (!dialectRoutineTraits(lexed.dialect).isPostgresEngine)
            fail("only PL/pgSQL supports several values in one CASE WHEN");
        } while (true);
      } else {
        branch.expression = expressionUntil({"THEN"});
      }
      need("THEN");
      branch.children = list({"WHEN", "ELSE", "END"}, RoutineEnd::Case);
      if (branch.children.empty() && !dialectRoutineTraits(lexed.dialect).isPostgresEngine)
        fail("procedural CASE WHEN requires a statement");
      branch.origin.end = token().range.begin;
      n.children.push_back(node(std::move(branch)));
    } while (is("WHEN"));
    n.hasElse = eat("ELSE");
    if (n.hasElse) {
      n.otherwise = list({"END"}, RoutineEnd::Case);
      if (n.otherwise.empty() && !dialectRoutineTraits(lexed.dialect).isPostgresEngine)
        fail("procedural CASE ELSE requires a statement");
    }
    need("END");
    need("CASE");
    need(";");
  }

auto RoutineParser::oracleCursorNameAt(std::size_t index) const -> std::vector<std::string> {
    const auto identifierAt = [&](std::size_t offset) -> std::string {
      if (offset >= tokens.size()) return {};
      const auto &part = tokens[offset];
      if (part.kind != TokenKind::Word && part.kind != TokenKind::Identifier) return {};
      return canonicalIdentifier(lexed.dialect, part.value, part.kind == TokenKind::Identifier);
    };
    const auto first = identifierAt(index);
    if (first.empty()) return {};
    if (index + 1 < tokens.size() && structuralSpelling(tokens[index + 1]) == ".") {
      const auto second = identifierAt(index + 2);
      return second.empty() ? std::vector<std::string>{} : std::vector<std::string>{first, second};
    }
    return {first};
  }

auto RoutineParser::oracleIterationRefCursorAhead(std::size_t index) const -> ProceduralSymbolId {
    const auto word = [&](std::size_t pos) { return pos < tokens.size() ? structuralSpelling(tokens[pos]) : std::string{}; };
    const bool parens = word(index) == "(";
    if (parens) ++index;
    const auto name = oracleCursorNameAt(index);
    if (name.empty()) return 0;
    const auto symbol = name.size() == 1 ? find(name.front()) : qualifiedLocal(name.front(), name.back());
    if (!symbol || !oracleRefcursor(out.model.symbols.at(symbol))) return 0;
    auto end = index + name.size() * 2 - 1;
    if (parens && word(end++) != ")") return 0;
    const auto tail = word(end);
    return tail == "WHILE" || tail == "WHEN" || tail == "LOOP" || tail == "," || tail.empty() ? symbol : 0;
  }

auto RoutineParser::oracleLegacyForTail(std::size_t start) -> bool {
    std::size_t parens = 0;
    for (auto index = start; index < tokens.size(); ++index) {
      checkStop(lexed);
      const auto word = structuralSpelling(tokens[index]);
      if (word == "(") ++parens;
      else if (word == ")" && parens) --parens;
      else if (!parens && word == "LOOP") return true;
      else if (!parens && (word == "WHILE" || word == "WHEN" || word == "," || word == ".." ||
                           word == ";" || word == ")" || word == "END"))
        return false;
    }
    return false;
  }

auto RoutineParser::queryForAhead() -> bool {
    const bool oracle = dialectRoutineTraits(lexed.dialect).isOracleEngine;
    const bool mariaPl = mariaOracle();
    const bool spl = out.model.edbSpl;
    if (!oracle && !mariaPl && !dialectRoutineTraits(lexed.dialect).isPostgresEngine) return false;
    auto look = at;
    while (look < tokens.size() && (tokens[look].kind == TokenKind::Identifier ||
                                   tokens[look].kind == TokenKind::Word)) {
      checkStop(lexed);
      ++look;
      if (look == tokens.size()) return false;
      const auto word = structuralSpelling(tokens[look]);
      if (word == ",") return !oracle && !mariaPl && !spl;
      if (word == "." && !oracle && !mariaPl && !spl) {
        ++look;
        continue;
      }
      if (word != "IN") return false;
      ++look;
      const auto queryStart = look;
      if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && !spl && look < tokens.size() &&
          completionSite && completionSite->offset == tokens[look].range.begin)
        completionSite->postgresCursorForStart = true;
      if (spl && look < tokens.size() && structuralSpelling(tokens[look]) != "(") {
        if (completionSite && completionSite->offset == tokens[look].range.begin)
          completionSite->oracleCursorForStart = true;
        const auto kind = tokens[look].kind;
        return !is("REVERSE", look - at) && (kind == TokenKind::Word || kind == TokenKind::Identifier) &&
            oracleLegacyForTail(look);
      }
      if (mariaPl && look < tokens.size() && structuralSpelling(tokens[look]) != "(") {
        if (completionSite && completionSite->offset == tokens[look].range.begin)
          completionSite->cursorName = true;
        const auto kind = tokens[look].kind;
        return (kind == TokenKind::Word || kind == TokenKind::Identifier) && oracleLegacyForTail(look);
      }
      if (oracle && look < tokens.size() && structuralSpelling(tokens[look]) != "(") {
        const auto &head = tokens[look];
        if (head.kind != TokenKind::Word && head.kind != TokenKind::Identifier) return false;
        // A declared cursor wins over an ordinary expression. Preserve the
        // legacy missing-cursor diagnostic only when scalar controls are unavailable.
        const bool modern = featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleExtendedIterators)
                            == FeatureStatus::Available;
        if (completionSite && completionSite->offset == tokens[look].range.begin) {
          completionSite->oracleCursorForStart = true;
          if (modern) completionSite->oracleIterationRefCursor = false;
        }
        if (oracleIterationRefCursorAhead(look)) return false;
        const bool declaredCursor = oracleNamedCursorAhead(look) != 0;
        const auto word = structuralSpelling(head);
        const bool extendedControl = word == "REPEAT" ||
            ((word == "VALUES" || word == "INDICES" || word == "PAIRS") &&
             look + 1 < tokens.size() && structuralSpelling(tokens[look + 1]) == "OF");
        if (!declaredCursor && (modern || extendedControl)) return false;
        return oracleLegacyForTail(look);
      }
      while (look < tokens.size() && structuralSpelling(tokens[look]) == "(") {
        checkStop(lexed);
        ++look;
      }
      if (look == tokens.size()) return false;
      if (completionSite && completionSite->offset == tokens[look].range.begin)
        completionSite->queryForStart = true;
      const auto first = structuralSpelling(tokens[look]);
      if (oracle || mariaPl || spl)
        return (first == "SELECT" || first == "WITH") && oracleLegacyForTail(queryStart);
      const bool query = first == "SELECT" || first == "WITH" || first == "TABLE" ||
                         first == "VALUES" || first == "INSERT" || first == "UPDATE" ||
                         first == "DELETE" || first == "MERGE" || first == "EXECUTE";
      if (!query) return queryStart == look && postgresCursorForAhead(look);
      if (queryStart == look) return true;
      // A parenthesized scalar subquery can also start a numeric lower bound.
      std::size_t depth = 0;
      for (auto i = queryStart; i < tokens.size(); ++i) {
        checkStop(lexed);
        const auto part = structuralSpelling(tokens[i]);
        if (part == "(") ++depth;
        else if (part == ")" && depth) --depth;
        else if (!depth && part == "..") return false;
        else if (!depth && (part == "LOOP" || part == ";")) break;
      }
      return true;
    }
    return false;
  }

void RoutineParser::queryFor(ProceduralAstNode &n) {
    const bool oracle = dialectRoutineTraits(lexed.dialect).isOracleEngine;
    const bool mariaPl = mariaOracle();
    n.kind = ProceduralKind::QueryFor;
    auto &loop = n.queryFor.emplace();
    const bool spl = out.model.edbSpl;
    const bool postgresBound = !oracle && !mariaPl && !spl && is("IN", 1) && postgresCursorForAhead(at + 2);
    const bool implicitRecord = oracle || mariaPl || spl || postgresBound;
    ProceduralSymbol record;
    if (implicitRecord) {
      record.kind = SymbolKind::LoopRecord;
      record.record = true;
      record.origin = token().range;
      record.name = name();
      record.type.name = {oracle ? "RECORD" : "record"};
      record.type.origin = record.origin;
    } else {
      dynamicDestinationList(loop.targets, "FOR query");
    }
    need("IN");
    ProceduralAstNode query;
    query.kind = ProceduralKind::QueryForSource;
    query.scope = scope;
    if (oracle || mariaPl || spl) {
      if (eat("(")) {
        query.origin = query.expression = expressionUntil({")"});
        need(")");
      } else {
        query.origin.begin = token().range.begin;
        if (mariaPl) mariaPlCursorCall(query, true);
        else oracleCursorCall(query);
        query.origin.end = tokens[at - 1].range.end;
      }
    } else if (postgresBound) {
      query.origin.begin = token().range.begin;
      postgresCursorVariable(query, true);
      query.origin.end = tokens[at - 1].range.end;
    } else if (eat("EXECUTE")) {
      query.origin.begin = tokens[at - 1].range.begin;
      postgresDynamicCommand(query, false, "LOOP");
      query.origin.end = tokens[at - 1].range.end;
    } else {
      query.origin = query.expression = expressionUntil({"LOOP"});
    }
    need("LOOP");
    n.scope = enter();
    out.model.scopes[scope].label = n.loopLabel;
    query.loopBodyScope = scope;
    if (implicitRecord) {
      const auto origin = record.origin;
      query.target = declare(std::move(record));
      loop.targets.push_back({query.target, {}, origin, {}});
    } else if (loop.targets.size() == 1 && !loop.targets.front().field) {
      const auto id = loop.targets.front().symbol;
      if (id && out.model.symbols[id].record && out.model.symbols[id].type.anchor == TypeAnchor::None)
        query.target = id;
    }
    loop.source = node(std::move(query));
    beginLoop(n);
    n.children = list({"END"}, RoutineEnd::Loop);
    if ((oracle || mariaPl || spl) && n.children.empty()) fail("cursor FOR requires an executable statement");
    endLoop(n, "LOOP");
    leave();
  }

void RoutineParser::oracleForall(ProceduralAstNode &n) {
    if (!routineTraits().supportsOracleCompatBulkForallProfile)
      failAt(n.origin, "FORALL requires a verified Oracle bulk DML profile", DiagnosticCode::UnsupportedSyntax);
    n.kind = ProceduralKind::OracleForall;
    auto &bounds = n.oracleForall.emplace();
    ProceduralSymbol index;
    index.kind = SymbolKind::LoopIndex;
    index.origin = token().range;
    index.name = name();
    index.type.name = {"PLS_INTEGER"};
    index.type.origin = index.origin;
    completionKeywords({"IN"});
    need("IN");
    n.scope = enter();
    out.model.scopes[scope].label = n.loopLabel;
    n.target = declare(std::move(index));
    n.loop = ++lastLoop;
    const auto boundStart = token().range.begin;
    if (atCompletionSite()) completionSite->oracleForallBoundStart = true;
    using Words = std::initializer_list<const char *>;
    const auto expressionNode = [&](ProceduralKind kind,
                                    const std::set<std::string> &end, Words tails, bool beforeDml = false) {
      if (completionSite && completionSite->offset >= boundStart)
        completionSite->unreadableIterationIndex = n.target;
      if (kind == ProceduralKind::OracleForallSource && atCompletionSite())
        completionSite->oracleForallCollection = true;
      ProceduralAstNode value;
      value.kind = kind;
      value.scope = scope;
      using Phrase = std::pair<std::string_view, std::string_view>;
      value.origin = value.expression = expressionUntil(end, false, tails,
          beforeDml ? Phrase{"SAVE", "EXCEPTIONS"} : Phrase{});
      return node(std::move(value));
    };
    const std::set<std::string> dmlStart{"INSERT", "UPDATE", "DELETE", "MERGE",
                                        "EXECUTE", "SELECT", "WITH", ";"};
    const Words dmlChoices{"SAVE EXCEPTIONS", "EXECUTE IMMEDIATE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"};
    if (is("INDICES") || is("VALUES")) {
      bounds.kind = eat("INDICES") ? OracleForallKind::Indices : OracleForallKind::Values;
      if (bounds.kind == OracleForallKind::Values) need("VALUES");
      completionKeywords({"OF"});
      need("OF");
      auto ends = dmlStart;
      ends.insert("BETWEEN");
      const bool indices = bounds.kind == OracleForallKind::Indices;
      bounds.collection = expressionNode(ProceduralKind::OracleForallSource, ends, indices
          ? Words{"BETWEEN", "SAVE EXCEPTIONS", "EXECUTE IMMEDIATE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"}
          : dmlChoices, true);
      if (indices && eat("BETWEEN")) {
        bounds.lower = expressionNode(ProceduralKind::RangeBound, {"AND", ";"}, {"AND"});
        need("AND");
        bounds.upper = expressionNode(ProceduralKind::RangeBound, dmlStart, dmlChoices, true);
      }
    } else {
      bounds.lower = expressionNode(ProceduralKind::RangeBound, {"..", ";"}, {".."});
      need("..");
      bounds.upper = expressionNode(ProceduralKind::RangeBound, dmlStart, dmlChoices, true);
    }
    if (eat("SAVE")) {
      completionKeywords({"EXCEPTIONS"});
      need("EXCEPTIONS");
      bounds.saveExceptions = true;
      completionKeywords({"EXECUTE IMMEDIATE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"});
    }
    if (completionSite && completionSite->offset > token().range.begin)
      completionSite->unreadableIterationIndex = 0;
    if (!is("INSERT") && !is("UPDATE") && !is("DELETE") && !is("MERGE") && !is("SELECT") &&
        !is("WITH") && !is("EXECUTE"))
      fail("expected a DML statement after FORALL bounds");
    n.children.push_back(statement(completionRecovery, n.target));
    leave();
  }

void RoutineParser::firebirdQueryFor(ProceduralAstNode &n) {
    n.kind = ProceduralKind::QueryFor;
    auto &loop = n.queryFor.emplace();
    completionKeywords({"SELECT", "WITH", "EXECUTE STATEMENT"});
    ProceduralAstNode query;
    query.kind = ProceduralKind::QueryForSource;
    query.scope = scope;
    std::optional<ProceduralCursor> cursor;
    if (eat("EXECUTE")) {
      query.origin.begin = tokens[at - 1].range.begin;
      firebirdDynamicCommand(query, true);
    } else {
      if (!is("SELECT") && !is("WITH")) fail("Firebird FOR requires SELECT, WITH or EXECUTE STATEMENT");
      query.origin = query.expression = expressionUntil({"INTO", "DO", ";"}, true);
      auto &selection = query.firebirdForSelect.emplace();
      if (eat("INTO")) dynamicDestinationList(selection.targets, "FOR SELECT INTO");
      if (eat("AS")) {
        need("CURSOR");
        cursor.emplace();
        cursor->origin = token().range;
        cursor->name = name();
        cursor->firebirdImplicit = true;
      }
      if (selection.targets.empty() && !cursor) fail("FOR SELECT requires INTO or AS CURSOR");
    }
    completionKeywords({"DO"});
    need("DO");
    query.origin.end = tokens[at - 1].range.end;
    n.scope = enter();
    query.loopBodyScope = scope;
    if (cursor) {
      const auto cursorId = query.firebirdForSelect->cursor = declareCursor(*cursor);
      ProceduralSymbol record;
      record.kind = SymbolKind::LoopRecord;
      record.name = cursor->name;
      record.origin = cursor->origin;
      record.type.name = {"record"};
      record.type.origin = cursor->origin;
      record.constant = record.record = true;
      query.target = declare(std::move(record));
      out.model.cursors[cursorId].firebirdRecord = query.target;
    }
    loop.source = node(std::move(query));
    beginLoop(n);
    n.children.push_back(statement());
    jumpTargets.pop_back();
    leave();
  }

void RoutineParser::postgresRaise(ProceduralAstNode &n) {
    n.kind = ProceduralKind::PostgresRaise;
    auto &raise = n.pgRaise.emplace();
    const auto offer = [&](const auto &words) {
      if (!completionSite || token().range.begin != completionSite->offset) return;
      completionSite->keywords.clear();
      for (const auto word : words) completionSite->keywords.emplace_back(word);
    };
    const auto kind = [&] {
      return token().kind == TokenKind::Word ? structuralSpelling(token()) : std::string();
    };
    offer(std::initializer_list<std::string_view>{
        "DEBUG", "LOG", "INFO", "NOTICE", "WARNING", "EXCEPTION", "SQLSTATE", "USING",
        "unique_violation", "check_violation", "no_data_found", "raise_exception"});
    const auto level = std::find(std::begin(postgresRaiseLevels), std::end(postgresRaiseLevels), kind());
    if (level != std::end(postgresRaiseLevels)) {
      raise.level = static_cast<PgRaiseLevel>(level - std::begin(postgresRaiseLevels));
      take();
      offer(std::initializer_list<std::string_view>{
          "SQLSTATE", "USING", "unique_violation", "check_violation", "no_data_found", "raise_exception"});
    }
    if (token().kind == TokenKind::String) {
      const auto literal = take();
      raise.format = literal.value;
      std::size_t placeholders = 0;
      for (std::size_t i = 0; i < literal.value.size(); ++i) {
        if ((i & 255u) == 0) checkStop(lexed);
        if (literal.value[i] != '%') continue;
        if (i + 1 < literal.value.size() && literal.value[i + 1] == '%') ++i;
        else ++placeholders;
      }
      while (eat(",")) {
        if (raise.arguments.size() >= lexed.options.limits.columnsPerQuery)
          fail("RAISE argument limit exceeded", DiagnosticCode::ResourceLimit);
        raise.arguments.push_back(postgresDiagnosticValue({",", "USING", ";"}));
      }
      if (placeholders != raise.arguments.size())
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::RoutineArgumentCount, literal.range, "RAISE format placeholders and argument count differ"});
    } else if (!is("USING")) {
      auto &condition = raise.condition.emplace();
      condition.origin.begin = token().range.begin;
      if (eat("SQLSTATE")) {
        condition.kind = ExceptionConditionKind::SqlState;
        condition.sqlState = sqlStateCode();
      } else {
        condition.name.push_back(name(false));
      }
      condition.origin.end = tokens[at - 1].range.end;
    }
    offer(std::initializer_list<std::string_view>{"USING"});
    if (eat("USING")) {
      std::set<PgRaiseOption> seen;
      if (raise.format) seen.insert(PgRaiseOption::Message);
      if (raise.condition) seen.insert(PgRaiseOption::Errcode);
      do {
        if (completionSite && token().range.begin == completionSite->offset) {
          completionSite->keywords.clear();
          for (std::size_t i = 0; i < std::size(postgresRaiseOptions); ++i)
            if (!seen.count(static_cast<PgRaiseOption>(i)))
              completionSite->keywords.emplace_back(postgresRaiseOptions[i]);
        }
        const auto option = std::find(std::begin(postgresRaiseOptions), std::end(postgresRaiseOptions), kind());
        if (option == std::end(postgresRaiseOptions)) fail("expected a PostgreSQL RAISE option");
        const auto field = static_cast<PgRaiseOption>(option - std::begin(postgresRaiseOptions));
        const auto origin = take().range;
        if (!seen.insert(field).second)
          recordDiagnostic(out, lexed.options.limits.diagnostics,
              {DiagnosticCode::DuplicateAlias, origin, "RAISE option already specified: " + std::string(*option)});
        if (!eat(":=")) need("=");
        raise.options.emplace_back(field, postgresDiagnosticValue({",", ";"}));
        if (raise.options.size() > lexed.options.limits.columnsPerQuery)
          fail("RAISE option limit exceeded", DiagnosticCode::ResourceLimit);
      } while (eat(","));
    }
    need(";");
  }

void RoutineParser::postgresArrayFor(ProceduralAstNode &n) {
    n.kind = ProceduralKind::ArrayFor;
    PostgresArrayFor loop;
    dynamicDestinationList(loop.targets, "FOREACH");
    const auto keywords = [&](std::initializer_list<const char *> words) {
      if (completionSite && token().range.begin == completionSite->offset)
        completionSite->keywords.assign(words.begin(), words.end());
    };
    keywords({"SLICE", "IN ARRAY"});
    if (eat("SLICE")) {
      keywords({"0", "1", "2"});
      const auto &part = token();
      if (part.kind != TokenKind::Number) fail("SLICE requires an unsigned integer literal");
      std::uint32_t count = 0;
      const auto end = part.value.data() + part.value.size();
      const auto parsed = std::from_chars(part.value.data(), end, count);
      if (parsed.ec != std::errc{} || parsed.ptr != end)
        fail("SLICE requires an unsigned integer literal");
      loop.slice = count;
      loop.sliceOrigin = take().range;
      if (count > postgresArrayMaxDimensions)
        recordDiagnostic(out, lexed.options.limits.diagnostics,
            {DiagnosticCode::InvalidQueryShape, loop.sliceOrigin, "SLICE dimension must be between zero and six"});
      keywords({"IN ARRAY"});
    }
    need("IN");
    keywords({"ARRAY"});
    need("ARRAY");
    ProceduralAstNode value;
    value.kind = ProceduralKind::ArrayForSource;
    value.scope = scope;
    value.origin = value.expression = expressionUntil({"LOOP", ";"});
    if (!loop.slice.value_or(0) && loop.targets.size() == 1 && !loop.targets.front().field) {
      const auto id = loop.targets.front().symbol;
      if (id && out.model.symbols[id].record && out.model.symbols[id].type.anchor == TypeAnchor::None)
        value.target = id;
    }
    value.arrayFor = std::move(loop);
    n.arrayForSource = node(std::move(value));
    need("LOOP");
    n.scope = enter();
    out.model.scopes[scope].label = n.loopLabel;
    out.model.nodes[n.arrayForSource].syntax.loopBodyScope = scope;
    beginLoop(n);
    n.children = list({"END"}, RoutineEnd::Loop);
    endLoop(n, "LOOP");
    leave();
  }

auto RoutineParser::parse(bool sqlServerBatch) -> RoutineCompilation { const auto finish = [&]() -> RoutineCompilation { syncRoutineModelMetadata(out.model); return std::move(out); };
    try {
      if (!lexed.diagnostics.empty()) {
        out.diagnostics = lexed.diagnostics;
        return finish();
      }
      const auto recordGaussSeparator = [&] {
        if (!out.model.gaussProcedure || !is("/")) return;
        const std::string_view text = lexed.source.text();
        const auto slash = token().range.begin;
        const auto line = text.find_last_of("\r\n", slash - 1);
        const auto tail = ::quesail::sql::detail::clientLineEnd(text, slash);
        if (line != std::string_view::npos && text.find_first_not_of(" \t", line + 1) == slash &&
            ::quesail::sql::detail::oracleSlashLine(text.substr(slash, tail - slash), true))
          out.model.gaussProcedure->separator = token().range;
      };
      if (sqlServerBatch) {
        out.model.anonymousBlock = true;
        ProceduralAstNode root;
        root.kind = ProceduralKind::Block;
        root.scope = enter();
        root.origin.begin = token().range.begin;
        root.children = list({});
        root.origin.end = token().range.end;
        out.model.origin = root.origin;
        out.model.rootBody = node(std::move(root));
        leave();
        return finish();
      }
      if (firebird()) {
        firebirdRoutine();
        return finish();
      }
      if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && is("DO")) {
        postgresDo();
        return finish();
      }
      if ((edbProfile() || gaussProcedureProfile()) && postgresAnonymousStart(tokens, at)) {
        out.model.anonymousBlock = true;
        out.model.edbSpl = edbProfile();
        const auto begin = token().range.begin;
        if (!out.model.edbSpl) {
          auto &body = out.model.gaussProcedure.emplace();
          body.introducer = token().range;
          body.explicitDeclare = is("DECLARE");
          // Keep FOUND outside the user's DECLARE scope, as in a DO block.
          enter();
          declareImplicit("found", "boolean");
        }
        out.model.rootBody = block();
        need(";");
        out.model.origin = {begin, tokens[at - 1].range.end};
        if (out.model.gaussProcedure) {
          leave();
          recordGaussSeparator();
        }
        return finish();
      }
      if ((dialectRoutineTraits(lexed.dialect).isOracleEngine && (is("BEGIN") || is("DECLARE") || hasLabel())) ||
          (mariaOracle() && (is("DECLARE") || (is("BEGIN") && !is("WORK", 1) && !is(";", 1))))) {
        out.model.anonymousBlock = true;
        const auto begin = token().range.begin;
        out.model.rootBody = block();
        need(";");
        out.model.origin = {begin, tokens[at - 1].range.end};
        return finish();
      }
      const auto routineHeaderBegin = token().range.begin;
      if ((dialectRoutineTraits(lexed.dialect).isSqlServerEngine || mysqlEventDialect(lexed.dialect)) && eat("ALTER")) {
        out.model.action = RoutineDefinitionAction::Alter;
      } else {
        need("CREATE");
        if (eat("OR")) {
          if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine) {
            if (is("ALTER") && featureStatus(lexed.dialect, lexed.options, SqlFeature::SqlServerCreateOrAlter) ==
                                   FeatureStatus::RequiresNewerVersion)
              fail("CREATE OR ALTER requires SQL Server 2016 SP1 or later", DiagnosticCode::UnsupportedVersion);
            need("ALTER");
            out.model.action = RoutineDefinitionAction::CreateOrAlter;
          } else {
            need("REPLACE");
            out.model.action = RoutineDefinitionAction::CreateOrReplace;
          }
        }
      }
      if (dialectRoutineTraits(lexed.dialect).isOracleEngine &&
          (is("TRIGGER") || ((is("EDITIONABLE") || is("NONEDITIONABLE")) && is("TRIGGER", 1)))) {
        if (!eat("EDITIONABLE")) eat("NONEDITIONABLE");
        need("TRIGGER");
        CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, routineHeaderBegin);
        damengTriggerDefinition();
        return finish();
      }
      if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && eat("TRIGGER")) {
        CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, routineHeaderBegin);
        sqlServerTriggerDefinition();
        return finish();
      }
      const auto packageOffset = !edbProfile() && (is("EDITIONABLE") || is("NONEDITIONABLE")) ? 1u : 0u;
      if (!mysql(lexed.dialect) &&
          supportsOracleCompatPackage({lexed.dialect, lexed.options.extension}, lexed.options.postgresPackages) &&
          is("PACKAGE", packageOffset) && is("BODY", packageOffset + 1)) {
        out.model.edbSpl = dialectRoutineTraits(lexed.dialect).isPostgresEngine;
        oraclePackageBody();
        return finish();
      }
      bool definerCurrentRole = false;
      if (mysql(lexed.dialect) && eat("DEFINER")) {
        need("=");
        auto &owner=out.model.definer.emplace();
        if (dialectRoutineTraits(lexed.dialect).isMariaDbEngine && is("CURRENT_ROLE") &&
            (is("EVENT", 1) || is("TRIGGER", 1) || (mariaOracle() && is("PACKAGE", 1) && is("BODY", 2)))) {
          take();
          out.model.definer.reset();
          definerCurrentRole = true;
        } else if (eat("CURRENT_USER")) {
          owner.currentUser=true;
          if (eat("(")) need(")");
        } else {
          const auto accountPart=[&] {
            if (token().kind!=TokenKind::Word && token().kind!=TokenKind::Identifier &&
                token().kind!=TokenKind::String)
              fail("expected a MySQL routine definer account component");
            auto value=take().value;
            if (value.size()>512) fail("routine definer account is too long",DiagnosticCode::ResourceLimit);
            return value;
          };
          owner.user=accountPart();
          if (eat("@")) owner.host = accountPart();
          else if (!dialectRoutineTraits(lexed.dialect).isMariaDbEngine ||
                   (!is("EVENT") && !is("TRIGGER") && !(mariaOracle() && is("PACKAGE") && is("BODY", 1))))
            owner.host = "%";
        }
      }
      if (mariaOracle() && is("PACKAGE") && is("BODY", 1)) {
        out.model.edbSpl = false;
        oraclePackageBody();
        return finish();
      }
      if (mysqlEventDialect(lexed.dialect) && eat("EVENT")) {
        mysqlEventDefinition(definerCurrentRole);
        return finish();
      }
      if (mysqlEventDialect(lexed.dialect) && mySqlTriggerExtensionSupported(lexed.options.extension) && is("TRIGGER")) {
        CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, routineHeaderBegin);
        mySqlTriggerDefinition(definerCurrentRole);
        return finish();
      }
      std::optional<CstSpanGuard> headerGuard;
      headerGuard.emplace(*this, cst::SyntaxKind::RoutineHeader, routineHeaderBegin);
      if (mysqlEventDialect(lexed.dialect) && out.model.action == RoutineDefinitionAction::Alter) fail("expected EVENT after ALTER");
      if (eat("FUNCTION")) out.model.function = true;
      else if (!(dialectRoutineTraits(lexed.dialect).isSqlServerEngine && eat("PROC"))) need("PROCEDURE");
      if (!out.model.function && lexed.options.extension == SqlExtension::HighGo &&
          !lexed.options.postgresAtLeast(11))
        failAt(tokens[at - 1].range, "this HighGo compatibility version does not support CREATE PROCEDURE in PostgreSQL syntax",
               DiagnosticCode::UnsupportedVersion);
      const auto rtIfNotExists = dialectRoutineTraits({lexed.dialect, lexed.options.extension});
      if (rtIfNotExists.supportsCreateIfNotExists) {
        const auto status = rtIfNotExists.supportsOracleExistenceGuard ?
            featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleExistenceGuard) : FeatureStatus::Available;
        const bool plainOrDamengCreate = out.model.action == RoutineDefinitionAction::Create || dameng();
        if (plainOrDamengCreate && status == FeatureStatus::Available)
          completionKeywords({"IF NOT EXISTS"});
        if (is("IF")) {
          if (status == FeatureStatus::RequiresNewerVersion)
            fail("routine IF NOT EXISTS requires Oracle 19.28 or 23 and later", DiagnosticCode::UnsupportedVersion);
          if (status == FeatureStatus::Unavailable)
            fail("routine IF NOT EXISTS is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
          if (!plainOrDamengCreate)
            fail("routine IF NOT EXISTS requires plain CREATE", DiagnosticCode::InvalidQueryShape);
          routineIfNotExists();
        }
      }
      out.model.name = qualified();
      const bool offerEncryption = dameng() && atCompletionSite();
      if (dameng()) damengEncryption();
      if (dameng() && out.model.function) {
        if (atCompletionSite()) {
          if (out.model.damengEncryption) completionKeywords({"FOR CALCULATE", "RETURN"});
          else completionKeywords({"WITH ENCRYPTION", "FOR CALCULATE", "RETURN"});
        }
        if (is("FOR")) {
          const auto start = take().range.begin;
          completionKeywords({"CALCULATE"});
          need("CALCULATE");
          out.model.damengCalculate = SourceRange{start, tokens[at - 1].range.end};
        }
      }
      enter();
      out.model.scopes[scope].label = out.model.name.back();
      parameters(out.model.parameters);
      if (out.model.function) {
        if (routineTraits().supportsPostgresSingularReturn) {
          completionKeywords({"RETURNS", "RETURN"});
          if (!eat("RETURN")) need("RETURNS");
        } else {
          need(dialectRoutineTraits(lexed.dialect).isOracleEngine || mariaOracle() ? "RETURN" : "RETURNS");
        }
        if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine) completionKeywords({"TABLE"});
        if (dialectRoutineTraits(lexed.dialect).isPostgresEngine) postgresResult();
        else if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && eat("TABLE")) {
          out.model.sqlServerInlineTable = true;
          out.model.result.origin = tokens[at - 1].range;
        } else out.model.result = type(out.model.resultTypeSource, TypeUse::Signature, nullptr, nullptr, true, &out.model.mariaDbRowResult);
        const auto &result = out.model.result;
        const bool triggerType = dialectRoutineTraits(lexed.dialect).isPostgresEngine && !out.model.postgresSetReturning &&
            !result.arrayDimensions && result.anchor == TypeAnchor::None &&
            (result.name.size() == 1 || (result.name.size() == 2 && result.name.front() == "pg_catalog"));
        out.model.postgresTrigger = triggerType && result.name.back() == "trigger";
        out.model.postgresEventTrigger = triggerType && result.name.back() == "event_trigger";
        if (out.model.postgresEventTrigger && !out.model.parameters.empty())
          recordDiagnostic(out, lexed.options.limits.diagnostics,
              {DiagnosticCode::InvalidQueryShape, result.origin, "a PostgreSQL event trigger function takes no arguments"});
        if (out.model.postgresTrigger) {
          if (!out.model.parameters.empty())
            recordDiagnostic(out, lexed.options.limits.diagnostics,
                {DiagnosticCode::InvalidQueryShape, result.origin,
                 "a PostgreSQL trigger function takes no formal arguments; use TG_ARGV"});
        }
      }
      if (!dialectRoutineTraits(lexed.dialect).isSqlServerEngine) attributes(offerEncryption);
      if (out.model.sqlServerInlineTable) { headerGuard.reset(); sqlServerInlineBody(); }
      else if (dialectRoutineTraits(lexed.dialect).isPostgresEngine) { headerGuard.reset(); postgresRoutine(); }
      else {
        bool oracleHeader = false;
        if (dialectRoutineTraits(lexed.dialect).isOracleEngine || mariaOracle()) {
          if (!eat("AS") && !eat("IS")) fail("expected AS or IS before SQL procedural declarations");
          oracleHeader = !is("BEGIN") && (!is("<") || mariaOracle());
        } else if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine) {
          const bool withOptions = sqlServerModuleOptions();
          if (withOptions) completionKeywords({"AS"});
          else if (atCompletionSite() && !completionSite->sqlServerNeedsReadOnly)
            completionSite->keywords.insert(completionSite->keywords.end(), {"WITH", "AS"});
          if (!out.model.function || !is("BEGIN")) need("AS");
        }
        headerGuard.reset();
        // A T-SQL procedure may use an unwrapped statement list. Its
        // scope extends to the client batch boundary supplied by the caller.
        const bool bareProcedure = dialectRoutineTraits(lexed.dialect).isSqlServerEngine && !out.model.function && !is("BEGIN");
        if (bareProcedure || (mysql(lexed.dialect) && !mariaOracle() && !is("BEGIN") && !mysqlBlockLabelAhead()) ||
            (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("BEGIN") && is("TRY", 1))) {
          const auto bodyScope = enter();
          ProceduralAstNode body;
          body.kind = ProceduralKind::Block;
          body.scope = bodyScope;
          body.origin.begin = token().range.begin;
          if (bareProcedure) {
            body.children = list({});
            if (body.children.empty()) fail("expected a statement in SQL Server procedure");
          } else {
            body.children.push_back(statement());
          }
          body.origin.end = tokens[at - 1].range.end;
          leave();
          out.model.rootBody = node(std::move(body));
        } else
          out.model.rootBody = block(oracleHeader,
              dialectRoutineTraits(lexed.dialect).isOracleEngine || mariaOracle() ? std::string_view(out.model.name.back()) : std::string_view{});
      }
      const bool terminated = eat(";");
      out.model.origin = {0, at ? tokens[at - 1].range.end : 0};
      if (terminated) recordGaussSeparator();
      leave();
    } catch (const Failure &) {
    } catch (const CompilationAborted &) {
      out.diagnostics.insert(out.diagnostics.end(), lexed.diagnostics.begin(),
                             lexed.diagnostics.end());
    } catch (const std::exception &e) {
      out.diagnostics.push_back({DiagnosticCode::InvalidQueryShape, token().range, e.what()});
    }
    return finish();
  }

} // namespace quesail::sql::compiler::routine_detail

namespace quesail::sql::compiler {
using namespace routine_detail;
bool isRoutineStart(Dialect dialect, const std::vector<Token> &tokens, std::size_t index) {
  return isRoutineStart(DialectProfile{dialect}, tokens, index);
}
bool isRoutineStart(Dialect dialect, const std::vector<Token> &tokens, std::size_t index,
                    const LanguageOptions &options) {
  // GaussDB can use the base PostgreSQL extension with a connection capability.
  if (options.extension == SqlExtension::None && options.supportsGaussProcedures(dialect) &&
      postgresAnonymousStart(tokens, index)) return true;
  return isRoutineStart({dialect, options.extension}, tokens, index, options.postgresPackages);
}
bool isRoutineStart(DialectProfile profile, const std::vector<Token> &tokens, std::size_t index,
                    bool postgresPackages) {
  if (hasFeatureGrammar(profile, SqlFeature::DuckDbMacros) || dialectRoutineTraits(profile).usesDialectDdlFunctions) return false;
  const auto dialect = profile.dialect;
  const auto keyword = [&](std::size_t i, std::string_view word) {
    return i < tokens.size() && tokens[i].kind == TokenKind::Word &&
           asciiUpper(tokens[i].value) == word;
  };
  const auto rt = dialectRoutineTraits(profile);
  if (rt.isPostgresEngine && keyword(index, "DO")) return true;
  if (rt.supportsPostgresAnonymousBlock && postgresAnonymousStart(tokens, index)) return true;
  if (rt.supportsFirebirdExecuteBlock && keyword(index, "EXECUTE")) return keyword(index + 1, "BLOCK");
  if (profile.extension == SqlExtension::MariaDbOracle) {
    if (keyword(index, "DECLARE")) return true;
    if (keyword(index, "BEGIN") && index + 1 < tokens.size() &&
        tokens[index + 1].kind != TokenKind::End && tokens[index + 1].value != ";" &&
        !keyword(index + 1, "WORK")) return true;
  }
  if (rt.isOracleEngine) {
    if (keyword(index, "BEGIN") || keyword(index, "DECLARE")) return true;
    const auto symbol = [&](std::size_t i, std::string_view spelling) {
      return i < tokens.size() && tokens[i].kind == TokenKind::Symbol &&
             tokens[i].value == spelling;
    };
    if (symbol(index, "<") && symbol(index + 1, "<") &&
        symbol(index + 3, ">") && symbol(index + 4, ">") &&
        (keyword(index + 5, "BEGIN") || keyword(index + 5, "DECLARE")))
      return true;
  }
  const bool tsql = rt.isSqlServerEngine;
  const bool firebird = rt.isFirebirdEngine;
  const bool alteringEvent = mysqlEventDialect(dialect) && keyword(index, "ALTER");
  if (keyword(index, "CREATE")) {
    ++index;
    if (keyword(index, "OR")) {
      if (!keyword(index + 1, tsql || firebird ? "ALTER" : "REPLACE"))
        return false;
      index += 2;
    }
  } else if (((tsql || firebird) && keyword(index, "ALTER")) ||
             (firebird && keyword(index, "RECREATE")) || alteringEvent) {
    ++index;
  } else {
    return false;
  }
  if (mysql(dialect) && mysqlLoadableFunctionAhead(tokens,index)) return false;
  if (mysql(dialect) && keyword(index,"DEFINER")) {
    const auto symbol=[&](std::size_t i,std::string_view value) {
      return i<tokens.size() && tokens[i].kind==TokenKind::Symbol && tokens[i].value==value;
    };
    const auto accountPart=[&](std::size_t i) {
      return i<tokens.size() && (tokens[i].kind==TokenKind::Word ||
          tokens[i].kind==TokenKind::Identifier || tokens[i].kind==TokenKind::String);
    };
    if (!symbol(++index,"=") || !accountPart(++index)) return false;
    if (keyword(index,"CURRENT_USER") || (profile.extension == SqlExtension::MariaDbOracle && keyword(index,"CURRENT_ROLE"))) {
      ++index;
      if (symbol(index,"(") && symbol(index+1,")")) index+=2;
    } else {
      ++index;
      if (symbol(index,"@")) {
        if (!accountPart(++index)) return false;
        ++index;
      }
    }
  }
  if (!mysql(dialect) && supportsOracleCompatPackage(profile, postgresPackages)) {
    const auto package = index + (profile.extension != SqlExtension::EdbAdvancedServer &&
                                  (keyword(index, "EDITIONABLE") || keyword(index, "NONEDITIONABLE")) ? 1 : 0);
    if (keyword(package, "PACKAGE") && keyword(package + 1, "BODY")) return true;
  }
  if (profile.extension == SqlExtension::MariaDbOracle && keyword(index, "PACKAGE") && keyword(index + 1, "BODY"))
    return true;
  if (mysqlEventDialect(dialect) && keyword(index, "EVENT")) return true;
  if (alteringEvent) return false;
  if (rt.isOracleEngine) {
    const auto trigger = index + (keyword(index, "EDITIONABLE") || keyword(index, "NONEDITIONABLE") ? 1 : 0);
    if (keyword(trigger, "TRIGGER")) return true;
  }
  if (mysqlEventDialect(dialect) && mySqlTriggerExtensionSupported(profile.extension) && keyword(index, "TRIGGER"))
    return true;
  return keyword(index, "FUNCTION") || keyword(index, "PROCEDURE") ||
         ((firebird || tsql) && keyword(index, "TRIGGER")) ||
         (tsql && keyword(index, "PROC"));
}
std::optional<std::size_t> mysqlRoutineDefinitionEnd(std::string_view source) {
  LanguageOptions options;
  if (source.size() > options.limits.sourceBytes) return {};
  const auto routine = RoutineParser(referenceEngineDialect(CoreReferenceEngine::MySql), std::string(source), options).parse();
  if (!routine.diagnostics.empty() || !routine.model.rootBody || !routine.model.origin.end ||
      routine.model.origin.end > source.size()) return {};
  return routine.model.origin.end;
}

RoutineCompilation parseRoutineForCompletion(Dialect dialect, std::string source,
                                             LanguageOptions options, RoutineCompletionSite *site, bool sqlServerBatch,
                                             const CatalogSnapshot *catalog, const NameResolutionContext *resolution) {
  if (source.size() > options.limits.sourceBytes) {
    RoutineCompilation result;
    result.diagnostics.push_back({DiagnosticCode::ResourceLimit, {}, "routine source limit exceeded"});
    return result;
  }
  if (const auto diagnostic = unavailableRoutine(dialect, options, source.size())) {
    RoutineCompilation result;
    result.diagnostics.push_back(*diagnostic);
    return result;
  }
  return RoutineParser(dialect, std::move(source), std::move(options), true, site, catalog, resolution).parse(sqlServerBatch);
}
RoutineCompilation compileRoutineForCompletion(Dialect dialect, std::string source, LanguageOptions options,
                                              const CatalogSnapshot *catalog, NameResolutionContext names,
                                              std::size_t cursor, RoutineCompletionSite *site, NameCompletionProbe *probe,
                                              bool sqlServerBatch) {
  auto result = parseRoutineForCompletion(dialect, source, options, site, sqlServerBatch, catalog, &names);
  lower(result, source, options, catalog, std::move(names), cursor, probe, site);
  return result;
}
} // namespace quesail::sql::compiler
