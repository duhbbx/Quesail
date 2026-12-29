// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "conversion_dialect_rules.hpp"
#include "procedural_portable_converter.hpp"

namespace quesail::sql::compiler {
using namespace conversion_detail;

namespace conversion_ddl_detail {
struct LowerStatementContext {
  ModelProgram &model;
  ModelStatement &q;
  Dialect source;
  Dialect target;
  const ConversionOptions &options;
  std::vector<Diagnostic> &errors;
  const ConversionChanges &change;
  const LanguageOptions &targetLanguage;
  std::vector<FidelityEntry> &activeFidelity;
  std::vector<std::optional<bool>> &exactSetArms;
  bool family;
  bool explicitGrouping;
  bool portableMode;
  bool useCanonicalMatrix;
  const std::function<void(std::vector<std::string> &, SourceRange)> &mappedName;
  const std::function<void(BasicTypeSpec<std::vector<std::string>> &)> &mappedType;
};
bool rewriteStatementPreChecks(LowerStatementContext &ctx);
void rewriteStatementDdl(LowerStatementContext &ctx);
} // namespace conversion_ddl_detail

namespace {
bool exactSetArm(const ModelProgram &program, QueryId id, std::vector<std::optional<bool>> &memo) {
  auto &known = memo.at(id - 1);
  if (known) return *known;
  known = false;
  const auto &arm = program.at(id - 1);
  if (arm.setOperation) {
    const auto &set = *arm.setOperation;
    known = !set.recursive && exactSetArm(program, set.left, memo) && exactSetArm(program, set.right, memo);
  } else {
    known = !arm.projections.empty() && std::all_of(arm.projections.begin(), arm.projections.end(),
        [&](const auto &entry) {
          const auto &expression = arm.expressions.at(entry.expression);
          if (expression.kind == ExprKind::Null || exactSignedIntegerLiteral(arm, entry.expression)) return true;
          const auto &type = program.types.get(expression.sqlType);
          return type.opaqueName.empty() && !type.arrayDimensions && !type.sqliteAffinity &&
              ((type.family == TypeFamily::Integer && type.unsignedInteger == false &&
                type.bits && *type.bits <= 64) ||
               (type.family == TypeFamily::Decimal && type.scale == 0 && type.precision && *type.precision <= 18));
        });
  }
  return *known;
}
} // namespace

namespace conversion_ddl_detail {
bool rewriteStatementPreChecks(LowerStatementContext &ctx) {
  using Change = ConversionChangeKind;
  auto &model = ctx.model;
  auto &q = ctx.q;
  const auto source = ctx.source;
  const auto target = ctx.target;
  const auto &options = ctx.options;
  auto &errors = ctx.errors;
  const auto &change = ctx.change;
  const auto &targetLanguage = ctx.targetLanguage;
  auto &exactSetArms = ctx.exactSetArms;
  const bool family = ctx.family;
  const bool explicitGrouping = ctx.explicitGrouping;
  const auto &mappedName = ctx.mappedName;
    if (q.ext().mysqlHandler && (source != target || !options.qualifiers.empty()))
      issue(errors, q.origin, "HANDLER requires native storage access and session state");
    if (q.ext().db2Schema && (source != target || !options.qualifiers.empty()))
      issue(errors, q.origin, "Db2 SET SCHEMA requires the original session namespace");
    if (q.ext().db2SetPath && (source != target || !options.qualifiers.empty()))
      issue(errors, q.origin, "Db2 SET PATH requires the original routine namespace and lookup order");
    if (q.ext().sqlServerTriggerMode && (source != target || targetLanguage.extension != SqlExtension::None ||
                                   !options.qualifiers.empty()))
      issue(errors, q.origin, "trigger control requires its original SQL Server scope");
    if (q.ext().oracleRoutineAlter) {
      auto &alter = *q.mutExt().oracleRoutineAlter;
      const bool dmTrigger = model.sourceExtension == SqlExtension::Dameng && alter.object == OracleRoutineObject::Trigger;
      if (source != target || model.sourceExtension != targetLanguage.extension ||
          (model.sourceExtension != SqlExtension::None && !dmTrigger)) {
        issue(errors, q.origin, "Oracle routine compilation requires the native compiler and deployment context");
      } else {
        mappedName(alter.name, alter.nameOrigin);
        if (alter.ifExists &&
            featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "guarded routine ALTER requires an Oracle 19.28 or 23+ target"});
      }
    }
    if (source != target && (q.tableLock || q.kind == StatementKind::UnlockTables))
      issue(errors, q.origin, "target cannot preserve the source dialect's table lock and transaction semantics");
    if (q.ext().db2Read && source != target)
      issue(errors, q.ext().db2Read->origin, "target has no proven equivalent for Db2 isolation, cursor or optimization semantics");
    if (q.ext().db2WriteIsolation && source != target)
      issue(errors, q.ext().db2WriteIsolation->origin, "target has no proven equivalent for Db2 write isolation");
    if (q.ext().db2SetIsolation && source != target)
      issue(errors, q.ext().db2SetIsolation->origin, "target has no proven equivalent for Db2 session isolation or RESET");
    if (q.ext().db2SetLockTimeout && source != target)
      issue(errors, q.ext().db2SetLockTimeout->origin, "Db2 lock timeouts require the native session and lock-wait semantics");
    if (q.ext().firebirdSession) {
      if (!dialectSpecFor(target).isFamily(DialectFamily::Firebird))
        issue(errors, q.ext().firebirdSession->origin, "Firebird session management requires the native attachment semantics");
      else if (featureStatus(target, targetLanguage, SqlFeature::FirebirdSessionManagement) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.ext().firebirdSession->origin,
                          "Firebird session management requires Firebird 4 or later"});
    }
    if (q.ext().db2Explain && source != target)
      issue(errors, q.ext().db2Explain->origin, "Db2 EXPLAIN requires the native explain tables and planner semantics");
    if (q.ext().mysqlExplain && q.ext().mysqlExplain->olap &&
        (source != target || model.sourceExtension != targetLanguage.extension))
      issue(errors, q.ext().mysqlExplain->origin, "计划阶段、显示方式和执行语义需要保留源数据库方言");
    if (q.inspection && isDorisGrammar(model.sourceExtension) &&
        (q.inspection->dorisFunction || q.inspection->object == InspectionObject::Procedure) &&
        (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
      issue(errors, q.origin, "查询函数或存储过程定义需要保留原方言、签名与数据库范围");
    else if (q.inspection && (q.inspection->dorisBrief || !q.inspection->dorisBaseTable.empty()) &&
        (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
      issue(errors, q.origin, "简略表定义和同步物化视图查询需要保留原方言与基表");
    else if (q.inspection && isOlapExtension(model.sourceExtension) &&
        (source != target || model.sourceExtension != targetLanguage.extension) &&
        (olapShowListing(q.inspection->kind, model.sourceExtension) || q.inspection->target.size() == 3 ||
         q.inspection->describeAll || q.inspection->object == InspectionObject::Catalog ||
         (q.inspection->object == InspectionObject::Database && q.inspection->target.size() > 1)))
      issue(errors, q.origin, "目录查询需要保留原数据库的元数据语义");
    if (q.inspection && q.inspection->kind == InspectionKind::Indexes && q.where &&
        detail::dorisIndexListingNoFilter(targetLanguage))
      issue(errors, q.origin, "目标 Doris 版本的 SHOW INDEX 不支持 WHERE 筛选");
    if (q.inspection && dorisIndexPolicyListing(q.inspection->kind) && source == target &&
        model.sourceExtension == targetLanguage.extension &&
        !detail::dorisPolicyAvailable(targetLanguage, q.inspection->kind))
      errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin, "目标版本不支持该倒排索引分析组件"});
    if (q.ext().dorisIndexPolicy) {
      const auto &policy = *q.ext().dorisIndexPolicy;
      if (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty())
        issue(errors, policy.origin, "倒排索引组件位于服务器命名空间，不能自动转换或改写限定名");
      else if (!detail::dorisPolicyAvailable(targetLanguage, policy.listing))
        errors.push_back({DiagnosticCode::UnsupportedVersion, policy.kindRange, "目标版本不支持该倒排索引组件"});
      else if (policy.listing == InspectionKind::DorisTokenizers && detail::dorisPolicy415(targetLanguage) == false) {
        for (const auto &[key, value] : policy.properties)
          if (key == "max_ngram_diff" || (key == "type" && (value == "ik_smart" || value == "ik_max_word")))
            errors.push_back({DiagnosticCode::UnsupportedVersion, policy.propertiesRange,
                              "目标版本不支持 Doris 4.1.5 的分词器选项"});
      }
    }
    if ((q.ext().dorisIndexBuild || (q.inspection && q.inspection->kind == InspectionKind::DorisIndexBuildJobs)) &&
        (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
      issue(errors, q.origin, "索引构建任务需要保留原方言、数据库范围和任务编号");
    if (q.ext().olapRefresh && (source != target || model.sourceExtension != targetLanguage.extension ||
                          !options.qualifiers.empty()))
      issue(errors, q.ext().olapRefresh->origin, "外部元数据刷新必须保留原方言和目标对象，不能自动映射目录或分区");
    if (q.ext().olapNamespace && (source != target || model.sourceExtension != targetLanguage.extension ||
                            !options.qualifiers.empty()))
      issue(errors, q.origin, "目录或数据库切换需要保留源方言及其命名空间");
    if (q.useSchema && (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) || dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) &&
        (source != target || model.sourceExtension != targetLanguage.extension))
      issue(errors, q.origin, "database selection requires native SQL Server session semantics");
    if (q.ext().sqlServerSet && source != target)
      issue(errors, q.origin, "SQL Server SET options need native session semantics");
    if (q.ext().sqlServerExecute && q.ext().sqlServerExecute->resultSets != SqlServerResultSets::Default) {
      auto &execute = *q.mutExt().sqlServerExecute;
      if (!dialectSpecFor(target).isFamily(DialectFamily::SqlServer))
        issue(errors, execute.resultSetsOrigin, "EXECUTE RESULT SETS requires SQL Server's runtime result contract");
      else if (!targetLanguage.sqlServerAtLeast(11))
        errors.push_back({DiagnosticCode::UnsupportedVersion, execute.resultSetsOrigin,
                          "EXECUTE RESULT SETS requires a SQL Server 2012 or later target"});
      else if (execute.resultDefinitions && !options.qualifiers.empty()) {
        auto definitions = *execute.resultDefinitions;
        for (auto &definition : definitions) {
          if (auto *reference = std::get_if<SqlServerResultReference>(&definition.shape)) {
            mappedName(reference->name, reference->origin);
          } else if (auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&definition.shape)) {
            for (auto &column : *columns) {
              mappedName(column.type.name, column.type.origin);
              if (column.type.sqlServerXml) {
                auto xml = *column.type.sqlServerXml;
                mappedName(xml.collection, column.type.origin);
                column.type.sqlServerXml =
                    std::make_shared<const BasicSqlServerXmlType<std::vector<std::string>>>(std::move(xml));
              }
            }
          }
        }
        execute.resultDefinitions =
            std::make_shared<const std::vector<SqlServerResultDefinition>>(std::move(definitions));
      }
    }
    if ((q.ext().sqlServerScalarDeclarations || q.ext().sqlServerScalarAssignment) && source != target)
      issue(errors, q.origin, "SQL Server scalar variables require a target batch or procedural scope");
    if (q.sqlServerAssignsFromSelect() && source != target)
      issue(errors, q.origin, "SQL Server SELECT assignments require the native variable and row-processing semantics");
    if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target) {
      const auto requireNative = [&](const auto &assignments) {
        for (const auto &assignment : assignments)
          if (assignment.sqlServerVariable || assignment.sqlServerOperation != SqlServerScalarOperator::Assign)
            issue(errors, q.expressions.at(assignment.sqlServerVariable ? assignment.sqlServerVariable : assignment.value).origin,
                  "SQL Server compound and variable updates require exact target assignment and coercion semantics");
      };
      requireNative(q.assignments);
      for (const auto &branch : q.mergeClauses) requireNative(branch.assignments);
    }
    if (q.ext().mysqlLoadData && source != target)
      issue(errors, q.origin, "MySQL LOAD DATA requires explicit file, encoding and duplicate-row mappings");
    if (q.ext().mysqlFileOutput && source != target)
      issue(errors, q.ext().mysqlFileOutput->origin, "MySQL file output requires explicit target path, file and encoding semantics");
    if (q.ext().mysqlSelectInto && (source != target || targetLanguage.extension != SqlExtension::None))
      issue(errors, q.ext().mysqlSelectInto->origin,
            "MySQL SELECT INTO variables require preserving assignment scope and row-count behavior");
    if (q.ext().mysqlExpressionWrites && !q.ext().mysqlExpressionWrites->empty() &&
        (source != target || targetLanguage.extension != SqlExtension::None))
      issue(errors, q.ext().mysqlExpressionWrites->front().origin,
            "MySQL expression assignments require preserving session state and evaluation order");
    if (q.ddl && q.ddl->sqlServerSelectInto && (!dialectSpecFor(target).isFamily(DialectFamily::SqlServer) || targetLanguage.extension != SqlExtension::None))
      issue(errors, *q.ddl->sqlServerSelectInto, "SQL Server SELECT INTO requires native table creation semantics");
    if (q.ext().postgresNotification && source != target)
      issue(errors, q.origin, "PostgreSQL notifications require a native channel and transaction delivery model");
    if (q.ext().postgresRuntimeSetting && q.ext().postgresRuntimeSetting->system) {
      const auto &options = *q.ext().postgresRuntimeSetting->system;
      if (source != target || model.sourceExtension != targetLanguage.extension)
        issue(errors, options.origin, "ALTER SYSTEM requires the same PostgreSQL product and configuration scope");
      else if (!targetLanguage.postgresAtLeast(9))
        errors.push_back({DiagnosticCode::UnsupportedVersion, options.origin,
                          "ALTER SYSTEM requires PostgreSQL 9.4 or later"});
      else if ((options.cluster || options.reload || options.force) &&
               featureStatus(target, targetLanguage, SqlFeature::PolarDbAlterSystemOptions) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, options.origin,
                          "ALTER SYSTEM options require PolarDB PostgreSQL 15 or later"});
    }
    if (q.ext().postgresRuntimeSetting && q.ext().postgresRuntimeSetting->polarPartitionValidation) {
      const auto status = featureStatus(target, targetLanguage, SqlFeature::PolarDbSkipPartitionConstraintValidation);
      if (status != FeatureStatus::Available)
        errors.push_back({status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                       : DiagnosticCode::UnsupportedSyntax,
            q.ext().postgresRuntimeSetting->parameterOrigin, "this partition validation parameter requires a compatible PolarDB target"});
    }
    if (q.ext().postgresRole && source != target)
      issue(errors, q.origin, "PostgreSQL roles require explicit target account, membership and authentication mappings");
    if (q.ext().oracleStorage) {
      if (source != target)
        issue(errors, q.origin, "Oracle storage commands need an explicit target tablespace, file and extent policy");
      else if (q.ext().oracleStorage->guarded &&
               featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "guarded tablespace DDL requires an Oracle 19.28 or 23ai target"});
    }
    if (q.ext().postgresEventTrigger) {
      const auto &trigger = *q.ext().postgresEventTrigger;
      if (source != target)
        issue(errors, q.origin, "PostgreSQL event triggers require an explicit target event and callback mapping");
      else if (trigger.action == PgEventTriggerAction::Create) {
        if (trigger.event == PgEventTriggerEvent::Login && !targetLanguage.postgresAtLeast(17))
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "LOGIN event triggers require a PostgreSQL 17 target"});
        else if (!trigger.executeProcedure && !targetLanguage.postgresAtLeast(11)) {
          auto downgraded = std::make_shared<ModelPgEventTrigger>(trigger);
          downgraded->executeProcedure = true;
          change(Change::TriggerCallbackSyntax, q.origin, "EXECUTE FUNCTION", "EXECUTE PROCEDURE");
          q.mutExt().postgresEventTrigger = std::move(downgraded);
        }
      }
    }
    if (q.ext().postgresForeignData) {
      if (source != target)
        issue(errors, q.origin, "PostgreSQL foreign-data commands need explicit remote server, credential and wrapper mappings");
      else if (q.ext().postgresForeignData->connection && !targetLanguage.postgresAtLeast(19))
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "foreign-data CONNECTION functions require a PostgreSQL 19 target"});
    }
    if (q.ddl && q.ddl->postgresForeignTable && source != target)
      issue(errors, q.origin, "PostgreSQL foreign tables require explicit remote connection and table mappings");
    if (q.ext().oracleCloseLink && (source != target || targetLanguage.extension != SqlExtension::None))
      issue(errors, q.ext().oracleCloseLink->origin, "closing a remote database link requires a native Oracle session");
    if (q.ext().oracleDatabaseLink) {
      if (source != target)
        issue(errors, q.origin, "Oracle database links require explicit remote connection and credential mappings");
      else if (q.ext().oracleDatabaseLink->guarded &&
               featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.ext().oracleDatabaseLink->nameOrigin,
                          "guarded database link DDL requires an Oracle 19.28 or 23ai+ target"});
    }
    if (q.ext().oracleSynonym) {
      const auto &synonym = *q.ext().oracleSynonym;
      if (source != target)
        issue(errors, q.origin, "Oracle synonyms require an explicit target name-resolution and deployment mapping");
      else if (synonym.guarded && featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, synonym.nameOrigin,
                          "guarded synonym DDL requires an Oracle 19.28 or 23ai+ target"});
      else if (synonym.sharing != OracleSynonymSharing::Default && !targetLanguage.oracleAtLeast(12))
        errors.push_back({DiagnosticCode::UnsupportedVersion, synonym.nameOrigin,
                          "Oracle synonym SHARING requires an Oracle Database 12c or later target"});
    }
    if (q.ext().mySqlAccount && !dialectConversionTraits(target).supportsMySqlAccountAndReplication)
      issue(errors, q.origin, "MySQL accounts require an explicit target authentication and authorization policy");
    if (q.ext().mySqlReplication) {
      if (!dialectConversionTraits(target).supportsMySqlAccountAndReplication) {
        issue(errors, q.origin, "MySQL replication controls have no verified target replication mapping");
      } else if (targetLanguage.mySqlVersion) {
        const auto &original = *q.ext().mySqlReplication;
        auto mapped = std::make_shared<MySqlReplication>(original);
        selectMySqlReplicationTerminology(*mapped, targetLanguage);
        change(Change::ReplicationTerminology, q.origin,
               std::string(mySqlReplicationHead(original)), std::string(mySqlReplicationHead(*mapped)));
        for (std::size_t i = 0; i < original.resets.size(); ++i)
          change(Change::ReplicationTerminology, q.origin, std::string(mySqlReplicationResetSpelling(original.resets[i])),
                 std::string(mySqlReplicationResetSpelling(mapped->resets[i])));
        for (std::size_t i = 0; i < original.options.size(); ++i)
          change(Change::ReplicationTerminology, original.options[i].origin,
                 std::string(mySqlReplicationOptionSpelling(original.options[i])),
                 std::string(mySqlReplicationOptionSpelling(mapped->options[i])));
        q.mutExt().mySqlReplication = std::move(mapped);
      }
    }
    for (auto &lock : q.rowLocks) {
      if (target != source || model.sourceExtension != targetLanguage.extension)
        issue(errors, lock.origin, "target has no proven equivalent for the source row locking semantics");
      else if (dialectConversionTraits(source).supportsMySqlAccountAndReplication)
        for (auto &name : lock.targets) mappedName(name, lock.origin);
    }
    if (!q.distinctOn.empty() && source != target) {
      if (const auto diagnostic = rewritePostgresDistinctSelection(model, q, target, targetLanguage)) {
        errors.push_back(*diagnostic);
      } else {
        change(Change::DistinctSelection, q.origin, "DISTINCT ON", "ROW_NUMBER() OVER (PARTITION BY … ORDER BY …) = 1");
        if (dialectConversionTraits(target).supportsDistinctOnOrderNullsNote &&
            std::any_of(q.orderBy.begin(), q.orderBy.end(), [](const auto &item) {
              return item.nulls.empty() || (item.nulls == "FIRST") == item.descending;
            }))
          change(Change::NullOrdering, q.origin, "PostgreSQL NULL ordering", "CASE WHEN sort key IS NULL … END");
      }
    }
    if (q.groupQuantifier && !explicitGrouping) {
      const auto modifier = *q.groupQuantifier;
      const auto distinct = modifier.value == GroupingQuantifier::Distinct;
      const bool sets = !q.groupingSets.empty();
      const bool targetHasSets = targetSupportsGroupingSetsForConversion(target);
      const bool requiresAliasMapping = source != target && (!sets || !distinct) &&
          std::any_of(q.groupBy.begin(), q.groupBy.end(), [&](ExprId id) {
            return q.expressions.at(id).outputColumn.has_value();
          });
      if (!q.groupingSetMultiplicityResolved || (sets && !targetHasSets) || requiresAliasMapping) {
        issue(errors, modifier.origin, "target requires a proven rewrite of grouping-set multiplicity and keys");
      } else {
        change(Change::GroupingQuantifier, modifier.origin, distinct ? "GROUP BY DISTINCT" : "GROUP BY ALL",
               sets ? "GROUP BY GROUPING SETS" : "GROUP BY");
        q.groupQuantifier.reset();
      }
    }
    if (!q.ext().sqlServerQueryHints.empty() && source != target)
      issue(errors, q.ext().sqlServerQueryHints.front().origin, "OPTION hints require SQL Server execution semantics");
    if (q.ext().sqlServerOutput && source != target)
      issue(errors, q.ext().sqlServerOutput->origin, "SQL Server FOR output requires equivalent serialization or cursor semantics");
    if (q.hierarchy && source != target)
      issue(errors, q.hierarchy->connectByRange, "Oracle CONNECT BY requires a recursive rewrite preserving root selection, cycles, and sibling order");
    if (!family && q.having && q.groupBy.empty() && q.groupingSets.empty() &&
        mysqlFamily(source) != mysqlFamily(target)) {
      const auto features =
          inspectQueryFeatures(q, source, 250000, options.language.shouldStop);
      if (!features) {
        errors.push_back({DiagnosticCode::ResourceLimit, q.origin,
                          "query feature analysis stopped or exceeded limits"});
        return false;
      }
      if (!features->aggregate)
        issue(errors, q.origin,
              "HAVING without grouping/aggregates is a row filter in MySQL but "
              "an implicit group in this target/source; an explicit query "
              "rewrite is required");
    }
    if (!family &&
        (q.kind == StatementKind::Update || q.kind == StatementKind::Delete)) {
      if (!q.modifiers.empty() || q.limit || !q.orderBy.empty() ||
          !q.deleteTargets.empty())
        issue(errors, q.origin,
              "DML modifiers/multi-target/ordering/row limits need a "
              "deterministic target rewrite");
      if (q.kind == StatementKind::Update) {
        if (dialectSpecFor(source).isFamily(DialectFamily::Oracle) && q.target) {
          const auto &table = *q.target;
          for (const auto &assignment : q.assignments)
            for (const auto id : assignment.targets) {
              auto &lhs = q.expressions.at(id);
              if (lhs.kind != ExprKind::Name || lhs.name.size() < 2) continue;
              const bool matchedBinding = lhs.binding && q.targetTable && lhs.binding->scope == q.id &&
                  lhs.binding->table == *q.targetTable;
              const bool matchedSpelling = table.alias.empty()
                  ? lhs.name.size() - 1 <= table.name.size() &&
                    std::equal(lhs.name.rbegin() + 1, lhs.name.rend(), table.name.rbegin())
                  : lhs.name.size() == 2 && lhs.name.front() == table.alias;
              if (!matchedBinding && !matchedSpelling) {
                issue(errors, lhs.origin, "Oracle SET qualifier could not be bound to the update target");
                continue;
              }
              lhs.name.erase(lhs.name.begin(), lhs.name.end() - 1);
              if (!lhs.nameQuoted.empty()) lhs.nameQuoted.erase(lhs.nameQuoted.begin(), lhs.nameQuoted.end() - 1);
              change(Change::UpdateTarget, lhs.origin, "Oracle qualified assignment", "target column assignment");
            }
        }
        if (mysqlFamily(source) != mysqlFamily(target) &&
            q.assignments.size() > 1) {
          // MySQL single-table assignments read earlier updated values; the
          // other baselines evaluate RHS expressions against the old row.
          // Detect dependencies instead of silently reordering or inventing
          // temporary values with different trigger/snapshot behavior.
          struct Earlier {
            std::string name;
            std::optional<ColumnBinding> binding;
          };
          std::vector<Earlier> earlier;
          auto key = [&](std::string name) {
            return mysqlFamily(source) || mysqlFamily(target) ? asciiUpper(name)
                                                              : name;
          };
          std::size_t inspected = 0;
          for (const auto &assignment : q.assignments) {
            std::vector<std::pair<QueryId, ExprId>> work{
                {q.id, assignment.value}};
            std::set<std::pair<QueryId, ExprId>> seen;
            bool dependent = false;
            while (!work.empty() && !earlier.empty()) {
              auto current = work.back();
              work.pop_back();
              if (!seen.insert(current).second)
                continue;
              if (++inspected > options.language.limits.nodes * 8) {
                errors.push_back(
                    {DiagnosticCode::ResourceLimit, q.origin,
                     "assignment dependency analysis limit exceeded"});
                return false;
              }
              if ((inspected & 127u) == 0 && options.language.shouldStop &&
                  options.language.shouldStop()) {
                errors.push_back({DiagnosticCode::Stopped, q.origin,
                                  "assignment dependency analysis stopped"});
                return false;
              }
              const auto &owner = model.queries.at(current.first - 1);
              const auto &e = owner.expressions.at(current.second);
              if (e.kind == ExprKind::Name && !e.localSymbol && !e.name.empty())
                for (const auto &old : earlier)
                  if (key(old.name) == key(e.name.back())) {
                    if (e.binding && old.binding) {
                      dependent = e.binding->scope == old.binding->scope &&
                                  e.binding->table == old.binding->table &&
                                  e.binding->column == old.binding->column;
                    } else {
                      dependent = true;
                      if (owner.id == q.id && e.name.size() > 1 && q.target) {
                        const auto targetName = q.target->alias.empty()
                                                    ? q.target->name.back()
                                                    : q.target->alias;
                        dependent =
                            key(e.name[e.name.size() - 2]) == key(targetName);
                      }
                    }
                    if (dependent)
                      break;
                  }
              if (dependent)
                break;
              for (auto operand : e.operands)
                work.push_back({owner.id, operand});
              if (e.query) {
                const auto &nested = model.queries.at(e.query - 1);
                for (ExprId id = 1; id < nested.expressions.size(); ++id)
                  work.push_back({nested.id, id});
                for (const auto &cte : nested.ctes)
                  if (cte.query) {
                    const auto &body = model.queries.at(cte.query - 1);
                    for (ExprId id = 1; id < body.expressions.size(); ++id)
                      work.push_back({body.id, id});
                  }
              }
            }
            if (dependent)
              issue(errors, q.expressions.at(assignment.value).origin,
                    "UPDATE assignment evaluation order differs: this RHS "
                    "reads a previously assigned target column; an explicit "
                    "old/new-row rewrite is required");
            for (auto id : assignment.targets) {
              const auto &lhs = q.expressions.at(id);
              if (!lhs.name.empty())
                earlier.push_back({lhs.name.back(), lhs.binding});
            }
          }
        }
        if (mysqlFamily(source) && q.sourceFrom) {
          const auto &root = q.relations.at(q.sourceFrom - 1);
          if (!root.left && !root.right && q.targetTable &&
              root.table == *q.targetTable) {
            q.sourceFrom = 0;
            change(Change::UpdateTarget,q.origin,"UPDATE table reference","UPDATE target");
          } else
            issue(errors, q.origin,
                  "joined UPDATE needs cardinality/key-based target rewriting");
        } else if (q.sourceFrom)
          issue(
              errors, q.origin,
              "UPDATE FROM joins need cardinality/key-based target rewriting");
        if (mysqlFamily(target) && !q.sourceFrom && q.targetTable) {
          ModelRelation leaf;
          leaf.table = *q.targetTable;
          q.relations.push_back(leaf);
          q.sourceFrom = RelationId(q.relations.size());
          change(Change::UpdateTarget,q.origin,"UPDATE target","UPDATE table reference");
        }
        if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && q.targetReference &&
            !q.targetReference->alias.empty())
          issue(errors, q.origin,
                "UPDATE aliases require a SQL Server FROM rewrite");
      } else if (q.sourceFrom && !rewriteJoinedDeleteViaSpec(q, source, target, targetLanguage, change)) {
        if (dialectSpecFor(target).isFamily(DialectFamily::Oracle) && featureStatus(target, targetLanguage, SqlFeature::OracleDirectDelete) ==
              FeatureStatus::RequiresNewerVersion)
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "direct joined DELETE requires Oracle Database 23ai or later"});
        else
          issue(errors, q.origin, "joined DELETE requires a supported single-table target and equivalent read sources");
      }
    }
    if (q.ext().oracleErrorLogging && (source != target || model.sourceExtension != targetLanguage.extension ||
                                 !options.qualifiers.empty()))
      issue(errors, q.ext().oracleErrorLogging->origin,
            "LOG ERRORS requires matching Oracle error-table ownership and reject-limit semantics");
    if (!family && q.kind == StatementKind::Merge)
      issue(errors, q.origin,
            "MERGE requires explicit uniqueness/cardinality, trigger and "
            "concurrency policies; dialect syntax alone does not establish an "
            "equivalent upsert");
    if (source != target && (q.identityOverride != IdentityOverride::None ||
        std::any_of(q.mergeClauses.begin(), q.mergeClauses.end(), [](const auto &branch) {
          return branch.identityOverride != IdentityOverride::None;
        })))
      issue(errors, q.origin, "OVERRIDING requires an explicit target identity generation policy");
    if (source != target && std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) {
          return table.pivot != nullptr;
        }))
      issue(errors, q.origin, "PIVOT needs a target mapping for implicit groups, bucket values and aggregate result types");
    if (source!=target && std::any_of(q.tables.begin(),q.tables.end(),[](const auto &table) { return bool(table.unpivot); }))
      issue(errors,q.origin,"UNPIVOT requires explicit target NULL, label and output type semantics");
    if (q.pragma && source != target)
      issue(errors, q.origin, "SQLite PRAGMA settings and side effects require explicit target mapping");
    if (q.ext().sqliteMaintenance && source != target)
      issue(errors, q.origin, "SQLite maintenance requires equivalent file, index and statistics semantics");
    if (q.kind == StatementKind::DialectAdminDdl || q.kind == StatementKind::DialectGrant ||
        q.kind == StatementKind::DialectMaintenance || q.kind == StatementKind::DialectSession ||
        q.kind == StatementKind::DialectDataTransfer || q.kind == StatementKind::DialectDml ||
        q.kind == StatementKind::DialectDynamicExec || q.kind == StatementKind::DialectExplain ||
        q.kind == StatementKind::RoutineBlock)
      issue(errors, q.origin,
            std::string(statementKindName(q.kind)) +
                " requires explicit target dialect mapping and cannot be converted automatically");
    if ((q.vacuum || q.ext().postgresCluster || q.kind == StatementKind::PostgresCheckpoint) && source != target)
      issue(errors, q.origin, "PostgreSQL maintenance requires an explicit target policy for statistics, storage and transactions");
    if (q.copy) {
      const auto &copy = *q.copy;
      if (source != target)
        issue(errors, q.origin, "PostgreSQL COPY requires a matching client transfer protocol and data format");
      else if (featureStatus(target, targetLanguage, SqlFeature::PostgresCopyJson) != FeatureStatus::Available) {
        if (copy.format == CopyFormat::Json)
          errors.push_back({DiagnosticCode::UnsupportedVersion, copy.formatOrigin, "COPY FORMAT JSON requires a PostgreSQL 19 target"});
        else if (copy.forceArray == false) {
          auto native = std::make_shared<ModelCopy>(copy);
          native->forceArray.reset();
          change(Change::CopyOption, copy.forceArrayOrigin, "FORCE_ARRAY FALSE", "default row output");
          q.copy = std::move(native);
        }
      }
    }
    if (q.trigger && source != target)
      issue(errors, q.origin, "triggers need an explicit mapping for trigger rows, event timing, security, and transactional behavior");
    if(q.package && source!=target)
      issue(errors,q.origin,"Oracle packages require explicit mappings for their state, signatures, and authorization");
    if (q.ddl && !q.ddl->tableIndexes.empty() && source!=target)
      issue(errors,q.origin,"inline MySQL indexes need an explicit target deployment mapping");
    if (q.ddl && q.ddl->mysqlSpecialIndex && source != target)
      issue(errors, q.ddl->mysqlSpecialIndex->origin,
            "FULLTEXT and SPATIAL indexes need an explicit target access method and parser mapping");
    if (q.ext().postgresExtension && (source != target || !usesCoreSqlGrammar(targetLanguage.extension)))
      issue(errors, q.ext().postgresExtension->origin, "PostgreSQL extension changes require native installation and ownership semantics");
    if (q.ext().postgresExtension && q.ext().postgresExtension->member && dialectSpecFor(target).isFamily(DialectFamily::Postgres) &&
        !targetLanguage.postgresAtLeast(11) &&
        (q.ext().postgresExtension->member->kind == PgExtensionMemberKind::Procedure ||
         q.ext().postgresExtension->member->kind == PgExtensionMemberKind::Routine))
      errors.push_back({DiagnosticCode::UnsupportedVersion, q.ext().postgresExtension->member->origin,
                        "extension procedure and routine members require PostgreSQL 11 or later"});
    if (q.ddl && q.ddl->object == ObjectKind::View && q.kind == StatementKind::Alter &&
        dialectSpecFor(source).isFamily(DialectFamily::Postgres) && !q.source &&
        (q.ddl->postgresViewOwner || q.ddl->postgresViewSchema || !q.ddl->actions.empty())) {
      const auto &ddl = *q.ddl;
      if (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) || targetLanguage.extension != SqlExtension::None)
        issue(errors, q.origin, "PostgreSQL 视图维护需要明确映射目标操作");
      else if (!ddl.actions.empty() && ddl.actions.front().kind == AlterKind::RenameColumn &&
               !targetLanguage.postgresAtLeast(13))
        errors.push_back({DiagnosticCode::UnsupportedVersion, ddl.actions.front().origin,
                          "ALTER VIEW RENAME COLUMN 需要 PostgreSQL 13 或更高版本"});
      else if (ddl.postgresViewOwner && ddl.postgresViewOwner->kind == PgRoleReferenceKind::CurrentRole &&
               !targetLanguage.postgresAtLeast(14))
        errors.push_back({DiagnosticCode::UnsupportedVersion, ddl.postgresViewOwner->origin,
                          "OWNER TO CURRENT_ROLE 需要 PostgreSQL 14 或更高版本"});
    }
    if (q.ddl && q.ddl->postgresRecursiveView &&
        (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) || targetLanguage.extension != SqlExtension::None))
      issue(errors, *q.ddl->postgresRecursiveView, "递归视图需要保留其递归工作表和显式输出列");
    if (q.ddl && q.ddl->postgresViewOptions) {
      const auto &options = *q.ddl->postgresViewOptions;
      if (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) || targetLanguage.extension != SqlExtension::None)
        issue(errors, options.origin, "转换视图前需要明确映射 PostgreSQL 安全与检查选项");
      else if (!targetLanguage.postgresAtLeast(15) &&
               (options.securityInvoker || std::find(options.reset.begin(), options.reset.end(),
                                                      PgViewOptionKey::Invoker) != options.reset.end()))
        errors.push_back({DiagnosticCode::UnsupportedVersion, options.origin,
                          "security_invoker 需要 PostgreSQL 15 或更高版本"});
    }
    if (q.ddl && model.sourceExtension == SqlExtension::Doris && source == target &&
        targetLanguage.extension == model.sourceExtension) {
      const auto checkIndex = [&](const std::shared_ptr<const DorisIndexOptions> &index) {
        if (index && (index->type == DorisIndexType::Inverted || index->type == DorisIndexType::Implicit)) {
          for (const auto &entry : index->properties) {
            const auto key = asciiUpper(entry.first);
            if ((key == "ANALYZER" && !detail::dorisPolicyAvailable(targetLanguage, InspectionKind::DorisAnalyzers)) ||
                (key == "NORMALIZER" && !detail::dorisPolicyAvailable(targetLanguage, InspectionKind::DorisNormalizers)))
              errors.push_back({DiagnosticCode::UnsupportedVersion, index->propertiesRange,
                                "目标 Doris 版本不支持该倒排索引组件"});
          }
        }
        if (index && detail::dorisIndexUnavailable(targetLanguage, index->type))
          errors.push_back({DiagnosticCode::UnsupportedVersion, index->typeRange,
                            std::string("目标 Doris 版本不支持索引类型 ") + dorisIndexTypeName(index->type)});
      };
      checkIndex(q.ddl->dorisIndex);
      for (const auto &index : q.ddl->tableIndexes) checkIndex(index.doris);
      for (const auto &action : q.ddl->actions)
        if (action.index) checkIndex(action.index->doris);
    }
    if (q.ddl && isOlapExtension(model.sourceExtension) &&
        (source != target || targetLanguage.extension != model.sourceExtension)) {
      const auto collection = [](const auto &column) {
        return column.type.arrayDimensions || column.type.structured;
      };
      if (std::any_of(q.ddl->definitions.begin(), q.ddl->definitions.end(), collection) ||
          std::any_of(q.ddl->actions.begin(), q.ddl->actions.end(), [&](const auto &action) {
            return action.column && collection(*action.column);
          }))
        issue(errors, q.origin, "跨方言转换集合字段需要显式的类型映射");
    }
    if (q.ddl && isOlapExtension(model.sourceExtension) &&
        (source != target || targetLanguage.extension != model.sourceExtension) &&
        (q.ddl->object == ObjectKind::Index || !q.ddl->tableIndexes.empty() ||
         std::any_of(q.ddl->actions.begin(), q.ddl->actions.end(), [](const auto &action) {
           return action.kind == AlterKind::AddIndex || action.kind == AlterKind::DropIndex;
         })))
      issue(errors, q.origin, isDorisGrammar(model.sourceExtension)
          ? "Doris / SelectDB 索引需要显式映射索引方法和属性"
          : "StarRocks indexes require explicit access method and property mappings");
    if (q.ddl && q.ddl->olap && q.ddl->olap->view &&
        (source != target || model.sourceExtension != SqlExtension::StarRocks ||
         targetLanguage.extension != SqlExtension::StarRocks))
      issue(errors, q.origin, "StarRocks materialized views require explicit refresh, layout and partition mappings");
    if (q.ddl && q.ddl->postgresRefresh && (source != target || !usesCoreSqlGrammar(targetLanguage.extension)))
      issue(errors, q.ddl->postgresRefresh->origin, "materialized view refresh requires matching concurrency and population semantics");
    if (q.ext().mysqlSignal && source != target)
      issue(errors, q.ext().mysqlSignal->origin, "SIGNAL requires an explicit target mapping for SQLSTATE severity and diagnostics");
    if (q.ddl && q.ddl->oraclePartitionOperation && source != target)
      issue(errors, q.ddl->oraclePartitionOperation->origin,
            "Oracle partition maintenance needs a target mapping for row routing, locking and index maintenance");
    if (q.ddl && q.ddl->oraclePartition) {
      const auto &partition = *q.ddl->oraclePartition;
      if (source != target)
        issue(errors, partition.origin, "Oracle partition layout requires a target policy for boundaries, storage and row movement");
      else {
        const auto multiColumnList = [](const auto &key) {
          return key.method == OraclePartitionMethod::List && key.columns.size() > 1;
        };
        if ((!targetLanguage.oracleAtLeast(11) &&
             (partition.key.method == OraclePartitionMethod::System || partition.key.method == OraclePartitionMethod::Reference || partition.interval)) ||
            (!supportsOracleMultiColumnList(targetLanguage) &&
             (partition.automaticList || multiColumnList(partition.key) ||
              (partition.subpartitionKey && multiColumnList(*partition.subpartitionKey)))))
          errors.push_back({DiagnosticCode::UnsupportedVersion, partition.origin,
                            "Oracle target version cannot represent this partition layout"});
      }
    }
    if (q.ddl && q.ddl->oracleIndex && source != target)
      issue(errors, q.ddl->oracleIndex->origin,
            "Oracle bitmap, physical index options and maintenance require an explicit target mapping");
    if (q.ddl && q.ddl->oracleDomainIndex && source != target)
      issue(errors, q.ddl->oracleDomainIndex->origin,
            "Oracle domain indexes require an explicit mapping of the target access method and cartridge parameters");
    if (q.ddl && (source != target || model.sourceExtension != targetLanguage.extension) &&
        (q.ddl->mysqlIndexMethod != TableIndexMethod::Default || q.ddl->mysqlIndexComment))
      issue(errors, q.origin, "转换索引访问方法或注释需要明确的目标方言映射");
    if (q.ddl && source != target)
      for (const auto &action : q.ddl->actions)
        if (mysqlIndexAlteration(action.kind))
          issue(errors, action.origin, "ALTER INDEX actions require a matching access method and deployment policy");
    if (q.ddl && q.ddl->mysqlViewOptions && source != target)
      issue(errors, q.origin, "view algorithm, definer and security require an explicit target mapping");
    if (q.ddl && q.ddl->duckDbMacro &&
        (source != target || model.sourceExtension != targetLanguage.extension ||
         !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::DuckDbMacros)))
      issue(errors, q.origin, "a DuckDB macro requires a target with the same macro expansion semantics");
    if (q.ddl && q.ddl->hasExt<MySqlLoadableFunction>() && source != target)
      issue(errors,q.origin,"loadable functions require a target library and deployment mapping");
    if (q.ddl && q.ddl->virtualTable && source != target)
      issue(errors, q.origin, "SQLite virtual tables require matching target modules and argument semantics");
    if (q.inspection && source != target)
      issue(errors, q.origin, "administrative inspection output, privileges and version semantics require explicit target mapping");
    if (q.inspection && q.inspection->object == InspectionObject::Sequence && source == target &&
        featureStatus(target, targetLanguage, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
      errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                        "SHOW CREATE SEQUENCE requires MariaDB 10.3 or later"});
    if (q.inspection && dialectConversionTraits(source).supportsMySqlBinlogInspection && source == target && targetLanguage.mySqlVersion &&
        (q.inspection->kind == InspectionKind::BinaryLogStatus || q.inspection->kind == InspectionKind::BinaryLogs)) {
      auto &inspection = *q.inspection;
      const bool writtenLegacy = inspection.legacyReplicationTerminology;
      if (targetLanguage.mySqlAtLeast(8, 4)) inspection.legacyReplicationTerminology = false;
      else if (inspection.kind == InspectionKind::BinaryLogStatus && !targetLanguage.mySqlAtLeast(8, 2))
        inspection.legacyReplicationTerminology = true;
      if (writtenLegacy != inspection.legacyReplicationTerminology)
        change(Change::InspectionSyntax, q.origin,
               mysqlReplicationInspectionName(inspection.kind, writtenLegacy),
               mysqlReplicationInspectionName(inspection.kind, inspection.legacyReplicationTerminology));
    }
    if (q.ext().mySqlQueryGroup) {
      if (source != target || targetLanguage.extension != SqlExtension::None)
        issue(errors, q.ext().mySqlQueryGroup->origin, q.ext().mySqlQueryGroup->layeredTail
            ? "parenthesized query tails require an exact target ordering and limit policy"
            : "nested MySQL WITH clauses require a target scope mapping");
      else if (q.ext().mySqlQueryGroup->layeredTail &&
               featureStatus(target, targetLanguage, SqlFeature::MySqlLayeredQueryTail) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.ext().mySqlQueryGroup->origin,
                          "defined semantics for layered query tails require MySQL 8.0.31"});
      else if (!q.ext().mySqlQueryGroup->layeredTail && !targetLanguage.mySqlAtLeast(8, 0, 22))
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.ext().mySqlQueryGroup->origin,
                          "nested WITH on a parenthesized query requires MySQL 8.0.22"});
    }
    if (q.setOperation && q.setOperation->mySqlSharedCtes &&
        (source != target || targetLanguage.extension != SqlExtension::None))
      issue(errors, q.setOperation->origin, "shared MySQL WITH bindings between set operands require a target scope mapping");
    if (q.setOperation && q.setOperation->kind != SetKind::Union) {
      const auto &set = *q.setOperation;
      if (dialectConversionTraits(target).supportsMySqlIntersectExceptVersionCheck &&
          featureStatus(target, targetLanguage, SqlFeature::MySqlIntersectExcept) == FeatureStatus::RequiresNewerVersion)
        errors.push_back({DiagnosticCode::UnsupportedVersion, set.origin, "INTERSECT and EXCEPT require MySQL 8.0.31 or later"});
      if (set.all) {
        if (dialectSpecFor(target).isFamily(DialectFamily::Oracle) && targetLanguage.extension != SqlExtension::Dameng &&
            featureStatus(target, targetLanguage, SqlFeature::OracleModernSetOperators) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, set.origin, "INTERSECT ALL and MINUS ALL require Oracle 21c or later"});
        else if (!supportsSetAll({target, targetLanguage.extension}, set.kind))
          issue(errors, set.origin, "target has no native ALL form preserving duplicate counts");
        else if (source != target) {
          if (!exactSetArm(model, set.left, exactSetArms) || !exactSetArm(model, set.right, exactSetArms))
            issue(errors, set.origin, "ALL set conversion requires signed integer or NULL values with matching equality semantics");
        }
      }
    }
    if (source != target && q.setOperation && q.setOperation->recursive)
      issue(errors, q.origin, "recursive CTE conversion requires matching seed type, iteration and termination semantics");
    if (source != target && std::any_of(q.ctes.begin(), q.ctes.end(), [](const auto &cte) {
          return cte.materialization != CteMaterialization::Default;
        }))
      issue(errors, q.origin, "CTE materialization and evaluation sharing require matching target semantics");
    if (source != target && (dialectConversionTraits(source).supportsTrinoCrossEngineCheck || dialectConversionTraits(target).supportsTrinoCrossEngineCheck) &&
        q.kind != StatementKind::Select)
      issue(errors, q.origin, "cross-engine Trino writes require connector-specific DDL, DML and transaction mappings");
  return true;
}

void rewriteStatementDdl(LowerStatementContext &ctx) {
  using Change = ConversionChangeKind;
  auto &model = ctx.model;
  auto &q = ctx.q;
  const auto source = ctx.source;
  const auto target = ctx.target;
  const auto &options = ctx.options;
  auto &errors = ctx.errors;
  const auto &change = ctx.change;
  const auto &targetLanguage = ctx.targetLanguage;
  auto &activeFidelity = ctx.activeFidelity;
  const bool family = ctx.family;
  const bool portableMode = ctx.portableMode;
  const bool useCanonicalMatrix = ctx.useCanonicalMatrix;
  const auto &mappedName = ctx.mappedName;
  const auto &mappedType = ctx.mappedType;
    if (q.ddl) {
      auto &d = *q.ddl;
      if (d.sqlServerMemoryOptimization) {
        if (!dialectSpecFor(target).isFamily(DialectFamily::SqlServer))
          issue(errors, d.sqlServerMemoryOptimization->origin, "SQL Server table type storage requires native In-Memory OLTP semantics");
        else if (auto version = sqlServerMemoryTypeVersionError(d, targetLanguage))
          errors.push_back(std::move(*version));
      }
      for (const auto &index : d.sqlServerLocalIndexes) {
        if (!dialectSpecFor(target).isFamily(DialectFamily::SqlServer))
          issue(errors, index.origin, "SQL Server local table indexes require native index storage");
        else if (!targetLanguage.sqlServerAtLeast(12) ||
                 (index.unique && !targetLanguage.sqlServerAtLeast(13)) ||
                 (!index.included.empty() && !targetLanguage.sqlServerAtLeast(15)))
          errors.push_back({DiagnosticCode::UnsupportedVersion, index.origin,
                            "the target SQL Server version does not support this inline index"});
      }
      if (d.trino && !dialectConversionTraits(target).requiresNativeTrinoExplainAndDdl)
        issue(errors, q.origin, "Trino table properties, LIKE options, and object security require a native target mapping");
      if (d.object == ObjectKind::Sequence && (dialectConversionTraits(source).supportsMariaDbSequenceSemantics || dialectConversionTraits(target).supportsMariaDbSequenceSemantics)) {
        if (source != target)
          issue(errors, q.origin, "MariaDB sequence DDL requires native storage and allocation semantics");
        else if (featureStatus(target, targetLanguage, SqlFeature::MariaDbSequences) != FeatureStatus::Available ||
                 (d.mariaDbSequenceType &&
                  featureStatus(target, targetLanguage, SqlFeature::MariaDbTypedSequences) != FeatureStatus::Available))
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            d.mariaDbSequenceType ? "typed sequences require MariaDB 11.5 or later" :
                                                    "sequences require MariaDB 10.3 or later"});
      }
      const auto checkColumnVisibility = [&](const std::optional<ColumnVisibility> &visibility) {
        if (!visibility) return;
        if (source != target || model.sourceExtension != targetLanguage.extension)
          issue(errors, visibility->origin, "column visibility changes wildcard and implicit INSERT semantics");
        else if (featureStatus(target, targetLanguage, SqlFeature::InvisibleColumns) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, visibility->origin, "target version lacks invisible columns"});
      };
      if (d.oracleView && dialectSpecFor(target).isFamily(DialectFamily::Oracle)) {
        const auto &view = *d.oracleView;
        if (targetLanguage.extension != SqlExtension::None)
          issue(errors, view.origin, "Oracle view clauses require native Oracle semantics");
        else {
          for (const auto &property : view.visibility) checkColumnVisibility(property.second);
          if (!targetLanguage.oracleAtLeast(12) &&
              (view.editionable || view.bequeathCurrentUser || view.action == OracleViewAction::Editionable ||
               view.action == OracleViewAction::Noneditionable))
            errors.push_back({DiagnosticCode::UnsupportedVersion, view.origin,
                              "explicit editionability and BEQUEATH require Oracle 12c or later"});
          if (!targetLanguage.oracleAtLeast(11) && (view.editioning || view.action == OracleViewAction::ReadOnly ||
                                                    view.action == OracleViewAction::ReadWrite))
            errors.push_back({DiagnosticCode::UnsupportedVersion, view.origin, "target version lacks Oracle editioning views"});
        }
      }
      for (const auto &column : d.definitions) checkColumnVisibility(column.visibility);
      for (const auto &action : d.actions) {
        checkColumnVisibility(action.columnVisibility);
        if (action.column) checkColumnVisibility(action.column->visibility);
      }
      const auto checkKeyHeader = [&](const auto &index) {
        if (source == target && model.sourceExtension == targetLanguage.extension) return;
        if (index.mysqlConstraint || index.comment)
          issue(errors, index.origin, "不能自动映射索引约束名称或索引注释");
      };
      const auto checkExpressionKeys = [&](const auto &keys) {
        for (const auto &key : keys) {
          if (!key.mysqlExpressionKey) continue;
          const auto origin = q.expressions.at(key.expression).origin;
          if (key.mysqlArray) {
            const auto where = key.mysqlArray->keyword;
            if (!dialectConversionTraits(source).supportsNativeMySqlArrayIndex || !dialectConversionTraits(target).supportsNativeMySqlArrayIndex ||
                model.sourceExtension != SqlExtension::None || targetLanguage.extension != SqlExtension::None)
              issue(errors, where, "多值索引将一行展开为多个键，目标方言需要明确的映射方案");
            else if (featureStatus(target, targetLanguage, SqlFeature::MySqlMultiValuedIndex) != FeatureStatus::Available)
              errors.push_back({DiagnosticCode::UnsupportedVersion, where, "多值索引需要 MySQL 8.0.17 或更高版本"});
            continue;
          }
          if (source != target)
            issue(errors, origin, "functional index keys require an explicit target index mapping");
          else if (featureStatus(target, targetLanguage, SqlFeature::MySqlExpressionIndex) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, origin,
                              "functional index keys require MySQL 8.0.13 or later"});
        }
      };
      const auto checkVisibility = [&](const std::optional<MySqlIndexVisibility> &visibility) {
        if (!visibility) return;
        if (source != target)
          issue(errors, visibility->origin, "index visibility requires an explicit target optimizer policy");
        else if (featureStatus(target, targetLanguage, SqlFeature::MySqlIndexVisibility) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, visibility->origin,
                            "target version lacks this index visibility option"});
      };
      const auto checkTiDbPredicate = [&](ExprId predicate) {
        if (!predicate) return;
        const auto origin = q.expressions.at(predicate).origin;
        if (source != target)
          issue(errors, origin, "TiDB partial indexes require an explicit target index mapping");
        else if (featureStatus(target, targetLanguage, SqlFeature::TiDbPartialIndex) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, origin, "partial indexes require a TiDB 8.5.7 or later target"});
      };
      if (dialectConversionTraits(source).supportsTiDbPartialIndexCheck || dialectConversionTraits(target).supportsTiDbPartialIndexCheck) checkTiDbPredicate(d.predicate);
      checkVisibility(d.mysqlIndexVisibility);
      checkExpressionKeys(d.keys);
      for (const auto &index : d.tableIndexes) {
        checkKeyHeader(index);
        checkExpressionKeys(index.keys);
        checkVisibility(index.visibility);
        checkTiDbPredicate(index.predicate);
      }
      for (const auto &action : d.actions) {
        if (action.kind == AlterKind::SetGenerationExpression || action.kind == AlterKind::DropGenerationExpression) {
          const bool setting = action.kind == AlterKind::SetGenerationExpression;
          const auto feature = setting ? SqlFeature::PostgresSetGenerationExpression : SqlFeature::PostgresDropGenerationExpression;
          if (source != target)
            issue(errors, action.origin, "ALTER generation expression requires a target-specific storage migration");
          else if (featureStatus(target, targetLanguage, feature) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, action.origin,
                              setting ? "SET EXPRESSION requires PostgreSQL 17 or later"
                                      : "DROP EXPRESSION requires PostgreSQL 13 or later"});
        }
        checkVisibility(action.indexVisibility);
        if (action.index) {
          checkKeyHeader(*action.index);
          checkExpressionKeys(action.index->keys);
          checkVisibility(action.index->visibility);
          checkTiDbPredicate(action.index->predicate);
        }
      }
      if (d.tiDbTtl) {
        const auto &ttl = *d.tiDbTtl;
        if (source != target)
          issue(errors, ttl.origin, "TiDB TTL deletes rows in the background and requires an explicit target policy");
        else if (featureStatus(target, targetLanguage, ttl.jobInterval ? SqlFeature::TiDbTtlJobInterval : SqlFeature::TiDbTtl)
                 != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, ttl.origin,
                            ttl.jobInterval ? "TTL_JOB_INTERVAL requires TiDB 6.6 or later"
                                            : "table TTL requires TiDB 6.5 or later"});
      }
      if (!d.mysqlAlterDirectives.empty()) {
        if (source != target || (d.object == ObjectKind::Index && model.sourceExtension != targetLanguage.extension))
          issue(errors, d.mysqlAlterDirectives.front().origin,
                "在线 DDL 的存储算法和锁级别需要明确的目标方言映射");
        else if (const auto error = mysqlAlterDirectiveError(target, targetLanguage, d.mysqlAlterDirectives))
          errors.push_back(*error);
      }
      if (dialectSpecFor(target).isFamily(DialectFamily::Oracle) && (d.ifExists || d.ifNotExists) &&
          featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "guarded DDL requires an Oracle 19.28 or 23+ conversion target"});
      if (source == target && dialectSpecFor(target).isFamily(DialectFamily::Postgres) && usesCoreSqlGrammar(model.sourceExtension)) {
        const auto checkGeneration = [&](const auto &column) {
          if (!column.generated) return;
          const auto feature = column.stored ? SqlFeature::PostgresStoredGenerated : SqlFeature::PostgresVirtualGenerated;
          if (featureStatus(target, targetLanguage, feature) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, column.origin,
                              column.stored ? "stored generated columns require PostgreSQL 12 or later"
                                            : "virtual generated columns require PostgreSQL 18 or later"});
        };
        for (const auto &column : d.definitions) checkGeneration(column);
        for (const auto &action : d.actions)
          if (action.column) checkGeneration(*action.column);
      }
      const auto checkConstraint = [&](const auto &constraint) {
        if ((source != target || model.sourceExtension != targetLanguage.extension) &&
            constraint.clustering != PrimaryKeyClustering::Unspecified && !portableMode)
          issue(errors, constraint.origin, "primary key clustering requires an explicit target mapping");
        else if (source != target && !constraint.sqlServerKeyDescending.empty())
          issue(errors, constraint.origin, "constraint index ordering requires an explicit target mapping");
        const auto &postgres = constraint.postgres;
        if (!postgres) return;
        if (source != target) {
          issue(errors, constraint.origin, "PostgreSQL constraint options require explicit target key and referential semantics");
        } else if (postgres->temporal() &&
                   featureStatus(target, targetLanguage, SqlFeature::PostgresTemporalConstraints) != FeatureStatus::Available) {
          errors.push_back({DiagnosticCode::UnsupportedVersion, constraint.origin,
                            "temporal constraints require a PostgreSQL 18 or later conversion target"});
        } else if (postgres->nullsNotDistinct && !targetLanguage.postgresAtLeast(15)) {
          errors.push_back({DiagnosticCode::UnsupportedVersion, constraint.origin,
                            "UNIQUE NULLS DISTINCT options require PostgreSQL 15 or later"});
        } else if (!postgres->includedColumns.empty() && !targetLanguage.postgresAtLeast(11)) {
          errors.push_back({DiagnosticCode::UnsupportedVersion, constraint.origin,
                            "constraint INCLUDE requires PostgreSQL 11 or later"});
        }
      };
      const auto checkColumn = [&](const auto &column) {
        if (column.dorisRole && (source != target || model.sourceExtension != targetLanguage.extension))
          issue(errors, column.dorisRole->origin, "Doris key and aggregation roles require the same storage model");
        if (source != target && column.autoRandom)
          issue(errors, column.autoRandom->origin, "TiDB AUTO_RANDOM requires an explicit target mapping");
        for (const auto &constraint : column.constraints) checkConstraint(constraint);
      };
      for (const auto &column : d.definitions) checkColumn(column);
      for (const auto &constraint : d.constraints) checkConstraint(constraint);
      for (const auto &action : d.actions) {
        if (action.mysqlPlacement &&
            !mysqlPlacementSupported({target, targetLanguage.extension}, action.kind, action.mysqlPlacement->kind))
          issue(errors, action.mysqlPlacement->origin, "column order affects wildcard projections and positional writes");
        if (action.ifExists && (action.kind == AlterKind::ModifyColumn || action.kind == AlterKind::ChangeColumn) &&
            !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::MySqlGuardedColumnReplacement))
          issue(errors, action.origin, "target cannot preserve conditional column replacement");
        if (action.dorisChange && (!action.dorisChange->group || action.origin.begin == action.dorisChange->group->begin) &&
            (source != target || model.sourceExtension != targetLanguage.extension))
          issue(errors, action.dorisChange->origin, "Doris schema change options require the same rollup and column layout");
        if (action.column) checkColumn(*action.column);
        if (action.constraint) checkConstraint(*action.constraint);
      }
      if (d.object == ObjectKind::TableGroup &&
          (source != target || model.sourceExtension != targetLanguage.extension ||
           !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::OceanBaseTableGroup)))
        issue(errors, q.origin, "OceanBase TABLEGROUP requires a matching target mode");
      if (d.object == ObjectKind::Type &&
          (source != target || model.sourceExtension != targetLanguage.extension))
        issue(errors, q.origin, "user-defined types require an explicit mapping for the target product");
      if (d.object == ObjectKind::Type && dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && target == source) {
        if (q.kind == StatementKind::Create && !targetLanguage.sqlServerAtLeast(10))
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "user-defined table types require SQL Server 2008 or later"});
        if (q.kind == StatementKind::Drop && d.ifExists && !targetLanguage.sqlServerAtLeast(13))
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "DROP TYPE IF EXISTS requires SQL Server 2016 or later"});
      }
      if (d.postgresTypeAlter && source == target && model.sourceExtension == targetLanguage.extension) {
        if (!options.qualifiers.empty())
          issue(errors, q.origin, "ALTER TYPE qualifier changes require mapping referenced types, collations and destination schemas");
        using Attribute = BasicPgTypeAttributeAlter<std::string, std::vector<std::string>>;
        if (const auto *attributes = std::get_if<std::vector<Attribute>>(d.postgresTypeAlter.get()))
          for (const auto &attribute : *attributes)
            if (attribute.action == PgTypeAttributeAction::Drop &&
                featureStatus(target, targetLanguage, SqlFeature::PostgresDropTypeAttribute) ==
                    FeatureStatus::RequiresNewerVersion)
              errors.push_back({DiagnosticCode::UnsupportedVersion, attribute.origin,
                                "DROP ATTRIBUTE requires YugabyteDB 2025.2.5 or 2026.1.1 and later"});
      }
      for (const auto &option : d.distribution)
        if (option.kind == DistributionOptionKind::Sharding &&
            featureStatus(target, targetLanguage, SqlFeature::OceanBaseTableGroupSharding) ==
                FeatureStatus::RequiresNewerVersion)
          errors.push_back({DiagnosticCode::UnsupportedVersion, option.origin,
                            "the target needs OceanBase 4.2 or later for TABLEGROUP SHARDING"});
      if (d.sqlServerCreateOrAlter && dialectSpecFor(target).isFamily(DialectFamily::SqlServer) &&
          featureStatus(target, targetLanguage, SqlFeature::SqlServerCreateOrAlter) == FeatureStatus::RequiresNewerVersion)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "CREATE OR ALTER requires SQL Server 2016 SP1 or later"});
      if (source != target) {
        if ((q.kind == StatementKind::Alter && d.object == ObjectKind::View && q.source) ||
            d.sqlServerCreateOrAlter || !d.sqlServerViewAttributes.empty())
          issue(errors, q.origin, "view replacement and attributes require an explicit target deployment policy");
        if (d.oracleView)
          issue(errors, d.oracleView->origin, "Oracle view definition or maintenance requires an explicit target deployment policy");
        if (d.postgresNamespace)
          issue(errors, d.postgresNamespace->origin, "PostgreSQL database or schema policy requires its native target");
        for (const auto &option : d.distribution)
          issue(errors, option.origin, std::string(distributionOptionName(option.kind)) +
                                        " requires an explicit target mapping");
        if (d.indexScope != IndexScope::Unspecified)
          issue(errors, q.origin, "OceanBase index scope requires an explicit target mapping");
      }
      if (source == target && dialectSpecFor(target).isFamily(DialectFamily::Postgres) && d.postgresNamespace) {
        const auto &ns = *d.postgresNamespace;
        const int required = ns.action == PgNamespaceAction::ForceDrop ? 13 :
            ns.action == PgNamespaceAction::RefreshCollation ? 15 : 0;
        if (required && !targetLanguage.postgresAtLeast(required))
          errors.push_back({DiagnosticCode::UnsupportedVersion, ns.origin,
                            "this database operation requires PostgreSQL " + std::to_string(required) + " or later"});
        for (const auto &option : ns.options) {
          const auto &info = postgresDatabaseOption(option.kind);
          int major = info.major;
          if (option.kind == PgDatabaseOptionKind::LocaleProvider) {
            const auto *value = std::get_if<std::string>(&option.value);
            if (value && asciiUpper(*value) == "BUILTIN") major = 17;
          }
          if (major && !targetLanguage.postgresAtLeast(major))
            errors.push_back({DiagnosticCode::UnsupportedVersion, option.origin,
                              std::string(info.name) + " requires PostgreSQL " + std::to_string(major) + " or later"});
        }
      }
      if (targetLanguage.extension == SqlExtension::OpenGauss && d.object == ObjectKind::Database &&
          q.kind == StatementKind::Create && d.ifNotExists &&
          featureStatus(target, targetLanguage, SqlFeature::OpenGaussDatabaseExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "CREATE DATABASE IF NOT EXISTS requires openGauss 7 or later"});
      if (d.sqlServerAlterIndex && source != target)
        issue(errors, d.sqlServerAlterIndex->origin,
              "SQL Server index maintenance requires an explicit target deployment policy");
      if (d.partition && source != target)
        issue(errors, d.partition->origin, "physical partition routing requires explicit target partition mapping");
      if (d.partitionOperation && source != target)
        issue(errors, d.partitionOperation->origin, "partition operation requires explicit mapping for this target");
      if (d.oracleView && !options.qualifiers.empty() && !d.oracleView->keys.empty()) {
        auto view = std::make_shared<ModelOracleView>(*d.oracleView);
        for (auto &key : view->keys) mappedName(key.referencedTable, key.origin);
        d.oracleView = std::move(view);
      }
      mappedName(d.name,q.origin);
      mappedName(d.indexedTable,q.origin);
      mappedName(d.likeTable,q.origin);
      if (d.postgresPartitionLink) {
        auto link = std::make_shared<BasicPgPartitionLink<std::vector<std::string>>>(*d.postgresPartitionLink);
        if (link->polarSkipConstraintValidation) {
          const auto status = featureStatus(target, targetLanguage, SqlFeature::PolarDbSkipPartitionConstraintValidation);
          if (status != FeatureStatus::Available)
            errors.push_back({status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                           : DiagnosticCode::UnsupportedSyntax,
                *link->polarSkipConstraintValidation, "NOCHECK_CONSTRAINT requires a compatible PolarDB target and validation policy"});
        }
        mappedName(link->relation, link->relationOrigin);
        d.postgresPartitionLink = std::move(link);
      }
      for (auto &n : d.names)
        mappedName(n,q.origin);
      for (auto &member : d.oceanBaseTableGroupMembers)
        mappedName(member.table, member.origin);
      for (auto &r : d.renames) {
        mappedName(r.first,q.origin);
        mappedName(r.second,q.origin);
      }
      for (auto &t : d.truncateTargets)
        mappedName(t.name,q.origin);
      if (d.cockroachIndex && (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) || targetLanguage.extension != SqlExtension::CockroachDb ||
                               (!d.cockroachIndex->targets.empty() && !options.qualifiers.empty())))
        issue(errors, d.cockroachIndex->origin, "目标方言需要明确映射 CockroachDB 的索引所属表、方法、分片、存储列和可见性");
      if (source != target && d.object == ObjectKind::Index &&
          (d.postgresIndexConcurrently || d.postgresIndexOnly || d.postgresIndexDescendants ||
           d.postgresIndexNullsDistinct || !d.postgresIndexStorage.empty() ||
           std::any_of(d.keys.begin(), d.keys.end(), [](const auto &key) {
             return !key.collation.empty() || !key.operatorClass.empty();
           })))
        issue(errors, q.origin, "native PostgreSQL index options require an explicit target deployment policy");
      if (!family) {
        const bool sourceCommit =
            mysqlFamily(source) || dialectSpecFor(source).isFamily(DialectFamily::Oracle);
        const bool targetCommit =
            mysqlFamily(target) || dialectSpecFor(target).isFamily(DialectFamily::Oracle);
        if (sourceCommit != targetCommit && !options.allowDdlTransactionChange && !useCanonicalMatrix)
          issue(errors, q.origin,
                "DDL transaction behavior changes (implicit commit vs "
                "transactional DDL); explicit review is required");
        if (sourceCommit != targetCommit) {
          change(Change::DdlCommit,q.origin,sourceCommit?"Implicit commit":"Transactional DDL",
                 targetCommit?"Implicit commit":"Transactional DDL");
          if (useCanonicalMatrix) {
            activeFidelity.push_back({FidelityLevel::Approximate, change.statement, "transaction",
                                      sourceCommit ? "Implicit DDL commit" : "Transactional DDL",
                                      targetCommit ? "Implicit DDL commit" : "Transactional DDL",
                                      "DDL transaction commit boundary differs between source and target dialects",
                                      q.origin});
          }
        }
        if (d.object == ObjectKind::MaterializedView &&
            !dialectSpecFor(target).isFamily(DialectFamily::Postgres) && !dialectSpecFor(target).isFamily(DialectFamily::Oracle))
          issue(errors, q.origin,
                "target has no equivalent native materialized view; refusing "
                "to downgrade it to an ordinary view/table");
        if (d.object == ObjectKind::Sequence) {
          if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && featureStatus(target, targetLanguage, SqlFeature::SqlServerSequence) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin, "sequences require SQL Server 2012 or later"});
          else if (const auto error = convertSequenceViaSpec(model, q, d, source, target, targetLanguage, change, portableMode))
            issue(errors, q.origin, *error);
        }
        if (d.object == ObjectKind::Database || d.object == ObjectKind::Schema)
          issue(errors, q.origin,
                "database/schema ownership and namespace semantics require an "
                "explicit migration plan");
        if (useCanonicalMatrix)
          detail::stripUnsupportedDdlMetadataForMatrix(
              q, source, target, change.statement, activeFidelity);
        if (!d.engine.empty() || !d.characterSet.empty() ||
            !d.collation.empty() || !d.tablespace.empty() ||
            !d.onCommit.empty() || d.tableComment || d.damengStorage || d.temporary ||
            d.unlogged || !d.likeTable.empty())
          issue(errors, q.origin,
                "physical/charset/collation/temporary-table options require "
                "explicit target mappings");
        auto constraint = [&](auto &k) {
          mappedName(k.referencedTable,k.origin);
          if (k.deferrable || k.initiallyDeferred)
            if (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) && !dialectSpecFor(target).isFamily(DialectFamily::Oracle))
              issue(errors, k.origin,
                    "target cannot preserve deferrable constraints");
        };
        auto column = [&](auto &col) {
          const bool matrixHandledCol = useCanonicalMatrix &&
              detail::applyCanonicalDdlColumnMatrix(
                  q, col, source, target, {target, targetLanguage.extension},
                  change.statement, activeFidelity);
          if (!matrixHandledCol)
            mappedType(col.type);
          if (col.identity != IdentityKind::None && !useCanonicalMatrix)
            issue(errors, col.origin,
                  "identity/auto-increment explicit-value and zero/sequence "
                  "semantics need an explicit policy");
          if (col.comment || !col.collation.empty() ||
              !col.characterSet.empty() || col.generated)
            issue(errors, col.origin,
                  "column comments/collation/generated-column semantics "
                  "require explicit mapping");
          for (auto &k : col.constraints)
            constraint(k);
        };
        for (auto &col : d.definitions)
          column(col);
        for (auto &k : d.constraints)
          constraint(k);
        for (auto &a : d.actions) {
          if (a.column)
            column(*a.column);
          if (a.type)
            mappedType(*a.type);
          if (a.constraint)
            constraint(*a.constraint);
        }
        if (q.kind == StatementKind::Truncate)
          issue(errors, q.origin,
                "TRUNCATE identity, foreign-key and transaction effects "
                "require explicit target policy");
        if (q.kind == StatementKind::Alter)
          for (auto &a : d.actions)
            if (a.kind == AlterKind::ModifyColumn ||
                a.kind == AlterKind::ChangeColumn)
              issue(errors, a.origin,
                    "MySQL full column replacement cannot be converted without "
                    "the previous table definition");
        if (d.withNoData && !dialectSpecFor(target).isFamily(DialectFamily::Postgres))
          issue(errors, q.origin,
                "WITH NO DATA has no equivalent unreadable/unpopulated state "
                "in this target");
      }
    }
}
} // namespace conversion_ddl_detail
} // namespace quesail::sql::compiler
