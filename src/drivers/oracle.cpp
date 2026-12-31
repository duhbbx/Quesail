#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_export.hpp"
#include "quesail/server_output_helpers.hpp"
#include "quesail/sql.hpp"
#include "collector.hpp"
#include "cancel_watch.hpp"
#include <dpi.h>
#include <cstring>
#include <QStandardPaths>
#include <QDir>
namespace quesail {
namespace {
bool rewriteQuestionMarksToOracleBinds(const QString& sql, int expectedCount, std::string* outSql) {
    const QByteArray utf8 = sql.toUtf8();
    const std::string_view src(utf8.constData(), std::size_t(utf8.size()));
    const auto lexed = sql::lex(src, sql::Dialect::Oracle);
    std::string out;
    out.reserve(src.size() + std::size_t(expectedCount) * 3);
    std::size_t prev = 0;
    int replaced = 0;
    for (const auto& tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Symbol && src.substr(tok.begin, tok.end - tok.begin) == "?") {
            out.append(src.data() + prev, tok.begin - prev);
            ++replaced;
            out.push_back(':');
            out.append(std::to_string(replaced));
            prev = tok.end;
        }
    }
    if (replaced != expectedCount)
        return false;
    out.append(src.data() + prev, src.size() - prev);
    *outSql = std::move(out);
    return true;
}

bool parseIsoDateFields(const QString& text, int16_t* y, uint8_t* m, uint8_t* d) {
    if (text.size() != 10 || text[4] != QLatin1Char('-') || text[7] != QLatin1Char('-'))
        return false;
    bool ok1 = false, ok2 = false, ok3 = false;
    const int yi = text.mid(0, 4).toInt(&ok1);
    const int mi = text.mid(5, 2).toInt(&ok2);
    const int di = text.mid(8, 2).toInt(&ok3);
    if (!ok1 || !ok2 || !ok3 || mi < 1 || mi > 12 || di < 1 || di > 31)
        return false;
    *y = int16_t(yi); *m = uint8_t(mi); *d = uint8_t(di);
    return true;
}

bool parseIsoTimestampFields(const QString& text, dpiTimestamp* ts) {
    if (text.size() < 19 || (text[10] != QLatin1Char(' ') && text[10] != QLatin1Char('T')) ||
        text[13] != QLatin1Char(':') || text[16] != QLatin1Char(':'))
        return false;
    if (!parseIsoDateFields(text.left(10), &ts->year, &ts->month, &ts->day))
        return false;
    bool ok1 = false, ok2 = false, ok3 = false;
    const int hh = text.mid(11, 2).toInt(&ok1);
    const int mm = text.mid(14, 2).toInt(&ok2);
    const int ss = text.mid(17, 2).toInt(&ok3);
    if (!ok1 || !ok2 || !ok3 || hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59)
        return false;
    ts->hour = uint8_t(hh); ts->minute = uint8_t(mm); ts->second = uint8_t(ss);
    ts->fsecond = 0; ts->tzHourOffset = 0; ts->tzMinuteOffset = 0;
    if (text.size() == 19) return true;
    if (text[19] != QLatin1Char('.')) return false;
    const QString frac = text.mid(20);
    if (frac.isEmpty() || frac.size() > 9) return false;
    uint32_t nanos = 0;
    for (int i = 0; i < 9; ++i) {
        const uint32_t digit = (i < frac.size()) ? uint32_t(frac[i].unicode() - '0') : 0u;
        if (i < frac.size() && (frac[i] < QLatin1Char('0') || frac[i] > QLatin1Char('9')))
            return false;
        nanos = nanos * 10u + digit;
    }
    ts->fsecond = nanos;
    return true;
}
QString oracleResultType(const dpiDataTypeInfo& info){
    auto sized=[&](const char* name){return info.sizeInChars?QString("%1(%2)").arg(name).arg(info.sizeInChars):QString(name);};
    switch(info.oracleTypeNum){
    case DPI_ORACLE_TYPE_VARCHAR:return sized("VARCHAR2");case DPI_ORACLE_TYPE_NVARCHAR:return sized("NVARCHAR2");case DPI_ORACLE_TYPE_CHAR:return sized("CHAR");case DPI_ORACLE_TYPE_NCHAR:return sized("NCHAR");
    case DPI_ORACLE_TYPE_NUMBER:return info.precision>0?QString("NUMBER(%1,%2)").arg(int(info.precision)).arg(int(info.scale)):"NUMBER";
    case DPI_ORACLE_TYPE_DATE:return "DATE";case DPI_ORACLE_TYPE_TIMESTAMP:return "TIMESTAMP";case DPI_ORACLE_TYPE_TIMESTAMP_TZ:return "TIMESTAMP WITH TIME ZONE";case DPI_ORACLE_TYPE_TIMESTAMP_LTZ:return "TIMESTAMP WITH LOCAL TIME ZONE";
    case DPI_ORACLE_TYPE_NATIVE_FLOAT:return "BINARY_FLOAT";case DPI_ORACLE_TYPE_NATIVE_DOUBLE:return "BINARY_DOUBLE";case DPI_ORACLE_TYPE_NATIVE_INT:return "PLS_INTEGER";case DPI_ORACLE_TYPE_NATIVE_UINT:return "BINARY_INTEGER";
    case DPI_ORACLE_TYPE_RAW:return QString("RAW(%1)").arg(info.dbSizeInBytes);case DPI_ORACLE_TYPE_LONG_RAW:return "LONG RAW";case DPI_ORACLE_TYPE_LONG_VARCHAR:return "LONG";case DPI_ORACLE_TYPE_LONG_NVARCHAR:return "LONG NVARCHAR";
    case DPI_ORACLE_TYPE_CLOB:return "CLOB";case DPI_ORACLE_TYPE_NCLOB:return "NCLOB";case DPI_ORACLE_TYPE_BLOB:return "BLOB";case DPI_ORACLE_TYPE_BFILE:return "BFILE";
    case DPI_ORACLE_TYPE_INTERVAL_DS:return "INTERVAL DAY TO SECOND";case DPI_ORACLE_TYPE_INTERVAL_YM:return "INTERVAL YEAR TO MONTH";case DPI_ORACLE_TYPE_ROWID:return "ROWID";case DPI_ORACLE_TYPE_UROWID:return "UROWID";
    case DPI_ORACLE_TYPE_BOOLEAN:return "BOOLEAN";case DPI_ORACLE_TYPE_STMT:return "REF CURSOR";case DPI_ORACLE_TYPE_JSON:return "JSON";case DPI_ORACLE_TYPE_XMLTYPE:return "XMLTYPE";case DPI_ORACLE_TYPE_VECTOR:return "VECTOR";
    default:return QString("ORACLE TYPE %1").arg(info.oracleTypeNum);
    }
}
class OracleDatabase final : public Database {
    enum class DbmsOutputState { Untried, Enabled, Unavailable };
    bool autoCommit_=false;
    int versionMajor_=0;
    bool implicitAvailable_=false;
    DbmsOutputState dbmsOutputState_ = DbmsOutputState::Untried;
    dpiContext* context_=nullptr; dpiConn* conn_=nullptr;
    void ensureDbmsOutputEnabled() {
        if (dbmsOutputState_ != DbmsOutputState::Untried || !healthy())
            return;
        static constexpr const char* kCandidates[] = {
            "BEGIN DBMS_OUTPUT.ENABLE(1000000); END;",
            "BEGIN DBMS_OUTPUT.ENABLE(20000); END;"
        };
        for (const char* sql : kCandidates) {
            dpiStmt* stmt = nullptr;
            if (dpiConn_prepareStmt(conn_, 0, sql, uint32_t(std::strlen(sql)), nullptr, 0, &stmt) != DPI_SUCCESS || !stmt)
                continue;
            const int rc = dpiStmt_execute(stmt, DPI_MODE_EXEC_DEFAULT, nullptr);
            dpiStmt_release(stmt);
            if (rc == DPI_SUCCESS) {
                dbmsOutputState_ = DbmsOutputState::Enabled;
                return;
            }
        }
        dbmsOutputState_ = DbmsOutputState::Unavailable;
    }
    void drainDbmsOutput(QueryResult& result, const Cancellation& cancel) {
        if (dbmsOutputState_ != DbmsOutputState::Enabled || !healthy() || (cancel && cancel->load()))
            return;
        static constexpr const char* kGetLineSql = "BEGIN DBMS_OUTPUT.GET_LINE(:1, :2); END;";
        dpiStmt* stmt = nullptr;
        if (dpiConn_prepareStmt(conn_, 0, kGetLineSql, uint32_t(std::strlen(kGetLineSql)), nullptr, 0, &stmt) != DPI_SUCCESS || !stmt)
            return;
        struct StmtGuard { dpiStmt* s; ~StmtGuard() { if (s) dpiStmt_release(s); } } stmtGuard{stmt};
        dpiVar* lineVar = nullptr;
        dpiData* lineData = nullptr;
        dpiVar* statusVar = nullptr;
        dpiData* statusData = nullptr;
        if (dpiConn_newVar(conn_, DPI_ORACLE_TYPE_VARCHAR, DPI_NATIVE_TYPE_BYTES, 1, 32767, 1, 0, nullptr, &lineVar, &lineData) != DPI_SUCCESS)
            return;
        struct VarGuard { dpiVar* v; ~VarGuard() { if (v) dpiVar_release(v); } } lineGuard{lineVar};
        if (dpiConn_newVar(conn_, DPI_ORACLE_TYPE_NUMBER, DPI_NATIVE_TYPE_INT64, 1, 0, 0, 0, nullptr, &statusVar, &statusData) != DPI_SUCCESS)
            return;
        VarGuard statusGuard{statusVar};
        if (dpiStmt_bindByPos(stmt, 1, lineVar) != DPI_SUCCESS ||
            dpiStmt_bindByPos(stmt, 2, statusVar) != DPI_SUCCESS)
            return;
        ServerMessageBuffer buffer;
        for (int i = 0; i <= kMaxServerMessages; ++i) {
            if (cancel && cancel->load())
                break;
            uint32_t cols = 0;
            if (dpiStmt_execute(stmt, DPI_MODE_EXEC_DEFAULT, &cols) != DPI_SUCCESS)
                break;
            if (!statusData || statusData->isNull || dpiData_getInt64(statusData) != 0)
                break;
            if (i == kMaxServerMessages) {
                buffer.truncated = true;
                break;
            }
            QString text;
            if (lineData && !lineData->isNull) {
                const dpiBytes* b = dpiData_getBytes(lineData);
                if (b && b->ptr && b->length > 0)
                    text = QString::fromUtf8(b->ptr, int(b->length));
            }
            if (!buffer.append(std::move(text), true))
                break;
        }
        buffer.applyTo(result);
    }
    void check(int status, bool executingSql = false) const {
        if (status==DPI_SUCCESS) return;
        dpiErrorInfo error{}; dpiContext_getError(context_,&error);
        auto message = QString::fromUtf8(error.message,error.messageLength);
        // Only dpiStmt_execute exposes the parse offset for the submitted SQL.
        if (executingSql && error.code >= 900 && error.code < 1000 && error.offset > 0)
            message += QStringLiteral(" [OCI offset=%1]").arg(error.offset);
        native::fail(message);
    }
    QueryResult readStatement(dpiStmt* stmt,uint32_t count,QueryLimits limits,const Cancellation& cancel){
        native::Collector c(limits);check(dpiStmt_setFetchArraySize(stmt,1));
        QVector<dpiOracleTypeNum> types;
        for(uint32_t col=1;col<=count;++col) {
            dpiQueryInfo info{}; check(dpiStmt_getQueryInfo(stmt,col,&info)); c.result.columns << QString::fromUtf8(info.name,info.nameLength);
            c.result.columnTypes<<oracleResultType(info.typeInfo);auto type=info.typeInfo.oracleTypeNum; types << type;
            if(type==DPI_ORACLE_TYPE_BLOB || type==DPI_ORACLE_TYPE_CLOB || type==DPI_ORACLE_TYPE_NCLOB)
                check(dpiStmt_defineValue(stmt,col,type,DPI_NATIVE_TYPE_LOB,0,1,nullptr));
            else if(type==DPI_ORACLE_TYPE_DATE || type==DPI_ORACLE_TYPE_TIMESTAMP || type==DPI_ORACLE_TYPE_TIMESTAMP_TZ || type==DPI_ORACLE_TYPE_TIMESTAMP_LTZ)
                check(dpiStmt_defineValue(stmt,col,type,DPI_NATIVE_TYPE_TIMESTAMP,0,1,nullptr));
            else if (type == DPI_ORACLE_TYPE_NUMBER)
                check(dpiStmt_defineValue(stmt, col, type, DPI_NATIVE_TYPE_BYTES, 0, 1, nullptr));
            else {
                // ODPI-C reports an explicit conversion error for unsupported object/vector types.
                auto target=(type==DPI_ORACLE_TYPE_RAW || type==DPI_ORACLE_TYPE_LONG_RAW) ? DPI_ORACLE_TYPE_RAW : DPI_ORACLE_TYPE_VARCHAR;
                check(dpiStmt_defineValue(stmt,col,target,DPI_NATIVE_TYPE_BYTES,limits.maxCellBytes,1,nullptr));
            }
        }
        while(count && !cancel->load()) {
            int found=0; uint32_t index=0; check(dpiStmt_fetch(stmt,&found,&index)); if(!found) break;
            QVector<QVariant> row;
            for(uint32_t col=1;col<=count;++col) {
                dpiNativeTypeNum nativeType; dpiData* data; check(dpiStmt_getQueryValue(stmt,col,&nativeType,&data));
                if(data->isNull) { row << QVariant{}; continue; }
                auto type=types[col-1];
                if(nativeType==DPI_NATIVE_TYPE_TIMESTAMP){
                    const auto* stamp=dpiData_getTimestamp(data);
                    auto value=QString("%1-%2-%3 %4:%5:%6").arg(stamp->year,4,10,QChar('0')).arg(stamp->month,2,10,QChar('0')).arg(stamp->day,2,10,QChar('0')).arg(stamp->hour,2,10,QChar('0')).arg(stamp->minute,2,10,QChar('0')).arg(stamp->second,2,10,QChar('0'));
                    if(type!=DPI_ORACLE_TYPE_DATE)value+="."+QString::number(stamp->fsecond).rightJustified(9,'0');
                    if(type==DPI_ORACLE_TYPE_TIMESTAMP_TZ){const int minutes=stamp->tzHourOffset*60+stamp->tzMinuteOffset;value+=QString(" %1%2:%3").arg(minutes<0?"-":"+").arg(qAbs(minutes)/60,2,10,QChar('0')).arg(qAbs(minutes)%60,2,10,QChar('0'));}
                    row<<value;
                }else if(nativeType==DPI_NATIVE_TYPE_LOB) {
                    auto* lob=data->value.asLOB; uint64_t total=0; check(dpiLob_getSize(lob,&total));
                    const bool binary=type==DPI_ORACLE_TYPE_BLOB;
                    if (binary) {
                        auto amount=std::min<uint64_t>(total, limits.maxCellBytes);
                        QByteArray buffer(limits.maxCellBytes,'\0'); uint64_t size=buffer.size();
                        if(amount) check(dpiLob_readBytes(lob,1,amount,buffer.data(),&size)); else size=0;
                        buffer.resize(size); const bool cut=amount<total; c.result.cellTruncated |= cut;
                        row << buffer;
                    } else {
                        bool cut = false;
                        const QByteArray clobBytes = readBoundedClobChunks(total, limits.maxCellBytes, &cut,
                            [&](quint64 charOffset, quint64 charCount) {
                                QByteArray chunk(int(qMax<quint64>(4, qMin<quint64>(limits.maxCellBytes, charCount * 4))), '\0');
                                uint64_t size = uint64_t(chunk.size());
                                check(dpiLob_readBytes(lob, charOffset, charCount, chunk.data(), &size));
                                chunk.resize(int(size));
                                return chunk;
                            });
                        c.result.cellTruncated |= cut;
                        const auto text = QString::fromUtf8(clobBytes);
                        row << (cut ? quesail::trText(QStringLiteral("%1… [已截断]")).arg(text) : text);
                    }
                } else {
                    auto value=dpiData_getBytes(data); auto take=std::min<uint32_t>(value->length,limits.maxCellBytes); c.result.cellTruncated |= take<value->length;
                    if(type==DPI_ORACLE_TYPE_RAW || type==DPI_ORACLE_TYPE_LONG_RAW) row << QByteArray(value->ptr,take);
                    else {
                        const auto text = QString::fromUtf8(value->ptr,take);
                        row << (take<value->length ? quesail::trText(QStringLiteral("%1… [已截断]")).arg(text) : text);
                    }
                }
            }
            if(!c.add(std::move(row))) break;
        }
        if(!count) { uint64_t changed=0; check(dpiStmt_getRowCount(stmt,&changed)); c.result.affectedRows=changed; }
        c.result.cancelled=cancel->load(); if(c.result.cancelled) { dpiConn_breakExecution(conn_); c.result.rows.clear(); }
        return c.result;
    }
public:
    explicit OracleDatabase(const ConnectionProfile& p) {
        dpiErrorInfo error{};
        dpiContextCreateParams contextParams{};
        auto clientPath=p.oracle.clientDirectory.isEmpty()?qEnvironmentVariable("QUESAIL_ORACLE_CLIENT_DIR"):p.oracle.clientDirectory;
#ifdef Q_OS_MAC
        if(clientPath.isEmpty()) {
            const QDir data(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation));
            for (const auto directory : {"Quesail/instantclient", "Harbor/instantclient"}) {
                const auto candidate = data.filePath(directory);
                if (QDir(candidate).exists()) {
                    clientPath = candidate;
                    break;
                }
            }
        }
#endif
        auto clientBytes=clientPath.toUtf8(); if(!clientBytes.isEmpty()) contextParams.oracleClientLibDir=clientBytes.constData();
        auto configBytes=p.oracle.configDirectory.toUtf8();if(!configBytes.isEmpty())contextParams.oracleClientConfigDir=configBytes.constData();
        if (dpiContext_createWithParams(DPI_MAJOR_VERSION,DPI_MINOR_VERSION,&contextParams,&context_,&error)!=DPI_SUCCESS)
            native::fail(quesail::trText(QStringLiteral("Oracle 客户端初始化失败：%1\n请安装与本机架构一致的 Oracle Instant Client，并配置系统动态库搜索路径。"))
                             .arg(QString::fromUtf8(error.message,error.messageLength)));
        try {
            auto address=oracleConnectDescriptor(p).toUtf8();
            auto user=p.user.toUtf8(), password=p.password.toUtf8(); dpiCommonCreateParams common{};
            check(dpiContext_initCommonCreateParams(context_,&common)); common.encoding="UTF-8";common.nencoding="UTF-8";common.createMode=DPI_MODE_CREATE_THREADED;
            dpiConnCreateParams create{};check(dpiContext_initConnCreateParams(context_,&create));create.externalAuth=p.oracle.externalAuthentication;create.authMode=p.oracle.role==OracleRole::SysDBA?DPI_MODE_AUTH_SYSDBA:p.oracle.role==OracleRole::SysOPER?DPI_MODE_AUTH_SYSOPER:DPI_MODE_AUTH_DEFAULT;
            check(dpiConn_create(context_,user.constData(),user.size(),password.constData(),password.size(),address.constData(),address.size(),&common,&create,&conn_));
            check(dpiConn_setCallTimeout(conn_, effectiveOracleCallTimeoutMs(p.advanced.readTimeout)));
            const char* release=nullptr;uint32_t length=0;dpiVersionInfo version{};check(dpiConn_getServerVersion(conn_,&release,&length,&version));versionMajor_=version.versionNum;dpiVersionInfo clientVersion{};check(dpiContext_getClientVersion(context_,&clientVersion));implicitAvailable_=versionMajor_>=12 && clientVersion.versionNum>=12;
            if (p.readOnly) native::fail("Oracle 只读事务不会自动覆盖后续事务，请使用服务器只读账号并取消只读会话选项。");
        } catch (...) { if (conn_) dpiConn_release(conn_); dpiContext_destroy(context_); context_=nullptr; conn_=nullptr; throw; }
    }
    void setAutoCommit(bool value)override{autoCommit_=value;}
    bool healthy()const override{int value=0;return dpiConn_getIsHealthy(conn_,&value)==DPI_SUCCESS && value;}
    TransactionState transactionState()const override{int active=0;if(dpiConn_getTransactionInProgress(conn_,&active)!=DPI_SUCCESS)return TransactionState::Unknown;return active?TransactionState::Active:TransactionState::Idle;}
    QueryResult transaction(TransactionAction action,const Cancellation& cancel)override{if(cancel->load()){QueryResult r;r.cancelled=true;return r;}if(action==TransactionAction::Begin)autoCommit_=false;else if(action==TransactionAction::Commit)check(dpiConn_commit(conn_));else if(action==TransactionAction::Rollback)check(dpiConn_rollback(conn_));return {};}
    QString serverVersion() override {
        const char* release=nullptr; uint32_t length=0; dpiVersionInfo version{};
        check(dpiConn_getServerVersion(conn_,&release,&length,&version));
        return QString("%1.%2.%3").arg(version.versionNum).arg(version.releaseNum).arg(version.updateNum);
    }
    ~OracleDatabase() override { if(conn_) dpiConn_release(conn_); if(context_) dpiContext_destroy(context_); }
    BatchExecutionResult executePreparedBatch(const QString& sql,
                                              const QVector<QVector<QVariant>>& paramRows,
                                              const Cancellation& cancel) override {
        BatchExecutionResult result;
        if (paramRows.isEmpty())
            return result;
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const int rowCount = paramRows.size();
        const int paramCount = paramRows.front().size();
        if (sql.isEmpty() || sql.contains(QChar::Null) || rowCount > 8192 || paramCount < 1 || paramCount > 1024) {
            result.supported = false;
            return result;
        }
        for (const auto& row : paramRows) {
            if (row.size() != paramCount) {
                result.supported = false;
                return result;
            }
        }
        enum class ColKind : uint8_t { Unknown, Int64, Double, Decimal, Bool, Varchar, Date, Timestamp };
        struct ColPlan {
            ColKind kind = ColKind::Unknown;
            uint32_t maxBytes = 1;
        };
        QVector<ColPlan> plans(paramCount);
        for (int c = 0; c < paramCount; ++c) {
            for (int r = 0; r < rowCount; ++r) {
                const QVariant& v = paramRows[r][c];
                if (!v.isValid() || v.isNull())
                    continue;
                ColKind k = ColKind::Unknown;
                uint32_t bytesLen = 0;
                if (v.userType() == qMetaTypeId<JdbcTypedParameter>()) {
                    const auto typed = v.value<JdbcTypedParameter>();
                    switch (typed.type) {
                    case 91: k = ColKind::Date; break;
                    case 93: k = ColKind::Timestamp; break;
                    case 3:
                    case 2:
                        k = ColKind::Decimal;
                        if (!typed.value.isNull())
                            bytesLen = uint32_t(typed.value.toString().toUtf8().size());
                        break;
                    case -5: k = ColKind::Int64; break;
                    case 16:
                        if (versionMajor_ < 23) { result.supported = false; return result; }
                        k = ColKind::Bool;
                        break;
                    case 12:
                        k = ColKind::Varchar;
                        if (!typed.value.isNull())
                            bytesLen = uint32_t(typed.value.toString().toUtf8().size());
                        break;
                    default:
                        result.supported = false;
                        return result;
                    }
                    if (!typed.value.isNull() && k == ColKind::Date) {
                        int16_t y = 0; uint8_t m = 0, d = 0;
                        if (!parseIsoDateFields(typed.value.toString(), &y, &m, &d)) { result.supported = false; return result; }
                    } else if (!typed.value.isNull() && k == ColKind::Timestamp) {
                        dpiTimestamp ts{};
                        if (!parseIsoTimestampFields(typed.value.toString(), &ts)) { result.supported = false; return result; }
                    }
                } else if (v.userType() == QMetaType::Bool) {
                    if (versionMajor_ < 23) { result.supported = false; return result; }
                    k = ColKind::Bool;
                } else if (v.userType() == QMetaType::Int || v.userType() == QMetaType::LongLong ||
                           v.userType() == QMetaType::UInt || v.userType() == QMetaType::ULongLong) {
                    k = ColKind::Int64;
                } else if (v.userType() == QMetaType::Double || v.userType() == QMetaType::Float) {
                    k = ColKind::Double;
                } else if (v.userType() == QMetaType::QString) {
                    k = ColKind::Varchar;
                    bytesLen = uint32_t(v.toString().toUtf8().size());
                } else {
                    result.supported = false;
                    return result;
                }
                if (k == ColKind::Varchar && bytesLen > 32767u) {
                    result.supported = false;
                    return result;
                }
                if (plans[c].kind == ColKind::Unknown) {
                    plans[c].kind = k;
                } else if (plans[c].kind != k) {
                    if ((plans[c].kind == ColKind::Int64 && k == ColKind::Decimal) ||
                        (plans[c].kind == ColKind::Decimal && k == ColKind::Int64)) {
                        plans[c].kind = ColKind::Decimal;
                        if (k == ColKind::Int64)
                            bytesLen = qMax<uint32_t>(bytesLen, 24u);
                    } else {
                        result.supported = false;
                        return result;
                    }
                }
                if (bytesLen > plans[c].maxBytes)
                    plans[c].maxBytes = bytesLen;
            }
            if (plans[c].kind == ColKind::Unknown)
                plans[c].kind = ColKind::Varchar;
        }

        std::string oracleSql;
        if (!rewriteQuestionMarksToOracleBinds(sql, paramCount, &oracleSql)) {
            result.supported = false;
            return result;
        }
        const auto rpcSql = sql::oracleRpcStatement(oracleSql);
        native::CancelWatch stop(cancel, [this] { dpiConn_breakExecution(conn_); });
        dpiStmt* stmt = nullptr;
        if (dpiConn_prepareStmt(conn_, 0, rpcSql.data(), uint32_t(rpcSql.size()), nullptr, 0, &stmt) != DPI_SUCCESS) {
            if (cancel && cancel->load()) { result.cancelled = true; return result; }
            dpiErrorInfo err{}; dpiContext_getError(context_, &err);
            result.failedIndex = 0;
            result.error = QString::fromUtf8(err.message, err.messageLength);
            return result;
        }
        struct ReleaseStmt { dpiStmt* s; ~ReleaseStmt() { dpiStmt_release(s); } } releaseStmt{stmt};
        uint32_t bindCount = 0;
        if (dpiStmt_getBindCount(stmt, &bindCount) != DPI_SUCCESS || bindCount != uint32_t(paramCount)) {
            result.supported = false;
            return result;
        }
        struct VarGuard { QVector<dpiVar*> vars; ~VarGuard() { for (auto* v : vars) dpiVar_release(v); } } vars;
        vars.vars.reserve(paramCount);
        for (int c = 0; c < paramCount; ++c) {
            dpiOracleTypeNum oraType = DPI_ORACLE_TYPE_VARCHAR;
            dpiNativeTypeNum natType = DPI_NATIVE_TYPE_BYTES;
            uint32_t size = 0;
            int sizeIsBytes = 0;
            switch (plans[c].kind) {
            case ColKind::Int64: oraType = DPI_ORACLE_TYPE_NUMBER; natType = DPI_NATIVE_TYPE_INT64; break;
            case ColKind::Double: oraType = DPI_ORACLE_TYPE_NATIVE_DOUBLE; natType = DPI_NATIVE_TYPE_DOUBLE; break;
            case ColKind::Bool: oraType = DPI_ORACLE_TYPE_BOOLEAN; natType = DPI_NATIVE_TYPE_BOOLEAN; break;
            case ColKind::Date: oraType = DPI_ORACLE_TYPE_DATE; natType = DPI_NATIVE_TYPE_TIMESTAMP; break;
            case ColKind::Timestamp: oraType = DPI_ORACLE_TYPE_TIMESTAMP; natType = DPI_NATIVE_TYPE_TIMESTAMP; break;
            case ColKind::Decimal:
                oraType = DPI_ORACLE_TYPE_NUMBER; natType = DPI_NATIVE_TYPE_BYTES;
                size = qMax<uint32_t>(plans[c].maxBytes, 24u); sizeIsBytes = 1;
                break;
            case ColKind::Varchar:
            case ColKind::Unknown:
                oraType = DPI_ORACLE_TYPE_VARCHAR; natType = DPI_NATIVE_TYPE_BYTES;
                size = qMax<uint32_t>(plans[c].maxBytes, 1u); sizeIsBytes = 1;
                break;
            }
            dpiVar* var = nullptr;
            dpiData* data = nullptr;
            if (dpiConn_newVar(conn_, oraType, natType, uint32_t(rowCount), size, sizeIsBytes, 0, nullptr, &var, &data) != DPI_SUCCESS) {
                result.supported = false;
                return result;
            }
            vars.vars.append(var);
            for (int r = 0; r < rowCount; ++r) {
                const QVariant& raw = paramRows[r][c];
                QVariant val = raw;
                if (raw.userType() == qMetaTypeId<JdbcTypedParameter>())
                    val = raw.value<JdbcTypedParameter>().value;
                if (!val.isValid() || val.isNull()) {
                    dpiData_setNull(&data[r]);
                    continue;
                }
                switch (plans[c].kind) {
                case ColKind::Int64:
                    dpiData_setInt64(&data[r], val.toLongLong());
                    break;
                case ColKind::Double:
                    dpiData_setDouble(&data[r], val.toDouble());
                    break;
                case ColKind::Bool:
                    dpiData_setBool(&data[r], val.toBool() ? 1 : 0);
                    break;
                case ColKind::Date: {
                    dpiTimestamp ts{};
                    parseIsoDateFields(val.toString(), &ts.year, &ts.month, &ts.day);
                    dpiData_setTimestamp(&data[r], ts.year, ts.month, ts.day, 0, 0, 0, 0, 0, 0);
                    break;
                }
                case ColKind::Timestamp: {
                    dpiTimestamp ts{};
                    parseIsoTimestampFields(val.toString(), &ts);
                    dpiData_setTimestamp(&data[r], ts.year, ts.month, ts.day, ts.hour, ts.minute, ts.second, ts.fsecond, 0, 0);
                    break;
                }
                case ColKind::Decimal:
                case ColKind::Varchar:
                case ColKind::Unknown: {
                    const QByteArray bytes = val.toString().toUtf8();
                    if (dpiVar_setFromBytes(var, uint32_t(r), bytes.constData(), uint32_t(bytes.size())) != DPI_SUCCESS) {
                        result.supported = false;
                        return result;
                    }
                    break;
                }
                }
            }
            if (dpiStmt_bindByPos(stmt, uint32_t(c + 1), var) != DPI_SUCCESS) {
                result.supported = false;
                return result;
            }
        }
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const int execStatus = dpiStmt_executeMany(
            stmt, autoCommit_ ? DPI_MODE_EXEC_COMMIT_ON_SUCCESS : DPI_MODE_EXEC_DEFAULT, uint32_t(rowCount));
        if (execStatus != DPI_SUCCESS) {
            if (cancel && cancel->load()) {
                result.cancelled = true;
                return result;
            }
            dpiErrorInfo err{}; dpiContext_getError(context_, &err);
            result.failedIndex = 0;
            result.error = QString::fromUtf8(err.message, err.messageLength);
            return result;
        }
        result.succeeded = rowCount;
        result.failedIndex = -1;
        return result;
    }
    QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel)override{return executeBound(sql,{},limits,cancel);}
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& parameters,QueryLimits limits,const Cancellation& cancel)override {
        native::validate(sql,sql::Dialect::Oracle,definitionMode_); native::Collector c(limits);
        if(cancel->load()){c.result.cancelled=true;return c.result;}native::CancelWatch stop(cancel,[this]{dpiConn_breakExecution(conn_);});
        const auto bytes = sql::oracleRpcStatement(sql.toStdString());
        dpiStmt* stmt=nullptr;
        check(dpiConn_prepareStmt(conn_,0,bytes.data(),bytes.size(),nullptr,0,&stmt));
        struct Release { dpiStmt* stmt; ~Release(){dpiStmt_release(stmt);} } release{stmt};
        uint32_t bindCount=0;check(dpiStmt_getBindCount(stmt,&bindCount));if(bindCount!=static_cast<uint32_t>(parameters.size()))native::fail("Oracle 绑定参数数量不匹配");
        struct BindResources{QVector<dpiVar*> vars;QVector<dpiLob*> lobs;~BindResources(){for(auto* var:vars)dpiVar_release(var);for(auto* lob:lobs)dpiLob_release(lob);}}bindings;
        QVector<QByteArray> values;values.reserve(parameters.size());for(auto value:parameters)values<< (value.userType()==QMetaType::QByteArray?value.toByteArray():value.toString().toUtf8());
        const auto bindVariable = [&](int index, dpiOracleTypeNum type, const QByteArray& input) {
            const bool lob = type == DPI_ORACLE_TYPE_BLOB || type == DPI_ORACLE_TYPE_CLOB || type == DPI_ORACLE_TYPE_NCLOB;
            dpiVar* variable = nullptr;
            dpiData* target = nullptr;
            check(dpiConn_newVar(conn_, type, lob ? DPI_NATIVE_TYPE_LOB : DPI_NATIVE_TYPE_BYTES,
                1, qMax<qsizetype>(1,input.size()), 1, 0, nullptr, &variable, &target));
            bindings.vars << variable;
            if (lob) {
                dpiLob* object = nullptr;
                check(dpiConn_newTempLob(conn_, type, &object));
                bindings.lobs << object;
                if (!input.isEmpty()) check(dpiLob_setFromBytes(object, input.constData(), input.size()));
                check(dpiVar_setFromLob(variable, 0, object));
            } else {
                check(dpiVar_setFromBytes(variable, 0, input.constData(), input.size()));
            }
            check(dpiStmt_bindByPos(stmt, index, variable));
        };
        for (int i = 0; i < parameters.size(); ++i) {
            const auto& value = parameters[i];
            dpiData data{};
            if (!value.isValid() || value.isNull()) {
                dpiData_setNull(&data);
                check(dpiStmt_bindValueByPos(stmt, i + 1, DPI_NATIVE_TYPE_BYTES, &data));
            } else if (value.userType() == qMetaTypeId<OracleInput>()) {
                const auto input = value.value<OracleInput>();
                switch (input.kind) {
                case OracleInputKind::Number: bindVariable(i + 1, DPI_ORACLE_TYPE_NUMBER, input.bytes); break;
                case OracleInputKind::Blob: bindVariable(i + 1, DPI_ORACLE_TYPE_BLOB, input.bytes); break;
                case OracleInputKind::Clob: bindVariable(i + 1, DPI_ORACLE_TYPE_CLOB, input.bytes); break;
                case OracleInputKind::NationalClob: bindVariable(i + 1, DPI_ORACLE_TYPE_NCLOB, input.bytes); break;
                }
            } else if (value.userType() == QMetaType::Int || value.userType() == QMetaType::LongLong || value.userType() == QMetaType::Bool) {
                dpiData_setInt64(&data, value.toLongLong());
                check(dpiStmt_bindValueByPos(stmt, i + 1, DPI_NATIVE_TYPE_INT64, &data));
            } else if (value.userType() == QMetaType::Double) {
                dpiData_setDouble(&data, value.toDouble());
                check(dpiStmt_bindValueByPos(stmt, i + 1, DPI_NATIVE_TYPE_DOUBLE, &data));
            } else {
                auto& bytes = values[i];
                if (value.userType() == QMetaType::QByteArray)
                    bindVariable(i + 1, bytes.size() > 32767 ? DPI_ORACLE_TYPE_BLOB : DPI_ORACLE_TYPE_RAW, bytes);
                else if (bytes.size() > 32767)
                    bindVariable(i + 1, DPI_ORACLE_TYPE_CLOB, bytes);
                else {
                    dpiData_setBytes(&data, bytes.data(), bytes.size());
                    check(dpiStmt_bindValueByPos(stmt, i + 1, DPI_NATIVE_TYPE_BYTES, &data));
                }
            }
        }
        if(cancel->load()) { c.result.cancelled=true; return c.result; }
        if (limits.collectServerOutput)
            ensureDbmsOutputEnabled();
        check(dpiStmt_setFetchArraySize(stmt,1)); check(dpiStmt_setPrefetchRows(stmt,0));
        dpiStmtInfo statementInfo{};check(dpiStmt_getInfo(stmt,&statementInfo));
        uint32_t count=0;
        const int execStatus = dpiStmt_execute(stmt,autoCommit_?DPI_MODE_EXEC_COMMIT_ON_SUCCESS:DPI_MODE_EXEC_DEFAULT,&count);
        if (execStatus != DPI_SUCCESS) {
            dpiErrorInfo execErr{}; dpiContext_getError(context_, &execErr);
            auto message = QString::fromUtf8(execErr.message, execErr.messageLength);
            if (execErr.code >= 900 && execErr.code < 1000 && execErr.offset > 0)
                message += QStringLiteral(" [OCI offset=%1]").arg(execErr.offset);
            if (limits.collectServerOutput && healthy() && !cancel->load()) {
                QueryResult errResult;
                errResult.error = message;
                drainDbmsOutput(errResult, cancel);
                return errResult;
            }
            native::fail(message);
        }
        QString execWarning;
        if (limits.collectServerOutput) {
            dpiErrorInfo warnInfo{}; dpiContext_getError(context_, &warnInfo);
            if (warnInfo.isWarning && warnInfo.code != 0 && warnInfo.messageLength > 0)
                execWarning = QString::fromUtf8(warnInfo.message, warnInfo.messageLength);
        }
        auto result=readStatement(stmt,count,limits,cancel);qint64 remaining=limits.maxBytes-result.cachedBytes;int sets=0;
        if(implicitAvailable_ && statementInfo.isPLSQL)for(;;){dpiStmt* cursor=nullptr;check(dpiStmt_getImplicitResult(stmt,&cursor));if(!cursor)break;struct Cursor{dpiStmt* value;~Cursor(){dpiStmt_release(value);}}owned{cursor};if(++sets>32 || remaining<128){result.truncated=true;continue;}uint32_t columns=0;check(dpiStmt_getNumQueryColumns(cursor,&columns));auto current=limits;current.maxBytes=remaining;auto extra=readStatement(cursor,columns,current,cancel);remaining-=extra.cachedBytes;result.moreResults<<std::move(extra);if(cancel->load()){result.cancelled=true;break;}}
        if (limits.collectServerOutput && !result.cancelled && !cancel->load()) {
            if (!execWarning.isEmpty()) {
                ServerMessageBuffer warnBuf;
                warnBuf.append(execWarning);
                warnBuf.applyTo(result);
            }
            drainDbmsOutput(result, cancel);
        }
        return result;
    }
    QStringList tables() override {
        auto r=execute("SELECT table_name FROM user_tables ORDER BY table_name",{},cancellation()); QStringList names; for(const auto& row:r.rows) names << row[0].toString(); return names;
    }
};
}
std::unique_ptr<Database> connectOracle(const ConnectionProfile& p) { return std::make_unique<OracleDatabase>(p); }
void changeOracleExpiredPasswordNative(const ConnectionProfile& p,
                                       const QString& oldPassword,
                                       const QString& newPassword) {
    dpiErrorInfo error{};
    dpiContextCreateParams contextParams{};
    auto clientPath = p.oracle.clientDirectory.isEmpty() ? qEnvironmentVariable("QUESAIL_ORACLE_CLIENT_DIR") : p.oracle.clientDirectory;
#ifdef Q_OS_MAC
    if (clientPath.isEmpty()) {
        const QDir data(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation));
        for (const auto directory : {"Quesail/instantclient", "Harbor/instantclient"}) {
            const auto candidate = data.filePath(directory);
            if (QDir(candidate).exists()) { clientPath = candidate; break; }
        }
    }
#endif
    auto clientBytes = clientPath.toUtf8();
    if (!clientBytes.isEmpty()) contextParams.oracleClientLibDir = clientBytes.constData();
    auto configBytes = p.oracle.configDirectory.toUtf8();
    if (!configBytes.isEmpty()) contextParams.oracleClientConfigDir = configBytes.constData();
    dpiContext* context = nullptr;
    if (dpiContext_createWithParams(DPI_MAJOR_VERSION, DPI_MINOR_VERSION, &contextParams, &context, &error) != DPI_SUCCESS) {
        native::fail(quesail::trText(QStringLiteral("Oracle 客户端初始化失败：%1\n请安装与本机架构一致的 Oracle Instant Client，并配置系统动态库搜索路径。"))
                         .arg(QString::fromUtf8(error.message, error.messageLength)));
    }
    dpiConn* conn = nullptr;
    struct Guard {
        dpiContext* ctx = nullptr;
        dpiConn* c = nullptr;
        ~Guard() { if (c) dpiConn_release(c); if (ctx) dpiContext_destroy(ctx); }
    } guard{context, nullptr};
    auto checkDpi = [&](int status) {
        if (status == DPI_SUCCESS) return;
        dpiErrorInfo err{};
        dpiContext_getError(context, &err);
        native::fail(QString::fromUtf8(err.message, err.messageLength));
    };
    auto address = oracleConnectDescriptor(p).toUtf8();
    auto user = p.user.toUtf8();
    auto oldPwdBytes = oldPassword.toUtf8();
    auto newPwdBytes = newPassword.toUtf8();
    dpiCommonCreateParams common{};
    checkDpi(dpiContext_initCommonCreateParams(context, &common));
    common.encoding = "UTF-8";
    common.nencoding = "UTF-8";
    common.createMode = DPI_MODE_CREATE_THREADED;
    dpiConnCreateParams create{};
    checkDpi(dpiContext_initConnCreateParams(context, &create));
    create.externalAuth = p.oracle.externalAuthentication;
    create.authMode = p.oracle.role == OracleRole::SysDBA ? DPI_MODE_AUTH_SYSDBA
                    : p.oracle.role == OracleRole::SysOPER ? DPI_MODE_AUTH_SYSOPER
                    : DPI_MODE_AUTH_DEFAULT;
    create.newPassword = newPwdBytes.constData();
    create.newPasswordLength = uint32_t(newPwdBytes.size());
    const int status = dpiConn_create(context,
                                      user.constData(), uint32_t(user.size()),
                                      oldPwdBytes.constData(), uint32_t(oldPwdBytes.size()),
                                      address.constData(), uint32_t(address.size()),
                                      &common, &create, &conn);
    guard.c = conn;
    oldPwdBytes.fill('\0');
    newPwdBytes.fill('\0');
    checkDpi(status);
}
}
