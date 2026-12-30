#include "completion_internal.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::completion_detail {

auto Completer::anchoredDeclarationGrammar() -> bool {
    if (routineSite.mariaDbAnchorType) {
      expect = Expect::Type;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        for (const auto *syntax : {"TYPE OF", "ROW TYPE OF"})
          add(syntax, syntax, "anchored declaration", CompletionKind::Keyword, 148);
        add("ROW", "ROW (field_name INT)", "declare record fields", CompletionKind::Snippet, 147, 5);
      }
      return true;
    }
    if (routineSite.mariaDbAnchorReference != TypeAnchor::None) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (parameterPrefix) return true;
      if (qualifier.size() <= 1) relations();
      if (routineSite.mariaDbAnchorReference == TypeAnchor::Type && catalog && !qualifier.empty()) {
        if (const auto table = catalog->findTable(names, qualifier))
          for (const auto &field : table->columns) {
            stop();
            add(field.name, spelling(field.name, quotedPrefix), "column type reference", CompletionKind::Column, 150);
          }
      }
      if (routineSite.anchorLocalAllowed && qualifier.empty()) variables();
      if (routineSite.anchorCursorAllowed && qualifier.empty()) cursorNames(false);
      return true;
    }
    if (routineSite.anchorSuffix) {
      expect = Expect::FixedKeywords;
      if (routineSite.anchorCanBeColumn) keywordChoices.push_back("TYPE");
      if (routineSite.anchorCanBeRow) keywordChoices.push_back("ROWTYPE");
      punctuationCompletion = true;
      return true;
    }
    if (!routineSite.declarationType) return false;
    expect = routineSite.oracleRefCursorReturn ? Expect::FixedKeywords : Expect::Type;
    if (!quotedPrefix && !parameterPrefix && qualifier.empty())
      for (const auto &word : routineSite.keywords)
        add(word, word, "declaration keyword", CompletionKind::Keyword, 150);
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer)) {
      punctuationCompletion = true;
      return true;
    }
    relations();
    const auto routineSummary = inspectRoutineSummary(routine);
    if ((dialectMatches(dialect, DialectCompletionTag::Oracle) || routineSummary.isEdbSpl) && !parameterPrefix) oracleLocalTypeNames();
    if (catalog && routineSummary.isEdbSpl && !parameterPrefix && !qualifier.empty() && qualifier.size() <= 2)
      for (const auto &type : catalog->findEdbPackageTypes(names, qualifier)) {
        stop();
        const bool record = type.kind == PackageDeclarationKind::RecordType;
        if (!routineSite.oracleRefCursorReturn || record)
          add(type.name, spelling(type.name, quotedPrefix), record ? "SPL package record type" : "SPL package REF CURSOR type",
              CompletionKind::Type, 151);
      }
    if (catalog && !qualifier.empty() && !routineSite.oracleRefCursorReturn) {
      const auto table = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym)
          ? ScriptContext::resolveOracleRelationIn(*catalog, names, qualifier).table
          : catalog->findTable(names, qualifier);
      if (table) {
        ColumnBudget budget(*this);
        for (const auto &field : table->columns) {
          if (!budget.visit()) break;
          if (budget.accept(field.name))
            add(field.name, spelling(field.name, quotedPrefix), "column type reference",
                CompletionKind::Column, 150);
        }
      }
    }
    if (routineSite.anchorLocalAllowed) variables();
    if (routineSite.anchorCursorAllowed) cursorNames(routineSite.oracleRefCursorReturn);
    return true;
  }

auto Completer::mysqlHandlerGrammar() -> bool {
    const auto kind = nameSite.kind;
    if (kind != NameCompletionKind::MySqlHandlerName && kind != NameCompletionKind::MySqlHandlerIndex)
      return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix) return true;
    if (kind == NameCompletionKind::MySqlHandlerName) {
      if (!nameSite.mysqlHandlerAliasOnly) objects(CatalogObjectKind::Table);
      if (declarations && qualifier.empty()) {
        const auto handlers = rankedNames(CompletionKind::Alias, [&](std::size_t count, const auto &matches) {
          return declarations->mysqlHandlers(count, matches);
        });
        for (const auto &handler : handlers) {
          stop();
          add(handler.alias, spelling(handler.alias, quotedPrefix),
              "open HANDLER for " + handler.table.back(), CompletionKind::Alias, 147);
        }
      }
      return true;
    }
    if (qualifier.empty()) {
      if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      if (declarations) {
        const auto active = declarations->mysqlHandler(nameSite.mysqlHandlerAlias);
        if (active && active->open) {
          std::set<std::string> offered;
          const auto offer = [&](const std::string &index) {
            if (offered.insert(key(index)).second)
              add(index, spelling(index, quotedPrefix || fold(index) == "PRIMARY" ||
                  fold(index) == "FIRST" || fold(index) == "NEXT"), "index on " + active->table.back(),
                  CompletionKind::Index, 144);
          };
          if (const auto table = catalog->findTable(names, active->table);
              table && table->primaryKeyKnown && !table->primaryKey.empty())
            offer("PRIMARY");
          const auto unseen = [&](const std::string &name) { return !offered.count(key(name)); };
          for (const auto &index : rankedTableObjects(active->table, CatalogObjectKind::Index, unseen)) {
            stop();
            offer(index);
          }
        }
      }
    }
    return true;
  }

auto Completer::postgresJsonPredicateGrammar() -> bool {
    using Site = PostgresJsonPredicateCompletion;
    const auto site = nameSite.postgresJsonPredicate;
    if (site == Site::None) return false;
    const bool acceptsKeyword = qualifier.empty() && !quotedPrefix && !parameterPrefix;
    if (site == Site::Operator) {
      if (acceptsKeyword)
        add("JSON", "JSON", "test JSON validity", CompletionKind::Keyword, 146);
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!acceptsKeyword) return true;
    const auto next = nextCompletionToken();
    const auto tail = next == tokens.end() ? std::string{} : fold(next->value);
    if (site == Site::Kind)
      keywordChoices = {"VALUE", "SCALAR", "ARRAY", "OBJECT"};
    if (site == Site::Kind || site == Site::Uniqueness) {
      if (tail == "UNIQUE") {
        keywordChoices.emplace_back("WITH");
        keywordChoices.emplace_back("WITHOUT");
      } else {
        keywordChoices.emplace_back("WITH UNIQUE KEYS");
        keywordChoices.emplace_back("WITHOUT UNIQUE KEYS");
      }
    }
    if (site == Site::UniqueKeyword)
      keywordChoices = {tail == "KEYS" ? "UNIQUE" : "UNIQUE KEYS"};
    if (site == Site::KeysKeyword && tail != "KEYS") keywordChoices = {"KEYS"};
    return true;
  }

auto Completer::postgresJsonGrammar() -> bool {
    using Site = PostgresJsonCompletion;
    const auto site = nameSite.postgresJson;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::ResultType || site == Site::TableColumnType) {
      expect = Expect::Type;
      if (site == Site::TableColumnType && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("FOR ORDINALITY", "FOR ORDINALITY", "position in the JSON row path", CompletionKind::Keyword, 140);
    } else if (site == Site::TableColumn) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        keywordChoices = std::move(nameSite.keywords);
        if (prefix.empty())
          add("JSON_TABLE column", "column_name integer PATH '$.field'", "JSON_TABLE column declaration",
              CompletionKind::Snippet, 139, 0);
      }
    } else if (site == Site::TablePath) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        keywordChoices = std::move(nameSite.keywords);
        if (prefix.empty()) add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 140, 2);
      }
    } else if (site == Site::Path) {
      expect = Expect::Expression;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 140, 2);
    } else if (site == Site::Fallback) {
      if (!parameterPrefix) {
        expect = Expect::FixedKeywords;
        functions();
        if (qualifier.empty() && !quotedPrefix) keywordChoices = {"NULL", "TRUE", "FALSE"};
      }
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      keywordChoices = std::move(nameSite.keywords);
    }
    return true;
  }

auto Completer::sqlServerMethodGrammar() -> bool {
    const auto owner = nameSite.sqlServerStaticMethod ? nameSite.sqlServerStaticMethod : sqlServerInstanceMethod;
    if (!nameSite.sqlServerXmlWriteMethod &&
        (!owner || (nameSite.sqlServerXmlRowMethod && *owner != SqlServerMethodOwner::Xml))) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const bool existingCall = openingParenthesisFollows();
    if (nameSite.sqlServerXmlWriteMethod) {
      if (owner == SqlServerMethodOwner::Xml) {
        const auto member = spelling("modify", quotedPrefix);
        const auto insertion = existingCall ? member : member + "('')";
        add("modify", insertion, "xml · update nodes with an XML DML string", CompletionKind::Function, 156,
            existingCall ? insertion.size() : member.size() + 2);
      }
      return true;
    }
    if (nameSite.sqlServerXmlRowMethod) {
      const auto member = spelling("nodes", quotedPrefix);
      const auto insertion = existingCall ? member : member + "('')";
      add("nodes", insertion, "xml · row source, requires table and column aliases", CompletionKind::Function, 156,
          existingCall ? insertion.size() : member.size() + 2);
      return true;
    }
    for (const auto &method : sqlServerTypeMethods) {
      if (method.owner != *owner || method.staticMethod != bool(nameSite.sqlServerStaticMethod)) continue;
      const std::string label(method.name);
      const auto member = spelling(label, quotedPrefix);
      const auto insertion = existingCall ? member : member + "()";
      add(label, insertion, std::string(sqlServerMethodOwnerName(*owner)) + " · " +
          std::string(sqlServerMethodResultName(method.result)), CompletionKind::Function, 156,
          existingCall || !method.arity ? insertion.size() : member.size() + 1);
    }
    return true;
  }

auto Completer::sqlServerTriggerGrammar() -> bool {
    const auto triggerSummary = inspectRoutineSummary(routine);
    if (!sqlServerTriggerBody() || !triggerSummary.hasSqlServerTriggerEvents) return false;
    const auto n = before.size();
    // An incomplete IF can fail before the embedded expression probe runs.
    // Only recover the immediate argument of an unqualified, unquoted call.
    const bool open = n >= 2 && wordAt(before, n - 2, "UPDATE") && isSymbol(before[n - 1], "(") &&
                      (n == 2 || !isSymbol(before[n - 3], "."));
    if (nameSite.sqlServerTriggerColumn || open) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      const auto &subject = triggerSummary.sqlServerTriggerSubjectTable;
      if (subject && qualifier.empty() && !parameterPrefix) {
        ColumnBudget budget(*this);
        for (const auto &column : subject->columns) {
          if (!budget.visit()) break;
          if (!column.sqlServerComputed && budget.accept(column.name))
            add(column.name, spelling(column.name, quotedPrefix), subject->name + " · UPDATE",
                CompletionKind::Column, 155, std::string::npos, 0, result.replacement, {}, column.comment);
        }
      }
      return true;
    }
    if (parameterPrefix || quotedPrefix || !qualifier.empty()) return false;
    auto i = n;
    while (i && isSymbol(before[i - 1], "(")) --i;
    if (i && (wordAt(before, i - 1, "IF") || wordAt(before, i - 1, "WHILE") ||
              wordAt(before, i - 1, "WHERE") || wordAt(before, i - 1, "HAVING") ||
              wordAt(before, i - 1, "ON") || wordAt(before, i - 1, "WHEN") ||
              wordAt(before, i - 1, "AND") || wordAt(before, i - 1, "OR") || wordAt(before, i - 1, "NOT"))) {
      const bool opened = openingParenthesisFollows();
      add("UPDATE", opened ? "UPDATE" : "UPDATE()", "test a trigger subject column",
          CompletionKind::Function, 144, opened ? 6 : 7);
      add("COLUMNS_UPDATED", opened ? "COLUMNS_UPDATED" : "COLUMNS_UPDATED()", "trigger change mask",
          CompletionKind::Function, 143);
    }
    return false;
  }

auto Completer::sqlServerFullTextGrammar() -> bool {
    using Site = SqlServerFullTextCompletion;
    const auto site = nameSite.sqlServerFullText;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::RankLimit || site == Site::RankOrLanguage) {
      if (!qualifier.empty() || quotedPrefix) return true;
      if (site == Site::RankOrLanguage && !parameterPrefix)
        add("LANGUAGE", "LANGUAGE ", "full-text language name or LCID", CompletionKind::Keyword, 150);
      variables();
    } else if (site == Site::LanguageKeyword) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("LANGUAGE", "LANGUAGE ", "full-text language name or LCID", CompletionKind::Keyword, 150);
    } else if (site == Site::Search || site == Site::LanguageValue) {
      if (!qualifier.empty() || quotedPrefix) return true;
      variables();
      if (!parameterPrefix && prefix.empty()) {
        const bool search = site == Site::Search;
        add("N''", "N''", search ? "Unicode full-text search" : "language name",
            CompletionKind::Keyword, 139, 2);
      }
    } else if (!parameterPrefix) {
      if (nameSite.sqlServerFullTextTable.empty()) {
        columns();
      } else if (catalog && qualifier.empty()) {
        const auto target = sqlServerRelationCatalogName(nameSite.sqlServerFullTextTable, names, catalog);
        if (const auto table = target.empty() ? std::optional<TableDefinition>{} : catalog->findTable(names, target)) {
          std::size_t inspected = 0;
          for (const auto &column : table->columns) {
            stop();
            if (++inspected > options.maxCatalogEntries) {
              result.truncated = true;
              break;
            }
            if (possibleSqlServerFullTextColumn(column.type, column.sqlType.get()))
              add(column.name, spelling(column.name, quotedPrefix), table->name + " · full-text source",
                  CompletionKind::Column, 147);
          }
        }
      }
      if (site == Site::Target && !quotedPrefix) {
        add("*", "*", "all full-text indexed columns", CompletionKind::Keyword, 119);
        if (qualifier.empty()) {
          const bool opened = openingParenthesisFollows();
          add("PROPERTY", opened ? "PROPERTY" : "PROPERTY(", "search a document property",
              CompletionKind::Keyword, 128);
        }
      }
    }
    return true;
  }

auto Completer::tiDbAdvisorGrammar() -> bool {
    using Site = TiDbAdvisorCompletion;
    const auto site = nameSite.tiDbAdvisor;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Keywords) {
      keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      if (site == Site::Option) {
        const auto end = skipHorizontal(result.replacement.end);
        const bool hasEquals = end < source.size() && source[end] == '=';
        for (const auto option : {TiDbAdvisorOptionKind::MaxIndexCount, TiDbAdvisorOptionKind::MaxIndexColumns,
                                  TiDbAdvisorOptionKind::MaxQueryCount, TiDbAdvisorOptionKind::Timeout}) {
          const std::string name(tiDbAdvisorOptionName(option));
          add(name, hasEquals ? name : name + " = ", "TiDB index advisor option", CompletionKind::Keyword, 150);
        }
      }
      if (site == Site::QueryText)
        add("SQL", "''", "query to analyze", CompletionKind::Snippet, 150, 1);
      if (site == Site::Timeout)
        add("30s", "'30s'", "duration", CompletionKind::Snippet, 150);
      if (site == Site::Integer)
        add("1", "1", "positive integer", CompletionKind::Snippet, 150);
    }
    return true;
  }

auto Completer::tiDbExplainGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::TiDb)) return false;
    const auto site = nameSite.tiDbExplain;
    if (site == TiDbExplainCompletion::Format) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      for (const auto mode : {TiDbExplainFormat::Row, TiDbExplainFormat::Brief, TiDbExplainFormat::Traditional,
                              TiDbExplainFormat::Verbose, TiDbExplainFormat::CostTrace, TiDbExplainFormat::Dot,
                              TiDbExplainFormat::Hint, TiDbExplainFormat::Binary, TiDbExplainFormat::TiDbJson}) {
        const std::string name(tiDbExplainFormatName(mode));
        add(fold(name), "'" + std::string(name) + "'", "TiDB plan output format", CompletionKind::Keyword, 150);
      }
      return true;
    }
    if (site != TiDbExplainCompletion::None) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    if (before.size() == 1 &&
        (wordAt(before, 0, "EXPLAIN") || wordAt(before, 0, "DESC") || wordAt(before, 0, "DESCRIBE"))) {
      for (const auto *word : {"ANALYZE", "FORMAT", "FOR CONNECTION", "SELECT", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"})
        add(word, std::string(word) + " ", "TiDB query plan", CompletionKind::Keyword, 140);
    }
    return false;
  }

auto Completer::tiDbSnapshotGrammar() -> bool {
    using Site = TiDbSnapshotCompletion;
    const auto site = nameSite.tiDbSnapshot;
    if (site == Site::None) return false;
    if (site == Site::Value) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!qualifier.empty() || quotedPrefix) return true;
      if (parameterPrefix) {
        variables();
        return true;
      }
      add("NOW", "NOW()", "TiDB snapshot timestamp", CompletionKind::Function, 155, 4);
      add("CURRENT_TIMESTAMP", "CURRENT_TIMESTAMP", "TiDB snapshot timestamp", CompletionKind::Function, 154);
      add("TIDB_BOUNDED_STALENESS", "TIDB_BOUNDED_STALENESS(, )",
          "select an available timestamp inside a range", CompletionKind::Function, 153, 23);
      variables();
      return true;
    }
    if (qualifier.empty() && !parameterPrefix && !quotedPrefix)
      for (const auto &phrase : nameSite.tiDbSnapshotKeywords)
        add(phrase, phrase + " ", "TiDB historical snapshot", CompletionKind::Keyword, 151);
    if (site == Site::RequiredKeyword) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return true;
    }
    return false;
  }

auto Completer::oracleFlashbackGrammar() -> bool {
    using Site = OracleFlashbackCompletion;
    const auto site = nameSite.oracleFlashback;
    if (site == Site::None) return false;
    if (site == Site::OptionalClause) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        for (const auto &word : nameSite.keywords)
          add(word, word, "Oracle flashback clause", CompletionKind::Keyword, 120);
      nameSite.keywords.clear();
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Clause) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return true;
    }
    variables();
    const bool scn = site == Site::Scn || site == Site::LowerScn || site == Site::UpperScn;
    if (scn && !quotedPrefix && !parameterPrefix &&
        ((qualifier.size() == 1 && fold(qualifier[0]) == "DBMS_FLASHBACK") ||
         (qualifier.size() == 2 && fold(qualifier[0]) == "SYS" && fold(qualifier[1]) == "DBMS_FLASHBACK"))) {
      add("GET_SYSTEM_CHANGE_NUMBER", "GET_SYSTEM_CHANGE_NUMBER", "current system change number",
          CompletionKind::Function, 150);
    }
    if (parameterPrefix) {
      std::set<std::string> names;
      for (const auto &token : tokens) {
        stop();
        if (token.kind != TokenKind::Parameter || token.value.empty() || token.value.front() != ':' ||
            token.range.begin == result.replacement.begin || !names.insert(fold(token.value)).second) continue;
        add(token.value, token.value, "Oracle snapshot bind parameter", CompletionKind::Variable, 135);
      }
      return true;
    }
    if (!qualifier.empty() || quotedPrefix) return true;
    if (site == Site::LowerScn || site == Site::LowerTime) keywordChoices.emplace_back("MINVALUE");
    if (site == Site::UpperScn || site == Site::UpperTime) keywordChoices.emplace_back("MAXVALUE");
    if (scn) {
      add("DBMS_FLASHBACK.GET_SYSTEM_CHANGE_NUMBER", "DBMS_FLASHBACK.GET_SYSTEM_CHANGE_NUMBER",
          "current system change number", CompletionKind::Function, 131);
    } else {
      keywordChoices.insert(keywordChoices.end(), {"SYSTIMESTAMP", "CURRENT_TIMESTAMP", "SYSDATE"});
      add("TIMESTAMP literal", "TIMESTAMP ''", "historical timestamp", CompletionKind::Snippet, 130, 11);
    }
    functions();
    return true;
  }

auto Completer::oraclePaginationGrammar() -> bool {
    if (!nameSite.oraclePagination) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!qualifier.empty() || quotedPrefix) return true;
    if (!parameterPrefix) keywordChoices = std::move(nameSite.keywords);
    if (!nameSite.oraclePaginationValue) return true;
    if (!parameterPrefix) variables();
    if (parameterPrefix) {
      std::set<std::string> binds;
      for (const auto &token : tokens) {
        stop();
        if (token.kind != TokenKind::Parameter || token.value.empty() || token.value.front() != ':' ||
            token.range.begin == result.replacement.begin || !binds.insert(fold(token.value)).second)
          continue;
        add(token.value, token.value, "Oracle bind parameter", CompletionKind::Variable, 135);
      }
    } else {
      const bool opening = openingParenthesisFollows();
      for (const auto *name : {"ABS", "CEIL", "FLOOR", "ROUND", "TRUNC", "TO_NUMBER", "COALESCE", "NVL"}) {
        const auto text = opening ? std::string(name) : std::string(name) + "()";
        add(name, text, "numeric or convertible row-limit expression", CompletionKind::Function, 127,
            opening ? text.size() : text.size() - 1);
      }
    }
    return true;
  }

auto Completer::mySqlJsonMembershipGrammar() -> bool {
    using Site = MySqlMemberCompletion;
    const auto site = nameSite.mySqlMember;
    if (site == Site::None) return false;
    if (site == Site::Lead) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("MEMBER OF", "MEMBER OF ()", "test JSON membership", CompletionKind::Keyword, 135, 11);
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Tail) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        const bool opening = openingParenthesisFollows();
        add("OF", opening ? "OF " : "OF ()", "test JSON membership", CompletionKind::Keyword, 145, opening ? 3 : 4);
      }
    } else if (!parameterPrefix) {
      columns();
      variables();
      if (qualifier.empty() && !quotedPrefix) {
        const bool opening = openingParenthesisFollows();
        const auto document = [&](std::string name) {
          const auto text = opening ? name : name + "()";
          add(name, text, "JSON document", CompletionKind::Function, 142, opening ? text.size() : text.size() - 1);
        };
        if (dialectMatches(dialect, DialectCompletionTag::MySql) && options.language.extension == SqlExtension::None) {
          for (const auto &fn : mySqlJsonFunctions)
            if (fn.result == MySqlJsonResult::Document && fn.available(dialect, options.language))
              document(std::string(fn.name));
        } else {
          for (const auto *name : {"JSON_ARRAY", "JSON_OBJECT", "JSON_EXTRACT"}) document(name);
        }
      }
    }
    return true;
  }

auto Completer::mySqlFullTextGrammar() -> bool {
    using Site = MySqlFullTextCompletion;
    const auto site = nameSite.mySqlFullText;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (site == Site::Column) {
      if (!parameterPrefix) columns();
    } else if (site == Site::Term) {
      variables();
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("''", "''", "full-text search term", CompletionKind::Keyword, 145, 1);
      if (!parameterPrefix) functions();
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      if (site == Site::Against && !openingParenthesisFollows())
        add("AGAINST", "AGAINST ()", "full-text search term", CompletionKind::Keyword, 150, 9);
      else
        keywordChoices = std::move(nameSite.keywords);
    }
    return true;
  }

auto Completer::mySqlJsonValueGrammar() -> bool {
    using Site = MySqlJsonValueCompletion;
    const auto site = nameSite.mySqlJsonValue;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix || quotedPrefix || !qualifier.empty()) return true;
    switch (site) {
    case Site::Path:
      add("'$'", "'$'", "JSON document root", CompletionKind::Keyword, 150);
      add("'$.'", "'$.'", "JSON object member path", CompletionKind::Keyword, 145, 3);
      break;
    case Site::Clauses:
      if (nameSite.jsonValueMayReturn) keywordChoices.push_back("RETURNING");
      if (nameSite.jsonValueMayEmpty) {
        keywordChoices.push_back("NULL ON EMPTY");
        keywordChoices.push_back("ERROR ON EMPTY");
      }
      if (nameSite.jsonValueMayError) {
        keywordChoices.push_back("NULL ON ERROR");
        keywordChoices.push_back("ERROR ON ERROR");
        add("DEFAULT", "DEFAULT ", "provide a literal fallback", CompletionKind::Keyword, 145);
      }
      break;
    case Site::Type:
      for (const auto type : mySqlJsonValueTypes)
        if (type != "YEAR" || options.language.mySqlAtLeast(8, 0, 22))
          add(std::string(type), std::string(type), "JSON_VALUE return type", CompletionKind::Type, 150);
      break;
    case Site::Charset: keywordChoices = {"utf8mb4", "utf8mb3", "ascii", "binary"}; break;
    case Site::DefaultValue:
      add("''", "''", "string fallback", CompletionKind::Keyword, 150, 1);
      keywordChoices = {"0", "TRUE", "FALSE"};
      break;
    case Site::Events:
      if (nameSite.jsonValueMayEmpty) keywordChoices.push_back("EMPTY");
      if (nameSite.jsonValueMayError) keywordChoices.push_back("ERROR");
      break;
    case Site::None: break;
    }
    return true;
  }

auto Completer::mySqlFileOutputGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::MySql) || before.size() < 2 || !qualifier.empty() ||
        quotedPrefix || parameterPrefix) return false;
    const auto last = before.size() - 1;
    if (wordAt(before, last - 1, "INTO") && (wordAt(before, last, "DUMPFILE") || wordAt(before, last, "OUTFILE"))) {
      if (options.snippets) add("''", "''", "server output file path", CompletionKind::Snippet, 150, 1);
    } else if (last >= 2 && before[last].kind == TokenKind::String &&
               wordAt(before, last - 1, "OUTFILE") && wordAt(before, last - 2, "INTO")) {
      keywordChoices = {"CHARACTER SET", "FIELDS", "LINES"};
    } else {
      return false;
    }
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }

auto Completer::mySqlLoadGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::MySql) || !wordAt(before, 0, "LOAD") || !qualifier.empty() ||
        quotedPrefix || parameterPrefix) return false;
    if (before.size() > 1 && !wordAt(before, 1, "DATA")) return false;
    const auto last = before.size() - 1;
    std::vector<std::string> choices;
    if (last == 0) choices = {"DATA"};
    else if (last == 1) choices = {"LOW_PRIORITY", "CONCURRENT", "LOCAL", "INFILE"};
    else if (wordAt(before, last, "LOW_PRIORITY") || wordAt(before, last, "CONCURRENT"))
      choices = {"LOCAL", "INFILE"};
    else if (wordAt(before, last, "LOCAL")) choices = {"INFILE"};
    else if (wordAt(before, last, "INFILE")) {
      if (options.snippets) add("''", "''", "input file path", CompletionKind::Snippet, 150, 1);
    } else if (before[last].kind == TokenKind::String && wordAt(before, last - 1, "INFILE"))
      choices = {"REPLACE", "IGNORE", "INTO TABLE"};
    else if (wordAt(before, last, "INTO")) choices = {"TABLE"};
    else if (wordAt(before, last, "FIELDS") || wordAt(before, last, "COLUMNS"))
      choices = {"TERMINATED BY", "OPTIONALLY ENCLOSED BY", "ENCLOSED BY", "ESCAPED BY"};
    else if (wordAt(before, last, "LINES")) choices = {"STARTING BY", "TERMINATED BY"};
    else return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    keywordChoices = std::move(choices);
    return true;
  }

auto Completer::postgresNotificationGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::PostgreSql) || !usesCoreSqlGrammar(options.language.extension) ||
        before.empty() || !qualifier.empty() || parameterPrefix) return false;
    const bool unlisten = wordAt(before, 0, "UNLISTEN");
    const bool notify = wordAt(before, 0, "NOTIFY");
    if (!unlisten && !notify && !wordAt(before, 0, "LISTEN")) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (before.size() == 1) {
      if (declarations) {
        const auto channels = rankedNames(CompletionKind::Keyword, [&](std::size_t count, const auto &matches) {
          return declarations->postgresNotificationChannels(count, matches);
        });
        for (const auto &name : channels)
          add(name, spelling(name, quotedPrefix), "notification channel referenced in this script",
              CompletionKind::Keyword, 155);
      }
      if (unlisten && !quotedPrefix) keywordChoices = {"*"};
    } else if (notify && before.size() == 3 && ident(before[1]) && isSymbol(before[2], ",") &&
               !quotedPrefix && options.snippets) {
      add("''", "''", "notification payload", CompletionKind::Snippet, 150, 1);
    }
    return true;
  }

auto Completer::sqlServerSetGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || !wordAt(before, 0, "SET") ||
        !qualifier.empty() || quotedPrefix) return false;
    if (parameterPrefix && before.size() == 1) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return true;
    }
    if (parameterPrefix) return false;
    const bool statistics = wordAt(before, 1, "STATISTICS");
    const std::size_t first = statistics ? 2 : 1;
    if (before.size() > first &&
        (before[first].kind != TokenKind::Word ||
         !sqlServerSetSpelling(before[first].value, statistics))) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (before.size() == first || isSymbol(before.back(), ",")) {
      for (const auto &option : sqlServerSetSpellings) {
        if (option.statistics != statistics) continue;
        add(std::string(option.name), std::string(option.name) + " ", "SQL Server session option",
            CompletionKind::Keyword, 145);
      }
      if (before.size() == 1) {
        keywordChoices = {"TRANSACTION ISOLATION LEVEL"};
        add("STATISTICS", "STATISTICS ", "SQL Server statistics output", CompletionKind::Keyword, 145);
      }
    } else if (sqlServerSetSpelling(before.back().value, statistics)) {
      keywordChoices = {"ON", "OFF"};
    }
    return true;
  }

auto Completer::postgresRoleGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::PostgreSql) || !usesCoreSqlGrammar(options.language.extension) ||
        parameterPrefix || !qualifier.empty() || before.empty()) return false;
    const bool alter = wordAt(before, 0, "ALTER");
    if (!alter && !wordAt(before, 0, "CREATE") && !wordAt(before, 0, "DROP")) return false;
    if (before.size() == 1 && !quotedPrefix) {
      for (const std::string form : {"ROLE", "USER", "GROUP"})
        add(form, form + " ", "PostgreSQL role", CompletionKind::Keyword, 145);
      if (alter && options.language.postgresAtLeast(9))
        add("SYSTEM", "SYSTEM ", "persisted PostgreSQL configuration", CompletionKind::Keyword, 145);
      return false;
    }
    if (nameSite.postgresSystemParameter) {
      const bool set = wordAt(before, before.size() - 1, "SET");
      postgresParameters(set, true);
      if (!set && !quotedPrefix) keywordChoices = {"ALL"};
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return true;
    }
    if (nameSite.postgresRoleName) objects(CatalogObjectKind::Role);
    else if (nameSite.postgresRoleDatabase) objects(CatalogObjectKind::Database);
    else if (nameSite.postgresRoleParameter && !quotedPrefix) {
      const bool set = wordAt(before, before.size() - 1, "SET");
      postgresParameters(set);
      if (!set) keywordChoices = {"ALL"};
    } else if (alter && nameSite.postgresSearchPathSchema &&
               (wordAt(before, 1, "ROLE") || wordAt(before, 1, "USER") || wordAt(before, 1, "DATABASE"))) {
      objects(CatalogObjectKind::Schema);
      if (!quotedPrefix) {
        keywordChoices = {"DEFAULT"};
        if (options.language.postgresAtLeast(19)) keywordChoices.emplace_back("NULL");
      }
    } else return false;
    if (!quotedPrefix && !nameSite.keywords.empty() && !nameSite.postgresRoleParameter)
      keywordChoices = std::move(nameSite.keywords);
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }

void Completer::oracleDatabaseLinkChoices() {
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const auto &connection = nameSite.oracleLinkConnectionPrefix;
    if (!quotedPrefix && qualifier.empty() && connection.empty()) keywordChoices = std::move(nameSite.keywords);
    if (!catalog || nameSite.kind != NameCompletionKind::OracleDatabaseLink) return;

    std::string domain = connection;
    if (qualifier.size() > 64 || 2 * qualifier.size() > before.size()) return;
    for (const auto &part : qualifier) {
      if (part.size() > 128) return;
      domain += asciiUpper(part) + ".";
    }
    // In the middle of a dotted link, complete only the current component.
    // A following @ is a connection qualifier, not a second object reference.
    auto next = nextCompletionToken();
    std::string tail;
    while (next != tokens.end() && (isSymbol(*next, ".") || isSymbol(*next, "@"))) {
      tail += next->value;
      advanceCompletionToken(next);
      if (next == tokens.end() || !ident(*next) || next->value.size() > 128) return;
      tail += asciiUpper(next->value);
      if (tail.size() > 128) return;
      advanceCompletionToken(next);
    }
    auto replacement = result.replacement;
    bool componentOnly = !connection.empty() || !tail.empty();
    if (!componentOnly && !qualifier.empty()) {
      const auto start = before[before.size() - 2 * qualifier.size()].range.begin;
      const auto fragment = std::string_view(source).substr(start, replacement.begin - start);
      // Never widen a replacement across a user's comment.
      componentOnly = fragment.find("/*") != std::string_view::npos || fragment.find("--") != std::string_view::npos;
      if (!componentOnly) replacement.begin = start;
    }
    const auto component = [&](const std::string &, const std::string &owner, const std::string &name,
                               const std::string &) -> std::optional<std::string> {
      const bool publicLink = owner == "PUBLIC";
      if (nameSite.oraclePublicDatabaseLink && publicLink != *nameSite.oraclePublicDatabaseLink) return {};
      // CURRENT_SCHEMA changes relation lookup, not ownership of private database links.
      if (!publicLink && owner != oracleSessionOwner) return {};
      if (name.empty() || name.size() > 128) return {};
      const auto full = asciiUpper(name);
      if (full.size() <= domain.size() + tail.size() || full.compare(0, domain.size(), domain) != 0 ||
          full.compare(full.size() - tail.size(), tail.size(), tail) != 0) return {};
      auto label = full.substr(domain.size(), full.size() - domain.size() - tail.size());
      if (componentOnly && label.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$#") != std::string::npos)
        return {};
      return label;
    };
    for (const auto &link : rankedObjects(names, CatalogObjectKind::DatabaseLink, CompletionKind::Keyword, component)) {
      const auto label = component(link.database, link.schema, link.name, link.parent);
      if (!label) continue;
      const auto insert = componentOnly ? spelling(*label, quotedPrefix) : spelling(asciiUpper(link.name), true);
      const auto detail = link.schema == "PUBLIC" ? "Public database link" : "Private database link";
      add(*label, insert, link.detail.empty() ? detail : link.detail, CompletionKind::Keyword, 148,
          std::string::npos, 0, replacement);
    }
  }

auto Completer::db2OrderGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::Db2)) return false;
    const auto slot = nameSite.db2OrderSite;
    if (slot == Db2OrderSite::Key) {
      // Keep the ordinary sort expressions in the same candidate list.
      if (!db2OrderDesignators.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        const auto next = nextCompletionToken();
        if (next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "OF")
          grammarKeyword("ORDER", "Db2 ORDER OF", 145);
        else
          grammarKeyword("ORDER OF", "Db2 inherited sort keys", 145);
      }
      return false;
    }
    if (slot != Db2OrderSite::Designator && slot != Db2OrderSite::Of) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!qualifier.empty() || parameterPrefix) return true;
    if (slot == Db2OrderSite::Of) {
      if (!quotedPrefix) keywordChoices = {"OF"};
    } else {
      for (const auto &name : db2OrderDesignators) {
        stop();
        add(name, spelling(name, quotedPrefix), "Db2 ordered source in this SELECT", CompletionKind::Alias, 158);
      }
    }
    return true;
  }

auto Completer::hintedTableName(std::size_t end, StatementKind *site) -> std::vector<std::string> {
    const bool sqlite = dialectMatches(dialect, DialectCompletionTag::Sqlite);
    const bool sqlServer = dialectMatches(dialect, DialectCompletionTag::SqlServer);
    while (!sqlite && !sqlServer && end && hintSymbol(end - 1, ")")) {
      const auto open = hintListOpening(end);
      if (!open) return {};
      const auto previous = mysqlIndexHintHeader(*open);
      if (!previous) break;
      end = *previous;
    }
    const auto relationStart = [&](std::size_t begin) {
      if (!begin) return false;
      auto previous = begin - 1;
      if (sqlServer && hintSymbol(previous, ")")) {
        const auto open = hintListOpening(previous + 1);
        if (!open || !*open || !hintWord(*open - 1, "TOP")) return false;
        previous = *open - 1;
        if (!previous) return false;
        --previous;
      }
      while (previous && (hintWord(previous, "LOW_PRIORITY") || hintWord(previous, "IGNORE") ||
          hintWord(previous, "ROLLBACK") || hintWord(previous, "ABORT") || hintWord(previous, "REPLACE") ||
          hintWord(previous, "FAIL") || hintWord(previous, "OR"))) --previous;
      if (hintWord(previous, "UPDATE")) { if (site) *site = StatementKind::Update; return true; }
      if (sqlServer && (hintWord(previous, "INSERT") || hintWord(previous, "DELETE") || hintWord(previous, "MERGE"))) {
        if (site) *site = hintWord(previous, "INSERT") ? StatementKind::Insert :
            hintWord(previous, "DELETE") ? StatementKind::Delete : StatementKind::Merge;
        return true;
      }
      if (hintWord(previous, "JOIN") || hintWord(previous, "STRAIGHT_JOIN") || (sqlServer && hintWord(previous, "APPLY")))
        return true;
      const bool into = sqlServer && hintWord(previous, "INTO");
      if (!into && !hintWord(previous, "FROM") && !hintWord(previous, "USING") && !hintSymbol(previous, ",")) return false;
      const bool afterFrom = hintWord(previous, "FROM");
      const bool usingDelete = hintWord(previous, "USING");
      const auto from = previous;
      while (previous) {
        --previous;
        if ((previous & 63u) == 0) stop();
        if (hintSymbol(previous, ")")) {
          const auto open = hintListOpening(previous + 1);
          if (!open) return false;
          if (const auto hint = mysqlIndexHintHeader(*open)) previous = *hint;
          else previous = *open;
          continue;
        }
        if (hintWord(previous, "SELECT")) return !usingDelete && !into;
        if (sqlServer && hintWord(previous, "INSERT")) {
          if (site && into) *site = StatementKind::Insert;
          return into;
        }
        if (sqlServer && hintWord(previous, "MERGE")) {
          if (site && into) *site = StatementKind::Merge;
          return into || usingDelete;
        }
        if (hintWord(previous, "UPDATE")) return !into && !usingDelete && (!afterFrom || sqlite || sqlServer);
        if (hintWord(previous, "DELETE")) {
          if (sqlServer && afterFrom && site) {
            auto target = previous + 1;
            if (hintWord(target, "TOP") && hintSymbol(target + 1, "(")) {
              target += 2;
              while (target < from && !hintSymbol(target, ")")) ++target;
              if (target < from) ++target;
            }
            if (target == from) *site = StatementKind::Delete;
          }
          if (sqlServer) return !into && !usingDelete;
          if (!afterFrom || supportsDeleteTargetIndexHints(dialect)) return true;
          auto target = previous + 1;
          while (target < from && (hintWord(target, "LOW_PRIORITY") || hintWord(target, "QUICK") ||
                 hintWord(target, "IGNORE"))) ++target;
          return target < from;
        }
        if (hintSymbol(previous, "(") || hintWord(previous, "SET") || hintWord(previous, "WHERE") ||
            hintWord(previous, "ORDER") || hintWord(previous, "GROUP") || hintWord(previous, "HAVING") ||
            hintWord(previous, "LIMIT") || hintWord(previous, "RETURNING")) return false;
      }
      return false;
    };
    const auto afterName = [&](std::size_t finish) -> std::vector<std::string> {
      if (!sqlite && !sqlServer && finish && hintSymbol(finish - 1, ")")) {
        const auto open = hintListOpening(finish);
        if (open && *open && hintWord(*open - 1, "PARTITION")) finish = *open - 1;
      }
      if (!finish || !ident(before[finish - 1])) return {};
      auto begin = finish - 1;
      while (begin >= 2 && hintSymbol(begin - 1, ".") && ident(before[begin - 2])) begin -= 2;
      if (!relationStart(begin)) return {};
      std::vector<std::string> result;
      for (auto i = begin; i < finish; i += 2) result.push_back(canonical(before[i]));
      return result;
    };
    auto name = afterName(end);
    if (name.empty() && end && ident(before[end - 1])) {
      static constexpr std::array<std::string_view, 60> nonAliasClauseKeywords{{"AND","APPLY","AS","CLUSTER","CONNECT","CROSS","DISTINCT","DISTRIBUTE","ELSE","END","EXCEPT","FETCH","FOR","FORCE","FROM","FULL","GROUP","HAVING","IGNORE","INDEXED","INNER","INTERSECT","INTO","JOIN","LATERAL","LEFT","LIMIT","MINUS","NATURAL","NOT","OFFSET","ON","OPTION","OR","ORDER","OUTER","OUTPUT","PARTITION","PIVOT","PREWHERE","QUALIFY","RETURNING","RIGHT","SELECT","SET","SORT","START","STRAIGHT_JOIN","TABLESAMPLE","THEN","TOP","UNION","UNPIVOT","USE","USING","VALUES","WHEN","WHERE","WINDOW","WITH"}};
      static_assert(quesail::sql::compiler::isSortedWords(nonAliasClauseKeywords));
      const bool clauseKeyword = before[end - 1].kind == TokenKind::Word &&
          quesail::sql::compiler::containsSortedWord(nonAliasClauseKeywords, fold(before[end - 1].value));
      if (end >= 2 && hintWord(end - 2, "AS"))
        name = afterName(end - 2);
      else if (!clauseKeyword)
        name = afterName(end - 1);
    }
    return name;
  }

auto Completer::addTableIndexCompletions(const std::vector<std::string> &table,
                               const std::optional<std::size_t> &list,
                               const std::vector<std::string> &excluded) -> bool {
    if (table.empty()) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!catalog) return true;
    if (cursorQuery && std::any_of(cursorQuery->tables.begin(), cursorQuery->tables.end(), [&](const auto &r) {
          return r.query && r.name == table;
        })) return true;
    std::set<std::string> used;
    if (list)
      for (auto i = *list + 1; i < before.size(); ++i)
        if (ident(before[i])) used.insert(fold(before[i].value));
    const auto eligible = [&](const std::string &name) {
      return (used.empty() || !used.count(fold(name))) &&
             !std::binary_search(excluded.begin(), excluded.end(), name);
    };
    for (const auto &name : rankedTableObjects(table, CatalogObjectKind::Index, eligible)) {
      stop();
      add(name, mysql(dialect) && !quotedPrefix && fold(name) == "PRIMARY" ? "PRIMARY" : spelling(name, quotedPrefix),
          "index on " + table.back(), CompletionKind::Index, 170);
    }
    return true;
  }

auto Completer::sqlServerTableHintGrammar() -> bool {
    const auto size = before.size();
    using H = SqlServerTableHintKind;
    std::size_t depth = 0;
    for (auto i = size; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (hintSymbol(i, ")")) { ++depth; continue; }
      if (!hintSymbol(i, "(")) continue;
      if (depth) { --depth; continue; }
      if (!i || !hintWord(i - 1, "WITH")) continue;
      auto site = StatementKind::Select;
      const auto table = hintedTableName(i - 1, &site);
      if (table.empty()) break;
      std::vector<H> prior;
      std::optional<H> active;
      std::size_t head = 0;
      for (std::size_t k = i + 1; k < size; ++k) {
        if ((k & 63u) == 0) stop();
        if (hintSymbol(k, "(")) ++depth;
        else if (hintSymbol(k, ")") && depth) --depth;
        else if (!depth && hintSymbol(k, ",")) active.reset();
        else if (!depth && before[k].kind == TokenKind::Word &&
                 !(active == H::Index && k == head + 2 && hintSymbol(head + 1, "="))) {
          if (const auto entry = sqlServerTableHintKind(fold(before[k].value))) {
            prior.push_back(*entry);
            active = entry;
            head = k;
          }
        }
      }
      if (active == H::Index && (depth == 1 || (head + 2 == size && hintSymbol(head + 1, "="))))
        return addTableIndexCompletions(table, openColumnList());
      if (active == H::ForceSeek && depth == 1 && head + 2 == size)
        return addTableIndexCompletions(table, {});
      if (active == H::ForceSeek && depth == 2) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        const auto list = openColumnList();
        if (!list || *list != head + 3 || !ident(before[head + 2]) || !catalog) return true;
        const auto index = canonical(before[head + 2]);
        const auto key = catalog->tableIndexKeys(names, table, index);
        std::size_t used = 0;
        for (auto k = *list + 1; k < size; k += 2, ++used)
          if (used >= key.size() || !catalog->columnNameEquals(key[used], canonical(before[k]))) return true;
        if (used < key.size())
          add(key[used], spelling(key[used], quotedPrefix), "next key of " + index, CompletionKind::Column, 170);
        return true;
      }
      if (depth || (active == H::SpatialWindowMaxCells && hintSymbol(size - 1, "=")))
        return finishHintKeywords({});
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (quotedPrefix) return true;
      const bool write = site == StatementKind::Insert || site == StatementKind::Update || site == StatementKind::Delete;
      for (std::size_t k = 0; k < static_cast<std::size_t>(H::KeepIdentity); ++k) {
        const auto kind = static_cast<H>(k);
        if (std::find(prior.begin(), prior.end(), kind) != prior.end() ||
            std::any_of(prior.begin(), prior.end(), [&](H earlier) { return sqlServerTableHintConflict(earlier, kind); }))
          continue;
        if ((write || site == StatementKind::Merge) && (kind == H::NoLock || kind == H::ReadUncommitted)) continue;
        if (write && (kind == H::Index || kind == H::ForceScan)) continue;
        if (site == StatementKind::Insert && (kind == H::ReadPast || kind == H::ReadCommittedLock)) continue;
        const std::string keyword(sqlServerTableHintName(kind));
        if (kind == H::Index) {
          const auto next = nextCompletionToken();
          const bool hasArguments = next != tokens.end() && (isSymbol(*next, "(") || isSymbol(*next, "="));
          add(keyword, hasArguments ? keyword : keyword + " ()", "select indexes for this source",
              CompletionKind::Keyword, 155, hasArguments ? keyword.size() : keyword.size() + 2);
        } else if (kind == H::SpatialWindowMaxCells)
          add(keyword, keyword + " = ", "spatial cells (1 to 8192)", CompletionKind::Keyword, 145);
        else
          add(keyword, keyword, "SQL Server table hint", CompletionKind::Keyword, 150);
      }
      return true;
    }
    if (quotedPrefix) return false;
    if (hintWord(size - 1, "WITH") && !hintedTableName(size - 1).empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !isSymbol(*next, "("))
        add("()", "()", "table hints", CompletionKind::Snippet, 145, 1);
      return finishHintKeywords({});
    }
    if (!hintedTableName(size).empty()) {
      const auto next = nextCompletionToken();
      const bool hasList = next != tokens.end() && isSymbol(*next, "(");
      add("WITH", hasList ? "WITH" : "WITH ()", "SQL Server table hints", CompletionKind::Keyword, 145, hasList ? 4 : 6);
    }
    return false;
  }

auto Completer::tableIndexHintGrammar() -> bool {
    const bool sqlite = dialectMatches(dialect, DialectCompletionTag::Sqlite);
    const bool sqlServer = dialectMatches(dialect, DialectCompletionTag::SqlServer);
    if ((!sqlite && !sqlServer && !supportsMySqlIndexHints(dialect, options.language.extension)) ||
        before.size() < 2 || parameterPrefix || !qualifier.empty()) return false;
    if (sqlServer && options.language.extension == SqlExtension::None &&
        (isSymbol(before.back(), "(") || isSymbol(before.back(), ","))) {
      const auto open = openingParenthesis(before.size());
      if (open && *open >= 2 && hintWord(*open - 1, "OPTION") &&
          !hintWord(*open - 2, "SELECT") && !hintWord(*open - 2, "WHERE") &&
          (before[*open - 2].kind != TokenKind::Symbol || hintSymbol(*open - 2, ")") ||
           hintSymbol(*open - 2, "*"))) {
        std::vector<std::string> choices;
        for (const auto &spec : sqlServerHintSpecs) {
          if (spec.kind == SqlServerQueryHintKind::UseHint && !options.language.sqlServerAtLeast(13)) continue;
          choices.emplace_back(spec.spelling);
        }
        return finishHintKeywords(std::move(choices));
      }
    }
    if (sqlServer) return sqlServerTableHintGrammar();
    const auto size = before.size();
    if (sqlite) {
      if (hintWord(size - 2, "INDEXED") && hintWord(size - 1, "BY"))
        return addTableIndexCompletions(hintedTableName(size - 2), {});
      if (hintWord(size - 1, "INDEXED") && !hintedTableName(size - 1).empty()) return finishHintKeywords({"BY"});
      if (hintWord(size - 1, "NOT") && !hintedTableName(size - 1).empty()) return finishHintKeywords({"INDEXED"});
      if (!quotedPrefix && !hintedTableName(size).empty()) {
        add("INDEXED BY", "INDEXED BY ", "require an index for this table", CompletionKind::Keyword, 145);
        add("NOT INDEXED", "NOT INDEXED", "exclude indexes for this table", CompletionKind::Keyword, 145);
      }
      return false;
    }
    if (const auto list = openColumnList())
      if (const auto start = mysqlIndexHintHeader(*list))
        return addTableIndexCompletions(hintedTableName(*start), list);
    if (quotedPrefix) return false;
    if (mysqlIndexHintMethod(size - 1) && !hintedTableName(size - 1).empty()) return finishHintKeywords({"INDEX", "KEY"});
    if (size >= 3 && hintWord(size - 1, "FOR") && mysqlIndexHintWord(size - 2) && mysqlIndexHintMethod(size - 3) &&
        !hintedTableName(size - 3).empty()) return finishHintKeywords({"JOIN", "ORDER BY", "GROUP BY"});
    if (size >= 4 && mysqlIndexHintScoped(size - 1) && hintWord(size - 2, "FOR") && mysqlIndexHintWord(size - 3) &&
        mysqlIndexHintMethod(size - 4) && !hintedTableName(size - 4).empty()) return finishHintKeywords({"BY"});
    if (const auto start = mysqlIndexHintHeader(size); start && !hintedTableName(*start).empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !isSymbol(*next, "("))
        add("()", "()", "index list", CompletionKind::Snippet, 145, 1);
      return size - *start == 2 ? finishHintKeywords({"FOR JOIN", "FOR ORDER BY", "FOR GROUP BY"}) : finishHintKeywords({});
    }
    if (!hintedTableName(size).empty())
      for (const auto *clause : {"USE INDEX", "FORCE INDEX", "IGNORE INDEX"})
        add(clause, std::string(clause) + " ", "choose indexes for this table", CompletionKind::Keyword, 145);
    return false;
  }

auto Completer::sqliteMaintenanceGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::Sqlite) || before.empty() || parameterPrefix) return false;
    const bool vacuum = hintWord(0, "VACUUM");
    const bool analyze = hintWord(0, "ANALYZE");
    if (!vacuum && !analyze && !hintWord(0, "REINDEX")) return false;
    const auto size = before.size();
    if (vacuum) {
      if ((size >= 2 && hintWord(1, "INTO")) || (size >= 3 && hintWord(2, "INTO"))) {
        if (!hintWord(size - 1, "INTO")) return false;
        if (!quotedPrefix && options.snippets)
          add("'backup.sqlite'", "'backup.sqlite'", "destination filename expression", CompletionKind::Snippet, 150, 1, 13);
        expect = Expect::Expression;
        return true;
      }
      if (!qualifier.empty()) { expect = Expect::FixedKeywords; return true; }
      if (size == 1) {
        for (const auto *schema : {"main", "temp"})
          add(schema, spelling(schema, quotedPrefix), "SQLite schema", CompletionKind::Schema, 140);
        if (!quotedPrefix) keywordChoices = {"INTO"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (size == 2 && (ident(before[1]) || before[1].kind == TokenKind::String))
        return finishHintKeywords({"INTO"});
      expect = Expect::FixedKeywords;
      return true;
    }
    if (size == 1 || (size == 3 && qualifier.size() == 1 && hintSymbol(2, "."))) {
      if (qualifier.empty()) {
        for (const auto *schema : {"main", "temp"})
          add(schema, spelling(schema, quotedPrefix) + (analyze ? "" : qualifierSuffix()),
              "SQLite schema", CompletionKind::Schema, 140);
        if (!analyze && !quotedPrefix) {
          for (const auto *collation : {"BINARY", "NOCASE", "RTRIM"})
            add(collation, collation, "SQLite collation", CompletionKind::Keyword, 135);
          add("EXPRESSIONS", "EXPRESSIONS", "rebuild expression indexes (SQLite 3.53+)", CompletionKind::Keyword, 130);
        }
      }
      expect = Expect::Relation;
      objects(CatalogObjectKind::Index);
      return true;
    }
    expect = Expect::FixedKeywords;
    return true;
  }

} // namespace quesail::sql::compiler::completion_detail
