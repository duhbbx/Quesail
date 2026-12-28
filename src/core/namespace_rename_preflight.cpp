// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "namespace_rename_internal.hpp"

#include "quesail/i18n.hpp"

#include <QFileInfo>

namespace quesail {

NamespaceRenamePreflight inspectNamespaceRenamePreflight(
    const NamespaceRenameRequest &request,
    const Cancellation &cancel) {
    NamespaceRenamePreflight pre;
    const DatabaseKind kind = request.profile.driver;
    const QString oldName = request.oldName.trimmed();
    const QString newName = request.newName.trimmed();

    if (request.profile.readOnly) {
        pre.blocked = true;
        pre.isReadOnly = true;
        pre.blockers.push_back(trText("只读连接不允许执行重命名操作。"));
        return pre;
    }

    const auto strategies = supportedNamespaceRenameStrategies(kind, request.kind);
    if (strategies.isEmpty()) {
        pre.blocked = true;
        pre.blockers.push_back(trText("当前数据库类型不支持该命名空间的重命名。"));
        return pre;
    }

    const NamespaceRenameStrategy strategy =
        strategies.contains(request.strategy) ? request.strategy : strategies.front();

    if (isProtectedNamespaceForRename(kind, request.kind, oldName)) {
        pre.blocked = true;
        pre.isProtected = true;
        pre.blockers.push_back(trText("系统内置或受保护命名空间（%1）不允许重命名。").arg(oldName));
        return pre;
    }

    const QString validation = ns_rename_internal::validateTargetNamespaceName(kind, request.kind, oldName, newName);
    if (!validation.isEmpty()) {
        pre.blocked = true;
        pre.blockers.push_back(validation);
        return pre;
    }

    if (strategy == NamespaceRenameStrategy::LocalFileRename) {
        if (!QFileInfo(oldName).isFile()) {
            pre.blocked = true;
            pre.blockers.push_back(trText("源数据库文件不存在：%1").arg(oldName));
            return pre;
        }
        if (QFileInfo::exists(newName)) {
            pre.blocked = true;
            pre.targetExists = true;
            pre.blockers.push_back(trText("目标文件已存在：%1").arg(newName));
            return pre;
        }
        pre.canProceed = true;
        pre.previewSqls.push_back(trText("-- 文件移动：%1 → %2").arg(oldName, newName));
        return pre;
    }

    if (strategy == NamespaceRenameStrategy::NativeDdl) {
        const auto nativePreview = buildNativeNamespaceRenameSql(
            kind, request.kind, oldName, newName, request.terminateSessions);
        if (!nativePreview.supported) {
            pre.blocked = true;
            pre.blockers.push_back(nativePreview.error);
            return pre;
        }
        pre.previewSqls = nativePreview.statements;
        if (!nativePreview.warning.isEmpty())
            pre.warnings.push_back(nativePreview.warning);
    }

    if (strategy == NamespaceRenameStrategy::CloneVerifyDrop) {
        pre.warnings.push_back(trText("克隆校验期间请尽量暂停业务写入，以保证新旧数据一致。"));
    }

    try {
        auto adminDb = connectDatabase(ns_rename_internal::adminProfileForNamespace(request.profile, request.kind, oldName));
        const auto lim = ns_rename_internal::renameMetaLimits();
        if (cancel && cancel->load()) {
            pre.error = trText("预检已取消。");
            return pre;
        }

        if (ns_rename_internal::isPgFamily(kind) && request.kind == NamespaceKind::Database) {
            const auto sessRes = adminDb->execute(
                QStringLiteral("SELECT COUNT(*) FROM pg_stat_activity WHERE datname = %1 AND pid <> pg_backend_pid()")
                    .arg(ns_rename_internal::escapeLiteral(oldName)), lim, cancel);
            if (sessRes.error.isEmpty() && !sessRes.rows.isEmpty())
                pre.activeSessions = sessRes.rows.front().value(0).toInt();
            const auto existsRes = adminDb->execute(
                QStringLiteral("SELECT 1 FROM pg_database WHERE datname = %1")
                    .arg(ns_rename_internal::escapeLiteral(newName)), lim, cancel);
            if (existsRes.error.isEmpty() && !existsRes.rows.isEmpty()) {
                pre.targetExists = true;
                pre.blocked = true;
                pre.blockers.push_back(trText("目标数据库已存在：%1").arg(newName));
            }
            if (pre.activeSessions > 0 && !request.terminateSessions) {
                pre.warnings.push_back(trText("检测到 %1 个活跃会话，建议勾选强制断开会话。").arg(pre.activeSessions));
            }
            const auto cfgRes = adminDb->execute(
                QStringLiteral("SELECT COUNT(*) FROM pg_db_role_setting s "
                               "JOIN pg_database d ON s.setdatabase = d.oid "
                               "WHERE d.datname = %1").arg(ns_rename_internal::escapeLiteral(oldName)),
                lim, cancel);
            if (cfgRes.error.isEmpty() && !cfgRes.rows.isEmpty() && cfgRes.rows.front().value(0).toInt() > 0) {
                pre.warnings.push_back(trText("检测到 %1 条数据库级参数配置（如 search_path），重命名后请检查角色/连接默认设置。")
                                           .arg(cfgRes.rows.front().value(0).toInt()));
                pre.postRenameHints.push_back(
                    trText("-- 检查并更新库级参数：\nALTER DATABASE %1 SET search_path TO public;")
                        .arg(ns_rename_internal::quoteIdent(newName, kind)));
            }
        } else if (ns_rename_internal::isPgFamily(kind) && request.kind == NamespaceKind::Schema) {
            const auto procRes = adminDb->execute(
                QStringLiteral("SELECT p.proname, pg_get_functiondef(p.oid) FROM pg_proc p "
                               "JOIN pg_namespace n ON p.pronamespace = n.oid "
                               "WHERE n.nspname = %1 AND p.prokind IN ('f','p') LIMIT 30")
                    .arg(ns_rename_internal::escapeLiteral(oldName)), lim, cancel);
            if (procRes.error.isEmpty()) {
                for (const auto &row : procRes.rows) {
                    const QString pName = row.value(0).toString();
                    const QString before = row.value(1).toString();
                    int hits = 0;
                    const QString after = rewriteNamespaceQualifierInSql(before, kind, oldName, newName, &hits);
                    if (hits > 0) {
                        NamespaceQualifierRewrite rw;
                        rw.objectKind = QStringLiteral("FUNCTION");
                        rw.objectName = pName;
                        rw.replacements = hits;
                        rw.beforeSql = before;
                        rw.afterSql = after;
                        pre.rewrites.push_back(rw);
                    }
                }
                if (!pre.rewrites.isEmpty()) {
                    pre.warnings.push_back(
                        trText("检测到 %1 个函数/过程体包含硬编码旧 Schema 引用，PG 原生 ALTER SCHEMA 不会自动重写，请审阅重写预览。")
                            .arg(pre.rewrites.size()));
                    pre.postRenameHints.push_back(
                        trText("-- 提示：PG 原生 ALTER SCHEMA 不会自动修改 PL/pgSQL 函数体，请在执行后按「引用重写预览」补刷。"));
                }
            }
        } else if (kind == DatabaseKind::ClickHouse && request.kind == NamespaceKind::Database) {
            const auto engRes = adminDb->execute(
                QStringLiteral("SELECT engine FROM system.databases WHERE name = %1")
                    .arg(ns_rename_internal::escapeLiteral(oldName)), lim, cancel);
            if (engRes.error.isEmpty() && !engRes.rows.isEmpty()) {
                const QString engine = engRes.rows.front().value(0).toString().trimmed();
                if (!engine.isEmpty() && engine.compare(QLatin1String("Atomic"), Qt::CaseInsensitive) != 0) {
                    pre.blocked = true;
                    pre.blockers.push_back(
                        trText("ClickHouse 非 Atomic 引擎不支持原生 RENAME DATABASE（当前引擎：%1）。").arg(engine));
                }
            }
            const auto existsRes = adminDb->execute(
                QStringLiteral("SELECT 1 FROM system.databases WHERE name = %1")
                    .arg(ns_rename_internal::escapeLiteral(newName)), lim, cancel);
            if (existsRes.error.isEmpty() && !existsRes.rows.isEmpty()) {
                pre.targetExists = true;
                pre.blocked = true;
                pre.blockers.push_back(trText("目标数据库已存在：%1").arg(newName));
            }
        } else if (isAnalyticalMySql(kind) && request.kind == NamespaceKind::Database) {
            const auto dbRes = adminDb->execute(QStringLiteral("SHOW DATABASES"), lim, cancel);
            if (dbRes.error.isEmpty()) {
                for (const auto &row : dbRes.rows) {
                    if (row.value(0).toString().compare(newName, Qt::CaseInsensitive) == 0) {
                        pre.targetExists = true;
                        pre.blocked = true;
                        pre.blockers.push_back(trText("目标数据库已存在：%1").arg(newName));
                        break;
                    }
                }
            }
        } else if (kind == DatabaseKind::Snowflake || isH2Family(kind) ||
                   kind == DatabaseKind::HsqlDb || isTrinoFamily(kind)) {
            const QString query = (request.kind == NamespaceKind::Database)
                ? QStringLiteral("SELECT 1 FROM information_schema.DATABASES WHERE DATABASE_NAME = %1")
                      .arg(ns_rename_internal::escapeLiteral(newName.toUpper()))
                : QStringLiteral("SELECT 1 FROM information_schema.SCHEMATA WHERE UPPER(SCHEMA_NAME) = %1")
                      .arg(ns_rename_internal::escapeLiteral(newName.toUpper()));
            const auto existsRes = adminDb->execute(query, lim, cancel);
            if (existsRes.error.isEmpty() && !existsRes.rows.isEmpty()) {
                pre.targetExists = true;
                pre.blocked = true;
                pre.blockers.push_back(request.kind == NamespaceKind::Schema
                                           ? trText("目标 Schema 已存在：%1").arg(newName)
                                           : trText("目标数据库已存在：%1").arg(newName));
            }
        } else if (kind == DatabaseKind::Dameng && request.kind == NamespaceKind::Schema) {
            const auto ownerRes = adminDb->execute(
                QStringLiteral("SELECT USERNAME FROM SYS.ALL_USERS WHERE USERNAME = %1")
                    .arg(ns_rename_internal::escapeLiteral(oldName)), lim, cancel);
            if (ownerRes.error.isEmpty() && !ownerRes.rows.isEmpty()) {
                pre.isDefaultUserSchema = true;
                pre.warnings.push_back(trText("该 Schema 与达梦用户同名，克隆后请勿勾选自动删除原 Schema。"));
            }
        } else if (isMySqlFamily(kind) && request.kind == NamespaceKind::Database) {
            const QString oldEsc = ns_rename_internal::escapeLiteral(oldName);
            const QString newEsc = ns_rename_internal::escapeLiteral(newName);
            const auto existsRes = adminDb->execute(
                QStringLiteral("SELECT SCHEMA_NAME FROM information_schema.SCHEMATA WHERE SCHEMA_NAME = %1").arg(newEsc),
                lim, cancel);
            if (existsRes.error.isEmpty() && !existsRes.rows.isEmpty()) {
                pre.targetExists = true;
                pre.blocked = true;
                pre.blockers.push_back(trText("目标数据库已存在：%1").arg(newName));
            }
            const auto lctnRes = adminDb->execute(
                QStringLiteral("SHOW VARIABLES LIKE 'lower_case_table_names'"), lim, cancel);
            if (lctnRes.error.isEmpty() && !lctnRes.rows.isEmpty() && lctnRes.rows.front().size() >= 2) {
                const int lctn = lctnRes.rows.front().value(1).toInt();
                if (lctn != 0 && newName != newName.toLower()) {
                    pre.warnings.push_back(
                        trText("当前 MySQL lower_case_table_names=%1，目标库名可能会被自动转为小写。").arg(lctn));
                }
            }
            const auto tblRes = adminDb->execute(
                QStringLiteral("SELECT TABLE_TYPE, COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = %1 GROUP BY TABLE_TYPE").arg(oldEsc),
                lim, cancel);
            if (tblRes.error.isEmpty()) {
                for (const auto &row : tblRes.rows) {
                    const QString type = row.value(0).toString().toUpper();
                    const int cnt = row.value(1).toInt();
                    if (type.contains(QLatin1String("VIEW")))
                        pre.viewCount += cnt;
                    else
                        pre.tableCount += cnt;
                }
            }
            const auto routRes = adminDb->execute(
                QStringLiteral("SELECT COUNT(*) FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = %1").arg(oldEsc),
                lim, cancel);
            if (routRes.error.isEmpty() && !routRes.rows.isEmpty())
                pre.routineCount = routRes.rows.front().value(0).toInt();
            const auto trgRes = adminDb->execute(
                QStringLiteral("SELECT COUNT(*) FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = %1").arg(oldEsc),
                lim, cancel);
            if (trgRes.error.isEmpty() && !trgRes.rows.isEmpty())
                pre.triggerCount = trgRes.rows.front().value(0).toInt();
            const auto evtRes = adminDb->execute(
                QStringLiteral("SELECT COUNT(*) FROM information_schema.EVENTS WHERE EVENT_SCHEMA = %1").arg(oldEsc),
                lim, cancel);
            if (evtRes.error.isEmpty() && !evtRes.rows.isEmpty())
                pre.eventCount = evtRes.rows.front().value(0).toInt();
            const auto fkRes = adminDb->execute(
                QStringLiteral("SELECT COUNT(*) FROM information_schema.REFERENTIAL_CONSTRAINTS "
                               "WHERE (CONSTRAINT_SCHEMA = %1 AND UNIQUE_CONSTRAINT_SCHEMA <> %1) "
                               "OR (UNIQUE_CONSTRAINT_SCHEMA = %1 AND CONSTRAINT_SCHEMA <> %1)").arg(oldEsc),
                lim, cancel);
            if (fkRes.error.isEmpty() && !fkRes.rows.isEmpty()) {
                pre.crossDbFkCount = fkRes.rows.front().value(0).toInt();
                if (pre.crossDbFkCount > 0) {
                    pre.warnings.push_back(trText("检测到 %1 条跨库外键约束，RENAME TABLE 后请核验相关引用。")
                                               .arg(pre.crossDbFkCount));
                    pre.crossDbFkRepairSqls = ns_rename_internal::collectMysqlCrossDbFkRepairSqls(
                        *adminDb, oldName, newName, kind, cancel);
                }
            }

            if (request.migrateGrants) {
                pre.grantSqls = ns_rename_internal::collectMysqlDatabaseGrants(*adminDb, oldName, newName, cancel);
                for (const QString &g : pre.grantSqls) {
                    const QString rev = buildMysqlRevokeFromGrant(g);
                    if (!rev.isEmpty())
                        pre.revokeSqls.push_back(rev);
                }
            }

            if (strategy == NamespaceRenameStrategy::MysqlFastMove) {
                pre.previewSqls.push_back(
                    QStringLiteral("CREATE DATABASE %1;").arg(ns_rename_internal::quoteIdent(newName, kind)));
                pre.previewSqls.push_back(
                    trText("-- 原子转移 %1 张表：RENAME TABLE %2.* TO %3.*;")
                        .arg(pre.tableCount)
                        .arg(ns_rename_internal::quoteIdent(oldName, kind),
                             ns_rename_internal::quoteIdent(newName, kind)));
                if (request.dropOldAfterVerify) {
                    pre.previewSqls.push_back(
                        QStringLiteral("DROP DATABASE %1;").arg(ns_rename_internal::quoteIdent(oldName, kind)));
                }
            }

            if (request.rewriteReferences && pre.viewCount > 0) {
                const auto vList = adminDb->execute(
                    QStringLiteral("SELECT TABLE_NAME FROM information_schema.VIEWS WHERE TABLE_SCHEMA = %1 LIMIT 20").arg(oldEsc),
                    lim, cancel);
                if (vList.error.isEmpty()) {
                    for (const auto &row : vList.rows) {
                        const QString vName = row.value(0).toString();
                        const auto ddlRes = adminDb->execute(
                            QStringLiteral("SHOW CREATE VIEW %1.%2")
                                .arg(ns_rename_internal::quoteIdent(oldName, kind),
                                     ns_rename_internal::quoteIdent(vName, kind)), lim, cancel);
                        if (ddlRes.error.isEmpty() && !ddlRes.rows.isEmpty()) {
                            const QString before = ddlRes.rows.front().value(1).toString();
                            int hits = 0;
                            const QString after = rewriteNamespaceQualifierInSql(before, kind, oldName, newName, &hits);
                            if (hits > 0) {
                                NamespaceQualifierRewrite rw;
                                rw.objectKind = QStringLiteral("VIEW");
                                rw.objectName = vName;
                                rw.replacements = hits;
                                rw.beforeSql = before;
                                rw.afterSql = after;
                                pre.rewrites.push_back(rw);
                            }
                        }
                    }
                }
            }
        } else if (kind == DatabaseKind::SQLServer && request.kind == NamespaceKind::Schema) {
            const QString oldEsc = ns_rename_internal::escapeLiteral(oldName);
            const auto existsRes = adminDb->execute(
                QStringLiteral("SELECT 1 FROM sys.schemas WHERE name = %1")
                    .arg(ns_rename_internal::escapeLiteral(newName)), lim, cancel);
            if (existsRes.error.isEmpty() && !existsRes.rows.isEmpty()) {
                pre.targetExists = true;
                pre.blocked = true;
                pre.blockers.push_back(trText("目标 Schema 已存在：%1").arg(newName));
            }
            const auto cntRes = adminDb->execute(
                QStringLiteral("SELECT COUNT(*) FROM sys.objects o JOIN sys.schemas s ON o.schema_id = s.schema_id "
                               "WHERE s.name = %1 AND o.type IN ('U','V','P','FN','IF','TF')").arg(oldEsc),
                lim, cancel);
            if (cntRes.error.isEmpty() && !cntRes.rows.isEmpty())
                pre.tableCount = cntRes.rows.front().value(0).toInt();

            const auto sbRes = adminDb->execute(
                QStringLiteral("SELECT o.name, m.definition FROM sys.sql_modules m "
                               "JOIN sys.objects o ON m.object_id = o.object_id "
                               "JOIN sys.schemas s ON o.schema_id = s.schema_id "
                               "WHERE s.name = %1 AND OBJECTPROPERTY(m.object_id, 'IsSchemaBound') = 1 "
                               "ORDER BY o.name").arg(oldEsc), lim, cancel);
            if (sbRes.error.isEmpty() && !sbRes.rows.isEmpty()) {
                QStringList scriptParts;
                scriptParts.push_back(trText("-- SCHEMABINDING 三阶段迁移参考脚本（去绑定 → 转移 → 恢复绑定）"));
                for (int i = 0; i < int(sbRes.rows.size()); ++i) {
                    const QString objName = sbRes.rows[i].value(0).toString();
                    pre.schemaBoundObjects.push_back(objName);
                    if (i < 10) {
                        const QString def = sbRes.rows[i].value(1).toString();
                        scriptParts.push_back(QStringLiteral("-- [%1] ALTER SCHEMA %2 TRANSFER %3.%4;")
                                                  .arg(objName,
                                                       ns_rename_internal::quoteIdent(newName, kind),
                                                       ns_rename_internal::quoteIdent(oldName, kind),
                                                       ns_rename_internal::quoteIdent(objName, kind)));
                        scriptParts.push_back(rewriteNamespaceQualifierInSql(def, kind, oldName, newName));
                    }
                }
                pre.postRenameHints.push_back(scriptParts.join(QStringLiteral("\n")));
                pre.warnings.push_back(
                    trText("检测到 %1 个 WITH SCHEMABINDING 对象（%2），ALTER SCHEMA TRANSFER 无法直接转移，建议改用克隆校验或先解除绑定。")
                        .arg(pre.schemaBoundObjects.size())
                        .arg(pre.schemaBoundObjects.mid(0, 5).join(QStringLiteral(", "))));
            }

            pre.previewSqls.push_back(
                QStringLiteral("CREATE SCHEMA %1;").arg(ns_rename_internal::quoteIdent(newName, kind)));
            pre.previewSqls.push_back(
                trText("-- 转移 %1 个对象：ALTER SCHEMA %2 TRANSFER %3.<object>;")
                    .arg(pre.tableCount)
                    .arg(ns_rename_internal::quoteIdent(newName, kind),
                         ns_rename_internal::quoteIdent(oldName, kind)));
        } else if (kind == DatabaseKind::SQLServer && request.kind == NamespaceKind::Database) {
            const auto existsRes = adminDb->execute(
                QStringLiteral("SELECT 1 FROM sys.databases WHERE name = %1")
                    .arg(ns_rename_internal::escapeLiteral(newName)), lim, cancel);
            if (existsRes.error.isEmpty() && !existsRes.rows.isEmpty()) {
                pre.targetExists = true;
                pre.blocked = true;
                pre.blockers.push_back(trText("目标数据库已存在：%1").arg(newName));
            }
            const auto sessRes = adminDb->execute(
                QStringLiteral("SELECT COUNT(*) FROM sys.dm_exec_sessions WHERE database_id = DB_ID(%1) AND session_id <> @@SPID")
                    .arg(ns_rename_internal::escapeLiteral(oldName)), lim, cancel);
            if (sessRes.error.isEmpty() && !sessRes.rows.isEmpty())
                pre.activeSessions = sessRes.rows.front().value(0).toInt();

            const auto filesRes = adminDb->execute(
                QStringLiteral("SELECT name, type_desc FROM sys.master_files WHERE database_id = DB_ID(%1)")
                    .arg(ns_rename_internal::escapeLiteral(oldName)), lim, cancel);
            if (filesRes.error.isEmpty() && !filesRes.rows.isEmpty()) {
                QStringList fileHints;
                fileHints.push_back(trText("-- 可选：同步修改底层逻辑文件名（不影响物理文件）"));
                for (const auto &row : filesRes.rows) {
                    const QString logical = row.value(0).toString();
                    const QString typeDesc = row.value(1).toString().toUpper();
                    const QString suffix = typeDesc.contains(QLatin1String("LOG")) ? QStringLiteral("_log") : QString();
                    fileHints.push_back(
                        QStringLiteral("-- ALTER DATABASE %1 MODIFY FILE (NAME = N%2, NEWNAME = N%3);")
                            .arg(ns_rename_internal::quoteIdent(newName, kind),
                                 ns_rename_internal::escapeLiteral(logical),
                                 ns_rename_internal::escapeLiteral(newName + suffix)));
                }
                pre.postRenameHints.push_back(fileHints.join(QLatin1Char('\n')));
            }
        }
    } catch (const std::exception &e) {
        pre.warnings.push_back(trText("远端预检未能完成（仍可检查 SQL 后执行）：%1")
                                   .arg(QString::fromUtf8(e.what())));
    }

    if (strategy == NamespaceRenameStrategy::CloneVerifyDrop && pre.previewSqls.isEmpty()) {
        pre.previewSqls.push_back(
            trText("-- 克隆 %1 → %2（完整结构 + 数据 + 行数校验）").arg(oldName, newName));
        if (request.dropOldAfterVerify) {
            if (supportsNamespaceDrop(request.profile.driver, request.kind)) {
                try {
                    pre.previewSqls.push_back(
                        dropNamespaceSql(request.profile, request.kind, oldName, true));
                } catch (const std::exception &) {
                }
            } else if (request.kind == NamespaceKind::Database &&
                       ns_rename_internal::isLocalFileDatabase(request.profile.driver)) {
                pre.previewSqls.push_back(
                    QStringLiteral("-- %1: %2").arg(trText("清理原库"), oldName));
            }
        }
    }

    pre.canProceed = !pre.blocked;
    return pre;
}

QString buildNamespaceRenameChangePlanSql(const NamespaceRenameRequest &request,
                                          const NamespaceRenamePreflight &preflight) {
    QStringList sections;
    sections.push_back(trText("-- 数据库 / Schema 重命名变更单\n-- 引擎：%1\n-- 源：%2\n-- 目标：%3\n-- 策略：%4")
                           .arg(databaseKindName(request.profile.driver),
                                request.oldName.trimmed(),
                                request.newName.trimmed(),
                                namespaceRenameStrategyLabel(request.strategy)));
    if (!preflight.warnings.isEmpty()) {
        QStringList wLines;
        wLines.push_back(trText("-- 风险提示"));
        for (const QString &w : preflight.warnings)
            wLines.push_back(QStringLiteral("-- ! ") + w);
        sections.push_back(wLines.join(QLatin1Char('\n')));
    }
    if (!preflight.previewSqls.isEmpty()) {
        sections.push_back(trText("-- 1. 执行计划 SQL") + QLatin1Char('\n') +
                           preflight.previewSqls.join(QLatin1Char('\n')));
    }
    if (!preflight.crossDbFkRepairSqls.isEmpty()) {
        sections.push_back(trText("-- 2. 跨库外键修复参考 SQL") + QLatin1Char('\n') +
                           preflight.crossDbFkRepairSqls.join(QLatin1Char('\n')));
    }
    if (!preflight.rewrites.isEmpty()) {
        QStringList rwParts;
        rwParts.push_back(trText("-- 3. 引用重写预览"));
        for (const auto &rw : preflight.rewrites)
            rwParts.push_back(rw.afterSql);
        sections.push_back(rwParts.join(QStringLiteral("\n\n")));
    }
    if (!preflight.grantSqls.isEmpty()) {
        sections.push_back(trText("-- 4. 权限迁移 SQL") + QLatin1Char('\n') +
                           preflight.grantSqls.join(QLatin1Char('\n')));
    }
    if (!preflight.revokeSqls.isEmpty()) {
        QStringList rvParts;
        rvParts.push_back(trText("-- 5. 可选：观察期结束后回收原库授权（默认注释不执行）"));
        for (const QString &r : preflight.revokeSqls)
            rvParts.push_back(QStringLiteral("-- ") + r);
        sections.push_back(rvParts.join(QLatin1Char('\n')));
    }
    if (!preflight.postRenameHints.isEmpty()) {
        sections.push_back(trText("-- 6. 变更后检查与补充脚本") + QLatin1Char('\n') +
                           preflight.postRenameHints.join(QStringLiteral("\n\n")));
    }
    return sections.join(QStringLiteral("\n\n")) + QLatin1Char('\n');
}

} // namespace quesail
