#include "cassandra_tracing.hpp"
#include "extended_drivers.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/firebird_embedded.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/i18n.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/driver_isolation.hpp"
#include "quesail/driver_plugin_registry.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/http_services.hpp"
#include "quesail/questdb.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/object_storage.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "quesail/manticore.hpp"
#include "quesail/catalog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/cloud_auth.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "quesail/http_tunnel.hpp"
#include "quesail/session_reconnect.hpp"
#include "quesail/sql.hpp"
#include "client_codec.hpp"
#include "database_bulk_ingest.hpp"
#include "database_server_output.hpp"
#include "parameter_markers.hpp"
#include "sqlite_runtime.hpp"
#include "sqlcipher_driver.hpp"
#ifdef QUESAIL_HAS_JDBC
#include "../drivers/jdbc_bridge.hpp"
#endif
#include <QElapsedTimer>
#include <QFileInfo>
#include <type_traits>
#include <QThread>
#include <QFile>
#include <QHostInfo>
#include <QHostAddress>
#include <QRegularExpression>
#include <sqlite3.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <mutex>
#include <QHash>
#include <QScopeGuard>
#include <QSet>
#ifdef QUESAIL_HAS_POSTGRES
#include <libpq-fe.h>
#endif
#ifdef QUESAIL_HAS_MYSQL
#include "socket_options.hpp"
#include "mysql_server_error.hpp"
#include <mysql.h>
#if defined(QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API) && !defined(MARIADB_BASE_VERSION)
#include "mysql_native_auth.hpp"
#include <mysql/client_plugin.h>
#endif
#ifdef QUESAIL_MYSQL_HAS_SSL_SESSION_DATA
#include <openssl/ssl.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#endif
#endif

namespace quesail {
NamespaceResult Database::dropDb2Schema(const QString&, const Cancellation&) {
    return {"此驱动未提供 Db2 Schema 级联删除"};
}

void configureSqliteCompiler(sql::compiler::LanguageOptions &options) {
    struct JsonModules {
        std::optional<bool> text;
        std::optional<bool> binary;
    };
    static const auto modules = [] {
        JsonModules result;
        sqlite3 *db = nullptr;
        if (sqlite3_open(":memory:", &db) == SQLITE_OK) {
            const auto available = [db](const char *sql) {
                sqlite3_stmt *statement = nullptr;
                const int status = sqlite3_prepare_v2(db, sql, -1, &statement, nullptr);
                sqlite3_finalize(statement);
                return status == SQLITE_OK;
            };
            result.text = available("SELECT 1 FROM json_each('[]'), json_tree('[]')");
            result.binary = available("SELECT 1 FROM jsonb_each('[]'), jsonb_tree('[]')");
        }
        sqlite3_close(db);
        return result;
    }();
    options.sqliteVersionNumber = sqlite3_libversion_number();
    options.sqliteTextJsonWalk = modules.text;
    options.sqliteBinaryJsonWalk = modules.binary;
}

#ifdef QUESAIL_HAS_SQLSERVER
std::unique_ptr<Database> connectSqlServer(const ConnectionProfile&);
QString microsoftOdbcDriver(SqlServerOdbcDriver);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
static QString microsoftOdbcDriver(SqlServerOdbcDriver p){return DriverPluginRegistry::instance().sqlServerOdbcDriver(p);}
static std::unique_ptr<Database> connectSqlServer(const ConnectionProfile& p){QString e;if(auto d=DriverPluginRegistry::instance().createDatabase(p,&e))return d;throw std::runtime_error((e.isEmpty()?QStringLiteral("未找到 SQL Server ODBC 驱动插件"):e).toStdString());}
#endif
#ifdef QUESAIL_HAS_ORACLE
std::unique_ptr<Database> connectOracle(const ConnectionProfile&);
#endif
QueryResult Database::transaction(TransactionAction action,const Cancellation& cancel){return execute(action==TransactionAction::Begin?"BEGIN":action==TransactionAction::Commit?"COMMIT":"ROLLBACK",{},cancel);}
QueryResult Database::executeDefinition(const QString& query,QueryLimits limits,const Cancellation& cancel,
                                        const QVector<QVariant>& values) {
    const bool previous=definitionMode_;definitionMode_=true;
    try{auto result=values.isEmpty()?execute(query,limits,cancel):executeBound(query,values,limits,cancel);definitionMode_=previous;return result;}catch(...){definitionMode_=previous;throw;}
}
QueryResult Database::executeWithPreview(const QString &query, const QVector<QVariant> *parameters,
                                         QueryLimits limits, const Cancellation &cancel, Preview preview) {
    preview_ = std::move(preview);
    const auto reset = qScopeGuard([this] { preview_ = {}; });
    return parameters ? executeBound(query, *parameters, limits, cancel) : execute(query, limits, cancel);
}

QString effectiveMySqlTextCodecName(const ConnectionProfile &p) {
    const QString overrideEncoding = p.advanced.clientTextEncoding.trimmed();
    return overrideEncoding.isEmpty() ? connectionCharset(p) : overrideEncoding;
}

QString normalizeSqliteDatabasePath(const QString &rawPath) {
    if (rawPath.contains(QChar::Null))
        throw std::runtime_error("SQLite 数据库路径包含无效空字符");

    const QString trimmed = rawPath.trimmed();
    QString body;

    const auto stripPrefix = [&](const QLatin1String &prefix) -> bool {
        if (trimmed.startsWith(prefix, Qt::CaseInsensitive)) {
            body = trimmed.mid(prefix.size());
            return true;
        }
        return false;
    };

    if (!stripPrefix(QLatin1String("wsl://")) &&
        !stripPrefix(QLatin1String("\\\\wsl$\\")) &&
        !stripPrefix(QLatin1String("\\\\wsl.localhost\\")) &&
        !stripPrefix(QLatin1String("//wsl$/")) &&
        !stripPrefix(QLatin1String("//wsl.localhost/"))) {
        if (trimmed.compare(QLatin1String("\\\\wsl$"), Qt::CaseInsensitive) == 0 ||
            trimmed.compare(QLatin1String("\\\\wsl.localhost"), Qt::CaseInsensitive) == 0 ||
            trimmed.compare(QLatin1String("//wsl$"), Qt::CaseInsensitive) == 0 ||
            trimmed.compare(QLatin1String("//wsl.localhost"), Qt::CaseInsensitive) == 0) {
            throw std::runtime_error("WSL SQLite 路径必须包含发行版名称与文件绝对路径");
        }
        return rawPath;
    }

    body.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const int slashIdx = body.indexOf(QLatin1Char('/'));
    if (slashIdx <= 0)
        throw std::runtime_error("WSL SQLite 路径必须包含发行版名称与文件绝对路径");

    const QString distro = body.left(slashIdx);
    const QString innerPath = body.mid(slashIdx + 1);

    const auto hasControlChars = [](const QString &value) {
        for (const QChar ch : value) {
            const ushort code = ch.unicode();
            if (code < 0x20 || code == 0x7f)
                return true;
        }
        return false;
    };

    if (distro.isEmpty() || distro == QLatin1String(".") || distro == QLatin1String("..") ||
        hasControlChars(distro)) {
        throw std::runtime_error("WSL 发行版名称无效");
    }
    for (const QChar ch : distro) {
        if (ch == QLatin1Char(':') || ch == QLatin1Char('*') || ch == QLatin1Char('?') ||
            ch == QLatin1Char('"') || ch == QLatin1Char('<') || ch == QLatin1Char('>') ||
            ch == QLatin1Char('|')) {
            throw std::runtime_error("WSL 发行版名称包含非法字符");
        }
    }

    if (innerPath.isEmpty() || innerPath.endsWith(QLatin1Char('/')) || hasControlChars(innerPath))
        throw std::runtime_error("WSL SQLite 路径缺少有效的目标文件路径");

    const QStringList rawSegments = innerPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList cleanSegments;
    cleanSegments.reserve(rawSegments.size());
    for (const QString &seg : rawSegments) {
        if (seg == QLatin1String(".."))
            throw std::runtime_error("WSL SQLite 路径不允许包含 '..' 上级目录跳转");
        if (seg == QLatin1String("."))
            continue;
        cleanSegments << seg;
    }
    if (cleanSegments.isEmpty())
        throw std::runtime_error("WSL SQLite 路径缺少有效的目标文件路径");

#ifdef Q_OS_WIN
    return QStringLiteral("\\\\wsl.localhost\\") + distro + QLatin1Char('\\') + cleanSegments.join(QLatin1Char('\\'));
#else
    return QStringLiteral("/wsl.localhost/") + distro + QLatin1Char('/') + cleanSegments.join(QLatin1Char('/'));
#endif
}

namespace detail { void collectFileDbStorageSnapshot(Database &, const ConnectionProfile &, const Cancellation &, DatabaseStorageSnapshot &); }
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toUtf8().constData()); }
struct Collector {
    QueryResult result;
    QueryLimits limits;
    const ClientCodec* codec=nullptr;
    const std::function<void(const QueryResult &)> *preview = nullptr;
    explicit Collector(QueryLimits l,const ClientCodec* encoding=nullptr) : limits(l),codec(encoding) {
        if (!l.isValid())
            fail(QStringLiteral("%1 (%2)").arg(QStringLiteral("结果缓存限制无效"), l.validationDetail()));
    }
    QVariant text(const char* data, qsizetype size) {
        if (!data) return {};
        auto count = std::min<qsizetype>(size, limits.maxCellBytes);
        if (limits.rejectInvalidTextEncoding && count == size) {
            static const ClientCodec utf8;
            return (codec ? *codec : utf8).decodeStrict(data, count);
        }
        const bool truncated = count < size;
        if (truncated && (!codec || codec->isUtf8()))
            count = static_cast<qsizetype>(snapUtf8TruncateLength(data, static_cast<size_t>(size), static_cast<size_t>(count)));
        auto value = codec ? codec->decode(data, count) : QString::fromUtf8(data, count);
        if (truncated) { value += QStringLiteral("… [已截断]"); result.cellTruncated = true; }
        return value;
    }
    bool wantsRow() const { return !result.truncated; }
    bool add(QVector<QVariant> row) {
        qint64 bytes = 64 + row.size() * 48;
        for (auto& value : row) bytes += value.userType() == QMetaType::QByteArray ? value.toByteArray().size() : value.toString().size() * 2;
        if (result.rows.size() >= limits.maxRows || result.cachedBytes + bytes > limits.maxBytes) { result.truncated = true; return false; }
        result.cachedBytes += bytes;
        result.rows.push_back(std::move(row));
        if (preview && *preview)
            (*preview)(result);
        return true;
    }
};
void validate(const QString& query, sql::Dialect dialect,bool definitionMode=false) {
    auto bytes = query.toUtf8(); std::string error;
    if (bytes.contains('\0')) fail("SQL 包含无效的空字符");
    if (definitionMode && sql::isCompoundDefinition(std::string_view(bytes.constData(),bytes.size()),dialect)) return;
    if (!sql::isSingleStatement(std::string_view(bytes.constData(), bytes.size()), dialect, error)) fail(QString::fromStdString(error));
}
class SQLiteDatabase final : public Database, private IStorageInspector, private ITableDesigner, private IBulkIngest {
    sqlite3* db_ = nullptr;
    bool agentRead_ = false;

    static int authorizeAgentRead(void*, int action, const char* object, const char* detail,
                                  const char* database, const char*) {
        switch (action) {
        case SQLITE_SELECT:
        case SQLITE_RECURSIVE:
            return SQLITE_OK;
        case SQLITE_READ:
            // SQLite omits the schema for some implicit reads such as COUNT(*).
            // These connections start with no attached databases and the same
            // authorizer denies ATTACH and every operation on temp.
            return !database || std::strcmp(database, "main") == 0 ? SQLITE_OK : SQLITE_DENY;
        case SQLITE_FUNCTION: {
            static const QSet<QByteArray> allowed{
                "abs", "avg", "cast", "char", "coalesce", "concat", "concat_ws",
                "count", "date", "datetime", "dense_rank", "first_value", "format",
                "glob", "group_concat", "hex", "ifnull", "iif", "instr", "json",
                "json_array", "json_array_length", "json_extract", "json_group_array",
                "json_group_object", "json_object", "json_quote", "json_type",
                "json_valid", "julianday", "lag", "last_value", "lead", "length", "like",
                "lower", "ltrim", "max", "min", "nth_value", "ntile", "nullif",
                "printf", "quote", "rank", "replace", "round", "row_number", "rtrim",
                "strftime", "substr", "substring", "sum", "time", "total", "trim",
                "typeof", "unicode", "unixepoch", "upper", "->", "->>"};
            return detail && allowed.contains(QByteArray(detail).toLower()) ? SQLITE_OK : SQLITE_DENY;
        }
        default:
            Q_UNUSED(object);
            return SQLITE_DENY;
        }
    }

public:
    explicit SQLiteDatabase(const ConnectionProfile& p) {
        // Existing connections never silently create a mistyped path.
        checkUnencryptedHeaderOrThrow(p);
        int flags = 0;
        const QString databasePath = resolveSqliteOpenTarget(p, &flags);
        if (sqlite3_open_v2(databasePath.toUtf8().constData(), &db_, flags, nullptr) != SQLITE_OK) {
            const auto error = QString::fromUtf8(sqlite3_errmsg(db_)); sqlite3_close(db_); db_ = nullptr; fail(error);
        }
        try {
            configureSqliteConnectionSession(db_, p);
        } catch (...) {
            sqlite3_close(db_);
            db_ = nullptr;
            throw;
        }
    }
    TransactionState transactionState()const override{return sqlite3_get_autocommit(db_)?TransactionState::Idle:TransactionState::Active;}
    QString serverVersion() override { return QString::fromUtf8(sqlite3_libversion()); }
    ~SQLiteDatabase() override { if (db_) sqlite3_close(db_); }
    QueryResult execute(const QString& query, QueryLimits limits, const Cancellation& cancel) override { return executeBound(query,{},limits,cancel); }
    QueryResult executeAgentRead(const QString &query, QueryLimits limits, const Cancellation &cancel,
                                 const QVector<QVariant> &parameters) override {
        if (sqlite3_db_readonly(db_, "main") != 1)
            fail("The SQLite connection must be opened read-only.");
        const auto bytes = query.toUtf8();
        const auto parsed = sql::lex(std::string_view(bytes.constData(), bytes.size()), sql::Dialect::SQLite);
        const auto first = std::find_if(parsed.tokens.begin(), parsed.tokens.end(), [](const auto &token) {
            return token.kind != sql::TokenKind::Comment;
        });
        if (!parsed.diagnostics.empty() || first == parsed.tokens.end() ||
            first->kind != sql::TokenKind::Word)
            fail("Expected one SELECT or read-only WITH statement.");
        const auto opening = bytes.mid(first->begin, first->end - first->begin).toUpper();
        if (opening != "SELECT" && opening != "WITH")
            fail("Expected one SELECT or read-only WITH statement.");
        if (sqlite3_db_config(db_, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr) != SQLITE_OK ||
            sqlite3_set_authorizer(db_, authorizeAgentRead, nullptr) != SQLITE_OK)
            fail("Could not enable the SQLite read-only policy.");
        agentRead_ = true;
        const auto reset = qScopeGuard([this] {
            agentRead_ = false;
            sqlite3_set_authorizer(db_, nullptr, nullptr);
        });
        return executeBound(query, parameters, limits, cancel);
    }
    void *queryTrait(DriverTraitId id) override { if (id == DriverTraitId::StorageInspector) return static_cast<IStorageInspector *>(this); if (id == DriverTraitId::TableDesigner) return static_cast<ITableDesigner *>(this); if (id == DriverTraitId::BulkIngest) return static_cast<IBulkIngest *>(this); return nullptr; } BulkIngestFormat preferredBulkIngestFormat() const override { return BulkIngestFormat::TypedRows; } BulkIngestResult ingestRowBatches(const BulkIngestRequest &r, const BulkRowProducer &p, const Cancellation &c) override { return detail::sqliteTightRowIngest(db_, r, p, c); } bool supportsTransactionalDdl() const override { return true; } QString quoteIdentifier(const QString &name) const override { QString s = name; s.replace(QLatin1Char('"'), QStringLiteral("\"\"")); return QLatin1Char('"') + s + QLatin1Char('"'); }
    bool inspectStorageUsage(const StorageInspectionRequest &req, const Cancellation &cancel, DatabaseStorageSnapshot &out) override { detail::collectFileDbStorageSnapshot(*this, req.profile, cancel, out); return true; }
    QueryResult executeBound(const QString& query,const QVector<QVariant>& parameters,QueryLimits limits,const Cancellation& cancel) override {
        validate(query, sql::Dialect::SQLite,definitionMode_); Collector c(limits); c.preview = &preview_;
        const auto bytes = query.toUtf8(); sqlite3_stmt* raw = nullptr;const char* tail=nullptr;
        if (sqlite3_prepare_v3(db_, bytes.constData(), bytes.size(),
                               agentRead_ ? SQLITE_PREPARE_NO_VTAB : 0, &raw, &tail) != SQLITE_OK)
            fail(QString::fromUtf8(sqlite3_errmsg(db_)));
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
        if (!stmt) fail("SQL 没有可运行的内容");
        if (agentRead_ && (!sqlite3_stmt_readonly(stmt.get()) || sqlite3_column_count(stmt.get()) == 0))
            fail("Expected one SELECT or read-only WITH statement.");
        if(tail){auto remainder=QByteArray(tail);auto parsed=sql::lex(std::string_view(remainder.constData(),remainder.size()),sql::Dialect::SQLite);for(auto token:parsed.tokens)if(token.kind!=sql::TokenKind::Comment)fail("一次只能执行一个完整定义");}
        if(sqlite3_bind_parameter_count(stmt.get())!=parameters.size())fail("绑定参数数量不匹配");
        for(int i=0;i<parameters.size();++i) {
            const auto& value=parameters[i];int rc=SQLITE_OK;
            if(!value.isValid() || value.isNull())rc=sqlite3_bind_null(stmt.get(),i+1);
            else if(value.userType()==QMetaType::QByteArray){auto b=value.toByteArray();rc=sqlite3_bind_blob(stmt.get(),i+1,b.constData(),b.size(),SQLITE_TRANSIENT);}
            else if(value.userType()==QMetaType::Double)rc=sqlite3_bind_double(stmt.get(),i+1,value.toDouble());
            else if(value.userType()==QMetaType::Int || value.userType()==QMetaType::LongLong || value.userType()==QMetaType::Bool)rc=sqlite3_bind_int64(stmt.get(),i+1,value.toLongLong());
            else {auto b=value.toString().toUtf8();rc=sqlite3_bind_text(stmt.get(),i+1,b.constData(),b.size(),SQLITE_TRANSIENT);}
            if(rc!=SQLITE_OK)fail(QString::fromUtf8(sqlite3_errmsg(db_)));
        }
        const int count = sqlite3_column_count(stmt.get());
        for (int i = 0; i < count; ++i){c.result.columns << QString::fromUtf8(sqlite3_column_name(stmt.get(), i));const auto* type=sqlite3_column_decltype(stmt.get(),i);c.result.columnTypes<< (type?QString::fromUtf8(type):QString{});}
        sqlite3_progress_handler(db_, 1000, [](void* ptr) { return static_cast<std::atomic_bool*>(ptr)->load() ? 1 : 0; }, cancel.get());
        struct Reset { sqlite3* db; ~Reset() { sqlite3_progress_handler(db, 0, nullptr, nullptr); } } reset{db_};
        int rc = SQLITE_DONE;
        while (!cancel->load() && (rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
            QVector<QVariant> row; row.reserve(count);
            for (int col = 0; col < count; ++col) {
                switch (sqlite3_column_type(stmt.get(), col)) {
                case SQLITE_NULL: row.push_back({}); break;
                case SQLITE_INTEGER: row.push_back(QVariant::fromValue<qlonglong>(sqlite3_column_int64(stmt.get(), col))); break;
                case SQLITE_FLOAT: row.push_back(sqlite3_column_double(stmt.get(), col)); break;
                case SQLITE_BLOB: {
                    const auto size = sqlite3_column_bytes(stmt.get(), col);
                    auto take = std::min(size, limits.maxCellBytes);
                    row.push_back(QByteArray(static_cast<const char*>(sqlite3_column_blob(stmt.get(), col)), take));
                    if (take < size) c.result.cellTruncated = true;
                    break;
                }
                default: row.push_back(c.text(reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), col)), sqlite3_column_bytes(stmt.get(), col)));
                }
            }
            if (!c.add(std::move(row))) break;
        }
        c.result.cancelled = cancel->load() || rc == SQLITE_INTERRUPT;
        if (!c.result.cancelled && !c.result.truncated && rc != SQLITE_DONE) c.result.error = QString::fromUtf8(sqlite3_errmsg(db_));
        if (count == 0 && rc == SQLITE_DONE) c.result.affectedRows = sqlite3_changes64(db_);
        if (c.result.cancelled || !c.result.error.isEmpty()) c.result.rows.clear();
        return c.result;
    }
    QStringList tables() override {
        auto result = execute("SELECT name FROM sqlite_schema WHERE type IN ('table','view') AND name NOT LIKE 'sqlite_%' ORDER BY name LIMIT 1000", {}, cancellation());
        QStringList out; for (const auto& row : result.rows) out << row[0].toString(); return out;
    }
};
#ifdef QUESAIL_HAS_POSTGRES
QString postgresResultType(Oid oid,int modifier) {
    // Built-in OIDs are stable. Extension/domain/composite types keep their OID
    // instead of guessing a name or issuing extra SQL inside the user's transaction.
    switch(oid){
    case 16:return "boolean";case 17:return "bytea";case 18:return "\"char\"";case 19:return "name";
    case 20:return "bigint";case 21:return "smallint";case 23:return "integer";case 25:return "text";case 26:return "oid";
    case 114:return "json";case 142:return "xml";case 700:return "real";case 701:return "double precision";case 790:return "money";
    case 1042:return modifier>=4?QString("character(%1)").arg(modifier-4):"character";
    case 1043:return modifier>=4?QString("varchar(%1)").arg(modifier-4):"varchar";
    case 1082:return "date";case 1083:return "time";case 1114:return "timestamp";case 1184:return "timestamptz";case 1186:return "interval";case 1266:return "timetz";
    case 1560:return "bit";case 1562:return "bit varying";
    case 1700:{
        if (modifier<4) return "numeric";
        const auto packed=modifier-4;
        const auto precision=(packed>>16)&0xffff;
        const auto scale=((packed&0x7ff)^1024)-1024;
        return QStringLiteral("numeric(%1,%2)").arg(precision).arg(scale);
    }
    case 2950:return "uuid";case 3802:return "jsonb";
    case 1000:return "boolean[]";case 1005:return "smallint[]";case 1007:return "integer[]";case 1009:return "text[]";case 1015:return "varchar[]";case 1016:return "bigint[]";case 1021:return "real[]";case 1022:return "double precision[]";case 1231:return "numeric[]";case 2951:return "uuid[]";case 3807:return "jsonb[]";
    default:return QString("OID %1").arg(oid);
    }
}
class PostgresDatabase final : public Database, private ITableDesigner, private IBulkIngest {
    const DatabaseKind driver_;
    const bool streamingReadOnly_;
    PGconn* db_ = nullptr;
    ClientCodec codec_;
    ServerMessageBuffer noticeBuffer_;
    bool collectNotices_ = false;
    QString version_;
    int readTimeout_=0,writeTimeout_=0;
    static void postgresNoticeReceiver(void* arg, const PGresult* res) {
        auto* self = static_cast<PostgresDatabase*>(arg);
        if (!self || !self->collectNotices_) return;
        const QString formatted = detail::postgresNoticeFromResult(res, self->codec_);
        if (!formatted.isEmpty()) self->noticeBuffer_.append(formatted);
    }
    void requestCancel() {
        if (auto* request = PQgetCancel(db_)) { char error[256]; PQcancel(request, error, sizeof error); PQfreeCancel(request); }
    }
public:
    void *queryTrait(DriverTraitId id) override { if (id == DriverTraitId::TableDesigner) return static_cast<ITableDesigner *>(this); if (id == DriverTraitId::BulkIngest) return static_cast<IBulkIngest *>(this); return nullptr; } BulkIngestFormat preferredBulkIngestFormat() const override { return BulkIngestFormat::Csv; } BulkIngestResult ingestCsvStream(const BulkIngestRequest &r, const BulkChunkProducer &p, const Cancellation &c) override { return detail::postgresCopyIn(db_, r, p, c); } bool supportsTransactionalDdl() const override { return true; } QString quoteIdentifier(const QString &name) const override { QString s = name; s.replace(QLatin1Char('"'), QStringLiteral("\"\"")); return QLatin1Char('"') + s + QLatin1Char('"'); }
    explicit PostgresDatabase(const ConnectionProfile& p):driver_(p.driver),streamingReadOnly_(isStreamingSql(p.driver) && p.readOnly),codec_(connectionCharset(p).compare("LATIN1",Qt::CaseInsensitive)==0?"ISO-8859-1":connectionCharset(p)),readTimeout_(p.advanced.readTimeout),writeTimeout_(p.advanced.writeTimeout) {
        const auto hasControlChars = [](const QString &value) {
            for (const QChar ch : value) {
                const ushort code = ch.unicode();
                if (code < 0x20 || code == 0x7f)
                    return true;
            }
            return false;
        };
        QString effectiveUser = p.user;
        QString krb5ConfigPath;
        const bool kerberosAuth = p.cloudAuth.provider == CloudAuthProvider::KerberosGssapi;
        if (kerberosAuth) {
            CloudAuthSpec krbSpec = p.cloudAuth;
            if (krbSpec.endpointHost.trimmed().isEmpty())
                krbSpec.endpointHost = p.transportHost.isEmpty() ? p.host : p.transportHost;
            if (krbSpec.endpointPort <= 0)
                krbSpec.endpointPort = p.transportPort ? p.transportPort : p.port;
            if (krbSpec.dbUser.trimmed().isEmpty())
                krbSpec.dbUser = p.user;
            if (hasControlChars(krbSpec.krb5ConfigPath) || hasControlChars(krbSpec.kerberosServiceName))
                fail("Kerberos 配置包含非法控制字符");
            const CloudAuthToken krbToken = resolveCloudAuthToken(krbSpec);
            if (!krbToken.error.isEmpty())
                fail(quesail::trText(QStringLiteral("Kerberos / GSSAPI 认证失败：%1")).arg(krbToken.error));
            if (effectiveUser.trimmed().isEmpty() && !krbToken.username.trimmed().isEmpty())
                effectiveUser = krbToken.username.trimmed();
            krb5ConfigPath = krbSpec.krb5ConfigPath.trimmed();
        }
        QVector<QByteArray> keys,values;
        auto add=[&](QByteArray key,QByteArray value){keys<<key;values<<value;};
        const auto pgMulti = resolvePostgresLibpqMultiHost(p);
        if (pgMulti.isMultiHost) { add("host", pgMulti.hostsCsv.toUtf8()); add("port", pgMulti.portsCsv.toUtf8()); }
        else { add("host",p.ssl.serverName.isEmpty()?p.host.toUtf8():p.ssl.serverName.toUtf8()); if(!p.transportHost.isEmpty())add("hostaddr",p.transportHost.toUtf8());else if(!p.ssl.serverName.isEmpty()){auto host=p.host;if(QHostAddress(host).isNull()){const auto addresses=cachedHostAddressLookup(host);if(addresses.isEmpty())fail("无法解析数据库主机");host=addresses.first();}add("hostaddr",host.toUtf8());} add("port",QByteArray::number(p.transportPort?p.transportPort:p.port)); }
        add("dbname",p.database.toUtf8());add("user",effectiveUser.toUtf8());
        if (!kerberosAuth || !p.password.isEmpty())
            add("password",p.password.toUtf8());
        add("connect_timeout",QByteArray::number(p.advanced.connectTimeout));add("application_name",p.advanced.applicationName.toUtf8());
        if (kerberosAuth) {
            const QString srvName = p.cloudAuth.kerberosServiceName.trimmed().isEmpty()
                                        ? QStringLiteral("postgres")
                                        : p.cloudAuth.kerberosServiceName.trimmed();
            add("krbsrvname", srvName.toUtf8());
            add("gssencmode", "prefer");
        }
        add("sslmode",!p.tls?"disable":p.ssl.verification==SslVerification::Identity?"verify-full":p.ssl.verification==SslVerification::CertificateAuthority?"verify-ca":"require");
        if(!p.ssl.caFile.isEmpty())add("sslrootcert",QFile::encodeName(p.ssl.caFile));if(!p.ssl.certificateFile.isEmpty())add("sslcert",QFile::encodeName(p.ssl.certificateFile));if(!p.ssl.keyFile.isEmpty())add("sslkey",QFile::encodeName(p.ssl.keyFile));
        if(!p.ssl.tlsVersions.isEmpty()){auto versions=p.ssl.tlsVersions.split(',',Qt::SkipEmptyParts);for(auto v:versions)if(v.trimmed()!="TLSv1.2" && v.trimmed()!="TLSv1.3")fail("PostgreSQL TLS 版本仅支持 TLSv1.2 / TLSv1.3");add("ssl_min_protocol_version",versions.contains("TLSv1.2")?"TLSv1.2":"TLSv1.3");add("ssl_max_protocol_version",versions.contains("TLSv1.3")?"TLSv1.3":"TLSv1.2");}
        if(p.advanced.keepAlive){add("keepalives","1");add("keepalives_idle",QByteArray::number(p.advanced.keepAliveSeconds));add("keepalives_interval","10");add("keepalives_count","3");}
        QString pgOptions;
        if (p.advanced.readTimeout)
            pgOptions = "-c statement_timeout=" + QString::number(p.advanced.readTimeout * 1000);
        if (!p.advanced.extraOptions.trimmed().isEmpty()) {
            static const QSet<QString> reservedPgParams{
                "host", "hostaddr", "port", "dbname", "user", "password",
                "sslmode", "sslrootcert", "sslcert", "sslkey",
                "ssl_min_protocol_version", "ssl_max_protocol_version"
            };
            for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions)) {
                const QString lowerKey = entry.first.toLower();
                if (reservedPgParams.contains(lowerKey) ||
                    (kerberosAuth && (lowerKey == QLatin1String("krbsrvname") || lowerKey == QLatin1String("gssencmode"))))
                    fail(quesail::trText(QStringLiteral("附加连接选项不能覆盖核心连接或 TLS 参数：%1")).arg(entry.first));
                if (entry.first == "options")
                    pgOptions = pgOptions.isEmpty() ? entry.second : pgOptions + " " + entry.second;
                else
                    add(entry.first.toUtf8(), entry.second.toUtf8());
            }
        }
        if (!pgOptions.isEmpty()) add("options", pgOptions.toUtf8());
        QVector<const char*> keyPointers,valuePointers;for(int i=0;i<keys.size();++i){keyPointers<<keys[i].constData();valuePointers<<values[i].constData();}keyPointers<<nullptr;valuePointers<<nullptr;
        {
            struct Krb5EnvGuard {
                std::unique_lock<std::mutex> lock;
                bool hadPrevious = false;
                QByteArray previous;
                bool modified = false;
                explicit Krb5EnvGuard(const QString &path) {
                    if (path.isEmpty())
                        return;
                    static std::mutex envMutex;
                    lock = std::unique_lock<std::mutex>(envMutex);
                    hadPrevious = qEnvironmentVariableIsSet("KRB5_CONFIG");
                    if (hadPrevious)
                        previous = qgetenv("KRB5_CONFIG");
                    qputenv("KRB5_CONFIG", QFile::encodeName(path));
                    modified = true;
                }
                ~Krb5EnvGuard() {
                    if (!modified)
                        return;
                    if (hadPrevious)
                        qputenv("KRB5_CONFIG", previous);
                    else
                        qunsetenv("KRB5_CONFIG");
                }
            } krb5EnvGuard(krb5ConfigPath);
            db_=PQconnectdbParams(keyPointers.constData(),valuePointers.constData(),0);
        }
        if(!db_ || PQstatus(db_)!=CONNECTION_OK){auto error=db_?codec_.decode(PQerrorMessage(db_)):QString("无法创建 PostgreSQL 连接");if(db_)PQfinish(db_);db_=nullptr;fail(error);}
        const auto requestedCharset = normalizePostgresClientEncoding(connectionCharset(p));
        const auto currentCharset = QString::fromUtf8(PQparameterStatus(db_, "client_encoding")
            ? PQparameterStatus(db_, "client_encoding") : "");
        const bool alreadyMatched = !currentCharset.isEmpty() &&
            normalizePostgresClientEncoding(currentCharset) == requestedCharset;
        if (!alreadyMatched) {
            auto encoding = requestedCharset.toUtf8();
            bool encodingApplied = (PQsetClientEncoding(db_, encoding.constData()) == 0);
            if (!encodingApplied) {
                const bool safeIdent = !requestedCharset.isEmpty() &&
                    std::all_of(requestedCharset.cbegin(), requestedCharset.cend(), [](QChar ch) {
                        return ch.isUpper() || ch.isDigit() || ch == QLatin1Char('_');
                    });
                if (safeIdent) {
                    const QByteArray sql = "SET client_encoding TO '" + encoding + "'";
                    auto* r = PQexec(db_, sql.constData());
                    encodingApplied = r && PQresultStatus(r) == PGRES_COMMAND_OK;
                    if (r) PQclear(r);
                }
            }
            if (!encodingApplied) {
                bool recovered = false;
                if (p.advanced.charset.isEmpty()) {
                    if (PQsetClientEncoding(db_, "UNICODE") == 0) {
                        recovered = true;
                    } else {
                        auto* r = PQexec(db_, "SET client_encoding TO 'UTF8'");
                        recovered = r && PQresultStatus(r) == PGRES_COMMAND_OK;
                        if (r) PQclear(r);
                    }
                }
                if (!recovered) {
                    const auto pgError = codec_.decode(PQerrorMessage(db_)).trimmed();
                    PQfinish(db_);
                    db_ = nullptr;
                    fail(pgError.isEmpty()
                        ? QString("无法设置 PostgreSQL 客户端字符集")
                        : quesail::trText(QString("无法设置 PostgreSQL 客户端字符集：%1")).arg(pgError));
                }
            }
        }
        if (const char* effective = PQparameterStatus(db_, "client_encoding"); effective && *effective)
            codec_ = ClientCodec(QString::fromUtf8(effective));
        if (p.readOnly && !streamingReadOnly_) {
            auto* r = PQexec(db_, "SET default_transaction_read_only = on");
            const bool ok = r && PQresultStatus(r) == PGRES_COMMAND_OK;
            if (r) PQclear(r);
            if (!ok) { PQfinish(db_); db_ = nullptr; fail("无法设置只读会话"); }
        }
        version_ = QString::fromUtf8(PQparameterStatus(db_, "server_version"));
        if (driver_ == DatabaseKind::QuestDb) {
            std::unique_ptr<PGresult, decltype(&PQclear)> build(PQexec(db_, "SELECT build()"), PQclear);
            if (build && PQresultStatus(build.get()) == PGRES_TUPLES_OK && PQntuples(build.get()) == 1)
                version_ = questDbRelease(QString::fromUtf8(PQgetvalue(build.get(), 0, 0)));
            else version_.clear();
            if (version_.isEmpty()) {
                PQfinish(db_);
                db_ = nullptr;
                fail("无法确认 QuestDB 产品及版本");
            }
        }
        if (p.driver == DatabaseKind::TimescaleDb || isStreamingSql(p.driver)) {
            const char *probe = "SELECT extversion FROM pg_extension WHERE extname='timescaledb'";
            if (p.driver == DatabaseKind::RisingWave) probe = "SELECT version() FROM rw_catalog.rw_sources LIMIT 0";
            if (p.driver == DatabaseKind::Materialize) probe = "SELECT mz_version() WHERE EXISTS (SELECT 1 FROM mz_catalog.mz_clusters)";
            std::unique_ptr<PGresult, decltype(&PQclear)> check(PQexec(db_, probe), PQclear);
            if (!check || PQresultStatus(check.get()) != PGRES_TUPLES_OK ||
                (p.driver == DatabaseKind::TimescaleDb && PQntuples(check.get()) != 1)) {
                PQfinish(db_);
                db_ = nullptr;
                fail(quesail::trText(QStringLiteral("无法确认 %1 产品及系统目录，请核对数据库和权限")).arg(databaseKindName(p.driver)));
            }
            if (p.driver == DatabaseKind::TimescaleDb || (p.driver==DatabaseKind::Materialize && PQntuples(check.get())==1))
                version_ = QString::fromUtf8(PQgetvalue(check.get(), 0, 0));
        }
        if (isDistributedPostgres(p.driver)) {
            if (auto* raw = PQexec(db_, "SELECT version()")) {
                if (PQresultStatus(raw) == PGRES_TUPLES_OK && PQntuples(raw) == 1)
                    version_ = QString::fromUtf8(PQgetvalue(raw, 0, 0));
                PQclear(raw);
            }
        }
        PQsetNoticeReceiver(db_, &PostgresDatabase::postgresNoticeReceiver, this);
        PQsetnonblocking(db_, 1);
    }
    bool healthy()const override{auto state=PQtransactionStatus(db_);return PQstatus(db_)==CONNECTION_OK && (state==PQTRANS_IDLE || state==PQTRANS_INTRANS || state==PQTRANS_INERROR);}
    TransactionState transactionState()const override{switch(PQtransactionStatus(db_)){case PQTRANS_IDLE:return TransactionState::Idle;case PQTRANS_INTRANS:return TransactionState::Active;case PQTRANS_INERROR:return TransactionState::Failed;default:return TransactionState::Unknown;}}
    QString serverVersion() override { return version_; }
    ~PostgresDatabase() override { if (db_) PQfinish(db_); }
    QueryResult execute(const QString& query, QueryLimits limits, const Cancellation& cancel) override { return executeBound(query,{},limits,cancel); }
    QueryResult executeBound(const QString& query,const QVector<QVariant>& parameters,QueryLimits limits,const Cancellation& cancel) override {
        const auto lexical = driver_ == DatabaseKind::QuestDb ? sql::Dialect::QuestDb :
                             driver_ == DatabaseKind::CockroachDb ? sql::Dialect::CockroachDb : sql::Dialect::PostgreSQL;
        validate(query, lexical, definitionMode_);
        if (streamingReadOnly_) {
            const auto bytes=query.toUtf8();
            const auto parsed=sql::lex(bytes.toStdString(),sql::Dialect::PostgreSQL);
            QStringList words;
            for (const auto& token : parsed.tokens)
                if (token.kind==sql::TokenKind::Word)
                    words<<QString::fromUtf8(bytes.mid(token.begin,token.end-token.begin)).toUpper();
            static const QSet<QString> writes{"INSERT","UPDATE","DELETE","MERGE","CREATE","DROP","ALTER",
                "GRANT","REVOKE","TRUNCATE","FLUSH","COPY","INTO","CALL","VACUUM","RECOVER","COMMENT","ANALYZE"};
            const auto first=words.value(0);
            const bool showCreate=first=="SHOW" && words.value(1)=="CREATE";
            const bool catalog=first=="SHOW" || first=="DESCRIBE" ||
                ((first=="SELECT" || first=="WITH" || first=="VALUES" || first=="EXPLAIN") &&
                 std::none_of(words.cbegin(),words.cend(),[](const auto& word) { return writes.contains(word); }));
            const bool scope=words==QStringList{"BEGIN","READ","ONLY"} || words==QStringList{"COMMIT"} ||
                words==QStringList{"ROLLBACK"} || (first=="SET" && words.value(1)=="SEARCH_PATH");
            if (!(showCreate || catalog || scope)) fail("只读流式 SQL 连接仅允许读取和切换 Schema。");
        }
        Collector c(limits,&codec_); c.preview = &preview_; auto bytes = codec_.encode(query);
        noticeBuffer_.clear(); collectNotices_ = limits.collectServerOutput;
        const auto resetNoticeGuard = qScopeGuard([this] { collectNotices_ = false; });
        if(parameters.size()>32767)fail("绑定参数过多");
        QVector<QByteArray> storage;QVector<const char*> values;QVector<int> lengths,formats;QVector<Oid> types;
        storage.reserve(parameters.size());
        for(const auto& value:parameters)storage<< (value.userType()==QMetaType::QByteArray?value.toByteArray():codec_.encode(value.toString()));
        for(int i=0;i<parameters.size();++i) {
            const auto& value=parameters[i];bool binary=value.userType()==QMetaType::QByteArray;
            if(!binary && storage[i].contains('\0'))fail("PostgreSQL 文本值不能包含空字符");
            values<<(!value.isValid() || value.isNull()?nullptr:storage[i].constData());lengths<<storage[i].size();formats<<(binary?1:0);types<<(binary?17:0);
        }
        if (!PQsendQueryParams(db_, bytes.constData(), parameters.size(), types.constData(), values.constData(), lengths.constData(), formats.constData(), 0)) fail(codec_.decode(PQerrorMessage(db_)));
        if (!PQsetSingleRowMode(db_)) fail("无法启用 PostgreSQL 流式结果模式");
        QElapsedTimer timer; timer.start();
        for (;;) {
            if (cancel->load()) {
                requestCancel();
                QElapsedTimer drainTimer;
                drainTimer.start();
                while (drainTimer.elapsed() < 2000) {
                    if (!PQconsumeInput(db_))
                        break;
                    if (PQisBusy(db_)) {
                        QThread::msleep(5);
                        continue;
                    }
                    auto* leftover = PQgetResult(db_);
                    if (!leftover)
                        break;
                    PQclear(leftover);
                }
                c.result.cancelled = true;
                c.result.rows.clear();
                return c.result;
            }
            if (readTimeout_>0 && timer.elapsed()>readTimeout_*1000LL+2000) { requestCancel(); fail("查询超过配置的读取超时"); }
            const int flush = PQflush(db_);
            if(flush==1 && writeTimeout_>0 && timer.elapsed()>writeTimeout_*1000LL){requestCancel();fail("发送查询超过配置的写入超时");}
            if (flush < 0 || !PQconsumeInput(db_)) fail(codec_.decode(PQerrorMessage(db_)));
            if (flush == 1 || PQisBusy(db_)) { QThread::msleep(5); continue; }
            auto* raw = PQgetResult(db_); if (!raw) break;
            std::unique_ptr<PGresult, decltype(&PQclear)> result(raw, PQclear);
            const auto status = PQresultStatus(raw);
            if (status != PGRES_SINGLE_TUPLE && status != PGRES_TUPLES_OK && status != PGRES_COMMAND_OK) {
                c.result.rows.clear();auto message=codec_.decode(PQresultErrorMessage(raw));
                if(status==PGRES_FATAL_ERROR || status==PGRES_NONFATAL_ERROR) {
                    // Finish consuming the command so a caller can issue ROLLBACK on this session.
                    while(auto* remaining=PQgetResult(db_))PQclear(remaining);
                }
                if (limits.collectServerOutput && PQstatus(db_) == CONNECTION_OK && !noticeBuffer_.messages.isEmpty()) {
                    c.result.error = message.isEmpty() ? QStringLiteral("当前版本不支持 COPY 或此类结果") : message;
                    noticeBuffer_.applyTo(c.result); return c.result;
                }
                fail(message.isEmpty()?"当前版本不支持 COPY 或此类结果":message);
            }
            if (c.result.columns.isEmpty() && PQnfields(raw) > 0) {
                for (int i = 0; i < PQnfields(raw); ++i) {
                    c.result.columns << codec_.decode(PQfname(raw, i));
                    c.result.columnTypes << postgresResultType(PQftype(raw, i), PQfmod(raw, i));
                    c.result.columnTableOids << PQftable(raw, i);
                }
                for (const auto* key : {"DateStyle", "IntervalStyle", "TimeZone"}) {
                    if (const auto* setting = PQparameterStatus(db_, key))
                        c.result.postgresOutputSettings.insert(QString::fromLatin1(key), codec_.decode(setting));
                }
            }
            if (status == PGRES_COMMAND_OK) c.result.affectedRows = QString::fromUtf8(PQcmdTuples(raw)).toLongLong();
            if (status == PGRES_SINGLE_TUPLE && c.wantsRow()) {
                QVector<QVariant> row;
                for (int i = 0; i < PQnfields(raw); ++i) {
                    if(PQgetisnull(raw,0,i)){row.push_back({});continue;}
                    const auto* value=PQgetvalue(raw,0,i);const auto length=PQgetlength(raw,0,i);
                    if(PQftype(raw,i)==17) {
                        if(length>=2 && value[0]=='\\' && value[1]=='x') {
                            int take=std::min(length-2,limits.maxCellBytes*2);row<<QByteArray::fromHex(QByteArray(value+2,take));if(take<length-2)c.result.cellTruncated=true;
                        } else if(length<=limits.maxCellBytes) {size_t n=0;auto* decoded=PQunescapeBytea(reinterpret_cast<const unsigned char*>(value),&n);if(!decoded)fail("无法读取二进制字段");row<<QByteArray(reinterpret_cast<const char*>(decoded),n);PQfreemem(decoded);}
                        else {row<<QByteArray(value,limits.maxCellBytes);c.result.cellTruncated=true;}
                    } else row<<c.text(value,length);
                }
                c.add(std::move(row));
            }
        }
        if (limits.collectServerOutput) noticeBuffer_.applyTo(c.result);
        return c.result;
    }
    QStringList tables() override {
        const auto query = driver_ == DatabaseKind::QuestDb ?
            "SELECT table_name FROM tables() ORDER BY table_name LIMIT 1000" :
            "SELECT tablename FROM pg_catalog.pg_tables WHERE schemaname = current_schema() UNION SELECT viewname FROM pg_catalog.pg_views WHERE schemaname = current_schema() ORDER BY 1 LIMIT 1000";
        auto result = execute(query, {}, cancellation());
        QStringList out; for (const auto& row : result.rows) out << row[0].toString(); return out;
    }
};
#endif
#ifdef QUESAIL_HAS_MYSQL
using detail::mysqlResultType;
using detail::mysqlBinaryResult;
#if defined(QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API) && !defined(MARIADB_BASE_VERSION)
extern "C" int quesailMySqlNativePasswordAuthClient(MYSQL_PLUGIN_VIO* vio, MYSQL* mysql) {
    if (!vio || !mysql)
        return CR_ERROR;
    unsigned char* pkt = nullptr;
    const int pktLen = vio->read_packet(vio, &pkt);
    if (pktLen < 0)
        return CR_ERROR;

    if (!mysql->passwd || mysql->passwd[0] == '\0') {
        const unsigned char empty = 0;
        return vio->write_packet(vio, &empty, 0) ? CR_ERROR : CR_OK;
    }

    if (!pkt || static_cast<std::size_t>(pktLen) < kMySqlNativePasswordScrambleLength)
        return CR_ERROR;

    std::array<unsigned char, kMySqlNativePasswordScrambleLength> scrambled{};
    const auto pwLen = std::strlen(mysql->passwd);
    const bool ok = computeMySqlNativePasswordScramble(
        reinterpret_cast<const unsigned char*>(mysql->passwd),
        pwLen,
        pkt,
        static_cast<std::size_t>(pktLen),
        scrambled);
    if (!ok) {
        OPENSSL_cleanse(scrambled.data(), scrambled.size());
        return CR_ERROR;
    }

    const int writeFailed = vio->write_packet(
        vio, scrambled.data(), static_cast<int>(scrambled.size()));
    OPENSSL_cleanse(scrambled.data(), scrambled.size());
    return writeFailed ? CR_ERROR : CR_OK;
}

void ensureBuiltinMySqlNativePasswordPluginRegistered() noexcept {
    static std::once_flag registered;
    std::call_once(registered, []() noexcept {
        static st_mysql_client_plugin_AUTHENTICATION plugin{};
        plugin.type = MYSQL_CLIENT_AUTHENTICATION_PLUGIN;
        plugin.interface_version = MYSQL_CLIENT_AUTHENTICATION_PLUGIN_INTERFACE_VERSION;
        plugin.name = "mysql_native_password";
        plugin.author = "Quesail";
        plugin.desc = "Native MySQL authentication";
        plugin.version[0] = 1;
        plugin.version[1] = 0;
        plugin.version[2] = 0;
        plugin.license = "GPL";
        plugin.authenticate_user = &quesailMySqlNativePasswordAuthClient;
        if (MYSQL* probe = mysql_init(nullptr)) {
            (void)mysql_client_register_plugin(
                probe, reinterpret_cast<struct st_mysql_client_plugin*>(&plugin));
            mysql_close(probe);
        }
    });
}
#endif

class MySqlDatabase final : public Database, private ITableDesigner, private IBulkIngest {
    MYSQL* db_ = nullptr;
    ClientCodec codec_;
    DatabaseKind kind_;
    bool manticoreReadOnly_;
    QString version_;
    bool broken_=false;
    int readTimeout_=0;
    void abortConnectionSocket() {
#ifdef MARIADB_BASE_VERSION
        const auto sock = mysql_get_socket(db_);
        if (sock != static_cast<decltype(sock)>(MARIADB_INVALID_SOCKET))
            abortSocket(sock);
#else
        abortSocket(db_->net.fd);
#endif
    }
    void interrupted(){broken_=true;abortConnectionSocket();}
public:
    void *queryTrait(DriverTraitId id) override { if (id == DriverTraitId::TableDesigner) return static_cast<ITableDesigner *>(this); if (id == DriverTraitId::BulkIngest) return static_cast<IBulkIngest *>(this); return nullptr; } BulkIngestFormat preferredBulkIngestFormat() const override { return BulkIngestFormat::Csv; } BulkIngestResult ingestCsvStream(const BulkIngestRequest &r, const BulkChunkProducer &p, const Cancellation &c) override { return detail::mysqlLoadDataLocal(db_, r, p, c); } bool supportsTransactionalDdl() const override { return false; } QString quoteIdentifier(const QString &name) const override { QString s = name; s.replace(QLatin1Char('`'), QStringLiteral("``")); return QLatin1Char('`') + s + QLatin1Char('`'); }
    explicit MySqlDatabase(const ConnectionProfile& p):codec_(effectiveMySqlTextCodecName(p)),kind_(p.driver),
        manticoreReadOnly_(p.driver==DatabaseKind::ManticoreSearch && p.readOnly),readTimeout_(p.advanced.readTimeout) {
        static std::once_flag init;
        std::call_once(init, [] { if (mysql_library_init(0, nullptr, nullptr)) fail("MySQL 客户端初始化失败"); });
        struct ThreadRuntime {ThreadRuntime(){if(mysql_thread_init())fail("MySQL 线程初始化失败");}~ThreadRuntime(){mysql_thread_end();}};
        thread_local ThreadRuntime runtime;
#if defined(QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API) && !defined(MARIADB_BASE_VERSION)
        ensureBuiltinMySqlNativePasswordPluginRegistered();
#endif
        db_ = mysql_init(nullptr); if (!db_) fail("无法创建 MySQL 连接");
        unsigned connectTimeout=p.advanced.connectTimeout,readTimeout=p.advanced.readTimeout,writeTimeout=p.advanced.writeTimeout; auto option=[&](mysql_option key,const void* value){if(mysql_options(db_,key,value))fail("MySQL 客户端选项不被当前驱动支持");};
        try {
            option(MYSQL_OPT_CONNECT_TIMEOUT,&connectTimeout);option(MYSQL_OPT_READ_TIMEOUT,&readTimeout);option(MYSQL_OPT_WRITE_TIMEOUT,&writeTimeout);auto charset=connectionCharset(p).toUtf8();option(MYSQL_SET_CHARSET_NAME,charset.constData());
            unsigned protocol=p.advanced.socketFile.isEmpty()?MYSQL_PROTOCOL_TCP:MYSQL_PROTOCOL_SOCKET;option(MYSQL_OPT_PROTOCOL,&protocol); unsigned localInfile=1;mysql_options(db_,MYSQL_OPT_LOCAL_INFILE,&localInfile);
#ifdef QUESAIL_MYSQL_HAS_SSL_MODE
            auto ssl=!p.tls?SSL_MODE_DISABLED:p.ssl.verification==SslVerification::Identity && p.ssl.serverName.isEmpty() && p.transportHost.isEmpty()?SSL_MODE_VERIFY_IDENTITY:p.ssl.verification!=SslVerification::Encryption?SSL_MODE_VERIFY_CA:SSL_MODE_REQUIRED;option(MYSQL_OPT_SSL_MODE,&ssl);
#else
            if (p.tls) {
#ifdef MYSQL_OPT_SSL_ENFORCE
                bool enforce = true;
                option(MYSQL_OPT_SSL_ENFORCE, &enforce);
#endif
                bool verify = (p.ssl.verification != SslVerification::Encryption);
#ifdef MYSQL_OPT_SSL_VERIFY_SERVER_CERT
                option(MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &verify);
#else
                Q_UNUSED(verify);
#endif
            } else {
#ifdef MYSQL_OPT_SSL_VERIFY_SERVER_CERT
                bool verify = false;
                option(MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &verify);
#endif
            }
#endif
            auto textOption=[&](mysql_option key,const QString& text){if(!text.isEmpty()){auto value=text.toUtf8();option(key,value.constData());}};
            textOption(MYSQL_OPT_SSL_CA,p.ssl.caFile);textOption(MYSQL_OPT_SSL_CERT,p.ssl.certificateFile);textOption(MYSQL_OPT_SSL_KEY,p.ssl.keyFile);textOption(MYSQL_OPT_SSL_CIPHER,p.ssl.ciphers);
#ifdef MYSQL_OPT_TLS_VERSION
            textOption(MYSQL_OPT_TLS_VERSION,p.ssl.tlsVersions);
#else
            if (p.tls && !p.ssl.tlsVersions.isEmpty())
                fail("当前 MySQL 客户端不支持指定 TLS 版本");
#endif
#ifdef QUESAIL_MYSQL_HAS_SNI
            if(p.tls){auto server=p.ssl.serverName.isEmpty()?p.host:p.ssl.serverName;if(QHostAddress(server).isNull())textOption(MYSQL_OPT_TLS_SNI_SERVERNAME,server);}
#else
            if (p.tls && !p.ssl.serverName.isEmpty())
                fail("当前 MySQL 客户端不支持设置 TLS 服务器名称");
#endif
            if(p.advanced.compression){bool compressed=true;option(MYSQL_OPT_COMPRESS,&compressed);}
            auto host=(p.transportHost.isEmpty()?p.host:p.transportHost).toUtf8(),name=p.driver==DatabaseKind::ManticoreSearch?QByteArray{}:p.database.toUtf8(),user=p.user.toUtf8(),password=p.password.toUtf8(),socket=QFile::encodeName(p.advanced.socketFile);
            if(!mysql_real_connect(db_,host.constData(),user.constData(),password.constData(),name.isEmpty()?nullptr:name.constData(),p.transportPort?p.transportPort:p.port,socket.isEmpty()?nullptr:socket.constData(),CLIENT_FOUND_ROWS | CLIENT_LOCAL_FILES))fail(codec_.decode(mysql_error(db_)));
            if(p.advanced.keepAlive && p.advanced.socketFile.isEmpty()) {
#ifdef MARIADB_BASE_VERSION
                const auto sock = mysql_get_socket(db_);
                if (sock != static_cast<decltype(sock)>(MARIADB_INVALID_SOCKET))
                    configureKeepAlive(sock, p.advanced.keepAliveSeconds);
#else
                configureKeepAlive(db_->net.fd,p.advanced.keepAliveSeconds);
#endif
            }
            if(p.tls && p.ssl.verification==SslVerification::Identity && (!p.ssl.serverName.isEmpty() || !p.transportHost.isEmpty())){
#ifdef QUESAIL_MYSQL_HAS_SSL_SESSION_DATA
                unsigned int length=0;void* pem=mysql_get_ssl_session_data(db_,0,&length);if(!pem)fail("当前 MySQL TLS 会话未提供可验证的证书");
                struct SessionData {MYSQL* mysql;void* data;~SessionData(){mysql_free_ssl_session_data(mysql,data);}} sessionData{db_,pem};
                std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(pem,length),BIO_free);std::unique_ptr<SSL_SESSION,decltype(&SSL_SESSION_free)> session(PEM_read_bio_SSL_SESSION(bio.get(),nullptr,nullptr,nullptr),SSL_SESSION_free);auto* certificate=session?SSL_SESSION_get0_peer(session.get()):nullptr;
                auto server=(p.ssl.serverName.isEmpty()?p.host:p.ssl.serverName).toUtf8();bool ip=!QHostAddress(QString::fromUtf8(server)).isNull();if(!certificate || (ip?X509_check_ip_asc(certificate,server.constData(),0):X509_check_host(certificate,server.constData(),server.size(),0,nullptr))!=1)fail(quesail::trText(QStringLiteral("MySQL 服务器证书与主机身份不匹配：%1")).arg(QString::fromUtf8(server)));
#else
                fail("使用隧道和服务器身份验证需要 MySQL 客户端 8.0.29 或更新版本");
#endif
            }
        }catch(...){mysql_close(db_);db_=nullptr;throw;}
        if (p.readOnly && !manticoreReadOnly_ && mysql_query(db_, "SET SESSION TRANSACTION READ ONLY")) {
            const auto code = mysql_errno(db_);
            auto error = codec_.decode(mysql_error(db_));
            mysql_close(db_);
            db_ = nullptr;
            if (isMySqlExpiredPasswordError(code, error))
                error += QStringLiteral("（MySQL 账号密码已过期，请执行 ALTER USER USER() IDENTIFIED BY '新密码' 修改密码后重新连接）");
            fail(error);
        }
        if (!p.advanced.extraOptions.trimmed().isEmpty() && p.driver != DatabaseKind::ManticoreSearch) {
            try {
                static const QRegularExpression sqlIdent(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
                static const QRegularExpression unquotedLiteral(QStringLiteral("^(?:-?\\d+(?:\\.\\d+)?|ON|OFF|TRUE|FALSE|DEFAULT)$"),
                    QRegularExpression::CaseInsensitiveOption);
                for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions)) {
                    if (isClientSideClusterExtraOptionKey(entry.first)) continue;
                    if (!sqlIdent.match(entry.first).hasMatch())
                        fail(quesail::trText(QStringLiteral("MySQL 会话选项名称无效：%1")).arg(entry.first));
                    auto val = entry.second;
                    const QString formatted = unquotedLiteral.match(val).hasMatch()
                        ? val
                        : ("'" + val.replace('\\', "\\\\").replace('\'', "''") + "'");
                    const auto stmt = QString("SET SESSION %1 = %2").arg(entry.first, formatted).toUtf8();
                    if (mysql_query(db_, stmt.constData()))
                        fail(quesail::trText(QStringLiteral("应用连接选项失败（%1）：%2")).arg(entry.first, codec_.decode(mysql_error(db_))));
                }
            } catch (...) {
                mysql_close(db_);
                db_ = nullptr;
                throw;
            }
        }
        if(p.driver==DatabaseKind::OceanBase) {
            try { auto r=execute("SELECT OB_VERSION()",{},cancellation()); if(!r.rows.isEmpty())version_=r.rows[0][0].toString(); }
            catch(...) { mysql_close(db_);db_=nullptr;throw; }
        }
    }
    QString serverVersion() override {
        if (!version_.isEmpty()) return version_;
        version_ = QString::fromUtf8(mysql_get_server_info(db_));
        if (isAnalyticalMySql(kind_)) {
            try {
                const auto product = execute("SELECT @@version_comment", {1, 1024}, cancellation());
                const auto reported = product.rows.value(0).value(0).toString();
                if (!reported.isEmpty() && detectVersion(kind_, reported) != DatabaseVersion::Unknown)
                    version_ = reported;
            } catch (const std::exception&) {
                // A compatible server can restrict or omit this optional variable.
            }
        }
        return version_;
    }
    bool healthy()const override{auto code=mysql_errno(db_);return !broken_ && code!=2006 && code!=2013 && code!=2014 && code!=2055;}
    TransactionState transactionState()const override{return (db_->server_status & SERVER_STATUS_IN_TRANS)?TransactionState::Active:TransactionState::Idle;}
    ~MySqlDatabase() override { if (db_) mysql_close(db_); }
    QueryResult execute(const QString& query,QueryLimits limits,const Cancellation& cancel)override{
        if (manticoreReadOnly_ && !manticoreReadOnlySql(query)) fail("Manticore 只读连接仅允许读取语句。");
        validate(query,sql::Dialect::MySQL,definitionMode_);Collector guard(limits,&codec_);auto bytes=codec_.encode(query);if(cancel->load()){guard.result.cancelled=true;return guard.result;}
        auto mysqlFailure = [this] {
            const auto code = mysql_errno(db_);
            const QString msg = codec_.decode(mysql_error(db_));
            if (isMySqlExpiredPasswordError(code, msg))
                return quesail::trText(QStringLiteral("%1（MySQL 账号密码已过期，请执行 ALTER USER USER() IDENTIFIED BY '新密码' 修改密码后重新连接）")).arg(msg);
            return msg;
        };
#ifdef QUESAIL_MYSQL_HAS_NONBLOCKING
        QElapsedTimer waiting;waiting.start();net_async_status status;
        while((status=mysql_real_query_nonblocking(db_,bytes.constData(),bytes.size()))==NET_ASYNC_NOT_READY){if(cancel->load()){interrupted();guard.result.cancelled=true;return guard.result;}if(readTimeout_>0 && waiting.elapsed()>readTimeout_*1000LL){interrupted();fail("MySQL 查询超过读取超时");}QThread::msleep(2);}if(status!=NET_ASYNC_COMPLETE)fail(mysqlFailure());
#else
        if(mysql_real_query(db_,bytes.constData(),bytes.size()))fail(mysqlFailure());
#endif
        QueryResult first;qint64 remaining=limits.maxBytes;int set=0;
        for(;;){auto current=limits;current.maxBytes=qMax<qint64>(128,remaining);Collector c(current,&codec_);if(set==0)c.preview=&preview_;auto* raw=mysql_use_result(db_);
            if(!raw){if(mysql_field_count(db_))fail(codec_.decode(mysql_error(db_)));c.result.affectedRows=static_cast<qint64>(mysql_affected_rows(db_));}
            else {std::unique_ptr<MYSQL_RES,decltype(&mysql_free_result)> owned(raw,mysql_free_result);auto count=mysql_num_fields(raw);auto* fields=mysql_fetch_fields(raw);if(count>4096)fail("结果列数超出上限");for(unsigned i=0;i<count;++i){c.result.columns<<codec_.decode(fields[i].name);c.result.columnTypes<<mysqlResultType(fields[i]);}MYSQL_ROW row=nullptr;
                for(;;){
#ifdef QUESAIL_MYSQL_HAS_NONBLOCKING
                    QElapsedTimer receiving;receiving.start();net_async_status fetch;
                    while((fetch=mysql_fetch_row_nonblocking(raw,&row))==NET_ASYNC_NOT_READY){if(cancel->load()){interrupted();c.result.cancelled=true;break;}if(readTimeout_>0 && receiving.elapsed()>readTimeout_*1000LL){interrupted();fail("MySQL 结果读取超时");}QThread::msleep(2);}if(c.result.cancelled)break;if(fetch==NET_ASYNC_ERROR)fail(codec_.decode(mysql_error(db_)));
#else
                    row=mysql_fetch_row(raw);
#endif
                    if(!row)break;if(cancel->load()){interrupted();c.result.cancelled=true;break;}if(!c.wantsRow() || set>=32 || remaining<128){c.result.truncated=true;continue;}auto* lengths=mysql_fetch_lengths(raw);QVector<QVariant> values;
                    for(unsigned i=0;i<count;++i){if(!row[i])values<<QVariant{};else if(kind_!=DatabaseKind::ManticoreSearch && mysqlBinaryResult(fields[i])){auto take=std::min<unsigned long>(lengths[i],limits.maxCellBytes);values<<QByteArray(row[i],take);c.result.cellTruncated|=take<lengths[i];}else values<<c.text(row[i],lengths[i]);}c.add(std::move(values));
                }if(!c.result.cancelled && mysql_errno(db_))fail(codec_.decode(mysql_error(db_)));
            }
            remaining-=c.result.cachedBytes;if(set==0)first=std::move(c.result);else if(set<32)first.moreResults<<std::move(c.result);else first.truncated=true;++set;
            if(first.cancelled || cancel->load()){first.cancelled=true;first.rows.clear();interrupted();return first;}
#ifdef QUESAIL_MYSQL_HAS_NONBLOCKING
            QElapsedTimer moving;moving.start();net_async_status transition;
            while((transition=mysql_next_result_nonblocking(db_))==NET_ASYNC_NOT_READY){if(cancel->load()){interrupted();first.cancelled=true;return first;}if(readTimeout_>0 && moving.elapsed()>readTimeout_*1000LL){interrupted();fail("MySQL 后续结果读取超时");}QThread::msleep(2);}if(transition==NET_ASYNC_ERROR)fail(codec_.decode(mysql_error(db_)));if(transition==NET_ASYNC_COMPLETE_NO_MORE_RESULTS)break;
#else
            auto next=mysql_next_result(db_);if(next>0)fail(codec_.decode(mysql_error(db_)));if(next<0)break;
#endif
        }
        if (limits.collectServerOutput) detail::collectMySqlServerOutput(db_, codec_, kind_, query, first, cancel);
        return first;
    }
    QueryResult executeBound(const QString& query,const QVector<QVariant>& parameters,QueryLimits limits,const Cancellation& cancel)override{
        if (manticoreReadOnly_ && !manticoreReadOnlySql(query)) fail("Manticore 只读连接仅允许读取语句。");
        if(parameters.isEmpty())return execute(query,limits,cancel);
        validate(query,sql::Dialect::MySQL);Collector guard(limits,&codec_);auto rewritten=mysqlParameters(query,parameters);auto bytes=codec_.encode(QString::fromUtf8(rewritten.sql));auto* statement=mysql_stmt_init(db_);if(!statement)fail("无法创建 MySQL 参数语句");struct Release{MYSQL_STMT* statement;~Release(){mysql_stmt_close(statement);}}release{statement};auto check=[&](int status){if(status){auto code=mysql_stmt_errno(statement);if(code==2006 || code==2013 || code==2014 || code==2055)broken_=true;throw MySqlServerError(code,codec_.decode(mysql_stmt_error(statement)));}};check(mysql_stmt_prepare(statement,bytes.constData(),bytes.size()));if(mysql_stmt_param_count(statement)!=static_cast<unsigned long>(rewritten.values.size()))fail("绑定参数数量不匹配");
        struct Value{QByteArray bytes;long long integer=0;double real=0;};std::vector<Value> storage(rewritten.values.size());std::vector<MYSQL_BIND> bindings(rewritten.values.size());std::vector<unsigned long> lengths(rewritten.values.size());
        for(int i=0;i<rewritten.values.size();++i){const auto& value=rewritten.values[i];auto& bound=bindings[i];auto& saved=storage[i];if(!value.isValid() || value.isNull())bound.buffer_type=MYSQL_TYPE_NULL;else if(value.userType()==QMetaType::Int || value.userType()==QMetaType::LongLong || value.userType()==QMetaType::Bool){saved.integer=value.toLongLong();bound.buffer_type=MYSQL_TYPE_LONGLONG;bound.buffer=&saved.integer;}else if(value.userType()==QMetaType::Double){saved.real=value.toDouble();bound.buffer_type=MYSQL_TYPE_DOUBLE;bound.buffer=&saved.real;}else{bool binary=value.userType()==QMetaType::QByteArray;saved.bytes=binary?value.toByteArray():codec_.encode(value.toString());lengths[i]=saved.bytes.size();bound.buffer_type=binary?MYSQL_TYPE_BLOB:MYSQL_TYPE_STRING;bound.buffer=saved.bytes.data();bound.buffer_length=saved.bytes.size();bound.length=&lengths[i];}}
        if (!bindings.empty()) check(mysql_stmt_bind_param(statement, bindings.data()));
        if (cancel->load()) {
            guard.result.cancelled = true;
            return guard.result;
        }
        check(mysql_stmt_execute(statement));

        // CALL can change the number and types of columns at each step.
        // Keep the result buffers alive until their cursor is released.
        const auto readPart = [&](QueryLimits part, bool primary) {
            Collector c(part, &codec_);
            if (primary) c.preview = &preview_;
            std::unique_ptr<MYSQL_RES,decltype(&mysql_free_result)> metadata(
                mysql_stmt_result_metadata(statement), mysql_free_result);
            if (!metadata) {
                if (mysql_stmt_field_count(statement)) check(1);
                c.result.affectedRows = mysql_stmt_affected_rows(statement);
                return std::move(c.result);
            }
            const auto count = mysql_num_fields(metadata.get());
            if (count > 4096) fail("结果列数超出上限");
            auto *fields = mysql_fetch_fields(metadata.get());
            std::vector<QByteArray> buffers(count);
            std::vector<MYSQL_BIND> outputs(count);
            std::vector<unsigned long> sizes(count);
            using Flag = std::remove_pointer_t<decltype(MYSQL_BIND{}.is_null)>;
            auto nulls = std::make_unique<Flag[]>(count);
            auto errors = std::make_unique<Flag[]>(count);
            for (unsigned i = 0; i < count; ++i) {
                c.result.columns << codec_.decode(fields[i].name);
                c.result.columnTypes << mysqlResultType(fields[i]);
                buffers[i].resize(qMin(256, part.maxCellBytes));
                auto& output = outputs[i];
                output.buffer_type = MYSQL_TYPE_STRING;
                output.buffer = buffers[i].data();
                output.buffer_length = buffers[i].size();
                output.length = &sizes[i];
                output.is_null = &nulls[i];
                output.error = &errors[i];
            }
            check(mysql_stmt_bind_result(statement, outputs.data()));
            for (;;) {
                if (cancel->load()) break;
                const auto status = mysql_stmt_fetch(statement);
                if (status == MYSQL_NO_DATA) break;
                if (status != 0 && status != MYSQL_DATA_TRUNCATED) check(status);
                if (!c.wantsRow()) continue;
                QVector<QVariant> values;
                for (unsigned i = 0; i < count; ++i) {
                    if (nulls[i]) {
                        values << QVariant{};
                        continue;
                    }
                    const auto take = std::min<unsigned long>(sizes[i], part.maxCellBytes);
                    QByteArray value;
                    if (take <= static_cast<unsigned long>(buffers[i].size())) {
                        value = QByteArray(buffers[i].constData(), take);
                    } else {
                        value.resize(take);
                        auto column = outputs[i];
                        column.buffer = value.data();
                        column.buffer_length = take;
                        check(mysql_stmt_fetch_column(statement, &column, i, 0));
                    }
                    c.result.cellTruncated |= take < sizes[i];
                    if (kind_ != DatabaseKind::ManticoreSearch && mysqlBinaryResult(fields[i]))
                        values << value;
                    else
                        values << codec_.decode(value.constData(), value.size());
                }
                c.add(std::move(values));
            }
            if (!cancel->load()) check(mysql_stmt_free_result(statement));
            return std::move(c.result);
        };

        auto first = readPart(limits, true);
        auto remaining = limits.maxBytes - first.cachedBytes;
        // Even when the display budget is exhausted the session must advance
        // to the final status packet, including any late procedure error.
        while (!cancel->load()) {
            const auto next = mysql_stmt_next_result(statement);
            if (next < 0) break;
            check(next);
            if (first.moreResults.size() >= 31 || remaining < 128) {
                first.truncated = true;
                check(mysql_stmt_free_result(statement));
                continue;
            }
            auto part = limits;
            part.maxBytes = remaining;
            auto extra = readPart(part, false);
            remaining -= extra.cachedBytes;
            first.moreResults << std::move(extra);
        }
        if (cancel->load()) {
            interrupted();
            first.cancelled = true;
            first.rows.clear();
            first.moreResults.clear();
        } else if (limits.collectServerOutput) detail::collectMySqlServerOutput(db_, codec_, kind_, query, first, cancel);
        return first;
    }
    QStringList tables() override {
        auto result = execute(kind_==DatabaseKind::ManticoreSearch ? "SHOW TABLES" :
            "SELECT table_name FROM information_schema.tables WHERE table_schema = DATABASE() ORDER BY table_name LIMIT 1000", {}, cancellation());
        QStringList out; for (const auto& row : result.rows) out << row[0].toString(); return out;
    }
};
#endif
}
#ifdef QUESAIL_HAS_OCEANBASE_ORACLE
std::unique_ptr<Database> connectOceanBaseOracle(const ConnectionProfile&);
bool oceanBaseOracleClientAvailable();
#endif
std::unique_ptr<Database> connectClickHouseHttp(const ConnectionProfile&);
std::unique_ptr<Database> connectTdengineHttp(const ConnectionProfile&);
std::unique_ptr<Database> connectNatsWire(const ConnectionProfile&);
std::unique_ptr<Database> connectMongoWorker(const ConnectionProfile&);
std::unique_ptr<Database> connectCassandraWorker(const ConnectionProfile&);
std::unique_ptr<Database> connectKafkaWorker(const ConnectionProfile&);
std::unique_ptr<Database> connectZooKeeperWorker(const ConnectionProfile&);
std::unique_ptr<Database> connectDuckDbWorker(const ConnectionProfile&);
#ifdef QUESAIL_HAS_NATS
std::unique_ptr<Database> connectNats(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_REDIS
std::unique_ptr<Database> connectRedis(const ConnectionProfile&);
bool redisDriverAvailable();
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
static bool redisDriverAvailable(){return DriverPluginRegistry::instance().isDriverAvailable(DatabaseKind::Redis);}
static std::unique_ptr<Database> connectRedis(const ConnectionProfile& p){QString e;if(auto d=DriverPluginRegistry::instance().createDatabase(p,&e))return d;throw std::runtime_error((e.isEmpty()?QStringLiteral("未找到 Redis 原生驱动插件"):e).toStdString());}
#endif
#ifdef QUESAIL_HAS_DUCKDB
QString duckDbClientVersion();
std::unique_ptr<Database> connectDuckDb(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_CLICKHOUSE
std::unique_ptr<Database> connectClickHouse(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_MONGODB
std::unique_ptr<Database> connectMongoDb(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_FIREBIRD
std::unique_ptr<Database> connectFirebird(const ConnectionProfile&);
#endif
std::unique_ptr<Database> connectRabbitMq(const ConnectionProfile&);
std::unique_ptr<Database> connectEtcd(const ConnectionProfile&);
std::unique_ptr<Database> connectDatabend(const ConnectionProfile&);
std::unique_ptr<Database> connectSqliteSsh(const ConnectionProfile&);
std::unique_ptr<Database> connectCnosDb(const ConnectionProfile&);
std::unique_ptr<Database> connectBigQuery(const ConnectionProfile&);
std::unique_ptr<Database> connectNebula(const ConnectionProfile&);
bool nebulaWorkerAvailable();
#ifdef QUESAIL_HAS_IOTDB
std::unique_ptr<Database> connectIoTDb(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_CASSANDRA
std::unique_ptr<Database> connectCassandra(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_IGNITE3
std::unique_ptr<Database> connectIgnite3(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_TDENGINE
std::unique_ptr<Database> connectTdengine(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_ROCKETMQ
std::unique_ptr<Database> connectRocketMq(const ConnectionProfile&);
#endif
#ifdef QUESAIL_HAS_KAFKA
std::unique_ptr<Database> connectKafka(const ConnectionProfile&);
QString kafkaClientVersion();
#endif
#ifdef QUESAIL_HAS_ZOOKEEPER
std::unique_ptr<Database> connectZooKeeper(const ConnectionProfile&);
#endif
QVector<DatabaseKind> availableDrivers() {
    QVector<DatabaseKind> out{
        DatabaseKind::SQLite, DatabaseKind::RabbitMq, DatabaseKind::Etcd, DatabaseKind::EtcdV2,
        DatabaseKind::Databend, DatabaseKind::CnosDb, DatabaseKind::BigQuery, DatabaseKind::Mqtt,
        DatabaseKind::ClickHouse, DatabaseKind::Tdengine, DatabaseKind::Nats
    };
    if (nebulaWorkerAvailable()) out << DatabaseKind::NebulaGraph;
    for (const auto &info : objectStorageDriverInfos()) out << info.id; for (const auto k : extendedAvailableDriverKinds()) out << k;
    for (const auto &service : httpServiceInfos()) out << service.kind;
#ifdef QUESAIL_HAS_ROCKETMQ
    out << DatabaseKind::RocketMq;
#endif
#ifdef QUESAIL_HAS_KAFKA
    out << DatabaseKind::Kafka;
#else
    if (!workerExecutablePath(DriverPackage::KafkaWorker).isEmpty()) out << DatabaseKind::Kafka;
#endif
#ifdef QUESAIL_HAS_ZOOKEEPER
    out << DatabaseKind::ZooKeeper;
#else
    if (!workerExecutablePath(DriverPackage::ZooKeeperWorker).isEmpty()) out << DatabaseKind::ZooKeeper;
#endif
#ifdef QUESAIL_HAS_CASSANDRA
    out << DatabaseKind::Cassandra << DatabaseKind::ScyllaDb;
#else
    if (!workerExecutablePath(DriverPackage::CassandraWorker).isEmpty())
        out << DatabaseKind::Cassandra << DatabaseKind::ScyllaDb;
#endif
#ifdef QUESAIL_HAS_DUCKDB
    out << DatabaseKind::DuckDb;
#else
    if (!workerExecutablePath(DriverPackage::DuckDbWorker).isEmpty()) out << DatabaseKind::DuckDb;
#endif
#ifdef QUESAIL_HAS_MONGODB
    out << DatabaseKind::MongoDb << DatabaseKind::DocumentDb;
#else
    if (!workerExecutablePath(DriverPackage::MongoWorker).isEmpty())
        out << DatabaseKind::MongoDb << DatabaseKind::DocumentDb;
#endif
#ifdef QUESAIL_HAS_IOTDB
    out << DatabaseKind::IoTDb;
#endif
#ifdef QUESAIL_HAS_IGNITE3
    out << DatabaseKind::Ignite3;
#endif
#ifdef QUESAIL_HAS_FIREBIRD
    out << DatabaseKind::Firebird;
#endif
    if (!out.contains(DatabaseKind::Firebird) && probeFirebirdEmbeddedRuntime().available)
        out << DatabaseKind::Firebird;
#if defined(QUESAIL_HAS_REDIS) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    if (redisDriverAvailable()) out << DatabaseKind::Redis << DatabaseKind::Valkey << DatabaseKind::AliyunTair << DatabaseKind::Dragonfly << DatabaseKind::Garnet << DatabaseKind::FalkorDb << DatabaseKind::Kvrocks;
#endif
#ifdef QUESAIL_HAS_POSTGRES
    out << DatabaseKind::PostgreSQL << DatabaseKind::PolarDbPostgres << DatabaseKind::CockroachDb << DatabaseKind::YugabyteDb;
#endif
#ifdef QUESAIL_HAS_MYSQL
    out << DatabaseKind::MySQL << DatabaseKind::OceanBase << DatabaseKind::MariaDB << DatabaseKind::TiDB << DatabaseKind::PolarDbMySql << DatabaseKind::Doris << DatabaseKind::StarRocks;
#endif
#if defined(QUESAIL_HAS_SQLSERVER) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    out << DatabaseKind::SQLServer;
#endif
#ifdef QUESAIL_HAS_ORACLE
    out << DatabaseKind::Oracle;
#endif
#ifdef QUESAIL_HAS_OCEANBASE_ORACLE
    if (oceanBaseOracleClientAvailable()) out << DatabaseKind::OceanBaseOracle;
#endif
#ifdef QUESAIL_HAS_JDBC
    if (bundledJdbcAvailable()) {
        for (const auto &profile:manualJdbcProfiles()) out << profile.kind;
        out << DatabaseKind::Dameng << DatabaseKind::H2 << DatabaseKind::Kingbase
            << DatabaseKind::UxDb << DatabaseKind::GaussDb << DatabaseKind::Db2 << DatabaseKind::OpenGauss
            << DatabaseKind::Trino << DatabaseKind::PrestoSql << DatabaseKind::Access << DatabaseKind::Ignite2
            << DatabaseKind::Hive << DatabaseKind::SparkSql << DatabaseKind::Neo4j << DatabaseKind::Memgraph
            << DatabaseKind::Iris << DatabaseKind::Cache << DatabaseKind::Spanner << DatabaseKind::SpannerPostgres;
        for (const auto kind : {DatabaseKind::Oracle, DatabaseKind::SQLServer, DatabaseKind::OceanBaseOracle,
                                DatabaseKind::Firebird, DatabaseKind::Ignite3, DatabaseKind::IoTDb}) {
            if (!out.contains(kind)) out << kind;
        }
#ifndef QUESAIL_HAS_POSTGRES
        for (const auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::PolarDbPostgres,
                                DatabaseKind::CockroachDb, DatabaseKind::YugabyteDb}) {
            if (!out.contains(kind)) out << kind;
        }
#endif
    }
#endif
    for (const auto &profile:nativeWireProfiles()) if (out.contains(profile.protocol)) out << profile.kind;
    return out;
}

namespace {
bool isPostgresWireKind(DatabaseKind kind) {
    if (usesNativePostgres(kind)) return true;
    const auto* wire = nativeWireProfile(kind);
    return wire && wire->protocol == DatabaseKind::PostgreSQL;
}
} // namespace

bool hasNativeDriverCompiled(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::SQLite:
    case DatabaseKind::RabbitMq:
    case DatabaseKind::Etcd:
    case DatabaseKind::EtcdV2:
    case DatabaseKind::Databend:
    case DatabaseKind::CnosDb:
    case DatabaseKind::BigQuery:
    case DatabaseKind::Mqtt:
    case DatabaseKind::ClickHouse:
    case DatabaseKind::Tdengine:
    case DatabaseKind::Nats:
        return true;
    case DatabaseKind::RocketMq:
#ifdef QUESAIL_HAS_ROCKETMQ
        return true;
#else
        return false;
#endif
    case DatabaseKind::Kafka:
#ifdef QUESAIL_HAS_KAFKA
        return true;
#else
        return false;
#endif
    case DatabaseKind::ZooKeeper:
#ifdef QUESAIL_HAS_ZOOKEEPER
        return true;
#else
        return false;
#endif
    case DatabaseKind::Cassandra:
    case DatabaseKind::ScyllaDb:
#ifdef QUESAIL_HAS_CASSANDRA
        return true;
#else
        return false;
#endif
    case DatabaseKind::DuckDb:
#ifdef QUESAIL_HAS_DUCKDB
        return true;
#else
        return false;
#endif
    case DatabaseKind::MongoDb:
    case DatabaseKind::DocumentDb:
#ifdef QUESAIL_HAS_MONGODB
        return true;
#else
        return false;
#endif
    case DatabaseKind::IoTDb:
#ifdef QUESAIL_HAS_IOTDB
        return true;
#else
        return false;
#endif
    case DatabaseKind::Ignite3:
#ifdef QUESAIL_HAS_IGNITE3
        return true;
#else
        return false;
#endif
    case DatabaseKind::Firebird:
#ifdef QUESAIL_HAS_FIREBIRD
        return true;
#else
        return false;
#endif
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey: case DatabaseKind::AliyunTair: case DatabaseKind::Dragonfly: case DatabaseKind::Garnet: case DatabaseKind::FalkorDb: case DatabaseKind::Kvrocks:
#if defined(QUESAIL_HAS_REDIS) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
        return redisDriverAvailable();
#else
        return false;
#endif
    case DatabaseKind::SQLServer:
#if defined(QUESAIL_HAS_SQLSERVER) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
        return true;
#else
        return false;
#endif
    case DatabaseKind::Oracle:
#ifdef QUESAIL_HAS_ORACLE
        return true;
#else
        return false;
#endif
    case DatabaseKind::OceanBaseOracle:
#ifdef QUESAIL_HAS_OCEANBASE_ORACLE
        return oceanBaseOracleClientAvailable();
#else
        return false;
#endif
    default:
        break;
    }
    if (httpServiceInfo(kind) != nullptr) return true;
    if (isPostgresWireKind(kind)) {
#ifdef QUESAIL_HAS_POSTGRES
        return true;
#else
        return false;
#endif
    }
    const auto* wire = nativeWireProfile(kind);
    if (quesail::isMySqlFamily(kind) || isAnalyticalMySql(kind) ||
        (wire && wire->protocol == DatabaseKind::MySQL)) {
#ifdef QUESAIL_HAS_MYSQL
        return true;
#else
        return false;
#endif
    }
    return false;
}
QVector<DriverInfo> driverRegistry() {
    auto compiled = availableDrivers();
    QVector<DriverInfo> drivers{
        {DatabaseKind::ZooKeeper, "Apache ZooKeeper", "独立组件 · 节点与 ACL", {}, false, 2181},
        {DatabaseKind::RocketMq, "Apache RocketMQ", "NameServer / Broker Remoting", {}, false, 9876},
        {DatabaseKind::Ssh, "SSH", "libssh2 · 终端、SFTP、X11、端口转发与集群运维", {}, false, 22},
        {DatabaseKind::Telnet, "Telnet", "RFC 854 Telnet 终端与报文调试", {}, false, 23},
        {DatabaseKind::SerialPort, "串口通信", "RS-232 / USB-TTL 原生串口调试", {}, false, 0},
        {DatabaseKind::TcpSocket, "TCP 调试", "TCP Client / Server 原始报文收发", {}, false, 8080},
        {DatabaseKind::Kubernetes, "Kubernetes", "kubectl · 命名空间、Pod 与容器日志浏览", {}, true, 6443},
        {DatabaseKind::Ldap, "LDAP", "ldapsearch · 目录树与实体属性检索", {}, false, 389},
        {DatabaseKind::Nats, "NATS JetStream", "内置 NATS TCP/TLS 线协议", {}, false, 4222},
        {DatabaseKind::Mqtt, "MQTT", "MQTT 3.1.1 TCP / TLS", {}, false, 1883},
        {DatabaseKind::Kafka, "Apache Kafka", "独立组件 · 零 JRE Kafka 客户端", {}, false, 9092},
        {DatabaseKind::Ignite3, "Apache Ignite 3", "Ignite 3 官方 JDBC Thin / 原生客户端", {}, false, 10800},
        {DatabaseKind::BigQuery, "Google BigQuery", "Google BigQuery Jobs REST API · OAuth", {}, false, 443},
        {DatabaseKind::Spanner, "Google Cloud Spanner（GoogleSQL）", "Google Cloud Spanner JDBC · 应用默认凭据", {}, false, 443},
        {DatabaseKind::SpannerPostgres, "Google Cloud Spanner（PostgreSQL）", "Google Cloud Spanner JDBC · 应用默认凭据", {}, false, 443},
        {DatabaseKind::Iris, "InterSystems IRIS", "InterSystems IRIS Type 4 JDBC", {}, false, 1972},
        {DatabaseKind::Cache, "InterSystems Caché", "InterSystems Caché JDBC · 自选版本", {}, false, 1972},
        {DatabaseKind::NebulaGraph, "NebulaGraph", "独立组件 · NebulaGraph 3.8 客户端", {}, false, 9669},
        {DatabaseKind::Neo4j, "Neo4j", "Neo4j 官方 JDBC · Bolt 与 Cypher", {}, false, 7687}, {DatabaseKind::Memgraph, "Memgraph", "Bolt 与 Cypher（兼容 Neo4j 驱动）", {}, false, 7687},
        {DatabaseKind::IoTDb, "Apache IoTDB", "Apache IoTDB 官方 JDBC · 树模型 / 表模型", {}, false, 6667},
        {DatabaseKind::ScyllaDb, "ScyllaDB", "独立组件 · CQL 原生协议", {}, false, 9042},
        {DatabaseKind::Cassandra, "Apache Cassandra", "独立组件 · CQL 原生协议", {}, false, 9042},
        {DatabaseKind::Hive, "Apache Hive", "HiveServer2 官方 JDBC", {}, false, 10000},
        {DatabaseKind::SparkSql, "Apache Spark SQL", "Spark Thrift Server · HiveServer2 JDBC", {}, false, 10000},
        {DatabaseKind::Ignite2, "Apache Ignite 2", "Ignite 2 JDBC Thin", {}, false, 10800},
        {DatabaseKind::Tdengine, "TDengine", "内置 REST HTTP(S) / 可选本地 libtaos", {}, false, 6041},
        {DatabaseKind::Access, "Microsoft Access", "UCanAccess JDBC", {}, false, 0},
        {DatabaseKind::CnosDb, "CnosDB", "CnosDB HTTP SQL API", {}, false, 8902},
        {DatabaseKind::Databend, "Databend", "Databend HTTP Query API", {}, false, 8000},
        {DatabaseKind::Trino, "Trino", "Trino 官方 JDBC", {}, false, 8080},
        {DatabaseKind::PrestoSql, "PrestoSQL", "PrestoSQL 350 官方 JDBC", {}, false, 8080},
        {DatabaseKind::Etcd, "etcd", "etcd v3 gRPC Gateway · 键值与角色", {}, false, 2379},
        {DatabaseKind::EtcdV2, "etcd（v2 API）", "etcd v2 HTTP API · 目录与键值", {}, false, 2379},
        {DatabaseKind::RabbitMq, "RabbitMQ", "RabbitMQ Management HTTP API", {}, false, 15672},
        {DatabaseKind::Firebird, "Firebird", "Firebird Jaybird 官方 JDBC / 原生 fbclient", {}, false, 3050},
        {DatabaseKind::DuckDb, "DuckDB", "独立组件 · DuckDB 原生引擎", {}, false, 0},
#ifdef QUESAIL_HAS_CLICKHOUSE
        {DatabaseKind::ClickHouse, "ClickHouse", "ClickHouse 官方原生 TCP / HTTP", {}, false, 9000},
#else
        {DatabaseKind::ClickHouse, "ClickHouse", "内置 ClickHouse HTTP(S) 协议", {}, false, 8123},
#endif
        {DatabaseKind::OpenGauss, "openGauss", "基于 PostgreSQL 9.2 演进的独立内核 · openGauss 官方 JDBC", {}, false, 5432},
        {DatabaseKind::DocumentDb, "Amazon DocumentDB", "独立组件 · MongoDB 兼容协议", {}, false, 27017},
        {DatabaseKind::MongoDb, "MongoDB", "独立组件 · MongoDB 官方驱动", {}, false, 27017},
        {DatabaseKind::Doris, "Apache Doris", "MySQL 官方 C API · Doris MySQL 协议", {}, false, 9030},
        {DatabaseKind::StarRocks, "StarRocks", "MySQL 官方 C API · StarRocks MySQL 协议", {}, false, 9030},
        {DatabaseKind::CockroachDb, "CockroachDB", "基于 PostgreSQL wire 协议的分布式数据库 · 原生 libpq", {}, false, 26257},
        {DatabaseKind::YugabyteDb, "YugabyteDB YSQL", "基于 PostgreSQL 查询层的分布式数据库（YSQL）· 原生 libpq", {}, false, 5433},
        {DatabaseKind::SQLite, "SQLite", "SQLite 官方 C API", {}, false, 0},
        {DatabaseKind::MySQL, "MySQL", "Oracle MySQL 官方 libmysqlclient", {}, false, 3306},
        {DatabaseKind::MariaDB, "MariaDB", "基于 MySQL 分支的独立内核 · 原生 libmysqlclient（支持序列、Oracle 模式包、RETURNING 与系统版本表，与 MySQL 8.x 系统表及默认认证存在差异）", {}, false, 3306},
        {DatabaseKind::PostgreSQL, "PostgreSQL", "PostgreSQL 官方 libpq", {}, false, 5432},
        {DatabaseKind::Oracle, "Oracle", "Oracle JDBC Thin（免客户端） / ODPI-C (OCI)", {}, false, 1521},
        {DatabaseKind::TiDB, "TiDB", "基于 MySQL 协议的分布式 HTAP 数据库 · 原生 libmysqlclient（支持表、视图、序列、外键、放置策略与资源组；标准版不支持触发器、存储过程、事件与表空间）", {}, false, 4000},
        {DatabaseKind::OceanBaseOracle, "OceanBase（Oracle 模式）", "OceanBase 官方 JDBC / Connector/C", {}, false, 2881},
        {DatabaseKind::OceanBase, "OceanBase（MySQL 模式）", "MySQL 官方 C API · OceanBase 文档认可", {}, false, 2881},
        {DatabaseKind::SQLServer, "SQL Server", "Microsoft JDBC Thin（免客户端） / ODBC Driver 18 / 17", {}, false, 1433},
        {DatabaseKind::Dameng, "达梦 DM8", "达梦官方 JDBC · 内置 OpenJDK 25", {}, false, 5236},
        {DatabaseKind::Redis, "Redis", "Redis 官方 hiredis C API", {}, false, 6379},
        {DatabaseKind::Valkey, "Valkey", "hiredis · RESP", {}, false, 6379},
        {DatabaseKind::AliyunTair, "阿里云 Tair", "hiredis · RESP", {}, false, 6379}, {DatabaseKind::Dragonfly, "Dragonfly", "hiredis · RESP", {}, false, 6379}, {DatabaseKind::Garnet, "Garnet", "hiredis · RESP", {}, false, 6379}, {DatabaseKind::FalkorDb, "FalkorDB", "hiredis · RESP", {}, false, 6379}, {DatabaseKind::Kvrocks, "Apache Kvrocks", "hiredis · RESP（RocksDB 持久化）", {}, false, 6666},
        {DatabaseKind::H2, "H2", "H2 官方 JDBC", {}, false, 9092},
        {DatabaseKind::Kingbase, "金仓 KingbaseES", "基于 PostgreSQL 兼容内核（支持 Oracle/PG 模式）· 金仓官方 JDBC", {}, false, 54321},
        {DatabaseKind::UxDb, "优炫 UXDB", "基于 PostgreSQL 兼容内核 · 优炫官方 JDBC", {}, false, 5432},
        {DatabaseKind::GaussDb, "华为 GaussDB", "基于 openGauss / PostgreSQL 演进的华为内核 · 华为官方 JDBC", {}, false, 8000},
        {DatabaseKind::Db2, "IBM Db2", "IBM JCC Type 4 JDBC", {}, false, 50000},
        {DatabaseKind::PolarDbMySql, "PolarDB MySQL", "基于 MySQL 8.0 / 5.7 兼容内核 · 原生 libmysqlclient", {}, false, 3306},
        {DatabaseKind::PolarDbPostgres, "PolarDB PostgreSQL", "基于 PostgreSQL 兼容内核（含 Oracle 兼容包）· 原生 libpq", {}, false, 5432}};
    for (const auto &info : objectStorageDriverInfos()) drivers << info; for (const auto &info : extendedDriverInfos()) drivers << info;
    for (const auto &service : httpServiceInfos())
        drivers << DriverInfo{service.kind,QString::fromLatin1(service.name),usesTimeSeriesHttpQuery(service.kind) ? "原生 HTTP(S) · 时序查询" : "原生 HTTP(S) · 服务信息",{},false,service.port};
    for (const auto &preset:nativeWireProfiles()) {
        QString provider;
        switch (preset.kind) {
        case DatabaseKind::PolarDbX: provider = "基于 MySQL 协议的分布式数据库（CN/DN 分片架构）· 原生 libmysqlclient"; break;
        case DatabaseKind::PolarDbXStandard: provider = "基于 MySQL 8.0 + X-Paxos 一致性协议（三节点标准版）· 原生 libmysqlclient"; break;
        case DatabaseKind::GreatSql: provider = "基于 Percona / MySQL 8.0 兼容内核（支持 MGR、物化视图与序列）· 原生 libmysqlclient"; break;
        case DatabaseKind::Dolt: provider = "基于 MySQL 协议的版本控制数据库（分支与提交）· 原生 libmysqlclient"; break;
        case DatabaseKind::TdSql: provider = "基于 MySQL 兼容内核（腾讯云分布式）· 原生 libmysqlclient"; break;
        case DatabaseKind::GoldenDb: provider = "基于 MySQL 兼容内核（金篆分布式）· 原生 libmysqlclient"; break;
        case DatabaseKind::CustomMySql: provider = "基于 MySQL 兼容协议 · 原生 libmysqlclient（兼容自研或第三方 MySQL 分支）"; break;
        case DatabaseKind::TimescaleDb: provider = "基于 PostgreSQL 兼容内核（支持超表与连续聚合）· 原生 libpq"; break;
        case DatabaseKind::IvorySql: provider = "基于 PostgreSQL 兼容内核（支持 Oracle 模式）· 原生 libpq"; break;
        case DatabaseKind::MogDb: provider = "基于 openGauss 兼容内核 · 原生 libpq"; break;
        case DatabaseKind::HighGo: provider = "基于 PostgreSQL 兼容内核（支持 Oracle 兼容扩展）· 原生 libpq"; break;
        case DatabaseKind::Vastbase: provider = "基于 openGauss 兼容内核 · 原生 libpq"; break;
        case DatabaseKind::OpenTenBase: provider = "基于 PostgreSQL 的分布式数据库 · 原生 libpq"; break;
        case DatabaseKind::Cloudberry: provider = "基于 PostgreSQL / Greenplum 的 MPP 数据库 · 原生 libpq"; break;
        case DatabaseKind::GBase8c: provider = "基于 openGauss 的多模分布式数据库 · 原生 libpq"; break;
        case DatabaseKind::Doltgres: provider = "基于 PostgreSQL 协议的版本控制数据库 · 原生 libpq"; break;
        case DatabaseKind::CustomPostgres: provider = "基于 PostgreSQL 兼容协议 · 原生 libpq（兼容自研或第三方 PG 分支）"; break;
        default: provider = preset.protocol == DatabaseKind::MySQL ? "基于 MySQL 协议 · 原生 libmysqlclient" : "基于 PostgreSQL 协议 · 原生 libpq"; break;
        }
        drivers << DriverInfo{preset.kind,QString::fromUtf8(preset.name),provider,{},false,preset.port};
    }
    for (const auto &preset:manualJdbcProfiles()) {
        QString provider;
        switch (preset.kind) {
        case DatabaseKind::YashanDb: provider = QStringLiteral("自研高性能关系型数据库（兼容 Oracle 语法与系统视图）· 崖山官方 JDBC"); break;
        case DatabaseKind::MogDb: provider = QStringLiteral("基于 openGauss / PostgreSQL 兼容内核 · 云和恩墨 MogDB JDBC"); break;
        case DatabaseKind::GBase8s: provider = QStringLiteral("基于 Informix 兼容内核 · 南大通用 GBase 8s JDBC"); break;
        case DatabaseKind::GBase8a: provider = QStringLiteral("分布式分析型数据库 · 南大通用 GBase 8a JDBC"); break;
        case DatabaseKind::Oscar: provider = QStringLiteral("自研企业级关系型数据库 · 神通 OSCAR JDBC"); break;
        case DatabaseKind::SunDb: provider = QStringLiteral("自主分布式关系型数据库 · 科蓝 SUNDB JDBC"); break;
        case DatabaseKind::XuguDb: provider = QStringLiteral("分布式关系型数据库 · 虚谷 XuguDB JDBC"); break;
        default: provider = QStringLiteral("JDBC · 自选厂商驱动"); break;
        }
        drivers << DriverInfo{preset.kind,QString::fromUtf8(preset.name),provider,{},false,preset.port};
    }
    for (auto& driver : drivers) {
        driver.ready = driver.id == DatabaseKind::Ssh ? sshAvailable()
                     : isNonDatabaseConnection(driver.id) ? true
                     : compiled.contains(driver.id);
        driver.status = driver.ready ? "内置驱动已就绪" : "此构建未包含适配器";
        const auto managedPkg = managedPackageForDriver(driver.id);
        const bool isBuiltinHttp = isHttpMetadataService(driver.id) || driver.id == DatabaseKind::BigQuery ||
            driver.id == DatabaseKind::Databend || driver.id == DatabaseKind::CnosDb ||
            driver.id == DatabaseKind::Etcd || driver.id == DatabaseKind::EtcdV2 ||
            driver.id == DatabaseKind::RabbitMq || driver.id == DatabaseKind::Mqtt ||
            driver.id == DatabaseKind::RocketMq || driver.id == DatabaseKind::Nats ||
            driver.id == DatabaseKind::Tdengine;
        if (isBuiltinHttp) {
            driver.tier = DriverTier::BuiltinProtocol;
            if (driver.id == DatabaseKind::Tdengine) {
                driver.ready = true;
                driver.status = "内置 REST 协议已就绪，可选本地 libtaos";
            } else if (driver.id == DatabaseKind::Nats) {
                driver.ready = true;
                driver.status = "内置 NATS 协议已就绪";
            }
        }
        if (driver.id == DatabaseKind::ClickHouse) {
#ifdef QUESAIL_HAS_CLICKHOUSE
            driver.tier = DriverTier::BuiltinNative;
            driver.status = "内置 ClickHouse 原生驱动已就绪";
#else
            driver.tier = DriverTier::BuiltinProtocol;
            driver.status = "内置 HTTP(S) 协议已就绪（默认端口 8123）";
#endif
        }
        if (managedPkg && isWorkerPackage(*managedPkg)) {
            driver.componentKind = DriverComponentKind::WorkerExecutable;
            const bool workerPresent = !workerExecutablePath(*managedPkg).isEmpty();
            if (driver.id == DatabaseKind::ServiceBus) {
                driver.tier = DriverTier::BuiltinProtocol;
                driver.ready = true;
                if (workerPresent) {
                    driver.status = QStringLiteral("内置 ARM HTTP 已就绪，AMQP 消息组件已安装");
                } else {
                    const bool downloadable = !driverDownload(*managedPkg).asset.isEmpty();
                    driver.status = downloadable
                        ? QStringLiteral("内置 ARM HTTP 已就绪；消息收发需在驱动与运行时下载独立组件")
                        : QStringLiteral("内置 ARM HTTP 已就绪；消息收发需放置 Service Bus 独立组件");
                }
            } else if (driver.ready && !workerPresent) {
                driver.tier = DriverTier::BuiltinNative;
                driver.status = "内置原生驱动已就绪";
            } else {
                driver.tier = DriverTier::WorkerComponent;
                driver.ready = workerPresent;
                if (driver.ready) {
                    driver.status = driver.id == DatabaseKind::NebulaGraph
                        ? QStringLiteral("NebulaGraph 3.8 独立组件已就绪")
                        : QStringLiteral("独立组件已就绪");
                } else {
                    const bool downloadable = !driverDownload(*managedPkg).asset.isEmpty();
                    driver.status = downloadable
                        ? QStringLiteral("通过驱动与运行时下载安装独立组件")
                        : QStringLiteral("可将编译后的独立组件放入程序目录");
                }
            }
        }
        if (usesJdbcDriver(driver.id)) {
            const bool managed = managedPkg && isJdbcPackage(*managedPkg);
            driver.tier = managed ? DriverTier::ManagedJdbc : DriverTier::VendorJdbc;
            driver.componentKind = DriverComponentKind::JdbcJar;
            const bool hasJar = !managedJdbcJar(driver.id).isEmpty();
            if (!jdbcBridgeSupported()) {
                driver.status = "此构建未包含 JDBC 连接组件";
            } else if (!driver.ready) {
                driver.status = "请在驱动与运行时配置 Java 运行时";
            } else if (hasJar) {
                driver.status = managed ? "托管 JDBC 已安装，可自选覆盖" : "已导入厂商 JDBC JAR，可重新导入覆盖";
            } else if (managed) {
                driver.status = "可下载安装或选择官方 JDBC JAR";
            } else {
                driver.status = "请从厂商下载页获取 JAR 后导入，或在连接高级设置选择";
            }
        }
        if (isRedisFamily(driver.id) && managedRedisSupported()) {
            driver.componentKind = DriverComponentKind::NativeSharedLibrary;
            driver.status = driver.ready ? "原生驱动已就绪" : "通过驱动与运行时下载安装";
        }
#ifdef QUESAIL_HAS_DUCKDB
        if (driver.id == DatabaseKind::DuckDb) driver.status = quesail::trText(QStringLiteral("原生库 %1")).arg(duckDbClientVersion());
#endif
#ifdef QUESAIL_HAS_KAFKA
        if (driver.id == DatabaseKind::Kafka) driver.status = "librdkafka " + kafkaClientVersion();
#endif
        if (driver.id == DatabaseKind::Oracle) {
#ifdef QUESAIL_HAS_JDBC
            driver.tier = DriverTier::ManagedJdbc;
            driver.componentKind = DriverComponentKind::JdbcJar;
            const bool hasThin = !managedJdbcJar(DatabaseKind::Oracle).isEmpty();
            const bool jdbcReady = jdbcBridgeSupported() && bundledJdbcAvailable();
            if (hasThin && jdbcReady) {
                driver.ready = true;
                driver.status = "免客户端 JDBC Thin（ojdbc11）已安装，可切换本地 OCI 模式";
            } else if (jdbcReady) {
                driver.ready = true;
                driver.status = "可在驱动与运行时一键下载 ojdbc11（免客户端），或切换本地 OCI 模式";
            } else if (jdbcBridgeSupported()) {
                driver.status = "可在驱动与运行时安装 Java 与 ojdbc11（免客户端），或配置本地 Instant Client";
            } else
#endif
            if (driver.ready) {
                driver.status = "需要 Oracle Instant Client（运行时检查）";
            }
        }
        if (driver.id == DatabaseKind::SQLServer) {
            QString odbc;
#if defined(QUESAIL_HAS_SQLSERVER) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
            if (driver.ready) odbc = microsoftOdbcDriver(SqlServerOdbcDriver::Automatic);
#endif
#ifdef QUESAIL_HAS_JDBC
            driver.tier = DriverTier::ManagedJdbc; driver.componentKind = DriverComponentKind::JdbcJar;
            const bool hasThin = !managedJdbcJar(DatabaseKind::SQLServer).isEmpty();
            const bool jdbcReady = jdbcBridgeSupported() && bundledJdbcAvailable();
            driver.ready = !odbc.isEmpty() || jdbcReady;
            if (hasThin && jdbcReady && !odbc.isEmpty()) driver.status = quesail::trText(QStringLiteral("免客户端 JDBC 与 %1 均已就绪")).arg(odbc);
            else if (hasThin && jdbcReady) driver.status = "免客户端 JDBC Thin（mssql-jdbc）已安装，可切换本地 ODBC 模式";
            else if (!odbc.isEmpty()) driver.status = odbc;
            else if (jdbcReady) driver.status = "可在驱动与运行时一键下载 mssql-jdbc（免装 ODBC），或安装 Microsoft ODBC 18";
            else if (jdbcBridgeSupported()) driver.status = "可在驱动与运行时安装 Java 与 mssql-jdbc（免装 ODBC），或安装 Microsoft ODBC 18";
            else driver.status = "未安装 Microsoft ODBC Driver 18 / 17";
#elif defined(QUESAIL_HAS_SQLSERVER) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
            if (driver.ready) { driver.ready = !odbc.isEmpty(); driver.status = driver.ready ? odbc : "未安装 Microsoft ODBC Driver 18 / 17"; }
#endif
        }
        if (driver.id == DatabaseKind::OceanBaseOracle || driver.id == DatabaseKind::Firebird ||
            driver.id == DatabaseKind::Ignite3 || driver.id == DatabaseKind::IoTDb ||
            isPostgresWireKind(driver.id)) {
#ifdef QUESAIL_HAS_JDBC
            bool hasNative = false;
            if (driver.id == DatabaseKind::OceanBaseOracle) {
# ifdef QUESAIL_HAS_OCEANBASE_ORACLE
                hasNative = oceanBaseOracleClientAvailable();
# endif
            } else if (driver.id == DatabaseKind::Firebird) {
# ifdef QUESAIL_HAS_FIREBIRD
                hasNative = true;
# endif
            } else if (driver.id == DatabaseKind::Ignite3) {
# ifdef QUESAIL_HAS_IGNITE3
                hasNative = true;
# endif
            } else if (driver.id == DatabaseKind::IoTDb) {
# ifdef QUESAIL_HAS_IOTDB
                hasNative = true;
# endif
            } else if (isPostgresWireKind(driver.id)) {
# ifdef QUESAIL_HAS_POSTGRES
                hasNative = true;
# endif
            }
            if (!hasNative) {
                driver.tier = DriverTier::ManagedJdbc;
                driver.componentKind = DriverComponentKind::JdbcJar;
                const bool hasThin = !managedJdbcJar(driver.id).isEmpty();
                const bool jdbcReady = jdbcBridgeSupported() && bundledJdbcAvailable();
                if (hasThin && jdbcReady) {
                    driver.ready = true;
                    driver.status = "托管 JDBC 已安装，可直接使用";
                } else if (jdbcReady) {
                    driver.ready = true;
                    driver.status = "可在驱动与运行时一键下载托管 JDBC";
                } else if (jdbcBridgeSupported()) {
                    driver.status = "请在驱动与运行时配置 Java 并下载托管 JDBC";
                } else {
                    driver.status = "此构建未包含 JDBC 连接组件";
                }
            }
#else
            if (!driver.ready) {
                driver.tier = DriverTier::ManagedJdbc;
                driver.componentKind = DriverComponentKind::JdbcJar;
                driver.status = "此构建未包含 JDBC 连接组件";
            }
#endif
        }
    }
    return drivers;
}
namespace {
std::unique_ptr<Database> connectDirect(const ConnectionProfile& p,bool isolatedProcess=false) {
    if (auto ext = tryConnectExtendedDatabase(p)) return ext;
    if (p.driver == DatabaseKind::SQLite) { if (p.ssh.enabled) return connectSqliteSsh(p); if (!p.http.enabled && p.sqlite.sqlCipherEnabled) return openSqlCipherDatabase(p); return std::make_unique<SQLiteDatabase>(p); }
    if (p.driver == DatabaseKind::RabbitMq) return connectRabbitMq(p);
    if (isEtcd(p.driver)) return connectEtcd(p);
    if (p.driver == DatabaseKind::Databend) return connectDatabend(p);
    if (p.driver == DatabaseKind::CnosDb) return connectCnosDb(p);
    if (p.driver == DatabaseKind::BigQuery) return connectBigQuery(p);
    if (p.driver == DatabaseKind::NebulaGraph) return connectNebula(p);
    if (isHttpMetadataService(p.driver)) return connectHttpService(p);
    if (p.driver == DatabaseKind::Nats) {
#ifdef QUESAIL_HAS_NATS
        return connectNats(p);
#else
        return connectNatsWire(p);
#endif
    }
    if (p.driver==DatabaseKind::Mqtt) return connectMqtt(p);
    if (p.driver == DatabaseKind::IoTDb) {
#ifdef QUESAIL_HAS_IOTDB
        return connectIoTDb(p);
#elif defined(QUESAIL_HAS_JDBC)
        return connectIoTDbJdbc(p, isolatedProcess);
#endif
    }
    if (isCqlFamily(p.driver)) {
#ifdef QUESAIL_HAS_CASSANDRA
        return connectCassandra(p);
#else
        return connectCassandraWorker(p);
#endif
    }
    if (p.driver == DatabaseKind::Ignite3) {
#ifdef QUESAIL_HAS_IGNITE3
        return connectIgnite3(p);
#elif defined(QUESAIL_HAS_JDBC)
        return connectIgnite3Jdbc(p, isolatedProcess);
#endif
    }
    if (p.driver == DatabaseKind::Tdengine) {
#ifdef QUESAIL_HAS_TDENGINE
        if (!p.tdWsLibrary.trimmed().isEmpty())
            return connectTdengine(p);
#endif
        return connectTdengineHttp(p);
    }
#ifdef QUESAIL_HAS_ROCKETMQ
    if (p.driver == DatabaseKind::RocketMq) return connectRocketMq(p);
#endif
    if (p.driver == DatabaseKind::Kafka) {
#ifdef QUESAIL_HAS_KAFKA
        return connectKafka(p);
#else
        return connectKafkaWorker(p);
#endif
    }
    if (p.driver == DatabaseKind::ZooKeeper) {
#ifdef QUESAIL_HAS_ZOOKEEPER
        return connectZooKeeper(p);
#else
        return connectZooKeeperWorker(p);
#endif
    }
    if (p.driver == DatabaseKind::Firebird) {
        if (p.firebirdEmbedded)
            return openNativeDriverWithIsolationSeam(p, [&] { return connectFirebirdEmbedded(p); });
#ifdef QUESAIL_HAS_FIREBIRD
        return openNativeDriverWithIsolationSeam(p, [&] { return connectFirebird(p); });
#elif defined(QUESAIL_HAS_JDBC)
        return connectFirebirdJdbc(p, isolatedProcess);
#endif
    }
    if (p.driver == DatabaseKind::DuckDb) {
#ifdef QUESAIL_HAS_DUCKDB
        return openNativeDriverWithIsolationSeam(p, [&] { return connectDuckDb(p); });
#else
        return connectDuckDbWorker(p);
#endif
    }
    if (p.driver == DatabaseKind::ClickHouse) {
#ifdef QUESAIL_HAS_CLICKHOUSE
        return openWithClusterSeedFailover(p, 9000, false, [](const ConnectionProfile& s){ return connectClickHouse(s); });
#else
        return openWithClusterSeedFailover(p, 8123, false, [](const ConnectionProfile& s){ return connectClickHouseHttp(s); });
#endif
    }
    if (isMongoFamily(p.driver)) {
#ifdef QUESAIL_HAS_MONGODB
        return connectMongoDb(p);
#else
        return connectMongoWorker(p);
#endif
    }
#ifdef QUESAIL_HAS_POSTGRES
    if (isPostgresWireKind(p.driver)) return std::make_unique<PostgresDatabase>(p);
#elif defined(QUESAIL_HAS_JDBC)
    if (isPostgresWireKind(p.driver)) return connectPostgresJdbc(p, isolatedProcess);
#endif
#ifdef QUESAIL_HAS_MYSQL
    if (quesail::isMySqlFamily(p.driver) || isAnalyticalMySql(p.driver) ||
        (nativeWireProfile(p.driver) && nativeWireProfile(p.driver)->protocol==DatabaseKind::MySQL))
        return openWithClusterSeedFailover(p, 3306, true, [](const ConnectionProfile& s){ return std::make_unique<MySqlDatabase>(s); });
#endif
    if (p.driver == quesail::DatabaseKind::SQLServer) {
#ifdef QUESAIL_HAS_JDBC
        bool useThin = sqlServerUsesJdbcThin(p);
        if (!useThin && p.advanced.sqlServerDriverMode == SqlServerDriverMode::Automatic &&
            p.advanced.sqlServerOdbcDriver == SqlServerOdbcDriver::Automatic) {
#if defined(QUESAIL_HAS_SQLSERVER) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
            useThin = microsoftOdbcDriver(SqlServerOdbcDriver::Automatic).isEmpty();
#else
            useThin = true;
#endif
        }
        if (useThin) return connectSqlServerJdbc(p, isolatedProcess);
#endif
#if defined(QUESAIL_HAS_SQLSERVER) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
        return openNativeDriverWithIsolationSeam(p, [&] { return connectSqlServer(p); });
#else
        fail("此构建未包含 SQL Server ODBC 适配器，请使用免客户端 JDBC Thin 模式");
#endif
    }
    if (p.driver == quesail::DatabaseKind::Oracle) {
#ifdef QUESAIL_HAS_JDBC
        if (oracleUsesJdbcThin(p)) return connectOracleJdbc(p, isolatedProcess);
#endif
#ifdef QUESAIL_HAS_ORACLE
        return openNativeDriverWithIsolationSeam(p, [&] { return connectOracle(p); });
#else
        fail("此构建未包含 Oracle 本地客户端适配器，请使用免客户端 JDBC Thin 模式");
#endif
    }
#if defined(QUESAIL_HAS_REDIS) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    if (isRedisFamily(p.driver))
        return openNativeDriverWithIsolationSeam(p, [&] { return connectRedis(p); });
#endif
    if (usesJdbcDriver(p.driver)) {
#ifdef QUESAIL_HAS_JDBC
        return p.driver == DatabaseKind::Dameng ? connectDameng(p) : connectJdbcProduct(p,isolatedProcess);
#else
        fail("此构建未包含 JDBC 组件");
#endif
    }
    if (p.driver == DatabaseKind::OceanBaseOracle) {
#ifdef QUESAIL_HAS_OCEANBASE_ORACLE
        if (oceanBaseOracleClientAvailable())
            return openNativeDriverWithIsolationSeam(p, [&] { return connectOceanBaseOracle(p); });
#endif
#ifdef QUESAIL_HAS_JDBC
        return connectOceanBaseOracleJdbc(p, isolatedProcess);
#else
        fail("此构建未包含 OceanBase Oracle 模式所需的 Connector/C 或 JDBC 组件");
#endif
    }
    fail("此构建未包含所选数据库驱动");
}
// One lease covers the whole transport and native session lifetime, including
// short-lived metadata/design connections opened outside QueryService's cache.
class SessionLease final {
    QString key_;
    static std::mutex& mutex(){static std::mutex value;return value;}
    static QHash<QString,int>& counts(){static QHash<QString,int> value;return value;}
public:
    explicit SessionLease(const ConnectionProfile& p):key_(p.id.isEmpty()?databaseKindKey(p.driver)+"\n"+p.host+"\n"+QString::number(p.port)+"\n"+p.user+"\n"+p.database:p.id){
        std::lock_guard<std::mutex> lock(mutex());const int count=counts().value(key_);
        if(p.advanced.maxSessions>0 && count>=p.advanced.maxSessions)fail("已达到此连接的最大会话数，请关闭不用的查询会话后重试");
        counts()[key_]=count+1;
    }
    ~SessionLease(){std::lock_guard<std::mutex> lock(mutex());auto it=counts().find(key_);if(it!=counts().end() && --it.value()==0)counts().erase(it);}
    SessionLease(const SessionLease&)=delete;
    SessionLease& operator=(const SessionLease&)=delete;
};
class ForwardingDatabase : public Database {
    Database* inner_;
protected:
    explicit ForwardingDatabase(Database* inner) : inner_(inner) {}
public:
    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        if (definitionMode_)
            return inner_->executeDefinition(sql, limits, cancel);
        if (preview_)
            return inner_->executeWithPreview(sql, nullptr, limits, cancel, preview_);
        return inner_->execute(sql, limits, cancel);
    }
    BatchExecutionResult executeBatch(const QStringList& statements, const Cancellation& cancel) override {
        return inner_->executeBatch(statements, cancel);
    }
    BatchExecutionResult executePreparedBatch(const QString& sql, const QVector<QVector<QVariant>>& paramRows,
                                              const Cancellation& cancel) override {
        return inner_->executePreparedBatch(sql, paramRows, cancel);
    }
    QueryResult executeBound(const QString &sql, const QVector<QVariant> &values,
                             QueryLimits limits, const Cancellation &cancel) override {
        if (definitionMode_)
            return inner_->executeDefinition(sql, limits, cancel, values);
        if (preview_)
            return inner_->executeWithPreview(sql, &values, limits, cancel, preview_);
        return inner_->executeBound(sql, values, limits, cancel);
    }
    QueryResult executeAgentRead(const QString &sql, QueryLimits limits, const Cancellation &cancel,
                                 const QVector<QVariant> &parameters) override {
        return inner_->executeAgentRead(sql, limits, cancel, parameters);
    }
    QueryResult readPreparedPlan(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return inner_->readPreparedPlan(sql, limits, cancel);
    }
    JdbcDebugState jdbcDebug(const JdbcDebugRequest& request, const Cancellation& cancel) override {
        return inner_->jdbcDebug(request, cancel);
    }
    TransactionState transactionState() const override { return inner_->transactionState(); }
    bool healthy() const override { return inner_->healthy(); }
    void *queryTrait(DriverTraitId id) override { return inner_ ? inner_->queryTrait(id) : nullptr; }
    void setAutoCommit(bool value) override { inner_->setAutoCommit(value); }
    void setJdbcSerializable(const Cancellation& token) override { inner_->setJdbcSerializable(token); }
    void setQuerySchema(const QString& schema, const Cancellation& token) override { inner_->setQuerySchema(schema, token); }
    QueryResult transaction(TransactionAction action, const Cancellation& cancel) override { return inner_->transaction(action, cancel); }
    CatalogResult nativeCatalog(const CatalogNode &node, const Cancellation &cancel) override { return inner_->nativeCatalog(node, cancel); }
    CqlPage readCqlPage(const QString& query, const QVector<QVariant>& args, const QByteArray& state,
                        QueryLimits limits, const Cancellation& cancel) override {
        return inner_->readCqlPage(query, args, state, limits, cancel);
    }
    QueryResult executeJdbcPage(const QString& sql, const QVector<QVariant>& args, int offset, QueryLimits limits,
                                const Cancellation& cancel) override {
        return inner_->executeJdbcPage(sql, args, offset, limits, cancel);
    }
    QueryResult executeJdbcWithWarnings(const QString& sql, const QVector<QVariant>& args, QueryLimits limits,
                                        const Cancellation& cancel) override {
        return inner_->executeJdbcWithWarnings(sql, args, limits, cancel);
    }
    QueryResult executeJdbcCall(const QString& sql, const QVector<JdbcCallParameter>& args, QueryLimits limits,
                                const Cancellation& cancel, bool collectWarnings) override {
        return inner_->executeJdbcCall(sql, args, limits, cancel, collectWarnings);
    }
    QueryResult jdbcMetadata(JdbcMetadata kind, const QString& schema, const QString& object, QueryLimits limits,
                             const Cancellation& cancel) override {
        return inner_->jdbcMetadata(kind, schema, object, limits, cancel);
    }
    NamespaceResult dropDb2Schema(const QString& schema, const Cancellation& cancel) override {
        return inner_->dropDb2Schema(schema, cancel);
    }
    QString readDb2SchemaDdl(const QString& schema, const Cancellation& cancel) override {
        return inner_->readDb2SchemaDdl(schema, cancel);
    }
    QString readDb2TableDdl(const QString& schema, const QString& table, const Cancellation& cancel) override {
        return inner_->readDb2TableDdl(schema, table, cancel);
    }
    QueryResult irisSource(const IrisSourceRequest& request, const Cancellation& cancel) override {
        return inner_->irisSource(request, cancel);
    }
    QueryResult redisKeys(QueryLimits limits, const Cancellation& cancel) override { return inner_->redisKeys(limits, cancel); }
    QueryResult redisScan(const RedisScanRequest& request, QueryLimits limits, const Cancellation& cancel) override {
        return inner_->redisScan(request, limits, cancel);
    }
    QueryResult redisOperation(const RedisOperationRequest& request, QueryLimits limits, const Cancellation& cancel,
                               const std::function<void(const QueryResult&)> &preview) override {
        return inner_->redisOperation(request, limits, cancel, preview);
    }
    QueryResult redisPreview(const QByteArray& key, QueryLimits limits, const Cancellation& cancel,
                             const RedisValuePage& page) override {
        return inner_->redisPreview(key, limits, cancel, page);
    }
    QStringList tables() override { return inner_->tables(); }
    QString serverVersion() override { return inner_->serverVersion(); }
};
class LeasedDatabase final : public ForwardingDatabase {
    // Reverse member destruction closes the DB before releasing its slot.
    std::unique_ptr<SessionLease> lease_;
    std::unique_ptr<Database> database_;
public:
    LeasedDatabase(std::unique_ptr<SessionLease> lease, std::unique_ptr<Database> db)
        : ForwardingDatabase(db.get()), lease_(std::move(lease)), database_(std::move(db)) {}
};
class TunnelDatabase final : public ForwardingDatabase {
    // Reverse member destruction closes the DB before closing its SSH tunnel.
    std::unique_ptr<SshTunnel> tunnel_;
    std::unique_ptr<Database> database_;
public:
    TunnelDatabase(std::unique_ptr<SshTunnel> tunnel, std::unique_ptr<Database> database) : ForwardingDatabase(database.get()), tunnel_(std::move(tunnel)), database_(std::move(database)) {}
    bool healthy() const override { return (!tunnel_ || tunnel_->active()) && ForwardingDatabase::healthy(); }
};
}
static std::unique_ptr<Database> connectDatabaseSession(const ConnectionProfile& original,bool isolatedProcess){
    if (original.driver == DatabaseKind::Ssh) fail("请在 SSH 工作区打开此连接");
    if (isObjectStorage(original.driver)) fail("请在对象存储工作区打开此连接");
    if (isCommProtocol(original.driver)) fail("请在通信调试工作区打开此连接");
    if (isInfraService(original.driver)) fail("请在基础设施浏览工作区打开此连接");
    if(!versionBelongsTo(original.version,original.driver))fail("数据库版本与类型不匹配");auto p=resolveCredentials(original);validateConnectionOptions(p);
    auto lease=std::make_unique<SessionLease>(p);
    if(p.http.enabled){if(!p.advanced.initialSql.trimmed().isEmpty())fail("HTTP 隧道不支持跨请求保存初始会话设置");return std::make_unique<LeasedDatabase>(std::move(lease),connectHttpTunnel(p)); }
    std::unique_ptr<SshTunnel> tunnel;if(p.ssh.enabled && p.driver!=DatabaseKind::SQLite &&
        !(isRedisFamily(p.driver) && p.redis.mode!=RedisMode::Standalone)){tunnel=openSshTunnel(p);p.transportHost="127.0.0.1";p.transportPort=tunnel->port();}
    auto database=connectDirect(p,isolatedProcess);
    if(isCommandDatabase(p.driver) && !isRedisFamily(p.driver) && !p.advanced.initialSql.trimmed().isEmpty()){
        const auto result=database->execute(p.advanced.initialSql,{},cancellation());
        if(!result.error.isEmpty())fail(quesail::trText(QStringLiteral("%1 初始命令失败：%2")).arg(databaseKindName(p.driver), result.error));
    }else if(isRedisFamily(p.driver)){
        for(const auto& line:p.advanced.initialSql.split('\n')){
            const auto result=database->execute(line,{},cancellation());
            if(!result.error.isEmpty())fail(quesail::trText(QStringLiteral("Redis 初始命令失败：%1")).arg(result.error));
        }
    }else if(!p.advanced.initialSql.trimmed().isEmpty()){
        const auto dialect=connectionScriptDialect(p);
        const auto bytes=p.advanced.initialSql.toUtf8();const auto spans=sql::splitStatements(std::string_view(bytes.constData(),bytes.size()),dialect);
        int index=0;for(const auto& span:spans){++index;const auto original=sql::statementSource(std::string_view(bytes.constData(),bytes.size()),span,dialect);const auto statement=QString::fromUtf8(original.data(),int(original.size()));auto result=span.compound?database->executeDefinition(statement,{},cancellation()):database->execute(statement,{},cancellation());if(!result.error.isEmpty() || result.cancelled)fail(quesail::trText(QString("初始查询第 %1 条失败：")).arg(index)+result.error);}
    }
    if (usesSparkObjectDialect(p.driver) && !p.sparkJdbcSchema.isNull() && !p.database.isEmpty()) {
        if (!kyuubiSparkSession(*database,p,cancellation()))
            fail("当前 Kyuubi 后端不支持 Spark Catalog。");
        const auto scope=database->execute("USE "+quoteIdentifier(p.database,p.driver),{},cancellation());
        if (scope.cancelled || !scope.error.isEmpty()) fail(quesail::trText(QStringLiteral("Spark Catalog 切换失败：%1")).arg(scope.error));
    }
    if ((p.driver==DatabaseKind::Impala || usesTranswarpWarehouse(p.driver)) && !p.database.isEmpty()) {
        const auto scope=database->execute("USE "+quoteIdentifier(p.database,p.driver),{},cancellation());
        if (scope.cancelled || !scope.error.isEmpty()) fail(quesail::trText(QStringLiteral("%1 数据库切换失败：%2")).arg(databaseKindName(p.driver), scope.error));
    }
    if(tunnel)database=std::make_unique<TunnelDatabase>(std::move(tunnel),std::move(database));
    return std::make_unique<LeasedDatabase>(std::move(lease),std::move(database));
}

std::unique_ptr<Database> connectDatabase(const ConnectionProfile& p){return connectDatabaseSession(p,false);}
std::unique_ptr<Database> connectDebugDatabase(const ConnectionProfile& p){return connectDatabaseSession(p,true);}

bool isMySqlExpiredPasswordError(unsigned int errorCode, const QString& message) {
    if (errorCode == 1820 || errorCode == 1862)
        return true;
    const QString lower = message.toLower();
    return lower.contains(QLatin1String("1820")) ||
           lower.contains(QLatin1String("1862")) ||
           lower.contains(QLatin1String("must reset your password")) ||
           lower.contains(QLatin1String("password has expired"));
}

QString mysqlChangeExpiredPasswordSql(const QString& newPassword) {
    if (newPassword.isEmpty() || newPassword.contains(QChar(0)))
        throw std::runtime_error("新密码不能为空或包含空字符");
    QString escaped = newPassword;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("ALTER USER USER() IDENTIFIED BY '") + escaped + QLatin1Char('\'');
}

QString normalizePostgresClientEncoding(const QString& charset) {
    const QString upper = charset.trimmed().toUpper();
    if (upper.isEmpty() || upper == "UTF-8" || upper == "UTF8" || upper == "UTF8MB4" || upper == "UNICODE")
        return QStringLiteral("UTF8");
    if (upper == "GB18030")
        return QStringLiteral("GB18030");
    if (upper == "GBK" || upper == "CP936" || upper == "MS936")
        return QStringLiteral("GBK");
    if (upper == "GB2312" || upper == "EUC_CN" || upper == "EUC-CN")
        return QStringLiteral("EUC_CN");
    if (upper == "LATIN1" || upper == "ISO-8859-1")
        return QStringLiteral("LATIN1");
    return upper;
}

QByteArray encodeClientText(const QString& charset, const QString& text) {
    return ClientCodec(charset).encode(text);
}

QString decodeClientText(const QString& charset, const QByteArray& bytes) {
    return ClientCodec(charset).decode(bytes.constData(), int(bytes.size()));
}

quint32 effectiveOracleCallTimeoutMs(int readTimeoutSeconds) {
    if (readTimeoutSeconds <= 0)
        return 0u;
    const qint64 ms = qint64(readTimeoutSeconds) * 1000LL;
    return quint32(std::min<qint64>(ms, std::numeric_limits<quint32>::max()));
}

namespace {
struct HostDnsCacheEntry {
    QStringList addresses;
    std::chrono::steady_clock::time_point expiresAt;
};

struct HostDnsCacheState {
    std::mutex mutex;
    QHash<QString, HostDnsCacheEntry> entries;
};

HostDnsCacheState& hostDnsCache() {
    static HostDnsCacheState state;
    return state;
}

QString normalizeDnsCacheKey(const QString& hostname) {
    QString key = hostname.trimmed().toLower();
    while (key.endsWith(QLatin1Char('.')))
        key.chop(1);
    return key;
}
} // namespace

bool isMdnsLocalHostname(const QString& hostname) {
    const QString key = normalizeDnsCacheKey(hostname);
    return key.size() > 6 && key.endsWith(QStringLiteral(".local"));
}

QStringList cachedHostAddressLookup(const QString& hostname, int ttlMs) {
    const QString trimmed = hostname.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (!QHostAddress(trimmed).isNull())
        return {trimmed};

    const QString key = normalizeDnsCacheKey(trimmed);
    const auto now = std::chrono::steady_clock::now();
    {
        auto& cache = hostDnsCache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        const auto it = cache.entries.find(key);
        if (it != cache.entries.end()) {
            if (it->expiresAt > now)
                return it->addresses;
            cache.entries.erase(it);
        }
    }

    QStringList resolved;
    for (const auto& addr : QHostInfo::fromName(trimmed).addresses()) {
        const QString text = addr.toString();
        if (!text.isEmpty() && !resolved.contains(text))
            resolved.append(text);
    }

    if (ttlMs > 0 && !resolved.isEmpty() && isMdnsLocalHostname(trimmed)) {
        auto& cache = hostDnsCache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache.entries.insert(key, HostDnsCacheEntry{resolved, now + std::chrono::milliseconds(ttlMs)});
    }
    return resolved;
}

void invalidateCachedHostAddress(const QString& hostname) {
    auto& cache = hostDnsCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (hostname.trimmed().isEmpty()) {
        cache.entries.clear();
        return;
    }
    cache.entries.remove(normalizeDnsCacheKey(hostname));
}

void seedCachedHostAddressForTest(const QString& hostname, const QStringList& addresses, int ttlMs) {
    const QString key = normalizeDnsCacheKey(hostname);
    if (key.isEmpty())
        return;
    const auto now = std::chrono::steady_clock::now();
    const auto expiry = ttlMs <= 0 ? (now - std::chrono::milliseconds(1))
                                   : (now + std::chrono::milliseconds(ttlMs));
    auto& cache = hostDnsCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.entries.insert(key, HostDnsCacheEntry{addresses, expiry});
}

bool isTransientDisconnectError(const QString& errorMessage) {
    const QString lower = errorMessage.trimmed().toLower();
    if (lower.isEmpty())
        return false;
    static const QStringList hardErrors{
        QStringLiteral("syntax error"),
        QStringLiteral("access denied"),
        QStringLiteral("permission denied"),
        QStringLiteral("authentication failed"),
        QStringLiteral("duplicate key"),
        QStringLiteral("unique constraint"),
        QStringLiteral("does not exist"),
        QStringLiteral("unknown column")
    };
    for (const auto& hard : hardErrors) {
        if (lower.contains(hard))
            return false;
    }
    static const QStringList disconnectSignals{
        QStringLiteral("server closed the connection"),
        QStringLiteral("connection closed"),
        QStringLiteral("broken pipe"),
        QStringLiteral("connection reset"),
        QStringLiteral("mysql server has gone away"),
        QStringLiteral("lost connection to"),
        QStringLiteral("ora-03113"),
        QStringLiteral("ora-03114"),
        QStringLiteral("ora-03135"),
        QStringLiteral("ora-12571"),
        QStringLiteral("communication link failure"),
        QStringLiteral("unexpected eof"),
        QStringLiteral("eof on connection"),
        QStringLiteral("connection timed out"),
        QStringLiteral("socket closed"),
        QStringLiteral("terminating connection due to")
    };
    for (const auto& sig : disconnectSignals) {
        if (lower.contains(sig))
            return true;
    }
    return false;
}

int computeReconnectBackoffMs(int attempt, int baseMs, int maxMs) {
    const int safeBase = qBound(50, baseMs, 60000);
    const int safeMax = qMax(safeBase, qMin(maxMs, 300000));
    const int clampedAttempt = qBound(1, attempt, 16);
    qint64 delay = safeBase;
    for (int i = 1; i < clampedAttempt; ++i) {
        if (delay >= safeMax)
            return safeMax;
        delay = qMin<qint64>(safeMax, delay * 2);
    }
    return int(delay);
}

QString normalizeIndentedInListSql(const QString& sql) {
    if (!sql.contains(QLatin1Char('\n')) && !sql.contains(QLatin1Char('\r')))
        return sql;

    QString out;
    out.reserve(sql.size());
    const int n = sql.size();
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inLineComment = false;
    bool inBlockComment = false;
    int inListParenDepth = 0;

    auto isInKeywordAt = [&](int i) -> bool {
        if (i < 1)
            return false;
        const int start = i - 1;
        // Walk backwards across optional spaces to find "IN"
        int p = i;
        while (p > 0 && sql.at(p - 1).isSpace())
            --p;
        if (p < 2)
            return false;
        const QChar c1 = sql.at(p - 2);
        const QChar c2 = sql.at(p - 1);
        if (!((c1 == QLatin1Char('I') || c1 == QLatin1Char('i')) &&
              (c2 == QLatin1Char('N') || c2 == QLatin1Char('n')))) {
            return false;
        }
        if (p >= 3) {
            const QChar before = sql.at(p - 3);
            if (before.isLetterOrNumber() || before == QLatin1Char('_'))
                return false;
        }
        Q_UNUSED(start);
        return true;
    };

    for (int i = 0; i < n; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();

        if (inLineComment) {
            out.append(ch);
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            out.append(ch);
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                out.append(next);
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            out.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\'')) {
                    out.append(next);
                    ++i;
                } else {
                    inSingle = false;
                }
            }
            continue;
        }
        if (inDouble) {
            out.append(ch);
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"')) {
                    out.append(next);
                    ++i;
                } else {
                    inDouble = false;
                }
            }
            continue;
        }
        if (inBacktick) {
            out.append(ch);
            if (ch == QLatin1Char('`')) {
                if (next == QLatin1Char('`')) {
                    out.append(next);
                    ++i;
                } else {
                    inBacktick = false;
                }
            }
            continue;
        }

        if (ch == QLatin1Char('\'')) {
            inSingle = true;
            out.append(ch);
        } else if (ch == QLatin1Char('"')) {
            inDouble = true;
            out.append(ch);
        } else if (ch == QLatin1Char('`')) {
            inBacktick = true;
            out.append(ch);
        } else if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            out.append(ch);
            out.append(next);
            ++i;
        } else if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            out.append(ch);
            out.append(next);
            ++i;
        } else if (ch == QLatin1Char('(')) {
            if (inListParenDepth > 0 || isInKeywordAt(i))
                ++inListParenDepth;
            out.append(ch);
        } else if (ch == QLatin1Char(')')) {
            if (inListParenDepth > 0) {
                --inListParenDepth;
                if (!out.isEmpty() && out.at(out.size() - 1) == QLatin1Char(' '))
                    out.chop(1);
            }
            out.append(ch);
        } else if (inListParenDepth > 0 && ch.isSpace()) {
            while (i + 1 < n && sql.at(i + 1).isSpace()) ++i;
            if (i + 1 < n && sql.at(i + 1) == QLatin1Char(')')) continue;
            if (!out.isEmpty() && out.at(out.size() - 1) != QLatin1Char(' ') &&
                out.at(out.size() - 1) != QLatin1Char('(')) {
                out.append(QLatin1Char(' '));
            }
        } else {
            out.append(ch);
        }
    }
    return out;
}

QString normalizeIanaTimeZone(const QString &timeZone) {
    const QString trimmed = timeZone.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QHash<QString, QString> kAliases{
        {QStringLiteral("asia/calcutta"), QStringLiteral("Asia/Kolkata")},
        {QStringLiteral("europe/kiev"), QStringLiteral("Europe/Kyiv")},
        {QStringLiteral("asia/saigon"), QStringLiteral("Asia/Ho_Chi_Minh")},
        {QStringLiteral("asia/katmandu"), QStringLiteral("Asia/Kathmandu")},
        {QStringLiteral("asia/rangoon"), QStringLiteral("Asia/Yangon")},
        {QStringLiteral("asia/ulan_bator"), QStringLiteral("Asia/Ulaanbaatar")},
        {QStringLiteral("asia/chungking"), QStringLiteral("Asia/Shanghai")},
        {QStringLiteral("asia/harbin"), QStringLiteral("Asia/Shanghai")},
        {QStringLiteral("asia/chongqing"), QStringLiteral("Asia/Shanghai")},
        {QStringLiteral("asia/kashgar"), QStringLiteral("Asia/Urumqi")},
        {QStringLiteral("asia/macao"), QStringLiteral("Asia/Macau")},
        {QStringLiteral("asia/thimbu"), QStringLiteral("Asia/Thimphu")},
        {QStringLiteral("america/buenos_aires"), QStringLiteral("America/Argentina/Buenos_Aires")},
        {QStringLiteral("america/godthab"), QStringLiteral("America/Nuuk")},
        {QStringLiteral("pacific/ponape"), QStringLiteral("Pacific/Pohnpei")},
        {QStringLiteral("us/eastern"), QStringLiteral("America/New_York")},
        {QStringLiteral("us/central"), QStringLiteral("America/Chicago")},
        {QStringLiteral("us/mountain"), QStringLiteral("America/Denver")},
        {QStringLiteral("us/pacific"), QStringLiteral("America/Los_Angeles")},
        {QStringLiteral("prc"), QStringLiteral("Asia/Shanghai")},
        {QStringLiteral("z"), QStringLiteral("UTC")},
        {QStringLiteral("gmt+0"), QStringLiteral("UTC")},
        {QStringLiteral("etc/gmt+0"), QStringLiteral("UTC")},
        {QStringLiteral("etc/utc"), QStringLiteral("UTC")},
    };
    const auto it = kAliases.constFind(trimmed.toLower());
    return it != kAliases.cend() ? *it : trimmed;
}

bool isUnknownDatabaseError(const QString &errorMessage, QString *missingDatabaseOut) {
    if (missingDatabaseOut)
        missingDatabaseOut->clear();
    const QString trimmed = errorMessage.trimmed();
    if (trimmed.isEmpty())
        return false;

    static const QRegularExpression mysqlRe(
        QStringLiteral("Unknown database\\s+'([^']*)'"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = mysqlRe.match(trimmed); m.hasMatch()) {
        if (missingDatabaseOut)
            *missingDatabaseOut = m.captured(1);
        return true;
    }

    static const QRegularExpression pgRe(
        QStringLiteral("database\\s+\"([^\"]+)\"\\s+does not exist"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = pgRe.match(trimmed); m.hasMatch()) {
        if (missingDatabaseOut)
            *missingDatabaseOut = m.captured(1);
        return true;
    }

    static const QRegularExpression mssqlRe(
        QStringLiteral("Cannot open database\\s+\"([^\"]+)\""),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = mssqlRe.match(trimmed); m.hasMatch()) {
        if (missingDatabaseOut)
            *missingDatabaseOut = m.captured(1);
        return true;
    }

    return trimmed.contains(QStringLiteral("ERROR 1049"), Qt::CaseInsensitive);
}

DuckDbVersionMismatchHint diagnoseDuckDbVersionMismatch(const QString &errorMessage) {
    DuckDbVersionMismatchHint hint;
    const QString trimmed = errorMessage.trimmed();
    if (trimmed.isEmpty())
        return hint;

    static const QRegularExpression pairRe(
        QStringLiteral("version\\s+number\\s+(\\d+)(?:[^\\n]*?only\\s+(?:read|supports?)\\s+version(?:\\s+number)?\\s+(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression storageRe(
        QStringLiteral("(?:storage|serialization)\\s+version\\s+(\\d+)"),
        QRegularExpression::CaseInsensitiveOption);

    const auto pairMatch = pairRe.match(trimmed);
    const auto storageMatch = storageRe.match(trimmed);
    const bool hasKeywords = pairMatch.hasMatch() || storageMatch.hasMatch() ||
        trimmed.contains(QStringLiteral("newer version of DuckDB"), Qt::CaseInsensitive) ||
        trimmed.contains(QStringLiteral("incompatible DuckDB"), Qt::CaseInsensitive);
    if (!hasKeywords)
        return hint;

    hint.detected = true;
    if (pairMatch.hasMatch()) {
        hint.fileStorageVersion = pairMatch.captured(1);
        hint.supportedVersion = pairMatch.captured(2);
    } else if (storageMatch.hasMatch()) {
        hint.fileStorageVersion = storageMatch.captured(1);
    }
    hint.remediation = QStringLiteral(
        "DuckDB database file uses a newer storage format than this bundled engine supports; "
        "upgrade DuckDB or export tables via Parquet with a newer CLI before opening.");
    return hint;
}

bool isPostgresScramAuthError(const QString &errorMessage) {
    const QString trimmed = errorMessage.trimmed();
    if (trimmed.isEmpty())
        return false;
    return trimmed.contains(QStringLiteral("scram-sha-256"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("authentication method 10 not supported"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("SASL authentication"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("does not support scram"), Qt::CaseInsensitive);
}

bool parseMysqlOkPacketTolerant(const QByteArray &payload,
                                quint64 *affectedRows,
                                quint64 *lastInsertId,
                                QString *infoOut) {
    if (payload.size() < 7 || static_cast<quint8>(payload.at(0)) != 0x00)
        return false;

    int pos = 1;
    auto readLenEncInt = [&payload, &pos](quint64 &out) -> bool {
        if (pos >= payload.size())
            return false;
        const quint8 first = static_cast<quint8>(payload.at(pos++));
        if (first < 0xFB) {
            out = first;
            return true;
        }
        if (first == 0xFC) {
            if (pos + 2 > payload.size())
                return false;
            out = static_cast<quint64>(static_cast<quint8>(payload.at(pos))) |
                  (static_cast<quint64>(static_cast<quint8>(payload.at(pos + 1))) << 8);
            pos += 2;
            return true;
        }
        if (first == 0xFD) {
            if (pos + 3 > payload.size())
                return false;
            out = static_cast<quint64>(static_cast<quint8>(payload.at(pos))) |
                  (static_cast<quint64>(static_cast<quint8>(payload.at(pos + 1))) << 8) |
                  (static_cast<quint64>(static_cast<quint8>(payload.at(pos + 2))) << 16);
            pos += 3;
            return true;
        }
        if (first == 0xFE) {
            if (pos + 8 > payload.size())
                return false;
            out = 0;
            for (int i = 0; i < 8; ++i)
                out |= static_cast<quint64>(static_cast<quint8>(payload.at(pos + i))) << (i * 8);
            pos += 8;
            return true;
        }
        return false;
    };

    quint64 rows = 0;
    quint64 insertId = 0;
    if (!readLenEncInt(rows) || !readLenEncInt(insertId))
        return false;
    // Require 2-byte status_flags + 2-byte warnings
    if (pos + 4 > payload.size())
        return false;
    pos += 4;

    QByteArray infoBytes = payload.mid(pos);
    while (infoBytes.endsWith('\0'))
        infoBytes.chop(1);

    if (affectedRows)
        *affectedRows = rows;
    if (lastInsertId)
        *lastInsertId = insertId;
    if (infoOut)
        *infoOut = QString::fromUtf8(infoBytes);
    return true;
}

bool isMacOsLocalNetworkBlockedError(const QString &errorMessage) {
    const QString s = errorMessage.trimmed();
    return s.contains(QStringLiteral("no route to host"), Qt::CaseInsensitive) || s.contains(QStringLiteral("EHOSTUNREACH"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("errno 65"), Qt::CaseInsensitive) || s.contains(QStringLiteral("local network privacy"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("local network permission"), Qt::CaseInsensitive) ||
           (s.contains(QStringLiteral("ECONNREFUSED"), Qt::CaseInsensitive) && s.contains(QStringLiteral("local"), Qt::CaseInsensitive));
}
bool isTlsCertificateTrustError(const QString &errorMessage) {
    const QString s = errorMessage.trimmed();
    return s.contains(QStringLiteral("PKIX path building failed"), Qt::CaseInsensitive) || s.contains(QStringLiteral("SunCertPathBuilderException"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("unable to get local issuer certificate"), Qt::CaseInsensitive) || s.contains(QStringLiteral("self signed certificate"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("certificate verify failed"), Qt::CaseInsensitive) || s.contains(QStringLiteral("unable to find valid certification path"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("certificate_unknown"), Qt::CaseInsensitive) || s.contains(QStringLiteral("certificate signed by unknown authority"), Qt::CaseInsensitive);
}
bool isOracleUncleanShutdownError(const QString &errorMessage) {
    const QString s = errorMessage.trimmed();
    return s.contains(QStringLiteral("uncleanShutdown"), Qt::CaseInsensitive) || s.contains(QStringLiteral("ORA-03113"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("ORA-03114"), Qt::CaseInsensitive) || s.contains(QStringLiteral("ORA-03135"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("ORA-12537"), Qt::CaseInsensitive) || s.contains(QStringLiteral("end-of-file on communication channel"), Qt::CaseInsensitive);
}

QString buildClientEncodingInitSql(DatabaseKind kind, const QString &encoding) {
    const QString trimmed = encoding.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression safeCharsetRe(QStringLiteral("\\A[A-Za-z0-9_-]{2,32}\\z"));
    if (!safeCharsetRe.match(trimmed).hasMatch())
        return {};
    if (usesPostgresCompatibleSql(kind)) {
        const QString normalized = normalizePostgresClientEncoding(trimmed);
        return QStringLiteral("SET client_encoding TO '%1'").arg(normalized.isEmpty() ? trimmed : normalized);
    }
    if (isMySqlFamily(kind)) {
        return QStringLiteral("SET NAMES '%1'").arg(trimmed);
    }
    return {};
}

bool requiresSessionReconnectBeforeRetry(const QString &errorMessage) {
    return isSessionDisconnectError(errorMessage);
}
bool isReadOnlyDemotionError(const QString &errorMessage) {
    return isClusterReadOnlyDemotionError(errorMessage);
}

QString normalizeAzureSqlLoginUser(const QString &host, const QString &username) {
    const QString h = host.trimmed();
    const QString u = username.trimmed();
    if (h.isEmpty() || u.isEmpty() || u.contains(QLatin1Char('@')))
        return u;

    const bool isAzureHost =
        h.endsWith(QStringLiteral(".database.windows.net"), Qt::CaseInsensitive) ||
        h.endsWith(QStringLiteral(".database.chinacloudapi.cn"), Qt::CaseInsensitive) ||
        h.endsWith(QStringLiteral(".database.usgovcloudapi.net"), Qt::CaseInsensitive);
    if (!isAzureHost)
        return u;

    const int dot = h.indexOf(QLatin1Char('.'));
    if (dot <= 0)
        return u;
    return u + QLatin1Char('@') + h.left(dot);
}

bool isAzureSqlServerNameMismatchError(const QString &errorMessage) {
    const QString s = errorMessage.trimmed();
    return s.contains(QStringLiteral("40532")) ||
           (s.contains(QStringLiteral("Cannot open server"), Qt::CaseInsensitive) &&
            s.contains(QStringLiteral("requested by the login"), Qt::CaseInsensitive));
}

bool isExternalBrowserSsoUnavailableError(const QString &errorMessage) {
    const QString s = errorMessage.trimmed();
    return s.contains(QStringLiteral("BROWSE action is not supported"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("Desktop.Action.BROWSE"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("unable to open browser"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("no X11 DISPLAY"), Qt::CaseInsensitive) ||
           (s.contains(QStringLiteral("externalbrowser"), Qt::CaseInsensitive) &&
            s.contains(QStringLiteral("not supported"), Qt::CaseInsensitive));
}

bool isPostQuantumTlsUnsupportedError(const QString &errorMessage) {
    const QString s = errorMessage.trimmed();
    return s.contains(QStringLiteral("ML-DSA"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("SLH-DSA"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("unsupported signature algorithm"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("unknown public key algorithm"), Qt::CaseInsensitive);
}

QString decodeLegacySingleByteText(const QByteArray &bytes, const QString &charsetName) {
    const QString enc = charsetName.trimmed().toUpper();
    if (enc == QLatin1String("WINDOWS-1251") || enc == QLatin1String("CP1251") ||
        enc == QLatin1String("WIN1251")) {
        static const ushort kCp1251High[128] = {
            0x0402,0x0403,0x201A,0x0453,0x201E,0x2026,0x2020,0x2021,0x20AC,0x2030,0x0409,0x2039,0x040A,0x040C,0x040B,0x040F,
            0x0452,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x0098,0x2122,0x0459,0x203A,0x045A,0x045C,0x045B,0x045F,
            0x00A0,0x040E,0x045E,0x0408,0x00A4,0x0490,0x00A6,0x00A7,0x0401,0x00A9,0x0404,0x00AB,0x00AC,0x00AD,0x00AE,0x0407,
            0x00B0,0x00B1,0x0406,0x0456,0x0491,0x00B5,0x00B6,0x00B7,0x0451,0x2116,0x0454,0x00BB,0x0458,0x0405,0x0455,0x0457,
            0x0410,0x0411,0x0412,0x0413,0x0414,0x0415,0x0416,0x0417,0x0418,0x0419,0x041A,0x041B,0x041C,0x041D,0x041E,0x041F,
            0x0420,0x0421,0x0422,0x0423,0x0424,0x0425,0x0426,0x0427,0x0428,0x0429,0x042A,0x042B,0x042C,0x042D,0x042E,0x042F,
            0x0430,0x0431,0x0432,0x0433,0x0434,0x0435,0x0436,0x0437,0x0438,0x0439,0x043A,0x043B,0x043C,0x043D,0x043E,0x043F,
            0x0440,0x0441,0x0442,0x0443,0x0444,0x0445,0x0446,0x0447,0x0448,0x0449,0x044A,0x044B,0x044C,0x044D,0x044E,0x044F
        };
        QString out;
        out.reserve(bytes.size());
        for (uchar b : bytes)
            out.append(b < 0x80 ? QChar(b) : QChar(kCp1251High[b - 0x80]));
        return out;
    }
    return decodeClientText(charsetName, bytes);
}

namespace {
bool hasManagedJdbcDownload(DatabaseKind kind) {
    const auto pkg = managedPackageForDriver(kind);
    return pkg && isJdbcPackage(*pkg);
}

bool usesDualModeJdbcFallback(DatabaseKind kind) {
    if (kind == DatabaseKind::OceanBaseOracle) {
#ifdef QUESAIL_HAS_OCEANBASE_ORACLE
        return !oceanBaseOracleClientAvailable();
#else
        return true;
#endif
    }
    if (kind == DatabaseKind::Firebird) {
#ifdef QUESAIL_HAS_FIREBIRD
        return false;
#else
        return true;
#endif
    }
    if (kind == DatabaseKind::Ignite3) {
#ifdef QUESAIL_HAS_IGNITE3
        return false;
#else
        return true;
#endif
    }
    if (kind == DatabaseKind::IoTDb) {
#ifdef QUESAIL_HAS_IOTDB
        return false;
#else
        return true;
#endif
    }
    if (isPostgresWireKind(kind)) {
#ifdef QUESAIL_HAS_POSTGRES
        return false;
#else
        return true;
#endif
    }
    return false;
}

bool compiledNativeWorkerDriver(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::MongoDb:
    case DatabaseKind::DocumentDb:
#ifdef QUESAIL_HAS_MONGODB
        return true;
#else
        return false;
#endif
    case DatabaseKind::Cassandra:
    case DatabaseKind::ScyllaDb:
#ifdef QUESAIL_HAS_CASSANDRA
        return true;
#else
        return false;
#endif
    case DatabaseKind::Kafka:
#ifdef QUESAIL_HAS_KAFKA
        return true;
#else
        return false;
#endif
    case DatabaseKind::ZooKeeper:
#ifdef QUESAIL_HAS_ZOOKEEPER
        return true;
#else
        return false;
#endif
    case DatabaseKind::DuckDb:
#ifdef QUESAIL_HAS_DUCKDB
        return true;
#else
        return false;
#endif
    default:
        return false;
    }
}

QString driverDisplayNameForPrompt(DatabaseKind kind) {
    for (const auto &entry : driverRegistry()) {
        if (entry.id == kind) return quesail::trText(entry.name);
    }
    return databaseKindName(kind);
}
} // namespace

MissingDriverCheck checkMissingDriverForConnection(const ConnectionProfile &profile) {
    MissingDriverCheck out;
    out.driver = profile.driver;
    if (profile.driver == DatabaseKind::Firebird && profile.firebirdEmbedded)
        return out;

    bool usesJdbc = usesJdbcDriver(profile.driver) || usesDualModeJdbcFallback(profile.driver);
    if (!usesJdbc && profile.driver == DatabaseKind::Oracle) {
        usesJdbc = oracleUsesJdbcThin(profile);
    } else if (!usesJdbc && profile.driver == DatabaseKind::SQLServer) {
        usesJdbc = sqlServerUsesJdbcThin(profile);
        if (!usesJdbc &&
            profile.advanced.sqlServerDriverMode == SqlServerDriverMode::Automatic &&
            profile.advanced.sqlServerOdbcDriver == SqlServerOdbcDriver::Automatic) {
#if defined(QUESAIL_HAS_SQLSERVER) || defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
            usesJdbc = microsoftOdbcDriver(SqlServerOdbcDriver::Automatic).isEmpty();
#else
            usesJdbc = true;
#endif
        }
    }

    if (usesJdbc) {
        if (!jdbcBridgeSupported()) {
            out.reason = MissingDriverReason::JdbcBridgeUnavailable;
            out.message = quesail::trText(QStringLiteral("当前安装包未包含 JDBC 连接组件。"));
            return out;
        }
        const QFileInfo jar(jdbcJarPath(profile.driver, profile.jdbcDriverJar));
        const bool jarOk = jar.isFile() && jar.isReadable() &&
                           jar.suffix().compare(QStringLiteral("jar"), Qt::CaseInsensitive) == 0;
        if (!jarOk) {
            out.reason = MissingDriverReason::JdbcJar;
            out.managedDownloadAvailable = hasManagedJdbcDownload(profile.driver);
            const QString name = driverDisplayNameForPrompt(profile.driver);
            out.message = out.managedDownloadAvailable
                ? quesail::trText(QStringLiteral("未找到 %1 所需的 JDBC 驱动，是否前往驱动管理页自动筛选并下载安装？")).arg(name)
                : quesail::trText(QStringLiteral("未找到 %1 所需的官方 JDBC JAR，是否前往驱动管理页下载导入或选择本地 JAR？")).arg(name);
            return out;
        }

        bool javaMissing = false;
        const QString overrideJava = profile.driver == DatabaseKind::Cache
            ? profile.cacheJava
            : (isHiveThrift(profile.driver) ? profile.hiveJava : QString());
        if (overrideJava.isEmpty()) {
#ifdef QUESAIL_HAS_JDBC
            javaMissing = !bundledJdbcAvailable();
#else
            javaMissing = true;
#endif
        } else {
            const QFileInfo custom(overrideJava);
            javaMissing = !custom.isAbsolute() || !custom.isFile() || !custom.isExecutable();
        }
        if (javaMissing) {
            const auto pref = javaRuntimePreference().value_or(JavaRuntimePreference{});
            out.reason = MissingDriverReason::JavaRuntime;
            out.managedDownloadAvailable = pref.source == JavaRuntimeSource::Managed &&
                                           !driverDownload(DriverPackage::Java).asset.isEmpty();
            out.message = out.managedDownloadAvailable
                ? quesail::trText(QStringLiteral("未检测到可用的 Java 运行时（需要 Java 17 及以上），是否前往驱动管理页自动下载并安装 JRE？"))
                : quesail::trText(QStringLiteral("未检测到可用的 Java 运行时（需要 Java 17 及以上），是否前往驱动管理页配置或下载 JRE？"));
            return out;
        }
        return out;
    }

    if (const auto pkg = managedPackageForDriver(profile.driver); pkg && isWorkerPackage(*pkg)) {
        if (profile.driver == DatabaseKind::ServiceBus)
            return out;
        if (!compiledNativeWorkerDriver(profile.driver) && workerExecutablePath(*pkg).isEmpty()) {
            out.reason = MissingDriverReason::WorkerComponent;
            out.managedDownloadAvailable = !driverDownload(*pkg).asset.isEmpty();
            const QString name = driverDisplayNameForPrompt(profile.driver);
            out.message = out.managedDownloadAvailable
                ? quesail::trText(QStringLiteral("未安装 %1 独立驱动组件，是否前往驱动管理页下载安装？")).arg(name)
                : quesail::trText(QStringLiteral("未找到 %1 独立驱动组件，请前往驱动管理页查看组件说明。")).arg(name);
            return out;
        }
        return out;
    }

    if (isRedisFamily(profile.driver) && managedRedisSupported()) {
        for (const auto &entry : driverRegistry()) {
            if (entry.id == profile.driver) {
                if (!entry.ready) {
                    out.reason = MissingDriverReason::RedisLibrary;
                    out.managedDownloadAvailable = !driverDownload(DriverPackage::Redis).asset.isEmpty();
                    out.message = quesail::trText(QStringLiteral("未找到 Redis 原生驱动，是否前往驱动管理页下载安装？"));
                }
                return out;
            }
        }
    }
    return out;
}

CqlTraceResult Database::executeCqlTraced(const QString&, const QVector<QVariant>&,
                                          QueryLimits, const Cancellation&) {
    throw std::runtime_error("此驱动不支持 CQL 追踪执行计划");
}

}
