#include "completion_internal.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::completion_detail {

auto Completer::triggerRowGrammar() -> bool {
    if (!catalog || parameterPrefix || qualifier.size()!=1 || before.empty()) return false;
    const auto row=fold(qualifier.front());
    if (row!="NEW" && row!="OLD") return false;
    if (std::any_of(visible.begin(),visible.end(),[&](const auto &relation) {
          return !relation.table.pseudo && fold(relation.alias)==row;
        })) return false;
    std::optional<std::size_t> trigger;
    auto start=before.size();
    while (start && !trigger) {
      --start;
      if ((start&63u)==0) stop();
      trigger=triggerKeyword(before,start);
    }
    if (!trigger || triggerTerminator(before,*trigger+1)<before.size()) return false;
    auto at=*trigger+1;
    while (at<before.size() && !wordAt(before,at,"ON")) {
      if ((at&63u)==0) stop();
      ++at;
    }
    if (++at>=before.size() || !ident(before[at++])) return false;
    while (at<before.size() && isSymbol(before[at],".")) {
      if (++at>=before.size() || !ident(before[at++])) return false;
    }
    const bool sqlite=dialectMatches(dialect, DialectCompletionTag::Sqlite);
    if (wordAt(before,at,"FOR") && wordAt(before,at+1,"EACH") && wordAt(before,at+2,"ROW")) at+=3;
    else if (!sqlite) return false;
    if (!sqlite && (wordAt(before,at,"PRECEDES") || wordAt(before,at,"FOLLOWS"))) {
      if (++at>=before.size() || !ident(before[at++])) return false;
    }
    if (at>=before.size()-1) return false;
    const auto begin=before[start].range.begin,end=before[at-1].range.end;
    const auto header=source.substr(begin,end-begin);
    const auto parsedHeader=compile(dialect,header+(sqlite?" BEGIN SELECT 1; END":" SET @nvd_completion = 1"),
                                    options.language,catalog,names);
    if (!parsedHeader->syntaxValid || parsedHeader->model.roots.size()!=1) return false;
    const auto &statement=parsedHeader->model.at(parsedHeader->model.roots.front()-1);
    if (!statement.trigger || statement.trigger->drop) return false;
    expect=Expect::ColumnList;

    if (!sqlite) {
      auto step=at;
      for (auto i=at;i<before.size();++i) {
        if ((i&63u)==0) stop();
        if (isSymbol(before[i],";") || wordAt(before,i,"BEGIN")) step=i+1;
      }
      if (wordAt(before,step,"SET")) {
        bool assigned=false;
        std::size_t depth=0;
        for (auto i=step+1;i<before.size();++i) {
          if ((i&63u)==0) stop();
          if (isSymbol(before[i],"(")) ++depth;
          else if (isSymbol(before[i],")") && depth) --depth;
          else if (!depth && isSymbol(before[i],"=")) assigned=true;
          else if (!depth && isSymbol(before[i],",")) assigned=false;
        }
        if (!assigned && (row=="OLD" || statement.trigger->timing!=TriggerTiming::Before)) return true;
      }
    }
    const auto image=std::find_if(statement.tables.begin(),statement.tables.end(),[&](const auto &table) {
      return table.pseudo && fold(table.alias)==row;
    });
    if (image==statement.tables.end() || !image->definition) return true;
    std::size_t visited=0;
    for (const auto &column:image->definition->columns) {
      if (++visited>options.maxCatalogEntries) {result.truncated=true; break;}
      add(column.name,spelling(column.name,quotedPrefix),row+" · "+valueTypeName(column.type),CompletionKind::Column,145);
    }
    return true;
  }

void Completer::dorisPolicyCandidates(InspectionKind kind, bool literal) {
    const auto label = detail::dorisPolicyKeyword(kind);
    const auto offer = [&](const std::string &name, bool builtin) {
      stop();
      if (name.empty()) return;
      if (!literal) {
        add(name, spelling(name, quotedPrefix || fold(name) == "IF"), label, CompletionKind::Index, 151);
        return;
      }
      if (name.find_first_of("\\\r\n") != std::string::npos || name.find('\0') != std::string::npos) return;
      if ((kind == InspectionKind::DorisTokenFilters || kind == InspectionKind::DorisCharFilters) &&
          name.find(',') != std::string::npos) return;
      std::string text = "'";
      for (char c : name) {
        if (c == '\'') text += '\'';
        text += c;
      }
      text += '\'';
      add(name, text, label, CompletionKind::Snippet, builtin ? 145 : 155);
    };
    if (literal) for (const auto &entry : detail::dorisBuiltinPolicies)
      if (entry.listing == kind) offer(entry.name, true);
    if (!catalog) return;
    const auto cap = options.maxCatalogEntries;
    const auto entries = catalog->listDorisIndexPolicies(kind, cap + 1);
    result.truncated |= entries.size() > cap;
    for (std::size_t i = 0; i < std::min(cap, entries.size()); ++i) offer(entries[i], false);
  }

auto Completer::dorisIndexPropertyGrammar() -> bool {
    if ((!nameSite.dorisPropertyMethod && !nameSite.dorisPropertyPolicy) ||
        !isDorisGrammar(options.language.extension)) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!qualifier.empty() || quotedPrefix || parameterPrefix) return true;
    const auto method = nameSite.dorisPropertyMethod.value_or(DorisIndexType::Implicit);
    auto used = nameSite.dorisPropertyKeys;
    auto componentType = nameSite.dorisComponentType;
    const auto &valueFor = nameSite.dorisPropertyValueFor;
    const bool hasEquals = completionSymbolFollows('=');
    // A cursor probe stops at the unfinished atom. Look only across
    // consecutive, complete sibling assignments in the same option list.
    // An expression, closing parenthesis or statement boundary ends it.
    auto next = nextCompletionToken();
    const auto atom = [&] {
      return next != tokens.end() && (next->kind == TokenKind::Word || next->kind == TokenKind::Identifier ||
          next->kind == TokenKind::String || next->kind == TokenKind::Number);
    };
    if (valueFor.empty() && hasEquals) {
      advanceCompletionToken(next);
      if (atom()) advanceCompletionToken(next);
    }
    for (std::size_t count = 0; count < 128 && next != tokens.end() && isSymbol(*next, ","); ++count) {
      stop();
      advanceCompletionToken(next);
      if (!atom()) break;
      const auto key = asciiUpper(next->value);
      advanceCompletionToken(next);
      if (next == tokens.end() || !isSymbol(*next, "=")) break;
      advanceCompletionToken(next);
      if (!atom()) break;
      used.push_back(key);
      if (key == "TYPE" && componentType.empty()) componentType = asciiUpper(next->value);
      advanceCompletionToken(next);
    }
    const auto property = [&](const std::string &name, std::initializer_list<const char *> examples) {
      const auto upper = asciiUpper(name);
      if (!valueFor.empty()) {
        if (valueFor == upper)
          for (const std::string value : examples)
            add(value, "'" + value + "'", name, CompletionKind::Snippet, 150);
        return;
      }
      if (std::find(used.begin(), used.end(), upper) != used.end()) return;
      const auto quoted = "'" + name + "'";
      if (hasEquals) add(name, quoted, "Doris 索引属性", CompletionKind::Snippet, 150);
      else {
        const std::string sample = examples.size() ? *examples.begin() : "";
        const auto start = quoted + " = '";
        add(name, start + sample + "'", "Doris 索引属性", CompletionKind::Snippet, 150,
            start.size(), sample.size());
      }
    };
    if (nameSite.dorisPropertyPolicy) {
      using Kind = InspectionKind;
      const auto kind = *nameSite.dorisPropertyPolicy;
      if (kind == Kind::DorisAnalyzers || kind == Kind::DorisNormalizers) {
        if (kind == Kind::DorisAnalyzers) {
          property("tokenizer", {});
          if (valueFor == "TOKENIZER") dorisPolicyCandidates(Kind::DorisTokenizers, true);
        }
        property("char_filter", {});
        property("token_filter", {});
        if (valueFor == "CHAR_FILTER") dorisPolicyCandidates(Kind::DorisCharFilters, true);
        if (valueFor == "TOKEN_FILTER") dorisPolicyCandidates(Kind::DorisTokenFilters, true);
        return true;
      }
      property("type", {});
      if (valueFor == "TYPE") {
        for (const auto &entry : detail::dorisBuiltinPolicies)
          if (entry.listing == kind) property("type", {entry.name});
        if (kind == Kind::DorisTokenizers && detail::dorisPolicy415(options.language) != false)
          property("type", {"ik_smart", "ik_max_word"});
      }
      const auto &type = componentType;
      if (kind == Kind::DorisTokenizers) {
        if (type == "NGRAM" || type == "EDGE_NGRAM") {
          property("min_gram", {"1"});
          property("max_gram", {"2"});
          property("token_chars", {"letter", "digit", "whitespace", "punctuation", "symbol"});
          if (type == "NGRAM" && detail::dorisPolicy415(options.language) != false)
            property("max_ngram_diff", {"1"});
        } else if (type == "CHAR_GROUP")
          property("tokenize_on_chars", {"whitespace", "letter", "digit", "punctuation", "symbol", "cjk"});
        else if (type == "BASIC") property("extra_chars", {});
      }
      if (kind == Kind::DorisCharFilters && type == "CHAR_REPLACE") {
        property("char_filter_pattern", {});
        property("char_filter_replacement", {" "});
      }
      return true;
    }
    if (method == DorisIndexType::NgramBf) {
      property("gram_size", {"2", "3"});
      property("bf_size", {"256", "1024"});
    } else if (method == DorisIndexType::Ann) {
      property("index_type", {"hnsw", "ivf"});
      property("metric_type", {"l2_distance", "inner_product"});
      property("dim", {"128"});
    } else if (method == DorisIndexType::Inverted || method == DorisIndexType::Implicit) {
      if (detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers) &&
          std::find(used.begin(), used.end(), "NORMALIZER") == used.end()) {
        property("analyzer", {});
        if (valueFor == "ANALYZER") dorisPolicyCandidates(InspectionKind::DorisAnalyzers, true);
      }
      if (detail::dorisPolicyAvailable(options.language, InspectionKind::DorisNormalizers) &&
          std::find(used.begin(), used.end(), "ANALYZER") == used.end()) {
        property("normalizer", {});
        if (valueFor == "NORMALIZER") dorisPolicyCandidates(InspectionKind::DorisNormalizers, true);
      }
      property("parser", {"unicode", "english", "chinese", "none"});
      property("lower_case", {"true", "false"});
      property("support_phrase", {"true", "false"});
      property("ignore_above", {});
    }
    return true;
  }

auto Completer::olapOutputKey() -> bool {
    if ((!nameSite.starRocksViewKey && !nameSite.olapTableIndexKey) ||
        !isOlapExtension(options.language.extension) || parameterPrefix || !qualifier.empty()) return false;
    // Table definitions have no source projection. For an MV, prefer
    // the exact query containing the cursor, then its parsed header.
    if (nameSite.starRocksViewKey) for (const auto *program : programs) {
      for (const auto &query : program->queries) {
        stop();
        if (!query.ddl || !query.source || !query.ddl->olap || !query.ddl->olap->view) continue;
        const auto &ddl = *query.ddl;
        const auto &layout = *ddl.olap;
        const auto &view = *layout.view;
        const auto hasMarker = [&](const auto &items) {
          return std::find(items.begin(), items.end(), marker) != items.end();
        };
        const auto skip = [&](const auto &items) {
          for (const auto &item : items) {
            stop();
            if (item != marker) assignedColumns.insert(key(item));
          }
        };
        if (hasMarker(layout.distributionColumns)) skip(layout.distributionColumns);
        else if (hasMarker(layout.sortColumns)) skip(layout.sortColumns);
        else if (view.partitionColumn && (*view.partitionColumn == marker ||
                                         hasMarker(view.additionalPartitionColumns))) {
          if (*view.partitionColumn != marker) assignedColumns.insert(key(*view.partitionColumn));
          skip(view.additionalPartitionColumns);
          if (!quotedPrefix && view.dateTruncUnit.empty() && view.str2dateFormat.empty() &&
              view.additionalPartitionColumns.empty() && !options.columnListOnly) {
            for (const auto &word : nameSite.keywords)
              if (word == "DATE_TRUNC" || word == "STR2DATE")
                add(word, word + "()", "StarRocks partition expression", CompletionKind::Function, 115, word.size() + 1);
          }
        } else {
          bool matched = false;
          for (const auto &index : view.indexes) {
            stop();
            if (index.column == marker) { matched = true; break; }
          }
          if (!matched) continue;
          for (const auto &index : view.indexes) {
            stop();
            if (index.column != marker) assignedColumns.insert(key(index.column));
          }
        }
        const auto available = [&] {
          stop();
          if (listColumns.size() < options.maxCatalogEntries) return true;
          result.truncated = true;
          return false;
        };
        if (!ddl.columns.empty()) {
          for (const auto &column : ddl.columns) {
            if (!available()) break;
            listColumns.push_back(column);
          }
          for (const auto &comment : view.columnComments) {
            stop();
            if (comment.index < listColumns.size())
              listColumnComments.emplace(listColumns[comment.index], comment.text);
          }
        } else if (query.derivedTableDefinition) {
          for (const auto &column : query.derivedTableDefinition->columns) {
            if (!available()) break;
            if (!column.name.empty()) appendCatalogColumn(column);
          }
        } else {
          const auto &sourceQuery = program->queries.at(query.source - 1);
          for (const auto &projection : sourceQuery.projections) {
            if (!available()) break;
            const auto &expression = sourceQuery.expressions.at(projection.expression);
            if (!projection.alias.empty()) listColumns.push_back(projection.alias);
            else if (isModelNameExpr(expression) && !expression.name.empty())
              listColumns.push_back(expression.name.back());
          }
        }
        columnListDetail = "StarRocks materialized view output";
        expect = Expect::ColumnList;
        result.parsedScope = true;
        return true;
      }
    }
    // The user may still be typing the first key, before the closing
    // parenthesis or AS query exists. The parser has already captured the
    // explicit output list. Never infer missing columns from a global catalog.
    if (nameSite.olapOutputs.empty()) return false;
    for (const auto &column : nameSite.starRocksEarlierKeys) {
      stop();
      assignedColumns.insert(key(column));
    }
    listColumns = std::move(nameSite.olapOutputs);
    if (listColumns.size() > options.maxCatalogEntries) {
      listColumns.resize(options.maxCatalogEntries);
      result.truncated = true;
    }
    columnListDetail = nameSite.starRocksViewKey ? "StarRocks materialized view output" :
        isDorisGrammar(options.language.extension) ? "Doris / SelectDB table index column" : "StarRocks table index column";
    expect = Expect::ColumnList;
    return true;
  }

auto Completer::vendorTableGrammar() -> bool {
    const auto extension = options.language.extension;
    const bool olap = isOlapExtension(extension), yugabyte = extension == SqlExtension::YugabyteDb;
    if ((!olap && !yugabyte) || before.size() < 5 || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view text) { return wordAt(before, i, text); };
    const auto symbol = [&](std::size_t i, std::string_view text) {
      return i < before.size() && isSymbol(before[i], text);
    };
    if (!word(0, "CREATE")) return false;
    std::size_t i = word(1, "TEMP") || word(1, "TEMPORARY") || (yugabyte && word(1, "UNLOGGED")) ? 2 : 1;
    if (!word(i++, "TABLE")) return false;
    if (word(i, "IF") && word(i + 1, "NOT") && word(i + 2, "EXISTS")) i += 3;
    if (i >= before.size() || !ident(before[i++])) return false;
    while (symbol(i, ".")) {
      ++i;
      if (i >= before.size() || !ident(before[i++])) return false;
    }
    if (!symbol(i++, "(")) return false;
    std::size_t depth = 1;
    for (; i < before.size() && depth; ++i) {
      if ((i & 63u) == 0) stop();
      if (symbol(i, "(")) ++depth;
      else if (symbol(i, ")")) --depth;
    }
    if (depth) return false;
    const auto tail = i;
    const auto last = before.size() - 1;
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    if (olap) {
      const auto list = openColumnList();
      if (list && *list > tail && (word(*list - 1, "KEY") || word(*list - 1, "HASH") ||
          (word(*list - 1, "BY") && word(*list - 2, "ORDER")))) {
        // Parse up to, but not including, DISTRIBUTED BY HASH. This
        // retains a completed key declaration without inventing a bucket.
        const bool dorisHash = isDorisGrammar(extension) && *list >= tail + 3 &&
            word(*list - 3, "DISTRIBUTED") && word(*list - 2, "BY") && word(*list - 1, "HASH");
        const auto end = dorisHash ? *list - 3 : tail;
        const auto definition = compile(dialect, source.substr(base, before[end - 1].range.end - base),
                                        options.language, catalog, names);
        if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
        const auto &table = definition->model.queries.at(definition->model.roots.front() - 1);
        if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
        const auto &layout = table.ddl->olap;
        excludeEarlierListColumns(*list);
        if (dorisHash && layout && (layout->key == OlapKeyKind::Aggregate || layout->key == OlapKeyKind::Unique)) {
          listColumns = layout->keyColumns;
        } else if (isDorisGrammar(extension) && word(*list - 1, "KEY")) {
          // A key is a leading prefix in declaration order.
          const auto next = assignedColumns.size();
          if (next < table.ddl->definitions.size()) {
            const auto &column = table.ddl->definitions[next];
            if (!column.dorisRole || column.dorisRole->role == DorisColumnRole::Key)
              listColumns.push_back(column.name);
          }
        } else {
          for (const auto &column : table.ddl->definitions) listColumns.push_back(column.name);
        }
        columnListDetail = "column declared in this table";
        expect = Expect::ColumnList;
        return true;
      }
    }
    if (quotedPrefix) return false;
    const auto open = openColumnList();
    if (yugabyte && open && *open >= tail && (symbol(last, "(") || symbol(last, ","))) {
      const auto values = openingParenthesis(*open);
      if (values && *values >= tail + 3 && word(*values - 1, "VALUES") &&
          word(*values - 2, "AT") && (word(*values - 3, "SPLIT") ||
              (symbol(*values - 3, "(") && *values >= tail + 4 && word(*values - 4, "SPLIT")))) {
        punctuationCompletion = true;
        return offer({"MINVALUE", "MAXVALUE"});
      }
    }
    if (open) return false;
    // A CTAS query owns completions from its AS or SELECT, even after a closing parenthesis.
    for (std::size_t j = tail; j <= last; ++j) {
      if ((j & 63u) == 0) stop();
      if (word(j, "AS") || word(j, "SELECT")) return false;
    }
    if (yugabyte) {
      const bool afterDefinition = last == tail - 1;
      const bool afterSplit = last == tail && word(last, "SPLIT");
      const bool afterAt = last == tail + 1 && word(tail, "SPLIT") && word(last, "AT");
      const bool afterCount = last == tail + 2 && word(tail, "SPLIT") && word(tail + 1, "INTO") &&
                              before[last].kind == TokenKind::Number;
      if (!afterDefinition && !afterSplit && !afterAt && !afterCount) return false;
      const auto definition = compile(dialect, source.substr(base, before[tail - 1].range.end - base),
                                      options.language, catalog, names);
      if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
      const auto &table = definition->model.at(definition->model.roots.front() - 1);
      if (!table.ddl || table.ddl->temporary) return false;
      const bool range = table.ddl->yugabyteTableHasRangePrefix();
      if (afterDefinition) return offer({range ? "SPLIT AT VALUES" : "SPLIT INTO"});
      if (afterSplit) return offer({range ? "AT VALUES" : "INTO"});
      if (afterAt && range) return offer({"VALUES"});
      if (afterCount && !range) return offer({"TABLETS"});
      return false;
    }
    if (word(last, "DISTRIBUTED") || word(last, "ORDER")) return offer({"BY"});
    if (word(last, "BY") && word(last - 1, "DISTRIBUTED")) {
      for (auto j = tail; j < last - 1; ++j)
        if ((word(j, "UNIQUE") || word(j, "PRIMARY") || word(j, "AGGREGATE")) && word(j + 1, "KEY"))
          return offer({"HASH"});
      return offer({"HASH", "RANDOM"});
    }
    if ((word(last, "DUPLICATE") || word(last, "AGGREGATE") || word(last, "UNIQUE") ||
        (extension == SqlExtension::StarRocks && word(last, "PRIMARY"))))
      return offer({"KEY"});
    if (isDorisGrammar(extension) && word(last, "BUCKETS")) return offer({"AUTO"});

    const auto definition = compile(dialect, source.substr(base, before[last].range.end - base),
                                    options.language, catalog, names);
    if (!definition->syntaxValid || definition->model.roots.size() != 1) return false;
    const auto &table = definition->model.queries.at(definition->model.roots.front() - 1);
    if (!table.ddl || table.ddl->object != ObjectKind::Table) return false;
    const auto *layout = table.ddl->olap ? &*table.ddl->olap : nullptr;
    if (layout && !layout->properties.empty()) return false;
    std::vector<std::string> choices;
    if (!layout || layout->key == OlapKeyKind::Unspecified) {
      if (isDorisGrammar(extension) && std::any_of(table.ddl->definitions.begin(), table.ddl->definitions.end(),
            [](const auto &column) { return column.dorisRole && column.dorisRole->role != DorisColumnRole::Key; }))
        return offer({"AGGREGATE KEY"});
      choices = {"DUPLICATE KEY", "UNIQUE KEY", "AGGREGATE KEY"};
      if (extension == SqlExtension::StarRocks) choices.push_back("PRIMARY KEY");
    }
    if (!layout || layout->distribution == OlapDistribution::Unspecified) {
      choices.push_back("DISTRIBUTED BY");
    } else if (layout->distributionOrigin.end == before[last].range.end &&
               !layout->buckets && !layout->automaticBuckets) {
      choices.push_back("BUCKETS");
    }
    if ((!layout || layout->sortColumns.empty()) &&
        ((extension == SqlExtension::StarRocks && layout &&
          layout->distribution != OlapDistribution::Unspecified) ||
         (isDorisGrammar(extension) && layout && layout->key == OlapKeyKind::Unique &&
          layout->keyOrigin.end == before[last].range.end)))
      choices.push_back("ORDER BY");
    choices.push_back("PROPERTIES");
    return offer(std::move(choices));
  }

auto Completer::distributionGrammar() -> bool {
    const bool tidb = dialectMatches(dialect, DialectCompletionTag::TiDb);
    const bool oceanBaseOracle = options.language.extension == SqlExtension::OceanBaseOracle;
    const bool tableGroups = hasFeatureGrammar({dialect, options.language.extension},
                                                SqlFeature::OceanBaseTableGroup);
    if ((!tidb && !tableGroups) || before.empty() ||
        quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i) {
      return i < before.size() && before[i].kind == TokenKind::Word ?
             fold(before[i].value) : std::string{};
    };
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto first = word(0), last = word(before.size() - 1);
    if (tableGroups && before.size() == 1 && (first == "ALTER" || first == "DROP"))
      add("TABLEGROUP", "TABLEGROUP ", "OceanBase table group", CompletionKind::Keyword, 145);
    if (before.size() < 2) return false;
    if (tidb && first == "ADMIN") {
      if (before.size() == 2 && last == "SHOW") return offer({"DDL"});
      if (before.size() == 3 && last == "DDL") return offer({"JOBS"});
      if (word(3) == "JOBS" &&
          (before.size() == 4 || (before.size() == 5 && before.back().kind == TokenKind::Number)))
        return offer({"WHERE"});
      return false;
    }
    const bool create = first == "CREATE", alter = first == "ALTER";
    if (!create && !alter) return false;
    if (tableGroups && word(1) == "TABLEGROUP" && before.size() > 2) {
      const bool sharding = featureStatus(dialect, options.language,
          SqlFeature::OceanBaseTableGroupSharding) == FeatureStatus::Available;
      if (alter && oceanBaseOracle && before.size() == 4 && last == "ADD")
        add("TABLE", "TABLE ", "optional keyword before table group members", CompletionKind::Keyword, 145);
      if (sharding && word(3) == "SHARDING" &&
          (before.size() == 4 || (before.size() == 5 && before.back().value == "="))) {
        std::vector<std::string> modes;
        for (const auto mode : oceanBaseTableGroupShardingModes)
          modes.push_back((last == "SHARDING" ? "= '" : "'") + std::string(mode) + "'");
        return offer(std::move(modes));
      }
      if (before.size() == 3 && ident(before.back())) {
        std::vector<std::string> choices;
        if (alter && oceanBaseOracle) choices.push_back("ADD");
        if (sharding) choices.push_back("SHARDING");
        if (!choices.empty()) return offer(std::move(choices));
      }
      return false;
    }
    if (!tidb && !tableGroups) return false;
    if (dialectMatches(dialect, DialectCompletionTag::OceanBase) && create &&
        (word(1) == "INDEX" || (word(1) == "UNIQUE" && word(2) == "INDEX")) &&
        before.back().value == ")")
      return offer({"LOCAL", "GLOBAL"});
    if (word(1) != "TABLE" || before.size() < 3) return false;
    const bool ttl = featureStatus(dialect, options.language, SqlFeature::TiDbTtl) == FeatureStatus::Available;
    const bool jobInterval =
        featureStatus(dialect, options.language, SqlFeature::TiDbTtlJobInterval) == FeatureStatus::Available;
    if (alter && ttl && last == "REMOVE" && (before.size() == 4 || before.size() == 6))
      return offer({"TTL"});
    if (last == "PLACEMENT" && tidb) return offer({"POLICY"});
    if (last == "SET" && !tidb && alter) return offer({"TABLEGROUP"});
    if (alter && (before.size() == 3 ||
        (before.size() == 5 && before[3].value == ".")) && ident(before.back())) {
      if (!tidb) return offer({"SET TABLEGROUP", "ADD", "DROP", "MODIFY", "RENAME"});
      std::vector<std::string> choices{"PLACEMENT POLICY", "SHARD_ROW_ID_BITS", "AUTO_RANDOM_BASE", "ADD", "DROP", "MODIFY", "RENAME"};
      if (ttl) choices.insert(choices.end(), {"TTL", "TTL_ENABLE", "REMOVE TTL"});
      if (jobInterval) choices.emplace_back("TTL_JOB_INTERVAL");
      if (featureStatus(dialect, options.language, SqlFeature::MySqlOnlineDdl) == FeatureStatus::Available)
        choices.insert(choices.end(), {"ALGORITHM", "LOCK"});
      return offer(std::move(choices));
    }
    if (!create) return false;

    std::vector<std::size_t> opens;
    std::optional<std::size_t> closed;
    for (std::size_t i = 2; i < before.size(); ++i) {
      if (before[i].kind != TokenKind::Symbol) continue;
      if (before[i].value == "(") opens.push_back(i);
      if (before[i].value == ")" && !opens.empty()) {
        if (i + 1 == before.size()) closed = opens.back();
        opens.pop_back();
      }
    }
    if (closed && opens.empty()) {
      if (!tidb) return offer({"TABLEGROUP", "PARTITION BY", "AS"});
      std::vector<std::string> choices{"PLACEMENT POLICY", "SHARD_ROW_ID_BITS", "PRE_SPLIT_REGIONS",
                                       "AUTO_RANDOM_BASE", "ENGINE", "PARTITION BY", "AS"};
      if (ttl) choices.emplace_back("TTL");
      return offer(std::move(choices));
    }
    if (tidb && opens.size() == 1) {
      const auto key = closed ? *closed : before.size();
      if (key >= 2 && word(key - 2) == "PRIMARY" && word(key - 1) == "KEY")
        return offer({"CLUSTERED", "NONCLUSTERED", "AUTO_RANDOM"});
      if (last == "BIGINT" || last == "INT8" || last == "UNSIGNED")
        return offer({"AUTO_RANDOM", "PRIMARY KEY", "NOT NULL", "DEFAULT"});
    }
    return false;
  }

auto Completer::inspectionGrammar() -> bool {
    if (!mysql(dialect) || before.empty()) return false;
    auto word = [&](std::size_t i) { return i < before.size() && before[i].kind == TokenKind::Word ? fold(before[i].value) : std::string{}; };
    auto keywords = [&](std::vector<std::string> words) {
      inspectionWords = std::move(words); expect = Expect::InspectionKeyword; return true;
    };
    auto database = [&] { objectKind=CatalogObjectKind::Database; expect=Expect::CatalogObject; return true; };
    const auto first=word(0);
    if (first == "DESCRIBE" || first == "DESC" || first == "EXPLAIN") {
      if (names.olapCatalogs) {
        const auto extension = options.language.extension;
        const auto *mode = detail::olapExplainOption(word(1), extension);
        const bool ambiguous = first != "EXPLAIN";
        if (before.size() == 1 && !quotedPrefix && !parameterPrefix) {
          for (const auto &candidate : detail::olapExplainOptions) {
            if (!candidate.available(extension)) continue;
            std::string phrase = candidate.word;
            if (candidate.requiresPlan(extension)) phrase += " PLAN";
            add(phrase, phrase + " ", candidate.mode == OlapExplainMode::Analyze ?
                "执行并分析语句" : "执行计划", CompletionKind::Keyword, 145);
          }
        }
        std::size_t queryStart = 1;
        if (mode) {
          ++queryStart;
          if (mode->requiresPlan(extension)) {
            if (queryStart == before.size()) return keywords({"PLAN"});
            if (word(queryStart) == "PLAN") ++queryStart;
            else if (!ambiguous) return keywords({});
          }
          if (mode->acceptsProcess(extension) && word(queryStart) == "PROCESS") ++queryStart;
        }
        if (queryStart == before.size() && !quotedPrefix && !parameterPrefix) {
          std::vector<std::string> choices{"SELECT", "WITH", "INSERT INTO"};
          if (!mode || mode->mode != OlapExplainMode::Analyze)
            choices.insert(choices.end(), {"UPDATE", "DELETE FROM"});
          if (mode && mode->acceptsProcess(extension) && word(queryStart - 1) == "PLAN")
            choices.emplace_back("PROCESS");
          if (!ambiguous || mode) return keywords(std::move(choices));
          for (const auto &choice : choices)
            add(choice, choice + " ", "执行计划", CompletionKind::Keyword, 130);
        }
        // Once a statement begins, leave name resolution to its own
        // query scope. In DESC t [ALL], t still belongs to the catalog.
        if (!ambiguous || word(queryStart) == "SELECT" || word(queryStart) == "WITH" ||
            word(queryStart) == "INSERT" || word(queryStart) == "UPDATE" ||
            word(queryStart) == "DELETE" || (queryStart < before.size() && isSymbol(before[queryStart], "(")))
          return false;
        if (before.size() == 1 || isSymbol(before.back(), ".")) {
          if (qualifier.size() > 2) return keywords({});
          expect = Expect::Relation;
          return true;
        }
        if (before.size() > 6 || before.size() % 2 != 0) return keywords({});
        for (std::size_t i = 1; i < before.size(); ++i)
          if (i % 2 ? !ident(before[i]) : !isSymbol(before[i], ".")) return keywords({});
        return keywords({"ALL"});
      }
      if (dialectMatches(dialect, DialectCompletionTag::MySql) && options.language.extension == SqlExtension::None &&
          before.size() == 1) {
        for (const std::string choice : {"FORMAT", "FOR CONNECTION", "SELECT", "TABLE",
                                         "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"})
          add(choice, choice + (choice == "FORMAT" ? " = " : " "),
              "MySQL query plan", CompletionKind::Keyword, 140);
        if (options.language.mySqlAtLeast(8, 0, 18))
          add("ANALYZE", "ANALYZE ", "execute and analyze the query", CompletionKind::Keyword, 140);
      }
      if (nameSite.kind == NameCompletionKind::TableColumn ||
          nameSite.kind == NameCompletionKind::Relation)
        return false; // Keep the parser's role for the table or the optional column.
      if (first == "EXPLAIN" && before.size() > 1) return false;
      return keywords({});
    }
    const bool star = options.language.extension == SqlExtension::StarRocks;
    const bool doris = isDorisGrammar(options.language.extension);
    if (first == "SHOW" && doris && word(1) == "INVERTED") {
      if (before.size() > 3 || (before.size() == 3 && word(2) != "INDEX")) return keywords({});
      std::vector<std::string> choices;
      for (const auto &policy : detail::dorisIndexPolicies)
        if (detail::dorisPolicyAvailable(options.language, policy.listing))
          choices.push_back(std::string(before.size() == 2 ? "INDEX " : "") + policy.keyword);
      return keywords(std::move(choices));
    }
    if (first == "SHOW" && doris) {
      const auto baseTable = [&](std::size_t start) {
        // A completed target has no trailing clauses. After a dot, keep
        // catalog.db.t completion limited to base tables.
        const auto length = before.size() - start;
        if (length > 4 || length % 2) return keywords({});
        for (std::size_t i = start; i < before.size(); i += 2)
          if (!ident(before[i]) || !isSymbol(before[i + 1], ".")) return keywords({});
        if (qualifier.size() != length / 2) return keywords({});
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return true;
      };
      if (word(1) == "BRIEF") {
        if (before.size() == 2) return keywords({"CREATE TABLE"});
        if (word(2) != "CREATE") return keywords({});
        if (before.size() == 3) return keywords({"TABLE"});
        return word(3) == "TABLE" ? baseTable(4) : keywords({});
      }
      if (word(1) == "CREATE" && word(2) == "MATERIALIZED" && word(3) == "VIEW" &&
          before.size() >= 5 && ident(before[4])) {
        if (before.size() == 5) return keywords({"ON"});
        if (word(5) == "ON") return baseTable(6);
      }
    }
    if (first == "SHOW" && doris && word(1) == "CATALOG")
      return before.size() == 2 ? olapNamespaceCandidates(true, false) : keywords({});
    if (first == "SHOW" && names.olapCatalogs && word(1) == "TEMPORARY" && before.size() == 2)
      return keywords({"PARTITIONS"});
    const bool buildJobs = doris && word(1) == "BUILD";
    const bool materialized = star && word(1) == "MATERIALIZED";
    const bool partitions = word(1) == "PARTITIONS" || (word(1) == "TEMPORARY" && word(2) == "PARTITIONS");
    const auto relationHead = word(1) == "FULL" ? 2u : 1u;
    const auto verb = word(relationHead);
    const bool olapColumns = verb == "COLUMNS" || verb == "FIELDS";
    const bool olapIndexes = relationHead == 1 && (verb == "INDEX" || verb == "INDEXES" ||
                                                    verb == "KEY" || verb == "KEYS");
    const bool fullTables = word(1) == "FULL" && word(2) == "TABLES";
    const bool tableStatus = star && word(1) == "TABLE" && word(2) == "STATUS";
    if (first == "SHOW" && names.olapCatalogs &&
        (materialized || fullTables || tableStatus || olapColumns || olapIndexes || word(1) == "TABLES" ||
         word(1) == "DATABASES" || word(1) == "SCHEMAS" || word(1) == "CATALOGS" ||
         word(1) == "ALTER" || buildJobs || partitions)) {
      const bool jobs = buildJobs || word(1) == "ALTER";
      const bool sortable = star || partitions || jobs;
      if (buildJobs && before.size() == 2) return keywords({"INDEX"});
      if (jobs && before.size() == 2) {
        if (star) return keywords({"MATERIALIZED VIEW", "TABLE COLUMN", "TABLE ROLLUP", "TABLE OPTIMIZE"});
        return keywords({"TABLE COLUMN", "TABLE ROLLUP", "TABLE MATERIALIZED VIEW"});
      }
      ModelInspection show;
      std::size_t i = 2;
      if (buildJobs) {
        if (word(2) != "INDEX") return keywords({});
        show.kind = InspectionKind::DorisIndexBuildJobs;
        i = 3;
      } else if (jobs && word(2) == "TABLE") {
        if (before.size() == 3) return keywords({"COLUMN", "ROLLUP", star ? "OPTIMIZE" : "MATERIALIZED VIEW"});
        i = 4;
        if (word(3) == "COLUMN") show.kind = InspectionKind::OlapColumnJobs;
        else if (word(3) == "ROLLUP") show.kind = InspectionKind::OlapRollupJobs;
        else if (star && word(3) == "OPTIMIZE") show.kind = InspectionKind::StarRocksOptimizeJobs;
        else if (doris && word(3) == "MATERIALIZED") {
          if (before.size() == 4) return keywords({"VIEW"});
          if (word(4) != "VIEW") return keywords({});
          show.kind = InspectionKind::DorisMaterializedViewJobs;
          ++i;
        } else return keywords({});
      } else if (olapColumns || olapIndexes || partitions) {
        if (partitions) {
          const bool temporary = word(1) == "TEMPORARY";
          show.kind = temporary ? InspectionKind::OlapTemporaryPartitions : InspectionKind::OlapPartitions;
          i = temporary ? 3 : 2;
        } else {
          show.kind = olapColumns ? InspectionKind::Columns : InspectionKind::Indexes;
          show.full = relationHead == 2;
          i = relationHead + 1;
        }
        if (i == before.size()) {
          if (partitions) return keywords({"FROM"});
          return keywords({"FROM", "IN"});
        }
        if (word(i) != "FROM" && (partitions || word(i) != "IN")) return keywords({});
        ++i;
        for (;;) {
          if (i == before.size()) {
            expect = Expect::Relation;
            return true;
          }
          if (!ident(before[i])) return keywords({});
          show.target.emplace_back(before[i++].value);
          if (i == before.size() || !isSymbol(before[i], ".")) break;
          if (show.target.size() >= 3) return keywords({});
          ++i;
        }
      } else if (materialized || jobs) {
        if (!star) return keywords({});
        const std::size_t head = jobs ? 2 : 1;
        if (word(head) != "MATERIALIZED") return false;
        if (before.size() == head + 1) return keywords({jobs ? "VIEW" : "VIEWS"});
        if (word(head + 1) != (jobs ? "VIEW" : "VIEWS")) return false;
        i = head + 2;
        show.kind = jobs ? InspectionKind::StarRocksMaterializedViewJobs : InspectionKind::StarRocksMaterializedViews;
      } else if (word(1) == "CATALOGS") show.kind = InspectionKind::Catalogs;
      else if (word(1) == "DATABASES" || word(1) == "SCHEMAS") show.kind = InspectionKind::Databases;
      else {
        show.kind = tableStatus ? InspectionKind::TableStatus : InspectionKind::Tables;
        show.full = fullTables;
        if (fullTables || tableStatus) ++i;
      }
      std::vector<std::string> choices;
      if (!partitions && show.kind != InspectionKind::Catalogs && show.target.size() < 3) {
        if (word(i) == "FROM" || word(i) == "IN") {
          const bool catalogOnly = show.kind == InspectionKind::Databases;
          if (catalogOnly && doris && word(i) != "FROM") return keywords({});
          if (++i == before.size()) return olapNamespaceCandidates(catalogOnly, false, !buildJobs);
          if (!ident(before[i])) return false;
          const auto &firstName = before[i++].value;
          if (i < before.size() && isSymbol(before[i], ".")) {
            if (catalogOnly || buildJobs) return keywords({});
            if (++i == before.size()) return olapNamespaceCandidates(false, true);
            if (!ident(before[i])) return false;
            if (olapColumns || olapIndexes) {
              show.catalog = firstName;
              show.database = before[i++].value;
            } else show.target = {firstName, before[i++].value};
          } else if (catalogOnly) show.target.push_back(firstName);
          else show.database = firstName;
        } else {
          choices.emplace_back("FROM");
          if (!doris || show.kind != InspectionKind::Databases) choices.emplace_back("IN");
        }
      }
      if (olapIndexes && detail::dorisIndexListingNoFilter(options.language))
        return keywords(i == before.size() ? std::move(choices) : std::vector<std::string>{});
      const bool pattern = !jobs && !olapIndexes && !partitions;
      if (pattern && word(i) == "LIKE") {
        if (++i == before.size()) return keywords({});
        if (before[i++].kind != TokenKind::String) return false;
        if (!star) return keywords({});
        choices.clear();
      } else if (pattern) choices.emplace_back("LIKE");
      if (i == before.size()) {
        choices.emplace_back("WHERE");
        if (sortable) choices.insert(choices.end(), {"ORDER BY", "LIMIT"});
        return keywords(std::move(choices));
      }
      if (!sortable && word(i) != "WHERE") return keywords({});
      // Use inspection metadata even when a trailing comma or unfinished
      // filter prevents a complete parse. Never fall back to user tables.
      const auto last = word(before.size() - 1);
      if (word(i) != "ORDER" && word(i) != "WHERE" && word(i) != "LIMIT") return false;
      // Commas in a nested function or LIMIT offset,count do not open
      // another sort key. A filter may itself precede ORDER BY.
      bool ordered = false;
      std::size_t depth = 0;
      for (auto j = i; j < before.size(); ++j) {
        stop();
        if (isSymbol(before[j], "(")) ++depth;
        else if (isSymbol(before[j], ")")) {
          if (!depth) return false;
          --depth;
        } else if (!depth) {
          if (word(j) == "ORDER") ordered = true;
          if (word(j) == "LIMIT") {
            if (j + 2 == before.size() && before.back().kind == TokenKind::Number)
              return keywords({"OFFSET"});
            return keywords({});
          }
        }
      }
      if (depth) return false;
      if (buildJobs && !ordered && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
        const auto size = before.size();
        if (size >= 3 && isSymbol(before.back(), "=") && ident(before[size - 2]) &&
            fold(before[size - 2].value) == "STATE") {
          expect = Expect::FixedKeywords;
          punctuationCompletion = true;
          for (const std::string state : {"PENDING", "WAITING_TXN", "RUNNING", "FINISHED", "CANCELLED"})
            add(state, "'" + state + "'", "索引构建任务状态", CompletionKind::Snippet, 150);
          return true;
        }
        if (before.back().kind == TokenKind::String) return keywords({"AND", "ORDER BY", "LIMIT"});
      }
      if (buildJobs && !ordered && last == "OR") return keywords({});
      if (last == "ORDER") return keywords({"BY"});
      if (!parameterPrefix && qualifier.empty() && (last == "WHERE" || last == "AND" || last == "OR" ||
          (last == "BY" && word(before.size() - 2) == "ORDER") ||
          (isSymbol(before.back(), ",") && ordered))) {
        const auto output = inspectionOutput(show, names, options.language);
        for (const auto &column : output.columns) {
          stop();
          if (buildJobs) {
            if (!ordered && !dorisBuildFilterColumn(fold(column.name))) continue;
          } else if (jobs && column.name != "TableName" && column.name != "CreateTime" &&
                     column.name != "FinishTime" && column.name != "FinishedTime" && column.name != "State") continue;
          if (listColumns.size() >= options.maxCatalogEntries) { result.truncated = true; break; }
          appendCatalogColumn(column);
        }
        columnListDetail = std::string("SHOW ") + inspectionKindName(show.kind);
        expect = Expect::ColumnList;
        return true;
      }
      return false;
    }
    if (first != "SHOW") return false;
    for (const auto &token : before) if (token.kind==TokenKind::Word && fold(token.value)=="WHERE") return false;
    std::size_t head=1;
    while (head<before.size() && (word(head)=="EXTENDED" || word(head)=="FULL" || word(head)=="GLOBAL" || word(head)=="SESSION")) ++head;
    const bool diagnostics = head == 1 && (dialectMatches(dialect, DialectCompletionTag::MySql) || dialectMatches(dialect, DialectCompletionTag::MariaDb));
    const bool replication = dialectMatches(dialect, DialectCompletionTag::MySql) && options.language.extension == SqlExtension::None && head == 1;
    const bool legacyReplication = replication && (!options.language.mySqlVersion || !options.language.mySqlAtLeast(8, 4));
    const bool modernReplication = replication && options.language.mySqlAtLeast(8, 0, 22);
    const bool modernLogStatus = replication && options.language.mySqlAtLeast(8, 2);
    if (head==before.size()) {
      if (word(head-1)=="GLOBAL" || word(head-1)=="SESSION") return keywords({"VARIABLES","STATUS"});
      if (word(head-1)=="FULL") return keywords({"TABLES","COLUMNS","FIELDS","PROCESSLIST"});
      if (word(head-1)=="EXTENDED") {
        if (names.olapCatalogs) return keywords({});
        return keywords({"FULL","TABLES","COLUMNS","FIELDS","INDEX"});
      }
      std::vector<std::string> words{"DATABASES","SCHEMAS","TABLES","COLUMNS","FIELDS","INDEX","INDEXES","KEYS","TABLE STATUS","VARIABLES","STATUS","PROCESSLIST","CREATE","FULL","EXTENDED","GLOBAL","SESSION"};
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseShowTableGroups))
        words.push_back("TABLEGROUPS");
      if (names.olapCatalogs) {
        words.erase(std::remove(words.begin(), words.end(), "EXTENDED"), words.end());
        words.insert(words.end(), {"CATALOGS", "PARTITIONS", "TEMPORARY PARTITIONS"});
      }
      if (doris) for (const auto &policy : detail::dorisIndexPolicies)
        if (detail::dorisPolicyAvailable(options.language, policy.listing)) words.emplace_back(policy.show);
      if (doris) words.insert(words.end(), {"CATALOG", "BUILD INDEX", "BRIEF CREATE TABLE", "ALTER TABLE COLUMN", "ALTER TABLE ROLLUP",
                                            "ALTER TABLE MATERIALIZED VIEW"});
      if (options.language.extension == SqlExtension::StarRocks)
        words.insert(words.end(), {"MATERIALIZED VIEWS", "ALTER MATERIALIZED VIEW",
                                   "ALTER TABLE COLUMN", "ALTER TABLE ROLLUP", "ALTER TABLE OPTIMIZE"});
      if (diagnostics) words.insert(words.end(), {"WARNINGS", "ERRORS", "COUNT(*)"});
      if (replication) words.push_back("BINARY LOGS");
      if (modernReplication) words.insert(words.end(), {"REPLICA STATUS", "REPLICAS"});
      if (modernLogStatus) words.push_back("BINARY LOG STATUS");
      if (legacyReplication) words.insert(words.end(), {"SLAVE STATUS", "SLAVE HOSTS", "MASTER STATUS", "MASTER LOGS"});
      return keywords(std::move(words));
    }
    const auto kind=word(head), last=word(before.size()-1);
    if (diagnostics && (kind == "WARNINGS" || kind == "ERRORS")) {
      if (before.size() == head + 1) return keywords({"LIMIT"});
      if (before.size() == head + 3 && word(head + 1) == "LIMIT" && before.back().kind == TokenKind::Number)
        return keywords({"OFFSET"});
      return keywords({});
    }
    if (diagnostics && kind == "COUNT") {
      const bool count = before.size() == head + 4 && before[head + 1].value == "(" &&
          before[head + 2].value == "*" && before[head + 3].value == ")";
      return keywords(count ? std::vector<std::string>{"WARNINGS", "ERRORS"} : std::vector<std::string>{});
    }
    if (replication) {
      const bool replicaStatus = (kind == "REPLICA" && modernReplication) || (kind == "SLAVE" && legacyReplication);
      if (replicaStatus) {
        if (before.size() == head + 1) return kind == "SLAVE" ? keywords({"STATUS", "HOSTS"}) : keywords({"STATUS"});
        if (word(head + 1) == "STATUS" && before.size() == head + 2) return keywords({"FOR CHANNEL"});
        if (word(head + 1) == "STATUS" && word(head + 2) == "FOR" && before.size() == head + 3) return keywords({"CHANNEL"});
        return keywords({});
      }
      if (kind == "MASTER" && legacyReplication && before.size() == head + 1) return keywords({"STATUS", "LOGS"});
      if (kind == "BINARY" && before.size() == head + 1)
        return modernLogStatus ? keywords({"LOG STATUS", "LOGS"}) : keywords({"LOGS"});
      if (kind == "BINARY" && word(head + 1) == "LOG" && modernLogStatus && before.size() == head + 2) return keywords({"STATUS"});
    }
    if (kind=="CREATE") {
      if (head != 1) return keywords({});
      const bool materialized = isOlapExtension(options.language.extension);
      const bool sequence = featureStatus(dialect, options.language, SqlFeature::MariaDbSequences) == FeatureStatus::Available;
      if (head+1==before.size()) {
        if (dialectMatches(dialect, DialectCompletionTag::TiDb)) return keywords({"TABLE","VIEW","DATABASE","SCHEMA"});
        if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseShowTableGroups))
          return keywords({"TABLE","VIEW","DATABASE","SCHEMA","FUNCTION","PROCEDURE","TRIGGER","EVENT","TABLEGROUP"});
        std::vector<std::string> objects{"TABLE","VIEW","DATABASE","SCHEMA","FUNCTION","PROCEDURE","TRIGGER","EVENT"};
        if (sequence) objects.emplace_back("SEQUENCE");
        if (materialized) objects = {"TABLE", "VIEW", "MATERIALIZED VIEW", "DATABASE", "SCHEMA", "CATALOG"};
        if (doris) objects.insert(objects.end(), {"FUNCTION", "GLOBAL FUNCTION", "SESSION FUNCTION",
                                                 "LOCAL FUNCTION", "PROCEDURE"});
        return keywords(std::move(objects));
      }
      if (materialized && word(head + 1) == "MATERIALIZED") {
        if (head + 2 == before.size()) return keywords({"VIEW"});
        // The parser owns the target name and its optional database qualifier.
        if (nameSite.kind == NameCompletionKind::MaterializedView) return false;
        return keywords({});
      }
      const auto object = word(head + 1);
      const auto target = head + 2;
      if (names.olapCatalogs) {
        if (object == "CATALOG")
          return before.size() == target ? olapNamespaceCandidates(true, false) : keywords({});
        if (object == "DATABASE" || object == "SCHEMA") {
          if (before.size() == target) return olapNamespaceCandidates(false, false, !star);
          if (!star && before.size() == target + 2 && ident(before[target]) && isSymbol(before.back(), "."))
            return olapNamespaceCandidates(false, true);
          return keywords({});
        }
        if ((object == "TABLE" || object == "VIEW" || (doris && object == "PROCEDURE")) &&
            before.size() == target + 4 &&
            ident(before[target]) && isSymbol(before[target + 1], ".") &&
            ident(before[target + 2]) && isSymbol(before.back(), ".")) return false;
      }
      if (object == "DATABASE" || object == "SCHEMA") {
        if (before.size() == target) {
          if (!quotedPrefix && !parameterPrefix && !followingDot)
            add("IF NOT EXISTS", "IF NOT EXISTS ", "database name guard", CompletionKind::Keyword, 120);
          return database();
        }
        if (word(target) != "IF") return keywords({});
        if (before.size() == target + 1) return keywords({"NOT EXISTS"});
        if (word(target + 1) != "NOT") return keywords({});
        if (before.size() == target + 2) return keywords({"EXISTS"});
        if (before.size() == target + 3 && word(target + 2) == "EXISTS") return database();
        return keywords({});
      }
      // Only [database.]object is legal here. A completed name has no continuation.
      if (before.size() != target &&
          !(before.size() == target + 2 && ident(before[target]) && isSymbol(before.back(), ".")))
        return keywords({});
      if (object == "TABLE" || object == "VIEW") return false;
      if (dialectMatches(dialect, DialectCompletionTag::TiDb)) return keywords({});
      if (object == "FUNCTION" || object == "PROCEDURE" || (sequence && object == "SEQUENCE"))
        return false;
      if (object != "TRIGGER" && object != "EVENT") return keywords({});
      objectKind = object == "TRIGGER" ? CatalogObjectKind::Trigger : CatalogObjectKind::Event;
      expect = Expect::CatalogObject;
      return true;
    }
    if (kind=="TABLE" && head+1==before.size()) return keywords({"STATUS"});
    const bool tables=kind=="TABLES" || kind=="TABLE";
    const bool columns=kind=="COLUMNS" || kind=="FIELDS";
    const bool indexes=kind=="INDEX" || kind=="INDEXES" || kind=="KEYS";
    if(columns || indexes) {
      std::size_t from=head+1;
      if(from==before.size())return keywords({"FROM","IN"});
      if(word(from)!="FROM" && word(from)!="IN")return keywords({});
      const auto start=++from;
      if(from==before.size()){expect=Expect::Relation;return true;}
      // Read only the qualified target's token shape; no network or execution.
      if(ident(before[from]))++from;
      while(from+1<before.size() && before[from].value=="." && ident(before[from+1]))from+=2;
      if(from<before.size() && before[from].value=="." && from+1==before.size()) {expect=Expect::Relation;return true;}
      if(from==before.size() && start<from)return keywords(indexes?std::vector<std::string>{"FROM","IN","WHERE"}:std::vector<std::string>{"FROM","IN","LIKE","WHERE"});
      if(from<before.size() && (word(from)=="FROM" || word(from)=="IN")) {
        if(from+1==before.size())return database();
        return keywords(indexes?std::vector<std::string>{"WHERE"}:std::vector<std::string>{"LIKE","WHERE"});
      }
      return keywords({});
    }
    if(tables && (last=="FROM" || last=="IN"))return database();
    if(kind=="PROCESSLIST")return keywords({});
    if(tables)return keywords({"FROM","IN","LIKE","WHERE"});
    if(kind=="DATABASES" || kind=="SCHEMAS" || kind=="VARIABLES" || kind=="STATUS")return keywords({"LIKE","WHERE"});
    return keywords({});
  }

auto Completer::loadableFunctionGrammar() -> bool {
    if ((!dialectMatches(dialect, DialectCompletionTag::MySql) && !dialectMatches(dialect, DialectCompletionTag::MariaDb)) || quotedPrefix ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    if (!word(0,"CREATE")) return false;
    const auto choices=[&](std::vector<std::string> values) {
      keywordChoices=std::move(values);
      expect=Expect::FixedKeywords;
      return true;
    };
    const auto typed=fold(prefix);
    const bool replace=dialectMatches(dialect, DialectCompletionTag::MariaDb) && word(1,"OR") && word(2,"REPLACE");
    std::size_t at=replace?3:1;
    if (at==before.size() && typed.size()>=2 && std::string_view("AGGREGATE").find(typed)==0)
      return choices({"AGGREGATE FUNCTION"});
    const bool aggregate=word(at,"AGGREGATE");
    if (aggregate && ++at==before.size()) return choices({"FUNCTION"});
    if (!word(at++,"FUNCTION")) return false;
    if (aggregate && !replace && at==before.size()) return choices({"IF NOT EXISTS"});
    if (word(at,"IF")) {
      ++at;
      if (aggregate && at==before.size()) return choices({"NOT EXISTS"});
      if (!word(at++,"NOT")) return false;
      if (aggregate && at==before.size()) return choices({"EXISTS"});
      if (!word(at++,"EXISTS")) return false;
    }
    if (at>=before.size() || !ident(before[at++])) return false;
    if (at==before.size()) {
      if (aggregate || (!typed.empty() && std::string_view("RETURNS").find(typed)==0))
        return choices({"RETURNS"});
      return false;
    }
    if (!word(at++,"RETURNS")) return false;
    if (at==before.size()) return choices({"STRING","INTEGER","REAL","DECIMAL"});
    if (!word(at,"STRING") && !word(at,"INTEGER") && !word(at,"INT") &&
        !word(at,"REAL") && !word(at,"DECIMAL")) return false;
    if (++at==before.size()) return choices({"SONAME"});
    return word(at,"SONAME") && choices({});
  }

auto Completer::mysqlViewHeaderGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::MySql) && !dialectMatches(dialect, DialectCompletionTag::MariaDb)) return false;
    const auto word = [&](std::size_t i, std::string_view text) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == text;
    };
    const auto symbol = [&](std::size_t i, std::string_view text) {
      return i < before.size() && before[i].kind == TokenKind::Symbol && before[i].value == text;
    };
    if (!word(0,"CREATE")) return false;
    std::size_t at = word(1,"OR") && word(2,"REPLACE") ? 3 : 1;
    if (!word(at,"ALGORITHM") && !word(at,"DEFINER") && !word(at,"SQL")) return false;
    const auto choices = [&](std::vector<std::string> items) {
      keywordChoices = std::move(items);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto equals = [&] { return choices({"="}); };
    const bool algorithm = word(at,"ALGORITHM");
    if (algorithm) {
      if (++at == before.size()) return equals();
      if (!symbol(at++,"=")) return false;
      if (at == before.size()) return choices({"MERGE","TEMPTABLE","UNDEFINED"});
      if (!word(at,"MERGE") && !word(at,"TEMPTABLE") && !word(at,"UNDEFINED")) return false;
      if (++at == before.size()) return choices({"DEFINER","SQL SECURITY","VIEW"});
    }
    if (word(at,"DEFINER")) {
      if (++at == before.size()) return equals();
      if (!symbol(at++,"=")) return false;
      if (at == before.size()) return choices({"CURRENT_USER"});
      if (word(at,"CURRENT_USER")) {
        ++at;
        if (symbol(at,"(")) {
          if (!symbol(at + 1,")")) return false;
          at += 2;
        }
      } else {
        const auto accountPart = [&](std::size_t i) {
          return i < before.size() && (ident(before[i]) || before[i].kind == TokenKind::String);
        };
        if (!accountPart(at++)) return false;
        if (symbol(at,"@")) {
          if (!accountPart(++at)) return choices({});
          ++at;
        }
      }
      if (at == before.size()) {
        auto items = std::vector<std::string>{"SQL SECURITY","VIEW"};
        if (!algorithm) items.insert(items.end(),{"FUNCTION","PROCEDURE","TRIGGER"});
        return choices(std::move(items));
      }
    }
    if (word(at,"SQL")) {
      if (++at == before.size()) return choices({"SECURITY"});
      if (!word(at++,"SECURITY")) return false;
      if (at == before.size()) return choices({"DEFINER","INVOKER"});
      if (!word(at,"DEFINER") && !word(at,"INVOKER")) return false;
      if (++at == before.size()) return choices({"VIEW"});
    }
    if (word(at,"VIEW") && at + 1 + qualifier.size() * 2 == before.size()) {
      expect = Expect::ObjectDeclaration;
      return true;
    }
    return false;
  }

auto Completer::privilegeGrammar() -> bool {
    const bool pg = dialectMatches(dialect, DialectCompletionTag::PostgreSql) && usesCoreSqlGrammar(options.language.extension);
    const bool ms = dialectMatches(dialect, DialectCompletionTag::SqlServer);
    const bool oracle = dialectMatches(dialect, DialectCompletionTag::Oracle);
    const bool my = dialectMatches(dialect, DialectCompletionTag::MySql) || dialectMatches(dialect, DialectCompletionTag::MariaDb);
    if (!pg && !ms && !oracle && !my) return false;
    const bool grant = wordAt(before, 0, "GRANT");
    if (!grant && !wordAt(before, 0, "REVOKE") && !(ms && wordAt(before, 0, "DENY"))) return false;
    const auto recipient = grant || wordAt(before, 0, "DENY") ? "TO" : "FROM";
    const auto end = result.replacement.begin;

    // Keep the suffix of this statement: the relation after ON identifies the
    // columns of a privilege list even when the caret is before ON.
    std::vector<const Token *> command;
    std::optional<std::size_t> on, principals;
    std::size_t depth = 0;
    bool executeOnly = false, relationPermission = false, selectPermission = false;
    for (const auto &token : tokens) {
      if (token.kind == TokenKind::Comment) continue;
      if (token.kind == TokenKind::End || isSymbol(token, ";")) break;
      if ((command.size() & 63u) == 0) stop();
      const auto word = token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      if (!depth && !principals) {
        if (on && (word == recipient || (ms && word == "TO"))) principals = command.size();
        else if (!on && word == "ON") on = command.size();
        else if (!on && token.range.end <= end) {
          executeOnly |= word == "EXECUTE" || (ms && word == "EXEC");
          selectPermission |= word == "SELECT";
          relationPermission |= word == "SELECT" || word == "INSERT" || word == "UPDATE" ||
              word == "DELETE" || word == "REFERENCES" || word == "TRUNCATE";
        }
      }
      if (isSymbol(token, "(")) ++depth;
      else if (depth && isSymbol(token, ")")) --depth;
      command.push_back(&token);
    }
    if (!on) return false;
    if (principals && command[*principals]->range.begin < end) {
      expect = Expect::FixedKeywords;
      return true;
    }
    const auto isWord = [&](std::size_t i, std::string_view value) {
      return i < command.size() && command[i]->kind == TokenKind::Word && fold(command[i]->value) == value;
    };
    const auto isMark = [&](std::size_t i, std::string_view value) {
      return i < command.size() && isSymbol(*command[i], value);
    };
    auto target = *on + 1;
    std::vector<CatalogObjectKind> kinds;
    const auto setKind = [&](CatalogObjectKind kind) {
      kinds = {kind};
      ++target;
    };
    if (pg && isWord(target, "ALL") && (isWord(target + 1, "TABLES") ||
        isWord(target + 1, "SEQUENCES") || isWord(target + 1, "FUNCTIONS") ||
        isWord(target + 1, "PROCEDURES") || isWord(target + 1, "ROUTINES")) &&
        isWord(target + 2, "IN") && isWord(target + 3, "SCHEMA")) {
      kinds = {CatalogObjectKind::Schema};
      target += 4;
    } else if (ms && isMark(target + 1, "::")) {
      if (isWord(target, "SCHEMA")) kinds = {CatalogObjectKind::Schema};
      else if (isWord(target, "TYPE")) kinds = {CatalogObjectKind::Type};
      else if (isWord(target, "DATABASE")) kinds = {CatalogObjectKind::Database};
      else if (!isWord(target, "OBJECT")) return false;
      target += 2;
    } else if ((pg || my) && isWord(target, "FUNCTION")) setKind(CatalogObjectKind::Function);
    else if ((pg || my) && isWord(target, "PROCEDURE")) setKind(CatalogObjectKind::Procedure);
    else if (pg && isWord(target, "ROUTINE")) {
      kinds = {CatalogObjectKind::Function, CatalogObjectKind::Procedure};
      ++target;
    } else if (pg && isWord(target, "DATABASE")) setKind(CatalogObjectKind::Database);
    else if (pg && isWord(target, "SCHEMA")) setKind(CatalogObjectKind::Schema);
    else if (pg && isWord(target, "SEQUENCE")) setKind(CatalogObjectKind::Sequence);
    else if (pg && (isWord(target, "TYPE") || isWord(target, "DOMAIN"))) setKind(CatalogObjectKind::Type);

    for (auto part = *on + 1; part < target; ++part) {
      if (command[part]->kind == TokenKind::Word && command[part]->range.begin == end) {
        expect = Expect::FixedKeywords;
        keywordChoices.push_back(fold(command[part]->value));
        return true;
      }
    }
    const bool routine = executeOnly && !relationPermission;
    const bool relation = kinds.empty() && !routine;
    if (relation && (pg || my) && isWord(target, "TABLE")) {
      if (command[target]->range.begin == end) {
        expect = Expect::FixedKeywords;
        keywordChoices.push_back("TABLE");
        return true;
      }
      ++target;
    }
    if (kinds.empty()) {
      if ((ms || oracle) && (routine || !relationPermission)) {
        kinds.push_back(CatalogObjectKind::Function);
        kinds.push_back(CatalogObjectKind::Procedure);
        if (oracle) kinds.push_back(CatalogObjectKind::Package);
      }
    }

    const auto readName = [&](std::size_t &at, std::size_t maxParts) {
      std::vector<std::string> name;
      while (at < command.size() && ident(*command[at]) && name.size() < maxParts) {
        name.push_back(canonical(*command[at++]));
        if (!isMark(at, ".")) break;
        ++at;
      }
      return name;
    };
    const auto opening = openingParenthesis(before.size());
    const bool listSlot = opening && *opening > 0 && (*opening + 1 == before.size() ||
                           isSymbol(before.back(), ","));
    if (listSlot && qualifier.empty()) {
      const bool beforeOn = before[*opening].range.begin < command[*on]->range.begin;
      const bool functionSignature = !beforeOn && pg &&
          std::any_of(kinds.begin(), kinds.end(), [](auto kind) {
            return kind == CatalogObjectKind::Function || kind == CatalogObjectKind::Procedure;
          });
      if (functionSignature) {
        expect = Expect::Type;
        punctuationCompletion = true;
        return true;
      }
      if (!relation || (!beforeOn && !ms) || parameterPrefix) return false;
      if (beforeOn) {
        auto privilege = *opening - 1;
        if (wordAt(before, privilege, "PRIVILEGES") && privilege) --privilege;
        const bool allowed = wordAt(before, privilege, "UPDATE") || wordAt(before, privilege, "REFERENCES") ||
            ((!ms) && wordAt(before, privilege, "INSERT")) ||
            ((!oracle) && wordAt(before, privilege, "SELECT")) ||
            (ms && options.language.sqlServerAtLeast(16) && wordAt(before, privilege, "UNMASK")) ||
            ((pg || oracle) && wordAt(before, privilege, "ALL"));
        if (!allowed) return false;
      }
      const auto stopAt = principals.value_or(command.size());
      const auto first = readName(target, ms || pg ? 3u : 2u);
      if (first.empty() || (target < stopAt && isMark(target, "."))) return false;
      if (ms && !beforeOn && (target >= stopAt || !isMark(target, "(") ||
          command[target]->range.begin != before[*opening].range.begin)) return false;
      columnListTarget = first;
      excludeEarlierListColumns(*opening);
      punctuationCompletion = true;
      expect = Expect::WriteColumn;
      // PostgreSQL applies a column privilege to every named relation.
      // Use their intersection when the target list is already present.
      if (pg && target < stopAt && isMark(target, ",")) {
        expect = Expect::ColumnList;
        columnListDetail = "column common to the privilege targets";
        if (!catalog) return true;
        const auto firstTable = catalog->findTable(names, first);
        if (!firstTable) return true;
        std::unordered_map<std::string, std::string> common;
        for (const auto &column : firstTable->columns) {
          stop();
          if (common.size() == options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          common.emplace(key(column.name), column.name);
        }
        std::size_t targetCount = 1;
        while (target < stopAt && isMark(target, ",") && !common.empty()) {
          if (targetCount++ == 32) {
            result.truncated = true;
            return true;
          }
          ++target;
          const auto other = readName(target, 3);
          if (other.empty() || target > stopAt) return true;
          const auto table = catalog->findTable(names, other);
          if (!table) return true;
          std::unordered_set<std::string> fields;
          for (const auto &column : table->columns) {
            stop();
            if (common.count(key(column.name))) fields.insert(key(column.name));
          }
          for (auto item = common.begin(); item != common.end();) {
            if (fields.count(item->first)) ++item;
            else item = common.erase(item);
          }
        }
        for (const auto &item : common) listColumns.push_back(item.second);
      }
      return true;
    }

    // A target may be partially typed or immediately follow a comma. Names
    // inside signatures and column lists are handled above.
    if (command[*on]->range.end > end || opening || parameterPrefix) return false;
    if (target >= command.size() || command[target]->range.begin >= end ||
        (before.back().kind == TokenKind::Symbol &&
         (isSymbol(before.back(), ".") || (pg && isSymbol(before.back(), ","))))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (relation) {
        privilegeRelation = true;
        relations();
      }
      for (const auto kind : kinds)
        objects(kind, ms && routine && kind == CatalogObjectKind::Function
                          ? std::optional<bool>{false} : std::nullopt);
      if (ms && relation && selectPermission) objects(CatalogObjectKind::Function, true);
      if (!quotedPrefix && qualifier.empty() && target == *on + 1) {
        if (pg || my) keywordChoices.push_back("TABLE");
        if ((pg || my) && (routine || !relationPermission)) {
          keywordChoices.push_back("FUNCTION");
          keywordChoices.push_back("PROCEDURE");
          if (pg) keywordChoices.push_back("ROUTINE");
        }
        if (ms) keywordChoices.insert(keywordChoices.end(), {"OBJECT::", "SCHEMA::"});
        if (pg && !relationPermission)
          keywordChoices.insert(keywordChoices.end(), {"SEQUENCE", "TYPE", "SCHEMA", "DATABASE"});
      }
      return true;
    }
    return false;
  }

auto Completer::objectGrammar() -> bool {
    if(before.empty())return false;
    auto word=[&](std::size_t i){return i<before.size() && before[i].kind==TokenKind::Word?fold(before[i].value):std::string{};};
    const auto first=word(0),last=word(before.size()-1);
    std::vector<std::string> calls;
    for(std::size_t i=0;i<before.size();++i) {
      if (before[i].value == "(") {
        auto name = i ? word(i - 1) : std::string{};
        if (i >= 2 && isSymbol(before[i - 2], ".") &&
            (name == "CONVERT" || (isDorisGrammar(options.language.extension) &&
                                   (name == "CAST" || name == "TRY_CAST")))) name.clear();
        calls.push_back(std::move(name));
      }
      else if(before[i].value==")" && !calls.empty())calls.pop_back();
    }
    auto typeSlot=before.size();
    if(!qualifier.empty() && before.size()>=2*qualifier.size())typeSlot-=2*qualifier.size();
    const auto prior=typeSlot?word(typeSlot-1):std::string{};
    const bool dorisTry = isDorisGrammar(options.language.extension) && !detail::dorisBefore4(options.language);
    castTypeSlot = !calls.empty() && ((prior == "AS" && (calls.back() == "CAST" ||
        (dorisTry && calls.back() == "TRY_CAST"))) ||
        (options.language.extension == SqlExtension::CockroachDb && calls.back() == "ANNOTATE_TYPE" &&
         typeSlot && isSymbol(before[typeSlot - 1], ",")) ||
        (dialectMatches(dialect, DialectCompletionTag::MySql) && options.language.extension == SqlExtension::None &&
         calls.back() == "CONVERT" && typeSlot && before[typeSlot - 1].value == ","));
    if(castTypeSlot ||
       isSymbol(before.back(), "::") || (typeSlot && isSymbol(before[typeSlot - 1], "::")) ||
       (options.language.extension == SqlExtension::CockroachDb && typeSlot &&
        isSymbol(before[typeSlot - 1], ":::")) ||
       (prior=="TYPE" && first=="ALTER" && word(1)=="TABLE")) {expect=Expect::Type;return true;}
    // RETURN (SELECT a.| ...) is a projection, not a parameter typed as a.…
    if(!qualifier.empty() && typeSlot>=2 && ident(before[typeSlot-1]) &&
        !(cursorQuery && prior=="SELECT") &&
        (before[typeSlot-2].value=="(" || before[typeSlot-2].value=="," || word(typeSlot-2)=="COLUMN" || word(typeSlot-2)=="DECLARE") &&
        (first=="CREATE" || first=="DECLARE" || first=="ALTER")) {expect=Expect::Type;return true;}

    if(first=="USE"){objectKind=CatalogObjectKind::Database;expect=Expect::CatalogObject;return true;}
    if(first=="SET" && before.size()>=3 && word(1)=="SEARCH_PATH" &&
       (word(2)=="TO" || before[2].value=="=")) {objectKind=CatalogObjectKind::Schema;expect=Expect::CatalogObject;return true;}
    const bool create=first=="CREATE",target=create || first=="DROP" || first=="ALTER" ||
      first=="COMMENT" || first=="TRUNCATE" || first=="RENAME" || first=="REFRESH";
    if(!target)return false;
    if (qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      std::vector<std::string_view> schemaPrefix;
      std::vector<std::string> schemaOwned;
      schemaOwned.reserve(before.size());
      for (std::size_t i = 0; i < before.size(); ++i) schemaOwned.push_back(word(i));
      schemaPrefix.reserve(schemaOwned.size());
      for (const auto &s : schemaOwned) schemaPrefix.push_back(s);
      for (const auto kw : expectedKeywordsForSchemaPrefix(schemaPrefix)) {
        add(std::string(kw), std::string(kw) + " ", "DDL schema keyword", CompletionKind::Keyword, 132);
      }
    }
    std::size_t at=1;
    for(;at<before.size();++at) {
      auto w=word(at);
      if (create && at == 1 && options.language.extension == SqlExtension::CockroachDb &&
          (w == "INVERTED" || w == "VECTOR")) continue;
      if(w=="OR" || w=="REPLACE" || w=="TEMP" || w=="TEMPORARY" || w=="UNIQUE" ||
          w=="CONCURRENTLY" || w=="MATERIALIZED" || w=="ON" || w=="PUBLIC" || w=="GLOBAL" || w=="UNLOGGED")continue;
      break;
    }
    if (create && before.size() == 1 && options.language.extension == SqlExtension::CockroachDb &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      add("INVERTED INDEX", "INVERTED INDEX ", "CockroachDB inverted index", CompletionKind::Keyword, 135);
      add("VECTOR INDEX", "VECTOR INDEX ", "CockroachDB vector index", CompletionKind::Keyword, 135);
    }
    if (at >= before.size()) {
      if ((create || first == "DROP" || first == "ALTER") && qualifier.empty() && !quotedPrefix &&
          hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresUserTypes))
        add("TYPE", "TYPE ", "user-defined type", CompletionKind::Keyword, 135);
      return false;
    }
    const auto object=word(at);
    static const std::map<std::string,CatalogObjectKind> kinds={
      {"TABLE",CatalogObjectKind::Table},{"VIEW",CatalogObjectKind::View},{"INDEX",CatalogObjectKind::Index},
      {"SEQUENCE",CatalogObjectKind::Sequence},{"SCHEMA",CatalogObjectKind::Schema},{"DATABASE",CatalogObjectKind::Database},
      {"TRIGGER",CatalogObjectKind::Trigger},{"FUNCTION",CatalogObjectKind::Function},{"PROCEDURE",CatalogObjectKind::Procedure},
      {"PROC",CatalogObjectKind::Procedure},{"TYPE",CatalogObjectKind::Type},{"SYNONYM",CatalogObjectKind::Synonym},
      {"PACKAGE",CatalogObjectKind::Package},{"EVENT",CatalogObjectKind::Event}};
    auto found=kinds.find(object);if(found==kinds.end())return false;
    objectKind=found->second;
    if (first == "DROP" && objectKind == CatalogObjectKind::Index && before.size() == at + 1 &&
        dialectMatches(dialect, DialectCompletionTag::PostgreSql) && options.language.extension == SqlExtension::None &&
        options.language.postgresAtLeast(9) && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      add("CONCURRENTLY", "CONCURRENTLY ", "concurrent PostgreSQL index removal", CompletionKind::Keyword, 135);
    if (object == "VIEW" && at && word(at - 1) == "MATERIALIZED") {
      // MySQL-family DROP targets are supplied by the dialect parser.
      // Do not guess another name after an already complete target.
      if (first == "DROP" && mysql(dialect)) {
        expect = Expect::FixedKeywords;
        return true;
      }
      objectKind = CatalogObjectKind::MaterializedView;
    }
    // CREATE names are declarations, not expression or existing-object uses.
    // Only the name slot is handled here; column/body grammar remains separate.
    for(std::size_t i=at+1;i<before.size();++i) {
      auto w=word(i);
      if(w=="ON" && create && (object=="INDEX" || object=="TRIGGER")) {
        bool inRelationSlot = (i == before.size() - 1);
        if (!inRelationSlot && before.back().value == ".") {
          inRelationSlot = true;
          for (std::size_t j = i + 1, step = 0; j < before.size(); ++j, ++step) {
            const bool expectDot = (step % 2) == 1;
            if (expectDot ? (before[j].value != ".") : !ident(before[j])) {
              inRelationSlot = false;
              break;
            }
          }
        }
        if (inRelationSlot) { expect = Expect::Relation; return true; }
        return false;
      }
      if(before[i].value=="(" || before[i].value==")" || before[i].value==";" ||
         w=="AS" || w=="IS" || w=="TO" || w=="RENAME" || w=="ADD" || w=="SET" || w=="RESET" || w=="OWNER" ||
         w=="ALTER" || w=="COLUMN" || w=="MODIFY" || w=="CHANGE" || w=="DROP" || w=="ENABLE" || w=="DISABLE" || w=="RESTART" || w=="INCREMENT")return false;
      if(before[i].value!="," && before[i].value!="." && !ident(before[i]))return false;
    }
    expect=create?Expect::ObjectDeclaration:Expect::CatalogObject;return true;
  }

} // namespace quesail::sql::compiler::completion_detail
