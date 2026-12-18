#include "completion_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::completion_detail {

void Completer::partialScope() {
    std::vector<std::size_t> levels(tokens.size());
    std::vector<std::size_t> open;
    std::size_t at = 0;
    for (; at < tokens.size() && tokens[at].range.begin < result.replacement.begin; ++at) {
      if ((at & 63u) == 0) stop();
      const auto &token = tokens[at];
      levels[at] = open.size();
      if (isSymbol(token, "(")) open.push_back(at);
      else if (isSymbol(token, ")") && !open.empty()) open.pop_back();
    }
    auto level = open.size();
    for (std::size_t i = at; i < tokens.size(); ++i) {
      if ((i & 63u) == 0) stop();
      levels[i] = level;
      if (isSymbol(tokens[i], "(")) ++level;
      else if (isSymbol(tokens[i], ")") && level) --level;
    }
    // Scalar parentheses do not introduce a relation namespace. Walk back to
    // the nearest SELECT whose opening scope still encloses the cursor.
    std::size_t start = 0;
    std::size_t queryLevel = 0;
    for (std::size_t i = at; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      const auto depth = levels[i];
      if (depth > open.size() || (depth && i <= open[depth - 1])) continue;
      if (wordAt(tokens, i, "SELECT") || isSymbol(tokens[i], ";")) {
        start = i;
        queryLevel = depth;
        break;
      }
    }
    const auto isClauseEnd = [](std::string_view w) {
      return isUniversalClauseBoundary(w) && w != "SELECT" && w != "FROM" && w != "JOIN" &&
             w != "APPLY" && w != "ON" && w != "USING" && w != "INTO" && w != "UPDATE" &&
             w != "DELETE" && w != "MERGE" && w != "WHEN" && w != "THEN" && w != "ELSE";
    };
    static const std::set<std::string> joinWords = {
        "JOIN", "LEFT", "RIGHT", "INNER", "OUTER", "CROSS", "FULL", "ON", "USING", "APPLY"};
    const auto canName = [&](std::size_t i) {
      if (i >= tokens.size() || !ident(tokens[i])) return false;
      if (tokens[i].kind == TokenKind::Identifier) return true;
      const auto word = fold(tokens[i].value);
      return !isUniversalClauseBoundary(word) && !joinWords.count(word) &&
          word != "AS" && word != "PARTITION" && word != "SUBPARTITION";
    };
    // Keep token offsets for edits and scope boundaries, but ignore
    // comments when reading a source, its qualifiers and its alias.
    const auto significant = [&](std::size_t pos) {
      while (pos < tokens.size() && tokens[pos].kind == TokenKind::Comment) {
        if ((pos & 63u) == 0) stop();
        ++pos;
      }
      return pos;
    };
    // A predicate such as a.id IS NOT DISTINCT FROM b.id neither starts
    // a new join chain nor introduces a source called b.id.
    const auto predicateFrom = [&](std::size_t pos) {
      const auto back = [&](std::string_view keyword) {
        while (pos > start && tokens[pos - 1].kind == TokenKind::Comment) {
          if ((pos & 63u) == 0) stop();
          --pos;
        }
        if (pos == start || !wordAt(tokens, pos - 1, keyword)) return false;
        --pos;
        return true;
      };
      if (!back("DISTINCT")) return false;
      back("NOT");
      return back("IS");
    };
    const auto sourceModifier = [&](std::size_t pos) {
      if (dialect == Dialect::SQLServer && wordAt(tokens, pos, "WITH")) return true;
      if ((dialect == Dialect::PostgreSQL || dialect == Dialect::SQLServer) &&
          wordAt(tokens, pos, "TABLESAMPLE")) return true;
      if (dialect == Dialect::SQLite)
        return wordAt(tokens, pos, "INDEXED") ||
               (wordAt(tokens, pos, "NOT") && wordAt(tokens, significant(pos + 1), "INDEXED"));
      return supportsMySqlIndexHints(dialect, options.language.extension) &&
             (wordAt(tokens, pos, "USE") || wordAt(tokens, pos, "IGNORE") || wordAt(tokens, pos, "FORCE")) &&
             (wordAt(tokens, significant(pos + 1), "INDEX") || wordAt(tokens, significant(pos + 1), "KEY"));
    };
    const bool partialSelect = !cursorQuery && wordAt(tokens, start, "SELECT");
    bool inExpression = partialSelect;
    bool setOrder = false;
    const auto setOperand = [&] {
      auto prev = start;
      while (prev > 0) {
        --prev;
        if ((prev & 63u) == 0) stop();
        if (tokens[prev].kind == TokenKind::Comment) continue;
        if (levels[prev] != queryLevel) break;
        if (wordAt(tokens, prev, "ALL") || wordAt(tokens, prev, "DISTINCT")) continue;
        return wordAt(tokens, prev, "UNION") || wordAt(tokens, prev, "INTERSECT") ||
               wordAt(tokens, prev, "EXCEPT") || wordAt(tokens, prev, "MINUS");
      }
      return false;
    };
    const bool setBranch = partialSelect && setOperand();
    // If several errors prevented the parser retry, limit an ON
    // predicate to its join chain. SQLite joins comma operands in
    // left-to-right order, while other frontends bind JOIN first.
    std::optional<std::size_t> chain;
    bool inFrom = false, inOn = false, inOrderOrGroup = false;
    for (auto i = start; i < at; ++i) {
      if ((i & 63u) == 0) stop();
      if (levels[i] != queryLevel) continue;
      const auto &t = tokens[i];
      const auto word = t.kind == TokenKind::Word ? fold(t.value) : std::string{};
      if (word == "FROM" && predicateFrom(i)) continue;
      if (partialSelect) {
        // A completed scalar subquery must not leave its FROM active at
        // the outer cursor. Only keywords at this SELECT's depth count.
        if (word == "ORDER" && wordAt(tokens, significant(i + 1), "BY")) {
          inExpression = true;
          inOrderOrGroup = true;
          if (setBranch) setOrder = true;
        } else if (word == "GROUP") {
          inExpression = wordAt(tokens, significant(i + 1), "BY");
          inOrderOrGroup = false;
        } else if (word == "HAVING") {
          inExpression = true;
          inOrderOrGroup = false;
        } else if (word == "ON" || word == "WHERE" || word == "QUALIFY") {
          inExpression = true;
          inOrderOrGroup = false;
        } else if (word == "FROM" || word == "JOIN" || word == "APPLY" || word == "USING" ||
                   word == "INTO" || word == "LIMIT" || word == "OFFSET" || word == "FETCH" ||
                   (word != "END" && isClauseEnd(word))) {
          inExpression = false;
          if (word == "LIMIT" || word == "OFFSET" || word == "FETCH")
            inOrderOrGroup = false;
        }
      }
      if (word == "FROM") {
        inFrom = true;
        inOn = false;
        chain.reset();
      } else if (inFrom && isClauseEnd(word)) {
        inFrom = inOn = false;
      } else if (inFrom && isSymbol(t, ",")) {
        chain = i;
        inOn = false;
      } else if (inFrom && word == "JOIN") inOn = false;
      else if (inFrom && word == "ON") inOn = true;
    }
    partialOrderOrGroupClause = inOrderOrGroup;
    // The final ORDER BY belongs to the whole set, not its last source.
    if (setOrder) return;
    partialSelectExpression = inExpression;
    const bool afterComma = inOn && chain && dialect != Dialect::SQLite;
    bool fromList = afterComma;
    for (std::size_t i = afterComma ? *chain : start; i < tokens.size(); ++i) {
      stop();
      const auto &token = tokens[i];
      if (levels[i] < queryLevel || (levels[i] == queryLevel &&
          (isSymbol(token, ")") || (i != start && isSymbol(token, ";"))))) break;
      if (levels[i] != queryLevel) continue;
      const auto word = token.kind == TokenKind::Word ? fold(token.value) : std::string{};
      // An unfinished set operand cannot see aliases from a later
      // sibling SELECT. Check the query start at this depth rather than
      // treating every EXCEPT (including wildcard exclusions) as a boundary.
      if (word == "SELECT" && i != start && wordAt(tokens, start, "SELECT")) break;
      if (word == "FROM" && predicateFrom(i)) continue;
      // SELECT INTO destinations and FOR UPDATE locks are not row sources.
      if ((word == "INTO" || word == "UPDATE") && wordAt(tokens, start, "SELECT")) continue;
      if (inOn && i >= at && (word == "JOIN" || word == "APPLY" || isSymbol(token, ","))) break;
      if (isClauseEnd(word)) fromList = false;
      if (word == "FROM" || word == "JOIN" || word == "APPLY") fromList = true;
      if (word != "FROM" && word != "JOIN" && word != "APPLY" &&
          word != "UPDATE" && word != "INTO" && !(fromList && isSymbol(token, ","))) continue;
      std::size_t j = significant(i + 1);
      while (wordAt(tokens, j, "LATERAL") || wordAt(tokens, j, "IGNORE") ||
             wordAt(tokens, j, "LOW_PRIORITY"))
        j = significant(j + 1);
      const bool only = wordAt(tokens, j, "ONLY");
      if (only) j = significant(j + 1);
      const bool wrapped = only && dialect == Dialect::PostgreSQL &&
                           j < tokens.size() && isSymbol(tokens[j], "(");
      if (wrapped) j = significant(j + 1);
      if (!canName(j)) continue;
      ModelTable table;
      table.name.push_back(canonical(tokens[j]));
      j = significant(j + 1);
      while (j < tokens.size() && isSymbol(tokens[j], ".")) {
        auto part = significant(j + 1);
        // Keep the empty slot so lookupDefinition applies the same current
        // database / tempdb rules as the T-SQL parser and binder.
        if (dialect == Dialect::SQLServer && table.name.size() == 1 &&
            part < tokens.size() && isSymbol(tokens[part], ".")) {
          table.name.emplace_back();
          part = significant(part + 1);
        }
        if (part >= tokens.size() || !ident(tokens[part])) break;
        table.name.push_back(canonical(tokens[part]));
        j = significant(part + 1);
      }
      if (j < tokens.size() && isSymbol(tokens[j], ".")) continue;
      if (wrapped) {
        if (j >= tokens.size() || !isSymbol(tokens[j], ")")) continue;
        j = significant(j + 1);
      } else if (!only && dialect == Dialect::PostgreSQL && j < tokens.size() && isSymbol(tokens[j], "*")) {
        j = significant(j + 1);
      }
      if (j < tokens.size() && isSymbol(tokens[j], "(") && fromList) {
        // A legacy lock hint may precede an alias. Never infer a row
        // function's result from a physical table with the same name.
        if (dialect != Dialect::SQLServer) continue;
        const auto hint = significant(j + 1);
        if (hint >= tokens.size() || tokens[hint].kind != TokenKind::Word) continue;
        const auto kind = sqlServerTableHintKind(fold(tokens[hint].value));
        const auto close = significant(hint + 1);
        if (!kind || !sqlServerLegacyTableHint(*kind) ||
            close >= tokens.size() || !isSymbol(tokens[close], ")")) continue;
        j = significant(close + 1);
      }
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
          j < tokens.size() && isSymbol(tokens[j], "@")) {
        // An incomplete expression can defeat the normal parser retry.
        // Keep the remote source in scope for alias and ambiguity handling,
        // but never infer its columns from a local table of the same name.
        const auto begin = tokens[j].range.begin;
        j = significant(j + 1);
        if (j >= tokens.size() || !ident(tokens[j])) continue;
        auto link = fold(tokens[j].value);
        auto end = tokens[j].range.end;
        j = significant(j + 1);
        bool incomplete = false;
        while (j < tokens.size() && (isSymbol(tokens[j], ".") ||
               (isSymbol(tokens[j], "@") && tokens[j].range.begin == end))) {
          stop();
          const bool connection = isSymbol(tokens[j], "@");
          const auto component = significant(j + 1);
          if (component >= tokens.size() || !ident(tokens[component])) {
            incomplete = true;
            break;
          }
          link += tokens[j].value + fold(tokens[component].value);
          end = tokens[component].range.end;
          j = significant(component + 1);
          if (connection || link.size() > 128) break;
        }
        // Link labels can be keywords, including FROM or JOIN. Don't visit
        // those tokens a second time as the start of a local row source.
        i = j - 1;
        if (incomplete || link.empty() || link.size() > 128) continue;
        table.oracleDatabaseLink = OracleDatabaseLinkReference{std::move(link), {begin, end}};
      }
      while (wordAt(tokens, j, "PARTITION") || wordAt(tokens, j, "SUBPARTITION")) {
        j = significant(j + 1);
        if (wordAt(tokens, j, "FOR")) j = significant(j + 1);
        if (j >= tokens.size() || !isSymbol(tokens[j], "(")) break;
        int pDepth = 1;
        ++j;
        while (j < tokens.size() && pDepth > 0) {
          if (isSymbol(tokens[j], "(")) ++pDepth;
          else if (isSymbol(tokens[j], ")")) --pDepth;
          ++j;
        }
        j = significant(j);
      }
      const bool explicitAlias = wordAt(tokens, j, "AS");
      if (explicitAlias) j = significant(j + 1);
      if (canName(j) && (explicitAlias || !sourceModifier(j))) table.alias = canonical(tokens[j]);
      auto alias = table.alias.empty() ? table.name.back() : table.alias;
      if (alias == marker) continue;
      const auto previous = std::find_if(visible.begin(), visible.end(), [&](const auto &relation) {
        return relationKey(relation.alias) == relationKey(alias);
      });
      VisibleRelation next{std::move(alias), std::move(table)};
      if (previous == visible.end() || distinguishSources(*previous, next))
        visible.push_back(std::move(next));
    }
  }

auto Completer::windowReferenceGrammar() -> bool {
    if (windowReference==WindowReference::None) return false;
    const bool copied=windowReference==WindowReference::Copy;
    const bool sqlServer = sqlServerNamedWindowCompletion();
    bool partitions=false,ordering=false,frame=false;
    if (copied && windowOpening && *windowOpening >= 2 &&
        wordAt(before, *windowOpening - 1, "OVER") && sqlServerExactOrderedSetAt(*windowOpening - 2))
      return false;
    if (copied) {
      auto i=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
          [](const Token &token,std::size_t at) { return token.range.begin<at; });
      std::size_t depth=0;
      for (;i!=tokens.end();++i) {
        stop();
        if (isSymbol(*i,"(")) { ++depth; continue; }
        if (isSymbol(*i,")")) {
          if (!depth) break;
          --depth;
          continue;
        }
        if (!depth && i->kind==TokenKind::Word) {
          const auto word=fold(i->value);
          if (word=="FROM" || word=="WHERE" || word=="WINDOW") break;
          partitions|=word=="PARTITION";
          ordering|=word=="ORDER";
          frame|=word=="ROWS" || word=="RANGE" || word=="GROUPS";
        }
      }
    }
    const bool declaration = copied && sqlServer && windowOpening && namedWindowDefinition(*windowOpening);
    if (namedWindowCompletion() && cursorQuery && (sqlServer || !partitions))
      for (const auto &window:cursorQuery->namedWindows) {
        stop();
        if (declaration) {
          const auto declared = canonical(before[*windowOpening - 2]);
          const bool same = options.language.sqlServerCaseSensitiveIdentifiers.value_or(false) ?
              window.name == declared : fold(window.name) == fold(declared);
          if (same) continue;
        }
        if (copied && ((!sqlServer && !window.specification.frameUnit.empty()) ||
            (frame && !window.specification.frameUnit.empty()) ||
            (partitions && window.specification.partitions) ||
            (ordering && !window.specification.ordering.empty()))) continue;
        add(window.name,spelling(window.name,quotedPrefix),"named window in this SELECT",CompletionKind::Alias,155);
      }
    if (copied) {
      if (quotedPrefix) { expect=Expect::FixedKeywords; return true; }
      return false; // Inline clauses remain available at the same cursor site.
    }
    expect=Expect::FixedKeywords;
    if (!quotedPrefix && options.snippets)
      for (const std::string clause:{"PARTITION BY","ORDER BY"}) {
        const auto specification="("+clause+" )";
        add(clause,specification,"inline window specification",CompletionKind::Keyword,140,specification.size()-1);
      }
    return true;
  }

auto Completer::windowGrammar() -> bool {
    if (!windowOpening || quotedPrefix || parameterPrefix || !qualifier.empty() ||
        openColumnList()!=windowOpening) return false;
    const auto start=*windowOpening+1,n=before.size();
    const auto word=[&](std::size_t i,std::string_view value) { return wordAt(before,i,value); };
    const auto offer=[&](std::vector<std::string> choices) {
      keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    const bool exclusionSupported=dialect==Dialect::PostgreSQL || dialect==Dialect::SQLite;
    const bool nullPlacement=exclusionSupported || dialect==Dialect::Oracle || dialect==Dialect::Db2;
    bool frameAllowed = true;
    if (dialect == Dialect::Db2 && *windowOpening) {
      if (const auto end = windowCallEnd(*windowOpening - 1)) {
        const auto open = openingParenthesis(*end);
        if (open && *open && before[*open - 1].kind == TokenKind::Word &&
            (*open < 2 || !isSymbol(before[*open - 2], ".")))
          frameAllowed = !db2WindowForbidsFrame(fold(before[*open - 1].value));
      }
    }
    const bool analytic = *windowOpening >= 2 && word(*windowOpening - 1, "OVER") &&
        sqlServerExactOrderedSetAt(*windowOpening - 2);
    if (analytic) {
      if (start == n) return offer({"PARTITION BY"});
      if (n == start + 1 && word(start, "PARTITION")) return offer({"BY"});
      return false;
    }
    if (start==n) return offer({"PARTITION BY","ORDER BY"});
    const auto last=n-1;
    std::optional<std::size_t> frame,separator;
    bool ordered=false,partitioned=false,exclusion=false;
    std::size_t depth=0;
    for (auto i=start;i<n;++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) { ++depth; continue; }
      if (isSymbol(before[i],")") && depth) { --depth; continue; }
      if (depth) continue;
      ordered|=word(i,"ORDER") && word(i+1,"BY");
      partitioned|=word(i,"PARTITION") && word(i+1,"BY");
      if (!frame && (word(i,"ROWS") || word(i,"RANGE") || word(i,"GROUPS"))) frame=i;
      if (frame && word(i,"AND")) separator=i;
      exclusion|=word(i,"EXCLUDE");
    }
    if (exclusion) {
      if (!exclusionSupported || !frame) return false;
      if (word(last,"EXCLUDE")) return offer({"NO OTHERS","CURRENT ROW","GROUP","TIES"});
      if (last>start && word(last-1,"EXCLUDE") && word(last,"NO")) return offer({"OTHERS"});
      if (last>start && word(last-1,"EXCLUDE") && word(last,"CURRENT")) return offer({"ROW"});
      return false;
    }
    const auto finishedExpression=[&] {
      const auto &token=before[last];
      if (token.kind==TokenKind::Number || token.kind==TokenKind::String || token.kind==TokenKind::Parameter ||
          isSymbol(token,")") || isSymbol(token,"]")) return true;
      if (!ident(token)) return false;
      for (const auto *operatorWord:{"BY","AND","OR","IS","LIKE","NOT","WHEN","THEN","ELSE","COLLATE"})
        if (word(last,operatorWord)) return false;
      return true;
    };
    if (!frame) {
      if (word(last,"PARTITION") || word(last,"ORDER")) return offer({"BY"});
      if (word(last,"NULLS")) return ordered && nullPlacement?offer({"FIRST","LAST"}):false;
      if (!finishedExpression()) return false;
      if (!ordered)
        return (partitioned || (n==start+1 && ident(before[start])))?offer({"ORDER BY"}):false;
      const bool hasNullPlacement=word(last,"FIRST") || word(last,"LAST");
      std::vector<std::string> choices;
      const bool inherited = nameSite.db2OrderSite == Db2OrderSite::AfterDesignator;
      if (!inherited && !hasNullPlacement && !word(last,"ASC") && !word(last,"DESC"))
        choices={"ASC","DESC"};
      if (!inherited && !hasNullPlacement && nullPlacement) {
        choices.push_back("NULLS FIRST");
        choices.push_back("NULLS LAST");
      }
      if (frameAllowed) {
        choices.push_back("ROWS");
        choices.push_back("RANGE");
        if (exclusionSupported) choices.push_back("GROUPS");
      }
      return offer(std::move(choices));
    }

    const bool between=word(*frame+1,"BETWEEN");
    const bool ending=between && separator.has_value();
    const auto begin=ending?*separator+1:*frame+1+std::size_t(between);
    const bool startFollowing=ending && *separator>*frame+1 && word(*separator-1,"FOLLOWING");
    const bool startCurrent=ending && *separator>*frame+1 && word(*separator-1,"ROW");
    if (begin==n) {
      if (ending)
        return startFollowing?offer({"UNBOUNDED FOLLOWING"}):offer({"CURRENT ROW","UNBOUNDED FOLLOWING"});
      if (between) return offer({"UNBOUNDED PRECEDING","CURRENT ROW"});
      return offer({"BETWEEN","UNBOUNDED PRECEDING","CURRENT ROW"});
    }
    if (last==begin && word(last,"UNBOUNDED")) return offer({ending?"FOLLOWING":"PRECEDING"});
    if (last==begin && word(last,"CURRENT")) return offer({"ROW"});
    if (word(last,"PRECEDING") || word(last,"FOLLOWING") || word(last,"ROW")) {
      if (between && !ending) return offer({"AND"});
      if (exclusionSupported) return offer({"EXCLUDE"});
      return false;
    }
    if (finishedExpression()) {
      if (dialect==Dialect::SQLServer && word(*frame,"RANGE")) return offer({});
      if (!between) return offer({"PRECEDING"});
      if (ending && (startFollowing || startCurrent)) return offer({"FOLLOWING"});
      return offer({"PRECEDING","FOLLOWING"});
    }
    return false;
  }

auto Completer::fetchGrammar() -> bool {
    const bool sqlServer = dialect == Dialect::SQLServer;
    if ((!sqlServer && dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle) ||
        before.size() < 3) return false;
    const auto word = [&](std::size_t i, std::string_view text) {
      return before[i].kind == TokenKind::Word && fold(before[i].value) == text;
    };
    auto index = before.size() - 1;
    const bool afterWith = word(index, "WITH");
    if (afterWith && sqlServer) return false;
    index -= afterWith;
    if (index < 2 || (!word(index, "ROWS") && !word(index, "ROW"))) return false;
    --index;
    if (before[index].kind == TokenKind::Number || before[index].kind == TokenKind::Parameter) {
      if (index == 0) return false;
      --index;
    }
    if (index < 1 || (!word(index, "FIRST") && !word(index, "NEXT")) || !word(index - 1, "FETCH"))
      return false;
    keywordChoices = afterWith ? std::vector<std::string>{"TIES"} :
                     sqlServer ? std::vector<std::string>{"ONLY"} : std::vector<std::string>{"ONLY", "WITH TIES"};
    expect = Expect::FixedKeywords;
    return true;
  }

auto Completer::selectIntoGrammar() -> bool {
    if (!routineHeader || before.empty() ||
        (!mysql(dialect) && dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle)) return false;
    std::size_t start = before.size();
    while (start > 0 && !(before[start - 1].kind == TokenKind::Symbol && before[start - 1].value == ";"))
      --start;
    const auto last = fold(before.back().value);
    if (last != "INTO" && last != "STRICT" && last != "," && last != ".") return false;
    bool query = false, targets = false;
    unsigned depth = 0;
    for (std::size_t i = start; i < before.size(); ++i) {
      if ((i & 255u) == 0) stop();
      const auto &token = before[i];
      if (token.kind == TokenKind::Symbol && token.value == "(") { ++depth; continue; }
      if (token.kind == TokenKind::Symbol && token.value == ")" && depth) { --depth; continue; }
      if (depth || token.kind != TokenKind::Word) continue;
      const auto word = fold(token.value);
      if (!query && (word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE"))
        return false;
      if (word == "SELECT") query = true;
      if (query && word == "INTO" && i > start && fold(before[i - 1].value) != "AS" &&
          before[i - 1].value != ".") targets = true;
      else if (targets && (word == "FROM" || word == "WHERE" || word == "GROUP" ||
                           word == "HAVING" || word == "ORDER" || word == "LIMIT" ||
                           word == "OFFSET" || word == "FETCH" || word == "FOR"))
        return false;
    }
    if (!targets) return false;
    expect = Expect::VariableTarget;
    if (dialect == Dialect::MySQL && last == "INTO" && !quotedPrefix && !parameterPrefix)
      keywordChoices = {"OUTFILE", "DUMPFILE"};
    return true;
  }

auto Completer::pgDiagnosticsGrammar() -> bool {
    if (!routineHeader || dialect != Dialect::PostgreSQL || before.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view value) {
      return i < before.size() && before[i].kind == TokenKind::Word && fold(before[i].value) == value;
    };
    const auto count = before.size();
    auto start = count;
    while (start > 0 && !word(start - 1, "GET")) {
      const auto &t = before[--start];
      if (t.kind == TokenKind::Symbol && t.value == ";") return false;
    }
    if (!start) return false;
    if (start > 1) {
      const auto previous = start - 2;
      if (!word(previous, "BEGIN") && !word(previous, "THEN") && !word(previous, "ELSE") &&
          !word(previous, "LOOP") &&
          !(before[previous].kind == TokenKind::Symbol && before[previous].value == ";"))
        return false;
    }
    if (start == count) {
      keywordChoices = {"DIAGNOSTICS", "CURRENT DIAGNOSTICS", "STACKED DIAGNOSTICS"};
      expect = Expect::FixedKeywords;
      return true;
    }
    const bool stacked = word(start, "STACKED");
    if (stacked || word(start, "CURRENT")) {
      ++start;
      if (start == count) {
        keywordChoices = {"DIAGNOSTICS"};
        expect = Expect::FixedKeywords;
        return true;
      }
    }
    if (!word(start, "DIAGNOSTICS")) return false;
    if (start + 1 == count || before.back().value == "," || before.back().value == ".") {
      expect = Expect::VariableTarget;
      return true;
    }
    if (before.back().kind != TokenKind::Symbol ||
        (before.back().value != "=" && before.back().value != ":=")) return false;
    const auto area = stacked ? PgDiagnosticArea::Stacked : PgDiagnosticArea::Current;
    for (const auto &field : pgDiagnosticFields)
      if (field.available(area)) keywordChoices.push_back(field.spelling);
    expect = Expect::FixedKeywords;
    return true;
  }

auto Completer::temporalGrammar() -> bool {
    if (dialect == Dialect::SQLite || before.empty()) return false;
    const auto n = before.size();
    if (n >= 2 && before.back().value == "(" && before[n-2].kind == TokenKind::Word &&
        (n == 2 || before[n-3].value != ".")) {
      const auto function = fold(before[n-2].value);
      const auto date = dateFunctionSyntax({dialect, options.language.extension}, function);
      if (date && date->usesPart(date->maxArgs) && options.language.sqlServerAtLeast(date->sqlServerSince)) {
        date->visitParts(function, [&](auto spelling, auto unit) {
          add(std::string(spelling), std::string(spelling), std::string(date->label()) + " " + std::string(unit),
              CompletionKind::Keyword, spelling == unit ? 90 : 72);
        });
        const bool dateFirst = date->units == DateFunctionSyntax::Units::Dameng && function == "DATE_PART";
        expect = date->minArgs == date->maxArgs && !dateFirst ? Expect::FixedKeywords : Expect::Expression;
        return true;
      }
    }
    if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
        options.language.sqlServerAtLeast(11) && options.snippets && !quotedPrefix &&
        isSymbol(before.back(), ",")) {
      // Recover the current argument, ignoring nested commas. Do not
      // suppress expression or column completion at other positions.
      unsigned commas = 0, depth = 0;
      const auto limit = n > 512 ? n - 512 : 0;
      for (auto i = n; i > limit; ) {
        const auto &token = before[--i];
        if (isSymbol(token, ";")) break;
        if (isSymbol(token, ")")) ++depth;
        else if (isSymbol(token, "(")) {
          if (depth) { --depth; continue; }
          if (!i || before[i-1].kind != TokenKind::Word || (i >= 2 && isSymbol(before[i-2], "."))) break;
          const auto *fn = sqlServerConstructor(fold(before[i-1].value));
          if (fn && fn->precisionArgument && commas + 1 == fn->maxArgs) {
            for (int scale = 0; scale <= 7; ++scale) {
              const auto text = std::to_string(scale);
              add(text, text, "SQL Server · fractional second precision", CompletionKind::Snippet, 100);
            }
          }
          break;
        } else if (!depth && isSymbol(token, ",")) ++commas;
      }
    }
    // PostgreSQL accepts arbitrary text expressions, including columns.
    // Offer string snippets without taking over ordinary name completion.
    if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        !quotedPrefix && n >= 2 && before.back().value == "(" && before[n-2].kind == TokenKind::Word &&
        options.snippets && (n >= 3 && before[n-3].value == "." ?
          n >= 4 && wordAt(before, n-4, "PG_CATALOG") && (n == 4 || before[n-5].value != ".") :
          postgresCatalogOperatorsFirst(names))) {
      const auto name = fold(before[n-2].value);
      if (name == "DATE_TRUNC" || name == "DATE_PART") {
        const auto offer = [&](std::string_view field) {
          add(std::string(field), "'" + std::string(field) + "'", "PostgreSQL " + name + " field",
              CompletionKind::Snippet, 95);
        };
        for (auto field : postgresTruncationFields) offer(field);
        if (name == "DATE_PART")
          for (auto field : postgresPartExtraFields) offer(field);
      } else if (name == "DATE_BIN" && options.language.postgresAtLeast(14)) {
        for (const auto *stride : {"1 second", "1 minute", "15 minutes", "1 hour", "1 day", "1 week"}) {
          const auto text = std::string("INTERVAL '") + stride + "'";
          add(text, text, "PostgreSQL DATE_BIN stride", CompletionKind::Snippet, 95);
        }
      }
    }
    if (dialect == Dialect::SQLServer) return false;
    auto word=[&](std::size_t i){return i<before.size() && before[i].kind==TokenKind::Word?fold(before[i].value):std::string{};};
    auto keywords=[&](std::vector<std::string> words){keywordChoices=std::move(words);expect=Expect::FixedKeywords;return true;};
    std::vector<std::size_t> open;
    for(std::size_t i=0;i<before.size();++i) {
      if((i&255u)==0)stop();
      if(before[i].value=="("){if(open.size()>=256)return false;open.push_back(i);}
      else if(before[i].value==")" && !open.empty())open.pop_back();
    }
    if (options.language.extension == SqlExtension::Dameng && options.snippets && !quotedPrefix &&
        !open.empty() && open.back() > 0 && word(open.back()-1) == "DATE_PART" &&
        (open.back() < 2 || !isSymbol(before[open.back()-2], ".")) && isSymbol(before.back(), ",") &&
        open.back() + 2 < n) {
      int depth = 0;
      bool second = true;
      for (auto i = open.back()+1; i+1 < n; ++i) {
        if ((i & 255u) == 0) stop();
        if (isSymbol(before[i], "(")) ++depth;
        else if (isSymbol(before[i], ")")) --depth;
        else if (!depth && isSymbol(before[i], ",")) { second = false; break; }
      }
      if (second) {
        for (const auto &part : damengDateParts) {
          const auto label = std::string(part.spelling);
          add(label, "'" + label + "'", "DM8 DATE_PART · " + std::string(part.unit),
              CompletionKind::Snippet, part.spelling == part.unit ? 95 : 75);
        }
      }
    }
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
        options.snippets && !quotedPrefix && !open.empty() && open.back() > 0 && isSymbol(before.back(), ",") &&
        oracleRounding(word(open.back()-1)) &&
        (!oracleDirectedRounding(word(open.back()-1)) || options.language.oracleAtLeast(23)) &&
        (open.back() < 2 || !isSymbol(before[open.back()-2], "."))) {
      // The format slot follows exactly one argument. Commas inside calls
      // (e.g. ADD_MONTHS) do not advance the enclosing function's slot.
      const auto first = open.back() + 1;
      bool format = first < n - 1;
      int depth = 0;
      for (auto i = first; i + 1 < n && format; ++i) {
        if ((i & 255u) == 0) stop();
        if (isSymbol(before[i], "(")) ++depth;
        else if (isSymbol(before[i], ")")) --depth;
        else if (!depth && isSymbol(before[i], ",")) format = false;
      }
      if (format && ((first + 2 == n && before[first].kind == TokenKind::Number) ||
                     word(first) == "MONTHS_BETWEEN" || word(first) == "TO_NUMBER")) format = false;
      if (format) {
        for (const auto &model : oracleDateModels) {
          const auto label = std::string(model.text);
          const auto detail = model.unit == OracleDateUnit::TerritoryWeek ?
              "Oracle · start of week (NLS_TERRITORY)" : "Oracle · date format";
          add(label, "'" + label + "'", detail, CompletionKind::Snippet, 90);
        }
      }
    }
    if(!open.empty() && open.back()>0 && word(open.back()-1)=="EXTRACT") {
      const auto start=open.back()+1;
      if(start==before.size()) {
        std::vector<std::string> fields={"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND"};
        if(dialect==Dialect::PostgreSQL)for(auto f:{"CENTURY","DECADE","DOW","DOY","EPOCH","ISODOW","ISOYEAR","JULIAN","MICROSECONDS","MILLENNIUM","MILLISECONDS","QUARTER","TIMEZONE","TIMEZONE_HOUR","TIMEZONE_MINUTE","WEEK"})fields.push_back(f);
        else if (options.language.extension == SqlExtension::Dameng) {
          fields.assign(damengExtractFields.begin(), damengExtractFields.end());
          add("WEEK", "WEEK", "DM8 EXTRACT requires COMPATIBLE_MODE=4", CompletionKind::Keyword, 80);
        }
        else if(dialect==Dialect::Oracle)for(auto f:{"TIMEZONE_HOUR","TIMEZONE_MINUTE","TIMEZONE_REGION","TIMEZONE_ABBR"})fields.push_back(f);
        else if (dialect == Dialect::Firebird) {
          fields.assign(firebirdExtractFields.begin(), firebirdExtractFields.end());
          if (featureStatus(dialect, options.language, SqlFeature::AtTimeZone) == FeatureStatus::Available)
            fields.insert(fields.end(), firebirdTimeZoneExtractFields.begin(), firebirdTimeZoneExtractFields.end());
        }
        else for(int i=1;i<=static_cast<int>(IntervalUnit::SecondMicrosecond);++i)fields.push_back(intervalUnitName(static_cast<IntervalUnit>(i)));
        return keywords(std::move(fields));
      }
      if(start+1==before.size())return keywords({"FROM"});
      if(word(start+1)=="FROM"){expect=Expect::Expression;return true;}
    }
    // This is a bounded recovery for the qualifier slot, never a substitute
    // for parsing the expression. Incomplete expressions keep ordinary names.
    const auto low=before.size()>256?before.size()-256:0;
    for(std::size_t n=before.size();n>low;--n) {
      const auto head=n-1;
      if(before[head].value==";")break;
      const auto boundary=word(head);
      if(boundary=="SELECT" || boundary=="FROM" || boundary=="WHERE" || boundary=="GROUP" || boundary=="ORDER" || boundary=="HAVING" || boundary=="LIMIT" || boundary=="AS" || boundary=="WHEN" || boundary=="THEN" || boundary=="ELSE" || boundary=="ON")break;
      if(word(head)!="INTERVAL")continue;
      auto i=head+1;
      const bool dm = options.language.extension == SqlExtension::Dameng;
      const bool oracle = dialect == Dialect::Oracle && options.language.extension == SqlExtension::None;
      const auto oracleTypeSlot = [&] {
        if (!oracle || !head) return false;
        if (word(head - 1) == "AS")
          return !open.empty() && open.back() && word(open.back() - 1) == "CAST";
        if (!ident(before[head - 1])) return false;
        for (auto j = head; j > low; --j) {
          if (before[j - 1].value == ";" || word(j - 1) == "SELECT" || word(j - 1) == "DEFAULT") return false;
          if (word(j - 1) == "TABLE") return true;
        }
        return false;
      };
      if (i >= before.size()) {
        if (oracleTypeSlot()) return keywords({"YEAR","DAY"});
        if (dm && head && word(head - 1) != "SELECT")
          return keywords({"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND"});
        return false;
      }
      if(mysql(dialect)) {
        int nesting=0;for(std::size_t j=i;j<before.size();++j){if(before[j].value=="(")++nesting;else if(before[j].value==")")--nesting;}
        const auto &last=before.back();
        for(int u=1;u<=static_cast<int>(IntervalUnit::SecondMicrosecond);++u)
          if(word(before.size()-1)==intervalUnitName(static_cast<IntervalUnit>(u)))return false;
        if(nesting!=0 || (last.kind!=TokenKind::Number && last.kind!=TokenKind::String && !ident(last) && last.value!=")"))return false;
        std::vector<std::string> units;for(int u=1;u<=static_cast<int>(IntervalUnit::SecondMicrosecond);++u)units.push_back(intervalUnitName(static_cast<IntervalUnit>(u)));
        return keywords(std::move(units));
      }
      if(before[i].value=="(") {if(i+2>=before.size() || before[i+2].value!=")")return false;i+=3;}
      if (i >= before.size()) return false;
      const bool literal = before[i].kind == TokenKind::String;
      if (!dm && !literal && !oracleTypeSlot()) return false;
      if (literal) ++i;
      if (i == before.size()) {
        if (dm || oracle) return keywords({"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND"});
        return keywords({"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND","AS","FROM"});
      }
      IntervalField leading=IntervalField::None;
      for(int f=1;f<=static_cast<int>(IntervalField::Second);++f)if(word(i)==intervalFieldName(static_cast<IntervalField>(f)))leading=static_cast<IntervalField>(f);
      if(leading==IntervalField::None)return false;
      ++i;
      if(i<before.size() && before[i].value=="(") {while(i<before.size() && before[i].value!=")")++i;if(i==before.size())return false;++i;}
      if (i == before.size()) {
        if (leading == IntervalField::Second || ((dm || oracle) && leading == IntervalField::Month)) return false;
        if (!literal) return keywords({"TO"});
        return keywords({"TO","AS","FROM"});
      }
      if(word(i)=="TO" && i+1==before.size()) {
        if (oracle && !literal) {
          if (leading == IntervalField::Day) return keywords({"SECOND"});
          if (leading == IntervalField::Year) return keywords({"MONTH"});
          return false;
        }
        std::vector<std::string> fields;
        for(int f=static_cast<int>(leading)+1;f<=static_cast<int>(IntervalField::Second);++f) {
          if(static_cast<int>(leading)<=static_cast<int>(IntervalField::Month) && f>static_cast<int>(IntervalField::Month))break;
          fields.push_back(intervalFieldName(static_cast<IntervalField>(f)));
        }
        return keywords(std::move(fields));
      }
      return false;
    }
    return false;
  }

auto Completer::openingParenthesis(std::size_t beforeEnd) -> std::optional<std::size_t> {
    std::size_t depth=0;
    for (auto i=beforeEnd;i>0;) {
      if ((i&63u)==0) stop();
      const auto &token=before[--i];
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value==")") ++depth;
      else if (token.value=="(") {
        if (!depth) return i;
        --depth;
      }
    }
    return {};
  }

void Completer::excludeEarlierListColumns(std::size_t opening) {
    bool first=true;
    std::size_t depth=0;
    for (std::size_t i=opening+1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (!depth && first && ident(token)) {
        assignedColumns.insert(key(canonical(token)));
        first=false;
      }
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value=="(") ++depth;
      else if (token.value==")" && depth) --depth;
      else if (!depth && token.value==",") first=true;
    }
  }

auto Completer::conflictColumnGrammar() -> bool {
    if ((dialect!=Dialect::PostgreSQL && dialect!=Dialect::SQLite) || before.size()<7 ||
        parameterPrefix || !qualifier.empty()) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    if ((!word(0,"INSERT") && !word(0,"WITH") && !(dialect==Dialect::SQLite && word(0,"REPLACE"))) || before.back().kind!=TokenKind::Symbol ||
        (before.back().value!="(" && before.back().value!=",")) return false;
    const auto opening=openColumnList();
    if (!opening || *opening<2 || !word(*opening-2,"ON") || !word(*opening-1,"CONFLICT"))
      return false;
    const auto readTarget=[&](const ModelStatement &statement) {
      if (statement.kind!=StatementKind::Insert || statement.conflicts.empty() || !statement.target)
        return false;
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      const auto arm=std::find_if(statement.conflicts.begin(), statement.conflicts.end(), [&](const auto &item) {
        return std::any_of(item.targets.begin(), item.targets.end(), [&](const auto &target) {
          const auto &expression=statement.expressions.at(target.expression);
          return expression.kind==ExprKind::Name && expression.name.size()==1 && expression.name.front()==markerName;
        });
      });
      if (arm==statement.conflicts.end()) return false;
      if (statement.target->definition)
        for (const auto &column:statement.target->definition->columns) listColumns.push_back(column.name);
      for (const auto &target:arm->targets) {
        const auto &expression=statement.expressions.at(target.expression);
        if (expression.kind==ExprKind::Name && expression.name.size()==1 && expression.name.front()!=markerName)
          assignedColumns.insert(key(expression.name.front()));
      }
      return true;
    };
    if (!cursorQuery || !readTarget(*cursorQuery)) {
      const auto endpoint=before[*opening].range.end;
      auto sql=source.substr(base,endpoint-base)+marker+") DO NOTHING";
      const auto parsedConflict=compile(dialect,std::move(sql),options.language,catalog,names);
      if (!parsedConflict->syntaxValid || parsedConflict->model.roots.size()!=1 ||
          !readTarget(parsedConflict->model.at(parsedConflict->model.roots.front()-1))) return false;
    }
    excludeEarlierListColumns(*opening);
    expect=Expect::ColumnList;
    return true;
  }

auto Completer::conflictAssignmentGrammar() -> bool {
    const bool mysqlFamily=mysql(dialect);
    const bool openGauss=featureStatus(dialect, options.language, SqlFeature::OpenGaussDuplicateKey)==FeatureStatus::Available;
    const bool standardConflict=(dialect==Dialect::PostgreSQL && !openGauss) || dialect==Dialect::SQLite ||
        featureStatus(dialect, options.language, SqlFeature::OpenGaussOnConflict)==FeatureStatus::Available;
    if ((!mysqlFamily && !openGauss && !standardConflict) ||
        before.size()<7 || parameterPrefix || qualifier.size()>1) return false;
    const auto word=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Word && fold(before[i].value)==value;
    };
    const auto symbol=[&](std::size_t i,std::string_view value) {
      return i<before.size() && before[i].kind==TokenKind::Symbol && before[i].value==value;
    };
    if (!word(0,"INSERT") && !word(0,"WITH") &&
        !((mysqlFamily || dialect==Dialect::SQLite) && word(0,"REPLACE"))) return false;
    if (!symbol(before.size()-1,",") && !symbol(before.size()-1,".") &&
        !word(before.size()-1,"UPDATE") && !word(before.size()-1,"SET")) return false;
    std::size_t depth=0;
    bool sawConflict=false, duplicateKey=false;
    std::optional<std::size_t> start;
    for (std::size_t i=1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) { ++depth; continue; }
      if (symbol(i,")") && depth) { --depth; continue; }
      if (depth) continue;
      if ((mysqlFamily || openGauss) && word(i,"ON") && word(i+1,"DUPLICATE") &&
          word(i+2,"KEY") && word(i+3,"UPDATE")) {
        duplicateKey=true;
        start=i+4;
        break;
      }
      if (standardConflict) {
        if (word(i,"ON") && word(i+1,"CONFLICT")) {
          sawConflict=true;
          start.reset();
        }
        if (sawConflict && word(i,"DO") && word(i+1,"UPDATE") && word(i+2,"SET")) {
          start=i+3;
        }
      }
    }
    if (!start || (!duplicateKey && !qualifier.empty())) return false;
    auto assignment=*start;
    std::set<std::string> assigned;
    for (std::size_t i=*start;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (symbol(i,"(")) ++depth;
      else if (symbol(i,")") && depth) --depth;
      else if (!depth && (word(i,"WHERE") || word(i,"RETURNING") || symbol(i,";"))) return false;
      else if (!depth && symbol(i,",")) {
        auto field=assignment;
        if (duplicateKey && field+2<i && ident(before[field]) && symbol(field+1,".")) field+=2;
        if (field+1>=i || !ident(before[field]) || !symbol(field+1,"=")) return false;
        assigned.insert(key(canonical(before[field])));
        assignment=i+1;
      }
    }
    if (depth || (assignment!=before.size() && (!duplicateKey || qualifier.size()!=1 ||
        assignment+2!=before.size() || !ident(before[assignment]) || !symbol(assignment+1,".")))) return false;
    const auto readTarget=[&](const ModelStatement &statement) {
      const auto action=duplicateKey?ConflictClause::Action::DuplicateKey:ConflictClause::Action::Update;
      if (statement.kind!=StatementKind::Insert || !statement.target ||
          statement.target->name.empty()) return false;
      const auto &target=*statement.target;
      if (!qualifier.empty() && relationKey(qualifier.front())!=relationKey(target.alias.empty()?target.name.back():target.alias))
        return false;
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      const auto arm=std::find_if(statement.conflicts.begin(), statement.conflicts.end(), [&](const auto &item) {
        return item.action==action && std::any_of(item.assignments.begin(),item.assignments.end(), [&](const auto &update) {
          return std::any_of(update.targets.begin(),update.targets.end(), [&](auto id) {
            const auto &field=statement.expressions.at(id);
            return !field.name.empty() && field.name.back()==markerName;
          });
        });
      });
      if (arm==statement.conflicts.end()) return false;
      columnListTarget=target.name;
      if (openGauss && duplicateKey && target.definition && options.language.openGaussMode &&
          options.language.openGaussMode != OpenGaussMode::MySql) {
        const auto &table=*target.definition;
        if (table.primaryKeyKnown)
          for (const auto &column : table.primaryKey) assigned.insert(key(column));
        for (const auto &columns : table.strictUniqueKeys)
          for (const auto &column : columns) assigned.insert(key(column));
      }
      for (const auto &update:arm->assignments)
        for (const auto id:update.targets) {
          const auto &field=statement.expressions.at(id);
          if (!field.name.empty() && field.name.back()!=markerName) assigned.insert(key(field.name.back()));
        }
      return true;
    };
    if (!cursorQuery || !readTarget(*cursorQuery)) {
      const auto endpoint=before[*start-1].range.end;
      auto sql=source.substr(base,endpoint-base)+" "+marker+"=0";
      const auto parsedUpdate=compile(dialect,std::move(sql),options.language,catalog,names);
      if (!parsedUpdate->syntaxValid || parsedUpdate->model.roots.size()!=1 ||
          !readTarget(parsedUpdate->model.at(parsedUpdate->model.roots.front()-1))) return false;
    }
    assignedColumns=std::move(assigned);
    expect=Expect::WriteColumn;
    if (openGauss && duplicateKey && *start==before.size())
      add("NOTHING", "NOTHING", "keep the existing conflicting row", CompletionKind::Keyword, 143);
    return true;
  }

auto Completer::openGaussDuplicateGrammar() -> bool {
    if (featureStatus(dialect, options.language, SqlFeature::OpenGaussDuplicateKey)!=FeatureStatus::Available ||
        before.empty() || quotedPrefix || parameterPrefix || !qualifier.empty() || !wordAt(before, 0, "INSERT"))
      return false;
    std::size_t depth=0;
    const auto word=[&](std::size_t i, std::string_view spelling) {
      return i<before.size() && wordAt(before, i, spelling);
    };
    for (std::size_t i=1; i<before.size(); ++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) { ++depth; continue; }
      if (isSymbol(before[i],")") && depth) { --depth; continue; }
      if (depth || !word(i,"ON") || !word(i+1,"DUPLICATE")) continue;
      const auto completed=before.size()-i;
      if (completed==2) keywordChoices={"KEY UPDATE"};
      else if (completed==3 && word(i+2,"KEY")) keywordChoices={"UPDATE"};
      else if (completed==4 && word(i+2,"KEY") && word(i+3,"UPDATE")) keywordChoices={"NOTHING"};
      else if (completed>4 && word(i+2,"KEY") && word(i+3,"UPDATE") && isSymbol(before.back(),"=")) {
        add("VALUES", "VALUES()", "column of the proposed insert row", CompletionKind::Snippet, 156, 7);
        return false;
      } else return false;
      expect=Expect::FixedKeywords;
      return true;
    }
    return false;
  }

auto Completer::conflictActionGrammar() -> bool {
    const bool sqlite = dialect == Dialect::SQLite;
    const bool openGauss = featureStatus(dialect, options.language, SqlFeature::OpenGaussOnConflict)==FeatureStatus::Available;
    const auto select = featureStatus(dialect, options.language, SqlFeature::PostgresConflictSelect);
    if ((!sqlite && !openGauss && select == FeatureStatus::Unavailable) || before.empty() ||
        !qualifier.empty() || quotedPrefix || parameterPrefix)
      return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    std::size_t depth = 0;
    bool insert = false;
    std::optional<std::size_t> conflict, action;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (depth) continue;
      insert |= word(i, "INSERT") || word(i, "REPLACE");
      if (insert && word(i, "ON") && word(i + 1, "CONFLICT")) {
        conflict = i;
        action.reset();
      }
      if (conflict && word(i, "DO")) action = i;
      if (word(i, "RETURNING")) return false;
    }
    if (!conflict || depth) return false;
    const auto last = before.size() - 1;
    const auto targetAt = *conflict + 2;
    const bool target = targetAt < before.size() &&
        (isSymbol(before[targetAt], "(") || (word(targetAt, "ON") && word(targetAt + 1, "CONSTRAINT")));
    if (action == last) {
      keywordChoices = {"NOTHING"};
      if (sqlite || target) keywordChoices.push_back("UPDATE SET");
      if (target && select == FeatureStatus::Available) keywordChoices.push_back("SELECT");
    } else if (word(last, "UPDATE") && last > *conflict && word(last - 1, "DO"))
      keywordChoices = {"SET"};
    else if (word(last, "CONFLICT") && last == *conflict + 1)
      keywordChoices = sqlite ? std::vector<std::string>{"DO NOTHING", "DO UPDATE SET"} :
                                std::vector<std::string>{"ON CONSTRAINT", "DO NOTHING"};
    else if (select == FeatureStatus::Available && action && word(*action + 1, "SELECT")) {
      const auto after = *action + 2;
      if (before.size() == after)
        keywordChoices = {"RETURNING", "WHERE", "FOR UPDATE", "FOR NO KEY UPDATE", "FOR SHARE", "FOR KEY SHARE"};
      else if (!word(after, "FOR")) return false;
      else if (last == after)
        keywordChoices = {"UPDATE", "NO KEY UPDATE", "SHARE", "KEY SHARE"};
      else if (last == after + 1 && word(last, "NO")) keywordChoices = {"KEY UPDATE"};
      else if (last == after + 1 && word(last, "KEY")) keywordChoices = {"SHARE"};
      else if (last == after + 2 && word(after + 1, "NO") && word(last, "KEY")) keywordChoices = {"UPDATE"};
      else if ((last == after + 1 && (word(last, "SHARE") || word(last, "UPDATE"))) ||
               (last == after + 2 && word(after + 1, "KEY") && word(last, "SHARE")) ||
               (last == after + 3 && word(after + 1, "NO") && word(after + 2, "KEY") && word(last, "UPDATE")))
        keywordChoices = {"RETURNING", "WHERE"};
      else return false;
    } else return false;
    expect = Expect::FixedKeywords;
    return true;
  }

auto Completer::postgresReturningGrammar() -> bool {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(18) ||
        before.empty() || !qualifier.empty() || quotedPrefix || parameterPrefix) return false;
    std::size_t depth = 0;
    std::optional<std::size_t> returning;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (!depth && word(i, "RETURNING")) returning = i;
    }
    if (!returning) return false;
    const std::size_t last = before.size() - 1, after = *returning + 1;
    if (last == *returning) {
      add("WITH", "WITH (OLD AS old_row, NEW AS new_row)", "rename the previous and current rows",
          CompletionKind::Keyword, 140, 13, 7);
      return false;
    }
    if (!word(after, "WITH")) return false;
    if (last == after) {
      add("(OLD AS …, NEW AS …)", "(OLD AS old_row, NEW AS new_row)", "return both row versions",
          CompletionKind::Snippet, 150, 8, 7);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (!isSymbol(before[after + 1], "(") || !depth) return false;
    for (std::size_t i = after + 2; i <= last; ++i)
      if (isSymbol(before[i], ")")) return false;
    if (last == after + 1 || isSymbol(before.back(), ",")) {
      bool old = false, next = false;
      for (std::size_t i = after + 2; i < last; ++i) {
        old |= word(i, "OLD") && word(i + 1, "AS");
        next |= word(i, "NEW") && word(i + 1, "AS");
      }
      if (!old) keywordChoices.push_back("OLD AS");
      if (!next) keywordChoices.push_back("NEW AS");
    } else if ((last == after + 2 || isSymbol(before[last - 1], ",")) &&
               (word(last, "OLD") || word(last, "NEW"))) keywordChoices = {"AS"};
    expect = Expect::FixedKeywords;
    return true;
  }

auto Completer::postgresIdentityOverrideGrammar() -> bool {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(10) ||
        before.empty() || quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto word = [&](std::size_t i, std::string_view spelling) {
      return i < before.size() && wordAt(before, i, spelling);
    };
    std::size_t depth = 0;
    bool merge = false, insert = false;
    std::optional<std::size_t> overriding;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) { ++depth; continue; }
      if (isSymbol(before[i], ")") && depth) { --depth; continue; }
      if (depth) continue;
      merge |= word(i, "MERGE");
      if (word(i, "INSERT")) { insert = true; overriding.reset(); }
      if (!insert) continue;
      if (word(i, "OVERRIDING")) overriding = i;
      if (word(i, "VALUES") || word(i, "SELECT") || word(i, "DEFAULT") || word(i, "RETURNING") || word(i, "WHEN")) {
        insert = false;
        overriding.reset();
      }
    }
    if (!insert || depth) return false;
    const auto last = before.size() - 1;
    if (!overriding && fold(prefix).rfind("OV", 0) == 0) {
      add("OVERRIDING", "OVERRIDING ", "identity value policy for INSERT", CompletionKind::Keyword, 145);
      return false;
    }
    if (!overriding) return false;
    if (last == *overriding) keywordChoices = {"SYSTEM VALUE", "USER VALUE"};
    else if (last == *overriding + 1 && (word(last, "SYSTEM") || word(last, "USER"))) keywordChoices = {"VALUE"};
    else if (last == *overriding + 2 && word(last, "VALUE"))
      keywordChoices = merge ? std::vector<std::string>{"VALUES"} : std::vector<std::string>{"VALUES", "SELECT", "WITH"};
    else return false;
    expect = Expect::FixedKeywords;
    return true;
  }

auto Completer::postgresCteTraversalGrammar() -> bool {
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
        !options.language.postgresAtLeast(14) || before.size() < 5 || parameterPrefix || !qualifier.empty()) return false;
    const auto size = before.size();
    const auto word = [&](std::size_t i, std::string_view value) { return i < size && wordAt(before, i, value); };
    const auto symbol = [&](std::size_t i, std::string_view value) { return i < size && isSymbol(before[i], value); };
    // Find the WITH at the cursor's depth. A view, INSERT or subquery can
    // precede it, and a finished sibling may contain its own recursive WITH.
    std::size_t start = size, nested = 0;
    for (auto k = size; k > 0;) {
      --k;
      if ((k & 63u) == 0) stop();
      if (symbol(k, ")")) { ++nested; continue; }
      if (symbol(k, "(")) {
        if (!nested) break;
        --nested;
        continue;
      }
      if (nested) continue;
      if (word(k, "WITH") && word(k + 1, "RECURSIVE")) { start = k; break; }
      if (word(k, "SELECT") || word(k, "INSERT") || word(k, "UPDATE") || word(k, "DELETE") ||
          word(k, "MERGE") || symbol(k, ";")) break;
    }
    if (start == size) return false;
    const auto offer = [&](std::vector<std::string> choices) {
      if (!quotedPrefix) keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto close = [&](std::size_t start) -> std::size_t {
      std::size_t depth = 0;
      for (auto i = start; i < size; ++i) {
        if ((i & 63u) == 0) stop();
        if (symbol(i, "(")) ++depth;
        else if (symbol(i, ")") && --depth == 0) return i + 1;
      }
      return size + 1;
    };
    const auto entryPoint = [&](std::size_t from) {
      const auto next = nextCompletionToken();
      return next == tokens.end() || !wordAt(tokens, std::size_t(next - tokens.begin()), from ? "CYCLE" : "SEARCH");
    };
    std::size_t i = start + 2;
    while (i < size) {
      stop();
      if (!ident(before[i])) return false;
      const auto name = canonical(before[i++]);
      if (symbol(i, "(")) i = close(i);
      if (!word(i++, "AS")) return false;
      if (word(i, "NOT")) ++i;
      if (word(i, "MATERIALIZED")) ++i;
      if (!symbol(i, "(")) return false;
      const auto bodyStart = i + 1;
      const auto bodyEnd = i = close(i);
      if (i > size) return false;
      if (symbol(i, ",")) { ++i; continue; }
      const auto traversalShape = [&]() -> std::shared_ptr<const TableDefinition> {
        // A matching column, schema-qualified table, or inner WITH shadow
        // doesn't make the UNION recursive. Ask the binder only at a
        // traversal completion site, never for each preceding sibling.
        bool unionQuery = false;
        for (auto k = bodyStart; k + 1 < bodyEnd; ++k) {
          if ((k & 63u) == 0) stop();
          if (word(k, "UNION")) { unionQuery = true; break; }
        }
        if (!unionQuery) return {};
        const auto begin = before[start].range.begin;
        const auto end = before[bodyEnd - 1].range.end;
        auto sql = source.substr(begin, end - begin) + " SELECT * FROM " + quote(name);
        const auto parsed = compile(dialect, std::move(sql), options.language, catalog, names);
        const auto &model = parsed->model;
        if (model.roots.empty()) return {};
        const auto &root = model.at(model.roots.front() - 1);
        if (root.ctes.empty()) return {};
        const auto &cte = root.ctes.back();
        if (cte.name != name || !cte.query || cte.query > model.queries.size()) return {};
        const auto &set = model.at(cte.query - 1).setOperation;
        if (!set || !set->recursive || !set->left || !set->right ||
            model.at(set->left - 1).setOperation || model.at(set->right - 1).setOperation) return {};
        return cte.definition;
      };
      if (i == size) {
        if (!quotedPrefix && entryPoint(0) && traversalShape()) {
          add("SEARCH", "SEARCH ", "递归查询的遍历顺序", CompletionKind::Keyword, 170);
          if (entryPoint(1))
            add("CYCLE", "CYCLE ", "检测递归查询中的重复键", CompletionKind::Keyword, 170);
        }
        return false;
      }
      const auto keyList = [&]() -> bool {
        std::set<std::string> used;
        while (true) {
          if (i == size) {
            const auto shape = traversalShape();
            if (!shape) { offer({}); return false; }
            for (const auto &column : shape->columns) {
              stop();
              if (!column.name.empty()) listColumns.push_back(column.name);
            }
            assignedColumns = std::move(used);
            columnListDetail = "递归查询的输出列";
            expect = Expect::ColumnList;
            return false;
          }
          if (!ident(before[i]) || word(i, "SET")) return false;
          used.insert(key(canonical(before[i++])));
          if (!symbol(i, ",")) break;
          ++i;
        }
        if (i == size) { offer({"SET"}); return false; }
        return word(i++, "SET");
      };
      if (word(i, "SEARCH")) {
        ++i;
        if (i == size) return offer({"DEPTH FIRST", "BREADTH FIRST"});
        if (!word(i, "DEPTH") && !word(i, "BREADTH")) return false;
        if (++i == size) return offer({"FIRST"});
        if (!word(i++, "FIRST")) return false;
        if (i == size) return offer({"BY"});
        if (!word(i++, "BY")) return false;
        if (!keyList()) return expect == Expect::FixedKeywords || expect == Expect::ColumnList;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
        if (i == size) {
          if (!quotedPrefix && entryPoint(1) && traversalShape())
            add("CYCLE", "CYCLE ", "检测递归查询中的重复键", CompletionKind::Keyword, 170);
          return false;
        }
      }
      if (word(i, "CYCLE")) {
        ++i;
        if (!keyList()) return expect == Expect::FixedKeywords || expect == Expect::ColumnList;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
        if (i == size) return offer({"TO", "USING"});
        if (word(i, "TO")) {
          const auto trailingConstant = [&](std::string_view terminator) {
            if (++i == size) { offer({"TRUE", "FALSE", "NULL"}); return false; }
            for (; i < size && !word(i, terminator); ++i) {
              if ((i & 63u) == 0) stop();
              if (word(i, "SELECT") || word(i, "INSERT") || word(i, "UPDATE") || word(i, "DELETE")) return false;
            }
            if (i == size) { offer({std::string(terminator)}); return false; }
            return true;
          };
          if (!trailingConstant("DEFAULT") || !trailingConstant("USING")) return expect == Expect::FixedKeywords;
        }
        if (!word(i++, "USING")) return false;
        if (i == size) return offer({});
        if (!ident(before[i++])) return false;
      }
      if (!symbol(i, ",")) return false;
      ++i;
    }
    return false;
  }

auto Completer::hintedTableName(std::size_t end, StatementKind *site) -> std::vector<std::string> {
    const bool sqlite = dialect == Dialect::SQLite;
    const bool sqlServer = dialect == Dialect::SQLServer;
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
      static const std::set<std::string> nonAliasClauseKeywords{
          "WHERE", "JOIN", "INNER", "LEFT", "RIGHT", "FULL", "CROSS", "OUTER",
          "NATURAL", "STRAIGHT_JOIN", "APPLY", "ON", "USING", "GROUP", "ORDER",
          "HAVING", "LIMIT", "OFFSET", "FETCH", "UNION", "INTERSECT", "EXCEPT",
          "MINUS", "SET", "VALUES", "INTO", "RETURNING", "OUTPUT", "WINDOW",
          "QUALIFY", "PREWHERE", "FOR", "WITH", "WHEN", "THEN", "ELSE", "END",
          "AND", "OR", "NOT", "AS", "SELECT", "FROM", "OPTION", "TOP",
          "DISTINCT", "PIVOT", "UNPIVOT", "TABLESAMPLE", "CONNECT", "START",
          "PARTITION", "CLUSTER", "DISTRIBUTE", "SORT", "LATERAL", "INDEXED",
          "USE", "FORCE", "IGNORE"};
      const bool clauseKeyword = before[end - 1].kind == TokenKind::Word &&
          nonAliasClauseKeywords.count(fold(before[end - 1].value));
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
    const bool sqlite = dialect == Dialect::SQLite;
    const bool sqlServer = dialect == Dialect::SQLServer;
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
    if (dialect != Dialect::SQLite || before.empty() || parameterPrefix) return false;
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

auto Completer::mysqlPartitionGrammar() -> bool {
    if (dialect != Dialect::MySQL || options.language.extension != SqlExtension::None || before.size() < 2 ||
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
    const bool includeAvailable=dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer;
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
    if (dialect == Dialect::PostgreSQL && !cockroach && options.language.postgresAtLeast(15)) {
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
      } else if (dialect == Dialect::PostgreSQL) {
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
          if (expression.kind==ExprKind::Name && expression.name.size()==1)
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
                          (dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite);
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
      if (dialect == Dialect::MariaDB)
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
    if (dialect == Dialect::PostgreSQL && word(at, "ONLY")) ++at;
    if (at == before.size()) return false;
    // An unfinished SET or INSERT list has no bound target yet. Keep @t
    // separate from the catalog identifier [@t], even for missing bindings.
    const bool local = sqlServerVariableAt(at);
    if (!local && !ident(before[at])) return false;
    std::vector<std::string> target{local ? before[at].value : canonical(before[at])};
    ++at;
    if (!local && dialect == Dialect::SQLServer && symbol(at, ".") && symbol(at + 1, ".")) {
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
    if (dialect!=Dialect::SQLServer || parameterPrefix) return false;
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
    if (dialect == Dialect::SQLServer && columnListTarget.size() == 3 && columnListTarget[1].empty()) {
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
          (nameSite.ttlColumns && (dialect == Dialect::TiDB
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
    const bool pg=dialect==Dialect::PostgreSQL, ms=dialect==Dialect::SQLServer;
    const bool nativePg = pg && usesCoreSqlGrammar(options.language.extension);
    const bool maria=dialect==Dialect::MariaDB, tidb=dialect==Dialect::TiDB;
    const bool tableGuard=pg || maria || options.language.extension == SqlExtension::Dameng;
    const bool dropGuard=tableGuard || tidb ||
        (ms && (options.language.extension != SqlExtension::None || options.language.sqlServerAtLeast(13)));
    const bool family=mysql(dialect), ora=dialect==Dialect::Oracle, sqlite=dialect==Dialect::SQLite;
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
    const bool partitionAction = dialect == Dialect::MySQL && word(at + 1, "PARTITION");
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
      if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None)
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
      if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None)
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
      if (dialect == Dialect::MySQL && action == at) {
        using Kind = PartitionOperationKind;
        choices.push_back("PARTITION BY");
        for (const auto kind : {Kind::Remove, Kind::Add, Kind::Reorganize, Kind::Coalesce, Kind::Drop, Kind::Truncate,
                                Kind::Analyze, Kind::Check, Kind::Optimize, Kind::Rebuild, Kind::Repair,
                                Kind::Exchange, Kind::DiscardTablespace, Kind::ImportTablespace})
          choices.push_back(partitionOperationName(kind));
      }
      return keywords(std::move(choices));
    }
    if (dialect == Dialect::MySQL && action == at) {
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
    if (drop && dialect == Dialect::MySQL && options.language.extension == SqlExtension::None) {
      if (action + 1 == before.size() && qualifier.empty() && !quotedPrefix)
        add("FOREIGN KEY", "FOREIGN KEY ", "foreign key constraint", CompletionKind::Keyword, 145);
      if (word(action + 1, "FOREIGN") && action + 2 == before.size()) return keywords({"KEY"});
    }
    if (alter && action + 1 == before.size() && qualifier.empty() && !quotedPrefix &&
        featureStatus(dialect, options.language, SqlFeature::MySqlIndexVisibility) == FeatureStatus::Available) {
      add("INDEX", "INDEX ", "index visibility", CompletionKind::Keyword, 150);
      if (dialect == Dialect::MariaDB)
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
    if (dialect == Dialect::MySQL && action == at && action + 1 == before.size() &&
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
    const bool sqlite=dialect==Dialect::SQLite;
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
            else if (expression.kind == ExprKind::Name && !expression.name.empty())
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
    const bool tidb = dialect == Dialect::TiDB;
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
    if (dialect == Dialect::OceanBase && create &&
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
      if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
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
    const bool diagnostics = head == 1 && (dialect == Dialect::MySQL || dialect == Dialect::MariaDB);
    const bool replication = dialect == Dialect::MySQL && options.language.extension == SqlExtension::None && head == 1;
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
        if (dialect == Dialect::TiDB) return keywords({"TABLE","VIEW","DATABASE","SCHEMA"});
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
      if (dialect == Dialect::TiDB) return keywords({});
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
    if ((dialect!=Dialect::MySQL && dialect!=Dialect::MariaDB) || quotedPrefix ||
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
    const bool replace=dialect==Dialect::MariaDB && word(1,"OR") && word(2,"REPLACE");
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
    if (dialect != Dialect::MySQL && dialect != Dialect::MariaDB) return false;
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
    const bool pg = dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension);
    const bool ms = dialect == Dialect::SQLServer;
    const bool oracle = dialect == Dialect::Oracle;
    const bool my = dialect == Dialect::MySQL || dialect == Dialect::MariaDB;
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
        (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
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
        dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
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

auto Completer::rowFunctionEndsAt(std::size_t end) -> bool {
    if (dialect!=Dialect::PostgreSQL || end<4 || before[end-1].kind!=TokenKind::Symbol ||
        before[end-1].value!=")") return false;
    const auto word=[&](std::size_t at,std::string_view spelling) {
      return before[at].kind==TokenKind::Word && fold(before[at].value)==spelling;
    };
    std::size_t closed=0;
    for (auto i=end; i>1 && end-i<384;) {
      stop();
      const auto &token=before[--i];
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value==")") ++closed;
      else if (token.value=="(" && --closed==0) {
        auto name=i-1;
        if (name && word(name,"FROM") && word(name-1,"ROWS")) {
          --name;
        } else {
          if (!ident(before[name])) return false;
          while (name >= 2 && isSymbol(before[name - 1], ".") && ident(before[name - 2]))
            name -= 2;
        }
        if (name && word(name-1,"LATERAL")) --name;
        if (!name) return false;
        if (word(name-1,"FROM") || word(name-1,"JOIN") || word(name-1,"USING")) return true;
        if (before[name-1].kind!=TokenKind::Symbol || before[name-1].value!=",") return false;
        // Commas in SELECT lists do not introduce table sources.
        std::size_t depth=0;
        for (auto at=name-1;at>0 && name-at<384;) {
          const auto &token=before[--at];
          if (token.kind==TokenKind::Symbol && token.value==")") ++depth;
          if (token.kind==TokenKind::Symbol && token.value=="(") {
            if (!depth) return false;
            --depth;
          }
          if (depth || token.kind!=TokenKind::Word) continue;
          if (word(at,"FROM")) return true;
          if (word(at,"SELECT") || word(at,"WHERE") || word(at,"BY") || word(at,"HAVING")) return false;
        }
        return false;
      }
    }
    return false;
  }

auto Completer::rowOrdinalityGrammar() -> bool {
    if (before.size()<5 || quotedPrefix || parameterPrefix || !qualifier.empty() ||
        before.back().kind!=TokenKind::Word || fold(before.back().value)!="WITH" ||
        !rowFunctionEndsAt(before.size()-1)) return false;
    const auto after=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t at) { return token.range.begin<at; });
    const auto next=std::find_if(after,tokens.end(),
        [](const Token &token) { return token.kind!=TokenKind::Comment; });
    if (next!=tokens.end() && next->kind==TokenKind::Word && fold(next->value)=="ORDINALITY")
      return false;
    keywordChoices={"ORDINALITY"};
    expect=Expect::FixedKeywords;
    return true;
  }

auto Completer::groupConcatGrammar() -> bool {
    if (!mysql(dialect) || options.language.extension != SqlExtension::None ||
        parameterPrefix || quotedPrefix || !qualifier.empty() || before.size() < 2) return false;
    std::size_t depth = 0, open = before.size();
    for (auto i = before.size(); i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], ")")) ++depth;
      else if (isSymbol(before[i], "(")) {
        if (depth) --depth;
        else { open = i; break; }
      }
    }
    if (!open || open == before.size() || (open >= 2 && isSymbol(before[open - 2], "."))) return false;
    const bool jsonArray = dialect == Dialect::MariaDB && mySqlJsonAggregateAvailable(dialect, options.language) &&
                           wordAt(before, open - 1, "JSON_ARRAYAGG");
    if (!jsonArray && !wordAt(before, open - 1, "GROUP_CONCAT")) return false;
    const auto last = [&](std::string_view word) { return wordAt(before, before.size() - 1, word); };
    if (open + 1 == before.size()) {
      add("DISTINCT", "DISTINCT ", "aggregate distinct values", CompletionKind::Keyword, 154);
      if (dialect == Dialect::TiDB)
        add("ALL", "ALL ", "all aggregate values", CompletionKind::Keyword, 153);
      return false;
    }
    enum class Clause { Value, Order, Separator, Limit };
    auto clause = Clause::Value;
    for (auto i = open + 1; i < before.size(); ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(before[i], "(")) ++depth;
      else if (isSymbol(before[i], ")")) --depth;
      else if (!depth && !(i && isSymbol(before[i - 1], "."))) {
        if (wordAt(before, i, "ORDER")) clause = Clause::Order;
        else if (!jsonArray && wordAt(before, i, "SEPARATOR")) clause = Clause::Separator;
        else if (wordAt(before, i, "LIMIT")) clause = Clause::Limit;
      }
    }
    if (clause == Clause::Order && last("ORDER")) {
      expect = Expect::FixedKeywords;
      keywordChoices = {"BY"};
      return true;
    }
    if (clause == Clause::Separator && last("SEPARATOR")) {
      expect = Expect::FixedKeywords;
      add("', '", "', '", "delimiter between values", CompletionKind::Snippet, 155);
      return true;
    }
    if (clause == Clause::Limit) {
      expect = Expect::FixedKeywords;
      if (last("LIMIT") || last("OFFSET") || isSymbol(before.back(), ",")) {
        punctuationCompletion = true;
        add("10", "10", "number of rows", CompletionKind::Snippet, 150);
        add("?", "?", "bind the row count", CompletionKind::Snippet, 145);
      } else if (before.size() >= 2 && wordAt(before, before.size() - 2, "LIMIT")) {
        keywordChoices = {"OFFSET"};
      }
      return true;
    }
    const auto &end = before.back();
    const bool endedValue = end.kind == TokenKind::Identifier || end.kind == TokenKind::Number ||
        end.kind == TokenKind::String || end.kind == TokenKind::BinaryLiteral ||
        isSymbol(end, ")") || (end.kind == TokenKind::Word && !last("DISTINCT") &&
        !last("DISTINCTROW") && !last("ALL") && !last("BY") && !last("AND") &&
        !last("OR") && !last("NOT") && !last("WHEN") && !last("THEN") && !last("ELSE"));
    if (!endedValue) return false;
    if (clause == Clause::Value)
      add("ORDER BY", "ORDER BY ", "order values inside the aggregate", CompletionKind::Keyword, 153);
    else if (clause == Clause::Order && !last("ASC") && !last("DESC")) {
      add("ASC", "ASC", "ascending aggregate order", CompletionKind::Keyword, 145);
      add("DESC", "DESC", "descending aggregate order", CompletionKind::Keyword, 145);
    }
    if (!jsonArray && clause != Clause::Separator)
      add("SEPARATOR", "SEPARATOR ''", "delimiter between values", CompletionKind::Keyword, 154, 11);
    if (dialect == Dialect::MariaDB)
      add("LIMIT", "LIMIT ", "limit inputs to this aggregate", CompletionKind::Keyword, 152);
    expect = Expect::FixedKeywords;
    return true;
  }

auto Completer::oracleListAggGrammar() -> bool {
    if (dialect != Dialect::Oracle || quotedPrefix || parameterPrefix || !qualifier.empty() || before.size() < 3)
      return false;
    const auto size = before.size();
    const auto word = [&](std::size_t i, std::string_view name) { return i < size && wordAt(before, i, name); };
    const auto symbol = [&](std::size_t i, std::string_view punct) { return i < size && isSymbol(before[i], punct); };
    const auto offer = [&](std::vector<std::string> choices) {
      keywordChoices = std::move(choices);
      expect = Expect::FixedKeywords;
      return true;
    };
    const auto listOpen = [&](std::size_t open) {
      return open && word(open - 1, "LISTAGG") && (open == 1 || !symbol(open - 2, "."));
    };
    const auto completedOpen = [&](std::size_t end) -> std::optional<std::size_t> {
      if (!symbol(end, ")")) return {};
      std::size_t depth = 1;
      for (auto i = end; i > 0;) {
        --i;
        if ((i & 63u) == 0) stop();
        if (symbol(i, ")")) ++depth;
        else if (symbol(i, "(") && --depth == 0) return i;
      }
      return {};
    };
    const auto finishedList = [&](std::size_t end) {
      const auto open = completedOpen(end);
      return open && listOpen(*open);
    };
    const auto last = size - 1;
    if (word(last, "WITHIN") && finishedList(last - 1)) return offer({"GROUP"});
    if (last >= 2 && word(last, "GROUP") && word(last - 1, "WITHIN") && finishedList(last - 2))
      return offer({"("});
    if (last >= 3 && symbol(last, "(") && word(last - 1, "GROUP") && word(last - 2, "WITHIN") && finishedList(last - 3)) {
      punctuationCompletion = true;
      return offer({"ORDER BY"});
    }
    if (last >= 4 && word(last, "ORDER") && symbol(last - 1, "(") && word(last - 2, "GROUP") &&
        word(last - 3, "WITHIN") && finishedList(last - 4)) return offer({"BY"});
    const auto finishedOrder = [&](std::size_t close) {
      const auto open = completedOpen(close);
      return open && *open >= 3 && word(*open - 1, "GROUP") && word(*open - 2, "WITHIN") && finishedList(*open - 3);
    };
    if (finishedList(last) || finishedOrder(last)) {
      const auto next = nextCompletionToken();
      const auto following = next != tokens.end() && next->kind == TokenKind::Word ? fold(next->value) : std::string{};
      if (finishedList(last) && following != "WITHIN" && following != "OVER") {
        const std::string order = "WITHIN GROUP (ORDER BY ";
        add("WITHIN GROUP", order + ")", "order values inside Oracle LISTAGG", CompletionKind::Keyword, 155, order.size());
      }
      if (following != "OVER" && following != "WITHIN")
        add("OVER", "OVER ()", "analyze LISTAGG in partitions", CompletionKind::Keyword, 150, 6);
      return false;
    }
    if (symbol(last, "(") && word(last - 1, "OVER") && (finishedList(last - 2) || finishedOrder(last - 2))) {
      punctuationCompletion = true;
      return offer({"PARTITION BY"});
    }
    std::size_t depth = 0;
    for (auto i = size; i > 0;) {
      --i;
      if ((i & 63u) == 0) stop();
      if (symbol(i, ")")) { ++depth; continue; }
      if (!symbol(i, "(")) continue;
      if (depth) { --depth; continue; }
      if (!listOpen(i)) return false;
      auto on = size;
      for (auto j = i + 1; j < size; ++j) {
        if ((j & 63u) == 0) stop();
        if (symbol(j, "(")) ++depth;
        else if (symbol(j, ")") && depth) --depth;
        else if (!depth && word(j, "ON")) { on = j; break; }
      }
      if (on == size) {
        if (last == i || symbol(last, ",")) punctuationCompletion = true;
        const auto kind = before[last].kind;
        if (last > i && !word(last, "DISTINCT") && !word(last, "ALL") &&
            (ident(before[last]) || kind == TokenKind::String || kind == TokenKind::Number ||
             kind == TokenKind::Parameter || symbol(last, ")")))
          add("ON OVERFLOW", "ON OVERFLOW ", "Oracle LISTAGG size limit policy", CompletionKind::Keyword, 155);
        return false;
      }
      if (last == on) return offer({"OVERFLOW"});
      if (!word(on + 1, "OVERFLOW")) return false;
      if (last == on + 1) return offer({"TRUNCATE", "ERROR"});
      if (word(on + 2, "ERROR")) return offer({});
      if (!word(on + 2, "TRUNCATE")) return false;
      if (word(last, "WITH") || word(last, "WITHOUT")) return offer({"COUNT"});
      if (word(last, "COUNT") && (word(last - 1, "WITH") || word(last - 1, "WITHOUT"))) return offer({});
      add("WITH COUNT", "WITH COUNT", "include the number of omitted values", CompletionKind::Keyword, 155);
      add("WITHOUT COUNT", "WITHOUT COUNT", "omit the number of truncated values", CompletionKind::Keyword, 155);
      return false;
    }
    return false;
  }

auto Completer::orderedSetGrammar() -> bool {
    const bool exact = featureStatus(dialect, options.language, SqlFeature::SqlServerExactPercentiles) == FeatureStatus::Available;
    const bool approximate = featureStatus(dialect, options.language, SqlFeature::SqlServerApproxPercentiles) == FeatureStatus::Available;
    const bool concat = featureStatus(dialect, options.language, SqlFeature::SqlServerStringAggOrder) == FeatureStatus::Available;
    const bool postgres = dialect == Dialect::PostgreSQL;
    if ((!exact && !approximate && !concat && !postgres) || quotedPrefix || parameterPrefix ||
        !qualifier.empty() || before.size()<3) return false;
    const auto i=before.size()-1;
    const auto sqlServerPercentile = [&](std::size_t name) {
      if (before[name].kind != TokenKind::Word || (name && isSymbol(before[name - 1], "."))) return false;
      const auto native = fold(before[name].value);
      return (exact && sqlServerExactPercentile(native)) || (approximate && sqlServerApproxPercentile(native));
    };
    const auto existing = [&](std::string_view keyword) {
      const auto end = skipHorizontal(result.replacement.end);
      const auto next = std::find_if(tokens.begin(), tokens.end(), [&](const auto &token) {
        return token.kind != TokenKind::Comment && token.range.begin >= end;
      });
      return next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == keyword;
    };
    if (exact && sqlServerExactOrderedSetAt(i) && !existing("OVER")) {
      add("OVER", "OVER ()", "SQL Server percentile window", CompletionKind::Keyword, 155, 6);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (exact && wordAt(before, i, "OVER") && sqlServerExactOrderedSetAt(i - 1)) {
      add("PARTITION BY", "(PARTITION BY )", "SQL Server percentile partition", CompletionKind::Keyword, 155, 14);
      expect = Expect::FixedKeywords;
      return true;
    }
    if (isSymbol(before[i], "(") && sqlServerPercentile(i - 1)) {
      expect = Expect::FixedKeywords;
      for (const auto *value : {"0.1", "0.5", "0.9"})
        add(value, value, "percentile fraction", CompletionKind::Snippet, 150);
      return true;
    }
    if (wordAt(before,i,"WITHIN") && isSymbol(before[i-1],")"))
      keywordChoices=postgres && options.language.calciteExtensions?std::vector<std::string>{"GROUP","DISTINCT"}:
          std::vector<std::string>{"GROUP"};
    else if (i>=2 && isSymbol(before[i],"(") && wordAt(before,i-1,"GROUP") && wordAt(before,i-2,"WITHIN"))
      keywordChoices={"ORDER BY"};
    else if (i>=3 && wordAt(before,i,"ORDER") && isSymbol(before[i-1],"(") &&
             wordAt(before,i-2,"GROUP") && wordAt(before,i-3,"WITHIN"))
      keywordChoices={"BY"};
    else if (isSymbol(before[i],")")) {
      std::size_t depth=1, open=i;
      while (open) {
        if ((open&63u)==0) stop();
        --open;
        if (isSymbol(before[open],")")) ++depth;
        if (isSymbol(before[open],"(") && --depth==0) break;
      }
      if (!open || depth) return false;
      const bool supported = postgres ?
          wordAt(before,open-1,"MODE") || wordAt(before,open-1,"PERCENTILE_DISC") ||
          wordAt(before,open-1,"PERCENTILE_CONT") :
          sqlServerPercentile(open - 1) || (concat && wordAt(before, open - 1, "STRING_AGG") &&
              (open < 2 || !isSymbol(before[open - 2], ".")));
      if (!supported || existing("WITHIN")) return false;
      const std::string clause="WITHIN GROUP (ORDER BY ";
      const bool analytic = exact && sqlServerExactPercentile(fold(before[open - 1].value));
      add("WITHIN GROUP",clause + (analytic ? ") OVER ()" : ")"),
          postgres ? "ordered-set aggregate" : "SQL Server aggregate ordering",
          CompletionKind::Keyword,150,clause.size());
    } else return false;
    expect=Expect::FixedKeywords;
    return true;
  }

} // namespace quesail::sql::compiler::completion_detail
