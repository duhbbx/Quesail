#include "routine_internal.hpp"

namespace quesail::sql::compiler::routine_detail {

void lower(RoutineCompilation &out, const std::string &source,
           LanguageOptions opts, const CatalogSnapshot *catalog,
           NameResolutionContext names, std::optional<std::size_t> completionAt,
           NameCompletionProbe *probe, const RoutineCompletionSite *completion,
           std::vector<std::shared_ptr<const SqlServerBatchAnalysis>> *sqlServerLeafResults) {
  if (!completionAt && !out.ast.origin.end)
    return;
  auto report = [&](Diagnostic diagnostic) {
    recordDiagnostic(out, opts.limits.diagnostics, std::move(diagnostic));
  };
  const bool postgresSql = out.ast.dialect == Dialect::PostgreSQL &&
                           out.ast.postgresBody != PostgresRoutineBody::PlPgSql;
  auto postgresLocalPolicy = names.postgresRoutineNamePolicy;
  for (const auto &directive : out.ast.postgresDirectives)
    if (const auto *policy = std::get_if<LocalNamePolicy>(&directive.option))
      postgresLocalPolicy = *policy;
  const bool dameng = opts.extension == SqlExtension::Dameng;
  std::vector<std::optional<bool>> damengResultSetScopes;
  if (dameng && !completionAt) {
    const auto allowsResults = [&](bool function, const auto &parameters) {
      return !function && std::none_of(parameters.begin(), parameters.end(), [&](auto id) {
        const auto &parameter = out.ast.symbols.at(id);
        return parameter.mode != ParameterMode::In && (oracleRefcursor(parameter) ||
            (parameter.type.name.size() == 1 && parameter.type.name.front() == "CURSOR"));
      });
    };
    damengResultSetScopes.resize(out.ast.scopes.size());
    damengResultSetScopes.front() = !out.ast.oraclePackageBody && !out.ast.damengTrigger &&
        allowsResults(out.ast.function, out.ast.parameters);
    const auto setMember = [&](const OraclePackageMember &member) {
      if (member.scope) damengResultSetScopes.at(member.scope) = allowsResults(member.function, member.parameters);
    };
    for (std::size_t i = 1; i < out.ast.oracleSubprograms.size(); ++i)
      setMember(out.ast.oracleSubprograms[i].declaration);
    if (out.ast.oraclePackageBody)
      for (const auto &entry : out.ast.oraclePackageBody->declarations)
        if (const auto *member = std::get_if<OraclePackageMember>(&entry)) setMember(*member);
    for (std::size_t i = 1; i < damengResultSetScopes.size(); ++i)
      if (!damengResultSetScopes[i].has_value())
        damengResultSetScopes[i] = damengResultSetScopes.at(out.ast.scopes[i].parent);
  }
  if (!completionAt && out.ast.function && mysql(out.ast.dialect) &&
      std::none_of(out.ast.nodes.begin(),out.ast.nodes.end(),[](const auto &node) {
        return node.kind==ProceduralKind::Return;
      }))
    report({DiagnosticCode::InvalidQueryShape,out.ast.nodes.at(out.ast.body).origin,
            "MySQL stored functions require a RETURN statement"});
  out.model.syntax = out.ast;
  const auto *firebirdTrigger = out.ast.firebirdModule && out.ast.firebirdModule->trigger
      ? &*out.ast.firebirdModule->trigger : nullptr;
  const auto *damengTrigger = out.ast.damengTrigger ? &*out.ast.damengTrigger : nullptr;
  const auto *mySqlTrigger = out.ast.mySqlTrigger ? &*out.ast.mySqlTrigger : nullptr;
  const auto *sqlServerTrigger = out.ast.sqlServerTrigger ? &*out.ast.sqlServerTrigger : nullptr;
  const auto damengRow = [&](ProceduralSymbolId symbol) {
    return damengTrigger && symbol && (symbol == damengTrigger->oldRow || symbol == damengTrigger->newRow);
  };
  applyMySqlRoutineScope(out.ast, names);
  std::shared_ptr<const TableDefinition> triggerRows;
  if (mySqlTrigger) {
    const auto &header = mySqlTrigger->header;
    if (!completionAt && header.name.size() == 2 && header.target.size() == 2 &&
        !(catalog ? catalog->relationNameEquals(header.name.front(), header.target.front()) :
                     header.name.front() == header.target.front()))
      report({DiagnosticCode::InvalidQueryShape, header.targetOrigin,
              "MySQL trigger and its subject table must belong to the same database"});
    if (catalog) {
      if (auto table = catalog->findTable(names, header.target)) {
        if (!completionAt && (table->kind != ObjectKind::Table || table->sessionTemporary))
          report({DiagnosticCode::InvalidQueryShape, header.targetOrigin, "MySQL triggers require a permanent base table"});
        triggerRows = std::make_shared<const TableDefinition>(std::move(*table));
      } else if (!completionAt && catalog->tableLookupComplete(names, header.target)) {
        report({DiagnosticCode::UnknownTable, header.targetOrigin, "MySQL trigger target not found in the supplied catalog"});
      }
    }
  } else if (catalog && out.ast.postgresTrigger) {
    auto destination = out.ast.name;
    if (destination.size() == 1 && !names.schema.empty())
      destination.insert(destination.begin(), names.schema);
    for (const auto &candidate : catalog->findRoutines(names, destination, false)) {
      if (candidate.kind != RoutineKind::TriggerFunction || candidate.minArguments || candidate.maxArguments)
        continue;
      triggerRows = candidate.tableResult;
      break;
    }
  } else if (catalog && firebirdTrigger && !firebirdTrigger->relation.empty()) {
    const std::vector<std::string> name{firebirdTrigger->relation};
    if (auto table = catalog->findTable(names, name))
      triggerRows = std::make_shared<const TableDefinition>(std::move(*table));
    else if (!completionAt && catalog->tableLookupComplete(names, name))
      report({DiagnosticCode::UnknownTable, firebirdTrigger->relationOrigin,
              "Firebird trigger relation not found: " + firebirdTrigger->relation});
  } else if (catalog && damengTrigger && !damengTrigger->relation.empty()) {
    const auto &relation = damengTrigger->relation;
    if (auto table = catalog->findTable(names, relation)) {
      if (!completionAt) {
        if (damengTrigger->timing == TriggerTiming::InsteadOf ? table->kind != ObjectKind::View
                                                             : table->kind != ObjectKind::Table)
          report({DiagnosticCode::InvalidQueryShape, damengTrigger->relationOrigin,
                  dameng ? "Dameng INSTEAD OF triggers require a view; BEFORE and AFTER triggers require a table"
                         : "Oracle INSTEAD OF triggers require a view; BEFORE and AFTER triggers require a table"});
        if (table->complete)
          for (const auto &field : damengTrigger->updateColumns)
            if (std::none_of(table->columns.begin(), table->columns.end(),
                    [&](const auto &column) { return catalog->columnNameEquals(column.name, field.name); }))
              report({DiagnosticCode::UnknownColumn, field.origin,
                      "trigger UPDATE OF column not found: " + field.name});
      }
      triggerRows = std::make_shared<const TableDefinition>(std::move(*table));
    } else if (!completionAt && catalog->tableLookupComplete(names, relation)) {
      report({DiagnosticCode::UnknownTable, damengTrigger->relationOrigin,
              std::string(dameng ? "Dameng trigger relation not found: " : "Oracle trigger relation not found: ") +
              relation.back()});
    }
  } else if (catalog && sqlServerTrigger && !sqlServerTrigger->relation.empty()) {
    const auto &relation = sqlServerTrigger->relation;
    if (auto table = catalog->findTable(names, relation)) {
      const bool insteadOf = sqlServerTrigger->timing == TriggerTiming::InsteadOf;
      if (!completionAt && table->kindKnown && table->kind != ObjectKind::Table &&
          !(insteadOf && table->kind == ObjectKind::View))
        report({DiagnosticCode::InvalidQueryShape, sqlServerTrigger->relationOrigin,
                insteadOf ? "SQL Server INSTEAD OF triggers require a table or view" :
                            "SQL Server AFTER and FOR triggers require a table"});
      triggerRows = std::make_shared<const TableDefinition>(std::move(*table));
    } else if (!completionAt && catalog->tableLookupComplete(names, relation)) {
      report({DiagnosticCode::UnknownTable, sqlServerTrigger->relationOrigin,
              "SQL Server trigger relation not found: " + relation.back()});
    }
  }
  if (sqlServerTrigger) {
    out.ast.sqlServerTrigger->subjectTable = triggerRows;
    out.model.syntax.sqlServerTrigger->subjectTable = triggerRows;
    // An unresolved trigger subject still introduces both transition rowsets.
    // Do not let an unrelated catalog table supply their columns.
    if (!triggerRows && !sqlServerTrigger->relation.empty()) {
      auto unknown = std::make_shared<TableDefinition>();
      unknown->name = sqlServerTrigger->relation.back();
      unknown->complete = unknown->arityKnown = false;
      triggerRows = std::move(unknown);
    }
    names.sqlServerTriggerTable = triggerRows;
  }
  const auto mySqlTriggerRows = mySqlTrigger ? std::make_shared<const MySqlTriggerRows>(
      MySqlTriggerRows{mySqlTrigger->oldRow, mySqlTrigger->newRow, triggerRows,
                      mySqlTrigger->header.eventMask()}) : nullptr;
  std::vector<RoutineDefinition> recordSignatures(out.ast.oracleRecordTypes.size());
  for (OracleRecordTypeId id = 1; id < out.ast.oracleRecordTypes.size(); ++id) {
    if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    recordSignatures[id] = oracleRecordSignature(out.ast, id);
  }
  std::vector<RoutineDefinition> collectionSignatures(out.ast.oracleCollectionTypes.size());
  for (OracleCollectionTypeId id = 1; id < out.ast.oracleCollectionTypes.size(); ++id) {
    if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    collectionSignatures[id] = oracleCollectionSignature(out.ast, id);
  }
  std::vector<RoutineDefinition> localSignatures(out.ast.oracleSubprograms.size());
  for (std::size_t i = 1; i < out.ast.oracleSubprograms.size(); ++i) {
    if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    auto signature = oracleLocalSignature(out.ast, out.ast.oracleSubprograms[i]);
    signature.database = names.database;
    signature.schema = names.schema;
    localSignatures[i] = std::move(signature);
  }
  std::vector<std::pair<std::size_t, RoutineDefinition>> packageDeclarations;
  if (out.ast.oraclePackageBody && !out.ast.name.empty()) {
    const auto &packageName = out.ast.name.back();
    const auto owner = out.ast.name.size() == 2 ? out.ast.name.front() : names.schema;
    if (catalog) {
      auto lookup = names;
      lookup.schema = owner;
      for (bool procedure : {false, true}) {
        const auto belongsToPackage = [&](const std::string &database, const std::string &schema,
                                          const std::string &package, const std::string &) {
          if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
          return database == lookup.database && schema == owner && package == packageName;
        };
        std::set<std::string> loaded;
        for (const auto &listed : catalog->matchingRoutines(lookup, procedure, 1024, belongsToPackage)) {
          if (!loaded.insert(listed.name).second) continue;
          for (auto routine : catalog->findRoutines(lookup, {owner, packageName, listed.name}, procedure)) {
            if (packageDeclarations.size() >= 1024) break;
            // Import the public signature into the current PL/SQL namespace.
            routine.schema = names.schema;
            routine.packageName.clear();
            packageDeclarations.emplace_back(0, std::move(routine));
          }
        }
      }
    }
    for (const auto &declaration : out.ast.oraclePackageBody->declarations) {
      const auto *member = std::get_if<OraclePackageMember>(&declaration);
      if (!member || member->name.empty()) continue;
      RoutineDefinition declared;
      declared.name = member->name;
      declared.database = names.database;
      declared.schema = names.schema;
      declared.procedure = !member->function;
      declared.kind = member->function ? RoutineKind::Scalar : RoutineKind::Procedure;
      if (member->function && member->result.anchor == TypeAnchor::None && !member->result.name.empty()) {
        const auto type = resolveDeclaredType(member->result, DialectProfile{out.ast.dialect, out.ast.extension},
                                              TypeUse::Signature).type;
        declared.resultType = valueCategory(type);
        declared.sqlType = std::make_shared<const SqlType>(type);
      }
      auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
      for (auto id : member->parameters) {
        const auto &parameter = out.ast.symbols.at(id);
        const bool hasDefault = parameter.initializer.begin < parameter.initializer.end;
        if (!hasDefault) ++declared.minArguments;
        ++declared.maxArguments;
        parameters->push_back({parameter.name, hasDefault, false, true,
            parameter.type.name.empty() ? std::string{} : parameter.type.name.back()});
        if (dameng) parameters->back().damengMode = parameter.mode;
      }
      declared.parameters = std::move(parameters);
      packageDeclarations.emplace_back(member->origin.begin, std::move(declared));
    }
  }
  const bool mariaDb = out.ast.dialect == Dialect::MariaDB;
  const auto mariaDbVersion = opts.mariaDbVersion.value_or(std::pair{11, 4});
  if (!out.ast.name.empty() && !out.ast.oraclePackageBody && !out.ast.mysqlEvent && !damengTrigger && !mySqlTrigger &&
      !sqlServerTrigger && !(out.ast.firebirdModule && out.ast.firebirdModule->trigger)) {
    auto declared = routineSignature(out.ast);
    declared.database = names.database;
    declared.schema = names.schema;
    if (out.ast.name.size() > 1 && (!mysql(out.ast.dialect) || names.separateMySqlSchema ||
                                    out.ast.extension == SqlExtension::HighGoMySql))
      declared.schema = out.ast.name[out.ast.name.size() - 2];
    if (out.ast.name.size() > 2)
      declared.database = out.ast.name[0];
    names.routines.push_back(std::move(declared));
  }
  const bool nativeFirebird = out.ast.dialect == Dialect::Firebird;
  if (nativeFirebird && !out.ast.anonymousBlock) {
    names.firebirdDecFloat = {};
    names.firebirdTimeZone.reset();
  }
  bool stableCatalog = true;
  for (const auto &node : out.ast.nodes)
    if (node.kind == ProceduralKind::Sql && !node.firebirdProcedureCall &&
        node.sqlServerOperation != SqlServerScalarOperator::XmlModify &&
        node.expression.end > node.expression.begin) {
      const auto text = asciiUpper(
          source.substr(node.expression.begin,
                        std::min<std::size_t>(16, node.expression.end -
                                                      node.expression.begin)));
      if (nativeFirebird && text.rfind("SET", 0) == 0) {
        // A procedural branch may replace the attachment's settings.
        names.firebirdDecFloat = {};
        names.firebirdTimeZone.reset();
        continue;
      }
      for (const auto *barrier :
           {"CREATE", "ALTER", "DROP", "TRUNCATE", "SET ", "USE ", "EXECUTE"})
        if (text.rfind(barrier, 0) == 0)
          stableCatalog = false;
    }
  const auto *anchorCatalog = mariaDb ? (catalog && catalog->current() ? catalog : nullptr) :
                                        (stableCatalog ? catalog : nullptr);
  if (!stableCatalog)
    catalog = nullptr;
  std::size_t loweredBytes = 0, scopeVisits = 0;
  auto charge = [&](std::size_t bytes, SourceRange origin) {
    constexpr std::size_t maxBytes = 16 * 1024 * 1024;
    if (bytes > maxBytes - loweredBytes) {
      report(
          {DiagnosticCode::ResourceLimit, origin,
           "routine lowering exceeds cumulative context/model byte budget"});
      return false;
    }
    loweredBytes += bytes;
    return true;
  };
  std::vector<std::shared_ptr<const SqlType>> symbolTypes(out.ast.symbols.size());
  std::map<ProceduralCursorId, std::shared_ptr<const TableDefinition>> cursorOutputs;
  std::map<std::vector<std::string>, std::shared_ptr<const TableDefinition>> anchorTables;
  std::set<std::size_t> reportedAnchorErrors;
  std::unordered_map<std::shared_ptr<const TableDefinition>, std::shared_ptr<const TableDefinition>> oracleRows;
  const auto oracleRowType = [&](std::shared_ptr<const TableDefinition> shape, SourceRange origin) {
    if (!shape || out.ast.dialect != Dialect::Oracle) return shape;
    if (const auto found = oracleRows.find(shape); found != oracleRows.end()) return found->second;
    const auto nonNull = [](const ColumnDefinition &column) {
      return column.nonNullKnown || (column.sqlType && column.sqlType->nullability == Nullability::NotNull);
    };
    if (std::none_of(shape->columns.begin(), shape->columns.end(), nonNull)) return shape;
    std::size_t bytes = sizeof(TableDefinition) + shape->columns.size() * sizeof(ColumnDefinition);
    for (const auto &column : shape->columns) bytes += column.name.size();
    if (!charge(bytes, origin)) throw CompilationAborted{};
    auto row = std::make_shared<TableDefinition>(*shape);
    for (auto &column : row->columns) {
      if (!nonNull(column)) continue;
      column.nonNullKnown = false;
      if (column.sqlType) {
        if (!charge(sizeof(SqlType), origin)) throw CompilationAborted{};
        auto type = *column.sqlType;
        type.nullability = Nullability::Nullable;
        column.sqlType = std::make_shared<const SqlType>(std::move(type));
      }
    }
    return oracleRows.emplace(std::move(shape), std::move(row)).first->second;
  };
  const auto anchorTable = [&](const std::vector<std::string> &owner, SourceRange origin) {
    auto [entry, inserted] = anchorTables.try_emplace(owner);
    if (inserted && anchorCatalog) {
      auto table = hasFeatureGrammar({out.ast.dialect, opts.extension}, SqlFeature::OracleSynonym)
          ? ScriptContext::resolveOracleRelationIn(*anchorCatalog, names, owner).table
          : anchorCatalog->findTable(names, owner);
      if (table) {
        std::size_t bytes = sizeof(TableDefinition) + table->columns.size() * sizeof(ColumnDefinition);
        for (const auto &column : table->columns) bytes += column.name.size();
        if (!charge(bytes, origin)) throw CompilationAborted{};
        entry->second = std::make_shared<const TableDefinition>(std::move(*table));
      }
    }
    return entry->second;
  };
  const auto anchorDiagnostic = [&](Diagnostic warning) {
    if (!mariaDb) report(std::move(warning));
    else if (out.runtimeDiagnostics.size() < std::max<std::size_t>(1, opts.limits.diagnostics))
      out.runtimeDiagnostics.push_back(std::move(warning));
  };
  const auto anchoredType = [&](const BasicTypeSpec<std::vector<std::string>> &syntax, ProceduralSymbolId sourceId,
                                const std::vector<std::string> &sourceFields = {}) {
    SqlType result;
    std::shared_ptr<const TableDefinition> record;
    if (sourceId) {
      if (symbolTypes[sourceId]) result = *symbolTypes[sourceId];
      const auto found = out.records.find(sourceId);
      if (found != out.records.end()) record = found->second;
      if (!sourceFields.empty()) {
        const auto field = findProceduralRecordField(record, sourceFields.begin(), sourceFields.end());
        result = field.column && field.column->sqlType ? *field.column->sqlType : SqlType{};
        record = field.nested;
        if (field.missing && !completionAt && reportedAnchorErrors.insert(syntax.origin.begin).second)
          report({DiagnosticCode::UnknownColumn, syntax.origin,
                  "record field not found in %TYPE reference: " + sourceFields.back()});
      }
    } else if (syntax.anchor == TypeAnchor::RowType) {
      record = oracleRowType(anchorTable(syntax.name, syntax.origin), syntax.origin);
      result.opaqueName = syntax.name;
      if (mariaDb && !record && !completionAt && anchorCatalog && anchorCatalog->tableLookupComplete(names, syntax.name))
        anchorDiagnostic({DiagnosticCode::UnknownTable, syntax.origin,
                          "table or view not found for ROW TYPE OF: " + syntax.name.back()});
    } else if (syntax.name.size() > 1) {
      const auto owner = std::vector<std::string>(syntax.name.begin(), syntax.name.end() - 1);
      if (const auto table = anchorTable(owner, syntax.origin)) {
        const auto &columnName = syntax.name.back();
        const auto field = std::find_if(table->columns.begin(), table->columns.end(), [&](const auto &column) {
          return mariaDb ? asciiUpper(column.name) == asciiUpper(columnName) :
                           anchorCatalog->columnNameEquals(column.name, columnName);
        });
        if (field != table->columns.end() && field->sqlType) result = *field->sqlType;
        else if (field == table->columns.end() && table->complete && !completionAt)
          anchorDiagnostic({DiagnosticCode::UnknownColumn, syntax.origin,
              std::string(mariaDb ? "column not found in TYPE OF reference: " : "column not found in %TYPE reference: ") + columnName});
      } else if (mariaDb && !completionAt && anchorCatalog && anchorCatalog->tableLookupComplete(names, owner))
        anchorDiagnostic({DiagnosticCode::UnknownTable, syntax.origin,
                          "table or view not found for TYPE OF: " + owner.back()});
    }
    if (out.ast.dialect != Dialect::Oracle || !sourceId || syntax.anchor != TypeAnchor::Type)
      result.nullability = Nullability::Unknown;
    if (syntax.arrayDimensions && !result.arrayDimensions) result.arrayDimensions = syntax.arrayDimensions;
    return std::make_pair(std::move(result), std::move(record));
  };
  std::vector<std::shared_ptr<OracleCollectionBinding>> collectionTypes(out.ast.oracleCollectionTypes.size());
  // Record and collection declarations can reference one another's earlier
  // types. Allocate the descriptors before resolving any records so later
  // symbol scopes receive only complete, shared shape information.
  for (OracleCollectionTypeId id = 1; id < collectionTypes.size(); ++id) {
    if (!charge(sizeof(OracleCollectionBinding), out.ast.oracleCollectionTypes[id].origin))
      throw CompilationAborted{};
    collectionTypes[id] = std::make_shared<OracleCollectionBinding>();
  }
  std::vector<std::shared_ptr<const TableDefinition>> oracleRecordShapes(out.ast.oracleRecordTypes.size());
  std::set<std::uint32_t> nonNullFieldDefaults;
  const auto recordShape = [&](auto &&self, OracleRecordTypeId id,
                               std::size_t depth = 0) -> std::shared_ptr<const TableDefinition> {
    if (depth > opts.limits.nesting) {
      report({DiagnosticCode::ResourceLimit, out.ast.oracleRecordTypes[id].origin,
              "nested PL/SQL record type exceeds the scope depth limit"});
      throw CompilationAborted{};
    }
    auto &existing = oracleRecordShapes.at(id);
    if (existing) return existing;
    const auto &definition = out.ast.oracleRecordTypes.at(id);
    std::size_t bytes = sizeof(TableDefinition) + definition.name.size() +
        definition.fields.size() * (sizeof(ColumnDefinition) + sizeof(SqlType));
    TableDefinition shape;
    shape.name = definition.name;
    shape.columns.reserve(definition.fields.size());
    TableDefinition::NestedRecords nested;
    for (const auto &field : definition.fields) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      SqlType type;
      if (field.type.anchor == TypeAnchor::None)
        type = resolveDeclaredType(field.type, Dialect::Oracle, TypeUse::Declaration).type;
      else if (!field.typeCursor) {
        auto anchor = anchoredType(field.type, field.typeSource, field.typeSourceFields);
        type = std::move(anchor.first);
        if (anchor.second || field.type.anchor == TypeAnchor::RowType)
          nested.emplace(field.name, std::move(anchor.second));
        if (!field.typeSource && catalog && catalog->current() && !completionAt) {
          auto owner = field.type.name;
          if (field.type.anchor == TypeAnchor::Type && !owner.empty()) owner.pop_back();
          if (!owner.empty() && !anchorTable(owner, field.type.origin) && catalog->tableLookupComplete(names, owner))
            report({DiagnosticCode::UnknownTable, field.type.origin,
                    "table or view not found in record field type: " + owner.back()});
        }
      }
      if (field.recordType)
        nested[field.name] = self(self, field.recordType, depth + 1);
      else if (field.typeCursor) {
        const auto result = cursorOutputs.find(field.typeCursor);
        nested.emplace(field.name, result == cursorOutputs.end() ? nullptr : result->second);
      }
      const bool notNull = field.notNull || type.nullability == Nullability::NotNull;
      if (notNull) {
        if (field.initializer) nonNullFieldDefaults.insert(field.initializer);
        else if (!field.catalogDefault && !completionAt && reportedAnchorErrors.insert(field.type.origin.begin).second)
          report({DiagnosticCode::InvalidQueryShape, field.type.origin,
                  "a NOT NULL record field requires an initializer"});
      }
      type.nullability = notNull ? Nullability::NotNull : Nullability::Nullable;
      const auto category = valueCategory(type);
      bytes += field.name.size() + typeSyntaxBytes(field.type);
      auto collection = field.collectionType ? std::shared_ptr<const OracleCollectionBinding>{collectionTypes.at(field.collectionType)}
                                             : oracleSystemCollection(type.opaqueName);
      shape.columns.push_back({field.name, category, std::make_shared<const SqlType>(std::move(type)), notNull});
      shape.columns.back().oracleCollection = std::move(collection);
    }
    if (!charge(bytes, definition.origin)) throw CompilationAborted{};
    if (!nested.empty())
      shape.nestedRecords = std::make_shared<const TableDefinition::NestedRecords>(std::move(nested));
    existing = std::make_shared<const TableDefinition>(std::move(shape));
    return existing;
  };
  const auto oracleRefShape = [&](OracleRefCursorTypeId id) -> const OracleRefCursorType & {
    return out.ast.oracleRefCursorTypes[out.ast.oracleRefCursorTypes[id].shape];
  };
  const auto refRowShape = [&](OracleRefCursorTypeId id) -> std::shared_ptr<const TableDefinition> {
    const auto &shape = oracleRefShape(id);
    if (!shape.result) return {};
    if (shape.resultCursor) {
      const auto result = cursorOutputs.find(shape.resultCursor);
      return result == cursorOutputs.end() ? nullptr : result->second;
    }
    if (shape.resultRecord) return recordShape(recordShape, shape.resultRecord);
    if (shape.result->anchor != TypeAnchor::None) return anchoredType(*shape.result, shape.resultSymbol).second;
    return {};
  };
  const bool postgresTypes = catalog &&
      hasFeatureGrammar({out.ast.dialect, opts.extension}, SqlFeature::PostgresUserTypes);
  const auto postgresRecord = [&](const SqlType &type) -> std::shared_ptr<const TableDefinition> {
    if (!postgresTypes || type.arrayDimensions || type.opaqueName.empty()) return {};
    const auto declaration = catalog->findPostgresType(names, type.opaqueName);
    return declaration && declaration->postgresType ? declaration->postgresType->composite : nullptr;
  };
  std::unordered_map<std::shared_ptr<const TableDefinition>, std::shared_ptr<const TableDefinition>> boundPgRecords;
  std::unordered_set<const TableDefinition *> bindingPgRecords;
  const auto bindPgRecords = [&](auto &&self, std::shared_ptr<const TableDefinition> record,
                                 SourceRange origin, std::size_t depth) -> std::shared_ptr<const TableDefinition> {
    if (!record || record->nestedRecords) return record;
    if (const auto existing = boundPgRecords.find(record); existing != boundPgRecords.end())
      return existing->second;
    if (depth >= std::min<std::size_t>(64, opts.limits.nesting) ||
        !bindingPgRecords.insert(record.get()).second) return {};
    TableDefinition::NestedRecords nested;
    std::size_t bytes = sizeof(TableDefinition) + record->columns.size() * sizeof(ColumnDefinition);
    for (const auto &field : record->columns) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      bytes += field.name.size();
      if (!field.sqlType) continue;
      if (auto child = postgresRecord(*field.sqlType)) {
        bytes += sizeof(TableDefinition::NestedRecords::value_type) + field.name.size();
        nested.emplace(field.name, self(self, std::move(child), origin, depth + 1));
      }
    }
    bindingPgRecords.erase(record.get());
    auto shape = record;
    if (!nested.empty()) {
      if (!charge(bytes, origin)) throw CompilationAborted{};
      auto expanded = std::make_shared<TableDefinition>(*record);
      expanded->nestedRecords = std::make_shared<const TableDefinition::NestedRecords>(std::move(nested));
      shape = std::move(expanded);
    }
    boundPgRecords.emplace(std::move(record), shape);
    return shape;
  };
  std::map<const MariaDbRowType *, std::shared_ptr<const TableDefinition>> mariaDbRowShapes;
  const auto mariaDbRowShape = [&](const MariaDbRowType &row) {
    auto [entry, inserted] = mariaDbRowShapes.try_emplace(&row);
    if (!inserted) return entry->second;
    std::size_t bytes = sizeof(TableDefinition) + row.fields.size() * (sizeof(ColumnDefinition) + sizeof(SqlType));
    for (const auto &field : row.fields) bytes += field.name.size() + field.characterSet.size() + field.collation.size();
    if (!charge(bytes, row.origin)) throw CompilationAborted{};
    auto shape = std::make_shared<TableDefinition>();
    shape->columns.reserve(row.fields.size());
    for (const auto &field : row.fields) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      auto type = resolveDeclaredType(field.type, Dialect::MariaDB, TypeUse::Declaration).type;
      if (!field.characterSet.empty()) type.characterSet = {field.characterSet};
      if (!field.collation.empty()) type.collation = {field.collation};
      type.nullability = Nullability::Nullable;
      shape->columns.push_back({field.name, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
    }
    entry->second = std::move(shape);
    return entry->second;
  };
  std::vector<bool> mariaDbAnchoredRows(mariaDb ? out.ast.symbols.size() : 0);
  std::vector<bool> rangeIterands;
  struct CollectionSourceUse {
    const ProceduralAstNode *loop;
    const ForIterationControl *control;
  };
  std::unordered_map<std::uint32_t, CollectionSourceUse> collectionSources;
  if (out.ast.dialect == Dialect::Oracle) {
    if (!completionAt) rangeIterands.resize(out.ast.symbols.size());
    for (const auto &node : out.ast.nodes) {
      for (const auto &control : node.iterationControls) {
        if (!forCollectionClause(control.kind).empty())
          collectionSources.emplace(control.first, CollectionSourceUse{&node, &control});
        else if (!rangeIterands.empty() && control.kind == ForIterationKind::Range)
          rangeIterands.at(node.target) = true;
      }
    }
  }
  const auto bindType = [&](ProceduralSymbol &symbol) {
    const auto &syntax = symbol.type;
    std::shared_ptr<const TableDefinition> record;
    SqlType type;
    if (symbol.mariaDbRowType) {
      type.opaqueName = syntax.name;
      record = mariaDbRowShape(*symbol.mariaDbRowType);
    } else if (symbol.typeCursor || symbol.oracleCursorRowType) {
      type.opaqueName = syntax.name;
    } else if (symbol.oracleRecordType) {
      type.opaqueName = syntax.name;
      record = recordShape(recordShape, symbol.oracleRecordType);
    } else if (symbol.oracleCollectionType && syntax.anchor == TypeAnchor::None) {
      type.opaqueName = syntax.name;
    } else if (syntax.anchor != TypeAnchor::None) {
      auto resolved = anchoredType(syntax, symbol.typeSource, symbol.typeSourceFields);
      type = std::move(resolved.first);
      record = std::move(resolved.second);
    } else {
      const bool nativeTypes = out.ast.extension == SqlExtension::MariaDbOracle ||
          out.ast.extension == SqlExtension::EdbAdvancedServer;
      const auto profile = DialectProfile{out.ast.dialect, nativeTypes ? out.ast.extension : SqlExtension::None};
      const auto resolved = resolveDeclaredType(syntax, profile,
          symbol.kind == SymbolKind::Parameter ? TypeUse::Signature : TypeUse::Declaration);
      if (!resolved.error.empty()) {
        report({DiagnosticCode::InvalidQueryShape, symbol.origin, resolved.error});
        return;
      }
      type = resolved.type;
      if (isPostgresTriggerRow(out.ast, symbol) || damengRow(symbol.id) || isMySqlTriggerRow(out.ast, symbol.id) ||
          (firebirdTrigger && (symbol.id == firebirdTrigger->oldRow || symbol.id == firebirdTrigger->newRow)))
        record = triggerRows;
    }
    if (postgresTypes && !type.arrayDimensions) {
      if (!record) record = postgresRecord(type);
      if (record) {
        symbol.record = true;
        record = bindPgRecords(bindPgRecords, std::move(record), symbol.origin, 0);
      }
    }
    if (mariaDb && symbol.record)
      mariaDbAnchoredRows[symbol.id] = syntax.anchor == TypeAnchor::RowType ||
          (symbol.typeSource && mariaDbAnchoredRows[symbol.typeSource]);
    if (out.ast.dialect == Dialect::Oracle && symbol.kind == SymbolKind::Variable) {
      if (symbol.oracleNotNull) type.nullability = Nullability::NotNull;
      if (type.nullability == Nullability::NotNull && symbol.initializer.begin == symbol.initializer.end &&
          !completionAt && reportedAnchorErrors.insert(syntax.origin.begin).second)
        report({DiagnosticCode::InvalidQueryShape, syntax.origin, "a NOT NULL variable requires an initializer"});
    }
    if (!rangeIterands.empty() && rangeIterands.at(symbol.id) &&
        (type.arrayDimensions || syntax.anchor == TypeAnchor::RowType || record ||
         (type.family != TypeFamily::Unknown && !oracleIterationNumeric(valueCategory(type)))))
      report({DiagnosticCode::InvalidQueryShape, syntax.origin, "Oracle range iterand must have a numeric type"});
    symbolTypes[symbol.id] = std::make_shared<const SqlType>(std::move(type));
    if (symbol.record) out.records.insert_or_assign(symbol.id, std::move(record));
  };
  for (std::size_t i = 1; i < out.ast.symbols.size(); ++i) {
    if ((i & 127u) == 0 && opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    bindType(out.ast.symbols[i]);
  }
  const auto bindCollection = [&](OracleCollectionTypeId id) {
    const auto &syntax = out.ast.oracleCollectionTypes.at(id);
    const auto &owner = collectionTypes[id];
    auto &bound = *owner;
    bound.kind = syntax.index ? OracleCollectionKind::AssociativeArray :
        syntax.varrayLimit ? OracleCollectionKind::Varray : OracleCollectionKind::NestedTable;
    bound.elementRecord.reset();
    const auto binding = [&](const auto &type, auto source, const auto &fields) {
      return type.anchor == TypeAnchor::None ? resolveDeclaredType(type, Dialect::Oracle).type :
                                              anchoredType(type, source, fields).first;
    };
    if (syntax.element.anchor == TypeAnchor::None) {
      bound.element = resolveDeclaredType(syntax.element, Dialect::Oracle).type;
    } else {
      auto [element, record] = anchoredType(syntax.element, syntax.elementSource, syntax.elementSourceFields);
      bound.element = std::move(element);
      bound.elementRecord = std::move(record);
    }
    if (syntax.elementRecord) bound.elementRecord = recordShape(recordShape, syntax.elementRecord);
    if (syntax.elementCursor) {
      const auto row = cursorOutputs.find(syntax.elementCursor);
      if (row != cursorOutputs.end()) bound.elementRecord = row->second;
    } else if (syntax.element.anchor == TypeAnchor::RowType && syntax.elementSource) {
      const auto rowType = out.ast.symbols[syntax.elementSource].oracleRefCursorType;
      if (rowType) bound.elementRecord = refRowShape(rowType);
    }
    bound.elementCollection = syntax.elementCollection ? collectionTypes.at(syntax.elementCollection)
                                                       : oracleSystemCollection(bound.element.opaqueName);
    bound.index = syntax.index ? binding(*syntax.index, syntax.indexSource, syntax.indexSourceFields) :
                                oracleCollectionIntegerIndex();
    if (syntax.index && syntax.index->anchor == TypeAnchor::None &&
        (syntax.index->name == std::vector<std::string>{"LONG"} ||
         syntax.index->name == std::vector<std::string>{"STRING"}))
      bound.index.family = TypeFamily::String;
    if (syntax.index && syntax.index->anchor != TypeAnchor::None && !completionAt) {
      const bool supportedString = bound.index.family == TypeFamily::VarCharacter &&
          !bound.index.nationalCharacter.value_or(false) && bound.index.flavor.empty();
      const bool supportedInteger = bound.index.family == TypeFamily::Integer && bound.index.bits == 32;
      if ((syntax.index->anchor != TypeAnchor::Type ||
           (bound.index.family != TypeFamily::Unknown && !supportedString && !supportedInteger)) &&
          reportedAnchorErrors.insert(syntax.index->origin.begin).second)
        report({DiagnosticCode::InvalidQueryShape, syntax.index->origin,
                "INDEX BY %TYPE must resolve to a supported string type or PL/SQL integer"});
    }
    if (syntax.index)
      collectionSignatures.at(id).oracleAssociativeIndex = std::shared_ptr<const SqlType>(owner, &bound.index);
    collectionSignatures.at(id).oracleResultCollection = owner;
  };
  for (OracleCollectionTypeId id = 1; id < out.ast.oracleCollectionTypes.size(); ++id) bindCollection(id);
  const auto collectionBinding = [&](const ProceduralSymbol &symbol) -> std::shared_ptr<const OracleCollectionBinding> {
    if (symbol.oracleCollectionType) return collectionTypes.at(symbol.oracleCollectionType);
    if (out.ast.dialect != Dialect::Oracle || out.ast.extension != SqlExtension::None) return {};
    const auto &typed = symbolTypes.at(symbol.id);
    if (typed && !typed->opaqueName.empty()) return oracleSystemCollection(typed->opaqueName);
    return oracleSystemCollection(symbol.type.name);
  };
  const auto collectionTypeOf = [&](const ModelExpression &value, ProceduralScopeId scope,
                                    std::size_t offset) -> OracleCollectionTypeId {
    if (value.oracleOrEmpty().associativeConstructor) return value.oracleOrEmpty().associativeConstructor;
    if (value.localSymbol && !value.extraOrEmpty().localRecordMember && value.kind != ExprKind::OracleRecordField &&
        !value.oracleOrEmpty().collectionSubscript && !value.oracleOrEmpty().collectionMethod)
      return out.ast.symbols.at(value.localSymbol).oracleCollectionType;
    if (value.kind != ExprKind::Call || value.name.empty() || value.name.size() > 2) return 0;
    for (; scope; scope = out.ast.scopes.at(scope).parent) {
      const auto &block = out.ast.scopes.at(scope);
      if (value.name.size() == 2 && value.name.front() != block.label) continue;
      for (const auto id : block.oracleCollectionTypes) {
        const auto &type = out.ast.oracleCollectionTypes.at(id);
        if (type.name == value.name.back() && type.origin.end <= offset) return id;
      }
      if (value.name.size() == 2 ||
          std::any_of(block.symbols.begin(), block.symbols.end(), [&](auto symbol) {
            const auto &entry = out.ast.symbols.at(symbol);
            return entry.name == value.name.back() && routineSymbolVisible(entry, offset);
          }) ||
          std::any_of(block.oracleRecordTypes.begin(), block.oracleRecordTypes.end(), [&](auto id) {
            const auto &type = out.ast.oracleRecordTypes.at(id);
            return type.name == value.name.back() && type.origin.end <= offset;
          }))
        return 0;
    }
    return 0;
  };
  const auto oracleRecordField = [&](OracleRecordTypeId record, auto first, auto last) -> const OracleRecordField * {
    for (; record && first != last; ++first) {
      const auto &fields = out.ast.oracleRecordTypes.at(record).fields;
      const auto field = std::find_if(fields.begin(), fields.end(), [&](const auto &entry) {
        return entry.name == *first;
      });
      if (field == fields.end()) break;
      if (std::next(first) == last) return &*field;
      record = field->recordType;
    }
    return nullptr;
  };
  const auto forallCollection = [&](const ModelExpression &value, const SqlType &type)
      -> std::shared_ptr<const OracleCollectionBinding> {
    if (value.kind != ExprKind::Name || !value.localSymbol) return {};
    const auto &symbol = out.ast.symbols.at(value.localSymbol);
    if (value.extraOrEmpty().localRecordMember) {
      const auto *field = oracleRecordField(symbol.oracleRecordType,
          value.name.end() - value.extraOrEmpty().localRecordMembers, value.name.end());
      if (field && field->collectionType) return collectionTypes.at(field->collectionType);
      return oracleSystemCollection(type.opaqueName);
    }
    return collectionBinding(symbol);
  };
  const auto checkBulkTarget = [&](ProceduralScopeId scope, const ProceduralWriteTarget &target) {
    if (!target.symbol) return;
    const auto &symbol = out.ast.symbols.at(target.symbol);
    const auto check = [&](std::shared_ptr<const OracleCollectionBinding> collection, const SqlType *type,
                           bool nestedRecord = false) {
      if (!collection && type) collection = oracleSystemCollection(type->opaqueName);
      if (collection) {
        if (collection->index.family != TypeFamily::Unknown && collection->index.family != TypeFamily::Integer)
          report({DiagnosticCode::InvalidQueryShape, target.origin, "bulk SQL requires integer collection indices"});
      } else if (nestedRecord || (type && type->family != TypeFamily::Unknown)) {
        report({DiagnosticCode::InvalidQueryShape, target.origin, "BULK COLLECT INTO requires collection destinations"});
      }
    };
    auto collection = target.field ? nullptr : collectionBinding(symbol);
    const auto *type = target.field ? nullptr : symbolTypes.at(symbol.id).get();
    auto recordType = target.field ? OracleRecordTypeId{} : symbol.oracleRecordType;
    std::shared_ptr<const SqlType> fieldType;
    if (target.field) {
      std::vector<std::string> path{*target.field};
      path.insert(path.end(), target.fieldPath.begin(), target.fieldPath.end());
      if (const auto *field = oracleRecordField(symbol.oracleRecordType, path.begin(), path.end())) {
        recordType = field->recordType;
        if (field->collectionType) collection = collectionTypes.at(field->collectionType);
      }
      if (!collection && !recordType) {
        if (const auto record = proceduralRecordType(out, scope, symbol.id)) {
          const auto field = findProceduralRecordField(record, path.begin(), path.end());
          if (field.column) fieldType = field.column->sqlType;
          type = fieldType.get();
        }
      }
    }
    if (recordType) {
      // Oracle can distribute output across the collection fields of a record.
      const auto record = recordShape(recordShape, recordType);
      const auto &fields = out.ast.oracleRecordTypes.at(recordType).fields;
      for (std::size_t i = 0; i < fields.size(); ++i)
        check(collectionTypes.at(fields[i].collectionType), record->columns.at(i).sqlType.get(),
              fields[i].recordType != 0);
    } else {
      check(std::move(collection), type);
    }
  };
  struct OracleOutputBinding {
    const ModelExpression *value = nullptr;
    const SqlType *type = nullptr;
    SourceRange origin;
  };
  const auto checkOracleOutput = [&](ProceduralScopeId scope, const std::string &clause, bool bulk,
                                     std::size_t count, std::optional<std::size_t> expected,
                                     const auto &destination) {
    std::optional<std::size_t> width = count;
    SourceRange firstOrigin;
    for (std::size_t i = 0; i < count; ++i) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      const auto bound = destination(i);
      if (!bound.value) return; // The destination already has a parse or binding diagnostic.
      const auto &value = *bound.value;
      const auto origin = bound.origin;
      if (!i) firstOrigin = origin;
      if (value.kind == ExprKind::Parameter && !value.localSymbol && !value.value.empty() && value.value.front() == ':')
        continue;
      if (!value.localSymbol || (value.kind != ExprKind::Name && value.kind != ExprKind::OracleRecordField &&
                                 !value.oracleOrEmpty().collectionSubscript)) {
        report({DiagnosticCode::InvalidQueryShape, origin, clause + " requires a writable PL/SQL destination"});
        return;
      }
      const auto &symbol = out.ast.symbols.at(value.localSymbol);
      if (!routineSymbolWritable({out.ast.dialect, out.ast.extension}, symbol)) {
        report({DiagnosticCode::InvalidQueryShape, origin, clause + " destination is read-only"});
        return;
      }

      ProceduralWriteTarget target{symbol.id, {}, origin, origin};
      auto collection = collectionBinding(symbol);
      auto record = symbol.record ? proceduralRecordType(out, scope, symbol.id) : nullptr;
      if (value.extraOrEmpty().localRecordMember) {
        const auto first = value.name.end() - value.extraOrEmpty().localRecordMembers;
        target.field = *first;
        target.fieldPath.assign(std::next(first), value.name.end());
        const auto *declared = oracleRecordField(symbol.oracleRecordType, first, value.name.end());
        collection = declared && declared->collectionType ? collectionTypes.at(declared->collectionType)
            : bound.type ? oracleSystemCollection(bound.type->opaqueName) : nullptr;
        record = record ? findProceduralRecordField(record, first, value.name.end()).nested : nullptr;
      }
      const bool postfixField = value.kind == ExprKind::OracleRecordField;
      if (postfixField) {
        const auto field = findProceduralRecordField(value.extraOrEmpty().localRecord, value.name.begin(), value.name.end());
        record = field.nested;
        collection = field.column ? field.column->oracleCollection : nullptr;
      } else if (value.oracleOrEmpty().collectionSubscript) {
        record = value.oracleOrEmpty().subscriptReceiver->elementRecord;
        collection = value.oracleOrEmpty().subscriptReceiver->elementCollection;
      }
      if (bulk) {
        if ((postfixField || value.oracleOrEmpty().collectionSubscript) && !collection && !record) {
          report({DiagnosticCode::InvalidQueryShape, origin, "BULK COLLECT INTO requires a collection destination"});
          return;
        }
        if (!postfixField && !value.oracleOrEmpty().collectionSubscript) checkBulkTarget(scope, target);
        else {
          const auto check = [&](const std::shared_ptr<const OracleCollectionBinding> &field) {
            if (!field)
              report({DiagnosticCode::InvalidQueryShape, origin, "BULK COLLECT INTO requires collection destinations"});
            else if (field->index.family != TypeFamily::Unknown && field->index.family != TypeFamily::Integer)
              report({DiagnosticCode::InvalidQueryShape, origin, "bulk SQL requires integer collection indices"});
          };
          if (collection) check(collection);
          else
            for (const auto &field : record->columns) check(field.oracleCollection);
        }
        if (collection) record = collection->elementRecord;
      }
      if (record) {
        if (count != 1) {
          report({DiagnosticCode::InvalidQueryShape, origin, "a record must be the sole " + clause + " destination"});
          return;
        }
        width = record->complete ? std::optional<std::size_t>{record->columns.size()} : std::nullopt;
      }
    }
    if (width && expected && *width != *expected)
      report({DiagnosticCode::InvalidQueryShape, firstOrigin, clause + " output count does not match the destination"});
  };
  const auto checkBulkInputCollection = [&](const ModelExpression &value) {
    const auto &receiver = value.oracleOrEmpty().subscriptReceiver;
    if (receiver && receiver->index.family != TypeFamily::Unknown && receiver->index.family != TypeFamily::Integer)
      report({DiagnosticCode::InvalidQueryShape, value.origin, "bulk SQL requires integer collection indices"});
  };
  const auto checkDynamicForall = [&](ProceduralModelNode &dml, ProceduralSymbolId index) {
    auto &command = *dml.syntax.oracleDynamicSql;
    using Destination = OracleDynamicDestination;
    if (command.destination == Destination::SelectBulk)
      report({DiagnosticCode::InvalidQueryShape, dml.syntax.origin,
              "FORALL SELECT cannot use BULK COLLECT INTO"});
    bool bulkRead = false, invalidUse = false, unresolvedInput = false;
    const auto rejectOtherReads = [&](const ModelProgram &program, const ModelExpression *allowed) {
      for (const auto &query : program.queries)
        for (const auto &value : query.expressions) {
          if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
          if (&value == allowed || value.localSymbol != index) continue;
          invalidUse = true;
          report({DiagnosticCode::InvalidQueryShape, value.origin,
                  "dynamic FORALL index requires a simple collection subscript in USING"});
        }
    };
    rejectOtherReads(dml.code, nullptr);
    for (auto &binding : command.binds) {
      const auto id = std::get_if<std::uint32_t>(&binding.value);
      if (!id) continue;
      const auto &argument = out.model.nodes.at(*id);
      if (argument.code.roots.empty()) {
        unresolvedInput = true;
        continue;
      }
      const auto &query = argument.code.front();
      if (query.projections.size() != 1) continue;
      const auto *value = &query.expressions.at(query.projections.front().expression);
      while (value->kind == ExprKind::OracleRecordField)
        value = &query.expressions.at(value->operands.front());
      const ModelExpression *bound = nullptr;
      if (binding.directSubscriptSyntax && value->oracleOrEmpty().collectionSubscript) {
        const auto &subscript = query.expressions.at(value->operands.back());
        if (subscript.kind == ExprKind::Name && subscript.localSymbol == index) {
          bulkRead = true;
          bound = &subscript;
          binding.bulkIndex = index;
          checkBulkInputCollection(*value);
        }
      }
      rejectOtherReads(argument.code, bound);
    }
    if (!bulkRead && !invalidUse && !unresolvedInput)
      report({DiagnosticCode::InvalidQueryShape, dml.syntax.origin,
              "dynamic FORALL requires a collection subscript using its index in USING"});
  };
  const auto checkForall = [&](const ProceduralAstNode &statement) {
    const auto &bounds = *statement.oracleForall;
    for (const auto id : {bounds.collection, bounds.lower, bounds.upper}) {
      if (!id) continue;
      const auto &input = out.model.nodes.at(id);
      if (input.code.roots.empty()) continue;
      bool readsIndex = false;
      for (const auto &query : input.code.queries)
        for (const auto &expression : query.expressions)
          if (expression.localSymbol == statement.target) {
            readsIndex = true;
            report({DiagnosticCode::InvalidQueryShape, expression.origin,
                    "FORALL cannot read its own index in the bounds; qualify an outer variable"});
          }
      const auto &query = input.code.front();
      if (readsIndex || query.projections.size() != 1) continue;
      const auto &value = query.expressions.at(query.projections.front().expression);
      const auto &type = input.code.types.get(value.sqlType);
      if (id == bounds.collection) {
        const auto collection = forallCollection(value, type);
        if (value.kind != ExprKind::Name ||
            (!collection && (type.opaqueName.empty() || type.family != TypeFamily::Unknown))) {
          report({DiagnosticCode::InvalidQueryShape, value.origin, "FORALL requires a collection variable"});
        } else if (collection) {
          if (collection->index.family != TypeFamily::Unknown &&
              collection->index.family != TypeFamily::Integer)
            report({DiagnosticCode::InvalidQueryShape, value.origin, "FORALL requires integer collection indices"});
          else if (bounds.kind == OracleForallKind::Values &&
                   (collection->kind == OracleCollectionKind::Varray ||
                    (collection->element.family != TypeFamily::Unknown &&
                     (collection->element.family != TypeFamily::Integer || collection->element.bits != 32))))
            report({DiagnosticCode::InvalidQueryShape, value.origin,
                    "FORALL VALUES OF requires a nested table or associative array of PL/SQL integers"});
        }
      } else if (value.query || type.family == TypeFamily::Date || type.family == TypeFamily::Timestamp ||
                 type.family == TypeFamily::Time || type.family == TypeFamily::Interval ||
                 type.family == TypeFamily::Boolean || type.family == TypeFamily::Binary ||
                 type.family == TypeFamily::VarBinary || (value.extraOrEmpty().localRecord && !value.extraOrEmpty().localRecordMember) ||
                 forallCollection(value, type)) {
        report({DiagnosticCode::InvalidQueryShape, input.syntax.expression,
                "FORALL bounds must be convertible to a PL/SQL integer"});
      }
    }
    auto &dml = out.model.nodes.at(statement.children.front());
    if (dml.code.roots.empty()) return;
    if (dml.syntax.oracleDynamicSql) {
      checkDynamicForall(dml, statement.target);
      return;
    }
    const auto kind = dml.code.front().kind;
    if (kind != StatementKind::Insert && kind != StatementKind::Update && kind != StatementKind::Delete &&
        kind != StatementKind::Merge && (kind != StatementKind::Select || !dml.syntax.selectInto)) {
      report({DiagnosticCode::InvalidQueryShape, dml.syntax.expression,
              "FORALL requires a DML statement"});
      return;
    }
    bool bulkRead = false, invalidUse = false;
    std::vector<bool> indices;
    for (const auto &query : dml.code.queries) {
      indices.assign(query.expressions.size(), false);
      std::vector<bool> destinations(query.expressions.size());
      std::vector<bool> intermediateAccess(query.expressions.size());
      for (auto id = query.expressions.size(); id > 1;) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto &value = query.expressions[--id];
        if (value.kind == ExprKind::OracleNestedCollectionElement ||
            (value.kind == ExprKind::OracleRecordField && intermediateAccess[id]))
          intermediateAccess[value.operands.front()] = true;
      }
      auto work = query.returningInto;
      while (!work.empty()) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto id = work.back();
        work.pop_back();
        if (destinations[id]) continue;
        destinations[id] = true;
        const auto &value = query.expressions.at(id);
        if (value.localSymbol == statement.target) {
          indices[id] = true;
          invalidUse = true;
          report({DiagnosticCode::InvalidQueryShape, value.origin,
                  "FORALL bulk index cannot be used in a RETURNING INTO destination"});
        }
        work.insert(work.end(), value.operands.begin(), value.operands.end());
      }
      for (std::size_t access = 1; access < query.expressions.size(); ++access) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto &value = query.expressions[access];
        if (!value.oracleOrEmpty().collectionSubscript || intermediateAccess[access]) continue;
        const auto id = value.operands.back();
        const auto &index = query.expressions.at(id);
        if (index.kind != ExprKind::Name || index.localSymbol != statement.target || destinations[id]) continue;
        indices[id] = true;
        bulkRead = true;
        checkBulkInputCollection(value);
      }
      for (ExprId id = 1; id < query.expressions.size(); ++id) {
        const auto &value = query.expressions[id];
        if (value.localSymbol != statement.target || indices[id]) continue;
        invalidUse = true;
        report({DiagnosticCode::InvalidQueryShape, value.origin,
                "FORALL index may only be used as a direct collection subscript"});
      }
    }
    if (!bulkRead && !invalidUse)
      report({DiagnosticCode::InvalidQueryShape, dml.syntax.expression,
              "FORALL requires a collection subscript using its index in the DML statement"});
  };
  if (!completionAt)
    for (OracleRecordTypeId id = 1; id < out.ast.oracleRecordTypes.size(); ++id)
      recordShape(recordShape, id);
  if (out.ast.result.anchor != TypeAnchor::None)
    anchoredType(out.ast.result, out.ast.resultTypeSource);
  if (!completionAt && out.ast.oraclePackageBody)
    for (const auto &item : out.ast.oraclePackageBody->declarations)
      if (const auto *member = std::get_if<OraclePackageMember>(&item))
        if (member->function && member->result.anchor != TypeAnchor::None)
          anchoredType(member->result, member->resultTypeSource);
  std::map<ProceduralSymbolId, std::string> positional;
  if (out.ast.dialect == Dialect::PostgreSQL)
    forEachPostgresParameter(out.ast, [&](std::size_t ordinal, ProceduralSymbolId id) {
      positional.emplace(id, "$" + std::to_string(ordinal));
    });
  std::map<ProceduralSymbolId, std::vector<std::size_t>> recordWrites;
  const auto write = [&](ProceduralSymbolId id, std::size_t offset) {
    if (id && out.ast.symbols[id].record) recordWrites[id].push_back(offset);
  };
  for (const auto &node : out.ast.nodes) {
    if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
    if (node.arrayFor)
      for (const auto &target : node.arrayFor->targets)
        if (!target.field) write(target.symbol, node.origin.begin);
    if ((node.kind == ProceduralKind::Assign && !node.targetField) ||
        node.kind == ProceduralKind::QueryForSource)
      write(node.target, node.origin.begin);
    if (node.selectInto) {
      const auto &assignment = *node.selectInto;
      auto field = assignment.fields.begin();
      for (std::size_t i = 0; i < assignment.targets.size(); ++i) {
        if (field != assignment.fields.end() && field->target == i) ++field;
        else write(assignment.targets[i], assignment.origin.begin);
      }
    }
    if (node.postgresDynamicInto)
      for (const auto &target : node.postgresDynamicInto->targets)
        if (!target.field) write(target.symbol, target.origin.begin);
    if (node.kind == ProceduralKind::CursorFetch && node.cursor)
      for (const auto &target : node.cursor->destinations)
        if (!target.field) write(target.symbol, target.origin.begin);
  }
  for (auto &[id, positions] : recordWrites) std::sort(positions.begin(), positions.end());

  const auto activeLoop = [&](const ProceduralAstNode &node, std::size_t offset) {
    ProceduralScopeId loopScope = node.loopBodyScope;
    if (node.kind == ProceduralKind::IterationCollection && node.origin.begin < offset)
      loopScope = node.scope;
    else if (!node.target || (node.kind != ProceduralKind::QueryForSource &&
                             node.kind != ProceduralKind::ArrayForSource)) return false;
    if (!loopScope) return false;
    const auto &body = out.ast.scopes.at(loopScope).origin;
    return offset >= body.begin && (body.end <= body.begin || offset <= body.end);
  };
  const bool oracleIteratorCursorSupport = out.ast.dialect == Dialect::Oracle &&
      out.ast.extension == SqlExtension::None && opts.oracleAtLeast(21) &&
      (out.ast.cursors.size() > 1 || std::any_of(out.ast.symbols.begin(), out.ast.symbols.end(), oracleRefcursor));
  if (!completionAt && catalog && catalog->current())
    for (OracleRefCursorTypeId id = 1; id < out.ast.oracleRefCursorTypes.size(); ++id) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      const auto &definition = out.ast.oracleRefCursorTypes[id];
      if (definition.shape != id || !definition.result || definition.result->anchor != TypeAnchor::RowType ||
          definition.resultSymbol || definition.resultCursor) continue;
      const auto &type = *definition.result;
      if (!anchorTable(type.name, type.origin) && catalog->tableLookupComplete(names, type.name))
        report({DiagnosticCode::UnknownTable, type.origin,
                "table or view not found in REF CURSOR return row: " + type.name.back()});
    }
  std::map<ProceduralCursorId, std::vector<ProceduralSymbolId>> cursorRecords;
  std::vector<std::size_t> knownRefRows;
  std::set<ProceduralCursorId> neededCursors;
  for (const auto &symbol : out.ast.symbols) {
    auto cursor = symbol.typeCursor;
    if (symbol.oracleCursorRowType) {
      cursor = oracleRefShape(symbol.oracleCursorRowType).resultCursor;
      if (!cursor) {
        out.records[symbol.id] = refRowShape(symbol.oracleCursorRowType);
        knownRefRows.push_back(symbol.id);
      }
    }
    if (!cursor) continue;
    cursorRecords[cursor].push_back(symbol.id);
    if (completionAt && routineSymbolVisible(symbol, *completionAt)) {
      const auto &block = out.ast.scopes[symbol.scope].origin;
      if (*completionAt >= block.begin && (block.end <= block.begin || *completionAt <= block.end))
        neededCursors.insert(cursor);
    }
  }
  // SQL describes cursor rows during node lowering. Record and collection
  // declarations may depend on that row directly, or through earlier anchors.
  // Index those dependencies once and refresh only declarations that use it.
  const auto firstRecord = out.ast.symbols.size();
  const auto firstCollection = firstRecord + out.ast.oracleRecordTypes.size();
  const auto bindings = firstCollection + out.ast.oracleCollectionTypes.size();
  std::vector<std::vector<std::size_t>> anchorUsers;
  std::vector<bool> scheduled;
  std::map<ProceduralCursorId, std::vector<std::size_t>> cursorTypeUsers;
  if (out.ast.dialect == Dialect::Oracle && (out.ast.cursors.size() > 1 || !knownRefRows.empty())) {
    if (!charge(bindings * (sizeof(std::vector<std::size_t>) + sizeof(std::size_t) + 1), out.ast.origin)) return;
    anchorUsers.resize(bindings);
    scheduled.resize(bindings);
    const auto dependsOn = [&](std::size_t owner, std::size_t source) {
      if (source && charge(sizeof(source), out.ast.origin))
        anchorUsers[source].push_back(owner);
    };
    const auto dependsOnCursor = [&](std::size_t owner, ProceduralCursorId cursor, SourceRange origin) {
      if (!cursor || !charge(sizeof(owner), origin)) return;
      cursorTypeUsers[cursor].push_back(owner);
      if (completionAt) neededCursors.insert(cursor);
    };
    for (const auto &symbol : out.ast.symbols) {
      dependsOn(symbol.id, symbol.typeSource);
      if (symbol.oracleRecordType) dependsOn(symbol.id, firstRecord + symbol.oracleRecordType);
      if (symbol.oracleCursorRowType) {
        const auto &result = oracleRefShape(symbol.oracleCursorRowType);
        if (result.resultRecord) dependsOn(symbol.id, firstRecord + result.resultRecord);
        if (!result.resultCursor) dependsOn(symbol.id, result.resultSymbol);
      }
    }
    for (OracleRecordTypeId id = 1; id < out.ast.oracleRecordTypes.size(); ++id) {
      for (const auto &field : out.ast.oracleRecordTypes[id].fields) {
        dependsOn(firstRecord + id, field.typeSource);
        if (field.recordType) dependsOn(firstRecord + id, firstRecord + field.recordType);
        dependsOnCursor(firstRecord + id, field.typeCursor, field.origin);
      }
    }
    for (OracleCollectionTypeId id = 1; id < out.ast.oracleCollectionTypes.size(); ++id) {
      const auto &collection = out.ast.oracleCollectionTypes[id];
      dependsOn(firstCollection + id, collection.elementSource);
      dependsOn(firstCollection + id, collection.indexSource);
      if (collection.elementRecord) dependsOn(firstCollection + id, firstRecord + collection.elementRecord);
      dependsOnCursor(firstCollection + id, collection.elementCursor, collection.element.origin);
      if (collection.element.anchor == TypeAnchor::RowType && collection.elementSource) {
        const auto rowType = out.ast.symbols[collection.elementSource].oracleRefCursorType;
        if (!rowType) continue;
        const auto &result = oracleRefShape(rowType);
        dependsOnCursor(firstCollection + id, result.resultCursor, collection.element.origin);
        if (result.resultRecord) dependsOn(firstCollection + id, firstRecord + result.resultRecord);
        if (!result.resultCursor) dependsOn(firstCollection + id, result.resultSymbol);
      }
    }
  }
  const auto anchorOrigin = [&](std::size_t id) {
    if (id < firstRecord) return out.ast.symbols[id].origin;
    if (id < firstCollection) return out.ast.oracleRecordTypes[id - firstRecord].origin;
    return out.ast.oracleCollectionTypes[id - firstCollection].origin;
  };
  const auto refreshAnchors = [&](const std::vector<std::size_t> &roots,
                                  const std::vector<ProceduralSymbolId> &rows) {
    if (anchorUsers.empty()) return;
    std::vector<std::size_t> pending;
    const auto enqueue = [&](std::size_t id) {
      if (!scheduled[id]) {
        scheduled[id] = true;
        pending.push_back(id);
      }
    };
    for (auto id : roots) enqueue(id);
    for (auto id : rows) enqueue(id);
    for (std::size_t i = 0; i < pending.size(); ++i) {
      if ((i & 127u) == 0 && opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      for (auto user : anchorUsers[pending[i]]) enqueue(user);
    }
    std::sort(pending.begin(), pending.end(), [&](auto a, auto b) {
      return std::make_pair(anchorOrigin(a).begin, a) < std::make_pair(anchorOrigin(b).begin, b);
    });
    for (auto id : pending) {
      scheduled[id] = false;
      if (id >= firstCollection) {
        bindCollection(static_cast<OracleCollectionTypeId>(id - firstCollection));
      } else if (id >= firstRecord) {
        const auto record = static_cast<OracleRecordTypeId>(id - firstRecord);
        oracleRecordShapes[record].reset();
        recordShape(recordShape, record);
      } else {
        auto &symbol = out.ast.symbols[id];
        if (symbol.oracleCursorRowType) {
          if (!oracleRefShape(symbol.oracleCursorRowType).resultCursor)
            out.records[symbol.id] = refRowShape(symbol.oracleCursorRowType);
        } else if (!symbol.typeCursor) {
          bindType(symbol);
        }
      }
    }
  };
  if (!knownRefRows.empty()) refreshAnchors(knownRefRows, {});
  bool completingAssociativeCursor = false;
  if (completionAt && (out.ast.dialect == Dialect::Oracle || out.ast.dialect == Dialect::PostgreSQL)) {
    for (const auto &node : out.ast.nodes) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      if (node.cursor && node.cursor->cursor && activeLoop(node, *completionAt))
        neededCursors.insert(node.cursor->cursor);
      if (oracleIteratorCursorSupport && node.expression.begin <= *completionAt && *completionAt < node.expression.end)
        completingAssociativeCursor |= containsOracleIteratorClause(
            std::string_view(source).substr(node.expression.begin, node.expression.end - node.expression.begin));
    }
    if (completingAssociativeCursor)
      for (const auto &cursor : out.ast.cursors) {
        if (!cursor.id || cursor.origin.end > *completionAt) continue;
        const auto &scope = out.ast.scopes.at(cursor.scope).origin;
        if (*completionAt >= scope.begin && (scope.end <= scope.begin || *completionAt <= scope.end))
          neededCursors.insert(cursor.id);
      }
  }
  std::vector<std::pair<std::size_t, std::shared_ptr<const NameResolutionContext::LocalTables>>> tableScopes;
  if (out.ast.dialect == Dialect::SQLServer) {
    names.dialect = Dialect::SQLServer;
    if (!out.ast.anonymousBlock) {
      names.sqlServerTables.reset();
      names.sqlServerTablesComplete = true;
      names.sqlServerScalars.reset();
      // The routine's own binder handles undeclared variables.
      names.sqlServerScalarsComplete = false;
    }
    names.sqlServerScalarCaseSensitive = opts.sqlServerCaseSensitiveIdentifiers;

    auto locals = names;
    const auto tableBinding = [&](ProceduralSymbol &symbol, bool parameter) {
      if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
      const auto &syntax = symbol.type;
      if (!symbol.sqlServerReadOnly &&
          resolveDeclaredType(syntax, Dialect::SQLServer).type.family != TypeFamily::Unknown) return;
      const auto declaration = catalog ? catalog->findSqlServerType(names, syntax.name) : std::nullopt;
      const auto declaredType = declaration ? declaration->sqlServerTableType : nullptr;
      if (parameter && !completionAt) {
        if (declaration && symbol.sqlServerReadOnly && !declaredType)
          report({DiagnosticCode::InvalidQueryShape, syntax.origin, "READONLY requires a SQL Server table type"});
        if (declaredType && !symbol.sqlServerReadOnly)
          report({DiagnosticCode::InvalidQueryShape, syntax.origin, "a table-valued parameter requires READONLY"});
      }
      if (!declaredType && !symbol.sqlServerReadOnly) return;
      if (!parameter && !completionAt && symbol.initializer.end > symbol.initializer.begin)
        report({DiagnosticCode::InvalidQueryShape, symbol.initializer, "a table variable cannot have a scalar initializer"});
      symbol.sqlServerTableVariable = true;
      symbol.sqlServerDeclaredTableType = declaredType;
      auto &modelSymbol = out.model.syntax.symbols[symbol.id];
      modelSymbol.sqlServerTableVariable = true;
      modelSymbol.sqlServerDeclaredTableType = declaredType;
      std::shared_ptr<const TableDefinition> definition = declaredType;
      if (!definition) {
        auto unknown = std::make_shared<TableDefinition>();
        unknown->complete = unknown->arityKnown = false;
        definition = std::move(unknown);
      }
      if (auto issue = declareSqlServerLocalTable(locals,
          {std::move(definition), symbol.origin, declaredType, parameter, "@" + symbol.name}))
        if (!completionAt) report(std::move(*issue));
    };
    for (const auto id : out.ast.parameters)
      tableBinding(out.ast.symbols.at(id), true);
    if (locals.sqlServerTables) tableScopes.emplace_back(0, locals.sqlServerTables);
    std::vector<const ProceduralAstNode *> declarations;
    for (const auto &node : out.ast.nodes)
      if ((node.kind == ProceduralKind::SqlServerTableDeclaration || node.kind == ProceduralKind::Declare) &&
          (!completionAt || node.origin.end <= *completionAt))
        declarations.push_back(&node);
    std::sort(declarations.begin(), declarations.end(),
        [](const auto *a, const auto *b) { return a->origin.begin < b->origin.begin; });
    for (const auto *node : declarations) {
      const auto prior = locals.sqlServerTables;
      if (node->kind == ProceduralKind::Declare) {
        tableBinding(out.ast.symbols.at(node->target), false);
      } else {
        const auto range = node->expression;
        if (!charge(range.end - range.begin, range)) return;
        const auto table = compile(Dialect::SQLServer, source.substr(range.begin, range.end - range.begin), opts);
        if (table->ok() && !table->model.roots.empty())
          if (auto issue = declareSqlServerLocalTable(locals, table->model.front()))
            if (!completionAt) {
              issue->range = range;
              report(std::move(*issue));
            }
      }
      if (prior != locals.sqlServerTables) tableScopes.emplace_back(node->origin.end, locals.sqlServerTables);
    }
    out.sqlServerLocalTables = locals.sqlServerTables;
  }
  std::map<ProceduralCursorId, std::size_t> cursorWidths;
  const auto oracleRefWidth = [&](ProceduralSymbolId symbol) -> std::optional<std::size_t> {
    if (!symbol) return {};
    const auto id = out.ast.symbols[symbol].oracleRefCursorType;
    if (!id) return {};
    const auto &shape = oracleRefShape(id);
    if (shape.resultCursor) {
      const auto found = cursorWidths.find(shape.resultCursor);
      if (found != cursorWidths.end()) return found->second;
    } else if (const auto record = refRowShape(id); record && record->complete) {
      return record->columns.size();
    }
    return {};
  };
  std::map<ProceduralCursorId, std::shared_ptr<const std::vector<RoutineFormalParameter>>> iteratorCursorFormals;
  const auto oracleIteratorCursorContext = [&](ProceduralScopeId scope, std::size_t offset) {
    auto bindings = std::make_shared<std::vector<OracleIteratorCursorBinding>>();
    std::set<std::string> namesSeen, labelsSeen;
    for (; scope; scope = out.ast.scopes.at(scope).parent) {
      const auto &block = out.ast.scopes.at(scope);
      const bool qualified = !block.label.empty() && labelsSeen.insert(block.label).second;
      const auto add = [&](const std::string &name, OracleIteratorCursorBinding binding) {
        if (!charge(sizeof(binding) + name.size() + block.label.size(), block.origin)) throw CompilationAborted{};
        if (qualified) {
          binding.name = {block.label, name};
          bindings->push_back(binding);
        }
        if (namesSeen.insert(name).second) {
          binding.name = {name};
          bindings->push_back(std::move(binding));
        }
      };
      for (const auto id : block.cursors) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto &cursor = out.ast.cursors.at(id);
        if (cursor.origin.end > offset) continue;
        auto &formals = iteratorCursorFormals[id];
        if (!formals) {
          auto list = std::make_shared<std::vector<RoutineFormalParameter>>();
          for (const auto &parameter : cursor.parameters) {
            const auto &symbol = out.ast.symbols.at(parameter.symbol);
            list->push_back({symbol.name, parameter.initializer != 0});
          }
          formals = std::move(list);
        }
        const auto row = cursorOutputs.find(id);
        add(cursor.name, {{}, id, 0, false, row == cursorOutputs.end() ? nullptr : row->second, formals});
      }
      for (const auto id : block.symbols) {
        if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
        const auto &symbol = out.ast.symbols.at(id);
        if (!routineSymbolVisible(symbol, offset)) continue;
        if (!oracleRefcursor(symbol)) {
          namesSeen.insert(symbol.name);
          continue;
        }
        const auto type = symbol.oracleRefCursorType;
        bool weak = true;
        OracleRecordTypeId recordType = 0;
        std::shared_ptr<const TableDefinition> row;
        if (type) {
          const auto &shape = oracleRefShape(type);
          weak = !shape.result;
          recordType = shape.resultRecord;
          row = refRowShape(type);
          if (shape.resultCursor) {
            const auto result = cursorOutputs.find(shape.resultCursor);
            if (result != cursorOutputs.end()) row = result->second;
          }
        }
        add(symbol.name, {{}, 0, id, weak, std::move(row), {}, recordType});
      }
    }
    return bindings;
  };
  std::set<ProceduralCursorId> forUpdate;
  const auto checkCursorFields = [&](const TableDefinition &output, SourceRange origin) {
    if (completionAt || out.ast.dialect != Dialect::Oracle) return;
    std::set<std::string> names;
    for (const auto &column : output.columns)
      if (!column.name.empty() && !names.insert(column.name).second)
        report({DiagnosticCode::DuplicateAlias, origin,
                "cursor SELECT requires distinct field names: " + column.name});
  };
  const auto bindOracleCursorIterand = [&](const ProceduralAstNode &node,
                                            const std::shared_ptr<const TableDefinition> &output) {
    if (!output || !node.target) return true;
    const bool explicitType = node.oracleCursorIteration->explicitIterandType;
    const auto target = proceduralRecordType(out, node.loopBodyScope, node.target);
    if (target && !completionAt) {
      if (target->arityKnown && output->arityKnown && target->columns.size() != output->columns.size())
        report({DiagnosticCode::InvalidQueryShape, node.origin,
                "cursor row width does not match the Oracle iterand record"});
      else for (std::size_t i = 0; i < std::min(target->columns.size(), output->columns.size()); ++i) {
        const auto &expected = target->columns[i];
        const auto &actual = output->columns[i];
        if (!explicitType && !expected.name.empty() && !actual.name.empty() && expected.name != actual.name) {
          report({DiagnosticCode::InvalidQueryShape, node.origin,
                  "implicit Oracle iterand field names must match across cursor sources"});
          break;
        }
        if (actual.type != ValueType::Unknown && actual.type != ValueType::Null &&
            expected.type != ValueType::Unknown && expected.type != ValueType::Null && actual.type != expected.type &&
            !(oracleIterationNumeric(actual.type) && oracleIterationNumeric(expected.type))) {
          report({DiagnosticCode::InvalidQueryShape, node.origin,
                  "cursor column type is incompatible with the Oracle iterand record"});
          break;
        }
      }
    }
    if (!target && !explicitType) {
      checkCursorFields(*output, node.origin);
      auto bytes = sizeof(TableDefinition) + output->columns.size() * sizeof(ColumnDefinition);
      for (const auto &column : output->columns) bytes += column.name.size();
      if (!charge(bytes, node.origin)) return false;
      out.queryLoopRecords.emplace(node.loopBodyScope, std::make_pair(node.target, output));
    }
    return true;
  };
  const auto dynamicIteratorDiagnostic = [&](DiagnosticCode code, SourceRange span, std::string message) {
    if (!completionAt && out.runtimeDiagnostics.size() < opts.limits.diagnostics)
      out.runtimeDiagnostics.push_back({code, span, std::move(message)});
  };
  struct StableScope {
    std::size_t declarationsEnd = 0;
    ProceduralScopeId owner = 0;
    std::shared_ptr<const LocalBindingScope> bindings;
  };
  std::vector<StableScope> stableScopes;
  std::map<std::uint32_t, ProceduralSymbolId> cursorArgumentIterands;
  for (const auto &node : out.ast.nodes)
    if (node.oracleCursorIteration && node.cursor && node.target)
      for (const auto &argument : node.cursor->arguments)
        cursorArgumentIterands.emplace(argument.expression, node.target);
  const auto definesLoopRecord = [](const ProceduralAstNode &node) {
    return node.target && node.loopBodyScope && (node.kind == ProceduralKind::QueryForSource ||
                                                 node.kind == ProceduralKind::ArrayForSource);
  };
  // Cursor-derived and loop-derived shapes become available while lowering
  // statements. Declared records already have their final field definitions.
  if (!completionAt && cursorRecords.empty() && cursorTypeUsers.empty() && collectionSources.empty() &&
      std::none_of(out.ast.nodes.begin(), out.ast.nodes.end(), definesLoopRecord)) {
    if (!charge(out.ast.scopes.size() * sizeof(StableScope), out.ast.origin)) return;
    stableScopes.resize(out.ast.scopes.size());
    for (const auto &symbol : out.ast.symbols)
      if (symbol.kind == SymbolKind::Variable) {
        auto &end = stableScopes.at(symbol.scope).declarationsEnd;
        end = std::max(end, symbol.origin.end);
      }
    for (ProceduralScopeId scope = 1; scope < stableScopes.size(); ++scope) {
      const auto &block = out.ast.scopes[scope];
      auto &stable = stableScopes[scope];
      const auto &parent = stableScopes[block.parent];
      stable.declarationsEnd = std::max(stable.declarationsEnd, parent.declarationsEnd);
      stable.owner = block.symbols.empty() ? parent.owner : scope;
    }
  }
  for (const auto &node : out.ast.nodes) {
    const bool triggerCondition = node.kind == ProceduralKind::DamengTriggerCondition;
    const bool queryLoopSource = node.kind == ProceduralKind::QueryForSource;
    const bool arrayLoopSource = node.kind == ProceduralKind::ArrayForSource;
    const bool cursorQuery = node.kind == ProceduralKind::CursorDeclare;
    const bool cursorOpenQuery = node.kind == ProceduralKind::CursorOpen && node.cursor &&
        node.cursor->variable && !node.cursor->cursor &&
        !node.dynamicSqlArguments && !node.oracleDynamicSql;
    if (completionAt && (node.expression.begin > *completionAt || node.expression.end <= *completionAt) &&
        !activeLoop(node, *completionAt) && !(cursorQuery && node.cursor && neededCursors.count(node.cursor->cursor)))
      continue;
    if (out.ast.damengCalculate && !completionAt &&
        (node.kind == ProceduralKind::Sql || node.kind == ProceduralKind::ExecuteDynamic ||
         node.kind == ProceduralKind::ReturnQuery || queryLoopSource || node.cursor))
      report({DiagnosticCode::InvalidQueryShape, node.origin,
              "Dameng FOR CALCULATE functions cannot execute SQL statements or use cursors"});
    ProceduralModelNode lowered;
    lowered.syntax = node;
    bool selectIntoRecord = node.selectInto && node.selectInto->recordTarget;
    bool mariaDbRecordFieldWidth = false;
    std::shared_ptr<const TableDefinition> selectIntoRecordShape;
    if (!completionAt) {
      if (node.cursor && node.cursor->variable) {
        const auto variable = node.cursor->variable;
        const auto &type = symbolTypes.at(variable);
        if (out.ast.dialect == Dialect::PostgreSQL &&
            out.ast.symbols.at(variable).type.anchor != TypeAnchor::None && type &&
            (type->family != TypeFamily::Unknown ||
             (!type->opaqueName.empty() && type->opaqueName.back() != "refcursor")))
          report({DiagnosticCode::InvalidQueryShape, node.cursor->origin,
                  "the anchored cursor variable must have type refcursor"});
      }
      const auto checkField = [&](ProceduralSymbolId id, const std::string &name,
                                  const std::vector<std::string> &tail, SourceRange origin) {
        const auto record = proceduralRecordType(out, node.scope, id);
        if (!record) {
          if (out.ast.dialect == Dialect::PostgreSQL && id && !out.ast.symbols[id].record && symbolTypes[id] &&
              (symbolTypes[id]->family != TypeFamily::Unknown || symbolTypes[id]->arrayDimensions))
            report({DiagnosticCode::InvalidQueryShape, origin, "field assignment requires a composite variable"});
          return;
        }
        std::vector<std::string> path;
        path.reserve(1 + tail.size());
        path.push_back(name);
        path.insert(path.end(), tail.begin(), tail.end());
        if (findProceduralRecordField(record, path.begin(), path.end(), mariaDb || isMySqlTriggerRow(out.ast, id)).missing) {
          const auto &symbol = out.ast.symbols[id];
          report({DiagnosticCode::UnknownColumn, origin,
                  std::string(isPostgresTriggerRow(out.ast, symbol) || isMySqlTriggerRow(out.ast, id) ?
                                  "field not found in trigger row: "
                                                                  : "field not found in procedural record: ") + path.back()});
        }
      };
      if (node.targetField) checkField(node.target, *node.targetField, node.targetFieldPath, node.targetFieldOrigin);
      if (node.selectInto) {
        const auto &assignment = *node.selectInto;
        if (out.ast.dialect == Dialect::PostgreSQL) {
          std::size_t field = 0;
          for (std::size_t i = 0; i < assignment.targets.size(); ++i) {
            const auto id = assignment.targets[i];
            if (field < assignment.fields.size() && assignment.fields[field].target == i) ++field;
            else if (id && out.ast.symbols[id].record) {
              if (assignment.targets.size() == 1) selectIntoRecord = true;
              else report({DiagnosticCode::InvalidQueryShape, assignment.origin,
                           "a record must be the sole SELECT INTO target"});
            }
          }
        }
        if (selectIntoRecord)
          selectIntoRecordShape = proceduralRecordType(out, node.scope, assignment.targets.front());
        for (const auto &field : assignment.fields) {
          const auto id = assignment.targets[field.target];
          if (mariaDb && id && mariaDbVersion == std::pair{11, 4} && mariaDbAnchoredRows[id])
            report({DiagnosticCode::InvalidQueryShape, field.origin,
                    "MariaDB 11.4 cannot use an anchored row field as a SELECT INTO destination"});
          const auto record = proceduralRecordType(out, node.scope, id);
          if (mariaDb && mariaDbVersion == std::pair{13, 0} && assignment.targets.size() == 1) {
            mariaDbRecordFieldWidth = true;
            selectIntoRecordShape = record;
          }
          if (!record) continue;
          const auto resolved = findProceduralRecordField(record, field.path.begin(), field.path.end(), mariaDb);
          if (resolved.missing)
            report({DiagnosticCode::UnknownColumn, field.origin,
                    "field not found in procedural record: " + field.path.back()});
          if (resolved.record && out.ast.dialect == Dialect::Oracle) {
            if (assignment.targets.size() == 1) {
              selectIntoRecord = true;
              selectIntoRecordShape = resolved.nested;
            } else {
              report({DiagnosticCode::InvalidQueryShape, field.origin,
                      "a record field used as a row must be the sole SELECT INTO target"});
            }
          }
        }
      }
      const auto checkTarget = [&](const ProceduralWriteTarget &target) {
        if (target.field) checkField(target.symbol, *target.field, target.fieldPath, target.fieldOrigin);
      };
      if (node.kind == ProceduralKind::CursorFetch && node.cursor) {
        const auto count = cursorWidths.find(node.cursor->cursor);
        const auto expected = count != cursorWidths.end() ? std::optional<std::size_t>{count->second}
                                                          : oracleRefWidth(node.cursor->variable);
        if (const auto &fetch = node.cursor->oracleBulkFetch) {
          checkOracleOutput(node.scope, "FETCH BULK COLLECT INTO", true, fetch->targets.size(), expected,
              [&](std::size_t position) -> OracleOutputBinding {
                const auto &destination = out.model.nodes.at(fetch->targets[position]);
                if (destination.code.roots.empty() || destination.code.front().projections.size() != 1) return {};
                const auto &query = destination.code.front();
                const auto &value = query.expressions.at(query.projections.front().expression);
                return {&value, &destination.code.types.get(value.sqlType), value.origin};
              });
          if (fetch->limit) {
            const auto &limit = out.model.nodes.at(fetch->limit);
            if (!limit.code.roots.empty()) {
              const auto &query = limit.code.front();
              bool numeric = limit.code.roots.size() == 1 && limit.code.queries.size() == 1 &&
                  query.projections.size() == 1 &&
                  (query.projections.front().alias.empty() || query.projections.front().implicitAlias);
              if (numeric) {
                const auto &value = query.expressions.at(query.projections.front().expression);
                const auto &type = limit.code.types.get(value.sqlType);
                numeric = !type.arrayDimensions && (type.family == TypeFamily::Unknown ||
                    type.family == TypeFamily::Integer || type.family == TypeFamily::Numeric || type.family == TypeFamily::Decimal ||
                    type.family == TypeFamily::Floating);
                if (value.localSymbol && !value.extraOrEmpty().localRecordMember && !value.oracleOrEmpty().collectionSubscript &&
                    value.kind != ExprKind::OracleRecordField) {
                  const auto &symbol = out.ast.symbols.at(value.localSymbol);
                  if (symbol.record || collectionBinding(symbol)) numeric = false;
                }
              }
              if (!numeric)
                report({DiagnosticCode::InvalidQueryShape, limit.syntax.origin, "FETCH LIMIT requires a numeric expression"});
            }
          }
        } else if (!node.cursor->destinations.empty()) {
          const auto &destinations = node.cursor->destinations;
          for (const auto &target : destinations) checkTarget(target);
          std::optional<std::size_t> width = destinations.size();
          const auto &destination = destinations.front();
          if (destinations.size() == 1 && destination.symbol && !destination.field &&
              out.ast.symbols[destination.symbol].record) {
            const auto record = proceduralRecordType(out, node.scope, destination.symbol);
            width = record && record->complete ? std::optional<std::size_t>{record->columns.size()}
                                               : std::nullopt;
          }
          if (width && expected && *width != *expected)
            report({DiagnosticCode::InvalidQueryShape, node.origin,
                    "FETCH INTO target count does not match the cursor SELECT"});
        }
      }
      if (node.postgresDynamicInto)
        for (const auto &target : node.postgresDynamicInto->targets) checkTarget(target);
      if (node.arrayFor)
        for (const auto &target : node.arrayFor->targets) checkTarget(target);
      if (node.firebirdForSelect)
        for (const auto &target : node.firebirdForSelect->targets) checkTarget(target);
      if (node.firebirdReturningInto)
        for (const auto &target : node.firebirdReturningInto->targets) checkTarget(target);
      if (node.firebirdDynamicSql)
        for (const auto &target : node.firebirdDynamicSql->targets) checkTarget(target);
      if (node.oracleDynamicSql) {
        using Destination = OracleDynamicDestination;
        const auto destination = node.oracleDynamicSql->destination;
        for (const auto &target : node.oracleDynamicSql->targets) checkTarget(target);
        if (destination == Destination::SelectBulk || destination == Destination::ReturningBulk)
          for (const auto &target : node.oracleDynamicSql->targets) checkBulkTarget(node.scope, target);
        for (const auto &binding : node.oracleDynamicSql->binds)
          if (const auto *destination = std::get_if<ProceduralWriteTarget>(&binding.value))
            checkTarget(*destination);
      }
    }
    if (queryLoopSource && node.cursor && node.oracleCursorIteration && node.cursor->variable) {
      const auto type = out.ast.symbols.at(node.cursor->variable).oracleRefCursorType;
      if (type) {
        auto output = refRowShape(type);
        if (const auto cursor = oracleRefShape(type).resultCursor) {
          const auto found = cursorOutputs.find(cursor);
          if (found != cursorOutputs.end()) output = found->second;
        }
        if (!bindOracleCursorIterand(node, output)) return;
      }
    } else if (queryLoopSource && node.cursor && node.target) {
      const auto found = cursorOutputs.find(node.cursor->cursor);
      const auto &body = out.ast.scopes.at(node.loopBodyScope).origin;
      const auto &writes = recordWrites.at(node.target);
      const auto next = std::lower_bound(writes.begin(), writes.end(), body.begin);
      const auto end = body.end > body.begin ? body.end : source.size();
      if (found != cursorOutputs.end() && node.oracleCursorIteration) {
        if (!bindOracleCursorIterand(node, found->second)) return;
      } else if (found != cursorOutputs.end() &&
          (out.ast.dialect == Dialect::Oracle || next == writes.end() || *next >= end))
        out.queryLoopRecords.emplace(node.loopBodyScope, std::make_pair(node.target, found->second));
    }
    if (node.expression.end > node.expression.begin) {
      const bool returnQuery = node.kind == ProceduralKind::ReturnQuery && !node.dynamicSqlArguments;
      const bool oracleDynamicLoop = queryLoopSource && node.oracleCursorIteration && node.oracleDynamicSql;
      const bool dynamicLoop = queryLoopSource && (node.dynamicSqlArguments || node.firebirdDynamicSql || oracleDynamicLoop);
      const bool scalar = node.kind != ProceduralKind::Sql && node.kind != ProceduralKind::SqlServerTableDeclaration &&
                          !cursorQuery && !cursorOpenQuery && !returnQuery &&
                          (!queryLoopSource || dynamicLoop);
      const bool postgresScalar = scalar && !postgresSql && out.ast.dialect == Dialect::PostgreSQL;
      // Keep predicates out of SELECT assignment syntax, and require a
      // single expression (no SELECT aliases or clauses) for messages and status.
      const bool sqlServerScalar = out.ast.dialect == Dialect::SQLServer &&
          (node.kind == ProceduralKind::If || node.kind == ProceduralKind::While ||
           node.kind == ProceduralKind::TsqlPrint || (node.kind == ProceduralKind::Return && !out.ast.function));
      // Explicit DMSQL CALL shares the surrounding procedural scope but
      // already contains its own keyword and optional argument list.
      const bool synthesizeCall = node.oracleProcedureInvocation &&
          *node.oracleProcedureInvocation != OracleProcedureInvocation::ExplicitCall;
      const std::string prefix = synthesizeCall ? "CALL " : sqlServerScalar ? "SELECT ("
                                 : scalar || node.discardRows ? "SELECT " : "";
      const std::string suffix = sqlServerScalar ? ")" :
                                    node.oracleProcedureInvocation == OracleProcedureInvocation::Bare ? "()"
                                  : scalar && out.ast.dialect == Dialect::Oracle && !dameng ? " FROM SYS.DUAL"
                                  : scalar && out.ast.firebirdModule ? " FROM RDB$DATABASE" : "";
      auto text = source.substr(node.expression.begin,
                                node.expression.end - node.expression.begin);
      if (node.selectInto || node.firebirdReturningInto) {
        // Keep the SQL compiler's offsets aligned with the original body.
        // The procedural clause is parsed and bound separately.
        const auto into = node.selectInto ? node.selectInto->origin : node.firebirdReturningInto->origin;
        for (auto offset = into.begin; offset < into.end; ++offset) {
          auto &ch = text.at(offset - node.expression.begin);
          if (ch != '\n' && ch != '\r') ch = ' ';
        }
      }
      if (!charge(sizeof(NameResolutionContext) +
                      names.routines.size() * sizeof(RoutineDefinition),
                  node.origin))
        return;
      for (const auto &routine : names.routines)
        if (!charge(routine.database.size() + routine.schema.size() +
                        routine.name.size(),
                    node.origin))
          return;
      NameResolutionContext context = names;
      if (!tableScopes.empty()) {
        const auto scope = std::upper_bound(tableScopes.begin(), tableScopes.end(), node.expression.begin,
            [](std::size_t position, const auto &entry) { return position < entry.first; });
        if (scope != tableScopes.begin()) context.sqlServerTables = std::prev(scope)->second;
      }
      context.clearLocalSymbols();
      context.dialect = out.ast.dialect;
      context.firebirdPsql = bool(out.ast.firebirdModule);
      context.firebirdDmlTrigger = firebirdTrigger && !firebirdTrigger->databaseEvent;
      context.oraclePlSql = out.ast.dialect == Dialect::Oracle && out.ast.extension == SqlExtension::None;
      context.edbSpl = out.ast.edbSpl;
      context.edbAutonomous = out.ast.scopes.at(node.scope).edbAutonomous;
      if (oracleIteratorCursorSupport && scalar && containsOracleIteratorClause(text))
        context.oracleIteratorCursors = oracleIteratorCursorContext(node.scope, node.expression.begin);
      context.oracleBulkSelect = context.oraclePlSql && node.kind == ProceduralKind::Sql;
      context.mySqlTriggerRows = mySqlTriggerRows;
      context.sqlServerTriggerTable = sqlServerTrigger ? triggerRows : nullptr;
      context.damengTrigger = damengTrigger ? triggerCondition ? DamengTriggerContext::Condition
                                                             : DamengTriggerContext::Body
                                           : DamengTriggerContext::None;
      context.environment = !scalar && !node.oracleProcedureInvocation ? SemanticEnvironment::Sql
                            : (triggerCondition || node.kind == ProceduralKind::RangePredicate || node.kind == ProceduralKind::If ||
                               node.kind == ProceduralKind::CaseWhen ||
                               node.kind == ProceduralKind::While ||
                               node.kind == ProceduralKind::Repeat ||
                               node.kind == ProceduralKind::Exit ||
                               node.kind == ProceduralKind::Continue)
                                ? SemanticEnvironment::ProceduralCondition
                                : SemanticEnvironment::ProceduralScalar;
      if (localSignatures.size() > 1 || recordSignatures.size() > 1 || collectionSignatures.size() > 1) {
        forEachOracleLocalCallable(out.ast, node.scope, node.expression.begin,
            [&](auto kind, auto id, bool unqualified) {
          if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
          auto signature = kind == OracleLocalCallable::Subprogram ? localSignatures.at(id) :
              kind == OracleLocalCallable::RecordConstructor ? recordSignatures.at(id) : collectionSignatures.at(id);
          if (kind == OracleLocalCallable::RecordConstructor)
            signature.oracleResultRecord = recordShape(recordShape, id);
          signature.proceduralUnqualified = unqualified;
          if (!charge(sizeof(RoutineDefinition) + signature.name.size() + signature.proceduralLabel.size(), node.origin))
            throw CompilationAborted{};
          context.routines.push_back(std::move(signature));
        });
      }
      if ((scalar || node.oracleProcedureInvocation) && !packageDeclarations.empty()) {
        // PL/SQL can directly call earlier private routines. A SQL query
        // embedded in the package still resolves stored SQL-visible symbols.
        for (const auto &[position, declaration] : packageDeclarations) {
          if (position > node.expression.begin) break;
          if (!charge(sizeof(RoutineDefinition) + declaration.name.size(), node.origin)) return;
          context.routines.push_back(declaration);
        }
      }
      const bool postgresPackage = out.ast.dialect == Dialect::PostgreSQL && out.ast.oraclePackageBody.has_value();
      if (postgresSql || postgresPackage)
        context.localPolicy = LocalNamePolicy::PreferColumns;
      else if (!scalar || postgresScalar)
        context.localPolicy = (out.ast.dialect == Dialect::Oracle || out.ast.firebirdModule)
                                  ? LocalNamePolicy::PreferColumns
                              : out.ast.dialect == Dialect::PostgreSQL
                                  ? postgresLocalPolicy
                                  : LocalNamePolicy::PreferLocals;
      // Initializers use declaration-time visibility. Cursor declarations
      // also keep their own spelling policy.
      auto *stable = !cursorQuery && !triggerCondition && !stableScopes.empty() &&
          node.expression.begin >= stableScopes[node.scope].declarationsEnd
              ? &stableScopes[stableScopes[node.scope].owner] : nullptr;
      if (stable && stable->bindings) {
        context.localScope = stable->bindings;
      } else {
        std::set<std::string> visible;
        std::set<std::pair<std::string,std::string>> visibleQualified;
        for (auto scope = node.scope; scope; scope = out.ast.scopes[scope].parent) {
          const auto &block = out.ast.scopes[scope];
          for (auto id : block.symbols) {
            if ((++scopeVisits & 127u) == 0 && opts.shouldStop &&
                opts.shouldStop())
              throw CompilationAborted{};
            const auto &symbol = out.ast.symbols[id];
            const auto &label = routineSymbolLabel(out.ast, symbol);
            if (isMySqlTriggerRow(out.ast, id) || !sqlRoutineSymbolVisible(out.ast, symbol) ||
                !routineSymbolVisible(symbol, node.expression.begin))
              continue;
            auto spelling = out.ast.dialect == Dialect::SQLServer
                                ? "@" + symbol.name
                                : symbol.name;
            if (!charge(sizeof(ExternalSymbol) * 2 + sizeof(std::string) * 3 +
                            spelling.size() + symbol.name.size() +
                            label.size(),
                        node.origin))
              return;
            const auto &typed = symbolTypes[id];
            if (!typed) return;
            const auto valueType = valueCategory(*typed);
            const bool record = symbol.record;
            const auto recordDefinition = record ? proceduralRecordType(out, node.scope, id) : nullptr;
            const auto collection = collectionBinding(symbol);
            const bool writable = routineSymbolWritable({out.ast.dialect, out.ast.extension}, symbol);
            if (!spelling.empty() && visible.insert(spelling).second)
              context.locals.push_back({{spelling}, id, valueType, typed, record, recordDefinition,
                                        postgresPackage || (cursorQuery && symbol.kind == SymbolKind::CursorParameter),
                                        writable, collection});
            if (triggerCondition && damengRow(id) && (spelling == ":OLD" || spelling == ":NEW"))
              context.locals.push_back({{spelling.substr(1)}, id, valueType, typed, record, recordDefinition});
            if (!symbol.name.empty() && !label.empty() && visibleQualified.emplace(label, symbol.name).second)
              context.locals.push_back({{label, symbol.name}, id, valueType, typed, record, recordDefinition,
                                        false, writable, collection});
            if (const auto position = positional.find(id); position != positional.end()) {
              if (!charge(sizeof(ExternalSymbol) + sizeof(std::string) + position->second.size(), node.origin))
                return;
              context.locals.push_back({{position->second}, id, valueType, typed, record, recordDefinition});
            }
          }
        }
        if (stable) {
          constexpr auto indexBytesPerSymbol = sizeof(ExternalSymbol) + sizeof(std::vector<std::string>) +
              sizeof(std::uint32_t) + sizeof(const SqlType *) + 6 * sizeof(void *);
          if (!charge(sizeof(LocalBindingScope) + context.locals.size() * indexBytesPerSymbol, node.origin)) return;
          for (const auto &local : context.locals) {
            const auto copies = local.record ? 2u : 1u;
            if (local.record && !charge(sizeof(std::vector<std::string>) + sizeof(std::size_t) +
                                           3 * sizeof(void *), node.origin)) return;
            for (const auto &part : local.name)
              if (!charge(copies * (sizeof(part) + part.size()), node.origin)) return;
          }
          stable->bindings = std::make_shared<const LocalBindingScope>(std::move(context.locals),
              DialectProfile{out.ast.dialect, opts.extension}, [&] {
                if (opts.shouldStop && opts.shouldStop()) throw CompilationAborted{};
              });
          context.localScope = stable->bindings;
        }
      }
      // The routine parser removes delimiters from embedded SQL. Restore
      // only real terminators: adding one before PRINT/END would silently
      // accept MERGE without its mandatory semicolon.
      if (!scalar && out.ast.dialect == Dialect::SQLServer &&
          (completionAt || (node.origin.end > node.expression.end && node.origin.end <= source.size() &&
                            source[node.origin.end - 1] == ';')))
        text += ';';
      const bool schedule = node.kind == ProceduralKind::EventScheduleExpression;
      if (schedule) context.routines.clear();
      const auto *queryCatalog = schedule ? nullptr : catalog;
      auto queryOptions = opts;
      if (sqlServerLeafResults)
        queryOptions.sqlServerResultAnalysis = node.kind == ProceduralKind::Sql
            ? SqlServerResultAnalysis::Batch : SqlServerResultAnalysis::None;
      const bool checkRecordWidth = (out.ast.dialect == Dialect::Oracle || mariaDb) &&
          selectIntoRecordShape && selectIntoRecordShape->complete;
      queryOptions.describeSelectArity = cursorQuery || cursorOpenQuery || checkRecordWidth || node.oracleBulkSelect ||
          (node.firebirdForSelect && !node.firebirdForSelect->targets.empty()) || (postgresScalar && !completionAt);
      queryOptions.describeQueryOutput = (out.ast.sqlServerInlineTable && returnQuery) ||
          (queryLoopSource && !dynamicLoop) || cursorOpenQuery ||
          (cursorQuery && (out.ast.dialect == Dialect::Oracle || out.ast.dialect == Dialect::PostgreSQL || out.ast.firebirdModule ||
                           (mariaDb && node.cursor && cursorRecords.count(node.cursor->cursor))));
      std::unique_ptr<Compilation> c;
      if (probe && node.expression.begin <= probe->offset && probe->offset < node.expression.end) {
        if (completion && completion->missingParentheses &&
            completion->openExpression.begin == node.expression.begin &&
            completion->openExpression.end == node.expression.end)
          text.append(completion->missingParentheses, ')');
        NameCompletionProbe expressionProbe{prefix.size() + probe->offset - node.expression.begin};
        c = compileWithNameCompletion(out.ast.dialect, prefix + text + suffix, queryOptions,
                                      queryCatalog, context, expressionProbe);
        if (expressionProbe.kind != NameCompletionKind::None || expressionProbe.expression ||
            expressionProbe.callArgument || expressionProbe.sqlServerExecValue ||
            expressionProbe.sqlServerJsonReturnType || expressionProbe.sqlServerJsonKeywords ||
            expressionProbe.mySqlJsonArgument != MySqlJsonArgument::Value ||
            expressionProbe.mySqlJsonValue != MySqlJsonValueCompletion::None ||
            expressionProbe.sqlServerJsonSearchMode || expressionProbe.sqlServerJsonPath ||
            expressionProbe.oracleTransactionOptions || expressionProbe.oracleTransactionName ||
            expressionProbe.sqlServerDynamicLiteral || expressionProbe.oracleOutputDestination ||
            expressionProbe.oracleCursorForAttribute ||
            !expressionProbe.oracleBulkAttributeMembers.empty() ||
            !expressionProbe.postgresIndexChoices.empty() ||
            expressionProbe.cursorName || expressionProbe.collationName || expressionProbe.collationSuffix ||
            expressionProbe.sqlServerCursorUpdateColumns ||
            expressionProbe.sqlServerTableVariable || expressionProbe.sqlServerOutputIntoColumn ||
            expressionProbe.sqlServerCursorDestination || expressionProbe.postgresReindexTarget ||
            expressionProbe.sqlServerStaticMethod || expressionProbe.sqlServerMethodReceiver ||
            expressionProbe.sqlServerXmlWriteMethod || expressionProbe.sqlServerTriggerColumn ||
            !expressionProbe.keywords.empty() || !expressionProbe.expressionKeywords.empty() ||
            !expressionProbe.sqlServerExecKeywords.empty() || !expressionProbe.oracleIteratorLocals.empty() ||
            expressionProbe.sqlServerLocalIndexColumns || expressionProbe.oracleIteratorRecord || expressionProbe.oracleIteratorCursors ||
            !expressionProbe.oracleIteratorCursorParameters.empty()) {
          if (auto &receiver = expressionProbe.sqlServerMethodReceiver) {
            receiver->begin = node.expression.begin + (receiver->begin - prefix.size());
            receiver->end = node.expression.begin + (receiver->end - prefix.size());
          }
          expressionProbe.offset = probe->offset;
          *probe = std::move(expressionProbe);
        }
      } else {
        c = compile(out.ast.dialect, prefix + text + suffix, queryOptions, queryCatalog, context);
      }
      if (sqlServerLeafResults && c->ok() && c->sqlServerBatch)
        sqlServerLeafResults->at(&node - out.ast.nodes.data()) = c->sqlServerBatch;
      if (out.ast.dialect == Dialect::SQLServer && c->syntaxValid && !completionAt && !sqlServerLeafResults) {
        const auto available = node.expression.end - node.expression.begin;
        for (const auto range : c->identifierRanges) {
          if (range.begin < prefix.size() || range.end > prefix.size() + available) continue;
          if (!charge(sizeof(SourceRange), node.origin)) return;
          out.sqlServerIdentifiers.push_back({node.expression.begin + range.begin - prefix.size(),
                                               node.expression.begin + range.end - prefix.size()});
        }
      }
      if (out.ast.dialect == Dialect::Oracle && !completionAt && c->ok() &&
          (node.kind == ProceduralKind::Declare || node.kind == ProceduralKind::Assign ||
           node.kind == ProceduralKind::OracleRecordFieldDefault) && c->model.roots.size() == 1) {
        const auto &query = c->model.front();
        if (query.projections.size() == 1 &&
            query.expressions.at(query.projections.front().expression).kind == ExprKind::Null) {
          bool notNull = nonNullFieldDefaults.count(&node - out.ast.nodes.data()) != 0;
          if (node.target && node.targetField && !node.oracleAssignmentTarget) {
            auto path = node.targetFieldPath;
            path.insert(path.begin(), *node.targetField);
            const auto row = proceduralRecordType(out, node.scope, node.target);
            const auto field = findProceduralRecordField(row, path.begin(), path.end());
            notNull = field.column && field.column->nonNullKnown;
          } else if (node.target && !node.oracleAssignmentTarget && !node.oracleCollectionIndex) {
            const auto &type = symbolTypes.at(node.target);
            notNull = type && type->nullability == Nullability::NotNull;
          }
          if (notNull)
            report({DiagnosticCode::InvalidQueryShape, node.expression, "NULL cannot be assigned to a NOT NULL declaration"});
        }
      }
      if (out.ast.dialect == Dialect::PostgreSQL && c->ok()) {
        for (const auto id : c->model.roots) {
          const auto &statement = c->model.queries.at(id - 1);
          if (statement.postgresWalWait)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "WAIT FOR LSN must run as a top-level PostgreSQL command"});
          if (statement.postgresRuntimeSetting && statement.postgresRuntimeSetting->system)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "ALTER SYSTEM cannot run inside a PostgreSQL routine"});
          if (statement.postgresReindex && statement.transactionEffect == TransactionEffect::ForbiddenInTransaction)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "this REINDEX form cannot run inside a PostgreSQL routine"});
          if (statement.postgresRepack && statement.transactionEffect == TransactionEffect::ForbiddenInTransaction)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "this REPACK form cannot run inside a PostgreSQL routine"});
        }
      }
      if (!c->ok() && (!completionAt || !c->syntaxValid || c->model.empty())) {
        for (auto d : c->diagnostics) {
          if (scalar && d.code == DiagnosticCode::UnknownColumn &&
              !c->model.roots.empty()) {
            const auto &root = c->model.queries.at(c->model.roots.front() - 1);
            const bool scalarScope =
                root.tables.empty() ||
                (out.ast.dialect == Dialect::Oracle &&
                 root.tables.size() == 1 && !root.tables[0].name.empty() &&
                 asciiUpper(root.tables[0].name.back()) == "DUAL");
            if (scalarScope)
              for (const auto &e : root.expressions)
                if (e.kind == ExprKind::Name && !e.extraOrEmpty().localRecord &&
                    e.origin.begin == d.range.begin &&
                    e.origin.end == d.range.end)
                  d.message = "undeclared procedural variable: " +
                              std::string(c->source.slice(e.origin));
          }
          const auto originalOffset = [&](std::size_t offset) {
            return node.expression.begin + std::min(
                offset >= prefix.size() ? offset - prefix.size() : 0,
                node.expression.end - node.expression.begin);
          };
          d.range = {originalOffset(d.range.begin), originalOffset(d.range.end)};
          report(std::move(d));
        }
        out.model.nodes.push_back(std::move(lowered));
        continue;
      }
      if (sqlServerScalar && !completionAt && c->ok() &&
          (node.kind == ProceduralKind::TsqlPrint || node.kind == ProceduralKind::Return)) {
        const auto &query = c->model.at(c->model.roots.front() - 1);
        if (query.projections.size() != 1 ||
            query.expressions.at(query.projections.front().expression).kind == ExprKind::Row ||
            query.expressions.at(query.projections.front().expression).kind == ExprKind::Star)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "SQL Server PRINT and RETURN require one scalar expression"});
      }
      if (triggerCondition && !completionAt && c->ok()) {
        const auto &query = c->model.at(c->model.roots.front() - 1);
        const auto type = query.projections.size() == 1
            ? query.expressions.at(query.projections.front().expression).type : ValueType::Unknown;
        if (c->model.roots.size() != 1 || c->model.queries.size() != 1 ||
            query.projections.size() != 1 || !query.tables.empty() ||
            (type != ValueType::Boolean && type != ValueType::Unknown && type != ValueType::Null))
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "Dameng trigger WHEN requires one Boolean expression without subqueries"});
      }
      if (!completionAt && node.kind == ProceduralKind::CursorExpression) {
        const auto id = static_cast<std::uint32_t>(&node - out.ast.nodes.data());
        if (const auto iterand = cursorArgumentIterands.find(id); iterand != cursorArgumentIterands.end())
          for (const auto &query : c->model.queries)
            if (std::any_of(query.expressions.begin(), query.expressions.end(), [&](const auto &value) {
                  return value.localSymbol == iterand->second;
                })) {
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "an explicit Oracle cursor argument cannot refer to its iterand record"});
              break;
            }
      }
      if (!completionAt && node.kind == ProceduralKind::OracleCollectionIndex && c->ok()) {
        const auto shape = collectionBinding(out.ast.symbols.at(node.target));
        const auto &query = c->model.front();
        if (shape && query.projections.size() == 1) {
          const auto &index = query.expressions.at(query.projections.front().expression);
          if (incompatibleOracleCollectionKey(shape->index, c->model.types.get(index.sqlType)))
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "index expression is incompatible with the Oracle collection index type"});
        }
      }
      if (!completionAt && node.kind == ProceduralKind::OracleAssignmentTarget && c->ok()) {
        const auto &query = c->model.front();
        if (query.projections.size() != 1 || c->model.roots.size() != 1 ||
            c->model.queries.size() != 1) {
          report({DiagnosticCode::InvalidQueryShape, node.expression, "assignment requires one PL/SQL collection destination"});
        } else {
          const auto &target = query.expressions.at(query.projections.front().expression);
          if (!target.localSymbol || (!target.oracleOrEmpty().collectionSubscript && target.kind != ExprKind::OracleRecordField))
            report({DiagnosticCode::InvalidQueryShape, node.expression, "assignment requires a writable PL/SQL collection destination"});
          else if (!routineSymbolWritable({out.ast.dialect, out.ast.extension}, out.ast.symbols.at(target.localSymbol)))
            report({DiagnosticCode::InvalidQueryShape, node.expression, "assignment cannot write to a read-only collection"});
        }
      }
      if (node.kind == ProceduralKind::IterationCollection && c->ok()) {
        const auto parent = collectionSources.find(static_cast<std::uint32_t>(&node - out.ast.nodes.data()));
        if (parent != collectionSources.end() && c->model.roots.size() == 1) {
          const auto &loop = *parent->second.loop;
          const auto &control = *parent->second.control;
          const auto &query = c->model.front();
          if (query.projections.size() == 1) {
            const auto &value = query.expressions.at(query.projections.front().expression);
            const auto &valueType = c->model.types.get(value.sqlType);
            const bool firstControl = &control == &loop.iterationControls.front();
            const bool selfSource = firstControl && value.localSymbol != 0 &&
                (value.localSymbol == loop.target ||
                 (loop.secondaryIterand && value.localSymbol == loop.secondaryIterand->symbol));
            const auto local = collectionTypeOf(value, node.scope, node.expression.begin);
            auto shape = local ? collectionTypes.at(local) : oracleSystemCollection(valueType.opaqueName);
            if (!shape && value.kind == ExprKind::Call)
              shape = oracleSystemCollection(value.name);
            if (!shape && value.localSymbol && !value.extraOrEmpty().localRecordMember &&
                !value.oracleOrEmpty().collectionSubscript && !value.oracleOrEmpty().collectionMethod)
              shape = collectionBinding(out.ast.symbols.at(value.localSymbol));
            if (selfSource || (!shape && (valueType.family != TypeFamily::Unknown || value.extraOrEmpty().localRecord))) {
              if (!completionAt)
                report({DiagnosticCode::InvalidQueryShape, node.expression, selfSource
                    ? "a collection iteration source cannot be its own uninitialized iterand"
                    : "Oracle collection iteration requires a collection expression"});
            } else if (shape) {
              const auto bindIterand = [&](ProceduralSymbolId id, bool explicitType, const SqlType &inferred,
                                           bool elementIterand) {
                if (firstControl && !explicitType) {
                  symbolTypes.at(id) = std::make_shared<const SqlType>(inferred);
                  if (local && elementIterand) {
                    const auto &definition = out.ast.oracleCollectionTypes.at(local);
                    auto &symbol = out.ast.symbols.at(id);
                    symbol.oracleCollectionType = definition.elementCollection;
                    if (definition.elementRecord) {
                      symbol.record = true;
                      symbol.oracleRecordType = definition.elementRecord;
                      out.records[id] = shape->elementRecord;
                    }
                  }
                }
                if (completionAt || !symbolTypes.at(id)) return;
                const auto &target = *symbolTypes.at(id);
                const auto targetType = valueCategory(target);
                const auto sourceType = valueCategory(inferred);
                const auto temporal = [](TypeFamily family) {
                  return family == TypeFamily::Date || family == TypeFamily::Timestamp;
                };
                if ((!rangeIterands.empty() && rangeIterands.at(id) && !oracleIterationNumeric(targetType)) ||
                    (temporal(target.family) && oracleIterationNumeric(sourceType)) ||
                    (temporal(inferred.family) && oracleIterationNumeric(targetType)))
                  report({DiagnosticCode::InvalidQueryShape, node.expression,
                          "Oracle collection element or index type is incompatible with the iterand"});
              };
              bindIterand(loop.target, loop.explicitIterandType,
                          control.kind == ForIterationKind::Values ? shape->element : shape->index,
                          control.kind == ForIterationKind::Values);
              if (loop.secondaryIterand)
                bindIterand(loop.secondaryIterand->symbol, loop.secondaryIterand->explicitType, shape->element, true);
            }
          } else if (!completionAt) {
            report({DiagnosticCode::InvalidQueryShape, node.expression, "expected one Oracle collection expression"});
          }
        }
      }
      if (!completionAt && out.ast.dialect == Dialect::Oracle &&
          (node.kind == ProceduralKind::RangePredicate || node.kind == ProceduralKind::RangeStep ||
           node.kind == ProceduralKind::IterationValue)) {
        const auto &query = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || query.projections.size() != 1) {
          report({DiagnosticCode::InvalidQueryShape, node.expression, "expected one Oracle iteration expression"});
        } else {
          const auto value = query.projections.front().expression;
          if (node.kind == ProceduralKind::RangeStep && oracleIterationStepIsNonPositive(query, value, symbolTypes.at(node.target).get()))
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "Oracle FOR step must be positive after conversion to the iterand type"});
          if (node.kind == ProceduralKind::RangePredicate) {
            const auto type = query.expressions.at(value).type;
            if (type != ValueType::Unknown && type != ValueType::Boolean && type != ValueType::Null)
              report({DiagnosticCode::InvalidQueryShape, node.expression, "Oracle FOR predicate must be Boolean"});
          }
        }
      }
      if (!completionAt && node.kind == ProceduralKind::RangeBound && node.target &&
          featureStatus(out.ast.dialect, opts, SqlFeature::OracleExtendedIterators) == FeatureStatus::RequiresNewerVersion) {
        for (const auto &query : c->model.queries)
          for (const auto &value : query.expressions)
            if (value.localSymbol == node.target) {
              report({DiagnosticCode::InvalidQueryShape,
                      {node.expression.begin + (value.origin.begin - prefix.size()),
                       node.expression.begin + (value.origin.end - prefix.size())},
                      "Oracle before 21c cannot read a loop index in its bounds; qualify outer variables with their block label"});
            }
      }
      if (postgresScalar && !completionAt) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || root.kind != StatementKind::Select || root.setOperation ||
            root.target || root.selectInto || root.valuesQuery || root.tableQuery != TableQuerySyntax::None ||
            !root.ctes.empty()) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "PL/pgSQL expression must use a SELECT tail without INTO, WITH, or set operations"});
        } else if (c->selectArity && *c->selectArity != 1) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "PL/pgSQL expression must return exactly one column"});
        } else {
          lowered.postgresScalarQuery = root.from || root.distinct || !root.distinctOn.empty() ||
              root.where || root.having || !root.groupBy.empty() || !root.groupingSets.empty() ||
              !root.namedWindows.empty() || !root.orderBy.empty() || !root.rowLocks.empty() ||
              root.limitSyntax != LimitSyntax::None || root.limit || root.offset ||
              (!root.projections.empty() && !root.projections.front().alias.empty() &&
               !root.projections.front().implicitAlias);
        }
      }
      if (!completionAt && out.ast.dialect == Dialect::Oracle && node.target && !node.targetField &&
          (node.kind == ProceduralKind::Declare || node.kind == ProceduralKind::Assign)) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (root.projections.size() == 1) {
          const auto &value = root.expressions.at(root.projections.front().expression);
          const auto &destination = out.ast.symbols[node.target];
          if (value.oracleOrEmpty().recordConstructor && destination.oracleRecordType &&
              value.oracleOrEmpty().recordConstructor != destination.oracleRecordType)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "record constructor type differs from the destination's declared type"});
          if (destination.oracleCollectionType && !node.oracleCollectionIndex)
            if (const auto valueCollection = collectionTypeOf(value, node.scope, node.expression.begin);
                valueCollection && valueCollection != destination.oracleCollectionType)
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "PL/SQL collection assignment requires matching declared types"});
        }
      }
      if (!completionAt && (node.kind == ProceduralKind::PostgresAssert ||
                            node.kind == ProceduralKind::PostgresDiagnosticValue)) {
        const auto *expression = c->model.roots.size() == 1
            ? &c->model.at(c->model.roots.front() - 1) : nullptr;
        if (!expression || expression->kind != StatementKind::Select ||
            expression->projections.size() != 1 || expression->target || expression->selectInto ||
            expression->setOperation)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "PostgreSQL diagnostic statement requires one expression"});
        else if (node.kind == ProceduralKind::PostgresAssert) {
          const auto id = expression->projections.front().expression;
          const auto &type = c->model.types.get(expression->expressions.at(id).sqlType);
          const auto literal = exactSignedIntegerLiteral(*expression, id);
          // PL/pgSQL uses assignment coercion. The server accepts 0 and 1
          // through its boolean input function.
          if (type.arrayDimensions || (literal && *literal != 0 && *literal != 1))
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "ASSERT condition cannot be coerced to boolean"});
        }
      }
      if (arrayLoopSource && !c->model.roots.empty()) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || root.kind != StatementKind::Select ||
            root.projections.size() != 1 || root.setOperation || root.selectInto || root.target) {
          if (!completionAt)
            report({DiagnosticCode::InvalidQueryShape, node.expression, "FOREACH IN ARRAY requires one scalar expression"});
        } else if (node.arrayFor) {
          const auto &loop = *node.arrayFor;
          const auto &input = root.expressions.at(root.projections.front().expression);
          const auto &type = c->model.types.get(input.sqlType);
          const auto slice = loop.slice.value_or(0);
          const auto knownScalar = [](const SqlType &value) {
            return !value.arrayDimensions && value.opaqueName.empty() &&
                   value.family != TypeFamily::Unknown && value.family != TypeFamily::Null;
          };
          if (!completionAt) {
            if (knownScalar(type) || input.kind == ExprKind::Null)
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "FOREACH IN ARRAY requires an array value"});
            if (slice && loop.targets.size() != 1)
              report({DiagnosticCode::InvalidQueryShape, loop.sliceOrigin,
                      "FOREACH SLICE requires one writable array variable"});
            for (const auto &target : loop.targets) {
              if (!target.symbol) continue;
              const SqlType *destination = symbolTypes.at(target.symbol).get();
              const auto &symbol = out.ast.symbols.at(target.symbol);
              if (target.field) {
                destination = nullptr;
                if (const auto record = proceduralRecordType(out, node.scope, target.symbol))
                  for (const auto &field : record->columns)
                    if (field.name == *target.field) {
                      destination = field.sqlType.get();
                      break;
                    }
              }
              if ((slice && ((destination && knownScalar(*destination)) || (symbol.record && !target.field))) ||
                  (!slice && loop.targets.size() == 1 && destination && destination->arrayDimensions))
                report({DiagnosticCode::InvalidQueryShape, target.origin,
                        slice ? "FOREACH SLICE target must have an array type" :
                                "FOREACH element target must not have an array type"});
            }
            if (!slice && type.arrayDimensions && type.opaqueName.empty() &&
                type.family != TypeFamily::Unknown && (loop.targets.size() > 1 || node.target))
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "FOREACH record or target list requires composite array elements"});
          }
          if (node.target && node.loopBodyScope && type.arrayDimensions && catalog && !type.opaqueName.empty()) {
            const auto &body = out.ast.scopes.at(node.loopBodyScope).origin;
            const auto &writes = recordWrites.at(node.target);
            const auto next = std::lower_bound(writes.begin(), writes.end(), body.begin);
            const auto end = body.end > body.begin ? body.end : source.size();
            if (next == writes.end() || *next >= end) {
              if (auto record = catalog->findTable(names, type.opaqueName)) {
                std::size_t bytes = sizeof(TableDefinition) + record->columns.size() * sizeof(ColumnDefinition);
                for (const auto &column : record->columns) bytes += column.name.size();
                if (!charge(bytes, node.origin)) return;
                out.queryLoopRecords.emplace(node.loopBodyScope,
                    std::make_pair(node.target, std::make_shared<const TableDefinition>(std::move(*record))));
              }
            }
          }
        }
      }
      if (schedule && !completionAt) {
        const auto original = [&](SourceRange range) {
          return SourceRange{node.expression.begin + range.begin - prefix.size(),
                             node.expression.begin + range.end - prefix.size()};
        };
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || root.projections.size() != 1 || !root.tables.empty() ||
            root.setOperation || root.selectInto || root.target)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "an event schedule requires a single scalar expression"});
        if (out.ast.mysqlEvent->schedule->every == out.model.nodes.size() &&
            root.projections.size() == 1) {
          const auto value = exactSignedIntegerLiteral(root, root.projections.front().expression);
          if (value && *value <= 0)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "an event interval must be positive"});
        }
        for (auto &query : c->model.queries) {
          for (auto &table : query.tables) {
            const auto range = table.sourceNameOrigin;
            if (table.name.size() == 1 && range.end > range.begin &&
                asciiUpper(c->source.slice(range)) == "DUAL") {
              table.mysqlDual = true;
            } else if (!table.query || range.end > range.begin) {
              report({DiagnosticCode::InvalidQueryShape,
                  range.end > range.begin ? original(range) : node.expression,
                  "an event schedule cannot read a table"});
            }
          }
          for (const auto &expression : query.expressions) {
            if (expression.kind == ExprKind::Call &&
                (expression.name.size() > 1 ||
                 (catalog && !expression.name.empty() &&
                  !builtinOperator(out.ast.dialect, expression.name, expression.nameQuoted,
                                   expression.operands.size()) &&
                  !catalog->findRoutines(context, expression.name, false).empty()))) {
              report({DiagnosticCode::InvalidQueryShape, original(expression.origin),
                      "an event schedule cannot call a stored or loadable function"});
            }
          }
        }
      }
      if (!completionAt && out.ast.function && out.ast.sqlServerSchemaBinding) {
        // Derived inputs and CTE names are local. Walk their queries
        // separately so that base objects inside them are checked too.
        for (const auto &query : c->model.queries) {
          for (const auto &table : query.tables) {
            if (table.query || table.pseudo || table.sqlServerTableVariable ||
                (table.sqlServerFunction && table.sqlServerFunction->kind != SqlServerRowFunction::UserDefined) ||
                table.name.empty() || table.name.size() == 2)
              continue;
            const auto name = table.sourceNameOrigin;
            const auto range = name.end && name.begin >= prefix.size()
                ? SourceRange{node.expression.begin + (name.begin - prefix.size()),
                              node.expression.begin + (name.end - prefix.size())}
                : node.expression;
            report({DiagnosticCode::InvalidQueryShape, range,
                    "schema-bound function relation requires a two-part schema and object name"});
          }
        }
      }
      if (!completionAt && out.ast.sqlServerInlineTable && returnQuery) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (c->model.roots.size() != 1 || root.kind != StatementKind::Select || root.selectInto ||
            root.target || root.sqlServerAssignsFromSelect() || !c->queryOutput) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "an inline table-valued function requires a single row-producing SELECT"});
        } else if (!root.orderBy.empty() && !root.limit && !root.offset) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "ORDER BY in an inline table-valued function requires TOP or OFFSET"});
        } else if (!root.sqlServerQueryHints.empty()) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "apply OPTION to the caller of an inline table-valued function"});
        } else if (std::any_of(c->model.queries.begin(), c->model.queries.end(), [](const auto &query) {
                     return std::any_of(query.tables.begin(), query.tables.end(), [](const auto &table) {
                       return !table.query && !table.name.empty() && table.name.back().find('#') == 0;
                     });
                   })) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "an inline table-valued function cannot read a temporary table"});
        } else {
          const bool insensitive = catalog && catalog->columnNameEquals("a", "A");
          std::set<std::string> fields;
          for (const auto &field : c->queryOutput->columns) {
            if (!charge(sizeof(ColumnDefinition) + field.name.size(), node.expression)) return;
            if (field.name.empty()) {
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "each inline function output must have a column name"});
              break;
            }
            if (!fields.insert(insensitive ? asciiUpper(field.name) : field.name).second) {
              report({DiagnosticCode::DuplicateAlias, node.expression,
                      "duplicate inline function output: " + field.name});
              break;
            }
          }
          out.model.sqlServerInlineResult = c->queryOutput;
        }
      }
      if (cursorQuery || cursorOpenQuery) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        const bool postgres = out.ast.dialect == Dialect::PostgreSQL;
        const bool rows = root.kind == StatementKind::Select ? !root.target && !root.selectInto &&
            std::none_of(c->model.queries.begin(), c->model.queries.end(),
                         [](const auto &query) { return query.mysqlFileOutput || query.mysqlSelectInto; })
                            : postgres && (root.postgresExplain || !root.returning.empty());
        if (c->statements.size() != 1 || !rows) {
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  postgres ? "a cursor query must return rows"
                           : "DECLARE CURSOR requires one SELECT query"});
          out.model.nodes.push_back(std::move(lowered));
          continue;
        }
        lowered.cursorArity = c->selectArity;
        if (!completionAt && cursorOpenQuery && c->selectArity) {
          const auto expected = oracleRefWidth(node.cursor->variable);
          if (expected && *expected != *c->selectArity)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "OPEN FOR query column count does not match the strong REF CURSOR return row"});
        }
        if (node.cursor && !root.rowLocks.empty()) {
          const auto scroll = node.cursor->cursor ? out.ast.cursors.at(node.cursor->cursor).scroll
                                                  : node.cursor->openScroll;
          if (!completionAt && scroll == PgCursorScroll::Yes)
            report({DiagnosticCode::InvalidQueryShape, node.expression, "SCROLL conflicts with row locking"});
          if (node.cursor->cursor) forUpdate.insert(node.cursor->cursor);
        }
        if (c->queryOutput && node.cursor && node.cursor->cursor) {
          checkCursorFields(*c->queryOutput, node.expression);
          auto bytes = sizeof(TableDefinition) + c->queryOutput->columns.size() * sizeof(ColumnDefinition);
          for (const auto &column : c->queryOutput->columns) bytes += column.name.size();
          if (!charge(bytes, node.origin)) return;
          const auto row = oracleRowType(c->queryOutput, node.origin);
          cursorOutputs.emplace(node.cursor->cursor, row);
          if (c->selectArity) cursorWidths.emplace(node.cursor->cursor, *c->selectArity);
          const auto related = cursorRecords.find(node.cursor->cursor);
          if (related != cursorRecords.end())
            for (auto symbol : related->second)
              out.records[symbol] = row;
          const auto types = cursorTypeUsers.find(node.cursor->cursor);
          const std::vector<std::size_t> noTypes;
          const std::vector<ProceduralSymbolId> noRecords;
          refreshAnchors(types == cursorTypeUsers.end() ? noTypes : types->second,
                         related == cursorRecords.end() ? noRecords : related->second);
        }
      }
      if (!completionAt && (out.ast.function || mySqlTrigger) && node.kind == ProceduralKind::Sql &&
          (out.ast.dialect == Dialect::MySQL || out.ast.dialect == Dialect::MariaDB)) {
        const auto &root = c->model.at(c->model.roots.front() - 1);
        const bool redirectsRows = std::any_of(c->model.queries.begin(), c->model.queries.end(),
            [](const auto &query) { return query.mysqlFileOutput || query.mysqlSelectInto; });
        const bool producesRows = (root.kind == StatementKind::Select && !root.target && !node.selectInto &&
                                   !redirectsRows) || root.kind == StatementKind::Inspect ||
            root.kind == StatementKind::Explain || !root.returning.empty();
        if (producesRows)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "a MySQL-family stored function or trigger cannot return a result set directly"});
      }
      if (!completionAt && node.firebirdDynamicSql && c->ok() && c->model.roots.size() == 1) {
        const auto &query = c->model.at(c->model.roots.front() - 1);
        if (query.projections.size() == 1)
          if (auto error = firebirdLiteralBindingError(
              query.expressions.at(query.projections.front().expression), *node.firebirdDynamicSql, opts))
            report({DiagnosticCode::InvalidQueryShape, node.expression, std::move(*error)});
      }
      if (!completionAt && c->ok() && (opts.checkEmbeddedSql || context.oraclePlSql)) {
        std::vector<Diagnostic> warnings;
        if (context.oraclePlSql) warnings = oracleAssociativeIteratorLiteralDiagnostics(*c, queryCatalog);
        if (opts.checkEmbeddedSql) {
          checkStatementSqlLiterals(*c, warnings, queryCatalog);
          if ((node.dynamicSqlArguments || node.oracleDynamicSql || node.firebirdDynamicSql) &&
              c->model.roots.size() == 1) {
            const auto &query = c->model.at(c->model.roots.front() - 1);
            if (query.projections.size() == 1)
              checkSqlLiteral(out.ast.dialect, opts, c->source.text(),
                              query.expressions.at(query.projections.front().expression), warnings);
          }
        }
        const auto originalOffset = [&](std::size_t offset) {
          return node.expression.begin + std::min(
              offset >= prefix.size() ? offset - prefix.size() : 0,
              node.expression.end - node.expression.begin);
        };
        for (auto &warning : warnings)
          if (out.runtimeDiagnostics.size() < opts.limits.diagnostics) {
            warning.range = {originalOffset(warning.range.begin), originalOffset(warning.range.end)};
            out.runtimeDiagnostics.push_back(std::move(warning));
          }
      }
      if (queryLoopSource) {
        auto output = c->queryOutput;
        if (oracleDynamicLoop && c->model.roots.size() == 1) {
          const auto &command = c->model.front();
          if (command.projections.size() == 1) {
            const auto &value = command.expressions.at(command.projections.front().expression);
            if (value.type != ValueType::String && value.type != ValueType::Unknown && value.type != ValueType::Null)
              report({DiagnosticCode::InvalidQueryShape, node.expression, "dynamic Oracle iterator requires a character SQL value"});
            if (value.kind == ExprKind::String && !completionAt) {
              const auto &iterand = out.ast.symbols.at(node.target);
              const auto shape = iterand.record ? proceduralRecordType(out, node.scope, node.target) : nullptr;
              std::optional<std::size_t> width;
              if (shape && shape->arityKnown) width = shape->columns.size();
              else if (!iterand.record) width = 1;
              for (auto &diagnostic : oracleIteratorLiteralDiagnostics(value, node.oracleDynamicSql->binds.size(),
                       width, opts, catalog, names))
                dynamicIteratorDiagnostic(diagnostic.code, node.expression, std::move(diagnostic.message));
            }
          }
          output.reset();
        } else if (dynamicLoop && node.target && c->model.roots.size() == 1) {
          const auto &command = c->model.at(c->model.roots.front() - 1);
          if (command.projections.size() == 1) {
            const auto &value = command.expressions.at(command.projections.front().expression);
            if (value.kind == ExprKind::String) {
              auto payload = names;
              payload.environment = SemanticEnvironment::Sql;
              payload.clearLocalSymbols();
              auto payloadOptions = opts;
              payloadOptions.describeQueryOutput = true;
              auto analysis = compile(out.ast.dialect, value.value, payloadOptions, catalog, std::move(payload));
              if (analysis->ok()) output = std::move(analysis->queryOutput);
            }
          }
        }
        if (!completionAt && node.firebirdForSelect && !node.firebirdForSelect->targets.empty() &&
            c->selectArity && *c->selectArity != node.firebirdForSelect->targets.size())
          report({DiagnosticCode::InvalidQueryShape, node.origin,
                  "FOR SELECT INTO target count does not match the query result"});
        const bool correctShape = output &&
            (out.ast.dialect != Dialect::Oracle ||
             c->model.at(c->model.roots.front() - 1).kind == StatementKind::Select);
        if (!correctShape && !dynamicLoop && !completionAt) {
          report({DiagnosticCode::InvalidQueryShape, node.expression, "FOR loop requires a row-producing query"});
        } else if (correctShape && node.oracleCursorIteration) {
          if (!completionAt && node.target && node.oracleCursorIteration->firstControl)
            for (const auto &query : c->model.queries) {
              if (std::any_of(query.expressions.begin(), query.expressions.end(), [&](const auto &value) {
                    return value.localSymbol == node.target;
                  })) {
                report({DiagnosticCode::InvalidQueryShape, node.expression,
                        "the first cursor source cannot read its uninitialized Oracle iterand"});
                break;
              }
            }
          if (!bindOracleCursorIterand(node, output)) return;
        } else if (correctShape && node.target) {
          checkCursorFields(*output, node.expression);
          const auto &scope = out.ast.scopes.at(node.loopBodyScope).origin;
          const auto &writes = recordWrites.at(node.target);
          const auto next = std::lower_bound(writes.begin(), writes.end(), scope.begin);
          const auto end = scope.end > scope.begin ? scope.end : source.size();
          if (out.ast.symbols[node.target].kind == SymbolKind::LoopRecord ||
              next == writes.end() || *next >= end) {
            auto bytes = sizeof(TableDefinition) + output->columns.size() * sizeof(ColumnDefinition);
            for (const auto &column : output->columns) bytes += column.name.size();
            if (!charge(bytes, node.origin)) return;
            out.queryLoopRecords.emplace(node.loopBodyScope, std::make_pair(node.target, std::move(output)));
          }
        }
      }
      if (mariaDb && !completionAt && c->model.roots.size() == 1) {
        std::shared_ptr<const TableDefinition> shape;
        if ((node.kind == ProceduralKind::Assign || node.kind == ProceduralKind::Declare) &&
            !node.targetField && node.target && out.ast.symbols.at(node.target).record)
          shape = proceduralRecordType(out, node.scope, node.target);
        else if (node.kind == ProceduralKind::Return && out.ast.mariaDbRowResult)
          shape = mariaDbRowShape(*out.ast.mariaDbRowResult);
        const auto &root = c->model.at(c->model.roots.front() - 1);
        if (shape && shape->complete && root.projections.size() == 1) {
          const auto &value = root.expressions.at(root.projections.front().expression);
          if (value.kind == ExprKind::Row && value.operands.size() != shape->columns.size())
            anchorDiagnostic({DiagnosticCode::InvalidQueryShape, node.expression,
                              node.kind == ProceduralKind::Return ? "ROW value width does not match the function result" :
                                                                    "ROW value width does not match the destination record"});
        }
      }
      lowered.code = std::move(c->model);
      if (out.ast.damengCalculate && !completionAt && node.kind != ProceduralKind::Sql) {
        for (const auto &query : lowered.code.queries)
          for (const auto &expression : query.expressions) {
            if (expression.query)
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "Dameng FOR CALCULATE functions cannot use subqueries"});
            if (!catalog || expression.kind != ExprKind::Call ||
                builtinOperator(lowered.code.sourceProfile(), expression.name, expression.nameQuoted,
                                expression.argumentCount())) continue;
            const auto functions = catalog->findRoutines(query.context, expression.name, false);
            bool incompatible = false, compatibleOrUnknown = false;
            for (const auto &function : functions) {
              if (expression.argumentCount() < function.minArguments ||
                  (!function.variadic && expression.argumentCount() > function.maxArguments)) continue;
              if (function.damengCalculate == false) incompatible = true;
              else compatibleOrUnknown = true;
            }
            if (incompatible && !compatibleOrUnknown)
              report({DiagnosticCode::InvalidQueryShape, node.expression,
                      "a Dameng FOR CALCULATE function can only call system or calculation functions"});
          }
      }
      // The embedded parser may have recognized another statement after
      // an implicit T-SQL boundary, e.g. SELECT 1 USE other_database.
      if (!completionAt && out.ast.dialect == Dialect::SQLServer)
        for (const auto id : lowered.code.roots)
          if (lowered.code.at(id - 1).useSchema)
            report({DiagnosticCode::InvalidQueryShape, node.expression,
                    "USE requires a top-level SQL Server statement"});
      if (!completionAt && out.ast.dialect == Dialect::SQLServer && out.ast.function &&
          !lowered.code.roots.empty()) {
        const auto &root = lowered.code.at(lowered.code.roots.front() - 1);
        if (root.sqlServerExecute && root.sqlServerExecute->dynamic)
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "T-SQL functions cannot execute dynamic batches"});
      }
      if (!completionAt && postgresSql && out.ast.function &&
          std::any_of(lowered.code.queries.begin(), lowered.code.queries.end(),
                      [](const auto &query) { return bool(query.transaction); }))
        report({DiagnosticCode::InvalidQueryShape, node.expression,
                "SQL functions cannot execute transaction control statements"});
      if (!completionAt && returnQuery && !out.ast.sqlServerInlineTable) {
        const auto &query = lowered.code.at(lowered.code.roots.front() - 1);
        if (!((query.kind == StatementKind::Select && !query.target) || !query.returning.empty()))
          report({DiagnosticCode::InvalidQueryShape, node.expression,
                  "RETURN QUERY requires a row-producing statement"});
      }
      if (!completionAt && node.kind == ProceduralKind::Sql && !postgresSql && !node.selectInto &&
          !node.oracleBulkSelect &&
          (out.ast.dialect == Dialect::PostgreSQL || out.ast.dialect == Dialect::Oracle)) {
        const auto &query = lowered.code.at(lowered.code.roots.front() - 1);
        const bool damengResultSet = dameng && damengResultSetScopes.at(node.scope).value() &&
                                     !query.selectInto && !query.target;
        if (!damengResultSet && query.kind == StatementKind::Select &&
            (!node.discardRows || query.selectInto || query.target)) {
          const auto start = node.origin.begin;
          const auto keyword = source.find_first_of(" \t\n\r", start);
          report({DiagnosticCode::InvalidQueryShape,
              {start, std::min(node.expression.end, keyword)},
              node.discardRows ? "PERFORM cannot have an INTO destination"
              : out.ast.dialect == Dialect::PostgreSQL
                  ? "PL/pgSQL SELECT requires INTO; use PERFORM to discard its rows"
                  : damengTrigger ? "a Dameng trigger requires SELECT INTO"
                  : dameng ? "a Dameng function or procedure with a cursor output requires SELECT INTO"
                           : "PL/SQL SELECT requires an INTO destination"});
        }
      }
      if (node.selectInto) {
        auto &query = lowered.code.queries.at(lowered.code.roots.front() - 1);
        const bool record = selectIntoRecord;
        if (query.kind != StatementKind::Select || query.setOperation || query.valuesQuery ||
            query.tableQuery != TableQuerySyntax::None ||
            (!record && !mariaDbRecordFieldWidth &&
             std::any_of(query.projections.begin(), query.projections.end(), [&](const auto &column) {
              return query.expressions.at(column.expression).kind == ExprKind::Star;
            }))) {
          report({DiagnosticCode::UnsupportedSyntax, node.selectInto->origin,
                                    "routine SELECT INTO requires an explicit scalar output list"});
        } else if (!record && !mariaDbRecordFieldWidth && query.projections.size() != node.selectInto->targets.size()) {
          report({DiagnosticCode::InvalidQueryShape, node.selectInto->origin,
                                    "SELECT INTO variable count does not match the output columns"});
        } else {
          const bool wrongWidth = checkRecordWidth && c->selectArity && *c->selectArity != selectIntoRecordShape->columns.size();
          if (wrongWidth)
            anchorDiagnostic({DiagnosticCode::InvalidQueryShape, node.selectInto->origin,
                              "SELECT INTO output width does not match the destination record"});
          if ((!wrongWidth || mariaDb) && std::none_of(node.selectInto->targets.begin(), node.selectInto->targets.end(),
                                                      [](auto id) { return id == 0; })) {
            query.selectInto = node.selectInto;
            query.selectInto->recordTarget = record;
            query.selectInto->mariaDbRecordFieldWidth = mariaDbRecordFieldWidth;
          }
        }
      }
      if(!charge(lowered.code.types.accountedBytes(),node.origin))return;
      for (auto &q : lowered.code.queries) {
        if (!charge(sizeof(q) + q.expressions.size() * sizeof(ModelExpression) +
                        q.context.locals.size() * sizeof(ExternalSymbol) +
                        q.context.routines.size() * sizeof(RoutineDefinition),
                    node.origin))
          return;
        for (const auto &local : q.context.locals)
          for (const auto &part : local.name)
            if (!charge(sizeof(part) + part.size(), node.origin))
              return;
        for (const auto &e : q.expressions) {
          if (!charge(e.value.size() + e.operands.size() * sizeof(ExprId)+
                      (e.castType?typeSyntaxBytes(*e.castType):0)+(e.interval?sizeof(IntervalSpec):0),node.origin))
            return;
          for (const auto &part : e.name)
            if (!charge(sizeof(part) + part.size(), node.origin))
              return;
        }
        const auto shiftRange = [&](SourceRange range) {
          const auto absolute = [&](std::size_t offset) {
            return node.expression.begin + std::min(node.expression.end - node.expression.begin,
                offset >= prefix.size() ? offset - prefix.size() : 0);
          };
          return SourceRange{absolute(range.begin), absolute(range.end)};
        };
        if (!completionAt && q.context.oraclePlSql && (!q.returningInto.empty() || !q.oracleBulkSelectInto.empty())) {
          const bool bulkSelect = !q.oracleBulkSelectInto.empty();
          const auto &destinations = bulkSelect ? q.oracleBulkSelectInto : q.returningInto;
          const auto expected = bulkSelect ? c->selectArity : std::optional<std::size_t>{q.returning.size()};
          checkOracleOutput(node.scope, bulkSelect ? "SELECT BULK COLLECT INTO" : "RETURNING INTO",
              bulkSelect || q.oracleBulkReturning, destinations.size(), expected, [&](std::size_t position) {
                const auto &value = q.expressions.at(destinations[position]);
                return OracleOutputBinding{&value, &lowered.code.types.get(value.sqlType), shiftRange(value.origin)};
              });
        }
        const auto declaredBatchScalar = [&](std::string_view name) {
          return out.ast.anonymousBlock && sqlServerScalarIndex(q.context, name).has_value();
        };
        if (q.sqlServerScalarAssignment && !q.sqlServerScalarAssignment->localSymbol && !completionAt) {
          const auto &target = q.sqlServerScalarAssignment->variable;
          if (!declaredBatchScalar(target.name))
            report({DiagnosticCode::UnknownColumn, shiftRange(target.origin),
                    "undeclared procedural variable: " + target.name});
        }
        if (q.sqlServerAssignsFromSelect())
          for (auto &projection : q.projections) {
            const auto &source = *projection.sqlServerAssignment;
            if (!charge(sizeof(source) + source.variable.name.size(), node.origin)) return;
            auto assignment = std::make_shared<ModelSqlServerScalarAssignment>(source);
            auto &target = assignment->variable;
            target.origin = shiftRange(target.origin);
            if (!completionAt && !assignment->localSymbol && !declaredBatchScalar(target.name))
              report({DiagnosticCode::UnknownColumn, target.origin, "undeclared procedural variable: " + target.name});
            projection.sqlServerAssignment = std::move(assignment);
          }
        q.origin = shiftRange(q.origin);
        const auto shiftLink = [&](std::shared_ptr<const OracleDatabaseLinkReference> &link) {
          if (!link) return;
          link = std::make_shared<const OracleDatabaseLinkReference>(
              OracleDatabaseLinkReference{link->name, shiftRange(link->origin)});
        };
        if (auto &log = q.oracleErrorLogging) {
          log->origin = shiftRange(log->origin);
          if (!log->table.empty()) log->tableOrigin = shiftRange(log->tableOrigin);
        }
        for (auto &branch : q.mergeClauses) branch.origin = shiftRange(branch.origin);
        shiftLink(q.oracleRoutineLink);
        shiftLink(q.oracleCloseLink);
        const auto shiftTableLink = [&](ModelTable &table) {
          if (auto &link = table.oracleDatabaseLink) link->origin = shiftRange(link->origin);
        };
        for (auto &table : q.tables) shiftTableLink(table);
        if (q.target) shiftTableLink(*q.target);
        if (q.targetReference) shiftTableLink(*q.targetReference);
        if (q.sqlServerCursor && !completionAt) {
          const auto &cursor = *q.sqlServerCursor;
          const auto check = [&](std::uint32_t id, SourceRange range, const std::string &name) {
            if (!id)
              report({DiagnosticCode::UnknownColumn, shiftRange(range),
                      "undeclared Transact-SQL cursor operand: " + name});
          };
          if (cursor.reference == CursorReferenceKind::Variable) {
            check(cursor.localSymbol, cursor.nameOrigin, cursor.name);
            if (cursor.localSymbol) {
              const auto &type = out.ast.symbols.at(cursor.localSymbol).type;
              if (type.name.size() != 1 || asciiUpper(type.name[0]) != "CURSOR")
                report({DiagnosticCode::InvalidQueryShape, shiftRange(cursor.nameOrigin),
                        "expected a Transact-SQL variable of type CURSOR"});
            }
          }
          if (cursor.offsetVariable) {
            check(cursor.offsetSymbol, cursor.offsetOrigin, *cursor.offsetVariable);
            if (cursor.offsetSymbol) {
              const auto &type = out.ast.symbols.at(cursor.offsetSymbol).type;
              if (type.name.size() == 1 && asciiUpper(type.name[0]) != "INT" &&
                  asciiUpper(type.name[0]) != "INTEGER" && asciiUpper(type.name[0]) != "SMALLINT" &&
                  asciiUpper(type.name[0]) != "TINYINT")
                report({DiagnosticCode::InvalidQueryShape, shiftRange(cursor.offsetOrigin),
                        "cursor offset variable must be tinyint, smallint, or int"});
            }
          }
          for (std::size_t i = 0; i < cursor.destinations.size(); ++i)
            check(cursor.destinationSymbols.at(i), cursor.destinationOrigins.at(i), cursor.destinations[i]);
        }
        if (q.currentOf) {
          auto &reference = *q.currentOf;
          reference.origin = shiftRange(reference.origin);
          reference.nameOrigin = shiftRange(reference.nameOrigin);
          if (!completionAt && out.ast.firebirdModule) {
            for (auto owner = node.scope; owner && !reference.localSymbol; owner = out.ast.scopes.at(owner).parent)
              for (const auto cursor : out.ast.scopes.at(owner).cursors)
                if (const auto &definition = out.ast.cursors.at(cursor); definition.name == reference.name) {
                  reference.localSymbol = definition.firebirdRecord;
                  break;
                }
            if (!reference.localSymbol)
              report({DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                      "undeclared Firebird cursor: " + reference.name});
          } else if (!completionAt && out.ast.dialect == Dialect::Oracle) {
            ProceduralCursorId bound = 0;
            for (auto scope = node.scope; scope && !bound; scope = out.ast.scopes[scope].parent)
              for (const auto id : out.ast.scopes[scope].cursors)
                if (out.ast.cursors[id].origin.end <= reference.nameOrigin.begin &&
                    out.ast.cursors[id].name == reference.name) {
                  bound = id;
                  break;
                }
            if (!bound)
              report({DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                      "undeclared Oracle cursor: " + reference.name});
            else if (!forUpdate.count(bound) && cursorOutputs.count(bound))
              report({DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                      "WHERE CURRENT OF requires an Oracle FOR UPDATE cursor"});
          }
        }
        if (!completionAt && node.firebirdProcedureCall && node.firebirdReturningInto &&
            q.id == lowered.code.roots.front() && !q.routine.empty()) {
          const auto package = q.routine.size() == 2 ? q.routine.front() : std::string{};
          std::shared_ptr<const TableDefinition> output;
          for (const auto &definition : context.routines)
            if (definition.procedure && definition.name == q.routine.back() && definition.packageName == package)
              output = definition.tableResult;
          if (!output && queryCatalog) {
            const auto definitions = queryCatalog->findRoutines(context, q.routine, true);
            if (definitions.size() == 1) output = definitions.front().tableResult;
          }
          if (output && output->arityKnown && output->columns.size() != node.firebirdReturningInto->targets.size())
            report({DiagnosticCode::InvalidQueryShape, node.firebirdReturningInto->origin,
                    "RETURNING_VALUES target count does not match the Firebird procedure outputs"});
        }
        if (!completionAt && node.firebirdReturningInto && q.id == lowered.code.roots.front() &&
            !q.returning.empty() && std::none_of(q.returning.begin(), q.returning.end(), [&](const auto &projection) {
              return q.expressions.at(projection.expression).kind == ExprKind::Star;
            }) && q.returning.size() != node.firebirdReturningInto->targets.size())
          report({DiagnosticCode::InvalidQueryShape, node.firebirdReturningInto->origin,
                  "RETURNING INTO target count does not match the Firebird write result"});
        for (auto &e : q.expressions) {
          if(e.castType) {
            auto syntax=*e.castType;
            syntax.origin = shiftRange(syntax.origin);
            e.castType=std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
          }
          e.origin = shiftRange(e.origin);
          if (e.oracle() && e.oracle()->routineLink) shiftLink(e.oracleMut().routineLink);
          if (e.sqlServerOrEmpty().triggerTest && e.sqlServerOrEmpty().triggerTest->column) {
            auto test = std::make_shared<SqlServerTriggerTest>(*e.sqlServerOrEmpty().triggerTest);
            test->columnOrigin = shiftRange(test->columnOrigin);
            e.sqlServerMut().triggerTest = std::move(test);
          }
          if (e.sqlServerOrEmpty().jsonClause) {
            auto clause = std::make_shared<SqlServerJsonClause>(*e.sqlServerOrEmpty().jsonClause);
            clause->origin = shiftRange(clause->origin);
            e.sqlServerMut().jsonClause = std::move(clause);
          }
          if (e.kind == ExprKind::OracleCursorAttribute && !completionAt) {
            if (q.id != lowered.code.roots.front()) {
              report({DiagnosticCode::InvalidQueryShape, e.origin,
                      "cursor attributes are only available in PL/SQL expressions"});
            } else if (e.name.front() != "SQL") {
              bool visibleCursor = false, shadowed = false;
              for (auto scope = node.scope; scope && !shadowed; scope = out.ast.scopes[scope].parent) {
                for (auto id : out.ast.scopes[scope].symbols) {
                  const auto &symbol = out.ast.symbols[id];
                  if (!routineSymbolVisible(symbol, e.origin.begin) || symbol.name != e.name.front()) continue;
                  shadowed = true;
                  if (oracleRefcursor(symbol)) {
                    e.localSymbol = id;
                    visibleCursor = true;
                  }
                  break;
                }
                if (shadowed) break;
                for (auto id : out.ast.scopes[scope].cursors) {
                  if ((++scopeVisits & 127u) == 0 && opts.shouldStop && opts.shouldStop())
                    throw CompilationAborted{};
                  const auto &cursor = out.ast.cursors[id];
                  if (cursor.origin.end <= e.origin.begin && cursor.name == e.name.front()) {
                    visibleCursor = true;
                    break;
                  }
                }
                if (visibleCursor) break;
              }
              if (!visibleCursor)
                report({DiagnosticCode::InvalidQueryShape, e.origin,
                        std::string(out.ast.edbSpl ? "undeclared SPL cursor or cursor variable: "
                                                   : "undeclared Oracle cursor or cursor variable: ") + e.name.front()});
            }
          }
          if (e.kind != ExprKind::Name && e.kind != ExprKind::Parameter)
            continue;
          const bool tsqlLocal = out.ast.dialect == Dialect::SQLServer &&
              e.kind == ExprKind::Parameter && !e.value.empty() && e.value.front() == '@';
          const bool pgPositional = out.ast.dialect == Dialect::PostgreSQL &&
              e.kind == ExprKind::Parameter && !e.value.empty() && e.value.front() == '$';
          const bool firebirdLocal = q.context.firebirdPsql && e.kind == ExprKind::Parameter;
          if (out.ast.dialect == Dialect::SQLServer &&
              (!tsqlLocal || e.sqlServerOrEmpty().scalar || sqlServerLocalTable(q.context, e.value) ||
               (out.ast.anonymousBlock && !q.context.sqlServerScalarsComplete)))
            continue;
          if (e.binding || e.extraOrEmpty().rowBinding || e.localSymbol || e.oracleOrEmpty().iteratorSymbol ||
              e.outputColumn || !e.extraOrEmpty().coalescedBindings.empty())
            continue;
          // The SQL binder handles columns in its relation scopes. Missing
          // catalog metadata can leave those names unresolved by design.
          const bool localOnly = out.ast.dialect != Dialect::PostgreSQL ||
              (q.id == lowered.code.roots.front() && q.tables.empty());
          if (tsqlLocal || pgPositional || firebirdLocal ||
              (localOnly && q.context.environment != SemanticEnvironment::Sql && !e.name.empty()))
            report(
                {DiagnosticCode::UnknownColumn, e.origin,
                 "undeclared procedural variable: " +
                 source.substr(e.origin.begin, e.origin.end - e.origin.begin)});
        }
      }
    }
    if (!completionAt && node.oracleForall) checkForall(node);
    out.model.nodes.push_back(std::move(lowered));
  }
  if (!completionAt && postgresSql && out.ast.function &&
      out.ast.postgresBody != PostgresRoutineBody::SqlReturn && out.ast.body &&
      (out.ast.result.name.empty() || out.ast.result.name.back() != "void") &&
      out.diagnostics.empty()) {
    const auto &block = out.ast.nodes.at(out.ast.body);
    bool returnsRows = false;
    if (!block.children.empty()) {
      const auto &last = out.model.nodes.at(block.children.back());
      returnsRows = last.syntax.kind == ProceduralKind::Return;
      if (!returnsRows && !last.code.roots.empty()) {
        const auto &root = last.code.at(last.code.roots.back() - 1);
        returnsRows = (root.kind == StatementKind::Select && !root.target) || !root.returning.empty();
      }
    }
    if (!returnsRows)
      report({DiagnosticCode::InvalidQueryShape, block.origin,
              "a non-void SQL function must end with a row-producing statement"});
  }
}

void checkCursorRuntime(RoutineCompilation &out, const LanguageOptions &options) {
  if (!out.ok() || (!mysql(out.ast.dialect) && !out.ast.firebirdModule) || out.ast.cursors.size() <= 1)
    return;
  using Kind = ProceduralKind;
  auto warn = [&](SourceRange origin, std::string reason) {
    if (out.runtimeDiagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
      out.runtimeDiagnostics.push_back({DiagnosticCode::CursorRuntime, origin, std::move(reason)});
  };
  std::vector<std::optional<std::size_t>> widths(out.ast.cursors.size());
  for (const auto &node : out.model.nodes) {
    if (node.syntax.kind == Kind::CursorDeclare)
      widths.at(node.syntax.cursor->cursor) = node.cursorArity;
    if (node.syntax.kind == Kind::CursorFetch && !out.ast.firebirdModule) {
      const auto &use = *node.syntax.cursor;
      std::optional<std::size_t> targets = use.targets.size();
      const bool row = out.ast.dialect == Dialect::MariaDB && use.targets.size() == 1 &&
          out.ast.symbols.at(use.targets.front()).record;
      if (row) {
        const auto record = proceduralRecordType(out, node.syntax.scope, use.targets.front());
        targets = record && record->complete ? std::optional<std::size_t>{record->columns.size()} : std::nullopt;
      }
      if (const auto width = widths.at(use.cursor); width && targets && *width != *targets)
        warn(use.origin, "FETCH expects " + std::to_string(*width) +
             (row ? " target fields for this cursor, found " : " target variables for this cursor, found ") +
             std::to_string(*targets));
    }
  }

  // Facts describe execution reaching a node. An absent cursor state is unknown.
  // Drop facts at operations or control-flow joins that could change them.
  enum class State { Closed, Open };
  using States = std::map<ProceduralCursorId, State>;
  const auto &nodes = out.ast.nodes;
  std::size_t budget = 250000;
  const auto charge = [&](std::size_t count = 1) {
    if (options.shouldStop && options.shouldStop())
      throw CompilationAborted{};
    if (count > budget) {
      budget = 0;
      return false;
    }
    budget -= count;
    return true;
  };
  const auto affectsSession = [&](std::uint32_t id) {
    for (const auto &q : out.model.nodes.at(id).code.queries)
      if (q.transaction || q.kind == StatementKind::Call ||
          q.transactionEffect == TransactionEffect::ImplicitCommit ||
          q.transactionEffect == TransactionEffect::Dynamic)
        return true;
    return false;
  };
  // Exception handlers can run implicitly, so exclude any cursor they can change.
  const auto invalidate = [&](auto &&self, std::uint32_t id, States &states) -> bool {
    if (!charge()) return false;
    const auto &node = nodes.at(id);
    if (affectsSession(id)) states.clear();
    if (node.kind == Kind::CursorOpen || node.kind == Kind::CursorClose)
      states.erase(node.cursor->cursor);
    for (auto child : node.children)
      if (!self(self, child, states)) return false;
    for (auto child : node.otherwise)
      if (!self(self, child, states)) return false;
    return true;
  };
  States trackable;
  for (const auto &cursor : out.ast.cursors)
    if (cursor.id) trackable.emplace(cursor.id, State::Closed);
  std::vector<bool> hasContinueHandler(out.ast.scopes.size());
  std::vector<bool> hasExitHandler(out.ast.scopes.size());
  for (std::uint32_t id = 1; id < nodes.size(); ++id) {
    const auto &node = nodes[id];
    if (node.kind != Kind::MySqlHandler) continue;
    if (!invalidate(invalidate, id, trackable))
      return;
    if (node.mysqlHandlerMode == MySqlHandlerMode::Continue)
      hasContinueHandler[node.scope] = true;
    else
      hasExitHandler[node.scope] = true;
  }
  for (const auto &scope : out.ast.scopes)
    if (hasContinueHandler[scope.parent]) hasContinueHandler[scope.id] = true;

  const auto intersect = [](States &left, const States &right) {
    for (auto it = left.begin(); it != left.end();) {
      auto other = right.find(it->first);
      if (other == right.end() || other->second != it->second)
        it = left.erase(it);
      else
        ++it;
    }
  };
  std::vector<std::optional<States>> blockExits(out.ast.scopes.size());
  const auto visit = [&](auto &&self, std::uint32_t id, States &states) -> bool {
    if (!charge()) return false;
    const auto &node = nodes.at(id);
    const auto list = [&](const auto &children, States &facts) {
      for (auto child : children)
        if (!self(self, child, facts)) return false;
      return true;
    };
    if (node.cursor) {
      const auto &use = *node.cursor;
      if (!trackable.count(use.cursor)) return true;
      const auto current = states.find(use.cursor);
      const auto &name = out.ast.cursors.at(use.cursor).name;
      if (node.kind == Kind::CursorDeclare) {
        states[use.cursor] = State::Closed;
      } else if (node.kind == Kind::CursorOpen) {
        if (current != states.end() && current->second == State::Open)
          warn(use.origin, "cursor is already open: " + name);
        else if (hasContinueHandler[node.scope])
          // Control could resume at the next statement after a failed OPEN.
          states.erase(use.cursor);
        else
          states[use.cursor] = State::Open;
      } else {
        if (current != states.end() && current->second == State::Closed)
          warn(use.origin, "cursor is not open: " + name);
        if (node.kind == Kind::CursorClose)
          states[use.cursor] = State::Closed;
      }
      return true;
    }
    switch (node.kind) {
    case Kind::Block: {
      bool next=list(node.children,states);
      if (auto &exit=blockExits.at(node.scope);exit) {
        if (next) intersect(states,*exit);
        else states=std::move(*exit);
        exit.reset();
        next=true;
      }
      for (auto cursor : out.ast.scopes.at(node.scope).cursors) states.erase(cursor);
      // An EXIT handler can bypass any cursor operations left in this block.
      return next && (!hasExitHandler[node.scope] || invalidate(invalidate, id, states));
    }
    case Kind::If:
    case Kind::Case: {
      if (!charge(states.size())) return false;
      auto joined = states;
      bool reachable = list(node.otherwise, joined);
      const auto merge = [&](const auto &branch) {
        if (!charge(states.size())) return;
        auto path = states;
        if (!branch(path)) return;
        if (reachable) intersect(joined, path);
        else joined = std::move(path);
        reachable = true;
      };
      if (node.kind == Kind::If)
        merge([&](States &path) { return list(node.children, path); });
      else
        for (auto child : node.children)
          merge([&](States &path) { return self(self, child, path); });
      states = std::move(joined);
      return reachable && budget != 0;
    }
    case Kind::CaseWhen:
      return list(node.children, states);
    case Kind::Loop: case Kind::While: case Kind::Repeat: {
      for (auto child : node.children)
        if (!invalidate(invalidate, child, states)) return false;
      if (!charge(states.size())) return false;
      auto iteration = states;
      list(node.children, iteration);
      return budget != 0;
    }
    case Kind::MySqlHandler:
      return true;
    case Kind::MySqlSignal: case Kind::MySqlResignal:
      states.clear();
      return true;
    case Kind::Exit:
      if (node.blockTarget) {
        if (!charge(states.size()+1)) return false;
        auto &exit=blockExits.at(node.blockTarget);
        if (exit) intersect(*exit,states);
        else exit=states;
      }
      return false;
    case Kind::Return: case Kind::Continue: case Kind::FirebirdExit:
      return false;
    default:
      if (affectsSession(id)) states.clear();
      return true;
    }
  };
  States initial;
  visit(visit, out.ast.body, initial);
}

void checkPreparedRuntime(RoutineCompilation &out,const LanguageOptions &options) {
  using Kind=ProceduralKind;
  if (!out.ok() || (out.ast.dialect!=Dialect::MySQL && out.ast.dialect!=Dialect::MariaDB))
    return;
  const auto rootStatement=[](const ProceduralModelNode &node)->const ModelStatement * {
    return node.code.roots.empty()?nullptr:&node.code.at(node.code.roots.front()-1);
  };
  const auto containsPrepare=std::any_of(out.model.nodes.begin(),out.model.nodes.end(),[&](const auto &node) {
    const auto *query=rootStatement(node);
    return query && bool(query->prepared);
  });
  if (!containsPrepare) return;
  ScriptContext context(out.ast.dialect,nullptr);
  // Session handles can survive CALL, but the details are unknowable if
  // branches, loops or handlers reach an instruction by different paths.
  const auto visit=[&](auto &&self,std::uint32_t id)->bool {
    if (options.shouldStop && options.shouldStop()) throw CompilationAborted{};
    const auto &node=out.model.nodes.at(id);
    const auto &syntax=node.syntax;
    if (syntax.kind==Kind::Block) {
      const bool handlers=std::any_of(syntax.children.begin(),syntax.children.end(),[&](auto child) {
        return out.model.nodes.at(child).syntax.kind==Kind::MySqlHandler;
      });
      if (handlers) context.invalidate();
      else
        for (auto child:syntax.children)
          if (!self(self,child)) return false;
    } else if (syntax.kind==Kind::Sql) {
      const auto *query=rootStatement(node);
      if (!query) return true;
      if (query->prepared) {
        if (auto diagnostic=context.observe(node.code,query->id)) {
          if (diagnostic->code==DiagnosticCode::InvalidQueryShape &&
              out.runtimeDiagnostics.size()<std::max<std::size_t>(1,options.limits.diagnostics)) {
            diagnostic->code=DiagnosticCode::PreparedRuntime;
            diagnostic->range=syntax.expression;
            out.runtimeDiagnostics.push_back(std::move(*diagnostic));
          }
          context.invalidate();
        }
      } else if (query->kind==StatementKind::Call) context.invalidate();
    } else if (syntax.kind==Kind::Return || syntax.kind==Kind::Exit || syntax.kind==Kind::Continue) {
      return false;
    } else if (syntax.kind==Kind::If || syntax.kind==Kind::Case || syntax.kind==Kind::Loop ||
               syntax.kind==Kind::While || syntax.kind==Kind::Repeat ||
               syntax.kind==Kind::MySqlSignal || syntax.kind==Kind::MySqlResignal) {
      context.invalidate();
    }
    return true;
  };
  visit(visit,out.ast.body);
}
} // namespace quesail::sql::compiler::routine_detail
