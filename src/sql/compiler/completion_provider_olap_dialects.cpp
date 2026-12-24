#include "completion_internal.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::completion_detail {

auto Completer::unpivotHeaderGrammar() -> bool {
    const bool nullOptions=unpivotNullOptions();
    if ((!nullOptions && !dialectMatches(dialect, DialectCompletionTag::SqlServer)) || quotedPrefix || parameterPrefix ||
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
          if (!isModelStarExpr(expression) ||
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
          if (!isModelStarExpr(expression) ||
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
        if (!isModelStarExpr(star) || star.origin.end + base != before[duckDbWildcard->star].range.end)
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
      return isModelNameExpr(expr) && expr.name.size() == 1 &&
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
        if (at < expr.origin.begin || at >= expr.origin.end || expr.extraOrEmpty().window || isModelWindowExpr(expr))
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
    if (oracleGrouping || dialectMatches(dialect, DialectCompletionTag::PostgreSql) || mysql(dialect) || dialectMatches(dialect, DialectCompletionTag::Sqlite))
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
          if (isModelNameExpr(expr) && !expr.name.empty() && expr.name.back() == identifierMarker) {
            expect = Expect::ColumnList;
            punctuationCompletion = true;
            columnListDetail = "projected column after QUALIFY";
            if (qualifier.empty())
              for (const auto &projection : cursorQuery->projections) {
                stop();
                const auto &item = cursorQuery->expressions.at(projection.expression);
                if (isModelNameExpr(item) && !item.name.empty())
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

} // namespace quesail::sql::compiler::completion_detail
