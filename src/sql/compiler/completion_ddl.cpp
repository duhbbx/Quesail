#include "completion_internal.hpp"
#include "mysql_variables.hpp"

namespace quesail::sql::compiler::completion_detail {

void Completer::ifStatementCompletion() {
    const auto after = skipHorizontal(result.replacement.end);
    const bool lineEnd = after == source.size() || source[after] == '\n' || source[after] == '\r';
    if (!options.snippets || !lineEnd) {
      add("IF", after == result.replacement.end ? "IF " : "IF",
          "procedural IF statement", CompletionKind::Keyword, 170);
      return;
    }
    const auto begin = result.replacement.begin;
    const auto newline = begin ? source.find_last_of("\r\n", begin - 1) : std::string::npos;
    const auto eol = after < source.size() ? after : newline;
    const std::string lineBreak = eol == std::string::npos ? "\n" :
        source[eol] == '\r' ? (source.compare(eol, 2, "\r\n") == 0 ? "\r\n" : "\r") :
        (eol && source[eol - 1] == '\r' ? "\r\n" : "\n");
    const auto line = newline == std::string::npos ? 0 : newline + 1;
    const auto indent = source.substr(line, skipHorizontal(line) - line);
    if (dialect == Dialect::Firebird)
      add("IF", "IF (condition) THEN" + lineBreak + indent + "BEGIN" + lineBreak +
                    indent + "  " + lineBreak + indent + "END",
          "procedural IF statement", CompletionKind::Snippet, 170, 4, 9);
    else
      add("IF", "IF condition THEN" + lineBreak + indent + "  " + lineBreak + indent + "END IF;",
          "procedural IF statement", CompletionKind::Snippet, 170, 3, 9);
  }

auto Completer::lookupDefinition(const VisibleRelation &relation) -> std::optional<TableDefinition> {
    if (relation.table.sqlServerTableVariable || relation.table.oracleDatabaseLink) return {};
    if (names.cockroachTransactionTimestamp || (cursorQuery && cursorQuery->context.cockroachHistoricalRead))
      return {};
    if (catalog && !(sqlServerOutput && relation.table.pseudo)) {
      if (relation.table.informixLocation) {
        if (relation.table.informixLocation->server) return {};
        auto lookup = names;
        if (relation.table.informixLocation->database) lookup.database = *relation.table.informixLocation->database;
        return catalog->findTable(lookup, relation.table.name);
      }
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym))
        return ScriptContext::resolveOracleRelationIn(*catalog, names, relation.table.name).table;
      if (dialect == Dialect::SQLServer && relation.table.name.size() == 3 && relation.table.name[1].empty()) {
        const auto resolved = sqlServerRelationCatalogName(relation.table.name, names, catalog);
        if (resolved.empty()) return {};
        return catalog->findTable(names, resolved);
      }
      return catalog->findTable(names, relation.table.name);
    }
    return {};
  }

auto Completer::joinFields(const ModelStatement &query, RelationId id,
                                       std::size_t &inspected, std::size_t depth) -> std::optional<JoinFields> {
    stop();
    if (!id || id > query.relations.size() || depth >= options.language.limits.nesting)
      return {};
    const auto &relation = query.relations[id - 1];
    if (!relation.left) {
      const auto &table = query.tables.at(relation.table);
      if (!table.definition || !table.definition->complete) return {};
      JoinFields fields;
      for (const auto &column : table.definition->columns) {
        stop();
        if (++inspected > options.maxCatalogEntries) {
          result.truncated = true;
          return {};
        }
        auto field = fields.try_emplace(joinColumnKey(column.name), JoinField{&column, 0}).first;
        ++field->second.count;
      }
      return fields;
    }
    auto left = joinFields(query, relation.left, inspected, depth + 1);
    if (!left) return {};
    auto right = joinFields(query, relation.right, inspected, depth + 1);
    if (!right) return {};
    std::set<std::string> merged;
    for (const auto &name : relation.usingColumns) merged.insert(joinColumnKey(name));
    for (const auto &[name, field] : *right) {
      stop();
      const auto [existing, fresh] = left->try_emplace(name, field);
      if (fresh) continue;
      auto &other = existing->second;
      const bool natural = relation.natural && (dialect != Dialect::SQLite ||
          (!other.definition->hidden && !field.definition->hidden));
      if ((natural || merged.count(name)) && other.count == 1 && field.count == 1)
        other.merged = true;
      else
        other.count += field.count;
    }
    return left;
  }

void Completer::mergedJoinColumns(const std::set<std::string> &locals) {
    if (!cursorQuery || !visibleJoinRoot || cursorQuery->kind != StatementKind::Select ||
        std::none_of(cursorQuery->relations.begin(), cursorQuery->relations.end(), [](const auto &join) {
          return join.natural || !join.usingColumns.empty();
        })) return;
    std::size_t inspected = 0;
    const auto fields = joinFields(*cursorQuery, visibleJoinRoot, inspected);
    if (!fields) return;
    for (const auto &entry : *fields) {
      stop();
      const auto &field = entry.second;
      if (!field.merged || field.count != 1) continue;
      const auto &label = field.definition->name;
      if (!locals.count(key(label)))
        add(label, spelling(label, quotedPrefix), "merged join column", CompletionKind::Column,
            mysql(dialect) ? 134 : 131);
    }
  }

void Completer::joinColumns() {
    std::size_t inspected = 0;
    auto left = joinFields(*usingQuery, usingJoin->left, inspected);
    auto right = joinFields(*usingQuery, usingJoin->right, inspected);
    if (!left || !right) return;
    std::set<std::string> used;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    for (const auto &name : usingJoin->usingColumns)
      if (name != identifierMarker) used.insert(joinColumnKey(name));
    for (const auto &[name, field] : *left) {
      stop();
      auto match = right->find(name);
      if (field.count != 1 || match == right->end() || match->second.count != 1 || used.count(name))
        continue;
      const auto &label = field.definition->name;
      add(label, spelling(label, quotedPrefix), "column on both sides of the join",
          CompletionKind::Column, 130);
    }
  }

auto Completer::resolvePrecedingColumnType(std::size_t endIdx) -> std::optional<ExpectedComparisonType> {
    auto prevNonComment = [&](std::size_t end) -> std::optional<std::size_t> {
      while (end > 0) {
        --end;
        if (before[end].kind != TokenKind::Comment) return end;
      }
      return std::nullopt;
    };
    const auto lhsTokOpt = prevNonComment(endIdx);
    if (!lhsTokOpt) return std::nullopt;
    const auto &lhsTok = before[*lhsTokOpt];
    if (lhsTok.kind == TokenKind::String)
      return ExpectedComparisonType{ValueType::String, TypeFamily::VarCharacter};
    if (isSymbol(lhsTok, ")")) {
      const auto openOpt = openingParenthesis(*lhsTokOpt);
      if (openOpt && *openOpt > 0) {
        if (const auto fnOpt = prevNonComment(*openOpt); fnOpt && before[*fnOpt].kind == TokenKind::Word) {
          const auto fn = fold(before[*fnOpt].value);
          static const std::set<std::string_view> stringFuncs{
              "LOWER", "LCASE", "UPPER", "UCASE", "TRIM", "LTRIM", "RTRIM", "BTRIM",
              "SUBSTR", "SUBSTRING", "LEFT", "RIGHT", "CONCAT", "CONCAT_WS",
              "REPLACE", "REGEXP_REPLACE", "REVERSE", "LPAD", "RPAD", "SPLIT_PART",
              "INITCAP", "TRANSLATE", "TO_CHAR", "CHR", "CHAR",
              "GROUP_CONCAT", "STRING_AGG", "LISTAGG"};
          if (stringFuncs.count(fn))
            return ExpectedComparisonType{ValueType::String, TypeFamily::VarCharacter};
          if (fn == "CAST" || fn == "TRY_CAST") {
            std::size_t depth = 0;
            for (std::size_t k = *openOpt + 1; k + 1 < *lhsTokOpt; ++k) {
              if (before[k].kind == TokenKind::Comment) continue;
              if (isSymbol(before[k], "(")) {
                ++depth;
                continue;
              }
              if (isSymbol(before[k], ")")) {
                if (depth) --depth;
                continue;
              }
              if (depth == 0 && wordAt(before, k, "AS")) {
                if (const auto nextNonComment = [&]() -> std::optional<std::size_t> {
                      for (std::size_t j = k + 1; j < *lhsTokOpt; ++j)
                        if (before[j].kind != TokenKind::Comment) return j;
                      return std::nullopt;
                    }()) {
                  if (before[*nextNonComment].kind == TokenKind::Word) {
                    const auto typeWord = fold(before[*nextNonComment].value);
                    if (typeWord == "CHAR" || typeWord == "VARCHAR" || typeWord == "VARCHAR2" ||
                        typeWord == "NVARCHAR" || typeWord == "NVARCHAR2" || typeWord == "NCHAR" ||
                        typeWord == "TEXT" || typeWord == "CLOB" || typeWord == "STRING" ||
                        typeWord == "CHARACTER")
                      return ExpectedComparisonType{ValueType::String, TypeFamily::VarCharacter};
                  }
                }
                break;
              }
            }
          }
          if (fn == "COALESCE" || fn == "IFNULL" || fn == "NVL" || fn == "NULLIF") {
            std::size_t depth = 0;
            std::optional<std::size_t> firstArgEnd;
            for (std::size_t k = *openOpt + 1; k < *lhsTokOpt; ++k) {
              if (before[k].kind == TokenKind::Comment) continue;
              if (isSymbol(before[k], "(")) ++depth;
              else if (isSymbol(before[k], ")")) {
                if (depth) --depth;
              } else if (depth == 0 && isSymbol(before[k], ",")) {
                firstArgEnd = k;
                break;
              }
            }
            if (firstArgEnd && *firstArgEnd > *openOpt + 1)
              return resolvePrecedingColumnType(*firstArgEnd);
          }
        }
      }
      return std::nullopt;
    }
    if (!ident(lhsTok)) return std::nullopt;
    std::vector<std::string> parts;
    parts.push_back(canonical(lhsTok));
    std::size_t pos = *lhsTokOpt;
    while (const auto dotOpt = prevNonComment(pos)) {
      if (!isSymbol(before[*dotOpt], ".")) break;
      const auto qOpt = prevNonComment(*dotOpt);
      if (!qOpt || !ident(before[*qOpt])) break;
      parts.push_back(canonical(before[*qOpt]));
      pos = *qOpt;
    }
    std::reverse(parts.begin(), parts.end());
    if (parts.empty()) return std::nullopt;
    const std::string &colName = parts.back();
    std::optional<ExpectedComparisonType> foundType;
    const bool qualified = parts.size() >= 2;
    for (const auto &relation : visible) {
      if (qualified) {
        if (!matchesTablePath(relation.table, relation.alias, parts, parts.size() - 1) &&
            !(parts.size() == 2 && relationKey(relation.alias) == relationKey(parts.front())))
          continue;
      }
      auto table = definition(relation);
      if (!table) continue;
      for (const auto &col : table->columns) {
        if (columnKey(col.name) == columnKey(colName)) {
          const TypeFamily fam = col.sqlType ? col.sqlType->family : TypeFamily::Unknown;
          bool colJson = false;
          if (col.sqlType && !col.sqlType->opaqueName.empty()) {
            const auto oq = fold(col.sqlType->opaqueName.back());
            colJson = (oq == "JSON" || oq == "JSONB");
          }
          if (col.type == ValueType::Unknown && fam == TypeFamily::Unknown && !colJson) continue;
          if (!foundType) foundType = ExpectedComparisonType{col.type, fam, colJson};
          else if (foundType->category != col.type || foundType->family != fam || foundType->isJson != colJson)
            return std::nullopt;
          break;
        }
      }
      if (qualified && foundType) return foundType;
    }
    return foundType;
  }

const CompletionCstContext &Completer::ensureCstContext() {
    if (!cstContext_) {
      if (source.size() <= 32768) {
        cstContext_ = analyzeCompletionContext(dialect, source, cursor, catalog, names, options.language);
      } else {
        cstContext_.emplace();
      }
    }
    return *cstContext_;
  }

auto Completer::expectedComparisonType() -> std::optional<ExpectedComparisonType> {
    if (expect != Expect::Expression || before.empty()) return std::nullopt;
    auto cstFallback = [&]() -> std::optional<ExpectedComparisonType> {
      const auto &cstCtx = ensureCstContext();
      if (cstCtx.expectedType != ValueType::Unknown || cstCtx.expectedTypeFamily != TypeFamily::Unknown)
        return ExpectedComparisonType{cstCtx.expectedType, cstCtx.expectedTypeFamily, false};
      return std::nullopt;
    };
    auto prevNonComment = [&](std::size_t end) -> std::optional<std::size_t> {
      while (end > 0) {
        --end;
        if (before[end].kind != TokenKind::Comment) return end;
      }
      return std::nullopt;
    };
    const auto opIdxOpt = prevNonComment(before.size());
    if (!opIdxOpt) return cstFallback();
    std::size_t opIdx = *opIdxOpt;
    std::size_t lhsEnd = opIdx;
    const auto &opTok = before[opIdx];
    bool matchedOp = false;
    if (opTok.kind == TokenKind::Symbol &&
        (opTok.value == "=" || opTok.value == "<>" || opTok.value == "!=" ||
         opTok.value == "<" || opTok.value == "<=" || opTok.value == ">" || opTok.value == ">=")) {
      matchedOp = true;
    } else if (isSymbol(opTok, "(")) {
      if (const auto inIdx = prevNonComment(opIdx)) {
        if (wordAt(before, *inIdx, "IN")) {
          matchedOp = true;
          lhsEnd = *inIdx;
        }
      }
    }
    if (!matchedOp) return cstFallback();
    if (auto resolved = resolvePrecedingColumnType(lhsEnd)) return resolved;
    return cstFallback();
  }

void Completer::suggestJoinOnConditions() {
    if (expect != Expect::Expression || !qualifier.empty() || parameterPrefix || quotedPrefix) return;
    auto prevNonComment = [&](std::size_t end) -> std::optional<std::size_t> {
      while (end > 0) {
        --end;
        if (before[end].kind != TokenKind::Comment) return end;
      }
      return std::nullopt;
    };
    const auto lastOpt = prevNonComment(before.size());
    if (!lastOpt) return;
    const bool atOn = wordAt(before, *lastOpt, "ON");
    const bool atConjunction = wordAt(before, *lastOpt, "AND") || wordAt(before, *lastOpt, "OR");
    if (!atOn && !atConjunction) return;

    bool inJoinOn = false;
    bool sawJoin = false;
    bool sawOn = atOn;
    std::size_t parenDepth = 0;
    for (std::size_t i = *lastOpt; i > 0;) {
      --i;
      const auto &tok = before[i];
      if (tok.kind == TokenKind::Comment) continue;
      if (isSymbol(tok, ")")) { ++parenDepth; continue; }
      if (isSymbol(tok, "(")) {
        if (parenDepth == 0) break;
        --parenDepth;
        continue;
      }
      if (parenDepth > 0) continue;
      if (isSymbol(tok, ";")) break;
      if (tok.kind != TokenKind::Word) continue;
      if (wordAt(before, i, "WHERE") || wordAt(before, i, "GROUP") || wordAt(before, i, "HAVING") ||
          wordAt(before, i, "ORDER") || wordAt(before, i, "QUALIFY") || wordAt(before, i, "WINDOW") ||
          wordAt(before, i, "LIMIT") || wordAt(before, i, "OFFSET") || wordAt(before, i, "FETCH") ||
          wordAt(before, i, "SET") || wordAt(before, i, "SELECT") || wordAt(before, i, "USING"))
        break;
      if (wordAt(before, i, "ON") && atConjunction && !sawOn) {
        sawOn = true;
        continue;
      }
      if (wordAt(before, i, "JOIN")) {
        sawJoin = true;
        if (sawOn) {
          inJoinOn = true;
          break;
        }
      }
    }
    if (!inJoinOn || !sawJoin) {
      if (source.size() <= 32768 && visible.size() >= 2) {
        const auto &cstCtx = ensureCstContext();
        if (cstCtx.clause == CstClauseKind::JoinCondition) {
          for (const auto &hint : cstCtx.joinHints) {
            const std::string expr = spelling(hint.leftAlias, false) + "." + spelling(hint.leftColumn, false) +
                                     " = " + spelling(hint.rightAlias, false) + "." + spelling(hint.rightColumn, false);
            const std::string detail = hint.constraintName.empty() ? "suggested join condition"
                                                                   : ("FK: " + hint.constraintName);
            add(expr, expr, detail, CompletionKind::Snippet, hint.inferred ? 168 : 205);
          }
        }
      }
      return;
    }

    struct RelEntry {
      const VisibleRelation *rel;
      std::shared_ptr<const TableDefinition> def;
    };
    std::vector<RelEntry> depth0;
    std::set<std::string> seenRels;
    for (const auto &rel : visible) {
      if (rel.depth != 0) continue;
      const std::string tag = relationPrefix(rel) + relationKey(rel.alias.empty() ? (!rel.table.name.empty() ? rel.table.name.back() : "") : rel.alias);
      if (tag.empty() || !seenRels.insert(tag).second) continue;
      depth0.push_back(RelEntry{&rel, definition(rel)});
    }
    if (depth0.size() < 2) return;

    auto colRef = [&](const VisibleRelation &rel, const std::string &col) -> std::string {
      if (rel.alias.empty()) return spelling(col, false);
      return relationPrefix(rel) + spelling(rel.alias, false) + "." + spelling(col, false);
    };
    auto tableNameOf = [](const VisibleRelation &rel, const std::shared_ptr<const TableDefinition> &def) -> std::string {
      if (def && !def->name.empty()) return def->name;
      if (!rel.table.name.empty()) return rel.table.name.back();
      return rel.alias;
    };
    auto tableSchemaOf = [](const VisibleRelation &rel, const std::shared_ptr<const TableDefinition> &def) -> std::string {
      if (def && !def->schema.empty()) return def->schema;
      if (rel.table.name.size() >= 2) return rel.table.name[rel.table.name.size() - 2];
      return rel.owner;
    };
    auto hasColumn = [&](const TableDefinition *def, const std::string &name) -> const ColumnDefinition * {
      if (!def) return nullptr;
      const auto k = columnKey(name);
      for (const auto &c : def->columns)
        if (columnKey(c.name) == k) return &c;
      return nullptr;
    };
    auto preferRightFirst = [&](const VisibleRelation &lhs, const VisibleRelation &rhs) -> bool {
      if (prefix.empty()) return false;
      const auto wanted = fold(prefix);
      const bool lhsMatch = fold(lhs.alias).rfind(wanted, 0) == 0;
      const bool rhsMatch = fold(rhs.alias).rfind(wanted, 0) == 0;
      return rhsMatch && !lhsMatch;
    };
    auto formatFk = [&](const VisibleRelation &ownerRel, const std::vector<std::string> &ownerCols,
                        const VisibleRelation &targetRel, const std::vector<std::string> &targetCols,
                        bool ownerFirst) -> std::string {
      std::string expr;
      for (std::size_t i = 0; i < ownerCols.size(); ++i) {
        if (i > 0) expr += " AND ";
        const std::string a = colRef(ownerRel, ownerCols[i]);
        const std::string b = colRef(targetRel, targetCols[i]);
        expr += ownerFirst ? (a + " = " + b) : (b + " = " + a);
      }
      return expr;
    };

    const std::size_t rhsIdx = depth0.size() - 1;
    std::set<std::pair<std::size_t, std::size_t>> fkMatchedPairs;
    auto tryFkDirection = [&](std::size_t idxA, std::size_t idxB) {
      const auto &relA = *depth0[idxA].rel;
      const auto &defA = depth0[idxA].def;
      const auto &relB = *depth0[idxB].rel;
      const auto &defB = depth0[idxB].def;
      if (!defA || defA->foreignKeys.empty()) return;
      const std::string nameB = tableNameOf(relB, defB);
      const std::string schemaB = tableSchemaOf(relB, defB);
      for (const auto &fk : defA->foreignKeys) {
        if (fk.columns.empty() || fk.columns.size() != fk.refColumns.size()) continue;
        if (relationKey(fk.refTable) != relationKey(nameB)) continue;
        if (!fk.refSchema.empty() && !schemaB.empty() && relationKey(fk.refSchema) != relationKey(schemaB))
          continue;
        bool allExist = true;
        for (std::size_t c = 0; c < fk.columns.size(); ++c) {
          if (!hasColumn(defA.get(), fk.columns[c]) || (defB && !hasColumn(defB.get(), fk.refColumns[c]))) {
            allExist = false;
            break;
          }
        }
        if (!allExist) continue;
        const bool aFirst = !preferRightFirst(relA, relB);
        const std::string expr = formatFk(relA, fk.columns, relB, fk.refColumns, aFirst);
        const std::string detail = fk.name.empty() ? std::string("FK join condition") : ("FK: " + fk.name);
        add(expr, expr, detail, CompletionKind::Snippet, 210);
        fkMatchedPairs.insert({std::min(idxA, idxB), std::max(idxA, idxB)});
      }
    };

    // Prioritize pairs involving the newly joined relation (rhsIdx), then earlier pairs if needed.
    for (std::size_t i = rhsIdx; i > 0;) {
      --i;
      tryFkDirection(rhsIdx, i);
      tryFkDirection(i, rhsIdx);
    }
    if (atConjunction) {
      for (std::size_t i = 0; i < rhsIdx; ++i)
        for (std::size_t j = i + 1; j < rhsIdx; ++j) {
          tryFkDirection(i, j);
          tryFkDirection(j, i);
        }
    }

    auto singularName = [](std::string name) -> std::string {
      if (name.size() > 3 && fold(name.substr(name.size() - 3)) == "IES")
        return name.substr(0, name.size() - 3) + "y";
      if (name.size() > 2 && (name.back() == 's' || name.back() == 'S') &&
          name[name.size() - 2] != 's' && name[name.size() - 2] != 'S')
        name.pop_back();
      return name;
    };
    auto primaryColumn = [&](const TableDefinition *def) -> std::string {
      if (!def) return {};
      if (def->primaryKeyKnown && def->primaryKey.size() == 1) return def->primaryKey.front();
      if (const auto *idCol = hasColumn(def, "id")) return idCol->name;
      return {};
    };
    auto compatibleTypes = [](ValueType a, ValueType b) {
      if (a == ValueType::Unknown || b == ValueType::Unknown) return true;
      if (a == b) return true;
      const bool numA = a == ValueType::Integer || a == ValueType::Decimal;
      const bool numB = b == ValueType::Integer || b == ValueType::Decimal;
      return numA && numB;
    };

    const auto &relRhs = *depth0[rhsIdx].rel;
    const auto &defRhs = depth0[rhsIdx].def;
    for (std::size_t i = rhsIdx; i > 0;) {
      --i;
      if (fkMatchedPairs.count({i, rhsIdx})) continue;
      const auto &relLhs = *depth0[i].rel;
      const auto &defLhs = depth0[i].def;
      if (!defLhs || !defRhs) continue;

      auto tryPkToFkName = [&](const VisibleRelation &pkRel, const TableDefinition &pkDef,
                               const VisibleRelation &fkRel, const TableDefinition &fkDef) {
        const std::string pk = primaryColumn(&pkDef);
        if (pk.empty()) return false;
        const std::string base = tableNameOf(pkRel, {});
        const std::string sing = singularName(base);
        const auto *pkCol = hasColumn(&pkDef, pk);
        std::vector<std::string> candidates;
        candidates.push_back(base + "_id");
        if (sing != base) candidates.push_back(sing + "_id");
        if (columnKey(pk) != "id") {
          candidates.push_back(base + "_" + pk);
          if (sing != base) candidates.push_back(sing + "_" + pk);
        }
        for (const auto &cand : candidates) {
          if (const auto *fkCol = hasColumn(&fkDef, cand)) {
            if (pkCol && !compatibleTypes(pkCol->type, fkCol->type)) continue;
            const bool pkFirst = !preferRightFirst(pkRel, fkRel);
            const std::string expr = pkFirst
                ? colRef(pkRel, pkCol ? pkCol->name : pk) + " = " + colRef(fkRel, fkCol->name)
                : colRef(fkRel, fkCol->name) + " = " + colRef(pkRel, pkCol ? pkCol->name : pk);
            add(expr, expr, "suggested join condition", CompletionKind::Snippet, 175);
            return true;
          }
        }
        return false;
      };

      bool matched = tryPkToFkName(relLhs, *defLhs, relRhs, *defRhs);
      matched = tryPkToFkName(relRhs, *defRhs, relLhs, *defLhs) || matched;
      if (!matched) {
        for (const auto &colA : defLhs->columns) {
          const auto fkName = fold(colA.name);
          if (fkName.size() <= 3 || fkName.compare(fkName.size() - 3, 3, "_ID") != 0) continue;
          if (const auto *colB = hasColumn(defRhs.get(), colA.name)) {
            if (!compatibleTypes(colA.type, colB->type)) continue;
            const std::string expr = colRef(relLhs, colA.name) + " = " + colRef(relRhs, colB->name);
            add(expr, expr, "suggested join condition", CompletionKind::Snippet, 170);
          }
        }
      }
    }
    if (fkMatchedPairs.empty() && source.size() <= 32768) {
      const auto &cstCtx = ensureCstContext();
      if (cstCtx.clause == CstClauseKind::JoinCondition) {
        for (const auto &hint : cstCtx.joinHints) {
          const std::string expr = spelling(hint.leftAlias, false) + "." + spelling(hint.leftColumn, false) +
                                   " = " + spelling(hint.rightAlias, false) + "." + spelling(hint.rightColumn, false);
          const std::string detail = hint.constraintName.empty() ? "suggested join condition"
                                                                 : ("FK: " + hint.constraintName);
          add(expr, expr, detail, CompletionKind::Snippet, hint.inferred ? 168 : 205);
        }
      }
    }
  }

void Completer::clickHouseInterpolationColumns() {
    if (!cursorQuery || !qualifier.empty() || parameterPrefix) return;
    const auto &query = *cursorQuery;
    std::set<std::string> used;
    const auto skipColumn = [&](const ModelExpression &expression) {
      if (expression.kind == ExprKind::Name && !expression.name.empty())
        used.insert(expression.name.back());
    };
    for (const auto &order : query.orderBy) {
      stop();
      if (!order.clickHouseFill) continue;
      const auto &key = query.expressions.at(order.expression);
      skipColumn(key);
      if (key.outputColumn && *key.outputColumn < query.projections.size()) {
        const auto &projection = query.projections[*key.outputColumn];
        used.insert(projection.alias);
        skipColumn(query.expressions.at(projection.expression));
      }
    }
    if (query.clickHouseInterpolation)
      for (const auto &item : query.clickHouseInterpolation->items) {
        stop();
        skipColumn(query.expressions.at(item.target));
      }
    std::map<std::string, unsigned> occurrences;
    std::size_t examined = 0;
    for (const auto &relation : visible) {
      if (const auto table = definition(relation)) {
        for (const auto &column : table->columns) {
          stop();
          if (examined == options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          ++examined;
          ++occurrences[column.name];
        }
      }
    }
    for (const auto &projection : query.projections) {
      stop();
      if (!projection.alias.empty() && !used.count(projection.alias))
        add(projection.alias, spelling(projection.alias, quotedPrefix), "SELECT output to interpolate",
            CompletionKind::Column, 140);
    }
    for (const auto &[column, count] : occurrences)
      if (count == 1 && !used.count(column))
        add(column, spelling(column, quotedPrefix), "column to interpolate", CompletionKind::Column, 130);
  }

auto Completer::groupingAlias(ExprId root, bool groupKey,
                              const std::set<std::string> &partialSources) -> bool {
    std::vector<ExprId> pending{root};
    for (std::size_t visits = 0; !pending.empty(); ++visits) {
      if (visits == 128) return false;
      stop();
      const auto id = pending.back();
      pending.pop_back();
      const auto &expr = cursorQuery->expressions.at(id);
      if (expr.query || expr.extraOrEmpty().window || expr.localSymbol || expr.outputColumn) return false;
      switch (expr.kind) {
      case ExprKind::Name:
        if (expr.binding) {
          if (expr.binding->scope != cursorQuery->id) return false;
        } else if (!expr.extraOrEmpty().coalescedBindings.empty()) {
          if (std::any_of(expr.extraOrEmpty().coalescedBindings.begin(), expr.extraOrEmpty().coalescedBindings.end(),
                          [&](const auto &column) { return column.scope != cursorQuery->id; })) return false;
        } else {
          // Only explicit outputs of this block are candidates while the
          // input catalog is pending. Never admit an unknown qualifier.
          if (partialSources.empty() || expr.extraOrEmpty().rowBinding || expr.name.empty() || expr.name.size() > 2 ||
              (expr.name.size() == 2 && !partialSources.count(relationKey(expr.name.front())))) return false;
        }
        break;
      case ExprKind::Call: {
        const auto kind = callKind(expr, dialect);
        if (kind != RoutineKind::Scalar && (groupKey || kind != RoutineKind::Aggregate)) return false;
        break;
      }
      case ExprKind::Star:
        if (groupKey || id == root) return false;
        break;
      case ExprKind::Number: case ExprKind::String: case ExprKind::Null: case ExprKind::TypedLiteral:
      case ExprKind::Binary: case ExprKind::Unary: case ExprKind::Cast: case ExprKind::TypeAnnotation: case ExprKind::Case:
      case ExprKind::IsNull: case ExprKind::Between: case ExprKind::In:
        break;
      case ExprKind::Boolean: case ExprKind::TruthTest: case ExprKind::LikeEscape:
        if (!mysql(dialect)) return false;
        break;
      default: return false;
      }
      pending.insert(pending.end(), expr.operands.begin(), expr.operands.end());
    }
    return true;
  }

void Completer::exasolLocalAliases() {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select) return;
    if (cursorQuery->projections.size() > options.maxCatalogEntries) {
      result.truncated = true;
      return;
    }
    std::map<std::string_view, const ModelExpression *> members;
    for (const auto &projection : cursorQuery->projections) {
      stop();
      const auto &expression = cursorQuery->expressions.at(projection.expression);
      const auto name = exasolProjectionName(projection, expression);
      if (name.empty()) continue;
      const auto [it, inserted] = members.emplace(name, &expression);
      if (!inserted) it->second = nullptr;
    }
    for (const auto &[name, value] : members) {
      stop();
      if (!value) continue;
      const std::string alias(name);
      add(alias, spelling(alias, quotedPrefix), "SELECT alias in the current Exasol query", CompletionKind::Alias, 155);
    }
  }

void Completer::outputAliases() {
    for (const auto &name : clickHouseAliases)
      add(name, spelling(name, quotedPrefix), "ClickHouse scalar WITH alias", CompletionKind::Column, 146);
    if (aliasClause == AliasClause::None) return;
    if (cursorQuery->mySqlQueryGroup) {
      const auto &output = cursorQuery->tables.front().definition;
      if (!output) return;
      ColumnBudget budget(*this);
      std::map<std::string, std::size_t> counts;
      for (const auto &column : output->columns) {
        if (!budget.visit()) return; // Unseen labels could be duplicates.
        ++counts[fold(column.name)];
      }
      for (const auto &column : output->columns) {
        stop();
        if (!column.name.empty() && counts.at(fold(column.name)) == 1 && budget.accept(column.name))
          add(column.name, spelling(column.name, quotedPrefix), "parenthesized query output", CompletionKind::Column, 145);
      }
      return;
    }
    const bool grouping = aliasClause == AliasClause::GroupBy;
    const bool having = aliasClause == AliasClause::Having;
    const bool oracleGrouping = dialect == Dialect::Oracle && (grouping || having);
    const bool nativePg = dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None;
    const bool expressionGrouping = oracleGrouping || (mysql(dialect) && (grouping || having)) ||
                                    (nativePg && grouping);
    const bool oraclePositions = oracleGrouping && grouping && !quotedPrefix &&
        cursorQuery->context.oracleGroupByPositionEnabled &&
        featureStatus(dialect, options.language, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available &&
        std::none_of(cursorQuery->projections.begin(), cursorQuery->projections.end(), [&](const auto &p) {
          return cursorQuery->expressions.at(p.expression).kind == ExprKind::Star;
        });
    const auto nameKey = [&](const std::string &name) { return joinColumnKey(name); };
    const auto implicit = nativePg
        ? postgresExpressionLabels(*cursorQuery, options.language.postgresAtLeast(14), [&] { stop(); })
        : std::vector<std::string>{};
    const auto labelAt = [&](std::size_t index) -> const std::string & {
      const auto &alias = cursorQuery->projections[index].alias;
      return nativePg && alias.empty() ? implicit[index] : alias;
    };
    std::map<std::string, std::size_t> counts, firstTarget;
    for (std::size_t i = 0; i < cursorQuery->projections.size(); ++i) {
      stop();
      const auto &projection = cursorQuery->projections[i];
      if (projection.compositeFields) {
        for (const auto &field : projection.compositeFields->columns)
          ++counts[nameKey(field.name)];
      } else if (!labelAt(i).empty()) {
        const auto label = nameKey(labelAt(i));
        if (nativePg) {
          const auto [first, inserted] = firstTarget.try_emplace(label, i);
          if (!inserted && counts[label] == 1 && postgresSameTarget(*cursorQuery, first->second, i))
            continue;
        }
        ++counts[label];
      }
    }
    std::set<std::string> inputNames, partialSources;
    if (grouping || having) {
      // HAVING prefers actual grouped inputs. An ungrouped column can
      // share its spelling with a projected aggregate.
      const bool groupedInputsOnly = having && mysql(dialect);
      if (groupedInputsOnly)
        for (auto id : cursorQuery->groupBy) {
          stop();
          const auto &group = cursorQuery->expressions.at(id);
          if ((group.binding || !group.extraOrEmpty().coalescedBindings.empty()) && !group.name.empty())
            inputNames.insert(nameKey(group.name.back()));
        }
      // Input lookup is for precedence only. A wide join must not consume
      // the candidate budget before we reach the first SELECT output.
      ColumnBudget inputs(*this);
      for (const auto &table : cursorQuery->tables) {
        stop();
        if (!table.definition || !table.definition->complete) {
          if (dialect != Dialect::MySQL || options.language.extension != SqlExtension::None) return;
          const auto alias = table.alias.empty() && !table.name.empty() ? table.name.back() : table.alias;
          partialSources.insert(relationKey(alias));
        }
        if (groupedInputsOnly || !table.definition) continue;
        for (const auto &column : table.definition->columns) {
          if (!inputs.visit()) return;
          auto key = nameKey(column.name);
          if (counts.count(key)) inputNames.insert(std::move(key));
        }
      }
    }
    ColumnBudget labels(*this);
    for (std::size_t index = 0; index < cursorQuery->projections.size(); ++index) {
      stop();
      const auto &projection = cursorQuery->projections[index];
      if (projection.compositeFields) {
        for (const auto &field : projection.compositeFields->columns) {
          stop();
          if (!labels.visit()) return;
          const auto key = nameKey(field.name);
          if (counts[key] == 1 && !inputNames.count(key) && labels.accept(field.name))
            add(field.name, spelling(field.name, quotedPrefix), "expanded output field", CompletionKind::Alias, 146);
        }
        continue;
      }
      const auto &label = labelAt(index);
      if (label.empty() && !oraclePositions) continue;
      if (nativePg && projection.alias.empty() && label == "?column?" && !quotedPrefix) continue;
      if (!labels.visit()) break;
      if (!oraclePositions && !labels.accept(label)) continue;
      if (expressionGrouping && !groupingAlias(projection.expression, grouping, partialSources)) continue;
      if (oraclePositions) {
        const auto ordinal = std::to_string(index + 1);
        add(ordinal, ordinal, projection.alias.empty() ? "SELECT output position" :
            "SELECT output position · " + projection.alias, CompletionKind::Keyword, 139);
      }
      if (label.empty()) continue;
      const auto name = nameKey(label);
      if (counts.at(name) > 1 || inputNames.count(name) ||
          (nativePg && firstTarget.at(name) != index)) continue;
      const auto &expr = cursorQuery->expressions.at(projection.expression);
      // Grouping keys must resolve to an eligible scalar projection.
      if (grouping && !expressionGrouping &&
          (expr.kind != ExprKind::Name || !expr.binding || expr.binding->scope != cursorQuery->id))
        continue;
      // ORDER BY sees implicit PostgreSQL output labels before the input
      // columns. Prefer the actual projected source when an identically
      // named column also exists in a join. Never qualify a written alias,
      // a merged USING key, an expression result or a set-operation label.
      if (nativePg && options.qualifyColumnsWithAlias && aliasClause == AliasClause::OrderBy &&
          !cursorQuery->setOperation && projection.alias.empty() && expr.kind == ExprKind::Name &&
          expr.binding && expr.binding->scope == cursorQuery->id && expr.extraOrEmpty().coalescedBindings.empty() &&
          expr.binding->table < cursorQuery->tables.size()) {
        const auto &sourceTable = cursorQuery->tables[expr.binding->table];
        if (!sourceTable.alias.empty() && !sourceTable.pseudo && !sourceTable.inferredFunctionAlias &&
            sourceTable.definition && expr.binding->column < sourceTable.definition->columns.size()) {
          const auto &column = sourceTable.definition->columns[expr.binding->column];
          if (label == column.name && !column.hidden) {
            add(sourceTable.alias + "." + label, spelling(sourceTable.alias) + "." + spelling(label, quotedPrefix),
                "SELECT output · " + std::string(valueTypeName(expr.type)), CompletionKind::Column, 145,
                std::string::npos, 0, result.replacement, label, column.comment);
            continue;
          }
        }
      }
      const bool pending = !partialSources.empty();
      add(label, spelling(label, quotedPrefix),
          std::string(pending ? "SELECT output · input names incomplete · " : "SELECT output · ") +
              valueTypeName(expr.type), CompletionKind::Column, pending ? 115 : 145);
    }
  }

auto Completer::matchesTablePath(const ModelTable &table, const std::string &alias,
                        const std::vector<std::string> &parts, std::size_t count) const -> bool {
    const auto equal = [&](const std::string &a, const std::string &b) {
      return relationKey(a) == relationKey(b) || (catalog && catalog->relationNameEquals(a, b));
    };
    if (dialect == Dialect::Trino && count > 1)
      return detail::matchesTrinoTablePath(table, names, parts, count, equal);
    if (names.olapCatalogs && (count == 2 || count == 3)) {
      const auto path = detail::olapTablePath(table, &names);
      return !path.database.empty() && equal(parts[count - 1], alias) &&
             equal(parts[count - 2], std::string(path.database)) &&
             (count == 2 || (!path.catalog.empty() && equal(parts.front(), std::string(path.catalog))));
    }
    if (count == 2 && table.name.size() == 1 && equal(parts[1], alias)) {
      const auto owner = detail::baseTableOwner(dialect, options.language.extension, table);
      if (!owner.empty() && equal(parts.front(), std::string(owner))) return true;
    }
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None && count == 2 &&
        oracleSchemaQualifiedRelation(table, {parts[0], parts[1]})) return true;
    return table.alias.empty() && count == table.name.size() &&
           std::equal(parts.begin(), parts.begin() + count, table.name.begin(), equal);
  }

void Completer::columns() {
    if (trinoRowCompletion) {
      if (parameterPrefix) return;
      if (!quotedPrefix && cursorQuery && (options.language.extension == SqlExtension::None ||
          options.language.extension == SqlExtension::PrestoSql) &&
          std::any_of(cursorQuery->projections.begin(), cursorQuery->projections.end(), [&](const auto &item) {
            const auto &projection = cursorQuery->expressions.at(item.expression);
            return projection.origin.begin <= cursor && cursor <= projection.origin.end;
          }))
        add("*", "*", "Expand all ROW fields", CompletionKind::Keyword, 158);
      const auto &row = *trinoRowCompletion;
      std::map<std::string, std::size_t> counts;
      for (const auto &name : row.names)
        if (!name.empty()) ++counts[asciiUpper(name)];
      for (std::size_t i = 0; i < row.names.size(); ++i) {
        const auto &name = row.names[i];
        if (!name.empty() && counts.at(asciiUpper(name)) == 1)
          add(name, spelling(name, quotedPrefix),
              std::string(dialect == Dialect::Trino ? "Trino ROW field · " : "Struct field · ") +
                  (i < row.fields.size() ? std::string(valueTypeName(valueCategory(row.fields.at(i)))) : std::string("field")),
              CompletionKind::Column, 160);
      }
      return;
    }
    if (mySqlTransitionQualifier()) return;
    struct Column {
      std::string name;
      const VisibleRelation *source;
      ValueType type;
      bool qualifiedOnly;
      std::size_t depth;
      std::string comment;
      bool ambiguous = false;
      bool cached = false;
      bool primary = false;
      bool indexed = false;
      TypeFamily family = TypeFamily::Unknown;
    };
    std::vector<Column> columns;
    // Visible relations are visited from the current SELECT outwards.
    // Only siblings compete for a bare name. More distant rows can still
    // be addressed through their alias, never through a made-up qualifier.
    struct Nearest {
      std::size_t depth, count;
    };
    std::map<std::string, Nearest> nearest;
    std::set<std::pair<std::size_t, std::string>> incompleteSiblings;
    // An unknown inner row can bind a bare reference before a known
    // outer row. Only the nearest incomplete scope matters. A partial
    // table does not conflict with its own positively known fields.
    const VisibleRelation *nearestPartial = nullptr;
    bool multiplePartial = false;
    const bool selectExpression = qualifier.empty() &&
        ((expressionSlot && cursorQuery && cursorQuery->kind == StatementKind::Select &&
          !cursorQuery->mySqlQueryGroup) ||
         (partialSelectExpression && expect == Expect::Expression));
    const auto observe = [&](const std::string &name, std::size_t depth) {
      auto &group = nearest.try_emplace(columnKey(name), Nearest{depth, 0}).first->second;
      if (group.depth == depth) ++group.count;
    };
    std::set<std::string> locals;
    if (routineQueryContext && routineQueryContext->localPolicy != LocalNamePolicy::PreferColumns &&
        qualifier.empty())
      for (const auto &local : routineQueryContext->localSymbols())
        if (local.name.size() == 1) locals.insert(key(local.name.front()));
    using Site = SqlServerFullTextCompletion;
    const auto site = nameSite.sqlServerFullText;
    const bool mySqlFullText = nameSite.mySqlFullText == MySqlFullTextCompletion::Column;
    const bool fullTextColumn = mySqlFullText || site != Site::None;
    const bool property = site == Site::PropertyColumn;
    const auto matches = [&](const VisibleRelation &relation, const std::vector<std::string> &parts,
                             std::size_t count) {
      // INSERTED and DELETED have grammar-defined names even in CS databases.
      if (count == 1 && dialect == Dialect::SQLServer && relation.table.pseudo)
        return fold(parts.front()) == fold(relation.alias);
      if (count == 1)
        return (dialect != Dialect::PostgreSQL || relation.owner.empty()) &&
               (relationKey(parts.front()) == relationKey(relation.alias) ||
                (catalog && catalog->relationNameEquals(parts.front(), relation.alias)));
      return matchesTablePath(relation.table, relation.alias, parts, count);
    };
    const auto &first = mySqlFullText ? nameSite.mySqlFullTextFirstColumn : nameSite.sqlServerFullTextFirstColumn;
    const VisibleRelation *preferred = nullptr;
    if ((site == Site::Column || mySqlFullText) && !first.empty()) {
      // Both CONTAINS and MATCH require the same table throughout a list.
      // The first column may be unqualified and beyond the candidate limit.
      const auto lookupLimit = std::max(options.maxCatalogEntries, options.language.limits.inferredColumns);
      std::size_t inspected = 0;
      for (const auto &relation : visible) {
        stop();
        if (first.size() > 1) {
          if (!matches(relation, first, first.size() - 1)) continue;
        } else {
          const auto table = definition(relation);
          if (!table || !table->complete) {
            preferred = nullptr;
            break;
          }
          bool found = false;
          for (const auto &column : table->columns) {
            if ((inspected & 127u) == 0) stop();
            if (++inspected > lookupLimit) {
              result.truncated = true;
              return;
            }
            if (columnKey(column.name) == columnKey(first.front())) {
              found = true;
              break;
            }
          }
          if (!found) continue;
        }
        if (preferred) {
          preferred = nullptr;
          break;
        }
        preferred = &relation;
      }
      // An unresolved qualifier or ambiguous first column must not widen
      // a full-text list to unrelated joined tables.
      if (!preferred && (first.size() > 1 || visible.size() > 1)) return;
    }
    ColumnBudget budget(*this);
    // A prefix can match the alias in "u.id". Count the other relations'
    // columns too, otherwise a shared id appears unique and loses its prefix.
    const bool includeAliases = qualifier.empty() && !budget.wanted.empty() &&
        std::any_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return fold(relation.alias).rfind(budget.wanted, 0) == 0 ||
                 (!relation.owner.empty() && fold(relation.owner).rfind(budget.wanted, 0) == 0);
        });
    for (const auto &relation : visible) {
      stop();
      if (!qualifier.empty() && !matches(relation, qualifier, qualifier.size())) continue;
      auto table = definition(relation);
      if (!table || !table->complete) {
        if (!relation.owner.empty())
          incompleteSiblings.emplace(relation.depth, relationKey(relation.alias));
        if (selectExpression && !fullTextColumn && !relation.table.pseudo && !relation.table.rowVersion) {
          if (!nearestPartial || relation.depth < nearestPartial->depth) {
            nearestPartial = &relation;
            multiplePartial = false;
          } else if (relation.depth == nearestPartial->depth) {
            multiplePartial = true;
          }
        }
      }
      if (relation.table.oracleFlashback && relation.table.oracleFlashback->versions) {
        for (const auto name : oracleVersionColumnNames()) {
          if (table && std::any_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                return column.name == name;
              })) continue;
          if (columns.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          std::string spelling(name);
          observe(spelling, relation.depth);
          const auto type = oracleVersionColumnType(name);
          columns.push_back({std::move(spelling), &relation, type ? valueCategory(*type) : ValueType::Unknown, false, relation.depth, {}});
        }
      }
      if (!table) {
        // Use unverified names only for expression suggestions, never for
        // target lists, star expansion, full text indexes or writable fields.
        const auto &source = relation.table;
        const bool oracleAlias = dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
            qualifier.size() == 1 && !source.alias.empty() && !source.oracleDatabaseLink &&
            source.oracleSynonym == OracleSynonymResolution::None && !source.oracleRowSource &&
            !source.oracleFlashback && !source.pivot && !source.unpivot && !source.rowMatch;
        if (!catalog || (!mysql(dialect) && !oracleAlias) || fullTextColumn || expect != Expect::Expression ||
            nameSite.mySqlMember != MySqlMemberCompletion::None || source.query || source.workingTableOf ||
            source.name.empty() || source.pseudo || source.mysqlDual || source.rowVersion ||
            source.jsonTable || source.tiDbSnapshot || source.doltRevision || !source.columnAliases.empty() ||
            relation.incomingRow) continue;
        const auto shadows = [&](const std::string &cte) {
          return relationKey(cte) == relationKey(source.name.front());
        };
        if (source.name.size() == 1 && (std::any_of(ctes.begin(), ctes.end(), shadows) ||
            std::any_of(nameSite.ctes.begin(), nameSite.ctes.end(), shadows))) continue;
        catalog->visitCachedColumnNames(names, source.name, [&](std::string name) {
          if (!budget.visit()) return false;
          if (budget.accept(name, includeAliases)) {
            observe(name, relation.depth);
            columns.push_back({std::move(name), &relation, ValueType::Unknown, false, relation.depth, {}, false, true});
          }
          return true;
        });
        continue;
      }
      const bool qualifiedOnly = relation.table.rowVersion ||
          (relation.table.pseudo && relation.alias == "excluded" &&
           (dialect == Dialect::SQLite || dialect == Dialect::PostgreSQL));
      // PostgreSQL permits duplicate output labels. Qualifying such a
      // label by this same relation still leaves an ambiguous reference.
      const bool checkLabels = dialect == Dialect::PostgreSQL &&
          (relation.table.query || !relation.table.columnAliases.empty());
      std::map<std::string_view, std::size_t> positions;
      const auto primary = !relation.table.query && !relation.table.pseudo &&
              relation.table.columnAliases.empty() && !relation.incomingRow
          ? completionPrimaryKey(*table) : std::set<std::string>{};
      std::set<std::string> indexedLeading;
      if (!relation.table.query && !relation.table.pseudo &&
          relation.table.columnAliases.empty() && !relation.incomingRow) {
        for (const auto &idx : table->indexPrefixes)
          if (!idx.empty()) indexedLeading.insert(columnKey(idx.front()));
      }
      for (const auto &col : table->columns) {
        if (!budget.visit()) break;
        if (!budget.accept(col.name, includeAliases)) {
          if (checkLabels) {
            const auto duplicate = positions.find(col.name);
            if (duplicate != positions.end()) columns[duplicate->second].ambiguous = true;
          }
          continue;
        }
        if (!qualifiedOnly) observe(col.name, relation.depth);
        if (expect == Expect::JoinedUpdateColumn && col.mysqlGenerated != MySqlGeneratedStorage::Ordinary &&
            prefix.empty()) continue;
        if (nameSite.mySqlMember == MySqlMemberCompletion::Document &&
            (col.type == ValueType::Integer || col.type == ValueType::Decimal || col.type == ValueType::Boolean))
          continue;
        if (fullTextColumn && ((preferred && preferred != &relation) ||
              !(mySqlFullText ? possibleMySqlFullTextColumn(col.type, col.sqlType.get())
                              : possibleSqlServerFullTextColumn(col.type, col.sqlType.get()))))
          continue;
        if (checkLabels) {
          const auto [first, fresh] = positions.emplace(col.name, columns.size());
          if (!fresh) {
            columns[first->second].ambiguous = true;
            continue;
          }
        }
        const bool keyField = !primary.empty() && primary.count(columnKey(col.name));
        const bool idxField = !indexedLeading.empty() && indexedLeading.count(columnKey(col.name));
        const TypeFamily colFamily = col.sqlType ? col.sqlType->family : TypeFamily::Unknown;
        columns.push_back({col.name, &relation, col.type, qualifiedOnly, relation.depth, col.comment,
                           false, false, keyField, idxField, colFamily});
      }
    }
    const bool sqliteSharedSource = dialect == Dialect::SQLite && qualifier.size() == 1 &&
        !visible.empty() && visible.front().depth == 0 && !visible.front().owner.empty() &&
        std::all_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return relation.depth || key(relation.alias) == key(qualifier.front());
        });
    if (!fullTextColumn && (qualifier.empty() || sqliteSharedSource) && !result.truncated &&
        nameSite.mySqlMember == MySqlMemberCompletion::None)
      mergedJoinColumns(locals);
    const auto expectedType = expect == Expect::Expression ? expectedComparisonType() : std::nullopt;
    const auto isNumeric = [](ValueType cat, TypeFamily fam) {
      return cat == ValueType::Integer || cat == ValueType::Decimal ||
             fam == TypeFamily::Integer || fam == TypeFamily::Numeric ||
             fam == TypeFamily::Decimal || fam == TypeFamily::Floating;
    };
    const auto isTemporal = [](TypeFamily fam) {
      return fam == TypeFamily::Date || fam == TypeFamily::Time || fam == TypeFamily::Timestamp;
    };
    const auto typesMatch = [&](const ExpectedComparisonType &expected, const Column &cand) {
      if (expected.family != TypeFamily::Unknown && cand.family != TypeFamily::Unknown) {
        if (expected.family == cand.family) return true;
        return isNumeric(expected.category, expected.family) && isNumeric(cand.type, cand.family);
      }
      if (isTemporal(expected.family) || isTemporal(cand.family)) return false;
      if (expected.category == ValueType::Unknown || cand.type == ValueType::Unknown) return false;
      if (expected.category == cand.type) return true;
      return isNumeric(expected.category, expected.family) && isNumeric(cand.type, cand.family);
    };
    for (const auto &col : columns) {
      if (col.ambiguous || col.name.empty()) continue;
      const auto slot = columnKey(col.name);
      const auto group = nearest.find(slot);
      const bool outer = group != nearest.end() && group->second.depth != col.depth;
      const bool shadowed = outer || (group != nearest.end() && group->second.count > 1);
      const auto &relation = *col.source;
      if (expect == Expect::JoinedUpdateColumn &&
          (relation.depth || relation.table.query || relation.table.pseudo ||
           assignedJoinColumns.count({relation.table.sourceNameOrigin.begin, slot}))) continue;
      // A missing sibling snapshot cannot prove that a short name is unique.
      const bool incomplete = !relation.owner.empty() && incompleteSiblings.count({relation.depth, relationKey(relation.alias)});
      if (outer && !qualifier.empty()) continue;
      if (qualifier.size() == 1 && !relation.owner.empty() && (shadowed || budget.truncated || incomplete)) continue;
      const bool mayBeShadowed = nearestPartial && nearestPartial->depth <= col.depth &&
          (nearestPartial != col.source || multiplePartial);
      const bool required = col.qualifiedOnly || sqlServerOutput || shadowed || incomplete || mayBeShadowed ||
          (((fullTextColumn && result.truncated) || budget.truncated) && visible.size() > 1) || locals.count(slot);
      // The display alias can fall back to a table name. Only the bound
      // table knows whether the query actually declared an alias.
      const bool preferAlias = options.qualifyColumnsWithAlias && selectExpression && !fullTextColumn &&
          !relation.table.alias.empty() && !relation.table.inferredFunctionAlias && !relation.table.pseudo;
      const bool qualified = qualifier.empty() && (required || preferAlias);
      if (qualified && (property || relation.alias.empty())) continue;
      const auto name = spelling(col.name, quotedPrefix);
      const auto sourceName = (relation.catalogOwner.empty() ? "" : relation.catalogOwner + ".") +
          (relation.owner.empty() ? relation.alias : relation.owner + "." + relation.alias);
      const auto label = qualified ? sourceName + "." + col.name : col.name;
      const auto insert = qualified ? relationPrefix(relation) + spelling(relation.alias) + "." + name : name;
      // At equal prefix quality prefer the current query block to an
      // outer row. A primary key breaks ties inside that block. Do not
      // move fuzzy hits above stronger matches or promote stale names.
      int priority = col.cached ? 110 : 130;
      const bool cleanMatch = !col.cached && expect == Expect::Expression &&
          (prefix.empty() || nameMatch(col.name, budget.wanted, false, false));
      if (cleanMatch) {
        if (mysql(dialect)) {
          if (!col.depth || !qualifier.empty()) priority += 2;
          if (col.primary) ++priority;
        }
        if (expectedType && typesMatch(*expectedType, col))
          priority += prefix.empty() ? 18 : 8;
        if (col.primary)
          priority += prefix.empty() ? 8 : 4;
        else if (col.indexed)
          priority += prefix.empty() ? 6 : 3;
      }
      // For required qualifiers keep alias-prefix matching as a fallback,
      // but prefer the actual field name when it includes literal dots.
      const bool rawName = !qualified || !required ||
          (col.name.find('.') != std::string::npos && nameMatch(col.name, budget.wanted, true, false));
      add(label, insert, (sourceName.empty() ? "derived column" : sourceName) + " · " +
              (col.cached ? "cached" : valueTypeName(col.type)) +
              (col.primary ? " · primary key" : (col.indexed ? " · IDX" : "")),
          CompletionKind::Column, priority, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)},
          rawName ? std::string_view(col.name) : std::string_view{}, col.comment);
    }

    const bool hasAnyVisibleCatalogCols = std::any_of(
        visible.begin(), visible.end(), [](const VisibleRelation &rel) {
          return rel.table.definition && !rel.table.definition->columns.empty();
        });
    if (qualifier.empty() && !fullTextColumn && !result.truncated &&
        columns.empty() && !hasAnyVisibleCatalogCols) {
      bool inOrderByTopLevel = partialOrderOrGroupClause;
      std::optional<std::size_t> nearestSelectIdx;
      std::vector<std::size_t> beforeDepth(before.size(), 0);
      {
        std::size_t d = 0;
        for (std::size_t bi = 0; bi < before.size(); ++bi) {
          beforeDepth[bi] = d;
          if (isSymbol(before[bi], "(")) ++d;
          else if (isSymbol(before[bi], ")") && d > 0) --d;
        }
        const std::size_t caretDepth = d;
        bool insideWindowOver = false;
        for (std::size_t oi = before.size(); oi > 0;) {
          --oi;
          if (beforeDepth[oi] < caretDepth && isSymbol(before[oi], "(")) {
            std::size_t prev = oi;
            while (prev > 0 && before[prev - 1].kind == TokenKind::Comment)
              --prev;
            if (prev > 0 && before[prev - 1].kind == TokenKind::Word &&
                fold(before[prev - 1].value) == "OVER") {
              insideWindowOver = true;
            }
            break;
          }
        }
        if (insideWindowOver) {
          inOrderByTopLevel = false;
        } else {
          bool sawBy = false;
          for (std::size_t bi = before.size(); bi > 0;) {
            const auto &t = before[--bi];
            if (t.kind == TokenKind::Comment || beforeDepth[bi] != caretDepth)
              continue;
            if (isSymbol(t, ";"))
              break;
            if (t.kind == TokenKind::Word) {
              const auto kw = fold(t.value);
              if (kw == "SELECT") {
                nearestSelectIdx = bi;
                break;
              }
              if (kw == "ORDER" && sawBy) {
                inOrderByTopLevel = true;
              } else if (kw == "GROUP" || kw == "HAVING" || kw == "WHERE" || kw == "FROM" ||
                         kw == "VALUES" || kw == "FETCH" || kw == "LIMIT" || kw == "OFFSET" ||
                         kw == "ON" || kw == "SET") {
                sawBy = false;
              }
              sawBy = (kw == "BY");
            } else {
              sawBy = false;
            }
          }
        }
      }

      if (inOrderByTopLevel) {
        std::set<std::string> emittedColKeys;
        for (const auto &col : columns) {
          if (!col.name.empty())
            emittedColKeys.insert(columnKey(col.name));
        }
        std::vector<std::string> projNames;
        if (cursorQuery && cursorQuery->kind == StatementKind::Select) {
          for (const auto &proj : cursorQuery->projections) {
            if (!proj.alias.empty()) {
              projNames.push_back(proj.alias);
            } else if (proj.expression < cursorQuery->expressions.size()) {
              const auto &pe = cursorQuery->expressions[proj.expression];
              if (pe.kind == ExprKind::Name && !pe.name.empty())
                projNames.push_back(pe.name.back());
            }
          }
        }
        for (const auto &pn : partialProjectionNames)
          projNames.push_back(pn);

        if (projNames.empty() && nearestSelectIdx) {
          const std::size_t selectDepth = beforeDepth[*nearestSelectIdx];
          auto skipComments = [&](std::size_t idx) {
            while (idx < before.size() && before[idx].kind == TokenKind::Comment)
              ++idx;
            return idx;
          };
          std::size_t p = skipComments(*nearestSelectIdx + 1);
          while (p < before.size() && beforeDepth[p] == selectDepth &&
                 before[p].kind == TokenKind::Word) {
            const auto kw = fold(before[p].value);
            if (kw == "ALL" || kw == "DISTINCT" || kw == "DISTINCTROW" ||
                kw == "STRAIGHT_JOIN" || kw == "SQL_CALC_FOUND_ROWS" ||
                kw == "HIGH_PRIORITY") {
              p = skipComments(p + 1);
              continue;
            }
            if (kw == "TOP") {
              p = skipComments(p + 1);
              if (p < before.size() && isSymbol(before[p], "(")) {
                int pd = 1;
                ++p;
                while (p < before.size() && pd > 0) {
                  if (isSymbol(before[p], "(")) ++pd;
                  else if (isSymbol(before[p], ")")) --pd;
                  ++p;
                }
              } else if (p < before.size()) {
                ++p;
              }
              p = skipComments(p);
              if (p < before.size() && wordAt(before, p, "PERCENT"))
                p = skipComments(p + 1);
              if (p < before.size() && wordAt(before, p, "WITH")) {
                p = skipComments(p + 1);
                if (p < before.size() && wordAt(before, p, "TIES"))
                  p = skipComments(p + 1);
              }
              continue;
            }
            if (kw == "FIRST" || kw == "SKIP") {
              p = skipComments(p + 1);
              if (p < before.size())
                p = skipComments(p + 1);
              continue;
            }
            break;
          }

          static const std::set<std::string> nonProjIdentKeywords = {
              "NULL", "TRUE", "FALSE", "END", "CASE", "THEN", "ELSE", "WHEN",
              "FROM", "INTO", "WHERE", "GROUP", "HAVING", "ORDER", "UNION",
              "INTERSECT", "EXCEPT", "MINUS", "AS", "AND", "OR", "NOT", "IS",
              "IN", "BETWEEN", "LIKE", "ASC", "DESC", "NULLS", "FIRST", "LAST"};
          std::optional<Token> itemLastTok;
          for (; p < before.size(); ++p) {
            if (before[p].kind == TokenKind::Comment)
              continue;
            if (beforeDepth[p] < selectDepth)
              break;
            if (beforeDepth[p] == selectDepth) {
              if (isSymbol(before[p], ";"))
                break;
              if (before[p].kind == TokenKind::Word) {
                const auto kw = fold(before[p].value);
                if (kw == "FROM" || kw == "INTO" || kw == "WHERE" || kw == "GROUP" ||
                    kw == "HAVING" || kw == "ORDER" || kw == "UNION" ||
                    kw == "INTERSECT" || kw == "EXCEPT" || kw == "MINUS") {
                  break;
                }
              }
              if (isSymbol(before[p], ",")) {
                if (itemLastTok && ident(*itemLastTok)) {
                  const auto kw = itemLastTok->kind == TokenKind::Word
                                      ? fold(itemLastTok->value)
                                      : std::string{};
                  if (itemLastTok->kind == TokenKind::Identifier ||
                      !nonProjIdentKeywords.count(kw)) {
                    projNames.push_back(itemLastTok->value);
                  }
                }
                itemLastTok.reset();
                continue;
              }
              itemLastTok = before[p];
            }
          }
          if (itemLastTok && ident(*itemLastTok)) {
            const auto kw = itemLastTok->kind == TokenKind::Word
                                ? fold(itemLastTok->value)
                                : std::string{};
            if (itemLastTok->kind == TokenKind::Identifier ||
                !nonProjIdentKeywords.count(kw)) {
              projNames.push_back(itemLastTok->value);
            }
          }
        }

        std::map<std::string, std::size_t> projCounts;
        for (const auto &rawProj : projNames) {
          if (!rawProj.empty())
            ++projCounts[columnKey(rawProj)];
        }
        for (const auto &rawProj : projNames) {
          if (rawProj.empty())
            continue;
          const auto ck = columnKey(rawProj);
          if (projCounts[ck] > 1 || !emittedColKeys.insert(ck).second)
            continue;
          add(rawProj, spelling(rawProj, quotedPrefix), "SELECT projection",
              CompletionKind::Column, 132);
        }
      }
    }

    if (qualifier.empty() && !property) relationAliases(preferred, fullTextColumn);
  }

void Completer::relationAliases(const VisibleRelation *preferred, bool fullTextColumn) {
    for (const auto &relation : visible) {
      if (relation.alias.empty() || (preferred && preferred != &relation)) continue;
      if (expect == Expect::JoinedUpdateColumn) {
        if (!relation.depth && !relation.table.query && !relation.table.pseudo) {
          const auto owner = relationPrefix(relation);
          add(owner + relation.alias, owner + spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
              "update target", CompletionKind::Alias, 115);
        }
        continue;
      }
      if (!relation.owner.empty())
        add((relation.catalogOwner.empty() ? "" : relation.catalogOwner + ".") + relation.owner + "." + relation.alias,
            relationPrefix(relation, quotedPrefix) + spelling(relation.alias),
            "qualified table", CompletionKind::Alias, 115);
      else if (fullTextColumn)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            "full-text source alias", CompletionKind::Alias, 105);
      else if (sqlServerOutput)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(), "OUTPUT row", CompletionKind::Alias, 145);
      else if (relation.table.rowVersion)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            *relation.table.rowVersion == DmlRowVersion::Old ? "previous row" : "current row", CompletionKind::Alias, 145);
      else if (relation.table.pseudo && relation.alias == "excluded" &&
               (dialect == Dialect::SQLite || dialect == Dialect::PostgreSQL))
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            "proposed UPSERT row", CompletionKind::Alias, 145);
      else if (!relation.table.pseudo || relation.incomingRow)
        add(relation.alias, spelling(relation.alias, quotedPrefix),
            "query alias", CompletionKind::Alias, 115);
    }
  }

auto Completer::callQualifier() const -> std::optional<CallQualifier> {
    if (!followingDot || parameterPrefix || !catalog || oracleCollectionIndexSite) return {};
    const bool tsql = dialect == Dialect::SQLServer;
    if (dialect == Dialect::Oracle || tsql) {
      if (qualifier.size() > 1) return {};
    } else if (!qualifier.empty() || (dialect != Dialect::PostgreSQL && !mysqlDatabaseQualifier())) return {};
    const bool procedure = expect == Expect::Procedure ||
                           (expect == Expect::Statement && routineSite.oracleProcedureName);
    const bool module = tsql && expect == Expect::ExecuteModule;
    if (!procedure && !module && expect != Expect::Expression) return {};
    auto next = nextCompletionToken();
    if (next == tokens.end() || !isSymbol(*next, ".")) return {};
    advanceCompletionToken(next);
    if (next == tokens.end()) return {};
    std::string member;
    if (ident(*next)) {
      member = canonical(*next);
      advanceCompletionToken(next);
    } else if (!module || !isSymbol(*next, ".")) return {};
    std::optional<std::string> middle;
    if (next != tokens.end() && isSymbol(*next, ".")) {
      if ((!tsql && dialect != Dialect::Oracle) || !qualifier.empty()) return {};
      middle = std::move(member);
      advanceCompletionToken(next);
      if (next == tokens.end() || !ident(*next)) return {};
      member = canonical(*next);
      advanceCompletionToken(next);
    }
    if (!module && (next == tokens.end() || !(isSymbol(*next, "(") || (procedure && isSymbol(*next, ";")))))
      return {};
    return CallQualifier{procedure, std::move(middle), std::move(member)};
  }

void Completer::callQualifiers(const CallQualifier &site) {
    // Use the known database list without walking every sibling catalog.
    if (mysqlDatabaseQualifier() || (dialect == Dialect::SQLServer && site.middle)) {
      relationQualifiers();
      return;
    }
    auto lookup = names;
    if (dialect == Dialect::SQLServer && !qualifier.empty()) lookup.database = qualifier.front();
    // EXEC accepts both procedures and scalar functions.
    if (expect == Expect::ExecuteModule) routineOwners(lookup, site, true);
    if (site.procedure && options.language.extension == SqlExtension::Dameng) routineOwners(lookup, site, false);
    routineOwners(lookup, site, site.procedure);
  }

void Completer::routineOwners(const NameResolutionContext &lookup, const CallQualifier &site, bool procedure) {
    const auto package = site.middle.value_or("");
    const auto &member = site.member;
    const auto wanted = fold(prefix);
    std::set<std::pair<std::string, std::string>> seen;
    const auto matches = [&](const auto &database, const auto &schema, const auto &pkg, const auto &name) {
      stop();
      const bool exact = dialect == Dialect::SQLServer && options.language.sqlServerCaseSensitiveIdentifiers.value_or(false);
      if (database != lookup.database || (exact ? name != member : key(name) != key(member)) ||
          (dialect != Dialect::Oracle && !pkg.empty())) return false;
      if (!package.empty() || pkg.empty())
        return (dialect == Dialect::SQLServer || qualifier.empty()) && !schema.empty() && key(pkg) == key(package) &&
               nameMatch(schema, wanted, true) && seen.emplace(schema, pkg).second;
      return (qualifier.empty() || key(schema) == key(qualifier.front())) &&
             nameMatch(pkg, wanted, true) && seen.emplace(schema, pkg).second;
    };
    const auto routines = catalog->matchingRoutines(lookup, procedure, options.maxCatalogEntries + 1, matches);
    result.truncated |= routines.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(routines.size(), options.maxCatalogEntries); ++i) {
      const auto &r = routines[i];
      if (options.language.extension == SqlExtension::Dameng && site.procedure && !procedure &&
          !damengModuleFunction(r)) continue;
      if (dialect == Dialect::SQLServer && !procedure &&
          (r.kind == RoutineKind::TableFunction ||
           (expect == Expect::ExecuteModule && r.kind != RoutineKind::Scalar && r.kind != RoutineKind::Unknown)))
        continue;
      if (!package.empty() || r.packageName.empty()) {
        add(r.schema, spelling(r.schema, quotedPrefix), "routine owner", CompletionKind::Schema, 125);
      } else {
        const bool remote = qualifier.empty() && !r.schema.empty() && key(r.schema) != key(names.schema);
        auto label = remote ? r.schema + "." + r.packageName : r.packageName;
        auto text = (remote ? spelling(r.schema) + "." : "") + spelling(r.packageName, quotedPrefix);
        add(label, text, "Oracle package", CompletionKind::Package, remote ? 115 : 125,
            std::string::npos, 0, result.replacement, r.packageName);
      }
    }
  }

auto Completer::completeExpressionQualifier() -> bool {
    if (!followingDot || !qualifier.empty() || parameterPrefix || expect != Expect::Expression ||
        visible.empty() || oracleCollectionIndexSite || trinoRowCompletion ||
        nameSite.sqlServerFullText != SqlServerFullTextCompletion::None ||
        nameSite.mySqlFullText != MySqlFullTextCompletion::None)
      return false;
    // Do not preempt a package call or a multi-part owner path.
    auto next = nextCompletionToken();
    if (next == tokens.end() || !isSymbol(*next, ".")) return false;
    advanceCompletionToken(next);
    if (next != tokens.end() && ident(*next)) {
      advanceCompletionToken(next);
      if (next != tokens.end() && (isSymbol(*next, ".") || isSymbol(*next, "("))) return false;
    }
    const auto count = dedup.size();
    relationAliases(nullptr, false);
    return dedup.size() > count;
  }

void Completer::oracleLocalTypeNames() {
    std::set<std::string> shadowed;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      const auto &block = routine.ast.scopes[scope];
      if (!qualifier.empty() && (qualifier.size() != 1 || key(block.label) != key(qualifier.front())))
        continue;
      for (auto id : block.oracleRefCursorTypes) {
        stop();
        const auto &type = routine.ast.oracleRefCursorTypes[id];
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        if (!routineSite.oracleRefCursorReturn)
          add(type.name, spelling(type.name, quotedPrefix),
              type.result ? "PL/SQL strong REF CURSOR type" : "PL/SQL weak REF CURSOR type",
              CompletionKind::Type, 151);
      }
      for (auto id : block.oracleRecordTypes) {
        stop();
        const auto &type = routine.ast.oracleRecordTypes[id];
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        add(type.name, spelling(type.name, quotedPrefix), "PL/SQL record type", CompletionKind::Type, 151);
      }
      for (auto id : block.oracleCollectionTypes) {
        stop();
        const auto &type = routine.ast.oracleCollectionTypes.at(id);
        if (type.origin.end > result.replacement.begin || !shadowed.insert(key(type.name)).second)
          continue;
        if (!routineSite.oracleRefCursorReturn)
          add(type.name, spelling(type.name, quotedPrefix), "PL/SQL collection type", CompletionKind::Type, 151);
      }
      for (auto id : block.symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[id];
        if (routineSymbolVisible(symbol, cursor)) shadowed.insert(key(symbol.name));
      }
      for (auto id : block.cursors) {
        stop();
        const auto &cursor = routine.ast.cursors[id];
        if (cursor.origin.end <= result.replacement.begin) shadowed.insert(key(cursor.name));
      }
      if (!qualifier.empty()) break;
    }
  }

void Completer::cursorNames(bool includeOracleVariables, bool includeImplicitFirebird,
                   bool requireStrongOracle, bool includeNamed) {
    const bool qualified = dialect == Dialect::Oracle && !qualifier.empty();
    std::set<std::string> shadowed;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      if (qualified && (qualifier.size() != 1 ||
          key(routine.ast.scopes[scope].label) != key(qualifier.front())))
        continue;
      for (auto id : routine.ast.scopes[scope].cursors) {
        stop();
        const auto &cursor = routine.ast.cursors[id];
        if ((cursor.firebirdImplicit && !includeImplicitFirebird) ||
            cursor.origin.end > result.replacement.begin ||
            !shadowed.insert(key(cursor.name)).second)
          continue;
        if (!includeNamed) continue;
        const auto reserved = [&](const std::string &name) {
          static const std::set<std::string> directions = {"NEXT", "PRIOR", "FIRST", "LAST",
              "ABSOLUTE", "RELATIVE", "FORWARD", "BACKWARD", "ALL", "FROM", "IN"};
          return dialect == Dialect::PostgreSQL && directions.count(fold(name));
        };
        add(cursor.name, spelling(cursor.name, quotedPrefix || reserved(cursor.name) || fold(cursor.name) == "NEXT"),
            "routine cursor", CompletionKind::Cursor, 140);
      }
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle)
        for (auto id : routine.ast.scopes[scope].symbols) {
          stop();
          const auto &symbol = routine.ast.symbols[id];
          if (!routineSymbolVisible(symbol, cursor) || !shadowed.insert(key(symbol.name)).second) continue;
          if (includeOracleVariables && dialect == Dialect::Oracle && oracleRefcursor(symbol) &&
              ((!routineSite.oracleRefCursorReturn && !requireStrongOracle) || (symbol.oracleRefCursorType &&
                  routine.ast.oracleRefCursorTypes[symbol.oracleRefCursorType].result)))
            add(symbol.name, spelling(symbol.name, quotedPrefix), "Oracle cursor variable",
                CompletionKind::Cursor, 144);
        }
      if (qualified) break;
    }
  }

void Completer::routineRecordFields(ProceduralScopeId scope) {
    if (const auto row = mySqlTransitionQualifier()) {
      if (!*row) return;
      const auto &symbol = routine.ast.symbols.at(*row);
      const bool write = routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement;
      if (write && !routineSymbolWritable({dialect, options.language.extension}, symbol)) return;
      if (const auto record = proceduralRecordType(routine, scope, *row)) {
        result.truncated |= record->columns.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(record->columns.size(), options.maxCatalogEntries); ++i) {
          stop();
          const auto &field = record->columns[i];
          add(field.name, spelling(field.name, quotedPrefix), "trigger row · " + fold(symbol.name),
              CompletionKind::Column, 160);
        }
      }
      return;
    }
    const bool postgresTarget = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresUserTypes) &&
        (routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement);
    if ((routine.records.empty() && routine.queryLoopRecords.empty()) ||
        qualifier.empty() || (dialect != Dialect::Oracle && !postgresTarget && qualifier.size() > 2))
      return;
    if (!oracleCollectionIndexSite && qualifier.size() == 1 && expect == Expect::Expression &&
        std::any_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return relation.alias == qualifier.front();
        }))
      return;
    for (auto id = scope; id; id = routine.ast.scopes[id].parent) {
      for (auto symbolId : routine.ast.scopes[id].symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[symbolId];
        if (!routineSymbolVisible(symbol, cursor)) continue;
        const bool labeled = qualifier.size() >= 2 && symbol.name == qualifier[1] &&
            routineSymbolLabel(routine.ast, symbol) == qualifier.front();
        const bool damengRow = routine.ast.damengTrigger && symbol.kind == SymbolKind::Implicit &&
            !symbol.name.empty() && symbol.name.front() == ':';
        const bool sameName = dialect == Dialect::MariaDB ? fold(symbol.name) == fold(qualifier.front()) :
            symbol.name == qualifier.front() || (damengRow && routineSite.damengTriggerCondition &&
                (symbol.name == ":OLD" || symbol.name == ":NEW") &&
                std::string_view(symbol.name).substr(1) == qualifier.front());
        const std::size_t base = labeled ? 2 : sameName ? 1 : 0;
        if (!base || (base < qualifier.size() && dialect != Dialect::Oracle && !postgresTarget)) continue;
        if ((expect == Expect::VariableTarget || expect == Expect::Statement) &&
            !routineSymbolWritable({dialect, options.language.extension}, symbol)) return;
        auto record = proceduralRecordType(routine, scope, symbolId);
        if (record && base < qualifier.size())
          record = findProceduralRecordField(std::move(record), qualifier.begin() + base, qualifier.end()).nested;
        if (!record) return;
        const auto detail = (damengRow || isPostgresTriggerRow(routine.ast, symbol) ? "trigger row · " : "record · ") +
            symbol.name;
        std::size_t count = 0;
        for (const auto &field : record->columns) {
          stop();
          if (++count > options.maxCatalogEntries) { result.truncated = true; break; }
          if (routineSite.oracleBulkDestination && field.type != ValueType::Unknown)
            continue;
          add(field.name, spelling(field.name, quotedPrefix), detail, CompletionKind::Column, 150);
        }
        return;
      }
    }
  }

auto Completer::mySqlSessionVariableSite() const -> bool {
    if (options.language.extension == SqlExtension::ClickHouse ||
        nameSite.kind == NameCompletionKind::MySqlAccount) return false;
    if (prefix.empty()) return nameSite.mySqlSelectIntoTarget;
    if (prefix.front() != '@' || quotedPrefix || source.compare(result.replacement.begin, 2, "@@") == 0)
      return false;
    // A bare @ after an account is still a symbol while its host is
    // missing. Do not turn the account separator into a variable.
    if (prefix == "@" && !before.empty()) {
      const auto last = before.size() - 1;
      if (before.back().kind == TokenKind::String || before.back().kind == TokenKind::Identifier ||
          (last && (wordAt(before, last - 1, "USER") || wordAt(before, last - 1, "ROLE"))) ||
          wordAt(before, 0, "GRANT") || wordAt(before, 0, "REVOKE") ||
          (wordAt(before, 0, "SET") && (wordAt(before, 1, "PASSWORD") ||
              wordAt(before, 1, "ROLE") || (wordAt(before, 1, "DEFAULT") && wordAt(before, 2, "ROLE")))))
        return false;
    }
    return true;
  }

const std::vector<MySqlSetTarget> *Completer::mySqlSetAtCursor() {
    if (!parsed || !parsed->syntaxValid || routineHeader || result.replacement.begin < base)
      return nullptr;
    const auto at = result.replacement.begin - base;
    for (const auto &statement : parsed->statements) {
      stop();
      if (statement.mysqlSetTargets && statement.range.begin <= at && at < statement.range.end)
        return statement.mysqlSetTargets.get();
    }
    return nullptr;
  }

void Completer::mySqlSessionVariables() {
    // The next target's start proves the preceding assignment has
    // finished. Never publish a target from its own initializer, a later
    // assignment, or a comma inside a function call. Keep this overlay
    // local to the probe; it is not a session-state update.
    std::map<std::string, std::string> assigned;
    if (const auto *targets = mySqlSetAtCursor()) {
      const auto at = result.replacement.begin - base;
      for (std::size_t i = 1; i < targets->size() && (*targets)[i].origin.begin <= at; ++i) {
        stop();
        const auto &previous = (*targets)[i - 1];
        if (previous.kind != MySqlSetTargetKind::UserVariable || previous.name.size() != 1) continue;
        const auto &spelling = previous.name.front();
        if (spelling.size() > mySqlTrackedVariableBytes) continue;
        const auto name = mySqlUserVariableName(spelling);
        if (name.empty()) continue;
        const auto key = fold(name);
        if (assigned.size() >= mySqlTrackedUserVariables && !assigned.count(key)) {
          result.truncated = true;
          continue;
        }
        assigned[key] = spelling;
      }
    }
    if (!declarations && assigned.empty()) return;
    const auto variables = rankedNames(CompletionKind::Variable, [&](std::size_t count, const auto &matches) {
      std::vector<std::string> hits;
      for (const auto &entry : assigned) {
        if (hits.size() == count) break;
        if (matches("@" + mySqlUserVariableName(entry.second))) hits.push_back(entry.second);
      }
      if (declarations && hits.size() < count) {
        const auto earlier = declarations->mysqlUserVariables(count - hits.size(), [&](const std::string &spelling) {
          stop();
          const auto name = mySqlUserVariableName(spelling);
          return (assigned.empty() || !assigned.count(fold(name))) && matches("@" + name);
        });
        hits.insert(hits.end(), earlier.begin(), earlier.end());
      }
      return hits;
    });
    for (const auto &spelling : variables) {
      const auto name = "@" + mySqlUserVariableName(spelling);
      add(spelling, spelling, "MySQL session variable declared in this script", CompletionKind::Variable, 150,
          std::string::npos, 0, result.replacement, name);
    }
  }

auto Completer::sqlServerVariableSpelling(SourceRange origin, const std::string &canonicalName) const -> std::string {
    // Routine symbols use a folded key for lookup. Recover the declaration
    // token for display, without picking up references from its initializer.
    auto it = std::lower_bound(tokens.begin(), tokens.end(), origin.begin,
        [](const Token &t, std::size_t offset) { return t.range.begin < offset; });
    if (it != tokens.end() && wordAt(tokens, std::size_t(it - tokens.begin()), "DECLARE")) ++it;
    while (it != tokens.end() && it->kind == TokenKind::Comment) ++it;
    if (it != tokens.end() && it->kind == TokenKind::Parameter && it->range.end <= origin.end &&
        it->range.end <= source.size()) {
      auto raw = source.substr(it->range.begin, it->range.end - it->range.begin);
      if (fold(raw) == fold(canonicalName)) return raw;
    }
    return canonicalName;
  }

void Completer::variables(bool cursorOnly) {
    if (nameSite.oracleReturningColumn) return;
    if (!cursorOnly && qualifier.empty() && expect == Expect::Expression)
      for (const auto &parameter : nameSite.duckDbMacroParameters) {
        stop();
        add(parameter, spelling(parameter, quotedPrefix), "DuckDB macro parameter",
            CompletionKind::RoutineParameter, 155);
      }
    if (!cursorOnly && dialect == Dialect::SQLServer && !routineHeader && qualifier.empty() &&
        !quotedPrefix) {
      const auto &locals = cursorQuery ? cursorQuery->context.sqlServerScalars : names.sqlServerScalars;
      if (locals)
        for (const auto &entry : *locals) {
          stop();
          const auto &name = entry.variable.name;
          add(name, name, "scalar variable declared in this batch", CompletionKind::Variable, 150);
        }
    }
    if (!cursorOnly && mysql(dialect) && qualifier.empty() && mySqlSessionVariableSite())
      mySqlSessionVariables();
    if (!cursorOnly && qualifier.empty())
      for (const auto &parameter : embeddedSqlParameters) {
        stop();
        if (parameter.readOnly) continue;
        add(parameter.name, parameter.name, "dynamic SQL parameter · " + parameter.typeName,
            CompletionKind::Variable, 150, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)},
            std::string_view(parameter.name).substr(1));
      }
    const auto scope = visibleRoutineScope();
    if (!cursorOnly) routineRecordFields(scope);
    std::set<std::string> shadowed;
    std::set<std::string> relationColumns, relationAliases;
    std::size_t inspected = 0;
    if (!oracleCollectionIndexSite && dialect != Dialect::Firebird && routineQueryContext &&
        routineQueryContext->localPolicy != LocalNamePolicy::PreferLocals &&
        qualifier.empty() && expect == Expect::Expression)
      for (const auto &relation : visible) {
        stop();
        relationAliases.insert(key(relation.alias));
        if (auto table = definition(relation))
          for (const auto &column : table->columns) {
            if ((inspected++ & 127u) == 0) stop();
            relationColumns.insert(key(column.name));
          }
      }
    const bool positional = dialect == Dialect::PostgreSQL && !prefix.empty() && prefix.front() == '$';
    std::vector<std::size_t> ordinals;
    if (positional) {
      ordinals.resize(routine.ast.symbols.size());
      forEachPostgresParameter(routine.ast, [&](std::size_t ordinal, ProceduralSymbolId id) {
        ordinals[id] = ordinal;
      });
    }
    for (auto id = scope; id; id = routine.ast.scopes[id].parent) {
      const auto &s = routine.ast.scopes[id];
      for (auto symbolId : s.symbols) {
        if ((inspected++ & 127u) == 0) stop();
        const auto &symbol = routine.ast.symbols[symbolId];
        if (isMySqlTriggerRow(routine.ast, symbolId)) {
          const bool write = routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement;
          if (!cursorOnly && qualifier.empty() && !parameterPrefix && !quotedPrefix &&
              (!write || routineSymbolWritable({dialect, options.language.extension}, symbol))) {
            const auto row = fold(symbol.name);
            add(row, row + qualifierSuffix(), "trigger row", CompletionKind::Alias, 150);
          }
          continue;
        }
        if (!qualifier.empty() && (qualifier.size() != 1 ||
            key(routineSymbolLabel(routine.ast, symbol)) != key(qualifier.back())))
          continue;
        if (!sqlRoutineSymbolVisible(routine.ast, symbol) ||
            !routineSymbolVisible(symbol, cursor))
          continue;
        auto label = symbol.name;
        if (label.empty() && !positional) continue;
        if (dialect == Dialect::SQLServer && !label.empty())
          label = sqlServerVariableSpelling(symbol.origin, "@" + label).substr(1);
        const bool damengRow = routine.ast.damengTrigger && symbol.kind == SymbolKind::Implicit &&
            !label.empty() && label.front() == ':';
        if (damengRow && !qualifier.empty()) continue;
        if (damengRow && routineSite.damengTriggerCondition && !parameterPrefix) label.erase(0, 1);
        if (routine.ast.damengTrigger && parameterPrefix && !damengRow) continue;
        if (positional) {
          const auto ordinal = ordinals[symbolId];
          if (!ordinal || !qualifier.empty()) continue;
          label = "$" + std::to_string(ordinal);
        }
        if (!shadowed.insert(key(label)).second)
          continue;
        if (nameSite.oracleIteratorCursors && oracleRefcursor(symbol))
          continue;
        if (symbol.id == routineSite.unreadableIterationIndex)
          continue;
        if ((routineSite.oracleForallCollection || routineSite.oracleBulkDestination) &&
            !symbol.oracleCollectionType && !symbol.record &&
            typeCategory(symbol.type.name, dialect) != ValueType::Unknown)
          continue;
        if (routineSite.oracleRefCursorReturn && !symbol.record)
          continue;
        if (cursorOnly && (dialect == Dialect::PostgreSQL ? !postgresRefcursor(symbol)
            : symbol.type.name.size() != 1 || fold(symbol.type.name.front()) != "CURSOR"))
          continue;
        if ((expect == Expect::VariableTarget || expect == Expect::Statement) &&
            !routineSymbolWritable({dialect, options.language.extension}, symbol))
          continue;
        const bool bareRow = damengRow && routineSite.damengTriggerCondition && !parameterPrefix &&
            (symbol.name == ":OLD" || symbol.name == ":NEW");
        auto text = damengRow ? (bareRow ? label : symbol.name) + qualifierSuffix() : dialect == Dialect::SQLServer
                              ? "@" + label
                              : positional ? label : spelling(label, quotedPrefix);
        if (routine.ast.firebirdModule && routineQueryContext && expect == Expect::Expression &&
            routineQueryContext->environment == SemanticEnvironment::Sql &&
            (before.empty() || !isSymbol(before.back(), ":"))) text.insert(text.begin(), ':');
        if (!positional && relationColumns.count(key(label))) {
          const auto &scopeLabel = routineSymbolLabel(routine.ast, symbol);
          if (scopeLabel.empty() || relationAliases.count(key(scopeLabel))) continue;
          text = spelling(scopeLabel) + "." + text;
        }
        std::string detail = symbol.kind == SymbolKind::Parameter
                ? positional && !symbol.name.empty() ? "routine parameter · " + symbol.name : "routine parameter"
                : symbol.kind == SymbolKind::OutputParameter ? "result column variable"
                : dialect == Dialect::Firebird && symbol.typeCursor ? "Firebird cursor row"
                : damengRow || isPostgresTriggerRow(routine.ast, symbol) ? "trigger row"
                : symbol.kind == SymbolKind::Implicit ? "PL/pgSQL implicit variable"
                : symbol.kind == SymbolKind::LoopRecord ? "cursor loop record"
                : symbol.kind == SymbolKind::LoopIndex
                    ? symbol.oracleIterandMutable.value_or(false) ? "mutable FOR iterand" : "FOR iterand"
                : symbol.kind == SymbolKind::ExceptionStatus ? "PL/pgSQL exception status"
                : "local variable";
        if (symbol.type.anchor != TypeAnchor::None) {
          const bool row = symbol.type.anchor == TypeAnchor::RowType;
          detail += dialect == Dialect::MariaDB ? (row ? " · ROW TYPE OF" : " · TYPE OF") :
                                                 (row ? " · %ROWTYPE" : " · %TYPE");
        }
        else if (const auto type = generateTypeSql(symbol.type, dialect); type.ok() && !type.sql.empty())
          detail += " · " + type.sql;
        if (expect == Expect::Statement && mysql(dialect)) {
          text = "SET " + text + " = ";
          detail += " · SET";
        }
        // Parameter matching removes one @. Pass the full spelling so a
        // second @ in a user declaration remains part of the filter.
        add(std::move(label), text, std::move(detail), CompletionKind::Variable, 140,
            std::string::npos, 0, result.replacement,
            dialect == Dialect::SQLServer && parameterPrefix ? std::string_view(text) : std::string_view{});
      }
    }
    if (!scope && !cursorOnly && !parameterPrefix && !quotedPrefix && qualifier.empty() &&
        expect == Expect::Expression && source.size() <= 32768) {
      const auto &cstCtx = ensureCstContext();
      for (const auto &sym : cstCtx.visibleSymbols) {
        if (sym.kind != ScopeSymbolKind::Parameter && sym.kind != ScopeSymbolKind::LocalVariable &&
            sym.kind != ScopeSymbolKind::Cursor)
          continue;
        if (sym.name.empty() || !shadowed.insert(key(sym.name)).second) continue;
        std::string detail = sym.kind == ScopeSymbolKind::Parameter
            ? "routine parameter"
            : (sym.kind == ScopeSymbolKind::Cursor ? "cursor" : "local variable");
        if (!sym.sqlTypeName.empty()) detail += " · " + sym.sqlTypeName;
        const auto ckind = sym.kind == ScopeSymbolKind::Parameter
            ? CompletionKind::RoutineParameter
            : (sym.kind == ScopeSymbolKind::Cursor ? CompletionKind::Cursor : CompletionKind::Variable);
        int prio = 140;
        if (cstCtx.expectedType != ValueType::Unknown && sym.valueType == cstCtx.expectedType)
          prio += 8;
        add(sym.name, spelling(sym.name, quotedPrefix), std::move(detail), ckind, prio);
      }
    }
    if (scope && !cursorOnly && routine.ast.mySqlTrigger && expect == Expect::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix &&
        featureStatus(dialect, options.language, SqlFeature::MariaDbTriggerEvents) == FeatureStatus::Available) {
      const auto events = routine.ast.mySqlTrigger->header.eventMask();
      for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete}) {
        const std::string word(mariaDbTriggerPredicateName(event));
        if ((events & triggerEventBit(event)) && !shadowed.count(key(word)))
          add(word, word, "trigger event predicate", CompletionKind::Keyword, 153);
      }
    }
  }

auto Completer::catalogQualifierMatches(const std::string &database,const std::string &schema) const -> bool {
    if (qualifier.empty()) return true;
    if (nameSite.sqlServerSchemaBoundModule && qualifier.size() > 1) return false;
    if (sqlServerSchemaGap()) {
      if ((expect != Expect::Relation && expect != Expect::ExecuteModule && expect != Expect::Expression) ||
          key(qualifier.front()) != key(database) || schema.empty()) return false;
      return key(database) != key(names.database) || names.schema.empty() || key(schema) == key(names.schema);
    }
    if (names.olapCatalogs && qualifier.size() == 2)
      return relationKey(qualifier.front()) == relationKey(database) &&
             relationKey(qualifier.back()) == relationKey(schema);
    if ((dialect == Dialect::SQLServer || dialect == Dialect::Trino) && qualifier.size() == 2)
      return key(qualifier.front()) == key(database) && key(qualifier.back()) == key(schema);
    if (dialect == Dialect::Trino && nameSite.kind == NameCompletionKind::Schema)
      return qualifier.size() == 1 && key(qualifier.front()) == key(database);
    return qualifier.size() == 1 && relationKey(qualifier.front()) == relationKey(mysqlDatabaseQualifier() ? database : schema);
  }

auto Completer::qualifiedCatalogContext() const -> NameResolutionContext {
    auto lookup = names;
    if (names.olapCatalogs && qualifier.size() == 2) {
      lookup.database = qualifier.front();
      lookup.schema = qualifier.back();
      lookup.separateMySqlSchema = true;
      return lookup;
    }
    if (nameSite.informixDatabase) lookup.database = *nameSite.informixDatabase;
    if ((mysqlDatabaseQualifier() && qualifier.size() == 1) ||
        ((dialect == Dialect::SQLServer || dialect == Dialect::Trino) && qualifier.size() == 2) ||
        (dialect == Dialect::Trino && nameSite.kind == NameCompletionKind::Schema && qualifier.size() == 1))
      lookup.database = qualifier.front();
    return lookup;
  }

auto Completer::matchingRelations(std::optional<ObjectKind> required,
                                                std::set<std::string> &schemas) -> std::vector<TableDefinition> {
    const auto wanted = fold(prefix);
    auto lookup = qualifiedCatalogContext();
    if (dialect == Dialect::SQLServer && !qualifier.empty() &&
        (key(qualifier.back()) == "DBO" ||
         (qualifier.size() == 2 && qualifier.back().empty() && lookup.schema.empty() &&
          key(qualifier.front()) == "TEMPDB")))
      lookup.schema = "dbo";
    const bool localOracle = automaticOracleSource();
    const auto accepts = [&](const std::string &database, const std::string &schema, ObjectKind kind) {
      // Filter before both the fuzzy and direct match quotas. An HR. prefix
      // remains discoverable without enumerating HR's tables in FROM <space>.
      if (localOracle && !schema.empty() && schema != names.schema) return false;
      if (nameSite.sqlServerSchemaBoundModule && schema.empty()) return false;
      if (privilegeRelation && kind != ObjectKind::Table && kind != ObjectKind::View &&
          ((dialect != Dialect::PostgreSQL && dialect != Dialect::Oracle) || kind != ObjectKind::MaterializedView))
        return false;
      if (nameSite.kind == NameCompletionKind::LockRelation &&
          dialect == Dialect::PostgreSQL && kind == ObjectKind::MaterializedView) return false;
      if (nameSite.kind == NameCompletionKind::LockRelation &&
          dialect == Dialect::Db2 && (kind != ObjectKind::Table || schema == "SYSIBM")) return false;
      if (nameSite.kind == NameCompletionKind::SqlServerAlterIndexRelation &&
          kind != ObjectKind::Table && kind != ObjectKind::View) return false;
      return (!required || kind == *required) && catalogQualifierMatches(database, schema);
    };
    // A qualified source (FROM db.<prefix>) already has its owner in the
    // buffer. Match its raw name directly without copying every candidate.
    const auto scoreName = [&](const std::string &schema, const std::string &table, bool fuzzy) {
      if (nameSite.sqlServerSchemaBoundModule || !qualifiesCatalogName(schema))
        return nameMatch(table, wanted, fuzzy);
      return nameMatch(schema + "." + table, wanted, fuzzy);
    };
    const auto match = [&](const std::string &database, const std::string &schema,
                           const std::string &table, ObjectKind kind) {
      stop();
      if (localOracle && !wanted.empty() && schema != names.schema && !schema.empty() &&
          schemas.size() < options.maxCatalogEntries && fold(schema).rfind(wanted, 0) == 0)
        schemas.insert(schema);
      if (!accepts(database, schema, kind) || physicalTempName(database, table, kind)) return false;
      if (qualifier.empty() && !schema.empty() && fold(schema).rfind(wanted,0)==0) schemas.insert(schema);
      return scoreName(schema, table, true).has_value();
    };
    const bool tempDatabase = dialect == Dialect::SQLServer && key(lookup.database) == "TEMPDB";
    const auto enumerate = [&](std::size_t limit, const RelationNameFilter &filter) {
      if (mysql(dialect) && declarations && catalog == declarations.get())
        return declarations->completionRelations(lookup, limit, filter);
      return filter ? catalog->matchingRelations(lookup, limit, filter) : catalog->listRelations(lookup, limit);
    };
    const bool unfiltered = !localOracle && !tempDatabase && !nameSite.sqlServerSchemaBoundModule && prefix.empty() &&
        qualifier.empty() && !required && !privilegeRelation && nameSite.kind != NameCompletionKind::LockRelation &&
        nameSite.kind != NameCompletionKind::SqlServerAlterIndexRelation;
    auto listing = enumerate(options.maxCatalogEntries + 1, unfiltered ? RelationNameFilter{} : RelationNameFilter{match});
    if (listing.size() > options.maxCatalogEntries) {
      listing.resize(options.maxCatalogEntries);
      result.truncated = true;
      if (!wanted.empty()) {
        DirectMatchBudget budget{options.maxItems, options.maxItems};
        // Keep one exact and one prefix match in the binding's case
        // even when case-only siblings have already filled both quotas.
        const auto &preferred = caseSensitiveRelations ? prefix : bindingPrefix;
        DirectMatchBudget spelling{1, 1};
        // Reserve a separate, bounded slice for word-prefix matches beyond
        // the first fuzzy page. Never consume exact or raw-prefix slots.
        auto compact = wanted;
        compact.erase(std::remove(compact.begin(), compact.end(), '_'), compact.end());
        std::size_t wordsLeft = compact.size() >= 4 ? options.maxItems : 0;
        auto direct = enumerate(2 * options.maxItems + wordsLeft + (preferred.empty() ? 0 : 2),
            [&](const std::string &database, const std::string &schema, const std::string &table, ObjectKind kind) {
              stop();
              if (!accepts(database, schema, kind) || physicalTempName(database, table, kind)) return false;
              const auto score = scoreName(schema, table, false);
              if (budget.accept(score)) return true;
              if (!score && wordsLeft && matchIdentifierWordPrefixes(table, compact)) {
                --wordsLeft;
                return true;
              }
              return !preferred.empty() && table.rfind(preferred, 0) == 0 && spelling.accept(score);
            });
        listing.insert(listing.end(), std::make_move_iterator(direct.begin()),
                                      std::make_move_iterator(direct.end()));
      }
    }
    return listing;
  }

auto Completer::namespaceNames(const NameResolutionContext &lookup, CatalogObjectKind kind,
                                          std::string_view alreadyOffered) -> std::vector<std::string> {
    if (!catalog) return {};
    const auto wanted = fold(prefix);
    auto list = catalog->matchingNamespaces(lookup, kind, options.maxCatalogEntries + 1,
        [&](const auto &name) {
          stop();
          return name != alreadyOffered && nameMatch(name, wanted, true).has_value();
        });
    if (list.size() <= options.maxCatalogEntries) return list;
    result.truncated = true;
    list.resize(options.maxCatalogEntries);
    if (wanted.empty()) return list;
    // Early fuzzy hits must not hide a late exact spelling. Keep a separate
    // budget for exact-case names, e.g. two server databases differing by case.
    DirectMatchBudget direct{options.maxItems, options.maxItems}, spellingBudget{1, 1};
    auto more = catalog->matchingNamespaces(lookup, kind, 2 * options.maxItems + 2,
        [&](const auto &name) {
          stop();
          if (name == alreadyOffered) return false;
          const auto score = nameMatch(name, wanted, false);
          return direct.accept(score) || (name.rfind(prefix, 0) == 0 && spellingBudget.accept(score));
        });
    list.insert(list.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    return list;
  }

void Completer::relationQualifiers() {
    if (!catalog || (nameSite.sqlServerSchemaBoundModule && !qualifier.empty())) return;
    auto lookup = names;
    if (!qualifier.empty()) {
      lookup.database = qualifier.front();
      if (lookup.database != names.database) lookup.schema.clear();
    }
    const auto offer = [&](const std::string &name, bool database) {
      if (!name.empty())
        add(name, spelling(name, quotedPrefix), database ? "database" : "schema",
            database ? CompletionKind::Database : CompletionKind::Schema, database ? 120 : 118);
    };
    const auto list = [&](CatalogObjectKind kind) {
      const auto &current = kind == CatalogObjectKind::Database ? lookup.database : lookup.schema;
      for (const auto &name : namespaceNames(lookup, kind, current))
        offer(name, kind == CatalogObjectKind::Database);
    };
    if (mysqlDatabaseQualifier() || (qualifier.empty() && !nameSite.sqlServerSchemaBoundModule &&
        (dialect == Dialect::SQLServer || dialect == Dialect::Trino))) {
      offer(lookup.database, true);
      if (dialect == Dialect::Trino) trinoCatalogPrefixes();
      else list(CatalogObjectKind::Database);
      if (mysqlDatabaseQualifier()) return;
      // db..table and db.schema.table cannot start with a local schema.
      auto it = nextCompletionToken();
      if (it != tokens.end() && isSymbol(*it, ".")) {
        advanceCompletionToken(it);
        if (it != tokens.end() && ident(*it)) advanceCompletionToken(it);
        if (it != tokens.end() && isSymbol(*it, ".")) return;
      }
    }
    offer(lookup.schema, false);
    list(CatalogObjectKind::Schema);
    if (dialect == Dialect::SQLServer) return;
    // Offline snapshots can contain tables without separate schema objects.
    // Materialize at most one matching relation per namespace.
    std::set<std::string> seen;
    const auto wanted = fold(prefix);
    const auto sources = catalog->matchingRelations(lookup, options.maxCatalogEntries + 1,
        [&](const std::string &, const std::string &schema, const std::string &, ObjectKind) {
          stop();
          return !schema.empty() && nameMatch(schema, wanted, true) && seen.insert(schema).second;
        });
    result.truncated |= sources.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(sources.size(), options.maxCatalogEntries); ++i)
      offer(sources[i].schema, false);
  }

void Completer::projectionAliasSites() {
    // Recognize the Oracle template SELECT t.*, t.ROWID FROM [owner.]name.
    // Require an explicit star and one consistent, unquoted placeholder.
    // A second source, nested query, hint or existing alias can change its
    // binding, so decline the additional edit when the shape is uncertain.
    if (dialect != Dialect::Oracle || options.language.extension != SqlExtension::None ||
        !options.snippets || options.columnListOnly || !result.metadataFresh || routineHeader ||
        base || quotedPrefix || parameterPrefix || followingClause || followingDot ||
        prefix.empty() || cursor != result.replacement.end || qualifier.size() > 1 ||
        before.size() < 5 || before.size() > 68 || !wordAt(before, 0, "SELECT") ||
        cursor - before.front().range.begin > 1024) return;
    const auto next = nextCompletionToken();
    if (next == tokens.end() || (next->kind != TokenKind::End && !isSymbol(*next, ";"))) return;
    const auto first = std::lower_bound(tokens.begin(), tokens.end(), before.front().range.begin,
        [](const auto &token, std::size_t offset) { return token.range.begin < offset; });
    for (auto it = first; it != tokens.end() && it->range.begin < cursor; ++it)
      if (it->kind == TokenKind::Comment) return;
    std::size_t i = 1;
    if (wordAt(before, i, "DISTINCT") || wordAt(before, i, "ALL")) ++i;
    const auto placeholder = fold(before[i].value);
    std::vector<SourceRange> sites;
    for (;;) {
      if (i + 2 >= before.size() || !wordAt(before, i, placeholder) || !isSymbol(before[i + 1], ".") ||
          (sites.empty() ? !isSymbol(before[i + 2], "*") : !ident(before[i + 2]))) return;
      sites.push_back(before[i].range);
      i += 3;
      if (wordAt(before, i, "FROM")) break;
      if (i >= before.size() || !isSymbol(before[i], ",")) return;
      ++i;
    }
    ++i;
    if (i + 2 == before.size() && ident(before[i]) && isSymbol(before[i + 1], ".")) i += 2;
    if (i == before.size()) result.projectionAliasSites = std::move(sites);
  }

void Completer::relations() {
    if (nameSite.informixRemoteRelation) return;
    const auto kind = nameSite.kind;
    const bool onlyFunctions = kind == NameCompletionKind::RowFunction;
    if (dialect == Dialect::SQLServer && qualifier.empty() && !quotedPrefix && !onlyFunctions &&
        kind != NameCompletionKind::SqlServerAlterIndexRelation && !privilegeRelation) {
      const auto &tables = routineHeader ? routine.sqlServerLocalTables : names.sqlServerTables;
      if (tables)
        for (const auto &entry : *tables) {
          stop();
          const auto name = routineHeader && !entry.variable.empty()
              ? sqlServerVariableSpelling(entry.origin, entry.name()) : entry.name();
          add(name, name, entry.readOnly ? "read-only table parameter" : "table variable declared earlier in this batch",
              CompletionKind::Table, 150);
        }
      if (parameterPrefix || nameSite.sqlServerTableVariable) return;
    }
    const bool physicalRelation = nameSite.informixDatabase.has_value() ||
                                  privilegeRelation || kind == NameCompletionKind::LockRelation ||
                                  kind == NameCompletionKind::SqlServerAlterIndexRelation;
    const bool triggerSources = sqlServerTriggerBody() && qualifier.empty() && !physicalRelation &&
                                !parameterPrefix && !nameSite.sqlServerTableVariable;
    if (triggerSources) {
      const auto n = before.size();
      const bool recoveredSource = kind == NameCompletionKind::None && n &&
          (wordAt(before, n - 1, "JOIN") || wordAt(before, n - 1, "APPLY") ||
           (wordAt(before, n - 1, "FROM") && !(n > 1 && wordAt(before, n - 2, "DELETE"))));
      if (kind == NameCompletionKind::RowSource || recoveredSource) {
        add("inserted", spelling("inserted", quotedPrefix), "trigger INSERTED rowset", CompletionKind::Table, 150);
        add("deleted", spelling("deleted", quotedPrefix), "trigger DELETED rowset", CompletionKind::Table, 150);
      }
    }
    const bool localOracle = automaticOracleSource();
    std::set<std::string> visibleCtes;
    if (qualifier.empty() && !onlyFunctions && kind != NameCompletionKind::Relation && !physicalRelation) {
      if (dialect == Dialect::PostgreSQL || localOracle) {
        for (const auto &cte : ctes) visibleCtes.insert(relationKey(cte));
        for (const auto &cte : nameSite.ctes) visibleCtes.insert(relationKey(cte));
      }
      const bool nativeMySqlWith = dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
          kind != NameCompletionKind::None;
      if (!nativeMySqlWith)
        for (const auto &cte : ctes)
          add(cte, spelling(cte, quotedPrefix), "CTE", CompletionKind::Table, 130);
      for (const auto &cte : nameSite.ctes)
        add(cte, spelling(cte, quotedPrefix), "CTE", CompletionKind::Table, 130);
    }
    if ((dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::Firebird) &&
        (kind == NameCompletionKind::RowSource || onlyFunctions))
      functions(Invocation::RowSource);
    if (dialect==Dialect::PostgreSQL && kind != NameCompletionKind::Relation && !physicalRelation &&
        kind != NameCompletionKind::TableQuery && (qualifier.empty() ||
        (qualifier.size()==1 && qualifier.front()=="pg_catalog"))) {
      const bool opened = openingParenthesisFollows();
      for (const auto *function:{"generate_series","unnest"}) {
        const auto name=spelling(function,quotedPrefix);
        add(function,name+(opened?"":"()"),"PostgreSQL set-returning function",CompletionKind::Function,105,
            name.size()+(opened?0:1));
      }
    }
    if (dialect == Dialect::SQLite && (kind == NameCompletionKind::RowSource || onlyFunctions) &&
        qualifier.size() <= 1) {
      const bool opened = openingParenthesisFollows();
      for (const auto walk : {SqliteJsonWalkKind::Each, SqliteJsonWalkKind::Tree,
                              SqliteJsonWalkKind::BinaryEach, SqliteJsonWalkKind::BinaryTree}) {
        if (!sqliteJsonWalkAvailable(options.language, walk)) continue;
        const std::string function(sqliteJsonWalkName(walk));
        const auto name = spelling(function, quotedPrefix);
        add(function, name + (opened ? "" : "()"), "SQLite JSON row source", CompletionKind::Function,
            115, name.size() + (opened ? 0 : 1));
      }
    }
    if (dialect == Dialect::H2 && kind == NameCompletionKind::RowSource &&
        !quotedPrefix && qualifier.size() <= 1) {
      const bool opened = openingParenthesisFollows();
      for (const auto *entry : {"SYSTEM_RANGE", "GENERATE_SERIES", "UNNEST", "TABLE", "TABLE_DISTINCT"}) {
        const std::string_view function(entry);
        if (!qualifier.empty() && function != "SYSTEM_RANGE" && function != "GENERATE_SERIES") continue;
        const std::string name = entry;
        add(name, name + (opened ? "" : "()"), "H2 row function", CompletionKind::Function, 115,
            name.size() + (opened ? 0 : 1));
      }
    }
    if (dialect == Dialect::Snowflake && !quotedPrefix && qualifier.empty()) {
      const bool opened = openingParenthesisFollows();
      if (kind == NameCompletionKind::RowFunction)
        add("FLATTEN", opened ? "FLATTEN" : "FLATTEN(INPUT => )", "Snowflake semi-structured row source",
            CompletionKind::Function, 115, opened ? 7 : 17);
      else if (kind == NameCompletionKind::RowSource)
        add("TABLE", opened ? "TABLE" : "TABLE(FLATTEN(INPUT => ))", "Snowflake semi-structured row source",
            CompletionKind::Function, 115, opened ? 5 : 23);
    }
    if (dialect == Dialect::Trino && qualifier.empty() && !onlyFunctions) trinoCatalogPrefixes();
    if (options.language.extension == SqlExtension::ClickHouse &&
        (kind == NameCompletionKind::RowSource || onlyFunctions) && qualifier.empty() && !quotedPrefix &&
        (cursorQuery ? cursorQuery->kind == StatementKind::Select : wordAt(before, 0, "SELECT"))) {
      const bool opened = openingParenthesisFollows();
      add("merge", opened ? "merge" : "merge('')", "ClickHouse table name pattern",
          CompletionKind::Function, 115, opened ? 5 : 7);
    }
    if (dialect == Dialect::Trino && kind == NameCompletionKind::RowSource &&
        !quotedPrefix && qualifier.empty()) {
      const bool opened = openingParenthesisFollows();
      add("UNNEST", opened ? "UNNEST" : "UNNEST()", "Trino ARRAY / MAP row source",
          CompletionKind::Function, 115, opened ? 6 : 7);
    }
    if (dialect == Dialect::SQLServer) {
      const auto lead = before.empty() ? std::string{} : fold(before.back().value);
      const bool querySource = lead == "FROM" || lead == "JOIN" || lead == "APPLY" ||
                               lead == "." || lead == ",";
      if (kind == NameCompletionKind::RowSource || onlyFunctions ||
          (!physicalRelation && kind == NameCompletionKind::None && querySource))
        functions(Invocation::RowSource);
    }
    if (!catalog) return;
    if (onlyFunctions) {
      if (dialect == Dialect::SQLServer) catalogPrefixes();
      return;
    }
    const bool synonyms = !physicalRelation &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym);
    if (synonyms && !localOracle) objects(CatalogObjectKind::Synonym);
    std::set<std::string> schemas;
    // Retain qualified alternatives outside the written path. Rank visible
    // relations below CTEs, without manufacturing a binding for $user.
    std::set<std::string> pathOwners;
    if (dialect == Dialect::PostgreSQL && qualifier.empty() && names.postgresSearchPath &&
        !names.postgresSearchPathUnknown && names.postgresSearchPath->size() <= 64) {
      for (const auto &entry : *names.postgresSearchPath) {
        if (entry.name == "$user") break;
        if (!entry.name.empty()) pathOwners.insert(entry.name);
      }
    }
    const auto listing = matchingRelations({}, schemas);
    if (!listing.empty()) projectionAliasSites();
    const bool cachedListing = !listing.empty() && !catalog->current();
    for (const auto &table : listing) {
      stop();
      if (!table.schema.empty())
        schemas.insert(table.schema);
      const auto &ns = mysqlDatabaseQualifier() ? table.database : table.schema;
      if (!catalogQualifierMatches(table.database, table.schema)) continue;
      // Keep a physical dbo.inserted reachable without inserting a name that
      // would resolve to a read-only rowset instead, even in a write slot.
      const bool shadowed = (triggerSources && sqlServerTriggerRowsetName(table.name)) ||
          (!visibleCtes.empty() && visibleCtes.count(relationKey(table.name)));
      if (shadowed && table.schema.empty()) continue;
      const bool qualify = shadowed || qualifiesCatalogName(table.schema);
      auto label = qualify ? table.schema + "." + table.name : table.name;
      auto insert = spelling(table.name, quotedPrefix);
      auto replacement = result.replacement;
      std::string_view filterText;
      const bool temporary = table.sessionTemporary ||
          (tempDbTable(table.database, table.name, table.kind) && key(table.schema) == "DBO");
      if (sqlServerSchemaGap() && !temporary && (key(table.database) != key(names.database) || names.schema.empty())) {
        // The remote default is unknown. Offer an explicit schema, replacing
        // only the second dot and the name, never an intervening comment.
        if (!includeSchemaGap(replacement)) continue;
        label = table.schema + "." + table.name;
        filterText = table.name;
        insert = spelling(table.schema, true) + "." + insert;
      } else if (qualify) {
        insert = spelling(table.schema) + "." + insert;
        if (shadowed || nameSite.sqlServerSchemaBoundModule) filterText = table.name;
      }
      int priority = 125;
      if (dialect == Dialect::PostgreSQL && qualifier.empty() && !table.schema.empty()) {
        if (table.schema == names.schema) priority = 129;
        else if (pathOwners.count(table.schema)) priority = 127;
      }
      add(label, insert, ns + (cachedListing ? " · cached" : ""),
          table.kind == ObjectKind::Table ? CompletionKind::Table
            :table.kind==ObjectKind::MaterializedView?CompletionKind::MaterializedView:CompletionKind::View,
          priority, std::string::npos, 0, replacement, filterText, table.comment);
    }
    if (synonyms && localOracle) {
      // CTEs and current-owner relations bind before public synonyms.
      auto occupied = std::move(visibleCtes);
      for (const auto &table : listing) occupied.insert(relationKey(table.name));
      objects(CatalogObjectKind::Synonym, {}, &occupied);
    }
    if (qualifier.empty())
      for (const auto &schema : schemas)
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema",
            CompletionKind::Schema, 118);
    catalogPrefixes();
  }

void Completer::catalogPrefixes() {
    if (!catalog || parameterPrefix ||
        (dialect == Dialect::SQLServer && expect == Expect::Relation && openingParenthesisFollows())) return;
    // In a scalar expression, resolving a column or a callable is stronger
    // evidence than the first component of a possible function path.
    const int schemaPriority = expect == Expect::Expression ? 82 : 118;
    const int databasePriority = expect == Expect::Expression ? 80 : 120;
    if ((dialect == Dialect::SQLServer || (names.olapCatalogs && names.separateMySqlSchema)) && qualifier.empty()) {
      if (!names.schema.empty())
        add(names.schema, spelling(names.schema, quotedPrefix) + qualifierSuffix(), "schema",
            CompletionKind::Schema, schemaPriority);
      for (const auto &schema : namespaceNames(names, CatalogObjectKind::Schema, names.schema))
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema", CompletionKind::Schema, schemaPriority);
    }
    if (nameSite.sqlServerSchemaBoundModule) return;
    if (qualifier.empty() && (mysqlDatabaseQualifier() || names.olapCatalogs || dialect == Dialect::SQLServer)) {
      if (!prefix.empty() && !names.database.empty())
        add(names.database, spelling(names.database, quotedPrefix) + qualifierSuffix(), "database",
            CompletionKind::Database, databasePriority);
      // A suppressed current name must not consume the peer listing cap.
      for (const auto &database : namespaceNames(names, CatalogObjectKind::Database, names.database))
        add(database, spelling(database, quotedPrefix) + qualifierSuffix(), "database",
            CompletionKind::Database, databasePriority);
    } else if ((dialect == Dialect::SQLServer || dialect == Dialect::Trino || names.olapCatalogs) &&
               qualifier.size() == 1) {
      auto target = names;
      if (names.olapCatalogs) target.separateMySqlSchema = true;
      target.database = qualifier.front();
      if (target.database != names.database) target.schema.clear();
      if (!target.schema.empty())
        add(target.schema, spelling(target.schema, quotedPrefix) + qualifierSuffix(), "schema of " + target.database,
            CompletionKind::Schema, 90);
      for (const auto &schema : namespaceNames(target, CatalogObjectKind::Schema, target.schema))
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema of " + target.database,
            CompletionKind::Schema, 90);
    }
  }

void Completer::sqlServerFunctionPrefixes() {
    if (dialect != Dialect::SQLServer || !catalog || expect != Expect::Expression ||
        (!expressionSlot && !nameSite.expression) || parameterPrefix || sqlServerInstanceMethod ||
        nameSite.sqlServerStaticMethod || nameSite.sqlServerFullText != SqlServerFullTextCompletion::None ||
        qualifier.size() > 1 || (qualifier.empty() && prefix.empty()) || openingParenthesisFollows())
      return;
    // A visible alias followed by a dot is a row, even if the server also
    // has a database with the same spelling. Keep column completion local.
    if (!qualifier.empty()) {
      const auto owner = relationKey(qualifier.front());
      for (const auto &sourceTable : visible) {
        stop();
        if (relationKey(sourceTable.alias) == owner) return;
      }
    }
    catalogPrefixes();
  }

std::vector<CatalogObjectDefinition> Completer::rankedObjects(
    const NameResolutionContext &lookup, CatalogObjectKind kind, CompletionKind completion,
    const ObjectLabel &labelFor) {
  if (!catalog) return {};
  return rankedNames(completion,
      [&](std::size_t count, const auto &matches) {
        return catalog->matchingObjects(lookup, kind, count,
            [&](const auto &database, const auto &schema, const auto &name, const auto &parent) {
              stop();
              if (!labelFor) return matches(name);
              const auto label = labelFor(database, schema, name, parent);
              return label && matches(*label);
            });
      });
}

std::vector<std::string> Completer::rankedTableObjects(const std::vector<std::string> &table,
    CatalogObjectKind kind, const TableObjectNameFilter &eligible) {
  if (!catalog || table.empty()) return {};
  const auto completion = kind == CatalogObjectKind::Statistic ? CompletionKind::Statistic : CompletionKind::Index;
  return rankedNames(completion,
      [&](std::size_t count, const auto &matches) {
        return catalog->matchingTableObjects(names, table, kind, count, [&](const auto &name) {
          stop();
          return (!eligible || eligible(name)) && matches(name);
        });
      });
}

void Completer::objects(CatalogObjectKind kind, std::optional<bool> tableValued,
                        const std::set<std::string> *oracleSourceNames) {
    if(!catalog)return;
    if (qualifier.empty() && ((kind == CatalogObjectKind::Database &&
        (dialect == Dialect::SQLServer || mysqlDatabaseQualifier())) ||
        (kind == CatalogObjectKind::Schema && dialect == Dialect::SQLServer))) {
      const bool databases = kind == CatalogObjectKind::Database;
      for (const auto &name : namespaceNames(names, kind))
        add(name, spelling(name, quotedPrefix), databases ? "database" : "schema",
            databases ? CompletionKind::Database : CompletionKind::Schema, 125);
      return;
    }
    const auto publicSynonym = kind == CatalogObjectKind::Synonym &&
        nameSite.kind == NameCompletionKind::OracleSynonym ? nameSite.oraclePublicSynonym : std::optional<bool>{};
    const bool tenantObject = kind == CatalogObjectKind::TableGroup;
    if (dialect == Dialect::Trino && qualifier.empty() && kind != CatalogObjectKind::Database)
      trinoCatalogPrefixes();
    if (tenantObject && !qualifier.empty()) return;
    // SHOW CREATE and REFRESH resolve typed objects rather than generic
    // relation slots, but their catalog and database prefixes are identical.
    const bool olapPath = names.olapCatalogs &&
        (kind == CatalogObjectKind::Table || kind == CatalogObjectKind::View ||
         kind == CatalogObjectKind::MaterializedView || kind == CatalogObjectKind::Procedure);
    if (olapPath) catalogPrefixes();
    else if (qualifier.empty() && (!oracleSourceNames || !prefix.empty()) &&
       kind!=CatalogObjectKind::Schema && kind!=CatalogObjectKind::Database && !tenantObject && !publicSynonym.value_or(false)) {
      const auto owner = mysqlDatabaseQualifier() ? CatalogObjectKind::Database : CatalogObjectKind::Schema;
      for (const auto &space : namespaceNames(names, owner))
        add(space, spelling(space, quotedPrefix) + qualifierSuffix(), "namespace", CompletionKind::Schema, 105);
    }
    const auto labelFor = [&](const std::string &database, const std::string &schema,
                              const std::string &name, const std::string &) -> std::optional<std::string> {
      if (kind == CatalogObjectKind::Synonym && dialect == Dialect::Oracle) {
        const bool isPublic = schema == "PUBLIC";
        if (oracleSourceNames && ((!isPublic && !schema.empty() && schema != names.schema) ||
            oracleSourceNames->count(relationKey(name)))) return {};
        if (publicSynonym && *publicSynonym != isPublic) return {};
        if (isPublic) {
          if (!qualifier.empty()) return {};
          return name;
        }
      }
      if (!catalogQualifierMatches(database, schema)) return {};
      if (qualifier.empty() && kind != CatalogObjectKind::Schema && kind != CatalogObjectKind::Database &&
          !tenantObject && !schema.empty() && key(schema) != key(names.schema) && !mysqlDatabaseQualifier())
        return schema + "." + name;
      return name;
    };
    // A TVP needs READONLY only in a formal parameter. Reuse the
    // catalog's typed shape, never the detail string or the type's name.
    const bool parameterType = dialect == Dialect::SQLServer && kind == CatalogObjectKind::Type &&
                               routineSite.sqlServerParameterType;
    bool appendReadOnly = false, scalarOnly = false;
    if (parameterType) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End) {
        appendReadOnly = skipHorizontal(result.replacement.end) == source.size();
      } else {
        // Leave existing modifiers, partially typed suffixes and comments
        // in the buffer. The replacement covers only the chosen type name.
        const auto modifier = next->kind == TokenKind::Word ? fold(next->value) : std::string{};
        appendReadOnly = isSymbol(*next, ",") || isSymbol(*next, ")") ||
                         modifier == "AS" || modifier == "WITH";
        scalarOnly = isSymbol(*next, "=") || modifier == "OUT" || modifier == "OUTPUT";
      }
    }
    auto emit=[&](const CatalogObjectDefinition &o, CompletionKind completion){
      stop();
      const auto visible = labelFor(o.database, o.schema, o.name, o.parent);
      if (!visible) return;
      const auto &label = *visible;
      auto insert = (label == o.name ? std::string{} : spelling(o.schema) + ".") + spelling(o.name, quotedPrefix);
      auto detail = o.parent.empty() ? o.detail : o.parent + " · " + o.detail;
      if (parameterType && o.sqlServerTableType) {
        if (scalarOnly || !options.language.sqlServerAtLeast(10)) return;
        if (appendReadOnly) {
          const bool lower = options.keywordCase == KeywordCase::Lower ||
              (options.keywordCase == KeywordCase::Preserve && prefix != fold(prefix));
          insert += lower ? " readonly" : " READONLY";
        }
      }
      if (completion == CompletionKind::Synonym && o.oracleSynonym) {
        const auto &target = *o.oracleSynonym;
        detail = o.schema == "PUBLIC" ? "public synonym" : "synonym";
        if (target.remote) detail += " · remote";
        if (!target.target.empty()) {
          detail += " → ";
          for (std::size_t i = 0; i < target.target.size(); ++i) {
            if (target.target[i].empty()) continue;
            if (i && !target.target[i - 1].empty()) detail += ".";
            detail += spelling(target.target[i]);
          }
        }
      }
      if (!catalog->current()) detail += " · cached";
      add(label,insert,std::move(detail),completion,125,
          std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, o.comment);
    };
    if(kind==CatalogObjectKind::Table || kind==CatalogObjectKind::View || kind==CatalogObjectKind::MaterializedView) {
      const auto type = kind == CatalogObjectKind::Table ? ObjectKind::Table
          : kind == CatalogObjectKind::View ? ObjectKind::View : ObjectKind::MaterializedView;
      const auto completion = type == ObjectKind::Table ? CompletionKind::Table
          : type == ObjectKind::View ? CompletionKind::View : CompletionKind::MaterializedView;
      std::set<std::string> schemas;
      for (const auto &table : matchingRelations(type, schemas)) {
        CatalogObjectDefinition object{kind, table.database, table.schema, table.name, {}, {}};
        object.comment = table.comment;
        emit(object, completion);
      }
      return;
    }
    if(kind==CatalogObjectKind::Function || kind==CatalogObjectKind::Procedure) {
      const auto needle = fold(prefix);
      auto list = catalog->matchingRoutines(qualifiedCatalogContext(), kind == CatalogObjectKind::Procedure,
                                            options.maxCatalogEntries + 1,
          [&](const auto &database, const auto &schema, const auto &package, const auto &name) {
            stop();
            return package.empty() && catalogQualifierMatches(database, schema) &&
                   nameMatch(catalogLabel(schema, name), needle, true).has_value();
          });
      result.truncated|=list.size()>options.maxCatalogEntries;
      for(std::size_t i=0;i<std::min(list.size(),options.maxCatalogEntries);++i) {
        const auto &r = list[i];
        if (tableValued && (r.kind == RoutineKind::TableFunction) != *tableValued) continue;
        CatalogObjectDefinition object{kind, r.database, r.schema, r.name, {},
            std::to_string(r.minArguments) + "…" + std::to_string(r.maxArguments) + " arguments"};
        object.comment = r.comment;
        emit(object, kind == CatalogObjectKind::Function ? CompletionKind::Function : CompletionKind::Procedure);
      }
      return;
    }
    static const std::map<CatalogObjectKind,CompletionKind> kinds={
      {CatalogObjectKind::Database,CompletionKind::Database},{CatalogObjectKind::Schema,CompletionKind::Schema},
      {CatalogObjectKind::Index,CompletionKind::Index},{CatalogObjectKind::Sequence,CompletionKind::Sequence},
      {CatalogObjectKind::Trigger,CompletionKind::Trigger},{CatalogObjectKind::Type,CompletionKind::Type},
      {CatalogObjectKind::Synonym,CompletionKind::Synonym},{CatalogObjectKind::Package,CompletionKind::Package},
      {CatalogObjectKind::Event,CompletionKind::Event},{CatalogObjectKind::Role,CompletionKind::Keyword},
      {CatalogObjectKind::TableGroup,CompletionKind::TableGroup},
      {CatalogObjectKind::Tablespace,CompletionKind::Schema},
      {CatalogObjectKind::Publication,CompletionKind::Keyword},{CatalogObjectKind::Subscription,CompletionKind::Keyword},
      {CatalogObjectKind::ChangeStream,CompletionKind::Keyword},
      {CatalogObjectKind::Projection,CompletionKind::Table}};
    auto found=kinds.find(kind);if(found==kinds.end())return;
    auto lookup = qualifiedCatalogContext();
    if (dialect == Dialect::Trino && kind == CatalogObjectKind::Database) lookup.database.clear();
    const auto listing = rankedObjects(lookup, kind, found->second, labelFor);
    // Offer private synonyms first regardless of catalog order. Identical
    // insertion spellings are deduplicated by add(), retaining the local target.
    if (oracleSourceNames)
      for (const auto &object : listing)
        if (object.schema != "PUBLIC") emit(object, found->second);
    for (const auto &object : listing)
      if (!oracleSourceNames || object.schema == "PUBLIC") emit(object, found->second);
  }

void Completer::oracleSequenceValues() {
    if (!catalog || !detail::oracleSequenceProfile({dialect, options.language.extension}) ||
        parameterPrefix || qualifier.size() > 2 || (!expressionSlot && !routineSite.scalarVariable)) return;
    if (!options.suggestSequenceNames && qualifier.empty()) return;
    if (skipOracleMemberScan()) return;
    if (cursorQuery && !routineSite.scalarVariable) {
      if (!oracleSequenceCursor) return;
      const auto allowed = detail::oracleSequenceSlots(*cursorQuery, oracleSequenceProjection, options.language,
                                                       [&] { stop(); });
      if (oracleSequenceCursor >= allowed.size() || !allowed[oracleSequenceCursor]) return;
    }
    const auto memberOf = [&](const std::string &schema, const std::string &name) {
      return (qualifier.size() == 1 && qualifier.front() == name && (schema.empty() || schema == names.schema)) ||
             (qualifier.size() == 2 && qualifier.front() == schema && qualifier.back() == name);
    };
    // In seq.ne| the prefix belongs to NEXTVAL, not to the sequence.
    // Resolve the owner independently, even if sequence-name hints are off.
    std::vector<CatalogObjectDefinition> sequenceNames;
    if (!qualifier.empty())
      sequenceNames = catalog->matchingObjects(names, CatalogObjectKind::Sequence, 1,
          [&](const auto &, const auto &schema, const auto &name, const auto &) {
            stop();
            return memberOf(schema, name);
          });
    if (options.suggestSequenceNames && qualifier.size() < 2) {
      auto candidates = rankedObjects(names, CatalogObjectKind::Sequence, CompletionKind::Sequence,
          [&](const auto &, const auto &schema, const auto &name, const auto &) -> std::optional<std::string> {
            if (memberOf(schema, name) || (!qualifier.empty() && qualifier.front() != schema)) return {};
            return qualifier.empty() && !schema.empty() && schema != names.schema ? schema + "." + name : name;
          });
      sequenceNames.insert(sequenceNames.end(), std::make_move_iterator(candidates.begin()),
                           std::make_move_iterator(candidates.end()));
    }
    for (const auto &sequence : sequenceNames) {
      stop();
      const std::string detail = sequence.schema.empty() ? "sequence" : "sequence · " + sequence.schema;
      const bool inCurrentSchema = sequence.schema.empty() || sequence.schema == names.schema;
      if (memberOf(sequence.schema, sequence.name)) {
        for (const std::string member : {"NEXTVAL", "CURRVAL"}) {
          const auto shadowed = [&](const auto &relation) {
            const bool matching = qualifier.size() == 1 ? qualifier.front() == relation.alias :
                relation.table.alias.empty() && qualifier == relation.table.name;
            if (!matching) return false;
            const auto table = definition(relation);
            return !table || !table->complete || std::any_of(table->columns.begin(), table->columns.end(),
                [&](const auto &column) { return column.name == member; });
          };
          if (!std::any_of(visible.begin(), visible.end(), shadowed))
            add(member, spelling(member, quotedPrefix), detail, CompletionKind::Sequence, 133,
                std::string::npos, 0, result.replacement, {}, sequence.comment);
        }
      } else if (options.suggestSequenceNames &&
                 (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == sequence.schema))) {
        const bool qualify = qualifier.empty() && !inCurrentSchema;
        const auto label = qualify ? sequence.schema + "." + sequence.name : sequence.name;
        const auto insert = qualify ? spelling(sequence.schema) + "." + spelling(sequence.name, quotedPrefix)
                                    : spelling(sequence.name, quotedPrefix);
        add(label, insert + qualifierSuffix(), detail, CompletionKind::Sequence, 121,
            std::string::npos, 0, result.replacement, {}, sequence.comment);
      }
    }
  }

auto Completer::oracleCollectionMembers(Invocation site) -> bool {
    if (dialect != Dialect::Oracle || options.language.extension != SqlExtension::None ||
        !routineHeader || parameterPrefix || qualifier.empty() || qualifier.size() > 2 ||
        (site != Invocation::Expression && site != Invocation::Procedure) ||
        (routineQueryContext && routineQueryContext->environment == SemanticEnvironment::Sql)) return false;
    const bool procedure = site == Invocation::Procedure;
    for (auto scope = visibleRoutineScope(); scope; scope = routine.ast.scopes[scope].parent) {
      for (const auto id : routine.ast.scopes[scope].symbols) {
        stop();
        const auto &symbol = routine.ast.symbols[id];
        if (key(symbol.name) != key(qualifier.back()) || !routineSymbolVisible(symbol, cursor) ||
            !sqlRoutineSymbolVisible(routine.ast, symbol) ||
            (qualifier.size() == 2 && key(routineSymbolLabel(routine.ast, symbol)) != key(qualifier.front())))
          continue;
        const auto *base = &symbol;
        while (!base->oracleCollectionType && base->typeSource && base->typeSourceFields.empty())
          base = &routine.ast.symbols.at(base->typeSource);
        auto kind = OracleCollectionKind::Varray;
        if (base->oracleCollectionType) {
          const auto &type = routine.ast.oracleCollectionTypes.at(base->oracleCollectionType);
          kind = type.index ? OracleCollectionKind::AssociativeArray :
                  type.varrayLimit ? OracleCollectionKind::Varray : OracleCollectionKind::NestedTable;
        } else if (!oracleSystemVarray(base->type.name)) {
          return false;
        }
        if (procedure && !routineSymbolWritable({dialect, options.language.extension}, symbol)) return true;
        const bool opened = openingParenthesisFollows();
        for (const auto &method : oracleCollectionMethods) {
          if (method.procedure() != procedure || !method.maxArguments(kind)) continue;
          const std::string name(method.name);
          // Collection methods such as EXISTS and DELETE are syntax here.
          const auto insert = quotedPrefix ? quote(name) : name;
          const bool arguments = method.minimum && !opened;
          add(name, arguments ? insert + "()" : insert, "PL/SQL collection method",
              procedure ? CompletionKind::Procedure : CompletionKind::Function, 154,
              arguments ? insert.size() + 1 : insert.size());
        }
        return true;
      }
    }
    return false;
  }

auto Completer::db2OlapSite() -> bool {
    // A nested SELECT starts a new scope, even inside an outer OLAP argument.
    // Prefer the query containing the probe. Only inspect expressions on its
    // path, never an unrelated window or an enclosing query's expressions.
    if (cursorQuery) {
      if (cursorQuery->kind != StatementKind::Select) return false;
      const auto at = routineQueryContext ? result.replacement.begin : result.replacement.begin - base;
      std::vector<ExprId> pending;
      const auto available = [&](ExprId root) {
        stop();
        if (!root) return false;
        const auto &top = cursorQuery->expressions.at(root);
        if (at < top.origin.begin || at >= top.origin.end) return false;
        pending.push_back(root);
        while (!pending.empty()) {
          stop();
          const auto &expr = cursorQuery->expressions.at(pending.back());
          pending.pop_back();
          if (at < expr.origin.begin || at >= expr.origin.end) continue;
          if (expr.origin.begin == at && (expr.kind == ExprKind::Name || expr.kind == ExprKind::Call ||
                                          expr.kind == ExprKind::Window))
            return true;
          if (expr.kind == ExprKind::Window) continue;
          const auto kind = callKind(expr, dialect);
          if (kind == RoutineKind::Window || kind == RoutineKind::Aggregate) continue;
          pending.insert(pending.end(), expr.operands.begin(), expr.operands.end());
        }
        return false;
      };
      for (const auto &projection : cursorQuery->projections)
        if (available(projection.expression)) return true;
      for (const auto &key : cursorQuery->orderBy)
        if (available(key.expression)) return true;
      return false;
    }
    // Incomplete SQL may not yield a query yet. Walk only the active block.
    std::size_t depth = 0;
    for (auto i = before.size(); i > 0;) {
      if ((i & 63u) == 0) stop();
      const auto &t = before[--i];
      if (isSymbol(t, ")")) { ++depth; continue; }
      if (isSymbol(t, "(")) {
        if (depth) { --depth; continue; }
        if (!i || before[i - 1].kind != TokenKind::Word) continue;
        const auto owner = fold(before[i - 1].value);
        if (owner == "OVER") return false;
        if (i >= 2 && isSymbol(before[i - 2], ".")) continue;
        const auto op = builtinOperator(dialect, {owner}, {false}, 0);
        if (op && (op->kind == RoutineKind::Window || op->kind == RoutineKind::Aggregate))
          return false;
        continue;
      }
      if (depth || t.kind != TokenKind::Word) continue;
      const auto keyword = fold(t.value);
      if (keyword == "SELECT") return true;
      if (keyword == "ORDER" && wordAt(before, i + 1, "BY")) return !windowOpening;
      if (keyword == "WHERE" || keyword == "HAVING" || keyword == "GROUP" || keyword == "ON" ||
          keyword == "FROM" || keyword == "VALUES" || keyword == "FETCH") return false;
    }
    return false;
  }

void Completer::functions(Invocation site) {
    if (dialect == Dialect::SQLServer && parameterPrefix && site == Invocation::Expression &&
        !prefix.empty() && prefix.front() == '@' && prefix.compare(0, 2, "@@") != 0) return;
    if (oracleCollectionMembers(site)) return;
    const bool tableValued = site == Invocation::RowSource;
    const bool procedure = site == Invocation::Procedure || (tableValued && dialect == Dialect::Firebird);
    const bool trigger = site == Invocation::TriggerFunction;
    const bool eventTrigger = site == Invocation::EventTriggerFunction;
    const bool bareCall = dialect == Dialect::SQLServer && (procedure || site == Invocation::ExecuteScalar);
    const bool opened = openingParenthesisFollows();
    if (site == Invocation::Expression && sqlServerTriggerBody() && !routine.ast.sqlServerTrigger->events.empty() &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("COLUMNS_UPDATED", opened ? "COLUMNS_UPDATED" : "COLUMNS_UPDATED()", "trigger change mask",
          CompletionKind::Function, 132);
    if (dialect == Dialect::Teradata && site == Invocation::Expression && qualifier.empty() &&
        !quotedPrefix && cursorQuery && cursorQuery->teradataSample)
      add("SAMPLEID", "SAMPLEID", "Teradata sample number", CompletionKind::Keyword, 136);
    if (dialect == Dialect::Trino && site == Invocation::Expression && qualifier.empty() && !quotedPrefix) {
      add("CURRENT_PATH", "CURRENT_PATH", "current SQL path", CompletionKind::Function, 90);
      if (featureStatus(dialect, options.language, SqlFeature::TrinoCurrentNamespace) == FeatureStatus::Available) {
        add("CURRENT_CATALOG", "CURRENT_CATALOG", "current catalog", CompletionKind::Function, 90);
        add("CURRENT_SCHEMA", "CURRENT_SCHEMA", "current schema", CompletionKind::Function, 90);
      }
    }
    if (postgresMergeReturning && !procedure && !tableValued && qualifier.empty() && !quotedPrefix) {
      add("MERGE_ACTION", opened ? "MERGE_ACTION" : "MERGE_ACTION()",
          "write action for this row", CompletionKind::Function, 135);
    }
    if (site == Invocation::Expression && expect == Expect::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      if (const auto expected = expectedComparisonType();
          expected && (expected->family == TypeFamily::Date ||
                       expected->family == TypeFamily::Timestamp ||
                       expected->family == TypeFamily::Time)) {
        const int prio = prefix.empty() ? 155 : 138;
        add("CURRENT_TIMESTAMP", "CURRENT_TIMESTAMP", "current date and time", CompletionKind::Function, prio);
        if (expected->family == TypeFamily::Date)
          add("CURRENT_DATE", "CURRENT_DATE", "current date", CompletionKind::Function, prio + 1);
      }
    }
    auto call = [&](const std::string &label, const std::string &name,
                    const std::string &detail, CompletionKind kind,
                    int priority, std::string_view comment = {}) {
      const bool parentheses = bareCall || opened;
      add(label, name + (parentheses ? "" : "()"), detail, kind, priority,
          parentheses ? name.size() : name.size() + 1, 0, result.replacement, {}, comment);
    };
    if (nameSite.mysqlIndexExpression) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
            featureStatus(dialect, options.language, SqlFeature::MySqlExpressionIndex) == FeatureStatus::Available) {
          if (nameSite.mysqlIndexCastInput) {
            call("JSON_EXTRACT", "JSON_EXTRACT", "从 JSON 文档提取索引值", CompletionKind::Function, 151);
            call("JSON_KEYS", "JSON_KEYS", "提取 JSON 对象的键数组", CompletionKind::Function, 142);
          }
          // Immediately after CASE both WHEN and a simple selector are legal.
          if (nameSite.keywords.size() == 1 && nameSite.keywords.front() == "WHEN")
            grammarKeyword("WHEN", "CASE WHEN", 150);
          call("IF", "IF", "IF(条件, 命中值, 其他值)", CompletionKind::Function, 141);
          if (!opened) {
            const auto next = nextCompletionToken();
            const bool when = next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "WHEN";
            grammarKeyword(when ? "CASE" : "CASE WHEN ", "CASE WHEN 条件 THEN 表达式 ELSE NULL END", 140);
          }
          for (const auto *name : {"IFNULL", "NULLIF", "COALESCE", "CAST", "UPPER", "SUBSTRING",
                                   "CONCAT", "REPLACE", "ROUND", "CHAR_LENGTH", "LENGTH"})
            call(name, name, "函数索引表达式", CompletionKind::Function, 120);
        }
        for (const auto *name : {"JSON_DEPTH", "JSON_LENGTH"})
          call(name, name, "expression index function", CompletionKind::Function, 120);
        if (dialect != Dialect::TiDB)
          for (const auto *name : {"ABS", "LOWER", "TRIM"})
            call(name, name, "expression index function", CompletionKind::Function, 120);
      }
      return;
    }
    if (isDorisGrammar(options.language.extension) && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      call("CAST", "CAST", "CAST(表达式 AS 目标类型)", CompletionKind::Function, 85);
      if (!detail::dorisBefore4(options.language))
        call("TRY_CAST", "TRY_CAST", "TRY_CAST(表达式 AS 目标类型)", CompletionKind::Function, 85);
    }
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
        site == Invocation::Expression && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      call("CONVERT", "CONVERT", "CONVERT(expr, type) / CONVERT(expr USING charset)", CompletionKind::Function, 85);
    if (site == Invocation::Expression && qualifier.empty() && !quotedPrefix && !parameterPrefix &&
        nameSite.mySqlFullText != MySqlFullTextCompletion::Term &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlFullTextSearch)) {
      add("MATCH", opened ? "MATCH" : "MATCH() AGAINST ('')", "full-text relevance",
          CompletionKind::Function, 85, opened ? 5 : 6);
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(17) && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix)
      for (const auto *name : {"JSON_EXISTS", "JSON_VALUE", "JSON_QUERY"})
        call(name, name, "PostgreSQL SQL/JSON", CompletionKind::Function, 85);
    if (dialect == Dialect::Oracle && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix)
      for (const auto *name : {"JSON_VALUE", "JSON_QUERY"})
        call(name, name, "Oracle SQL/JSON", CompletionKind::Function, 85);
    if (options.language.extension == SqlExtension::ClickHouse && site == Invocation::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      for (const auto &function : clickHouseArrayFunctions)
        call(function.name, function.name, "ClickHouse higher-order array function", CompletionKind::Function, 85);
      for (const auto *function : {"map", "mapKeys", "mapValues", "mapFromArrays", "MAP_FROM_ARRAYS"})
        call(function, function, "ClickHouse Map", CompletionKind::Function, 85);
      for (const auto *function : {"array", "arrayElement", "arrayElementOrNull"})
        call(function, function, "ClickHouse Array", CompletionKind::Function, 85);
      for (const auto *function : {"tuple", "tupleElement"})
        call(function, function, "ClickHouse Tuple", CompletionKind::Function, 85);
    }
    if (options.language.extension == SqlExtension::DuckDb && site == Invocation::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      for (const std::string function : {"list_transform", "list_filter", "list_reduce"}) {
        const std::string placeholder = function == "list_reduce" ? "lambda acc, x: " : "lambda x: ";
        const auto snippet = function + "(list, " + placeholder + ")";
        add(function, opened ? function : snippet, "DuckDB higher-order list function", CompletionKind::Function,
            85, function.size() + (opened ? 0 : 1), opened ? 0 : 4);
      }
    }
    if (options.language.extension == SqlExtension::DuckDb && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix)
      call("COLUMNS", "COLUMNS", "DuckDB column selection", CompletionKind::Function, 85);
    if (options.language.extension == SqlExtension::StarRocks && site == Invocation::Expression &&
        !before.empty() && wordAt(before, before.size() - 1, "QUALIFY") &&
        qualifier.empty() && !quotedPrefix) {
      for (const auto *name : {"ROW_NUMBER", "RANK", "DENSE_RANK"}) {
        const std::string insertion = opened ? name : std::string(name) + "()";
        add(name, insertion, "StarRocks ranking function", CompletionKind::Function, 155, insertion.size());
      }
    }
    const auto pgOwners = qualifier.empty() ? names.postgresRoutinePath() : std::vector<std::string>{};
    const auto routinePrefix = [&](const std::string &database, const std::string &schema,
                                   const std::string &package) -> std::optional<std::vector<std::string>> {
      if (package.empty()) {
        if (!catalogQualifierMatches(database, schema)) return {};
        const bool qualify = qualifier.empty() && !schema.empty() &&
            ((dialect == Dialect::SQLServer && !procedure) || dialect == Dialect::Db2 ||
             key(schema) != key(names.schema)) &&
            !mysqlDatabaseQualifier();
        return qualify ? std::vector<std::string>{schema} : std::vector<std::string>{};
      }
      if (dialect == Dialect::Firebird && database == names.database) {
        if (qualifier.empty()) return std::vector<std::string>{package};
        if (qualifier.size() == 1 && key(qualifier.front()) == key(package)) return std::vector<std::string>{};
        return {};
      }
      if (dialect != Dialect::Oracle || database != names.database) return {};
      if (qualifier.empty()) {
        if (!schema.empty() && key(schema) != key(names.schema)) return std::vector<std::string>{schema, package};
        return std::vector<std::string>{package};
      }
      if (qualifier.size() == 1) {
        if (key(qualifier.front()) == key(schema)) return std::vector<std::string>{package};
        if (key(qualifier.front()) == key(package) &&
            (names.schema.empty() || key(schema) == key(names.schema))) return std::vector<std::string>{};
      } else if (qualifier.size() == 2 && key(qualifier[0]) == key(schema) &&
                 key(qualifier[1]) == key(package)) {
        return std::vector<std::string>{};
      }
      return {};
    };
    const bool indexExpression = indexExpressionList ||
        (cursorQuery && cursorQuery->kind == StatementKind::Create &&
         cursorQuery->ddl && cursorQuery->ddl->object == ObjectKind::Index &&
         dialect == Dialect::PostgreSQL);
    const auto emit = [&](const RoutineDefinition &r, std::string_view category) {
      if (postgresPageExpression && r.kind != RoutineKind::Scalar && r.kind != RoutineKind::Unknown) return;
      if (site == Invocation::Expression && options.language.extension == SqlExtension::Dameng &&
          (!routineQueryContext || routineQueryContext->environment == SemanticEnvironment::Sql) &&
          damengOutputSignature(r)) return;
      if (site == Invocation::ExecuteScalar && options.language.extension == SqlExtension::Dameng &&
          !damengModuleFunction(r)) return;
      if (r.procedure != procedure || trigger != (r.kind == RoutineKind::TriggerFunction) ||
          eventTrigger != (r.kind == RoutineKind::EventTriggerFunction)) return;
      if (tableValued && dialect == Dialect::Firebird && r.kind != RoutineKind::TableFunction) return;
      if (r.proceduralScope) {
        const bool scoped = qualifier.size() == 1 && r.proceduralLabel == qualifier.front();
        if (r.oracleRecordType && !options.language.oracleAtLeast(18)) return;
        if (scoped || (qualifier.empty() && r.proceduralUnqualified))
          call(r.name, spelling(r.name, quotedPrefix), r.oracleRecordType
                   ? "PL/SQL record constructor" : "local PL/SQL subprogram",
               r.procedure ? CompletionKind::Procedure : CompletionKind::Function, 152);
        return;
      }
      if (indexExpression &&
          (r.kind == RoutineKind::Aggregate || r.kind == RoutineKind::Window ||
           r.kind == RoutineKind::TableFunction || r.volatility == FunctionVolatility::Stable ||
           r.volatility == FunctionVolatility::Volatile)) return;
      if (dialect == Dialect::SQLServer && !procedure &&
          (r.kind == RoutineKind::TableFunction) != tableValued) return;
      if (dialect == Dialect::Oracle && !procedure) {
        if (r.oracleSqlMacro) {
          if (featureStatus(dialect, options.language, oracleMacroFeature(*r.oracleSqlMacro)) != FeatureStatus::Available)
            return;
          const bool procedural = routineQueryContext &&
              routineQueryContext->environment != SemanticEnvironment::Sql;
          if (!procedural && (*r.oracleSqlMacro == OracleSqlMacroKind::Table) != tableValued)
            return;
        } else if (tableValued && r.kind != RoutineKind::TableFunction) {
          return;
        }
      }
      if (site == Invocation::ExecuteScalar && r.kind != RoutineKind::Scalar &&
          r.kind != RoutineKind::Unknown) return;
      if (tableValued && dialect == Dialect::PostgreSQL &&
          (r.kind == RoutineKind::Aggregate || r.kind == RoutineKind::Window)) return;
      if (!procedure && dialect == Dialect::PostgreSQL && r.schema == "pg_catalog") {
        const auto name = fold(r.name);
        if (name == "MODE" || name == "PERCENTILE_DISC" || name == "PERCENTILE_CONT") return;
      }
      const auto scope = routinePrefix(r.database, r.schema, r.packageName);
      if (!scope) return;
      std::string label, insertion;
      for (const auto &part : *scope) {
        label += part + ".";
        insertion += spelling(part) + ".";
      }
      if (!r.packageName.empty() && !scope->empty())
        add(label.substr(0, label.size() - 1), insertion, dialect == Dialect::Firebird ? "Firebird package" : "Oracle package",
            CompletionKind::Package, 115);
      const bool onDb2Path = dialect == Dialect::Db2 && names.db2RoutinePath &&
          db2PathContains(*names.db2RoutinePath, r.schema);
      int priority = onDb2Path ? 125 : 110;
      if (dialect == Dialect::PostgreSQL && qualifier.empty() && !r.schema.empty()) {
        if (r.schema == names.schema) priority = 119;
        else if (r.schema != "pg_catalog" && std::find(pgOwners.begin(), pgOwners.end(), r.schema) != pgOwners.end())
          priority = 115;
      }
      const auto name = insertion + spelling(r.name, quotedPrefix);
      const auto detail = std::to_string(r.minArguments) + ".." + (r.variadic ? "*" : std::to_string(r.maxArguments)) +
          " args" + std::string(category) + (onDb2Path ? " · SQL path" : "");
      if (sqlServerSchemaGap()) {
        // A dotted routine reference needs an explicit owner. Do not
        // borrow the active database's schema or swallow comments.
        auto replacement = result.replacement;
        if (!includeSchemaGap(replacement)) return;
        const auto qualified = spelling(r.schema, true) + "." + name;
        const bool appendParens = !bareCall && !opened;
        add(r.schema + "." + r.name, qualified + (appendParens ? "()" : ""), detail,
            procedure ? CompletionKind::Procedure : CompletionKind::Function,
            110, qualified.size() + (appendParens ? 1 : 0), 0, replacement, r.name, r.comment);
      } else if (dialect == Dialect::Firebird && procedure && r.minArguments == 0)
        add(label + r.name, name, detail, CompletionKind::Procedure, 110,
            std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, r.comment);
      else
        call(label + r.name, name, detail, procedure ? CompletionKind::Procedure : CompletionKind::Function,
             priority, r.comment);
    };
    const bool handlerRead = nameSite.mysqlHandlerExpression ||
        (cursorQuery && cursorQuery->mysqlHandler &&
            cursorQuery->mysqlHandler->action == MySqlHandlerAction::Read);
    const bool eventSchedule = routine.ast.mysqlEvent &&
        std::any_of(routine.ast.nodes.begin(), routine.ast.nodes.end(), [&](const auto &node) {
          return node.kind == ProceduralKind::EventScheduleExpression &&
                 node.expression.begin <= result.replacement.begin &&
                 result.replacement.begin < node.expression.end;
        });
    const bool oracleProceduralCall = dialect == Dialect::Oracle && routineHeader &&
        (routineSite.oracleProcedureName || routineSite.oracleScalarInitializer ||
         (routineQueryContext && routineQueryContext->environment != SemanticEnvironment::Sql));
    const bool standardQualifier = (qualifier.size() == 1 && qualifier.front() == "STANDARD") ||
        (qualifier.size() == 2 && qualifier.front() == "SYS" && qualifier.back() == "STANDARD");
    if (oracleProceduralCall && options.language.extension == SqlExtension::None &&
        site == Invocation::Expression && !parameterPrefix && !quotedPrefix && (qualifier.empty() || standardQualifier)) {
      for (const std::string builtin : {"SQLCODE", "SQLERRM"}) {
        const auto shadowed = qualifier.empty() && routineQueryContext &&
            (std::any_of(routineQueryContext->localSymbols().begin(), routineQueryContext->localSymbols().end(),
                         [&](const auto &symbol) { return symbol.name.size() == 1 && symbol.name.front() == builtin; }) ||
             std::any_of(routineQueryContext->routines.begin(), routineQueryContext->routines.end(),
                         [&](const auto &routine) {
                           return routine.proceduralScope && routine.proceduralUnqualified && routine.name == builtin;
                         }));
        if (shadowed) continue;
        if (builtin == "SQLCODE")
          add(builtin, builtin, "current PL/SQL error code", CompletionKind::Function, 140);
        else
          call(builtin, builtin, "message for a PL/SQL error code", CompletionKind::Function, 140);
      }
    }
    if (!eventSchedule && !handlerRead && routineQueryContext)
      for (const auto &r : routineQueryContext->routines)
        if (!r.name.empty() && (!r.proceduralScope || oracleProceduralCall)) emit(r, " · current routine");
    if (oracleProceduralCall && !routineQueryContext)
      forEachOracleLocalCallable(routine.ast, visibleRoutineScope(), cursor,
          [&](auto kind, auto id, bool unqualified) {
        stop();
        auto signature = kind == OracleLocalCallable::Subprogram
            ? oracleLocalSignature(routine.ast, routine.ast.oracleSubprograms[id])
            : kind == OracleLocalCallable::RecordConstructor ? oracleRecordSignature(routine.ast, id)
                                                             : oracleCollectionSignature(routine.ast, id);
        signature.proceduralUnqualified = unqualified;
        emit(signature, {});
      });
    // Local PL/SQL names above remain visible even if the catalog has no
    // matching owner. Avoid scanning every overload for WHERE alias.<caret>.
    if (!eventSchedule && !handlerRead && catalog && !skipOracleMemberScan()) {
      const auto wanted=fold(prefix);
      const auto matches = [&](const std::string &database, const std::string &schema,
                               const std::string &package, const std::string &routine, bool fuzzy) -> std::optional<int> {
        stop();
        const auto scope = routinePrefix(database, schema, package);
        if (!scope) return {};
        // Existing exact lookups include schema in the non-package display name.
        if (package.empty()) return nameMatch(catalogLabel(schema, routine), wanted, fuzzy);
        std::string label;
        for (const auto &part : *scope) label += part + ".";
        if (const auto direct = nameMatch(label + routine, wanted, fuzzy)) return direct;
        if (!scope->empty()) return nameMatch(label.substr(0, label.size() - 1), wanted, fuzzy);
        return {};
      };
      const auto lookup = qualifiedCatalogContext();
      auto listing = prefix.empty() && qualifier.empty()
          ? catalog->listRoutines(lookup, procedure, options.maxCatalogEntries + 1)
          : catalog->matchingRoutines(lookup, procedure, options.maxCatalogEntries + 1,
              [&](const auto &database, const auto &schema, const auto &package, const auto &routine) {
                return matches(database, schema, package, routine, true).has_value();
              });
      if (listing.size() > options.maxCatalogEntries) {
        listing.resize(options.maxCatalogEntries);
        result.truncated = true;
        if (!wanted.empty()) {
          DirectMatchBudget budget{options.maxItems, options.maxItems};
          auto direct = catalog->matchingRoutines(lookup, procedure, 2 * options.maxItems,
              [&](const auto &database, const auto &schema, const auto &package, const auto &routine) {
                return budget.accept(matches(database, schema, package, routine, false));
              });
          listing.insert(listing.end(), std::make_move_iterator(direct.begin()),
                                        std::make_move_iterator(direct.end()));
        }
      }
      for (const auto &r : listing) emit(r, catalog->current() ? "" : " · cached");
    }
    if (tableValued) {
      if (dialect == Dialect::PostgreSQL && !procedure &&
          (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == "pg_catalog")))
        for (const auto &builtin : builtinOperators({dialect, options.language.extension})) {
          if (!builtin.nativeTableResult) continue;
          const auto name = spelling(canonicalIdentifier(dialect, builtin.name, false), quotedPrefix);
          call(builtin.name, name, "native function returning named fields", CompletionKind::Function, 120);
        }
      if (dialect == Dialect::Oracle && qualifier.empty() && !quotedPrefix)
        call("TABLE", "TABLE", "Oracle collection row source", CompletionKind::Function, 120);
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
          options.language.postgresAtLeast(17) && qualifier.empty() && !quotedPrefix)
        call("JSON_TABLE", "JSON_TABLE", "PostgreSQL SQL/JSON row source", CompletionKind::Function, 120);
      if (dialect == Dialect::SQLServer && qualifier.empty() && !quotedPrefix)
        for (const auto kind : {SqlServerRowFunction::OpenJson, SqlServerRowFunction::StringSplit,
                                SqlServerRowFunction::GenerateSeries, SqlServerRowFunction::ContainsTable,
                                SqlServerRowFunction::FreeTextTable}) {
          if (sqlServerRowFunctionStatus(kind, options.language) != FeatureStatus::Available) continue;
          const std::string name(sqlServerRowFunctionName(kind));
          call(name, name, "SQL Server table-valued function", CompletionKind::Function, 115);
        }
      return;
    }
    const bool nativeScope=dialect==Dialect::PostgreSQL && qualifier.size()==1 && qualifier.front()=="pg_catalog";
    if (procedure || site == Invocation::ExecuteScalar || (!qualifier.empty() && !nativeScope)) return;
    const bool db2Olap = dialect == Dialect::Db2 && site == Invocation::Expression &&
                         !quotedPrefix && !parameterPrefix && db2OlapSite();
    const bool historicalTransaction = cockroachTransactionTimestampSite();
    for (const auto &builtin:builtinOperators({dialect, options.language.extension})) {
      if (isDorisGrammar(builtin.nativeProfile) && detail::dorisCollectionFunction(builtin.name) &&
          (!qualifier.empty() || quotedPrefix ||
           (builtin.name == "STRUCT_ELEMENT" && detail::dorisStructElementRemoved(options.language))))
        continue;
      if (historicalTransaction && (builtin.name == "WITH_MIN_TIMESTAMP" || builtin.name == "WITH_MAX_STALENESS"))
        continue;
      if (dialect == Dialect::PostgreSQL && builtin.name == "DATE_BIN" && !options.language.postgresAtLeast(14))
        continue;
      if (dialect == Dialect::PostgreSQL && builtin.name == "RANDOM_NORMAL" &&
          (!usesCoreSqlGrammar(options.language.extension) || !options.language.postgresAtLeast(16))) continue;
      if (dialect == Dialect::SQLServer) {
        if (extremumName(builtin.name) && (quotedPrefix || !options.language.sqlServerAtLeast(16))) continue;
        if (const auto *jsonScalar = sqlServerJsonScalar(builtin.name);
            jsonScalar && (quotedPrefix || featureStatus(dialect, options.language, jsonScalar->feature) != FeatureStatus::Available))
          continue;
        if (sqlServerConstructor(builtin.name) && (quotedPrefix || !options.language.sqlServerAtLeast(11)))
          continue;
        if (const auto *fn = sqlServerDateFunction(builtin.name);
            fn && (quotedPrefix || !options.language.sqlServerAtLeast(fn->since))) continue;
        if (builtin.name == "ISNULL" && quotedPrefix) continue;
        if ((builtin.name == "IIF" || builtin.name == "CHOOSE") && (quotedPrefix || options.language.extension != SqlExtension::None ||
            !options.language.sqlServerAtLeast(11))) continue;
        if (builtin.name == "STRING_AGG" && (quotedPrefix ||
            featureStatus(dialect, options.language, SqlFeature::SqlServerStringAgg) != FeatureStatus::Available))
          continue;
        const auto json = sqlServerJsonSyntax(builtin.name);
        if (json && featureStatus(dialect, options.language, json->feature) != FeatureStatus::Available)
          continue;
        if ((sqlServerApproxPercentile(builtin.name) && (quotedPrefix ||
             featureStatus(dialect, options.language, SqlFeature::SqlServerApproxPercentiles) != FeatureStatus::Available)) ||
            (sqlServerExactPercentile(builtin.name) && (quotedPrefix ||
             featureStatus(dialect, options.language, SqlFeature::SqlServerExactPercentiles) != FeatureStatus::Available)))
          continue;
      }
      if (mySqlJsonAggregate({dialect, options.language.extension}, builtin.name) &&
          (quotedPrefix || !mySqlJsonAggregateAvailable(dialect, options.language))) continue;
      if (const auto *fn = mySqlJsonFunction({dialect, options.language.extension}, builtin.name);
          fn && (quotedPrefix || !fn->available(dialect, options.language))) continue;
      if (dialect == Dialect::MySQL && builtin.name == "JSON_VALUE" && !options.language.mySqlAtLeast(8, 0, 21))
        continue;
      if (dialect == Dialect::SQLServer && (builtin.name == "CONTAINS" || builtin.name == "FREETEXT")) {
        auto i = before.size();
        while (i && isSymbol(before[i - 1], "(")) --i;
        const bool condition = i && (wordAt(before, i - 1, "WHERE") || wordAt(before, i - 1, "HAVING") ||
            wordAt(before, i - 1, "ON") || wordAt(before, i - 1, "WHEN") ||
            wordAt(before, i - 1, "AND") || wordAt(before, i - 1, "OR") || wordAt(before, i - 1, "NOT"));
        if (condition && site == Invocation::Expression && qualifier.empty() && !quotedPrefix)
          call(builtin.name, builtin.name, "SQL Server full-text predicate", CompletionKind::Function, 85);
        continue;
      }
      if ((handlerRead || postgresPageExpression) && builtin.kind != RoutineKind::Scalar) continue;
      if (trigger != (builtin.kind == RoutineKind::TriggerFunction) ||
          eventTrigger != (builtin.kind == RoutineKind::EventTriggerFunction)) continue;
      if (indexExpression &&
          (builtin.kind != RoutineKind::Scalar || builtin.volatility == FunctionVolatility::Stable ||
           builtin.volatility == FunctionVolatility::Volatile)) continue;
      // Catalog routines and ordered-set names use identifier spelling.
      // Plain built-in templates would discard an explicit identifier quote.
      if (quotedPrefix && !builtin.requiresWithinGroup) continue;
      if (dialect == Dialect::Db2 && builtin.kind == RoutineKind::Window) {
        if (!db2Olap) continue;
        if (opened || !options.snippets) {
          call(builtin.name, builtin.name, "Db2 OLAP", CompletionKind::Function, 35);
        } else {
          const bool ordered = db2WindowRequiresOrder(builtin.name);
          const auto insertion = builtin.name + (builtin.minArguments == 2 ? "(, 1)" : "()") +
                                 (ordered ? " OVER (ORDER BY )" : " OVER ()");
          add(builtin.name, insertion, "Db2 OLAP", CompletionKind::Function, 35,
              builtin.minArguments ? builtin.name.size() + 1 : insertion.size() - 1);
        }
        continue;
      }
      if (builtin.requiresWithinGroup) {
        const auto name=spelling(canonicalIdentifier(dialect,builtin.name,false),quotedPrefix);
        const bool mode=builtin.name=="MODE";
        const auto lead=name+(mode?"(":"(0.5")+") WITHIN GROUP (ORDER BY ";
        const bool analytic = dialect == Dialect::SQLServer && sqlServerExactPercentile(builtin.name);
        add(builtin.name,opened ? name : lead + (analytic ? ") OVER ()" : ")"),
            analytic ? "SQL Server analytic percentile" :
            dialect == Dialect::SQLServer ? "SQL Server approximate percentile" : "PostgreSQL ordered-set aggregate",
            CompletionKind::Function,75,opened?name.size():mode?lead.size():name.size()+1,
            !opened && !mode?3:0);
      } else if (qualifier.empty() || builtin.nativeProfile != SqlExtension::None ||
                 (nativeScope && options.language.extension == SqlExtension::None &&
                  postgresCalendarFunction(builtin.name))) {
        static const std::set<std::string> valueKeywords{
            "CURRENT_DATE","CURRENT_TIME","CURRENT_TIMESTAMP","CURRENT_USER","SESSION_USER","SYSTEM_USER",
            "CURRENT_CATALOG","CURRENT_ROLE","CURRENT_SCHEMA","USER","LOCALTIME","LOCALTIMESTAMP","SYSDATE","SYSTIMESTAMP",
            "SESSIONTIMEZONE","DBTIMEZONE"};
        const bool bare=valueKeywords.count(builtin.name) &&
            (!mysql(dialect) || builtin.name!="SYSDATE");
        if (dialect == Dialect::SQLServer &&
            (builtin.name == "CONVERT" || builtin.name == "TRY_CONVERT" || builtin.name == "TRY_CAST")) {
          const auto args = builtin.name == "TRY_CAST" ? "(expression AS data_type)" :
                                                       "(data_type, expression [, style])";
          call(builtin.name, builtin.name, builtin.name + args, CompletionKind::Function, 15);
        } else if (bare)
          add(builtin.name,builtin.name,"SQL value keyword",CompletionKind::Function,15);
        else {
          const auto profile = builtin.nativeProfile == SqlExtension::None ? dialectName(dialect) :
              dialectProfileName({dialect, builtin.nativeProfile});
          call(builtin.name, builtin.name, "built-in · " + std::string(profile) + " · " + routineKindName(builtin.kind),
               CompletionKind::Function, 15);
        }
      }
    }
  }

void Completer::grammarKeyword(const std::string &word, const char *detail, int priority) {
    // Transform grammar words at their source. Some catalog names and
    // context-sensitive values also use the Keyword icon and must stay exact.
    auto insert = word;
    const bool phrase = std::all_of(word.begin(), word.end(), [](char ch) {
      return (ch >= 'A' && ch <= 'Z') || ch == ' ' || ch == '_';
    });
    if (phrase && options.keywordCase != KeywordCase::Upper) {
      const bool preserve = options.keywordCase == KeywordCase::Preserve;
      const bool typed = preserve && !prefix.empty() && word.rfind(fold(prefix), 0) == 0;
      if (!preserve || (typed && prefix != fold(prefix)))
        for (auto &ch : insert)
          if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
      if (typed) insert.replace(0, prefix.size(), prefix);
    }
    add(word, insert, detail, CompletionKind::Keyword, priority);
  }

void Completer::keywords() {
    if (sqlServerOutput || (expect == Expect::Relation && nameSite.kind == NameCompletionKind::LockRelation))
      return;
    if (expect == Expect::CursorName || expect == Expect::ScalarVariable ||
        expect == Expect::CursorUpdateColumn || expect == Expect::JoinedUpdateColumn)
      return;
    if (expect == Expect::VariableTarget) {
      for (const auto &word:keywordChoices)
        grammarKeyword(word, "clause keyword", 150);
      if (dialect == Dialect::PostgreSQL && !before.empty() && fold(before.back().value) == "INTO")
        add("STRICT", "STRICT", "exactly one result row", CompletionKind::Keyword, 110);
      return;
    }
    if (expect == Expect::PredicateOperator) {
      for (const auto &choice : predicateOperatorChoices) {
        std::string insert = choice.insertText;
        if (choice.isKeywordPhrase && options.keywordCase != KeywordCase::Upper) {
          const bool preserve = options.keywordCase == KeywordCase::Preserve;
          const bool typed = preserve && !prefix.empty() && choice.label.rfind(fold(prefix), 0) == 0;
          if (!preserve || (typed && prefix != fold(prefix))) {
            for (std::size_t i = 0; i < insert.size() && ((insert[i] >= 'A' && insert[i] <= 'Z') || insert[i] == ' '); ++i)
              if (insert[i] >= 'A' && insert[i] <= 'Z') insert[i] += 'a' - 'A';
          }
          if (typed) {
            const auto n = std::min(prefix.size(), insert.size());
            insert.replace(0, n, prefix.substr(0, n));
          }
        }
        add(choice.label, insert, choice.detail, choice.kind, choice.priority, choice.cursor);
      }
      return;
    }
    if(expect==Expect::FixedKeywords || expect==Expect::SelectContinuation) {
      int priority=150;
      for(const auto &word:keywordChoices) {
        grammarKeyword(word, "clause keyword", priority);
        if(expect==Expect::SelectContinuation) --priority;
      }
      return;
    }
    if (expect==Expect::InspectionKeyword) {
      for (const auto &word : inspectionWords) grammarKeyword(word, "inspection keyword", 130);
      return;
    }
    if(expect==Expect::ExecuteModule || expect==Expect::TriggerFunction || expect==Expect::CatalogObject || expect==Expect::ObjectDeclaration || expect==Expect::WriteColumn || expect==Expect::ReferenceColumn || expect==Expect::ColumnList || expect==Expect::JoinColumn || expect==Expect::OutputColumn)return;
    if (!qualifier.empty() || parameterPrefix || quotedPrefix)
      return;
    const auto &version = options.language.nativeProductVersion;
    if (dialect == Dialect::HsqlDb && expect == Expect::Expression && (!version || version->couldMeet(2, 5)))
      add("PERIOD", "PERIOD", "HyperSQL period predicate", CompletionKind::Keyword, 85);
    std::vector<std::string> words = {
        "SELECT",      "FROM",       "WHERE",      "JOIN",        "LEFT JOIN",
        "RIGHT JOIN",  "INNER JOIN", "CROSS JOIN", "ON",          "AS",
        "GROUP BY",    "HAVING",     "ORDER BY",   "ASC",         "DESC",
        "AND",         "OR",         "NOT",        "NULL",        "IS NULL",
        "IS NOT NULL", "IN",         "EXISTS",     "BETWEEN",     "LIKE",
        "DISTINCT",    "UNION",      "UNION ALL",  "WITH",        "CASE",
        "WHEN",        "THEN",       "ELSE",       "END",         "INSERT INTO",
        "VALUES",      "UPDATE",     "SET",        "DELETE FROM", "CREATE",
        "ALTER",       "DROP",       "TABLE",      "VIEW",        "INDEX",
        "FUNCTION",    "PROCEDURE",  "TRIGGER",    "PRIMARY KEY", "FOREIGN KEY",
        "REFERENCES",  "CHECK",      "UNIQUE",     "NOT NULL",    "DEFAULT",
        "BEGIN",       "RETURN",     "DECLARE",    "IF",          "WHILE",
        "COMMIT",      "ROLLBACK"};
    if (expect == Expect::Expression)
      words.erase(std::remove(words.begin(), words.end(), "WITH"), words.end());
    if (expect == Expect::Expression) {
      if (const auto expected = expectedComparisonType();
          expected && (expected->category == ValueType::Boolean || expected->family == TypeFamily::Boolean)) {
        grammarKeyword("TRUE", "boolean literal", 155);
        grammarKeyword("FALSE", "boolean literal", 155);
      }
    }
    if (routineSite.mysqlAssignmentDefault == RoutineCompletionSite::AssignmentDefault::Unavailable)
      words.erase(std::remove(words.begin(), words.end(), "DEFAULT"), words.end());
    if (cursorQuery && cursorQuery->kind == StatementKind::Select && !prefix.empty()) {
      const auto oracleModern = featureStatus(dialect, options.language, SqlFeature::OracleModernSetOperators);
      const bool mysqlSupportsSet =
          featureStatus(dialect, options.language, SqlFeature::MySqlIntersectExcept) != FeatureStatus::RequiresNewerVersion;
      if (mysqlSupportsSet) {
        words.emplace_back("INTERSECT");
        if (dialect != Dialect::Oracle || oracleModern == FeatureStatus::Available) words.emplace_back("EXCEPT");
      }
      if (dialect == Dialect::Oracle || dialect == Dialect::OceanBase || dialect == Dialect::H2)
        words.emplace_back("MINUS");
    }
    if (mysql(dialect) || dialect == Dialect::PostgreSQL ||
        dialect == Dialect::SQLite || dialect == Dialect::H2) {
      words.push_back("LIMIT");
      words.push_back("OFFSET");
    }
    if (dialect == Dialect::PostgreSQL)
      for (auto w : {"RETURNING", "ON CONFLICT", "MATERIALIZED VIEW", "LATERAL",
                     "ILIKE", "NOT ILIKE", "IS DISTINCT FROM",
                     "IS NOT DISTINCT FROM", "LANGUAGE plpgsql", "ELSIF"})
        words.push_back(w);
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
      words.insert(words.end(), {"SIMILAR TO", "NOT SIMILAR TO"});
    if (mysql(dialect) && options.language.extension == SqlExtension::None && expect == Expect::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix && !prefix.empty() && prefix.front() == '_') {
      const auto next = nextCompletionToken();
      const bool literalFollows = next != tokens.end() &&
          (next->kind == TokenKind::String || next->kind == TokenKind::BinaryLiteral);
      for (const auto charset : mySqlLiteralCharsets) {
        const std::string introducer = "_" + std::string(charset);
        add(introducer, literalFollows ? introducer : introducer + "''", "character-set introducer", CompletionKind::Keyword,
            130, introducer.size() + (literalFollows ? 0 : 1));
      }
    }
    if (dialect==Dialect::PostgreSQL && expect==Expect::Expression)
      add("ARRAY","ARRAY[","array constructor",CompletionKind::Keyword,95);
    if ((dialect == Dialect::MySQL || dialect == Dialect::MariaDB) && !routineHeader &&
        expect == Expect::Statement) {
      add("LOCK TABLES", "LOCK TABLES ", "acquire session table locks", CompletionKind::Keyword, 125);
      add("UNLOCK TABLES", "UNLOCK TABLES;", "release session table locks", CompletionKind::Keyword, 125);
      add("HANDLER", "HANDLER ", "open, read or close a table handler in this session", CompletionKind::Keyword, 125);
    }
    if (dialect == Dialect::PostgreSQL && routineHeader && expect == Expect::Statement) {
      add("FOREACH", "FOREACH ", "iterate over an array in PL/pgSQL", CompletionKind::Keyword, 125);
      if (routineSite.statement && !routine.ast.edbSpl &&
          routine.ast.postgresBody == PostgresRoutineBody::PlPgSql)
        grammarKeyword("EXECUTE", "run a dynamic SQL command", 135);
      if (routineSite.gaussExceptionSection)
        grammarKeyword("EXCEPTION", "start exception handlers", 145);
      if (routineSite.gaussRethrow) {
        const bool terminator = completionSymbolFollows(';');
        add("RAISE", terminator ? "RAISE" : "RAISE;", "rethrow the active exception", CompletionKind::Keyword, 151);
      } else {
        add("RAISE", "RAISE ", "report a message or error in PL/pgSQL", CompletionKind::Keyword, 125);
      }
      add("ASSERT", "ASSERT ", "check a PL/pgSQL condition", CompletionKind::Keyword, 125);
    }
    if (dialect == Dialect::Oracle)
      for (auto w :
           {"DUAL", "CONNECT BY", "START WITH", "ROWNUM", "ROWID",
            "ELSIF", "EXCEPTION", "LOOP", "AUTHID CURRENT_USER"})
        words.push_back(w);
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
        routineHeader && expect == Expect::Statement)
      add("FORALL", "FORALL ", "bulk PL/SQL statement", CompletionKind::Keyword, 130);
    if ((dialect == Dialect::Oracle || dialect == Dialect::Exasol) && expect == Expect::Expression) {
      const auto trailing = [&](std::size_t offset, std::string_view word) {
        return before.size() > offset && before[before.size() - offset - 1].kind == TokenKind::Word &&
               fold(before[before.size() - offset - 1].value) == word;
      };
      const bool connectStart = trailing(0, "BY") && trailing(1, "CONNECT");
      if (connectStart) words.insert(words.end(), {"NOCYCLE", "PRIOR", "LEVEL"});
      if (trailing(0, "NOCYCLE") && trailing(1, "BY") && trailing(2, "CONNECT"))
        words.insert(words.end(), {"PRIOR", "LEVEL"});
      if (cursorQuery && cursorQuery->hierarchy && cursorQuery->hierarchy->connectBy) {
        const auto &tree = *cursorQuery->hierarchy;
        const auto inside = [&](SourceRange range) {
          return range.end && result.replacement.begin >= range.begin && result.replacement.begin < range.end;
        };
        words.push_back("LEVEL");
        if (!inside(tree.startWithRange)) words.push_back("PRIOR");
        if (!inside(tree.startWithRange) && !inside(tree.connectByRange)) {
          words.push_back("CONNECT_BY_ROOT");
          words.push_back("CONNECT_BY_ISLEAF");
          if (tree.noCycle) words.push_back("CONNECT_BY_ISCYCLE");
        }
      }
    }
    if (dialect == Dialect::H2) {
      words.insert(words.end(), {"FETCH FIRST", "ILIKE"});
      const auto mode = options.language.extension;
      if (h2MySqlFamilyMode(mode)) {
        words.emplace_back("REPLACE INTO");
        words.emplace_back("INSERT IGNORE INTO");
      }
      if (supportsH2ModeFeature(mode, H2ModeFeature::SelectTop)) words.emplace_back("TOP");
      if (supportsH2ModeFeature(mode, H2ModeFeature::Minus)) words.emplace_back("MINUS");
    }
    if (dialect == Dialect::SQLServer)
      for (auto w : {"TOP", "OUTPUT", "GO", "MERGE", "CROSS APPLY",
                     "OUTER APPLY", "TRY", "CATCH", "EXEC"})
        words.push_back(w);
    if (mysql(dialect))
      for (auto w : {"AUTO_INCREMENT", "ENGINE", "DELIMITER", "ELSEIF", "LEAVE",
                     "LOOP", "CALL"})
        words.push_back(w);
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)
      for(auto w:{"GROUPING SETS","ROLLUP","CUBE"})words.push_back(w);
    if(mysql(dialect))words.push_back("WITH ROLLUP");
    if (expect == Expect::Statement) {
      words={"SELECT","INSERT INTO","UPDATE","DELETE FROM","CREATE","ALTER","DROP",
             "WITH","BEGIN","COMMIT","ROLLBACK","TRUNCATE","SET"};
      if (!routineHeader && names.olapCatalogs) {
        words.push_back("USE");
        words.push_back(options.language.extension == SqlExtension::StarRocks ? "SET CATALOG" : "SWITCH");
      }
      if (dialect == Dialect::Oracle)
        words.insert(words.end(), {"SAVEPOINT", "ROLLBACK TO", "SET TRANSACTION"});
      if (dialect == Dialect::Informix) {
        words.insert(words.end(), {"DATABASE", "CLOSE DATABASE", "BEGIN WORK"});
        if (names.informixDatabaseScope == InformixDatabaseScope::Closed)
          words = {"DATABASE", "CREATE DATABASE", "DROP DATABASE"};
      }
      if (dialect == Dialect::Db2)
        words.insert(words.end(), {"VALUES", "SET SCHEMA", "SET PATH", "SET CURRENT ISOLATION",
                                  "LOCK TABLE", "SET CURRENT LOCK TIMEOUT", "EXPLAIN", "MERGE INTO"});
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::SQLServer ||
          dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
        words.insert(words.end(), {"GRANT", "REVOKE"});
      if (dialect == Dialect::Trino) {
        words = {"SELECT", "WITH", "VALUES", "TABLE", "INSERT INTO", "DELETE FROM", "CREATE TABLE", "CREATE VIEW",
                 "ALTER TABLE", "DROP", "EXPLAIN", "SHOW", "DESCRIBE", "USE", "SET SESSION", "RESET SESSION", "SET PATH", "SET ROLE",
                 "PREPARE", "EXECUTE", "DEALLOCATE PREPARE", "CREATE MATERIALIZED VIEW",
                 "REFRESH MATERIALIZED VIEW", "DROP MATERIALIZED VIEW"};
        if (options.language.extension != SqlExtension::PrestoSql) words.insert(words.end(), {"UPDATE", "MERGE INTO"});
        if (featureStatus(dialect, options.language, SqlFeature::TrinoRenameMaterializedView) == FeatureStatus::Available)
          words.push_back("ALTER MATERIALIZED VIEW");
        if (featureStatus(dialect, options.language, SqlFeature::TrinoExecuteImmediate) == FeatureStatus::Available)
          words.push_back("EXECUTE IMMEDIATE");
        if (featureStatus(dialect, options.language, SqlFeature::TrinoSetTimeZone) == FeatureStatus::Available)
          words.push_back("SET TIME ZONE");
      }
      if (dialect == Dialect::Firebird) {
        words = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "UPDATE OR INSERT INTO", "DELETE FROM",
                 "CREATE TABLE", "CREATE VIEW", "CREATE INDEX", "CREATE SEQUENCE", "ALTER TABLE",
                 "DROP", "COMMIT", "ROLLBACK", "CREATE FUNCTION", "CREATE PROCEDURE", "EXECUTE BLOCK", "EXECUTE PROCEDURE",
                 "CREATE TRIGGER", "ALTER TRIGGER", "DROP TRIGGER"};
        if (routineHeader) {
          words = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "UPDATE OR INSERT INTO", "DELETE FROM",
                   "MERGE INTO", "BEGIN", "EXIT", "FOR SELECT", "FOR WITH", "WHILE", "IF", "OPEN", "FETCH", "CLOSE",
                   "EXCEPTION", "WHEN", "IN AUTONOMOUS TRANSACTION DO", "EXECUTE PROCEDURE",
                   "EXECUTE STATEMENT", "FOR EXECUTE STATEMENT"};
          if (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty()) words.push_back("SUSPEND");
        }
        if (featureStatus(dialect, options.language, SqlFeature::FirebirdSessionManagement) == FeatureStatus::Available)
          words.insert(words.end(), {"SET DECFLOAT ROUND", "SET DECFLOAT TRAPS TO", "SET TIME ZONE", "ALTER SESSION RESET"});
      }
      if (dialect == Dialect::SQLServer) words.push_back("DENY");
      if (!routineHeader && (dialect == Dialect::MySQL || dialect == Dialect::MariaDB))
        words.push_back("SIGNAL");
      if (!routineHeader && dialect == Dialect::MySQL) words.push_back("LOAD DATA");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlDo))
        words.push_back("DO");
      if (mysql(dialect) || dialect == Dialect::SQLite) words.push_back("REPLACE INTO");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachUpsert))
        words.push_back("UPSERT INTO");
      if (dialect == Dialect::SQLite)
        for (auto word : {"VACUUM", "ANALYZE", "REINDEX", "PRAGMA"}) words.push_back(word);
      if (dialect == Dialect::Oracle || (dialect == Dialect::PostgreSQL &&
                                       options.language.extension == SqlExtension::None))
        words.push_back("LOCK TABLE");
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
        words.insert(words.end(), {"CREATE POLICY", "ALTER POLICY", "DROP POLICY"});
      if (!routineHeader && dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None)
        words.insert(words.end(), {"ANALYZE", "CHECKPOINT", "CLUSTER"});
      if (dialect!=Dialect::SQLite && dialect!=Dialect::TiDB && dialect!=Dialect::Firebird)
        words.push_back(dialect==Dialect::SQLServer?"EXEC":"CALL");
      if (dialect == Dialect::TiDB)
        words.insert(words.end(), {"ADMIN SHOW DDL", "RECOVER TABLE", "FLASHBACK TABLE", "FLASHBACK DATABASE"});
      if (featureStatus(dialect, options.language, SqlFeature::TiDbIndexAdvisor) == FeatureStatus::Available)
        words.push_back("RECOMMEND INDEX");
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None)
        words.push_back("MERGE INTO");
      if (options.language.extension == SqlExtension::StarRocks)
        words.insert(words.end(), {"CREATE MATERIALIZED VIEW", "ALTER MATERIALIZED VIEW",
                                   "REFRESH EXTERNAL TABLE",
                                   "REFRESH MATERIALIZED VIEW", "CANCEL REFRESH MATERIALIZED VIEW",
                                   "DROP MATERIALIZED VIEW", "SHOW MATERIALIZED VIEWS",
                                   "SHOW ALTER MATERIALIZED VIEW", "SHOW CREATE MATERIALIZED VIEW"});
      if (isDorisGrammar(options.language.extension))
        words.insert(words.end(), {"REFRESH TABLE", "REFRESH DATABASE", "REFRESH CATALOG",
                                   "BUILD INDEX", "CANCEL BUILD INDEX ON", "SHOW BUILD INDEX"});
      if (detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers))
        words.insert(words.end(), {"CREATE INVERTED INDEX", "DROP INVERTED INDEX", "SHOW INVERTED INDEX"});
      if (dialect == Dialect::H2) words.insert(words.end(), {"MERGE INTO", "EXPLAIN"});
      if (mysql(dialect)) for(auto word:{"DELIMITER","SHOW","DESCRIBE","EXPLAIN"}) words.push_back(word);
      if ((dialect == Dialect::MySQL || (dialect == Dialect::SQLServer && !routineHeader)) &&
          options.language.extension == SqlExtension::None)
        words.push_back("USE");
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension)) {
        words.insert(words.end(), {"EXPLAIN", "LISTEN", "NOTIFY", "UNLISTEN", "REINDEX"});
        if (!routineHeader &&
            featureStatus(dialect, options.language, SqlFeature::PostgresRepack) == FeatureStatus::Available)
          words.push_back("REPACK");
        if (!routineHeader &&
            featureStatus(dialect, options.language, SqlFeature::PostgresWalWait) == FeatureStatus::Available)
          words.push_back("WAIT FOR LSN");
        if (!routineHeader && options.language.extension == SqlExtension::None)
          words.insert(words.end(), {"CREATE VIEW", "CREATE OR REPLACE VIEW", "CREATE RECURSIVE VIEW",
                                     "CREATE TEMP VIEW", "ALTER VIEW", "DROP VIEW"});
        if (!routineHeader)
          words.insert(words.end(), {"REFRESH MATERIALIZED VIEW", "CREATE EXTENSION", "ALTER EXTENSION", "DROP EXTENSION"});
        if (!routineHeader)
          for (auto word : {"PREPARE", "EXECUTE", "DEALLOCATE", "DECLARE", "FETCH", "MOVE", "CLOSE"})
            words.push_back(word);
      }
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        words.push_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL ||
          dialect == Dialect::SQLite || dialect == Dialect::H2)
        words.push_back("VALUES");
      if (dialect == Dialect::SQLServer) {
        words.insert(words.end(), {"OPEN", "FETCH", "CLOSE", "DEALLOCATE"});
        if (!routineHeader || !routine.ast.function) words.push_back("PRINT");
      }
      if (dialect==Dialect::SQLServer || (routineHeader && dialect!=Dialect::Firebird)) words.push_back("DECLARE");
      if (routineHeader) {
        words.push_back("WHILE");
        if (dialect != Dialect::Firebird || routine.ast.function) words.push_back("RETURN");
        if (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty()) words.push_back("SUSPEND");
        if (routine.ast.firebirdModule) {
          words.push_back("EXIT");
          if (routine.ast.cursors.size() > 1) words.insert(words.end(), {"OPEN", "FETCH", "CLOSE"});
        }
        if (dialect != Dialect::SQLServer && routineSite.statement)
          ifStatementCompletion();
        else
          words.push_back("IF");
        if (routineSite.closingKeyword)
          endRoutineBlockCompletion(*routineSite.closingKeyword, false);
        else
          words.push_back("END");
        if (mysql(dialect)) {
          for (auto word : {"LOOP", "REPEAT", "LEAVE", "ITERATE", "SIGNAL", "RESIGNAL", "GET DIAGNOSTICS"})
            words.push_back(word);
          if (!routine.ast.function && (dialect==Dialect::MySQL || dialect==Dialect::MariaDB))
            for (auto word:{"PREPARE","EXECUTE","DEALLOCATE PREPARE"}) words.push_back(word);
          if (visibleRoutineScope())
            for (auto word : {"OPEN", "FETCH", "CLOSE"}) words.push_back(word);
        }
        else if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle)
          for (auto word : {"FOR", "LOOP", "EXIT WHEN", "CONTINUE WHEN"}) words.push_back(word);
        if (dialect == Dialect::Oracle && visibleRoutineScope())
          for (auto word : {"OPEN", "FETCH", "CLOSE"}) words.push_back(word);
        if (dialect == Dialect::PostgreSQL) {
          words.push_back("GET DIAGNOSTICS");
          for (auto word : {"OPEN", "FETCH", "MOVE", "CLOSE"}) words.push_back(word);
        }
      }
    }
    if (expect == Expect::QueryStart) {
      words={"SELECT","WITH"};
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        words.push_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL ||
          dialect == Dialect::SQLite || dialect == Dialect::H2)
        words.push_back("VALUES");
    }
    if ((expect == Expect::Statement || expect == Expect::QueryStart) &&
        options.language.extension == SqlExtension::DuckDb) {
      words.push_back("FROM");
      if (expect == Expect::Statement && !routineHeader) {
        words.push_back("DESCRIBE");
        words.push_back("SUMMARIZE");
        // Offer the actual DuckDB spelling when the typed prefix has already
        // diverged. Leave the original text untouched until acceptance.
        if (fold(prefix) == "SUMMARIS" || fold(prefix) == "SUMMARISE") {
          const bool lower = options.keywordCase == KeywordCase::Lower ||
              (options.keywordCase == KeywordCase::Preserve && prefix != fold(prefix));
          add("SUMMARIZE", lower ? "summarize" : "SUMMARIZE", "DuckDB column statistics",
              CompletionKind::Keyword, 150, std::string::npos, 0, result.replacement, "SUMMARISE");
        }
      }
    }
    if (before.size() >= 2 && wordAt(before, before.size() - 2, "GROUP") &&
        wordAt(before, before.size() - 1, "BY")) {
      const auto grouping = featureStatus(dialect, options.language, SqlFeature::PostgresGroupingQuantifier);
      if (grouping == FeatureStatus::Available) {
        add("ALL", "ALL ", "retain duplicate grouping sets", CompletionKind::Keyword, 145);
        add("DISTINCT", "DISTINCT ", "remove duplicate grouping sets", CompletionKind::Keyword, 145);
      } else if (featureStatus(dialect, options.language, SqlFeature::OracleGroupingAll) == FeatureStatus::Available) {
        add("ALL", "ALL", "derive grouping keys from eligible SELECT expressions", CompletionKind::Keyword, 145);
      } else if (options.language.extension == SqlExtension::ClickHouse ||
                 options.language.extension == SqlExtension::DuckDb) {
        words.push_back("ALL");
      }
      words.erase(std::remove(words.begin(), words.end(), "DISTINCT"), words.end());
    }
    if (expect == Expect::CreateObject) {
      words={"TABLE","VIEW","INDEX"};
      if (before.size() == 1 && wordAt(before, 0, "CREATE") &&
          featureStatus(dialect, options.language, SqlFeature::SqlServerCreateOrAlter) == FeatureStatus::Available) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind != TokenKind::Word || fold(next->value) != "OR")
          words.emplace_back("OR ALTER");
      }
      if (options.language.extension == SqlExtension::Dameng)
        words.insert(words.end(), {"SPATIAL INDEX", "BITMAP INDEX"});
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex)) {
        words.push_back("FULLTEXT INDEX");
        words.push_back("SPATIAL INDEX");
      }
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody))
        words.insert(words.end(), {"FUNCTION", "PROCEDURE", "TRIGGER"});
      else if (dialect == Dialect::SQLite)
        words.push_back("TRIGGER");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::DuckDbMacros))
        words.insert(words.end(), {"MACRO", "FUNCTION"});
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB) words.push_back("EVENT");
      if(dialect!=Dialect::SQLite) words.push_back("SCHEMA");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseTableGroup))
        words.push_back("TABLEGROUP");
      if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)words.push_back("DATABASE");
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)for(auto w:{"SEQUENCE","TYPE"})words.push_back(w);
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)words.push_back("MATERIALIZED VIEW");
      if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
          !before.empty() && wordAt(before, before.size() - 1, "CREATE"))
        words.insert(words.end(), {"OR REPLACE VIEW", "TEMP VIEW", "TEMPORARY VIEW", "RECURSIVE VIEW"});
      if(dialect==Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
        words.push_back("EXTENSION");
      if(dialect==Dialect::Oracle || dialect==Dialect::SQLServer)words.push_back("SYNONYM");
      if(dialect==Dialect::Oracle)words.push_back("PACKAGE");
      if(mysql(dialect) && dialect!=Dialect::TiDB)words.push_back("EVENT");
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
        words.insert(words.end(),{"ALGORITHM","DEFINER","SQL SECURITY"});
    }
    if (!caseFrames.empty()) {
      words={"CASE","AND","OR","NOT","NULL","IS NULL","IS NOT NULL","IN","EXISTS","BETWEEN","LIKE","TRUE","FALSE"};
      if (dialect==Dialect::PostgreSQL) words.push_back("ILIKE");
    }
    if (expect == Expect::Expression && dialect == Dialect::Firebird && !quotedPrefix && qualifier.empty()) {
      if (!prefix.empty() && prefix.front() == '_')
        for (const auto *name : {"_ASCII", "_UTF8", "_ISO8859_1", "_UNICODE_FSS", "_OCTETS", "_NONE"})
          add(name, std::string(name) + " ", "Firebird literal character set", CompletionKind::Keyword, 115);
      if (routine.ast.firebirdModule)
        add("RDB$ERROR", "RDB$ERROR()", "Firebird exception details", CompletionKind::Function, 135, 10);
      for (const auto &value : firebirdContextVariables)
        if ((!value.psqlOnly || routine.ast.firebirdModule) && (!value.relationTriggerOnly ||
            (routine.ast.firebirdModule && routine.ast.firebirdModule->trigger &&
             !routine.ast.firebirdModule->trigger->databaseEvent)))
          add(std::string(value.name), std::string(value.name), "Firebird context variable", CompletionKind::Keyword, 134);
    }
    if (expect == Expect::Expression && options.language.extension == SqlExtension::CockroachDb &&
        !quotedPrefix && qualifier.empty()) {
      const bool hasParen = openingParenthesisFollows();
      add("ANNOTATE_TYPE", hasParen ? "ANNOTATE_TYPE" : "ANNOTATE_TYPE()", "CockroachDB 类型标注",
          CompletionKind::Function, 134, hasParen ? 13 : 14);
    }
    if (expect == Expect::Expression && dialect == Dialect::Db2 && !quotedPrefix && qualifier.empty())
      for (const auto &reg : db2Registers)
        add(std::string(reg.name), std::string(reg.name), "Db2 special register", CompletionKind::Keyword, 130);
    if (expect == Expect::Expression && dialect == Dialect::MariaDB && !quotedPrefix && qualifier.empty() &&
        featureStatus(dialect, options.language, SqlFeature::MariaDbSequences) == FeatureStatus::Available) {
      for (auto phrase : {"NEXT VALUE FOR", "PREVIOUS VALUE FOR"})
        add(phrase, std::string(phrase) + " ", "MariaDB sequence value", CompletionKind::Keyword, 135);
      for (auto function : {"NEXTVAL", "LASTVAL", "SETVAL"})
        add(function, std::string(function) + "()", "MariaDB sequence function", CompletionKind::Function, 135,
            std::char_traits<char>::length(function) + 1);
    }
    if (expect == Expect::Type) {
      words = {"INTEGER", "SMALLINT", "BIGINT", "DECIMAL",  "NUMERIC",
               "VARCHAR", "CHAR",     "DATE",   "TIMESTAMP"};
      if (mysql(dialect))
        for (auto w : {"INT", "TEXT", "DATETIME", "JSON", "DOUBLE", "BOOLEAN"})
          words.push_back(w);
      if (dialect == Dialect::PostgreSQL)
        for (auto w : {"TEXT", "JSONB", "JSON", "BOOLEAN", "UUID", "BYTEA",
                       "TIMESTAMPTZ"})
          words.push_back(w);
      if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::CockroachDb)
        words.insert(words.end(), {"STRING", "BYTES", "BLOB", "INT", "INT2", "INT4", "INT8", "INT64", "VECTOR"});
      if (isDorisGrammar(options.language.extension))
        words.insert(words.end(), {"LARGEINT", "TINYINT", "FLOAT", "STRING", "DATEV2", "DATETIMEV2", "DECIMALV3", "HLL", "BITMAP"});
      if (options.language.extension == SqlExtension::Redshift)
        words.insert(words.end(), {"SUPER", "VARBYTE", "VARBINARY", "BINARY VARYING"});
      if (dialect == Dialect::Db2)
        words.insert(words.end(), {"DECFLOAT", "REAL", "DOUBLE", "BOOLEAN", "TIME", "CLOB", "BLOB", "XML"});
      if (dialect == Dialect::Firebird) {
        words.insert(words.end(), {"FLOAT", "DOUBLE PRECISION", "BOOLEAN", "TIME", "BLOB"});
        if (featureStatus(dialect, options.language, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available)
          words.insert(words.end(), {"INT128", "DECFLOAT", "TIME WITH TIME ZONE", "TIMESTAMP WITH TIME ZONE"});
      }
      if (dialect == Dialect::Oracle)
        words = {"NUMBER",      "VARCHAR2",  "NVARCHAR2", "CHAR",
                 "DATE",        "TIMESTAMP", "CLOB",      "BLOB",
                 "PLS_INTEGER", "BOOLEAN"};
      if (options.language.extension == SqlExtension::Dameng)
        words.insert(words.end(), {"INTERVAL", "TIME", "DATETIME", "TIME WITH TIME ZONE", "DATETIME WITH TIME ZONE",
                                   "TIMESTAMP WITH TIME ZONE", "TIMESTAMP WITH LOCAL TIME ZONE"});
      if (dialect == Dialect::SQLServer)
        for (auto w : {"INT", "TINYINT", "FLOAT", "REAL", "NVARCHAR", "NCHAR", "BIT", "TIME",
                       "DATETIME", "DATETIME2", "SMALLDATETIME", "DATETIMEOFFSET", "BINARY",
                       "UNIQUEIDENTIFIER", "VARBINARY", "MONEY", "SMALLMONEY", "HIERARCHYID", "XML"})
          words.push_back(w);
      if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
          options.language.sqlServerAtLeast(17))
        words.push_back("JSON");
    }
    if (expect == Expect::Type && dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        !prefix.empty() && !parameterPrefix && !quotedPrefix && qualifier.empty()) {
      for (const auto *name : {"vector", "halfvec", "sparsevec"})
        add(name, name, "pgvector extension type", CompletionKind::Type, 115);
    }
    if (expect == Expect::Type && castTypeSlot && isDorisGrammar(options.language.extension)) {
      dorisTypeSuggestions(0);
      return;
    }
    if(expect==Expect::Type && castTypeSlot && dialect==Dialect::MySQL)words=mysqlCastTypeNames();
    const ExpectedTokenSet *activeExpected =
        aliasExpectedTokens ? &*aliasExpectedTokens
                            : (parsed ? &parsed->expectedTokens : nullptr);
    const bool useExpectedKeywords =
        expect != Expect::Type && expect != Expect::Statement &&
        expect != Expect::QueryStart && activeExpected &&
        !activeExpected->keywords.empty();
    auto leadingKeywordToken = [](std::string_view phrase) {
      const auto space = phrase.find(' ');
      return asciiUpper(space == std::string_view::npos ? phrase : phrase.substr(0, space));
    };
    for (const auto &w : words) {
      if (expect == Expect::Type)
        add(w, w, "data type", CompletionKind::Type, 130);
      else {
        int prio = 40;
        if (expect == Expect::Statement || expect == Expect::QueryStart)
          prio = (w == "SELECT" ? 180 : (w == "CREATE" || w == "RETURN" ? 140 : 120));
        else if (useExpectedKeywords &&
                 activeExpected->containsKeyword(leadingKeywordToken(w)))
          prio = 95;
        grammarKeyword(w, "keyword", prio);
      }
    }
  }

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
