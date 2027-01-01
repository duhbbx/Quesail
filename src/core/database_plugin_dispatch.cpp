// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_plugin_dispatch.hpp"

#include "quesail/driver_plugin_registry.hpp"
#include "quesail/i18n.hpp"

#include <stdexcept>

namespace quesail {

#ifdef QUESAIL_HAS_POSTGRES
std::unique_ptr<Database> connectPostgres(const ConnectionProfile &);
#endif
#ifdef QUESAIL_HAS_MYSQL
std::unique_ptr<Database> connectMySql(const ConnectionProfile &);
void changeMySqlExpiredPasswordNative(const ConnectionProfile &,
                                      const QString &,
                                      const QString &);
#endif
#ifdef QUESAIL_HAS_SQLSERVER
std::unique_ptr<Database> connectSqlServer(const ConnectionProfile &);
QString microsoftOdbcDriver(SqlServerOdbcDriver);
void changeSqlServerExpiredPasswordOdbc(const ConnectionProfile &,
                                        const QString &,
                                        const QString &);
#endif
#ifdef QUESAIL_HAS_REDIS
std::unique_ptr<Database> connectRedis(const ConnectionProfile &);
bool redisDriverAvailable();
#endif
#ifdef QUESAIL_HAS_ORACLE
std::unique_ptr<Database> connectOracle(const ConnectionProfile &);
void changeOracleExpiredPasswordNative(const ConnectionProfile &,
                                       const QString &,
                                       const QString &);
#endif

namespace {

[[noreturn]] void throwMissingPlugin(const QString &fallback, const QString &detail) {
    const QString msg = detail.isEmpty() ? fallback : detail;
    throw std::runtime_error(msg.toUtf8().constData());
}

} // namespace

bool hasPostgresNativeDriver() {
#if defined(QUESAIL_HAS_POSTGRES)
    return true;
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS) && defined(QUESAIL_HAS_POSTGRES_PLUGIN)
    return DriverPluginRegistry::instance().hasPluginId(QStringLiteral("quesail.driver.postgres"));
#else
    return false;
#endif
}

bool hasMySqlNativeDriver() {
#if defined(QUESAIL_HAS_MYSQL)
    return true;
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS) && defined(QUESAIL_HAS_MYSQL_PLUGIN)
    return DriverPluginRegistry::instance().hasPluginId(QStringLiteral("quesail.driver.mysql"));
#else
    return false;
#endif
}

bool hasSqlServerNativeDriver() {
#if defined(QUESAIL_HAS_SQLSERVER)
    return true;
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    return DriverPluginRegistry::instance().hasPluginId(QStringLiteral("quesail.driver.odbc"));
#else
    return false;
#endif
}

bool hasRedisNativeDriver() {
#if defined(QUESAIL_HAS_REDIS)
    return redisDriverAvailable();
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    return DriverPluginRegistry::instance().isDriverAvailable(DatabaseKind::Redis);
#else
    return false;
#endif
}

bool hasOracleNativeDriver() {
#if defined(QUESAIL_HAS_ORACLE)
    return true;
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS) && defined(QUESAIL_HAS_ORACLE_PLUGIN)
    return DriverPluginRegistry::instance().hasPluginId(QStringLiteral("quesail.driver.oracle"));
#else
    return false;
#endif
}

QString resolveMicrosoftOdbcDriver(SqlServerOdbcDriver preferred) {
#if defined(QUESAIL_HAS_SQLSERVER)
    return microsoftOdbcDriver(preferred);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    return DriverPluginRegistry::instance().sqlServerOdbcDriver(preferred);
#else
    Q_UNUSED(preferred);
    return {};
#endif
}

std::unique_ptr<Database> openPostgresNative(const ConnectionProfile &profile) {
#if defined(QUESAIL_HAS_POSTGRES)
    return connectPostgres(profile);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS) && defined(QUESAIL_HAS_POSTGRES_PLUGIN)
    QString err;
    if (auto db = DriverPluginRegistry::instance().createDatabaseByPluginId(
            QStringLiteral("quesail.driver.postgres"), profile, &err)) {
        return db;
    }
    throwMissingPlugin(trText(QStringLiteral("未找到 PostgreSQL 原生驱动插件")), err);
#else
    Q_UNUSED(profile);
    throwMissingPlugin(trText(QStringLiteral("此构建未包含 PostgreSQL 原生驱动")), {});
#endif
}

std::unique_ptr<Database> openMySqlNative(const ConnectionProfile &profile) {
#if defined(QUESAIL_HAS_MYSQL)
    return connectMySql(profile);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS) && defined(QUESAIL_HAS_MYSQL_PLUGIN)
    QString err;
    if (auto db = DriverPluginRegistry::instance().createDatabaseByPluginId(
            QStringLiteral("quesail.driver.mysql"), profile, &err)) {
        return db;
    }
    throwMissingPlugin(trText(QStringLiteral("未找到 MySQL 原生驱动插件")), err);
#else
    Q_UNUSED(profile);
    throwMissingPlugin(trText(QStringLiteral("此构建未包含 MySQL 原生驱动")), {});
#endif
}

std::unique_ptr<Database> openSqlServerNative(const ConnectionProfile &profile) {
#if defined(QUESAIL_HAS_SQLSERVER)
    return connectSqlServer(profile);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    QString err;
    if (auto db = DriverPluginRegistry::instance().createDatabase(profile, &err))
        return db;
    throwMissingPlugin(trText(QStringLiteral("未找到 SQL Server ODBC 驱动插件")), err);
#else
    Q_UNUSED(profile);
    throwMissingPlugin(trText(QStringLiteral("此构建未包含 SQL Server ODBC 适配器，请使用免客户端 JDBC Thin 模式")), {});
#endif
}

std::unique_ptr<Database> openRedisNative(const ConnectionProfile &profile) {
#if defined(QUESAIL_HAS_REDIS)
    return connectRedis(profile);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    QString err;
    if (auto db = DriverPluginRegistry::instance().createDatabase(profile, &err))
        return db;
    throwMissingPlugin(trText(QStringLiteral("未找到 Redis 原生驱动插件")), err);
#else
    Q_UNUSED(profile);
    throwMissingPlugin(trText(QStringLiteral("此构建未包含 Redis 原生驱动")), {});
#endif
}

std::unique_ptr<Database> openOracleNative(const ConnectionProfile &profile) {
#if defined(QUESAIL_HAS_ORACLE)
    return connectOracle(profile);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS) && defined(QUESAIL_HAS_ORACLE_PLUGIN)
    QString err;
    if (auto db = DriverPluginRegistry::instance().createDatabaseByPluginId(
            QStringLiteral("quesail.driver.oracle"), profile, &err)) {
        return db;
    }
    throwMissingPlugin(trText(QStringLiteral("未找到 Oracle 原生驱动插件")), err);
#else
    Q_UNUSED(profile);
    throwMissingPlugin(trText(QStringLiteral("此构建未包含 Oracle 本地客户端适配器，请使用免客户端 JDBC Thin 模式")), {});
#endif
}

void changeSqlServerExpiredPasswordDispatch(const ConnectionProfile &profile,
                                            const QString &oldPassword,
                                            const QString &newPassword) {
#if defined(QUESAIL_HAS_SQLSERVER)
    changeSqlServerExpiredPasswordOdbc(profile, oldPassword, newPassword);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    DriverPluginRegistry::instance().changeSqlServerExpiredPassword(profile, oldPassword, newPassword);
#else
    Q_UNUSED(profile);
    Q_UNUSED(oldPassword);
    Q_UNUSED(newPassword);
    throwMissingPlugin(trText(QStringLiteral("此构建未包含 SQL Server ODBC 驱动。")), {});
#endif
}

void changeMySqlExpiredPasswordDispatch(const ConnectionProfile &profile,
                                        const QString &oldPassword,
                                        const QString &newPassword) {
#if defined(QUESAIL_HAS_MYSQL)
    changeMySqlExpiredPasswordNative(profile, oldPassword, newPassword);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS) && defined(QUESAIL_HAS_MYSQL_PLUGIN)
    DriverPluginRegistry::instance().changeMySqlExpiredPassword(profile, oldPassword, newPassword);
#else
    Q_UNUSED(profile);
    Q_UNUSED(oldPassword);
    Q_UNUSED(newPassword);
    throwMissingPlugin(trText(QStringLiteral("此构建未包含 MySQL 客户端驱动。")), {});
#endif
}

void changeOracleExpiredPasswordDispatch(const ConnectionProfile &profile,
                                         const QString &oldPassword,
                                         const QString &newPassword) {
#if defined(QUESAIL_HAS_ORACLE)
    changeOracleExpiredPasswordNative(profile, oldPassword, newPassword);
#elif defined(QUESAIL_DYNAMIC_NATIVE_DRIVERS) && defined(QUESAIL_HAS_ORACLE_PLUGIN)
    DriverPluginRegistry::instance().changeOracleExpiredPassword(profile, oldPassword, newPassword);
#else
    Q_UNUSED(profile);
    Q_UNUSED(oldPassword);
    Q_UNUSED(newPassword);
    throwMissingPlugin(trText(QStringLiteral("此构建未包含 Oracle 客户端驱动。")), {});
#endif
}

} // namespace quesail
