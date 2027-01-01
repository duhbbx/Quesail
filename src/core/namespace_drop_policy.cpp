// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/namespace_design.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <stdexcept>

namespace quesail {
namespace {

void requirePolicy(bool condition, const QString& message) {
    if (!condition) throw std::runtime_error(message.toStdString());
}

void checkCurrentSessionUser(const ConnectionProfile& profile, NamespaceDropTargetInfo& info) {
    const QString sessionUser = profile.user.trimmed();
    if (sessionUser.isEmpty() || info.ownerUser.isEmpty()) return;
    const bool caseInsensitive = profile.driver == DatabaseKind::Dameng ||
                                 profile.driver == DatabaseKind::Oracle ||
                                 profile.driver == DatabaseKind::SapHana;
    const bool matched = caseInsensitive
        ? info.ownerUser.compare(sessionUser, Qt::CaseInsensitive) == 0
        : info.ownerUser == sessionUser;
    if (matched) {
        info.isCurrentSessionUser = true;
        info.blocker = quesail::trText(
            QStringLiteral("不能删除当前连接正在使用的数据库用户「%1」及其默认 Schema，请切换其他管理员账号后操作。"))
            .arg(info.ownerUser);
    }
}

} // namespace

bool supportsUserBoundDefaultSchema(DatabaseKind kind) {
    return kind == DatabaseKind::Dameng ||
           usesGaussCatalog(kind) ||
           kind == DatabaseKind::SapHana ||
           kind == DatabaseKind::Oracle;
}

QString dropBoundUserSql(const ConnectionProfile& profile, const QString& username, bool cascade) {
    requirePolicy(!profile.readOnly, quesail::trText(QStringLiteral("只读连接不能删除数据库用户或默认 Schema。")));
    const auto k = profile.driver;
    requirePolicy(supportsUserBoundDefaultSchema(k),
                  quesail::trText(QStringLiteral("此数据库不支持通过 DROP USER 删除绑定 Schema。")));
    requirePolicy(!username.trimmed().isEmpty() && !username.contains(QChar(0)),
                  quesail::trText(QStringLiteral("请填写有效的数据库用户名。")));
    requirePolicy(!protectedSchema(k, username),
                  quesail::trText(QStringLiteral("系统内置用户与默认 Schema 不能通过此入口删除。")));
    CatalogNode schemaNode;
    schemaNode.kind = QStringLiteral("schema");
    schemaNode.schema = schemaNode.name = username;
    requirePolicy(!isSystemCatalogNode(k, schemaNode),
                  quesail::trText(QStringLiteral("系统内置用户与默认 Schema 不能通过此入口删除。")));
    const QString quoted = quoteIdentifier(username, k);
    if (k == DatabaseKind::Dameng || k == DatabaseKind::SapHana)
        return QStringLiteral("DROP USER %1 %2;").arg(quoted, cascade ? QStringLiteral("CASCADE") : QStringLiteral("RESTRICT"));
    return cascade
        ? QStringLiteral("DROP USER %1 CASCADE;").arg(quoted)
        : QStringLiteral("DROP USER %1;").arg(quoted);
}

NamespaceDropTargetInfo inspectNamespaceDropTarget(Database& db,
                                                   const ConnectionProfile& profile,
                                                   NamespaceKind kind,
                                                   const QString& name,
                                                   const Cancellation& cancel) {
    NamespaceDropTargetInfo info;
    if (kind != NamespaceKind::Schema || !supportsUserBoundDefaultSchema(profile.driver)) {
        info.checked = true;
        return info;
    }
    if (cancel->load()) {
        info.error = quesail::trText(QStringLiteral("操作已停止。"));
        return info;
    }
    try {
        if (profile.driver == DatabaseKind::Oracle) {
            info.checked = true;
            info.isUserBoundDefaultSchema = true;
            info.ownerUser = name;
            checkCurrentSessionUser(profile, info);
            return info;
        }
        QueryResult res;
        if (profile.driver == DatabaseKind::Dameng) {
            res = db.executeBound(
                QStringLiteral("SELECT s.NAME, u.USERNAME FROM SYS.VSYSOBJECTS s "
                               "LEFT JOIN SYS.ALL_USERS u ON u.USER_ID = s.PID "
                               "WHERE s.TYPE$ = 'SCH' AND s.NAME = ?"),
                {name}, {2, 8192, 512}, cancel);
        } else if (usesGaussCatalog(profile.driver)) {
            const QString placeholder = usesPostgresJdbcBindings(profile.driver)
                ? QStringLiteral("?")
                : QStringLiteral("$1");
            res = db.executeBound(
                QStringLiteral("SELECT n.nspname, r.rolname FROM pg_catalog.pg_namespace n "
                               "JOIN pg_catalog.pg_roles r ON r.oid = n.nspowner "
                               "WHERE n.nspname = %1").arg(placeholder),
                {name}, {2, 8192, 512}, cancel);
        } else if (profile.driver == DatabaseKind::SapHana) {
            res = db.executeBound(
                QStringLiteral("SELECT s.SCHEMA_NAME, u.USER_NAME FROM SYS.SCHEMAS s "
                               "JOIN SYS.USERS u ON u.USER_NAME = s.SCHEMA_OWNER "
                               "WHERE s.SCHEMA_NAME = ?"),
                {name}, {2, 8192, 512}, cancel);
        }
        if (res.cancelled || cancel->load()) {
            info.error = quesail::trText(QStringLiteral("操作已停止。"));
            return info;
        }
        if (!res.error.isEmpty()) {
            info.error = res.error;
            return info;
        }
        if (res.truncated || res.cellTruncated) {
            info.error = quesail::trText(QStringLiteral("无法完整读取 Schema 所属用户信息。"));
            return info;
        }
        info.checked = true;
        if (!res.rows.isEmpty()) {
            const QString schemaName = res.rows.front().value(0).toString();
            const QString ownerName = res.rows.front().value(1).toString();
            if (!ownerName.isEmpty() && schemaName == ownerName) {
                info.isUserBoundDefaultSchema = true;
                info.ownerUser = ownerName;
                checkCurrentSessionUser(profile, info);
            }
        }
    } catch (const std::exception& e) {
        info.error = QString::fromUtf8(e.what());
    }
    return info;
}

NamespaceDropTargetInfo inspectNamespaceDropTarget(const ConnectionProfile& profile,
                                                   NamespaceKind kind,
                                                   const QString& name,
                                                   const Cancellation& cancel) {
    NamespaceDropTargetInfo info;
    if (kind != NamespaceKind::Schema || !supportsUserBoundDefaultSchema(profile.driver)) {
        info.checked = true;
        return info;
    }
    try {
        auto admin = profile;
        admin.advanced.initialSql.clear();
        auto db = connectDatabase(admin);
        return inspectNamespaceDropTarget(*db, profile, kind, name, cancel);
    } catch (const std::exception& e) {
        info.error = QString::fromUtf8(e.what());
        return info;
    }
}

} // namespace quesail
