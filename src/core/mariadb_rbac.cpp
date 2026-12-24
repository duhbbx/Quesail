// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mariadb_rbac.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mariadb_ops.hpp"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

QString quoteAccount(const QString &user, const QString &host) {
    return QStringLiteral("'%1'@'%2'")
        .arg(mariaDbEscapeStringLiteral(user.trimmed()),
             mariaDbEscapeStringLiteral(host.trimmed().isEmpty() ? QStringLiteral("%") : host.trimmed()));
}

QString quoteRoleOrLiteral(const QString &roleName) {
    const QString t = roleName.trimmed();
    if (t.isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("角色名不能为空")).toStdString());
    return QStringLiteral("'%1'").arg(mariaDbEscapeStringLiteral(t));
}

bool needsPasswordPlaceholder(const QString &plugin) {
    const QString p = plugin.trimmed().toLower();
    return p == QLatin1String("mysql_native_password") ||
           p == QLatin1String("ed25519") ||
           p == QLatin1String("caching_sha2_password") ||
           p == QLatin1String("sha256_password");
}

void appendBranchFromObj(const QJsonObject &obj, QVector<MariaDbAuthBranch> &out) {
    const QString plugin = obj.value(QStringLiteral("plugin")).toString().trimmed();
    if (plugin.isEmpty())
        return;
    MariaDbAuthBranch b;
    b.plugin = plugin;
    b.hasAuthString = !obj.value(QStringLiteral("authentication_string")).toString().isEmpty();
    const QString unixSocket = obj.value(QStringLiteral("authentication_string")).toString();
    if (plugin.compare(QStringLiteral("unix_socket"), Qt::CaseInsensitive) == 0 && !unixSocket.isEmpty())
        b.detail = QStringLiteral("socket_user=%1").arg(unixSocket);
    out.append(std::move(b));
}

} // namespace

MariaDbGlobalPrivInfo parseMariaDbGlobalPrivJson(const QString &user,
                                                 const QString &host,
                                                 const QString &privJson) {
    MariaDbGlobalPrivInfo info;
    info.user = user.trimmed();
    info.host = host.trimmed();

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(privJson.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return info;

    const QJsonObject root = doc.object();
    info.accountLocked = root.value(QStringLiteral("account_locked")).toBool(false);
    if (root.contains(QStringLiteral("password_lifetime")))
        info.passwordLifetimeDays = root.value(QStringLiteral("password_lifetime")).toInt(-1);
    if (root.contains(QStringLiteral("max_statement_time")))
        info.maxStatementTimeSec = root.value(QStringLiteral("max_statement_time")).toDouble(0.0);

    appendBranchFromObj(root, info.authBranches);
    if (root.contains(QStringLiteral("auth_or")) && root.value(QStringLiteral("auth_or")).isArray()) {
        const QJsonArray arr = root.value(QStringLiteral("auth_or")).toArray();
        for (const QJsonValue &v : arr) {
            if (v.isObject())
                appendBranchFromObj(v.toObject(), info.authBranches);
        }
    }
    return info;
}

QString buildMariaDbRoleCreateSql(const QString &roleName, const QString &adminSpec) {
    QString sql = QStringLiteral("CREATE ROLE IF NOT EXISTS %1").arg(quoteRoleOrLiteral(roleName));
    if (!adminSpec.trimmed().isEmpty())
        sql += QStringLiteral(" WITH ADMIN %1").arg(adminSpec.trimmed());
    sql += QLatin1Char(';');
    return sql;
}

QString buildMariaDbDropRoleSql(const QString &roleName) {
    return QStringLiteral("DROP ROLE IF EXISTS %1;").arg(quoteRoleOrLiteral(roleName));
}

QString buildMariaDbGrantRoleSql(const QString &roleName,
                                 const QString &granteeUser,
                                 const QString &granteeHost,
                                 bool withAdminOption,
                                 bool revoke) {
    if (granteeUser.trimmed().isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("用户名不能为空")).toStdString());
    const QString role = quoteRoleOrLiteral(roleName);
    const QString acct = quoteAccount(granteeUser, granteeHost);
    if (revoke)
        return QStringLiteral("REVOKE %1 FROM %2;").arg(role, acct);
    QString sql = QStringLiteral("GRANT %1 TO %2").arg(role, acct);
    if (withAdminOption)
        sql += QStringLiteral(" WITH ADMIN OPTION");
    sql += QLatin1Char(';');
    return sql;
}

QString buildMariaDbSetDefaultRoleSql(const QString &roleNameOrNone,
                                      const QString &user,
                                      const QString &host) {
    if (user.trimmed().isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("用户名不能为空")).toStdString());
    const QString r = roleNameOrNone.trimmed();
    const QString roleClause = (r.isEmpty() || r.compare(QStringLiteral("NONE"), Qt::CaseInsensitive) == 0)
                                   ? QStringLiteral("NONE")
                                   : quoteRoleOrLiteral(r);
    return QStringLiteral("SET DEFAULT ROLE %1 FOR %2;").arg(roleClause, quoteAccount(user, host));
}

QString buildMariaDbCompositeAuthUserSql(const QString &user,
                                         const QString &host,
                                         const QStringList &plugins,
                                         double maxStatementTimeSec,
                                         bool accountLocked) {
    if (user.trimmed().isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("用户名不能为空")).toStdString());
    QStringList branches;
    for (const QString &raw : plugins) {
        const QString p = raw.trimmed();
        if (p.isEmpty())
            continue;
        if (needsPasswordPlaceholder(p))
            branches << QStringLiteral("%1 USING '***'").arg(p);
        else
            branches << p;
    }
    if (branches.isEmpty())
        branches << QStringLiteral("unix_socket");

    QString sql = QStringLiteral("CREATE USER IF NOT EXISTS %1 IDENTIFIED VIA %2")
                      .arg(quoteAccount(user, host), branches.join(QStringLiteral(" OR ")));
    QStringList withOpts;
    if (maxStatementTimeSec > 0.0)
        withOpts << QStringLiteral("MAX_STATEMENT_TIME %1").arg(QString::number(maxStatementTimeSec, 'f', 1));
    if (!withOpts.isEmpty())
        sql += QStringLiteral(" WITH %1").arg(withOpts.join(QLatin1Char(' ')));
    if (accountLocked)
        sql += QStringLiteral(" ACCOUNT LOCK");
    sql += QLatin1Char(';');
    return sql;
}

QVector<MariaDbRoleInfo> inspectMariaDbRoles(const ConnectionProfile &profile,
                                             const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    QHash<QString, MariaDbRoleInfo> byName;

    const QueryResult rUsers = db->execute(
        QStringLiteral("SELECT User FROM mysql.user WHERE is_role = 'Y' ORDER BY User"),
        QueryLimits{500, 2 * 1024 * 1024, 65536},
        cancel);
    if (rUsers.error.isEmpty()) {
        for (const auto &row : rUsers.rows) {
            const QString name = row.at(0).toString().trimmed();
            if (!name.isEmpty()) {
                MariaDbRoleInfo info;
                info.roleName = name;
                byName.insert(name, std::move(info));
            }
        }
    }

    const QueryResult rMap = db->execute(
        QStringLiteral("SELECT Role, User, Host, Admin_option FROM mysql.roles_mapping ORDER BY Role, User, Host"),
        QueryLimits{1000, 2 * 1024 * 1024, 65536},
        cancel);
    if (rMap.error.isEmpty()) {
        for (const auto &row : rMap.rows) {
            if (row.size() < 4)
                continue;
            const QString role = row.at(0).toString().trimmed();
            const QString member = QStringLiteral("'%1'@'%2'").arg(row.at(1).toString(), row.at(2).toString());
            const bool isAdmin = (row.at(3).toString().compare(QStringLiteral("Y"), Qt::CaseInsensitive) == 0);
            if (!byName.contains(role)) {
                MariaDbRoleInfo info;
                info.roleName = role;
                byName.insert(role, std::move(info));
            }
            if (isAdmin)
                byName[role].adminGrantees << member;
            else
                byName[role].memberGrantees << member;
        }
    } else if (byName.isEmpty()) {
        const QueryResult appRoles = db->execute(
            QStringLiteral("SELECT ROLE_NAME FROM information_schema.APPLICABLE_ROLES ORDER BY ROLE_NAME"),
            QueryLimits{500, 2 * 1024 * 1024, 65536},
            cancel);
        if (appRoles.error.isEmpty()) {
            for (const auto &row : appRoles.rows) {
                const QString role = row.at(0).toString().trimmed();
                if (!role.isEmpty() && !byName.contains(role)) {
                    MariaDbRoleInfo info;
                    info.roleName = role;
                    byName.insert(role, std::move(info));
                }
            }
        }
    }

    QStringList names = byName.keys();
    names.sort();
    QVector<MariaDbRoleInfo> out;
    out.reserve(int(names.size()));
    for (const QString &name : names) {
        MariaDbRoleInfo info = byName.value(name);
        const QueryResult grantsRes = db->execute(
            QStringLiteral("SHOW GRANTS FOR %1").arg(quoteRoleOrLiteral(name)),
            QueryLimits{200, 1024 * 1024, 65536},
            cancel);
        if (grantsRes.error.isEmpty()) {
            for (const auto &row : grantsRes.rows) {
                if (!row.isEmpty())
                    info.grants << row.at(0).toString();
            }
        }
        out.append(std::move(info));
    }
    return out;
}

QVector<MariaDbGlobalPrivInfo> inspectMariaDbGlobalPrivAccounts(const ConnectionProfile &profile,
                                                                const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    const QueryResult res = db->execute(
        QStringLiteral("SELECT User, Host, Priv FROM mysql.global_priv ORDER BY User, Host"),
        QueryLimits{1000, 4 * 1024 * 1024, 262144},
        cancel);
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    QVector<MariaDbGlobalPrivInfo> out;
    out.reserve(int(res.rows.size()));
    for (const auto &row : res.rows) {
        if (row.size() < 3)
            continue;
        out.append(parseMariaDbGlobalPrivJson(row.at(0).toString(),
                                              row.at(1).toString(),
                                              row.at(2).toString()));
    }
    return out;
}

} // namespace quesail
