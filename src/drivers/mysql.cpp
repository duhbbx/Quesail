// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#ifdef QUESAIL_HAS_MYSQL
#include "../core/client_codec.hpp"
#include "../core/database_bulk_ingest.hpp"
#include "../core/database_scale_traits.hpp"
#include "../core/database_collector.hpp"
#include "../core/database_server_output.hpp"
#include "../core/mysql_server_error.hpp"
#include "../core/parameter_markers.hpp"
#include "../core/socket_options.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/http_tunnel.hpp"
#include "quesail/i18n.hpp"
#include "quesail/manticore.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/ssh_tunnel.hpp"
#include <mysql.h>
#if defined(QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API) && !defined(MARIADB_BASE_VERSION)
#include "../core/mysql_native_auth.hpp"
#include <mysql/client_plugin.h>
#endif
#ifdef QUESAIL_MYSQL_HAS_SSL_SESSION_DATA
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QScopeGuard>
#include <QThread>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>

namespace quesail {
namespace {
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

class MySqlDatabase final : public Database, private ITableDesigner, private IBulkIngest, private IStreamReader, private ISnapshotCoordinator {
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
    void *queryTrait(DriverTraitId id) override {
        if (id == DriverTraitId::TableDesigner) return static_cast<ITableDesigner *>(this);
        if (id == DriverTraitId::BulkIngest) return static_cast<IBulkIngest *>(this);
        if (id == DriverTraitId::StreamReader) return static_cast<IStreamReader *>(this);
        if (id == DriverTraitId::SnapshotCoordinator) return static_cast<ISnapshotCoordinator *>(this);
        return nullptr;
    }
    BulkIngestFormat preferredBulkIngestFormat() const override { return BulkIngestFormat::Csv; }
    BulkIngestResult ingestCsvStream(const BulkIngestRequest &r, const BulkChunkProducer &p, const Cancellation &c) override { return detail::mysqlLoadDataLocal(db_, r, p, c); }
    StreamReadResult streamQuery(const QString &s, int b, const StreamBatchConsumer &cb, const Cancellation &c) override { return detail::mysqlStreamQuery(db_, s, b, cb, c); }
    SnapshotToken acquireSnapshot(const Cancellation &c) override { return detail::mysqlAcquireSnapshot(db_, c); }
    bool attachSnapshot(const SnapshotToken &, const Cancellation &, QString *) override { return false; }
    void releaseSnapshot(const SnapshotToken &) override { detail::mysqlReleaseSnapshot(db_); }
    bool supportsTransactionalDdl() const override { return false; }
    QString quoteIdentifier(const QString &name) const override { QString s = name; s.replace(QLatin1Char('`'), QStringLiteral("``")); return QLatin1Char('`') + s + QLatin1Char('`'); }
    explicit MySqlDatabase(const ConnectionProfile& p):codec_(effectiveMySqlTextCodecName(p)),kind_(p.driver),
        manticoreReadOnly_(p.driver==DatabaseKind::ManticoreSearch && p.readOnly),readTimeout_(p.advanced.readTimeout) {
        static std::once_flag init;
        std::call_once(init, [] { if (mysql_library_init(0, nullptr, nullptr)) detail::failDriver("MySQL 客户端初始化失败"); });
        struct ThreadRuntime {ThreadRuntime(){if(mysql_thread_init())detail::failDriver("MySQL 线程初始化失败");}~ThreadRuntime(){mysql_thread_end();}};
        thread_local ThreadRuntime runtime;
#if defined(QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API) && !defined(MARIADB_BASE_VERSION)
        ensureBuiltinMySqlNativePasswordPluginRegistered();
#endif
        db_ = mysql_init(nullptr); if (!db_) detail::failDriver("无法创建 MySQL 连接");
        unsigned connectTimeout=p.advanced.connectTimeout,readTimeout=p.advanced.readTimeout,writeTimeout=p.advanced.writeTimeout; auto option=[&](mysql_option key,const void* value){if(mysql_options(db_,key,value))detail::failDriver("MySQL 客户端选项不被当前驱动支持");};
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
                detail::failDriver("当前 MySQL 客户端不支持指定 TLS 版本");
#endif
#ifdef QUESAIL_MYSQL_HAS_SNI
            if(p.tls){auto server=p.ssl.serverName.isEmpty()?p.host:p.ssl.serverName;if(QHostAddress(server).isNull())textOption(MYSQL_OPT_TLS_SNI_SERVERNAME,server);}
#else
            if (p.tls && !p.ssl.serverName.isEmpty())
                detail::failDriver("当前 MySQL 客户端不支持设置 TLS 服务器名称");
#endif
            if(p.advanced.compression){bool compressed=true;option(MYSQL_OPT_COMPRESS,&compressed);}
            const OlapCatalogDatabaseRef olapRef = isAnalyticalMySql(p.driver)
                ? parseOlapCatalogDatabase(p.database) : OlapCatalogDatabaseRef{};
            auto host=(p.transportHost.isEmpty()?p.host:p.transportHost).toUtf8();
            auto name=(p.driver==DatabaseKind::ManticoreSearch || !olapRef.catalog.isEmpty())?QByteArray{}:p.database.toUtf8();
            auto user=p.user.toUtf8(),password=p.password.toUtf8(),socket=QFile::encodeName(p.advanced.socketFile);
            if(!mysql_real_connect(db_,host.constData(),user.constData(),password.constData(),name.isEmpty()?nullptr:name.constData(),p.transportPort?p.transportPort:p.port,socket.isEmpty()?nullptr:socket.constData(),CLIENT_FOUND_ROWS | CLIENT_LOCAL_FILES))detail::failDriver(codec_.decode(mysql_error(db_)));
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
                unsigned int length=0;void* pem=mysql_get_ssl_session_data(db_,0,&length);if(!pem)detail::failDriver("当前 MySQL TLS 会话未提供可验证的证书");
                struct SessionData {MYSQL* mysql;void* data;~SessionData(){mysql_free_ssl_session_data(mysql,data);}} sessionData{db_,pem};
                std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(pem,length),BIO_free);std::unique_ptr<SSL_SESSION,decltype(&SSL_SESSION_free)> session(PEM_read_bio_SSL_SESSION(bio.get(),nullptr,nullptr,nullptr),SSL_SESSION_free);auto* certificate=session?SSL_SESSION_get0_peer(session.get()):nullptr;
                auto server=(p.ssl.serverName.isEmpty()?p.host:p.ssl.serverName).toUtf8();bool ip=!QHostAddress(QString::fromUtf8(server)).isNull();if(!certificate || (ip?X509_check_ip_asc(certificate,server.constData(),0):X509_check_host(certificate,server.constData(),server.size(),0,nullptr))!=1)detail::failDriver(quesail::trText(QStringLiteral("MySQL 服务器证书与主机身份不匹配：%1")).arg(QString::fromUtf8(server)));
#else
                detail::failDriver("使用隧道和服务器身份验证需要 MySQL 客户端 8.0.29 或更新版本");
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
            detail::failDriver(error);
        }
        if (!p.advanced.extraOptions.trimmed().isEmpty() && p.driver != DatabaseKind::ManticoreSearch) {
            try {
                static const QRegularExpression sqlIdent(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
                static const QRegularExpression unquotedLiteral(QStringLiteral("^(?:-?\\d+(?:\\.\\d+)?|ON|OFF|TRUE|FALSE|DEFAULT)$"),
                    QRegularExpression::CaseInsensitiveOption);
                for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions)) {
                    if (isClientSideClusterExtraOptionKey(entry.first)) continue;
                    if (!sqlIdent.match(entry.first).hasMatch())
                        detail::failDriver(quesail::trText(QStringLiteral("MySQL 会话选项名称无效：%1")).arg(entry.first));
                    auto val = entry.second;
                    const QString formatted = unquotedLiteral.match(val).hasMatch()
                        ? val
                        : ("'" + val.replace('\\', "\\\\").replace('\'', "''") + "'");
                    const auto stmt = QString("SET SESSION %1 = %2").arg(entry.first, formatted).toUtf8();
                    if (mysql_query(db_, stmt.constData()))
                        detail::failDriver(quesail::trText(QStringLiteral("应用连接选项失败（%1）：%2")).arg(entry.first, codec_.decode(mysql_error(db_))));
                }
            } catch (...) {
                mysql_close(db_);
                db_ = nullptr;
                throw;
            }
        }
        if (isAnalyticalMySql(p.driver)) {
            const OlapCatalogDatabaseRef olapRef = parseOlapCatalogDatabase(p.database);
            if (!olapRef.catalog.isEmpty()) {
                try {
                    const QByteArray switchSql = buildOlapSwitchCatalogSql(p.driver, olapRef.catalog).toUtf8();
                    if (mysql_query(db_, switchSql.constData()))
                        detail::failDriver(quesail::trText(QStringLiteral("切换 Catalog 失败（%1）：%2"))
                                               .arg(olapRef.catalog, codec_.decode(mysql_error(db_))));
                    if (!olapRef.database.isEmpty()) {
                        const QByteArray useSql = buildOlapUseDatabaseSql(p.driver, {}, olapRef.database).toUtf8();
                        if (mysql_query(db_, useSql.constData()))
                            detail::failDriver(quesail::trText(QStringLiteral("切换数据库失败（%1.%2）：%3"))
                                                   .arg(olapRef.catalog, olapRef.database, codec_.decode(mysql_error(db_))));
                    }
                } catch (...) {
                    mysql_close(db_);
                    db_ = nullptr;
                    throw;
                }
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
        if (manticoreReadOnly_ && !manticoreReadOnlySql(query)) detail::failDriver("Manticore 只读连接仅允许读取语句。");
        detail::validateDriverSql(query,sql::Dialect::MySQL,definitionMode_);detail::DatabaseCollector guard(limits,&codec_);auto bytes=codec_.encode(query);if(cancel->load()){guard.result.cancelled=true;return guard.result;}
        auto mysqlFailure = [this] {
            const auto code = mysql_errno(db_);
            const QString msg = codec_.decode(mysql_error(db_));
            if (isMySqlExpiredPasswordError(code, msg))
                return quesail::trText(QStringLiteral("%1（MySQL 账号密码已过期，请执行 ALTER USER USER() IDENTIFIED BY '新密码' 修改密码后重新连接）")).arg(msg);
            return msg;
        };
#ifdef QUESAIL_MYSQL_HAS_NONBLOCKING
        QElapsedTimer waiting;waiting.start();net_async_status status;
        while((status=mysql_real_query_nonblocking(db_,bytes.constData(),bytes.size()))==NET_ASYNC_NOT_READY){if(cancel->load()){interrupted();guard.result.cancelled=true;return guard.result;}if(readTimeout_>0 && waiting.elapsed()>readTimeout_*1000LL){interrupted();detail::failDriver("MySQL 查询超过读取超时");}QThread::msleep(2);}if(status!=NET_ASYNC_COMPLETE)detail::failDriver(mysqlFailure());
#else
        if(mysql_real_query(db_,bytes.constData(),bytes.size()))detail::failDriver(mysqlFailure());
#endif
        QueryResult first;qint64 remaining=limits.maxBytes;int set=0;
        for(;;){auto current=limits;current.maxBytes=qMax<qint64>(128,remaining);detail::DatabaseCollector c(current,&codec_);if(set==0)c.preview=&preview_;auto* raw=mysql_use_result(db_);
            if(!raw){if(mysql_field_count(db_))detail::failDriver(codec_.decode(mysql_error(db_)));c.result.affectedRows=static_cast<qint64>(mysql_affected_rows(db_));}
            else {std::unique_ptr<MYSQL_RES,decltype(&mysql_free_result)> owned(raw,mysql_free_result);auto count=mysql_num_fields(raw);auto* fields=mysql_fetch_fields(raw);if(count>4096)detail::failDriver("结果列数超出上限");for(unsigned i=0;i<count;++i){c.result.columns<<codec_.decode(fields[i].name);c.result.columnTypes<<mysqlResultType(fields[i]);}MYSQL_ROW row=nullptr;
                for(;;){
#ifdef QUESAIL_MYSQL_HAS_NONBLOCKING
                    QElapsedTimer receiving;receiving.start();net_async_status fetch;
                    while((fetch=mysql_fetch_row_nonblocking(raw,&row))==NET_ASYNC_NOT_READY){if(cancel->load()){interrupted();c.result.cancelled=true;break;}if(readTimeout_>0 && receiving.elapsed()>readTimeout_*1000LL){interrupted();detail::failDriver("MySQL 结果读取超时");}QThread::msleep(2);}if(c.result.cancelled)break;if(fetch==NET_ASYNC_ERROR)detail::failDriver(codec_.decode(mysql_error(db_)));
#else
                    row=mysql_fetch_row(raw);
#endif
                    if(!row)break;if(cancel->load()){interrupted();c.result.cancelled=true;break;}if(!c.wantsRow() || set>=32 || remaining<128){c.result.truncated=true;continue;}auto* lengths=mysql_fetch_lengths(raw);QVector<QVariant> values;
                    for(unsigned i=0;i<count;++i){if(!row[i])values<<QVariant{};else if(kind_!=DatabaseKind::ManticoreSearch && mysqlBinaryResult(fields[i])){auto take=std::min<unsigned long>(lengths[i],limits.maxCellBytes);values<<QByteArray(row[i],take);c.result.cellTruncated|=take<lengths[i];}else values<<c.text(row[i],lengths[i]);}c.add(std::move(values));
                }if(!c.result.cancelled && mysql_errno(db_))detail::failDriver(codec_.decode(mysql_error(db_)));
            }
            remaining-=c.result.cachedBytes;if(set==0)first=std::move(c.result);else if(set<32)first.moreResults<<std::move(c.result);else first.truncated=true;++set;
            if(first.cancelled || cancel->load()){first.cancelled=true;first.rows.clear();interrupted();return first;}
#ifdef QUESAIL_MYSQL_HAS_NONBLOCKING
            QElapsedTimer moving;moving.start();net_async_status transition;
            while((transition=mysql_next_result_nonblocking(db_))==NET_ASYNC_NOT_READY){if(cancel->load()){interrupted();first.cancelled=true;return first;}if(readTimeout_>0 && moving.elapsed()>readTimeout_*1000LL){interrupted();detail::failDriver("MySQL 后续结果读取超时");}QThread::msleep(2);}if(transition==NET_ASYNC_ERROR)detail::failDriver(codec_.decode(mysql_error(db_)));if(transition==NET_ASYNC_COMPLETE_NO_MORE_RESULTS)break;
#else
            auto next=mysql_next_result(db_);if(next>0)detail::failDriver(codec_.decode(mysql_error(db_)));if(next<0)break;
#endif
        }
        if (limits.collectServerOutput) detail::collectMySqlServerOutput(db_, codec_, kind_, query, first, cancel);
        return first;
    }
    QueryResult executeBound(const QString& query,const QVector<QVariant>& parameters,QueryLimits limits,const Cancellation& cancel)override{
        if (manticoreReadOnly_ && !manticoreReadOnlySql(query)) detail::failDriver("Manticore 只读连接仅允许读取语句。");
        if(parameters.isEmpty())return execute(query,limits,cancel);
        detail::validateDriverSql(query,sql::Dialect::MySQL);detail::DatabaseCollector guard(limits,&codec_);auto rewritten=mysqlParameters(query,parameters);auto bytes=codec_.encode(QString::fromUtf8(rewritten.sql));auto* statement=mysql_stmt_init(db_);if(!statement)detail::failDriver("无法创建 MySQL 参数语句");struct Release{MYSQL_STMT* statement;~Release(){mysql_stmt_close(statement);}}release{statement};auto check=[&](int status){if(status){auto code=mysql_stmt_errno(statement);if(code==2006 || code==2013 || code==2014 || code==2055)broken_=true;throw MySqlServerError(code,codec_.decode(mysql_stmt_error(statement)));}};check(mysql_stmt_prepare(statement,bytes.constData(),bytes.size()));if(mysql_stmt_param_count(statement)!=static_cast<unsigned long>(rewritten.values.size()))detail::failDriver("绑定参数数量不匹配");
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
            detail::DatabaseCollector c(part, &codec_);
            if (primary) c.preview = &preview_;
            std::unique_ptr<MYSQL_RES,decltype(&mysql_free_result)> metadata(
                mysql_stmt_result_metadata(statement), mysql_free_result);
            if (!metadata) {
                if (mysql_stmt_field_count(statement)) check(1);
                c.result.affectedRows = mysql_stmt_affected_rows(statement);
                return std::move(c.result);
            }
            const auto count = mysql_num_fields(metadata.get());
            if (count > 4096) detail::failDriver("结果列数超出上限");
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

} // namespace

std::unique_ptr<Database> connectMySql(const ConnectionProfile &p) {
    return std::make_unique<MySqlDatabase>(p);
}

void changeMySqlExpiredPasswordNative(const ConnectionProfile &p,
                                      const QString &oldPassword,
                                      const QString &newPassword) {
    MYSQL *conn = mysql_init(nullptr);
    if (!conn)
        throw std::runtime_error(trText(QStringLiteral("无法创建 MySQL 连接")).toUtf8().constData());
    struct Guard {
        MYSQL *db = nullptr;
        ~Guard() { if (db) mysql_close(db); }
    } guard{conn};

    const unsigned connectTimeout = unsigned(p.advanced.connectTimeout);
    const unsigned readTimeout = unsigned(p.advanced.readTimeout);
    const unsigned writeTimeout = unsigned(p.advanced.writeTimeout);
    const unsigned protocol = p.advanced.socketFile.isEmpty() ? MYSQL_PROTOCOL_TCP : MYSQL_PROTOCOL_SOCKET;
    mysql_options(conn, MYSQL_OPT_CONNECT_TIMEOUT, &connectTimeout);
    mysql_options(conn, MYSQL_OPT_READ_TIMEOUT, &readTimeout);
    mysql_options(conn, MYSQL_OPT_WRITE_TIMEOUT, &writeTimeout);
    mysql_options(conn, MYSQL_OPT_PROTOCOL, &protocol);
    const QByteArray charset = (p.advanced.charset.trimmed().isEmpty() ? QStringLiteral("utf8mb4") : p.advanced.charset.trimmed()).toUtf8();
    mysql_options(conn, MYSQL_SET_CHARSET_NAME, charset.constData());
#ifdef MYSQL_OPT_CAN_HANDLE_EXPIRED_PASSWORDS
#ifdef MARIADB_BASE_VERSION
    const my_bool canHandle = 1;
#else
    const bool canHandle = true;
#endif
    mysql_options(conn, MYSQL_OPT_CAN_HANDLE_EXPIRED_PASSWORDS, &canHandle);
#endif
#ifdef QUESAIL_MYSQL_HAS_SSL_MODE
    const auto ssl = !p.tls ? SSL_MODE_DISABLED
        : p.ssl.verification == SslVerification::Identity && p.ssl.serverName.isEmpty() && p.transportHost.isEmpty()
            ? SSL_MODE_VERIFY_IDENTITY
            : p.ssl.verification != SslVerification::Encryption ? SSL_MODE_VERIFY_CA : SSL_MODE_REQUIRED;
    mysql_options(conn, MYSQL_OPT_SSL_MODE, &ssl);
#endif
    if (!p.ssl.caFile.isEmpty()) mysql_options(conn, MYSQL_OPT_SSL_CA, p.ssl.caFile.toUtf8().constData());
    if (!p.ssl.certificateFile.isEmpty()) mysql_options(conn, MYSQL_OPT_SSL_CERT, p.ssl.certificateFile.toUtf8().constData());
    if (!p.ssl.keyFile.isEmpty()) mysql_options(conn, MYSQL_OPT_SSL_KEY, p.ssl.keyFile.toUtf8().constData());

    const QByteArray host = (p.transportHost.isEmpty() ? p.host : p.transportHost).toUtf8();
    const QByteArray user = p.user.toUtf8();
    QByteArray oldPwd = oldPassword.toUtf8();
    const QByteArray db = p.database.toUtf8();
    const QByteArray sock = p.advanced.socketFile.toUtf8();
    const unsigned port = unsigned(p.transportPort ? p.transportPort : p.port);
    if (!mysql_real_connect(conn, host.constData(), user.constData(), oldPwd.constData(),
                            db.isEmpty() ? nullptr : db.constData(), port,
                            sock.isEmpty() ? nullptr : sock.constData(), CLIENT_FOUND_ROWS)) {
        oldPwd.fill('\0');
        throw std::runtime_error(mysql_error(conn));
    }
    oldPwd.fill('\0');

    const QString sql = mysqlChangeExpiredPasswordSql(newPassword);
    QByteArray sqlBytes = sql.toUtf8();
    if (mysql_real_query(conn, sqlBytes.constData(), static_cast<unsigned long>(sqlBytes.size())) != 0) {
        const QString firstErr = QString::fromUtf8(mysql_error(conn));
        const unsigned firstCode = mysql_errno(conn);
        sqlBytes.fill('\0');
        // Legacy MySQL 5.6 fallback for syntax error on ALTER USER USER() IDENTIFIED BY
        if (firstCode == 1064) {
            QString escaped = newPassword;
            escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
            escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
            QByteArray fallbackSql = (QStringLiteral("SET PASSWORD = PASSWORD('") + escaped + QStringLiteral("')")).toUtf8();
            const int rc = mysql_real_query(conn, fallbackSql.constData(), static_cast<unsigned long>(fallbackSql.size()));
            fallbackSql.fill('\0');
            if (rc == 0)
                return;
            throw std::runtime_error(mysql_error(conn));
        }
        throw std::runtime_error(firstErr.toUtf8().constData());
    }
    sqlBytes.fill('\0');
}

} // namespace quesail
#endif // QUESAIL_HAS_MYSQL
