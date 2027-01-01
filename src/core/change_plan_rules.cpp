// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "change_plan_rules.hpp"

#include "quesail/database_types.hpp"

#include <QRegularExpression>

#include <algorithm>

namespace quesail {

namespace {

bool isPgLockFamily(DatabaseKind driver) {
    return driver == DatabaseKind::PostgreSQL ||
           driver == DatabaseKind::OpenGauss ||
           driver == DatabaseKind::Kingbase ||
           driver == DatabaseKind::PolarDbPostgres ||
           driver == DatabaseKind::CockroachDb ||
           driver == DatabaseKind::YugabyteDb ||
           driver == DatabaseKind::TimescaleDb;
}

bool isMySqlLockFamily(DatabaseKind driver) {
    return isMySqlFamily(driver) ||
           driver == DatabaseKind::TiDB ||
           driver == DatabaseKind::OceanBase ||
           driver == DatabaseKind::PolarDbMySql;
}

bool isOracleOrDameng(DatabaseKind driver) {
    return driver == DatabaseKind::Oracle || driver == DatabaseKind::Dameng;
}

QString firstKeyword(const QString &stmt) {
    static const QRegularExpression leadRe(
        QStringLiteral("^\\s*([A-Za-z]+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = leadRe.match(stmt);
    return m.hasMatch() ? m.captured(1).toUpper() : QString{};
}

bool isDmlVerb(const QString &kw) {
    return kw == QLatin1String("INSERT") ||
           kw == QLatin1String("UPDATE") ||
           kw == QLatin1String("DELETE") ||
           kw == QLatin1String("MERGE") ||
           kw == QLatin1String("REPLACE");
}

void pushLockDiag(ChangePlan &plan, int stmtIdx, const QString &message) {
    ChangePlanDiagnostic d;
    d.stage = QStringLiteral("lock_risk");
    d.severity = ChangePlanDiagSeverity::Warning;
    d.statementIndex = stmtIdx;
    d.byteOffset = 0;
    d.message = message;
    plan.diagnostics.append(d);
}

bool omitsIfExistsDrop(DatabaseKind driver) {
    return driver == DatabaseKind::Oracle || driver == DatabaseKind::Dameng;
}

QString dropKeywordPrefix(DatabaseKind driver, const QString &objectKind) {
    if (omitsIfExistsDrop(driver))
        return QStringLiteral("DROP %1").arg(objectKind);
    return QStringLiteral("DROP %1 IF EXISTS").arg(objectKind);
}

} // namespace

void assessStaticLockRisks(DatabaseKind driver,
                           bool isProduction,
                           const QStringList &statements,
                           ChangePlan &plan) {
    static const QRegularExpression createIndexRe(
        QStringLiteral("^\\s*CREATE\\s+(?:UNIQUE\\s+)?(?:(?:CLUSTERED|NONCLUSTERED)\\s+)?INDEX\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression concurrentlyRe(
        QStringLiteral("\\bCONCURRENTLY\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression onlineKeywordRe(
        QStringLiteral("\\bONLINE\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression onlineOnRe(
        QStringLiteral("\\bONLINE\\s*=\\s*ON\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression pgAlterTypeRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+.*\\bALTER\\s+(?:COLUMN\\s+)?\\S+\\s+(?:SET\\s+DATA\\s+)?TYPE\\b"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression pgAddFkRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+.*\\bADD\\s+CONSTRAINT\\b.*\\bFOREIGN\\s+KEY\\b"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression notValidRe(
        QStringLiteral("\\bNOT\\s+VALID\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression vacuumFullRe(
        QStringLiteral("^\\s*VACUUM\\s+.*\\bFULL\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression mysqlOnlineAlgRe(
        QStringLiteral("\\bALGORITHM\\s*=\\s*(?:INSTANT|INPLACE)\\b|\\bLOCK\\s*=\\s*NONE\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression optimizeTableRe(
        QStringLiteral("^\\s*OPTIMIZE\\s+TABLE\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression optimizeFinalRe(
        QStringLiteral("^\\s*OPTIMIZE\\s+TABLE\\b.*\\bFINAL\\b"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression lockTablesRe(
        QStringLiteral("^\\s*LOCK\\s+TABLES\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression oracleMoveRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+.*\\bMOVE\\b"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression mssqlWithCheckRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+.*\\bWITH\\s+CHECK\\s+ADD\\s+CONSTRAINT\\b"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression clickhouseMutationRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+.*\\b(?:UPDATE|DELETE)\\b"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);

    const bool pgFam = isPgLockFamily(driver);
    const bool myFam = isMySqlLockFamily(driver);
    const bool oraDm = isOracleOrDameng(driver);
    const bool isMssql = (driver == DatabaseKind::SQLServer);
    const bool isClickHouse = (driver == DatabaseKind::ClickHouse);

    for (int i = 0; i < int(statements.size()); ++i) {
        const QString &stmt = statements.at(i);
        const QString kw = firstKeyword(stmt);
        if (kw.isEmpty())
            continue;

        if (pgFam) {
            if (createIndexRe.match(stmt).hasMatch() && !concurrentlyRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("CREATE INDEX without CONCURRENTLY acquires a write-blocking SHARE lock."));
                if (isProduction)
                    plan.largeTableLockRisk = true;
            } else if (kw == QLatin1String("ALTER") && pgAlterTypeRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("ALTER COLUMN TYPE may rewrite the table under ACCESS EXCLUSIVE lock."));
                plan.largeTableLockRisk = true;
            } else if (kw == QLatin1String("ALTER") && pgAddFkRe.match(stmt).hasMatch() && !notValidRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("ADD CONSTRAINT FOREIGN KEY without NOT VALID validates all rows under SHARE ROW EXCLUSIVE lock."));
                if (isProduction)
                    plan.largeTableLockRisk = true;
            } else if (kw == QLatin1String("VACUUM") && vacuumFullRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("VACUUM FULL rewrites the table under an exclusive lock."));
                plan.largeTableLockRisk = true;
            }
        } else if (myFam) {
            if (kw == QLatin1String("ALTER") &&
                stmt.contains(QStringLiteral("TABLE"), Qt::CaseInsensitive) &&
                !mysqlOnlineAlgRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("ALTER TABLE omits ALGORITHM=INSTANT/INPLACE or LOCK=NONE and may copy or lock the table."));
                if (isProduction)
                    plan.largeTableLockRisk = true;
            } else if (optimizeTableRe.match(stmt).hasMatch() || lockTablesRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("OPTIMIZE TABLE / LOCK TABLES may block concurrent traffic."));
                plan.largeTableLockRisk = true;
            }
        } else if (oraDm) {
            if (createIndexRe.match(stmt).hasMatch() && !onlineKeywordRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("CREATE INDEX without ONLINE blocks concurrent DML on the target table."));
                if (isProduction)
                    plan.largeTableLockRisk = true;
            } else if (kw == QLatin1String("ALTER") && oracleMoveRe.match(stmt).hasMatch() && !onlineKeywordRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("ALTER TABLE MOVE without ONLINE acquires an exclusive lock during table reorganization."));
                plan.largeTableLockRisk = true;
            }
        } else if (isMssql) {
            if (createIndexRe.match(stmt).hasMatch() && !onlineOnRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("CREATE INDEX without ONLINE = ON blocks concurrent table reads/writes."));
                if (isProduction)
                    plan.largeTableLockRisk = true;
            } else if (kw == QLatin1String("ALTER") && mssqlWithCheckRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("ALTER TABLE WITH CHECK ADD CONSTRAINT validates existing rows under a schema modification lock."));
                if (isProduction)
                    plan.largeTableLockRisk = true;
            }
        } else if (isClickHouse) {
            if (kw == QLatin1String("ALTER") && clickhouseMutationRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("ClickHouse ALTER TABLE UPDATE/DELETE triggers a heavy asynchronous mutation."));
                plan.largeTableLockRisk = true;
            } else if (optimizeFinalRe.match(stmt).hasMatch()) {
                pushLockDiag(plan, i, QStringLiteral("OPTIMIZE TABLE ... FINAL forces a synchronous full merge on the partition."));
                plan.largeTableLockRisk = true;
            }
        }
    }
}

void buildDialectRollbackSkeleton(DatabaseKind driver,
                                  const QStringList &statements,
                                  ChangePlan &plan) {
    static const QRegularExpression createTableRe(
        QStringLiteral("^\\s*CREATE\\s+(?:TEMP(?:ORARY)?\\s+)?(?:GLOBAL\\s+TEMPORARY\\s+)?TABLE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression createIndexRe(
        QStringLiteral("^\\s*CREATE\\s+(?:UNIQUE\\s+)?(?:(?:CLUSTERED|NONCLUSTERED)\\s+)?INDEX\\s+(?:CONCURRENTLY\\s+)?(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)\\s+ON\\s+([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression createViewRe(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:TEMP(?:ORARY)?\\s+)?(MATERIALIZED\\s+)?VIEW\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression createSeqRe(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?SEQUENCE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression createSchemaRe(
        QStringLiteral("^\\s*CREATE\\s+(SCHEMA|DATABASE)\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression renameTableRe(
        QStringLiteral("^\\s*RENAME\\s+TABLE\\s+([A-Za-z0-9_.\"`\\[\\]]+)\\s+TO\\s+([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression alterRenameTableRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+(?:IF\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)\\s+RENAME\\s+TO\\s+([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression alterRenameColRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+(?:IF\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)\\s+RENAME\\s+(?:COLUMN\\s+)?([A-Za-z0-9_\"`\\[\\]]+)\\s+TO\\s+([A-Za-z0-9_\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression alterAddConstraintRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+(?:IF\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)\\s+ADD\\s+CONSTRAINT\\s+([A-Za-z0-9_\"`\\[\\]]+)\\s+(.*)$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression alterAddColRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+(?:IF\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)\\s+ADD\\s+(?:COLUMN\\s+)?(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression alterNotNullRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+(?:IF\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)\\s+ALTER\\s+(?:COLUMN\\s+)?([A-Za-z0-9_\"`\\[\\]]+)\\s+(SET|DROP)\\s+NOT\\s+NULL\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression grantRe(
        QStringLiteral("^\\s*GRANT\\s+(.+?)\\s+ON\\s+(.+?)\\s+TO\\s+([^;]+)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);

    const bool myFam = isMySqlLockFamily(driver);
    const bool oraDm = isOracleOrDameng(driver);
    const bool isMssql = (driver == DatabaseKind::SQLServer);

    QStringList rollbackLines;
    bool hasIrreversible = false;
    bool hasDml = false;
    bool hasMutatingOrDdl = false;

    for (int i = int(statements.size()) - 1; i >= 0; --i) {
        const QString &stmt = statements.at(i);
        const QString kw = firstKeyword(stmt);
        if (kw == QLatin1String("DROP") || kw == QLatin1String("TRUNCATE")) {
            hasIrreversible = true;
            hasMutatingOrDdl = true;
            continue;
        }
        if (isDmlVerb(kw)) {
            hasDml = true;
            hasMutatingOrDdl = true;
            continue;
        }
        if (kw == QLatin1String("CREATE")) {
            hasMutatingOrDdl = true;
            if (const auto m = createTableRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("%1 %2;").arg(dropKeywordPrefix(driver, QStringLiteral("TABLE")), m.captured(1)));
            } else if (const auto m = createIndexRe.match(stmt); m.hasMatch()) {
                const QString idx = m.captured(1);
                const QString tbl = m.captured(2);
                if (myFam || isMssql)
                    rollbackLines.append(QStringLiteral("DROP INDEX %1 ON %2;").arg(idx, tbl));
                else if (oraDm)
                    rollbackLines.append(QStringLiteral("DROP INDEX %1;").arg(idx));
                else
                    rollbackLines.append(QStringLiteral("DROP INDEX IF EXISTS %1;").arg(idx));
            } else if (const auto m = createViewRe.match(stmt); m.hasMatch()) {
                const bool isMat = !m.captured(1).trimmed().isEmpty();
                const QString objKind = isMat ? QStringLiteral("MATERIALIZED VIEW") : QStringLiteral("VIEW");
                rollbackLines.append(QStringLiteral("%1 %2;").arg(dropKeywordPrefix(driver, objKind), m.captured(2)));
            } else if (const auto m = createSeqRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("%1 %2;").arg(dropKeywordPrefix(driver, QStringLiteral("SEQUENCE")), m.captured(1)));
            } else if (const auto m = createSchemaRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("%1 %2;").arg(dropKeywordPrefix(driver, m.captured(1).toUpper()), m.captured(2)));
            }
            continue;
        }
        if (kw == QLatin1String("RENAME")) {
            hasMutatingOrDdl = true;
            if (const auto m = renameTableRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("RENAME TABLE %1 TO %2;").arg(m.captured(2), m.captured(1)));
            } else {
                hasIrreversible = true;
            }
            continue;
        }
        if (kw == QLatin1String("GRANT")) {
            hasMutatingOrDdl = true;
            if (const auto m = grantRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("REVOKE %1 ON %2 FROM %3;")
                                         .arg(m.captured(1).trimmed(),
                                              m.captured(2).trimmed(),
                                              m.captured(3).trimmed()));
            } else {
                hasIrreversible = true;
            }
            continue;
        }
        if (kw == QLatin1String("ALTER")) {
            hasMutatingOrDdl = true;
            if (const auto m = alterRenameTableRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("ALTER TABLE %1 RENAME TO %2;").arg(m.captured(2), m.captured(1)));
            } else if (const auto m = alterRenameColRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("ALTER TABLE %1 RENAME COLUMN %2 TO %3;")
                                         .arg(m.captured(1), m.captured(3), m.captured(2)));
            } else if (const auto m = alterAddConstraintRe.match(stmt); m.hasMatch()) {
                const QString tbl = m.captured(1);
                const QString cname = m.captured(2);
                const QString body = m.captured(3);
                if (myFam && body.contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive))
                    rollbackLines.append(QStringLiteral("ALTER TABLE %1 DROP FOREIGN KEY %2;").arg(tbl, cname));
                else if (myFam && body.contains(QStringLiteral("UNIQUE"), Qt::CaseInsensitive))
                    rollbackLines.append(QStringLiteral("ALTER TABLE %1 DROP INDEX %2;").arg(tbl, cname));
                else
                    rollbackLines.append(QStringLiteral("ALTER TABLE %1 DROP CONSTRAINT %2;").arg(tbl, cname));
            } else if (const auto m = alterAddColRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("ALTER TABLE %1 DROP COLUMN %2;").arg(m.captured(1), m.captured(2)));
            } else if (const auto m = alterNotNullRe.match(stmt); m.hasMatch()) {
                const QString action = m.captured(3).toUpper() == QLatin1String("SET")
                                           ? QStringLiteral("DROP NOT NULL")
                                           : QStringLiteral("SET NOT NULL");
                rollbackLines.append(QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 %3;")
                                         .arg(m.captured(1), m.captured(2), action));
            } else {
                hasIrreversible = true;
            }
        }
    }

    if (hasIrreversible) {
        plan.rollbackReversible = false;
        plan.rollbackSql = rollbackLines.join(QLatin1Char('\n'));
        plan.rollbackNote = QStringLiteral("Contains irreversible DDL statement(s); capture a backup or snapshot before applying.");
    } else if (!rollbackLines.isEmpty()) {
        plan.rollbackReversible = true;
        plan.rollbackSql = rollbackLines.join(QLatin1Char('\n'));
        plan.rollbackNote = hasDml
                                ? QStringLiteral("Wrap DML in an explicit transaction and apply generated DDL rollback statements if needed.")
                                : QStringLiteral("Deterministic rollback SQL generated.");
    } else if (hasDml) {
        plan.rollbackReversible = true;
        plan.rollbackNote = QStringLiteral("Wrap DML in an explicit transaction (BEGIN ... ROLLBACK/COMMIT) to revert before commit.");
    } else if (!hasMutatingOrDdl) {
        plan.rollbackReversible = true;
        plan.rollbackNote = QStringLiteral("Read-only statement; no rollback required.");
    }
}

} // namespace quesail
