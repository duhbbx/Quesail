// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#ifdef QUESAIL_HAS_POSTGRES
#include "../core/client_codec.hpp"
#include "../core/database_bulk_ingest.hpp"
#include "../core/database_scale_traits.hpp"
#include "../core/database_collector.hpp"
#include "../core/database_server_output.hpp"
#include "../core/parameter_markers.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/http_tunnel.hpp"
#include "quesail/i18n.hpp"
#include "quesail/questdb.hpp"
#include "quesail/ssh_tunnel.hpp"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QScopeGuard>
#include <QThread>
#include <libpq-fe.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace quesail {
namespace {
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
class PostgresDatabase final : public Database, private ITableDesigner, private IBulkIngest, private IStreamReader, private ISnapshotCoordinator {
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
    void *queryTrait(DriverTraitId id) override {
        if (id == DriverTraitId::TableDesigner) return static_cast<ITableDesigner *>(this);
        if (id == DriverTraitId::BulkIngest) return static_cast<IBulkIngest *>(this);
        if (id == DriverTraitId::StreamReader) return static_cast<IStreamReader *>(this);
        if (id == DriverTraitId::SnapshotCoordinator) return static_cast<ISnapshotCoordinator *>(this);
        return nullptr;
    }
    BulkIngestFormat preferredBulkIngestFormat() const override { return BulkIngestFormat::Csv; }
    BulkIngestResult ingestCsvStream(const BulkIngestRequest &r, const BulkChunkProducer &p, const Cancellation &c) override { return detail::postgresCopyIn(db_, r, p, c); }
    StreamReadResult streamQuery(const QString &s, int b, const StreamBatchConsumer &cb, const Cancellation &c) override { return detail::postgresStreamQuery(db_, s, b, cb, c); }
    SnapshotToken acquireSnapshot(const Cancellation &c) override { return detail::postgresAcquireSnapshot(db_, c); }
    bool attachSnapshot(const SnapshotToken &t, const Cancellation &, QString *e) override { return detail::postgresAttachSnapshot(db_, t, e); }
    void releaseSnapshot(const SnapshotToken &) override { detail::postgresReleaseSnapshot(db_); }
    bool supportsTransactionalDdl() const override { return true; }
    QString quoteIdentifier(const QString &name) const override { QString s = name; s.replace(QLatin1Char('"'), QStringLiteral("\"\"")); return QLatin1Char('"') + s + QLatin1Char('"'); }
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
                detail::failDriver("Kerberos 配置包含非法控制字符");
            const CloudAuthToken krbToken = resolveCloudAuthToken(krbSpec);
            if (!krbToken.error.isEmpty())
                detail::failDriver(quesail::trText(QStringLiteral("Kerberos / GSSAPI 认证失败：%1")).arg(krbToken.error));
            if (effectiveUser.trimmed().isEmpty() && !krbToken.username.trimmed().isEmpty())
                effectiveUser = krbToken.username.trimmed();
            krb5ConfigPath = krbSpec.krb5ConfigPath.trimmed();
        }
        QVector<QByteArray> keys,values;
        auto add=[&](QByteArray key,QByteArray value){keys<<key;values<<value;};
        const auto pgMulti = resolvePostgresLibpqMultiHost(p);
        if (pgMulti.isMultiHost) { add("host", pgMulti.hostsCsv.toUtf8()); add("port", pgMulti.portsCsv.toUtf8()); }
        else { add("host",p.ssl.serverName.isEmpty()?p.host.toUtf8():p.ssl.serverName.toUtf8()); if(!p.transportHost.isEmpty())add("hostaddr",p.transportHost.toUtf8());else if(!p.ssl.serverName.isEmpty()){auto host=p.host;if(QHostAddress(host).isNull()){const auto addresses=cachedHostAddressLookup(host);if(addresses.isEmpty())detail::failDriver("无法解析数据库主机");host=addresses.first();}add("hostaddr",host.toUtf8());} add("port",QByteArray::number(p.transportPort?p.transportPort:p.port)); }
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
        if(!p.ssl.tlsVersions.isEmpty()){auto versions=p.ssl.tlsVersions.split(',',Qt::SkipEmptyParts);for(auto v:versions)if(v.trimmed()!="TLSv1.2" && v.trimmed()!="TLSv1.3")detail::failDriver("PostgreSQL TLS 版本仅支持 TLSv1.2 / TLSv1.3");add("ssl_min_protocol_version",versions.contains("TLSv1.2")?"TLSv1.2":"TLSv1.3");add("ssl_max_protocol_version",versions.contains("TLSv1.3")?"TLSv1.3":"TLSv1.2");}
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
                    detail::failDriver(quesail::trText(QStringLiteral("附加连接选项不能覆盖核心连接或 TLS 参数：%1")).arg(entry.first));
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
        if(!db_ || PQstatus(db_)!=CONNECTION_OK){auto error=db_?codec_.decode(PQerrorMessage(db_)):QString("无法创建 PostgreSQL 连接");if(db_)PQfinish(db_);db_=nullptr;detail::failDriver(error);}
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
                    detail::failDriver(pgError.isEmpty()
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
            if (!ok) { PQfinish(db_); db_ = nullptr; detail::failDriver("无法设置只读会话"); }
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
                detail::failDriver("无法确认 QuestDB 产品及版本");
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
                detail::failDriver(quesail::trText(QStringLiteral("无法确认 %1 产品及系统目录，请核对数据库和权限")).arg(databaseKindName(p.driver)));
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
        detail::validateDriverSql(query, lexical, definitionMode_);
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
            if (!(showCreate || catalog || scope)) detail::failDriver("只读流式 SQL 连接仅允许读取和切换 Schema。");
        }
        detail::DatabaseCollector c(limits,&codec_); c.preview = &preview_; auto bytes = codec_.encode(query);
        noticeBuffer_.clear(); collectNotices_ = limits.collectServerOutput;
        const auto resetNoticeGuard = qScopeGuard([this] { collectNotices_ = false; });
        if(parameters.size()>32767)detail::failDriver("绑定参数过多");
        QVector<QByteArray> storage;QVector<const char*> values;QVector<int> lengths,formats;QVector<Oid> types;
        storage.reserve(parameters.size());
        for(const auto& value:parameters)storage<< (value.userType()==QMetaType::QByteArray?value.toByteArray():codec_.encode(value.toString()));
        for(int i=0;i<parameters.size();++i) {
            const auto& value=parameters[i];bool binary=value.userType()==QMetaType::QByteArray;
            if(!binary && storage[i].contains('\0'))detail::failDriver("PostgreSQL 文本值不能包含空字符");
            values<<(!value.isValid() || value.isNull()?nullptr:storage[i].constData());lengths<<storage[i].size();formats<<(binary?1:0);types<<(binary?17:0);
        }
        if (!PQsendQueryParams(db_, bytes.constData(), parameters.size(), types.constData(), values.constData(), lengths.constData(), formats.constData(), 0)) detail::failDriver(codec_.decode(PQerrorMessage(db_)));
        if (!PQsetSingleRowMode(db_)) detail::failDriver("无法启用 PostgreSQL 流式结果模式");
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
            if (readTimeout_>0 && timer.elapsed()>readTimeout_*1000LL+2000) { requestCancel(); detail::failDriver("查询超过配置的读取超时"); }
            const int flush = PQflush(db_);
            if(flush==1 && writeTimeout_>0 && timer.elapsed()>writeTimeout_*1000LL){requestCancel();detail::failDriver("发送查询超过配置的写入超时");}
            if (flush < 0 || !PQconsumeInput(db_)) detail::failDriver(codec_.decode(PQerrorMessage(db_)));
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
                detail::failDriver(message.isEmpty()?"当前版本不支持 COPY 或此类结果":message);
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
                        } else if(length<=limits.maxCellBytes) {size_t n=0;auto* decoded=PQunescapeBytea(reinterpret_cast<const unsigned char*>(value),&n);if(!decoded)detail::failDriver("无法读取二进制字段");row<<QByteArray(reinterpret_cast<const char*>(decoded),n);PQfreemem(decoded);}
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

} // namespace

std::unique_ptr<Database> connectPostgres(const ConnectionProfile &p) {
    return std::make_unique<PostgresDatabase>(p);
}

} // namespace quesail
#endif // QUESAIL_HAS_POSTGRES
