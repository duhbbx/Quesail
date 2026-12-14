#include "quesail/db2_schema_export.hpp"
#include "quesail/database_tools.hpp"

#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryFile>

namespace quesail {
QString exportDb2SchemaSql(const ConnectionProfile& profile, const CatalogNode& node, const QString& destination,
                           const TaskContext& task) {
    try {
        if (profile.driver != DatabaseKind::Db2 || node.kind != "schema" || node.schema.isEmpty() ||
            isSystemCatalogNode(profile.driver, node) || profile.readOnly || profile.http.enabled)
            return "请选择可读取目录并执行结构导出过程的 Db2 用户 Schema。";
        if (destination.isEmpty() || QFileInfo::exists(destination)) return "请选择尚不存在的 SQL 文件。";
        if (task.cancel->load()) return "操作已停止。";

        auto connection = scopeDatabase(profile, node);
        connection.advanced.initialSql.clear();
        const auto database = connectDatabase(connection);
        if (task.report) task.report({0, 0, TaskUnit::Items, "正在读取 Db2 Schema 结构"});
        const auto ddl = database->readDb2SchemaDdl(node.schema, task.cancel);
        if (ddl.isEmpty() || ddl.contains(QChar(0))) return "Db2 返回了无效的结构 SQL。";
        if (task.cancel->load()) return "操作已停止。";

        QTemporaryFile temporary(QFileInfo(destination).absolutePath() + "/.quesail-db2-schema-XXXXXX");
        if (!temporary.open()) return temporary.errorString();
        if (!temporary.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) return temporary.errorString();
        const auto script = QString("-- Db2 LUW structure export. Run in the target database using db2 -td@ -vf.\n"
                                    "-- Create referenced tablespaces and external dependencies before running this script.\n\n")
                                + ddl;
        const auto bytes = script.toUtf8();
        if (temporary.write(bytes) != bytes.size() || !temporary.flush()) return temporary.errorString();
        temporary.close();
        if (task.cancel->load()) return "操作已停止。";
        if (!temporary.rename(destination)) return temporary.errorString();
        temporary.setAutoRemove(false);
        if (task.report) task.report({1, 1, TaskUnit::Items, "Db2 Schema 结构已导出"});
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QString db2UserFunctionsCatalogSql(const QString& schema) {
    QString cleanSchema = schema.trimmed();
    cleanSchema.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT ROUTINENAME, SPECIFICNAME, FUNCTIONTYPE, TEXT "
               "FROM SYSCAT.ROUTINES "
               "WHERE ROUTINESCHEMA = '%1' AND ROUTINETYPE = 'F' "
               "AND ORIGIN IN ('Q', 'E', 'U') "
               "ORDER BY ROUTINENAME, SPECIFICNAME")
        .arg(cleanSchema);
}

Db2AuthErrorHint diagnoseDb2SecurityServiceError(const QString& errorMessage) {
    Db2AuthErrorHint hint;
    const QString s = errorMessage.trimmed();
    if (s.isEmpty())
        return hint;
    const bool matched =
        s.contains(QStringLiteral("-4214"), Qt::CaseInsensitive) ||
        s.contains(QStringLiteral("local security service non-retryable error"), Qt::CaseInsensitive) ||
        s.contains(QStringLiteral("security mechanism"), Qt::CaseInsensitive) ||
        s.contains(QStringLiteral("SECMEC"), Qt::CaseInsensitive);
    if (!matched)
        return hint;

    hint.nonRetryable = true;
    hint.suggestedSecurityMechanism = s.contains(QStringLiteral("TLS"), Qt::CaseInsensitive) ||
                                      s.contains(QStringLiteral("SSL"), Qt::CaseInsensitive)
        ? QStringLiteral("securityMechanism=3 (CLEAR_TEXT_PASSWORD_SECURITY over TLS)")
        : QStringLiteral("securityMechanism=9 (ENCRYPTED_USER_AND_PASSWORD_SECURITY)");
    hint.remediation = QStringLiteral(
        "Db2 z/OS rejected authentication security mechanism negotiation (SQLCODE=-4214). "
        "Configure JDBC connection property %1 or check RACF/keyring permissions rather than retrying blindly.")
        .arg(hint.suggestedSecurityMechanism);
    return hint;
}

QString formatDb2TimestampValue(const QString& rawTimestamp, int fractionalScale) {
    const QString trimmed = rawTimestamp.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression tsRe(
        QStringLiteral("\\A(\\d{4}-\\d{2}-\\d{2})[-T ](\\d{2})[:.](\\d{2})[:.](\\d{2})(?:\\.(\\d+))?\\z"));
    const auto m = tsRe.match(trimmed);
    if (!m.hasMatch())
        return trimmed;

    const int scale = qBound(0, fractionalScale, 12);
    const QString base = QStringLiteral("%1 %2:%3:%4")
                             .arg(m.captured(1), m.captured(2), m.captured(3), m.captured(4));
    if (scale == 0)
        return base;

    QString frac = m.captured(5);
    if (frac.size() < scale)
        frac.append(QString(scale - frac.size(), QLatin1Char('0')));
    else if (frac.size() > scale)
        frac = frac.left(scale);
    return base + QLatin1Char('.') + frac;
}

QString buildDb2SystemShortNamesCatalogSql(const QString& schema,
                                           const QString& tableName) {
    QString s = schema.trimmed().toUpper();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));

    QString tblFilter;
    QString t = tableName.trimmed().toUpper();
    if (!t.isEmpty() && !t.contains(QChar::Null)) {
        t.replace(QLatin1Char('\''), QStringLiteral("''"));
        tblFilter = QStringLiteral(" AND TABLE_NAME = '%1'").arg(t);
    }

    return QStringLiteral(
        "SELECT TABLE_SCHEMA, SYSTEM_TABLE_SCHEMA, TABLE_NAME, SYSTEM_TABLE_NAME, "
        "COLUMN_NAME, SYSTEM_COLUMN_NAME, DATA_TYPE, LENGTH, NUMERIC_SCALE "
        "FROM QSYS2.SYSCOLUMNS "
        "WHERE TABLE_SCHEMA = '%1'%2 "
        "ORDER BY TABLE_NAME, ORDINAL_POSITION;")
        .arg(s, tblFilter);
}

QString normalizeDb2DecimalColumnType(int precision, int scale) {
    const int boundedPrec = qBound(1, precision, 31);
    const int boundedScale = qBound(0, scale, boundedPrec);
    return QStringLiteral("DECIMAL(%1, %2)").arg(boundedPrec).arg(boundedScale);
}

QVector<QPair<QString, QString>> buildDb2ApplicationNameProperties(const QString& appName) {
    QString clean = appName.trimmed();
    clean.remove(QChar::Null);
    clean.remove(QLatin1Char(';'));
    if (clean.isEmpty())
        clean = QStringLiteral("Quesail");
    if (clean.size() > 255)
        clean.truncate(255);
    return {
        {QStringLiteral("clientProgramName"), clean},
        {QStringLiteral("ApplicationName"), clean},
    };
}

QString normalizeDb2JdbcUrl(const QString& rawUrl) {
    QString url = rawUrl.trimmed();
    if (url.isEmpty() || url.contains(QChar::Null))
        return {};
    if (!url.startsWith(QLatin1String("jdbc:db2://"), Qt::CaseInsensitive))
        return url;
    const int authorityEnd = url.indexOf(QLatin1Char('/'), 11);
    if (authorityEnd < 0)
        return url;
    const int propStart = url.indexOf(QLatin1Char(':'), authorityEnd);
    if (propStart < 0)
        return url;
    const QString base = url.left(propStart);
    QString props = url.mid(propStart + 1);
    while (props.contains(QLatin1String(";;")))
        props.replace(QLatin1String(";;"), QLatin1String(";"));
    while (props.startsWith(QLatin1Char(';')))
        props.remove(0, 1);
    if (props.isEmpty())
        return base;
    if (!props.endsWith(QLatin1Char(';')))
        props.append(QLatin1Char(';'));
    return base + QLatin1Char(':') + props;
}

QString buildDb2DirectCatalogSearchSql(const QString& schemaPattern,
                                       const QString& namePattern,
                                       bool includeRoutines) {
    QString sc = schemaPattern.trimmed().toUpper();
    QString nm = namePattern.trimmed().toUpper();
    if (nm.isEmpty())
        nm = QStringLiteral("%");
    else if (!nm.contains(QLatin1Char('%')) && !nm.contains(QLatin1Char('_')))
        nm = QLatin1Char('%') + nm + QLatin1Char('%');
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    nm.replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString scFilter = sc.isEmpty() ? QStringLiteral("1=1") : QStringLiteral("UPPER(TABSCHEMA) = '%1'").arg(sc);
    QString sql = QStringLiteral(
        "SELECT RTRIM(TABSCHEMA) AS SCHEMA_NAME, RTRIM(TABNAME) AS OBJECT_NAME, "
        "CASE TYPE WHEN 'V' THEN 'VIEW' ELSE 'TABLE' END AS OBJECT_KIND "
        "FROM SYSCAT.TABLES "
        "WHERE %1 AND UPPER(TABNAME) LIKE '%2'")
        .arg(scFilter, nm);
    if (includeRoutines) {
        const QString rScFilter = sc.isEmpty() ? QStringLiteral("1=1") : QStringLiteral("UPPER(ROUTINESCHEMA) = '%1'").arg(sc);
        sql += QStringLiteral(
            " UNION ALL "
            "SELECT RTRIM(ROUTINESCHEMA) AS SCHEMA_NAME, RTRIM(ROUTINENAME) AS OBJECT_NAME, "
            "CASE ROUTINETYPE WHEN 'P' THEN 'PROCEDURE' ELSE 'FUNCTION' END AS OBJECT_KIND "
            "FROM SYSCAT.ROUTINES "
            "WHERE %1 AND UPPER(ROUTINENAME) LIKE '%2'")
            .arg(rScFilter, nm);
    }
    sql += QStringLiteral(" ORDER BY SCHEMA_NAME, OBJECT_NAME;");
    return sql;
}
}
