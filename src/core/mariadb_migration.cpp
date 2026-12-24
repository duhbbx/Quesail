// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mariadb_migration.hpp"

#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QtGlobal>

namespace quesail {

MariaDbOracleMigrationReport assessOracleToMariaDbOracleMode(const QString &oracleSql) {
    MariaDbOracleMigrationReport report;
    QString out = oracleSql.trimmed();
    if (out.isEmpty())
        return report;

    auto addFinding = [&](const QString &category,
                          const QString &severity,
                          const QString &construct,
                          const QString &recommendation) {
        MariaDbOracleMigrationFinding f;
        f.category = category;
        f.severity = severity;
        f.construct = construct;
        f.recommendation = recommendation;
        report.findings.append(std::move(f));
        if (category == QLatin1String("native")) ++report.nativeCount;
        else if (category == QLatin1String("convertible")) ++report.convertibleCount;
        else ++report.manualReviewCount;
    };

    auto hasRe = [&](const QString &pattern) {
        return QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption).match(out).hasMatch();
    };

    // Native strengths in MariaDB SQL_MODE='ORACLE'
    if (hasRe(QStringLiteral("\\bCREATE\\s+(?:OR\\s+REPLACE\\s+)?PACKAGE(?:\\s+BODY)?\\b"))) {
        addFinding(QStringLiteral("native"), QStringLiteral("info"),
                   QStringLiteral("PACKAGE / PACKAGE BODY"),
                   quesail::trText(QStringLiteral("MariaDB 10.3+ 在 SQL_MODE='ORACLE' 下原生支持程序包与包体。")));
    }
    if (hasRe(QStringLiteral("\\b(?:CREATE|ALTER)\\s+SEQUENCE\\b|\\.NEXTVAL\\b|\\.CURRVAL\\b"))) {
        addFinding(QStringLiteral("native"), QStringLiteral("info"),
                   QStringLiteral("SEQUENCE / NEXTVAL"),
                   quesail::trText(QStringLiteral("MariaDB 原生支持序列；Oracle 模式下可兼容使用 seq.NEXTVAL。")));
    }
    if (hasRe(QStringLiteral("%(?:TYPE|ROWTYPE)\\b"))) {
        addFinding(QStringLiteral("native"), QStringLiteral("info"),
                   QStringLiteral("%TYPE / %ROWTYPE"),
                   quesail::trText(QStringLiteral("MariaDB 10.3+ 原生支持 %TYPE 与 %ROWTYPE 锚定类型。")));
    }
    if (hasRe(QStringLiteral("\\bNVL\\s*\\("))) {
        addFinding(QStringLiteral("native"), QStringLiteral("info"),
                   QStringLiteral("NVL()"),
                   quesail::trText(QStringLiteral("MariaDB 10.3+ 原生支持 NVL() 函数。")));
    }

    // Auto-convertible patterns
    if (hasRe(QStringLiteral("\\bSYSTIMESTAMP\\b"))) {
        out.replace(QRegularExpression(QStringLiteral("\\bSYSTIMESTAMP\\b"), QRegularExpression::CaseInsensitiveOption),
                    QStringLiteral("CURRENT_TIMESTAMP(6)"));
        addFinding(QStringLiteral("convertible"), QStringLiteral("info"),
                   QStringLiteral("SYSTIMESTAMP"),
                   quesail::trText(QStringLiteral("已自动改写为 CURRENT_TIMESTAMP(6)。")));
    }
    if (hasRe(QStringLiteral("\\bTABLESPACE\\s+[A-Za-z0-9_\"`$]+"))) {
        out.replace(QRegularExpression(QStringLiteral("\\s+TABLESPACE\\s+[A-Za-z0-9_\"`$]+"),
                                       QRegularExpression::CaseInsensitiveOption),
                    QString());
        addFinding(QStringLiteral("convertible"), QStringLiteral("warning"),
                   QStringLiteral("TABLESPACE"),
                   quesail::trText(QStringLiteral("已移除 Oracle 表空间存储子句，建议改用 InnoDB 默认或独立表空间。")));
    }
    if (hasRe(QStringLiteral("\\bPCTFREE\\s+\\d+"))) {
        out.replace(QRegularExpression(QStringLiteral("\\s+PCTFREE\\s+\\d+"),
                                       QRegularExpression::CaseInsensitiveOption),
                    QString());
        addFinding(QStringLiteral("convertible"), QStringLiteral("info"),
                   QStringLiteral("PCTFREE"),
                   quesail::trText(QStringLiteral("已移除 Oracle PCTFREE 存储参数。")));
    }
    if (hasRe(QStringLiteral("\\bVARCHAR2\\s*\\("))) {
        addFinding(QStringLiteral("native"), QStringLiteral("info"),
                   QStringLiteral("VARCHAR2"),
                   quesail::trText(QStringLiteral("MariaDB Oracle 模式自动将 VARCHAR2 映射为 VARCHAR。")));
    }

    // Manual review required
    if (hasRe(QStringLiteral("\\bCONNECT\\s+BY\\b"))) {
        addFinding(QStringLiteral("manual"), QStringLiteral("error"),
                   QStringLiteral("CONNECT BY / START WITH"),
                   quesail::trText(QStringLiteral("MariaDB 不支持 CONNECT BY 递归语法，请改写为 WITH RECURSIVE CTE。")));
    }
    if (hasRe(QStringLiteral("\\bMATERIALIZED\\s+VIEW\\b"))) {
        addFinding(QStringLiteral("manual"), QStringLiteral("error"),
                   QStringLiteral("MATERIALIZED VIEW"),
                   quesail::trText(QStringLiteral("MariaDB 暂不原生支持物化视图，请改用普通表 + 触发器/EVENT 定时刷新。")));
    }
    if (hasRe(QStringLiteral("\\bPRAGMA\\s+AUTONOMOUS_TRANSACTION\\b"))) {
        addFinding(QStringLiteral("manual"), QStringLiteral("error"),
                   QStringLiteral("PRAGMA AUTONOMOUS_TRANSACTION"),
                   quesail::trText(QStringLiteral("MariaDB 不支持自治事务，建议拆分独立连接写入或使用事件队列。")));
    }
    if (hasRe(QStringLiteral("\\bDBMS_OUTPUT\\.PUT_LINE\\b"))) {
        addFinding(QStringLiteral("manual"), QStringLiteral("warning"),
                   QStringLiteral("DBMS_OUTPUT.PUT_LINE"),
                   quesail::trText(QStringLiteral("MariaDB 无内建 DBMS_OUTPUT，请改用 SELECT 调试输出或日志表。")));
    }
    if (hasRe(QStringLiteral("\\(\\+\\)"))) {
        addFinding(QStringLiteral("manual"), QStringLiteral("error"),
                   QStringLiteral("Oracle (+) Outer Join"),
                   quesail::trText(QStringLiteral("请将 Oracle (+) 外连接改写为标准 LEFT/RIGHT OUTER JOIN。")));
    }
    if (hasRe(QStringLiteral("\\bROWID\\b"))) {
        addFinding(QStringLiteral("manual"), QStringLiteral("warning"),
                   QStringLiteral("ROWID"),
                   quesail::trText(QStringLiteral("MariaDB 不提供稳定 ROWID，请改用显式主键列。")));
    }

    int penalty = report.manualReviewCount * 18 + report.convertibleCount * 4;
    report.compatibilityScore = qBound(0, 100 - penalty, 100);
    if (!hasRe(QStringLiteral("SET\\s+SQL_MODE\\s*=.*ORACLE"))) {
        out = QStringLiteral("SET SQL_MODE='ORACLE';\n\n") + out;
    }
    report.rewrittenSql = out;
    return report;
}

MariaDbOracleMigrationReport assessMySql8ToMariaDbCompatibility(const QString &sql) {
    MariaDbOracleMigrationReport report;
    QString out = sql.trimmed();
    if (out.isEmpty())
        return report;

    auto addFinding = [&](const QString &category,
                          const QString &severity,
                          const QString &construct,
                          const QString &recommendation) {
        MariaDbOracleMigrationFinding f;
        f.category = category;
        f.severity = severity;
        f.construct = construct;
        f.recommendation = recommendation;
        report.findings.append(std::move(f));
        if (category == QLatin1String("native")) ++report.nativeCount;
        else if (category == QLatin1String("convertible")) ++report.convertibleCount;
        else ++report.manualReviewCount;
    };
    auto hasRe = [&](const QString &pattern) {
        return QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption).match(out).hasMatch();
    };

    if (hasRe(QStringLiteral("\\bcaching_sha2_password\\b"))) {
        addFinding(QStringLiteral("manual"), QStringLiteral("error"),
                   QStringLiteral("caching_sha2_password"),
                   quesail::trText(QStringLiteral("MariaDB 默认不包含 caching_sha2_password 插件，请改用 ed25519 或 mysql_native_password。")));
    }
    if (hasRe(QStringLiteral("\\bINVISIBLE\\b"))) {
        out.replace(QRegularExpression(QStringLiteral("\\bINVISIBLE\\b"), QRegularExpression::CaseInsensitiveOption),
                    QStringLiteral("IGNORED"));
        addFinding(QStringLiteral("convertible"), QStringLiteral("info"),
                   QStringLiteral("INDEX INVISIBLE"),
                   quesail::trText(QStringLiteral("MariaDB 使用 IGNORED 索引关键字，已自动改写。")));
    }
    if (hasRe(QStringLiteral("\\bVALUES\\s*\\([^;]+\\)\\s+AS\\s+[A-Za-z_][A-Za-z0-9_]*\\s+ON\\s+DUPLICATE\\s+KEY\\s+UPDATE\\b"))) {
        addFinding(QStringLiteral("manual"), QStringLiteral("warning"),
                   QStringLiteral("VALUES(...) AS alias"),
                   quesail::trText(QStringLiteral("MariaDB ON DUPLICATE KEY UPDATE 请改用 VALUES(col) 引用新行值。")));
    }
    if (hasRe(QStringLiteral("\\bUUID_TO_BIN\\s*\\("))) {
        addFinding(QStringLiteral("convertible"), QStringLiteral("info"),
                   QStringLiteral("UUID_TO_BIN()"),
                   quesail::trText(QStringLiteral("MariaDB 10.7+ 提供原生 UUID 列类型，建议直接存储 UUID 替代 UUID_TO_BIN。")));
    }
    if (hasRe(QStringLiteral("\\bJSON_TABLE\\s*\\("))) {
        addFinding(QStringLiteral("native"), QStringLiteral("info"),
                   QStringLiteral("JSON_TABLE()"),
                   quesail::trText(QStringLiteral("MariaDB 10.6+ 原生支持 JSON_TABLE()。")));
    }

    report.compatibilityScore = qBound(0, 100 - report.manualReviewCount * 18 - report.convertibleCount * 3, 100);
    report.rewrittenSql = out;
    return report;
}

MariaDbTypeMappingResult mapTypeToMariaDb(DatabaseKind sourceKind,
                                          const QString &sourceType,
                                          int mariaDbMajor,
                                          int mariaDbMinor) {
    const QString raw = sourceType.trimmed();
    const QString upper = raw.toUpper();
    const bool hasVector = (mariaDbMajor > 11) || (mariaDbMajor == 11 && mariaDbMinor >= 7);

    static const QRegularExpression vecRe(QStringLiteral("^VECTOR\\s*\\(\\s*(\\d+)\\s*\\)$"),
                                          QRegularExpression::CaseInsensitiveOption);
    const auto vm = vecRe.match(raw);
    if (vm.hasMatch()) {
        if (hasVector)
            return {QStringLiteral("VECTOR(%1)").arg(vm.captured(1)),
                    quesail::trText(QStringLiteral("映射为 MariaDB 原生 VECTOR(%1)")).arg(vm.captured(1)), true};
        return {QStringLiteral("LONGBLOB"),
                quesail::trText(QStringLiteral("当前 MariaDB 版本低于 11.7，暂以 LONGBLOB 降级存储向量")), false};
    }

    if (sourceKind == DatabaseKind::PostgreSQL || sourceKind == DatabaseKind::GaussDb ||
        sourceKind == DatabaseKind::OpenGauss || sourceKind == DatabaseKind::CockroachDb) {
        if (upper == QLatin1String("UUID"))
            return {QStringLiteral("UUID"), quesail::trText(QStringLiteral("MariaDB 10.7+ 原生 UUID 类型")), true};
        if (upper == QLatin1String("INET") || upper == QLatin1String("CIDR"))
            return {QStringLiteral("INET6"), quesail::trText(QStringLiteral("MariaDB 10.10+ 原生 INET6 兼容 IPv4/IPv6")), true};
        if (upper == QLatin1String("JSONB") || upper == QLatin1String("JSON"))
            return {QStringLiteral("JSON"), quesail::trText(QStringLiteral("MariaDB JSON 语义别名（底层 LONGTEXT + 校验）")), true};
        if (upper == QLatin1String("TIMESTAMPTZ") || upper.startsWith(QLatin1String("TIMESTAMP WITH TIME ZONE")))
            return {QStringLiteral("TIMESTAMP(6)"), quesail::trText(QStringLiteral("保留微秒精度与 UTC 归一化语义")), true};
        if (upper == QLatin1String("SERIAL"))
            return {QStringLiteral("INT AUTO_INCREMENT"), {}, true};
        if (upper == QLatin1String("BIGSERIAL"))
            return {QStringLiteral("BIGINT AUTO_INCREMENT"), {}, true};
    } else if (sourceKind == DatabaseKind::Oracle || sourceKind == DatabaseKind::Dameng) {
        static const QRegularExpression vc2Re(QStringLiteral("^VARCHAR2\\s*\\((.+)\\)$"),
                                              QRegularExpression::CaseInsensitiveOption);
        const auto mVc = vc2Re.match(raw);
        if (mVc.hasMatch())
            return {QStringLiteral("VARCHAR(%1)").arg(mVc.captured(1).trimmed()), {}, true};
        static const QRegularExpression numRe(QStringLiteral("^NUMBER\\s*\\((.+)\\)$"),
                                              QRegularExpression::CaseInsensitiveOption);
        const auto mNum = numRe.match(raw);
        if (mNum.hasMatch())
            return {QStringLiteral("DECIMAL(%1)").arg(mNum.captured(1).trimmed()), {}, true};
        if (upper == QLatin1String("NUMBER"))
            return {QStringLiteral("DECIMAL(38,10)"), quesail::trText(QStringLiteral("无精度 NUMBER 默认映射为 DECIMAL(38,10)")), false};
        if (upper == QLatin1String("CLOB"))
            return {QStringLiteral("LONGTEXT"), {}, true};
        if (upper == QLatin1String("BLOB"))
            return {QStringLiteral("LONGBLOB"), {}, true};
        if (upper == QLatin1String("RAW(16)"))
            return {QStringLiteral("UUID"), quesail::trText(QStringLiteral("Oracle 16 字节 RAW 可直接映射为 MariaDB UUID")), true};
        if (upper == QLatin1String("TIMESTAMP") || upper == QLatin1String("DATE"))
            return {QStringLiteral("DATETIME(6)"), {}, true};
    } else if (sourceKind == DatabaseKind::MySQL) {
        if (upper == QLatin1String("JSON"))
            return {QStringLiteral("JSON"), {}, true};
    }
    return {raw, {}, true};
}

MariaDbTypeMappingResult mapMariaDbTypeToTarget(const QString &mariaDbType,
                                                DatabaseKind targetKind) {
    const QString raw = mariaDbType.trimmed();
    const QString upper = raw.toUpper();

    static const QRegularExpression vecRe(QStringLiteral("^VECTOR\\s*\\(\\s*(\\d+)\\s*\\)$"),
                                          QRegularExpression::CaseInsensitiveOption);
    const auto vm = vecRe.match(raw);
    if (vm.hasMatch()) {
        const QString dims = vm.captured(1);
        if (targetKind == DatabaseKind::PostgreSQL)
            return {QStringLiteral("vector(%1)").arg(dims), quesail::trText(QStringLiteral("需启用 pgvector 扩展")), true};
        if (targetKind == DatabaseKind::MySQL || targetKind == DatabaseKind::Oracle)
            return {QStringLiteral("VECTOR(%1)").arg(dims), {}, true};
        return {QStringLiteral("BLOB"), {}, false};
    }
    if (upper == QLatin1String("UUID")) {
        if (targetKind == DatabaseKind::PostgreSQL) return {QStringLiteral("uuid"), {}, true};
        if (targetKind == DatabaseKind::MySQL) return {QStringLiteral("CHAR(36)"), {}, true};
        if (targetKind == DatabaseKind::Oracle) return {QStringLiteral("RAW(16)"), {}, true};
    }
    if (upper == QLatin1String("INET4")) {
        if (targetKind == DatabaseKind::PostgreSQL) return {QStringLiteral("inet"), {}, true};
        if (targetKind == DatabaseKind::MySQL) return {QStringLiteral("VARCHAR(15)"), {}, true};
        if (targetKind == DatabaseKind::Oracle) return {QStringLiteral("VARCHAR2(15)"), {}, true};
    }
    if (upper == QLatin1String("INET6")) {
        if (targetKind == DatabaseKind::PostgreSQL) return {QStringLiteral("inet"), {}, true};
        if (targetKind == DatabaseKind::MySQL) return {QStringLiteral("VARBINARY(16)"), {}, true};
        if (targetKind == DatabaseKind::Oracle) return {QStringLiteral("VARCHAR2(39)"), {}, true};
    }
    return {raw, {}, true};
}

QString rewriteSqlForMariaDbTarget(DatabaseKind sourceKind, const QString &sql) {
    QString out = sql;
    if (sourceKind == DatabaseKind::PostgreSQL) {
        out.replace(QRegularExpression(QStringLiteral("\\bgen_random_uuid\\s*\\(\\s*\\)"),
                                       QRegularExpression::CaseInsensitiveOption),
                    QStringLiteral("UUID()"));
        out.replace(QRegularExpression(QStringLiteral("\\bnextval\\s*\\(\\s*'([^']+)'\\s*\\)"),
                                       QRegularExpression::CaseInsensitiveOption),
                    QStringLiteral("NEXT VALUE FOR \\1"));
        out.replace(QRegularExpression(QStringLiteral("([A-Za-z_][A-Za-z0-9_.]*)\\s*<->\\s*('[^']*'|[^\\s,;)]+)"),
                                       QRegularExpression::CaseInsensitiveOption),
                    QStringLiteral("VEC_DISTANCE_EUCLIDEAN(\\1, \\2)"));
        out.replace(QRegularExpression(QStringLiteral("([A-Za-z_][A-Za-z0-9_.]*)\\s*<=>\\s*('[^']*'|[^\\s,;)]+)"),
                                       QRegularExpression::CaseInsensitiveOption),
                    QStringLiteral("VEC_DISTANCE_COSINE(\\1, \\2)"));
    } else if (sourceKind == DatabaseKind::Oracle || sourceKind == DatabaseKind::Dameng) {
        out.replace(QRegularExpression(QStringLiteral("\\bSYSTIMESTAMP\\b"),
                                       QRegularExpression::CaseInsensitiveOption),
                    QStringLiteral("CURRENT_TIMESTAMP(6)"));
        out.replace(QRegularExpression(QStringLiteral("\\bMINUS\\b"),
                                       QRegularExpression::CaseInsensitiveOption),
                    QStringLiteral("EXCEPT"));
    }
    return out;
}

} // namespace quesail
