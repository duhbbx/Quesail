#include "completion_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::completion_detail {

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
