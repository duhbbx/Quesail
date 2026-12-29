#include "quesail/agent_access.hpp"
#include "quesail/app_lock.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/database_sql.hpp"
#include "agent_commands.hpp"
#include "agent_sample.hpp"
#include "agent_documents.hpp"
#include "agent_governance.hpp"
#include "agent_ssh.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/catalog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/local_store.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/object_management.hpp"
#include "quesail/pii_masking.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/source_design.hpp"
#include "quesail/ssh_session.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

static void initAgentResource() { Q_INIT_RESOURCE(quesail_agent); }

namespace quesail {
namespace {
constexpr auto policyKey = "agent-access-v1";
constexpr auto defaultGrantKey = "$default";
constexpr auto defaultDatabaseScopeKey = "$allDatabases";
constexpr auto defaultRequireWriteConfirmationKey = "$requireWriteConfirmation";
constexpr int maxMetadataRows = 100;
constexpr int maxQueryRows = 200;
constexpr int maxScope = 256;

AgentToolResult failure(const QString &code, const QString &message) {
    return {{}, code, message};
}

QString profileIdentity(const ConnectionProfile &profile) {
    QString scope = profile.database;
    if (profile.driver == DatabaseKind::SQLite)
        scope = QFileInfo(scope).canonicalFilePath();
    QJsonArray parts{metadataIdentity(profile), profile.database, scope,
                     profile.jdbcConnectionUrl, profile.jdbcDriverJar,
                     QJsonArray::fromStringList(profile.ssh.jumpIds),
                     profile.credentialContainer, profile.credentialVariable};
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(parts).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
}

class Deadline {
public:
    Deadline(const Cancellation &external, int seconds)
        : token(external ? external : std::make_shared<std::atomic_bool>(false)), worker_([this, seconds] {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!finished_.wait_for(lock, std::chrono::seconds(seconds), [this] { return done_; }))
            token->store(true);
    }) {}
    ~Deadline() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            done_ = true;
        }
        finished_.notify_one();
        worker_.join();
    }
    const Cancellation token;

private:
    std::mutex mutex_;
    std::condition_variable finished_;
    bool done_ = false;
    std::thread worker_;
};

bool isRelation(const QString &kind) {
    return kind == "table" || kind == "view" || kind == "materializedView" ||
           kind == "materialized_view" || kind == "foreignTable";
}

bool validText(const QJsonValue &value, int limit, bool optional = false) {
    return (optional && value.isUndefined()) ||
        (value.isString() && value.toString().size() <= limit &&
         (optional || !value.toString().trimmed().isEmpty()) &&
         !value.toString().contains(QChar::Null));
}

bool validLimit(const QJsonValue &value, int cap) {
    return value.isUndefined() ||
           (value.isDouble() && value.toInt(-1) >= 1 && value.toInt(-1) <= cap &&
            value.toInt() == value.toDouble());
}

QJsonValue cellValue(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue::Null;
    if (value.userType() == QMetaType::QByteArray)
        return QJsonObject{{"base64", QString::fromLatin1(value.toByteArray().toBase64())}};
    if (value.userType() == QMetaType::LongLong || value.userType() == QMetaType::ULongLong)
        return value.toString();  // Lossless across JSON clients, including JavaScript.
    if (value.userType() == QMetaType::Double && !std::isfinite(value.toDouble()))
        return value.toString();
    return QJsonValue::fromVariant(value);
}

bool isProtectedSqliteFile(const ConnectionProfile &profile, const QString &workspace) {
    if (profile.driver != DatabaseKind::SQLite)
        return false;
    const QFileInfo file(profile.database);
    if (!file.isFile() || !file.isAbsolute() || file.canonicalFilePath().isEmpty())
        return true;
    const auto canonical = file.canonicalFilePath();
    return canonical == QFileInfo(workspace).canonicalFilePath() ||
           (file.canonicalPath() == QFileInfo(workspace).canonicalPath() &&
            canonical == QFileInfo(file.dir().filePath(previousProductName().toLower() + ".sqlite")).canonicalFilePath());
}

QJsonObject textProperty(const QString &description, int maximum) {
    return {{"type", "string"}, {"description", description}, {"maxLength", maximum}};
}

QJsonObject integerProperty(int maximum, int fallback) {
    return {{"type", "integer"}, {"minimum", 1}, {"maximum", maximum}, {"default", fallback}};
}

QJsonObject toolDefinition(const QString &name, const QString &description,
                           const QJsonObject &properties, const QJsonArray &required) {
    return {{"name", name}, {"description", description},
            {"annotations", QJsonObject{{"readOnlyHint", true}, {"destructiveHint", false}, {"openWorldHint", true}}},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties},
                                       {"required", required}, {"additionalProperties", false}}}};
}

PiiMaskingConfig loadAgentPiiMaskingConfig(const QString &workspace) {
    const QFileInfo info(workspace);
    const QDir dataDir = info.isDir() ? QDir(workspace) : info.dir();
    const QString piiPath = dataDir.filePath(QStringLiteral("pii-masking.json"));
    PiiMaskingConfig config;
    if (!loadPiiMaskingConfig(piiPath, config)) {
        config = defaultPiiMaskingConfig();
        config.enabled = true;
    }
    return config;
}

void maskAgentResultJson(QJsonObject &data, const PiiMaskingConfig &masking) {
    if (!masking.enabled)
        return;
    const QJsonArray columns = data.value(QStringLiteral("columns")).toArray();
    const QJsonArray rows = data.value(QStringLiteral("rows")).toArray();
    if (columns.isEmpty() || rows.isEmpty())
        return;
    QVector<bool> columnMasked(columns.size(), false);
    QJsonArray maskedRows;
    for (const auto &rowVal : rows) {
        const QJsonArray row = rowVal.toArray();
        QJsonArray maskedRow;
        for (int c = 0; c < row.size(); ++c) {
            const QJsonValue cell = row.at(c);
            if (c < columns.size() && !cell.isNull() && !cell.isUndefined()) {
                QVariant raw;
                if (cell.isObject() && cell.toObject().contains(QStringLiteral("base64")))
                    raw = QByteArray::fromBase64(cell.toObject().value(QStringLiteral("base64")).toString().toLatin1());
                else
                    raw = cell.toVariant();
                bool cellMasked = false;
                const QVariant masked = maskCellValue(columns.at(c).toString(), raw, masking, &cellMasked);
                if (cellMasked) {
                    columnMasked[c] = true;
                    maskedRow.append(cellValue(masked));
                    continue;
                }
            }
            maskedRow.append(cell);
        }
        maskedRows.append(maskedRow);
    }
    data.insert(QStringLiteral("rows"), maskedRows);
    QJsonArray maskedColumns;
    for (int c = 0; c < columns.size(); ++c) {
        if (columnMasked.at(c))
            maskedColumns.append(columns.at(c).toString());
    }
    if (!maskedColumns.isEmpty())
        data.insert(QStringLiteral("maskedColumns"), maskedColumns);
}

QString databaseError(const std::exception &error) {
    const auto message = QString::fromUtf8(error.what());
    if (message.contains(QStringLiteral("凭据")) || message.contains(QStringLiteral("钥匙串")))
        return QStringLiteral("无法打开已保存的连接凭据。请在 Quesail 中测试连接并重新保存凭据。");
    return QStringLiteral("无法访问数据库。请在 Quesail 中测试连接，并检查驱动、数据库权限与初始数据库配置。");
}
}

AgentReadSession::AgentReadSession() = default;
AgentReadSession::~AgentReadSession() = default;

QJsonArray agentSessionTools() {
    return {
        toolDefinition("quesail_open_session", "Open a pinned read-only database snapshot. Use its session ID on queries and close it when finished.",
            {{"connection", textProperty("Authorized connection ID", maxScope)},
             {"database", textProperty("Exact authorized database name", maxScope)},
             {"schema", textProperty("Optional schema binding", maxScope)}}, {"connection"}),
        toolDefinition("quesail_close_session", "Release a read-only database snapshot.",
            {{"session", textProperty("Read-only session ID", maxScope)}}, {"session"})
    };
}

bool agentIsSshDriver(DatabaseKind kind) { return kind == DatabaseKind::Ssh; }
bool agentIsCommandDriver(DatabaseKind kind) { return isCommandDatabase(kind); }
bool agentIsSqlDriver(DatabaseKind kind) { return kind != DatabaseKind::Unknown && !isNonDatabaseConnection(kind) && !agentIsCommandDriver(kind); }

bool agentSupportsDriverReadOnlyFlag(DatabaseKind kind) {
    if (kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb || kind == DatabaseKind::Access ||
        kind == DatabaseKind::Firebird || kind == DatabaseKind::BigQuery || kind == DatabaseKind::Neo4j ||
        isMySqlFamily(kind) || usesPostgresCatalogDdl(kind) || isDistributedPostgres(kind) ||
        isStreamingSql(kind) || isRedisFamily(kind) || isEtcd(kind) ||
        kind == DatabaseKind::RabbitMq || kind == DatabaseKind::RocketMq ||
        kind == DatabaseKind::Mqtt || kind == DatabaseKind::Nats ||
        usesRemoteSqliteDialect(kind))
        return true;
    if (isHttpMetadataService(kind))
        return kind != DatabaseKind::InfluxDb && kind != DatabaseKind::VictoriaMetrics;
    return false;
}

bool agentSupportsSchema(const ConnectionProfile &p) {
    return p.driver != DatabaseKind::Unknown;
}

bool agentSupportsQuery(const ConnectionProfile &p) {
    return agentSupportsSchema(p);
}

bool agentSupportsSchemaCatalog(const ConnectionProfile &profile) {
    return agentIsSqlDriver(profile.driver) && agentSupportsSchema(profile);
}

bool agentSupportsWriteReview(const ConnectionProfile &profile) {
    return agentIsSqlDriver(profile.driver) && agentSupportsSchema(profile) && !profile.readOnly &&
           profile.ssh.environment != SshEnvironment::Production;
}

bool agentSupportsDataWrite(const ConnectionProfile &profile) {
    return agentSupportsSchema(profile) && !profile.readOnly && profile.ssh.environment != SshEnvironment::Production;
}

bool agentIsProtectedConnection(const ConnectionProfile &profile, const QString &workspace) {
    return isProtectedSqliteFile(profile, workspace);
}

QString agentPermissionKey(AgentPermission permission) {
    switch (permission) {
    case AgentPermission::Inherit: return "inherit";
    case AgentPermission::Schema: return "schema";
    case AgentPermission::ReadOnly: return "read-only";
    case AgentPermission::DataWrite: return "data-write";
    case AgentPermission::FullAccess: return "full-access";
    default: return "disabled";
    }
}

static AgentPermission permissionFromKey(const QString &key) {
    for (const auto mode : {AgentPermission::Schema, AgentPermission::ReadOnly, AgentPermission::DataWrite, AgentPermission::FullAccess})
        if (agentPermissionKey(mode) == key)
            return mode;
    return AgentPermission::Disabled;
}

bool agentAllowsRead(AgentPermission permission) {
    return permission >= AgentPermission::ReadOnly;
}

AgentPermission agentDefaultPermission(const QJsonObject &policy) {
    return permissionFromKey(policy.value(defaultGrantKey).toString());
}

void setAgentDefaultPermission(QJsonObject &policy, AgentPermission permission) {
    policy.insert(defaultGrantKey, agentPermissionKey(permission));
}

bool agentDefaultAllDatabases(const QJsonObject &policy) {
    return policy.value(defaultDatabaseScopeKey).toBool();
}

void setAgentDefaultAllDatabases(QJsonObject &policy, bool enabled) {
    policy.insert(defaultDatabaseScopeKey, enabled);
}

bool agentRequireWriteConfirmation(const QJsonObject &policy) {
    return policy.value(defaultRequireWriteConfirmationKey).toBool(false);
}

void setAgentRequireWriteConfirmation(QJsonObject &policy, bool enabled) {
    policy.insert(defaultRequireWriteConfirmationKey, enabled);
}

AgentSqlRiskAssessment assessAgentSqlWriteRisk(DatabaseKind driver, const QString &sql) {
    AgentSqlRiskAssessment assessment;
    const auto trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return assessment;
    const auto dialect = scriptDialect(driver);
    const auto bytes = trimmed.toUtf8();
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    std::vector<sql::StatementSpan> spans;
    try {
        spans = sql::splitStatements(source, dialect, {64 * 1024, 64});
    } catch (const std::exception &) {
        assessment.level = AgentSqlWriteRisk::HighRiskWrite;
        assessment.requiresConfirmation = true;
        assessment.reason = QStringLiteral("High-risk or unparsed multi-statement SQL requires explicit confirmation.");
        assessment.riskyStatements.append(trimmed.left(120));
        return assessment;
    }
    if (spans.empty())
        return assessment;

    QStringList reasons;
    for (const auto &span : spans) {
        const auto part = sql::statementSource(source, span, dialect);
        const auto statement = QString::fromUtf8(part.data(), int(part.size())).trimmed();
        if (statement.isEmpty())
            continue;
        if (isAgentReadOnlySql(driver, statement, dialect))
            continue;
        const auto first = agentSqlFirstKeyword(statement, dialect);
        if (first == "INSERT") {
            if (assessment.level < AgentSqlWriteRisk::LowWrite)
                assessment.level = AgentSqlWriteRisk::LowWrite;
            continue;
        }
        if (first == "UPDATE" || first == "DELETE") {
            const auto findings = inspectQuerySafety(driver, statement, {});
            const bool safeFiltered = !findings.isEmpty() && std::all_of(findings.cbegin(), findings.cend(), [](const auto &f) {
                return !f.syntaxError && f.risk == QueryRisk::None;
            });
            if (safeFiltered) {
                if (assessment.level < AgentSqlWriteRisk::LowWrite)
                    assessment.level = AgentSqlWriteRisk::LowWrite;
                continue;
            }
            assessment.level = AgentSqlWriteRisk::HighRiskWrite;
            assessment.requiresConfirmation = true;
            assessment.riskyStatements.append(statement.left(120));
            const QString msg = first + QStringLiteral(" without a selective WHERE filter");
            if (!reasons.contains(msg))
                reasons.append(msg);
            continue;
        }
        assessment.level = AgentSqlWriteRisk::HighRiskWrite;
        assessment.requiresConfirmation = true;
        assessment.riskyStatements.append(statement.left(120));
        const QString msg = first.isEmpty() ? QStringLiteral("non-read-only SQL") : (first + QStringLiteral(" statement"));
        if (!reasons.contains(msg))
            reasons.append(msg);
    }
    if (assessment.requiresConfirmation)
        assessment.reason = QStringLiteral("High-risk write requires explicit confirmation (%1).").arg(reasons.join(", "));
    return assessment;
}

AgentPermission agentConnectionPermission(const QJsonObject &policy, const ConnectionProfile &profile) {
    if (!policy.contains(profile.id))
        return AgentPermission::Inherit;
    const auto grant = policy.value(profile.id).toObject();
    if (grant.value("identity").toString() != profileIdentity(profile))
        return AgentPermission::Disabled;
    return grant.value("permission") == "inherit" ? AgentPermission::Inherit :
           permissionFromKey(grant.value("permission").toString());
}

AgentConnectionAccess agentConnectionAccess(const QJsonObject &policy, const ConnectionProfile &profile) {
    const auto selected = agentConnectionPermission(policy, profile);
    const auto requested = selected == AgentPermission::Inherit ? agentDefaultPermission(policy) : selected;
    if (!agentSupportsSchema(profile))
        return {selected, requested, AgentPermission::Disabled, AgentAccessLimit::Unsupported};
    if (!agentSupportsQuery(profile))
        return {selected, requested, std::min(requested, AgentPermission::Schema), AgentAccessLimit::SchemaOnly};
    if (!agentSupportsDataWrite(profile)) {
        const auto limit = profile.readOnly ? AgentAccessLimit::ReadOnlyConnection :
            profile.ssh.environment == SshEnvironment::Production ? AgentAccessLimit::Production :
            AgentAccessLimit::ReadOnlyDriver;
        return {selected, requested, std::min(requested, AgentPermission::ReadOnly), limit};
    }
    return {selected, requested, requested, AgentAccessLimit::None};
}

AgentPermission agentPermission(const QJsonObject &policy, const ConnectionProfile &profile) {
    return agentConnectionAccess(policy, profile).effective;
}

QString agentProfileIdentity(const ConnectionProfile &profile) { return profileIdentity(profile); }

bool agentSupportsRemoteSql(DatabaseKind driver) {
    return agentIsSqlDriver(driver) && driver != DatabaseKind::SQLite;
}

bool agentRemoteSqlAllowed(const QJsonObject &policy, const ConnectionProfile &profile) {
    const auto grant = policy.value(profile.id).toObject();
    return agentSupportsRemoteSql(profile.driver) &&
           agentAllowsRead(agentPermission(policy, profile)) &&
           (agentConnectionPermission(policy, profile) == AgentPermission::Inherit ||
            agentPermission(policy, profile) > AgentPermission::ReadOnly || grant.value("remoteSql").toBool());
}

void setAgentRemoteSql(QJsonObject &policy, const ConnectionProfile &profile, bool enabled) {
    if (!agentSupportsRemoteSql(profile.driver) ||
        !agentAllowsRead(agentPermission(policy, profile)))
        return;
    auto grant = policy.value(profile.id).toObject();
    grant.insert("remoteSql", enabled);
    policy.insert(profile.id, grant);
}

bool agentWriteReviewAllowed(const QJsonObject &policy, const ConnectionProfile &profile) {
    const auto permission = agentPermission(policy, profile);
    return agentSupportsWriteReview(profile) && agentAllowsRead(permission) &&
           (permission > AgentPermission::ReadOnly ||
            (agentConnectionPermission(policy, profile) == AgentPermission::ReadOnly &&
             policy.value(profile.id).toObject().value("writeReview").toBool()));
}

AgentPermission agentReviewPermission(const QJsonObject &policy, const ConnectionProfile &profile, const QString &database) {
    if (!agentWriteReviewAllowed(policy, profile))
        return AgentPermission::Disabled;
    const auto permission = agentDatabasePermission(policy, profile, database);
    if (permission == AgentPermission::ReadOnly && agentPermission(policy, profile) > AgentPermission::ReadOnly)
        return AgentPermission::Disabled;
    return agentAllowsRead(permission) ? permission : AgentPermission::Disabled;
}

void setAgentWriteReview(QJsonObject &policy, const ConnectionProfile &profile, bool enabled) {
    if (!agentSupportsSample(profile.driver) || agentPermission(policy, profile) != AgentPermission::ReadOnly)
        return;
    auto grant = policy.value(profile.id).toObject();
    grant.insert("writeReview", enabled && agentSupportsWriteReview(profile));
    policy.insert(profile.id, grant);
}

bool agentSupportsDatabaseScopes(DatabaseKind kind) {
    return (agentIsSqlDriver(kind) && !isFileDatabase(kind)) ||
           isRedisFamily(kind) || isMongoFamily(kind) || isGraphDatabase(kind) ||
           kind == DatabaseKind::Milvus || kind == DatabaseKind::ChromaDb ||
           kind == DatabaseKind::InfluxDb || kind == DatabaseKind::InfluxDb3 ||
           kind == DatabaseKind::RabbitMq || kind == DatabaseKind::Pulsar ||
           kind == DatabaseKind::Nacos || kind == DatabaseKind::Apollo || kind == DatabaseKind::CouchDb ||
           kind == DatabaseKind::CosmosDb || kind == DatabaseKind::RavenDb ||
           kind == DatabaseKind::Couchbase || kind == DatabaseKind::Firestore;
}

QJsonObject agentDatabaseScopes(const QJsonObject &policy, const ConnectionProfile &profile) {
    if (!agentSupportsDatabaseScopes(profile.driver))
        return {};
    const auto grant = policy.value(profile.id).toObject();
    if (!grant.contains("databases") || grant.value("identity").toString() != profileIdentity(profile))
        return {};
    return grant.value("databases").toObject();
}

bool agentAllowsAllDatabases(const QJsonObject &policy, const ConnectionProfile &profile) {
    return agentDefaultAllDatabases(policy) && agentSupportsDatabaseScopes(profile.driver) &&
        !(profile.driver == DatabaseKind::Redis && profile.redis.mode == RedisMode::Cluster) &&
        agentDatabaseScopes(policy, profile).isEmpty();
}

AgentPermission agentDatabasePermission(const QJsonObject &policy, const ConnectionProfile &profile, const QString &database) {
    const auto grant = agentPermission(policy, profile);
    if (grant == AgentPermission::Disabled)
        return grant;
    const auto target = isRedisFamily(profile.driver) && database.isEmpty() ? QStringLiteral("0") : database;
    const auto initial = isRedisFamily(profile.driver) && profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
    const auto configured = agentDatabaseScopes(policy, profile);
    if (configured.isEmpty()) {
        if (target == initial)
            return grant;
        if (!agentAllowsAllDatabases(policy, profile) || !validText(target, maxScope))
            return AgentPermission::Disabled;
        if (isRedisFamily(profile.driver)) {
            bool numeric = false;
            const int index = target.toInt(&numeric);
            if (!numeric || index < 0 || QString::number(index) != target)
                return AgentPermission::Disabled;
        }
        return grant;
    }
    const auto limit = configured.value(target).toString();
    return limit == "inherit" ? grant : std::min(grant, permissionFromKey(limit));
}

void setAgentPermission(QJsonObject &policy, const ConnectionProfile &profile, AgentPermission permission) {
    auto grant = policy.value(profile.id).toObject();
    const auto identity = profileIdentity(profile);
    if (grant.value("identity").toString() != identity || permission == AgentPermission::Disabled)
        grant = {};
    grant.insert("permission", agentPermissionKey(permission));
    grant.insert("identity", identity);
    policy.insert(profile.id, grant);
}

void setAgentDatabaseScopes(QJsonObject &policy, const ConnectionProfile &profile, const QJsonObject &databases) {
    if (!agentSupportsDatabaseScopes(profile.driver) || agentPermission(policy, profile) == AgentPermission::Disabled)
        return;
    auto grant = policy.value(profile.id).toObject();
    QJsonObject validated;
    for (auto it = databases.begin(); it != databases.end() && validated.size() < 64; ++it) {
        if (isRedisFamily(profile.driver)) {
            bool numeric = false;
            const auto index = it.key().toInt(&numeric);
            if (!numeric || index < 0 || QString::number(index) != it.key() ||
                (index != 0 && profile.driver == DatabaseKind::Redis && profile.redis.mode == RedisMode::Cluster))
                continue;
        }
        if (validText(it.key(), maxScope) && (it.value() == "inherit" || permissionFromKey(it.value().toString()) != AgentPermission::Disabled))
            validated.insert(it.key(), it.value());
    }
    if (validated.isEmpty()) {
        if (!grant.contains("databases"))
            return;
        grant.remove("databases");
    } else {
        grant.insert("databases", validated);
        grant.insert("identity", profileIdentity(profile));
        grant.insert("permission", agentPermissionKey(agentConnectionPermission(policy, profile)));
    }
    policy.insert(profile.id, grant);
}

QJsonObject loadAgentPolicy(const QString &workspace) {
    if (!QFileInfo(workspace).isFile())
        return {};
    const auto bytes = LocalStore(workspace).document(policyKey);
    if (!bytes)
        return {};
    const auto document = QJsonDocument::fromJson(*bytes);
    if (!document.isObject())
        throw std::runtime_error("AI access configuration is invalid. Save the connection permissions again in Quesail.");
    return document.object();
}

void saveAgentPolicy(const QString &workspace, const QJsonObject &policy) {
    LocalStore(workspace).putDocument(policyKey, QJsonDocument(policy).toJson(QJsonDocument::Compact));
}

QString defaultWorkspaceDirectory() {
    const auto current = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const auto harbor = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                            .filePath("Harbor/HarborDB");
    // QStandardPaths uses these names on Windows and Linux as well as macOS.
    const auto appName = QCoreApplication::applicationName();
    const auto organization = QCoreApplication::organizationName();
    QCoreApplication::setApplicationName(previousProductName());
    QCoreApplication::setOrganizationName(previousProductName());
    const auto previous = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QCoreApplication::setOrganizationName(organization);
    QCoreApplication::setApplicationName(appName);
    if (hasLocalWorkspace(current))
        return current;
    if (hasLocalWorkspace(harbor))
        return harbor;
    return hasLocalWorkspace(previous) ? previous : current;
}

QString agentExecutable() {
#ifdef Q_OS_WIN
    const auto name = QStringLiteral("quesail-cli.exe");
#else
    const auto name = QStringLiteral("quesail-cli");
#endif
    const QDir app(QCoreApplication::applicationDirPath());
    QStringList candidates{app.filePath(name), app.filePath(QStringLiteral("../../../") + name)};
#ifdef Q_OS_LINUX
    if (QFileInfo(app.filePath("../Quesail")).isExecutable())
        candidates.prepend(app.filePath(QStringLiteral("../") + name));
#endif
    for (const auto &candidate : std::as_const(candidates)) {
        const QFileInfo info(candidate);
        if (info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
    }
    return {};
}

QJsonObject agentClientConfig(const QString &executable, const QString &directory) {
    return {{"mcpServers", QJsonObject{{"quesail", QJsonObject{
        {"command", executable}, {"args", QJsonArray{"--data-dir", QDir::cleanPath(directory), "mcp"}}}}}}};
}

QString agentCodexConfig(const QString &executable, const QString &directory) {
    const auto quoted = QJsonDocument(QJsonArray{executable}).toJson(QJsonDocument::Compact);
    const auto args = QJsonDocument(QJsonArray{"--data-dir", QDir::cleanPath(directory), "mcp"})
                          .toJson(QJsonDocument::Compact);
    return QStringLiteral("[mcp_servers.quesail]\ncommand = %1\nargs = %2\n")
        .arg(QString::fromUtf8(quoted.mid(1, quoted.size() - 2)), QString::fromUtf8(args));
}

namespace {
QByteArray bundledAgentSkill() {
    initAgentResource();
    QFile builtIn(":/quesail/agent/SKILL.md");
    if (!builtIn.open(QIODevice::ReadOnly))
        throw std::runtime_error("Bundled Quesail Skill could not be opened.");
    return builtIn.readAll();
}

QByteArray skillHash(const QByteArray &bytes) {
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

QByteArray installedHash(const QString &path) {
    QFile file(path);
    if (QFileInfo(path).isSymLink() || !file.open(QIODevice::ReadOnly) || file.size() > 128 * 1024)
        return {};
    return skillHash(file.readAll());
}

bool managedAgentSkill(const QString &directory, const QByteArray &hash) {
    // The first Quesail release installed the original Skill without a manifest.
    if (hash == "78356328768776662a2818ceed240bbbde735af3082eb27fa077524f5af5dfab")
        return true;
    const auto path = QDir(directory).filePath(".quesail-skill.sha256");
    QFile manifest(path);
    return !hash.isEmpty() && !QFileInfo(path).isSymLink() && manifest.open(QIODevice::ReadOnly) &&
           manifest.size() <= 80 && manifest.readAll().trimmed() == hash;
}

void saveSkillFile(const QString &path, const QByteArray &content) {
    QSaveFile output(path);
    if (QFileInfo(path).isSymLink() || !output.open(QIODevice::WriteOnly) ||
        output.write(content) != content.size() || !output.commit())
        throw std::runtime_error("Could not save the Quesail Skill.");
}
}

QJsonObject agentSkillStatus(const QString &directory) {
    const auto skillDirectory = QDir(directory).filePath("quesail");
    const auto path = QDir(skillDirectory).filePath("SKILL.md");
    const auto current = installedHash(path);
    const auto version = skillHash(bundledAgentSkill());
    const bool installed = !current.isEmpty() && !QFileInfo(skillDirectory).isSymLink();
    return {{"path", path}, {"installed", installed}, {"current", installed && current == version},
            {"managed", installed && (current == version || managedAgentSkill(skillDirectory, current))}};
}

QString installAgentSkill(const QString &directory) {
    const QDir root(directory);
    const auto skillDirectory = root.filePath("quesail");
    const auto target = QDir(skillDirectory).filePath("SKILL.md");
    const auto content = bundledAgentSkill();
    if (QFileInfo(skillDirectory).isSymLink() || QFileInfo(target).isSymLink() ||
        !QDir().mkpath(skillDirectory))
        throw std::runtime_error("The Quesail Skill directory is unavailable or is a symbolic link.");
    QLockFile lock(QDir(skillDirectory).filePath(".install.lock"));
    if (!lock.tryLock(1500))
        throw std::runtime_error("Another Quesail Skill installation is in progress.");
    const auto current = installedHash(target);
    const auto hash = skillHash(content);
    if (QFileInfo::exists(target) && current != hash && !managedAgentSkill(skillDirectory, current))
        throw std::runtime_error("The installed Quesail Skill has local changes. Move it aside before upgrading.");
    if (current != hash)
        saveSkillFile(target, content);
    saveSkillFile(QDir(skillDirectory).filePath(".quesail-skill.sha256"), hash + '\n');
    return target;
}

QJsonObject AgentToolResult::json() const {
    return *this ? data : QJsonObject{{"error", QJsonObject{{"code", code}, {"message", message}}}};
}

bool isAgentWriteTool(const QString &name) {
    return isAgentDocumentWriteTool(name) || isAgentCommandWriteTool(name) ||
           isAgentSshWriteTool(name) || isAgentGovernanceWriteTool(name) || name == "quesail_execute";
}

namespace {
QJsonObject writeToolDefinition(const QString &name, const QString &description,
                                const QJsonObject &properties, const QJsonArray &required) {
    return {{"name", name}, {"description", description},
            {"annotations", QJsonObject{{"readOnlyHint", false}, {"destructiveHint", true}, {"openWorldHint", true}}},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties},
                                        {"required", required}, {"additionalProperties", false}}}};
}

QString connectionCategoryKey(DatabaseKind kind) {
    if (agentIsSshDriver(kind)) return QStringLiteral("ssh");
    if (isRedisFamily(kind)) return QStringLiteral("redis");
    if (isMongoFamily(kind)) return QStringLiteral("mongo");
    if (agentIsCommandDriver(kind)) return QStringLiteral("command");
    if (agentIsSqlDriver(kind)) return QStringLiteral("sql");
    return QStringLiteral("unknown");
}

QJsonArray connectionCapabilities(const QJsonObject &policy, const ConnectionProfile &profile,
                                  AgentPermission permission) {
    QJsonArray caps;
    if (permission == AgentPermission::Disabled)
        return caps;
    caps.append(QStringLiteral("server-info"));
    if (agentIsSshDriver(profile.driver)) {
        caps.append(QStringLiteral("ssh-ls"));
        if (agentAllowsRead(permission)) {
            caps.append(QStringLiteral("ssh-read"));
            caps.append(QStringLiteral("ssh-inspect"));
        }
        if (permission >= AgentPermission::DataWrite && !profile.readOnly &&
            profile.ssh.environment != SshEnvironment::Production) {
            caps.append(QStringLiteral("ssh-write"));
            caps.append(QStringLiteral("ssh-manage-path"));
        }
        if (permission >= AgentPermission::FullAccess && !profile.readOnly &&
            profile.ssh.environment != SshEnvironment::Production) {
            caps.append(QStringLiteral("ssh-exec"));
        }
        return caps;
    }
    caps.append(QStringLiteral("catalog"));
    if (isRedisFamily(profile.driver)) {
        if (agentAllowsRead(permission)) {
            caps.append(QStringLiteral("redis-read"));
            caps.append(QStringLiteral("redis-info"));
            caps.append(QStringLiteral("command-read"));
        }
        if (permission >= AgentPermission::DataWrite && !profile.readOnly &&
            profile.ssh.environment != SshEnvironment::Production) {
            caps.append(QStringLiteral("redis-write"));
            caps.append(QStringLiteral("command-execute"));
        }
        return caps;
    }
    if (isMongoFamily(profile.driver)) {
        caps.append(QStringLiteral("mongo-collections"));
        if (agentAllowsRead(permission)) {
            caps.append(QStringLiteral("mongo-read"));
            caps.append(QStringLiteral("mongo-aggregate"));
            caps.append(QStringLiteral("command-read"));
        }
        if (permission >= AgentPermission::DataWrite && !profile.readOnly &&
            profile.ssh.environment != SshEnvironment::Production) {
            caps.append(QStringLiteral("mongo-write"));
            caps.append(QStringLiteral("command-execute"));
        }
        return caps;
    }
    if (agentIsCommandDriver(profile.driver)) {
        caps.append(QStringLiteral("search-metadata"));
        if (agentAllowsRead(permission)) {
            caps.append(QStringLiteral("command-read"));
            caps.append(QStringLiteral("search-data"));
        }
        if (permission >= AgentPermission::DataWrite && !profile.readOnly &&
            profile.ssh.environment != SshEnvironment::Production)
            caps.append(QStringLiteral("command-execute"));
        return caps;
    }
    caps.append(QStringLiteral("schemas"));
    caps.append(QStringLiteral("objects"));
    caps.append(QStringLiteral("ddl"));
    caps.append(QStringLiteral("dependencies"));
    caps.append(QStringLiteral("search-metadata"));
    if (agentAllowsRead(permission)) {
        caps.append(QStringLiteral("sample"));
        caps.append(QStringLiteral("select"));
        caps.append(QStringLiteral("explain"));
        caps.append(QStringLiteral("search-data"));
        if (profile.driver == DatabaseKind::SQLite || agentRemoteSqlAllowed(policy, profile))
            caps.append(QStringLiteral("query"));
    }
    if (permission >= AgentPermission::DataWrite && !profile.readOnly &&
        profile.ssh.environment != SshEnvironment::Production) {
        caps.append(QStringLiteral("sql-write"));
        caps.append(QStringLiteral("sql-review"));
    }
    if (permission >= AgentPermission::FullAccess && !profile.readOnly &&
        profile.ssh.environment != SshEnvironment::Production) {
        caps.append(QStringLiteral("sql-ddl"));
    }
    return caps;
}
} // namespace

QJsonArray agentToolDefinitions() {
    const auto profile = textProperty("Connection ID returned by quesail_connections", maxScope);
    const auto schema = textProperty("Optional schema filter within the authorized database", maxScope);
    const auto database = textProperty("Exact authorized database name. When databaseScope is all, use a database available to the saved connection.", maxScope);
    auto select = agentSelectProperties();
    select.insert("connection", profile);
    select.insert("schema", schema);
    select.insert("database", database);
    select.insert("object", textProperty("Exact base table name returned by quesail_objects", maxScope));
    select.insert("limit", integerProperty(100, 20));
    QJsonArray tools{
        toolDefinition("quesail_connections", "List connections shared with Quesail AI tools, their category, capabilities, and database scopes. A databaseScope of all includes databases beyond the returned default database.", {}, {}),
        toolDefinition("quesail_server_info", "Inspect server version, connection category, driver capabilities, and runtime banner for any authorized connection (SQL, NoSQL/service, or SSH).",
            {{"connection", profile}, {"database", database}}, {"connection"}),
        toolDefinition("quesail_catalog", "Browse Quesail's native catalog tree for any database or service connection (databases, schemas, tables, views, collections, buckets, topics, queues, indexes, keys, etc.).",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"nodeKind", textProperty("Catalog node kind to expand (default 'connection')", 64)},
             {"nodeName", textProperty("Node name when expanding a folder or child node", maxScope)},
             {"nodeObject", textProperty("Object name when expanding table/collection sub-folders", maxScope)},
             {"nodeKey", textProperty("Optional opaque catalog node key", 512)},
             {"filter", textProperty("Optional literal name substring filter", maxScope)},
             {"limit", integerProperty(200, 100)}}, {"connection"}),
        toolDefinition("quesail_schemas", "Inspect schemas, databases, keyspaces, or datasets for any authorized SQL connection. Returns original spelling, including empty schemas.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"filter", textProperty("Optional literal schema name substring, case-insensitive", maxScope)},
             {"limit", integerProperty(maxMetadataRows, 50)}}, {"connection"}),
        toolDefinition("quesail_objects", "List objects from the authorized schema's metadata. Defaults to tables and views. Use kind to filter to a catalog type such as function or procedure.",
            {{"connection", profile}, {"database", database}, {"schema", schema}, {"filter", textProperty("Optional name substring", maxScope)},
             {"kind", textProperty("Optional exact catalog object kind", 64)},
             {"limit", integerProperty(maxMetadataRows, 50)}},
            {"connection"}),
        toolDefinition("quesail_context", "Get a compact schema context with columns for up to 12 matching tables or views in one database.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"filter", textProperty("Optional object name substring", maxScope)}, {"limit", integerProperty(12, 12)}},
            {"connection"}),
        toolDefinition("quesail_describe", "Read columns, comments and known primary keys for an exact table or view.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"object", textProperty("Exact table or view name returned by quesail_objects", maxScope)}},
            {"connection", "object"}),
        toolDefinition("quesail_table_objects", "List a table's indexes, triggers or constraints using Quesail's database catalog.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"object", textProperty("Exact table or view name returned by quesail_objects", maxScope)},
             {"kind", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"indexes", "triggers", "primaryKeys", "foreignKeys", "uniqueKeys", "checks"}}}},
             {"limit", integerProperty(maxMetadataRows, 50)}}, {"connection", "object", "kind"}),
        toolDefinition("quesail_ddl", "Read CREATE or DROP DDL and detailed properties for an exact database object (table, view, materializedView, function, procedure, trigger, sequence, etc.).",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"object", textProperty("Exact object name", maxScope)},
             {"kind", textProperty("Catalog object kind (default 'table')", 64)},
             {"ddlType", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"create", "drop"}}}}},
            {"connection", "object"}),
        toolDefinition("quesail_dependencies", "Inspect object dependencies and dependents for one object or the entire database dependency graph.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"object", textProperty("Optional exact object name; omit for full database dependency graph", maxScope)},
             {"kind", textProperty("Catalog object kind when object is specified (default 'table')", 64)},
             {"limit", integerProperty(200, 100)}},
            {"connection"}),
        toolDefinition("quesail_search", "Search object names, definitions, comments, or data across an authorized SQL or command/service database.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"text", textProperty("Search text or pattern", 256)},
             {"scope", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"objects", "definitions", "comments", "data", "all"}}}},
             {"mode", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"contains", "startsWith", "exact", "wholeWord", "regex"}}}},
             {"limit", integerProperty(100, 50)}},
            {"connection", "text"}),
        toolDefinition("quesail_query", "Run one read-only SQL query (SELECT, WITH, SHOW, DESCRIBE, EXPLAIN) on any authorized SQL connection when enabled.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"sql", textProperty("One approved read-only SELECT statement", 16000)},
             {"limit", integerProperty(maxQueryRows, 50)}}, {"connection", "sql"}),
        toolDefinition("quesail_explain", "Inspect the estimated query execution plan for one SQL statement without executing DML.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"sql", textProperty("SQL statement to explain", 16000)},
             {"limit", integerProperty(maxQueryRows, 100)}}, {"connection", "sql"}),
        toolDefinition("quesail_sample", "Sample selected columns from one authorized table across SQL connections. A read-only grant is required.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"object", textProperty("Exact table name returned by quesail_objects", maxScope)},
             {"columns", QJsonObject{{"type", "array"}, {"items", textProperty("Exact column name", maxScope)},
                {"minItems", 1}, {"maxItems", 32}, {"uniqueItems", true}}},
             {"limit", integerProperty(100, 20)}}, {"connection", "object", "columns"}),
        toolDefinition("quesail_select", "Filter, sort, group by date, and compute count, sum, average, min or max within one authorized base table. Provide columns or metrics. Dates and filter values are bound parameters.",
            select, {"connection", "object"}),
        writeToolDefinition("quesail_execute", "Execute SQL statements on any authorized SQL connection. Data Write allows reads, INSERT, and filtered UPDATE/DELETE. Full Access allows all DML, DDL, routines, triggers, indexes, schemas, and administrative SQL.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"sql", textProperty("SQL statement or multi-statement script to execute", 65536)},
             {"transactional", QJsonObject{{"type", "boolean"}, {"description", "Wrap execution in a transaction (commits on success, rolls back on error)"}}},
             {"confirmed", QJsonObject{{"type", "boolean"}, {"description", "Explicit user confirmation for high-risk writes when write confirmation policy is enabled"}}},
             {"limit", integerProperty(maxQueryRows, 50)}}, {"connection", "sql"})
    };
    for (const auto &entry : agentDocumentTools()) tools.append(entry);
    for (const auto &entry : agentCommandTools()) tools.append(entry);
    for (const auto &entry : agentSshTools()) tools.append(entry);
    for (const auto &entry : agentGovernanceTools()) tools.append(entry);
    return tools;
}

QJsonArray scopedAgentToolDefinitions(const AgentScope &scope) {
    QJsonArray definitions;
    if (scope.connection.isEmpty())
        return definitions;
    for (const auto &entry : agentToolDefinitions()) {
        auto definition = entry.toObject();
        if (isAgentWriteTool(definition.value("name").toString()))
            continue;
        if (definition.value("name") == "quesail_connections") {
            definition.insert("description", "Confirm the database and schema already bound to this conversation. Returns only the current shared connection and its effective permission. Use this before proposing changes.");
            definitions.append(definition);
            continue;
        }
        auto input = definition.value("inputSchema").toObject();
        auto properties = input.value("properties").toObject();
        properties.remove("connection");
        properties.remove("database");
        if (!scope.schema.isEmpty())
            properties.remove("schema");
        input.insert("properties", properties);
        QJsonArray required;
        for (const auto &key : input.value("required").toArray())
            if (key != "connection")
                required.append(key);
        input.insert("required", required);
        definition.insert("inputSchema", input);
        definitions.append(definition);
    }
    return definitions;
}

AgentToolResult runScopedAgentTool(const QString &workspace, const AgentScope &scope, const QString &name,
                                   QJsonObject arguments, const Cancellation &cancellation, AgentReadSession *session, const ConnectionProfile *runtime) {
    if (scope.connection.isEmpty() || isAgentWriteTool(name))
        return failure("SCOPE_DENIED", "This tool is unavailable in the scoped read session.");
    if (name == "quesail_connections")
        return runAgentTool(workspace, name, arguments, cancellation, nullptr, runtime, &scope);
    if ((arguments.contains("connection") && arguments.value("connection").toString() != scope.connection) ||
        (arguments.contains("database") && arguments.value("database").toString() != scope.database) ||
        (arguments.contains("schema") && !scope.schema.isEmpty() && arguments.value("schema").toString() != scope.schema))
        return failure("SCOPE_DENIED", "The request does not match the conversation's bound database scope.");
    // A query without a schema argument runs against the saved connection scope.
    // The structured select tools qualify their source by the bound schema.
    arguments.insert("connection", scope.connection);
    if (!scope.schema.isEmpty() && !isAgentDocumentTool(name) && !isAgentCommandTool(name) &&
        !isAgentSshTool(name) && name != "quesail_server_info")
        arguments.insert(isAgentGovernanceTool(name) && name == "quesail_subset_plan" ? "seedSchema" : "schema", scope.schema);
    if (!scope.database.isEmpty() && !isAgentSshTool(name))
        arguments.insert("database", scope.database);
    return runAgentTool(workspace, name, arguments, cancellation, session, runtime);
}

QJsonObject agentMetadataObject(const MetadataObject &object, bool includeColumns) {
    QJsonObject out{{"schema", object.schema}, {"name", object.name}, {"kind", object.kind}};
    if (!object.comments.isEmpty())
        out.insert("comment", object.comments.left(512));
    if (includeColumns) {
        QJsonArray columns;
        for (const auto &column : object.columns) {
            if (column.hidden)
                continue;
            if (columns.size() == 150) {
                out.insert("columnsTruncated", true);
                break;
            }
            QJsonObject entry{{"name", column.name}, {"type", column.type.left(256)}};
            if (!column.comments.isEmpty())
                entry.insert("comment", column.comments.left(512));
            columns.append(entry);
        }
        out.insert("columns", columns);
        out.insert("knownPrimaryKey", QJsonArray::fromStringList(object.primaryKey));
    }
    return out;
}

AgentToolResult sampleAgentTableWithMasking(Database &db, const ConnectionProfile &profile,
                                            const QJsonObject &args, const Cancellation &cancel,
                                            bool inSession, const PiiMaskingConfig *masking);

QJsonObject agentResultData(const QueryResult &result, const PiiMaskingConfig *masking) {
    QJsonArray rows;
    const bool applyMasking = masking && masking->enabled;
    QVector<bool> columnMasked(result.columns.size(), false);
    for (const auto &row : result.rows) {
        QJsonArray cells;
        for (int c = 0; c < row.size(); ++c) {
            const auto &cell = row.at(c);
            if (applyMasking && c < result.columns.size()) {
                bool cellMasked = false;
                const QVariant masked = maskCellValue(result.columns.at(c), cell, *masking, &cellMasked);
                if (cellMasked)
                    columnMasked[c] = true;
                cells.append(cellValue(masked));
            } else {
                cells.append(cellValue(cell));
            }
        }
        rows.append(cells);
    }
    QJsonObject out{{"columns", QJsonArray::fromStringList(result.columns)},
                    {"rows", rows}, {"truncated", result.truncated}, {"cellTruncated", result.cellTruncated}};
    if (applyMasking) {
        QJsonArray maskedColumns;
        for (int c = 0; c < result.columns.size(); ++c) {
            if (columnMasked.at(c))
                maskedColumns.append(result.columns.at(c));
        }
        if (!maskedColumns.isEmpty())
            out.insert(QStringLiteral("maskedColumns"), maskedColumns);
    }
    return out;
}

AgentToolResult runAgentTool(const QString &workspace, const QString &name, const QJsonObject &args,
                             const Cancellation &cancellation, AgentReadSession *session, const ConnectionProfile *runtime,
                             const AgentScope *discoveryScope) {
    if (cancellation && cancellation->load())
        return failure("CANCELLED", "The client cancelled the tool request.");
    if (isWorkspaceAppLockedForAgent(workspace))
        return failure("APP_LOCKED", "Quesail is currently locked. Unlock the desktop application to resume MCP and AI access.");
    AgentPreferences preferences;
    try {
        preferences = loadAgentPreferences(workspace);
        if (preferences.disabledTools.contains(name))
            return failure("TOOL_DISABLED", "This tool is disabled in the workspace MCP permissions.");
    } catch (const std::exception &) {
        return failure("POLICY_UNAVAILABLE", "Quesail could not read the workspace tool policy.");
    }
    if (isAgentDocumentTool(name)) {
        if (session)
            return failure("SESSION_UNSUPPORTED", "This document tool requires an independent connection.");
        Deadline deadline(cancellation, preferences.queryTimeoutSeconds);
        return runAgentDocumentTool(workspace, name, args, deadline.token, runtime, preferences.queryTimeoutSeconds);
    }
    if (isAgentCommandTool(name)) {
        if (session)
            return failure("SESSION_UNSUPPORTED", "This command tool requires an independent connection.");
        Deadline deadline(cancellation, preferences.queryTimeoutSeconds);
        return runAgentCommandTool(workspace, name, args, deadline.token, runtime, preferences.queryTimeoutSeconds);
    }
    if (isAgentGovernanceTool(name)) {
        if (session) return failure("SESSION_UNSUPPORTED", "Governance tools require an independent connection.");
        Deadline deadline(cancellation, preferences.queryTimeoutSeconds);
        return runAgentGovernanceTool(workspace, name, args, deadline.token, runtime, preferences.queryTimeoutSeconds);
    }
    if (isAgentSshTool(name)) {
        if (session)
            return failure("SESSION_UNSUPPORTED", "SSH tools require an independent SSH connection.");
        Deadline deadline(cancellation, preferences.queryTimeoutSeconds);
        return runAgentSshTool(workspace, name, args, deadline.token, runtime, preferences.queryTimeoutSeconds);
    }
    const bool list = name == "quesail_connections";
    const bool serverInfo = name == "quesail_server_info";
    const bool catalog = name == "quesail_catalog";
    const bool schemas = name == "quesail_schemas";
    const bool describe = name == "quesail_describe";
    const bool tableObjects = name == "quesail_table_objects";
    const bool ddl = name == "quesail_ddl";
    const bool dependencies = name == "quesail_dependencies";
    const bool search = name == "quesail_search";
    const bool query = name == "quesail_query";
    const bool explain = name == "quesail_explain";
    const bool execute = name == "quesail_execute";
    const bool opening = name == "quesail_open_session" && session && !session->handle;
    const bool structuredSelect = name == "quesail_select";
    const bool sample = name == "quesail_sample" || structuredSelect;
    const bool context = name == "quesail_context";
    const bool objects = name == "quesail_objects" || context;
    if (!list && !serverInfo && !catalog && !schemas && !describe && !tableObjects && !ddl &&
        !dependencies && !search && !query && !explain && !execute && !sample && !objects && !opening)
        return failure("UNKNOWN_TOOL", "Unknown Quesail tool.");
    QStringList allowed;
    if (!list)
        allowed << "connection" << "database";
    if (!list && !serverInfo)
        allowed << "schema" << (describe || ddl ? "object" : "limit");
    if (query || explain || execute)
        allowed << "sql";
    if (execute)
        allowed << "transactional" << "confirmed";
    if (objects || schemas || catalog)
        allowed << "filter";
    if (catalog)
        allowed << "nodeKind" << "nodeName" << "nodeObject" << "nodeKey";
    if (name == "quesail_objects" || ddl || dependencies)
        allowed << "kind";
    if (ddl)
        allowed << "ddlType";
    if (dependencies)
        allowed << "object";
    if (search)
        allowed << "text" << "scope" << "mode";
    if (tableObjects)
        allowed << "object" << "kind";
    if (sample)
        allowed << "object" << "columns";
    if (structuredSelect)
        allowed << "metrics" << "groupBy" << "where" << "orderBy";
    for (auto it = args.begin(); it != args.end(); ++it)
        if (!allowed.contains(it.key()))
            return failure("INVALID_ARGUMENTS", "The tool received an unrecognized argument.");
    const int limitCap = context ? 12 : (query || explain || execute || catalog || dependencies) ? maxQueryRows : maxMetadataRows;
    if ((!list && !validText(args.value("connection"), maxScope)) ||
        !validText(args.value("schema"), maxScope, true) ||
        !validText(args.value("database"), 4096, true) ||
        ((describe || tableObjects || sample || ddl) && !validText(args.value("object"), maxScope)) ||
        (dependencies && !validText(args.value("object"), maxScope, true)) ||
        !validText(args.value("kind"), 64, !tableObjects) ||
        !validText(args.value("ddlType"), 32, true) ||
        !validText(args.value("nodeKind"), 64, true) ||
        !validText(args.value("nodeName"), maxScope, true) ||
        !validText(args.value("nodeObject"), maxScope, true) ||
        !validText(args.value("nodeKey"), 512, true) ||
        !validText(args.value("filter"), maxScope, true) ||
        (search && (!validText(args.value("text"), maxScope) ||
                    !validText(args.value("scope"), 32, true) ||
                    !validText(args.value("mode"), 32, true))) ||
        ((query || explain) && !validText(args.value("sql"), 16000)) ||
        (execute && !validText(args.value("sql"), 65536)) ||
        (execute && args.contains("transactional") && !args.value("transactional").isBool()) ||
        (execute && args.contains("confirmed") && !args.value("confirmed").isBool()) ||
        !validLimit(args.value("limit"), limitCap))
        return failure("INVALID_ARGUMENTS", "Check required arguments and the tool's input limits.");

    if (sample && !structuredSelect) {
        const auto columns = args.value("columns").toArray();
        QSet<QString> seen;
        if (columns.isEmpty() || columns.size() > 32)
            return failure("INVALID_COLUMNS", "Choose one to 32 named columns.");
        for (const auto &column : columns) {
            if (!validText(column, maxScope) || seen.contains(column.toString()))
                return failure("INVALID_COLUMNS", "Column names must be distinct and non-empty.");
            seen.insert(column.toString());
        }
    }

    QJsonObject policy;
    QVector<ConnectionProfile> profiles;
    try {
        policy = loadAgentPolicy(workspace);
        if (!policy.isEmpty())
            profiles = ProfileStore(workspace).load();
    } catch (const std::exception &) {
        return failure("POLICY_UNAVAILABLE", "Open Quesail and check this workspace's local AI access configuration.");
    }
    if (list) {
        QJsonArray connections;
        for (const auto &profile : profiles) {
            if (discoveryScope && discoveryScope->connection != profile.id)
                continue;
            const auto permission = agentPermission(policy, profile);
            if (permission == AgentPermission::Disabled || isProtectedSqliteFile(profile, workspace))
                continue;
            QJsonArray scopes;
            const auto configured = agentDatabaseScopes(policy, profile);
            const auto allDatabases = agentAllowsAllDatabases(policy, profile);
            auto initialDatabase = profile.database;
            if (isRedisFamily(profile.driver) && initialDatabase.isEmpty()) initialDatabase = "0";
            const auto activeDatabase = discoveryScope && !discoveryScope->database.isEmpty() ? discoveryScope->database : initialDatabase;
            auto currentPermission = permission;
            if (discoveryScope) {
                currentPermission = agentDatabasePermission(policy, profile, activeDatabase);
                if (currentPermission == AgentPermission::Disabled)
                    return failure("DATABASE_OUT_OF_SCOPE", "The active database is outside the shared connection scope.");
            } else if (!configured.isEmpty()) {
                for (auto it = configured.begin(); it != configured.end(); ++it) {
                    const auto effective = agentDatabasePermission(policy, profile, it.key());
                    scopes.append(QJsonObject{{"database", it.key()}, {"permission", agentPermissionKey(effective)}});
                }
            } else if (!initialDatabase.isEmpty() && !isFileDatabase(profile.driver)) {
                scopes.append(QJsonObject{{"database", initialDatabase}, {"permission", agentPermissionKey(permission)}});
            }
            QString reads = "schema";
            if (agentIsSshDriver(profile.driver)) {
                reads = agentAllowsRead(currentPermission) ? QStringLiteral("ssh-sftp") : QStringLiteral("ssh-ls");
            } else if (agentAllowsRead(currentPermission)) {
                if (isRedisFamily(profile.driver)) reads = "redis-keys";
                else if (isMongoFamily(profile.driver)) reads = "mongo-documents";
                else if (agentIsCommandDriver(profile.driver)) reads = "command-query";
                else if (profile.driver == DatabaseKind::SQLite) reads = "sqlite-query-and-sample";
                else if (agentRemoteSqlAllowed(policy, profile)) reads = "server-query-and-sample";
                else reads = "table-select";
            }
            const auto displayDatabase = isFileDatabase(profile.driver) ? QFileInfo(activeDatabase).fileName() : activeDatabase;
            if (discoveryScope && !displayDatabase.isEmpty())
                scopes.append(QJsonObject{{"database", displayDatabase}, {"permission", agentPermissionKey(currentPermission)}});
            QJsonObject connection{
                {"id", profile.id}, {"name", profile.name},
                {"driver", databaseKindKey(profile.driver)},
                {"category", connectionCategoryKey(profile.driver)},
                {"permission", agentPermissionKey(currentPermission)},
                {"databases", scopes}, {"reads", reads},
                {"capabilities", connectionCapabilities(policy, profile, currentPermission)}
            };
            if (!discoveryScope)
                connection.insert("databaseScope", allDatabases ? "all" : configured.isEmpty() ? "initial" : "selected");
            if (discoveryScope) {
                connection.insert("database", displayDatabase);
                connection.insert("schema", discoveryScope->schema);
                const auto review = agentReviewPermission(policy, profile, activeDatabase);
                connection.insert("writeReview", review != AgentPermission::Disabled);
                const auto execution = loadAiAssistantPreferences(workspace);
                connection.insert("maxReviewStatements", agentReviewStatementLimit(review, execution.sqlStatementLimit));
                if (review != AgentPermission::Disabled)
                    connection.insert("maxReviewBytes", execution.sqlByteLimit);
                if (review != AgentPermission::Disabled)
                    connection.insert("reviewPermission", agentPermissionKey(review));
            }
            connections.append(connection);
        }
        if (discoveryScope && connections.isEmpty())
            return failure("ACCESS_DENIED", "The current connection is not shared with AI tools.");
        return {QJsonObject{{"connections", connections}}, {}, {}};
    }

    const auto id = args.value("connection").toString();
    const auto selected = std::find_if(profiles.cbegin(), profiles.cend(), [&](const auto &p) { return p.id == id; });
    if (selected == profiles.cend() || agentPermission(policy, *selected) == AgentPermission::Disabled ||
        isProtectedSqliteFile(*selected, workspace))
        return failure("ACCESS_DENIED", "Share this connection in Quesail under AI Assistant → Local tools.");
    const auto requestedDatabase = args.value("database").toString();
    auto resolvedDatabase = requestedDatabase.isEmpty() ? selected->database : requestedDatabase;
    const auto configuredDatabases = agentDatabaseScopes(policy, *selected);
    if (requestedDatabase.isEmpty() && !configuredDatabases.contains(resolvedDatabase) && configuredDatabases.size() == 1)
        resolvedDatabase = configuredDatabases.keys().front();
    const auto permission = agentDatabasePermission(policy, *selected, resolvedDatabase);
    if (permission == AgentPermission::Disabled)
        return failure("DATABASE_OUT_OF_SCOPE", "Specify a database allowed by this connection's MCP scope.");

    const bool sshDriver = agentIsSshDriver(selected->driver);
    const bool commandDriver = agentIsCommandDriver(selected->driver);
    const bool sqlDriver = agentIsSqlDriver(selected->driver);
    if (sshDriver && !serverInfo)
        return failure("TOOL_UNSUPPORTED", "Use quesail_ssh_* tools or quesail_server_info for SSH connections.");
    if (commandDriver && !serverInfo && !catalog && !search && !objects && !describe && !context)
        return failure("TOOL_UNSUPPORTED", "Use quesail_catalog, quesail_search, quesail_server_info, or command/document tools for this connection.");
    if ((schemas || ddl || dependencies || explain || execute || sample || query || opening) && !sqlDriver)
        return failure("TOOL_UNSUPPORTED", "This SQL tool only applies to SQL database connections.");
    if ((catalog || ddl || dependencies || search || serverInfo || explain || execute) && session)
        return failure("SESSION_UNSUPPORTED", "This tool runs outside pinned read-only snapshot sessions.");
    if (schemas && (!agentSupportsSchemaCatalog(*selected) || session))
        return failure("CATALOG_UNSUPPORTED", "Schema catalog inspection requires a SQL connection and runs outside pinned sessions.");
    const auto searchScope = args.value("scope").toString("objects");
    const bool searchReadsData = search && (searchScope == "data" || searchScope == "all");
    if ((query || sample || opening || session || explain || searchReadsData) && !agentAllowsRead(permission))
        return failure("QUERY_NOT_ALLOWED", "This database scope is shared for schema inspection only.");
    if (execute) {
        if (selected->readOnly || selected->ssh.environment == SshEnvironment::Production)
            return failure("WRITE_NOT_ALLOWED", "The active connection is read-only or protected by production mode.");
        if (permission < AgentPermission::DataWrite)
            return failure("WRITE_NOT_ALLOWED", "Data Write or Full Access permission is required to execute SQL statements.");
    }
    if (opening && !agentSupportsSample(selected->driver))
        return failure("SESSION_UNSUPPORTED", "Read-only sessions require a supported SQL connection.");
    const auto requestedSchema = args.value("schema").toString();
    if (session && session->handle &&
        (session->connection != id || session->identity != profileIdentity(*selected) ||
         session->database != resolvedDatabase || (!session->schema.isEmpty() && !query && requestedSchema != session->schema)))
        return failure("SESSION_SCOPE_CHANGED", "The read-only session's original connection, database or schema changed.");
    if (query && selected->driver != DatabaseKind::SQLite && !agentRemoteSqlAllowed(policy, *selected))
        return failure("QUERY_UNSUPPORTED", "Enable restricted remote SELECT in the connection grant, or use quesail_select.");
    if (query && selected->driver == DatabaseKind::SQLite && !requestedSchema.isEmpty() && requestedSchema != "main")
        return failure("SCOPE_DENIED", "SQLite read-only tools only allow the main database.");

    const bool runtimeReady = runtime && runtime->id == selected->id &&
        agentProfileIdentity(*runtime) == agentProfileIdentity(*selected);
    if (selected->ssh.enabled && !selected->ssh.jumpIds.isEmpty() && !runtimeReady)
        return failure("SSH_RUNTIME_REQUIRED", "Open the jump-host connection in Quesail's desktop Agent first.");

    const bool passwordlessDriver = selected->driver == DatabaseKind::SQLite ||
        selected->driver == DatabaseKind::DuckDb || selected->driver == DatabaseKind::Access ||
        (selected->driver == DatabaseKind::H2 && selected->h2File) ||
        (selected->driver == DatabaseKind::Firebird && selected->firebirdEmbedded) ||
        selected->driver == DatabaseKind::RocketMq ||
        isSpanner(selected->driver) ||
        selected->driver == DatabaseKind::BigQuery;

    if (sshDriver && serverInfo) {
        QJsonObject info{
            {"id", selected->id},
            {"name", selected->name},
            {"driver", databaseKindKey(selected->driver)},
            {"category", connectionCategoryKey(selected->driver)},
            {"permission", agentPermissionKey(permission)},
            {"capabilities", connectionCapabilities(policy, *selected, permission)},
            {"host", selected->ssh.host},
            {"port", selected->ssh.port},
            {"user", selected->ssh.user}
        };
        if (sshAvailable()) {
            const bool canConnect = runtimeReady ||
                selected->ssh.authentication != SshAuthentication::Password ||
                selected->ssh.savePassword || !selected->ssh.password.isEmpty() ||
                selected->credentialSource == CredentialSource::Passwordless;
            if (canConnect) {
                try {
                    auto sshProfile = runtimeReady ? *runtime : resolveCredentials(*selected);
                    sshProfile.advanced.connectTimeout = std::clamp(sshProfile.advanced.connectTimeout, 1, std::min(5, preferences.queryTimeoutSeconds));
                    Deadline deadline(cancellation, preferences.queryTimeoutSeconds);
                    auto sshSession = openSshSession(sshProfile, deadline.token);
                    info.insert("serverBanner", sshSession->serverBanner());
                } catch (const std::exception &err) {
                    info.insert("connectionWarning", QString::fromUtf8(err.what()).left(300));
                }
            }
        }
        return {info, {}, {}};
    }

    if (!passwordlessDriver && !runtimeReady &&
        (selected->credentialSource == CredentialSource::Prompt ||
         selected->credentialSource == CredentialSource::SystemStore ||
         selected->credentialSource == CredentialSource::LocalDocker ||
         (selected->credentialSource == CredentialSource::LocalEncrypted && !selected->savePassword)))
        return failure("CREDENTIALS_REQUIRED", "This connection uses a session-only password. Save encrypted credentials or configure passwordless authentication in Quesail.");

    auto profile = runtimeReady ? *runtime : *selected;
    if (agentSupportsDatabaseScopes(profile.driver))
        profile.database = resolvedDatabase;
    profile.advanced.initialSql.clear();
    profile.advanced.connectTimeout = std::clamp(profile.advanced.connectTimeout, 1, std::min(5, preferences.queryTimeoutSeconds));
    profile.advanced.readTimeout = preferences.queryTimeoutSeconds;
    profile.advanced.writeTimeout = preferences.queryTimeoutSeconds;
    if (!execute && agentSupportsDriverReadOnlyFlag(profile.driver))
        profile.readOnly = true;
    if (profile.driver == DatabaseKind::SQLite) {
        if (!execute)
            profile.readOnly = true;
        profile.database = QFileInfo(profile.database).canonicalFilePath();
    } else if (!serverInfo && !(catalog && args.value("nodeKind").toString("connection") == "connection") &&
               (isMySqlFamily(profile.driver) || usesUpstreamPostgres(profile.driver) || agentUsesPostgresSql(profile.driver) ||
                isDistributedPostgres(profile.driver) || profile.driver == DatabaseKind::SQLServer) &&
               profile.database.isEmpty()) {
        return failure("DATABASE_REQUIRED", "Set the initial database for this connection in Quesail, then share it again.");
    }

    Deadline deadline(cancellation, preferences.queryTimeoutSeconds);
    if (serverInfo) {
        QJsonObject info{
            {"id", profile.id},
            {"name", profile.name},
            {"driver", databaseKindKey(profile.driver)},
            {"category", connectionCategoryKey(profile.driver)},
            {"permission", agentPermissionKey(permission)},
            {"database", isFileDatabase(profile.driver) ? QFileInfo(profile.database).fileName() : profile.database},
            {"capabilities", connectionCapabilities(policy, *selected, permission)}
        };
        try {
            auto db = connectDatabase(profile);
            info.insert("serverVersion", db->serverVersion());
        } catch (const std::exception &error) {
            info.insert("connectionWarning", QString::fromUtf8(error.what()).left(300));
        }
        return {info, {}, {}};
    }

    if (explain) {
        try {
            const auto result = readQueryPlan(profile, args.value("sql").toString(),
                                              {args.value("limit").toInt(100), 128 * 1024, 4096},
                                              deadline.token, {}, requestedSchema);
            if (result.cancelled || deadline.token->load())
                return failure("TIMEOUT", "Query plan inspection exceeded its time limit.");
            if (!result.error.isEmpty())
                return failure("EXPLAIN_FAILED", result.error.left(600));
            return {agentResultData(result), {}, {}};
        } catch (const std::exception &error) {
            return failure("EXPLAIN_FAILED", QString::fromUtf8(error.what()).left(600));
        }
    }

    if (search) {
        DatabaseSearchRequest request;
        request.schema = requestedSchema;
        request.text = args.value("text").toString();
        if (searchScope == "objects") request.scope = DatabaseSearchScope::ObjectNames;
        else if (searchScope == "definitions") request.scope = DatabaseSearchScope::ObjectDefinitions;
        else if (searchScope == "comments") request.scope = DatabaseSearchScope::Comments;
        else if (searchScope == "data") request.scope = DatabaseSearchScope::Data;
        else if (searchScope == "all") request.scope = DatabaseSearchScope::All;
        else return failure("INVALID_ARGUMENTS", "Choose a valid search scope.");
        const auto mode = args.value("mode").toString("contains");
        if (mode == "contains") request.mode = DatabaseSearchMode::Contains;
        else if (mode == "startsWith") request.mode = DatabaseSearchMode::StartsWith;
        else if (mode == "exact") request.mode = DatabaseSearchMode::Exact;
        else if (mode == "wholeWord") request.mode = DatabaseSearchMode::WholeWord;
        else if (mode == "regex") {
            const auto regexErr = databaseSearchRegexError(request.text);
            if (!regexErr.isEmpty())
                return failure("INVALID_REGEX", regexErr.left(400));
            request.mode = DatabaseSearchMode::Regex;
        } else {
            return failure("INVALID_ARGUMENTS", "Choose a valid search mode.");
        }
        const int limit = args.value("limit").toInt(50);
        try {
            const auto result = searchDatabase(profile, request, deadline.token);
            if (deadline.token->load())
                return failure("TIMEOUT", "Database search exceeded its time limit.");
            QJsonArray hits;
            bool truncated = false;
            for (const auto &hit : result.hits) {
                if (hits.size() >= limit) {
                    truncated = true;
                    break;
                }
                QJsonObject entry{
                    {"kind", hit.node.kind},
                    {"name", hit.node.name},
                    {"schema", hit.node.schema},
                    {"database", isFileDatabase(profile.driver) ? QFileInfo(hit.node.database).fileName() : hit.node.database},
                    {"matches", double(hit.matches)},
                    {"matchedIn", hit.matchedIn}
                };
                if (!hit.excerpt.isEmpty())
                    entry.insert("excerpt", hit.excerpt.left(512));
                if (!hit.definition.isEmpty())
                    entry.insert("definition", hit.definition.left(1024));
                hits.append(entry);
            }
            return {QJsonObject{
                {"hits", hits},
                {"scanned", result.scanned},
                {"skipped", result.skipped},
                {"warnings", QJsonArray::fromStringList(result.warnings)},
                {"truncated", truncated}
            }, {}, {}};
        } catch (const std::exception &error) {
            return failure("SEARCH_FAILED", QString::fromUtf8(error.what()).left(600));
        }
    }

    if (execute) {
        try {
            if (agentRequireWriteConfirmation(policy) && !args.value("confirmed").toBool(false)) {
                const auto risk = assessAgentSqlWriteRisk(profile.driver, args.value("sql").toString());
                if (risk.requiresConfirmation)
                    return failure("CONFIRMATION_REQUIRED", risk.reason + " Pass confirmed=true after user confirmation.");
            }
            const auto aiPrefs = loadAiAssistantPreferences(workspace);
            auto db = connectDatabase(profile);
            return executeAgentSql(*db, profile, requestedSchema, args.value("sql").toString(),
                                   args.value("limit").toInt(50), args.value("transactional").toBool(false),
                                   permission, aiPrefs.sqlStatementLimit, deadline.token);
        } catch (const std::exception &error) {
            if (deadline.token->load())
                return failure("TIMEOUT", "SQL execution exceeded its time limit.");
            return failure("QUERY_FAILED", QString::fromUtf8(error.what()).left(600));
        }
    }

    if (opening) {
        try {
            auto db = connectDatabase(profile);
            const bool postgres = agentUsesPostgresSql(profile.driver);
            const bool sqlite = profile.driver == DatabaseKind::SQLite;
            const bool strict = agentUsesStrictServerSelect(profile.driver) || sqlite;
            if (strict) {
                if (profile.driver == DatabaseKind::OceanBase) {
                    const auto isolation = db->execute("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ", {}, deadline.token);
                    if (isolation.cancelled || !isolation.error.isEmpty())
                        return failure("READ_ONLY_REQUIRED", "Could not set repeatable-read isolation for the OceanBase snapshot.");
                }
                const auto begin = db->execute(postgres ? "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY" :
                    sqlite ? "BEGIN" : "START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY", {}, deadline.token);
                if (begin.cancelled || !begin.error.isEmpty())
                    return failure("READ_ONLY_REQUIRED", "Could not open a read-only snapshot.");
                if (postgres) {
                    const auto scope = db->execute("SET LOCAL search_path = pg_catalog", {}, deadline.token);
                    if (scope.cancelled || !scope.error.isEmpty())
                        return failure("READ_ONLY_REQUIRED", "Could not restrict the PostgreSQL snapshot's search path.");
                }
                if (postgres || sqlite) {
                    const auto prime = db->execute(postgres ? "SELECT 1 FROM pg_catalog.pg_class LIMIT 1" :
                        "SELECT 1 FROM main.sqlite_schema LIMIT 1", {1, 4096, 128}, deadline.token);
                    if (!prime.error.isEmpty() || prime.cancelled)
                        return failure("READ_ONLY_REQUIRED", "Could not read the initial database snapshot.");
                }
            } else {
                if (!requestedSchema.isEmpty()) {
                    try { applyQuerySchema(*db, profile, requestedSchema, deadline.token); }
                    catch (const std::exception &) {}
                }
                try {
                    const auto tx = db->transaction(TransactionAction::Begin, deadline.token);
                    if (tx.cancelled)
                        return failure("TIMEOUT", "Opening the read-only snapshot exceeded its time limit.");
                } catch (const std::exception &) {
                    db->setAutoCommit(false);
                }
            }
            if (deadline.token->load())
                return failure("TIMEOUT", "Opening the read-only snapshot exceeded its time limit.");
            session->connection = id;
            session->identity = profileIdentity(*selected);
            session->database = resolvedDatabase;
            session->schema = requestedSchema;
            session->handle = std::move(db);
            return {QJsonObject{{"state", "read-only snapshot"}}, {}, {}};
        } catch (const std::exception &error) {
            return failure("DATABASE_ERROR", databaseError(error));
        }
    }

    const auto pin = session && session->handle;
    if (query) {
        try {
            const auto sqlText = args.value("sql").toString();
            QStringList statements{sqlText};
            if (preferences.queryStatementLimit > 1) {
                const auto dialect = connectionScriptDialect(profile);
                const auto bytes = sqlText.toUtf8();
                const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
                const auto spans = sql::splitStatements(source, dialect,
                    {64 * 1024, std::size_t(preferences.queryStatementLimit)});
                if (spans.size() > 1) {
                    statements.clear();
                    for (const auto &span : spans) {
                        const auto part = sql::statementSource(source, span, dialect);
                        statements.append(QString::fromUtf8(part.data(), int(part.size())));
                    }
                }
            }
            auto owned = pin ? nullptr : connectDatabase(profile);
            auto *db = pin ? session->handle.get() : owned.get();
            const auto limit = args.value("limit").toInt(50);
            const std::optional<PiiMaskingConfig> masking =
                preferences.maskSensitiveResults ? std::optional<PiiMaskingConfig>(loadAgentPiiMaskingConfig(workspace))
                                                 : std::nullopt;
            const PiiMaskingConfig *maskingPtr = masking ? &*masking : nullptr;
            const auto executeRead = [&](const QString &statement, bool transactionOpen) -> AgentToolResult {
                if (profile.driver == DatabaseKind::SQLite) {
                    const auto result = db->executeAgentRead(statement, {limit, 128 * 1024, 4096}, deadline.token);
                    if (result.cancelled || deadline.token->load())
                        return failure("TIMEOUT", "The read-only query exceeded its time limit.");
                    if (!result.error.isEmpty())
                        return failure("QUERY_FAILED", result.error.left(600));
                    return {agentResultData(result, maskingPtr), {}, {}};
                }
                auto res = agentUsesStrictServerSelect(profile.driver)
                    ? queryAgentServer(*db, profile, requestedSchema, statement, limit, deadline.token, transactionOpen)
                    : queryGenericSqlServer(*db, profile, requestedSchema, statement, limit, deadline.token, transactionOpen);
                if (res && maskingPtr)
                    maskAgentResultJson(res.data, *maskingPtr);
                return res;
            };
            if (statements.size() == 1)
                return executeRead(statements.front(), pin);
            QJsonArray results;
            for (const auto &statement : statements) {
                if (deadline.token->load())
                    return failure("TIMEOUT", "The read-only query exceeded its time limit.");
                auto result = executeRead(statement, pin || !results.isEmpty());
                if (!result.code.isEmpty()) {
                    result.message = QStringLiteral("SQL %1 · %2").arg(results.size() + 1).arg(result.message);
                    return result;
                }
                results.append(result.data);
            }
            return {QJsonObject{{"results", results}}, {}, {}};
        } catch (const std::exception &error) {
            if (deadline.token->load())
                return failure("TIMEOUT", "The read-only query exceeded its time limit.");
            return failure("QUERY_FAILED", QString::fromUtf8(error.what()).left(600));
        }
    }

    bool readingObjectCatalog = false;
    try {
        auto owned = pin ? nullptr : connectDatabase(profile);
        auto *db = pin ? session->handle.get() : owned.get();
        if (catalog) {
            CatalogNode node;
            node.kind = args.value("nodeKind").toString("connection");
            node.database = profile.database;
            node.schema = requestedSchema;
            node.name = args.value("nodeName").toString();
            node.object = args.value("nodeObject").toString(node.name);
            node.key = args.value("nodeKey").toString();
            if (node.kind == "database" && !node.name.isEmpty())
                node.database = node.name;
            if (node.kind == "schema" && !node.name.isEmpty())
                node.schema = node.name;
            const auto res = loadCatalog(*db, profile, node, deadline.token);
            if (res.cancelled || deadline.token->load())
                return failure("TIMEOUT", "Catalog browsing exceeded its time limit.");
            if (!res.error.isEmpty())
                return failure("CATALOG_ERROR", res.error.left(600));
            const auto filter = args.value("filter").toString();
            const int limit = args.value("limit").toInt(100);
            QJsonArray nodes;
            bool truncated = res.truncated;
            for (const auto &entry : res.nodes) {
                if (!filter.isEmpty() && !entry.name.contains(filter, Qt::CaseInsensitive))
                    continue;
                if (nodes.size() >= limit) {
                    truncated = true;
                    break;
                }
                QJsonObject item{
                    {"kind", entry.kind},
                    {"name", entry.name},
                    {"database", isFileDatabase(profile.driver) ? QFileInfo(entry.database).fileName() : entry.database},
                    {"schema", entry.schema},
                    {"object", entry.object},
                    {"expandable", entry.expandable}
                };
                if (!entry.key.isEmpty()) item.insert("key", entry.key);
                if (!entry.detail.isEmpty()) item.insert("detail", entry.detail.left(512));
                if (!entry.comment.isEmpty()) item.insert("comment", entry.comment.left(512));
                if (!entry.tableProperties.isEmpty())
                    item.insert("properties", QJsonObject::fromVariantMap(entry.tableProperties));
                nodes.append(item);
            }
            return {QJsonObject{
                {"serverVersion", res.serverVersion.isEmpty() ? db->serverVersion() : res.serverVersion},
                {"nodes", nodes},
                {"truncated", truncated}
            }, {}, {}};
        }
        if (schemas) {
            if (agentUsesPostgresSql(profile.driver))
                return readAgentSchemaCatalog(*db, profile.driver, requestedSchema, args.value("filter").toString(),
                                              args.value("limit").toInt(50), deadline.token);
            return readAgentGenericSchemaCatalog(*db, profile, requestedSchema, args.value("filter").toString(),
                                                 args.value("limit").toInt(50), deadline.token);
        }
        if (ddl) {
            const auto objectName = args.value("object").toString();
            const auto kind = args.value("kind").toString("table");
            const auto ddlType = args.value("ddlType").toString("create");
            if (ddlType != "create" && ddlType != "drop")
                return failure("INVALID_ARGUMENTS", "Choose 'create' or 'drop' for ddlType.");
            CatalogNode node;
            node.kind = kind;
            node.name = node.object = objectName;
            node.database = profile.database;
            node.schema = requestedSchema;
            if (node.schema.isEmpty()) {
                if (profile.driver == DatabaseKind::SQLite) node.schema = "main";
                else if (agentUsesPostgresSql(profile.driver)) node.schema = "public";
            }
            QString sqlText;
            QJsonArray properties;
            QString warning;
            bool incomplete = false;
            try {
                const auto details = readCatalogObjectDetails(*db, profile, node, deadline.token);
                if (!details.cancelled && details.error.isEmpty()) {
                    sqlText = details.sql;
                    warning = details.warning;
                    incomplete = details.incompleteDefinition;
                    for (const auto &prop : details.properties)
                        properties.append(QJsonObject{{"name", prop.first}, {"value", prop.second}});
                }
            } catch (const std::exception &) {}
            if (ddlType == "drop" || (ddlType == "create" && sqlText.isEmpty())) {
                try {
                    const auto readDdl = readCatalogDdl(*db, profile, node,
                                                        ddlType == "drop" ? CatalogDdl::Drop : CatalogDdl::Create,
                                                        deadline.token);
                    if (!readDdl.isEmpty())
                        sqlText = readDdl;
                } catch (const std::exception &) {}
            }
            if (sqlText.isEmpty() && ddlType == "create" && supportsSourceDesign(profile.driver, kind)) {
                try {
                    const auto source = readSourceDefinition(*db, profile, node, deadline.token);
                    if (!source.sql.isEmpty())
                        sqlText = source.sql;
                } catch (const std::exception &) {}
            }
            if (deadline.token->load())
                return failure("TIMEOUT", "DDL inspection exceeded its time limit.");
            if (sqlText.isEmpty() && properties.isEmpty())
                return failure("DDL_UNAVAILABLE", "Could not generate DDL or inspect properties for this object.");
            QJsonObject out{
                {"object", objectName},
                {"kind", kind},
                {"schema", node.schema},
                {"ddlType", ddlType},
                {"sql", sqlText},
                {"properties", properties},
                {"incompleteDefinition", incomplete}
            };
            if (!warning.isEmpty())
                out.insert("warning", warning.left(512));
            return {out, {}, {}};
        }
        if (dependencies) {
            CatalogNode node;
            const auto objectName = args.value("object").toString();
            const bool completeGraph = objectName.isEmpty();
            node.kind = completeGraph ? QStringLiteral("database") : args.value("kind").toString("table");
            node.name = node.object = completeGraph ? profile.database : objectName;
            node.database = profile.database;
            node.schema = requestedSchema;
            if (!completeGraph && node.schema.isEmpty()) {
                if (profile.driver == DatabaseKind::SQLite) node.schema = "main";
                else if (agentUsesPostgresSql(profile.driver)) node.schema = "public";
            }
            const auto depResult = readCatalogDependencies(*db, profile, node, completeGraph, deadline.token);
            if (depResult.cancelled || deadline.token->load())
                return failure("TIMEOUT", "Dependency inspection exceeded its time limit.");
            if (!depResult.error.isEmpty())
                return failure("DEPENDENCY_ERROR", depResult.error.left(600));
            const int limit = args.value("limit").toInt(100);
            QJsonArray edges;
            bool truncated = depResult.truncated;
            const auto encodeObj = [&](const CatalogDependencyObject &obj) {
                QJsonObject out{
                    {"kind", obj.kind},
                    {"name", obj.object},
                    {"schema", obj.schema},
                    {"database", isFileDatabase(profile.driver) ? QFileInfo(obj.database).fileName() : obj.database}
                };
                if (!obj.container.isEmpty()) out.insert("container", obj.container);
                if (!obj.detail.isEmpty()) out.insert("detail", obj.detail.left(256));
                return out;
            };
            for (const auto &edge : depResult.edges) {
                if (edges.size() >= limit) {
                    truncated = true;
                    break;
                }
                edges.append(QJsonObject{
                    {"dependent", encodeObj(edge.dependent)},
                    {"referenced", encodeObj(edge.referenced)}
                });
            }
            QJsonObject out{
                {"edges", edges},
                {"metadata", depResult.metadata},
                {"truncated", truncated}
            };
            if (!depResult.warning.isEmpty())
                out.insert("warning", depResult.warning.left(512));
            return {out, {}, {}};
        }
        if (sample) {
            const std::optional<PiiMaskingConfig> masking =
                preferences.maskSensitiveResults ? std::optional<PiiMaskingConfig>(loadAgentPiiMaskingConfig(workspace))
                                                 : std::nullopt;
            return sampleAgentTableWithMasking(*db, profile, args, deadline.token, pin,
                                               masking ? &*masking : nullptr);
        }
        const auto schema = args.value("schema").toString();
        const auto filter = args.value("filter").toString();
        const auto kind = tableObjects ? QString{} : args.value("kind").toString();
        readingObjectCatalog = true;
        MetadataSnapshot snapshot;
        bool useCatalogFallback = commandDriver;
        if (!useCatalogFallback) {
            try {
                snapshot = collectMetadata(*db, profile, schema, deadline.token);
            } catch (const std::exception &) {
                if (objects && !context)
                    useCatalogFallback = true;
                else
                    throw;
            }
        }
        if (deadline.token->load())
            return failure("TIMEOUT", "Schema inspection exceeded its time limit.");
        const auto limit = args.value("limit").toInt(context ? 12 : 50);
        if (useCatalogFallback && objects && !context) {
            CatalogNode scopeNode;
            scopeNode.database = profile.database;
            scopeNode.schema = schema;
            scopeNode.kind = !schema.isEmpty() ? QStringLiteral("schema") :
                             !profile.database.isEmpty() ? QStringLiteral("database") : QStringLiteral("connection");
            scopeNode.name = !schema.isEmpty() ? schema : profile.database;
            auto top = loadCatalog(*db, profile, scopeNode, deadline.token);
            if (!top.error.isEmpty() && scopeNode.kind != "connection") {
                scopeNode.kind = "connection";
                scopeNode.name.clear();
                top = loadCatalog(*db, profile, scopeNode, deadline.token);
            }
            if (top.cancelled || deadline.token->load())
                return failure("TIMEOUT", "Schema inspection exceeded its time limit.");
            QJsonArray listedObjects;
            bool truncated = top.truncated;
            auto appendNodes = [&](const QVector<CatalogNode> &nodes) {
                for (const auto &entry : nodes) {
                    if (entry.kind == "note") continue;
                    if (kind.isEmpty() ? (entry.kind == "tables" || entry.kind == "views" || entry.kind == "collections")
                                       : entry.kind.compare(kind, Qt::CaseInsensitive) != 0)
                        continue;
                    if (!filter.isEmpty() && !entry.name.contains(filter, Qt::CaseInsensitive))
                        continue;
                    if (listedObjects.size() >= limit) {
                        truncated = true;
                        break;
                    }
                    listedObjects.append(QJsonObject{
                        {"schema", entry.schema}, {"name", entry.name}, {"kind", entry.kind},
                        {"detail", entry.detail.left(512)}
                    });
                }
            };
            for (const auto &entry : top.nodes) {
                if (entry.kind == "tables" || entry.kind == "views" || entry.kind == "collections" ||
                    entry.kind == "functions" || entry.kind == "procedures" ||
                    (!kind.isEmpty() && entry.kind.compare(kind + "s", Qt::CaseInsensitive) == 0)) {
                    const auto children = loadCatalog(*db, profile, entry, deadline.token);
                    if (!children.cancelled && children.error.isEmpty())
                        appendNodes(children.nodes);
                    truncated |= children.truncated;
                }
            }
            if (listedObjects.isEmpty())
                appendNodes(top.nodes);
            return {QJsonObject{{"objects", listedObjects}, {"truncated", truncated}}, {}, {}};
        }
        int budget = 96000;
        const auto objectName = args.value("object").toString();
        const MetadataObject *match = nullptr;
        QJsonArray objects;
        bool truncated = false;
        for (const auto &object : snapshot.objects) {
            if ((kind.isEmpty() ? !isRelation(object.kind) : object.kind.compare(kind, Qt::CaseInsensitive) != 0) ||
                (!schema.isEmpty() && object.schema != schema) ||
                (!filter.isEmpty() && !object.name.contains(filter, Qt::CaseInsensitive)))
                continue;
            if (describe || tableObjects) {
                if (object.name != objectName)
                    continue;
                if (match)
                    return failure("AMBIGUOUS_OBJECT", "More than one schema has this name. Specify the schema returned by quesail_objects.");
                match = &object;
            } else if (objects.size() < limit) {
                auto item = agentMetadataObject(object, context);
                if (context) {
                    const auto size = QJsonDocument(item).toJson(QJsonDocument::Compact).size();
                    if (size > budget) {
                        truncated = true;
                        break;
                    }
                    budget -= size;
                }
                objects.append(item);
            } else {
                truncated = true;
                break;
            }
        }
        if (describe || tableObjects) {
            if (!match)
                return failure("OBJECT_NOT_FOUND", "Use quesail_objects to obtain the exact schema and table or view name.");
            if (tableObjects) {
                const auto group = args.value("kind").toString();
                if (!QStringList{"indexes", "triggers", "primaryKeys", "foreignKeys", "uniqueKeys", "checks"}.contains(group))
                    return failure("INVALID_ARGUMENTS", "Choose an index, trigger or constraint catalog.");
                CatalogNode table;
                table.kind = match->kind;
                table.name = table.object = match->name;
                table.schema = match->schema;
                table.database = resolvedDatabase;
                const auto folders = loadCatalog(*db, profile, table, deadline.token);
                const auto folder = std::find_if(folders.nodes.cbegin(), folders.nodes.cend(),
                    [&group](const auto &node) { return node.kind == group; });
                if (deadline.token->load() || folders.cancelled)
                    return failure("TIMEOUT", "The catalog read exceeded its time limit.");
                if (!folders.error.isEmpty())
                    return failure("DATABASE_ERROR", folders.error.left(600));
                if (folder == folders.nodes.cend())
                    return failure("CATALOG_UNSUPPORTED", "This driver and object do not expose the requested catalog.");
                const auto entries = loadCatalog(*db, profile, *folder, deadline.token);
                if (deadline.token->load() || entries.cancelled)
                    return failure("TIMEOUT", "The catalog read exceeded its time limit.");
                if (!entries.error.isEmpty())
                    return failure("DATABASE_ERROR", entries.error.left(600));
                for (const auto &entry : entries.nodes) {
                    if (objects.size() >= limit)
                        break;
                    objects.append(QJsonObject{{"name", entry.name.left(256)}, {"kind", entry.kind}, {"detail", entry.detail.left(512)}});
                }
                return {QJsonObject{{"objects", objects}, {"truncated", entries.truncated || entries.nodes.size() > limit}}, {}, {}};
            }
            auto object = agentMetadataObject(*match, true);
            object.insert("columnsComplete", snapshot.columnsComplete);
            return {object, {}, {}};
        }
        return {QJsonObject{{context ? "context" : "objects", objects}, {"truncated",
                    truncated || !snapshot.tablesComplete || (context && !snapshot.columnsComplete)}}, {}, {}};
    } catch (const std::exception &error) {
        if (deadline.token->load())
            return failure("TIMEOUT", "Database inspection exceeded its time limit.");
        if (readingObjectCatalog)
            return failure("CATALOG_ERROR", "数据库连接已建立，对象目录读取失败。");
        return failure("DATABASE_ERROR", databaseError(error));
    }
}

bool validateAgentConnectionCredentials(const ConnectionProfile &profile, QString *errorReason) {
    if (profile.driver == DatabaseKind::SQLite || profile.driver == DatabaseKind::DuckDb ||
        profile.credentialSource == CredentialSource::Passwordless) {
        return true;
    }
    const bool expectsStoredSecret = profile.savePassword ||
        profile.credentialSource == CredentialSource::SystemStore ||
        profile.credentialSource == CredentialSource::LocalEncrypted;
    if (expectsStoredSecret && profile.password.isEmpty()) {
        if (errorReason) {
            *errorReason = QStringLiteral(
                "Saved credentials were not loaded into the runtime session; refusing to connect with an empty password.");
        }
        return false;
    }
    return true;
}

QJsonObject buildMcpQueryStructuredContent(const QueryResult &result,
                                             const QString &nextCursor,
                                             int maxPreviewRows) {
    const int cappedLimit = qBound(1, maxPreviewRows, 10000);
    QJsonArray colsJson;
    for (const QString &c : result.columns)
        colsJson.append(c);
    QJsonArray typesJson;
    for (const QString &t : result.columnTypes)
        typesJson.append(t);

    const int totalRows = result.rows.size();
    const int previewCount = qMin(totalRows, cappedLimit);
    QJsonArray rowsJson;
    for (int r = 0; r < previewCount; ++r) {
        QJsonArray rowArr;
        for (const QVariant &cell : result.rows.at(r)) {
            if (!cell.isValid() || cell.isNull())
                rowArr.append(QJsonValue::Null);
            else if (cell.userType() == QMetaType::QByteArray)
                rowArr.append(QStringLiteral("0x") + QString::fromLatin1(cell.toByteArray().left(256).toHex()));
            else
                rowArr.append(QJsonValue::fromVariant(cell));
        }
        rowsJson.append(rowArr);
    }

    const QString trimmedCursor = nextCursor.trimmed();
    const bool truncated = result.truncated || totalRows > previewCount;
    const bool hasMore = truncated || !trimmedCursor.isEmpty();

    QJsonObject out;
    out.insert(QStringLiteral("columns"), colsJson);
    out.insert(QStringLiteral("columnTypes"), typesJson);
    out.insert(QStringLiteral("rows"), rowsJson);
    out.insert(QStringLiteral("rowCount"), totalRows);
    out.insert(QStringLiteral("returnedRows"), previewCount);
    out.insert(QStringLiteral("affectedRows"), static_cast<double>(result.affectedRows));
    out.insert(QStringLiteral("elapsedMs"), static_cast<double>(result.elapsedMs));
    out.insert(QStringLiteral("truncated"), truncated);
    out.insert(QStringLiteral("hasMore"), hasMore);
    if (!trimmedCursor.isEmpty())
        out.insert(QStringLiteral("nextCursor"), trimmedCursor);
    if (!result.error.isEmpty())
        out.insert(QStringLiteral("error"), result.error);
    return out;
}

EditorAssistantContext buildBoundedEditorAssistantContext(const QString &fullSql,
                                                          const QString &selectedSql,
                                                          const QString &database,
                                                          const QString &schema,
                                                          const QString &terminalOutput,
                                                          int maxSqlChars,
                                                          int maxTerminalChars) {
    EditorAssistantContext ctx;
    ctx.database = database.trimmed();
    ctx.schema = schema.trimmed();

    const int sqlCap = qBound(256, maxSqlChars, 65536);
    const int termCap = qBound(256, maxTerminalChars, 32768);

    if (fullSql.size() > sqlCap) {
        ctx.activeSql = fullSql.left(sqlCap);
        ctx.truncated = true;
    } else {
        ctx.activeSql = fullSql;
    }

    if (selectedSql.size() > sqlCap) {
        ctx.selectedSql = selectedSql.left(sqlCap);
        ctx.truncated = true;
    } else {
        ctx.selectedSql = selectedSql;
    }

    QString cleanedTerm = terminalOutput;
    static const QRegularExpression ansiRe(QStringLiteral("\\x1B\\[[0-9;?]*[A-Za-z]"));
    cleanedTerm.remove(ansiRe);
    if (cleanedTerm.size() > termCap) {
        ctx.terminalExcerpt = cleanedTerm.right(termCap);
        ctx.truncated = true;
    } else {
        ctx.terminalExcerpt = cleanedTerm;
    }
    return ctx;
}

bool agentProposeActionOnly(const QJsonObject &policy) {
    return policy.value(QStringLiteral("proposeActionOnly")).toBool(false);
}

void setAgentProposeActionOnly(QJsonObject &policy, bool enabled) {
    policy.insert(QStringLiteral("proposeActionOnly"), enabled);
}

bool agentToolRequiresUserApproval(const QJsonObject &policy,
                                   const QString &toolName,
                                   DatabaseKind driver,
                                   const QString &sql) {
    if (agentProposeActionOnly(policy) && !toolName.trimmed().isEmpty())
        return true;
    if (isAgentWriteTool(toolName) && agentRequireWriteConfirmation(policy))
        return true;
    const QString trimmedSql = sql.trimmed();
    if (!trimmedSql.isEmpty())
        return assessAgentSqlWriteRisk(driver, trimmedSql).requiresConfirmation;
    return false;
}

McpConnectionPermissionLevel resolveMcpPermissionForConnection(
    const QHash<QString, McpConnectionPermissionLevel> &perConnectionPolicy,
    const QString &profileId,
    McpConnectionPermissionLevel defaultLevel) {
    const QString id = profileId.trimmed();
    if (id.isEmpty())
        return McpConnectionPermissionLevel::Deny;
    if (perConnectionPolicy.contains(id))
        return perConnectionPolicy.value(id);
    return defaultLevel;
}

QJsonObject ensureMcpToolDefinitionCompatibility(QJsonObject toolSchema,
                                                 bool readOnlyHint) {
    if (!toolSchema.contains(QStringLiteral("inputSchema"))) {
        QJsonObject emptySchema;
        emptySchema.insert(QStringLiteral("type"), QStringLiteral("object"));
        emptySchema.insert(QStringLiteral("properties"), QJsonObject{});
        toolSchema.insert(QStringLiteral("inputSchema"), emptySchema);
    }
    if (!toolSchema.contains(QStringLiteral("resultType"))) {
        toolSchema.insert(QStringLiteral("resultType"), QStringLiteral("json"));
    }
    QJsonObject annotations = toolSchema.value(QStringLiteral("annotations")).toObject();
    if (!annotations.contains(QStringLiteral("readOnlyHint")))
        annotations.insert(QStringLiteral("readOnlyHint"), readOnlyHint);
    toolSchema.insert(QStringLiteral("annotations"), annotations);
    return toolSchema;
}

QJsonObject buildMcpToolStructuredEnvelope(const QString &toolName,
                                           const QJsonValue &payload,
                                           bool truncated) {
    QJsonObject structured;
    structured.insert(QStringLiteral("tool"), toolName.trimmed());
    structured.insert(QStringLiteral("truncated"), truncated);
    structured.insert(QStringLiteral("data"), payload);
    QJsonObject envelope;
    envelope.insert(QStringLiteral("structuredContent"), structured);
    return envelope;
}

bool isStrictlyReadOnlyMcpQueryToolCall(const QString &sql) {
    QString s = sql.trimmed();
    while (s.endsWith(QLatin1Char(';')))
        s.chop(1);
    s = s.trimmed();
    if (s.isEmpty())
        return false;
    bool inSingle = false;
    bool inDouble = false;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('\'') && !inDouble) inSingle = !inSingle;
        else if (c == QLatin1Char('"') && !inSingle) inDouble = !inDouble;
        else if (c == QLatin1Char(';') && !inSingle && !inDouble)
            return false; // reject multi-statement
    }
    static const QRegularExpression headRe(
        QStringLiteral("^\\s*(SELECT|SHOW|DESCRIBE|DESC|EXPLAIN|WITH)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (!headRe.match(s).hasMatch())
        return false;
    static const QRegularExpression writeRe(
        QStringLiteral("\\b(?:INSERT|UPDATE|DELETE|DROP|ALTER|CREATE|TRUNCATE|GRANT|REVOKE|MERGE|INTO\\s+OUTFILE|COPY\\b.*\\bTO)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return !writeRe.match(s).hasMatch();
}

bool validateMcpQueryDatabaseScope(const QString &sql,
                                   const QString &allowedDatabase,
                                   QString *offendingDatabase) {
    const QString allowed = allowedDatabase.trimmed();
    if (allowed.isEmpty())
        return true;

    // Collect CTE names and alias names so cte_name.col / alias.col never triggers DATABASE_OUT_OF_SCOPE
    QSet<QString> localNames;
    static const QRegularExpression cteRe(
        QStringLiteral("(?:\\bWITH\\s+|,)\\s*(?:RECURSIVE\\s+)?\"?([A-Za-z_][A-Za-z0-9_$]*)\"?\\s+AS\\s*\\("),
        QRegularExpression::CaseInsensitiveOption);
    auto cteIt = cteRe.globalMatch(sql);
    while (cteIt.hasNext())
        localNames.insert(cteIt.next().captured(1).toLower());

    // Only check three-part db.schema.table or two-part FROM/JOIN db.table when not matching local alias/CTE or allowed DB
    static const QRegularExpression threePartRe(
        QStringLiteral("\\bFROM\\s+\"?([A-Za-z_][A-Za-z0-9_$]*)\"?\\.\"?([A-Za-z_][A-Za-z0-9_$]*)\"?\\.\"?([A-Za-z_][A-Za-z0-9_$]*)\"?|\\bJOIN\\s+\"?([A-Za-z_][A-Za-z0-9_$]*)\"?\\.\"?([A-Za-z_][A-Za-z0-9_$]*)\"?\\.\"?([A-Za-z_][A-Za-z0-9_$]*)\"?"),
        QRegularExpression::CaseInsensitiveOption);
    auto tpIt = threePartRe.globalMatch(sql);
    while (tpIt.hasNext()) {
        const auto m = tpIt.next();
        const QString dbRef = !m.captured(1).isEmpty() ? m.captured(1) : m.captured(4);
        if (!dbRef.isEmpty() && dbRef.compare(allowed, Qt::CaseInsensitive) != 0 &&
            !localNames.contains(dbRef.toLower())) {
            if (offendingDatabase)
                *offendingDatabase = dbRef;
            return false;
        }
    }
    return true;
}

bool mcpSilentModeMustStillRequireApproval(bool silentModeEnabled,
                                           bool approvalRequiredForUnsafe,
                                           const QString &sql) {
    Q_UNUSED(silentModeEnabled);
    if (!approvalRequiredForUnsafe)
        return false;
    return !isStrictlyReadOnlyMcpQueryToolCall(sql);
}

int clampMcpQueryMaxRows(int requestedRows, int defaultRows, int hardMaxRows) {
    const int hardMax = qBound(10, hardMaxRows, 10000);
    const int def = qBound(1, defaultRows, hardMax);
    if (requestedRows <= 0)
        return def;
    return qBound(1, requestedRows, hardMax);
}

QString resolveMcpTargetConnectionId(const QString &requestedConnectionRef,
                                     const QVector<QPair<QString, QString>> &idAndNamePairs) {
    const QString ref = requestedConnectionRef.trimmed();
    if (ref.isEmpty())
        return {};
    for (const auto &pair : idAndNamePairs) {
        if (pair.first.trimmed() == ref)
            return pair.first.trimmed();
    }
    for (const auto &pair : idAndNamePairs) {
        if (pair.second.trimmed().compare(ref, Qt::CaseInsensitive) == 0)
            return pair.first.trimmed();
    }
    return {};
}

McpAuthReadiness evaluateMcpConnectionAuthReadiness(DatabaseKind kind,
                                                    CredentialSource credSource,
                                                    bool hasResolvedPassword) {
    McpAuthReadiness res;
    if (kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb ||
        credSource == CredentialSource::Passwordless) {
        res.ready = true;
        return res;
    }
    if (!hasResolvedPassword) {
        res.ready = false;
        res.reason = QStringLiteral("连接未解锁或缺少已保存密码；若服务端允许免密登录，请在连接配置中显式开启无密码模式。");
        return res;
    }
    res.ready = true;
    return res;
}
}
