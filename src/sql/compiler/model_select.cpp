#include "model_internal.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <functional>

namespace quesail::sql::compiler::model_detail {

auto Lowering::run(const ModelStatement &s, const Ctes &parentCtes, Frames outer,
              const ModelStatement::CTE *recursiveCte, bool commandBody,
              bool oracleSequenceProjection, Ctes *mySqlQueryCtes) -> QueryId {
    checkStop(c);
    if (detail::lowCompilerStack()) limit("insufficient stack for query lowering");
    if (++loweringDepth > c.options.limits.nesting)
      limit("query lowering depth limit exceeded");
    struct LeaveDepth {
      std::size_t &depth;
      ~LeaveDepth() { --depth; }
    } leaveDepth{loweringDepth};
    struct RestoreHistoricalRead {
      bool &active;
      bool enclosing;
      ~RestoreHistoricalRead() { active = enclosing; }
    } restoreHistoricalRead{names.cockroachHistoricalRead, names.cockroachHistoricalRead};
    names.cockroachHistoricalRead |= s.systemTime != 0;
    // A real subquery starts a new scope. Native MySQL visits parenthesized
    // query expressions and set operands in one unit, replacing its active
    // WITH list whenever it encounters another clause.
    Ctes ownCtes{parentCtes.visibleScope(), {}};
    auto &ctes = mySqlQueryCtes ? *mySqlQueryCtes : ownCtes;
    if (dialectSemanticTraits(activeProfile()).isNativeMySql) {
      mySqlQueryCtes = &ctes;
      if (!s.ctes.empty()) {
        ctes.local.clear();
        ++ctes.mySqlWithClauses;
      }
    }
    if (c.model.queries.size() >= c.options.limits.queries)
      limit("query count limit exceeded");
    ModelSelect m;
    m.id = static_cast<QueryId>(c.model.queries.size() + 1);
    c.model.queries.emplace_back(); // Reserve ID before descending; never
                                    // retain arena references.
    lowerSelectStatementHeader(c, parsed, s, m, catalog, names, loweringDepth,
                               [&](const auto &localName) { return localBinding(localName); }, findCstStatementByRange(c, s.origin));
    if ((dialectSemanticTraits(activeProfile()).usesScriptContextNames ||
         names.separateMySqlSchema || names.olapCatalogs) &&
        loweringDepth == 1)
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
        names = script->namesAtStatement(std::move(names));
    names.cockroachHistoricalRead |= bool(names.cockroachTransactionTimestamp);
    if (dialectSemanticTraits(c.dialect).isSqlServer && loweringDepth == 1) {
      auto language = c.options;
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
        script->applyLanguageOptions(language);
        const auto batch = script->namesAtStatement({});
        if (!batch.database.empty()) names.database = batch.database;
        names.sqlServerTables = batch.sqlServerTables;
        names.sqlServerScalars = batch.sqlServerScalars;
        names.sqlServerScalarsComplete = batch.sqlServerScalarsComplete;
      }
      names.sqlServerAnsiNulls = language.sqlServerAnsiNulls;
      names.synapseMultiColumnDistribution = language.synapseMultiColumnDistribution;
      names.sqlServerQuotedIdentifier = language.tsqlQuotedIdentifier();
      scalarDeclarationNames.clear();
      if (s.ext().sqlServerScalarDeclarations)
        for (const auto &declaration : *s.ext().sqlServerScalarDeclarations) {
          const auto &variable = declaration.binding.variable;
          if (!scalarDeclarationNames.insert(scalarNameKey(variable.name)).second)
            c.report(DiagnosticCode::DuplicateAlias, variable.origin,
                     "SQL Server variable is already declared in this statement: " + variable.name);
        }
    }
    if (s.ext().db2iLabel) m.mutExt().db2iLabel = lowerDb2iLabel(c, *s.ext().db2iLabel, names, catalog);
    m.context = names;
    if (s.ext().sqlAnywhereSetting)
      m.transactionEffect = s.ext().sqlAnywhereSetting->temporary ? TransactionEffect::NonTransactionalWithoutCommit
                                                            : TransactionEffect::ImplicitCommit;
    if (s.ext().sqlAnywhereVariable) {
      const auto &variable = *s.ext().sqlAnywhereVariable;
      m.mutExt().sqlAnywhereVariable = variable;
      m.transactionEffect = variable.database && variable.action != SqlAnywhereVariableAction::Assign
          ? TransactionEffect::ImplicitCommit : TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (const auto *maintenance = s.ext<BasicNetezzaMaintenance<QualifiedName, NamePart>>()) {
      const auto &command = *maintenance;
      auto &out = m.emplaceExt<BasicNetezzaMaintenance<std::vector<std::string>, std::string>>();
      out.table = qualified(c, command.table);
      for (const auto &column : command.columns) out.columns.push_back(identifier(c, column));
      out.groom = command.groom;
      out.reclaim = command.reclaim;
      out.backupSet = command.backupSet;
      out.origin = command.origin;
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    }
    if (s.ext().sqlAnywhereCursor) m.mutExt().sqlAnywhereCursor = *s.ext().sqlAnywhereCursor;
    if (s.ext().sqlServerScalarDeclarations) {
      auto declarations = std::make_shared<std::vector<ModelSqlServerScalarDeclaration>>();
      declarations->reserve(s.ext().sqlServerScalarDeclarations->size());
      for (std::size_t i = 0; i < s.ext().sqlServerScalarDeclarations->size(); ++i) {
        const auto &syntax = s.ext().sqlServerScalarDeclarations->at(i);
        auto type = syntax.type;
        auto resolved = resolveDeclaredType(type, activeProfile(), TypeUse::Declaration);
        const auto base = type.name.size() == 1 ? asciiUpper(type.name.front()) : std::string{};
        if (!resolved.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, type.origin, resolved.error);
        else if (base == "TEXT" || base == "NTEXT" || base == "IMAGE")
          c.report(DiagnosticCode::InvalidQueryShape, type.origin,
                   "SQL Server scalar variables cannot use TEXT, NTEXT or IMAGE");
        resolved.type.nullability = Nullability::Nullable;
        const auto object = catalog && resolved.type.family == TypeFamily::Unknown
            ? catalog->findSqlServerType(names, type.name) : std::nullopt;
        auto tableType = object ? object->sqlServerTableType : nullptr;
        if (tableType && s.arguments[i])
          c.report(DiagnosticCode::InvalidQueryShape, parsed.expression(s.arguments[i]).origin,
                   "a declared table variable cannot have a scalar initializer");
        if (tableType && (!type.arguments.empty() || !type.modifiers.empty()))
          c.report(DiagnosticCode::InvalidQueryShape, type.origin, "a table type takes no type arguments");
        declarations->push_back({{syntax.binding.variable, std::make_shared<const SqlType>(std::move(resolved.type))},
                                 std::move(type), std::move(tableType)});
      }
      m.mutExt().sqlServerScalarDeclarations = std::move(declarations);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.ext().sqlServerScalarAssignment) {
      m.mutExt().sqlServerScalarAssignment = lowerSqlServerAssignment(*s.ext().sqlServerScalarAssignment);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (loweringDepth > 1)
      m.context.environment = SemanticEnvironment::Sql;
    m.distinct = s.distinct;
    m.catalogChecked = catalog && catalog->current() && !tiDbHistoricalRead(m.context.tiDbReadContext) &&
        !m.context.cockroachHistoricalRead && !s.ext().oracleRoutineLink && !s.ext().oracleCloseLink;
    if (s.ext().dorisIndexPolicy) {
      auto policy = std::make_shared<ModelDorisIndexPolicy>();
      static_cast<BasicDorisIndexPolicy<std::string> &>(*policy) = *s.ext().dorisIndexPolicy;
      chargeColumns(policy->properties.size());
      if (!policy->validFor(s.kind, c.options.extension))
        c.report(DiagnosticCode::InvalidQueryShape, policy->origin, "倒排索引组件与操作不匹配");
      else if (s.kind == StatementKind::DorisCreateIndexPolicy)
        detail::lowerDorisPipeline(c, *policy, m.catalogChecked ? catalog : nullptr, [&] { chargeColumns(1); });
      m.mutExt().dorisIndexPolicy = std::move(policy);
      // The policy registry is separate from ordinary relation metadata.
      m.catalogChecked = false;
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.ext().dorisIndexBuild) {
      auto build = std::make_shared<ModelDorisIndexBuild>();
      static_cast<BasicDorisIndexBuild<std::string> &>(*build) = *s.ext().dorisIndexBuild;
      if (!build->validFor(s.kind, c.options.extension))
        c.report(DiagnosticCode::InvalidQueryShape, build->origin, "索引构建任务与目标方言或选择范围不匹配");
      else if (m.catalogChecked) {
        const auto table = catalog->findTable(names, build->table);
        const bool complete = catalog->tableLookupComplete(names, build->table);
        if (!table && complete)
          c.report(DiagnosticCode::UnknownTable, build->tableRange, "找不到索引构建所属的表");
        else if (table && table->kindKnown && table->kind == ObjectKind::View && complete)
          c.report(DiagnosticCode::InvalidQueryShape, build->tableRange, "普通视图不能作为索引构建目标");
        if (build->index) {
          build->keyColumns = catalog->tableIndexKeys(names, build->table, *build->index);
          chargeColumns(build->keyColumns.size());
        }
        // A relation snapshot cannot prove job or partition membership.
        // An unknown index key is not proof that the index is missing.
        m.catalogChecked = complete && table && !build->keyColumns.empty() && build->partitions.empty();
      }
      m.mutExt().dorisIndexBuild = std::move(build);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.ext().postgresPublication) {
      m.mutExt().postgresPublication = lowerPgPublication(c, *s.ext().postgresPublication, names, catalog,
          [&](const auto &predicateScope) { return run(predicateScope); });
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.ext().spannerChangeStream) {
      m.mutExt().spannerChangeStream = std::make_shared<const ModelSpannerStream>(
          lowerSpannerChangeStream(c, *s.ext().spannerChangeStream, names, catalog));
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    }
    if (s.ext().postgresSubscription) {
      m.mutExt().postgresSubscription = lowerPgSubscription(c, *s.ext().postgresSubscription);
      m.transactionEffect = pgSubscriptionEffect(*m.ext().postgresSubscription);
    }
    if (s.ext().postgresReindex) {
      m.mutExt().postgresReindex = lowerPgReindex(c, *s.ext().postgresReindex, names, catalog);
      const auto &command = *m.ext().postgresReindex;
      const auto target = command.target;
      m.transactionEffect = command.usesConcurrentRebuild() || command.partitionedTarget ||
          (target != PgReindexTarget::Index && target != PgReindexTarget::Table)
          ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
    }
    if (s.ext().postgresCluster) {
      auto cluster = std::make_shared<ModelPgCluster>(*s.ext().postgresCluster);
      if (cluster->table.size() == 3 && !names.database.empty() && cluster->table.front() != names.database)
        c.report(DiagnosticCode::InvalidQueryShape, cluster->tableOrigin, "CLUSTER can only target the current database");
      if (!cluster->table.empty() && catalog && catalog->current()) {
        const auto table = catalog->findTable(names, cluster->table);
        if (!table && catalog->tableLookupComplete(names, cluster->table))
          c.report(DiagnosticCode::UnknownTable, cluster->tableOrigin, "unknown PostgreSQL CLUSTER relation");
        if (table && table->kindKnown && table->kind != ObjectKind::Table && table->kind != ObjectKind::MaterializedView)
          c.report(DiagnosticCode::InvalidQueryShape, cluster->tableOrigin, "CLUSTER requires a table or materialized view");
        cluster->partitioned = table && table->postgresPartitionStrategy &&
            table->postgresPartitionStrategy != PgPartitionStrategy::Unpartitioned;
        if (cluster->partitioned) {
          if (!c.options.postgresAtLeast(15))
            c.report(DiagnosticCode::UnsupportedVersion, cluster->tableOrigin,
                     "CLUSTER on a partitioned table requires PostgreSQL 15 or later");
          else if (!cluster->index)
            c.report(DiagnosticCode::InvalidQueryShape, cluster->tableOrigin,
                     "CLUSTER on a partitioned table requires USING an index");
        }
      }
      m.transactionEffect = cluster->table.empty() || cluster->partitioned ?
          TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
      m.mutExt().postgresCluster = std::move(cluster);
    }
    if (s.ext().postgresRepack) {
      m.mutExt().postgresRepack = lowerPgRepack(c, *s.ext().postgresRepack, names, catalog);
      const auto &command = *m.ext().postgresRepack;
      m.transactionEffect = command.table.empty() || command.partitionedTarget || command.settings.analyze.value_or(false) ||
          command.settings.concurrently.value_or(false)
          ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
    }
    if (s.ext().postgresExtension) {
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validatePostgresExtension(c, m, catalog);
    }
    if (s.ext().postgresPrivilege) {
      m.mutExt().postgresPrivilege = lowerPostgresPrivilege(c, *s.ext().postgresPrivilege);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validatePostgresPrivilege(c, m, catalog);
    }
    if (s.ext().oraclePrivilege) {
      m.mutExt().oraclePrivilege = lowerOraclePrivilege(c, *s.ext().oraclePrivilege);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      validateOraclePrivilege(c, m, catalog);
    }
    if (s.ext().sqlServerPermission) {
      m.mutExt().sqlServerPermission = lowerSqlServerPermissions(c, *s.ext().sqlServerPermission);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validateSqlServerPermissions(c, m, catalog);
    }
    if (s.ext().mySqlPrivilege) {
      m.mutExt().mySqlPrivilege = lowerMySqlPrivilege(c, *s.ext().mySqlPrivilege);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      validateMySqlPrivilege(c, m, catalog);
    }
    if (s.ext().mySqlAccount) {
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.ext().mySqlReplication) {
      if (s.ext().mySqlReplication->action != MySqlReplicationAction::PurgeBinaryLogs)
        m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.ext().tiDbRecovery) {
      using Action = TiDbRecoveryAction;
      const auto &recovery = *s.ext().tiDbRecovery;
      m.mutExt().tiDbRecovery = recovery;
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      if (m.catalogChecked && !recovery.historicalName.empty()) {
        auto destination = recovery.historicalName;
        if (recovery.newName) destination.back() = *recovery.newName;
        bool exists = false;
        if (recovery.action == Action::FlashbackDatabase) {
          const auto databases = catalog->listObjects(names, CatalogObjectKind::Database, 1024);
          exists = std::any_of(databases.begin(), databases.end(), [&](const auto &database) {
            return catalog->relationNameEquals(database.name, destination.back());
          });
        } else {
          exists = bool(catalog->findTable(names, destination));
        }
        if (exists)
          c.report(DiagnosticCode::InvalidQueryShape, recovery.destinationOrigin.end ? recovery.destinationOrigin : recovery.origin,
                   "TiDB recovery destination already exists: " + destination.back());
      }
    }
    if (!outer.empty()) {
      m.scope.parent = outer.back().query->id;
      m.scope.parentTables = outer.back().visible;
    }
    RestoreNamespace restoreNamespace{names, {}, {}};
    std::shared_ptr<ModelTrigger> trigger;
    Ctes derbyTriggerTables;
    std::string triggerSchema;
    lowerTriggerBlock(s, m, trigger, derbyTriggerTables, triggerSchema, restoreNamespace);
    std::unordered_map<ExprId, ExprId> ids{{0, 0}};
    std::vector<ExprId> ordered;
    auto work = expressionInputs(s);
    while (!work.empty()) {
      auto id = work.back();
      work.pop_back();
      if (!id || !ids.emplace(id, 0).second)
        continue;
      ordered.push_back(id);
      if ((ordered.size() & 255u) == 0)
        checkStop(c);
      for (auto child : parsed.expression(id).operands)
        work.push_back(child);
    }
    std::sort(ordered.begin(), ordered.end());
    // Resolving a named window adds forward AST edges to its later definition.
    // Lower every operand first while preserving source-ID order where
    // possible.
    std::vector<ExprId> topological;
    std::unordered_map<ExprId, unsigned char> visited;
    for (auto root : ordered) {
      std::vector<std::pair<ExprId, bool>> stack{{root, false}};
      while (!stack.empty()) {
        auto [id, exit] = stack.back();
        stack.pop_back();
        if (exit) {
          visited[id] = 2;
          topological.push_back(id);
          continue;
        }
        if (visited[id] == 2)
          continue;
        if (visited[id] == 1) {
          c.report(DiagnosticCode::InvalidQueryShape,
                   parsed.expression(id).origin, "cyclic expression dependency");
          throw CompilationAborted{};
        }
        visited[id] = 1;
        stack.push_back({id, true});
        const auto &operands = parsed.expression(id).operands;
        for (auto it = operands.rbegin(); it != operands.rend(); ++it)
          if (*it)
            stack.push_back({*it, false});
        if ((visited.size() & 255u) == 0)
          checkStop(c);
      }
    }
    ordered = std::move(topological);
    PendingExpressions pendingQueries;
    std::map<std::vector<std::string>, std::optional<bool>> mariaDbSequenceTypes;
    std::unordered_set<ExprId> tableArguments;
    if (names.sqlServerTables) {
      const auto allowTableArgument = [&](ExprId id) {
        if (!id) return;
        if (parsed.expression(id).kind == ExprKind::NamedArgument) id = parsed.expression(id).operands.front();
        if (parsed.expression(id).kind == ExprKind::OutputArgument) id = parsed.expression(id).operands.front();
        const auto &value = parsed.expression(id);
        if (value.kind == ExprKind::Parameter && sqlServerLocalTable(names, value.value))
          tableArguments.insert(id);
      };
      if (s.ext().sqlServerExecute) {
        const auto first = s.ext().sqlServerExecute->spExecuteSql ? std::min<std::size_t>(2, s.arguments.size()) : 0;
        for (std::size_t index = first; index < s.arguments.size(); ++index)
          allowTableArgument(s.arguments[index]);
      }
      for (const auto id : ordered) {
        const auto &expression = parsed.expression(id);
        // A native SQL Server user-defined function is schema-qualified.
        if (expression.kind == ExprKind::Call && expression.name.size() > 1)
          for (const auto operand : expression.operands) allowTableArgument(operand);
      }
    }
    m.expressions.emplace_back();
    for (auto id : ordered) {
      if ((id & 255u) == 0)
        checkStop(c);
      const auto &e = parsed.expression(id);
      ModelExpression out = e;
      out.operands.clear();
      out.operands.reserve(e.operands.size());
      out.kind = c.options.extension == SqlExtension::H2Oracle && e.kind == ExprKind::String && e.value.empty()
          ? ExprKind::Null : e.kind;
      if (e.kind == ExprKind::MySqlUserVariableAssignment) {
        const auto &assigned = parsed.expression(e.operands.front());
        if (assigned.kind == ExprKind::Row)
          c.report(DiagnosticCode::InvalidQueryShape, assigned.origin, "a user variable assignment requires one value");
        if (s.ddl && (s.ddl->object == ObjectKind::Table || s.ddl->object == ObjectKind::Index))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "a stored MySQL table or index expression cannot assign a user variable");
        if (mysqlExpressionWrites.size() < mySqlTrackedUserVariables && mysqlWrittenNames.insert(e.value).second)
          mysqlExpressionWrites.push_back({e.value, e.origin});
      }
      if (catalog && (out.kind == ExprKind::Cast || out.kind == ExprKind::TypeAnnotation) && out.castType &&
          hasFeatureGrammar(activeProfile(), SqlFeature::PostgresUserTypes)) {
        const auto resolved = resolveDeclaredType(*out.castType, activeProfile(), TypeUse::Cast);
        if (!resolved.type.opaqueName.empty())
          if (const auto object = catalog->findPostgresType(names, resolved.type.opaqueName);
              object && object->postgresType) {
              setPostgresComposite(out, object->postgresType->composite, resolved.type);
              const auto &input = parsed.expression(e.operands.front());
              if (!out.castType->arrayDimensions && object->postgresType->enumeration && input.kind == ExprKind::String &&
                  !object->postgresType->enumValues.count(input.value))
                c.report(DiagnosticCode::InvalidQueryShape, input.origin, "value is not a label of " + object->name);
              if (out.postgresOrEmpty().compositeResult && !out.postgresOrEmpty().compositeArray && input.kind == ExprKind::Row &&
                  input.operands.size() != out.postgresOrEmpty().compositeResult->columns.size())
                c.report(DiagnosticCode::InvalidQueryShape, input.origin, "row width does not match composite type " + object->name);
          }
      }
      if (out.ext && out.ext->parseNameRanges) {
        if (((dialectSemanticTraits(c.dialect).isTrino || c.options.extension == SqlExtension::ClickHouse) &&
             e.kind == ExprKind::Name && e.name.size() > 1) || e.kind == ExprKind::TrinoRowField) {
          if (c.options.extension == SqlExtension::ClickHouse) out.clickHouseMut().nameRanges = out.ext->parseNameRanges;
          else out.dialectMut().trinoNameRanges = out.ext->parseNameRanges;
        }
        out.ext->parseNameRanges.reset();
      }
      const auto &redshift = m.context.redshiftSuperSettings;
      if (redshift && e.kind == ExprKind::Name && e.name.size() > 1 && redshift->caseSensitiveAttributes)
        out.dialectMut().redshiftSourcePath = std::make_shared<const std::vector<std::string>>(e.name);
      const bool keepLambdaRaw = e.duckDbOrEmpty().lambdaBodyName;
      if (keepLambdaRaw) out.duckDbMut().lambdaBodyName = false;
      else for (std::size_t i = 0; i < out.name.size(); ++i)
        out.name[i] = canonicalIdentifier(c.dialect, out.name[i],
            i < out.nameQuoted.size() && out.nameQuoted[i] &&
            (c.options.extension != SqlExtension::Redshift ||
             (redshift && redshift->caseSensitiveIdentifiers)));
      if (redshift && e.kind == ExprKind::String && e.name.size() == 1) {
        const bool preserve = (!e.nameQuoted.empty() && e.nameQuoted.front()) ? redshift->caseSensitiveIdentifiers : redshift->caseSensitiveAttributes;
        out.value = canonicalIdentifier(c.dialect, std::move(out.value), preserve);
        out.name.clear();
        out.nameQuoted.clear();
      }
      if (out.kind == ExprKind::SequenceValue && dialectSemanticTraits(c.dialect).isMariaDb && catalog && c.options.mariaDbAtLeast(11, 5)) {
        std::optional<bool> storageUnsigned;
        if (const auto found = mariaDbSequenceTypes.find(out.name); found != mariaDbSequenceTypes.end()) {
          storageUnsigned = found->second;
        } else {
          if (const auto storage = catalog->findMariaDbSequenceType(m.context, out.name);
              storage && storage->family == TypeFamily::Integer)
            storageUnsigned = storage->unsignedInteger;
          if (mariaDbSequenceTypes.size() < 128) mariaDbSequenceTypes.emplace(out.name, storageUnsigned);
        }
        if (storageUnsigned)
          try {
            out.sqlType = c.model.types.intern(mariaDbSequenceResultType(c.options, storageUnsigned),
                                               c.options.limits.types);
          } catch (const std::length_error &error) {
            limit(error.what());
          }
      }
      if (c.options.extension == SqlExtension::MariaDbOracle && out.kind == ExprKind::Name && out.name.size() >= 2 && out.name.size() <= 3 && !out.nameQuoted.back() && (out.name.back() == "NEXTVAL" || out.name.back() == "CURRVAL")) { out.value = std::move(out.name.back()); out.name.pop_back(); out.nameQuoted.pop_back(); out.kind = ExprKind::SequenceValue; out.type = ValueType::Integer; }
      if (dialectSemanticTraits(c.dialect).isH2) {
        const bool explicitSequence = out.kind == ExprKind::SequenceValue;
        const bool qualifiedSequence = supportsH2ModeFeature(c.options.extension, H2ModeFeature::SequencePseudoColumn) &&
            out.kind == ExprKind::Name && out.name.size() >= 2 && out.name.size() <= 3 &&
            !out.nameQuoted.back() && (out.name.back() == "NEXTVAL" || out.name.back() == "CURRVAL");
        if (explicitSequence || qualifiedSequence)
          if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
            auto name = out.name;
            if (qualifiedSequence) name.pop_back();
            const auto sequence = script->findH2Sequence(names, name);
            if (sequence.type) {
              if (qualifiedSequence) {
                out.value = std::move(out.name.back());
                out.name.pop_back();
                out.nameQuoted.pop_back();
                out.kind = ExprKind::SequenceValue;
              }
              try {
                out.sqlType = c.model.types.intern(*sequence.type, c.options.limits.types);
              } catch (const std::length_error &error) {
                limit(error.what());
              }
            } else if (explicitSequence && sequence.dropped) {
              c.report(DiagnosticCode::InvalidQueryShape, out.origin, "H2 sequence is absent from the script catalog");
            }
          }
      }
      if (dialectSemanticTraits(c.dialect).isSqlServerOrOracle && e.kind == ExprKind::String) {
        const auto raw = c.source.slice(e.origin);
        if (!raw.empty() && (raw.front() == 'N' || raw.front() == 'n'))
          out.extraMut().unicodeString = true;
      }
      if (e.oracleOrEmpty().routineLink) m.catalogChecked = false;
      for (auto operand : e.operands)
        out.operands.push_back(ids.at(operand));
      if (const auto &cols = out.duckDbOrEmpty().columns; cols && cols->wildcard) {
        auto selector = std::make_shared<DuckDbColumnSelection<ModelProjection>>(*cols);
        auto wildcard = std::make_shared<ModelProjection>(*cols->wildcard);
        wildcard->expression = ids.at(wildcard->expression);
        for (auto &replacement : wildcard->replacements)
          replacement.expression = ids.at(replacement.expression);
        selector->wildcard = std::move(wildcard);
        out.duckDbMut().columns = std::move(selector);
      }
      if (e.oracleOrEmpty().iteratorCursor)
        out.oracleMut().iteratorRow = e.oracleOrEmpty().iteratorCursor->row;
      out.type = literalType(out);
      if (c.options.extension == SqlExtension::EdbAdvancedServer && s.hierarchy && s.hierarchy->connectBy &&
          out.kind == ExprKind::Name && out.name.size() == 1 && !out.nameQuoted.front() && out.name.front() == "level") {
        out.kind = ExprKind::HierarchyValue;
        out.value = "LEVEL";
        out.name.clear();
        out.nameQuoted.clear();
        out.type = ValueType::Integer;
      }
      if (s.ext().mySqlQueryGroup && out.kind == ExprKind::Name && out.name.size() > 1)
        c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                 "outer ORDER BY cannot use a table qualifier from the parenthesized query");
      if (const auto newRow = mySqlTransitionRow(m.context, out)) {
        const auto &rows = *m.context.mySqlTriggerRows;
        out.localSymbol = *newRow ? rows.newSymbol : rows.oldSymbol;
        out.extraMut().localRecordMember = true;
        out.extraMut().localRecordMembers = 1;
        out.extraMut().localRecord = rows.definition;
        if (!out.localSymbol) {
          c.report(DiagnosticCode::InvalidQueryShape, e.nameRange(0),
                   *newRow ? "this trigger event has no NEW row" : "this trigger event has no OLD row");
        } else if (rows.definition) {
          const auto field = asciiUpper(out.name.back());
          const auto &columns = rows.definition->columns;
          const auto found = std::find_if(columns.begin(), columns.end(), [&](const auto &column) {
            return asciiUpper(column.name) == field;
          });
          if (found != columns.end()) {
            out.name.back() = found->name;
            out.type = found->type;
          } else if (rows.definition->complete) {
            c.report(DiagnosticCode::UnknownColumn, e.nameRange(e.name.size() - 1),
                     "column not found in MySQL trigger row: " + out.name.back());
          }
        }
      } else if (!out.clickHouseOrEmpty().substitution && !out.duckDbOrEmpty().lambdaSymbol && !out.oracleOrEmpty().iteratorSymbol &&
                 (out.kind == ExprKind::Name || out.kind == ExprKind::Parameter ||
          (dialectSemanticTraits(c.dialect).isSqlAnywhere && out.kind == ExprKind::Variable) ||
          (dialectSemanticTraits(c.dialect).isPostgres && out.kind == ExprKind::Star && !out.name.empty()))) {
        const bool firebirdPsql = dialectSemanticTraits(c.dialect).isFirebird && c.names.firebirdPsql;
        const bool damengTriggerField = dialectSemanticTraits(c.dialect).isOracle &&
            m.context.damengTrigger != DamengTriggerContext::None &&
            out.kind == ExprKind::Parameter && out.name.size() == 2;
        const bool firebirdSqlColumn = firebirdPsql && out.kind == ExprKind::Name &&
            m.context.environment == SemanticEnvironment::Sql;
        auto spelling = out.kind == ExprKind::Parameter && !firebirdPsql && !damengTriggerField
                            ? std::vector<std::string>{out.value}
                            : out.name;
        spelling = canonicalLocalName(std::move(spelling), activeProfile());
        if (!firebirdSqlColumn && out.kind != ExprKind::Star)
          if (const auto *local = localBinding(spelling)) {
            out.localSymbol = local->symbol;
            out.type = local->type;
            out.oracleMut().collectionValue = local->oracleCollection;
          }
        if (!out.localSymbol && spelling.size() > 1 && dialectSemanticTraits(c.dialect).isOracle) {
          for (std::size_t base = std::min<std::size_t>(2, spelling.size() - 1); base > 0; --base) {
            const std::vector<std::string> prefix(spelling.begin(), spelling.begin() + base);
            const auto *record = localBinding(prefix, true);
            if (!record) continue;
            const auto field = findProceduralRecordField(
                record->recordDefinition, spelling.begin() + base, spelling.end(),
                catalog && catalog->columnNameEquals("a", "A"));
            out.extraMut().localRecord = field.owner;
            if (!field.missing) {
              out.localSymbol = record->symbol;
              out.extraMut().localRecordMember = true;
              out.extraMut().localRecordMembers = static_cast<std::uint8_t>(spelling.size() - base);
              out.type = field.column ? field.column->type : ValueType::Unknown;
              if (field.column) out.oracleMut().collectionValue = field.column->oracleCollection;
            }
            break;
          }
        } else if (!out.localSymbol && spelling.size() > 1) {
          const auto field = spelling.back();
          spelling.pop_back();
          if (const auto *record = localBinding(spelling, true)) {
            out.extraMut().localRecord = record->recordDefinition;
            const auto *definition = out.extraOrEmpty().localRecord.get();
            const ColumnDefinition *column = nullptr;
            if (definition && out.kind != ExprKind::Star) {
              const bool mariaDb = dialectSemanticTraits(c.dialect).isMariaDb;
              if (mariaDb) {
                const auto expected = asciiUpper(field);
                for (const auto &candidate : definition->columns)
                  if (asciiUpper(candidate.name) == expected) {
                    column = &candidate;
                    break;
                  }
                if (column) out.name.back() = column->name;
              } else if (catalog && catalog->columnNameEquals("a", "A")) {
                for (const auto &candidate : definition->columns)
                  if (catalog->columnNameEquals(candidate.name, field)) {
                    column = &candidate;
                    break;
                  }
              } else {
                for (const auto &candidate : definition->columns)
                  if (candidate.name == field) {
                    column = &candidate;
                    break;
                  }
              }
            }
            if (column || out.kind == ExprKind::Star || !definition || !definition->complete) {
              out.localSymbol = record->symbol;
              out.extraMut().localRecordMember = true;
              out.type = column ? column->type : ValueType::Unknown;
            }
          }
        }
        if (damengTriggerField && !out.localSymbol)
          c.report(DiagnosticCode::UnknownColumn, out.extraOrEmpty().localRecord ? e.nameRange(e.name.size() - 1) : e.nameRange(0),
                   out.extraOrEmpty().localRecord ? "field not found in trigger row: " + out.name.back()
                                   : "unavailable trigger row: " + out.name.front());
      }
      if (out.kind == ExprKind::Name && !out.localSymbol && out.name.size() == 1 && m.context.mySqlTriggerRows &&
          featureStatus(c.dialect, c.options, SqlFeature::MariaDbTriggerEvents) == FeatureStatus::Available) {
        const auto predicate = asciiUpper(out.name.front());
        for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete}) {
          if (predicate != mariaDbTriggerPredicateName(event)) continue;
          if (!(m.context.mySqlTriggerRows->events & triggerEventBit(event)))
            c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                     predicate + " requires a corresponding event in this trigger definition");
          out.kind = ExprKind::MariaDbTriggerPredicate;
          out.value = predicate;
          out.name.clear();
          out.nameQuoted.clear();
          out.type = ValueType::Boolean;
          break;
        }
      }
      if (dialectSemanticTraits(c.dialect).isYdb && out.kind == ExprKind::Parameter) {
        const auto *script = dynamic_cast<const ScriptContext *>(catalog);
        const auto *type = script ? script->ydbParameterType(out.value) : nullptr;
        if (type) {
          out.sqlType = c.model.types.intern(*type);
          out.type = valueCategory(*type);
        } else
          c.report(DiagnosticCode::UnknownParameter, out.origin, "undeclared YDB query parameter: " + out.value);
      }
      if (dialectSemanticTraits(c.dialect).isSqlServer && out.kind == ExprKind::Parameter && !out.localSymbol &&
          !out.value.empty() && out.value.front() == '@' && !tableArguments.count(id)) {
        if (sqlServerLocalTable(names, out.value))
          c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                   "table variable cannot be used as a scalar expression: " + out.value);
        else
          out.sqlServerMut().scalar = resolveSqlServerScalar(out.value, out.origin);
      }
      if (dialectSemanticTraits(c.dialect).isOracle && out.kind == ExprKind::Name && !out.localSymbol && !out.oracleOrEmpty().iteratorSymbol &&
          c.names.environment != SemanticEnvironment::Sql &&
          std::any_of(c.names.routines.begin(), c.names.routines.end(), [&](const auto &candidate) {
            return !candidate.procedure && !candidate.oracleRecordType &&
                oracleLocalRoutineMatches(candidate, out.name);
          }))
        out.kind = ExprKind::Call;
      if (e.kind == ExprKind::Case && e.extraOrEmpty().implicitCaseElse) {
        ModelExpression null;
        null.kind = ExprKind::Null;
        null.type = ValueType::Null;
        null.origin = {e.origin.end, e.origin.end};
        out.operands.push_back(static_cast<ExprId>(m.expressions.size()));
        m.expressions.push_back(std::move(null));
      }
      ids[id] = static_cast<ExprId>(m.expressions.size());
      if (e.query)
        pendingQueries.queries[ids[id]] = e.query;
      if (isDorisGrammar(c.options.extension) && out.kind == ExprKind::Name &&
          e.name.size() > 1 && e.name.size() == out.name.size())
        pendingQueries.dorisPaths.emplace(ids[id], exprNameAsQualified(e));
      if (dialectSemanticTraits(c.dialect).isSqlServer) {
        if (out.kind == ExprKind::Call && (e.name.size() == 2 || e.name.size() == 3))
          pendingQueries.sqlServerReceivers.emplace(ids[id],
              SourceRange{e.origin.begin, e.nameRange(e.name.size() - 2).end});
        prepareSqlServerMethodType(m, out);
      }
      m.expressions.push_back(std::move(out));
    }
    m.mutExt().sqlAnywhereStartAt = ids.at(s.ext().sqlAnywhereStartAt);
    m.mutExt().cubridOrderFilter = ids.at(s.ext().cubridOrderFilter);
    if (s.ext().cubridIndexHints) {
      auto &hints = m.mutExt().cubridIndexHints.emplace();
      hints.origin = s.ext().cubridIndexHints->origin;
      hints.mode = s.ext().cubridIndexHints->mode;
      for (const auto &index : s.ext().cubridIndexHints->indexes) {
        auto limit = index.keyLimit;
        limit.count = ids.at(limit.count);
        limit.offset = ids.at(limit.offset);
        hints.indexes.push_back({index.name, index.disposition, limit, index.origin});
      }
    }
    const auto lowerOrder = [&](OrderItem order) {
      order.expression = ids.at(order.expression);
      if (order.clickHouseFill) {
        auto fill = std::make_shared<ClickHouseOrderFill>(*order.clickHouseFill);
        fill->from = ids.at(fill->from);
        fill->to = ids.at(fill->to);
        fill->step = ids.at(fill->step);
        fill->staleness = ids.at(fill->staleness);
        order.clickHouseFill = std::move(fill);
      }
      return order;
    };
    if (s.ext().clickHouseInterpolation) {
      auto interpolation = std::make_shared<ClickHouseInterpolation>(*s.ext().clickHouseInterpolation);
      for (auto &item : interpolation->items) {
        item.target = ids.at(item.target);
        item.expression = ids.at(item.expression);
      }
      m.mutExt().clickHouseInterpolation = std::move(interpolation);
    }
    const auto bindFill = [&](const Visible &scope, const Frames &frames,
                              const std::shared_ptr<const Shape> &shape) {
      const auto bindOperand = [&](ExprId id) {
        bind(m, id, scope, true, ctes, frames, pendingQueries, shape, 1, false, true);
      };
      for (const auto &order : m.orderBy)
        if (const auto &fill = order.clickHouseFill)
          for (const auto id : {fill->from, fill->to, fill->step, fill->staleness})
            bindOperand(id);
      if (m.ext().clickHouseInterpolation)
        for (const auto &item : m.ext().clickHouseInterpolation->items) {
          bindOperand(item.target);
          bindOperand(item.expression);
        }
    };
    if(s.package)lowerPackage(m,*s.package,ids);
    if (s.ext().sqlServerOutput) {
      auto &output = *m.mutExt().sqlServerOutput;
      output.rowName = ids.at(output.rowName);
      output.rootName = ids.at(output.rootName);
      output.schemaNamespace = ids.at(output.schemaNamespace);
      using Mode = SqlServerOutputMode;
      if (c.options.extension == SqlExtension::FabricWarehouse && isSqlServerJsonOutput(output.mode) && loweringDepth > 1)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "Fabric Warehouse FOR JSON must be the outermost query operator");
      if (output.mode == Mode::Browse && (s.setOperation || loweringDepth > 1))
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "FOR BROWSE requires a top-level SELECT without a set operator");
      if (output.mode != Mode::Browse && s.setOperation && loweringDepth > 1)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "use a wrapping SELECT to serialize a nested SQL Server set operation");
      if (output.mode == Mode::JsonAuto && !s.setOperation && s.tables.empty())
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "FOR JSON AUTO requires at least one table in FROM");
      if (output.elements != XmlElementPolicy::None && output.mode == Mode::XmlExplicit)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin, "FOR XML EXPLICIT does not use the ELEMENTS directive");
      if ((output.xmlSchema && output.mode != Mode::XmlAuto && output.mode != Mode::XmlRaw) ||
          (output.xmlData && output.mode == Mode::XmlPath) || (output.xmlData && output.xmlSchema))
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "XML output schema directives are incompatible with this mode or each other");
    }
    for (const auto &p : s.projections) {
      const auto expression=ids.at(p.expression);
      const bool hasAlias = p.aliasOrigin.end > p.aliasOrigin.begin || !p.alias.empty();
      auto alias = hasAlias ? p.alias : std::string{};
      if (!hasAlias && dialectSemanticTraits(c.dialect).isPostgres) {
        auto field=expression;
        bool collated = false;
        while (m.expressions.at(field).kind == ExprKind::Subscript ||
               m.expressions.at(field).kind == ExprKind::Collate) {
          collated = collated || m.expressions.at(field).kind == ExprKind::Collate;
          field = m.expressions.at(field).operands.front();
        }
        const auto &base=m.expressions.at(field);
        if (collated && base.kind == ExprKind::Call && !base.name.empty()) alias = base.name.back();
        else if (base.kind == ExprKind::AtTimeZone && c.options.extension != SqlExtension::DuckDb) alias = "timezone";
        else if (base.kind==ExprKind::ArrayConstructor) alias="array";
        else if (field!=expression && base.kind==ExprKind::Name && !base.name.empty()) alias=base.name.back();
        else if (field==expression && base.kind==ExprKind::Call &&
                 !base.name.empty() && base.name.back()=="generate_series") alias=base.name.back();
      }
      ModelProjection projection = p;
      projection.expression = expression;
      for (auto &replacement : projection.replacements)
        replacement.expression = ids.at(replacement.expression);
      projection.alias = std::move(alias);
      projection.implicitAlias = !hasAlias && !projection.alias.empty();
      if (p.sqlServerAssignment) projection.sqlServerAssignment = lowerSqlServerAssignment(*p.sqlServerAssignment);
      m.projections.push_back(std::move(projection));
    }
    if (m.sqlServerAssignsFromSelect()) {
      const auto origin = m.projections.front().sqlServerAssignment->variable.origin;
      if (loweringDepth != 1 || s.setOperation || s.target || s.ext().sqlServerOutput)
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "SQL Server variable assignments require a standalone SELECT without a set operation, INTO or FOR output");
      std::unordered_set<std::string> written;
      for (const auto &projection : m.projections) {
        const auto &variable = projection.sqlServerAssignment->variable;
        if (!written.insert(scalarNameKey(variable.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, variable.origin,
                   "SQL Server SELECT assigns the same variable more than once: " + variable.name);
      }
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (!s.ext().clickHouseScalars.empty()) {
      ctes.scalars = std::make_unique<std::unordered_map<std::string, Ctes::Scalar>>();
      for (const auto &item : s.ext().clickHouseScalars) {
        checkStop(c);
        auto name = item.name;
        const auto value = ids.at(item.expression);
        // Keep a reference to the defining query instead of cloning the
        // expression into every use (especially chains of repeated aliases).
        const Ctes::Scalar symbol{{m.id, value}, item.origin.end};
        if (!ctes.scalars->emplace(name, symbol).second)
          c.report(DiagnosticCode::DuplicateAlias, item.origin, "duplicate scalar WITH name: " + name);
        m.mutExt().clickHouseScalars.push_back({std::move(name), value, item.origin});
      }
    }
    std::unordered_set<std::string> localCtes;
    if (!s.ctes.empty()) ctes.local.reserve(s.ctes.size());
    if (s.recursiveWith)
      for (const auto &syntax : s.ctes)
        ctes.local[cteKey(syntax.name)] = {};
    m.ctes.resize(s.ctes.size());
    for (const auto index : cteDependencyOrder(s)) {
      const auto &syntax = s.ctes[index];
      ModelSelect::CTE out;
      out.name = syntax.name;
      out.origin = syntax.origin;
      out.materialization = syntax.materialization;
      const auto key = cteKey(out.name);
      if (!localCtes.insert(key).second)
        c.report(DiagnosticCode::DuplicateAlias, syntax.origin,
                 "duplicate CTE name: " + out.name);
      const auto &body=parsed.query(syntax.query);
      const bool writes=body.kind!=StatementKind::Select && body.kind!=StatementKind::DialectDataTransfer;
      if (writes && loweringDepth != 1 && !commandBody)
        c.report(DiagnosticCode::InvalidQueryShape,syntax.origin,
                 "a data-modifying CTE must belong to a top-level statement");
      const bool fabric = c.options.extension == SqlExtension::FabricWarehouse;
      if (fabric) fabricCteDefinitions.push_back(key);
      // For implicit recursion, build a working descriptor only when the
      // step actually names this CTE. Schema-qualified tables remain physical.
      bool recursiveStep = s.recursiveWith;
      if (!recursiveStep && body.setOperation && body.ctes.empty() &&
          detail::allowsRecursiveStep(c.dialect, c.options.extension, false, !syntax.columns.empty(), *body.setOperation)) {
        const auto &step = parsed.query(body.setOperation->right);
        recursiveStep = std::any_of(step.tables.begin(), step.tables.end(), [&](const auto &table) {
          return table.name.size() == 1 && cteKey(table.name.front()) == key;
        });
      }
      out.query = run(body, ctes, outer, recursiveStep ? &syntax : nullptr);
      if (fabric) fabricCteDefinitions.pop_back();
      const auto &lowered=c.model.queries[out.query-1];
      const bool returns=!writes || !lowered.returning.empty();
      auto definition = output(lowered, OutputUse::Relation); if (body.kind == StatementKind::DialectDataTransfer) { definition.complete = false; definition.arityKnown = false; }
      deduplicateDuckDbColumns(definition);
      definition.name = out.name;
      if (!syntax.columns.empty()) {
        if (syntax.columns.size() > c.options.limits.columnsPerQuery)
          limit("CTE column count limit exceeded");
        chargeColumns(syntax.columns.size());
        if (definition.arityKnown &&
            (definition.columns.size() < syntax.columns.size() ||
             (!dialectSemanticTraits(c.dialect).isPostgres && definition.columns.size() != syntax.columns.size())))
          c.report(DiagnosticCode::InvalidQueryShape, syntax.origin,
                   "CTE column list does not match query output count");
        out.columns = syntax.columns;
        out.columnOrigins = syntax.columnOrigins;
        outputUsage.declaration(out.query, syntax.columnOrigins);
        assignCteColumns(definition, out.columns, syntax.origin);
      }
      applySqliteBooleanOutputNames(definition);
      if (syntax.search || syntax.cycle) bindCteTraversal(syntax, m, out, definition, ids);
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      ctes.local[key] = {out.query, out.definition, 0, 0, out.materialization, returns};
      m.ctes[index] = std::move(out);
    }
    if (s.setOperation) {
      if (m.ext().derbyCursor && m.ext().derbyCursor->mode == DerbyCursorMode::Update)
        c.report(DiagnosticCode::InvalidQueryShape, m.ext().derbyCursor->origin,
                 "Derby FOR UPDATE requires a simple SELECT over one base table");
      auto set = *s.setOperation;
      const auto leftBegin = c.model.queries.size();
      const auto beforeOperands = ctes.mySqlWithClauses;
      set.left = run(parsed.query(set.left), ctes, outer, nullptr, false, false, mySqlQueryCtes);
      set.mySqlSharedCtes = ctes.mySqlWithClauses != beforeOperands;
      auto definition = output(c.model.queries.at(set.left - 1));
      // A WITH local to a PostgreSQL UNION may introduce independent helpers.
      // It was bound above without the working table. A local binding of the
      // same name shadows the outer CTE in both arms.
      const bool recursiveCandidate = recursiveCte && set.kind == SetKind::Union &&
          (s.ctes.empty() || (dialectSemanticTraits(activeProfile()).isNativePostgres &&
                              !ctes.local.count(cteKey(recursiveCte->name))));
      if (recursiveCandidate) {
        const auto name = recursiveCte->name;
        if (s.limit && hasFeatureGrammar(activeProfile(), SqlFeature::BoundedRecursiveUnion)) {
          for (auto i = leftBegin; i < c.model.queries.size(); ++i) {
            checkStop(c);
            for (const auto &table : c.model.queries[i].tables)
              if (!table.query && !table.pseudo && table.name.size() == 1 && relationEquals(table.name.front(), name))
                c.report(DiagnosticCode::UnsupportedSyntax, table.sourceNameOrigin,
                         "bounded recursive CTE currently requires a single recursive member");
          }
        }
        auto working = definition;
        working.name = name;
        if (!recursiveCte->columns.empty()) {
          if (recursiveCte->columns.size() > c.options.limits.columnsPerQuery)
            limit("recursive CTE column count limit exceeded");
          chargeColumns(recursiveCte->columns.size());
          assignCteColumns(working, recursiveCte->columns, recursiveCte->origin);
        }
        applySqliteBooleanOutputNames(working);
        const auto member = static_cast<QueryId>(c.model.queries.size() + 1);
        ctes.local[cteKey(name)] = {set.left, std::make_shared<const TableDefinition>(std::move(working)), m.id, member};
      }
      set.right = run(parsed.query(set.right), ctes, outer, nullptr, false, false, mySqlQueryCtes);
      set.mySqlSharedCtes |= ctes.mySqlWithClauses != beforeOperands &&
          (!s.orderBy.empty() || s.limit || s.offset);
      const auto &member = c.model.queries.at(set.right - 1);
      if (dialectSemanticTraits(c.dialect).isMySql && member.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit)
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
      const auto right = output(member);
      if (recursiveCandidate && validateRecursiveMember(s, member, m.id)) {
        set.recursive = true;
        const bool declaredPostgresColumns = dialectSemanticTraits(activeProfile()).isNativePostgres &&
                                             !recursiveCte->columns.empty();
        if (!dialectSemanticTraits(c.dialect).isMariaDb && ((!definition.arityKnown && !declaredPostgresColumns) || (!definition.complete && recursiveCte->columns.empty())))
          c.report(DiagnosticCode::UnsupportedSyntax, s.origin,
                   "recursive CTE seed output needs a known shape and named columns");
      }
      m.setOperation = set;
      const auto &seed = c.model.queries.at(set.left - 1);
      if (seed.ext().googleSqlValueTable && member.ext().googleSqlValueTable) {
        auto valueTable = std::make_shared<ModelGoogleSqlValueTable>();
        valueTable->syntax = seed.ext().googleSqlValueTable->syntax;
        valueTable->arityKnown = seed.ext().googleSqlValueTable->arityKnown && member.ext().googleSqlValueTable->arityKnown;
        m.mutExt().googleSqlValueTable = std::move(valueTable);
      } else if (seed.ext().googleSqlValueTable || member.ext().googleSqlValueTable) {
        c.report(DiagnosticCode::InvalidQueryShape, set.origin,
                 "GoogleSQL set operands must agree on whether they produce value tables");
      }
      if (!m.ext().googleSqlValueTable && !set.byName && definition.arityKnown && right.arityKnown &&
          definition.columns.size() != right.columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, set.origin,
                 "set operands must return the same number of columns");
      definition.arityKnown &= right.arityKnown;
      definition.complete &= definition.arityKnown;
      for (std::size_t i = 0;
           i < definition.columns.size() && i < right.columns.size(); ++i) {
        auto &a = definition.columns[i].type;
        const auto b = right.columns[i].type;
        if (set.recursive)
          continue; // Recursive columns use the seed descriptor; exact type checks run after binding.
        if (a == ValueType::Null)
          a = b;
        else if (b != ValueType::Null && a != b)
          a = (a == ValueType::Integer && b == ValueType::Decimal) ||
                      (a == ValueType::Decimal && b == ValueType::Integer)
                  ? ValueType::Decimal
                  : ValueType::Unknown;
      }
      ModelTable result;
      result.name = {"__set_result"};
      result.alias = "__set_result";
      result.query = set.left;
      result.pseudo = true;
      definition.name = "__set_result";
      result.definition = std::make_shared<const TableDefinition>(definition);
      m.tables.push_back(result);
      m.scope.tables.push_back({result.alias, 0});
      for (std::size_t i = 0; i < definition.columns.size(); ++i) {
        ModelExpression column;
        column.kind = ExprKind::Name;
        column.origin = s.origin;
        column.name = {definition.columns[i].name};
        column.type = definition.columns[i].type;
        column.binding = ColumnBinding{0, i, m.id};
        auto id = ExprId(m.expressions.size());
        m.expressions.push_back(std::move(column));
        m.projections.push_back({id, definition.columns[i].name});
      }
      const auto shape = shapeForTables(m, {0});
      queryShapes[m.id] = shape;
      for (const auto &sourceOrder : s.orderBy) {
        const auto order = lowerOrder(sourceOrder);
        m.orderBy.push_back(order);
        auto &expression = m.expressions.at(order.expression);
        if (expression.kind == ExprKind::Name && expression.name.size() != 1)
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "set ORDER BY cannot use an operand table qualifier");
        else if (expression.kind == ExprKind::Number) {
          bool valid = false;
          try {
            auto n = std::stoull(expression.value);
            valid = expression.value.find_first_not_of("0123456789") ==
                        std::string::npos &&
                    n > 0 &&
                    (!definition.arityKnown || n <= definition.columns.size());
            if (valid && definition.arityKnown)
              expression.outputColumn = std::size_t(n - 1);
          } catch (...) {
          }
          if (!valid)
            c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                     "set ORDER BY position is outside the output column list");
        } else if (expression.kind != ExprKind::Name &&
                   !(dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql)))
          c.report(DiagnosticCode::UnsupportedSyntax, expression.origin,
                   "set ORDER BY in this baseline accepts output names or "
                   "column positions");
        else
          bind(m, order.expression, {0}, true, ctes, {}, pendingQueries, shape);
      }
      bindFill({0}, {}, shape);
      bind(m, m.ext().cubridOrderFilter, {0}, true, ctes, {}, pendingQueries, shape);
      m.limit = ids.at(s.limit);
      m.offset = ids.at(s.offset);
      m.limitSyntax = s.limitSyntax;
      m.limitWithTies = s.limitWithTies;
      m.limitUnit = s.limitUnit;
      if (s.rowNumberRange) {
        const auto &range = *s.rowNumberRange;
        m.rowNumberRange = RowNumberRange{ids.at(range.first), ids.at(range.last), range.origin};
        for (const auto endpoint : {m.rowNumberRange->first, m.rowNumberRange->last})
          bind(m, endpoint, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      }
      bind(m, m.limit, {}, false, ctes, {}, pendingQueries,
           std::make_shared<const Shape>());
      bind(m, m.offset, {}, false, ctes, {}, pendingQueries,
           std::make_shared<const Shape>());
      const auto id = m.id;
      c.model.queries[id - 1] = std::move(m);
      bindingOrder.push_back(id);
      return id;
    }
    auto tables = s.tables;
    std::size_t tableOffset = 0;
    if (s.ext().tiDbIndexAdvisor) {
      auto command = std::make_shared<TiDbIndexAdvisor>(*s.ext().tiDbIndexAdvisor);
      command->queryText = ids.at(command->queryText);
      m.mutExt().tiDbIndexAdvisor = std::move(command);
    }
    if (s.prepared) {
      auto &prepared = m.prepared.emplace(*s.prepared);
      const bool immediate = prepared.action == PreparedAction::ExecuteImmediate;
      prepared.source = ids.at(prepared.source);
      if (dialectSemanticTraits(c.dialect).isPostgres || dialectSemanticTraits(c.dialect).isTrino) prepared.preservesHandles = true;
      if (immediate) {
        const auto &payload = m.expressions.at(prepared.source);
        if (const auto checked = analyzeTrinoImmediate(c, payload)) {
          prepared.parameterCount = checked->argumentCount;
          prepared.preservesHandles = checked->preservesScope;
          if (*prepared.parameterCount != s.prepared->arguments.size())
            c.report(DiagnosticCode::InvalidQueryShape, payload.origin,
                     "EXECUTE IMMEDIATE USING argument count does not match the SQL literal");
        }
      } else if (prepared.source) {
        inspectPreparedSource(c, m.expressions.at(prepared.source), prepared);
      }
      for (auto &argument : prepared.arguments) {
        const auto raw = argument;
        argument = ids.at(raw);
        if (!dialectSemanticTraits(c.dialect).isTrino) continue;
        if (const auto range = trinoColumnOrQuery(parsed, raw))
          c.report(DiagnosticCode::InvalidQueryShape, *range,
                   "Trino EXECUTE USING requires expressions without column references or subqueries");
      }
      if (prepared.action == PreparedAction::Execute || immediate)
        m.transactionEffect = TransactionEffect::Dynamic;
    }
    if (s.target && !s.ext().druidIngestion) {
      const auto &targetName = s.target->name;
      for (std::size_t i = 0; i < tables.size(); ++i) {
        const auto &tableName = tables[i].name;
        const auto &symbol =
            !tables[i].alias.empty()
                ? tables[i].alias
                : (!tableName.empty() ? tableName.back() : std::string{});
        if ((s.targetInTables || (dialectSemanticTraits(c.dialect).isSqlServer &&
                                  s.kind != StatementKind::Merge)) &&
            ((tableName == targetName && !(dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql) &&
                 s.kind==StatementKind::Delete && !tables[i].alias.empty())) ||
             (targetName.size() == 1 && symbol == targetName.back()))) {
          m.targetTable = i;
          break;
        }
      }
      if (s.targetInTables && !m.targetTable)
        c.report(DiagnosticCode::UnknownTable, s.target->sourceRange,
                 "DML target is not present in FROM/JOIN");
      if (!m.targetTable) {
        tables.insert(tables.begin(), *s.target);
        m.targetTable = 0;
        tableOffset = 1;
      }
    }
    lowerTablesBlock(s, m, tables, tableOffset, ids, ctes, outer, mySqlQueryCtes, pendingQueries);
    for (auto argument : s.arguments)
      m.arguments.push_back(ids[argument]);
    if (s.ext().sqlServerExecute) {
      auto &execute = *m.mutExt().sqlServerExecute;
      if (execute.returnStatus) execute.returnStatus = ids.at(execute.returnStatus);
      if (execute.moduleVariable) execute.moduleVariable = ids.at(execute.moduleVariable);
      if (execute.dynamic) {
        for (auto &fragment : execute.dynamic->command) fragment = ids.at(fragment);
        if (execute.dynamic->principal) execute.dynamic->principal = ids.at(execute.dynamic->principal);
      }
      if (execute.spExecuteSql) {
        auto &system = *execute.spExecuteSql;
        if (system.statement) system.statement = ids.at(system.statement);
        if (system.declarations) system.declarations = ids.at(system.declarations);
      }
      m.transactionEffect = TransactionEffect::Dynamic;
    }
    for (const auto &window : s.namedWindows) {
      ModelSelect::NamedWindow out = window;
      out.keys.clear();
      for (auto key : window.keys) out.keys.push_back(ids.at(key));
      m.namedWindows.push_back(std::move(out));
    }
    m.prewhere = ids[s.prewhere];
    m.qualify = ids[s.qualify];
    if (s.ext().teradataSample) {
      auto sample = std::make_shared<TeradataSample>(*s.ext().teradataSample);
      for (auto &group : sample->groups) group.predicate = ids.at(group.predicate);
      m.mutExt().teradataSample = std::move(sample);
    }
    if (s.ext().exasolSkyline) {
      auto skyline = std::make_shared<ExasolSkyline>(*s.ext().exasolSkyline);
      for (auto &term : skyline->terms) term.expression = ids[term.expression];
      for (auto &key : skyline->partitionBy) key = ids[key];
      m.mutExt().exasolSkyline = std::move(skyline);
    }
    if (s.ext().manticoreOptions) {
      auto options = std::make_shared<std::vector<BasicManticoreQueryOption<std::string>>>(*s.ext().manticoreOptions);
      for (auto &option : *options) option.value = ids.at(option.value);
      m.mutExt().manticoreOptions = std::move(options);
    }
    if (s.ext().tdengineWindow) {
      for (auto &key : m.mutExt().tdengineWindow->keys) key = ids.at(key);
      for (auto &value : m.mutExt().tdengineWindow->fillValues) value = ids.at(value);
    }
    if (s.ext().questDbLatest) {
      m.mutExt().questDbLatest->timestamp = ids.at(m.ext().questDbLatest->timestamp);
      for (auto &key : m.mutExt().questDbLatest->keys) key = ids.at(key);
    }
    if (s.ext().questDbSample) {
      for (auto &fill : m.mutExt().questDbSample->fill) fill.value = ids.at(fill.value);
    }
    m.systemTime = ids[s.systemTime];
    m.mutExt().verticaProjectionSegmentation = ids.at(s.ext().verticaProjectionSegmentation);
    m.groupByAll = s.groupByAll;
    m.groupQuantifier = s.groupQuantifier;
    if (s.ext().cqlRead) {
      m.mutExt().cqlRead->perPartitionLimit = ids.at(s.ext().cqlRead->perPartitionLimit);
    }
    if (const auto &w = s.ext().cqlWrite) {
      auto &mw = *m.mutExt().cqlWrite; mw.ttl = ids.at(w->ttl); mw.timestamp = ids.at(w->timestamp); mw.ifCondition = ids.at(w->ifCondition);
      for (auto &t : mw.deleteTargets) t = ids.at(t);
    }
    if (s.limitBy) {
      m.limitBy = *s.limitBy;
      m.limitBy->count = ids.at(m.limitBy->count);
      m.limitBy->offset = ids.at(m.limitBy->offset);
      for (auto &key : m.limitBy->keys) key = ids.at(key);
      for (auto &item : m.limitBy->order) item.expression = ids.at(item.expression);
    }
    if (s.ext().vitessSequence) {
      auto read = std::make_shared<VitessSequenceRead>(*s.ext().vitessSequence);
      read->count = ids.at(read->count);
      m.mutExt().vitessSequence = std::move(read);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.where = ids[s.where];
    if (const auto &cursor = s.ext().currentOf) {
      auto &positioned = m.mutExt().currentOf.emplace(*cursor);
      if (dialectSemanticTraits(c.dialect).isPostgres || positioned.kind == CursorReferenceKind::Variable) {
        const auto local = std::find_if(names.localSymbols().begin(), names.localSymbols().end(), [&](const auto &symbol) {
          if (symbol.name.size() != 1 || symbol.name.front() != positioned.name)
            return false;
          return !dialectSemanticTraits(c.dialect).isPostgres ||
              (symbol.sqlType && !symbol.sqlType->arrayDimensions &&
               !symbol.sqlType->opaqueName.empty() && symbol.sqlType->opaqueName.back() == "refcursor");
        });
        if (local != names.localSymbols().end()) positioned.localSymbol = local->symbol;
      }
    }
    if (s.rowPolicy) {
      auto policy = std::make_shared<ModelRowPolicy>(*s.rowPolicy);
      policy->check = ids.at(policy->check);
      m.rowPolicy = std::move(policy);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      if (m.targetTable) {
        const auto &table = m.tables.at(*m.targetTable);
        if (table.definition && table.definition->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                   "PostgreSQL row policies require a table");
      }
    }
    m.having = ids[s.having];
    if (s.hierarchy) {
      m.hierarchy = s.hierarchy;
      m.hierarchy->startWith = ids.at(s.hierarchy->startWith);
      m.hierarchy->connectBy = ids.at(s.hierarchy->connectBy);
    }
    m.limit = ids[s.limit];
    m.offset = ids[s.offset];
    m.limitSyntax = s.limitSyntax;
    m.limitWithTies = s.limitWithTies;
    m.limitUnit = s.limitUnit;
    if (s.rowNumberRange) {
      const auto &range = *s.rowNumberRange;
      m.rowNumberRange = RowNumberRange{ids.at(range.first), ids.at(range.last), range.origin};
    }
    for (auto id : s.groupBy)
      m.groupBy.push_back(ids[id]);
    for (const auto &binding : s.ext().couchbaseBindings)
      m.mutExt().couchbaseBindings.push_back({binding.kind, binding.name, ids.at(binding.value), binding.origin});
    if (m.ext().ksqlQuery && m.ext().ksqlQuery->partition)
      for (auto &id : m.mutExt().ksqlQuery->partition->keys) id = ids.at(id);
    for(const auto &set:s.groupingSets) {
      std::vector<ExprId> mapped;for(auto id:set)mapped.push_back(ids.at(id));m.groupingSets.push_back(std::move(mapped));
    }
    for (const auto key : s.distinctOn)
      m.distinctOn.push_back(ids.at(key));
    for (const auto &order : s.orderBy)
      m.orderBy.push_back(lowerOrder(order));
    if (s.ext().sparkPartitioning) {
      auto partition = std::make_shared<SparkPartitioning>(*s.ext().sparkPartitioning);
      for (auto &key : partition->keys) key = ids.at(key);
      for (auto &key : partition->localOrder) key = lowerOrder(key);
      m.mutExt().sparkPartitioning = std::move(partition);
    }
    lowerDdlSyntaxBlock(s, m, ids, trigger, ctes, pendingQueries);
    if (s.target && m.targetTable) {
      m.target = m.tables[*m.targetTable];
      if (m.target->definition && m.target->definition->monetDbAccessMode) {
        const auto mode = *m.target->definition->monetDbAccessMode;
        const bool insert = m.kind == StatementKind::Insert;
        const bool update = m.kind == StatementKind::Update || m.kind == StatementKind::Delete || m.kind == StatementKind::Merge;
        if ((insert && mode == MonetDbAccessMode::ReadOnly) || (update && mode != MonetDbAccessMode::ReadWrite))
          c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                   "MonetDB table access mode does not allow this write");
      }
      if (m.target->definition && m.target->definition->snowflakeDynamicTable)
        c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                 "Snowflake dynamic tables are read-only");
      if (m.target->sqlServerTriggerRowset)
        c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                 "SQL Server inserted and deleted trigger rowsets are read-only");
      if (m.target->sqlServerTableVariable) {
        const auto *binding = sqlServerLocalTableBinding(names, m.target->name.front());
        if (binding && binding->readOnly)
          c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                   "table-valued parameter " + binding->name() + " is READONLY");
      }
    }
    for (const auto &r : s.relations) {
      ModelRelation out;
      out.left = r.left;
      out.right = r.right;
      out.table = r.table + tableOffset;
      const bool explicitLateral = lowerLateralAsApply(s, r);
      out.join = explicitLateral && r.join == JoinKind::Inner ? JoinKind::Cross : r.join;
      if (dialectSemanticTraits(c.dialect).isTrino && r.right) {
        const auto &right = s.relations.at(r.right - 1);
        if (!right.left && s.tables.at(right.table).trinoUnnest) {
          if (r.condition) {
            SourceRange onRange{};
            if (!trinoUnnestConditionIsTrue(c, parsed, r.condition, &onRange, findCstJoinByRange(c, r.range)))
              c.report(DiagnosticCode::InvalidQueryShape, onRange, "Trino JOIN involving UNNEST requires ON TRUE");
          } else if (!r.usingColumns.empty()) {
            c.report(DiagnosticCode::InvalidQueryShape, r.usingOrigins.empty() ? r.range : r.usingOrigins.front(),
                     "Trino JOIN involving UNNEST requires ON TRUE");
          }
        }
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql) && r.join == JoinKind::Cross && (r.condition || !r.usingColumns.empty())) {
        out.join = JoinKind::Inner;
        out.sourceJoinKind = JoinKind::Cross;
        const auto &right = s.relations.at(r.right - 1);
        if (!right.left) m.tables.at(right.table + tableOffset).join = JoinKind::Inner;
      }
      out.ksqlJoinWindow = r.ksqlJoinWindow;
      out.clickHouseJoin = r.clickHouseJoin;
      if (r.questDbTimeJoin) {
        auto timeJoin = std::make_shared<ModelQuestDbTimeJoin>();
        timeJoin->kind = r.questDbTimeJoin->kind;
        timeJoin->origin = r.questDbTimeJoin->origin;
        timeJoin->tolerance = r.questDbTimeJoin->tolerance;
        for (const auto &key : r.questDbTimeJoin->sameNameKeys)
          timeJoin->sameNameKeys.push_back({key.name, key.origin});
        out.questDbTimeJoin = std::move(timeJoin);
      }
      out.condition = explicitLateral ? 0 : ids[r.condition];
      out.natural = r.natural;
      out.lateral = r.lateral;
      out.implicitLateral = r.implicitLateral;
      out.fixedOrder = r.fixedOrder;
      out.comma = r.comma;
      if (dialectSemanticTraits(c.dialect).isPostgres || dialectSemanticTraits(c.dialect).isSparkSql || dialectSemanticTraits(c.dialect).isSnowflake)
        out.sourceLateralKeyword = r.explicitLateral;
      if(dialectSemanticTraits(c.dialect).isPostgres) out.sourceJoinKind=r.join;
      out.usingColumns = r.usingColumns; out.usingOrigins = r.usingOrigins; out.range = r.range;
      m.relations.push_back(std::move(out));
    }
    m.from = s.from;
    m.sourceFrom = s.from;
    const auto makeWrittenParts = [](const std::vector<std::string> &cols,
                                     const std::vector<SourceRange> &origins = {},
                                     SourceRange fallback = {}) {
      std::vector<NamePart> parts;
      parts.reserve(cols.size());
      for (std::size_t i = 0; i < cols.size(); ++i)
        parts.push_back({cols[i], false, i < origins.size() ? origins[i] : fallback});
      return parts;
    };
    if (s.pragma) {
      auto &pragma = m.pragma.emplace(*s.pragma);
      pragma.argument = ids.at(pragma.argument);
    }
    if (s.ext().sqliteMaintenance) {
      auto &maint = m.mutExt().sqliteMaintenance.emplace(*s.ext().sqliteMaintenance);
      maint.filename = ids.at(maint.filename);
      if (maint.action == SqliteMaintenanceAction::Vacuum)
        m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
      bind(m, maint.filename, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
    }
    if (s.ext().sqlServerUpdateStatistics) {
      const auto &statistics = *s.ext().sqlServerUpdateStatistics;
      std::set<std::string> written;
      for (const auto &name : statistics.statistics) {
        checkStop(c);
        if (!written.insert(name).second)
          c.report(DiagnosticCode::InvalidQueryShape, statistics.tableOrigin, "statistics name appears more than once");
      }
      if (catalog && !catalog->findTable(names, statistics.table) &&
          catalog->tableLookupComplete(names, statistics.table))
        c.report(DiagnosticCode::UnknownTable, statistics.tableOrigin,
                 "UPDATE STATISTICS target not found in the supplied catalog");
      validateSqlServerStatisticsOptions(c, statistics.options, false);
      m.mutExt().sqlServerUpdateStatistics = statistics;
    }
    if (const auto &source = s.ext().sqlServerPartitionDdl) {
      auto command = std::make_shared<ModelSqlServerPartition>(*source);
      for (auto &boundary : command->boundaries) {
        boundary = ids.at(boundary);
        bind(m, boundary, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
      }
      m.mutExt().sqlServerPartitionDdl = std::move(command);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validateSqlServerPartitionDdl(c, m);
    }
    if (s.ext().sqlServerCreateStatistics) {
      auto &statistics = m.mutExt().sqlServerCreateStatistics.emplace(*s.ext().sqlServerCreateStatistics);
      statistics.filter = ids.at(statistics.filter);
      const auto *definition = m.tables.empty() ? nullptr : m.tables.front().definition.get();
      validateTargetColumns(statistics.columns, makeWrittenParts(statistics.columns, {}, statistics.tableOrigin), definition, "statistics");
      validateSqlServerStatisticsOptions(c, statistics.options, true, statistics.filter != 0);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (!s.ext().sqlServerDropStatistics.empty()) {
      std::set<std::pair<std::vector<std::string>, std::string>> written;
      for (const auto &target : s.ext().sqlServerDropStatistics) {
        checkStop(c);
        auto key = target.table;
        auto keyName = target.name;
        if (catalog && catalog->columnNameEquals("a", "A")) {
          for (auto &part : key) part = asciiUpper(part);
          keyName = asciiUpper(keyName);
        }
        if (!written.emplace(std::move(key), std::move(keyName)).second)
          c.report(DiagnosticCode::InvalidQueryShape, target.nameOrigin, "statistics name appears more than once on this relation");
        if (catalog && catalog->current()) {
          if (!catalog->findTable(names, target.table) && catalog->tableLookupComplete(names, target.table))
            c.report(DiagnosticCode::UnknownTable, target.origin, "DROP STATISTICS target not found in the supplied catalog");
          const auto matches = [&](const auto &index) {
            checkStop(c);
            return columnEquals(index, target.name);
          };
          if (!catalog->matchingTableObjects(names, target.table, CatalogObjectKind::Index, 1, matches).empty())
            c.report(DiagnosticCode::InvalidQueryShape, target.nameOrigin, "statistics owned by an index require DROP INDEX");
        }
      }
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.ext().postgresStatistics) {
      auto &statistics = m.mutExt().postgresStatistics.emplace(*s.ext().postgresStatistics);
      for (auto &element : statistics.elements) element.expression = ids.at(element.expression);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.ext().sqlServerBulkInsert) {
      const auto &bulk = *s.ext().sqlServerBulkInsert;
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      for (const auto &item : bulk.options) {
        if (item.ignored) continue;
        if (const auto *columns = std::get_if<std::vector<BasicSqlServerBulkOrder<std::string>>>(&item.value)) {
          for (const auto &column : *columns) {
            checkStop(c);
            if (definition && definition->complete &&
                std::none_of(definition->columns.begin(), definition->columns.end(), [&](const auto &candidate) {
                  return columnEquals(candidate.name, column.column);
                }))
              c.report(DiagnosticCode::UnknownColumn, column.origin, "BULK INSERT ORDER column not found");
          }
        }
      }
    }
    if (const auto *fabricCopySrc = s.ext<BasicFabricCopy<NamePart>>()) {
      const auto &source = *fabricCopySrc;
      auto copy = BasicFabricCopy<std::string>{};
      copy.format = source.format;
      copy.sources = source.sources;
      copy.options = source.options;
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      const auto *identity = definition && definition->fabricWarehouse && definition->fabricWarehouse->identity
                                 ? &*definition->fabricWarehouse->identity : nullptr;
      const auto identityInsert = std::find_if(source.options.begin(), source.options.end(), [](const auto &option) {
        return option.kind == FabricCopyOptionKind::IdentityInsert;
      });
      const bool copyIdentity = identityInsert != source.options.end() && std::get<bool>(identityInsert->value);
      bool mapsIdentity = false;
      for (const auto &mapping : source.columns) {
        checkStop(c);
        auto name = identifier(c, mapping.target);
        if (std::any_of(copy.columns.begin(), copy.columns.end(), [&](const auto &column) {
              return columnEquals(column.target, name);
            }))
          c.report(DiagnosticCode::InvalidQueryShape, mapping.target.range, "Fabric COPY target column appears more than once");
        if (definition && definition->complete &&
            std::none_of(definition->columns.begin(), definition->columns.end(), [&](const auto &column) {
              return columnEquals(column.name, name);
            }))
          c.report(DiagnosticCode::UnknownColumn, mapping.target.range, "Fabric COPY target column not found");
        if (identity && columnEquals(*identity, name)) {
          mapsIdentity = true;
          if (mapping.defaultValue)
            c.report(DiagnosticCode::InvalidQueryShape, mapping.origin, "Fabric COPY cannot supply a default for its IDENTITY column");
        }
        const auto value = ids.at(mapping.defaultValue);
        if (value)
          bind(m, value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
        copy.columns.push_back({std::move(name), value, mapping.sourceField, mapping.origin});
      }
      if (identity && (copyIdentity ? !copy.columns.empty() && !mapsIdentity : copy.columns.empty() || mapsIdentity))
        c.report(DiagnosticCode::InvalidQueryShape, s.origin, copyIdentity
            ? "Fabric COPY with IDENTITY_INSERT ON must map the IDENTITY column in its column list"
            : "Fabric COPY with IDENTITY_INSERT OFF requires a column list that omits the IDENTITY column");
      m.setExt<BasicFabricCopy<std::string>>(std::move(copy));
    }
    if (s.copy) {
      const auto &copy = *s.copy;
      if (const auto error = copyOptionError(copy, s.origin)) c.report(error->code, error->range, error->message);
      const auto checkColumns = [&](const auto &cols, const auto &origins, bool force) {
        std::set<std::string> seen;
        for (std::size_t i = 0; i < cols.size(); ++i) {
          checkStop(c);
          const auto range = i < origins.size() ? origins[i] : s.origin;
          if (!force && !seen.insert(cols[i]).second)
            c.report(DiagnosticCode::InvalidQueryShape, range, "COPY column appears more than once");
          if (m.target && m.target->definition && m.target->definition->complete &&
              std::none_of(m.target->definition->columns.begin(),m.target->definition->columns.end(),
                           [&](const auto &column){return columnEquals(column.name,cols[i]);}))
            c.report(DiagnosticCode::UnknownColumn, range, "COPY column not found in the supplied catalog");
          if (force && !copy.columns.empty() && std::find(copy.columns.begin(),copy.columns.end(),cols[i])==copy.columns.end())
            c.report(DiagnosticCode::InvalidQueryShape, range, "COPY FORCE column is not in the transfer column list");
        }
      };
      checkColumns(copy.columns, copy.columnOrigins, false);
      checkColumns(copy.forceQuote, copy.forceQuoteOrigins, true);
      checkColumns(copy.forceNotNull, copy.forceNotNullOrigins, true);
      checkColumns(copy.forceNull, copy.forceNullOrigins, true);
      if (s.where && !pendingQueries.queries.empty())
        c.report(DiagnosticCode::InvalidQueryShape, m.expressions.at(ids.at(s.where)).origin,
                 "COPY WHERE does not accept a subquery");
      m.copy = s.copy;
    }
    if (s.vacuum) {
      using Kind = VacuumOptionKind;
      const auto &vacuum = *s.vacuum;
      const bool analyzeStatement = s.kind == StatementKind::PostgresAnalyze;
      const std::string command = analyzeStatement ? "ANALYZE" : "VACUUM";
      const auto last = [&](Kind kind) -> const VacuumOption * {
        const auto option = std::find_if(vacuum.options.rbegin(), vacuum.options.rend(),
                                         [&](const auto &value) { return value.kind == kind; });
        return option == vacuum.options.rend() ? nullptr : &*option;
      };
      const auto enabled = [&](Kind kind, bool defaultValue = false) {
        const auto option = last(kind);
        if (!option) return defaultValue;
        const auto value = std::get_if<bool>(&option->argument);
        return !value || *value;
      };
      if (enabled(Kind::Full)) {
        if (const auto *parallel = last(Kind::Parallel); parallel && std::get<int>(parallel->argument) > 0)
          c.report(DiagnosticCode::InvalidQueryShape, parallel->origin, "VACUUM FULL cannot run in parallel");
        if (enabled(Kind::DisablePageSkipping))
          c.report(DiagnosticCode::InvalidQueryShape, last(Kind::DisablePageSkipping)->origin,
                   "VACUUM FULL cannot disable page skipping");
        if (!enabled(Kind::ProcessToast, true))
          c.report(DiagnosticCode::InvalidQueryShape, last(Kind::ProcessToast)->origin,
                   "VACUUM FULL requires PROCESS_TOAST");
      }
      const bool analyze = analyzeStatement || enabled(Kind::Analyze);
      for (const auto &target : vacuum.targets) {
        checkStop(c);
        const auto colOrigin = [&](std::size_t i) {
          return i < target.columnOrigins.size() ? target.columnOrigins[i] : target.origin;
        };
        if (!target.columns.empty() && !analyze)
          c.report(DiagnosticCode::InvalidQueryShape, colOrigin(0),
                   "VACUUM column lists require the ANALYZE option");
        if (catalog) {
          const auto table = catalog->findTable(names, target.name);
          if (!table && catalog->tableLookupComplete(names, target.name))
            c.report(DiagnosticCode::UnknownTable, target.origin,
                     command + " target not found in supplied catalog snapshot");
          if (table && table->complete && table->arityKnown) for (std::size_t i = 0; i < target.columns.size(); ++i) {
            if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                  return catalog->columnNameEquals(column.name, target.columns[i]);
                }))
              c.report(DiagnosticCode::UnknownColumn, colOrigin(i),
                       command + " column not found in supplied catalog snapshot");
          }
        }
      }
      m.vacuum = s.vacuum;
      m.transactionEffect = analyzeStatement ? TransactionEffect::TransactionalDdl : TransactionEffect::ForbiddenInTransaction;
    }
    if (s.kind == StatementKind::PostgresCheckpoint) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    else lowerDialectStatement(c, s, m);
    if (s.ext().mysqlHandler) {
      const auto &command = *s.ext().mysqlHandler;
      if (command.action == MySqlHandlerAction::Open && catalog) {
        const auto table = catalog->findTable(names, command.name);
        if (table && table->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, command.nameOrigin, "HANDLER OPEN requires a base table");
        else if (!table && catalog->current() && catalog->tableLookupComplete(names, command.name))
          c.report(DiagnosticCode::UnknownTable, command.nameOrigin, "HANDLER OPEN table not found");
      }
      if (command.action == MySqlHandlerAction::Read) {
        const auto *script = dynamic_cast<const ScriptContext *>(catalog);
        const auto active = script ? script->mysqlHandler(command.name.front()) : std::nullopt;
        ModelTable table;
        table.name = command.name; // The open handle's name is the visible SQL qualifier.
        table.alias = command.name.front();
        if (active && active->open) {
          if (auto definition = catalog->findTable(names, active->table)) {
            chargeColumns(definition->columns.size());
            if (command.index && !s.arguments.empty()) {
              auto keys = asciiUpper(*command.index) == "PRIMARY" && definition->primaryKeyKnown
                  ? definition->primaryKey : catalog->tableIndexKeys(names, active->table, *command.index);
              if (!keys.empty() && s.arguments.size() > keys.size())
                c.report(DiagnosticCode::InvalidQueryShape, command.indexOrigin,
                         "HANDLER key value count exceeds the number of index parts");
            }
            table.definition = std::make_shared<const TableDefinition>(std::move(*definition));
          }
        }
        m.scope.tables.push_back({table.alias, m.tables.size()});
        m.tables.push_back(std::move(table));
        ModelRelation relation;
        relation.table = m.tables.size() - 1;
        m.relations.push_back(relation);
        m.from = static_cast<RelationId>(m.relations.size());
      }
    }
    if (s.tableLock) {
      const auto &lock = *s.tableLock;
      std::set<std::pair<std::string, std::string>> sessionAliases;
      for (const auto &target : lock.targets) {
        checkStop(c);
        const SourceRange range = target.nameOrigin.end > target.nameOrigin.begin ? target.nameOrigin : target.origin;
        if (catalog) {
          const auto object = catalog->findTable(names, target.name);
          if (!object && catalog->current() && catalog->tableLookupComplete(names, target.name))
            c.report(DiagnosticCode::UnknownTable, range, "lock target not found in supplied catalog snapshot");
          if (object && dialectSemanticTraits(c.dialect).isPostgres && object->kind == ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, range, "PostgreSQL cannot lock a materialized view with LOCK TABLE");
          if (object && dialectSemanticTraits(c.dialect).isDb2 &&
              (object->kind != ObjectKind::Table || object->sessionTemporary || object->schema == "SYSIBM"))
            c.report(DiagnosticCode::InvalidQueryShape, range,
                     "Db2 LUW LOCK TABLE requires a persistent user table or a federated nickname");
          if (object && target.partition && object->kind == ObjectKind::View)
            c.report(DiagnosticCode::InvalidQueryShape, range, "an Oracle partition lock requires a table");
        }
        if (target.sessionMode) {
          const auto &database = target.name.size() == 2 ? target.name.front() : names.database;
          if (!sessionAliases.emplace(database, target.alias.value_or(target.name.back())).second)
            c.report(DiagnosticCode::DuplicateAlias, range,
                     "duplicate table or alias in LOCK TABLES");
        }
      }
      m.tableLock = s.tableLock;
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql)) m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.kind == StatementKind::UnlockTables)
      m.transactionEffect = TransactionEffect::Dynamic;
    if (const auto *unloadSyntax = s.ext<BasicAthenaUnload<NamePart>>()) {
      auto command = BasicAthenaUnload<std::string>{};
      const auto &syntax = *unloadSyntax;
      command.destination = syntax.destination;
      command.destinationOrigin = syntax.destinationOrigin;
      command.origin = syntax.origin;
      for (const auto &property : syntax.properties) {
        checkStop(c);
        if (const auto range = trinoColumnOrQuery(parsed, property.value))
          c.report(DiagnosticCode::InvalidQueryShape, *range, "Athena UNLOAD properties cannot reference columns or subqueries");
        command.properties.push_back({identifier(c, property.name), ids.at(property.value), property.origin});
      }
      m.setExt<BasicAthenaUnload<std::string>>(std::move(command));
    }
    if (s.ext().trinoSession) {
      auto &command = m.mutExt().trinoSession.emplace(*s.ext().trinoSession);
      const auto rawValue = command.value;
      command.value = ids.at(rawValue);
      if (const auto range = trinoColumnOrQuery(parsed, rawValue))
        c.report(DiagnosticCode::InvalidQueryShape, *range, "Trino session values cannot reference columns or subqueries");
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (m.ext().drillCommand && m.ext().drillCommand->kind != DrillCommandKind::Use) {
      auto definition = drillCommandOutput(m.ext().drillCommand->kind);
      chargeColumns(definition.columns.size());
      if (m.where) {
        // The metadata command evaluates WHERE against its own output columns.
        for (auto &expression : m.expressions)
          if (expression.kind == ExprKind::Name && expression.name.size() == 1)
            expression.name.front() = asciiUpper(expression.name.front());
      }
      ModelTable output;
      output.name = {definition.name};
      output.pseudo = true;
      output.definition = std::make_shared<const TableDefinition>(std::move(definition));
      m.scope.tables.push_back({output.name.front(), 0});
      m.tables.push_back(std::move(output));
      ModelRelation leaf;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (s.inspection) {
      auto &inspection = m.inspection.emplace(*s.inspection);
      const auto targetOrigin = inspection.targetOrigin.end > inspection.targetOrigin.begin
          ? inspection.targetOrigin : s.origin;
      if (isDorisGrammar(c.options.extension) && inspection.kind == InspectionKind::CreateDefinition &&
          inspection.object == InspectionObject::Procedure && !inspection.target.empty()) {
        if (!catalog || !catalog->routineLookupComplete(names, inspection.target, true))
          m.catalogChecked = false;
        else if (catalog->findRoutines(names, inspection.target, true).empty())
          c.report(DiagnosticCode::UnknownRoutine, targetOrigin,
                   "在指定数据库中未找到该存储过程");
      }
      if (inspection.dorisFunction) {
        const auto &signature = *inspection.dorisFunction;
        // Database snapshots are not a registry of GLOBAL or SESSION UDFs.
        // Resolve only the declared owner and only trust known formal lists.
        if (catalog && signature.scope == DorisFunctionScope::Default) {
          auto lookup = names;
          auto function = inspection.target;
          if (!signature.owner.empty()) {
            if (signature.owner.size() == 2) {
              lookup.database = signature.owner.front();
              lookup.separateMySqlSchema = true;
            }
            function = {signature.owner.back(), inspection.target.back()};
          }
          const auto candidates = catalog->findRoutines(lookup, function, false);
          if (!catalog->routineLookupComplete(lookup, function, false)) m.catalogChecked = false;
          else if (candidates.empty()) {
            c.report(DiagnosticCode::UnknownRoutine, targetOrigin,
                     "在指定数据库中未找到该函数");
          } else if (std::none_of(candidates.begin(), candidates.end(), [&](const RoutineDefinition &routine) {
                       return routine.variadic || !routine.parameters ||
                              routine.parameters->size() == signature.arguments.size();
                     })) {
            c.report(DiagnosticCode::RoutineArgumentCount, signature.origin, "函数签名的参数数量与可用重载不匹配");
          }
        } else m.catalogChecked = false;
      }
      inspection.pattern = ids.at(inspection.pattern);
      inspection.escape = ids.at(inspection.escape);
      if (inspection.doltRevision) {
        auto &revision = *inspection.doltRevision;
        revision.expression = ids.at(revision.expression);
        bind(m, revision.expression, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
        m.catalogChecked = false;
      }
      const bool relation = inspection.kind == InspectionKind::Columns || olapPartitionListing(inspection.kind) ||
          (inspection.kind == InspectionKind::Describe && inspection.object == InspectionObject::Table) ||
          inspection.kind == InspectionKind::TableStatistics || inspection.kind == InspectionKind::DuckDbSummarize ||
          (inspection.kind == InspectionKind::Grants && inspection.object == InspectionObject::Table) ||
          inspection.kind == InspectionKind::Indexes || (inspection.kind == InspectionKind::CreateDefinition &&
          (inspection.object == InspectionObject::Table || inspection.object == InspectionObject::View ||
           inspection.object == InspectionObject::MaterializedView));
      if (relation && catalog && !inspection.doltRevision && !inspection.target.empty()) {
        // A synchronous Doris MV is a local rollup, not a schema object.
        // Only the base table can be resolved against a relation snapshot.
        const bool rollup = !inspection.dorisBaseTable.empty();
        auto targetName = rollup ? inspection.dorisBaseTable : inspection.target;
        if (inspection.pinotTableType)
          targetName.back() += *inspection.pinotTableType == PinotTableType::Offline ? "_OFFLINE" : "_REALTIME";
        if (inspection.database && targetName.size() == 1)
          targetName.insert(targetName.begin(), *inspection.database);
        if (inspection.catalog && targetName.size() == 2)
          targetName.insert(targetName.begin(), *inspection.catalog);
        const auto target = catalog->findTable(names, targetName);
        if (!target && catalog->tableLookupComplete(names, targetName))
          c.report(DiagnosticCode::UnknownTable, targetOrigin, "inspection target not found in supplied catalog snapshot");
        else if (target && target->kindKnown && isOlapExtension(c.options.extension) &&
                 (inspection.dorisBrief || inspection.object == InspectionObject::MaterializedView) &&
                 catalog->tableLookupComplete(names, targetName)) {
          if ((rollup || inspection.dorisBrief) && target->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, targetOrigin, "此语句要求指定基表");
          else if (!rollup && inspection.object == InspectionObject::MaterializedView &&
                   target->kind != ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, targetOrigin, "SHOW CREATE MATERIALIZED VIEW 需要物化视图");
        }
      }
      addInspectionOutput(m, inspectionOutput(inspection, names, c.options));
    }
    if (s.ext().vitessShow) {
      auto show = std::make_shared<ModelVitessShow>(*s.ext().vitessShow);
      show->pattern = ids.at(show->pattern);
      show->filter = ids.at(show->filter);
      if (show->kind == VitessShowKind::Migrations || show->kind == VitessShowKind::MigrationLogs) {
        const auto &route = names.vitessTarget;
        if (route && route->tablet != VitessTablet::Default && route->tablet != VitessTablet::Unknown &&
            route->tablet != VitessTablet::Primary)
          c.report(DiagnosticCode::InvalidQueryShape, show->origin, "Vitess migration inspection requires a primary tablet route");
      }
      addInspectionOutput(m, vitessShowOutput(*show));
      m.mutExt().vitessShow = std::move(show);
    }
    if (m.ext().vitessExplain) addInspectionOutput(m, vitessExplainOutput(m.ext().vitessExplain->mode));
    if (s.target) {
      ModelTable reference = *s.target;
      reference.lateralLeft = reference.lateralOuter = 0;
      foldRedshiftTable(reference);
      if (c.options.extension == SqlExtension::MySqlNdb && s.kind == StatementKind::Insert &&
          catalog && !reference.partitionSelection.empty()) {
        const auto target = catalog->findTable(names, reference.name);
        if (target && target->mysqlNdbEngine == true)
          c.report(DiagnosticCode::InvalidQueryShape, reference.partitionSelectionRange,
                   "explicit partition selection is unavailable on NDB tables");
      }
      if (reference.cockroachHints && tableOffset && m.targetTable)
        reference.cockroachHints = m.tables.at(*m.targetTable).cockroachHints;
      if (!tableOffset && !reference.sqlServerHints.empty())
        validateSqlServerTableHints(c, *s.target, reference, s.kind, catalog, names);
      m.targetReference = std::move(reference);
    }
    if (s.valuesQuery) {
      const auto width = s.rows.front().size();
      if (width > c.options.limits.columnsPerQuery)
        limit("VALUES output column limit exceeded");
      chargeColumns(width);
      TableDefinition definition;
      definition.name = "__values_result";
      for (std::size_t i = 0; i < width; ++i) {
        auto name = (dialectSemanticTraits(c.dialect).isH2 ? "C" : "column") + std::to_string(i + 1);
        if (dialectSemanticTraits(c.dialect).isMySql) name = "column_" + std::to_string(i);
        if (dialectSemanticTraits(c.dialect).isDrillOrDruid) name = "EXPR$" + std::to_string(i); else if (dialectSemanticTraits(c.dialect).isSparkSql) name = "col" + std::to_string(i + 1);
        definition.columns.push_back({name, ValueType::Unknown});
        ModelExpression column;
        column.kind = ExprKind::Name;
        column.origin = s.origin;
        column.name = {name};
        column.binding = ColumnBinding{0, i, m.id};
        m.projections.push_back({ExprId(m.expressions.size()), name});
        m.expressions.push_back(std::move(column));
      }
      ModelTable result;
      result.name = {definition.name};
      result.pseudo = true;
      result.definition = std::make_shared<const TableDefinition>(std::move(definition));
      m.tables.push_back(std::move(result));
      ModelRelation leaf;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (s.ddl && !m.tables.empty()) {
      ModelRelation leaf;
      leaf.table = 0;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (tableOffset) {
      ModelRelation leaf;
      leaf.table = 0;
      m.relations.push_back(leaf);
      const auto targetRoot = RelationId(m.relations.size());
      if (m.from) {
        ModelRelation cross;
        cross.left = targetRoot;
        cross.right = m.from;
        cross.join = JoinKind::Cross;
        m.relations.push_back(cross);
        m.from = RelationId(m.relations.size());
      } else
        m.from = targetRoot;
    }
    Visible visible;
    for (std::size_t i = 0; i < m.tables.size(); ++i)
      visible.push_back(i);
    auto shapes = relationShapes(m);
    auto shape = m.from ? shapes[m.from - 1] : std::make_shared<const Shape>();
    queryShapes[m.id] = shape;
    const auto visibleShape = shape;
    for (const auto &table : m.tables)
      if (table.sqliteJsonWalk)
        for (const auto argument : table.sqliteJsonWalk->arguments)
          bind(m, argument, visible, false, ctes, outer, pendingQueries, visibleShape);
    // H2 accepts FOR UPDATE OF names for compatibility and ignores those names.
    if (!s.rowLocks.empty() && !dialectSemanticTraits(c.dialect).isH2)
      validateRowLockTargets(m, visible, shape);
    if (trigger && !trigger->drop) {
      trigger->when = ids.at(s.trigger->when);
      const auto firstQuery = c.model.queries.size();
      derbyTriggerTables.parent = ctes.visibleScope();
      const auto &sources = trigger->derby ? derbyTriggerTables : ctes;
      bind(m, trigger->when, visible, false, sources, outer, pendingQueries, visibleShape);
      auto triggerScope = outer;
      triggerScope.push_back({&m, visible, visibleShape});
      for (auto step : s.trigger->body) trigger->body.push_back(run(parsed.query(step), sources, triggerScope));
      if (trigger->derby) validateDerbyTrigger(c, m, firstQuery);
      if (!triggerSchema.empty()) for (std::size_t i = firstQuery; i < c.model.queries.size(); ++i) {
        const auto &step = c.model.queries[i];
        for (const auto &table : step.tables)
          if (!table.query && !table.pseudo && table.name.size() == 2 &&
              asciiUpper(table.name[0]) != asciiUpper(triggerSchema))
            c.report(DiagnosticCode::InvalidQueryShape, step.origin, "SQLite persistent trigger body references another schema");
      }
    }
    auto lowerAssignments = [&](const std::vector<Assignment> &in,
                                std::vector<Assignment> &out) {
      for (const auto &a : in) {
        Assignment b;
        for (auto e : a.targets)
          b.targets.push_back(ids[e]);
        b.value = ids[a.value];
        b.sqlServerVariable = ids[a.sqlServerVariable];
        b.sqlServerOperation = a.sqlServerOperation;
        out.push_back(std::move(b));
      }
    };
    lowerAssignments(s.assignments, m.assignments);
    const auto lowerPortion = [&](auto portion) -> std::optional<Db2BusinessPortion> {
      if (!portion) return std::nullopt;
      Db2BusinessPortion out = *portion;
      out.from = ids.at(out.from);
      out.to = ids.at(out.to);
      return out;
    };
    m.mutExt().db2BusinessPortion = lowerPortion(s.ext().db2BusinessPortion);
    m.mergeOn = ids.at(s.mergeOn);
    if (const auto &written = s.ext().oracleErrorLogging) {
      auto &log = m.mutExt().oracleErrorLogging.emplace();
      log.table = written->table;
      log.tableOrigin = written->tableOrigin;
      log.tag = ids.at(written->tag);
      log.rejectLimit = written->rejectLimit;
      log.unlimited = written->unlimited;
      log.origin = written->origin;
      // The error table is a second write destination, never a row source.
      // Its implicit name depends on the actual target resolved by Oracle.
      if (log.table.empty() || !catalog) {
        m.catalogChecked = false;
      } else if (!catalog->findTable(names, log.table)) {
        m.catalogChecked = false;
        if (catalog->tableLookupComplete(names, log.table))
          c.report(DiagnosticCode::UnknownTable, log.tableOrigin, "Oracle error logging table not found");
      }
    }
    for (const auto &in : s.mergeClauses) {
      ModelMergeClause out;
      out.match = in.match;
      out.action = in.action;
      out.condition = ids.at(in.condition);
      out.deleteWhere = ids.at(in.deleteWhere);
      out.defaultValues = in.defaultValues;
      out.identityOverride = in.identityOverride;
      out.db2Signal = in.db2Signal;
      out.db2BusinessPortion = lowerPortion(in.db2BusinessPortion);
      if (out.db2Signal) out.db2Signal->message = ids.at(out.db2Signal->message);
      out.origin = in.origin;
      out.columns = in.columns; out.columnOrigins = in.columnOrigins;
      for (auto id : in.values)
        out.values.push_back(ids.at(id));
      lowerAssignments(in.assignments, out.assignments);
      m.mergeClauses.push_back(std::move(out));
    }
    for (auto &term : m.mutExt().couchbaseUpdates) {
      term.target = ids.at(term.target);
      term.value = ids.at(term.value);
      term.when = ids.at(term.when);
      for (auto &iterator : term.iterators) iterator.input = ids.at(iterator.input);
    }
    if (s.ext().couchbaseInsert) {
      m.mutExt().couchbaseInsert = *s.ext().couchbaseInsert;
      auto &insert = *m.mutExt().couchbaseInsert;
      insert.key = ids.at(insert.key);
      insert.value = ids.at(insert.value);
      insert.options = ids.at(insert.options);
    }
    m.mutExt().vitessRows = ids.at(s.ext().vitessRows);
    for (const auto &row : s.rows) {
      std::vector<ExprId> values;
      for (auto e : row)
        values.push_back(ids[e]);
      m.rows.push_back(std::move(values));
    }
    for (const auto &p : s.returning) {
      const auto expression = ids.at(p.expression);
      const bool hasAlias = p.aliasOrigin.end > p.aliasOrigin.begin || !p.alias.empty();
      const bool implicitZone = !hasAlias && dialectSemanticTraits(c.dialect).isPostgres && c.options.extension != SqlExtension::DuckDb &&
                                m.expressions.at(expression).kind == ExprKind::AtTimeZone;
      ModelProjection projection{expression, hasAlias ? p.alias : implicitZone ? "timezone" : ""};
      projection.implicitAlias = implicitZone;
      projection.aliasOrigin = p.aliasOrigin;
      m.returning.push_back(std::move(projection));
    }
    for (auto e : s.returningInto)
      m.returningInto.push_back(ids[e]);
    for (auto e : s.ext().oracleBulkSelectInto)
      m.mutExt().oracleBulkSelectInto.push_back(ids[e]);
    if (s.ext().outputInto) {
      const auto &syntax=*s.ext().outputInto;
      auto &sink=m.mutExt().outputInto.emplace();
      sink.table=syntax.table;
      sink.tableVariable=syntax.tableVariable;
      sink.origin=syntax.origin;
      sink.tableOrigin=syntax.tableOrigin;
      sink.columns=syntax.columns; sink.columnOrigins=syntax.columnOrigins;
      for (const auto &p:syntax.projections)
        sink.projections.push_back({ids.at(p.expression),p.alias});
      const bool transition = names.sqlServerTriggerTable && sqlServerTriggerRowsetName(sink.table);
      const auto table = catalog && !transition && !sink.table.empty() ?
          catalog->findTable(names, sink.table) : std::nullopt;
      const auto *binding = sink.tableVariable.empty() ? nullptr :
          sqlServerLocalTableBinding(names, sink.tableVariable);
      const auto local = binding ? binding->definition : nullptr;
      if (binding && binding->readOnly)
        c.report(DiagnosticCode::InvalidQueryShape, sink.tableOrigin,
                 "table-valued parameter " + binding->name() + " is READONLY");
      const auto *tableDefinition = local ? local.get() : table ? &*table : nullptr;
      if (!sink.tableVariable.empty() && !local && names.sqlServerTablesComplete)
        c.report(DiagnosticCode::UnknownTable, sink.tableOrigin,
                 "OUTPUT INTO table variable is not declared in this batch: " + sink.tableVariable);
      if (transition) {
        c.report(DiagnosticCode::InvalidQueryShape, sink.tableOrigin,
                 "SQL Server inserted and deleted trigger rowsets are read-only");
      } else if (!sink.table.empty()) {
        if (table && table->kind!=ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape,sink.tableOrigin,"OUTPUT INTO requires a table");
        else if (!table && catalog && catalog->tableLookupComplete(names,sink.table))
          c.report(DiagnosticCode::UnknownTable,sink.tableOrigin,"OUTPUT INTO table not found");
      }
      validateTargetColumns(sink.columns,makeWrittenParts(syntax.columns,syntax.columnOrigins,syntax.tableOrigin),tableDefinition,"OUTPUT INTO");
      if (!sink.columns.empty() && sink.columns.size()!=sink.projections.size() &&
          std::none_of(sink.projections.begin(),sink.projections.end(),[&](const auto &p) {
            return m.expressions.at(p.expression).kind==ExprKind::Star;
          }))
        c.report(DiagnosticCode::InvalidQueryShape,sink.origin,"OUTPUT projection count differs from the INTO columns");
    }
    m.replaceExisting = s.replaceExisting;
    m.nativeUpsert = s.nativeUpsert;
    for (const auto &arm : s.conflicts) {
      checkStop(c);
      auto &out = m.conflicts.emplace_back();
      out.action = arm.action;
      out.origin = arm.origin;
      out.actionRange = arm.actionRange;
      out.selectLock = arm.selectLock;
      out.targetWhere = ids.at(arm.targetWhere);
      out.where = ids.at(arm.where);
      lowerAssignments(arm.assignments, out.assignments);
      if (!arm.constraint.empty()) out.constraint = arm.constraint;
      if (!arm.rowAlias.empty()) {
        out.rowAlias = arm.rowAlias;
        std::set<std::string> aliases;
        for (const auto &name : arm.columnAliases) {
          if (!aliases.insert(asciiUpper(name)).second)
            c.report(DiagnosticCode::DuplicateAlias, arm.origin,
                     "duplicate inserted column alias: " + name);
          out.columnAliases.push_back(name);
        }
      }
      for (const auto &target : arm.targets) {
        auto &mapped = out.targets.emplace_back();
        mapped.expression = ids.at(target.expression);
        mapped.collation = target.collation;
        mapped.sort = target.sort;
        mapped.parenthesized = target.parenthesized;
        mapped.operatorClass = target.operatorClass;
        for (const auto &option : target.operatorClassOptions)
          mapped.operatorClassOptions.push_back({option.name, option.argument});
      }
    }
    if (s.source) {
      const bool createAs = dialectSemanticTraits(c.dialect).isPostgres && s.kind == StatementKind::Create &&
          s.ddl && (s.ddl->object == ObjectKind::Table || s.ddl->object == ObjectKind::MaterializedView) &&
          (loweringDepth == 1 || commandBody);
      const bool prepared = dialectSemanticTraits(c.dialect).isPostgres && m.prepared &&
                            m.prepared->action == PreparedAction::Prepare;
      const auto outerParameters = names.postgresPreparedParameters;
      if (prepared && !m.prepared->parameterTypes.empty()) {
        auto declared = std::make_shared<std::vector<SqlType>>();
        for (const auto &syntax : m.prepared->parameterTypes) {
          const auto resolved = resolveDeclaredType(syntax, c.dialect, TypeUse::Signature);
          if (!resolved.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, syntax.origin, resolved.error);
          auto base = resolved.type;
          base.precision.reset();
          base.scale.reset();
          base.length.reset();
          base.nullability = Nullability::Unknown;
          if (base.arrayDimensions) base.arrayDimensions = 1;
          declared->push_back(std::move(base));
        }
        names.postgresPreparedParameters = std::move(declared);
      }
      const bool oracleSequenceSource = detail::oracleSequenceProfile(activeProfile()) &&
                                        detail::oracleSequenceSource(s);
      if (m.ext().mysqlExplain && m.ext().mysqlExplain->schema)
        names.database = names.schema = *m.ext().mysqlExplain->schema;
      const bool oracleViewSource = dialectSemanticTraits(activeProfile()).isNativeOracle &&
          m.ddl && (m.ddl->object == ObjectKind::View || m.ddl->object == ObjectKind::MaterializedView);
      const auto originalSchema = names.schema;
      if (oracleViewSource && m.ddl->name.size() == 2) names.schema = m.ddl->name.front();
      const auto sourceDiagnostics = c.diagnostics.size();
      if (m.ddl && m.ddl->duckDbMacro) {
        m.source = lowerDuckDbMacroBody(*m.ddl->duckDbMacro, parsed.query(s.source), ctes, outer);
      } else if (m.ddl && m.ddl->postgresRecursiveView) {
        m.source = lowerPostgresRecursiveView(s, ctes, outer);
      } else {
        struct RestoreCatalog {
          const CatalogSnapshot *&active;
          const CatalogSnapshot *previous;
          ~RestoreCatalog() { active = previous; }
        } restore{catalog, catalog};
        // A fingerprint describes the statement text. The server does not
        // resolve its references against the deployed catalog.
        if (s.ext().cockroachExplain && s.ext().cockroachExplain->mode == CockroachExplainMode::Fingerprint)
          catalog = nullptr;
        m.source = run(parsed.query(s.source), ctes, outer, nullptr,
                       s.ext().h2Explain || s.ext().db2Explain || s.ext().postgresExplain || s.ext().mysqlExplain || s.ext().tiDbExplain ||
                           s.ext().cockroachExplain || s.ext().oceanBaseExplain || s.ext().damengExplain || s.ext().trinoExplain ||
                           s.ext().vitessExplain || createAs || prepared || (dialectSemanticTraits(c.dialect).isTrino && m.prepared), oracleSequenceSource);
      }
      if (m.ddl && m.ddl->hasExt<SpannerViewSecurity>()) validateSpannerViewQuery(c, m);
      if (dialectSemanticTraits(c.dialect).isDerby && m.ddl && m.ddl->object == ObjectKind::View)
        validateDerbyPersistentTables(c, m.source - 1);
      if (m.ext().vitessExplain && m.ext().vitessExplain->executes()) {
        const auto &source = c.model.queries.at(m.source - 1);
        const bool writes = source.kind != StatementKind::Select;
        if (writes) {
          m.transactionEffect = TransactionEffect::Dynamic;
          if (m.ext().vitessExplain->mode != VitessExplainMode::Trace && !m.ext().vitessExplain->allowDml)
            c.report(DiagnosticCode::InvalidQueryShape, m.ext().vitessExplain->origin,
                     "VEXPLAIN QUERIES and ALL require the EXECUTE_DML_QUERIES directive for writes");
        } else if (source.ext().vitessSequence) {
          m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
        }
      }
      if (dialectSemanticTraits(c.dialect).isGoogleSql && m.kind == StatementKind::Create && m.ddl &&
          m.ddl->object == ObjectKind::Table && c.model.queries.at(m.source - 1).ext().googleSqlValueTable)
        c.report(DiagnosticCode::InvalidQueryShape, c.model.queries.at(m.source - 1).origin,
                 "GoogleSQL CREATE TABLE AS requires a named-column query result");
      if (dialectSemanticTraits(c.dialect).isTrino && m.ddl && m.ddl->object == ObjectKind::Table && !m.ddl->columns.empty()) {
        const auto result = output(c.model.queries.at(m.source - 1));
        if (result.arityKnown && result.columns.size() != m.ddl->columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, s.origin, "Trino CREATE TABLE AS output alias count does not match the query");
      }
      if (oracleViewSource) {
        retainOracleViewBindingDiagnostics(c, *m.ddl, sourceDiagnostics);
        validateOracleViewKeys(c, *m.ddl, names, catalog);
        names.schema = originalSchema;
        if (m.ddl->columns.empty()) {
          const auto result = output(c.model.queries.at(m.source - 1));
          if (result.complete) {
            std::set<std::string_view> namesSeen;
            for (const auto &column : result.columns)
              if (!column.name.empty() && !namesSeen.insert(column.name).second)
                c.report(DiagnosticCode::InvalidQueryShape, s.origin,
                         "duplicate Oracle view output name: " + column.name);
          }
        }
        validateOracleViewSource(c, *m.ddl, c.model.queries.at(m.source - 1));
      }
      if (m.ext().mysqlExplain && m.ext().mysqlExplain->schema) {
        names.database = m.context.database;
        names.schema = m.context.schema;
      }
      names.postgresPreparedParameters = outerParameters;
    }
    if (s.ext().druidIngestion && m.source) {
      m.mutExt().druidIngestion = *s.ext().druidIngestion;
      auto &ingestion = *m.mutExt().druidIngestion;
      ingestion.overwriteWhere = ids.at(ingestion.overwriteWhere);
      for (auto &key : ingestion.clusteredBy) key.expression = ids.at(key.expression);
      const auto &input = c.model.queries.at(m.source - 1);
      validateDruidIngestion(c, m, input, output(input));
    }
    if (s.ext().oracleMultiInsert) {
      auto insert = std::make_shared<ModelOracleMultiInsert>(*s.ext().oracleMultiInsert);
      auto sourceShape = output(c.model.queries.at(m.source - 1));
      const auto width = sourceShape.columns.size();
      const auto knownWidth = sourceShape.arityKnown;
      ModelTable input;
      input.pseudo = true;
      input.query = m.source;
      input.definition = std::make_shared<const TableDefinition>(std::move(sourceShape));
      const auto inputIndex = m.tables.size();
      m.tables.push_back(std::move(input)); m.scope.tables.push_back({{}, inputIndex});
      const Visible row{inputIndex};
      const auto scope = shapeForTables(m, row);
      for (auto &branch : insert->branches) {
        checkStop(c);
        branch.condition = ids.at(branch.condition);
        bind(m, branch.condition, row, false, ctes, outer, pendingQueries, scope);
        for (auto &target : branch.targets) {
          checkStop(c);
          const auto found = catalog ? catalog->findTable(names, target.table) : std::nullopt;
          if (found && found->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, target.tableOrigin,
                     "Oracle multi-table INSERT destinations must be base tables");
          if (!found && catalog && catalog->tableLookupComplete(names, target.table))
            c.report(DiagnosticCode::UnknownTable, target.tableOrigin,
                     "multi-table INSERT destination is not in the supplied catalog");
          validateTargetColumns(target.columns,
                                makeWrittenParts(target.columns, target.columnOrigins, target.tableOrigin),
                                found ? &*found : nullptr, "INSERT");
          if (target.values.empty() && !target.columns.empty() && knownWidth && target.columns.size() != width)
            c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                     "multi-table INSERT destination columns do not match the source SELECT width");
          for (auto &value : target.values) {
            value = ids.at(value);
            bind(m, value, row, false, ctes, outer, pendingQueries, scope);
          }
        }
      }
      m.mutExt().oracleMultiInsert = std::move(insert);
    }
    if (m.source && m.ddl && (!m.ddl->tableIndexes.empty() || m.ddl->lakehouseLayout || m.ddl->mppLayout ||
                             m.ddl->questDbTable || m.ddl->monetDbTable || m.ddl->teradataCtas ||
                             ((usesPartialCtasNames(c.options.extension) || m.ddl->hasExt<NetezzaTableOptions>() || m.ddl->timesTenTable) &&
                              m.ddl->object == ObjectKind::Table))) {
      auto &table=m.tables.front();
      auto combined=*table.definition;
      const auto &sourceQuery = c.model.queries[m.source - 1];
      auto source = output(sourceQuery);
      if (m.ddl->teradataCtas) {
        const auto &ctas = *m.ddl->teradataCtas;
        if (m.ddl->globalTemporary && !m.ddl->withNoData)
          c.report(DiagnosticCode::InvalidQueryShape, ctas.dataOrigin,
                   "Teradata global temporary CTAS requires WITH NO DATA");
        if (ctas.tableSource && m.ddl->withNoData && !sourceQuery.tables.empty()) {
          const auto &definition = sourceQuery.tables.front().definition;
          if (definition && definition->sessionTemporary)
            c.report(DiagnosticCode::InvalidQueryShape, ctas.sourceOrigin,
                     "Teradata cannot copy a volatile source table with WITH NO DATA");
        }
      }
      if (usesPartialCtasNames(c.options.extension) || m.ddl->hasExt<NetezzaTableOptions>() || m.ddl->timesTenTable ||
          m.ddl->teradataCtas) {
        const auto &declared = m.ddl->columns;
        if (source.arityKnown && declared.size() > source.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, m.origin, "too many CTAS column names for the query width");
        if ((m.ddl->timesTenTable || m.ddl->teradataCtas) && source.arityKnown && !declared.empty() &&
            declared.size() < source.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, m.origin, "CTAS column names must match the source width");
        if (!source.arityKnown && declared.size() > source.columns.size())
          source.columns.resize(declared.size());
        for (std::size_t i = 0; i < std::min(declared.size(), source.columns.size()); ++i)
          source.columns[i].name = declared[i];
        if (m.ddl->teradataCtas && source.arityKnown && declared.size() == source.columns.size())
          source.complete = true;
        std::unordered_set<std::string_view> seen;
        for (std::size_t i = 0; i < source.columns.size(); ++i) {
          const auto &column = source.columns[i].name;
          if (column.empty() && m.ddl->teradataCtas && source.arityKnown)
            c.report(DiagnosticCode::InvalidQueryShape, m.ddl->teradataCtas->sourceOrigin,
                     "Teradata CTAS expressions need an output alias or a target column name");
          if (!column.empty() && !seen.insert(column).second) {
            const auto range = (m.ddl->parseOrigins && i < m.ddl->parseOrigins->columns.size()) ? m.ddl->parseOrigins->columns[i] : m.origin;
            c.report(DiagnosticCode::DuplicateAlias, range, "duplicate CTAS output column: " + column);
          }
        }
      }
      chargeColumns(source.columns.size());
      std::set<std::string> known;
      const auto shapeKey = [&](const auto &column) {
        return dialectSemanticTraits(activeProfile()).usesCaseSensitiveCtasKeys
            ? column.name : asciiUpper(column.name);
      };
      for (const auto &column:combined.columns) known.insert(shapeKey(column));
      for (auto &column:source.columns)
        if (known.insert(shapeKey(column)).second) combined.columns.push_back(std::move(column));
      combined.complete=source.complete;
      combined.arityKnown=source.arityKnown;
      table.definition=std::make_shared<const TableDefinition>(std::move(combined));
    }
    if (m.source && m.ddl && m.ddl->snowflakeDynamicTable) {
      const auto &dynamic = *m.ddl->snowflakeDynamicTable;
      const auto &source = c.model.queries.at(m.source - 1);
      const auto shape = output(source);
      const auto &declared = m.ddl->columns;
      std::unordered_set<std::string_view> seen;
      if (declared.empty()) {
        for (const auto &column : shape.columns) {
          checkStop(c);
          if (column.name.empty()) {
            if (shape.arityKnown)
              c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                       "Snowflake dynamic table expressions need output names or an explicit column list");
          } else if (!seen.insert(column.name).second) {
            c.report(DiagnosticCode::DuplicateAlias, source.origin,
                     "duplicate Snowflake dynamic table output column: " + column.name);
          }
        }
      } else {
        if (shape.arityKnown && declared.size() != shape.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, dynamic.origin,
                   "Snowflake dynamic table column list must match the query width");
        for (std::size_t i = 0; i < declared.size(); ++i) {
          checkStop(c);
          if (!seen.insert(declared[i]).second)
            c.report(DiagnosticCode::DuplicateAlias, (m.ddl->parseOrigins && i < m.ddl->parseOrigins->columns.size()) ? m.ddl->parseOrigins->columns[i] : dynamic.origin,
                     "duplicate Snowflake dynamic table output column: " + declared[i]);
        }
      }
      if (dynamic.lag && dynamic.lag->seconds) {
        for (const auto &relation : source.tables) {
          checkStop(c);
          if (!relation.definition || !relation.definition->snowflakeDynamicTable) continue;
          const auto &upstream = *relation.definition->snowflakeDynamicTable;
          if (upstream.lag && upstream.lag->seconds && *dynamic.lag->seconds < *upstream.lag->seconds)
            c.report(DiagnosticCode::InvalidQueryShape, dynamic.lag->origin,
                     "Snowflake dynamic table target lag cannot be shorter than its upstream dynamic table target lag");
        }
      }
    }
    if (m.kind == StatementKind::Truncate && dialectSemanticTraits(c.dialect).isSnowflake && m.ddl && catalog) {
      for (std::size_t i = 0; i < m.ddl->names.size(); ++i) {
        checkStop(c);
        const auto relation = catalog->findTable(names, m.ddl->names[i]);
        if (relation && relation->snowflakeDynamicTable)
          c.report(DiagnosticCode::InvalidQueryShape, m.ddl->names.size() == 1 ? m.ddl->nameOrigin : m.origin,
                   "Snowflake dynamic tables cannot be truncated");
      }
    }
    if (m.source && m.ddl && m.ddl->drillTable) {
      const auto shape = output(c.model.queries[m.source - 1]);
      validateDrillCtas(c, m, shape);
    }
    if (c.options.extension == SqlExtension::Athena && m.source && m.kind == StatementKind::Create &&
        m.ddl && m.ddl->object == ObjectKind::Table && m.ddl->trino)
      validateAthenaCtas(c, m, output(c.model.queries.at(m.source - 1)));
    if (m.source && m.hasExt<BasicAthenaUnload<std::string>>())
      validateAthenaUnload(c, m, output(c.model.queries.at(m.source - 1)));
    if (m.ddl && m.ddl->yellowbrickLayout) {
      TableDefinition shape;
      if (m.source) {
        shape = output(c.model.queries.at(m.source - 1));
      } else {
        for (const auto &column : m.ddl->definitions) {
          checkStop(c);
          shape.columns.push_back(declaredColumn(column, activeProfile()));
        }
      }
      validateYellowbrickLayout(c, m, std::move(shape));
    }
    if (m.kind == StatementKind::Create && m.source && m.ddl &&
        (m.ddl->object == ObjectKind::View || m.ddl->object == ObjectKind::MaterializedView) &&
        dialectSemanticTraits(activeProfile()).isNativePostgres) {
      const auto &source = c.model.queries.at(m.source - 1);
      // The recursive UNION must preserve its seed's descriptor. Its
      // synthetic projection only records names and would lose cast widths
      // and collations needed by a later CREATE OR REPLACE VIEW.
      const auto &descriptor = source.setOperation && source.setOperation->recursive
          ? c.model.queries.at(source.setOperation->left - 1) : source;
      auto fields = output(descriptor, OutputUse::PostgresView);
      if (source.setOperation && !source.tables.empty() && source.tables.front().definition &&
          !source.tables.front().definition->arityKnown)
        fields.complete = fields.arityKnown = false;
      if (m.ddl->postgresRecursiveView) {
        chargeColumns(m.ddl->columns.size());
        if (const auto error = projectPostgresRecursiveView(*m.ddl, fields))
          c.report(error->code, error->range, error->message);
      }
      m.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(fields));
    }
    if (m.source && m.kind == StatementKind::Create && m.ddl && isDorisGrammar(c.options.extension) &&
        (m.ddl->object == ObjectKind::View || m.ddl->object == ObjectKind::MaterializedView ||
         (m.ddl->object == ObjectKind::Table && m.ddl->definitions.empty()))) {
      const auto &source = c.model.at(m.source - 1);
      if (source.kind == StatementKind::Select && !source.setOperation)
        m.derivedTableDefinition = std::make_shared<const TableDefinition>(output(source, OutputUse::Relation));
    }
    // Materialized-view layout keys address the outputs of the AS query.
    // Reuse the compiler's wildcard expansion, including EXCLUDE and USING.
    if (m.source && m.kind == StatementKind::Create && m.ddl && m.ddl->columns.empty() &&
        m.ddl->object == ObjectKind::MaterializedView && c.options.extension == SqlExtension::StarRocks) {
      const auto &source = c.model.queries.at(m.source - 1);
      if (!source.setOperation && std::any_of(source.projections.begin(), source.projections.end(),
          [&](const auto &field) { return source.expressions.at(field.expression).kind == ExprKind::Star; }))
        m.derivedTableDefinition = std::make_shared<const TableDefinition>(output(source, OutputUse::Relation));
    }
    if (m.source && m.ddl && m.ddl->verticaProjection)
      validateVerticaProjection(m, c.model.queries.at(m.source - 1));
    if (m.source && m.ddl && (m.ddl->sapAseSelectInto || m.ddl->sqlServerSelectInto)) {
      const auto origin = m.ddl->sqlServerSelectInto ? *m.ddl->sqlServerSelectInto : m.ddl->sapAseSelectInto->origin;
      const std::string operation = m.ddl->sqlServerSelectInto ? "SQL Server SELECT INTO" : "SAP ASE SELECT INTO";
      auto definition = output(c.model.queries.at(m.source - 1));
      if (catalog && catalog->findTable(names, m.ddl->name))
        c.report(DiagnosticCode::DuplicateAlias, origin, operation + " destination already exists");
      std::unordered_set<std::string> columns;
      for (const auto &column : definition.columns) {
        checkStop(c);
        if (column.name.empty()) {
          if (definition.arityKnown)
            c.report(DiagnosticCode::InvalidQueryShape, origin, operation + " requires named output columns");
        } else if (!columns.insert(c.options.sqlServerCaseSensitiveIdentifiers.value_or(false)
                       ? column.name : asciiUpper(column.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, origin,
                   "duplicate " + operation + " output column: " + column.name);
      }
      m.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(definition));
    }
    if (m.source && m.ddl && isEmbeddedJavaSql(c.dialect) &&
        m.kind == StatementKind::Create && m.ddl->object == ObjectKind::Table &&
        !m.ddl->columns.empty()) {
      const auto shape = output(c.model.queries[m.source - 1]);
      if (shape.arityKnown && shape.columns.size() != m.ddl->columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.origin, "CREATE TABLE AS column list does not match the query width");
      std::set<std::string_view> seen;
      for (const auto &column : m.ddl->columns)
        if (!seen.insert(column).second)
          c.report(DiagnosticCode::DuplicateAlias, m.origin, "duplicate CREATE TABLE AS output column: " + column);
    }
    if (m.source && m.ddl && m.ddl->materializeView) {
      const auto &view = *m.ddl->materializeView;
      const auto shape = output(c.model.queries[m.source - 1]);
      const auto &declared = m.ddl->columns;
      const auto checkColumns = [&](const auto &columns) {
        std::set<std::string_view> seen;
        for (const auto &column : columns) {
          checkStop(c);
          if (!seen.insert(column.name).second)
            c.report(DiagnosticCode::InvalidQueryShape, column.origin, "duplicate Materialize view option column: " + column.name);
          const bool listed = declared.empty()
              ? std::any_of(shape.columns.begin(), shape.columns.end(), [&](const auto &c) { return c.name == column.name; })
              : std::find(declared.begin(), declared.end(), column.name) != declared.end();
          if (!listed && (!declared.empty() || shape.complete))
            c.report(DiagnosticCode::UnknownColumn, column.origin, "unknown Materialize view output column: " + column.name);
        }
      };
      if (!declared.empty() && shape.arityKnown && declared.size() != shape.columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.origin, "Materialize view column list does not match the query width");
      checkColumns(view.assertNotNull);
      checkColumns(view.partitionBy);
    }
    std::optional<std::size_t> insertSourceWidth;
    if (m.ext().mysqlLoadData && m.target && m.target->definition && m.target->definition->complete) {
      const auto colOrigin = [&](std::size_t i) { return s.parseOrigins && i < s.parseOrigins->columns.size() ? s.parseOrigins->columns[i] : s.origin; };
      // MySQL permits repeated input columns. Each occurrence consumes a
      // field, and the later value wins.
      for (std::size_t i = 0; i < m.columns.size(); ++i) {
        checkStop(c);
        if (std::none_of(m.target->definition->columns.begin(), m.target->definition->columns.end(),
                        [&](const auto &column) { return columnEquals(column.name, m.columns[i]); }))
          c.report(DiagnosticCode::UnknownColumn, colOrigin(i),
                   "unknown LOAD DATA target column: " + m.columns[i]);
      }
    }
    if ((m.kind == StatementKind::Insert && !m.ext().druidIngestion && !m.ext().couchbaseInsert) || m.ext().h2MergeKeys) {
      const auto colOrigin = [&](std::size_t i) { return s.parseOrigins && i < s.parseOrigins->columns.size() ? s.parseOrigins->columns[i] : s.origin; };
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      const auto label = m.ext().h2MergeKeys ? "MERGE" : m.ext().firebirdUpsert ? "UPDATE OR INSERT" : "INSERT";
      validateTargetColumns(m.columns, makeWrittenParts(s.columns, s.parseOrigins ? s.parseOrigins->columns : std::vector<SourceRange>{}, s.origin), definition, label);
      if (c.options.extension == SqlExtension::Babelfish && definition) {
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          const auto rowversion = std::any_of(definition->columns.begin(), definition->columns.end(),
              [&](const auto &column) {
                return columnEquals(column.name, name) && column.sqlType && column.sqlType->flavor == "rowversion";
              });
          if (rowversion)
            c.report(DiagnosticCode::InvalidQueryShape, colOrigin(i),
                     "Babelfish INSERT cannot explicitly write a ROWVERSION column: " + name);
        }
      }
      if (dialectSemanticTraits(c.dialect).isFlink && definition)
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          if (std::any_of(definition->columns.begin(), definition->columns.end(),
                          [&](const auto &column) { return column.name == name && !column.writable; }))
            c.report(DiagnosticCode::InvalidQueryShape, colOrigin(i),
                     "Flink INSERT cannot write computed or virtual metadata column: " + name);
        }
      if (dialectSemanticTraits(c.dialect).isKsqlDb && m.insertSource == InsertSource::Values) {
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          const bool readOnly = name == "ROWPARTITION" || name == "ROWOFFSET" ||
              (definition && std::any_of(definition->columns.begin(), definition->columns.end(),
                  [&](const auto &column) { return column.name == name && !column.hidden && !column.writable; }));
          if (readOnly)
            c.report(DiagnosticCode::InvalidQueryShape, colOrigin(i),
                     "ksqlDB INSERT VALUES cannot write metadata column: " + name);
        }
      }
      if (dialectSemanticTraits(c.dialect).isH2 && definition && !m.rows.empty())
        validateH2GeneratedValueRows(m, *definition);
      if (dialectSemanticTraits(c.dialect).isHsqlDb && definition && !m.rows.empty())
        validateHsqlDbInsertPeriodValues(m, *definition);
      if (m.ext().firebirdUpsert)
        validateFirebirdUpsert(m, s, definition);
      if (m.nativeUpsert && definition && definition->primaryKeyKnown) {
        if (m.nativeUpsert->mode == NativeUpsertMode::HanaPrimaryKey && definition->primaryKey.empty())
          c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                   "SAP HANA WITH PRIMARY KEY needs a primary key on the target");
        if (!m.columns.empty() && m.nativeUpsert->mode != NativeUpsertMode::Phoenix)
          for (const auto &key : definition->primaryKey) {
            checkStop(c);
            if (std::none_of(m.columns.begin(), m.columns.end(),
                            [&](const auto &column) { return columnEquals(column, key); }))
              c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                       "UPSERT must supply the target primary key column: " + key);
          }
      }
      if (m.ext().h2MergeKeys) {
        validateTargetColumns(*m.ext().h2MergeKeys, makeWrittenParts(*s.ext().h2MergeKeys, {}, s.target ? s.target->sourceRange : s.origin), definition, "MERGE KEY");
        if (m.ext().h2MergeKeys->empty() && definition && definition->primaryKeyKnown &&
            definition->primaryKey.empty())
          c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                   m.ext().h2Replace ? "H2 REPLACE requires a primary key on the target"
                               : "H2 MERGE without KEY requires a primary key on the target");
        if (!m.columns.empty() && !m.rows.empty()) {
          const auto *keys = m.ext().h2MergeKeys->empty()
              ? definition && definition->primaryKeyKnown ? &definition->primaryKey : nullptr
              : &*m.ext().h2MergeKeys;
          if (keys)
            for (const auto &key : *keys)
              if (std::none_of(m.columns.begin(), m.columns.end(),
                              [&](const auto &column) { return columnEquals(column, key); }))
                c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                         "H2 MERGE key must be included in the value columns: " + key);
        }
      }
      const auto validateWidth = [&](std::size_t supplied, SourceRange origin) {
        if (m.ext().h2MergeKeys && definition && definition->complete && definition->arityKnown) {
          if (supplied != definition->columns.size())
            c.report(DiagnosticCode::InvalidQueryShape, origin,
                     "H2 MERGE row width must match the target column count");
        } else {
          validateImplicitInsertWidth(m, supplied, origin);
        }
      };
      for (const auto &row : m.rows) {
        const auto location=row.empty()?m.origin:SourceRange{
            m.expressions.at(row.front()).origin.begin,m.expressions.at(row.back()).origin.end};
        if (!m.rows.empty() && row.size()!=m.rows.front().size())
          c.report(DiagnosticCode::InvalidQueryShape,location,"VALUES row widths differ");
        if (!m.columns.empty() && row.size()!=m.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, location, std::string(label) + " column/value counts differ");
      }
      if (m.source) {
        const auto &source = c.model.queries[m.source - 1];
        const auto sourceOutput = output(source);
        if (sourceOutput.arityKnown) {
          insertSourceWidth = sourceOutput.columns.size();
          if (!m.columns.empty() && m.columns.size() != sourceOutput.columns.size())
            c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                     std::string(label) + " column/source query counts differ");
          else if (m.columns.empty())
            validateWidth(sourceOutput.columns.size(), source.origin);
        }
      } else if (m.columns.empty() && !m.rows.empty()) {
        const auto &row = m.rows.front();
        if (!row.empty())
          validateWidth(row.size(),
              {m.expressions[row.front()].origin.begin, m.expressions[row.back()].origin.end});
      }
    }
    const bool couchbaseQuery = dialectSemanticTraits(c.dialect).isCouchbaseSql && m.kind == StatementKind::Select;
    for (const auto &item : m.ext().clickHouseScalars)
      bind(m, item.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (couchbaseQuery)
      bindCouchbaseDeclarations(m, visible, ctes, outer, pendingQueries, visibleShape);
    for (auto &p : m.projections) {
      resolveTrinoProjection(m, p, visible);
      bind(m, p.expression, visible, false, ctes, outer, pendingQueries,
           visibleShape);
      if (dialectSemanticTraits(c.dialect).isMariaDb && m.context.environment == SemanticEnvironment::Sql &&
          m.expressions.at(p.expression).kind == ExprKind::Row)
        c.report(DiagnosticCode::InvalidQueryShape, m.expressions.at(p.expression).origin,
                 "a MariaDB SELECT output requires a scalar value at each position");
      if (isDorisGrammar(c.options.extension) && p.alias.empty()) {
        const auto &access = m.expressions.at(p.expression);
        if (access.kind == ExprKind::Subscript && access.value == "." && access.operands.size() == 2) {
          p.alias = m.expressions.at(access.operands.back()).value;
          p.implicitAlias = true;
        }
      }
      if (m.context.redshiftSuperSettings && (p.alias.empty() || p.implicitAlias)) {
        const auto *path = &m.expressions.at(p.expression);
        while (path->kind == ExprKind::Subscript && path->value != ".")
          path = &m.expressions.at(path->operands.front());
        if (path->dialectOrEmpty().redshiftSuperColumnParts || (path->kind == ExprKind::Subscript && path->value == ".")) {
          const auto name = path->dialectOrEmpty().redshiftSuperColumnParts ? path->name.back() :
              m.expressions.at(path->operands.back()).value;
          p.alias = canonicalIdentifier(c.dialect, name, m.context.redshiftSuperSettings->caseSensitiveIdentifiers);
          p.implicitAlias = true;
        }
      }
      bindCompositeProjection(m, p);
      for (const auto &replacement : p.replacements)
        bind(m, replacement.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (s.ext().googleSqlValueTable)
      m.mutExt().googleSqlValueTable = googleSqlValueFields(m, s.ext().googleSqlValueTable->syntax, visible, *visibleShape);
    if (dialectSemanticTraits(c.dialect).isGoogleSql && m.kind == StatementKind::Select && m.distinct && !m.from)
      c.report(DiagnosticCode::InvalidQueryShape, s.origin, "GoogleSQL SELECT DISTINCT requires FROM");
    if (m.ext().sqlServerOutput && isSqlServerJsonOutput(m.ext().sqlServerOutput->mode))
      validateJsonOutputNames(m);
    for (const auto &window : m.namedWindows)
      for (auto key : window.keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    bind(m, m.prewhere, visible, false, ctes, outer, pendingQueries, visibleShape);
    const bool sqlAnywhereAliases = dialectSemanticTraits(c.dialect).isSqlAnywhere && m.kind == StatementKind::Select;
    if (!couchbaseQuery) bind(m, m.where, visible, sqlAnywhereAliases, ctes, outer, pendingQueries, visibleShape, 1, false, sqlAnywhereAliases);
    if (const auto &w = m.ext().cqlWrite; w && w->ifCondition) { ExprId cond = w->ifCondition; bind(m, cond, visible, false, ctes, outer, pendingQueries, visibleShape); m.mutExt().cqlWrite->ifCondition = cond; }
    if (const auto &w = m.ext().cqlWrite; w && !w->deleteTargets.empty()) for (std::size_t ti = 0; ti < w->deleteTargets.size(); ++ti) { ExprId t = w->deleteTargets[ti]; bind(m, t, visible, false, ctes, outer, pendingQueries, visibleShape); m.mutExt().cqlWrite->deleteTargets[ti] = t; }
    if (m.ext().teradataSample)
      for (const auto &group : m.ext().teradataSample->groups)
        bind(m, group.predicate, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.ext().exasolSkyline) {
      for (const auto &term : m.ext().exasolSkyline->terms)
        bind(m, term.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (const auto key : m.ext().exasolSkyline->partitionBy)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (m.ext().sqlServerCreateStatistics)
      bind(m, m.ext().sqlServerCreateStatistics->filter, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.ext().postgresStatistics) {
      for (const auto &element : m.ext().postgresStatistics->elements)
        bind(m, element.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
      validatePostgresStatistics(c, m);
    }
    if (m.ext().mysqlHandler && m.ext().mysqlHandler->action == MySqlHandlerAction::Read)
      for (const auto &value : m.expressions) {
        if (value.kind != ExprKind::Call || value.value == "KEYWORD" ||
            builtinOperator(c.dialect, value.name, value.nameQuoted, value.argumentCount())) continue;
        if (value.name.size() > 1 ||
            (catalog && catalog->current() && !catalog->findRoutines(names, value.name, false).empty()))
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "HANDLER READ does not allow stored functions");
      }
    if (m.rowPolicy)
      bind(m, m.rowPolicy->check, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.hierarchy) {
      bind(m, m.hierarchy->startWith, visible, false, ctes, outer, pendingQueries, visibleShape);
      bind(m, m.hierarchy->connectBy, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    bind(m, m.qualify, visible, true, ctes, outer, pendingQueries, visibleShape,
         1, false, dialectSemanticTraits(activeProfile()).bindsQualifyInputFirst);
    if (m.qualify && c.options.extension == SqlExtension::FabricWarehouse) {
      std::vector<ExprId> pending{m.qualify};
      std::vector<bool> seen(m.expressions.size());
      while (!pending.empty()) {
        checkStop(c);
        const auto id = pending.back();
        pending.pop_back();
        if (!id || seen[id]) continue;
        seen[id] = true;
        const auto &expression = m.expressions[id];
        if (expression.outputColumn && !lookup(Frame{&m, visible, visibleShape}, expression).bindings.empty())
          c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
                   "Fabric Warehouse QUALIFY alias conflicts with an input column");
        pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
      }
    }
    if (m.ext().tdengineWindow) {
      for (const auto key : m.ext().tdengineWindow->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (const auto value : m.ext().tdengineWindow->fillValues)
        bind(m, value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    }
    if (m.ext().questDbLatest) {
      bind(m, m.ext().questDbLatest->timestamp, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (auto key : m.ext().questDbLatest->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (m.ext().questDbSample)
      for (const auto &fill : m.ext().questDbSample->fill)
        // QuestDB 9.1 retains the PREV argument in the syntax and uses the current slot for interpolation.
        if (fill.kind == QuestDbFillKind::Value)
          bind(m, fill.value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    bind(m, m.systemTime, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    if (m.limitBy) {
      bind(m, m.limitBy->count, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      bind(m, m.limitBy->offset, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      for (auto key : m.limitBy->keys)
        bind(m, key, visible, true, ctes, outer, pendingQueries, visibleShape);
      for (const auto &item : m.limitBy->order)
        bind(m, item.expression, visible, true, ctes, outer, pendingQueries, visibleShape);
    }
    bind(m, m.ext().verticaProjectionSegmentation, visible, true, ctes, outer, pendingQueries,
         visibleShape, 1, false, true);
    const bool mysqlAliases = dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql);
    const bool expressionAliases = sqlAnywhereAliases || dialectSemanticTraits(activeProfile()).allowsExpressionAliases;
    const bool oracleGroupingAliases =
        featureStatus(c.dialect, c.options, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available;
    const bool oracleGroupingPositions = m.context.oracleGroupByPositionEnabled &&
        featureStatus(c.dialect, c.options, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available;
    if (dialectSemanticTraits(c.dialect).isOracle && m.kind == StatementKind::Select &&
        (m.groupByAll || (oracleGroupingPositions && !m.groupBy.empty())))
      expandOracleGroupingWildcards(m, visible, *visibleShape);
    const bool starOutput = std::any_of(
        m.projections.begin(), m.projections.end(), [&](const auto &p) {
          return m.expressions[p.expression].kind == ExprKind::Star || p.compositeFields;
        });
    std::optional<std::size_t> outputWidth;
    if (m.hasCompositeExpansion) {
      outputWidth = 0;
      for (const auto &p : m.projections) {
        if (p.compositeFields ? !p.compositeFields->arityKnown :
                               m.expressions.at(p.expression).kind == ExprKind::Star) {
          outputWidth.reset();
          break;
        }
        *outputWidth += p.compositeFields ? p.compositeFields->columns.size() : 1;
      }
    }
    if (m.ext().mySqlQueryGroup && m.tables.front().definition && m.tables.front().definition->arityKnown)
      outputWidth = m.tables.front().definition->columns.size();
    const bool h2GroupByPosition = m.ext().h2ActiveMode == SqlExtension::H2Postgres ||
                                   (m.ext().h2ActiveMode && h2MySqlFamilyMode(*m.ext().h2ActiveMode));
    auto ordinal = [&](ExprId id, bool positions, const char *clause, bool h2Group = false) {
      auto &e = m.expressions[id];
      const auto &literal = h2Group && e.kind == ExprKind::Unary && (e.value == "+" || e.value == "-") &&
          e.operands.size() == 1 ? m.expressions.at(e.operands.front()) : e;
      const bool integer =
          literal.kind == ExprKind::Number && !literal.value.empty() &&
          literal.value.find_first_not_of("0123456789") == std::string::npos;
      if (dialectSemanticTraits(c.dialect).isPostgres && c.options.extension != SqlExtension::DuckDb) {
        if ((e.kind == ExprKind::Number && !integer) ||
            e.kind == ExprKind::String || e.kind == ExprKind::Boolean ||
            e.kind == ExprKind::Null) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string("non-integer constant in ") + clause);
          return;
        }
        if (e.kind == ExprKind::Unary && e.value == "-" &&
            e.operands.size() == 1 &&
            m.expressions[e.operands[0]].kind == ExprKind::Number) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string(clause) +
                       " position is outside the SELECT list");
          return;
        }
      }
      if (!positions || !integer)
        return;
      try {
        auto number = std::stoull(literal.value);
        if (!number || (h2Group && e.kind == ExprKind::Unary && e.value == "-") || (!starOutput && number > m.projections.size()) ||
            (outputWidth && number > *outputWidth)) {
          if (c.options.extension == SqlExtension::ClickHouse && std::string_view(clause) == "GROUP BY") return; c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string(clause) +
                       " position is outside the SELECT list");
          return;
        }
        // '*' expands to an output shape that need not have one projection
        // node per column. Keep that case unresolved instead of guessing.
        if (!starOutput)
          e.outputColumn = std::size_t(number - 1);
        else if (dialectSemanticTraits(c.dialect).isTrino && m.hasCompositeExpansion && outputWidth) {
          for (std::size_t index = 0; index < m.projections.size(); ++index) {
            const auto &fields = m.projections[index].compositeFields;
            const auto width = fields ? fields->columns.size() : 1;
            if (number <= width) {
              e.outputColumn = index;
              e.extraMut().expandedOutputField = fields ? std::uint32_t(number) : 0;
              break;
            }
            number -= width;
          }
        }
      } catch (const std::out_of_range &) {
        c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                 std::string(clause) + " position is outside the SELECT list");
      }
    };
    if (m.kind == StatementKind::Select) {
      for (auto id : m.groupBy) {
        if (!oracleGroupingPositions) {
          ordinal(id, mysqlAliases || dialectSemanticTraits(c.dialect).isPostgres || dialectSemanticTraits(c.dialect).isSqlite ||
                       isDataFusionSql(c.dialect) || h2GroupByPosition, "GROUP BY", h2GroupByPosition);
          continue;
        }
        if (const auto position = oracleGroupingPosition(m, id)) {
          auto &key = m.expressions.at(id);
          if (*position == std::numeric_limits<std::size_t>::max())
            c.report(DiagnosticCode::UnsupportedSyntax, key.origin, "cannot resolve this Oracle GROUP BY position exactly");
          else if (!*position || (!starOutput && *position > m.projections.size()))
            c.report(DiagnosticCode::InvalidQueryShape, key.origin, "GROUP BY position is outside the SELECT list");
          else if (!starOutput)
            key.outputColumn = *position - 1;
        }
      }
      for (const auto &order : m.orderBy)
        ordinal(order.expression, !couchbaseQuery, "ORDER BY");
      if (dialectSemanticTraits(c.dialect).isPostgres)
        for (const auto key : m.distinctOn)
          ordinal(key, true, "DISTINCT ON");
    }
    if (!couchbaseQuery)
      for (auto id : m.groupBy)
        bind(m, id, visible,
             oracleGroupingAliases || expressionAliases || dialectSemanticTraits(c.dialect).isPostgres, ctes, outer,
             pendingQueries, visibleShape, 1, true, expressionAliases);
    if (m.ext().ksqlQuery && m.ext().ksqlQuery->partition)
      for (const auto key : m.ext().ksqlQuery->partition->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    bind(m, m.having, visible, oracleGroupingAliases || expressionAliases, ctes, outer, pendingQueries,
         visibleShape, 1, true, true, mysqlAliases);
    if (m.qualify && !m.orderBy.empty() && c.options.extension == SqlExtension::StarRocks) {
      // StarRocks applies QUALIFY in a wrapper query. Its ORDER BY can see
      // projected names, but cannot see the inner relation qualifiers.
      auto definition = output(m);
      definition.name = "__QUALIFY__TABLE";
      const auto &filter = m.expressions[m.qualify];
      definition.columns.push_back({"__QUALIFY__VALUE", m.expressions[filter.operands.front()].type});
      ModelTable wrapper;
      wrapper.name = {definition.name};
      wrapper.alias = definition.name;
      wrapper.pseudo = true;
      wrapper.definition = std::make_shared<const TableDefinition>(std::move(definition));
      const Visible orderScope{m.tables.size()};
      m.scope.tables.push_back({wrapper.alias, m.tables.size()});
      m.tables.push_back(std::move(wrapper));
      const auto orderShape = shapeForTables(m, orderScope);
      for (const auto &o : m.orderBy)
        bind(m, o.expression, orderScope, false, ctes, outer, pendingQueries, orderShape);
    } else {
      for (const auto &o : m.orderBy)
        bind(m, o.expression, visible, true, ctes, outer, pendingQueries,
             visibleShape, 1, false, expressionAliases || dialectSemanticTraits(c.dialect).isExasol);
    }
    bind(m, m.ext().cubridOrderFilter, visible, false, ctes, outer, pendingQueries, visibleShape);
    bindFill(visible, outer, visibleShape);
    if (m.ext().sparkPartitioning) {
      for (const auto key : m.ext().sparkPartitioning->keys)
        bind(m, key, visible, true, ctes, outer, pendingQueries, visibleShape, 1, false, true);
      for (const auto &key : m.ext().sparkPartitioning->localOrder)
        bind(m, key.expression, visible, true, ctes, outer, pendingQueries, visibleShape, 1, false, true);
    }
    for (const auto key : m.distinctOn)
      bind(m, key, visible, !m.ext().irisDistinctBy, ctes, outer, pendingQueries, visibleShape);
    for (std::size_t i = 0; i < m.relations.size(); ++i)
      if (m.relations[i].condition) {
        auto scope = relationLeaves(m, RelationId(i + 1), [&] { checkStop(c); });
        bind(m, m.relations[i].condition, scope, false, ctes, outer,
             pendingQueries, shapes[i]);
      }
    for (const auto &target : m.deleteTargets)
      if (std::none_of(m.tables.begin(), m.tables.end(), [&](const auto &t) {
            return (t.name == target && !(dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql) && !t.alias.empty())) ||
                   (target.size() == 1 && !t.alias.empty() &&
                    t.alias == target.front());
          }))
        c.report(DiagnosticCode::UnknownTable, s.origin,
                 "DELETE target is not present in FROM/JOIN");
    const Visible targetVisible =
        m.targetTable ? Visible{*m.targetTable} : Visible{};
    const auto targetShape = shapeForTables(m, targetVisible);
    const bool derbyMerge = dialectSemanticTraits(c.dialect).isDerby && m.kind == StatementKind::Merge;
    auto bindAssignments =
        [&](const std::vector<Assignment> &assignments, const Visible &rhsScope,
            std::shared_ptr<const Shape> rhsShape, bool multi) {
          std::vector<std::pair<std::string,bool>> assignedColumns;
          const bool strictAssignments = dialectSemanticTraits(c.dialect).usesStrictDmlAssignments ||
                                         derbyMerge ||
                                         (dialectSemanticTraits(c.dialect).isDb2 && m.kind == StatementKind::Merge);
          for (const auto &a : assignments) {
            if (a.sqlServerVariable) {
              const auto &variable = m.expressions.at(a.sqlServerVariable);
              // A read can be an external parameter. A DML destination must
              // name a writable scalar in the current batch or procedure.
              if (!variable.localSymbol && !variable.sqlServerOrEmpty().scalar && !names.sqlServerScalarsComplete)
                resolveSqlServerScalar(variable.value, variable.origin, true);
              bind(m, a.sqlServerVariable, {}, false, ctes, outer, pendingQueries, {});
            }
            for (std::size_t i=0;i<a.targets.size();++i) {
              const auto e=a.targets[i];
              const auto &destination=m.expressions[e];
              const bool partial=destination.kind==ExprKind::Subscript;
              const auto root=partial?destination.operands.front():e;
              auto &targetName = m.expressions[root].name;
              std::vector<std::string> writtenName;
              if (derbyMerge && targetName.size() > 1) {
                // Derby resolves a MERGE assignment on the target using the
                // final column name, independent of its written qualifier.
                writtenName = std::move(targetName);
                targetName = {writtenName.back()};
              }
              m.expressions[root].localSymbol = 0;
              bind(m, root, multi ? visible : targetVisible, false, ctes, outer,
                   pendingQueries, multi ? visibleShape : targetShape);
              if (!writtenName.empty()) targetName = std::move(writtenName);
              if (partial) {
                for (auto part=std::next(destination.operands.begin());part!=destination.operands.end();++part)
                  bind(m,*part,rhsScope,false,ctes,outer,pendingQueries,rhsShape);
                const auto &assigned=m.expressions[a.value];
                const auto &value=assigned.kind==ExprKind::Row && assigned.operands.size()==a.targets.size()
                    ?m.expressions[assigned.operands[i]]:assigned;
                if (value.kind==ExprKind::Default)
                  c.report(DiagnosticCode::InvalidQueryShape,value.origin,
                           "DEFAULT is unavailable for a subscripted assignment");
              }
              const auto &target = m.expressions[root];
              if (c.options.extension == SqlExtension::Babelfish && target.binding &&
                  target.binding->scope == m.id && target.binding->table < m.tables.size()) {
                const auto &definition = m.tables[target.binding->table].definition;
                if (definition && target.binding->column < definition->columns.size()) {
                  const auto &column = definition->columns[target.binding->column];
                  if (column.sqlType && column.sqlType->flavor == "rowversion")
                    c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                             "Babelfish UPDATE cannot write a ROWVERSION column: " + column.name);
                }
              }
              if (a.sqlServerOperation == SqlServerScalarOperator::XmlModify) {
                const ColumnDefinition *column = nullptr;
                if (target.binding && target.binding->scope == m.id && target.binding->table < m.tables.size()) {
                  const auto &definition = m.tables[target.binding->table].definition;
                  if (definition && target.binding->column < definition->columns.size())
                    column = &definition->columns[target.binding->column];
                }
                validateSqlServerXmlModify(column ? column->sqlType.get() : nullptr,
                                           column ? column->type : ValueType::Unknown, target.origin);
              }
              if(m.kind==StatementKind::TriggerSet && !outer.empty() &&
                 outer.back().query->trigger && target.name.size()==2 &&
                 asciiUpper(target.name.front())=="NEW") {
                const auto &trigger=*outer.back().query->trigger;
                if(trigger.timing!=TriggerTiming::Before || trigger.event==TriggerEvent::Delete)
                  c.report(DiagnosticCode::InvalidQueryShape,target.origin,
                           "SET NEW is only valid in a BEFORE INSERT or BEFORE UPDATE trigger");
              }
              if (strictAssignments && !target.name.empty()) {
                if (std::any_of(assignedColumns.begin(), assignedColumns.end(),
                                [&](const auto &previous) {
                                  return (!partial || !previous.second) && columnEquals(previous.first,target.name.back());
                                }))
                  c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                           "target column is assigned more than once in the "
                           "same SET clause");
                assignedColumns.emplace_back(target.name.back(),partial);
              }
            }
            bind(m, a.value, rhsScope, false, ctes, outer, pendingQueries,
                 rhsShape, std::max<std::size_t>(1, a.targets.size()));
          }
        };
    const auto bindPortion = [&](const auto &portion,
                                 const std::vector<Assignment> &assignments, const Visible &scope,
                                 const std::shared_ptr<const Shape> &relationShape) {
      if (!portion) return;
      bind(m, portion->from, scope, false, ctes, outer, pendingQueries, relationShape);
      bind(m, portion->to, scope, false, ctes, outer, pendingQueries, relationShape);
      validateDb2BusinessPortion(c, m, *portion, assignments);
    };
    if (m.kind == StatementKind::Merge) {
      bind(m, m.mergeOn, visible, false, ctes, outer, pendingQueries,
           visibleShape);
      Visible sourceVisible;
      for (auto table : visible)
        if (!m.targetTable || table != *m.targetTable)
          sourceVisible.push_back(table);
      const auto sourceShape = shapeForTables(m, sourceVisible);
      const auto disallowDerbyMergeAggregates = [&](ExprId root) {
        if (!root) return;
        std::vector<ExprId> remaining{root};
        while (!remaining.empty()) {
          checkStop(c);
          const auto &value = m.expressions.at(remaining.back());
          remaining.pop_back();
          if (value.kind == ExprKind::Call) {
            const auto builtin = builtinOperator(derbySemanticDialect(), value.name, value.nameQuoted, value.operands.size());
            if (value.routineKind == RoutineKind::Aggregate ||
                (!value.routineResolved && builtin && builtin->kind == RoutineKind::Aggregate))
              c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                       "Derby MERGE does not accept an aggregate expression in this clause");
          }
          remaining.insert(remaining.end(), value.operands.begin(), value.operands.end());
        }
      };
      if (derbyMerge && m.target && sourceVisible.size() == 1) {
        disallowDerbyMergeAggregates(m.mergeOn);
        const auto &sourceTable = m.tables.at(sourceVisible.front());
        const auto &target = *m.target;
        const auto visibleName = [](const ModelTable &table) {
          return !table.alias.empty() ? table.alias : table.name.back();
        };
        if (visibleName(sourceTable) == visibleName(target))
          c.report(DiagnosticCode::DuplicateAlias, sourceTable.sourceNameOrigin,
                   "Derby MERGE source and target must have different correlation names");
        const auto checkRelation = [&](const ModelTable &table, const bool source) {
          if (table.definition && table.definition->kindKnown && table.definition->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, table.sourceNameOrigin,
                     source ? "Derby MERGE source must be a base table or table function"
                            : "Derby MERGE target must be a base table");
        };
        checkRelation(sourceTable, true);
        checkRelation(target, false);
      }
      for (std::size_t i = 0; i < m.mergeClauses.size(); ++i) {
        const auto &clause = m.mergeClauses[i];
        const auto &branchVisible =
            derbyMerge || clause.match == MergeMatch::Matched ? visible
            : clause.match == MergeMatch::NotMatchedTarget ? sourceVisible
                                                           : targetVisible;
        const auto branchShape =
            derbyMerge || clause.match == MergeMatch::Matched ? visibleShape
            : clause.match == MergeMatch::NotMatchedTarget ? sourceShape
                                                           : targetShape;
        bind(m, clause.condition, branchVisible, false, ctes, outer,
             pendingQueries, branchShape);
        bind(m, clause.deleteWhere, branchVisible, false, ctes, outer,
             pendingQueries, branchShape);
        if (clause.db2Signal)
          bind(m, clause.db2Signal->message, branchVisible, false, ctes, outer,
               pendingQueries, branchShape);
        bindAssignments(clause.assignments, branchVisible, branchShape, false);
        bindPortion(clause.db2BusinessPortion, clause.assignments, branchVisible, branchShape);
        for (auto id : clause.values)
          bind(m, id, branchVisible, false, ctes, outer, pendingQueries,
               branchShape);
        if (derbyMerge) {
          disallowDerbyMergeAggregates(clause.condition);
          for (const auto &assignment : clause.assignments) disallowDerbyMergeAggregates(assignment.value);
          for (const auto value : clause.values) disallowDerbyMergeAggregates(value);
        }
        if (derbyMerge && clause.match == MergeMatch::NotMatchedTarget && m.targetTable) {
          auto remaining = clause.values;
          if (clause.condition) remaining.push_back(clause.condition);
          while (!remaining.empty()) {
            checkStop(c);
            const auto &value = m.expressions.at(remaining.back());
            remaining.pop_back();
            const auto target = *m.targetTable;
            bool targetReference = value.binding && value.binding->scope == m.id && value.binding->table == target;
            if (!value.binding && value.kind == ExprKind::Name && value.name.size() > 1) {
              const std::vector<std::string> qualifier(value.name.begin(), value.name.end() - 1);
              targetReference = matchesTable(m, target, qualifier);
            }
            if (targetReference)
              c.report(DiagnosticCode::UnknownColumn, value.origin,
                       "Derby MERGE WHEN NOT MATCHED cannot refer to the target row");
            remaining.insert(remaining.end(), value.operands.begin(), value.operands.end());
          }
        }
        validateTargetColumns(clause.columns,makeWrittenParts(s.mergeClauses[i].columns,s.mergeClauses[i].columnOrigins,s.mergeClauses[i].origin),
                              m.target?m.target->definition.get():nullptr,"MERGE INSERT");
        if (clause.action == MergeAction::Insert && !clause.defaultValues && clause.columns.empty())
          validateImplicitInsertWidth(m, clause.values.size(), clause.origin);
      }
      if (dialectSemanticTraits(c.dialect).isOracle && m.targetTable) {
        std::set<std::string> keys;
        std::vector<ExprId> pending{m.mergeOn};
        std::set<ExprId> seen;
        while (!pending.empty()) {
          checkStop(c);
          const auto id = pending.back();
          pending.pop_back();
          if (!seen.insert(id).second)
            continue;
          const auto &e = m.expressions.at(id);
          if (e.kind == ExprKind::Name && !e.name.empty()) {
            bool target = e.binding && e.binding->scope == m.id &&
                          e.binding->table == *m.targetTable;
            if (!e.binding && e.name.size() > 1 && m.target) {
              const std::vector<std::string> qualifier(e.name.begin(), e.name.end() - 1);
              target = matchesTable(m, *m.targetTable, qualifier);
            }
            if (target)
              keys.insert(e.name.back());
          }
          pending.insert(pending.end(), e.operands.begin(), e.operands.end());
        }
        m.mutExt().oracleMergeOnColumns.assign(keys.begin(), keys.end());
        for (const auto &clause : m.mergeClauses)
          for (const auto &a : clause.assignments)
            for (auto id : a.targets) {
              const auto &e = m.expressions.at(id);
              if (!e.name.empty() && keys.count(e.name.back()))
                c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                         "Oracle MERGE cannot update a target column "
                         "referenced by ON");
            }
      }
    }
    bindAssignments(
        m.assignments, m.kind == StatementKind::Insert ? Visible{} : visible,
        m.kind == StatementKind::Insert ? std::make_shared<const Shape>()
                                        : visibleShape,
        s.targetInTables && s.kind == StatementKind::Update);
    if (m.ext().oracleErrorLogging && m.ext().oracleErrorLogging->tag)
      bind(m, m.ext().oracleErrorLogging->tag, visible, false, ctes, outer, pendingQueries, visibleShape);
    bindPortion(m.ext().db2BusinessPortion, m.assignments, targetVisible, targetShape);
    for (const auto &row : m.rows)
      for (auto e : row)
        bind(m, e, {}, false, ctes, outer, pendingQueries,
             std::make_shared<const Shape>());
    if (!m.ext().couchbaseUpdates.empty())
      bindCouchbaseUpdates(m, targetVisible, ctes, outer, pendingQueries, targetShape);
    if (m.ext().couchbaseInsert && m.ext().couchbaseInsert->key)
      bindCouchbaseInsertSource(m, ctes, outer, pendingQueries);
    std::optional<std::size_t> excludedTable;
    for (std::size_t i = 0; i < m.conflicts.size(); ++i) {
      checkStop(c);
      auto &arm = m.conflicts[i];
      for (const auto &target : arm.targets)
        bind(m, target.expression, targetVisible, false, ctes, outer, pendingQueries, targetShape);
      bind(m, arm.targetWhere, targetVisible, false, ctes, outer, pendingQueries, targetShape);
      Visible conflictVisible = targetVisible;
      auto conflictShape = targetShape;
      const bool openGaussExcluded = c.options.extension == SqlExtension::OpenGauss &&
          arm.action == ConflictAction::DuplicateKey && c.options.openGaussMode != OpenGaussMode::MySql;
      if ((arm.action == ConflictAction::Update || arm.action == ConflictAction::Select ||
           openGaussExcluded) && m.target) {
        // SQLite gives a target explicitly named or aliased excluded priority
        // over the proposed row of the same name.
        const auto &targetName = m.target->alias.empty() ? m.target->name.back() : m.target->alias;
        if (!dialectSemanticTraits(c.dialect).isSqlite || asciiUpper(targetName) != "EXCLUDED") {
          if (!excludedTable) {
            auto excluded = *m.target;
            excluded.name = {"excluded"};
            excluded.alias = "excluded";
            excluded.pseudo = true;
            excludedTable = m.tables.size();
            m.scope.tables.push_back({excluded.alias, *excludedTable});
            m.tables.push_back(std::move(excluded));
          }
          arm.incomingTable = excludedTable;
          conflictVisible.push_back(*excludedTable);
        }
      }
      if (!arm.rowAlias.empty() && m.target) {
        if (relationEquals(arm.rowAlias, m.target->name.back()))
          c.report(DiagnosticCode::DuplicateAlias, s.conflicts[i].origin,
                   "inserted row alias conflicts with the target table");
        auto incoming = insertedRow(m, arm);
        arm.incomingTable = m.tables.size();
        conflictVisible.push_back(*arm.incomingTable);
        m.scope.tables.push_back({incoming.alias, *arm.incomingTable});
        m.tables.push_back(std::move(incoming));
        // MySQL also exposes incoming columns to unqualified references.
        conflictShape = shapeForTables(m, conflictVisible);
      }
      bindAssignments(arm.assignments, conflictVisible, conflictShape, false);
      bind(m, arm.where, conflictVisible, false, ctes, outer, pendingQueries, conflictShape);
    }
    Visible returnVisible = visible;
    auto returnShape = visibleShape;
    if (dialectSemanticTraits(activeProfile()).isNativeOracle &&
        m.kind == StatementKind::Merge && m.targetTable && !m.returning.empty()) {
      returnVisible = {*m.targetTable};
      returnShape = shapeForTables(m, returnVisible);
    }
    if (s.ext().postgresReturning && m.target) { PostgresReturning<NamePart> ret; ret.origin = s.ext().postgresReturning->origin; for (const auto &a : s.ext().postgresReturning->aliases) ret.aliases.push_back({a.version, {a.name, false, a.origin}, a.origin}); bindPostgresReturning(ret, m, returnVisible); }
    if (s.ext().firebirdReturning && m.target) {
      for (const auto version : {DmlRowVersion::Old, DmlRowVersion::New}) {
        auto row = *m.target;
        row.alias = version == DmlRowVersion::Old ? "OLD" : "NEW";
        row.name = {row.alias};
        row.pseudo = true;
        row.rowVersion = version;
        returnVisible.push_back(m.tables.size());
        m.scope.tables.push_back({row.alias, m.tables.size()});
        m.tables.push_back(std::move(row));
      }
    }
    const bool sqlServerOutput = dialectSemanticTraits(c.dialect).isSqlServer && (!m.returning.empty() || m.ext().outputInto);
    if (sqlServerOutput && m.target && m.targetTable) {
      // T-SQL OUTPUT reads the target through inserted/deleted. Other
      // source relations are accessible only by qualified column references.
      returnVisible.erase(std::remove(returnVisible.begin(),returnVisible.end(),*m.targetTable),returnVisible.end());
      returnShape=std::make_shared<const Shape>();
      for (const auto *label : {"inserted", "deleted"}) {
        if ((m.kind == StatementKind::Insert &&
             std::string(label) == "deleted") ||
            (m.kind == StatementKind::Delete &&
             std::string(label) == "inserted"))
          continue;
        auto pseudo = *m.target;
        pseudo.name = {label};
        pseudo.alias = label;
        pseudo.pseudo = true;
        returnVisible.push_back(m.tables.size());
        m.scope.tables.push_back({label, m.tables.size()});
        m.tables.push_back(std::move(pseudo));
      }
    }
    const auto bindOutput=[&](const ModelProjection &p) {
      const auto &expression=m.expressions.at(p.expression);
      if (sqlServerOutput && expression.kind==ExprKind::Star && expression.name.empty())
        c.report(DiagnosticCode::InvalidQueryShape,expression.origin,
                 "OUTPUT star requires a row or table qualifier");
      bind(m, p.expression, returnVisible, false, ctes, outer, pendingQueries,
           returnShape);
    };
    for (auto &p : m.returning) {
      bindOutput(p);
      bindCompositeProjection(m, p);
    }
    if (m.ext().outputInto)
      for (const auto &p:m.ext().outputInto->projections) bindOutput(p);
    for (auto e : m.returningInto)
      bind(m, e, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>(), 1, false, false, false, false, false, m.context.oraclePlSql);
    for (auto e : m.ext().oracleBulkSelectInto)
      bind(m, e, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>(), 1, false, false, false, false, false, true);
    // SQL++ LIMIT and OFFSET can read enclosing bindings, but not
    // declarations of the query whose rows they are bounding.
    if (!m.ext().couchbaseBindings.empty()) couchbaseLocalNames.erase(m.id);
    const Frames noPaginationOuter;
    const auto &paginationOuter = dialectSemanticTraits(c.dialect).isSqlite || dialectSemanticTraits(c.dialect).isOracle
        ? noPaginationOuter : outer;
    if ((m.limit || m.offset) && hasFeatureGrammar(activeProfile(), SqlFeature::PostgresPaginationScope)) {
      // Resolve before checking the owner. Hiding the current FROM would
      // silently bind an illegal inner reference to a same-named outer row.
      postgresPaginationScopes.insert(m.id);
      struct LeavePagination {
        std::unordered_set<QueryId> &scopes;
        QueryId id;
        ~LeavePagination() { scopes.erase(id); }
      } leavePagination{postgresPaginationScopes, m.id};
      for (auto id : {m.limit, m.offset})
        bind(m, id, visible, false, ctes, paginationOuter, pendingQueries, visibleShape);
    } else {
      bind(m, m.limit, {}, false, ctes, paginationOuter, pendingQueries,
           std::make_shared<const Shape>());
      bind(m, m.offset, {}, false, ctes, paginationOuter, pendingQueries,
           std::make_shared<const Shape>());
    }
    if (m.rowNumberRange)
      for (const auto endpoint : {m.rowNumberRange->first, m.rowNumberRange->last})
        bind(m, endpoint, {}, false, ctes, paginationOuter, pendingQueries, std::make_shared<const Shape>());
    if (m.ext().mysqlSignal) validateMySqlSignal(c, m);
    for (auto argument : m.arguments)
      bind(m, argument, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>());
    if (m.ext().sqlServerExecute) {
      const auto &execute = *m.ext().sqlServerExecute;
      if (catalog && execute.resultDefinitions)
        for (const auto &result : *execute.resultDefinitions) {
          checkStop(c);
          const auto *ref = std::get_if<SqlServerResultReference>(&result.shape);
          if (!ref || ref->kind != SqlServerResultReference::Kind::TableType) continue;
          const auto type = catalog->findSqlServerType(names, ref->name);
          if (type && !type->sqlServerTableType)
            c.report(DiagnosticCode::InvalidQueryShape, ref->origin, "AS TYPE requires a SQL Server table type");
        }
      for (const auto id : {execute.returnStatus, execute.moduleVariable})
        bind(m, id, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
      if (execute.dynamic) {
        for (const auto fragment : execute.dynamic->command)
          bind(m, fragment, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
        bind(m, execute.dynamic->principal, {}, false, ctes, outer, pendingQueries,
             std::make_shared<const Shape>());
      }
      if (execute.spExecuteSql) {
        bindSqlServerDynamicParameters(c, m, catalog);
      } else {
        const auto names = namedActuals(m, m.arguments);
        std::set<std::string_view> supplied;
        bool duplicate = false;
        for (std::size_t i = 0; i < names.size(); ++i) {
          if (!names[i].empty() && !supplied.insert(names[i]).second) {
            duplicate = true;
            c.report(DiagnosticCode::RoutineArgumentName, m.expressions[m.arguments[i]].origin,
                     "EXECUTE parameter is named more than once");
          }
        }
        if (!duplicate && !m.routine.empty() && m.routine.size() <= 3 &&
            std::none_of(m.routine.begin(), m.routine.end(), [](const auto &part) { return part.empty(); }))
          validateRoutine(m.routine, m.arguments.size(), true, s.origin, nullptr, names, true, &m);
      }
    } else if (!m.routine.empty() && !m.ext().oracleRoutineLink && !bindOracleCollectionProcedure(m)) {
      validateRoutine(m.routine, m.arguments.size(), true, s.origin, nullptr, namedActuals(m, m.arguments));
    }
    validateDdlBlock(s, m, visible, visibleShape, ctes, outer, pendingQueries);
    if (m.transaction && m.transaction->cockroachTimestamp) {
      auto &timestamp = m.transaction->cockroachTimestamp;
      timestamp = ids.at(timestamp);
      bind(m, timestamp, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      if (const auto error = validateCockroachTimestampSyntax(c, m, timestamp, true))
        c.report(error->code, error->range, error->message);
    }
    if (m.transaction && m.transaction->tiDbSnapshot) {
      auto &timestamp = m.transaction->tiDbSnapshot->timestamp;
      timestamp = ids.at(timestamp);
      bind(m, timestamp, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      validateTiDbTimestamp(c, m, timestamp);
    }
    if (dialectSemanticTraits(c.dialect).isDerby || (dialectSemanticTraits(c.dialect).isPostgres &&
        (usesCoreSqlGrammar(c.options.extension) || c.options.extension == SqlExtension::SpannerPostgres)))
      validateGeneratedColumnWrites(c, m, insertSourceWidth);
    if (hasFeatureGrammar(activeProfile(), SqlFeature::MySqlGeneratedColumns))
      mysql_generated::validateWrites(c, m, insertSourceWidth);
    if (c.options.extension == SqlExtension::Dameng)
      validateDamengIdentityWrites(m, s);
    auto id = m.id;
    if (detail::oracleSequenceProfile(activeProfile()))
      validateOracleSequenceUse(m, loweringDepth == 1 || oracleSequenceProjection);
    if (dialectSemanticTraits(activeProfile()).isNativeSqlServer)
      validateSqlServerSequenceDefaults(m);
    if (dialectSemanticTraits(activeProfile()).isNativeOracle)
      validateOracleViewWrite(c, m);
    if (m.ext().derbyCursor && m.ext().derbyCursor->mode == DerbyCursorMode::Update) validateDerbyUpdatableCursor(m);
    if (!m.rowLocks.empty() && hasFeatureGrammar(activeProfile(), SqlFeature::PostgresRowLocks)) {
      const auto features = inspectQueryFeatures(m, c.dialect, c.options.limits.nodes, c.options.shouldStop);
      const auto restriction = m.distinct ? "DISTINCT" :
          (!m.groupBy.empty() || !m.groupingSets.empty() || m.having) ? "GROUP BY or HAVING" :
          features && features->aggregate ? "aggregate functions" :
          features && features->window ? "window functions" :
          features && features->tableFunction ? "set-returning projections" : nullptr;
      if (restriction)
        c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
                 std::string("row locking cannot be applied in a query with ") + restriction);
    }
    if (m.ddl && m.ddl->object == ObjectKind::Index && dialectSemanticTraits(c.dialect).isOracle)
      validateOracleIndex(c, m);
    if (c.options.extension == SqlExtension::DuckDb)
      prepareDuckDbColumns(m);
    if (m.valuesQuery) finishValuesOutput(m);
    if (m.ext().mysqlSelectInto && (!m.setOperation || m.tables.front().definition->arityKnown)) {
      const auto shape = output(m);
      if (shape.arityKnown && shape.columns.size() != m.ext().mysqlSelectInto->targets.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.ext().mysqlSelectInto->origin,
                 "SELECT INTO variable count does not match the output columns");
    }
    if (std::any_of(m.projections.begin(), m.projections.end(), [&](const auto &p) {
          return p.duckDbExpanded || !p.excludedColumns.empty() || !p.replacements.empty() || !p.renames.empty() ||
              (dialectSemanticTraits(c.dialect).isQuestDb && !p.alias.empty()) ||
              (c.options.extension == SqlExtension::DuckDb && m.expressions.at(p.expression).kind == ExprKind::Star);
        }))
      (void)output(m, OutputUse::CheckExclusions);
    if (dialectSemanticTraits(c.dialect).isExasol) bindExasolLocalAliases(c, m);
    validateMariaDbSequenceOptions(c, m);
    if (m.ddl && m.ddl->couchbaseNamespace) validateCouchbaseNamespace(c, m);
    if (m.ddl && m.ddl->couchbaseIndex) validateCouchbaseIndex(c, m);
    if (m.ext().vitessSequence)
      validateVitessSequence(c, m, loweringDepth > 1 && !commandBody);
    c.model.queries[id - 1] = std::move(m);
    bindingOrder.push_back(id);
    return id;
  }

} // namespace quesail::sql::compiler::model_detail
