#include "model_internal.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <cstdint>
#include <functional>
#include <stdexcept>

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
      if (dialectSemanticTraits(activeProfile()).supportsEdbOrOpenGaussHierarchy &&
          s.hierarchy && s.hierarchy->connectBy &&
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
    if (s.ext().clickHouseInterpolation) {
      auto interpolation = std::make_shared<ClickHouseInterpolation>(*s.ext().clickHouseInterpolation);
      for (auto &item : interpolation->items) {
        item.target = ids.at(item.target);
        item.expression = ids.at(item.expression);
      }
      m.mutExt().clickHouseInterpolation = std::move(interpolation);
    }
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
    const auto queryId = m.id;
    if (lowerCtesAndSetOp(s, m, ids, ctes, outer, mySqlQueryCtes, recursiveCte, commandBody, pendingQueries)) {
      c.model.queries[queryId - 1] = std::move(m);
      bindingOrder.push_back(queryId);
      return queryId;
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
      m.orderBy.push_back(lowerOrderItem(ids, order));
    if (s.ext().sparkPartitioning) {
      auto partition = std::make_shared<SparkPartitioning>(*s.ext().sparkPartitioning);
      for (auto &key : partition->keys) key = ids.at(key);
      for (auto &key : partition->localOrder) key = lowerOrderItem(ids, key);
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
    lowerRelationsBlock(s, m, tableOffset, ids);
    lowerCommandsAndInspections(s, m, tableOffset, ids, ctes, outer, pendingQueries);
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
    lowerDmlClausesBlock(s, m, ids);
    const auto insertSourceWidth = lowerQuerySourceAndInserts(s, m, ids, ctes, outer, commandBody, pendingQueries);
    bindSelectAndDmlBlock(s, m, visible, visibleShape, shapes, insertSourceWidth, ids, ctes, outer,
                          commandBody, oracleSequenceProjection, pendingQueries);
    c.model.queries[queryId - 1] = std::move(m);
    bindingOrder.push_back(queryId);
    return queryId;
  }

} // namespace quesail::sql::compiler::model_detail
