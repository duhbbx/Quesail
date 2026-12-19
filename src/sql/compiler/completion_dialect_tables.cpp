#include "completion_internal.hpp"
#include "quesail/sql/compiler/completion_dialect_tables.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"

namespace quesail::sql::compiler {

std::vector<DialectCapabilityKeyword> dialectCapabilityKeywords(DialectProfile profile) {
  const DialectSpec &spec = dialectSpecFor(profile);
  std::vector<DialectCapabilityKeyword> out;
  if (spec.supportsReturning) out.push_back({"RETURNING", "return modified rows", 132});
  if (spec.supportsIlike) out.push_back({"ILIKE", "case-insensitive pattern match", 128});
  if (spec.supportsQualify) out.push_back({"QUALIFY", "filter window expression results", 130});
  if (spec.supportsDistinctOn) out.push_back({"DISTINCT ON", "deduplicate rows by leading expressions", 126});
  if (spec.supportsLateral) out.push_back({"LATERAL", "correlated derived table or set function", 124});
  if (spec.supportsFullOuterJoin) out.push_back({"FULL OUTER JOIN", "retain unmatched rows from both sides", 122});
  if (!spec.exceptKeyword.empty()) out.push_back({spec.exceptKeyword, "set difference operator", 120});
  return out;
}

int scoreExpectedTypeCompatibility(ValueType expectedCat,
                                   TypeFamily expectedFam,
                                   ValueType candCat,
                                   TypeFamily candFam,
                                   bool emptyPrefix) {
  const auto isNumericFam = [](TypeFamily f) {
    return f == TypeFamily::Integer || f == TypeFamily::Numeric ||
           f == TypeFamily::Decimal || f == TypeFamily::Floating;
  };
  const auto isNumericCat = [](ValueType c) {
    return c == ValueType::Integer || c == ValueType::Decimal;
  };
  const auto isTemporalFam = [](TypeFamily f) {
    return f == TypeFamily::Date || f == TypeFamily::Timestamp;
  };
  if (expectedFam != TypeFamily::Unknown && expectedFam != TypeFamily::Null &&
      candFam != TypeFamily::Unknown && candFam != TypeFamily::Null) {
    if (expectedFam == candFam) return emptyPrefix ? 18 : 8;
    if (isNumericFam(expectedFam) && isNumericFam(candFam)) return emptyPrefix ? 10 : 5;
    if (isTemporalFam(expectedFam) && isTemporalFam(candFam)) return emptyPrefix ? 8 : 4;
  }
  if (expectedCat != ValueType::Unknown && expectedCat != ValueType::Null &&
      candCat != ValueType::Unknown && candCat != ValueType::Null) {
    if (expectedCat == candCat) return emptyPrefix ? 16 : 7;
    if (isNumericCat(expectedCat) && isNumericCat(candCat)) return emptyPrefix ? 10 : 5;
  }
  return 0;
}

std::string quoteWithDialectSpec(DialectProfile profile, std::string_view ident) {
  return dialectSpecFor(profile).quoteIdentifier(ident);
}

} // namespace quesail::sql::compiler

namespace quesail::sql::compiler::completion_detail {

void Completer::projectionSnippet() {
    if (!options.snippets || expect != Expect::Expression || !prefix.empty() || quotedPrefix ||
        parameterPrefix || !result.metadataFresh || !cursorQuery ||
        cursorQuery->kind != StatementKind::Select || !projectionStart(before.size()) ||
        (qualifier.empty() && cursorQuery->tables.size() != 1)) return;
    const auto next = nextCompletionToken();
    if (next == tokens.end() || !projectionEnd(*next)) return;
    if (!projectionStar && !projectionMarker()) return;
    const bool expandStar = result.replacement.end != result.replacement.begin;
    if (expandStar && (result.replacement.end != result.replacement.begin + 1 ||
                       source[result.replacement.begin] != '*')) return;
    // Check the actual query block, before the candidate list deduplicates
    // aliases. A duplicate alias must not expand whichever source came first.
    const ModelTable *target = nullptr;
    std::string owner;
    for (const auto &relation : cursorQuery->tables) {
      stop();
      const auto &alias = relation.alias.empty() && !relation.name.empty() ? relation.name.back() : relation.alias;
      if (qualifier.size() == 1 && relationKey(alias) != relationKey(qualifier.front())) continue;
      if (qualifier.size() > 1 && !matchesTablePath(relation, alias, qualifier, qualifier.size())) continue;
      if (target || relation.pseudo || relation.rowVersion) return;
      target = &relation;
      owner = alias;
    }
    if (!target) return;
    const auto &table = target->definition;
    if (!table || !table->complete || !table->arityKnown || table->columns.size() > options.maxCatalogEntries) return;
    std::string separator = ", ";
    std::string aliasPrefix;
    if (qualifier.empty() && options.qualifyColumnsWithAlias && !target->alias.empty() &&
        !target->inferredFunctionAlias && !cursorQuery->mySqlQueryGroup)
      aliasPrefix = spelling(target->alias) + ".";
    if (!qualifier.empty()) {
      // Copy only identifier tokens. Leave comments, including line breaks
      // between a namespace and its table, at the original location.
      if (before.size() < 2 * qualifier.size()) return;
      for (auto i = before.size() - 2 * qualifier.size(); i < before.size(); i += 2) {
        if (!ident(before[i]) || !isSymbol(before[i + 1], ".")) return;
        const auto range = before[i].range;
        separator.append(source, range.begin, range.end - range.begin);
        separator += '.';
        if (separator.size() > 64 * 1024) return;
      }
    }
    std::set<std::string> seen;
    std::string list;
    for (const auto &column : table->columns) {
      stop();
      if (column.hidden) continue;
      if (column.name.empty() || !seen.insert(columnKey(column.name)).second) return;
      if (!list.empty()) list += separator;
      list += aliasPrefix;
      list += spelling(column.name);
      if (list.size() > 64 * 1024) return;
    }
    if (!list.empty())
      add("展开全部字段", list, owner + " · " + std::to_string(seen.size()) + " columns",
          CompletionKind::Snippet, expandStar ? 165 : 140);
  }

void Completer::groupingSnippet() {
    if (!options.snippets || expect != Expect::Expression || !cursorQuery ||
        cursorQuery->kind != StatementKind::Select || cursorQuery->groupBy.size() != 1 ||
        !cursorQuery->groupingSets.empty() || cursorQuery->groupByAll ||
        cursorQuery->projections.size() > options.maxCatalogEntries ||
        !prefix.empty() || quotedPrefix || parameterPrefix || !qualifier.empty() ||
        result.replacement.begin != result.replacement.end || before.size() < 2 ||
        !wordAt(before, before.size() - 2, "GROUP") || !wordAt(before, before.size() - 1, "BY"))
      return;
    const auto &query = *cursorQuery;
    const auto &slot = query.expressions.at(query.groupBy.front());
    if (slot.kind != ExprKind::Name || slot.name.size() != 1 ||
        slot.name.front() != canonicalIdentifier(dialect, marker, false)) return;

    // Use input columns, not output aliases or ordinals. All keys must be
    // known in this SELECT, without guessing how to group a computed value.
    std::set<std::pair<std::size_t, std::size_t>> seen;
    std::string list;
    for (const auto &projection : query.projections) {
      stop();
      const auto &expr = query.expressions.at(projection.expression);
      if (expr.extraOrEmpty().window || projection.sqlServerAssignment) return;
      if (callKind(expr, dialect) == RoutineKind::Aggregate) continue;
      if (expr.kind != ExprKind::Name || expr.name.empty() || expr.localSymbol ||
          expr.outputColumn || expr.extraOrEmpty().rowBinding || !expr.binding || expr.binding->scope != query.id) return;
      if (!seen.emplace(expr.binding->table, expr.binding->column).second) continue;
      if (!list.empty()) list += ", ";
      for (std::size_t i = 0; i < expr.name.size(); ++i) {
        if (i) list += '.';
        list += spelling(expr.name[i], i < expr.nameQuoted.size() && expr.nameQuoted[i]);
      }
      if (list.size() > 64 * 1024) return;
    }
    if (seen.size() > 1)
      add("按所选字段分组", list, std::to_string(seen.size()) + " 个分组字段", CompletionKind::Snippet, 155);
  }

void Completer::postgresDistanceSnippet() {
    if (distanceKind == PostgresVectorKind::None || !distanceWidth || !prefix.empty() ||
        result.replacement.begin != result.replacement.end || expect != Expect::Expression) return;
    const auto size = *distanceWidth;
    if (!size) return;
    if (distanceKind == PostgresVectorKind::Sparse) {
      const auto value = "'{1:1}/" + std::to_string(size) + "'";
      add("sparsevec literal", value, "matching sparse vector dimension", CompletionKind::Snippet, 152, 2, 3);
    } else if (distanceKind == PostgresVectorKind::Bit && size <= 64) {
      const auto value = "B'1" + std::string(size - 1, '0') + "'";
      add("bit string", value, "matching bit width", CompletionKind::Snippet, 152, 2, size);
    } else if (distanceKind != PostgresVectorKind::Bit && size <= 16) {
      // A large embedding would obscure the editor. Offer only compact
      // literals and leave normal column and parameter completion active.
      std::string value = "'[1";
      for (std::uint64_t i = 1; i < size; ++i) value += ",0";
      value += "]'";
      add(distanceKind == PostgresVectorKind::Half ? "halfvec literal" : "vector literal",
          value, "matching vector dimension", CompletionKind::Snippet, 152, 2, value.size() - 4);
    }
  }

void Completer::snippets() {
    projectionSnippet();
    groupingSnippet();
    if (!options.snippets || quotedPrefix || parameterPrefix ||
        !qualifier.empty())
      return;
    postgresDistanceSnippet();
    if (expect == Expect::Expression && !before.empty()) {
      for (std::size_t idx = before.size(); idx > 0; --idx) {
        if (before[idx - 1].kind == TokenKind::Comment) continue;
        if (before[idx - 1].kind == TokenKind::Word) {
          const auto kw = fold(before[idx - 1].value);
          if (kw == "LIKE" || kw == "ILIKE") {
            const auto next = nextCompletionToken();
            const bool literalFollows = next != tokens.end() &&
                (next->kind == TokenKind::String || next->kind == TokenKind::BinaryLiteral);
            if (!literalFollows) {
              const char q = (dialect == Dialect::Access || dialect == Dialect::CouchbaseSql) ? '"' : '\'';
              const std::string tpl = std::string(1, q) + "%%" + q;
              add(tpl, tpl, "LIKE pattern wildcard", CompletionKind::Snippet, 168, 2);
            }
          }
        }
        break;
      }
    }
    // Expand the exact abbreviation at a statement boundary only. Never
    // replace the remainder of a longer identifier or an existing SQL clause.
    if (expect == Expect::Statement && !routineHeader && !prefix.empty() &&
        cursor == result.replacement.end) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";")) {
        result.statementAbbreviation = before.empty() && !options.columnListOnly &&
            !base && !followingClause && result.replacement.begin < cursor;
        if (fold(prefix) == "SF")
          add("SELECT * FROM", "SELECT * FROM table_name", "sf · select all columns",
              CompletionKind::Snippet, 170, 14, 10, result.replacement, "sf");
      }
    }
    if (expect == Expect::Expression &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachHistoricalRead) &&
          before.size() >= 4 && wordAt(before, before.size() - 4, "AS") &&
          wordAt(before, before.size() - 3, "OF") && wordAt(before, before.size() - 2, "SYSTEM") &&
          wordAt(before, before.size() - 1, "TIME")) {
      add("follower_read_timestamp", "follower_read_timestamp()", "exact staleness follower read",
          CompletionKind::Function, 154);
      if (!cockroachTransactionTimestampSite()) {
        add("with_min_timestamp", "with_min_timestamp()", "bounded staleness starting at this timestamp",
            CompletionKind::Function, 153, 19);
        add("with_max_staleness", "with_max_staleness()", "bounded staleness up to this interval",
            CompletionKind::Function, 153, 19);
      }
    }
    if (expect == Expect::Expression && prefix.empty() && !before.empty()) {
      if (before.back().kind == TokenKind::Symbol &&
          hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresJsonOperators)) {
        const auto &spelling = before.back().value;
        if (const auto op = postgresJsonOperator(spelling)) {
          switch (op->right) {
          case PostgresOperatorOperand::KeyOrIndex:
            add("JSON array index", "0", "choose a zero-based array element", CompletionKind::Snippet, 149, 0, 1);
            [[fallthrough]];
          case PostgresOperatorOperand::Key:
            add("JSON key", "''", "choose a JSON object key", CompletionKind::Snippet, 150, 1);
            break;
          case PostgresOperatorOperand::Keys:
            if (spelling != "#-" || hasFeatureGrammar({dialect, options.language.extension},
                                                       SqlFeature::PostgresJsonMutationOperators))
              add("ARRAY of keys", "ARRAY['']", "supply JSON keys or path elements", CompletionKind::Snippet, 150, 7);
            break;
          case PostgresOperatorOperand::JsonPath:
            if (featureStatus(dialect, options.language, SqlFeature::PostgresJsonPathOperators) == FeatureStatus::Available &&
                (spelling == "@?" || (before.size() >= 4 && wordAt(before, before.size() - 2, "JSONB") &&
                                      isSymbol(before[before.size() - 3], "::"))))
              add("JSON path", "'$'", "supply a PostgreSQL JSON path", CompletionKind::Snippet, 150, 2);
            break;
          case PostgresOperatorOperand::Json:
            break; // The same operator can expect an array, range or other native type.
          }
        }
      }
      const auto word = [&](std::size_t previous) -> std::string {
        if (previous >= before.size()) return {};
        const auto &token = before[before.size()-1-previous];
        return token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      };
      const auto last = word(0);
      if (last == "SELECT" ||
          ((last == "ALL" || last == "DISTINCT") && word(1) == "SELECT")) {
        const auto next = std::find_if(tokens.begin(), tokens.end(),
            [&](const Token &token) {
              return token.range.begin >= cursor && token.kind != TokenKind::Comment &&
                     token.kind != TokenKind::End;
            });
        if (next == tokens.end() || next->value == ")" || next->value == ";")
          add("* FROM", "* FROM table_name", "complete the projection and relation",
              CompletionKind::Snippet, 160, 7, 10);
        add("*", "*", "all columns", CompletionKind::Snippet, 150);
      }
    }
    if(expect==Expect::Expression && (mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)) {
      add("EXTRACT template","EXTRACT(YEAR FROM DATE '2000-01-01')","temporal field extraction",CompletionKind::Snippet,80,24,10);
      if(!mysql(dialect))add("INTERVAL literal","INTERVAL '1' DAY","typed interval literal",CompletionKind::Snippet,80,10,1);
      else add("DATE_ADD template","DATE_ADD(CURRENT_DATE, INTERVAL 1 DAY)","date arithmetic",CompletionKind::Snippet,80,32,1);
      for(const auto &entry:std::vector<std::pair<std::string,std::string>>{{"DATE","2000-01-01"},{"TIME","12:00:00"},{"TIMESTAMP","2000-01-01 12:00:00"}}) {
        if (dialect == Dialect::Oracle && entry.first == "TIME" && options.language.extension != SqlExtension::Dameng) continue;
        if (options.language.extension == SqlExtension::Dameng && entry.first == "TIMESTAMP")
          add("DATETIME literal", "DATETIME '" + entry.second + "'", "typed temporal literal",
              CompletionKind::Snippet, 80, 10, entry.second.size());
        add(entry.first+" literal",entry.first+" '"+entry.second+"'","typed temporal literal",CompletionKind::Snippet,80,entry.first.size()+2,entry.second.size());
      }
    }
    const bool root = before.empty() || isSymbol(before.back(), ";");
    const bool afterCreate = !before.empty() && wordAt(before, before.size() - 1, "CREATE");
    if (!root && !afterCreate && expect != Expect::CreateObject && !sqlServerReplacementHeader) return;
    // A template must not consume OR ALTER / OR REPLACE, comments or an
    // existing declaration to the right of the cursor. Keep the traditional
    // replacement range for a plain CREATE followed only by whitespace.
    bool replaceCreate = false;
    bool terminated = false;
    if (!root) {
      const auto next = nextCompletionToken();
      terminated = next != tokens.end() && isSymbol(*next, ";");
      if (next != tokens.end() && next->kind != TokenKind::End && !terminated) return;
      if (afterCreate && before.back().range.end <= result.replacement.begin) {
        const auto gap = std::string_view(source).substr(before.back().range.end,
            result.replacement.begin - before.back().range.end);
        replaceCreate = gap.find_first_not_of(" \t\r\n") == std::string_view::npos;
      }
    }
    const auto range = replaceCreate ? SourceRange{before.back().range.begin, result.replacement.end}
                                     : result.replacement;
    const std::string heading = root || replaceCreate ? "CREATE " : "";
    auto item = [&](const std::string &kind, std::string body) {
      if (sqlServerReplacementHeader && kind != "VIEW" && kind != "FUNCTION" &&
          kind != "PROCEDURE" && kind != "TRIGGER") return;
      if (terminated && !body.empty() && body.back() == ';') body.pop_back();
      const auto name = body.find("object_name");
      add((root ? "CREATE " : "") + kind, heading + body,
          "object definition template", CompletionKind::Snippet, 100, heading.size() + name,
          std::string("object_name").size(), range);
    };
    item("TABLE",
         dialect == Dialect::Oracle
             ? "TABLE object_name (\n  id NUMBER(10, 0) PRIMARY KEY\n);"
             : "TABLE object_name (\n  id INTEGER PRIMARY KEY\n);");
    item("VIEW", "VIEW object_name AS\nSELECT column_name\nFROM table_name;");
    item("INDEX","INDEX object_name ON table_name (column_name);");
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::DuckDbMacros)) {
      item("MACRO", "MACRO object_name (p_value) AS p_value;");
      item("FUNCTION", "FUNCTION object_name (p_value) AS p_value;");
    }
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)
      item("SEQUENCE","SEQUENCE object_name START WITH 1 INCREMENT BY 1;");
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)
      item("MATERIALIZED VIEW","MATERIALIZED VIEW object_name AS\nSELECT column_name\nFROM table_name;");
    if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)
      item("DATABASE","DATABASE object_name;");
    if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)
      item("SCHEMA","SCHEMA object_name;");

    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseTableGroup)) {
      const bool sharding = featureStatus(dialect, options.language,
          SqlFeature::OceanBaseTableGroupSharding) == FeatureStatus::Available;
      item("TABLEGROUP", sharding ? "TABLEGROUP object_name SHARDING = 'NONE';"
                                 : "TABLEGROUP object_name;");
    }
    const bool routineBodies = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody);
    if (dialect == Dialect::PostgreSQL && routineBodies) {
      item("FUNCTION",
           "FUNCTION object_name(p_value INTEGER) RETURNS INTEGER\nLANGUAGE "
           "plpgsql AS $body$\nBEGIN\n  RETURN p_value;\nEND;\n$body$;");
      if (options.language.supportsGaussProcedures(dialect))
        item("PROCEDURE", "PROCEDURE object_name()\nAS\nDECLARE\nBEGIN\n  NULL;\nEND;\n/");
      else
        item("PROCEDURE", "PROCEDURE object_name(IN p_value INTEGER)\nLANGUAGE "
                          "plpgsql AS $body$\nBEGIN\n  NULL;\nEND;\n$body$;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW EXECUTE FUNCTION trigger_function();");
    } else if (mysql(dialect) && routineBodies) {
      item("FUNCTION", "FUNCTION object_name(p_value INTEGER) RETURNS "
                       "INTEGER\nDETERMINISTIC\nRETURN p_value;");
      item("PROCEDURE",
           "PROCEDURE object_name(IN p_value INTEGER)\nSELECT p_value;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW SET NEW.column_name = NEW.column_name;");
    } else if (dialect == Dialect::Oracle) {
      item("FUNCTION", "FUNCTION object_name(p_value NUMBER) RETURN "
                       "NUMBER\nAS\nBEGIN\n  RETURN p_value;\nEND;");
      item(
          "PROCEDURE",
          "PROCEDURE object_name(p_value IN NUMBER)\nAS\nBEGIN\n  NULL;\nEND;");
      item("TRIGGER", "TRIGGER object_name BEFORE INSERT ON table_name\nFOR "
                      "EACH ROW\nBEGIN\n  NULL;\nEND;");
    } else if (dialect == Dialect::SQLServer) {
      item("FUNCTION", "FUNCTION object_name(@p_value INTEGER) RETURNS "
                       "INTEGER\nAS\nBEGIN\n  RETURN @p_value;\nEND;");
      item("PROCEDURE", "PROCEDURE object_name @p_value INTEGER\nAS\nBEGIN\n  "
                        "SET NOCOUNT ON;\nEND;");
      item("TRIGGER", "TRIGGER object_name ON dbo.table_name AFTER "
                      "INSERT\nAS\nBEGIN\n  SET NOCOUNT ON;\nEND;");
    } else if (dialect == Dialect::Firebird) {
      item("FUNCTION", "FUNCTION object_name(p_value INTEGER) RETURNS INTEGER\nAS\nBEGIN\n  RETURN p_value;\nEND");
      item("PROCEDURE", "PROCEDURE object_name(p_value INTEGER)\nAS\nBEGIN\n  EXIT;\nEND");
    } else if (dialect == Dialect::SQLite)
      item("TRIGGER", "TRIGGER object_name AFTER INSERT ON table_name\nBEGIN\n "
                      " SELECT 1;\nEND;");
  }

} // namespace quesail::sql::compiler::completion_detail
