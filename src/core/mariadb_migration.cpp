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

} // namespace quesail
