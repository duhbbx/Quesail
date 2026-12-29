// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dialect_ast_parser.hpp"
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"
#include <algorithm>
#include <array>

namespace quesail::sql::compiler {
namespace {

bool isWordLike(const Token &tok) {
  return tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier;
}

bool isClauseStartKeyword(std::string_view upper) {
  static constexpr std::array<std::string_view, 34> kStarters = {
      "WITH",       "SET",       "UNSET",      "RESET",       "OPTIONS",
      "PROPERTIES", "TBLPROPERTIES", "SERDEPROPERTIES", "PARTITION", "PARTITIONED",
      "CLUSTER",    "CLUSTERED", "SORTED",     "STORED",      "LOCATION",
      "COMMENT",    "AS",        "ON",         "TO",          "FROM",
      "WHERE",      "USING",     "INTO",       "ADD",         "DROP",
      "ALTER",      "MODIFY",    "CHANGE",     "RENAME",      "REPLACE",
      "ENABLE",     "DISABLE",   "SYNC",       "SETTINGS"};
  return std::find(kStarters.begin(), kStarters.end(), upper) != kStarters.end();
}

bool isKeyValueGroupKeyword(std::string_view upper) {
  return upper == "WITH" || upper == "SET" || upper == "OPTIONS" ||
         upper == "PROPERTIES" || upper == "TBLPROPERTIES" ||
         upper == "SERDEPROPERTIES" || upper == "SETTINGS" ||
         upper == "STAGE_COPY_OPTIONS";
}

bool isAlterSubActionStarter(std::string_view upper) {
  return upper == "ADD" || upper == "DROP" || upper == "RENAME" ||
         upper == "MODIFY" || upper == "ALTER" || upper == "CHANGE" ||
         upper == "REPLACE" || upper == "SET" || upper == "UNSET" ||
         upper == "RESET" || upper == "DETACH" || upper == "ATTACH" ||
         upper == "MOVE" || upper == "FREEZE" || upper == "FETCH" ||
         upper == "CLEAR" || upper == "UPDATE" || upper == "DELETE" ||
         upper == "SPLIT" || upper == "MERGE" || upper == "EXCHANGE" ||
         upper == "TRUNCATE" || upper == "CLUSTERED" || upper == "NOT" ||
         upper == "ARCHIVE" || upper == "UNARCHIVE" || upper == "COMPACT" ||
         upper == "CONCATENATE" || upper == "TOUCH" || upper == "RECOVER" ||
         upper == "EXECUTE" || upper == "WRITE" || upper == "CREATE" ||
         upper == "COMMENT" || upper == "ENABLE" || upper == "DISABLE";
}

void appendTokenText(std::string &out, const Token &tok, std::string_view prevValue) {
  const std::string text = DialectAstParser::tokenText(tok);
  if (out.empty()) {
    out = text;
    return;
  }
  const bool noSpaceBefore = text == "." || text == "," || text == ")" ||
                             text == ";" || text == "::" || text == ":" ||
                             text == "]";
  const bool noSpaceAfter = prevValue == "." || prevValue == "(" ||
                            prevValue == "::" || prevValue == "[";
  if (!noSpaceBefore && !noSpaceAfter) out.push_back(' ');
  out += text;
}

std::string wordUpper(const Token &tok) {
  return tok.kind == TokenKind::End ? std::string{} : asciiUpper(tok.value);
}

bool isObjectNameStopKeyword(std::string_view u) {
  return u == "AS" || u == "WITH" || u == "SET" || u == "ON" || u == "TO" ||
         u == "FROM" || u == "FOR" || u == "USING" || u == "COMMENT" ||
         u == "OPTIONS" || u == "TBLPROPERTIES" || u == "PROPERTIES" ||
         u == "IF" || u == "OR" || u == "IS" || u == "IN" || u == "BY" ||
         u == "WHERE" || u == "VALUES" || u == "SELECT" || u == "DEFAULT" ||
         u == "SQL" || u == "DEFINER" || u == "AUTHID" || u == "CLUSTER" ||
         u == "NO" || u == "SYNC" || u == "OF" || u == "RETURNS" ||
         u == "RETURN" || u == "LANGUAGE" || u == "ENABLE" || u == "DISABLE" ||
         u == "ADD" || u == "DROP" || u == "ALTER" || u == "MODIFY" ||
         u == "RENAME" || u == "CHANGE" || u == "REPLACE" || u == "UNSET" ||
         u == "RESET" || u == "PARTITION" || u == "START" || u == "STOP" ||
         u == "RESUME" || u == "SUSPEND" || u == "SCHEMA" || u == "SCOPE" ||
         u == "AUTHORIZATION" || u == "OWNER" || u == "ENGINE" || u == "BODY" ||
         u == "BEGIN" || u == "END";
}

} // namespace

std::string_view dialectClauseKindName(DialectClauseKind kind) {
  switch (kind) {
  case DialectClauseKind::KeyValue: return "KEY_VALUE";
  case DialectClauseKind::OptionGroup: return "OPTION_GROUP";
  case DialectClauseKind::SubAction: return "SUB_ACTION";
  case DialectClauseKind::KeywordClause: return "KEYWORD_CLAUSE";
  case DialectClauseKind::ColumnList: return "COLUMN_LIST";
  case DialectClauseKind::PartitionSpec: return "PARTITION_SPEC";
  }
  return "KEYWORD_CLAUSE";
}

std::string_view dialectDdlVerbName(DialectDdlVerb verb) {
  switch (verb) {
  case DialectDdlVerb::Create: return "CREATE";
  case DialectDdlVerb::Alter: return "ALTER";
  case DialectDdlVerb::Drop: return "DROP";
  case DialectDdlVerb::Add: return "ADD";
  case DialectDdlVerb::Enable: return "ENABLE";
  case DialectDdlVerb::Disable: return "DISABLE";
  case DialectDdlVerb::Rename: return "RENAME";
  }
  return "CREATE";
}

std::string_view dialectObjectKindName(DialectObjectKind kind) {
  switch (kind) {
  case DialectObjectKind::Unknown: return "UNKNOWN";
  case DialectObjectKind::Table: return "TABLE";
  case DialectObjectKind::View: return "VIEW";
  case DialectObjectKind::MaterializedView: return "MATERIALIZED_VIEW";
  case DialectObjectKind::Index: return "INDEX";
  case DialectObjectKind::Schema: return "SCHEMA";
  case DialectObjectKind::Database: return "DATABASE";
  case DialectObjectKind::Catalog: return "CATALOG";
  case DialectObjectKind::Dictionary: return "DICTIONARY";
  case DialectObjectKind::ExternalTable: return "EXTERNAL_TABLE";
  case DialectObjectKind::EventTable: return "EVENT_TABLE";
  case DialectObjectKind::IcebergTable: return "ICEBERG_TABLE";
  case DialectObjectKind::HybridTable: return "HYBRID_TABLE";
  case DialectObjectKind::BlockchainTable: return "BLOCKCHAIN_TABLE";
  case DialectObjectKind::ImmutableTable: return "IMMUTABLE_TABLE";
  case DialectObjectKind::GraphNodeTable: return "GRAPH_NODE_TABLE";
  case DialectObjectKind::GraphEdgeTable: return "GRAPH_EDGE_TABLE";
  case DialectObjectKind::XmlIndex: return "XML_INDEX";
  case DialectObjectKind::SpatialIndex: return "SPATIAL_INDEX";
  case DialectObjectKind::VectorIndex: return "VECTOR_INDEX";
  case DialectObjectKind::JsonIndex: return "JSON_INDEX";
  case DialectObjectKind::ColumnstoreIndex: return "COLUMNSTORE_INDEX";
  case DialectObjectKind::FulltextIndex: return "FULLTEXT_INDEX";
  case DialectObjectKind::Warehouse: return "WAREHOUSE";
  case DialectObjectKind::InteractiveWarehouse: return "INTERACTIVE_WAREHOUSE";
  case DialectObjectKind::Stage: return "STAGE";
  case DialectObjectKind::Pipe: return "PIPE";
  case DialectObjectKind::Stream: return "STREAM";
  case DialectObjectKind::Task: return "TASK";
  case DialectObjectKind::Service: return "SERVICE";
  case DialectObjectKind::JobService: return "JOB_SERVICE";
  case DialectObjectKind::Integration: return "INTEGRATION";
  case DialectObjectKind::StorageIntegration: return "STORAGE_INTEGRATION";
  case DialectObjectKind::SecurityIntegration: return "SECURITY_INTEGRATION";
  case DialectObjectKind::ApiIntegration: return "API_INTEGRATION";
  case DialectObjectKind::NotificationIntegration: return "NOTIFICATION_INTEGRATION";
  case DialectObjectKind::Tag: return "TAG";
  case DialectObjectKind::Secret: return "SECRET";
  case DialectObjectKind::Alert: return "ALERT";
  case DialectObjectKind::Share: return "SHARE";
  case DialectObjectKind::Streamlit: return "STREAMLIT";
  case DialectObjectKind::Notebook: return "NOTEBOOK";
  case DialectObjectKind::Dataset: return "DATASET";
  case DialectObjectKind::Model: return "MODEL";
  case DialectObjectKind::Snapshot: return "SNAPSHOT";
  case DialectObjectKind::FileFormat: return "FILE_FORMAT";
  case DialectObjectKind::ResourceMonitor: return "RESOURCE_MONITOR";
  case DialectObjectKind::ComputePool: return "COMPUTE_POOL";
  case DialectObjectKind::ImageRepository: return "IMAGE_REPOSITORY";
  case DialectObjectKind::GitRepository: return "GIT_REPOSITORY";
  case DialectObjectKind::NetworkPolicy: return "NETWORK_POLICY";
  case DialectObjectKind::NetworkRule: return "NETWORK_RULE";
  case DialectObjectKind::MaskingPolicy: return "MASKING_POLICY";
  case DialectObjectKind::SessionPolicy: return "SESSION_POLICY";
  case DialectObjectKind::PasswordPolicy: return "PASSWORD_POLICY";
  case DialectObjectKind::AuthenticationPolicy: return "AUTHENTICATION_POLICY";
  case DialectObjectKind::AggregationPolicy: return "AGGREGATION_POLICY";
  case DialectObjectKind::ProjectionPolicy: return "PROJECTION_POLICY";
  case DialectObjectKind::PackagesPolicy: return "PACKAGES_POLICY";
  case DialectObjectKind::RowAccessPolicy: return "ROW_ACCESS_POLICY";
  case DialectObjectKind::Certificate: return "CERTIFICATE";
  case DialectObjectKind::Credential: return "CREDENTIAL";
  case DialectObjectKind::DatabaseScopedCredential: return "DATABASE_SCOPED_CREDENTIAL";
  case DialectObjectKind::Login: return "LOGIN";
  case DialectObjectKind::User: return "USER";
  case DialectObjectKind::Role: return "ROLE";
  case DialectObjectKind::ServerRole: return "SERVER_ROLE";
  case DialectObjectKind::ApplicationRole: return "APPLICATION_ROLE";
  case DialectObjectKind::Audit: return "AUDIT";
  case DialectObjectKind::ServerAudit: return "SERVER_AUDIT";
  case DialectObjectKind::DatabaseAudit: return "DATABASE_AUDIT";
  case DialectObjectKind::Queue: return "QUEUE";
  case DialectObjectKind::Contract: return "CONTRACT";
  case DialectObjectKind::Route: return "ROUTE";
  case DialectObjectKind::Endpoint: return "ENDPOINT";
  case DialectObjectKind::Assembly: return "ASSEMBLY";
  case DialectObjectKind::Aggregate: return "AGGREGATE";
  case DialectObjectKind::Default: return "DEFAULT";
  case DialectObjectKind::Rule: return "RULE";
  case DialectObjectKind::Synonym: return "SYNONYM";
  case DialectObjectKind::Federation: return "FEDERATION";
  case DialectObjectKind::MessageType: return "MESSAGE_TYPE";
  case DialectObjectKind::SymmetricKey: return "SYMMETRIC_KEY";
  case DialectObjectKind::AsymmetricKey: return "ASYMMETRIC_KEY";
  case DialectObjectKind::MasterKey: return "MASTER_KEY";
  case DialectObjectKind::DatabaseEncryptionKey: return "DATABASE_ENCRYPTION_KEY";
  case DialectObjectKind::ColumnMasterKey: return "COLUMN_MASTER_KEY";
  case DialectObjectKind::ColumnEncryptionKey: return "COLUMN_ENCRYPTION_KEY";
  case DialectObjectKind::FulltextCatalog: return "FULLTEXT_CATALOG";
  case DialectObjectKind::FulltextStoplist: return "FULLTEXT_STOPLIST";
  case DialectObjectKind::ResourcePool: return "RESOURCE_POOL";
  case DialectObjectKind::ResourceGovernor: return "RESOURCE_GOVERNOR";
  case DialectObjectKind::WorkloadGroup: return "WORKLOAD_GROUP";
  case DialectObjectKind::AppWorkloadGroup: return "APP_WORKLOAD_GROUP";
  case DialectObjectKind::EventSession: return "EVENT_SESSION";
  case DialectObjectKind::BrokerPriority: return "BROKER_PRIORITY";
  case DialectObjectKind::SecurityPolicy: return "SECURITY_POLICY";
  case DialectObjectKind::SensitivityClassification: return "SENSITIVITY_CLASSIFICATION";
  case DialectObjectKind::AvailabilityGroup: return "AVAILABILITY_GROUP";
  case DialectObjectKind::CryptographicProvider: return "CRYPTOGRAPHIC_PROVIDER";
  case DialectObjectKind::XmlSchemaCollection: return "XML_SCHEMA_COLLECTION";
  case DialectObjectKind::SearchPropertyList: return "SEARCH_PROPERTY_LIST";
  case DialectObjectKind::RemoteServiceBinding: return "REMOTE_SERVICE_BINDING";
  case DialectObjectKind::ExternalDataSource: return "EXTERNAL_DATA_SOURCE";
  case DialectObjectKind::ExternalFileFormat: return "EXTERNAL_FILE_FORMAT";
  case DialectObjectKind::ExternalLibrary: return "EXTERNAL_LIBRARY";
  case DialectObjectKind::ExternalLanguage: return "EXTERNAL_LANGUAGE";
  case DialectObjectKind::ExternalModel: return "EXTERNAL_MODEL";
  case DialectObjectKind::ExternalResource: return "EXTERNAL_RESOURCE";
  case DialectObjectKind::LogfileGroup: return "LOGFILE_GROUP";
  case DialectObjectKind::ResourceGroup: return "RESOURCE_GROUP";
  case DialectObjectKind::SpatialReferenceSystem: return "SPATIAL_REFERENCE_SYSTEM";
  case DialectObjectKind::Server: return "SERVER";
  case DialectObjectKind::Event: return "EVENT";
  case DialectObjectKind::Procedure: return "PROCEDURE";
  case DialectObjectKind::Function: return "FUNCTION";
  case DialectObjectKind::Type: return "TYPE";
  case DialectObjectKind::Directory: return "DIRECTORY";
  case DialectObjectKind::Profile: return "PROFILE";
  case DialectObjectKind::Context: return "CONTEXT";
  case DialectObjectKind::Cluster: return "CLUSTER";
  case DialectObjectKind::Dimension: return "DIMENSION";
  case DialectObjectKind::IndexType: return "INDEXTYPE";
  case DialectObjectKind::Operator: return "OPERATOR";
  case DialectObjectKind::Outline: return "OUTLINE";
  case DialectObjectKind::Spfile: return "SPFILE";
  case DialectObjectKind::Pfile: return "PFILE";
  case DialectObjectKind::TablespaceSet: return "TABLESPACE_SET";
  case DialectObjectKind::RollbackSegment: return "ROLLBACK_SEGMENT";
  case DialectObjectKind::AuditPolicy: return "AUDIT_POLICY";
  case DialectObjectKind::FlashbackArchive: return "FLASHBACK_ARCHIVE";
  case DialectObjectKind::RestorePoint: return "RESTORE_POINT";
  case DialectObjectKind::Tablespace: return "TABLESPACE";
  case DialectObjectKind::Collation: return "COLLATION";
  case DialectObjectKind::Conversion: return "CONVERSION";
  case DialectObjectKind::Domain: return "DOMAIN";
  case DialectObjectKind::Cast: return "CAST";
  case DialectObjectKind::Transform: return "TRANSFORM";
  case DialectObjectKind::Language: return "LANGUAGE";
  case DialectObjectKind::DefaultPrivileges: return "DEFAULT_PRIVILEGES";
  case DialectObjectKind::LargeObject: return "LARGE_OBJECT";
  case DialectObjectKind::AccessMethod: return "ACCESS_METHOD";
  case DialectObjectKind::DataSource: return "DATA_SOURCE";
  case DialectObjectKind::Node: return "NODE";
  case DialectObjectKind::NodeGroup: return "NODE_GROUP";
  case DialectObjectKind::TextSearchConfiguration: return "TEXT_SEARCH_CONFIGURATION";
  case DialectObjectKind::TextSearchDictionary: return "TEXT_SEARCH_DICTIONARY";
  case DialectObjectKind::TextSearchParser: return "TEXT_SEARCH_PARSER";
  case DialectObjectKind::TextSearchTemplate: return "TEXT_SEARCH_TEMPLATE";
  case DialectObjectKind::ClientMasterKey: return "CLIENT_MASTER_KEY";
  case DialectObjectKind::Connector: return "CONNECTOR";
  case DialectObjectKind::ScheduledQuery: return "SCHEDULED_QUERY";
  case DialectObjectKind::Variable: return "VARIABLE";
  case DialectObjectKind::Macro: return "MACRO";
  }
  return "UNKNOWN";
}

std::string_view dialectPrivilegeActionName(DialectPrivilegeAction action) {
  switch (action) {
  case DialectPrivilegeAction::Grant: return "GRANT";
  case DialectPrivilegeAction::Revoke: return "REVOKE";
  case DialectPrivilegeAction::Deny: return "DENY";
  }
  return "GRANT";
}

std::string_view dialectMaintenanceCommandName(DialectMaintenanceCommand cmd) {
  switch (cmd) {
  case DialectMaintenanceCommand::Analyze: return "ANALYZE";
  case DialectMaintenanceCommand::Optimize: return "OPTIMIZE";
  case DialectMaintenanceCommand::Flush: return "FLUSH";
  case DialectMaintenanceCommand::CheckTable: return "CHECK_TABLE";
  case DialectMaintenanceCommand::RepairTable: return "REPAIR_TABLE";
  case DialectMaintenanceCommand::Kill: return "KILL";
  case DialectMaintenanceCommand::Checkpoint: return "CHECKPOINT";
  case DialectMaintenanceCommand::FlashbackTable: return "FLASHBACK_TABLE";
  case DialectMaintenanceCommand::FlashbackDatabase: return "FLASHBACK_DATABASE";
  case DialectMaintenanceCommand::TruncateTable: return "TRUNCATE_TABLE";
  case DialectMaintenanceCommand::TruncateTables: return "TRUNCATE_TABLES";
  case DialectMaintenanceCommand::TruncateDatabase: return "TRUNCATE_DATABASE";
  }
  return "ANALYZE";
}

std::string_view dialectSessionCommandName(DialectSessionCommand cmd) {
  switch (cmd) {
  case DialectSessionCommand::Set: return "SET";
  case DialectSessionCommand::SetRole: return "SET_ROLE";
  case DialectSessionCommand::Use: return "USE";
  case DialectSessionCommand::Attach: return "ATTACH";
  case DialectSessionCommand::Detach: return "DETACH";
  case DialectSessionCommand::Install: return "INSTALL";
  case DialectSessionCommand::Load: return "LOAD";
  case DialectSessionCommand::Pragma: return "PRAGMA";
  case DialectSessionCommand::Call: return "CALL";
  }
  return "SET";
}

std::string_view dialectDataTransferKindName(DialectDataTransferKind kind) {
  switch (kind) {
  case DialectDataTransferKind::SnowflakeCopyInto: return "SNOWFLAKE_COPY_INTO";
  case DialectDataTransferKind::DuckDbCopy: return "DUCKDB_COPY";
  case DialectDataTransferKind::HiveLoadData: return "HIVE_LOAD_DATA";
  }
  return "DUCKDB_COPY";
}

std::string_view dialectDmlKindName(DialectDmlKind kind) {
  switch (kind) {
  case DialectDmlKind::InsertByName: return "INSERT_BY_NAME";
  case DialectDmlKind::InsertOverwrite: return "INSERT_OVERWRITE";
  case DialectDmlKind::InsertPartition: return "INSERT_PARTITION";
  case DialectDmlKind::UpdateRemoteSource: return "UPDATE_REMOTE_SOURCE";
  case DialectDmlKind::DeleteOnCluster: return "DELETE_ON_CLUSTER";
  case DialectDmlKind::CqlBatch: return "CQL_BATCH";
  }
  return "INSERT_OVERWRITE";
}

std::string_view dialectRoutineKindName(DialectRoutineKind kind) {
  switch (kind) {
  case DialectRoutineKind::AnonymousBlock: return "ANONYMOUS_BLOCK";
  case DialectRoutineKind::Function: return "FUNCTION";
  case DialectRoutineKind::Procedure: return "PROCEDURE";
  case DialectRoutineKind::Trigger: return "TRIGGER";
  case DialectRoutineKind::PackageSpec: return "PACKAGE_SPEC";
  case DialectRoutineKind::PackageBody: return "PACKAGE_BODY";
  }
  return "ANONYMOUS_BLOCK";
}

std::string_view dialectRoutineActionName(DialectRoutineAction action) {
  switch (action) {
  case DialectRoutineAction::Execute: return "EXECUTE";
  case DialectRoutineAction::Create: return "CREATE";
  case DialectRoutineAction::Drop: return "DROP";
  }
  return "EXECUTE";
}

std::string DialectAstParser::tokenText(const Token &tok) {
  if (tok.kind == TokenKind::String) {
    return "'" + tok.value + "'";
  }
  return tok.value;
}

DialectObjectKind DialectAstParser::fromDdlObjectKind(ObjectKind kind) {
  switch (kind) {
  case ObjectKind::Table: return DialectObjectKind::Table;
  case ObjectKind::View: return DialectObjectKind::View;
  case ObjectKind::MaterializedView: return DialectObjectKind::MaterializedView;
  case ObjectKind::Index: return DialectObjectKind::Index;
  case ObjectKind::Schema: return DialectObjectKind::Schema;
  case ObjectKind::Database: return DialectObjectKind::Database;
  case ObjectKind::Function: return DialectObjectKind::Function;
  case ObjectKind::Procedure: return DialectObjectKind::Procedure;
  case ObjectKind::Type: return DialectObjectKind::Type;
  default: return DialectObjectKind::Unknown;
  }
}

DialectObjectKind DialectAstParser::classifyObjectWords(std::string_view w1,
                                                        std::string_view w2,
                                                        std::string_view w3,
                                                        std::size_t &consumed,
                                                        std::string &canonical) {
  auto set = [&](DialectObjectKind k, std::size_t n, std::string_view name) {
    consumed = n;
    canonical = std::string(name);
    return k;
  };
  // 3-word objects
  if (w1 == "TEXT" && w2 == "SEARCH") {
    if (w3 == "CONFIGURATION") return set(DialectObjectKind::TextSearchConfiguration, 3, "TEXT SEARCH CONFIGURATION");
    if (w3 == "DICTIONARY") return set(DialectObjectKind::TextSearchDictionary, 3, "TEXT SEARCH DICTIONARY");
    if (w3 == "PARSER") return set(DialectObjectKind::TextSearchParser, 3, "TEXT SEARCH PARSER");
    if (w3 == "TEMPLATE") return set(DialectObjectKind::TextSearchTemplate, 3, "TEXT SEARCH TEMPLATE");
  }
  if (w1 == "CLIENT" && w2 == "MASTER" && w3 == "KEY")
    return set(DialectObjectKind::ClientMasterKey, 3, "CLIENT MASTER KEY");
  if (w1 == "COLUMN" && w2 == "MASTER" && w3 == "KEY")
    return set(DialectObjectKind::ColumnMasterKey, 3, "COLUMN MASTER KEY");
  if (w1 == "COLUMN" && w2 == "ENCRYPTION" && w3 == "KEY")
    return set(DialectObjectKind::ColumnEncryptionKey, 3, "COLUMN ENCRYPTION KEY");
  if (w1 == "DATABASE" && w2 == "ENCRYPTION" && w3 == "KEY")
    return set(DialectObjectKind::DatabaseEncryptionKey, 3, "DATABASE ENCRYPTION KEY");
  if (w1 == "DATABASE" && w2 == "SCOPED" && w3 == "CREDENTIAL")
    return set(DialectObjectKind::DatabaseScopedCredential, 3, "DATABASE SCOPED CREDENTIAL");
  if (w1 == "XML" && w2 == "SCHEMA" && w3 == "COLLECTION")
    return set(DialectObjectKind::XmlSchemaCollection, 3, "XML SCHEMA COLLECTION");
  if (w1 == "SEARCH" && w2 == "PROPERTY" && w3 == "LIST")
    return set(DialectObjectKind::SearchPropertyList, 3, "SEARCH PROPERTY LIST");
  if (w1 == "REMOTE" && w2 == "SERVICE" && w3 == "BINDING")
    return set(DialectObjectKind::RemoteServiceBinding, 3, "REMOTE SERVICE BINDING");
  if (w1 == "SPATIAL" && w2 == "REFERENCE" && w3 == "SYSTEM")
    return set(DialectObjectKind::SpatialReferenceSystem, 3, "SPATIAL REFERENCE SYSTEM");
  if (w1 == "ROW" && w2 == "ACCESS" && w3 == "POLICY")
    return set(DialectObjectKind::RowAccessPolicy, 3, "ROW ACCESS POLICY");
  if (w1 == "EXTERNAL" && w2 == "DATA" && w3 == "SOURCE")
    return set(DialectObjectKind::ExternalDataSource, 3, "EXTERNAL DATA SOURCE");
  if (w1 == "EXTERNAL" && w2 == "FILE" && w3 == "FORMAT")
    return set(DialectObjectKind::ExternalFileFormat, 3, "EXTERNAL FILE FORMAT");
  if (w1 == "EXTERNAL" && w2 == "RESOURCE" && w3 == "POOL")
    return set(DialectObjectKind::ExternalResource, 3, "EXTERNAL RESOURCE POOL");
  if (w1 == "SERVER" && w2 == "AUDIT" && w3 == "SPECIFICATION")
    return set(DialectObjectKind::ServerAudit, 3, "SERVER AUDIT SPECIFICATION");
  if (w1 == "DATABASE" && w2 == "AUDIT" && w3 == "SPECIFICATION")
    return set(DialectObjectKind::DatabaseAudit, 3, "DATABASE AUDIT SPECIFICATION");

  // 2-word objects
  if (w1 == "MATERIALIZED" && w2 == "VIEW") return set(DialectObjectKind::MaterializedView, 2, "MATERIALIZED VIEW");
  if (w1 == "EXTERNAL" && w2 == "TABLE") return set(DialectObjectKind::ExternalTable, 2, "EXTERNAL TABLE");
  if (w1 == "EXTERNAL" && w2 == "DATA") return set(DialectObjectKind::ExternalDataSource, 2, "EXTERNAL DATA");
  if (w1 == "EXTERNAL" && w2 == "FILE") return set(DialectObjectKind::ExternalFileFormat, 2, "EXTERNAL FILE");
  if (w1 == "EXTERNAL" && w2 == "LIBRARY") return set(DialectObjectKind::ExternalLibrary, 2, "EXTERNAL LIBRARY");
  if (w1 == "EXTERNAL" && w2 == "LANGUAGE") return set(DialectObjectKind::ExternalLanguage, 2, "EXTERNAL LANGUAGE");
  if (w1 == "EXTERNAL" && w2 == "MODEL") return set(DialectObjectKind::ExternalModel, 2, "EXTERNAL MODEL");
  if (w1 == "EXTERNAL" && w2 == "RESOURCE") return set(DialectObjectKind::ExternalResource, 2, "EXTERNAL RESOURCE");
  if (w1 == "EVENT" && w2 == "TABLE") return set(DialectObjectKind::EventTable, 2, "EVENT TABLE");
  if (w1 == "ICEBERG" && w2 == "TABLE") return set(DialectObjectKind::IcebergTable, 2, "ICEBERG TABLE");
  if (w1 == "HYBRID" && w2 == "TABLE") return set(DialectObjectKind::HybridTable, 2, "HYBRID TABLE");
  if (w1 == "BLOCKCHAIN" && w2 == "TABLE") return set(DialectObjectKind::BlockchainTable, 2, "BLOCKCHAIN TABLE");
  if (w1 == "IMMUTABLE" && w2 == "TABLE") return set(DialectObjectKind::ImmutableTable, 2, "IMMUTABLE TABLE");
  if (w1 == "INTERACTIVE" && w2 == "WAREHOUSE") return set(DialectObjectKind::InteractiveWarehouse, 2, "INTERACTIVE WAREHOUSE");
  if (w1 == "FILE" && w2 == "FORMAT") return set(DialectObjectKind::FileFormat, 2, "FILE FORMAT");
  if (w1 == "RESOURCE" && w2 == "MONITOR") return set(DialectObjectKind::ResourceMonitor, 2, "RESOURCE MONITOR");
  if (w1 == "RESOURCE" && w2 == "GROUP") return set(DialectObjectKind::ResourceGroup, 2, "RESOURCE GROUP");
  if (w1 == "RESOURCE" && w2 == "POOL") return set(DialectObjectKind::ResourcePool, 2, "RESOURCE POOL");
  if (w1 == "RESOURCE" && w2 == "GOVERNOR") return set(DialectObjectKind::ResourceGovernor, 2, "RESOURCE GOVERNOR");
  if (w1 == "LOGFILE" && w2 == "GROUP") return set(DialectObjectKind::LogfileGroup, 2, "LOGFILE GROUP");
  if (w1 == "JOB" && w2 == "SERVICE") return set(DialectObjectKind::JobService, 2, "JOB SERVICE");
  if (w1 == "COMPUTE" && w2 == "POOL") return set(DialectObjectKind::ComputePool, 2, "COMPUTE POOL");
  if (w1 == "IMAGE" && w2 == "REPOSITORY") return set(DialectObjectKind::ImageRepository, 2, "IMAGE REPOSITORY");
  if (w1 == "GIT" && w2 == "REPOSITORY") return set(DialectObjectKind::GitRepository, 2, "GIT REPOSITORY");
  if (w1 == "STORAGE" && w2 == "INTEGRATION") return set(DialectObjectKind::StorageIntegration, 2, "STORAGE INTEGRATION");
  if (w1 == "SECURITY" && w2 == "INTEGRATION") return set(DialectObjectKind::SecurityIntegration, 2, "SECURITY INTEGRATION");
  if (w1 == "API" && w2 == "INTEGRATION") return set(DialectObjectKind::ApiIntegration, 2, "API INTEGRATION");
  if (w1 == "NOTIFICATION" && w2 == "INTEGRATION") return set(DialectObjectKind::NotificationIntegration, 2, "NOTIFICATION INTEGRATION");
  if (w1 == "NETWORK" && w2 == "POLICY") return set(DialectObjectKind::NetworkPolicy, 2, "NETWORK POLICY");
  if (w1 == "NETWORK" && w2 == "RULE") return set(DialectObjectKind::NetworkRule, 2, "NETWORK RULE");
  if (w1 == "MASKING" && w2 == "POLICY") return set(DialectObjectKind::MaskingPolicy, 2, "MASKING POLICY");
  if (w1 == "SESSION" && w2 == "POLICY") return set(DialectObjectKind::SessionPolicy, 2, "SESSION POLICY");
  if (w1 == "PASSWORD" && w2 == "POLICY") return set(DialectObjectKind::PasswordPolicy, 2, "PASSWORD POLICY");
  if (w1 == "AUTHENTICATION" && w2 == "POLICY") return set(DialectObjectKind::AuthenticationPolicy, 2, "AUTHENTICATION POLICY");
  if (w1 == "AGGREGATION" && w2 == "POLICY") return set(DialectObjectKind::AggregationPolicy, 2, "AGGREGATION POLICY");
  if (w1 == "PROJECTION" && w2 == "POLICY") return set(DialectObjectKind::ProjectionPolicy, 2, "PROJECTION POLICY");
  if (w1 == "PACKAGES" && w2 == "POLICY") return set(DialectObjectKind::PackagesPolicy, 2, "PACKAGES POLICY");
  if (w1 == "ROW" && w2 == "ACCESS") return set(DialectObjectKind::RowAccessPolicy, 2, "ROW ACCESS");
  if (w1 == "SYMMETRIC" && w2 == "KEY") return set(DialectObjectKind::SymmetricKey, 2, "SYMMETRIC KEY");
  if (w1 == "ASYMMETRIC" && w2 == "KEY") return set(DialectObjectKind::AsymmetricKey, 2, "ASYMMETRIC KEY");
  if (w1 == "MASTER" && w2 == "KEY") return set(DialectObjectKind::MasterKey, 2, "MASTER KEY");
  if (w1 == "SERVER" && w2 == "ROLE") return set(DialectObjectKind::ServerRole, 2, "SERVER ROLE");
  if (w1 == "APPLICATION" && w2 == "ROLE") return set(DialectObjectKind::ApplicationRole, 2, "APPLICATION ROLE");
  if (w1 == "SERVER" && w2 == "AUDIT") return set(DialectObjectKind::ServerAudit, 2, "SERVER AUDIT");
  if (w1 == "DATABASE" && w2 == "AUDIT") return set(DialectObjectKind::DatabaseAudit, 2, "DATABASE AUDIT");
  if (w1 == "FULLTEXT" && w2 == "CATALOG") return set(DialectObjectKind::FulltextCatalog, 2, "FULLTEXT CATALOG");
  if (w1 == "FULLTEXT" && w2 == "INDEX") return set(DialectObjectKind::FulltextIndex, 2, "FULLTEXT INDEX");
  if (w1 == "FULLTEXT" && w2 == "STOPLIST") return set(DialectObjectKind::FulltextStoplist, 2, "FULLTEXT STOPLIST");
  if (w1 == "WORKLOAD" && w2 == "GROUP") return set(DialectObjectKind::WorkloadGroup, 2, "WORKLOAD GROUP");
  if (w1 == "APP" && w2 == "WORKLOAD") return set(DialectObjectKind::AppWorkloadGroup, 2, "APP WORKLOAD");
  if (w1 == "EVENT" && w2 == "SESSION") return set(DialectObjectKind::EventSession, 2, "EVENT SESSION");
  if (w1 == "BROKER" && w2 == "PRIORITY") return set(DialectObjectKind::BrokerPriority, 2, "BROKER PRIORITY");
  if (w1 == "SECURITY" && w2 == "POLICY") return set(DialectObjectKind::SecurityPolicy, 2, "SECURITY POLICY");
  if (w1 == "SENSITIVITY" && w2 == "CLASSIFICATION") return set(DialectObjectKind::SensitivityClassification, 2, "SENSITIVITY CLASSIFICATION");
  if (w1 == "AVAILABILITY" && w2 == "GROUP") return set(DialectObjectKind::AvailabilityGroup, 2, "AVAILABILITY GROUP");
  if (w1 == "CRYPTOGRAPHIC" && w2 == "PROVIDER") return set(DialectObjectKind::CryptographicProvider, 2, "CRYPTOGRAPHIC PROVIDER");
  if (w1 == "SPATIAL" && w2 == "INDEX") return set(DialectObjectKind::SpatialIndex, 2, "SPATIAL INDEX");
  if (w1 == "XML" && w2 == "INDEX") return set(DialectObjectKind::XmlIndex, 2, "XML INDEX");
  if (w1 == "VECTOR" && w2 == "INDEX") return set(DialectObjectKind::VectorIndex, 2, "VECTOR INDEX");
  if (w1 == "JSON" && w2 == "INDEX") return set(DialectObjectKind::JsonIndex, 2, "JSON INDEX");
  if (w1 == "COLUMNSTORE" && w2 == "INDEX") return set(DialectObjectKind::ColumnstoreIndex, 2, "COLUMNSTORE INDEX");
  if (w1 == "MESSAGE" && w2 == "TYPE") return set(DialectObjectKind::MessageType, 2, "MESSAGE TYPE");
  if (w1 == "TABLESPACE" && w2 == "SET") return set(DialectObjectKind::TablespaceSet, 2, "TABLESPACE SET");
  if (w1 == "ROLLBACK" && w2 == "SEGMENT") return set(DialectObjectKind::RollbackSegment, 2, "ROLLBACK SEGMENT");
  if (w1 == "AUDIT" && w2 == "POLICY") return set(DialectObjectKind::AuditPolicy, 2, "AUDIT POLICY");
  if (w1 == "FLASHBACK" && w2 == "ARCHIVE") return set(DialectObjectKind::FlashbackArchive, 2, "FLASHBACK ARCHIVE");
  if (w1 == "RESTORE" && w2 == "POINT") return set(DialectObjectKind::RestorePoint, 2, "RESTORE POINT");
  if (w1 == "DEFAULT" && w2 == "PRIVILEGES") return set(DialectObjectKind::DefaultPrivileges, 2, "DEFAULT PRIVILEGES");
  if (w1 == "LARGE" && w2 == "OBJECT") return set(DialectObjectKind::LargeObject, 2, "LARGE OBJECT");
  if (w1 == "ACCESS" && w2 == "METHOD") return set(DialectObjectKind::AccessMethod, 2, "ACCESS METHOD");
  if (w1 == "DATA" && w2 == "SOURCE") return set(DialectObjectKind::DataSource, 2, "DATA SOURCE");
  if (w1 == "NODE" && w2 == "GROUP") return set(DialectObjectKind::NodeGroup, 2, "NODE GROUP");
  if (w1 == "SCHEDULED" && w2 == "QUERY") return set(DialectObjectKind::ScheduledQuery, 2, "SCHEDULED QUERY");

  // 1-word objects
  if (w1 == "TABLE") return set(DialectObjectKind::Table, 1, "TABLE");
  if (w1 == "VIEW") return set(DialectObjectKind::View, 1, "VIEW");
  if (w1 == "INDEX") return set(DialectObjectKind::Index, 1, "INDEX");
  if (w1 == "SCHEMA") return set(DialectObjectKind::Schema, 1, "SCHEMA");
  if (w1 == "DATABASE") return set(DialectObjectKind::Database, 1, "DATABASE");
  if (w1 == "CATALOG") return set(DialectObjectKind::Catalog, 1, "CATALOG");
  if (w1 == "DICTIONARY") return set(DialectObjectKind::Dictionary, 1, "DICTIONARY");
  if (w1 == "WAREHOUSE") return set(DialectObjectKind::Warehouse, 1, "WAREHOUSE");
  if (w1 == "STAGE") return set(DialectObjectKind::Stage, 1, "STAGE");
  if (w1 == "PIPE") return set(DialectObjectKind::Pipe, 1, "PIPE");
  if (w1 == "STREAM") return set(DialectObjectKind::Stream, 1, "STREAM");
  if (w1 == "TASK") return set(DialectObjectKind::Task, 1, "TASK");
  if (w1 == "SERVICE") return set(DialectObjectKind::Service, 1, "SERVICE");
  if (w1 == "INTEGRATION") return set(DialectObjectKind::Integration, 1, "INTEGRATION");
  if (w1 == "TAG") return set(DialectObjectKind::Tag, 1, "TAG");
  if (w1 == "SECRET") return set(DialectObjectKind::Secret, 1, "SECRET");
  if (w1 == "ALERT") return set(DialectObjectKind::Alert, 1, "ALERT");
  if (w1 == "SHARE") return set(DialectObjectKind::Share, 1, "SHARE");
  if (w1 == "STREAMLIT") return set(DialectObjectKind::Streamlit, 1, "STREAMLIT");
  if (w1 == "NOTEBOOK") return set(DialectObjectKind::Notebook, 1, "NOTEBOOK");
  if (w1 == "DATASET") return set(DialectObjectKind::Dataset, 1, "DATASET");
  if (w1 == "MODEL") return set(DialectObjectKind::Model, 1, "MODEL");
  if (w1 == "SNAPSHOT") return set(DialectObjectKind::Snapshot, 1, "SNAPSHOT");
  if (w1 == "CERTIFICATE") return set(DialectObjectKind::Certificate, 1, "CERTIFICATE");
  if (w1 == "CREDENTIAL") return set(DialectObjectKind::Credential, 1, "CREDENTIAL");
  if (w1 == "LOGIN") return set(DialectObjectKind::Login, 1, "LOGIN");
  if (w1 == "USER") return set(DialectObjectKind::User, 1, "USER");
  if (w1 == "ROLE") return set(DialectObjectKind::Role, 1, "ROLE");
  if (w1 == "AUDIT") return set(DialectObjectKind::Audit, 1, "AUDIT");
  if (w1 == "QUEUE") return set(DialectObjectKind::Queue, 1, "QUEUE");
  if (w1 == "CONTRACT") return set(DialectObjectKind::Contract, 1, "CONTRACT");
  if (w1 == "ROUTE") return set(DialectObjectKind::Route, 1, "ROUTE");
  if (w1 == "ENDPOINT") return set(DialectObjectKind::Endpoint, 1, "ENDPOINT");
  if (w1 == "ASSEMBLY") return set(DialectObjectKind::Assembly, 1, "ASSEMBLY");
  if (w1 == "AGGREGATE") return set(DialectObjectKind::Aggregate, 1, "AGGREGATE");
  if (w1 == "DEFAULT") return set(DialectObjectKind::Default, 1, "DEFAULT");
  if (w1 == "RULE") return set(DialectObjectKind::Rule, 1, "RULE");
  if (w1 == "SYNONYM") return set(DialectObjectKind::Synonym, 1, "SYNONYM");
  if (w1 == "FEDERATION") return set(DialectObjectKind::Federation, 1, "FEDERATION");
  if (w1 == "SERVER") return set(DialectObjectKind::Server, 1, "SERVER");
  if (w1 == "EVENT") return set(DialectObjectKind::Event, 1, "EVENT");
  if (w1 == "PROCEDURE") return set(DialectObjectKind::Procedure, 1, "PROCEDURE");
  if (w1 == "FUNCTION") return set(DialectObjectKind::Function, 1, "FUNCTION");
  if (w1 == "TYPE") return set(DialectObjectKind::Type, 1, "TYPE");
  if (w1 == "DIRECTORY") return set(DialectObjectKind::Directory, 1, "DIRECTORY");
  if (w1 == "PROFILE") return set(DialectObjectKind::Profile, 1, "PROFILE");
  if (w1 == "CONTEXT") return set(DialectObjectKind::Context, 1, "CONTEXT");
  if (w1 == "CLUSTER") return set(DialectObjectKind::Cluster, 1, "CLUSTER");
  if (w1 == "DIMENSION") return set(DialectObjectKind::Dimension, 1, "DIMENSION");
  if (w1 == "INDEXTYPE") return set(DialectObjectKind::IndexType, 1, "INDEXTYPE");
  if (w1 == "OPERATOR") return set(DialectObjectKind::Operator, 1, "OPERATOR");
  if (w1 == "OUTLINE") return set(DialectObjectKind::Outline, 1, "OUTLINE");
  if (w1 == "SPFILE") return set(DialectObjectKind::Spfile, 1, "SPFILE");
  if (w1 == "PFILE") return set(DialectObjectKind::Pfile, 1, "PFILE");
  if (w1 == "TABLESPACE") return set(DialectObjectKind::Tablespace, 1, "TABLESPACE");
  if (w1 == "COLLATION") return set(DialectObjectKind::Collation, 1, "COLLATION");
  if (w1 == "CONVERSION") return set(DialectObjectKind::Conversion, 1, "CONVERSION");
  if (w1 == "DOMAIN") return set(DialectObjectKind::Domain, 1, "DOMAIN");
  if (w1 == "CAST") return set(DialectObjectKind::Cast, 1, "CAST");
  if (w1 == "TRANSFORM") return set(DialectObjectKind::Transform, 1, "TRANSFORM");
  if (w1 == "LANGUAGE") return set(DialectObjectKind::Language, 1, "LANGUAGE");
  if (w1 == "NODE") return set(DialectObjectKind::Node, 1, "NODE");
  if (w1 == "CONNECTOR") return set(DialectObjectKind::Connector, 1, "CONNECTOR");
  if (w1 == "VARIABLE") return set(DialectObjectKind::Variable, 1, "VARIABLE");
  if (w1 == "MACRO") return set(DialectObjectKind::Macro, 1, "MACRO");
  if (w1 == "CLIENT_MASTER_KEY") return set(DialectObjectKind::ClientMasterKey, 1, "CLIENT_MASTER_KEY");
  if (w1 == "COLUMN_ENCRYPTION_KEY") return set(DialectObjectKind::ColumnEncryptionKey, 1, "COLUMN_ENCRYPTION_KEY");
  return set(DialectObjectKind::Unknown, 0, "");
}

QualifiedName DialectAstParser::parseQualifiedTarget(Parser &p) {
  QualifiedName result;
  auto first = p.current();
  if (first.kind == TokenKind::End || p.at(";") || p.at("(") || p.at(")")) return result;
  if (isWordLike(first) && isObjectNameStopKeyword(asciiUpper(first.value))) return result;
  if (!isWordLike(first) && first.kind != TokenKind::String &&
      first.value != "@" && first.value != "$") {
    return result;
  }
  while (p.current().kind != TokenKind::End) {
    const auto &cur = p.current();
    if (!isWordLike(cur) && cur.kind != TokenKind::String && cur.value != "@" && cur.value != "$") {
      break;
    }
    const auto tok = p.take();
    const bool quoted = tok.kind == TokenKind::Identifier &&
                        (!tok.value.empty() && (tok.value.front() == '"' || tok.value.front() == '`' || tok.value.front() == '['));
    result.push_back({tok.value, quoted, tok.range});
    if (p.eat("::")) {
      continue;
    }
    if (p.eat(".")) {
      // Handle SQL Server db..obj empty schema part.
      if (p.eat(".")) {
        result.push_back({"", false, p.previous().range});
      }
      continue;
    }
    break;
  }
  return result;
}

std::string DialectAstParser::collectParenText(Parser &p) {
  if (!p.eat("(")) return {};
  std::string out;
  std::string prev;
  int depth = 1;
  while (depth > 0 && p.current().kind != TokenKind::End) {
    if (p.at("(")) {
      ++depth;
    } else if (p.at(")")) {
      --depth;
      if (depth == 0) {
        p.take();
        break;
      }
    }
    auto tok = p.take();
    appendTokenText(out, tok, prev);
    prev = tok.value;
  }
  return out;
}

std::vector<std::pair<std::string, std::string>> DialectAstParser::parseOptionEntries(Parser &p) {
  std::vector<std::pair<std::string, std::string>> entries;
  if (!p.eat("(")) return entries;
  int depth = 1;
  std::string key;
  std::string val;
  std::string prev;
  bool seenEq = false;
  auto flush = [&]() {
    if (!key.empty()) {
      entries.emplace_back(std::move(key), std::move(val));
      key.clear();
      val.clear();
    }
    seenEq = false;
    prev.clear();
  };
  while (depth > 0 && p.current().kind != TokenKind::End) {
    if (p.at("(")) {
      ++depth;
      auto tok = p.take();
      appendTokenText(seenEq ? val : key, tok, prev);
      prev = tok.value;
      continue;
    }
    if (p.at(")")) {
      --depth;
      if (depth == 0) {
        p.take();
        flush();
        break;
      }
      auto tok = p.take();
      appendTokenText(seenEq ? val : key, tok, prev);
      prev = tok.value;
      continue;
    }
    if (depth == 1 && p.at(",")) {
      p.take();
      flush();
      continue;
    }
    if (depth == 1 && !seenEq && p.at("=")) {
      p.take();
      seenEq = true;
      prev.clear();
      continue;
    }
    auto tok = p.take();
    appendTokenText(seenEq ? val : key, tok, prev);
    prev = tok.value;
  }
  flush();
  return entries;
}

std::vector<DialectDdlClause> DialectAstParser::parseStructuredClauses(Parser &p) {
  std::vector<DialectDdlClause> clauses;
  while (p.current().kind != TokenKind::End && !p.at(";")) {
    const auto start = p.current().range.begin;
    const auto upper = wordUpper(p.current());

    if (p.at("(")) {
      DialectDdlClause c;
      c.kind = DialectClauseKind::OptionGroup;
      c.origin.begin = start;
      c.value = collectParenText(p);
      c.origin.end = p.previous().range.end;
      clauses.push_back(std::move(c));
      continue;
    }

    if (upper == "PARTITION" && p.at("(", 1)) {
      DialectDdlClause c;
      c.kind = DialectClauseKind::PartitionSpec;
      c.keyword = "PARTITION";
      c.origin.begin = start;
      p.take();
      c.entries = parseOptionEntries(p);
      c.origin.end = p.previous().range.end;
      clauses.push_back(std::move(c));
      continue;
    }

    if (isKeyValueGroupKeyword(upper) && p.at("(", 1)) {
      DialectDdlClause c;
      c.kind = DialectClauseKind::KeyValue;
      c.keyword = upper;
      c.origin.begin = start;
      p.take();
      c.entries = parseOptionEntries(p);
      c.origin.end = p.previous().range.end;
      clauses.push_back(std::move(c));
      continue;
    }

    if (p.at(",")) {
      p.take();
      continue;
    }

    // Sub-action or keyword clause ending at next comma (top-level), next starter keyword, or ';'.
    DialectDdlClause c;
    c.origin.begin = start;
    if (isAlterSubActionStarter(upper)) {
      c.kind = DialectClauseKind::SubAction;
    } else if (isClauseStartKeyword(upper)) {
      c.kind = DialectClauseKind::KeywordClause;
    } else {
      c.kind = DialectClauseKind::KeywordClause;
    }
    c.keyword = isWordLike(p.current()) ? upper : tokenText(p.current());
    std::string prev;
    bool firstTok = true;
    int depth = 0;
    while (p.current().kind != TokenKind::End && !(depth == 0 && p.at(";"))) {
      if (depth == 0 && !firstTok) {
        if (p.at(",")) {
          break;
        }
        const auto curUpper = wordUpper(p.current());
        if (isWordLike(p.current()) &&
            (isKeyValueGroupKeyword(curUpper) ||
             (curUpper == "PARTITION" && p.at("(", 1)) ||
             isClauseStartKeyword(curUpper))) {
          break;
        }
      }
      if (p.at("(")) {
        if (depth == 0 && !firstTok && isKeyValueGroupKeyword(c.keyword)) {
          c.kind = DialectClauseKind::KeyValue;
          c.entries = parseOptionEntries(p);
          continue;
        }
        ++depth;
      } else if (p.at(")") && depth > 0) {
        --depth;
      }
      auto tok = p.take();
      c.tokens.push_back(tokenText(tok));
      appendTokenText(c.value, tok, prev);
      prev = tok.value;
      firstTok = false;
    }
    c.origin.end = p.previous().range.end;
    if (!c.keyword.empty() || !c.value.empty() || !c.entries.empty()) {
      clauses.push_back(std::move(c));
    }
  }
  return clauses;
}

bool DialectAstParser::tryMatchPrefixModifier(Parser &p, ModelDialectAdminDdl &ast) {
  if (p.at("OR") && p.at("REPLACE", 1)) {
    p.take(); p.take();
    ast.orReplace = true;
    return true;
  }
  if (p.at("OR") && p.at("ALTER", 1)) {
    p.take(); p.take();
    ast.orAlter = true;
    return true;
  }
  if (p.eat("EDITIONABLE")) { ast.editionable = true; return true; }
  if (p.eat("NONEDITIONABLE")) { ast.nonEditionable = true; return true; }
  if (p.eat("TRANSIENT")) { ast.transient = true; return true; }
  if (p.eat("TEMPORARY") || p.eat("TEMP")) { ast.temporary = true; return true; }
  if (p.eat("TRUSTED")) { ast.trusted = true; return true; }
  if (p.eat("PROCEDURAL")) { ast.procedural = true; return true; }
  if (p.eat("PUBLIC")) { ast.publicScope = true; return true; }
  if (p.eat("REMOTE")) { ast.remote = true; return true; }
  if (p.eat("GLOBAL")) { return true; }
  if (p.eat("PRIVATE")) { return true; }
  if (p.eat("DEFINER")) {
    p.eat("=");
    std::string def;
    if (p.current().kind != TokenKind::End && !p.at(";")) {
      def = tokenText(p.take());
      if (p.eat("@") && p.current().kind != TokenKind::End) {
        def.push_back('@');
        def += tokenText(p.take());
      }
    }
    ast.definer = std::move(def);
    return true;
  }
  if (p.at("SQL") && p.at("SECURITY", 1)) {
    p.take(); p.take();
    if (p.current().kind != TokenKind::End && !p.at(";")) {
      ast.sqlSecurity = wordUpper(p.take());
    }
    return true;
  }
  if (p.at("CLUSTERED") && p.at("COLUMNSTORE", 1) && p.at("INDEX", 2)) {
    ast.clustered = true;
    p.take();
    return true;
  }
  if (p.at("NONCLUSTERED") && p.at("COLUMNSTORE", 1) && p.at("INDEX", 2)) {
    ast.nonClustered = true;
    p.take();
    return true;
  }
  if (p.at("PRIMARY") && p.at("XML", 1) && p.at("INDEX", 2)) {
    ast.primary = true;
    p.take();
    return true;
  }
  if (p.at("EXTERNAL") &&
      !(p.at("TABLE", 1) || p.at("DATA", 1) || p.at("FILE", 1) ||
        p.at("LIBRARY", 1) || p.at("LANGUAGE", 1) || p.at("MODEL", 1) ||
        p.at("RESOURCE", 1))) {
    p.take();
    ast.external = true;
    return true;
  }
  return false;
}

ModelStatement DialectAstParser::parseAdminDdl(Parser &p) {
  ModelStatement stmt;
  stmt.kind = StatementKind::DialectAdminDdl;
  ModelDialectAdminDdl ast;
  ast.origin.begin = p.current().range.begin;

  if (p.eat("CREATE")) ast.verb = DialectDdlVerb::Create;
  else if (p.eat("ALTER")) ast.verb = DialectDdlVerb::Alter;
  else if (p.eat("DROP")) ast.verb = DialectDdlVerb::Drop;
  else if (p.eat("ADD")) ast.verb = DialectDdlVerb::Add;
  else if (p.eat("ENABLE")) ast.verb = DialectDdlVerb::Enable;
  else if (p.eat("DISABLE")) ast.verb = DialectDdlVerb::Disable;
  else if (p.eat("RENAME")) ast.verb = DialectDdlVerb::Rename;
  else if (p.current().kind != TokenKind::End) {
    p.take();
  }

  while (tryMatchPrefixModifier(p, ast)) {}

  const auto wAt = [&](std::size_t off) -> std::string {
    return (p.cursor_ + off < p.tokens_.size()) ? wordUpper(p.tokens_[p.cursor_ + off]) : std::string{};
  };
  std::size_t consumed = 0;
  std::string canonical;
  ast.objectKind = classifyObjectWords(wAt(0), wAt(1), wAt(2), consumed, canonical);
  ast.objectKeyword = std::move(canonical);
  for (std::size_t i = 0; i < consumed; ++i) p.take();

  if (ast.objectKind == DialectObjectKind::Unknown && isWordLike(p.current())) {
    ast.objectKeyword = wordUpper(p.take());
  }

  if (p.at("IF") && p.at("NOT", 1) && p.at("EXISTS", 2)) {
    p.take(); p.take(); p.take();
    ast.ifNotExists = true;
  } else if (p.at("IF") && p.at("EXISTS", 1)) {
    p.take(); p.take();
    ast.ifExists = true;
  }

  if (p.at("ON") && p.at("CLUSTER", 1)) {
    p.take(); p.take();
    ast.onCluster = p.canon(parseQualifiedTarget(p));
  }

  if (ast.objectKind != DialectObjectKind::DefaultPrivileges &&
      ast.objectKind != DialectObjectKind::SensitivityClassification) {
    const auto rawName = parseQualifiedTarget(p);
    if (!rawName.empty()) {
      ast.nameOrigin = {rawName.front().range.begin, rawName.back().range.end};
      ast.name = p.canon(rawName);
    }
  }

  if (ast.onCluster.empty() && p.at("ON") && p.at("CLUSTER", 1)) {
    p.take(); p.take();
    ast.onCluster = p.canon(parseQualifiedTarget(p));
  }

  if ((ast.objectKind == DialectObjectKind::Index ||
       ast.objectKind == DialectObjectKind::XmlIndex ||
       ast.objectKind == DialectObjectKind::SpatialIndex ||
       ast.objectKind == DialectObjectKind::VectorIndex ||
       ast.objectKind == DialectObjectKind::JsonIndex ||
       ast.objectKind == DialectObjectKind::ColumnstoreIndex ||
       ast.objectKind == DialectObjectKind::FulltextIndex) &&
      p.eat("ON")) {
    ast.targetTable = p.canon(parseQualifiedTarget(p));
  }

  ast.clauses = parseStructuredClauses(p);
  for (const auto &c : ast.clauses) {
    if (c.keyword == "AS") {
      if (c.tokens.size() >= 2 && asciiUpper(c.tokens[1]) == "NODE") {
        ast.objectKind = DialectObjectKind::GraphNodeTable;
      } else if (c.tokens.size() >= 2 && asciiUpper(c.tokens[1]) == "EDGE") {
        ast.objectKind = DialectObjectKind::GraphEdgeTable;
      }
    }
  }
  ast.origin.end = p.previous().range.end;
  stmt.origin = ast.origin;
  if (p.cstRecorder_ && stmt.origin.end > stmt.origin.begin) p.cstRecorder_->recordSpan(cst::SyntaxKind::DialectAdminDdlStatement, stmt.origin);
  stmt.setExt<ModelDialectAdminDdl>(std::move(ast));
  return stmt;
}

SchemaParseResult DialectAstParser::tryParseSchemaBackedDdl(
    const std::vector<Token> &tokens, std::size_t startIdx) {
  return parseDialectAstBySchema(tokens, startIdx);
}

void DialectAstParser::parseAlterDialectDdl(Parser &p, ModelStatement &s, const ModelDdl &d) {
  s.kind = StatementKind::DialectAdminDdl;
  s.ddl.reset();
  ModelDialectAdminDdl ast;
  ast.verb = DialectDdlVerb::Alter;
  ast.objectKind = fromDdlObjectKind(d.object);
  ast.objectKeyword = std::string(dialectObjectKindName(ast.objectKind));
  ast.ifExists = d.ifExists;
  ast.name = d.name;
  ast.nameOrigin = d.nameOrigin;
  ast.origin.begin = s.origin.begin ? s.origin.begin : p.current().range.begin;
  ast.clauses = parseStructuredClauses(p);
  ast.origin.end = p.previous().range.end;
  s.origin.end = ast.origin.end;
  s.setExt<ModelDialectAdminDdl>(std::move(ast));
}

} // namespace quesail::sql::compiler
