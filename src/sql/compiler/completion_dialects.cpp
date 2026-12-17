#include "completion_internal.hpp"

namespace quesail::sql::compiler::completion_detail {

auto Completer::unpivotHeaderGrammar() -> bool {
    const bool nullOptions=unpivotNullOptions();
    if ((!nullOptions && dialect!=Dialect::SQLServer) || quotedPrefix || parameterPrefix ||
        !qualifier.empty() || before.size()<4) return false;
    const auto end=before.size();
    const auto keyword=[&](std::vector<std::string> choices) {
      keywordChoices=std::move(choices);
      expect=Expect::FixedKeywords;
      return true;
    };
    const auto nullMode=[&](std::size_t i) {
      return wordAt(before,i,"INCLUDE") || wordAt(before,i,"EXCLUDE");
    };
    if (nullOptions && wordAt(before,end-1,"UNPIVOT"))
      return keyword({"INCLUDE NULLS","EXCLUDE NULLS"});
    if (nullOptions && wordAt(before,end-2,"UNPIVOT") && nullMode(end-1))
      return keyword({"NULLS"});
    if (unpivotHasFor(end)) return keyword({"FOR"});
    if (unpivotHasIn(end)) return keyword({"IN"});
    return false;
  }

auto Completer::unpivotInputGrammar() -> bool {
    if (!unpivotInputClosings) return false;
    expect=Expect::ColumnList;
    columnListDetail="input column of UNPIVOT";
    const auto markerName=canonicalIdentifier(dialect,marker,false);
    for (const auto *program:programs)
      for (const auto &query:program->queries)
        for (const auto &table:query.tables) {
          stop();
          if (!table.unpivot || !table.unpivotInput) continue;
          const auto &inputs=table.unpivot->inputs;
          const auto branch=std::find_if(inputs.begin(),inputs.end(),[&](const auto &input) {
            return std::find(input.columns.begin(),input.columns.end(),markerName)!=input.columns.end();
          });
          if (branch==inputs.end()) continue;
          const auto exclude=[&](const auto &input) {
            for (const auto &field:input.columns)
              if (field!=markerName) assignedColumns.insert(key(field));
          };
          if (table.unpivot->measures.size()==1)
            for (const auto &input:inputs) exclude(input);
          else exclude(*branch);
          for (const auto &field:table.unpivotInput->columns) listColumns.push_back(field.name);
          return true;
        }
    return true;
  }

auto Completer::pivotGrammar() -> bool {
    if (pivotSite==PivotSite::None) return false;
    expect=Expect::FixedKeywords;
    if (pivotSite==PivotSite::For || pivotSite==PivotSite::In) {
      if (!quotedPrefix) keywordChoices={pivotSite==PivotSite::For?"FOR":"IN"};
    } else if (pivotSite==PivotSite::Aggregate) {
      const bool literalBuckets=unpivotNullOptions();
      if (!quotedPrefix)
        for (const std::string name:{"SUM","COUNT","AVG","MIN","MAX","COUNT_BIG"}) {
          if (literalBuckets && name=="COUNT_BIG") continue;
          const bool star=literalBuckets && name=="COUNT";
          const auto insert=name+(star?"(*)":"()");
          add(name,insert,"aggregate in PIVOT",CompletionKind::Function,145,name.size()+1,star?1:0);
        }
    } else {
      expect=Expect::ColumnList;
      columnListDetail=pivotSite==PivotSite::Argument?"aggregate input of PIVOT":"axis input of PIVOT";
      const auto markerName=canonicalIdentifier(dialect,marker,false);
      for (const auto *program:programs)
        for (const auto &query:program->queries)
          for (const auto &table:query.tables) {
            stop();
            if (!table.pivot || !table.pivotInput) continue;
            const auto &slot=pivotSite==PivotSite::Argument?table.pivot->argument:table.pivot->axes;
            if (std::find(slot.begin(),slot.end(),markerName)==slot.end()) continue;
            if (pivotSite==PivotSite::Axis)
              for (const auto &column:slot)
                if (column!=markerName) assignedColumns.insert(key(column));
            for (const auto &field:table.pivotInput->columns) listColumns.push_back(field.name);
            result.parsedScope=true;
            return true;
          }
    }
    return true;
  }

void Completer::locateWildcardExclusion() {
    const auto extension = options.language.extension;
    const bool starRocks = extension == SqlExtension::StarRocks;
    const bool doris = isDorisGrammar(extension);
    if (parameterPrefix || (!doris && !qualifier.empty()) || before.size() < 2) return;
    const auto modifierAt = [&](std::size_t index) {
      return (starRocks && wordAt(before, index, "EXCLUDE")) ||
             ((extension == SqlExtension::ClickHouse || starRocks || doris) && wordAt(before, index, "EXCEPT"));
    };
    if (!starRocks && !doris && extension != SqlExtension::ClickHouse) return;
    const auto open = openingParenthesis(before.size());
    if (open && *open >= 2 && modifierAt(*open - 1) &&
        (*open + 1 == before.size() || isSymbol(before.back(), ",") ||
         (doris && !qualifier.empty() && isSymbol(before.back(), ".")))) {
      wildcardExclusionStar = wildcardModifierStar(*open - 1, doris ? "REPLACE" : "");
      if (wildcardExclusionStar) wildcardExclusionOpening = open;
    } else if (!starRocks && !doris && modifierAt(before.size() - 1) &&
               isSymbol(before[before.size() - 2], "*")) {
      wildcardExclusionStar = before.size() - 2;
    }
  }

void Completer::dorisWildcardColumns(const std::vector<std::string> &starRelation) {
    const auto matches = [](const ModelTable &table, const auto &reverseName) {
      if (reverseName.empty()) return true;
      if (!table.alias.empty()) return reverseName.size() == 1 && table.alias == reverseName.front();
      return reverseName.size() <= table.name.size() &&
          std::equal(reverseName.begin(), reverseName.end(), table.name.rbegin());
    };
    std::unordered_map<std::string, std::vector<std::vector<std::string>>> used;
    const auto replacements = dorisReplacementOpening.has_value();
    const auto addExclusions = [&](std::size_t start, std::size_t end) {
      std::vector<std::string> name;
      const auto add = [&] {
        if (name.empty()) return;
        const auto column = fold(name.back());
        name.pop_back();
        std::reverse(name.begin(), name.end());
        used[column].push_back(std::move(name));
        name.clear();
      };
      for (auto i = start; i < end; ++i) {
        stop();
        if (isSymbol(before[i], ",")) add();
        else if (ident(before[i])) name.push_back(before[i].value);
      }
      if (end < before.size()) add();
    };
    if (replacements) {
      if (cursorQuery)
        for (const auto &projection : cursorQuery->projections) {
          const auto &expression = cursorQuery->expressions.at(projection.expression);
          if (expression.kind != ExprKind::Star ||
              expression.origin.end + base != before[*dorisReplacementStar].range.end) continue;
          for (const auto &column : projection.excludedColumns) {
            std::vector<std::string> prefix(column.name.rbegin() + 1, column.name.rend());
            used[fold(column.name.back())].push_back(std::move(prefix));
          }
        }
      const auto lead = *dorisReplacementOpening - 1;
      if (lead && isSymbol(before[lead - 1], ")"))
        if (const auto exclusions = openingParenthesis(lead - 1); exclusions)
          addExclusions(*exclusions + 1, lead - 1);
      std::size_t depth = 0;
      for (auto i = *dorisReplacementOpening + 1; i < before.size(); ++i) {
        stop();
        if (isSymbol(before[i], "(")) ++depth;
        else if (isSymbol(before[i], ")") && depth) --depth;
        else if (!depth && isSymbol(before[i], ",") && i && ident(before[i - 1]))
          used[fold(before[i - 1].value)].push_back({});
      }
    } else {
      addExclusions(*wildcardExclusionOpening + 1, before.size());
      if (cursorQuery)
        for (const auto &projection : cursorQuery->projections) {
          const auto &expression = cursorQuery->expressions.at(projection.expression);
          if (expression.kind != ExprKind::Star ||
              expression.origin.end + base != before[*wildcardExclusionStar].range.end) continue;
          for (const auto &replacement : projection.replacements)
            used[fold(replacement.target)].push_back({});
        }
    }
    struct Candidate {
      const ModelTable *table;
      const ColumnDefinition *column;
    };
    std::vector<Candidate> candidates;
    std::unordered_map<std::string, std::size_t> counts;
    const std::vector<std::string> selected(qualifier.rbegin(), qualifier.rend());
    const auto collect = [&](const ModelTable &table) {
      if (!table.definition || !matches(table, selected)) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (candidates.size() >= options.maxCatalogEntries) {
          result.truncated = true;
          break;
        }
        ++counts[fold(column.name)];
        candidates.push_back({&table, &column});
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) collect(table);
    else
      for (const auto &relation : visible) collect(relation.table);
    for (const auto &candidate : candidates) {
      stop();
      const auto &table = *candidate.table;
      const auto &column = candidate.column->name;
      if (selected.empty() && !matches(table, starRelation)) continue;
      const auto keyName = fold(column);
      const auto excluded = used.find(keyName);
      if (excluded != used.end() &&
          std::any_of(excluded->second.begin(), excluded->second.end(), [&](const auto &prefix) {
            stop();
            return matches(table, prefix);
          })) continue;
      if (!selected.empty() || counts.at(keyName) == 1) {
        listColumns.push_back(column);
      } else if (!replacements && (!table.alias.empty() || !table.name.empty())) {
        const auto &relation = table.alias.empty() ? table.name.back() : table.alias;
        add(relation + "." + column, spelling(relation) + "." + spelling(column),
            "qualify the column to exclude", CompletionKind::Column, 140, std::string::npos, 0,
            result.replacement, column);
      }
    }
  }

void Completer::locateDuckDbWildcard() {
    if (options.language.extension != SqlExtension::DuckDb || parameterPrefix || before.size() < 3) return;
    const auto isModifier = [&](std::size_t index) {
      return wordAt(before, index, "EXCLUDE") || wordAt(before, index, "REPLACE") ||
             wordAt(before, index, "RENAME");
    };
    const auto backward = [&](std::size_t end, auto accepts) -> std::optional<std::size_t> {
      std::size_t depth = 0;
      while (end) {
        --end;
        if ((end & 127u) == 0) stop();
        if (isSymbol(before[end], ")")) ++depth;
        else if (isSymbol(before[end], "(")) {
          if (!depth) break;
          --depth;
        } else if (!depth) {
          if (accepts(end)) return end;
          if (wordAt(before, end, "SELECT") || wordAt(before, end, "FROM") ||
              isSymbol(before[end], ",") || isSymbol(before[end], ";")) break;
        }
      }
      return {};
    };
    auto opening = openingParenthesis(before.size());
    if (opening && (!*opening || !isModifier(*opening - 1))) opening.reset();
    const auto modifier = opening ? std::optional<std::size_t>(*opening - 1) : backward(before.size(), isModifier);
    if (!modifier) return;
    const auto star = backward(*modifier, [&](std::size_t i) {
      return i && isSymbol(before[i], "*") && (isSymbol(before[i - 1], ".") ||
          isSymbol(before[i - 1], ",") || wordAt(before, i - 1, "SELECT") ||
          wordAt(before, i - 1, "ALL") || wordAt(before, i - 1, "DISTINCT"));
    });
    if (!star) return;

    bool alias = false;
    std::size_t depth = 0;
    for (auto i = opening ? *opening + 1 : *modifier + 1; i < before.size(); ++i) {
      if ((i & 127u) == 0) stop();
      if (isSymbol(before[i], "(")) ++depth;
      else if (isSymbol(before[i], ")") && depth) --depth;
      else if (!depth && wordAt(before, i, "AS")) alias = true;
      else if (!depth && isSymbol(before[i], ",")) alias = false;
    }
    using Kind = DuckDbWildcardKind;
    const auto kind = wordAt(before, *modifier, "EXCLUDE") ? Kind::Exclude :
        wordAt(before, *modifier, "RENAME") ? (alias ? Kind::RenameTarget : Kind::RenameSource) :
        alias ? Kind::ReplaceTarget : Kind::ReplaceValue;
    duckDbWildcard = DuckDbWildcardSite{*star, opening.has_value(), kind};
  }

auto Completer::duckDbWildcardRecovery() const -> std::string {
    if (!duckDbWildcard) return {};
    const auto next = nextCompletionToken();
    const bool boundary = next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") ||
        (next->kind == TokenKind::Word && (fold(next->value) == "FROM" ||
                                          fold(next->value) == "REPLACE" || fold(next->value) == "RENAME"));
    const bool close = next != tokens.end() && isSymbol(*next, ")");
    using Kind = DuckDbWildcardKind;
    std::string suffix;
    if ((boundary || close) && (duckDbWildcard->kind == Kind::RenameSource ||
                                duckDbWildcard->kind == Kind::ReplaceValue))
      suffix = " AS nvd_wildcard_target";
    if (boundary && duckDbWildcard->open) suffix += ")";
    return suffix;
  }

auto Completer::duckDbColumnSelectorGrammar() -> bool {
    using Site = DuckDbColumnCompletion;
    const auto site = nameSite.duckDbColumns;
    if (site == Site::None) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix) return true;
    if (site == Site::Argument) {
      if (!quotedPrefix)
        add("*", "*", "all visible columns", CompletionKind::Keyword, 147);
      if (qualifier.empty() && !quotedPrefix) {
        add("LAMBDA", "lambda column_name: ", "select by column name or optional index",
            CompletionKind::Snippet, 143, 7, 11);
        add("['']", "['']", "choose columns by name", CompletionKind::Keyword, 144, 2);
        add("''", "''", "choose columns by regular expression", CompletionKind::Keyword, 140, 1);
        for (const auto &relation : visible) {
          stop();
          if (relation.alias.empty()) continue;
          add(relation.alias + ".*", spelling(relation.alias) + ".*",
              "columns from " + relation.alias, CompletionKind::Alias, 136);
        }
      }
      return true;
    }
    if (!qualifier.empty() || quotedPrefix) return true;
    std::set<std::string> listed;
    for (const auto &name : nameSite.duckDbSelectedColumns) listed.insert(fold(name));
    std::size_t visited = 0;
    for (const auto &relation : visible) {
      const auto table = definition(relation);
      if (!table) continue;
      for (const auto &column : table->columns) {
        if ((visited++ & 127u) == 0) stop();
        if (visited > options.maxCatalogEntries) { result.truncated = true; return true; }
        if (!listed.insert(fold(column.name)).second) continue;
        std::string literal = "'";
        for (const auto ch : column.name) {
          if (ch == '\'') literal += '\'';
          literal += ch;
        }
        literal += '\'';
        add(column.name, literal, "column selected by its name", CompletionKind::Column, 145);
      }
    }
    return true;
  }

auto Completer::duckDbWildcardGrammar() -> bool {
    using Kind = DuckDbWildcardKind;
    if (!duckDbWildcard || duckDbWildcard->kind == Kind::ReplaceValue) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const bool replace = duckDbWildcard->kind == Kind::ReplaceTarget;
    if (duckDbWildcard->kind == Kind::RenameTarget || (replace && !qualifier.empty())) return true;
    const auto overlaps = [&](const auto &a, const auto &b) {
      const auto size = std::min(a.size(), b.size());
      return std::equal(a.rbegin(), a.rbegin() + size, b.rbegin(),
          [&](const auto &x, const auto &y) { return fold(x) == fold(y); });
    };
    std::vector<std::string> prefix;
    for (auto i = duckDbWildcard->star; i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2]); i -= 2)
      prefix.insert(prefix.begin(), before[i - 2].value);

    std::unordered_map<std::string, std::vector<std::vector<std::string>>> used;
    const auto record = [&](const std::vector<std::string> &name) {
      used[fold(name.back())].push_back(name);
    };
    if (cursorQuery)
      for (const auto &projection : cursorQuery->projections) {
        stop();
        const auto &star = cursorQuery->expressions.at(projection.expression);
        if (star.kind != ExprKind::Star || star.origin.end + base != before[duckDbWildcard->star].range.end)
          continue;
        for (const auto &column : projection.excludedColumns) record(column.name);
        for (const auto &column : projection.replacements) record({column.target});
        for (const auto &column : projection.renames) record(column.source);
        break;
      }

    std::unordered_set<std::string> offered;
    std::size_t examined = 0;
    const auto collect = [&](const ModelTable &table) {
      if (!table.definition) return;
      auto owner = table.alias.empty() ? table.name : std::vector<std::string>{table.alias};
      if (owner.empty()) owner = {table.definition->name};
      if ((!prefix.empty() && (owner.size() < prefix.size() || !overlaps(owner, prefix))) ||
          (!qualifier.empty() && (owner.size() < qualifier.size() || !overlaps(owner, qualifier)))) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (examined++ >= options.maxCatalogEntries) { result.truncated = true; break; }
        auto folded = fold(column.name);
        if (offered.count(folded)) continue;
        auto name = qualifier;
        name.push_back(column.name);
        if (const auto found = used.find(folded); found != used.end() &&
            std::any_of(found->second.begin(), found->second.end(), [&](const auto &entry) {
              return overlaps(entry, name);
            })) continue;
        offered.insert(std::move(folded));
        add(column.name, spelling(column.name, quotedPrefix),
            replace ? "column to replace" : duckDbWildcard->kind == Kind::RenameSource
                ? "source column to rename" : "column to exclude",
            CompletionKind::Column, 145);
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) collect(table);
    else
      for (const auto &relation : visible) collect(relation.table);
    return true;
  }

auto Completer::wildcardExclusionGrammar() -> bool {
    if (!wildcardExclusionStar && !dorisReplacementStar) return false;
    const auto star = dorisReplacementStar ? *dorisReplacementStar : *wildcardExclusionStar;
    std::vector<std::string> selected;
    const bool foldColumns = options.language.extension == SqlExtension::StarRocks;
    const auto relationName = [](const auto &name) { return name; };
    const auto columnName = [&](const auto &name) { return foldColumns ? fold(name) : name; };
    for (auto i = star; i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2]); i -= 2) {
      stop();
      selected.push_back(relationName(before[i - 2].value));
    }
    columnListDetail = dorisReplacementStar ? "column replaced in the wildcard" : "column to exclude from the wildcard";
    expect = Expect::ColumnList;
    punctuationCompletion = true;
    if (isDorisGrammar(options.language.extension)) {
      dorisWildcardColumns(selected);
      return true;
    }
    std::unordered_set<std::string> used;
    if (wildcardExclusionOpening)
      for (auto i = *wildcardExclusionOpening + 1; i < before.size(); ++i) {
        stop();
        if (ident(before[i])) used.insert(columnName(before[i].value));
      }
    const auto matches = [&](const ModelTable &table) {
      if (selected.empty()) return true;
      if (!table.alias.empty()) return selected.size() == 1 && relationName(table.alias) == selected.front();
      return selected.size() <= table.name.size() &&
          std::equal(selected.begin(), selected.end(), table.name.rbegin(),
                     [&](const auto &a, const auto &b) { return a == relationName(b); });
    };
    const auto columns = [&](const ModelTable &table) {
      if (!table.definition || !matches(table)) return;
      for (const auto &column : table.definition->columns) {
        stop();
        if (used.count(columnName(column.name))) continue;
        if (listColumns.size() >= options.maxCatalogEntries) {
          result.truncated = true;
          break;
        }
        listColumns.push_back(column.name);
      }
    };
    if (cursorQuery)
      for (const auto &table : cursorQuery->tables) columns(table);
    else
      for (const auto &relation : visible) columns(relation.table);
    return true;
  }

void Completer::dorisStructChoices() {
    const auto &row = *dorisStructCompletion;
    std::map<std::string, std::size_t> counts;
    const auto count = std::min<std::size_t>(options.maxCatalogEntries, row.fields.size());
    if (count < row.fields.size()) result.truncated = true;
    for (std::size_t i = 0; i < count && i < row.names.size(); ++i) {
      stop();
      ++counts[asciiUpper(row.names[i])];
    }
    for (std::size_t i = 0; i < count; ++i) {
      stop();
      const auto info = std::string("Doris STRUCT · ") + valueTypeName(valueCategory(row.fields[i]));
      if (i < row.names.size() && !row.names[i].empty() && counts[asciiUpper(row.names[i])] == 1) {
        const auto &name = row.names[i];
        std::string insert;
        if (dorisKeyArgument) {
          // Brackets and ELEMENT_AT expect a string constant. A dotted
          // member instead uses the connection's identifier quote mode.
          insert += '\'';
          for (const auto ch : name) {
            if (ch == '\'' || (ch == '\\' && !options.language.mysqlNoBackslashEscapes)) insert += ch;
            insert += ch;
          }
          insert += '\'';
        } else insert = spelling(name, quotedPrefix);
        add(name, insert, info, CompletionKind::Column, 165);
      }
      if (dorisKeyArgument && prefix.empty()) {
        const auto position = std::to_string(i + 1);
        add(position, position, info, CompletionKind::Column, 140);
      }
    }
  }

void Completer::detectJsonOperatorSite() {
    jsonOperatorSite = {};
    if (!supportsJsonArrowCompletion() || before.empty()) return;
    const auto &last = before.back();
    if (last.kind != TokenKind::Symbol || (last.value != "->" && last.value != "->>"))
      return;
    std::size_t pos = before.size() - 1;
    std::vector<std::string> reversedPath;
    while (pos >= 2) {
      const auto &opTok = before[pos - 2];
      const auto &keyTok = before[pos - 1];
      if (opTok.kind == TokenKind::Symbol && (opTok.value == "->" || opTok.value == "->>") &&
          keyTok.kind == TokenKind::String && !keyTok.value.empty()) {
        reversedPath.push_back(keyTok.value);
        pos -= 2;
      } else {
        break;
      }
    }
    if (pos == 0 || !ident(before[pos - 1])) return;
    jsonOperatorSite.receiverColumn = canonical(before[pos - 1]);
    if (pos >= 3 && isSymbol(before[pos - 2], ".") && ident(before[pos - 3]))
      jsonOperatorSite.receiverQualifier = canonical(before[pos - 3]);
    std::reverse(reversedPath.begin(), reversedPath.end());
    jsonOperatorSite.path = std::move(reversedPath);
    jsonOperatorSite.quotedLiteral = jsonKeyLiteral.has_value();
    if (jsonOperatorSite.receiverColumn.empty()) return;

    // Only treat `->` as JSON key extraction when quoted (`->'...'`), chained,
    // or the receiver resolves to a known table column (never hijack lambdas like `x -> x`).
    if (jsonOperatorSite.quotedLiteral || !jsonOperatorSite.path.empty()) {
      jsonOperatorSite.active = true;
      return;
    }
    const std::string targetColKey = key(jsonOperatorSite.receiverColumn);
    const std::string targetQualKey = jsonOperatorSite.receiverQualifier.empty()
        ? std::string{} : relationKey(jsonOperatorSite.receiverQualifier);
    for (const auto &vis : visible) {
      if (!targetQualKey.empty()) {
        const std::string vAlias = !vis.alias.empty() ? relationKey(vis.alias)
            : (!vis.table.name.empty() ? relationKey(vis.table.name.back()) : std::string{});
        if (vAlias != targetQualKey) continue;
      }
      if (!vis.table.definition) continue;
      for (const auto &col : vis.table.definition->columns) {
        if (key(col.name) == targetColKey) {
          jsonOperatorSite.active = true;
          return;
        }
      }
    }
    // Also activate when the script already indexes string keys off this identifier via `->'...'` / `->>'...'`.
    for (std::size_t i = 0; i + 2 < tokens.size(); ++i) {
      if (ident(tokens[i]) && key(canonical(tokens[i])) == targetColKey &&
          tokens[i + 1].kind == TokenKind::Symbol &&
          (tokens[i + 1].value == "->" || tokens[i + 1].value == "->>") &&
          tokens[i + 2].kind == TokenKind::String) {
        jsonOperatorSite.active = true;
        return;
      }
    }
  }

void Completer::jsonOperatorChoices() {
    if (!jsonOperatorSite.active) return;
    std::vector<std::string> candidates;
    std::set<std::string> seen;
    auto pushKey = [&](const std::string &k) {
      if (!k.empty() && seen.insert(k).second) candidates.push_back(k);
    };

    const std::string targetColKey = key(jsonOperatorSite.receiverColumn);
    const std::string targetQualKey = jsonOperatorSite.receiverQualifier.empty()
        ? std::string{} : relationKey(jsonOperatorSite.receiverQualifier);

    for (const auto &vis : visible) {
      stop();
      if (!targetQualKey.empty()) {
        const std::string vAlias = !vis.alias.empty() ? relationKey(vis.alias)
            : (!vis.table.name.empty() ? relationKey(vis.table.name.back()) : std::string{});
        if (vAlias != targetQualKey) continue;
      }
      if (!vis.table.definition) continue;
      for (const auto &col : vis.table.definition->columns) {
        if (key(col.name) != targetColKey || !col.sqlType || !col.sqlType->structured)
          continue;
        auto cur = col.sqlType->structured;
        bool matched = true;
        for (const auto &step : jsonOperatorSite.path) {
          std::optional<std::size_t> idx;
          for (std::size_t i = 0; i < cur->names.size(); ++i) {
            if (key(cur->names[i]) == key(step)) {
              idx = i;
              break;
            }
          }
          if (!idx || *idx >= cur->fields.size() || !cur->fields[*idx].structured) {
            matched = false;
            cur.reset();
            break;
          }
          cur = cur->fields[*idx].structured;
        }
        if (matched && cur) {
          for (const auto &name : cur->names) pushKey(name);
        }
      }
    }

    // Also harvest keys referenced via `col -> 'k' ...` elsewhere in the script.
    std::vector<Token> sig;
    sig.reserve(tokens.size());
    for (const auto &t : tokens) {
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End) sig.push_back(t);
    }
    for (std::size_t i = 0; i < sig.size(); ++i) {
      stop();
      if (!ident(sig[i]) || key(canonical(sig[i])) != targetColKey) continue;
      std::size_t j = i + 1;
      bool matched = true;
      for (const auto &step : jsonOperatorSite.path) {
        if (j + 1 >= sig.size() || sig[j].kind != TokenKind::Symbol ||
            (sig[j].value != "->" && sig[j].value != "->>") ||
            sig[j + 1].kind != TokenKind::String || sig[j + 1].value != step) {
          matched = false;
          break;
        }
        j += 2;
      }
      if (!matched || j + 1 >= sig.size()) continue;
      const auto &op = sig[j];
      const auto &val = sig[j + 1];
      if (op.kind != TokenKind::Symbol || (op.value != "->" && op.value != "->>")) continue;
      if (val.kind != TokenKind::String || val.value.empty()) continue;
      if (jsonKeyLiteral && val.range.begin == jsonKeyLiteral->begin) continue;
      pushKey(val.value);
    }

    ColumnBudget budget(*this);
    for (const auto &k : candidates) {
      if (!budget.visit()) break;
      if (!budget.accept(k)) continue;
      std::string insert = "'";
      for (const char ch : k) {
        if (ch == '\'') insert += "''";
        else insert += ch;
      }
      insert += '\'';
      add(k, insert, "JSON field", CompletionKind::Column, 165);
    }
  }

void Completer::resolveGenericRowCompletion() {
    if (trinoRowCompletion || dorisStructCompletion || clickHouseTupleCompletion ||
        jsonOperatorSite.active || qualifier.empty() || visible.empty())
      return;
    auto walkRow = [&](const SqlType &colType, std::size_t startIdx) -> std::shared_ptr<const StructuredSqlType> {
      SqlType cur = colType;
      for (std::size_t idx = startIdx; idx < qualifier.size(); ++idx) {
        if (cur.arrayDimensions || !cur.structured || cur.structured->kind != StructuredTypeKind::Row)
          return {};
        const auto &row = *cur.structured;
        std::optional<std::size_t> match;
        bool ambiguous = false;
        const auto target = key(qualifier[idx]);
        for (std::size_t i = 0; i < row.names.size(); ++i) {
          if (key(row.names[i]) == target) {
            ambiguous = match.has_value();
            match = i;
            if (ambiguous) break;
          }
        }
        if (!match || ambiguous || *match >= row.fields.size()) return {};
        cur = row.fields[*match];
      }
      if (!cur.arrayDimensions && cur.structured && cur.structured->kind == StructuredTypeKind::Row &&
          !cur.structured->names.empty())
        return cur.structured;
      return {};
    };

    if (qualifier.size() >= 2) {
      const auto qualKey = relationKey(qualifier[0]);
      const auto colKey = key(qualifier[1]);
      for (const auto &vis : visible) {
        stop();
        const std::string vAlias = !vis.alias.empty() ? relationKey(vis.alias)
            : (!vis.table.name.empty() ? relationKey(vis.table.name.back()) : std::string{});
        if (vAlias != qualKey) continue;
        std::shared_ptr<const TableDefinition> def = vis.table.definition;
        if (!def && catalog && !vis.table.name.empty()) {
          if (auto found = catalog->findTable(names, vis.table.name))
            def = std::make_shared<const TableDefinition>(std::move(*found));
        }
        if (!def) continue;
        for (const auto &col : def->columns) {
          if (key(col.name) != colKey || !col.sqlType) continue;
          if (auto res = walkRow(*col.sqlType, 2)) {
            trinoRowCompletion = std::move(res);
            genericStructCompletion = true;
            return;
          }
        }
      }
    }

    const auto colKey = key(qualifier[0]);
    for (const auto &vis : visible) {
      stop();
      std::shared_ptr<const TableDefinition> def = vis.table.definition;
      if (!def && catalog && !vis.table.name.empty()) {
        if (auto found = catalog->findTable(names, vis.table.name))
          def = std::make_shared<const TableDefinition>(std::move(*found));
      }
      if (!def) continue;
      for (const auto &col : def->columns) {
        if (key(col.name) != colKey || !col.sqlType) continue;
        if (auto res = walkRow(*col.sqlType, 1)) {
          trinoRowCompletion = std::move(res);
          genericStructCompletion = true;
          return;
        }
      }
    }
  }

void Completer::clickHouseTupleChoices() {
    ColumnBudget budget(*this);
    if (clickHouseTupleCompletion->kind == StructuredTypeKind::Map) {
      for (const std::string name : {"keys", "values"}) {
        if (!budget.visit()) break;
        if (!budget.accept(name)) continue;
        add(name, spelling(name, quotedPrefix), "ClickHouse Map · Array", CompletionKind::Column, 165);
      }
      return;
    }
    const auto &row = *clickHouseTupleCompletion;
    for (std::size_t i = 0; i < row.fields.size(); ++i) {
      if (!budget.visit()) break;
      if (!prefix.empty() && (i >= row.names.size() || !budget.accept(row.names[i]))) continue;
      const auto info = std::string("ClickHouse Tuple · ") + valueTypeName(valueCategory(row.fields[i]));
      if (i < row.names.size() && !row.names[i].empty()) {
        const auto &name = row.names[i];
        auto insert = spelling(name, quotedPrefix);
        if (clickHouseTupleArgument) {
          // tupleElement(tuple, 'name') takes a string, not a column.
          insert = "'";
          for (const char ch : name) {
            if (ch == '\\' || ch == '\'') insert += '\\';
            insert += ch;
          }
          insert += '\'';
        }
        add(name, insert, info, CompletionKind::Column, 165);
      }
      if (!quotedPrefix && prefix.empty()) {
        const auto ordinal = std::to_string(i + 1);
        add(ordinal, ordinal, info, CompletionKind::Column, 145);
      }
    }
  }

auto Completer::clickHouseSettingsGrammar() -> bool {
    if (options.language.extension != SqlExtension::ClickHouse ||
        quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    // Use the dialect parser's cursor slot. Commas inside maps, typed
    // parameters and subqueries must not start another setting.
    if (!nameSite.clickHouseSettingKeys && !nameSite.clickHouseSettingValue && !nameSite.clickHouseSubstitutionName &&
        !nameSite.clickHouseSettingType && !nameSite.clickHouseSourceSlot && !nameSite.clickHouseFormatName)
      return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const auto parameterChoices = [&](bool assignment, bool equals) {
      if (nameSite.clickHouseSubstitutions.empty()) return;
      std::size_t statementBegin = 0;
      for (auto i = before.size(); i; --i) {
        if ((i & 255u) == 0) stop();
        if (isSymbol(before[i - 1], ";")) {
          statementBegin = before[i - 1].range.end - base;
          break;
        }
      }
      for (const auto &[parameter, origin] : nameSite.clickHouseSubstitutions) {
        if (origin.begin < statementBegin) continue;
        if (!assignment) {
          add(parameter, parameter, "ClickHouse parameter", CompletionKind::Variable, 160);
          continue;
        }
        const auto key = "param_" + parameter;
        const auto &used = *nameSite.clickHouseSettingKeys;
        if (!used.count(key))
          add(key, key + (equals ? "" : " = "), "ClickHouse parameter", CompletionKind::Keyword, 160);
      }
    };
    if (nameSite.clickHouseSubstitutionName) {
      parameterChoices(false, false);
    } else if (nameSite.clickHouseFormatName) {
      for (const auto *name : {"JSON", "JSONEachRow", "JSONCompact", "TabSeparated", "TSV", "CSV", "CSVWithNames",
                              "PrettyCompact", "Vertical", "Native", "Parquet", "Arrow", "RowBinary"})
        add(name, name, "ClickHouse FORMAT", CompletionKind::Keyword, 150);
    } else if (nameSite.clickHouseSettingType) {
      const auto slot = *nameSite.clickHouseSettingType;
      const auto next = nextCompletionToken();
      const bool hasArgs = next != tokens.end() && isSymbol(*next, "(");
      if (slot == ClickHouseTypeSlot::RowLimit) {
        if (!hasArgs) {
          for (const auto *type : {"UInt64", "UInt32", "UInt16", "UInt8", "Int64", "Int32", "Int16", "Int8"})
            add(type, type, "ClickHouse LIMIT / OFFSET", CompletionKind::Keyword, 150);
        }
        return true;
      }
      const bool collection = slot == ClickHouseTypeSlot::Regular || slot == ClickHouseTypeSlot::MapKey;
      const bool nullable = slot == ClickHouseTypeSlot::Regular || slot == ClickHouseTypeSlot::DictionaryValue;
      const auto constructor = [&](std::string type, std::string arguments) {
        const auto insert = hasArgs ? type : type + "(" + arguments + ")";
        add(type, insert, "ClickHouse parameter type", CompletionKind::Keyword, 150,
            hasArgs ? std::string::npos : type.size() + 1, hasArgs ? 0 : arguments.size());
      };
      if (collection) {
        constructor("Array", "String");
        constructor("Map", "String, UInt64");
        constructor("Tuple", "String, UInt64");
        constructor("LowCardinality", "String");
      }
      if (nullable) constructor("Nullable", "String");
      constructor("FixedString", "16");
      constructor("DateTime64", "3");
      constructor("Decimal", "18, 2");
      for (const auto *decimal : {"Decimal32", "Decimal64", "Decimal128", "Decimal256"})
        constructor(decimal, "2");
      if (!hasArgs) {
        for (const auto *type : {"UInt64", "UInt32", "UInt16", "UInt8", "UInt128", "UInt256",
                                 "Int64", "Int32", "Int16", "Int8", "Int128", "Int256", "Float64",
                                 "Float32", "String", "Bool", "Date", "Date32", "UUID", "IPv4", "IPv6"})
          add(type, type, "ClickHouse parameter type", CompletionKind::Keyword, 150);
      }
      add("DateTime", "DateTime", "ClickHouse parameter type", CompletionKind::Keyword, 150);
    } else if (nameSite.clickHouseSettingKeys) {
      const auto &used = *nameSite.clickHouseSettingKeys;
      const auto next = nextCompletionToken();
      const bool hasEquals = next != tokens.end() && isSymbol(*next, "=");
      parameterChoices(true, hasEquals);
      for (const auto *name : {"max_threads", "max_execution_time", "max_memory_usage", "max_block_size",
                              "max_rows_to_read", "max_result_rows", "join_algorithm", "join_use_nulls",
                              "join_default_strictness", "optimize_read_in_order", "cast_keep_nullable",
                              "use_query_cache", "session_timezone", "async_insert", "wait_for_async_insert",
                              "insert_deduplicate", "max_insert_block_size", "insert_quorum"}) {
        if (used.count(name)) continue;
        add(name, std::string(name) + (hasEquals ? "" : " = "), "ClickHouse SETTINGS", CompletionKind::Keyword, 150);
      }
    } else if (nameSite.clickHouseSettingValue) {
      const auto &name = *nameSite.clickHouseSettingValue;
      if (name.compare(0, 6, "param_") != 0) keywordChoices = {"DEFAULT"};
      if (name == "join_use_nulls" || name == "optimize_read_in_order" || name == "cast_keep_nullable" ||
          name == "use_query_cache" || name == "async_insert" || name == "wait_for_async_insert" ||
          name == "insert_deduplicate") keywordChoices.insert(keywordChoices.end(), {"TRUE", "FALSE"});
      if (name == "join_algorithm") {
        for (const auto *value : {"auto", "hash", "parallel_hash", "grace_hash", "partial_merge", "full_sorting_merge", "direct"})
          add(value, std::string("'") + value + "'", "ClickHouse join_algorithm", CompletionKind::Keyword, 150);
      }
    } else {
      keywordChoices = std::move(nameSite.keywords);
    }
    return true;
  }

namespace {

char preferredStringLiteralQuote(Dialect dialect) {
  switch (dialect) {
  case Dialect::Access:
  case Dialect::CouchbaseSql:
    return '"';
  default:
    return '\'';
  }
}

bool dialectSupportsIlike(Dialect dialect) {
  switch (dialect) {
  case Dialect::PostgreSQL:
  case Dialect::Snowflake:
  case Dialect::Trino:
  case Dialect::Vertica:
  case Dialect::Netezza:
  case Dialect::Databend:
  case Dialect::SparkSql:
    return true;
  default:
    return false;
  }
}

bool dialectSupportsRegexp(Dialect dialect) {
  switch (dialect) {
  case Dialect::MySQL:
  case Dialect::MariaDB:
  case Dialect::OceanBase:
  case Dialect::TiDB:
  case Dialect::SQLite:
  case Dialect::Snowflake:
  case Dialect::Trino:
  case Dialect::SparkSql:
    return true;
  default:
    return false;
  }
}

bool dialectSupportsRlike(Dialect dialect) {
  switch (dialect) {
  case Dialect::MySQL:
  case Dialect::MariaDB:
  case Dialect::OceanBase:
  case Dialect::TiDB:
  case Dialect::Snowflake:
  case Dialect::SparkSql:
    return true;
  default:
    return false;
  }
}

bool dialectSupportsSimilarTo(Dialect dialect, const LanguageOptions &language) {
  return (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(language.extension)) ||
         dialect == Dialect::Firebird || dialect == Dialect::HsqlDb;
}

bool isStringLikeType(ValueType category, TypeFamily family) {
  if (category == ValueType::String) return true;
  return family == TypeFamily::String ||
         family == TypeFamily::Character ||
         family == TypeFamily::VarCharacter;
}

} // namespace

auto Completer::predicateOperatorGrammar() -> bool {
    if (before.empty() || parameterPrefix || quotedPrefix || !qualifier.empty() || followingDot)
      return false;
    if (before.back().kind == TokenKind::End || before.back().range.end > result.replacement.begin)
      return false;
    if (isInterSystemsSql(dialect) && !prefix.empty() && prefix.front() == '%')
      return false;

    std::vector<const Token *> terms;
    std::size_t closed = 0;
    for (std::size_t i = before.size(), scanned = 0; i && scanned < 384; --i, ++scanned) {
      if ((scanned & 63u) == 0) stop();
      const auto &t = before.at(i - 1);
      if (t.kind == TokenKind::Comment) continue;
      if (t.kind == TokenKind::Symbol && t.value == ")") {
        if (!closed) terms.push_back(&t);
        ++closed;
        continue;
      }
      if (t.kind == TokenKind::Symbol && t.value == "(") {
        if (!closed) break;
        --closed;
        continue;
      }
      if (closed) continue;
      if (t.kind == TokenKind::Symbol && t.value == ";") break;
      terms.push_back(&t);
      if (t.kind == TokenKind::Word) {
        const auto w = fold(t.value);
        if (w == "SELECT" || w == "UPDATE" || w == "DELETE" || w == "MERGE") break;
      }
    }
    if (terms.size() < 2) return false;
    std::reverse(terms.begin(), terms.end());

    const auto word = [&](std::size_t i) -> std::string {
      return i < terms.size() && terms[i]->kind == TokenKind::Word ? fold(terms[i]->value) : std::string{};
    };
    static const std::set<std::string_view> clauses{
        "SELECT", "FROM", "JOIN", "APPLY", "WHERE", "PREWHERE", "ON", "GROUP", "HAVING",
        "ORDER", "LIMIT", "OFFSET", "FETCH", "WINDOW", "UNION", "EXCEPT",
        "INTERSECT", "INTO", "FOR", "RETURNING", "QUALIFY", "CONNECT", "START",
        "USING", "SET", "VALUES", "UPDATE", "DELETE", "MERGE", "WHEN", "THEN",
        "ELSE", "END"};
    std::size_t head = 0;
    bool hasHead = false;
    for (std::size_t i = 0; i < terms.size(); ++i) {
      const auto token = word(i);
      if (token.empty()) continue;
      if (i > 0 && isSymbol(*terms[i - 1], ".")) continue;
      if (dialect == Dialect::Db2 && token == "ORDER" && word(i + 1) == "OF") continue;
      if (clauses.count(token)) {
        head = i;
        hasHead = true;
      }
    }
    if (!hasHead) return false;

    const auto clause = word(head);
    const bool hierarchyGrammar = dialect == Dialect::Oracle || dialect == Dialect::Exasol;
    const bool hierarchyClause = hierarchyGrammar && (clause == "CONNECT" || clause == "START");
    const bool clickHousePrewhere =
        options.language.extension == SqlExtension::ClickHouse && clause == "PREWHERE";
    bool allowedClause = clause == "WHERE" || clause == "HAVING" || clause == "QUALIFY" ||
                         hierarchyClause || clickHousePrewhere;
    if (clause == "ON") {
      for (std::size_t i = 0; i < head; ++i) {
        const auto w = word(i);
        if (w == "JOIN" || w == "APPLY" || w == "USING" || w == "MERGE") {
          allowedClause = true;
          break;
        }
      }
    } else if (clause == "WHEN") {
      allowedClause = !caseFrames.empty() && caseFrames.back().phase == CasePhase::Condition;
    }
    if (!allowedClause) return false;

    std::size_t predStart = head + 1;
    if (clause == "CONNECT" && word(predStart) == "BY") {
      ++predStart;
      if (dialect == Dialect::Oracle && word(predStart) == "NOCYCLE") ++predStart;
    } else if (clause == "START" && word(predStart) == "WITH") {
      ++predStart;
    }
    if (predStart >= terms.size()) return false;

    enum class Stage {
      Start,
      Operand,
      Dot,
      ExprInfix,
      AfterNot,
      AfterIs,
      AfterIsNot,
      AfterIsDistinct,
      AfterNotSimilar,
      AfterPredicateOp,
      AfterBetween,
      AfterBetweenLow,
      AfterBetweenAnd,
      Complete
    };

    const auto isComparisonSym = [](std::string_view v) {
      return v == "=" || v == "!=" || v == "<>" || v == "<" || v == "<=" ||
             v == ">" || v == ">=" || v == "<=>";
    };
    const auto isExprInfixSym = [](std::string_view v) {
      return v == "+" || v == "-" || v == "*" || v == "/" || v == "%" ||
             v == "||" || v == "->" || v == "->>" || v == "#>" || v == "#>>" ||
             v == "::";
    };
    const auto isOperandToken = [](const Token &t) {
      return ident(t) || t.kind == TokenKind::String || t.kind == TokenKind::Number ||
             t.kind == TokenKind::BinaryLiteral || t.kind == TokenKind::Variable;
    };

    Stage stage = Stage::Start;
    for (std::size_t i = predStart; i < terms.size(); ++i) {
      const auto &tok = *terms[i];
      const auto w = tok.kind == TokenKind::Word ? fold(tok.value) : std::string{};
      if (w == "AND") {
        if (stage == Stage::AfterBetweenLow) stage = Stage::AfterBetweenAnd;
        else stage = Stage::Start;
        continue;
      }
      if (w == "OR") {
        stage = Stage::Start;
        continue;
      }
      if (stage == Stage::Start) {
        if (w == "NOT" || (hierarchyClause && w == "PRIOR")) continue;
        if (w == "EXISTS") {
          stage = Stage::AfterPredicateOp;
          continue;
        }
        if (isOperandToken(tok)) stage = Stage::Operand;
        else if (isSymbol(tok, ")")) stage = Stage::Complete;
        else stage = Stage::ExprInfix;
        continue;
      }
      if (stage == Stage::Dot) {
        if (ident(tok)) stage = Stage::Operand;
        else stage = Stage::ExprInfix;
        continue;
      }
      if (stage == Stage::ExprInfix) {
        if (isOperandToken(tok) || isSymbol(tok, ")")) stage = Stage::Operand;
        continue;
      }
      if (stage == Stage::Operand) {
        if (isSymbol(tok, ".")) {
          stage = Stage::Dot;
        } else if (isSymbol(tok, ")")) {
          stage = Stage::Operand;
        } else if (tok.kind == TokenKind::Symbol && isExprInfixSym(tok.value)) {
          stage = Stage::ExprInfix;
        } else if (tok.kind == TokenKind::Symbol && isComparisonSym(tok.value)) {
          stage = Stage::AfterPredicateOp;
        } else if (w == "NOT") {
          stage = Stage::AfterNot;
        } else if (w == "IS") {
          stage = Stage::AfterIs;
        } else if (w == "BETWEEN") {
          stage = Stage::AfterBetween;
        } else if (w == "LIKE" || w == "ILIKE" || w == "IN" || w == "REGEXP" || w == "RLIKE" || w == "GLOB") {
          stage = Stage::AfterPredicateOp;
        } else if (w == "SIMILAR") {
          stage = Stage::AfterNotSimilar;
        } else if (tok.kind == TokenKind::Word) {
          stage = Stage::Operand;
        } else {
          stage = Stage::Complete;
        }
        continue;
      }
      if (stage == Stage::AfterNot) {
        if (w == "LIKE" || w == "ILIKE" || w == "IN" || w == "REGEXP" || w == "RLIKE" || w == "GLOB") {
          stage = Stage::AfterPredicateOp;
        } else if (w == "BETWEEN") {
          stage = Stage::AfterBetween;
        } else if (w == "SIMILAR") {
          stage = Stage::AfterNotSimilar;
        } else {
          stage = Stage::AfterPredicateOp;
        }
        continue;
      }
      if (stage == Stage::AfterNotSimilar) {
        if (w == "TO") stage = Stage::AfterPredicateOp;
        else stage = Stage::Complete;
        continue;
      }
      if (stage == Stage::AfterIs) {
        if (w == "NOT") stage = Stage::AfterIsNot;
        else if (w == "DISTINCT") stage = Stage::AfterIsDistinct;
        else stage = Stage::Complete;
        continue;
      }
      if (stage == Stage::AfterIsNot) {
        if (w == "DISTINCT") stage = Stage::AfterIsDistinct;
        else stage = Stage::Complete;
        continue;
      }
      if (stage == Stage::AfterIsDistinct) {
        if (w == "FROM") stage = Stage::AfterPredicateOp;
        else stage = Stage::Complete;
        continue;
      }
      if (stage == Stage::AfterBetween) {
        if (isOperandToken(tok) || isSymbol(tok, ")")) stage = Stage::AfterBetweenLow;
        continue;
      }
      if (stage == Stage::AfterBetweenLow) {
        continue;
      }
      if (stage == Stage::AfterBetweenAnd || stage == Stage::AfterPredicateOp) {
        stage = Stage::Complete;
        continue;
      }
      // Stage::Complete stays Complete until AND / OR resets it.
    }

    if (stage != Stage::Operand && stage != Stage::AfterNot &&
        stage != Stage::AfterIs && stage != Stage::AfterIsNot)
      return false;

    const auto next = nextCompletionToken();
    const bool operatorAlreadyFollows = next != tokens.end() && (
        (next->kind == TokenKind::Symbol && isComparisonSym(next->value)) ||
        (next->kind == TokenKind::Word && [&]() {
          const auto nw = fold(next->value);
          return nw == "LIKE" || nw == "ILIKE" || nw == "IN" || nw == "BETWEEN" ||
                 nw == "IS" || nw == "NOT" || nw == "REGEXP" || nw == "RLIKE" ||
                 nw == "SIMILAR" || nw == "GLOB";
        }()));
    if (operatorAlreadyFollows) return false;

    const bool literalFollows = next != tokens.end() &&
        (next->kind == TokenKind::String || next->kind == TokenKind::BinaryLiteral);
    const bool parenFollows = next != tokens.end() && isSymbol(*next, "(");
    const bool valueFollows = literalFollows || parenFollows || (next != tokens.end() && (
        next->kind == TokenKind::Number || next->kind == TokenKind::Identifier ||
        next->kind == TokenKind::Variable ||
        (next->kind == TokenKind::Word && [&]() {
          const auto nw = fold(next->value);
          static const std::set<std::string_view> clauseStop{
              "AND", "OR", "GROUP", "HAVING", "ORDER", "LIMIT", "OFFSET", "FETCH",
              "WINDOW", "UNION", "EXCEPT", "INTERSECT", "QUALIFY", "FOR",
              "RETURNING", "THEN", "ELSE", "END", "FROM", "WHERE"};
          return clauseStop.count(nw) == 0;
        }())));
    const bool needsTrailingSpace = next != tokens.end() && next->kind != TokenKind::End &&
        next->range.begin == result.replacement.end;
    const std::string pad = needsTrailingSpace ? " " : "";

    std::size_t operandEnd = before.size();
    if (stage == Stage::AfterNot || stage == Stage::AfterIs || stage == Stage::AfterIsNot) {
      std::size_t skipWords = (stage == Stage::AfterIsNot) ? 2 : 1;
      for (std::size_t idx = before.size(); idx > 0 && skipWords > 0; --idx) {
        if (before[idx - 1].kind == TokenKind::Comment) continue;
        --skipWords;
        operandEnd = idx - 1;
      }
    }
    const auto lhsType = resolvePrecedingColumnType(operandEnd);
    const bool isStringLhs = lhsType && isStringLikeType(lhsType->category, lhsType->family);
    const bool isTemporalLhs = lhsType &&
        (lhsType->family == TypeFamily::Date ||
         lhsType->family == TypeFamily::Time ||
         lhsType->family == TypeFamily::Timestamp);
    const bool isBooleanLhs = lhsType &&
        (lhsType->category == ValueType::Boolean || lhsType->family == TypeFamily::Boolean);
    const bool isJsonLhs = dialect == Dialect::PostgreSQL && lhsType && lhsType->isJson;

    std::vector<PredicateOperatorChoice> choices;
    const char quoteCh = preferredStringLiteralQuote(dialect);
    auto makeLikeChoice = [&](const std::string &kw, const char *detail, int priority) -> PredicateOperatorChoice {
      if (isStringLhs && !literalFollows && !valueFollows && options.snippets) {
        const std::string tpl = kw + " " + quoteCh + "%%" + quoteCh;
        return {kw, tpl, detail, CompletionKind::Snippet, priority, kw.size() + 3, true};
      }
      return {kw, kw + pad, detail, CompletionKind::Keyword, priority, std::string::npos, true};
    };

    if (stage == Stage::AfterIs) {
      choices.push_back({"NULL", "NULL" + pad, "null predicate", CompletionKind::Keyword, 165, std::string::npos, true});
      choices.push_back({"NOT NULL", "NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 164, std::string::npos, true});
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Trino) {
        choices.push_back({"DISTINCT FROM", "DISTINCT FROM" + pad, "null-safe inequality", CompletionKind::Keyword, 152, std::string::npos, true});
        choices.push_back({"NOT DISTINCT FROM", "NOT DISTINCT FROM" + pad, "null-safe equality", CompletionKind::Keyword, 151, std::string::npos, true});
      }
      if (isBooleanLhs) {
        choices.push_back({"TRUE", "TRUE" + pad, "boolean check", CompletionKind::Keyword, 158, std::string::npos, true});
        choices.push_back({"FALSE", "FALSE" + pad, "boolean check", CompletionKind::Keyword, 157, std::string::npos, true});
      }
    } else if (stage == Stage::AfterIsNot) {
      choices.push_back({"NULL", "NULL" + pad, "non-null predicate", CompletionKind::Keyword, 165, std::string::npos, true});
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Trino) {
        choices.push_back({"DISTINCT FROM", "DISTINCT FROM" + pad, "null-safe equality", CompletionKind::Keyword, 152, std::string::npos, true});
      }
      if (isBooleanLhs) {
        choices.push_back({"TRUE", "TRUE" + pad, "boolean check", CompletionKind::Keyword, 158, std::string::npos, true});
        choices.push_back({"FALSE", "FALSE" + pad, "boolean check", CompletionKind::Keyword, 157, std::string::npos, true});
      }
    } else if (stage == Stage::AfterNot) {
      choices.push_back(makeLikeChoice("LIKE", "pattern negation", isStringLhs ? 165 : 155));
      if (dialectSupportsIlike(dialect))
        choices.push_back(makeLikeChoice("ILIKE", "case-insensitive pattern negation", isStringLhs ? 164 : 154));
      if (options.snippets && !valueFollows && !parenFollows)
        choices.push_back({"IN", "IN ()", "list exclusion", CompletionKind::Snippet, 158, 4, true});
      else
        choices.push_back({"IN", "IN" + pad, "list exclusion", CompletionKind::Keyword, 158, std::string::npos, true});
      choices.push_back({"BETWEEN", "BETWEEN" + pad, "range exclusion", CompletionKind::Keyword, 156, std::string::npos, true});
      if (dialectSupportsRegexp(dialect))
        choices.push_back({"REGEXP", "REGEXP" + pad, "regular expression negation", CompletionKind::Keyword, 149, std::string::npos, true});
      if (dialectSupportsRlike(dialect))
        choices.push_back({"RLIKE", "RLIKE" + pad, "regular expression negation", CompletionKind::Keyword, 148, std::string::npos, true});
      if (dialectSupportsSimilarTo(dialect, options.language))
        choices.push_back({"SIMILAR TO", "SIMILAR TO" + pad, "SQL pattern negation", CompletionKind::Keyword, 147, std::string::npos, true});
    } else if (isJsonLhs) {
      // Stage::Operand on PostgreSQL JSON / JSONB column
      choices.push_back({"->>", "->>", "extract JSON field as text", CompletionKind::Keyword, 166, std::string::npos, false});
      choices.push_back({"->", "->", "extract JSON object field", CompletionKind::Keyword, 165, std::string::npos, false});
      choices.push_back({"@>", "@>" + pad, "JSON contains", CompletionKind::Keyword, 164, std::string::npos, false});
      choices.push_back({"?", "?" + pad, "JSON key exists", CompletionKind::Keyword, 163, std::string::npos, false});
      choices.push_back({"IS NULL", "IS NULL" + pad, "null predicate", CompletionKind::Keyword, 156, std::string::npos, true});
      choices.push_back({"IS NOT NULL", "IS NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 155, std::string::npos, true});
      choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 154, std::string::npos, false});
      choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, 153, std::string::npos, false});
    } else if (isBooleanLhs) {
      // Stage::Operand on Boolean column
      choices.push_back({"IS TRUE", "IS TRUE" + pad, "true check", CompletionKind::Keyword, 166, std::string::npos, true});
      choices.push_back({"IS FALSE", "IS FALSE" + pad, "false check", CompletionKind::Keyword, 165, std::string::npos, true});
      choices.push_back({"IS NULL", "IS NULL" + pad, "null predicate", CompletionKind::Keyword, 164, std::string::npos, true});
      choices.push_back({"IS NOT NULL", "IS NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 163, std::string::npos, true});
      choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 162, std::string::npos, false});
      choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, 158, std::string::npos, false});
      choices.push_back({"!=", "!=" + pad, "inequality comparison", CompletionKind::Keyword, 157, std::string::npos, false});
      choices.push_back({"IS", "IS" + pad, "boolean or null predicate", CompletionKind::Keyword, 150, std::string::npos, true});
      choices.push_back(makeLikeChoice("LIKE", "pattern matching", 140));
    } else if (isTemporalLhs) {
      // Stage::Operand on Date / Time / Timestamp column
      if (!literalFollows) {
        choices.push_back({">=", ">=" + pad, "greater-or-equal comparison", CompletionKind::Keyword, 166, std::string::npos, false});
        choices.push_back({"<=", "<=" + pad, "less-or-equal comparison", CompletionKind::Keyword, 165, std::string::npos, false});
        if (options.snippets && !valueFollows && !parenFollows) {
          choices.push_back({"BETWEEN", "BETWEEN  AND ", "inclusive range", CompletionKind::Snippet, 164, 8, true});
        } else {
          choices.push_back({"BETWEEN", "BETWEEN" + pad, "inclusive range", CompletionKind::Keyword, 164, std::string::npos, true});
        }
        choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 163, std::string::npos, false});
        choices.push_back({">", ">" + pad, "greater-than comparison", CompletionKind::Keyword, 162, std::string::npos, false});
        choices.push_back({"<", "<" + pad, "less-than comparison", CompletionKind::Keyword, 161, std::string::npos, false});
        choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, 160, std::string::npos, false});
        choices.push_back({"!=", "!=" + pad, "inequality comparison", CompletionKind::Keyword, 159, std::string::npos, false});
        if (options.snippets && !valueFollows && !parenFollows) {
          const bool lower = options.keywordCase == KeywordCase::Lower;
          if (lhsType->family == TypeFamily::Date) {
            choices.push_back({">= CURRENT_DATE", lower ? ">= current_date" : ">= CURRENT_DATE",
                               "on or after today", CompletionKind::Snippet, 158, std::string::npos, false});
          } else {
            choices.push_back({">= CURRENT_TIMESTAMP", lower ? ">= current_timestamp" : ">= CURRENT_TIMESTAMP",
                               "on or after now", CompletionKind::Snippet, 158, std::string::npos, false});
          }
        }
        if (options.snippets && !valueFollows && !parenFollows) {
          choices.push_back({"IN", "IN ()", "set membership", CompletionKind::Snippet, 156, 4, true});
          choices.push_back({"NOT IN", "NOT IN ()", "set exclusion", CompletionKind::Snippet, 152, 8, true});
        } else {
          choices.push_back({"IN", "IN" + pad, "set membership", CompletionKind::Keyword, 156, std::string::npos, true});
          choices.push_back({"NOT IN", "NOT IN" + pad, "set exclusion", CompletionKind::Keyword, 152, std::string::npos, true});
        }
        choices.push_back({"IS NULL", "IS NULL" + pad, "null predicate", CompletionKind::Keyword, 155, std::string::npos, true});
        choices.push_back({"IS NOT NULL", "IS NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 154, std::string::npos, true});
      } else {
        choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 163, std::string::npos, false});
        choices.push_back({">=", ">=" + pad, "greater-or-equal comparison", CompletionKind::Keyword, 166, std::string::npos, false});
        choices.push_back({"<=", "<=" + pad, "less-or-equal comparison", CompletionKind::Keyword, 165, std::string::npos, false});
      }
      choices.push_back(makeLikeChoice("LIKE", "pattern matching", 142));
    } else {
      // Stage::Operand
      const int likePrio = isStringLhs ? 166 : 150;
      const int eqPrio = isStringLhs ? 160 : 165;
      choices.push_back(makeLikeChoice("LIKE", "pattern matching", likePrio));
      if (dialectSupportsIlike(dialect))
        choices.push_back(makeLikeChoice("ILIKE", "case-insensitive pattern matching", likePrio - 1));
      choices.push_back(makeLikeChoice("NOT LIKE", "pattern negation", likePrio - 4));
      if (dialectSupportsIlike(dialect))
        choices.push_back(makeLikeChoice("NOT ILIKE", "case-insensitive pattern negation", likePrio - 5));
      if (!literalFollows) {
        choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, eqPrio, std::string::npos, false});
        choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, eqPrio - 2, std::string::npos, false});
        choices.push_back({"!=", "!=" + pad, "inequality comparison", CompletionKind::Keyword, eqPrio - 3, std::string::npos, false});
        if (!isStringLhs) {
          choices.push_back({">", ">" + pad, "greater-than comparison", CompletionKind::Keyword, 159, std::string::npos, false});
          choices.push_back({"<", "<" + pad, "less-than comparison", CompletionKind::Keyword, 158, std::string::npos, false});
          choices.push_back({">=", ">=" + pad, "greater-or-equal comparison", CompletionKind::Keyword, 157, std::string::npos, false});
          choices.push_back({"<=", "<=" + pad, "less-or-equal comparison", CompletionKind::Keyword, 156, std::string::npos, false});
        }
      } else {
        choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 160, std::string::npos, false});
        choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, 155, std::string::npos, false});
        choices.push_back({"!=", "!=" + pad, "inequality comparison", CompletionKind::Keyword, 154, std::string::npos, false});
      }
      if (!literalFollows) {
        if (options.snippets && !valueFollows && !parenFollows) {
          choices.push_back({"IN", "IN ()", "set membership", CompletionKind::Snippet, 159, 4, true});
          choices.push_back({"NOT IN", "NOT IN ()", "set exclusion", CompletionKind::Snippet, 153, 8, true});
          choices.push_back({"BETWEEN", "BETWEEN  AND ", "inclusive range", CompletionKind::Snippet, 157, 8, true});
        } else {
          choices.push_back({"IN", "IN" + pad, "set membership", CompletionKind::Keyword, 159, std::string::npos, true});
          choices.push_back({"NOT IN", "NOT IN" + pad, "set exclusion", CompletionKind::Keyword, 153, std::string::npos, true});
          choices.push_back({"BETWEEN", "BETWEEN" + pad, "inclusive range", CompletionKind::Keyword, 157, std::string::npos, true});
        }
        choices.push_back({"IS NULL", "IS NULL" + pad, "null predicate", CompletionKind::Keyword, 155, std::string::npos, true});
        choices.push_back({"IS NOT NULL", "IS NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 154, std::string::npos, true});
        choices.push_back({"IS", "IS" + pad, "null or boolean predicate", CompletionKind::Keyword, 149, std::string::npos, true});
      }
      if (dialectSupportsRegexp(dialect))
        choices.push_back({"REGEXP", "REGEXP" + pad, "regular expression match", CompletionKind::Keyword, isStringLhs ? 156 : 146, std::string::npos, true});
      if (dialectSupportsRlike(dialect))
        choices.push_back({"RLIKE", "RLIKE" + pad, "regular expression match", CompletionKind::Keyword, isStringLhs ? 155 : 145, std::string::npos, true});
      if (dialectSupportsSimilarTo(dialect, options.language))
        choices.push_back({"SIMILAR TO", "SIMILAR TO" + pad, "SQL pattern match", CompletionKind::Keyword, isStringLhs ? 154 : 144, std::string::npos, true});
    }

    const auto typed = fold(prefix);
    if (!typed.empty()) {
      const bool hasMatch = std::any_of(choices.begin(), choices.end(), [&](const auto &choice) {
        return nameMatch(choice.label, prefix, true, false).has_value() ||
               choice.label.rfind(typed, 0) == 0;
      });
      if (!hasMatch) return false;
    }

    predicateOperatorChoices = std::move(choices);
    expect = Expect::PredicateOperator;
    return true;
  }

auto Completer::selectContinuationGrammar(bool historicalAlias) -> bool {
    if (before.size() < 2 || parameterPrefix ||
        (!qualifier.empty() && dialect != Dialect::Oracle)) return false;
    // Read the nearest query block to the left of the cursor. Completed
    // nested expressions are opaque, and an unmatched '(' ends this block.
    std::vector<const Token *> terms;
    std::size_t closed = 0;
    bool foundSelect = false;
    for (std::size_t i = before.size(), scanned = 0; i && scanned < 384; --i, ++scanned) {
      if ((scanned & 63u) == 0) stop();
      const auto &t = before.at(i - 1);
      if (t.kind == TokenKind::Symbol && t.value == ")") {
        if (!closed) terms.push_back(&t);
        ++closed;
        continue;
      }
      if (t.kind == TokenKind::Symbol && t.value == "(") {
        if (!closed) break;
        --closed;
        continue;
      }
      if (closed) continue;
      if (t.kind == TokenKind::Symbol && t.value == ";") break;
      terms.push_back(&t);
      if (t.kind == TokenKind::Word && fold(t.value) == "SELECT") {
        foundSelect = true;
        break;
      }
    }
    if (!foundSelect || terms.size() < 2) return false;
    std::reverse(terms.begin(), terms.end());
    const auto word = [&](std::size_t i) {
      return i < terms.size() && terms[i]->kind == TokenKind::Word ? fold(terms[i]->value) : std::string{};
    };
    const auto lastIndex = terms.size() - 1;
    const auto last = word(lastIndex);
    std::size_t head = 0;
    static const std::set<std::string> clauses{
        "FROM", "JOIN", "APPLY", "WHERE", "ON", "GROUP", "HAVING", "ORDER",
        "LIMIT", "OFFSET", "FETCH", "WINDOW", "UNION", "EXCEPT", "INTERSECT",
        "INTO", "FOR", "RETURNING", "QUALIFY", "CONNECT", "START", "USING"};
    using Wait = RowLockWaitGrammar;
    const auto locks = rowLockGrammar(dialect, options.language);
    const bool postgresRowLocks = locks.keyStrengths;
    const bool oracleHierarchy = dialect == Dialect::Oracle;
    const bool hierarchyGrammar = oracleHierarchy || dialect == Dialect::Exasol;
    const bool locksColumns = locks.targets == RowLockTargets::Columns;
    const bool oracleExtendedWait =
        featureStatus(dialect, options.language, SqlFeature::OracleExtendedRowLockWait) == FeatureStatus::Available;
    const bool legacyLocks = locks.legacyShare != Wait::Unavailable;
    const bool rowLocks = locks.update != Wait::Unavailable;
    const bool forShare = locks.share != Wait::Unavailable;
    const bool lockTargets = locks.targets != RowLockTargets::None;
    for (std::size_t i = 1; i <= lastIndex; ++i) {
      const auto token = word(i);
      if (dialect == Dialect::Db2 && token == "ORDER" && word(i + 1) == "OF") continue;
      if (((clauses.count(token) && (token != "APPLY" || dialect == Dialect::SQLServer ||
           (dialect == Dialect::Oracle && (word(i - 1) == "CROSS" || word(i - 1) == "OUTER")))) ||
           (legacyLocks && token == "LOCK")) &&
          terms[i-1]->value != ".") head = i;
    }
    const auto clause = word(head);
    if (historicalAlias) {
      // AS normally starts a new alias. Only a named FROM relation in
      // this query block can also introduce AS OF SYSTEM TIME here.
      if (clause != "FROM" || lastIndex < head + 2 || !ident(*terms[head + 1])) return false;
      for (auto i = head + 2; i < lastIndex; i += 2)
        if (!isSymbol(*terms[i], ".") || i + 1 == lastIndex || !ident(*terms[i + 1])) return false;
      keywordChoices = {"OF SYSTEM TIME"};
      expect = Expect::SelectContinuation;
      return true;
    }
    const auto &end = *terms.back();
    static const std::set<std::string> incomplete{
        "AS", "ALL", "DISTINCT", "TOP", "BY", "WHEN", "THEN", "ELSE", "CASE",
        "AND", "OR", "NOT", "IS", "LIKE", "ILIKE", "IN", "BETWEEN", "OVER", "FILTER"};
    const bool clickHouse = options.language.extension == SqlExtension::ClickHouse;
    const bool nativeModifier = clickHouse && clause == "FROM" && lastIndex > head + 1 &&
        (last == "ANY" || last == "ALL" || last == "GLOBAL") &&
        word(lastIndex - 1) != "AS" && !isSymbol(*terms[lastIndex - 1], ".") &&
        !isSymbol(*terms[lastIndex - 1], ",");
    const bool applyDialect = dialect == Dialect::SQLServer || dialect == Dialect::Oracle;
    const bool applySource = applyDialect && clause == "APPLY";
    const bool joinModifier = (clause == "FROM" || clause == "JOIN" || applySource) &&
        (nativeModifier || last == "LEFT" || last == "RIGHT" || last == "FULL" ||
         last == "INNER" || last == "CROSS" || last == "OUTER");
    const auto previous = word(lastIndex - 1);
    const auto &beforeEnd = *terms[lastIndex - 1];
    const bool wildcard = clause == "SELECT" && end.value == "*" &&
        (previous == "SELECT" || previous == "ALL" || previous == "DISTINCT" ||
         (beforeEnd.kind == TokenKind::Symbol && (beforeEnd.value == "." || beforeEnd.value == ",")));
    std::vector<std::string> choices;
    const auto extension = options.language.extension;
    const bool from = clause == "FROM" || clause == "JOIN";
    const bool namedTable = from && head + 1 <= lastIndex && !isSymbol(*terms[head + 1], ")");
    const auto findWord = [&](std::string_view spelling) {
      return std::find_if(terms.begin() + head + 1, terms.end(), [&](const auto *token) {
        return token->kind == TokenKind::Word && fold(token->value) == spelling;
      });
    };
    const auto hierarchyClauseWritten = [&](std::string_view first, std::string_view second) {
      for (std::size_t i = 1; i < lastIndex; ++i)
        if (word(i) == first && word(i + 1) == second) return true;
      return false;
    };
    const bool hasConnectBy = hierarchyGrammar && hierarchyClauseWritten("CONNECT", "BY");
    const bool hasStartWith = hierarchyGrammar && hierarchyClauseWritten("START", "WITH");
    const bool lockTarget = lockTargets && clause == "FOR" &&
        findWord("OF") != terms.end() &&
        (last == "OF" || isSymbol(end, ",") || (locksColumns && isSymbol(end, ".")));
    if ((quotedPrefix || !qualifier.empty()) && !lockTarget) return false;
    const bool postgresSample = dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(extension);
    const bool pgPage = hasFeatureGrammar({dialect, extension}, SqlFeature::PostgresPaginationScope);
    const auto lockWaitChoices = [&](Wait mode) {
      std::vector<std::string> wait;
      if (mode >= Wait::Immediate) {
        wait = {"NOWAIT", "SKIP LOCKED"};
        if (locks.noWaitAlias) wait.push_back("NO_WAIT");
      }
      if (mode >= Wait::Integer) wait.push_back("WAIT");
      return wait;
    };
    const auto forWait = word(head + 1) == "SHARE" ? locks.share : locks.update;
    if (dialect == Dialect::SQLServer && clause == "FOR") {
      const auto format = word(head + 1);
      const auto mode = word(head + 2);
      if (head == lastIndex) choices = {"JSON", "XML", "BROWSE"};
      else if (format == "JSON" && head + 1 == lastIndex) choices = {"AUTO", "PATH"};
      else if (format == "XML" && head + 1 == lastIndex) choices = {"RAW", "AUTO", "EXPLICIT", "PATH"};
      else if (format == "XML" && last == "BINARY") choices = {"BASE64"};
      else if (format == "XML" && last == "ELEMENTS") choices = {"ABSENT", "XSINIL"};
      else if (!mode.empty() && isSymbol(end, ",") && (format == "JSON" || format == "XML")) {
        sqlServerSerializationList = true;
        const auto offer = [&](std::string candidate, std::string_view headWord) {
          if (findWord(headWord) == terms.end()) choices.push_back(std::move(candidate));
        };
        if (format == "JSON") {
          if (findWord("WITHOUT_ARRAY_WRAPPER") == terms.end()) offer("ROOT", "ROOT");
          if (findWord("ROOT") == terms.end()) offer("WITHOUT_ARRAY_WRAPPER", "WITHOUT_ARRAY_WRAPPER");
          offer("INCLUDE_NULL_VALUES", "INCLUDE_NULL_VALUES");
        } else {
          offer("ROOT", "ROOT");
          offer("TYPE", "TYPE");
          offer("BINARY BASE64", "BINARY");
          if (mode != "EXPLICIT") offer("ELEMENTS", "ELEMENTS");
          if (mode != "PATH" && findWord("XMLSCHEMA") == terms.end()) offer("XMLDATA", "XMLDATA");
          if ((mode == "AUTO" || mode == "RAW") && findWord("XMLDATA") == terms.end())
            offer("XMLSCHEMA", "XMLSCHEMA");
        }
      }
    } else if (rowLocks && clause == "FOR") {
      if (head == lastIndex) {
        choices = {"UPDATE"};
        if (forShare) choices.push_back("SHARE");
        if (postgresRowLocks) choices.insert(choices.end(), {"NO KEY UPDATE", "KEY SHARE"});
      } else if (postgresRowLocks && head + 1 == lastIndex && last == "NO") {
        choices = {"KEY UPDATE"};
      } else if (postgresRowLocks && head + 1 == lastIndex && last == "KEY") {
        choices = {"SHARE"};
      } else if (postgresRowLocks && head + 2 == lastIndex && previous == "NO" && last == "KEY") {
        choices = {"UPDATE"};
      } else if (last == "SKIP" && forWait >= Wait::Immediate) {
        choices = {"LOCKED"};
      } else if (oracleExtendedWait && last == "WAIT") {
        choices = {"FOREVER"};
      } else if (oracleExtendedWait && previous == "WAIT" && end.kind == TokenKind::Number &&
                 end.value.find_first_not_of("0123456789") == std::string::npos) {
        choices = {"SECONDS", "MILLISECONDS", "MICROSECONDS"};
      } else if (lockTarget) {
        expect = Expect::FixedKeywords;
        if (locksColumns) {
          columns();
          return true;
        }
        const auto offer = [&](const std::string &alias, const ModelTable &table) {
          if (alias.empty() || (postgresRowLocks &&
              (table.postgresFunction != PostgresRowFunction::None || table.postgresTableFunction ||
               (table.query && !table.name.empty()))))
            return;
          add(alias, spelling(alias, quotedPrefix), "relation in this SELECT", CompletionKind::Alias, 145);
          if (dialect == Dialect::TiDB && !table.name.empty() && table.name.back() != alias)
            add(table.name.back(), spelling(table.name.back(), quotedPrefix),
                "base table in this SELECT", CompletionKind::Table, 140);
        };
        if (cursorQuery)
          for (const auto &symbol : cursorQuery->scope.tables)
            offer(symbol.name, cursorQuery->tables.at(symbol.table));
        else
          for (const auto &relation : visible)
            offer(relation.alias, relation.table);
        return true;
      } else if (ident(end) && findWord("OF") != terms.end() &&
                 findWord("NOWAIT") == terms.end() && findWord("NO_WAIT") == terms.end() &&
                 findWord("LOCKED") == terms.end() && findWord("WAIT") == terms.end()) {
        choices = lockWaitChoices(forWait);
      } else if (findWord("OF") == terms.end() && (last == "UPDATE" || (last == "SHARE" && forShare))) {
        choices = lockWaitChoices(forWait);
        if (lockTargets) choices.insert(choices.begin(), "OF");
      }
    } else if (legacyLocks && clause == "LOCK") {
      if (head == lastIndex) choices = {"IN SHARE MODE"};
      else if (last == "IN") choices = {"SHARE MODE"};
      else if (last == "SHARE") choices = {"MODE"};
      else if (last == "MODE") choices = lockWaitChoices(locks.legacyShare);
      else if (locks.legacyShare >= Wait::Immediate && last == "SKIP") choices = {"LOCKED"};
    } else if (namedTable && postgresSample && last == "TABLESAMPLE") {
      choices = {"SYSTEM", "BERNOULLI"};
    } else if (namedTable && extension == SqlExtension::CockroachDb && last == "OF" &&
               previous == "AS") {
      choices = {"SYSTEM TIME"};
    } else if (namedTable && extension == SqlExtension::CockroachDb && last == "SYSTEM" &&
               previous == "OF" && lastIndex > 2 && word(lastIndex - 2) == "AS") {
      choices = {"TIME"};
    } else if (extension == SqlExtension::ClickHouse && clause == "LIMIT" &&
               head + 1 == lastIndex && end.kind == TokenKind::Number) {
      choices = {"BY", "OFFSET"};
    } else if (hierarchyGrammar && (clause == "CONNECT" || clause == "START") && head == lastIndex) {
      choices = {clause == "CONNECT" ? "BY" : "WITH"};
    } else if (oracleHierarchy && hasConnectBy && clause == "ORDER" && head + 1 == lastIndex && last == "SIBLINGS") {
      choices = {"BY"};
    } else if ((clause == "GROUP" || clause == "ORDER") && head == lastIndex) {
      choices = {"BY"};
      if (oracleHierarchy && hasConnectBy && clause == "ORDER" && !hierarchyClauseWritten("GROUP", "BY"))
        choices.push_back("SIBLINGS BY");
    } else if (joinModifier) {
      choices = {"JOIN"};
      if (applyDialect && last == "CROSS") choices.push_back("APPLY");
      if (applyDialect && last == "OUTER" && previous != "LEFT" && previous != "RIGHT" && previous != "FULL")
        choices = {"APPLY"};
      if (last == "LEFT" || last == "RIGHT" || last == "FULL") choices.push_back("OUTER JOIN");
      if (clickHouse && clause == "FROM") {
        const bool direction = previous == "LEFT" || previous == "RIGHT" || previous == "INNER" ||
                               previous == "OUTER" || previous == "FULL";
        if (nativeModifier && !direction) {
          choices.insert(choices.end(), {"LEFT JOIN", "RIGHT JOIN", "INNER JOIN"});
          if (last != "ANY") choices.push_back("FULL JOIN");
          if (last == "GLOBAL") choices.insert(choices.end(), {"ANY LEFT JOIN", "ALL INNER JOIN"});
        } else if (!nativeModifier && previous != "ANY" && previous != "ALL" &&
                   (last == "LEFT" || last == "RIGHT" || last == "INNER" || last == "FULL")) {
          if (last != "FULL") choices.push_back("ANY JOIN");
          choices.push_back("ALL JOIN");
        }
      }
    } else if (head == lastIndex || (incomplete.count(last) &&
               !(pgPage && clause == "LIMIT" && last == "ALL" && head + 1 == lastIndex)) ||
               (isInterSystemsSql(dialect) && last == "%STARTSWITH") ||
               (end.kind == TokenKind::Symbol && end.value != ")" && !wildcard)) {
      return false;
    } else if (clause == "SELECT") {
      choices = {"FROM"};
      if (wildcard && (extension == SqlExtension::DuckDb || extension == SqlExtension::StarRocks))
        choices.push_back("EXCLUDE");
      if (wildcard && (extension == SqlExtension::ClickHouse || isOlapExtension(extension)))
        choices.push_back("EXCEPT");
      if (wildcard && isDorisGrammar(extension)) choices.push_back("REPLACE");
      if (!wildcard && previous != "AS")
        choices.push_back("AS");
    } else if (clause == "JOIN") {
      bool requiresCondition = true;
      for (auto i = head; i && head - i < 4; --i) {
        const auto modifier = word(i - 1);
        if (modifier == "CROSS" || modifier == "NATURAL") requiresCondition = false;
        if (modifier != "LEFT" && modifier != "RIGHT" && modifier != "INNER" &&
            modifier != "FULL" && modifier != "OUTER") break;
      }
      if (requiresCondition) {
        choices = {"ON"};
        if (dialect != Dialect::SQLServer) choices.push_back("USING");
      }
    }
    if (choices.empty() && (clause == "FROM" || clause == "JOIN" || clause == "USING" || applySource)) {
      choices = {"WHERE", "JOIN", "LEFT JOIN", "INNER JOIN", "GROUP BY", "ORDER BY"};
    } else if (clause == "GROUP" && word(head + 1) == "BY") {
      choices = {"HAVING", "ORDER BY"};
    } else if (clause == "ORDER" && (word(head + 1) == "BY" ||
               (oracleHierarchy && hasConnectBy && word(head + 1) == "SIBLINGS" && word(head + 2) == "BY"))) {
      const bool inherited = nameSite.db2OrderSite == Db2OrderSite::AfterDesignator;
      if (!inherited && last != "ASC" && last != "DESC" && last != "FIRST" && last != "LAST")
        choices = {"ASC", "DESC"};
      if (!inherited && (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::Db2) &&
          last != "FIRST" && last != "LAST") {
        choices.push_back("NULLS FIRST");
        choices.push_back("NULLS LAST");
      }
    }
    bool finishedPredicate = false;
    const bool hierarchyPredicate = hierarchyGrammar && (clause == "CONNECT" || clause == "START");
    if (clause == "WHERE" || clause == "HAVING" || clause == "ON" || hierarchyPredicate) {
      static const std::set<std::string_view> signs{"=", "!=", "<>", "<", ">", "<=", ">=", "<=>"};
      bool pendingBetween = false;
      for (std::size_t i = head + 1; i < lastIndex; ++i) {
        const auto current = word(i);
        if (current == "BETWEEN") {
          pendingBetween = true;
          finishedPredicate = false;
        } else if (pendingBetween && current == "AND") {
          pendingBetween = false;
          finishedPredicate = true;
        } else if (current == "AND" || current == "OR") {
          finishedPredicate = false;
        } else if (current == "IS" || current == "LIKE" || current == "ILIKE" ||
                   (isInterSystemsSql(dialect) && (current == "%STARTSWITH" || isSymbol(*terms[i], "["))) ||
                   current == "IN" || (terms[i]->kind == TokenKind::Symbol && signs.count(terms[i]->value))) {
          finishedPredicate = true;
        }
      }
      if (isInterSystemsSql(dialect) && !prefix.empty() && prefix.front() == '%' &&
          !pendingBetween && !finishedPredicate && !quotedPrefix && qualifier.empty())
        choices.push_back("%STARTSWITH");
      if (pendingBetween) choices = {"AND"};
      else if (finishedPredicate || last == "TRUE" || last == "FALSE") {
        choices = {"AND", "OR"};
        if (clause == "ON") choices.insert(choices.end(), {"JOIN", "LEFT JOIN", "WHERE"});
        if (clause != "HAVING") choices.push_back("GROUP BY");
        choices.push_back("ORDER BY");
      }
    }
    if (applyDialect && !joinModifier && std::find(choices.begin(), choices.end(), "JOIN") != choices.end())
      choices.insert(choices.end(), {"CROSS APPLY", "OUTER APPLY"});
    // Closed argument lists in terms are represented by a single ')' token.
    // A qualified user function named OPENJSON must not acquire a WITH schema.
    if (dialect == Dialect::SQLServer && (from || applySource) && lastIndex == head + 2 &&
        word(head + 1) == "OPENJSON" && isSymbol(end, ")") &&
        sqlServerRowFunctionStatus(SqlServerRowFunction::OpenJson, options.language) == FeatureStatus::Available)
      choices.insert(choices.begin(), "WITH");
    if (clickHouse && !joinModifier && !choices.empty() &&
        (clause == "SELECT" || clause == "FROM" || clause == "ORDER" || clause == "GROUP" ||
         clause == "LIMIT" || clause == "OFFSET" || clause == "USING" || finishedPredicate) &&
        findWord("SETTINGS") == terms.end()) {
      choices.push_back("SETTINGS");
      if (findWord("FORMAT") == terms.end() && terms.front() == &before.front()) choices.push_back("FORMAT");
    }
    if (clickHouse && !joinModifier && std::find(choices.begin(), choices.end(), "JOIN") != choices.end())
      choices.insert(choices.end(), {"ANY LEFT JOIN", "LEFT ANY JOIN", "ALL INNER JOIN", "GLOBAL LEFT JOIN"});
    if (dialect == Dialect::Teradata && !joinModifier &&
        (from || clause == "USING" || clause == "GROUP" || clause == "QUALIFY" || finishedPredicate)) {
      const auto blocked = [](const Token *token) {
        if (token->kind != TokenKind::Word) return false;
        const auto word = fold(token->value);
        return word == "TOP" || word == "SAMPLE" || word == "CUBE" || word == "ROLLUP" || word == "GROUPING";
      };
      if (std::none_of(terms.begin(), terms.end(), blocked)) choices.push_back("SAMPLE");
    }
    if (hierarchyGrammar && !joinModifier && (from || clause == "USING" ||
        ((clause == "WHERE" || clause == "ON" || hierarchyPredicate) && finishedPredicate))) {
      if (!hasStartWith) choices.push_back("START WITH");
      if (!hasConnectBy) choices.push_back("CONNECT BY");
      if (oracleHierarchy && hasConnectBy) choices.push_back("ORDER SIBLINGS BY");
    }
    if (rowFunctionEndsAt(before.size()))
      choices.insert(choices.begin(),"WITH ORDINALITY");
    if (!joinModifier && namedTable) {
      const bool relationName = ident(end) && last != "AS";
      if (extension == SqlExtension::ClickHouse) {
        const bool sampled = findWord("SAMPLE") != terms.end();
        if (relationName && !sampled) {
          choices.insert(choices.begin(), "SAMPLE");
          if (findWord("FINAL") == terms.end()) choices.insert(choices.begin(), "FINAL");
        }
        if (sampled && end.kind == TokenKind::Number)
          choices.insert(choices.begin(), "OFFSET");
      } else if (postgresSample) {
        const auto sample = findWord("TABLESAMPLE");
        if (relationName && sample == terms.end()) choices.push_back("TABLESAMPLE");
        if (sample != terms.end() && isSymbol(end, ")") && findWord("REPEATABLE") == terms.end())
          choices.insert(choices.begin(), "REPEATABLE");
      } else if (extension == SqlExtension::CockroachDb && relationName &&
                 findWord("SYSTEM") == terms.end() && !isSymbol(end, ")")) {
        choices.insert(choices.begin(), "AS OF SYSTEM TIME");
      }
    }
    const bool page = !joinModifier && (clause == "FROM" || clause == "USING" ||
        ((clause == "GROUP" || clause == "ORDER") && word(head + 1) == "BY"));
    if (page) {
      if (mysql(dialect) || dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite || dialect == Dialect::H2)
        choices.push_back("LIMIT");
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        choices.push_back("FETCH FIRST");
      if (dialect == Dialect::SQLServer && clause == "ORDER") choices.push_back("OFFSET");
    }
    if (pgPage && !joinModifier) {
      const auto precedes = [&](std::string_view key) {
        for (std::size_t i = 1; i < head; ++i)
          if (word(i) == key && !isSymbol(*terms[i - 1], ".")) return true;
        return false;
      };
      if (page) choices.emplace_back("OFFSET");
      else if ((clause == "WHERE" || clause == "HAVING") && finishedPredicate)
        choices.insert(choices.end(), {"LIMIT", "OFFSET", "FETCH FIRST"});
      else if (clause == "LIMIT" && !precedes("OFFSET"))
        choices.insert(choices.begin(), "OFFSET");
      else if (clause == "OFFSET" && !precedes("LIMIT") && !precedes("FETCH"))
        choices.insert(choices.begin(), {"LIMIT", "FETCH FIRST"});
      else if (clause == "FETCH" && (last == "ONLY" || last == "TIES") && !precedes("OFFSET"))
        choices.insert(choices.begin(), "OFFSET");
    }
    if (dialect == Dialect::Db2 && !joinModifier &&
        (page || clause == "FETCH" || ((clause == "WHERE" || clause == "HAVING") && finishedPredicate))) {
      if (clause != "FETCH") choices.insert(choices.end(), {"OFFSET", "FETCH FIRST", "LIMIT"});
      choices.insert(choices.end(), {"FOR READ ONLY", "OPTIMIZE FOR", "WITH UR", "WITH CS", "WITH RS", "WITH RR"});
    }
    if (dialect == Dialect::Oracle && options.language.oracleAtLeast(12) &&
        (page || (!joinModifier && (clause == "WHERE" || clause == "HAVING") && finishedPredicate)))
      choices.insert(choices.end(), {"OFFSET", "FETCH FIRST"});
    if (rowLocks && !joinModifier &&
        (clause == "FROM" || clause == "USING" || clause == "LIMIT" ||
         ((postgresRowLocks || dialect == Dialect::H2) && (clause == "OFFSET" || clause == "FETCH")) ||
         (clause == "WHERE" && finishedPredicate) ||
         (clause == "ORDER" && word(head + 1) == "BY"))) {
      choices.push_back("FOR UPDATE");
      if (forShare) choices.push_back("FOR SHARE");
      if (legacyLocks) choices.push_back("LOCK IN SHARE MODE");
      if (postgresRowLocks) choices.insert(choices.end(), {"FOR NO KEY UPDATE", "FOR KEY SHARE"});
    }
    if (dialect == Dialect::SQLServer && !joinModifier &&
        (clause == "FROM" || applySource || clause == "FETCH" || clause == "OFFSET" ||
         (clause == "WHERE" && finishedPredicate) || (clause == "ORDER" && word(head + 1) == "BY")))
      choices.insert(choices.end(), {"FOR JSON PATH", "FOR XML PATH", "FOR BROWSE"});
    if (sqlServerNamedWindowCompletion() && !joinModifier &&
        (from || applySource || ((clause == "WHERE" || clause == "HAVING") && finishedPredicate) ||
         (clause == "GROUP" && word(head + 1) == "BY")))
      choices.push_back("WINDOW");
    if (hasFeatureGrammar({dialect, extension}, SqlFeature::Qualify) && !joinModifier &&
        (from || clause == "USING" || clause == "WHERE" || clause == "HAVING" ||
         clause == "WINDOW" || (clause == "ON" && finishedPredicate) ||
         (clause == "GROUP" && word(head + 1) == "BY")))
      choices.push_back("QUALIFY");
    const auto nextToken = std::lower_bound(tokens.begin(), tokens.end(), result.replacement.end,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto next = std::find_if(nextToken, tokens.end(), [](const Token &token) {
      return token.kind != TokenKind::Comment;
    });
    if (next != tokens.end() && next->kind == TokenKind::Word) {
      const auto nextWord = fold(next->value);
      choices.erase(std::remove_if(choices.begin(), choices.end(), [&](const auto &choice) {
        return choice.substr(0,choice.find(' ')) == nextWord;
      }), choices.end());
    }
    const auto typed = fold(prefix);
    if (choices.empty() || (!typed.empty() && std::none_of(choices.begin(), choices.end(),
        [&](const auto &choice) { return choice.rfind(typed, 0) == 0; }))) return false;
    keywordChoices = std::move(choices);
    expect = Expect::SelectContinuation;
    return true;
  }

auto Completer::dorisWildcardContinuation() -> bool {
    if (!isDorisGrammar(options.language.extension) || before.empty() || quotedPrefix ||
        parameterPrefix || !qualifier.empty() || !isSymbol(before.back(), ")")) return false;
    const auto opening = openingParenthesis(before.size() - 1);
    if (!opening || *opening < 2) return false;
    const auto modifier = *opening - 1;
    const bool replaces = wordAt(before, modifier, "REPLACE");
    if (!replaces && !wordAt(before, modifier, "EXCEPT")) return false;
    const auto other = replaces ? "EXCEPT" : "REPLACE";
    const auto star = wildcardModifierStar(modifier, other);
    if (!star) return false;
    const auto typed = fold(prefix);
    if (std::string_view("FROM").substr(0, typed.size()) != typed &&
        (*star + 1 != modifier || std::string_view(other).substr(0, typed.size()) != typed)) return false;
    keywordChoices = {"FROM"};
    if (*star + 1 == modifier) keywordChoices.push_back(other);
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind == TokenKind::Word) {
      const auto following = fold(next->value);
      keywordChoices.erase(std::remove(keywordChoices.begin(), keywordChoices.end(), following), keywordChoices.end());
    }
    if (keywordChoices.empty()) return false;
    expect = Expect::SelectContinuation;
    return true;
  }

auto Completer::aliasClauseAtCursor() -> AliasClause {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select ||
        !qualifier.empty() || parameterPrefix) return AliasClause::None;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    const auto isMarker = [&](const auto &expr) {
      return expr.kind == ExprKind::Name && expr.name.size() == 1 &&
             expr.name.front() == identifierMarker;
    };
    const auto markerExpression = [&](ExprId root) {
      const auto &top = cursorQuery->expressions.at(root);
      if (isMarker(top)) return true;
      if (!mysql(dialect)) return false;
      // MySQL can resolve SELECT aliases inside scalar expressions. Follow
      // operands in this query only, never window keys or aggregate inputs.
      const auto at = routineQueryContext ? result.replacement.begin : result.replacement.begin - base;
      if (at < top.origin.begin || at >= top.origin.end) return false;
      std::vector<ExprId> work{root};
      while (!work.empty()) {
        stop();
        const auto &expr = cursorQuery->expressions.at(work.back());
        work.pop_back();
        if (isMarker(expr)) return true;
        if (at < expr.origin.begin || at >= expr.origin.end || expr.extraOrEmpty().window || expr.kind == ExprKind::Window)
          continue;
        const auto kind = callKind(expr, dialect);
        if (kind == RoutineKind::Aggregate || kind == RoutineKind::Window) continue;
        work.insert(work.end(), expr.operands.begin(), expr.operands.end());
      }
      return false;
    };
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::Qualify) && cursorQuery->qualify) {
      const auto &predicate = cursorQuery->expressions.at(cursorQuery->qualify);
      const auto at = result.replacement.begin - base;
      if (predicate.origin.begin <= at && at < predicate.origin.end) return AliasClause::Qualify;
    }
    for (const auto &order : cursorQuery->orderBy)
      if (markerExpression(order.expression)) return AliasClause::OrderBy;
    for (const auto id : cursorQuery->distinctOn)
      if (markerExpression(id)) return AliasClause::OrderBy;
    const bool oracleGrouping =
        featureStatus(dialect, options.language, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available;
    if (mysql(dialect) && cursorQuery->having && markerExpression(cursorQuery->having))
      return AliasClause::Having;
    if (oracleGrouping && cursorQuery->having) {
      const auto &predicate = cursorQuery->expressions.at(cursorQuery->having);
      const auto at = result.replacement.begin - base;
      if (predicate.origin.begin <= at && at < predicate.origin.end) return AliasClause::Having;
    }
    if (oracleGrouping || dialect == Dialect::PostgreSQL || mysql(dialect) || dialect == Dialect::SQLite)
      for (auto group : cursorQuery->groupBy)
        if (markerExpression(group)) return AliasClause::GroupBy;
    return AliasClause::None;
  }

auto Completer::starRocksQualifyGrammar() -> bool {
    if (options.language.extension != SqlExtension::StarRocks || before.empty()) return false;
    if (cursorQuery && cursorQuery->qualify) {
      const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
      for (const auto &order : cursorQuery->orderBy) {
        std::vector<ExprId> work{order.expression};
        while (!work.empty()) {
          stop();
          const auto &expr = cursorQuery->expressions.at(work.back());
          work.pop_back();
          if (expr.kind == ExprKind::Name && !expr.name.empty() && expr.name.back() == identifierMarker) {
            expect = Expect::ColumnList;
            punctuationCompletion = true;
            columnListDetail = "projected column after QUALIFY";
            if (qualifier.empty())
              for (const auto &projection : cursorQuery->projections) {
                stop();
                const auto &item = cursorQuery->expressions.at(projection.expression);
                if (item.kind == ExprKind::Name && !item.name.empty())
                  listColumns.push_back(projection.alias.empty() ? item.name.back() : projection.alias);
              }
            return true;
          }
          work.insert(work.end(), expr.operands.begin(), expr.operands.end());
        }
      }
    }
    if (quotedPrefix || parameterPrefix || !qualifier.empty()) return false;
    const auto last = before.size() - 1;
    if (wordAt(before, last, "QUALIFY")) {
      expect = Expect::Expression;
      punctuationCompletion = true;
      return true;
    }
    if (!isSymbol(before[last], ")")) return false;
    const auto open = openingParenthesis(last);
    if (!open || !*open) return false;
    if (*open >= 2 && wordAt(before, *open - 2, "QUALIFY") && *open + 1 == last &&
        (wordAt(before, *open - 1, "ROW_NUMBER") || wordAt(before, *open - 1, "RANK") ||
         wordAt(before, *open - 1, "DENSE_RANK"))) {
      keywordChoices = {"OVER"};
    } else if (*open >= 5 && wordAt(before, *open - 1, "OVER") &&
               wordAt(before, *open - 5, "QUALIFY") && prefix.empty()) {
      keywordChoices = {"= 1", "<= 1", ">= 1"};
    } else {
      return false;
    }
    const auto next = nextCompletionToken();
    if (next != tokens.end() && (wordAt(tokens, std::size_t(next - tokens.begin()), "OVER") ||
        (next->kind == TokenKind::Symbol && next->value != ";" && next->value != ")")))
      return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    return true;
  }

auto Completer::caseGrammar() -> bool {
    if (caseFrames.empty()) return false;
    expect=Expect::Expression;
    if (quotedPrefix || parameterPrefix || !qualifier.empty()) return true;
    const auto &frame=caseFrames.back();
    const auto &tail=before.back();
    static const std::set<std::string> operators{
        "AND","OR","NOT","IS","LIKE","ILIKE","BETWEEN","IN","COLLATE","FROM","DISTINCT","AT"};
    const bool complete=frame.anchor+1<before.size() &&
        !(isInterSystemsSql(dialect) && wordAt(before,before.size()-1,"%STARTSWITH")) &&
        ((ident(tail) && (tail.kind==TokenKind::Identifier || !operators.count(fold(tail.value)))) ||
         tail.kind==TokenKind::Number || tail.kind==TokenKind::String || tail.kind==TokenKind::Parameter ||
         isSymbol(tail,")") || isSymbol(tail,"]"));
    const auto next=nextCompletionToken();
    const auto offer=[&](const char *keyword) {
      if (next==tokens.end() || next->kind!=TokenKind::Word || fold(next->value)!=keyword)
        add(keyword,keyword,"CASE expression",CompletionKind::Keyword,175);
    };
    if (frame.phase==CasePhase::Subject && (complete || frame.anchor+1==before.size()))
      offer("WHEN");
    else if (complete && frame.phase==CasePhase::Condition && !frame.pendingBetween) {
      if (isInterSystemsSql(dialect) && !prefix.empty() && prefix.front() == '%') offer("%STARTSWITH");
      offer("THEN");
      predicateOperatorGrammar();
    }
    else if (complete && frame.phase==CasePhase::Result) {
      offer("WHEN");
      offer("ELSE");
      offer("END");
    } else if (complete && frame.phase==CasePhase::Fallback)
      offer("END");
    return true;
  }

auto Completer::namedCallArgumentGrammar() -> bool {
    const bool tsql = dialect == Dialect::SQLServer;
    const auto &context = routineQueryContext ? *routineQueryContext : names;
    bool tableInput = false;
    const auto tableValues = [&](const std::shared_ptr<const TableDefinition> &type) {
      tableInput = true;
      const auto &tables = context.sqlServerTables ? context.sqlServerTables : routine.sqlServerLocalTables;
      if (!tables) return;
      for (const auto &entry : *tables) {
        stop();
        if (!entry.declaredType && !entry.readOnly) continue;
        if (type && entry.declaredType && !sqlServerSameTableType(catalog, *type, *entry.declaredType)) continue;
        const auto &name = entry.name();
        add(name, name, "table-valued argument", CompletionKind::Variable, 154,
            std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, std::string_view(name).substr(1));
      }
    };
    const auto execValue = [&] {
      expect = tableInput ? Expect::FixedKeywords : Expect::ScalarVariable;
      punctuationCompletion = true;
      if (!parameterPrefix && !quotedPrefix) {
        if (!tableInput) add("NULL", "NULL", "null argument", CompletionKind::Keyword, 130);
        add("DEFAULT", "DEFAULT", "use the routine's default argument", CompletionKind::Keyword, 130);
      }
    };
    if (!nameSite.callArgument || (!tsql && parameterPrefix) || !qualifier.empty()) {
      if (!nameSite.sqlServerExecValue) return false;
      execValue();
      return true;
    }
    const auto &site = *nameSite.callArgument;
    if (site.routine.empty()) return false;
    const auto positional = site.index - site.precedingNames.size();
    const bool valueSlot = site.sqlServerValueParameter.has_value() || (!site.associationPresent && site.precedingNames.empty());
    const auto compareParameter = [&](std::string_view left, std::string_view right) {
      return context.sqlServerScalarCaseSensitive == true ? left == right : asciiUpper(left) == asciiUpper(right);
    };
    if (const auto &formals = site.sqlServerDynamicFormals) {
      const auto key = [&](std::string_view name) {
        return context.sqlServerScalarCaseSensitive == true ? std::string(name) : asciiUpper(name);
      };
      if (valueSlot) {
        for (std::size_t i = 0; i < formals->size(); ++i) {
          const auto &formal = (*formals)[i];
          const auto spelling = std::string_view(formal.name).substr(1);
          if (!(site.sqlServerValueParameter ? compareParameter(spelling, *site.sqlServerValueParameter)
                                           : i + 2 == site.index)) continue;
          if (formal.readOnly) {
            auto scope = context;
            if (site.routine.size() == 3 && scope.database != site.routine.front()) {
              scope.database = site.routine.front();
              scope.schema.clear();
            }
            const auto type = catalog ? catalog->findSqlServerType(scope, formal.typeParts) : std::nullopt;
            tableValues(type ? type->sqlServerTableType : nullptr);
          }
          break;
        }
        if (site.sqlServerValueParameter) {
          execValue();
          return true;
        }
      }
      std::unordered_set<std::string> supplied;
      for (const auto &name : site.precedingNames) supplied.insert(key(name));
      for (std::size_t i = positional - 2; i < formals->size(); ++i) {
        stop();
        const auto &formal = (*formals)[i];
        if (supplied.count(key(std::string_view(formal.name).substr(1)))) continue;
        auto detail = formal.typeName;
        if (formal.output) detail += " OUTPUT";
        if (formal.readOnly) detail += " READONLY";
        add(formal.name, formal.name + (site.associationPresent ? "" : " = "), detail,
            CompletionKind::RoutineParameter, 150, std::string::npos, 0, result.replacement,
            formal.name.substr(1));
      }
      punctuationCompletion = true;
      if (site.associationPresent || !site.precedingNames.empty()) expect = Expect::FixedKeywords;
      else execValue();
      return true;
    }
    const bool damengModule = options.language.extension == SqlExtension::Dameng && site.procedure;
    const auto callable = [&](const RoutineDefinition &routine) {
      return routine.procedure == site.procedure || (damengModule && damengModuleFunction(routine)) ||
          (tsql && !routine.procedure && (routine.kind == RoutineKind::Scalar || routine.kind == RoutineKind::Unknown));
    };
    bool offered = false;
    bool knownRoutine = false;
    const auto offer = [&](const RoutineDefinition &routine) {
      if (!site.procedure && options.language.extension == SqlExtension::Dameng &&
          context.environment == SemanticEnvironment::Sql && damengOutputSignature(routine)) return;
      if (!callable(routine)) return;
      knownRoutine = true;
      if (!routine.parameters) return;
      const auto &parameters = *routine.parameters;
      if (routine.oracleRecordType && !options.language.oracleAtLeast(18)) return;
      if (routine.oracleRecordType && !quotedPrefix && options.language.oracleAtLeast(21) &&
          positional + site.precedingNames.size() < parameters.size() && !site.precedingNames.count("OTHERS")) {
        add("OTHERS", site.associationPresent ? "OTHERS" : "OTHERS => ",
            "initialize remaining record fields", CompletionKind::Keyword, 140);
        offered = true;
      }
      if (tsql && valueSlot) {
        for (std::size_t i = 0; i < parameters.size(); ++i) {
          const auto &parameter = parameters[i];
          if (!(site.sqlServerValueParameter ? compareParameter(parameter.name, *site.sqlServerValueParameter)
                                            : i == site.index)) continue;
          if (parameter.sqlServerReadOnly) tableValues(parameter.sqlServerTableType);
          break;
        }
        if (site.sqlServerValueParameter || !site.procedure) return;
      }
      for (std::size_t i = positional; i < parameters.size(); ++i) {
        const auto &parameter = parameters[i];
        if (parameter.name.empty() || site.precedingNames.count(parameter.name) ||
            (parameter.variadic && dialect == Dialect::PostgreSQL)) continue;
        const auto insert = tsql ? "@" + parameter.name : spelling(parameter.name, quotedPrefix);
        const auto association = site.associationPresent ? "" : tsql ? " = " : " => ";
        add(tsql ? insert : parameter.name, insert + association,
            routine.oracleRecordType ? "record initializer field" :
                parameter.damengMode ? std::string(*parameter.damengMode == ParameterMode::In ? "IN" :
                    *parameter.damengMode == ParameterMode::Out ? "OUT" : "IN OUT") +
                    (parameter.typeName.empty() ? "" : " " + parameter.typeName) +
                    (parameter.hasDefault ? " · optional" : "") :
                parameter.sqlServerReadOnly ? parameter.typeName + " READONLY" :
                parameter.hasDefault ? "optional routine parameter" : "routine parameter",
            routine.oracleRecordType ? CompletionKind::Column : CompletionKind::RoutineParameter, 145, std::string::npos, 0, result.replacement, parameter.name);
        offered = true;
      }
    };
    if (site.routine.size() <= 3) {
      const auto &name = site.routine;
      const auto &schema = name.size() >= 2 ? name[name.size() - 2] : context.schema;
      const auto &database = name.size() == 3 ? name.front() : context.database;
      bool localFound = false;
      if (dialect == Dialect::Oracle && context.environment != SemanticEnvironment::Sql)
        for (const auto &routine : context.routines)
          if (oracleLocalRoutineMatches(routine, name)) {
            localFound = true;
            offer(routine);
          }
      if (!localFound)
        for (const auto &routine : context.routines)
          if (!routine.proceduralScope && (routine.packageName.empty()
              ? routine.database == database && key(routine.schema) == key(schema) &&
                key(routine.name) == key(name.back())
              : oraclePackagedRoutineMatches(context, routine, name)))
            offer(routine);
      if (!localFound && catalog) {
        for (const auto &routine : catalog->findRoutines(context, name, site.procedure))
          offer(routine);
        if (tsql || damengModule)
          for (const auto &routine : catalog->findRoutines(context, name, false))
            offer(routine);
      }
    }
    if (!knownRoutine && dialect == Dialect::PostgreSQL && !site.procedure &&
        (site.routine.size() == 2 || postgresCatalogOperatorsFirst(context))) {
      const auto builtin = builtinOperator({dialect, options.language.extension}, site.routine,
          std::vector<bool>(site.routine.size(), true), site.index);
      if (builtin && builtin->nativeFormals) {
        RoutineDefinition signature;
        signature.parameters = builtin->nativeFormals;
        offer(signature);
      }
    }
    if (!offered && dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        !site.procedure && (site.routine.size() == 1 ||
            (site.routine.size() == 2 && site.routine.front() == "pg_catalog"))) {
      const auto &routine = site.routine.back();
      const bool normal = routine == "random_normal" && options.language.postgresAtLeast(16);
      if (normal || (routine == "random" && options.language.postgresAtLeast(17))) {
        const std::string_view parameters[] = {normal ? "mean" : "min", normal ? "stddev" : "max"};
        for (std::size_t i = positional; i < 2; ++i) {
          const std::string parameter(parameters[i]);
          if (site.precedingNames.count(parameter)) continue;
          add(parameter, spelling(parameter, quotedPrefix) + (site.associationPresent ? "" : " => "),
              normal ? "optional distribution parameter" : "inclusive range bound",
              CompletionKind::RoutineParameter, 145);
          offered = true;
        }
      }
    }
    punctuationCompletion |= offered;
    if (tsql && site.sqlServerValueParameter) {
      execValue();
      return true;
    }
    if (site.associationPresent || !site.precedingNames.empty()) {
      expect = Expect::FixedKeywords;
      return true;
    }
    if (tsql && (site.procedure || tableInput)) {
      execValue();
      return true;
    }
    return false;
  }

auto Completer::executeModuleGrammar() -> bool {
    if (dialect != Dialect::SQLServer || parameterPrefix) return false;
    auto lead = qualifierStart();
    if (!lead) return false;
    const auto variable = [&](std::size_t at) {
      return at < before.size() && !before[at].value.empty() && before[at].value.front() == '@';
    };
    if (lead >= 3 && isSymbol(before[lead - 1], "=") && variable(lead - 2))
      lead -= 2;
    if (!wordAt(before, lead - 1, "EXEC") && !wordAt(before, lead - 1, "EXECUTE")) return false;
    if (lead > 1) {
      const auto i = lead - 2;
      if (!isSymbol(before[i], ";") && !wordAt(before, i, "BEGIN") &&
          !wordAt(before, i, "AS") && !wordAt(before, i, "ELSE")) return false;
    }
    expect = Expect::ExecuteModule;
    return true;
  }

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
    if (dialect == Dialect::SQLServer) {
      punctuationCompletion = true;
      return true;
    }
    relations();
    if ((dialect == Dialect::Oracle || routine.ast.edbSpl) && !parameterPrefix) oracleLocalTypeNames();
    if (catalog && routine.ast.edbSpl && !parameterPrefix && !qualifier.empty() && qualifier.size() <= 2)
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
    if (!sqlServerTriggerBody() || routine.ast.sqlServerTrigger->events.empty()) return false;
    const auto n = before.size();
    // An incomplete IF can fail before the embedded expression probe runs.
    // Only recover the immediate argument of an unqualified, unquoted call.
    const bool open = n >= 2 && wordAt(before, n - 2, "UPDATE") && isSymbol(before[n - 1], "(") &&
                      (n == 2 || !isSymbol(before[n - 3], "."));
    if (nameSite.sqlServerTriggerColumn || open) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      const auto &subject = routine.ast.sqlServerTrigger->subjectTable;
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
    if (dialect != Dialect::TiDB) return false;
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
        if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None) {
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
    if (dialect != Dialect::MySQL || before.size() < 2 || !qualifier.empty() ||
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
    if (dialect != Dialect::MySQL || !wordAt(before, 0, "LOAD") || !qualifier.empty() ||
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
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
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
    if (dialect != Dialect::SQLServer || !wordAt(before, 0, "SET") ||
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
    if (dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(options.language.extension) ||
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
    if (dialect != Dialect::Db2) return false;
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

void Completer::dorisTypeSuggestions(std::size_t depth) {
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (parameterPrefix || !qualifier.empty() || quotedPrefix) return;
    for (const auto &entry : detail::dorisSignatureTypes) {
      if (std::string_view(entry.name) == "TIMESTAMPTZ" && detail::dorisBefore4(options.language)) continue;
      add(entry.name, entry.name, "Doris 数据类型", CompletionKind::Type, 140);
    }
    if (before.size() >= 2 && isSymbol(before.back(), "<") && wordAt(before, before.size() - 2, "MAP"))
      return;
    if (depth >= std::min<std::size_t>(detail::dorisCollectionLimit, options.language.limits.nesting)) return;
    const auto next = nextCompletionToken();
    const bool existing = next != tokens.end() && (isSymbol(*next, "<") || isSymbol(*next, "<>"));
    for (const std::string keyword : {"ARRAY", "MAP", "STRUCT"}) {
      if (existing) add(keyword, keyword, "Doris 集合类型", CompletionKind::Type, 145);
      else add(keyword, keyword + "<>", "Doris 集合类型", CompletionKind::Type, 145, keyword.size() + 1);
    }
  }

auto Completer::dorisShowFunctionGrammar() -> bool {
    if (!wordAt(before, 0, "SHOW") || !wordAt(before, 1, "CREATE")) return false;
    const bool scoped = wordAt(before, 2, "GLOBAL") || wordAt(before, 2, "SESSION") ||
                        wordAt(before, 2, "LOCAL");
    const std::size_t function = scoped ? 3 : 2;
    if (!scoped && !wordAt(before, function, "FUNCTION")) return false;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    const bool plain = qualifier.empty() && !quotedPrefix;
    if (before.size() == function) {
      if (plain) keywordChoices = {"FUNCTION"};
      return true;
    }
    if (!wordAt(before, function, "FUNCTION")) return true;
    std::size_t i = function + 1;
    if (i == before.size() || (i + 2 == before.size() && ident(before[i]) && isSymbol(before[i + 1], "."))) {
      objectKind = CatalogObjectKind::Function;
      expect = Expect::CatalogObject;
      return true;
    }
    if (!ident(before[i++])) return true;
    if (i < before.size() && isSymbol(before[i], ".")) {
      if (++i == before.size() || !ident(before[i++])) return true;
    }
    if (i == before.size()) {
      const auto next = nextCompletionToken();
      if (plain && (next == tokens.end() || !isSymbol(*next, "(")))
        add("()", "()", "函数参数类型列表", CompletionKind::Keyword, 145, 1);
      return true;
    }
    if (!isSymbol(before[i++], "(")) return true;
    // Fallback when the probe could not reach an incomplete signature.
    // Commas inside DECIMAL(p,s) or STRUCT<x:INT,y:INT> are not parameters.
    std::size_t depth = 1, angles = 0;
    for (; i < before.size() && depth; ++i) {
      stop();
      if (isSymbol(before[i], "(")) ++depth;
      else if (isSymbol(before[i], ")")) --depth;
      else if (isSymbol(before[i], "<")) ++angles;
      else if (angles && isSymbol(before[i], ">")) --angles;
    }
    if (depth) {
      if (depth == 1 && !angles && plain && (isSymbol(before.back(), "(") || isSymbol(before.back(), ",")))
        dorisTypeSuggestions(0);
      return true;
    }
    if (i == before.size()) {
      if (plain) keywordChoices = {"FROM", "IN"};
      return true;
    }
    if (!wordAt(before, i, "FROM") && !wordAt(before, i, "IN")) return true;
    if (++i == before.size()) return olapNamespaceCandidates(false, false);
    if (i + 2 == before.size() && ident(before[i]) && isSymbol(before.back(), "."))
      return olapNamespaceCandidates(false, true);
    return true;
  }

void Completer::dorisIndexCandidates() {
    if (!catalog || !qualifier.empty()) return;
    // The owning table follows the cursor. Stop at a missing component or
    // a statement boundary instead of mixing same-named indexes from all DBs.
    auto next = nextCompletionToken();
    std::vector<std::string> table;
    if (next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "ON") {
      do {
        advanceCompletionToken(next);
        if (next == tokens.end() || !ident(*next) || table.size() == 3) return;
        table.push_back(next->value);
        advanceCompletionToken(next);
      } while (next != tokens.end() && isSymbol(*next, "."));
    }
    const auto offer = [&](const std::string &name, std::string owner) {
      stop();
      const auto upper = fold(name);
      if (!catalog->current()) owner += " · 缓存";
      add(name, spelling(name, quotedPrefix || upper == "PRIMARY" || upper == "ON" || upper == "IF"),
          std::move(owner), CompletionKind::Index, 152);
    };
    if (!table.empty()) {
      for (const auto &index : rankedTableObjects(table, CatalogObjectKind::Index)) offer(index, table.back());
      return;
    }
    const auto current = [&](const auto &database, const auto &schema, const auto &name,
                             const auto &) -> std::optional<std::string> {
      if (!database.empty() && !names.database.empty() && key(database) != key(names.database)) return {};
      if (!schema.empty() && !names.schema.empty() && key(schema) != key(names.schema)) return {};
      return name;
    };
    for (const auto &index : rankedObjects(names, CatalogObjectKind::Index, CompletionKind::Index, current))
      offer(index.name, index.parent);
  }

auto Completer::dorisPolicyGrammar() -> bool {
    const bool drop = wordAt(before, 0, "DROP");
    if ((!drop && !wordAt(before, 0, "CREATE")) || !qualifier.empty()) return false;
    if (before.size() == 1) {
      if (!quotedPrefix && detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers))
        add("INVERTED INDEX", "INVERTED INDEX ", "倒排索引组件", CompletionKind::Keyword, 140);
      return false; // Keep ordinary object kinds too.
    }
    if (!wordAt(before, 1, "INVERTED")) return false;
    const auto fixed = [&](std::vector<std::string> words) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix) keywordChoices = std::move(words);
      return true;
    };
    if (!detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers)) return fixed({});
    if (before.size() == 2) return fixed({"INDEX"});
    if (!wordAt(before, 2, "INDEX")) return fixed({});
    if (before.size() == 3) {
      std::vector<std::string> choices;
      for (const auto &policy : detail::dorisIndexPolicies)
        if (detail::dorisPolicyAvailable(options.language, policy.listing)) choices.emplace_back(policy.keyword);
      return fixed(std::move(choices));
    }
    for (const auto &policy : detail::dorisIndexPolicies) {
      if (!wordAt(before, 3, policy.keyword) || !detail::dorisPolicyAvailable(options.language, policy.listing))
        continue;
      std::size_t pos = 4;
      const bool guarded = wordAt(before, pos, "IF");
      if (guarded) {
        ++pos;
        if (!drop) {
          if (pos == before.size()) return fixed({"NOT EXISTS"});
          if (!wordAt(before, pos++, "NOT")) return fixed({});
        }
        if (pos == before.size()) return fixed({"EXISTS"});
        if (!wordAt(before, pos++, "EXISTS")) return fixed({});
      }
      if (pos == before.size()) {
        if (drop) dorisPolicyCandidates(policy.listing, false);
        if (!guarded) return fixed({drop ? "IF EXISTS" : "IF NOT EXISTS"});
        return fixed({});
      }
      if (!ident(before[pos]) || drop) return fixed({});
      if (++pos == before.size()) {
        const auto next = nextCompletionToken();
        if (next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "PROPERTIES")
          return fixed({});
        return fixed({"PROPERTIES"});
      }
      // The parser captures each property key/value slot independently.
      if (!wordAt(before, pos, "PROPERTIES")) return fixed({});
      return false;
    }
    return fixed({});
  }

auto Completer::dorisIndexMaintenanceGrammar() -> bool {
    const bool cancel = wordAt(before, 0, "CANCEL");
    const bool drop = wordAt(before, 0, "DROP") && wordAt(before, 1, "INDEX");
    if (!drop && !cancel && !wordAt(before, 0, "BUILD")) return false;
    const auto words = [&](std::vector<std::string> choices) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix) keywordChoices = std::move(choices);
      return true;
    };
    std::size_t i = 1;
    if (cancel) {
      if (before.size() == 1) return words({"BUILD INDEX ON"});
      if (!wordAt(before, i++, "BUILD")) return false;
    }
    if (i == before.size()) return words({cancel ? "INDEX ON" : "INDEX"});
    if (!wordAt(before, i++, "INDEX")) return words({});
    const bool guarded = drop && wordAt(before, i, "IF");
    if (guarded) {
      if (++i == before.size()) return words({"EXISTS"});
      if (!wordAt(before, i++, "EXISTS")) return words({});
    }
    if (!cancel) {
      if (i == before.size()) {
        dorisIndexCandidates();
        const auto next = nextCompletionToken();
        const bool existingOn = next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "ON";
        if (!drop && !existingOn) return words({"ON"});
        if (drop && !guarded && !existingOn) return words({"IF EXISTS"});
        return words({});
      }
      if (drop || !wordAt(before, i, "ON")) {
        if (!ident(before[i++])) return words({});
      }
    }
    if (i == before.size()) return words({"ON"});
    if (!wordAt(before, i++, "ON")) return words({});
    for (std::size_t component = 0; component < 3; ++component) {
      if (i == before.size()) {
        if (qualifier.size() != component) return words({});
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return true;
      }
      if (!ident(before[i++])) return words({});
      if (i == before.size() || !isSymbol(before[i], ".")) break;
      ++i;
      if (component == 2) return words({});
    }
    if (cancel || drop) return words({});
    if (i == before.size()) return words({"PARTITION", "TEMPORARY PARTITION"});
    if (i + 1 == before.size() && wordAt(before, i, "TEMPORARY")) return words({"PARTITION"});
    // Partition identifiers and live job ids are not column names.
    return words({});
  }

auto Completer::olapRefreshGrammar(bool star) -> bool {
    const auto keywords = [&](std::vector<std::string> choices) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix) keywordChoices = std::move(choices);
      return true;
    };
    if (before.size() == 1)
      return star ? keywords({"EXTERNAL TABLE", "MATERIALIZED VIEW"})
                  : keywords({"TABLE", "DATABASE", "CATALOG"});
    if (star && !wordAt(before, 1, "EXTERNAL")) return false; // Materialized view grammar.
    if (star && before.size() == 2) return keywords({"TABLE"});
    const std::size_t kind = star ? 2 : 1;
    const bool table = wordAt(before, kind, "TABLE");
    const bool database = !star && wordAt(before, kind, "DATABASE");
    if (!table && !database && (star || !wordAt(before, kind, "CATALOG"))) return keywords({});
    const std::size_t limit = table ? 3 : database ? 2 : 1;
    std::size_t i = kind + 1;
    for (std::size_t part = 0; ; ++part) {
      if (part == limit) return keywords({});
      if (i == before.size()) {
        if (qualifier.size() != part) return keywords({});
        if (!table) return olapNamespaceCandidates(!database, part != 0);
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return true;
      }
      if (!ident(before[i++])) return keywords({});
      if (i == before.size() || !isSymbol(before[i], ".")) break;
      ++i;
    }
    if (i == before.size()) {
      if (star) return keywords({"PARTITION"});
      if (!table) return keywords({"PROPERTIES"});
    }
    if (!table && before.size() == i + 2 && wordAt(before, i, "PROPERTIES") &&
        isSymbol(before.back(), "(") && qualifier.empty() && !quotedPrefix) {
      for (const std::string value : {"true", "false"}) {
        const auto option = "'invalid_cache' = '" + value + "'";
        add(option, option, "刷新缓存策略", CompletionKind::Keyword, 145);
      }
    }
    return keywords({});
  }

auto Completer::olapNamespaceGrammar() -> bool {
    if (!names.olapCatalogs || parameterPrefix || routineHeader || before.empty()) return false;
    const bool star = options.language.extension == SqlExtension::StarRocks;
    if (isDorisGrammar(options.language.extension) &&
        (dorisPolicyGrammar() || dorisIndexMaintenanceGrammar())) return true;
    if (!star && dorisShowFunctionGrammar()) return true;
    if (wordAt(before, 0, "REFRESH")) return olapRefreshGrammar(star);
    const bool use = wordAt(before, 0, "USE");
    if (star && wordAt(before, 0, "SET") && before.size() == 1 &&
        qualifier.empty() && !quotedPrefix) {
      add("CATALOG", "CATALOG ", "切换当前目录", CompletionKind::Keyword, 145);
      return false; // Keep ordinary SET session options available.
    }
    const bool switchTo = star ? before.size() == 2 && wordAt(before, 0, "SET") && wordAt(before, 1, "CATALOG")
                               : before.size() == 1 && wordAt(before, 0, "SWITCH");
    const bool qualified = use && before.size() == 3 && qualifier.size() == 1 && isSymbol(before.back(), ".");
    if (!qualified && (!qualifier.empty() || (!switchTo && !(use && before.size() == 1)))) return false;

    return olapNamespaceCandidates(switchTo, qualified);
  }

auto Completer::olapNamespaceCandidates(bool catalogOnly, bool qualified, bool allowCatalog) -> bool {
    if (parameterPrefix || (catalogOnly && qualified) || qualifier.size() > 1 ||
        (qualified && qualifier.empty())) return false;
    const bool star = options.language.extension == SqlExtension::StarRocks;
    expect = Expect::FixedKeywords;
    punctuationCompletion = true;
    if (!catalogOnly) {
      auto target = names;
      if (qualified) {
        target.database = qualifier.front();
        target.separateMySqlSchema = true;
        if (!names.separateMySqlSchema || target.database != names.database) target.schema.clear();
      }
      const bool separate = target.separateMySqlSchema;
      const auto &current = separate ? target.schema : target.database;
      const auto kind = separate ? CatalogObjectKind::Schema : CatalogObjectKind::Database;
      const auto offer = [&](const auto &name) {
        if (!name.empty())
          add(name, spelling(name, quotedPrefix), "数据库", CompletionKind::Database, 153);
      };
      offer(current);
      for (const auto &name : namespaceNames(target, kind, current)) offer(name);
    }
    if (!qualified && allowCatalog) {
      const auto offer = [&](const std::string &name) {
        if (name.empty()) return;
        add(name, spelling(name, quotedPrefix) + (catalogOnly ? "" : qualifierSuffix()),
            catalogOnly ? "目录" : "选择目录中的数据库", CompletionKind::Database, 137);
      };
      offer(star ? "default_catalog" : "internal");
      auto catalogs = names;
      if (catalogs.separateMySqlSchema) offer(catalogs.database);
      else {
        // A legacy (db, db) snapshot establishes a database, not a catalog.
        // Ask for explicit catalog owners only until a catalog is selected.
        catalogs.separateMySqlSchema = true;
        catalogs.database.clear();
        catalogs.schema.clear();
      }
      for (const auto &name : namespaceNames(catalogs, CatalogObjectKind::Database, catalogs.database))
        offer(name);
    }
    return true;
  }

void Completer::grammar() {
    if (sqlServerTriggerGrammar()) return;
    if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix && wordAt(before, 0, "CREATE") &&
        wordAt(before, 1, "OR") && (before.size() == 2 || (before.size() == 3 &&
        (wordAt(before, 2, "ALTER") || wordAt(before, 2, "REPLACE"))))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices.clear();
      if (featureStatus(dialect, options.language, SqlFeature::SqlServerCreateOrAlter) != FeatureStatus::Available)
        return;
      const auto next = nextCompletionToken();
      const auto follows = [&](const char *word) {
        return next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == word;
      };
      if (before.size() == 2) {
        if (!follows("ALTER")) keywordChoices = {"ALTER"};
      } else if (wordAt(before, 2, "ALTER") && !follows("VIEW") && !follows("FUNCTION") &&
                 !follows("PROC") && !follows("PROCEDURE") && !follows("TRIGGER")) {
        sqlServerReplacementHeader = true;
        keywordChoices = {"VIEW", "FUNCTION", "PROCEDURE", "PROC", "TRIGGER"};
      }
      return;
    }
    if (nameSite.typeName && isDorisGrammar(options.language.extension)) {
      dorisTypeSuggestions(nameSite.dorisCollectionDepth);
      return;
    }
    if (olapNamespaceGrammar()) return;
    if (options.language.extension == SqlExtension::StarRocks && nameSite.typeName) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (quotedPrefix || parameterPrefix || !qualifier.empty()) return;
      const bool mapKey = before.size() >= 2 && wordAt(before, before.size() - 2, "MAP") &&
          before.back().value == "<";
      for (const auto *word : {"BOOLEAN", "TINYINT", "SMALLINT", "INT", "BIGINT", "LARGEINT", "DECIMAL",
                               "FLOAT", "DOUBLE", "DATE", "DATETIME", "CHAR", "VARCHAR", "STRING"})
        add(word, word, "StarRocks data type", CompletionKind::Type, 140);
      if (!mapKey) {
        for (const auto *word : {"JSON", "BITMAP", "HLL", "PERCENTILE", "VARBINARY"})
          add(word, word, "StarRocks data type", CompletionKind::Type, 138);
        const auto next = nextCompletionToken();
        const bool existing = next != tokens.end() && next->kind == TokenKind::Symbol &&
                              (next->value == "<" || next->value == "<>");
        for (const std::string word : {"ARRAY", "MAP", "STRUCT"}) {
          if (existing) add(word, word, "StarRocks collection type", CompletionKind::Type, 145);
          else add(word, word + "<>", "StarRocks collection type", CompletionKind::Type, 145, word.size() + 1);
        }
      }
      return;
    }
    if (dorisIndexPropertyGrammar() || olapOutputKey() || db2OrderGrammar()) return;
    if (!routineSite.damengParameterModes.empty() && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const auto next = nextCompletionToken();
      // Do not duplicate a mode already to the right of the caret, or
      // consume the following type, destination variable or a comment.
      if (next == tokens.end() || next->kind != TokenKind::Word ||
          (asciiUpper(next->value) != "IN" && asciiUpper(next->value) != "OUT")) {
        const auto end = result.replacement.end;
        const bool space = end >= source.size() || !std::isspace(static_cast<unsigned char>(source[end]));
        for (const auto &mode : routineSite.damengParameterModes)
          add(mode, mode + (space ? " " : ""), "DMSQL parameter mode", CompletionKind::Keyword, 145);
      }
    }
    if (options.language.extension == SqlExtension::Dameng &&
        nameSite.kind == NameCompletionKind::OracleDatabaseLink) {
      // DM links are single identifiers. Do not apply Oracle's domain
      // splitting, owner checks or case folding to a quoted DM link.
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!catalog || !qualifier.empty()) return;
      for (const auto &link : rankedObjects(names, CatalogObjectKind::DatabaseLink, CompletionKind::Keyword)) {
        if (!link.name.empty())
          add(link.name, spelling(link.name, quotedPrefix), link.detail, CompletionKind::Keyword, 148);
      }
      return;
    }
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym) &&
        (nameSite.oracleDatabaseLinkDdl || nameSite.kind == NameCompletionKind::OracleDatabaseLink)) {
      oracleDatabaseLinkChoices();
      return;
    }
    if (clickHouseSettingsGrammar()) return;
    if (isInterSystemsSql(dialect) && !before.empty() && wordAt(before, before.size() - 1, "SELECT") &&
        !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !wordAt(tokens, std::size_t(next - tokens.begin()), "%NOLOCK"))
        add("%NOLOCK", "%NOLOCK", "InterSystems SELECT modifier", CompletionKind::Keyword, 100);
    }
    if (compositeFieldSite) {
      expect = Expect::FixedKeywords;
      return;
    }
    // A dot after a T-SQL variable starts a member lookup. Only a table
    // alias can qualify its columns; unrelated FROM columns are not members.
    if (before.size() >= 2 && isSymbol(before.back(), ".") && sqlServerVariableAt(before.size() - 2)) {
      if (!sqlServerMethodGrammar()) expect = Expect::FixedKeywords;
      return;
    }
    if (!nameSite.oracleViewConstraintTarget.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!catalog || parameterPrefix || !qualifier.empty()) return;
      const auto view = catalog->findTable(names, nameSite.oracleViewConstraintTarget);
      if (!view || !view->oracleConstraints) return;
      ColumnBudget budget(*this);
      for (const auto &item : *view->oracleConstraints) {
        if (!budget.visit()) break;
        if (!item.name || !budget.accept(*item.name)) continue;
        add(*item.name, spelling(*item.name, quotedPrefix), "Oracle view constraint", CompletionKind::Alias, 150);
      }
      return;
    }
    if (nameSite.oracleViewAliases) {
      listColumns = std::move(*nameSite.oracleViewAliases);
      for (const auto &name : nameSite.oracleViewKeyColumns) assignedColumns.insert(key(name));
      columnListDetail = "Oracle view column";
      expect = Expect::ColumnList;
      punctuationCompletion = true;
      return;
    }
    if (!quotedPrefix && !parameterPrefix && qualifier.empty()) {
      if (nameSite.mysqlUnsignedOption)
        add("UNSIGNED", "UNSIGNED", "nonnegative numeric column", CompletionKind::Keyword, 152);
      if (nameSite.mysqlZerofillOption)
        add("ZEROFILL", "ZEROFILL", "zero-padded display, implies UNSIGNED", CompletionKind::Keyword, 135);
    }
    if (nameSite.duckDbInspectionSource && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      // Also let the normal Relation site supply catalog and script objects.
      for (auto word : {"SELECT", "FROM", "WITH"})
        grammarKeyword(word, "DuckDB inspection query", 115);
    }
    if (nameSite.columnVisibility && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      if (dialect != Dialect::MariaDB)
        add("VISIBLE", "VISIBLE", "include the column in wildcard projections", CompletionKind::Keyword, 150);
      add("INVISIBLE", "INVISIBLE", "require an explicit reference to the column", CompletionKind::Keyword, 150);
    }
    if (nameSite.trimDirection || nameSite.trimFrom || nameSite.trimOperand) {
      if (qualifier.empty() && !parameterPrefix && !quotedPrefix) {
        if (nameSite.trimDirection)
          for (const auto *direction : {"BOTH", "LEADING", "TRAILING"})
            add(direction, std::string(direction) + " ", "TRIM direction", CompletionKind::Keyword, 146);
        if (nameSite.trimFrom)
          add("FROM", "FROM ", "TRIM source expression", CompletionKind::Keyword, 145);
      }
      expect = nameSite.trimFrom && !nameSite.trimDirection ? Expect::FixedKeywords : Expect::Expression;
      return;
    }
    if (nameSite.postgresPublicationFilter && !parameterPrefix) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() ||
          (qualifier.size() == 1 && key(qualifier.front()) == key(nameSite.columnAlias))) {
        columnListTarget = std::move(nameSite.columnTable);
        targetColumns();
      }
      if (!quotedPrefix && (qualifier.empty() ||
          (qualifier.size() == 1 && key(qualifier.front()) == "pg_catalog"))) {
        if (qualifier.empty()) keywordChoices = {"TRUE", "FALSE", "NULL", "NOT", "CASE", "CAST"};
        const bool needsParentheses = !openingParenthesisFollows();
        for (const auto &builtin : builtinOperators({dialect, options.language.extension})) {
          stop();
          if (builtin.kind != RoutineKind::Scalar || builtin.volatility != FunctionVolatility::Immutable) continue;
          if (builtin.name == "DATE_BIN" && !options.language.postgresAtLeast(14)) continue;
          const auto name = canonicalIdentifier(dialect, builtin.name, false);
          add(name, needsParentheses ? name + "()" : name, "immutable PostgreSQL built-in",
              CompletionKind::Function, 120, name.size() + std::size_t(needsParentheses));
        }
      }
      return;
    }
    if (nameSite.postgresSubscribedPublications && !parameterPrefix && qualifier.empty()) {
      if (catalog) {
        const auto subscriptions = catalog->matchingObjects(names, CatalogObjectKind::Subscription, 1,
            [&](const auto &, const auto &, const auto &name, const auto &) {
              stop();
              return name == *nameSite.postgresSubscribedPublications;
            });
        for (const auto &subscription : subscriptions) {
          if (!subscription.postgresSubscriptionState || !subscription.postgresSubscriptionState->publications) continue;
          const auto &publications = *subscription.postgresSubscriptionState->publications;
          const auto wanted = fold(prefix);
          std::size_t accepted = 0;
          for (const auto &name : publications) {
            stop();
            const auto score = nameMatch(name, wanted, false);
            if (!score) continue;
            if (++accepted > options.maxCatalogEntries) {
              result.truncated = true;
              if (wanted.empty()) break;
              if (*score == 0) continue;
            }
            add(name, spelling(name, quotedPrefix), "publication in this subscription", CompletionKind::Keyword, 148);
          }
          break;
        }
      }
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.mySqlTablespace && !parameterPrefix && qualifier.empty()) {
      expect = Expect::CatalogObject;
      objectKind = CatalogObjectKind::Tablespace;
      return;
    }
    if (nameSite.sqlServerPartitionObject && !parameterPrefix && qualifier.empty()) {
      if (catalog) {
        const auto kind = *nameSite.sqlServerPartitionObject;
        const bool function = kind == CatalogObjectKind::PartitionFunction;
        const auto completion = function ? CompletionKind::Function : CompletionKind::TableGroup;
        for (const auto &entry : rankedObjects(names, kind, completion))
          add(entry.name, spelling(entry.name, quotedPrefix), function ? "partition function" : "partition scheme",
              completion, 145);
      }
      expect = Expect::FixedKeywords;
      return;
    }
    if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
        before.size() == 1 && qualifier.empty() && !quotedPrefix &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
      add("PARTITION FUNCTION", "PARTITION FUNCTION ", "SQL Server partition function", CompletionKind::Keyword, 140);
      add("PARTITION SCHEME", "PARTITION SCHEME ", "SQL Server partition scheme", CompletionKind::Keyword, 140);
    }
    if (nameSite.postgresReplicationObject && !parameterPrefix) {
      objects(*nameSite.postgresReplicationObject);
      if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(10) && before.size() == 1 && qualifier.empty() && !quotedPrefix &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
      add("PUBLICATION", "PUBLICATION ", "PostgreSQL replication publication", CompletionKind::Keyword, 145);
      add("SUBSCRIPTION", "SUBSCRIPTION ", "PostgreSQL replication subscription", CompletionKind::Keyword, 145);
    }
    if (nameSite.kind == NameCompletionKind::OceanBaseTableGroup) {
      objects(CatalogObjectKind::TableGroup);
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.postgresReindexTarget && !parameterPrefix) {
      using Target = PgReindexTarget;
      switch (*nameSite.postgresReindexTarget) {
      case Target::Index: objects(CatalogObjectKind::Index); break;
      case Target::Table:
        objects(CatalogObjectKind::Table);
        objects(CatalogObjectKind::MaterializedView);
        break;
      case Target::Schema: objects(CatalogObjectKind::Schema); break;
      case Target::Database:
      case Target::System:
        if (!names.database.empty() && qualifier.empty())
          add(names.database, spelling(names.database, quotedPrefix), "current PostgreSQL database", CompletionKind::Database, 145);
        break;
      }
      if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (postgresRoleGrammar()) return;
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None && qualifier.empty() && !parameterPrefix) {
      if (nameSite.mySqlReplication && !nameSite.expression) {
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (nameSite.mySqlAccountManagement) {
        if (nameSite.kind == NameCompletionKind::MySqlAccount && catalog) {
          const auto accountLabel = [](const auto &, const auto &host, const auto &user, const auto &) {
            return user + "@" + host;
          };
          for (const auto &account : rankedObjects(names, CatalogObjectKind::MySqlAccount,
                                                   CompletionKind::Keyword, accountLabel)) {
            add(account.name + "@" + account.schema,
                spelling(account.name, true) + "@" + spelling(account.schema, true),
                "MySQL account", CompletionKind::Keyword, 148);
          }
        }
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (before.size() == 1 && !quotedPrefix && (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") ||
          wordAt(before, 0, "DROP") || wordAt(before, 0, "RENAME"))) {
        add("USER", "USER ", "MySQL account", CompletionKind::Keyword, 145);
        if (options.language.mySqlAtLeast(8, 0, 11) && (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP")))
          add("ROLE", "ROLE ", "MySQL role", CompletionKind::Keyword, 145);
      }
      if (before.size() == 1 && !quotedPrefix && wordAt(before, 0, "SET"))
        add("PASSWORD", "PASSWORD ", "MySQL account password change", CompletionKind::Keyword, 145);
      if (before.size() == 1 && !quotedPrefix) {
        const bool modern = options.language.mySqlAtLeast(8, 0, 22);
        const bool legacy = !options.language.mySqlVersion || !options.language.mySqlAtLeast(8, 4);
        if (wordAt(before, 0, "START") || wordAt(before, 0, "STOP") || wordAt(before, 0, "RESET")) {
          if (modern) add("REPLICA", "REPLICA ", "MySQL replication channel", CompletionKind::Keyword, 145);
          if (legacy) add("SLAVE", "SLAVE ", "legacy MySQL replication channel", CompletionKind::Keyword, 130);
        }
        if (wordAt(before, 0, "RESET") && options.language.mySqlAtLeast(8, 2))
          add("BINARY LOGS AND GTIDS", "BINARY LOGS AND GTIDS", "reset MySQL binary logs and GTID history", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "CHANGE") && options.language.mySqlAtLeast(8, 0, 23))
          add("REPLICATION SOURCE TO", "REPLICATION SOURCE TO ", "configure a MySQL replica channel", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "CHANGE") && legacy)
          add("MASTER TO", "MASTER TO ", "legacy MySQL replication source", CompletionKind::Keyword, 130);
        if (wordAt(before, 0, "PURGE"))
          add("BINARY LOGS", "BINARY LOGS ", "purge MySQL binary logs up to a cutoff", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "FLUSH"))
          add("PRIVILEGES", "PRIVILEGES", "reload the MySQL privilege tables", CompletionKind::Keyword, 145);
      }
    }
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
        !quotedPrefix && qualifier.empty() && before.size() == 1 &&
        (wordAt(before, 0, "INSERT") || wordAt(before, 0, "REPLACE"))) {
      const auto ignored = options.language.mySqlAtLeast(5, 7);
      add("DELAYED", "DELAYED ", ignored ? "deprecated; ignored by current MySQL" : "legacy queued insert",
          CompletionKind::Keyword, 95);
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension)) {
      if (nameSite.kind == NameCompletionKind::PostgresEventTriggerFunction) {
        functions(Invocation::EventTriggerFunction);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (nameSite.postgresEventTrigger || nameSite.kind == NameCompletionKind::PostgresEventTrigger) {
        if (nameSite.kind == NameCompletionKind::PostgresEventTrigger && qualifier.empty() && catalog) {
          for (const auto &entry : rankedObjects(names, CatalogObjectKind::EventTrigger, CompletionKind::Trigger))
            add(entry.name, spelling(entry.name, quotedPrefix), entry.detail, CompletionKind::Trigger, 148);
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      const bool wrapper = nameSite.kind == NameCompletionKind::PostgresForeignWrapper;
      const bool server = nameSite.kind == NameCompletionKind::PostgresForeignServer;
      if (wrapper || server || nameSite.postgresForeignData) {
        if ((wrapper || server) && qualifier.empty() && catalog) {
          const auto kind = wrapper ? CatalogObjectKind::ForeignDataWrapper : CatalogObjectKind::ForeignServer;
          for (const auto &entry : rankedObjects(names, kind, CompletionKind::Keyword))
            add(entry.name, spelling(entry.name, quotedPrefix), entry.detail, CompletionKind::Keyword, 148);
        } else if (nameSite.kind == NameCompletionKind::Schema) {
          objects(CatalogObjectKind::Schema);
        } else if (nameSite.kind == NameCompletionKind::FunctionObject) {
          functions();
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty()) {
        const auto offer = [&](const char *entry) {
          add(entry, std::string(entry) + " ", "PostgreSQL foreign data", CompletionKind::Keyword, 145);
        };
        const bool administration = wordAt(before, 0, "CREATE") ||
            wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP");
        if (administration && before.size() == 1) {
          for (const auto *entry : {"FOREIGN DATA WRAPPER", "SERVER", "USER MAPPING", "FOREIGN TABLE"}) offer(entry);
          add("EVENT TRIGGER", "EVENT TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if ((administration && before.size() == 2 && wordAt(before, 1, "EVENT")) ||
                   (before.size() == 3 && wordAt(before, 0, "COMMENT") && wordAt(before, 1, "ON") && wordAt(before, 2, "EVENT"))) {
          add("TRIGGER", "TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if (before.size() == 2 && wordAt(before, 0, "COMMENT") && wordAt(before, 1, "ON")) {
          add("EVENT TRIGGER", "EVENT TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if (administration && before.size() == 2 && wordAt(before, 1, "FOREIGN")) {
          offer("DATA WRAPPER");
          offer("TABLE");
        } else if (administration && before.size() == 3 && wordAt(before, 1, "FOREIGN") && wordAt(before, 2, "DATA")) {
          offer("WRAPPER");
        } else if (administration && before.size() == 2 && wordAt(before, 1, "USER")) {
          offer("MAPPING");
        } else if (wordAt(before, 0, "IMPORT")) {
          if (before.size() == 1) offer("FOREIGN SCHEMA");
          else if (before.size() == 2 && wordAt(before, 1, "FOREIGN")) offer("SCHEMA");
        }
      }
    }
    if (nameSite.postgresPeriodAvailable && !quotedPrefix)
      add("PERIOD", "PERIOD ", "PostgreSQL temporal foreign-key column", CompletionKind::Keyword, 150);
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None) {
      if (!quotedPrefix && qualifier.empty() &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
        std::size_t linkType = 1;
        if (!wordAt(before, 0, "DROP") && wordAt(before, linkType, "SHARED")) ++linkType;
        if (wordAt(before, linkType, "PUBLIC")) ++linkType;
        if (before.size() == linkType) {
          const auto offer = [&](const char *entry) {
            add(entry, std::string(entry) + " ", "Oracle database link", CompletionKind::Keyword, 146);
          };
          offer("DATABASE LINK");
          if (before.size() == 1 || wordAt(before, before.size() - 1, "SHARED")) offer("PUBLIC DATABASE LINK");
          if (before.size() == 1 && !wordAt(before, 0, "DROP")) offer("SHARED DATABASE LINK");
        } else if (before.size() == linkType + 1 && wordAt(before, linkType, "DATABASE")) {
          add("LINK", "LINK ", "Oracle database link", CompletionKind::Keyword, 146);
        }
      }
      // IF EXISTS is optional before a reference. It must not consume the
      // object slot. After IF, the parser still requires EXISTS alone.
      if (nameSite.keywords.size() == 1 && nameSite.keywords.front() == "IF EXISTS" &&
          (nameSite.kind == NameCompletionKind::Table || nameSite.kind == NameCompletionKind::View ||
           nameSite.kind == NameCompletionKind::FunctionObject || nameSite.kind == NameCompletionKind::ProcedureObject ||
           nameSite.kind == NameCompletionKind::Sequence)) {
        if (!quotedPrefix && qualifier.empty() && !parameterPrefix)
          grammarKeyword(nameSite.keywords.front(), "Oracle existence guard", 150);
        nameSite.keywords.clear();
      }
      if (nameSite.kind == NameCompletionKind::OracleIndexName) {
        objects(CatalogObjectKind::Index);
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() && wordAt(before, 0, "CREATE")) {
        if (before.size() == 1)
          add("BITMAP INDEX", "BITMAP INDEX ", "Oracle bitmap index", CompletionKind::Keyword, 145);
        else if (before.size() == 2 && wordAt(before, 1, "BITMAP"))
          add("INDEX", "INDEX ", "Oracle bitmap index", CompletionKind::Keyword, 145);
      }
      if (!quotedPrefix && qualifier.empty() && before.size() == 1 &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP") || wordAt(before, 0, "ALTER")))
        add("TABLESPACE", "TABLESPACE ", "Oracle tablespace", CompletionKind::Keyword, 145);
    }
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym)) {
      if (nameSite.kind == NameCompletionKind::OracleSynonym || nameSite.kind == NameCompletionKind::OracleSynonymTarget) {
        if (nameSite.kind == NameCompletionKind::OracleSynonym) {
          objects(CatalogObjectKind::Synonym);
        } else {
          for (const auto kind : {CatalogObjectKind::Table, CatalogObjectKind::View, CatalogObjectKind::MaterializedView,
                                  CatalogObjectKind::Sequence, CatalogObjectKind::Function, CatalogObjectKind::Procedure,
                                  CatalogObjectKind::Package, CatalogObjectKind::Type, CatalogObjectKind::Synonym})
            objects(kind);
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP") ||
           (options.language.extension == SqlExtension::None && wordAt(before, 0, "ALTER"))) &&
          (before.size() == 1 || (before.size() == 2 && wordAt(before, 1, "PUBLIC")) ||
           (wordAt(before, 0, "CREATE") && wordAt(before, 1, "OR") && wordAt(before, 2, "REPLACE") &&
            (before.size() == 3 || (before.size() == 4 && wordAt(before, 3, "PUBLIC")))))) {
        add("SYNONYM", "SYNONYM ", "Oracle synonym", CompletionKind::Keyword, 145);
        if (!wordAt(before, before.size() - 1, "PUBLIC"))
          add("PUBLIC SYNONYM", "PUBLIC SYNONYM ", "Oracle public synonym", CompletionKind::Keyword, 145);
      }
    }
    if (mysql(dialect) && qualifier.empty() && !quotedPrefix && wordAt(before, 0, "SET")) {
      if (prefix.rfind("@", 0) == 0 && (before.size() == 1 ||
          (mySqlSessionVariableSite() && mySqlSetAtCursor()))) {
        expect = Expect::ScalarVariable;
        punctuationCompletion = true;
        return;
      }
      const bool afterScope = before.size() == 2 &&
          (wordAt(before, 1, "SESSION") || wordAt(before, 1, "GLOBAL") || wordAt(before, 1, "LOCAL") ||
           wordAt(before, 1, "PERSIST") || wordAt(before, 1, "PERSIST_ONLY"));
      if (!parameterPrefix && (before.size() == 1 || afterScope)) {
        for (const std::string name : {"sql_mode", "autocommit", "time_zone", "transaction_isolation", "optimizer_switch"})
          add(name, name + " = ", "MySQL system variable", CompletionKind::Variable, 145);
        if (!afterScope) {
          for (const std::string scope : {"SESSION", "GLOBAL", "LOCAL"})
            add(scope, scope + " ", "MySQL setting scope", CompletionKind::Keyword, 145);
          if (dialect == Dialect::MySQL && options.language.mySqlAtLeast(8, 0, 11))
            for (const std::string scope : {"PERSIST", "PERSIST_ONLY"})
              add(scope, scope + " ", "MySQL persistent setting scope", CompletionKind::Keyword, 145);
        }
      }
    }
    if (nameSite.mySqlExplainDatabase) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      objects(CatalogObjectKind::Database);
      return;
    }
    if (nameSite.h2TypedTableName) {
      expect = Expect::FixedKeywords;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("Typed column", "column_name INTEGER = ARRAY[]", "H2 table column declaration",
            CompletionKind::Snippet, 142, 0);
      return;
    }
    if (nameSite.h2TypedTableValue) {
      rowSourceArgument = true;
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        add("ARRAY", "ARRAY[]", "values for this H2 table column", CompletionKind::Keyword, 150, 6);
        add("ROW", "ROW()", "values for this H2 table column", CompletionKind::Keyword, 145, 4);
        keywordChoices = {"NULL"};
      }
      functions();
      variables();
      return;
    }
    if (dialect == Dialect::H2 && before.size() == 1 && wordAt(before, 0, "CALL") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const bool opened = openingParenthesisFollows();
      for (const std::string name : {"TABLE", "TABLE_DISTINCT"})
        add(name, name + (opened ? "" : "()"), "H2 typed table",
            CompletionKind::Function, 135, name.size() + (opened ? 0 : 1));
    }
    if (nameSite.mySqlJsonArrowPath) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 155, 2);
      return;
    }
    if (dialect == Dialect::Oracle && before.size() == 1 && wordAt(before, 0, "SET") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("TRANSACTION", "TRANSACTION ", "configure the current transaction", CompletionKind::Keyword, 148);
      if (options.language.extension == SqlExtension::Dameng) {
        add("IDENTITY_INSERT", "IDENTITY_INSERT ", "configure explicit identity values", CompletionKind::Keyword, 149);
        expect = Expect::FixedKeywords;
        return;
      }
    }
    if (dialect == Dialect::Oracle && before.size() == 1 && wordAt(before, 0, "ALTER") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("SESSION SET", "SESSION SET ", "configure the current session", CompletionKind::Keyword, 148);
      if (options.language.extension == SqlExtension::None)
        for (const std::string kind : {"FUNCTION", "PROCEDURE", "PACKAGE"})
          add(kind, kind + " ", "alter a PL/SQL object", CompletionKind::Keyword, 148);
    }
    if (dialect == Dialect::Db2 && wordAt(before, 0, "SET") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix && (before.size() == 1 ||
          (before.size() == 2 && wordAt(before, 1, "CURRENT")))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices = before.size() == 1 ? std::vector<std::string>{"SCHEMA", "CURRENT SCHEMA", "ISOLATION",
          "CURRENT ISOLATION", "PATH", "CURRENT PATH", "CURRENT_PATH", "LOCK TIMEOUT", "CURRENT LOCK TIMEOUT"}
          : std::vector<std::string>{"SCHEMA", "SQLID", "ISOLATION", "PATH", "LOCK TIMEOUT"};
      return;
    }
    if (dialect == Dialect::Db2 && wordAt(before, 0, "SET") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix &&
        ((before.size() == 2 && wordAt(before, 1, "LOCK")) ||
         (before.size() == 3 && wordAt(before, 1, "CURRENT") && wordAt(before, 2, "LOCK")))) {
      expect = Expect::FixedKeywords;
      keywordChoices = {"TIMEOUT"};
      return;
    }
    if (nameSite.db2PathValue) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (catalog) objects(CatalogObjectKind::Schema);
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        qualifier.empty() && !parameterPrefix && !before.empty() &&
        (wordAt(before, 0, "SET") || wordAt(before, 0, "RESET") || wordAt(before, 0, "SHOW"))) {
      if (nameSite.postgresSearchPathSchema) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        objects(CatalogObjectKind::Schema);
        if (!quotedPrefix && (isSymbol(before.back(), "=") || wordAt(before, before.size() - 1, "TO"))) {
          keywordChoices = {"DEFAULT"};
          if (options.language.postgresAtLeast(19)) keywordChoices.emplace_back("NULL");
        }
        return;
      }
      const bool set = wordAt(before, 0, "SET");
      const bool show = wordAt(before, 0, "SHOW");
      if (before.size() == 1 || (set && before.size() == 2 &&
          (wordAt(before, 1, "LOCAL") || wordAt(before, 1, "SESSION")))) {
        postgresParameters(set);
        if (set) {
          for (const std::string clause : {"SCHEMA", "ROLE", "NAMES", "SESSION AUTHORIZATION"})
            add(clause, clause + " ", "PostgreSQL session setting", CompletionKind::Keyword, 142);
          if (before.size() == 1)
            for (const std::string scope : {"LOCAL", "SESSION"})
              add(scope, scope + " ", "PostgreSQL parameter scope", CompletionKind::Keyword, 142);
        } else {
          add("ALL", "ALL", "all PostgreSQL run-time parameters", CompletionKind::Keyword, 142);
          if (show)
            for (const std::string parameter : {"server_encoding", "server_version"})
              add(parameter, parameter, "PostgreSQL server information", CompletionKind::Keyword, 142);
        }
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
    }
    if (nameSite.db2SchemaValue) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (catalog) objects(CatalogObjectKind::Schema);
        if (!quotedPrefix) keywordChoices = {"USER", "SESSION_USER", "CURRENT_USER", "SYSTEM_USER"};
      }
      return;
    }
    if (nameSite.oracleSessionSchema || nameSite.oracleSessionKeywords) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (nameSite.oracleSessionSchema) objects(CatalogObjectKind::Schema);
        else if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (nameSite.oracleDomainIndexType) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!parameterPrefix && (qualifier.empty() || (qualifier.size() == 1 && asciiUpper(qualifier.front()) == "CTXSYS"))) {
        for (const std::string type : {"CONTEXT", "CTXCAT", "CTXRULE"}) {
          const auto candidate = qualifier.empty() ? "CTXSYS." + type : type;
          add(candidate, candidate, "Oracle Text index type", CompletionKind::Type, 145);
        }
      }
      return;
    }
    if (nameSite.privilegeCatalogObject) {
      expect = Expect::CatalogObject;
      objectKind = *nameSite.privilegeCatalogObject;
      return;
    }
    if (nameSite.oracleTransactionOptions || nameSite.oracleTransactionName ||
        nameSite.cockroachTransactionOptions) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        if (nameSite.oracleTransactionName && prefix.empty())
          add("''", "''", "transaction name", CompletionKind::Keyword, 145, 1);
        else keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (nameSite.windowModifiers) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return;
    }
    if (nameSite.mySqlJsonArgument != MySqlJsonArgument::Value && prefix.empty() && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix) {
      using Role = MySqlJsonArgument;
      const auto role = nameSite.mySqlJsonArgument;
      if (role == Role::Mode) {
        add("'one'", "'one'", "one matching path", CompletionKind::Keyword, 152);
        add("'all'", "'all'", "all matching paths", CompletionKind::Keyword, 151);
      } else if (role == Role::Key) {
        if (options.snippets) add("'key'", "'key'", "JSON member name", CompletionKind::Snippet, 150, 1, 3);
      } else if (role != Role::Document) {
        if (role == Role::Path || role == Role::SinglePath)
          add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 152, 2);
        if (options.snippets) {
          if (role != Role::InsertPath)
            add("'$.field'", "'$.field'", "JSON object member path", CompletionKind::Snippet, 151, 3, 5);
          add("'$[0]'", "'$[0]'", "JSON array element path", CompletionKind::Snippet, 150, 3, 1);
        }
      }
    }
    if (nameSite.sqlServerJsonPath && prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 152, 2);
      if (options.snippets) {
        add("'$.field'", "'$.field'", "JSON object member path", CompletionKind::Snippet, 151, 3, 5);
        add("'$[0]'", "'$[0]'", "JSON array element path", CompletionKind::Snippet, 150, 3, 1);
      }
    }
    if (nameSite.sqlServerJsonSearchMode && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("0", "0", "JSON_CONTAINS · equality", CompletionKind::Keyword, 152);
      add("1", "1", "JSON_CONTAINS · LIKE", CompletionKind::Keyword, 151);
    }
    if (nameSite.sqlServerJsonReturnType) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        for (const auto *type : sqlServerJsonValueTypes)
          add(type, type, "JSON_VALUE RETURNING", CompletionKind::Type, 145);
      return;
    }
    if (nameSite.sqlServerJsonKeywords) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return;
    }
    if (nameSite.sqliteJsonRoot && prefix.empty())
      add("'$'", "'$'", "SQLite JSON root path", CompletionKind::Keyword, 110);
    if (nameSite.duckDbLambdaArgument && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const bool reduce = *nameSite.duckDbLambdaArgument == DuckDbLambdaFunction::Reduce;
      const std::string parameters = reduce ? "lambda acc, x: " : "lambda x: ";
      add("LAMBDA", parameters, "DuckDB list callback", CompletionKind::Snippet, 180, 7, reduce ? 3 : 1);
    }
    if (nameSite.cockroachShardColumns) {
      expect = Expect::ColumnList;
      listColumns = std::move(*nameSite.cockroachShardColumns);
      columnListDetail = "next column of the hash-sharded index key";
      return;
    }
    if (nameSite.sqlServerLocalIndexColumns) {
      expect = Expect::ColumnList;
      listColumns = std::move(*nameSite.sqlServerLocalIndexColumns);
      columnListDetail = "column declared in this table type or variable";
      return;
    }
    if (nameSite.oracleIteratorRecord && !qualifier.empty() && !parameterPrefix) {
      expect = Expect::FixedKeywords;
      ColumnBudget budget(*this);
      for (const auto &column : nameSite.oracleIteratorRecord->columns) {
        if (!budget.visit()) break;
        if (!budget.accept(column.name)) continue;
        add(column.name, spelling(column.name, quotedPrefix), "PL/SQL iterator record field", CompletionKind::Column, 185);
      }
      return;
    }
    if (nameSite.oracleIteratorCursors && !parameterPrefix) {
      ColumnBudget budget(*this);
      for (const auto &cursor : *nameSite.oracleIteratorCursors) {
        stop();
        if ((cursor.weak && !nameSite.oracleIteratorAllowsWeakCursor) ||
            (cursor.cursor && !nameSite.oracleIteratorAllowsNamedCursor) ||
            cursor.name.size() != qualifier.size() + 1 ||
            !std::equal(qualifier.begin(), qualifier.end(), cursor.name.begin())) continue;
        if (!budget.visit()) break;
        const auto &name = cursor.name.back();
        if (!budget.accept(name)) continue;
        add(name, spelling(name, quotedPrefix), cursor.variable ? "PL/SQL REF CURSOR" : "PL/SQL cursor",
            CompletionKind::Cursor, 184);
      }
    }
    if (qualifier.empty() && !parameterPrefix)
      for (const auto &name : nameSite.oracleIteratorCursorParameters) {
        stop();
        auto insertion = spelling(name, quotedPrefix);
        if (!nameSite.oracleIteratorCursorAssociationPresent) insertion += " => ";
        add(name, insertion, "PL/SQL cursor parameter", CompletionKind::RoutineParameter, 186);
      }
    if (!nameSite.oracleIteratorLocals.empty() && qualifier.empty() && !parameterPrefix) {
      punctuationCompletion = true;
      for (const auto &name : nameSite.oracleIteratorLocals)
        add(name, spelling(name, quotedPrefix), "PL/SQL iterator variable", CompletionKind::Variable, 185);
    }
    if (!nameSite.lambdaLocals.empty()) {
      punctuationCompletion = true;
      if (nameSite.duckDbColumnLambdaBody) {
        expect = Expect::FixedKeywords;
        if (qualifier.empty() && !quotedPrefix && !parameterPrefix) functions();
      }
      if (qualifier.empty() && !parameterPrefix)
        for (const auto &name : nameSite.lambdaLocals)
          add(name, spelling(name, quotedPrefix), options.language.extension == SqlExtension::ClickHouse
              ? "ClickHouse lambda parameter" : "DuckDB lambda parameter", CompletionKind::Variable, 185);
      return;
    }
    if (nameSite.mySqlSelectIntoTarget) {
      expect = Expect::VariableTarget;
      if (!before.empty() && wordAt(before, before.size() - 1, "INTO") && !quotedPrefix && !parameterPrefix)
        keywordChoices = {"OUTFILE", "DUMPFILE"};
      return;
    }
    if (nameSite.postgresPageWords) {
      punctuationCompletion = true;
      expect = Expect::FixedKeywords;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = *nameSite.postgresPageWords;
      if (nameSite.postgresPaginationValue) {
        postgresPageExpression = true;
        columns();
        variables();
        functions();
      }
      return;
    }
    if (mySqlLoadGrammar() || mySqlFileOutputGrammar() || postgresNotificationGrammar() || sqlServerSetGrammar() || tiDbAdvisorGrammar() || tiDbExplainGrammar() || tiDbSnapshotGrammar() || oracleFlashbackGrammar() || oraclePaginationGrammar() || mySqlJsonValueGrammar() ||
        mySqlJsonMembershipGrammar() || mySqlFullTextGrammar() || postgresJsonPredicateGrammar() ||
        postgresJsonGrammar() || sqlServerMethodGrammar() || sqlServerFullTextGrammar()) return;
    if (dialect == Dialect::SQLServer && before.size() == 1 &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "UPDATE") || wordAt(before, 0, "DROP")) &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("STATISTICS", "STATISTICS", "SQL Server optimizer statistics", CompletionKind::Keyword, 150);
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(10) && before.size() == 1 &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP")) &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("STATISTICS", "STATISTICS", "PostgreSQL extended statistics", CompletionKind::Keyword, 145);
    if (nameSite.collationName) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (parameterPrefix) return;
      const auto offer = [&](std::initializer_list<const char *> names) {
        for (const auto *name : names)
          add(name, dialect == Dialect::PostgreSQL ? quote(name) :
                    dialect == Dialect::SQLServer ? name : spelling(name, quotedPrefix),
              "collation", CompletionKind::Keyword, 145);
      };
      if (dialect == Dialect::PostgreSQL) {
        if (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == "pg_catalog"))
          offer({"C", "POSIX", "default"});
      } else if (qualifier.empty()) {
        if (dialect == Dialect::SQLite) offer({"BINARY", "NOCASE", "RTRIM"});
        else if (mysql(dialect)) offer({"utf8mb4_bin", "utf8mb4_general_ci", "utf8mb4_unicode_ci"});
        else if (dialect == Dialect::SQLServer && !quotedPrefix) offer({"database_default"});
      }
      return;
    }
    if (!nameSite.postgresIndexChoices.empty() && !parameterPrefix && !quotedPrefix && qualifier.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      for (const auto &choice : nameSite.postgresIndexChoices)
        add(choice, choice, options.language.extension == SqlExtension::CockroachDb ? "CockroachDB index" :
            choice == "hnsw" || choice == "ivfflat" ? "pgvector index method" :
            "PostgreSQL index", CompletionKind::Keyword, 148);
      return;
    }
    if (nameSite.collationSuffix && !parameterPrefix && !quotedPrefix && qualifier.empty())
      add("COLLATE", "COLLATE ", "select a comparison or sorting collation", CompletionKind::Keyword, 108);
    if (!nameSite.oracleBulkAttributeMembers.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix) keywordChoices = std::move(nameSite.oracleBulkAttributeMembers);
      return;
    }
    if (nameSite.oracleCursorForAttribute) {
      const auto &owner = *nameSite.oracleCursorForAttribute;
      bool visible = owner == "SQL";
      for (auto scope = visibleRoutineScope(); scope && !visible; scope = routine.ast.scopes[scope].parent) {
        bool shadowed = false;
        for (auto id : routine.ast.scopes[scope].symbols) {
          stop();
          const auto &symbol = routine.ast.symbols[id];
          if (symbol.name == owner && routineSymbolVisible(symbol, cursor)) {
            visible = oracleRefcursor(symbol);
            shadowed = true;
            break;
          }
        }
        if (shadowed) break;
        for (auto id : routine.ast.scopes[scope].cursors) {
          stop();
          const auto &cursor = routine.ast.cursors[id];
          if (cursor.name == owner && cursor.origin.end <= result.replacement.begin) {
            visible = true;
            break;
          }
        }
      }
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (visible)
        for (auto name : oracleCursorAttributes) keywordChoices.emplace_back(name);
      if (owner == "SQL" && options.language.extension == SqlExtension::None) {
        add("BULK_ROWCOUNT", "BULK_ROWCOUNT()", "rows affected by one FORALL iteration",
            CompletionKind::Keyword, 155, std::string_view("BULK_ROWCOUNT(").size());
        add("BULK_EXCEPTIONS", "BULK_EXCEPTIONS", "errors from the most recent FORALL",
            CompletionKind::Keyword, 155);
      }
      return;
    }
    if (caseGrammar() || anchoredDeclarationGrammar()) return;
    if (routineSite.oracleForallCollection) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return;
    }
    if (oracleCollectionIndexSite || routineSite.oracleForallBoundStart) {
      expect = Expect::Expression;
      expressionSlot = punctuationCompletion = true;
      if (routineSite.oracleForallBoundStart && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        add("INDICES OF", "INDICES OF ", "iterate over populated indices", CompletionKind::Keyword, 150);
        add("VALUES OF", "VALUES OF ", "use a collection of indices", CompletionKind::Keyword, 150);
      }
      return;
    }
    if (routineSite.oracleIterationRefCursor)
      cursorNames(true, false, !*routineSite.oracleIterationRefCursor, !routineSite.oracleCollectionIterationCursor);
    else if (routineSite.oracleCursorForStart || routineSite.postgresCursorForStart)
      cursorNames();
    if (routineSite.oracleIterationControlStart && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const bool reversed = !before.empty() && wordAt(before, before.size() - 1, "REVERSE");
      if (*routineSite.oracleIterationControlStart) {
        expect = Expect::FixedKeywords;
        keywordChoices = reversed ? std::vector<std::string>{"PAIRS OF"} :
                                    std::vector<std::string>{"PAIRS OF", "REVERSE PAIRS OF"};
        return;
      }
      expect = Expect::Expression;
      if (!reversed) {
        if (!routineSite.oracleCursorForStart && !routineSite.oracleIterationRefCursor) cursorNames(false);
        add("REPEAT", "REPEAT", "re-evaluate an iteration expression", CompletionKind::Keyword, 150);
        add("REVERSE", "REVERSE", "reverse an iteration range or collection", CompletionKind::Keyword, 150);
      }
      add("VALUES OF", "VALUES OF", "iterate over collection values", CompletionKind::Keyword, 150);
      add("INDICES OF", "INDICES OF", "iterate over collection indices", CompletionKind::Keyword, 150);
      return;
    }
    if (routineSite.cursorOpenQueryStart) {
      expect = Expect::QueryStart;
      if (dialect == Dialect::PostgreSQL)
        add("EXECUTE", "EXECUTE", "dynamic cursor query", CompletionKind::Keyword, 150);
      if (dialect == Dialect::Oracle) {
        if (!routineSite.oracleCursorOpenStatic) expect = Expect::Expression;
        add("SELECT", "SELECT", "static cursor query", CompletionKind::Keyword, 150);
        add("WITH", "WITH", "static cursor query", CompletionKind::Keyword, 150);
      }
      return;
    }
    for (const auto &name : routineSite.cursorArguments)
      add(name, spelling(name, quotedPrefix) + (routineSite.cursorAssociationPresent ? "" : " => "),
          "cursor parameter", CompletionKind::RoutineParameter, 152);
    if (routineSite.queryForStart && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      expect = Expect::Expression;
      for (auto word : {"SELECT", "WITH"})
        add(word, word, "query loop source", CompletionKind::Keyword, 150);
      if (routineSite.oracleDynamicIteratorStart)
        add("EXECUTE IMMEDIATE", "EXECUTE IMMEDIATE ", "dynamic query loop source", CompletionKind::Keyword, 150);
      if (dialect == Dialect::PostgreSQL)
        for (auto word : {"TABLE", "VALUES", "EXECUTE"})
          add(word, word, "query loop source", CompletionKind::Keyword, 150);
      return;
    }
    if (routineSite.returnQueryStart) {
      if (dialect == Dialect::SQLServer) keywordChoices = {"SELECT", "WITH"};
      else keywordChoices = {"SELECT", "WITH", "VALUES", "TABLE", "EXECUTE"};
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.routineIdentity) {
      expect = Expect::Type;
      punctuationCompletion = true;
      if (catalog && qualifier.empty()) {
        const auto &site = *nameSite.routineIdentity;
        const auto offer = [&](bool procedure) {
          for (const auto &routine : catalog->findRoutines(names, site.name, procedure)) {
            stop();
            if (!routine.parameters || site.index >= routine.parameters->size()) continue;
            const auto &parameter = (*routine.parameters)[site.index];
            if (site.outputOnly != parameter.outputOnly || parameter.typeName.empty() ||
                !nameMatch(parameter.typeName, fold(prefix), false).has_value())
              continue;
            if (catalogTypeFromText(dialect, parameter.typeName))
              add(parameter.typeName, parameter.typeName, "routine overload · " + routine.name,
                  CompletionKind::Type, 150);
          }
        };
        if (site.object != ObjectKind::Procedure) offer(false);
        if (site.object != ObjectKind::Function) offer(true);
      }
      return;
    }
    if (loadableFunctionGrammar() || executeModuleGrammar()) return;
    if (nameSite.sqlServerOutputIntoColumn) {
      sqlServerLocalWriteTarget = nameSite.sqlServerOutputIntoLocal;
      expect = Expect::WriteColumn;
      columnListTarget = nameSite.columnTable;
      if (cursorQuery && cursorQuery->outputInto)
        for (const auto &column : cursorQuery->outputInto->columns) {
          stop();
          assignedColumns.insert(key(column));
        }
      return;
    }
    if (nameSite.sqlServerTableVariable) {
      expect = Expect::Relation;
      return;
    }
    if (nameSite.sqlServerCursorDestination || nameSite.sqlServerWriteVariable) {
      expect = Expect::VariableTarget;
      return;
    }
    if (nameSite.sqlServerCursorUpdateColumns) {
      expect = Expect::CursorUpdateColumn;
      return;
    }
    if (nameSite.cursorName) {
      expect = Expect::FixedKeywords;
      keywordChoices = std::move(nameSite.keywords);
      if (dialect == Dialect::Oracle || dialect == Dialect::Firebird)
        cursorNames(false, dialect == Dialect::Firebird);
      if ((dialect == Dialect::SQLServer && !nameSite.sqlServerGlobalCursor) ||
          dialect == Dialect::PostgreSQL)
        variables(true);
      if (dialect == Dialect::SQLServer && qualifier.empty() && !parameterPrefix)
        for (const auto &[name, global] : routineSite.sqlServerDeclaredCursors) {
          stop();
          if (!nameSite.sqlServerGlobalCursor || global)
            add(name, spelling(name, quotedPrefix), "cursor declared in this routine",
                CompletionKind::Cursor, 148);
        }
      if (dialect == Dialect::SQLServer && declarations && qualifier.empty()) {
        const auto cursors = rankedNames(CompletionKind::Cursor, [&](std::size_t count, const auto &matches) {
          return declarations->sqlServerCursorNames(nameSite.sqlServerGlobalCursor, count, [&](const auto &name) {
            return (!parameterPrefix || (!name.empty() && name.front() == '@')) && matches(name);
          });
        });
        for (const auto &name : cursors) {
          stop();
          const bool variable = !name.empty() && name.front() == '@';
          add(name, variable ? name : spelling(name, quotedPrefix), "cursor declared in this script",
              CompletionKind::Cursor, 148);
        }
      }
      if (declarations && dialect == Dialect::PostgreSQL && qualifier.empty() && !parameterPrefix) {
        const auto keyword = [&](const std::string &name) {
          static const std::set<std::string> reserved = {
              "all", "from", "in", "next", "prior", "first", "last", "absolute", "relative",
              "forward", "backward"};
          return reserved.count(name);
        };
        const auto cursors = rankedNames(CompletionKind::Cursor, [&](std::size_t count, const auto &matches) {
          return declarations->cursorNames(count, matches);
        });
        for (const auto &name : cursors) {
          stop();
          add(name, spelling(name, quotedPrefix || keyword(name)), "cursor declared in this script", CompletionKind::Cursor, 145);
        }
      }
      return;
    }
    if (nameSite.preparedName) {
      expect = Expect::FixedKeywords;
      keywordChoices = std::move(nameSite.keywords);
      if (declarations && qualifier.empty() && !parameterPrefix) {
        const auto prepared = rankedNames(CompletionKind::PreparedStatement, [&](std::size_t count, const auto &matches) {
          return declarations->preparedNames(count, matches);
        });
        for (const auto &name : prepared) {
          stop();
          add(name, spelling(name, quotedPrefix), "prepared in this SQL script", CompletionKind::PreparedStatement, 145);
        }
      }
      return;
    }
    if (nameSite.typeName) {
      expect = Expect::Type;
      punctuationCompletion = true;
      return;
    }
    if (mysqlHandlerGrammar()) return;
    if (nameSite.kind == NameCompletionKind::SqlServerDropStatisticsName) {
      if (catalog && !qualifier.empty() && catalog->findTable(names, qualifier)) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        sqlServerStatisticsNames(qualifier);
      } else {
        expect = Expect::Relation;
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::SqlServerAlterIndexName ||
        nameSite.kind == NameCompletionKind::SqlServerStatisticsName) {
      const bool statistics = nameSite.kind == NameCompletionKind::SqlServerStatisticsName;
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (!quotedPrefix) {
          if (statistics) keywordChoices = std::move(nameSite.keywords);
          else keywordChoices.emplace_back("ALL");
        }
        if (catalog) {
          const auto description = [&](const std::string &owner) {
            return owner + (catalog->current() ? "" : " · cached");
          };
          if (!nameSite.columnTable.empty()) {
            if (statistics) sqlServerStatisticsNames(nameSite.columnTable);
            for (const auto &index : rankedTableObjects(nameSite.columnTable, CatalogObjectKind::Index)) {
              stop();
              add(index, spelling(index, quotedPrefix), description(nameSite.columnTable.back()),
                  CompletionKind::Index, 148);
            }
          } else if (!statistics) {
            const auto inDatabase = [&](const auto &db, const auto &, const auto &name,
                                        const auto &) -> std::optional<std::string> {
              if (!db.empty() && key(db) != key(names.database)) return {};
              return name;
            };
            for (const auto &index : rankedObjects(names, CatalogObjectKind::Index, CompletionKind::Index, inDatabase))
              add(index.name, spelling(index.name, quotedPrefix), description(index.parent),
                  CompletionKind::Index, 140);
          }
        }
      }
      return;
    }
    if (nameSite.partitionKeyColumns) {
      expect = Expect::ColumnList;
      listColumns = *nameSite.partitionKeyColumns;
      columnListDetail = "partition key column declared in this table";
      return;
    }
    if (!nameSite.postgresTypeAttributeTarget.empty()) {
      expect = Expect::ColumnList;
      columnListDetail = "composite type attribute";
      if (catalog && qualifier.empty())
        if (const auto type = catalog->findPostgresType(names, nameSite.postgresTypeAttributeTarget);
            type && type->postgresType && type->postgresType->composite)
          for (const auto &column : type->postgresType->composite->columns)
            listColumns.push_back(column.name);
      return;
    }
    if (nameSite.kind == NameCompletionKind::PostgresTableIndexName) {
      expect = Expect::FixedKeywords;
      if (qualifier.empty() && !parameterPrefix) {
        addTableIndexCompletions(nameSite.columnTable, {}, nameSite.cockroachExcludedIndexes);
        if (nameSite.cockroachIndexShorthand && options.snippets && !quotedPrefix &&
            prefix.empty() && result.replacement.begin == result.replacement.end) {
          const std::string flags = "{FORCE_INDEX=}";
          add(flags, flags, "指定扫描索引", CompletionKind::Snippet, 139, flags.size() - 1);
          add("{NO_FULL_SCAN}", "{NO_FULL_SCAN}", "禁止全表扫描", CompletionKind::Snippet, 138);
        }
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::PostgresTableTriggerName) {
      expect = Expect::FixedKeywords;
      if (!qualifier.empty() || parameterPrefix || nameSite.columnTable.empty()) return;
      if (!quotedPrefix) keywordChoices = nameSite.keywords;
      if (!catalog) return;
      const auto &table = nameSite.columnTable;
      const auto owner = catalog->findTable(names, table);
      const auto tableSchema = owner ? owner->schema : (table.size() >= 2 ? table[table.size() - 2] : names.schema);
      const auto onTable = [&](const auto &, const auto &schema, const auto &name,
                               const auto &parent) -> std::optional<std::string> {
        if (key(parent) != key(table.back()) || (!tableSchema.empty() && key(schema) != key(tableSchema))) return {};
        return name;
      };
      for (const auto &entry : rankedObjects(names, CatalogObjectKind::Trigger, CompletionKind::Trigger, onTable))
        add(entry.name, spelling(entry.name, quotedPrefix), "trigger on " + table.back(), CompletionKind::Trigger, 148);
      return;
    }
    if (nameSite.kind == NameCompletionKind::MySqlAlterIndexName) {
      expect = Expect::FixedKeywords;
      if (!parameterPrefix && qualifier.empty()) {
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        if (catalog && !nameSite.columnTable.empty()) {
          const auto eligible = [&](const std::string &index) {
            return isOlapExtension(options.language.extension) || asciiUpper(index) != "PRIMARY";
          };
          for (const auto &index : rankedTableObjects(nameSite.columnTable, CatalogObjectKind::Index, eligible)) {
            stop();
            add(index, spelling(index, quotedPrefix || asciiUpper(index) == "PRIMARY"),
                nameSite.columnTable.back(), CompletionKind::Index, 148);
          }
        }
      }
      return;
    }
    if (nameSite.ttlColumns) {
      if (!qualifier.empty() || parameterPrefix) {
        expect = Expect::FixedKeywords;
      } else if (wordAt(before, 0, "CREATE")) {
        expect = Expect::ColumnList;
        listColumns = *nameSite.ttlColumns;
        columnListDetail = dialect == Dialect::TiDB ? "TiDB TTL date column" : "Spanner TTL timestamp column";
      } else {
        expect = Expect::WriteColumn;
        columnListTarget = nameSite.columnTable;
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::MySqlIndexColumn) {
      expect = Expect::ColumnList;
      indexExpressionList = nameSite.mysqlIndexExpression;
      if (!qualifier.empty()) {
        if (!indexExpressionList || qualifier.size() > nameSite.columnTable.size() ||
            !std::equal(qualifier.rbegin(), qualifier.rend(), nameSite.columnTable.rbegin(),
                        [&](const auto &a, const auto &b) { return key(a) == key(b); }))
          return;
      }
      if (!indexExpressionList)
        if (const auto list = openColumnList()) excludeEarlierListColumns(*list);
      const auto fill = [&](const TableDefinition &table) {
        ColumnBudget budget(*this);
        for (const auto &column : table.columns) {
          stop();
          if (indexExpressionList && dialect == Dialect::MySQL &&
              options.language.extension == SqlExtension::None && column.mysqlAutoIncrement) continue;
          if (assignedColumns.count(key(column.name))) continue;
          if (!budget.visit()) break;
          if (budget.accept(column.name)) appendCatalogColumn(column);
        }
      };
      if (cursorQuery && !cursorQuery->tables.empty() &&
          cursorQuery->tables.back().definition)
        fill(*cursorQuery->tables.back().definition);
      else if (nameSite.mysqlIndexDeclaration || !nameSite.mysqlInlineIndexColumns.empty())
        listColumns = std::move(nameSite.mysqlInlineIndexColumns);
      else if (catalog)
        if (const auto table = catalog->findTable(names, nameSite.columnTable)) fill(*table);
      return;
    }
    if (nameSite.sqlServerIndexPartitionExpression) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty()) keywordChoices = nameSite.keywords;
      variables();
      functions();
      return;
    }
    if (nameSite.clickHouseInterpolationTarget) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      clickHouseInterpolationColumns();
      return;
    }
    if (nameSite.tiDbHistoricalName || nameSite.tiDbRecoveryDestination) {
      expect = Expect::FixedKeywords;
      if (nameSite.tiDbHistoricalName) {
        punctuationCompletion = true;
        tiDbHistoricalNames(*nameSite.tiDbHistoricalName);
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (dialect == Dialect::MySQL && nameSite.kind == NameCompletionKind::LockRelation &&
        cursorQuery && !cursorQuery->rowLocks.empty()) {
      expect = Expect::FixedKeywords;
      for (const auto &entry : cursorQuery->scope.tables) {
        stop();
        const auto &table = cursorQuery->tables.at(entry.table);
        if (!table.pseudo && (qualifier.empty() ||
            (qualifier.size() == 1 && table.alias.empty() && table.name.size() == 2 &&
             key(table.name.front()) == key(qualifier.front()))))
          add(entry.name, spelling(entry.name, quotedPrefix), "relation in this SELECT", CompletionKind::Alias, 145);
      }
      return;
    }
    if (privilegeGrammar()) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices.insert(keywordChoices.end(), nameSite.keywords.begin(), nameSite.keywords.end());
      return;
    }
    // The synthetic SELECT used to compile a PSQL scalar can suggest query
    // prefixes such as FIRST and SKIP. The editor is in the scalar itself.
    const bool firebirdScalar = routine.ast.firebirdModule && routineQueryContext &&
        routineQueryContext->environment != SemanticEnvironment::Sql && expressionSlot;
    if (!firebirdScalar && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      for (const auto &word : nameSite.expressionKeywords)
        add(word, word + " ", "optional keyword before an expression", CompletionKind::Keyword, 120);
    if (oracleReturningProjection) {
      expect = Expect::Expression;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        for (const auto &word : nameSite.keywords)
          add(word, word + " ", "Oracle RETURNING row version", CompletionKind::Keyword, 150);
      return;
    }
    if (nameSite.spannerChangeReadFunction && catalog && !parameterPrefix) {
      const bool postgres = options.language.extension == SqlExtension::SpannerPostgres;
      if (qualifier.empty() || (postgres && qualifier.size() == 1 && qualifier.front() == "spanner")) {
        auto scope = names;
        if (postgres) scope.schema = "public";
        const std::string schema = postgres && qualifier.empty() ? "spanner." : "";
        const std::string stem = postgres ? "read_json_" : "READ_";
        const bool shortName = fold(prefix).rfind("READ", 0) == 0;
        const auto functionLabel = [&](const auto &, const auto &, const auto &name, const auto &) {
          return shortName ? stem + name : schema + stem + name;
        };
        for (const auto &stream : rankedObjects(scope, CatalogObjectKind::ChangeStream,
                                                CompletionKind::Function, functionLabel)) {
          const auto name = stem + stream.name;
          const bool quoted = quotedPrefix || (postgres && canonicalIdentifier(dialect, name, false) != name);
          const auto label = schema + name;
          const auto insertion = schema + spelling(name, quoted);
          add(label, insertion + "()", "Spanner change stream", CompletionKind::Function, 152,
              insertion.size() + 1, 0, {std::size_t(-1), std::size_t(-1)}, shortName ? name : label);
        }
      }
    }
    if (nameSite.kind == NameCompletionKind::VerticaProjection) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      objectKind = CatalogObjectKind::Projection;
      expect = Expect::CatalogObject;
      return;
    }
    if (nameSite.kind == NameCompletionKind::SpannerStreamRelation ||
        nameSite.kind == NameCompletionKind::SpannerChangeStream) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      objectKind = nameSite.kind == NameCompletionKind::SpannerStreamRelation
          ? CatalogObjectKind::Table : CatalogObjectKind::ChangeStream;
      expect = Expect::CatalogObject;
      return;
    }
    if (nameSite.exasolPreferenceExpression) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        for (const auto &word : nameSite.keywords)
          add(word, word, "Exasol Skyline preference", CompletionKind::Keyword, 145);
      expect = Expect::Expression;
      punctuationCompletion = true;
      return;
    }
    if (!nameSite.keywords.empty() && !firebirdScalar) {
      if (nameSite.kind == NameCompletionKind::Table &&
          (options.language.extension == SqlExtension::Spanner || options.language.extension == SqlExtension::SpannerPostgres)) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, "Spanner interleave clause", CompletionKind::Keyword, 150);
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return;
      }
      if (nameSite.kind == NameCompletionKind::MaterializedView) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, "materialized view option", CompletionKind::Keyword, 150);
        objectKind = CatalogObjectKind::MaterializedView;
        expect = Expect::CatalogObject;
        return;
      }
      const bool triggerTarget = nameSite.kind == NameCompletionKind::Relation && dialect == Dialect::SQLServer &&
          (wordAt(before, 0, "ENABLE") || wordAt(before, 0, "DISABLE")) && wordAt(before, 1, "TRIGGER");
      if (nameSite.kind == NameCompletionKind::LockRelation || triggerTarget) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, triggerTarget ? "SQL Server trigger scope" : "table lock clause", CompletionKind::Keyword, 150);
        expect = Expect::Relation;
        return;
      }
      if (options.language.extension == SqlExtension::Dameng &&
          nameSite.kind == NameCompletionKind::None &&
          predicateOperatorGrammar())
        return;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      punctuationCompletion = nameSite.keywordPunctuation;
      expect = Expect::FixedKeywords;
      return;
    }
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachReturningNothing) &&
        cursorQuery && (cursorQuery->kind == StatementKind::Insert || cursorQuery->kind == StatementKind::Update ||
                        cursorQuery->kind == StatementKind::Delete) &&
        !before.empty() && wordAt(before, before.size() - 1, "RETURNING") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix)
      add("NOTHING", "NOTHING", "return no result rows", CompletionKind::Keyword, 145);
    if (!nameSite.sqlServerExecKeywords.empty()) {
      keywordChoices = std::move(nameSite.sqlServerExecKeywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.sqlServerExecResultType) {
      expect = Expect::Type;
      return;
    }
    if (routineSite.preparedNameTarget) {
      if (qualifier.empty() && !parameterPrefix)
        for (const auto &name:routineSite.preparedNames)
          add(name,spelling(name,quotedPrefix),"prepared in this procedure",CompletionKind::PreparedStatement,145);
      expect=Expect::FixedKeywords;
      return;
    }
    if (routineSite.labelTarget) {
      if (qualifier.empty() && !parameterPrefix) {
        for (const auto &[label,loop]:routineSite.labels)
          add(label,spelling(label,quotedPrefix),loop?"loop label":"block label",CompletionKind::Label,150);
        if (!quotedPrefix) keywordChoices = std::move(routineSite.keywords);
      }
      expect=Expect::FixedKeywords;
      return;
    }
    using AssignmentDefault = RoutineCompletionSite::AssignmentDefault;
    if (routineSite.mysqlAssignmentDefault && routineSite.mysqlAssignmentDefault != AssignmentDefault::Unavailable &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto detail = routineSite.mysqlAssignmentDefault == AssignmentDefault::MariaDbTriggerField
          ? "native MariaDB trigger field initialization" : "re-evaluate the declared variable default";
      add("DEFAULT", "DEFAULT", detail, CompletionKind::Keyword, 135);
    }
    if (routineSite.variableTarget) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices=std::move(routineSite.keywords);
      expect=Expect::VariableTarget;
      return;
    }
    if (routine.ast.firebirdModule && !before.empty() && isSymbol(before.back(), ":")) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return;
    }
    // ON accepts both a DML target and a scope keyword. Keep the table
    // list available when the routine parser also offered DATABASE / ALL SERVER.
    if (dialect == Dialect::SQLServer && routineSite.triggerRelation) {
      if (!quotedPrefix && qualifier.empty() && !parameterPrefix)
        for (const auto &word : routineSite.keywords)
          grammarKeyword(word, "trigger scope", 145);
      expect = Expect::Relation;
      nameSite.kind = NameCompletionKind::Relation;
      return;
    }
    if (((!quotedPrefix && !routineSite.keywords.empty()) || !routineSite.conditionNames.empty()) &&
        !parameterPrefix && qualifier.empty()) {
      if (!quotedPrefix) keywordChoices=std::move(routineSite.keywords);
      for (const auto &condition:routineSite.conditionNames)
        add(condition,spelling(condition,quotedPrefix),"declared SQLSTATE condition",CompletionKind::Variable,145);
      expect=Expect::FixedKeywords;
      return;
    }
    if (routineSite.scalarVariable) {
      expect=Expect::ScalarVariable;
      return;
    }
    if (!routineSite.mariaDbTriggerUpdateColumnTable.empty()) {
      expect = Expect::WriteColumn;
      columnListTarget = std::move(routineSite.mariaDbTriggerUpdateColumnTable);
      return;
    }
    if (routineSite.triggerRelation) {
      expect = Expect::Relation;
      nameSite.kind = NameCompletionKind::Relation;
      return;
    }
    if (routine.ast.damengTrigger && (parameterPrefix ||
        (!qualifier.empty() && !qualifier.front().empty() && qualifier.front().front() == ':'))) {
      expect = parameterPrefix && routineSite.statement && !routineSite.damengTriggerCondition
          ? Expect::VariableTarget : Expect::ScalarVariable;
      return;
    }
    if (routine.ast.damengTrigger && routineSite.damengTriggerCondition) {
      expect = Expect::Expression;
      return;
    }
    if (routineSite.cursorName) {
      expect = Expect::CursorName;
      if (dialect == Dialect::PostgreSQL) {
        variables(true);
      }
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Firebird)
        for (const auto &word : routineSite.cursorKeywords)
          add(word, word, "cursor direction", CompletionKind::Keyword, 142);
      return;
    }
    if (routineSite.oraclePackageName) {
      expect = Expect::CatalogObject;
      objectKind = CatalogObjectKind::Package;
      return;
    }
    if (routineSite.oracleProcedureName && !qualifier.empty()) {
      expect = Expect::Procedure;
      return;
    }
    if (routineSite.statement && !quotedPrefix && !parameterPrefix &&
        qualifier.empty()) {
      if (!afterRoutineEnd) {
        if (routineSite.sqlServerLoopJump) {
          add("BREAK", "BREAK;", "exit the innermost WHILE", CompletionKind::Keyword, 150);
          add("CONTINUE", "CONTINUE;", "restart the innermost WHILE", CompletionKind::Keyword, 150);
        }
        expect = Expect::Statement;
        return;
      }
      if (routineSite.closingKeyword) {
        expect = Expect::FixedKeywords;
        endRoutineBlockCompletion(*routineSite.closingKeyword, true);
        return;
      }
    }
    if (unpivotInputGrammar() || unpivotHeaderGrammar() || pivotGrammar()) return;
    if (sqlServerOutput) {
      if (cursorQuery->kind==StatementKind::Merge && qualifier.empty() && !parameterPrefix && !quotedPrefix)
        add("$action","$action","MERGE action · nvarchar(10)",CompletionKind::Column,155);
      return;
    }
    if (nameSite.derbyTrigger) {
      const auto &site = *nameSite.derbyTrigger;
      const auto contains = [&](const auto &aliases, std::string_view name) {
        return std::find(aliases.begin(), aliases.end(), name) != aliases.end();
      };
      if (qualifier.size() == 1 && (contains(site.rows, qualifier.front()) || contains(site.tables, qualifier.front()))) {
        if (std::none_of(visible.begin(), visible.end(), [&](const auto &relation) {
              return relation.alias == qualifier.front() && relation.table.definition && !relation.table.pseudo;
            })) {
          expect = Expect::WriteColumn;
          columnListTarget = site.target;
          return;
        }
      } else if (qualifier.empty()) {
        for (const auto &name : site.rows)
          add(name, spelling(name, quotedPrefix) + qualifierSuffix(), "Derby transition row", CompletionKind::Alias, 145);
        if (nameSite.kind == NameCompletionKind::Table || nameSite.kind == NameCompletionKind::Relation)
          for (const auto &name : site.tables)
            add(name, spelling(name, quotedPrefix), "Derby transition table", CompletionKind::Table, 145);
      }
    }
    if (nameSite.postgresTriggerWhen) {
      const auto &site = *nameSite.postgresTriggerWhen;
      if (qualifier.empty()) {
        if (site.oldRow) add("old", "old.", "trigger row before the change", CompletionKind::Table, 141);
        if (site.newRow) add("new", "new.", "trigger row after the change", CompletionKind::Table, 141);
        punctuationCompletion = true;
      } else {
        const auto &row = qualifier.front();
        if (qualifier.size() == 1 && ((row == "old" && site.oldRow) || (row == "new" && site.newRow))) {
          expect = Expect::WriteColumn;
          columnListTarget = site.table;
        } else expect = Expect::FixedKeywords;
        return;
      }
    }
    if (oracleMacroOperandGrammar()) return;
    if (rowSourceArgument) {
      namedCallArgumentGrammar();
      return;
    }
    if (usingJoin) {
      expect = Expect::JoinColumn;
      return;
    }
    if (sqliteMaintenanceGrammar() || tableIndexHintGrammar() || postgresCteTraversalGrammar()) return;
    if (triggerRowGrammar() || constraintColumnGrammar() || indexColumnGrammar() ||
        conflictColumnGrammar() || conflictAssignmentGrammar() || openGaussDuplicateGrammar() || conflictActionGrammar() ||
        postgresReturningGrammar() || postgresIdentityOverrideGrammar() ||
        outputIntoGrammar() || writeColumnGrammar() || referenceColumnGrammar()) return;
    aliasClause = aliasClauseAtCursor();
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        !quotedPrefix && qualifier.empty() && before.size() >= 2 &&
        wordAt(before, before.size() - 1, "DISTINCT") &&
        wordAt(before, before.size() - 2, "SELECT"))
      add("ON", "ON ()", "select one row per key", CompletionKind::Keyword, 170, 4);
    if (aliasClause == AliasClause::OrderBy && (cursorQuery->setOperation || cursorQuery->mySqlQueryGroup)) {
      expect = Expect::OutputColumn;
      return;
    }
    if (options.language.extension == SqlExtension::StarRocks &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix) {
      const bool viewCommand = wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER");
      if (before.size() == 1 && wordAt(before, 0, "CANCEL")) {
        keywordChoices = {"REFRESH MATERIALIZED VIEW"};
        expect = Expect::FixedKeywords;
        return;
      }
      if (before.size() == 1 && viewCommand)
        add("MATERIALIZED VIEW", "MATERIALIZED VIEW ", "StarRocks materialized view", CompletionKind::Keyword, 140);
      if (viewCommand && before.size() == 2 && wordAt(before, 1, "MATERIALIZED")) {
        keywordChoices = {"VIEW"};
        expect = Expect::FixedKeywords;
        return;
      }
    }
    if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        before.size() == 1 && (wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP")) &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix)
      add("VIEW", "VIEW ", "PostgreSQL 视图", CompletionKind::Keyword, 140);
    if (isOlapExtension(options.language.extension) && before.size() == 1 && wordAt(before, 0, "DROP") &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix)
      add("MATERIALIZED VIEW", "MATERIALIZED VIEW ", "DROP MATERIALIZED VIEW", CompletionKind::Keyword, 140);
    if (mysqlPartitionGrammar() || vendorTableGrammar() || distributionGrammar()) return;
    if(inspectionGrammar())return;
    if (namedCallArgumentGrammar() || groupConcatGrammar() || oracleListAggGrammar() || orderedSetGrammar()) return;
    if(windowReferenceGrammar() || windowGrammar())return;
    if(fetchGrammar())return;
    if(pgDiagnosticsGrammar())return;
    if(selectIntoGrammar())return;
    if(temporalGrammar())return;
    if (mysqlViewHeaderGrammar()) return;
    if (alterTableGrammar()) return;
    switch (nameSite.kind) {
    case NameCompletionKind::AliasDeclaration:
    case NameCompletionKind::SpannerStreamRelation:
    case NameCompletionKind::SpannerChangeStream:
      return;
    case NameCompletionKind::TableColumn:
      expect = Expect::WriteColumn;
      for (const auto &column : nameSite.oracleViewKeyColumns) assignedColumns.insert(key(column));
      for (const auto &column : nameSite.oracleMergeInsertColumns) assignedColumns.insert(key(column));
      if (nameSite.oracleAssignmentTarget && cursorQuery && cursorQuery->kind == StatementKind::Merge) {
        for (const auto &column : cursorQuery->oracleMergeOnColumns) assignedColumns.insert(key(column));
        for (const auto &clause : cursorQuery->mergeClauses) {
          for (const auto &assignment : clause.assignments) {
            stop();
            for (const auto id : assignment.targets) {
              const auto &target = cursorQuery->expressions.at(id);
              if (!target.name.empty()) assignedColumns.insert(key(target.name.back()));
            }
          }
        }
      }
      if (nameSite.spannerStreamSelectedColumns)
        for (const auto &column : *nameSite.spannerStreamSelectedColumns) assignedColumns.insert(key(column));
      if (qualifier.empty() || (qualifier.size() == 1 && key(qualifier.front()) == key(nameSite.columnAlias)))
        columnListTarget = std::move(nameSite.columnTable);
      return;
    case NameCompletionKind::Procedure:
      expect = Expect::Procedure;
      return;
    case NameCompletionKind::TriggerFunction:
      expect = Expect::TriggerFunction;
      return;
    case NameCompletionKind::FunctionObject:
    case NameCompletionKind::ProcedureObject:
      objectKind = nameSite.kind == NameCompletionKind::FunctionObject
          ? CatalogObjectKind::Function : CatalogObjectKind::Procedure;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::RoutineObject:
      expect = Expect::RoutineObject;
      return;
    case NameCompletionKind::QualifiedRelationColumn:
      if (catalog && catalog->findTable(names, nameSite.columnTable)) {
        expect = Expect::WriteColumn;
        columnListTarget = std::move(nameSite.columnTable);
      } else {
        expect = Expect::Relation;
      }
      return;
    case NameCompletionKind::MySqlAlterIndexName:
    case NameCompletionKind::MySqlIndexColumn:
    case NameCompletionKind::PostgresTableIndexName:
    case NameCompletionKind::PostgresTableTriggerName:
    case NameCompletionKind::VerticaProjection:
    case NameCompletionKind::SqlServerAlterIndexName:
    case NameCompletionKind::SqlServerStatisticsName:
    case NameCompletionKind::SqlServerDropStatisticsName:
      return;
    case NameCompletionKind::SqlServerAlterIndexRelation:
    case NameCompletionKind::LockRelation:
    case NameCompletionKind::RowSource:
    case NameCompletionKind::RowFunction:
    case NameCompletionKind::TableQuery:
    case NameCompletionKind::Relation:
      expect = Expect::Relation;
      return;
    case NameCompletionKind::IndexRelation:
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      objects(CatalogObjectKind::Table);
      objects(CatalogObjectKind::MaterializedView);
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix && !before.empty() &&
          wordAt(before, before.size() - 1, "ON"))
        add("ONLY", "ONLY ", "index this relation without descendants", CompletionKind::Keyword, 140);
      return;
    case NameCompletionKind::Table:
      objectKind = CatalogObjectKind::Table;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::View:
      objectKind = CatalogObjectKind::View;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Schema:
      objectKind = CatalogObjectKind::Schema;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Database:
      objectKind = CatalogObjectKind::Database;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Sequence:
      objectKind = CatalogObjectKind::Sequence;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::TypeObject:
      objectKind = CatalogObjectKind::Type;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::MaterializedView:
      objectKind = CatalogObjectKind::MaterializedView;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Package:
      objectKind = CatalogObjectKind::Package;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::UpdateAssignmentTarget:
    case NameCompletionKind::MySqlHandlerName:
    case NameCompletionKind::MySqlHandlerIndex:
    case NameCompletionKind::OracleSynonym:
    case NameCompletionKind::OracleSynonymTarget:
    case NameCompletionKind::OracleIndexName:
    case NameCompletionKind::OracleDatabaseLink:
    case NameCompletionKind::PostgresForeignWrapper:
    case NameCompletionKind::PostgresForeignServer:
    case NameCompletionKind::PostgresEventTrigger:
    case NameCompletionKind::PostgresEventTriggerFunction:
    case NameCompletionKind::OceanBaseTableGroup:
    case NameCompletionKind::MySqlAccount:
    case NameCompletionKind::None:
      break;
    }
    if (routineHeader && (expressionSlot || nameSite.expression)) return;
    if (nameSite.expression && !nameSite.duckDbMacroParameters.empty()) {
      expect = Expect::Expression;
      return;
    }
    if (duckDbColumnSelectorGrammar() || duckDbWildcardGrammar() || wildcardExclusionGrammar() || dorisWildcardContinuation() || starRocksQualifyGrammar() ||
        objectGrammar()) return;
    if(rowOrdinalityGrammar() || predicateOperatorGrammar() || selectContinuationGrammar())return;
    const auto boundary = [](const Token &token) {
      if (token.kind == TokenKind::Symbol) return token.value == ";";
      if (token.kind != TokenKind::Word) return false;
      const auto word = fold(token.value);
      return word == "BEGIN" || word == "THEN" || word == "ELSE" ||
             word == "LOOP" || word == "DO" || word == "TRY" || word == "CATCH";
    };
    if (before.empty() ||
        (before.back().kind == TokenKind::Symbol && before.back().value == ";") ||
        (routineHeader && boundary(before.back()))) {
      expect=Expect::Statement;
      return;
    }
    auto last = fold(before.back().value);
    std::string previous =
        before.size() > 1 ? fold(before[before.size() - 2].value) : "";
    if (routineHeader && (mysql(dialect) || dialect == Dialect::SQLServer) &&
        last == "SET" && before.back().kind == TokenKind::Word && before.size() > 1 &&
        boundary(before[before.size() - 2])) {
      expect = Expect::VariableTarget;
      return;
    }
    const bool arrayQuery=dialect==Dialect::PostgreSQL && previous=="ARRAY" &&
        before.size()>1 && before[before.size()-2].kind==TokenKind::Word;
    if (last=="(" && (previous=="AS" || previous=="FROM" || previous=="JOIN" ||
                       (dialect == Dialect::SQLServer && previous == "APPLY") || arrayQuery)) {
      expect=Expect::QueryStart;
      return;
    }
    // A completed expression probe is stronger evidence than a preceding
    // FROM, especially after a subquery or a comma in a sort/group list.
    if ((expressionSlot || partialSelectExpression || nameSite.sqlServerMethodReceiver) &&
        (last == "." || last == ",")) {
      expect = Expect::Expression;
      return;
    }
    std::string clause;
    for (std::size_t i = 0; i < before.size(); ++i) {
      const auto &t = before[i];
      if (isSymbol(t, ";")) {
        clause.clear();
        continue;
      }
      if (t.kind != TokenKind::Word) continue;
      auto u = fold(t.value);
      if (u == "SELECT" || u == "FROM" || u == "WHERE" || u == "ON" || u == "HAVING" ||
          ((u == "GROUP" || u == "ORDER") && wordAt(before, i + 1, "BY")) ||
          u == "JOIN" || (dialect == Dialect::SQLServer && u == "APPLY") || u == "TABLE" ||
          u == "SET" || u == "VALUES" || u == "RETURNING" ||
          u == "CALL" || u == "EXEC" || u == "EXECUTE" ||
          ((dialect == Dialect::Exasol || dialect == Dialect::Oracle) &&
           ((u == "START" && wordAt(before, i + 1, "WITH")) ||
            (u == "CONNECT" && wordAt(before, i + 1, "BY")))))
        clause = u;
    }
    if (dialect != Dialect::SQLite && dialect != Dialect::TiDB && dialect != Dialect::SQLServer &&
        (last == "CALL" || (last == "." && clause == "CALL")))
      expect = Expect::Procedure;
    else if (last == "CREATE" || (last == "REPLACE" && previous == "OR"))
      expect = Expect::CreateObject;
    else if (last == "FROM" || last == "JOIN" || (dialect == Dialect::SQLServer && last == "APPLY") || last == "UPDATE" ||
             last == "INTO" || last == "REFERENCES" || last == "TABLE" ||
             last == "VIEW" || (last == "," && clause == "FROM"))
      expect = Expect::Relation;
    else if (last == "." && (clause == "FROM" || clause == "JOIN" || clause == "APPLY" || clause == "TABLE"))
      expect = Expect::Relation;
    else if (before.size() > 1 && ident(before.back()) &&
             (previous == "(" || previous == "," || previous == "DECLARE") &&
             std::any_of(before.begin(), before.end(), [](const auto &t) {
               return fold(t.value) == "CREATE" || fold(t.value) == "DECLARE";
             }))
      expect = Expect::Type;
  }

void Completer::endRoutineBlockCompletion(RoutineEnd end, bool afterEnd) {
    const std::string word(routineEndKeyword(end));
    auto range = result.replacement;
    const auto close = "END " + word + ";";
    auto insert = close;
    if (afterEnd) {
      // Leave existing comments and line breaks outside the edit.
      if (skipHorizontal(before.back().range.end) == range.begin)
        range.begin = before.back().range.begin;
      else
        insert = word + ";";
    }
    const auto nextCode = [&](std::size_t at) {
      const auto first = std::lower_bound(tokens.begin(), tokens.end(), at,
          [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
      return std::find_if(first, tokens.end(), [](const Token &t) { return t.kind != TokenKind::Comment; });
    };
    auto next = nextCode(range.end);
    if (!afterEnd && next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == word) {
      const auto tail = nextCode(next->range.end);
      if (next->range.begin == skipHorizontal(range.end)) {
        range.end = next->range.end;
        next = tail;
      } else if (tail != tokens.end() && isSymbol(*tail, ";") &&
                 !std::binary_search(clientSeparators.begin(), clientSeparators.end(), tail->range.begin)) {
        // EN| /* note */ IF; already has the correct suffix.
        insert = "END";
      }
    }
    if (next != tokens.end() && isSymbol(*next, ";") &&
        !std::binary_search(clientSeparators.begin(), clientSeparators.end(), next->range.begin)) {
      if (next->range.begin == skipHorizontal(range.end)) range.end = next->range.end;
      else insert.pop_back(); // existing semicolon follows a comment or line break
    }
    add(close, insert, "close the procedural " + word + " block",
        CompletionKind::Keyword, 200, std::string::npos, 0, range,
        afterEnd ? word + ";" : "");
  }

} // namespace quesail::sql::compiler::completion_detail
