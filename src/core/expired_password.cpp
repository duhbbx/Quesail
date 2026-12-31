// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/expired_password.hpp"

#include "quesail/app_logger.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/credentials.hpp"
#include "database_plugin_dispatch.hpp"
#include "quesail/driver_plugin_registry.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "quesail/ssh_tunnel.hpp"
#ifdef QUESAIL_HAS_JDBC
#include "../drivers/jdbc_bridge.hpp"
#endif

#include <QRegularExpression>
#include <stdexcept>

namespace quesail {

#ifdef QUESAIL_HAS_ORACLE
void changeOracleExpiredPasswordNative(const ConnectionProfile &p,
                                       const QString &oldPassword,
                                       const QString &newPassword);
#endif
#ifdef QUESAIL_HAS_OCEANBASE_ORACLE
bool oceanBaseOracleClientAvailable();
void changeOceanBaseOracleExpiredPasswordNative(const ConnectionProfile &p,
                                                const QString &oldPassword,
                                                const QString &newPassword);
#endif

namespace {

bool isMySqlProtocolEngine(DatabaseKind kind) {
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind))
        return true;
    if (const auto alias = nativeWireProfile(kind); alias && alias->protocol == DatabaseKind::MySQL)
        return true;
    return false;
}

bool isPgCompatSandboxPasswordEngine(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::MogDb:
    case DatabaseKind::Vastbase:
    case DatabaseKind::Kingbase:
    case DatabaseKind::HighGo:
        return true;
    default:
        return false;
    }
}

bool isOracleExpiredErrorText(const QString &lower) {
    return lower.contains(QLatin1String("ora-28001")) ||
           lower.contains(QLatin1String("password has expired"));
}

bool isSqlServerExpiredErrorText(const QString &lower) {
    return lower.contains(QLatin1String("18487")) ||
           lower.contains(QLatin1String("18488")) ||
           lower.contains(QLatin1String("password of the account has expired")) ||
           lower.contains(QLatin1String("password has expired")) ||
           lower.contains(QLatin1String("must change password"));
}

bool isDb2ExpiredErrorText(const QString &lower) {
    const bool hasCode = lower.contains(QLatin1String("sql30082n")) ||
                         lower.contains(QLatin1String("-30082"));
    if (!hasCode)
        return false;
    return lower.contains(QLatin1String("expired")) ||
           lower.contains(QLatin1String("reason \"1\"")) ||
           lower.contains(QLatin1String("reason '1'")) ||
           lower.contains(QLatin1String("reason=1"));
}

bool isSapHanaExpiredErrorText(const QString &lower) {
    return (lower.contains(QLatin1String("414")) && lower.contains(QLatin1String("password"))) ||
           lower.contains(QLatin1String("user is forced to change password")) ||
           lower.contains(QLatin1String("password must be changed"));
}

bool isDamengExpiredErrorText(const QString &raw, const QString &lower) {
    return lower.contains(QLatin1String("-2505")) ||
           lower.contains(QLatin1String("-2506")) ||
           raw.contains(QStringLiteral("口令已过期")) ||
           raw.contains(QStringLiteral("密码已过期")) ||
           lower.contains(QLatin1String("password has expired")) ||
           lower.contains(QLatin1String("must change password"));
}

bool isPgCompatExpiredErrorText(const QString &raw, const QString &lower) {
    return lower.contains(QLatin1String("password has expired")) ||
           lower.contains(QLatin1String("initial password")) ||
           lower.contains(QLatin1String("must be changed")) ||
           lower.contains(QLatin1String("must change password")) ||
           raw.contains(QStringLiteral("口令已过期")) ||
           raw.contains(QStringLiteral("密码已过期"));
}

bool resolveSqlServerWillUseJdbcThin(const ConnectionProfile &p) {
    bool useThin = sqlServerUsesJdbcThin(p);
#ifdef QUESAIL_HAS_JDBC
    if (!useThin && p.advanced.sqlServerDriverMode == SqlServerDriverMode::Automatic &&
        p.advanced.sqlServerOdbcDriver == SqlServerOdbcDriver::Automatic) {
        useThin = hasSqlServerNativeDriver()
            ? resolveMicrosoftOdbcDriver(SqlServerOdbcDriver::Automatic).isEmpty()
            : true;
    }
#endif
    return useThin;
}

} // namespace

bool validateExpiredPasswordInputs(const QString &oldPassword,
                                   const QString &newPassword,
                                   const QString &confirmPassword,
                                   QString *errorOut) {
    const auto failWith = [&](const QString &msg) {
        if (errorOut) *errorOut = msg;
        return false;
    };
    if (oldPassword.contains(QChar::Null) || newPassword.contains(QChar::Null))
        return failWith(trText(QStringLiteral("密码不能包含空字符。")));
    if (newPassword.isEmpty())
        return failWith(trText(QStringLiteral("新密码不能为空。")));
    if (newPassword != confirmPassword)
        return failWith(trText(QStringLiteral("两次输入的新密码不一致。")));
    if (!oldPassword.isEmpty() && newPassword == oldPassword)
        return failWith(trText(QStringLiteral("新密码不能与当前密码相同。")));
    return true;
}

ExpiredPasswordSupport detectExpiredPasswordSupport(const ConnectionProfile &profile,
                                                    const QString &errorMessage) {
    const QString raw = errorMessage.trimmed();
    if (raw.isEmpty())
        return {};
    const QString lower = raw.toLower();
    const DatabaseKind kind = profile.driver;

    bool matched = false;
    ExpiredPasswordStrategy strategy = ExpiredPasswordStrategy::Unsupported;
    QString reason;

    if (kind == DatabaseKind::Oracle) {
        matched = isOracleExpiredErrorText(lower);
        if (matched) {
            if (profile.oracle.externalAuthentication) {
                reason = trText(QStringLiteral("外部认证连接不支持在此修改密码。"));
            } else {
                strategy = ExpiredPasswordStrategy::Handshake;
            }
        }
    } else if (isMySqlProtocolEngine(kind)) {
        matched = isMySqlExpiredPasswordError(0, raw);
        if (matched)
            strategy = ExpiredPasswordStrategy::SandboxSql;
    } else if (kind == DatabaseKind::OceanBaseOracle) {
        matched = isOracleExpiredErrorText(lower) || isMySqlExpiredPasswordError(0, raw);
        if (matched)
            strategy = ExpiredPasswordStrategy::SandboxSql;
    } else if (kind == DatabaseKind::SQLServer) {
        matched = isSqlServerExpiredErrorText(lower);
        if (matched) {
            if (profile.advanced.sqlServerAuthMode != SqlServerAuthMode::SqlPassword) {
                reason = trText(QStringLiteral("当前认证模式不支持在线修改 SQL Server 密码。"));
            } else if (resolveSqlServerWillUseJdbcThin(profile)) {
                reason = trText(QStringLiteral("SQL Server 过期密码在线修改目前仅支持 ODBC 模式，请在连接高级设置中切换为 ODBC 驱动，或联系管理员重置密码。"));
            } else {
                strategy = ExpiredPasswordStrategy::Handshake;
            }
        }
    } else if (kind == DatabaseKind::Db2) {
        matched = isDb2ExpiredErrorText(lower);
        if (matched)
            strategy = ExpiredPasswordStrategy::Handshake;
    } else if (kind == DatabaseKind::SapHana) {
        matched = isSapHanaExpiredErrorText(lower);
        if (matched)
            strategy = ExpiredPasswordStrategy::SandboxSql;
    } else if (kind == DatabaseKind::Dameng) {
        matched = isDamengExpiredErrorText(raw, lower);
        if (matched)
            strategy = ExpiredPasswordStrategy::SandboxSql;
    } else if (isPgCompatSandboxPasswordEngine(kind)) {
        matched = isPgCompatExpiredErrorText(raw, lower);
        if (matched)
            strategy = ExpiredPasswordStrategy::SandboxSql;
    }

    if (!matched)
        return {};
    if (profile.http.enabled) {
        return {false, ExpiredPasswordStrategy::Unsupported,
                trText(QStringLiteral("HTTP 隧道模式暂不支持在线修改过期密码。"))};
    }
    if (strategy == ExpiredPasswordStrategy::Unsupported)
        return {false, ExpiredPasswordStrategy::Unsupported, reason};
    return {true, strategy, {}};
}

QString buildSandboxExpiredPasswordSql(DatabaseKind kind,
                                       const QString &userName,
                                       const QString &oldPassword,
                                       const QString &newPassword) {
    if (newPassword.isEmpty() || newPassword.contains(QChar::Null) || oldPassword.contains(QChar::Null))
        throw std::runtime_error(trText(QStringLiteral("新密码不能为空或包含空字符。")).toUtf8().constData());

    if (isMySqlProtocolEngine(kind))
        return mysqlChangeExpiredPasswordSql(newPassword);

    const QString user = userName.trimmed();
    if (user.isEmpty() || user.contains(QChar::Null))
        throw std::runtime_error(trText(QStringLiteral("用户名不能为空，无法生成改密语句。")).toUtf8().constData());

    if (kind == DatabaseKind::OceanBaseOracle) {
        if (newPassword.contains(QLatin1Char('"')))
            throw std::runtime_error(trText(QStringLiteral("新密码暂不支持包含双引号。")).toUtf8().constData());
        return QStringLiteral("ALTER USER %1 IDENTIFIED BY \"%2\"")
            .arg(quoteIdentifier(user, DatabaseKind::Oracle), newPassword);
    }
    if (kind == DatabaseKind::SapHana) {
        if (newPassword.contains(QLatin1Char('"')))
            throw std::runtime_error(trText(QStringLiteral("新密码暂不支持包含双引号。")).toUtf8().constData());
        return QStringLiteral("ALTER USER %1 PASSWORD \"%2\"")
            .arg(quoteIdentifier(user, DatabaseKind::SapHana), newPassword);
    }
    if (kind == DatabaseKind::Dameng) {
        if (newPassword.contains(QLatin1Char('"')) || oldPassword.contains(QLatin1Char('"')))
            throw std::runtime_error(trText(QStringLiteral("密码暂不支持包含双引号。")).toUtf8().constData());
        QString sql = QStringLiteral("ALTER USER %1 IDENTIFIED BY \"%2\"")
                          .arg(quoteIdentifier(user, DatabaseKind::Dameng), newPassword);
        if (!oldPassword.isEmpty())
            sql += QStringLiteral(" REPLACE \"%1\"").arg(oldPassword);
        return sql;
    }
    if (isPgCompatSandboxPasswordEngine(kind)) {
        QString escNew = newPassword;
        escNew.replace(QLatin1Char('\''), QStringLiteral("''"));
        QString sql = QStringLiteral("ALTER USER %1 IDENTIFIED BY '%2'")
                          .arg(quoteIdentifier(user, kind), escNew);
        if (!oldPassword.isEmpty()) {
            QString escOld = oldPassword;
            escOld.replace(QLatin1Char('\''), QStringLiteral("''"));
            sql += QStringLiteral(" REPLACE '%1'").arg(escOld);
        }
        return sql;
    }
    throw std::runtime_error(trText(QStringLiteral("当前数据库类型不支持通过受限会话修改过期密码。")).toUtf8().constData());
}

PasswordChangeResult changeExpiredDatabasePassword(const ConnectionProfile &profile,
                                                   const QString &oldPassword,
                                                   const QString &newPassword,
                                                   const Cancellation &cancel) {
    PasswordChangeResult out;
    if (cancel && cancel->load()) {
        out.cancelled = true;
        return out;
    }
    QString valErr;
    if (!validateExpiredPasswordInputs(oldPassword, newPassword, newPassword, &valErr)) {
        out.error = valErr;
        return out;
    }
    if (profile.http.enabled) {
        out.error = trText(QStringLiteral("HTTP 隧道模式暂不支持在线修改过期密码。"));
        return out;
    }

    try {
        ConnectionProfile p = resolveCredentials(profile);
        if (!oldPassword.isEmpty())
            p.password = oldPassword;
        p.advanced.initialSql.clear();
        p.readOnly = false;
        validateConnectionOptions(p);

        std::unique_ptr<SshTunnel> tunnel;
        if (p.ssh.enabled && p.driver != DatabaseKind::SQLite) {
            tunnel = openSshTunnel(p);
            p.transportHost = QStringLiteral("127.0.0.1");
            p.transportPort = tunnel->port();
        }
        if (cancel && cancel->load()) {
            out.cancelled = true;
            return out;
        }

        const DatabaseKind kind = p.driver;
        if (kind == DatabaseKind::Oracle) {
#ifdef QUESAIL_HAS_JDBC
            if (oracleUsesJdbcThin(p)) {
                auto db = connectOracleJdbcWithNewPassword(p, newPassword, true);
                db.reset();
                out.succeeded = true;
                return out;
            }
#endif
#ifdef QUESAIL_HAS_ORACLE
            changeOracleExpiredPasswordNative(p, p.password, newPassword);
            out.succeeded = true;
            return out;
#else
            throw std::runtime_error(trText(QStringLiteral("此构建未包含 Oracle 客户端驱动。")).toUtf8().constData());
#endif
        }
        if (isMySqlProtocolEngine(kind)) {
            changeMySqlExpiredPasswordDispatch(p, p.password, newPassword);
            out.succeeded = true;
            return out;
        }
        if (kind == DatabaseKind::OceanBaseOracle) {
#ifdef QUESAIL_HAS_OCEANBASE_ORACLE
            if (oceanBaseOracleClientAvailable()) {
                changeOceanBaseOracleExpiredPasswordNative(p, p.password, newPassword);
                out.succeeded = true;
                return out;
            }
#endif
#ifdef QUESAIL_HAS_JDBC
            auto db = connectOceanBaseOracleJdbc(p, true);
            const QString sql = buildSandboxExpiredPasswordSql(kind, p.user, p.password, newPassword);
            db->execute(sql, {}, cancel ? cancel : cancellation());
            out.succeeded = true;
            return out;
#else
            throw std::runtime_error(trText(QStringLiteral("此构建未包含 OceanBase Oracle 驱动。")).toUtf8().constData());
#endif
        }
        if (kind == DatabaseKind::SQLServer) {
            if (resolveSqlServerWillUseJdbcThin(p)) {
                throw std::runtime_error(
                    trText(QStringLiteral("SQL Server 过期密码在线修改目前仅支持 ODBC 模式，请在连接高级设置中切换为 ODBC 驱动，或联系管理员重置密码。")).toUtf8().constData());
            }
            changeSqlServerExpiredPasswordDispatch(p, p.password, newPassword);
            out.succeeded = true;
            return out;
        }
        if (kind == DatabaseKind::Db2) {
#ifdef QUESAIL_HAS_JDBC
            auto db = connectDb2JdbcWithNewPassword(p, newPassword, true);
            db.reset();
            out.succeeded = true;
            return out;
#else
            throw std::runtime_error(trText(QStringLiteral("此构建未包含 JDBC 组件。")).toUtf8().constData());
#endif
        }
        if (kind == DatabaseKind::SapHana || kind == DatabaseKind::Dameng ||
            isPgCompatSandboxPasswordEngine(kind)) {
            auto db = connectDatabase(p);
            const QString sql = buildSandboxExpiredPasswordSql(kind, p.user, p.password, newPassword);
            db->execute(sql, {}, cancel ? cancel : cancellation());
            out.succeeded = true;
            return out;
        }
        out.error = trText(QStringLiteral("当前数据库类型暂不支持在线修改过期密码。"));
    } catch (const std::exception &e) {
        out.cancelled = cancel && cancel->load();
        out.error = redactSecrets(QString::fromUtf8(e.what()), QStringList{oldPassword, newPassword});
    }
    return out;
}

} // namespace quesail
