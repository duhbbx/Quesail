// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ast_stmt_core.hpp"
#include "ast_stmt_ddl_common.hpp"
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {

enum class DialectClauseKind {
  KeyValue,
  OptionGroup,
  SubAction,
  KeywordClause,
  ColumnList,
  PartitionSpec
};

struct DialectDdlClause {
  DialectClauseKind kind = DialectClauseKind::KeywordClause;
  std::string keyword;
  std::string value;
  std::vector<std::pair<std::string, std::string>> entries;
  std::vector<std::string> tokens;
  SourceRange origin;
};

enum class DialectDdlVerb { Create, Alter, Drop, Add, Enable, Disable, Rename };

enum class DialectObjectKind {
  Unknown,
  Table,
  View,
  MaterializedView,
  Index,
  Schema,
  Database,
  Catalog,
  Dictionary,
  ExternalTable,
  EventTable,
  IcebergTable,
  HybridTable,
  BlockchainTable,
  ImmutableTable,
  GraphNodeTable,
  GraphEdgeTable,
  XmlIndex,
  SpatialIndex,
  VectorIndex,
  JsonIndex,
  ColumnstoreIndex,
  FulltextIndex,
  Warehouse,
  InteractiveWarehouse,
  Stage,
  Pipe,
  Stream,
  Task,
  Service,
  JobService,
  Integration,
  StorageIntegration,
  SecurityIntegration,
  ApiIntegration,
  NotificationIntegration,
  Tag,
  Secret,
  Alert,
  Share,
  Streamlit,
  Notebook,
  Dataset,
  Model,
  Snapshot,
  FileFormat,
  ResourceMonitor,
  ComputePool,
  ImageRepository,
  GitRepository,
  NetworkPolicy,
  NetworkRule,
  MaskingPolicy,
  SessionPolicy,
  PasswordPolicy,
  AuthenticationPolicy,
  AggregationPolicy,
  ProjectionPolicy,
  PackagesPolicy,
  RowAccessPolicy,
  Certificate,
  Credential,
  DatabaseScopedCredential,
  Login,
  User,
  Role,
  ServerRole,
  ApplicationRole,
  Audit,
  ServerAudit,
  DatabaseAudit,
  Queue,
  Contract,
  Route,
  Endpoint,
  Assembly,
  Aggregate,
  Default,
  Rule,
  Synonym,
  Federation,
  MessageType,
  SymmetricKey,
  AsymmetricKey,
  MasterKey,
  DatabaseEncryptionKey,
  ColumnMasterKey,
  ColumnEncryptionKey,
  FulltextCatalog,
  FulltextStoplist,
  ResourcePool,
  ResourceGovernor,
  WorkloadGroup,
  AppWorkloadGroup,
  EventSession,
  BrokerPriority,
  SecurityPolicy,
  SensitivityClassification,
  AvailabilityGroup,
  CryptographicProvider,
  XmlSchemaCollection,
  SearchPropertyList,
  RemoteServiceBinding,
  ExternalDataSource,
  ExternalFileFormat,
  ExternalLibrary,
  ExternalLanguage,
  ExternalModel,
  ExternalResource,
  LogfileGroup,
  ResourceGroup,
  SpatialReferenceSystem,
  Server,
  Event,
  Procedure,
  Function,
  Type,
  Directory,
  Profile,
  Context,
  Cluster,
  Dimension,
  IndexType,
  Operator,
  Outline,
  Spfile,
  Pfile,
  TablespaceSet,
  RollbackSegment,
  AuditPolicy,
  FlashbackArchive,
  RestorePoint,
  Tablespace,
  Collation,
  Conversion,
  Domain,
  Cast,
  Transform,
  Language,
  DefaultPrivileges,
  LargeObject,
  AccessMethod,
  DataSource,
  Node,
  NodeGroup,
  TextSearchConfiguration,
  TextSearchDictionary,
  TextSearchParser,
  TextSearchTemplate,
  ClientMasterKey,
  Connector,
  ScheduledQuery,
  Variable,
  Macro
};

template <class Qualified>
struct BasicDialectAdminDdl {
  DialectDdlVerb verb = DialectDdlVerb::Create;
  DialectObjectKind objectKind = DialectObjectKind::Unknown;
  std::string objectKeyword;
  bool orReplace = false;
  bool orAlter = false;
  bool ifExists = false;
  bool ifNotExists = false;
  bool temporary = false;
  bool external = false;
  bool transient = false;
  bool publicScope = false;
  bool editionable = false;
  bool nonEditionable = false;
  bool trusted = false;
  bool procedural = false;
  bool remote = false;
  bool clustered = false;
  bool nonClustered = false;
  bool primary = false;
  Qualified name;
  SourceRange nameOrigin;
  Qualified targetTable;
  Qualified onCluster;
  std::string definer;
  std::string sqlSecurity;
  std::vector<DialectDdlClause> clauses;
  SourceRange origin;
};

enum class DialectPrivilegeAction { Grant, Revoke, Deny };

template <class Qualified>
struct BasicDialectPrivilege {
  DialectPrivilegeAction action = DialectPrivilegeAction::Grant;
  bool grantOptionFor = false;
  bool adminOptionFor = false;
  std::vector<std::string> privileges;
  DialectObjectKind objectKind = DialectObjectKind::Unknown;
  std::string objectKeyword;
  Qualified objectName;
  SourceRange objectOrigin;
  std::vector<std::string> principals;
  bool withGrantOption = false;
  bool withAdminOption = false;
  bool cascade = false;
  Qualified onCluster;
  std::vector<DialectDdlClause> clauses;
  SourceRange origin;
};

enum class DialectMaintenanceCommand {
  Analyze,
  Optimize,
  Flush,
  CheckTable,
  RepairTable,
  Kill,
  Checkpoint,
  FlashbackTable,
  FlashbackDatabase,
  TruncateTable,
  TruncateTables,
  TruncateDatabase
};

template <class Qualified>
struct BasicDialectMaintenance {
  DialectMaintenanceCommand command = DialectMaintenanceCommand::Analyze;
  std::vector<Qualified> targets;
  Qualified onCluster;
  bool sync = false;
  bool local = false;
  bool noWriteToBinlog = false;
  bool computeStatistics = false;
  std::string killScope;
  std::string killTarget;
  std::vector<DialectDdlClause> clauses;
  SourceRange origin;
};

enum class DialectSessionCommand {
  Set,
  SetRole,
  Use,
  Attach,
  Detach,
  Install,
  Load,
  Pragma,
  Call
};

template <class Qualified>
struct BasicDialectSession {
  DialectSessionCommand command = DialectSessionCommand::Set;
  std::string scopeKind;
  Qualified target;
  std::string sourcePath;
  std::string alias;
  std::string assignedValue;
  std::vector<DialectDdlClause> clauses;
  SourceRange origin;
};

enum class DialectDataTransferKind { SnowflakeCopyInto, DuckDbCopy, HiveLoadData };

template <class Qualified>
struct BasicDialectDataTransfer {
  DialectDataTransferKind kind = DialectDataTransferKind::SnowflakeCopyInto;
  Qualified target;
  std::string targetUri;
  std::string sourceUri;
  bool isExport = false;
  std::vector<DialectDdlClause> options;
  SourceRange origin;
};

enum class DialectDmlKind {
  InsertByName,
  InsertOverwrite,
  InsertPartition,
  UpdateRemoteSource,
  DeleteOnCluster
};

template <class Qualified>
struct BasicDialectDml {
  DialectDmlKind kind = DialectDmlKind::InsertOverwrite;
  Qualified target;
  SourceRange targetOrigin;
  bool overwrite = false;
  bool localDirectory = false;
  bool isDirectory = false;
  std::string directoryPath;
  bool byName = false;
  std::string remoteSourceFunction;
  std::vector<DialectDdlClause> partitionSpecs;
  std::vector<DialectDdlClause> clauses;
  SourceRange origin;
};

template <class Qualified>
struct BasicDialectDynamicExec {
  std::string commandText;
  std::vector<Qualified> intoTargets;
  std::vector<DialectDdlClause> usingBindings;
  std::vector<DialectDdlClause> clauses;
  SourceRange origin;
};

template <class Qualified>
struct BasicDialectExplain {
  bool isDescribe = false;
  bool analyze = false;
  bool extended = false;
  bool partitions = false;
  bool formatted = false;
  bool cost = false;
  std::string targetKeyword;
  Qualified target;
  std::vector<DialectDdlClause> clauses;
  SourceRange origin;
};

enum class DialectRoutineKind {
  AnonymousBlock,
  Function,
  Procedure,
  Trigger,
  PackageSpec,
  PackageBody
};

enum class DialectRoutineAction { Execute, Create, Drop };

struct DialectRoutineParam {
  std::string name;
  std::string mode;
  std::string typeText;
  std::string defaultText;
  SourceRange origin;
};

struct DialectRoutineStmt {
  std::string kind;
  std::string summary;
  SourceRange origin;
};

template <class Qualified>
struct BasicDialectRoutine {
  DialectRoutineAction action = DialectRoutineAction::Execute;
  DialectRoutineKind kind = DialectRoutineKind::AnonymousBlock;
  bool orReplace = false;
  bool ifExists = false;
  bool hasDeclare = false;
  Qualified name;
  SourceRange nameOrigin;
  std::vector<DialectRoutineParam> parameters;
  std::string returnType;
  std::string language;
  std::vector<DialectRoutineStmt> declarations;
  std::vector<DialectRoutineStmt> bodyStatements;
  SourceRange bodyRange;
  SourceRange origin;
};

using DialectAdminDdlSyntax = BasicDialectAdminDdl<QualifiedName>;
using ModelDialectAdminDdl = BasicDialectAdminDdl<std::vector<std::string>>;
using DialectPrivilegeSyntax = BasicDialectPrivilege<QualifiedName>;
using ModelDialectPrivilege = BasicDialectPrivilege<std::vector<std::string>>;
using DialectMaintenanceSyntax = BasicDialectMaintenance<QualifiedName>;
using ModelDialectMaintenance = BasicDialectMaintenance<std::vector<std::string>>;
using DialectSessionSyntax = BasicDialectSession<QualifiedName>;
using ModelDialectSession = BasicDialectSession<std::vector<std::string>>;
using DialectDataTransferSyntax = BasicDialectDataTransfer<QualifiedName>;
using ModelDialectDataTransfer = BasicDialectDataTransfer<std::vector<std::string>>;
using DialectDmlSyntax = BasicDialectDml<QualifiedName>;
using ModelDialectDml = BasicDialectDml<std::vector<std::string>>;
using DialectDynamicExecSyntax = BasicDialectDynamicExec<QualifiedName>;
using ModelDialectDynamicExec = BasicDialectDynamicExec<std::vector<std::string>>;
using DialectExplainSyntax = BasicDialectExplain<QualifiedName>;
using ModelDialectExplain = BasicDialectExplain<std::vector<std::string>>;
using DialectRoutineSyntax = BasicDialectRoutine<QualifiedName>;
using ModelDialectRoutine = BasicDialectRoutine<std::vector<std::string>>;

QUESAIL_DECLARE_DIALECT_EXT(DialectAdminDdlSyntax, "dialect.ast.admin_ddl", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectAdminDdl, "dialect.model.admin_ddl", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(DialectPrivilegeSyntax, "dialect.ast.privilege", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectPrivilege, "dialect.model.privilege", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(DialectMaintenanceSyntax, "dialect.ast.maintenance", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectMaintenance, "dialect.model.maintenance", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(DialectSessionSyntax, "dialect.ast.session", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectSession, "dialect.model.session", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(DialectDataTransferSyntax, "dialect.ast.data_transfer", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectDataTransfer, "dialect.model.data_transfer", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(DialectDmlSyntax, "dialect.ast.dml", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectDml, "dialect.model.dml", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(DialectDynamicExecSyntax, "dialect.ast.dynamic_exec", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectDynamicExec, "dialect.model.dynamic_exec", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(DialectExplainSyntax, "dialect.ast.explain", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectExplain, "dialect.model.explain", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(DialectRoutineSyntax, "dialect.ast.routine", Dialect::Count);
QUESAIL_DECLARE_DIALECT_EXT(ModelDialectRoutine, "dialect.model.routine", Dialect::Count);

std::string_view dialectClauseKindName(DialectClauseKind);
std::string_view dialectDdlVerbName(DialectDdlVerb);
std::string_view dialectObjectKindName(DialectObjectKind);
std::string_view dialectPrivilegeActionName(DialectPrivilegeAction);
std::string_view dialectMaintenanceCommandName(DialectMaintenanceCommand);
std::string_view dialectSessionCommandName(DialectSessionCommand);
std::string_view dialectDataTransferKindName(DialectDataTransferKind);
std::string_view dialectDmlKindName(DialectDmlKind);
std::string_view dialectRoutineKindName(DialectRoutineKind);
std::string_view dialectRoutineActionName(DialectRoutineAction);

} // namespace quesail::sql::compiler
