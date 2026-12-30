#pragma once

#include "quesail/database.hpp"
#include "quesail/memory_diagnostics.hpp"
#include "quesail/sql.hpp"
#include <QMap>

namespace quesail {

enum class JdbcTransportVerification : quint8 {
    None,
    DamengTls,
    AccessReadOnly,
    Neo4jReadOnly,
    SpannerGoogleSql,
    SpannerPostgres,
    AccessWritable,
    DamengReadOnly,
    DamengTlsReadOnly
};

struct JdbcConnectionSpec {
    QString driverJar;
    QString driverClass;
    QString url;
    QMap<QString, QString> properties;
    sql::Dialect scriptDialect;
    int connectTimeout;
    int readTimeout;
    bool isolatedProcess=false;
    bool supportsTransactions=true;
    JdbcTransportVerification verification = JdbcTransportVerification::None;
    QString expectedProduct, javaExecutable;
    QStringList vmOptions;
    int cancelGraceMs=3000;
    bool genericJdbc=false;
};

bool bundledJdbcAvailable();
void validateJdbcStatement(const QString& query,
                           sql::Dialect dialect,
                           bool definitionMode,
                           bool cypher = false,
                           bool isolated = false);
void applyJdbcProxyOptions(JdbcConnectionSpec& spec, const ConnectionProfile& profile);
std::unique_ptr<Database> connectJdbc(const JdbcConnectionSpec&);
std::unique_ptr<Database> connectJdbcProduct(const ConnectionProfile&,bool isolatedProcess=false);
std::unique_ptr<Database> connectDameng(const ConnectionProfile&);
std::unique_ptr<Database> connectPostgresJdbc(const ConnectionProfile&, bool isolatedProcess = false);
std::unique_ptr<Database> connectOracleJdbc(const ConnectionProfile&, bool isolatedProcess = false);
std::unique_ptr<Database> connectOracleJdbcWithNewPassword(const ConnectionProfile&, const QString& newPassword, bool isolatedProcess = false);
std::unique_ptr<Database> connectDb2JdbcWithNewPassword(const ConnectionProfile&, const QString& newPassword, bool isolatedProcess = false);
std::unique_ptr<Database> connectSqlServerJdbc(const ConnectionProfile&, bool isolatedProcess = false);
std::unique_ptr<Database> connectOceanBaseOracleJdbc(const ConnectionProfile&, bool isolatedProcess = false);
std::unique_ptr<Database> connectFirebirdJdbc(const ConnectionProfile&, bool isolatedProcess = false);
std::unique_ptr<Database> connectIgnite3Jdbc(const ConnectionProfile&, bool isolatedProcess = false);
std::unique_ptr<Database> connectIoTDbJdbc(const ConnectionProfile&, bool isolatedProcess = false);
void createH2LocalDatabaseFile(const ConnectionProfile& profile,
                               const QString& compatibilityMode,
                               const Cancellation& cancel);
void createAccessLocalDatabaseFile(const ConnectionProfile& profile,
                                   const QString& formatVersion,
                                   const Cancellation& cancel = cancellation());
void createHsqlDbLocalDatabaseFiles(const ConnectionProfile& profile,
                                    const QString& dbDir,
                                    const QString& dbName,
                                    const Cancellation& cancel);
void createDerbyLocalDatabaseDir(const ConnectionProfile& profile,
                                 const QString& dbDir,
                                 const Cancellation& cancel);

struct FirebirdJdbcServiceRequest {
    QString driverJar;
    int action = 0;
    QString host;
    int port = 3050;
    QString database;
    QString user;
    QString password;
    QString arg1;
    QString arg2;
    int flag1 = 0;
    int flag2 = 0;
    int timeoutMs = 15000;
};
QString runFirebirdJdbcService(const FirebirdJdbcServiceRequest& req, const Cancellation& cancel);

}
