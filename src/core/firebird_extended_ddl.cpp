#include "firebird_extended_ddl.hpp"
#include "quesail/trigger_metadata.hpp"

#include "quesail/i18n.hpp"
#include "table_design_internal.hpp"

#include <QRegularExpression>
#include <stdexcept>

namespace quesail {
namespace {

QString fbSqlLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString fbQuote(const QString &name) {
    return quoteIdentifier(name, DatabaseKind::Firebird);
}

void appendCommentIfPresent(QStringList &lines, const QString &kind, const QString &qName, const QString &comment) {
    const QString trimmed = comment.trimmed();
    if (!trimmed.isEmpty())
        lines << QStringLiteral("COMMENT ON %1 %2 IS %3;").arg(kind, qName, fbSqlLit(trimmed));
}

QueryResult runFbQuery(Database &db, const QString &sql, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已停止");
    auto res = db.execute(sql, {10, 4 * 1024 * 1024, 65536}, cancel);
    if (res.cancelled)
        throw std::runtime_error("操作已停止");
    return res;
}

QString normalizeDefaultSource(QString src) {
    src = src.trimmed();
    if (src.isEmpty())
        return {};
    static const QRegularExpression defaultPrefix(QStringLiteral("^DEFAULT\\s+"),
                                                  QRegularExpression::CaseInsensitiveOption);
    src.remove(defaultPrefix);
    return src.trimmed();
}

QString normalizeCheckSource(QString src) {
    src = src.trimmed();
    if (src.isEmpty())
        return {};
    static const QRegularExpression checkPrefix(QStringLiteral("^CHECK\\s*\\("),
                                                QRegularExpression::CaseInsensitiveOption);
    if (checkPrefix.match(src).hasMatch() && src.endsWith(QLatin1Char(')')))
        return src;
    if (src.startsWith(QLatin1Char('(')) && src.endsWith(QLatin1Char(')')))
        return QStringLiteral("CHECK ") + src;
    return QStringLiteral("CHECK (%1)").arg(src);
}

} // namespace

bool populateFirebirdExtendedObjectDetails(Database &db,
                                           const ConnectionProfile &profile,
                                           const CatalogNode &node,
                                           const Cancellation &cancel,
                                           CatalogObjectDetails &details) {
    if (profile.driver != DatabaseKind::Firebird)
        return false;
    const QString name = node.object.isEmpty() ? node.name : node.object;
    if (name.isEmpty())
        return false;
    const QString qName = fbQuote(name);
    const QString nameLit = fbSqlLit(name);

    if (node.kind == QLatin1String("domain")) {
        const QString sql =
            QStringLiteral("SELECT TRIM(TRAILING FROM f.RDB$FIELD_NAME), ") +
            design::firebirdFieldTypeSql() +
            QStringLiteral(", COALESCE(f.RDB$NULL_FLAG, 0), "
                           "TRIM(TRAILING FROM CAST(SUBSTRING(f.RDB$DEFAULT_SOURCE FROM 1 FOR 4000) AS VARCHAR(4000))), "
                           "TRIM(TRAILING FROM CAST(SUBSTRING(f.RDB$VALIDATION_SOURCE FROM 1 FOR 4000) AS VARCHAR(4000))), "
                           "TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME), "
                           "TRIM(TRAILING FROM co.RDB$COLLATION_NAME), "
                           "TRIM(TRAILING FROM CAST(SUBSTRING(f.RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
                           "FROM RDB$FIELDS f "
                           "LEFT JOIN RDB$TYPES t ON t.RDB$TYPE = f.RDB$FIELD_TYPE AND t.RDB$FIELD_NAME = 'RDB$FIELD_TYPE' "
                           "LEFT JOIN RDB$CHARACTER_SETS cs ON cs.RDB$CHARACTER_SET_ID = f.RDB$CHARACTER_SET_ID "
                           "LEFT JOIN RDB$COLLATIONS co ON co.RDB$CHARACTER_SET_ID = f.RDB$CHARACTER_SET_ID "
                           "AND co.RDB$COLLATION_ID = f.RDB$COLLATION_ID "
                           "WHERE TRIM(TRAILING FROM f.RDB$FIELD_NAME) = ") + nameLit;
        try {
            const auto res = runFbQuery(db, sql, cancel);
            if (!res.error.isEmpty()) {
                details.warning = res.error;
                return false;
            }
            if (res.rows.isEmpty())
                return false;
            const auto &row = res.rows.front();
            const QString baseType = row.value(1).toString().trimmed();
            const bool notNull = row.value(2).toInt() != 0;
            const QString defaultSrc = normalizeDefaultSource(row.value(3).toString());
            const QString checkSrc = normalizeCheckSource(row.value(4).toString());
            const QString charset = row.value(5).toString().trimmed();
            const QString collation = row.value(6).toString().trimmed();
            const QString comment = row.value(7).toString().trimmed();

            if (!baseType.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("基础类型")), baseType};
            details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("允许为空")),
                                                          notNull ? quesail::trText(QStringLiteral("否"))
                                                                  : quesail::trText(QStringLiteral("是"))};
            if (!defaultSrc.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("默认值")), defaultSrc};
            if (!checkSrc.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("检查约束")), checkSrc};
            if (!charset.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("字符集")), charset};
            if (!collation.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("排序规则")), collation};
            if (!comment.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("注释")), comment};

            const bool isStringLike = baseType.startsWith(QLatin1String("CHAR"), Qt::CaseInsensitive) ||
                                      baseType.startsWith(QLatin1String("VARCHAR"), Qt::CaseInsensitive) ||
                                      baseType.startsWith(QLatin1String("BLOB SUB_TYPE TEXT"), Qt::CaseInsensitive);
            QString ddl = QStringLiteral("CREATE DOMAIN %1 AS %2").arg(qName, baseType.isEmpty() ? QStringLiteral("VARCHAR(64)") : baseType);
            if (isStringLike && !charset.isEmpty() && !baseType.contains(QLatin1String("CHARACTER SET"), Qt::CaseInsensitive))
                ddl += QStringLiteral(" CHARACTER SET %1").arg(charset);
            if (!defaultSrc.isEmpty())
                ddl += QStringLiteral("\n  DEFAULT %1").arg(defaultSrc);
            if (notNull)
                ddl += QStringLiteral("\n  NOT NULL");
            if (!checkSrc.isEmpty())
                ddl += QStringLiteral("\n  %1").arg(checkSrc);
            if (isStringLike && !collation.isEmpty())
                ddl += QStringLiteral("\n  COLLATE %1").arg(collation);
            ddl += QLatin1Char(';');

            QStringList lines{ddl};
            appendCommentIfPresent(lines, QStringLiteral("DOMAIN"), qName, comment);
            details.sql = lines.join(QLatin1Char('\n'));
            return true;
        } catch (const std::exception &e) {
            details.warning = QString::fromUtf8(e.what());
            return false;
        }
    }

    if (node.kind == QLatin1String("exception")) {
        const QString sql =
            QStringLiteral("SELECT TRIM(TRAILING FROM RDB$EXCEPTION_NAME), "
                           "TRIM(TRAILING FROM RDB$MESSAGE), "
                           "TRIM(TRAILING FROM CAST(SUBSTRING(RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
                           "FROM RDB$EXCEPTIONS WHERE TRIM(TRAILING FROM RDB$EXCEPTION_NAME) = ") + nameLit;
        try {
            const auto res = runFbQuery(db, sql, cancel);
            if (!res.error.isEmpty()) {
                details.warning = res.error;
                return false;
            }
            if (res.rows.isEmpty())
                return false;
            const auto &row = res.rows.front();
            const QString msg = row.value(1).toString().trimmed();
            const QString comment = row.value(2).toString().trimmed();

            if (!msg.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("异常消息")), msg};
            if (!comment.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("注释")), comment};

            QStringList lines{
                QStringLiteral("CREATE OR ALTER EXCEPTION %1 %2;").arg(qName, fbSqlLit(msg))
            };
            appendCommentIfPresent(lines, QStringLiteral("EXCEPTION"), qName, comment);
            details.sql = lines.join(QLatin1Char('\n'));
            return true;
        } catch (const std::exception &e) {
            details.warning = QString::fromUtf8(e.what());
            return false;
        }
    }

    if (node.kind == QLatin1String("collation")) {
        const QString sql =
            QStringLiteral("SELECT TRIM(TRAILING FROM co.RDB$COLLATION_NAME), "
                           "TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME), "
                           "TRIM(TRAILING FROM base_co.RDB$COLLATION_NAME), "
                           "COALESCE(co.RDB$COLLATION_ATTRIBUTES, 0), "
                           "co.RDB$SPECIFIC_ATTRIBUTES, "
                           "co.RDB$DESCRIPTION, "
                           "COALESCE(co.RDB$SYSTEM_FLAG, 0) "
                           "FROM RDB$COLLATIONS co "
                           "LEFT JOIN RDB$CHARACTER_SETS cs ON cs.RDB$CHARACTER_SET_ID = co.RDB$CHARACTER_SET_ID "
                           "LEFT JOIN RDB$COLLATIONS base_co ON base_co.RDB$CHARACTER_SET_ID = co.RDB$CHARACTER_SET_ID "
                           "AND base_co.RDB$COLLATION_ID = co.RDB$BASE_COLLATION_ID "
                           "WHERE TRIM(TRAILING FROM co.RDB$COLLATION_NAME) = ") + nameLit;
        try {
            const auto res = runFbQuery(db, sql, cancel);
            if (!res.error.isEmpty()) {
                details.warning = res.error;
                return false;
            }
            if (res.rows.isEmpty())
                return false;
            const auto &row = res.rows.front();
            const QString charset = row.value(1).toString().trimmed();
            const QString baseCollation = row.value(2).toString().trimmed();
            const int attrs = row.value(3).toInt();
            const QString specific = row.value(4).toString().trimmed();
            const QString comment = row.value(5).toString().trimmed();
            const bool isSystem = row.value(6).toInt() != 0;

            details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("来源")),
                                                          isSystem ? quesail::trText(QStringLiteral("系统内置"))
                                                                   : quesail::trText(QStringLiteral("用户自定义"))};
            if (!charset.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("字符集")), charset};
            if (!baseCollation.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("基础排序规则")), baseCollation};
            if (!specific.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("附加属性")), specific};
            if (!comment.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("注释")), comment};

            QString ddl = QStringLiteral("CREATE COLLATION %1 FOR %2")
                              .arg(qName, charset.isEmpty() ? QStringLiteral("UTF8") : charset);
            if (!baseCollation.isEmpty())
                ddl += QStringLiteral(" FROM %1").arg(baseCollation);
            if (attrs & 1)
                ddl += QStringLiteral(" PAD SPACE");
            if (attrs & 2)
                ddl += QStringLiteral(" CASE INSENSITIVE");
            if (attrs & 4)
                ddl += QStringLiteral(" ACCENT INSENSITIVE");
            if (!specific.isEmpty())
                ddl += QStringLiteral(" '%1'").arg(specific);
            ddl += QLatin1Char(';');
            QStringList lines;
            if (isSystem)
                lines << quesail::trText(QStringLiteral("-- Firebird 内置排序规则（只读）"));
            lines << ddl;
            appendCommentIfPresent(lines, QStringLiteral("COLLATION"), qName, comment);
            details.sql = lines.join(QLatin1Char('\n'));
            return true;
        } catch (const std::exception &e) {
            details.warning = QString::fromUtf8(e.what());
            return false;
        }
    }

    if (node.kind == QLatin1String("characterSet")) {
        const QString sql =
            QStringLiteral("SELECT TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME), "
                           "cs.RDB$CHARACTER_SET_ID, "
                           "TRIM(TRAILING FROM cs.RDB$DEFAULT_COLLATE_NAME), "
                           "cs.RDB$BYTES_PER_CHARACTER, "
                           "TRIM(TRAILING FROM CAST(SUBSTRING(cs.RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))), "
                           "(SELECT COUNT(*) FROM RDB$COLLATIONS c WHERE c.RDB$CHARACTER_SET_ID = cs.RDB$CHARACTER_SET_ID) "
                           "FROM RDB$CHARACTER_SETS cs "
                           "WHERE TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME) = ") + nameLit;
        try {
            const auto res = runFbQuery(db, sql, cancel);
            if (!res.error.isEmpty()) {
                details.warning = res.error;
                return false;
            }
            if (res.rows.isEmpty())
                return false;
            const auto &row = res.rows.front();
            const QString charsetId = row.value(1).toString().trimmed();
            const QString defaultCollation = row.value(2).toString().trimmed();
            const QString bytesPerChar = row.value(3).toString().trimmed();
            const QString comment = row.value(4).toString().trimmed();
            const QString collationCount = row.value(5).toString().trimmed();

            if (!charsetId.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("字符集编号")), charsetId};
            if (!defaultCollation.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("默认排序规则")), defaultCollation};
            if (!bytesPerChar.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("每字符最大字节数")), bytesPerChar};
            if (!collationCount.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("排序规则数")), collationCount};
            if (!comment.isEmpty())
                details.properties << QPair<QString, QString>{quesail::trText(QStringLiteral("注释")), comment};

            QStringList lines;
            lines << quesail::trText(QStringLiteral("-- Firebird 内置字符集（只读）"));
            if (!defaultCollation.isEmpty())
                lines << quesail::trText(QStringLiteral("-- 默认排序规则：%1")).arg(defaultCollation);
            if (!bytesPerChar.isEmpty())
                lines << quesail::trText(QStringLiteral("-- 每字符最大字节数：%1")).arg(bytesPerChar);
            lines << quesail::trText(QStringLiteral("-- 示例：CHARACTER SET %1")).arg(name);
            details.sql = lines.join(QLatin1Char('\n'));
            return true;
        } catch (const std::exception &e) {
            details.warning = QString::fromUtf8(e.what());
            return false;
        }
    }

    return false;
}

QString decodeFirebirdTriggerEvent(int type) {
    if (type <= 0)
        return {};
    if (type == 8192) return QStringLiteral("ON CONNECT");
    if (type == 8193) return QStringLiteral("ON DISCONNECT");
    if (type == 8194) return QStringLiteral("ON TRANSACTION START");
    if (type == 8195) return QStringLiteral("ON TRANSACTION COMMIT");
    if (type == 8196) return QStringLiteral("ON TRANSACTION ROLLBACK");
    if (type >= 16384) return decodeFirebirdTriggerType(type).eventLabel;
    const int t = type + 1;
    const QString timing = (t & 1) ? QStringLiteral("AFTER") : QStringLiteral("BEFORE");
    QStringList events;
    const auto addSlot = [&](int slot) {
        if (slot == 1 && !events.contains(QStringLiteral("INSERT")))
            events << QStringLiteral("INSERT");
        else if (slot == 2 && !events.contains(QStringLiteral("UPDATE")))
            events << QStringLiteral("UPDATE");
        else if (slot == 3 && !events.contains(QStringLiteral("DELETE")))
            events << QStringLiteral("DELETE");
    };
    addSlot((t >> 1) & 3);
    addSlot((t >> 3) & 3);
    addSlot((t >> 5) & 3);
    return events.isEmpty() ? timing : (timing + QLatin1Char(' ') + events.join(QStringLiteral(" OR ")));
}

QString buildFirebirdSetStatisticsIndexSql(const QString &indexName) {
    return QStringLiteral("SET STATISTICS INDEX %1").arg(fbQuote(indexName));
}

} // namespace quesail
