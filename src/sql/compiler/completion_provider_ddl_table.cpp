#include "completion_internal.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::completion_detail {

auto Completer::mysqlPartitionGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::MySql) || options.language.extension != SqlExtension::None || before.size() < 2 ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    if (!word(0, "CREATE") || !word(1, "TABLE")) {
      if (quotedPrefix || (!word(0, "SELECT") && !word(0, "DELETE") && !word(0, "UPDATE") &&
          !word(0, "INSERT") && !word(0, "REPLACE") && !word(0, "WITH"))) return false;
      auto table = before.size() - 1;
      if (!ident(before[table])) return false;
      while (table >= 2 && isSymbol(before[table - 1], ".") && ident(before[table - 2])) table -= 2;
      if (table && (word(table - 1, "FROM") || word(table - 1, "JOIN") || word(table - 1, "UPDATE") ||
          ((word(0, "INSERT") || word(0, "REPLACE")) && word(table - 1, "INTO")))) {
        const bool alreadyOpen = openingParenthesisFollows();
        add("PARTITION", alreadyOpen ? "PARTITION" : "PARTITION ()", "select partitions of this table",
            CompletionKind::Keyword, 145, alreadyOpen ? 9 : 11);
      }
      return false;
    }
    if (before.size() < 5) return false;
    const auto offer = [&](std::vector<std::string> choices) {
      if (quotedPrefix) return false;
      const auto typed = fold(prefix);
      if (!typed.empty() && std::none_of(choices.begin(), choices.end(), [&](const auto &choice) {
            return choice.rfind(typed, 0) == 0;
          })) return false;
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    std::size_t depth = 0, bodyEnd = 0, clause = before.size();
    for (std::size_t i = 2; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) {
        if (!--depth && !bodyEnd) bodyEnd = i;
      } else if (!depth && bodyEnd && word(i, "PARTITION")) { clause = i; break; }
      else if (!depth && (word(i, "AS") || word(i, "SELECT"))) return false;
    }
    const auto last = before.size() - 1;
    if (!bodyEnd) return false;
    if (clause == before.size()) return last == bodyEnd && !prefix.empty() && offer({"PARTITION BY"});
    if (last == clause) return offer({"BY"});
    if (!word(clause + 1, "BY")) return false;
    if (last == clause + 1) return offer({"RANGE", "LIST", "HASH", "KEY", "LINEAR"});
    auto method = clause + 2;
    if (word(method, "LINEAR") && last == method) return offer({"HASH", "KEY"});
    if (word(method, "LINEAR")) ++method;
    const bool range = word(method, "RANGE"), list = word(method, "LIST");
    const bool columnsMode = word(method + 1, "COLUMNS"), key = word(method, "KEY");
    if (last == method && (range || list)) return offer({"COLUMNS"});
    const auto nextOpen = [&](std::size_t index) {
      for (; index < before.size() && !isSymbol(before[index], "("); ++index)
        if ((index & 63u) == 0) stop();
      return index;
    };
    const auto afterKey = [&](std::size_t open) {
      depth = 1;
      auto close = open + 1;
      for (; close < before.size() && depth; ++close) {
        if ((close & 63u) == 0) stop();
        if (isSymbol(before[close], "(")) ++depth;
        if (isSymbol(before[close], ")")) --depth;
      }
      return close;
    };
    const auto keyCompletions = [&](std::size_t opening, bool fieldsOnly) {
      const auto endpoint = before[clause].range.begin;
      const auto declaration = compile(dialect, source.substr(base, endpoint - base), options.language, catalog, names);
      if (!declaration->syntaxValid || declaration->model.roots.size() != 1) return false;
      const auto &table = declaration->model.queries.at(declaration->model.roots.front() - 1);
      if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
      for (const auto &column : table.ddl->definitions) listColumns.push_back(column.name);
      if (fieldsOnly) excludeEarlierListColumns(opening);
      else if (!quotedPrefix) {
        const bool alreadyOpen = openingParenthesisFollows();
        for (const std::string function : {"YEAR", "TO_DAYS", "TO_SECONDS", "UNIX_TIMESTAMP", "MOD"})
          add(function, alreadyOpen ? function : function + "()", "partition key function", CompletionKind::Function,
              110, function.size() + (alreadyOpen ? 0 : 1));
      }
      columnListDetail = "column declared in this table";
      expect = Expect::ColumnList;
      return true;
    };
    const auto opening = nextOpen(method + 1);
    if (opening == before.size()) return false;
    const auto close = afterKey(opening);
    if (depth) return keyCompletions(opening, columnsMode || key);
    if (close == before.size())
      return offer((range || list) ? std::vector<std::string>{"PARTITIONS", "SUBPARTITION BY"}
                                   : std::vector<std::string>{"PARTITIONS"});
    const auto tail = word(close, "PARTITIONS") && close + 1 < before.size() &&
        before[close + 1].kind == TokenKind::Number ? close + 2 : close;
    if ((range || list) && tail == before.size()) return offer({"SUBPARTITION BY"});
    bool subpartition = false;
    auto definition = tail;
    if ((range || list) && word(tail, "SUBPARTITION")) {
      subpartition = true;
      if (last == tail) return offer({"BY"});
      if (!word(tail + 1, "BY")) return false;
      auto subMethod = tail + 2;
      if (last == tail + 1) return offer({"HASH", "KEY", "LINEAR"});
      if (word(subMethod, "LINEAR")) {
        if (last == subMethod) return offer({"HASH", "KEY"});
        ++subMethod;
      }
      const auto subOpening = nextOpen(subMethod + 1);
      if (subOpening == before.size()) return false;
      definition = afterKey(subOpening);
      if (depth) return keyCompletions(subOpening, word(subMethod, "KEY"));
      if (definition == before.size()) return offer({"SUBPARTITIONS"});
    }
    definition = nextOpen(definition);
    if (definition == before.size()) return false;
    depth = 1;
    std::optional<std::size_t> part, subDefinition;
    for (std::size_t i = definition + 1; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) {
        if (subpartition && depth == 1 && part && i > *part + 1 &&
            !word(i - 1, "THAN") && !word(i - 1, "IN"))
          subDefinition = i;
        ++depth;
      } else if (isSymbol(before[i], ")") && depth) {
        if (--depth == 1) subDefinition.reset();
      } else if (depth == 1 && word(i, "PARTITION")) {
        part = i;
      }
    }
    if (depth == 1 && (!part || isSymbol(before.back(), ","))) return offer({"PARTITION"});
    if (depth == 2 && subDefinition && (last == *subDefinition || isSymbol(before.back(), ",")))
      return offer({"SUBPARTITION"});
    if (!part) return false;
    if (last == *part + 1 && (range || list)) return offer({range ? "VALUES LESS THAN" : "VALUES IN"});
    if (last == *part + 2 && word(last, "VALUES") && (range || list)) return offer({range ? "LESS THAN" : "IN"});
    if (range && word(last, "LESS")) return offer({"THAN"});
    if (range && ((word(last, "THAN") && !columnsMode) ||
        (depth == 2 && (isSymbol(before.back(), "(") || isSymbol(before.back(), ",")))))
      return offer({"MAXVALUE"});
    return false;
  }

auto Completer::indexColumnGrammar() -> bool {
    if (before.size()<2 || parameterPrefix || !qualifier.empty()) return false;
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    if (!word(0,"CREATE")) return false;
    const bool inlineTable=mysql(dialect) && (word(1,"TABLE") ||
        (word(1,"TEMPORARY") && word(2,"TABLE")));
    const auto last=before.size()-1;
    const bool special = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex);
    const auto specialWord = [&](std::size_t i) { return word(i, "FULLTEXT") || word(i, "SPATIAL"); };
    if (special && !quotedPrefix && specialWord(last) &&
        ((inlineTable && openColumnList()) || last == 1)) {
      keywordChoices = inlineTable ? std::vector<std::string>{"INDEX", "KEY"} : std::vector<std::string>{"INDEX"};
      expect = Expect::FixedKeywords;
      return true;
    }
    const bool cockroach = options.language.extension == SqlExtension::CockroachDb;
    const bool specializedIndex = cockroach && (word(1, "INVERTED") || word(1, "VECTOR"));
    if (specializedIndex && last == 1 && !quotedPrefix) {
      keywordChoices = {"INDEX"};
      expect = Expect::FixedKeywords;
      return true;
    }
    const bool standalone=word(1,"INDEX") ||
        ((word(1,"UNIQUE") || specializedIndex || (special && specialWord(1))) && word(2,"INDEX"));
    if (!inlineTable && !standalone) return false;
    if (standalone && special && word(1,"FULLTEXT") && !quotedPrefix && !openColumnList()) {
      if (word(last,"WITH") && last && symbol(last-1,")")) {
        keywordChoices = {"PARSER"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (symbol(last,")")) add("WITH PARSER", "WITH PARSER ", "name a full-text parser plugin", CompletionKind::Keyword, 145);
    }
    const bool yugabyte = options.language.extension == SqlExtension::YugabyteDb;
    if (standalone && yugabyte && word(last, "INDEX") && !quotedPrefix &&
        !prefix.empty() && std::string_view("NONCONCURRENTLY").substr(0, prefix.size()) == fold(prefix)) {
      keywordChoices = {"NONCONCURRENTLY"};
      expect = Expect::FixedKeywords;
      return true;
    }
    if (before.size()<6) return false;
    const bool includeAvailable=dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::SqlServer);
    const auto splitAvailable = [](const ModelDdl &ddl) {
      return ddl.object == ObjectKind::Index &&
          !ddl.predicate && !ddl.tabletCount && ddl.yugabyteSplitPoints.empty() &&
          (ddl.indexMethod.empty() || ddl.indexMethod.back() == "lsm" ||
           ddl.indexMethod.back() == "btree");
    };
    if (standalone && yugabyte && !quotedPrefix) {
      const bool afterSplit = word(last, "SPLIT");
      const bool afterAt = last >= 1 && word(last, "AT") && word(last - 1, "SPLIT");
      const bool afterCount = last >= 2 && before[last].kind == TokenKind::Number &&
                             word(last - 1, "INTO") && word(last - 2, "SPLIT");
      if ((afterSplit || afterAt || afterCount) && !openColumnList()) {
        const auto split = afterSplit ? last : afterAt ? last - 1 : last - 2;
        const auto parsed = compile(dialect, source.substr(base, before[split].range.begin - base),
                                    options.language, catalog, names);
        if (parsed->syntaxValid && parsed->model.roots.size() == 1) {
          const auto &statement = parsed->model.at(parsed->model.roots.front() - 1);
          if (statement.ddl && splitAvailable(*statement.ddl)) {
            const bool range = statement.ddl->yugabyteIndexHasRangePrefix();
            if (afterSplit || (afterAt && range) || (afterCount && !range)) {
              keywordChoices = {afterSplit ? (range ? "AT VALUES" : "INTO") : afterAt ? "VALUES" : "TABLETS"};
              expect = Expect::FixedKeywords;
              return true;
            }
          }
        }
      }
      const auto typedKeyword = fold(prefix);
      if (!typedKeyword.empty() && std::string_view("HASH").substr(0, typedKeyword.size()) == typedKeyword &&
          openColumnList() && (ident(before[last]) || symbol(last, ")"))) {
        auto partial = source.substr(base, before[last].range.end - base);
        partial += ")";
        const auto parsed = compile(dialect, std::move(partial), options.language, catalog, names);
        if (parsed->syntaxValid && parsed->model.roots.size() == 1) {
          const auto &statement = parsed->model.at(parsed->model.roots.front() - 1);
          if (statement.ddl && splitAvailable(*statement.ddl) && !statement.ddl->keys.empty() &&
              (statement.ddl->keys.front().yugabyteHashGroupSize == statement.ddl->keys.size() ||
               (statement.ddl->keys.size() == 1 &&
                statement.ddl->keys.front().yugabyteOrder == YugabyteIndexOrder::Implicit))) {
            keywordChoices = {"HASH"};
            expect = Expect::FixedKeywords;
            return true;
          }
        }
      }
      const auto point = openColumnList();
      if (point && *point >= 4 && (symbol(last, "(") || symbol(last, ","))) {
        const auto split = openingParenthesis(*point);
        if (split && *split >= 3 && word(*split - 3, "SPLIT") &&
            word(*split - 2, "AT") && word(*split - 1, "VALUES")) {
          keywordChoices = {"MINVALUE", "MAXVALUE"};
          expect = Expect::FixedKeywords;
          punctuationCompletion = true;
          return true;
        }
      }
    }
    auto tail = last;
    bool nulls = false, nullsNot = false;
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !cockroach && options.language.postgresAtLeast(15)) {
      nulls = word(last, "NULLS");
      nullsNot = last > 0 && word(last, "NOT") && word(last - 1, "NULLS");
      if (nulls) --tail;
      if (nullsNot) tail -= 2;
    }
    const bool afterHash = cockroach && word(tail, "HASH") && tail && word(tail - 1, "USING");
    const bool legacyBuckets = cockroach && before[tail].kind == TokenKind::Number && tail >= 3 &&
        symbol(tail - 1, "=") && word(tail - 2, "BUCKET_COUNT") && word(tail - 3, "WITH");
    if (standalone && includeAvailable && !quotedPrefix && (symbol(tail,")") || afterHash || legacyBuckets)) {
      const auto parsedIndex=compile(dialect,source.substr(base,before[tail].range.end-base),
                                     options.language,catalog,names);
      if (!parsedIndex->syntaxValid || parsedIndex->model.roots.size()!=1) return false;
      const auto &statement=parsedIndex->model.at(parsedIndex->model.roots.front()-1);
      if (!statement.ddl || statement.ddl->object!=ObjectKind::Index || statement.ddl->predicate)
        return false;
      keywordChoices = {"WHERE"};
      const auto &ddl = *statement.ddl;
      if (options.language.extension == SqlExtension::SpannerPostgres && !ddl.spannerIndexInterleave)
        keywordChoices.emplace_back("INTERLEAVE IN");
      if (yugabyte && splitAvailable(ddl))
        keywordChoices.push_back(ddl.yugabyteIndexHasRangePrefix() ? "SPLIT AT VALUES" : "SPLIT INTO");
      if (nulls || nullsNot) {
        if (ddl.postgresIndexNullsDistinct || !ddl.postgresIndexStorage.empty() || !ddl.tablespace.empty())
          return false;
        keywordChoices = nullsNot ? std::vector<std::string>{"DISTINCT"} :
                                   std::vector<std::string>{"DISTINCT", "NOT DISTINCT"};
        expect = Expect::FixedKeywords;
        return true;
      }
      if (cockroach) {
        const auto &index = ddl.cockroachIndex;
        const bool storage = !ddl.postgresIndexStorage.empty() || (index &&
            ((!index->legacyBucketCount && index->bucketCount) || !index->shardColumns.empty()));
        if (!storage) {
          if (ddl.includeColumns.empty() && cockroachIndexKind(ddl) == CockroachIndexPrefix::Ordinary) {
            if (!index || !index->hashSharded) keywordChoices.emplace_back("USING HASH");
            keywordChoices.insert(keywordChoices.begin(), {"STORING", "COVERING", "INCLUDE"});
          }
          keywordChoices.emplace_back("WITH");
        }
        keywordChoices.insert(keywordChoices.end(), {"VISIBLE", "NOT VISIBLE", "INVISIBLE", "VISIBILITY"});
      } else if (dialectMatches(dialect, DialectCompletionTag::PostgreSql)) {
        if (ddl.tablespace.empty()) {
          keywordChoices.insert(keywordChoices.begin(), "TABLESPACE");
          if (ddl.postgresIndexStorage.empty()) {
            keywordChoices.insert(keywordChoices.begin(), "WITH");
            if (options.language.postgresAtLeast(15) && !ddl.postgresIndexNullsDistinct) {
              if (ddl.unique) keywordChoices.insert(keywordChoices.begin(), "NULLS NOT DISTINCT");
              keywordChoices.insert(keywordChoices.begin(), "NULLS DISTINCT");
            }
          }
        }
        if (options.language.postgresAtLeast(11) && ddl.includeColumns.empty() &&
            !ddl.postgresIndexNullsDistinct && ddl.postgresIndexStorage.empty() && ddl.tablespace.empty())
          keywordChoices.insert(keywordChoices.begin(), "INCLUDE");
      } else if (ddl.includeColumns.empty()) keywordChoices.insert(keywordChoices.begin(), "INCLUDE");
      expect=Expect::FixedKeywords;
      return true;
    }
    if (!symbol(last,"(") && !symbol(last,",")) return false;
    const auto opening=openColumnList();
    if (!opening || *opening<4) return false;
    auto head=*opening;
    const bool hashGroup = standalone && yugabyte && symbol(head - 1, "(");
    if (hashGroup) --head;
    const bool includeList = standalone && includeAvailable && (word(head-1,"INCLUDE") ||
        (cockroach && (word(head-1,"STORING") || word(head-1,"COVERING"))));
    if (inlineTable) {
      if (head>=3 && word(head-2,"USING") && (word(head-1,"BTREE") || word(head-1,"HASH")))
        head-=2;
      const auto indexWord=[&](std::size_t i) { return word(i,"KEY") || word(i,"INDEX"); };
      if (head>=2 && (indexWord(head-1) || (special && specialWord(head - 1)))) --head;
      else if (head>=3 && indexWord(head-2) && ident(before[head-1])) head-=2;
      else if (head>=3 && special && specialWord(head-2) && ident(before[head-1])) head-=2;
      else return false;
      if (head && (word(head-1,"UNIQUE") || (special && specialWord(head - 1)))) --head;
      if (!head || (!symbol(head-1,",") && !symbol(head-1,"("))) return false;
    }
    std::size_t listDepth=0;
    for (std::size_t i=0;i<head;++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++listDepth;
      else if (symbol(i,")")) {
        if (!listDepth) return false;
        --listDepth;
      }
    }
    if (listDepth!=(inlineTable?1u:0u)) return false;

    const auto expectedObject=inlineTable?ObjectKind::Table:ObjectKind::Index;
    const auto fromDefinition=[&](const ModelStatement &table) {
      if (table.kind!=StatementKind::Create || !table.ddl || table.ddl->object!=expectedObject) return;
      if (!table.tables.empty() && table.tables.front().definition) {
        for (const auto &column : table.tables.front().definition->columns)
          appendCatalogColumn(column);
      } else if (inlineTable)
        for (const auto &column:table.ddl->definitions) listColumns.push_back(column.name);
      if (includeList) {
        if (cockroach && !table.tables.empty() && table.tables.front().definition &&
            table.tables.front().definition->primaryKeyKnown)
          for (const auto &column : table.tables.front().definition->primaryKey)
            assignedColumns.insert(key(column));
        for (const auto &part:table.ddl->keys) {
          if (!part.expression || part.expression>=table.expressions.size()) continue;
          const auto &expression=table.expressions[part.expression];
          if (isModelNameExpr(expression) && expression.name.size()==1)
            assignedColumns.insert(key(expression.name.front()));
        }
        for (const auto &column:table.ddl->includeColumns)
          assignedColumns.insert(key(column));
      }
    };
    if (cursorQuery) fromDefinition(*cursorQuery);
    if (listColumns.empty() && (!inlineTable || symbol(head-1,","))) {
      const auto *snapshot=declarations?static_cast<const CatalogSnapshot *>(declarations.get()):catalog;
      const auto end=inlineTable?before[head-1].range.begin:before[head].range.end;
      auto partial=source.substr(base,end-base);
      partial+=inlineTable?")":"__nvd_index_column__)";
      const auto definition=compile(dialect,std::move(partial),options.language,snapshot,names);
      if (!inlineTable && !definition->syntaxValid) return false;
      if (definition->syntaxValid && !definition->model.roots.empty())
        fromDefinition(definition->model.at(definition->model.roots.front()-1));
    }

    excludeEarlierListColumns(*opening);
    indexExpressionList = standalone && !includeList &&
                          (dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Sqlite));
    expect=Expect::ColumnList;
    return true;
  }

auto Completer::constraintColumnGrammar() -> bool {
    if (before.size() < 6 || parameterPrefix || !qualifier.empty()) return false;
    const bool columnSlot = isSymbol(before.back(), "(") || isSymbol(before.back(), ",") || nameSite.postgresPeriodColumn;
    const bool yugabyte = options.language.extension == SqlExtension::YugabyteDb;
    if (!columnSlot && !yugabyte) return false;
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    if (!word(0,"CREATE")) return false;
    std::size_t at=1;
    while (word(at,"TEMP") || word(at,"TEMPORARY") || word(at,"UNLOGGED") || word(at,"GLOBAL")) ++at;
    if (!word(at++,"TABLE")) return false;
    if (word(at,"IF") && word(at+1,"NOT") && word(at+2,"EXISTS")) at+=3;
    if (at>=before.size() || !ident(before[at++])) return false;
    while (symbol(at,".")) {
      ++at;
      if (at>=before.size() || !ident(before[at++])) return false;
    }
    if (!symbol(at,"(")) return false;
    auto list = openColumnList();
    if (!list || *list <= at + 1) return false;
    const bool hashList = yugabyte && symbol(*list - 1, "(") &&
        *list >= 3 && word(*list - 2, "KEY") && word(*list - 3, "PRIMARY");
    if (hashList) --*list;
    auto head=*list-1;
    if (word(head,"KEY")) {
      --head;
      if (!word(head,"PRIMARY") && !word(head,"FOREIGN") &&
          !(mysql(dialect) && word(head,"UNIQUE"))) return false;
    } else if (!word(head,"UNIQUE")) return false;

    std::size_t item=at+1,depth=1;
    for (auto i=item;i<head;++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")")) {
        if (depth==1) return false;
        --depth;
      } else if (depth==1 && symbol(i,",")) item=i+1;
    }
    if (depth!=1 || (item!=head && !(item+2==head && word(item,"CONSTRAINT") && ident(before[item+1]))))
      return false;

    const bool yugabyteKey = yugabyte && word(head, "PRIMARY");
    if (!columnSlot) {
      if (!yugabyteKey || hashList || quotedPrefix) return false;
      const auto last = before.size() - 1;
      if (symbol(last, ")") && symbol(*list + 1, "(")) keywordChoices = {"HASH"};
      else if (word(last, "NULLS")) keywordChoices = {"FIRST", "LAST"};
      else if (word(last, "ASC") || word(last, "DESC"))
        keywordChoices = {"NULLS FIRST", "NULLS LAST"};
      else if (ident(before[last]) && (symbol(last - 1, "(") || symbol(last - 1, ","))) {
        keywordChoices = {"ASC", "DESC", "NULLS FIRST", "NULLS LAST"};
        if (last == *list + 1) keywordChoices.push_back("HASH");
      } else return false;
      expect = Expect::FixedKeywords;
      return true;
    }

    const auto readColumns=[&](const ModelStatement &statement) {
      if (!statement.ddl || statement.kind!=StatementKind::Create || statement.ddl->object!=ObjectKind::Table)
        return;
      for (const auto &column:statement.ddl->definitions)
        if (!nameSite.postgresPeriodColumn || possiblePostgresPeriodType(resolveDeclaredType(column.type, dialect).type))
          listColumns.push_back(column.name);
    };
    if (cursorQuery) readColumns(*cursorQuery);
    if (listColumns.empty() && item>at+1) {
      const auto end=before[item-1].range.begin;
      const auto prefix=compile(dialect,source.substr(base,end-base)+")",options.language,catalog,names);
      if (prefix->syntaxValid && prefix->model.roots.size()==1)
        readColumns(prefix->model.at(prefix->model.roots.front()-1));
    }
    if (yugabyteKey) {
      for (auto i = *list + 1; i < before.size(); ++i) {
        if ((i & 63u) == 0) stop();
        if (ident(before[i]) && (symbol(i - 1, "(") || symbol(i - 1, ",")))
          assignedColumns.insert(key(canonical(before[i])));
      }
    } else {
      excludeEarlierListColumns(*list);
    }
    auto next=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t offset) { return token.range.begin<offset; });
    const auto skipComments=[&] {
      while (next!=tokens.end() && next->kind==TokenKind::Comment) ++next;
    };
    skipComments();
    while (next!=tokens.end() && next->kind==TokenKind::Symbol && next->value==",") {
      stop();
      ++next;
      skipComments();
      if (next==tokens.end() || !ident(*next)) break;
      assignedColumns.insert(key(canonical(*next++)));
      skipComments();
    }
    columnListDetail="column declared in this table";
    expect=Expect::ColumnList;
    return true;
  }

auto Completer::generatedValueSlot(const std::vector<std::string> &target, const std::string &name,
                          std::optional<std::size_t> ordinal) -> bool {
    if (quotedPrefix || !qualifier.empty() || !catalog || (!ordinal && name.empty())) return false;
    const auto table = catalog->findTable(names, target);
    if (!table || (ordinal && (!table->complete || !table->arityKnown))) return false;
    const auto wanted = key(name);
    std::size_t index = 0;
    ColumnBudget budget(*this);
    for (const auto &column : table->columns) {
      if (!budget.visit()) return false;
      if (ordinal) {
        if (column.hidden || index++ != *ordinal) continue;
      } else if (key(column.name) != wanted) continue;
      if (column.mysqlGenerated == MySqlGeneratedStorage::Ordinary) return false;
      add("DEFAULT", "DEFAULT", "生成列 · " + column.name, CompletionKind::Keyword, 170);
      if (dialectMatches(dialect, DialectCompletionTag::MariaDb))
        add("NULL", "NULL", "生成列 · " + column.name, CompletionKind::Keyword, 140);
      punctuationCompletion = true;
      expect = Expect::FixedKeywords;
      return true;
    }
    return false;
  }

auto Completer::mysqlValuesSlot(const std::vector<std::string> &target, std::size_t at) -> bool {
    if (before.empty() || (!isSymbol(before.back(), "(") && !isSymbol(before.back(), ","))) return false;
    std::vector<std::string> fields;
    if (at < before.size() && isSymbol(before[at], "(")) {
      ++at;
      while (at < before.size()) {
        if ((at & 127u) == 0) stop();
        if (!ident(before[at])) return false;
        if (fields.size() >= options.language.limits.inferredColumns) return false;
        fields.push_back(canonical(before[at++]));
        if (at == before.size() || !isSymbol(before[at], ",")) break;
        ++at;
      }
      if (at == before.size() || !isSymbol(before[at++], ")")) return false;
    }
    if (!wordAt(before, at, "VALUE") && !wordAt(before, at, "VALUES")) return false;
    ++at;
    const bool row = wordAt(before, at, "ROW");
    while (at < before.size()) {
      if (row) {
        if (!wordAt(before, at, "ROW")) return false;
        ++at;
      }
      if (at == before.size() || !isSymbol(before[at++], "(")) return false;
      std::size_t depth = 1, slot = 0;
      for (; at < before.size() && depth; ++at) {
        stop();
        if (isSymbol(before[at], "(")) ++depth;
        else if (isSymbol(before[at], ")")) --depth;
        else if (depth == 1 && isSymbol(before[at], ",")) ++slot;
      }
      if (depth == 1) {
        if (fields.empty()) return generatedValueSlot(target, {}, slot);
        return slot < fields.size() && generatedValueSlot(target, fields[slot]);
      }
      if (depth || at == before.size() || !isSymbol(before[at++], ",")) return false;
    }
    return false;
  }

auto Completer::writeColumnGrammar() -> bool {
    if (before.size() < 3 || parameterPrefix) return false;
    if (nameSite.kind == NameCompletionKind::UpdateAssignmentTarget && mysql(dialect) && cursorQuery &&
        cursorQuery->kind == StatementKind::Update && cursorQuery->tables.size() > 1) {
      // Assignment names may occur on both sides of a join. Suppress only
      // the actual bound target and retain both sources for ambiguity checks.
      for (const auto &assignment : cursorQuery->assignments) {
        stop();
        for (const auto id : assignment.targets) {
          const auto &field = cursorQuery->expressions.at(id);
          if (!field.binding || field.binding->scope != cursorQuery->id ||
              field.binding->table >= cursorQuery->tables.size() || field.name.empty()) continue;
          const auto &source = cursorQuery->tables[field.binding->table];
          assignedJoinColumns.emplace(source.sourceNameOrigin.begin, key(field.name.back()));
        }
      }
      expect = Expect::JoinedUpdateColumn;
      return true;
    }
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Word &&
             fold(before[i].value) == spelling;
    };
    const auto symbol = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Symbol &&
             before[i].value == spelling;
    };
    const bool upsert = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachUpsert);
    const auto insertWord = [&](std::size_t i) { return word(i, "INSERT") || (upsert && word(i, "UPSERT")); };
    std::size_t statement = 0, depth = 0;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if (symbol(i, "(")) ++depth;
      else if (symbol(i, ")") && depth) --depth;
      else if (symbol(i, ";") && !depth) statement = i + 1;
    }
    if (word(statement, "WITH")) {
      depth = 0;
      for (++statement; statement < before.size(); ++statement) {
        if (symbol(statement, "(")) ++depth;
        else if (symbol(statement, ")") && depth) --depth;
        else if (!depth && (insertWord(statement) || word(statement, "UPDATE"))) break;
      }
    }
    const bool insert = insertWord(statement) || (mysql(dialect) && word(statement, "REPLACE"));
    const bool update = word(statement, "UPDATE");
    if (!insert && !update) return false;
    std::size_t at = statement + 1;
    if (mysql(dialect)) {
      while (word(at, "LOW_PRIORITY") || word(at, "HIGH_PRIORITY") ||
             word(at, "DELAYED") || word(at, "IGNORE")) ++at;
    }
    if (insert && word(at, "INTO")) ++at;
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && word(at, "ONLY")) ++at;
    if (at == before.size()) return false;
    // An unfinished SET or INSERT list has no bound target yet. Keep @t
    // separate from the catalog identifier [@t], even for missing bindings.
    const bool local = sqlServerVariableAt(at);
    if (!local && !ident(before[at])) return false;
    std::vector<std::string> target{local ? before[at].value : canonical(before[at])};
    ++at;
    if (!local && dialectMatches(dialect, DialectCompletionTag::SqlServer) && symbol(at, ".") && symbol(at + 1, ".")) {
      target.emplace_back();
      ++at;
    }
    while (!local && symbol(at, ".") && at + 1 < before.size() && ident(before[at + 1])) {
      target.push_back(canonical(before[at + 1]));
      at += 2;
    }
    const bool mysqlFields = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlGeneratedColumns);
    if (mysqlFields && word(at, "PARTITION") && symbol(at + 1, "(")) {
      at += 2;
      while (at < before.size() && ident(before[at])) {
        ++at;
        if (!symbol(at, ",")) break;
        ++at;
      }
      if (!symbol(at, ")")) return false;
      ++at;
    }
    std::string alias = target.back();
    if (word(at, "AS") && at + 1 < before.size() && ident(before[at + 1])) {
      alias = canonical(before[at + 1]);
      at += 2;
    } else if (update && at + 1 < before.size() && ident(before[at]) && word(at + 1, "SET")) {
      alias = canonical(before[at++]);
    }
    bool duplicateKey = false;
    if (insert && mysqlFields) {
      if (mysqlValuesSlot(target, at)) return true;
      depth = 0;
      for (std::size_t i = at; i < before.size(); ++i) {
        stop();
        if (symbol(i, "(")) ++depth;
        else if (symbol(i, ")") && depth) --depth;
        else if (!depth && word(i, "ON") && word(i + 1, "DUPLICATE") &&
                 word(i + 2, "KEY") && word(i + 3, "UPDATE")) {
          at = i + 3;
          duplicateKey = true;
          break;
        }
      }
    }
    const bool insertList = insert && !(mysqlFields && (duplicateKey || word(at, "SET")));
    std::set<std::string> assigned;
    if (insertList) {
      if (!qualifier.empty() || !symbol(at++, "(")) return false;
      while (at < before.size()) {
        if (!ident(before[at]) || !symbol(at + 1, ",")) return false;
        assigned.insert(key(canonical(before[at])));
        at += 2;
      }
    } else {
      if (!word(at++, duplicateKey ? "UPDATE" : "SET")) return false;
      std::size_t start = at;
      depth = 0;
      for (; at < before.size(); ++at) {
        if (symbol(at, "(") || symbol(at,"[")) ++depth;
        else if ((symbol(at, ")") || symbol(at,"]")) && depth) --depth;
        else if (!depth && (word(at, "WHERE") || word(at, "FROM") ||
                            word(at, "RETURNING") || word(at, "OUTPUT") ||
                            word(at, "ORDER") || word(at, "LIMIT"))) return false;
        else if (!depth && symbol(at, ",")) {
          // Only record syntactically simple assignments. Tuple assignment
          // and qualified multi-table UPDATE stay with ordinary completion.
          std::size_t column = start;
          if (mysql(dialect) && ident(before[start]) && symbol(start + 1, "."))
            column += 2;
          if (column + 1 >= at || !ident(before[column]) || !symbol(column + 1, "="))
            return false;
          assigned.insert(key(canonical(before[column])));
          start = at + 1;
        }
      }
      if (start != before.size()) {
        if (mysqlFields && symbol(before.size() - 1, "=")) {
          const auto column = before.size() - 2;
          const bool qualified = column == start + 2 && ident(before[start]) && symbol(start + 1, ".") &&
                                 relationKey(canonical(before[start])) == relationKey(alias);
          if ((start == column || qualified) && ident(before[column]))
            return generatedValueSlot(target, canonical(before[column]));
        }
        if (!mysql(dialect) || qualifier.size() != 1 || start + 2 != before.size() ||
            relationKey(qualifier.front()) != relationKey(alias)) return false;
      }
    }
    if (cursorQuery && cursorQuery->targetReference &&
        cursorQuery->targetReference->name == target &&
        cursorQuery->kind == (insert ? StatementKind::Insert : StatementKind::Update)) {
      const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
      const auto record = [&](const std::string &column) {
        if (column != identifierMarker) assigned.insert(key(column));
      };
      if (insertList)
        for (const auto &column : cursorQuery->columns) record(column);
      else if (!duplicateKey)
        for (const auto &assignment : cursorQuery->assignments)
          for (auto id : assignment.targets) {
            const auto &column = cursorQuery->expressions.at(id);
            if (!column.name.empty() && (column.name.size() == 1 || relationKey(column.name.front()) == relationKey(alias)))
              record(column.name.back());
          }
      if (cursorQuery->target) target = cursorQuery->target->name;
    }
    columnListTarget = std::move(target);
    mysqlWriteSlot = mysqlFields;
    sqlServerLocalWriteTarget = local;
    assignedColumns = std::move(assigned);
    expect = Expect::WriteColumn;
    return true;
  }

auto Completer::outputIntoGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || parameterPrefix) return false;
    std::optional<std::size_t> destination;
    bool dml=false, output=false, merge=false;
    std::size_t depth=0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(")) ++depth;
      else if (isSymbol(token,")") && depth) --depth;
      else if (!depth) {
        if (isSymbol(token,";") ||
            (!merge && (wordAt(before,i,"SELECT") || wordAt(before,i,"VALUES") || wordAt(before,i,"DEFAULT"))) ||
            (destination && (wordAt(before,i,"WHERE") || wordAt(before,i,"FROM")))) {
          dml=output=merge=false;
          destination.reset();
        } else if (wordAt(before,i,"MERGE")) {
          dml=merge=true;
        } else if (wordAt(before,i,"INSERT") || wordAt(before,i,"UPDATE") || wordAt(before,i,"DELETE")) {
          dml=true;
        } else if (dml && wordAt(before,i,"OUTPUT")) {
          output=true;
          destination.reset();
        } else if (output && wordAt(before,i,"INTO")) {
          output=false;
          destination=i+1;
        }
      }
    }
    if (!destination) return false;
    auto at=*destination;
    std::vector<std::string> target;
    const bool local = sqlServerVariableAt(at);
    if (local) target.push_back(before[at++].value);
    while (!local && at<before.size() && ident(before[at])) {
      target.push_back(canonical(before[at++]));
      if (at==before.size() || !isSymbol(before[at],".")) break;
      ++at;
    }
    if (at==before.size()) {
      if (!target.empty() && qualifier.empty()) return false;
      objectKind=CatalogObjectKind::Table;
      expect=Expect::CatalogObject;
      return true;
    }
    const auto open=openColumnList();
    if (target.empty() || !open || at!=*open) return false;
    for (auto i=at+1;i<before.size();i+=2)
      assignedColumns.insert(key(canonical(before[i])));
    bool comma=false;
    for (const auto &token:tokens) {
      if (token.range.begin<result.replacement.end || token.kind==TokenKind::Comment) continue;
      stop();
      if (isSymbol(token,",")) comma=true;
      else if (comma && ident(token)) {
        assignedColumns.insert(key(canonical(token)));
        comma=false;
      } else break;
    }
    columnListTarget=std::move(target);
    sqlServerLocalWriteTarget = local;
    expect=Expect::WriteColumn;
    return true;
  }

auto Completer::referenceColumnGrammar() -> bool {
    const auto open = openColumnList();
    if (!open || *open < 2) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == spelling;
    };
    if (!word(0,"CREATE") && !word(0,"ALTER")) return false;
    std::size_t table = 1;
    if (word(0,"CREATE"))
      while (word(table,"GLOBAL") || word(table,"TEMPORARY") || word(table,"TEMP") || word(table,"UNLOGGED"))
        ++table;
    if (!word(table,"TABLE")) return false;
    std::vector<std::string> target;
    auto at = *open;
    while (at > table + 1 && ident(before[at - 1])) {
      target.push_back(canonical(before[--at]));
      if (at <= table + 1 || before[at - 1].kind != TokenKind::Symbol || before[at - 1].value != ".")
        break;
      --at;
    }
    if (target.empty() || !at || !word(at - 1,"REFERENCES")) return false;
    std::reverse(target.begin(), target.end());
    columnListTarget = std::move(target);
    const auto end = before.size() - std::size_t(nameSite.postgresPeriodColumn);
    for (auto i = *open + 1; i < end; i += 2)
      assignedColumns.insert(key(canonical(before[i])));
    expect = Expect::ReferenceColumn;
    return true;
  }

auto Completer::sqlServerWriteTable() const -> std::shared_ptr<const TableDefinition> {
    const auto lookup = [&](const NameResolutionContext &context) {
      const auto *binding = sqlServerLocalTableBinding(context, columnListTarget.front());
      return binding && !binding->readOnly ? binding->definition : nullptr;
    };
    if (routineQueryContext) return lookup(*routineQueryContext);
    if (!routineHeader) return lookup(names);
    // An unfinished procedure statement may not have a query model yet.
    // The routine probe retains only declarations visible before the cursor.
    NameResolutionContext context;
    context.sqlServerTables = routine.sqlServerLocalTables;
    context.sqlServerScalarCaseSensitive = names.sqlServerScalarCaseSensitive;
    return lookup(context);
  }

void Completer::targetColumns() {
    if (columnListTarget.empty() || nameSite.informixRemoteRelation) return;
    if (sqlServerTriggerBody() && sqlServerTriggerRowsetName(columnListTarget)) return;
    const auto *snapshot=alterActions?static_cast<const CatalogSnapshot *>(alterActions.get()):catalog;
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && columnListTarget.size() == 3 && columnListTarget[1].empty()) {
      columnListTarget = sqlServerRelationCatalogName(columnListTarget, names, snapshot);
      if (columnListTarget.empty()) return;
    }
    std::optional<NameResolutionContext> scoped;
    if (nameSite.informixDatabase) {
      scoped = names;
      scoped->database = *nameSite.informixDatabase;
    }
    const auto &lookup = scoped ? *scoped : names;
    const bool googleStream = nameSite.spannerStreamSelectedColumns &&
                              options.language.extension == SqlExtension::Spanner;
    const bool googleTtl = nameSite.ttlColumns && options.language.extension == SqlExtension::Spanner;
    const auto table = [&]() -> std::optional<TableDefinition> {
      if (sqlServerLocalWriteTarget || !snapshot) return {};
      if (googleStream || googleTtl)
        return findSpannerGoogleRelation(*snapshot, names, columnListTarget, [&] { stop(); });
      // A synonym is a valid DML target, but is not the physical subject
      // of ALTER TABLE, CREATE INDEX or a foreign-key definition.
      if (expect == Expect::WriteColumn &&
          hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym) &&
          (wordAt(before, 0, "INSERT") || wordAt(before, 0, "UPDATE") || wordAt(before, 0, "MERGE")))
        return ScriptContext::resolveOracleRelationIn(*snapshot, lookup, columnListTarget).table;
      return snapshot->findTable(lookup, columnListTarget);
    }();
    std::unordered_set<std::string> googleSelected;
    if (googleStream)
      for (const auto &column : *nameSite.spannerStreamSelectedColumns) googleSelected.insert(asciiUpper(column));
    const auto local = sqlServerLocalWriteTarget ? sqlServerWriteTable() : nullptr;
    const auto *definition = local ? local.get() : table ? &*table : nullptr;
    if (!definition) return;
    const bool reference = expect == Expect::ReferenceColumn;
    const auto primaryFields = reference || (mysql(dialect) && expect == Expect::WriteColumn)
        ? completionPrimaryKey(*definition) : std::set<std::string>{};
    ColumnBudget budget(*this);
    for (const auto &column : definition->columns) {
      if (!budget.visit()) break;
      const bool computed = column.mysqlGenerated != MySqlGeneratedStorage::Ordinary;
      if (mysqlWriteSlot && computed && prefix.empty()) continue;
      if (assignedColumns.count(key(column.name)) || (googleStream && googleSelected.count(asciiUpper(column.name))) ||
          (nameSite.spannerStreamSelectedColumns && (postgresGeneratedColumn(column.postgresGenerated) ||
           std::find(definition->primaryKey.begin(), definition->primaryKey.end(), column.name) != definition->primaryKey.end())) ||
          (generationExpressionSlot && postgresGeneratedColumn(column.postgresGenerated)) ||
          (nameSite.postgresPeriodColumn && !possiblePostgresPeriodType(
              column.sqlType ? *column.sqlType : categoryType(column.type))) ||
          (nameSite.ttlColumns && (dialectMatches(dialect, DialectCompletionTag::TiDb)
              ? !possibleTiDbTtlColumn(column.type, column.sqlType.get())
              : !possibleSpannerTtlColumn(column.sqlType.get())))) continue;
      if (!budget.accept(column.name)) continue;
      const bool primary = !primaryFields.empty() && primaryFields.count(columnKey(column.name));
      const int priority = primary ? (reference ? 145 : 131) : 130;
      const auto generated = mysqlWriteSlot && computed ? " · 生成列 · DEFAULT" :
          column.postgresGenerated == PostgresGeneratedStorage::Virtual ? " · virtual generated" :
          column.postgresGenerated == PostgresGeneratedStorage::Stored ? " · stored generated" : "";
      add(column.name, spelling(column.name, quotedPrefix),
          columnListTarget.back() + " · " + valueTypeName(column.type) + (primary ? " · primary key" : "") + generated,
          CompletionKind::Column, priority, std::string::npos, 0, result.replacement, column.name, column.comment);
    }
  }

auto Completer::alterTableGrammar() -> bool {
    const auto word=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==spelling;
    };
    const auto symbol=[&](std::size_t i,std::string_view spelling) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==spelling;
    };
    const auto identifier=[&](std::size_t i) { return i<before.size() && ident(before[i]); };
    const auto keywords=[&](std::vector<std::string> choices) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty()) keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    if (!word(0,"ALTER") || !word(1,"TABLE") || parameterPrefix) return false;
    const bool pg=dialectMatches(dialect, DialectCompletionTag::PostgreSql), ms=dialectMatches(dialect, DialectCompletionTag::SqlServer);
    const bool nativePg = pg && usesCoreSqlGrammar(options.language.extension);
    const bool maria=dialectMatches(dialect, DialectCompletionTag::MariaDb), tidb=dialectMatches(dialect, DialectCompletionTag::TiDb);
    const bool tableGuard=pg || maria || options.language.extension == SqlExtension::Dameng;
    const bool dropGuard=tableGuard || tidb ||
        (ms && (options.language.extension != SqlExtension::None || options.language.sqlServerAtLeast(13)));
    const bool family=mysql(dialect), ora=dialectMatches(dialect, DialectCompletionTag::Oracle), sqlite=dialectMatches(dialect, DialectCompletionTag::Sqlite);
    const bool mysqlSpecialIndexes =
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex);
    std::size_t at=2;
    if (tableGuard && word(at,"IF")) {
      if (at+1==before.size()) return keywords({"EXISTS"});
      if (!word(at+1,"EXISTS")) return false;
      at+=2;
    } else if (tableGuard && at==before.size() && !quotedPrefix && qualifier.empty()) {
      add("IF EXISTS","IF EXISTS","ALTER TABLE clause",CompletionKind::Keyword,135);
    }
    const bool only = nativePg && word(at, "ONLY");
    if (only) ++at;
    else if (nativePg && at == before.size() && !quotedPrefix && qualifier.empty())
      add("ONLY", "ONLY", "ALTER TABLE inheritance scope", CompletionKind::Keyword, 135);
    if (pg && options.language.extension == SqlExtension::None && at == 2 && before.size() == 2 &&
        !quotedPrefix && qualifier.empty())
      add("ALL IN TABLESPACE", "ALL IN TABLESPACE", "ALTER TABLE tablespace selection", CompletionKind::Keyword, 135);
    const bool wrapped = only && symbol(at, "(");
    if (wrapped) ++at;
    std::vector<std::string> target;
    while (identifier(at)) {
      target.push_back(canonical(before[at++]));
      if (!symbol(at,".")) break;
      ++at;
      if (!identifier(at)) return false;
    }
    if (target.empty()) return false;
    if (wrapped) {
      if (!symbol(at, ")")) return false;
      ++at;
    }
    if (nativePg && !only && symbol(at, "*")) ++at;
    if (nameSite.postgresPeriodColumn) {
      columnListTarget = std::move(target);
      expect = Expect::WriteColumn;
      return true;
    }
    auto action=at;
    std::size_t depth=0;
    const bool partitionAction = dialectMatches(dialect, DialectCompletionTag::MySql) && word(at + 1, "PARTITION");
    for (std::size_t i=action;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")") && depth) --depth;
      else if (!depth && symbol(i,",") && !partitionAction) action=i+1;
    }
    if (pg && options.language.extension == SqlExtension::None && word(action, "SET") &&
        action + 1 == before.size()) {
      std::vector<std::string> choices{"LOGGED", "UNLOGGED", "WITHOUT CLUSTER", "TABLESPACE"};
      if (options.language.postgresAtLeast(15)) choices.emplace_back("ACCESS METHOD");
      return keywords(std::move(choices));
    }
    const bool nativeSqlServer = ms && options.language.extension == SqlExtension::None;
    if (nativeSqlServer && word(at, "WITH")) {
      if (before.size() == at + 1) return keywords({"CHECK", "NOCHECK"});
      if (before.size() == at + 2 && (word(at + 1, "CHECK") || word(at + 1, "NOCHECK")))
        return keywords({"ADD", "CHECK CONSTRAINT", "NOCHECK CONSTRAINT"});
    }
    const bool spannerGoogle = options.language.extension == SqlExtension::Spanner;
    const bool spannerPg = options.language.extension == SqlExtension::SpannerPostgres;
    // An empty column name is a confirmed absence; a missing snapshot is unknown.
    std::optional<bool> hasPolicy;
    if ((spannerGoogle || spannerPg) && catalog && action == at && action + 1 >= before.size() &&
        qualifier.empty() && !quotedPrefix) {
      const auto table = spannerGoogle ? findSpannerGoogleRelation(*catalog, names, target, [&] { stop(); })
                                       : catalog->findTable(names, target);
      if (table && table->spannerTtlColumn) hasPolicy = !table->spannerTtlColumn->empty();
    }
    if (action==before.size() && qualifier.empty() && !quotedPrefix) {
      if (isDorisGrammar(options.language.extension))
        return keywords({"ADD COLUMN", "DROP COLUMN", "MODIFY COLUMN", "ORDER BY", "RENAME COLUMN",
                         "ADD INDEX", "DROP INDEX"});
      std::vector<std::string> choices{ms?"ADD":"ADD COLUMN","DROP COLUMN"};
      if (!sqlite) choices.push_back("ADD CONSTRAINT");
      if (family) choices.emplace_back("COMMENT");
      if (nativeSqlServer && action == at)
        choices.insert(choices.end(), {"CHECK CONSTRAINT", "NOCHECK CONSTRAINT", "WITH CHECK", "WITH NOCHECK", "SWITCH"});
      if (ora && action == at && (options.language.extension == SqlExtension::None ||
                                  options.language.extension == SqlExtension::Dameng))
        choices.insert(choices.end(), {"ENABLE CONSTRAINT", "DISABLE CONSTRAINT"});
      if (dialectMatches(dialect, DialectCompletionTag::MySql) && options.language.extension == SqlExtension::None)
        choices.insert(choices.end(), {"ENABLE KEYS", "DISABLE KEYS", "FORCE", "DEFAULT CHARACTER SET",
                                      "DEFAULT COLLATE", "CONVERT TO CHARACTER SET"});
      if (mysqlSpecialIndexes)
        choices.insert(choices.end(), {"ADD FULLTEXT INDEX", "ADD SPATIAL INDEX"});
      if (featureStatus(dialect, options.language, SqlFeature::MySqlOnlineDdl) == FeatureStatus::Available)
        choices.insert(choices.end(), {"ALGORITHM", "LOCK"});
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlAlterIndex))
        choices.insert(choices.end(), {"ADD INDEX", "ADD UNIQUE INDEX", "DROP INDEX", "RENAME INDEX"});
      else if (options.language.extension == SqlExtension::StarRocks)
        choices.insert(choices.end(), {"ADD INDEX", "DROP INDEX"});
      if (pg || ms || family || options.language.extension == SqlExtension::Dameng)
        choices.emplace_back("ALTER COLUMN");
      if (nativePg)
        choices.insert(choices.end(), {"ENABLE ROW LEVEL SECURITY", "DISABLE ROW LEVEL SECURITY",
            "FORCE ROW LEVEL SECURITY", "NO FORCE ROW LEVEL SECURITY", "ENABLE TRIGGER", "DISABLE TRIGGER",
            "ENABLE RULE", "DISABLE RULE", "ENABLE ALWAYS", "ENABLE REPLICA", "REPLICA IDENTITY"});
      if (pg && options.language.extension == SqlExtension::None) {
        choices.insert(choices.end(), {"CLUSTER ON", "SET WITHOUT CLUSTER", "SET LOGGED", "SET UNLOGGED", "SET TABLESPACE"});
        if (options.language.postgresAtLeast(15)) choices.emplace_back("SET ACCESS METHOD");
      }
      if (dialectMatches(dialect, DialectCompletionTag::MySql) && options.language.extension == SqlExtension::None)
        choices.emplace_back("DROP FOREIGN KEY");
      if (nativePg && options.language.postgresAtLeast(10) && action == at)
        choices.insert(choices.end(), {"ATTACH PARTITION", "DETACH PARTITION"});
      if (!ms && !spannerPg) choices.push_back("RENAME COLUMN");
      if (action == at && (spannerGoogle || spannerPg)) {
        if (hasPolicy != true) choices.emplace_back(spannerGoogle ? "ADD ROW DELETION POLICY" : "ADD TTL");
        if (hasPolicy != false) {
          choices.emplace_back(spannerGoogle ? "REPLACE ROW DELETION POLICY" : "ALTER TTL");
          choices.emplace_back(spannerGoogle ? "DROP ROW DELETION POLICY" : "DROP TTL");
        }
      }
      if (family || ora) choices.push_back(ora?"MODIFY":"MODIFY COLUMN");
      if (family) choices.push_back("CHANGE COLUMN");
      if (dialectMatches(dialect, DialectCompletionTag::MySql) && action == at) {
        using Kind = PartitionOperationKind;
        choices.push_back("PARTITION BY");
        for (const auto kind : {Kind::Remove, Kind::Add, Kind::Reorganize, Kind::Coalesce, Kind::Drop, Kind::Truncate,
                                Kind::Analyze, Kind::Check, Kind::Optimize, Kind::Rebuild, Kind::Repair,
                                Kind::Exchange, Kind::DiscardTablespace, Kind::ImportTablespace})
          choices.push_back(partitionOperationName(kind));
      }
      return keywords(std::move(choices));
    }
    if (dialectMatches(dialect, DialectCompletionTag::MySql) && action == at) {
      if (word(at, "PARTITION")) {
        if (at + 1 == before.size()) return keywords({"BY"});
        if (at + 2 == before.size() && word(at + 1, "BY"))
          return keywords({"RANGE", "LIST", "HASH", "KEY", "LINEAR"});
      }
      if (word(at, "REMOVE") && at + 1 == before.size()) return keywords({"PARTITIONING"});
      if (at + 1 == before.size()) {
        for (const std::string_view command : {"COALESCE", "REORGANIZE", "TRUNCATE", "ANALYZE", "CHECK", "OPTIMIZE",
                                               "REBUILD", "REPAIR", "EXCHANGE", "DISCARD", "IMPORT"})
          if (word(at, command)) return keywords({"PARTITION"});
      }
      if (word(at + 1, "PARTITION")) {
        if (at + 2 == before.size()) {
          if (word(at, "ADD")) return keywords({"PARTITIONS"});
          if (!word(at, "DROP") && !word(at, "COALESCE") && !word(at, "EXCHANGE") && !word(at, "REORGANIZE"))
            return keywords({"ALL"});
        }
        if ((word(at, "ADD") && symbol(at + 2, "(") && at + 3 == before.size()) ||
            (word(at, "REORGANIZE") && symbol(before.size() - 1, "(") && word(before.size() - 2, "INTO")))
          return keywords({"PARTITION"});
        if (word(at, "REORGANIZE") && identifier(before.size() - 1) &&
            (at + 3 == before.size() || symbol(before.size() - 2, ",")))
          return keywords({"INTO"});
        if (word(at, "EXCHANGE") && identifier(at + 2)) {
          if (at + 3 == before.size()) return keywords({"WITH TABLE"});
          if (at + 4 == before.size() && word(at + 3, "WITH")) return keywords({"TABLE"});
          if (word(at + 4, "TABLE")) {
            auto end = at + 5;
            while (identifier(end)) {
              ++end;
              if (!symbol(end, ".")) break;
              ++end;
            }
            if (end == before.size() && (end == at + 5 || symbol(end - 1, ".")))
              return false; // Let the exchange target's parser site restrict candidates to tables.
            if (end == before.size()) return keywords({"WITH VALIDATION", "WITHOUT VALIDATION"});
            if (end + 1 == before.size() && (word(end, "WITH") || word(end, "WITHOUT")))
              return keywords({"VALIDATION"});
          }
        }
        if ((word(at, "DISCARD") || word(at, "IMPORT")) && identifier(before.size() - 1))
          return keywords({"TABLESPACE"});
      }
    }
    if (pg && usesCoreSqlGrammar(options.language.extension)) {
      auto suffix = action + 1;
      if (word(action, "NO")) {
        if (suffix == before.size()) return keywords({"FORCE ROW LEVEL SECURITY"});
        if (word(suffix, "FORCE")) ++suffix;
      }
      if (word(action, "ENABLE") || word(action, "DISABLE") || word(action, "FORCE") ||
          (word(action, "NO") && word(action + 1, "FORCE"))) {
        if (suffix == before.size()) return keywords({"ROW LEVEL SECURITY"});
        if (suffix + 1 == before.size() && word(suffix, "ROW"))
          return keywords({"LEVEL SECURITY"});
        if (suffix + 2 == before.size() && word(suffix, "ROW") && word(suffix + 1, "LEVEL"))
          return keywords({"SECURITY"});
      }
    }
    const auto columns=[&](std::vector<std::string> choices) {
      if (!qualifier.empty()) return false;
      if (action>at) {
        const auto end=before[action-1].range.begin;
        const auto completed=compile(dialect,source.substr(base,end-base),options.language,catalog,names);
        if (completed->ok() && completed->model.roots.size()==1) {
          auto overlay=std::make_unique<ScriptContext>(dialect,catalog,names);
          if (!overlay->observe(completed->model,completed->model.roots.front()))
            alterActions=std::move(overlay);
        }
      }
      if (!quotedPrefix)
        for (const auto &choice:choices)
          add(choice,choice,"ALTER TABLE clause",CompletionKind::Keyword,135);
      columnListTarget=std::move(target);
      expect=Expect::WriteColumn;
      return true;
    };
    const bool drop=word(action,"DROP"), alter=word(action,"ALTER"), rename=word(action,"RENAME");
    const bool modify=word(action,"MODIFY"), change=word(action,"CHANGE");
    if (nameSite.mysqlPlacementAnchor) {
      for (const auto &column : nameSite.mysqlPlacementExcluded) assignedColumns.insert(key(column));
      punctuationCompletion = true;
      return columns({});
    }
    if (isDorisGrammar(options.language.extension) && nameSite.kind == NameCompletionKind::TableColumn &&
        (word(action, "ORDER") || word(before.size() - 1, "AFTER"))) {
      for (const auto &column : nameSite.dorisExcludedColumns) assignedColumns.insert(key(column));
      return columns({});
    }
    const bool addColumn=word(action,"ADD");
    if (action == at && action + 1 == before.size() && qualifier.empty() && !quotedPrefix) {
      const bool allowAdd = addColumn && hasPolicy != true;
      const bool allowDrop = drop && hasPolicy != false;
      if (spannerPg && (allowAdd || allowDrop || (alter && hasPolicy != false)))
        add("TTL", "TTL", "Spanner retention policy", CompletionKind::Keyword, 145);
      if (spannerGoogle) {
        if (word(action, "REPLACE")) {
          if (hasPolicy == false) return keywords({});
          return keywords({"ROW DELETION POLICY"});
        }
        if (allowAdd || allowDrop)
          add("ROW DELETION POLICY", "ROW DELETION POLICY", "Spanner retention policy", CompletionKind::Keyword, 145);
      }
    }
    if (drop && nativeSqlServer && action + 1 == before.size())
      return keywords({"COLUMN", "CONSTRAINT"});
    if (drop && dialectMatches(dialect, DialectCompletionTag::MySql) && options.language.extension == SqlExtension::None) {
      if (action + 1 == before.size() && qualifier.empty() && !quotedPrefix)
        add("FOREIGN KEY", "FOREIGN KEY ", "foreign key constraint", CompletionKind::Keyword, 145);
      if (word(action + 1, "FOREIGN") && action + 2 == before.size()) return keywords({"KEY"});
    }
    if (alter && action + 1 == before.size() && qualifier.empty() && !quotedPrefix &&
        featureStatus(dialect, options.language, SqlFeature::MySqlIndexVisibility) == FeatureStatus::Available) {
      add("INDEX", "INDEX ", "index visibility", CompletionKind::Keyword, 150);
      if (dialectMatches(dialect, DialectCompletionTag::MariaDb))
        add("KEY", "KEY ", "ignore index", CompletionKind::Keyword, 145);
    }
    if ((addColumn || drop) && action + 1 == before.size() && qualifier.empty() &&
        !quotedPrefix && isOlapExtension(options.language.extension))
      add("INDEX", "INDEX ", isDorisGrammar(options.language.extension) ? "Doris / SelectDB table index" :
          "StarRocks table index", CompletionKind::Keyword, 150);
    if ((addColumn || drop || rename) && action + 1 == before.size() && qualifier.empty() &&
        !quotedPrefix && hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlAlterIndex)) {
      add("INDEX", "INDEX ", "table index", CompletionKind::Keyword, 150);
      add("KEY", "KEY ", "table index", CompletionKind::Keyword, 145);
      if (addColumn) add("UNIQUE INDEX", "UNIQUE INDEX ", "unique table index", CompletionKind::Keyword, 145);
    }
    if (mysqlSpecialIndexes && addColumn && qualifier.empty()) {
      const auto kind = action + 1;
      const bool fulltext = word(kind, "FULLTEXT");
      if (kind == before.size() && !quotedPrefix) {
        add("FULLTEXT", "FULLTEXT ", "full-text index", CompletionKind::Keyword, 145);
        add("SPATIAL", "SPATIAL ", "spatial index", CompletionKind::Keyword, 145);
      }
      if (fulltext || word(kind, "SPATIAL")) {
        auto opening = kind + 1;
        if (opening == before.size()) return keywords({"INDEX", "KEY"});
        if (word(opening, "INDEX") || word(opening, "KEY")) ++opening;
        if (identifier(opening)) ++opening;
        const auto last = before.size() - 1;
        if (!symbol(opening, "(")) return false;
        if (depth == 0 && fulltext && !quotedPrefix) {
          if (symbol(last, ")")) return keywords({"WITH PARSER"});
          if (word(last, "WITH") && symbol(last - 1, ")")) return keywords({"PARSER"});
        }
        if (openColumnList() == opening && (symbol(last, "(") || symbol(last, ","))) {
          const auto columnsFrom = [&](const ModelStatement &statement) {
            if (statement.kind != StatementKind::Alter || !statement.ddl ||
                statement.ddl->name != target || statement.tables.empty()) return false;
            const auto &table = statement.tables.back();
            if (table.definition)
              for (const auto &column : table.definition->columns) {
                stop();
                if (listColumns.size() >= options.maxCatalogEntries) {
                  result.truncated = true;
                  break;
                }
                listColumns.push_back(column.name);
              }
            return true;
          };
          if (!cursorQuery || !columnsFrom(*cursorQuery)) {
            auto prefixSql = source.substr(base, before.back().range.end - base);
            prefixSql += " __nvd_index_column__)";
            const auto partial = compile(dialect, std::move(prefixSql), options.language, catalog, names);
            if (partial->syntaxValid && partial->model.roots.size() == 1)
              columnsFrom(partial->model.at(partial->model.roots.front() - 1));
          }
          excludeEarlierListColumns(opening);
          expect = Expect::ColumnList;
          return true;
        }
        return false;
      }
    }
    if (dialectMatches(dialect, DialectCompletionTag::MySql) && action == at && action + 1 == before.size() &&
        (drop || addColumn) && qualifier.empty() && !quotedPrefix)
      add("PARTITION", "PARTITION", "partition operation", CompletionKind::Keyword, 145);
    if ((!drop && !alter && !rename && !modify && !change && !addColumn) ||
        (alter && !pg && !ms && !family) || (rename && ms) ||
        (modify && !ora && !family) || (change && !family)) return false;
    auto slot=action+1;
    const bool explicitColumn=word(slot,"COLUMN");
    if (explicitColumn) ++slot;
    const bool addGuard=tableGuard || (tidb && explicitColumn);
    if (addColumn && addGuard && word(slot,"IF")) {
      if (slot+1==before.size()) return keywords({"NOT EXISTS"});
      if (!word(slot+1,"NOT")) return false;
      if (slot+2==before.size()) return keywords({"EXISTS"});
      if (!word(slot+2,"EXISTS")) return false;
      slot+=3;
      if (slot==before.size()) {
        expect=Expect::ObjectDeclaration;
        return true;
      }
    }
    const bool replacementGuard = (modify || change) &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlGuardedColumnReplacement);
    if (replacementGuard && word(slot,"IF")) {
      if (slot+1==before.size()) return keywords({"EXISTS"});
      if (!word(slot+1,"EXISTS")) return false;
      slot += 2;
    }
    if (drop && dropGuard && word(slot,"IF")) {
      if (slot+1==before.size()) return keywords({"EXISTS"});
      if (!word(slot+1,"EXISTS")) return false;
      slot+=2;
    }
    if (drop && slot==before.size()) {
      if (explicitColumn)
        return columns(dropGuard && slot==action+2?std::vector<std::string>{"IF EXISTS"}:std::vector<std::string>{});
      if (sqlite && !explicitColumn) return keywords({"COLUMN"});
      if (slot!=action+1) return columns({});
      std::vector<std::string> choices{"COLUMN","CONSTRAINT"};
      if (family) choices.push_back("PRIMARY KEY");
      if (dropGuard) choices.push_back("IF EXISTS");
      return columns(std::move(choices));
    }
    if (drop && !explicitColumn && (word(slot,"CONSTRAINT") || word(slot,"PRIMARY")))
      return false;
    if (rename && !explicitColumn) {
      if (slot==before.size())
        return pg?columns({"COLUMN","TO"}):keywords({"COLUMN","TO"});
      if (word(slot,"TO")) {
        expect=Expect::ObjectDeclaration;
        return true;
      }
    }
    if (modify && ora && symbol(slot,"(")) {
      ++slot;
      // Oracle grouped MODIFY entries start after the opening parenthesis or
      // the last comma in that same group, outside type/default expressions.
      std::size_t nesting=1;
      for (auto i=slot;i<before.size() && nesting;++i) {
        if (symbol(i,"(")) ++nesting;
        else if (symbol(i,")")) --nesting;
        else if (nesting==1 && symbol(i,",")) slot=i+1;
      }
    }
    if (slot==before.size() && (alter || rename || modify || change)) {
      if (alter && ms && !explicitColumn) return keywords({"COLUMN"});
      std::vector<std::string> choices;
      const bool guarded = replacementGuard && slot > action + 1 + std::size_t(explicitColumn);
      if (!explicitColumn && !ora && !guarded) choices.emplace_back("COLUMN");
      if (replacementGuard && !guarded) choices.emplace_back("IF EXISTS");
      return columns(std::move(choices));
    }
    if (!identifier(slot)) {
      if (addColumn && slot==before.size()) {
        if (addGuard)
          return explicitColumn?keywords({"IF NOT EXISTS"}):keywords({"COLUMN","CONSTRAINT","IF NOT EXISTS"});
        if (!explicitColumn)
          return ms?keywords({"CONSTRAINT"}):sqlite?keywords({"COLUMN"}):keywords({"COLUMN","CONSTRAINT"});
        expect=Expect::ObjectDeclaration;
        return true;
      }
      return false;
    }
    const bool canSetGeneration = featureStatus(dialect, options.language,
        SqlFeature::PostgresSetGenerationExpression) == FeatureStatus::Available;
    const bool canDropGeneration = featureStatus(dialect, options.language,
        SqlFeature::PostgresDropGenerationExpression) == FeatureStatus::Available;
    if (slot+1==before.size() && qualifier.empty()) {
      if (drop && pg) return keywords({"CASCADE","RESTRICT"});
      if (rename && (explicitColumn || pg)) return keywords({"TO"});
      if (alter && pg) {
        std::vector<std::string> choices{"TYPE","SET DATA TYPE","SET DEFAULT","DROP DEFAULT","SET NOT NULL","DROP NOT NULL"};
        if (canSetGeneration) choices.push_back("SET EXPRESSION AS");
        if (canDropGeneration) choices.push_back("DROP EXPRESSION");
        return keywords(std::move(choices));
      }
      if (alter && family) return keywords({"SET DEFAULT","DROP DEFAULT"});
      if (change) { expect=Expect::ObjectDeclaration; return true; }
    }
    if (alter && (pg || family) && (word(slot+1,"SET") || word(slot+1,"DROP"))) {
      const bool setting = word(slot+1, "SET");
      if (slot+2==before.size()) {
        if (!pg) return keywords({"DEFAULT"});
        std::vector<std::string> choices{"DEFAULT", "NOT NULL"};
        if (setting) choices.push_back("DATA TYPE");
        if (setting ? canSetGeneration : canDropGeneration)
          choices.push_back(setting ? "EXPRESSION AS" : "EXPRESSION");
        return keywords(std::move(choices));
      }
      if (word(slot+2, "EXPRESSION")) {
        if (setting && canSetGeneration) {
          if (slot+3==before.size()) return keywords({"AS"});
          if (word(slot+3, "AS") && symbol(slot+4, "(") && depth) {
            generationExpressionSlot = true;
            assignedColumns.insert(key(canonical(before[slot])));
            return columns({});
          }
        } else if (!setting && canDropGeneration) {
          if (slot+3==before.size()) return keywords({"IF EXISTS"});
          if (word(slot+3, "IF") && slot+4==before.size()) return keywords({"EXISTS"});
        }
      }
      if (pg && slot+3==before.size() && word(slot+1,"SET") && word(slot+2,"DATA"))
        return keywords({"TYPE"});
      if (pg && slot+3==before.size() && word(slot+2,"NOT")) return keywords({"NULL"});
    }
    auto type=slot+1;
    if (change && identifier(type)) ++type;
    if ((alter && ms) || modify || addColumn || (change && type==slot+2)) {
      if (type+2*qualifier.size()!=before.size()) return false;
      if (addColumn && (word(slot,"CONSTRAINT") || word(slot,"PRIMARY") || word(slot,"FOREIGN") ||
                        word(slot,"CHECK") || word(slot,"UNIQUE"))) return false;
      expect=Expect::Type;
      return true;
    }
    if (addColumn || (rename && word(slot+1,"TO"))) {
      expect=Expect::ObjectDeclaration;
      return true;
    }
    return false;
  }

} // namespace quesail::sql::compiler::completion_detail
