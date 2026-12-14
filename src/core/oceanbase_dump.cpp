#include "quesail/oceanbase_dump.hpp"
#include "quesail/i18n.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/mysql_event_design.hpp"
#include <QMap>
#include <QSet>
#include <QVersionNumber>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel) {
    if (cancel->load()) fail("转储已停止。");
    const auto rows = db.execute(sql, {50000, 32*1024*1024, 1024*1024}, cancel);
    if (rows.cancelled || cancel->load()) fail("转储已停止。");
    if (!rows.error.isEmpty()) fail(rows.error);
    if (rows.truncated || rows.cellTruncated) fail("OceanBase 对象目录超出完整转储上限。");
    return rows;
}

QString viewDefinition(Database& db, const QString& relation, bool materialized, const Cancellation& cancel) {
    const auto rows = read(db, (materialized ? QString("SHOW CREATE TABLE ") : "SHOW CREATE VIEW ") + relation, cancel);
    const auto column = rows.columns.indexOf("Create View");
    if (rows.rows.size() != 1 || column < 0) fail(quesail::trText(QStringLiteral("无法读取 OceanBase 视图定义：%1")).arg(relation));
    const auto ddl = rows.rows.front().value(column).toString().trimmed();
    if (ddl.isEmpty() || (materialized && !ddl.startsWith("CREATE MATERIALIZED VIEW ", Qt::CaseInsensitive)))
        fail(quesail::trText(QStringLiteral("无法确认 OceanBase 物化视图定义：%1")).arg(relation));
    return ddl.endsWith(';') ? ddl : ddl + ';';
}
} // namespace

OceanBaseDumpObjects readOceanBaseDumpObjects(Database& db, const ConnectionProfile& profile, const Cancellation& cancel) {
    OceanBaseDumpObjects dump;
    const auto version = db.serverVersion();
    dump.events = supportsMysqlEventServer(DatabaseKind::OceanBase, version);
    if (!dump.events) dump.definitions = "\n-- Scheduled events are unavailable on this OceanBase server version.\n";
    const auto nativeVersion = QVersionNumber::fromString(distributedMySqlVersionNumber(DatabaseKind::OceanBase, version));
    if (!nativeVersion.isNull() && nativeVersion < QVersionNumber(4,3)) return dump;

    const auto database = profile.database;
    const auto qualified = [&](const QString& name) {
        return quoteIdentifier(database, profile.driver) + '.' + quoteIdentifier(name, profile.driver);
    };
    const auto settings = read(db, "SELECT @@lower_case_table_names", cancel);
    const auto normalized = [&](const QString& name) {
        return settings.rows.value(0).value(0).toInt() ? name.toCaseFolded() : name;
    };
    const auto ignore = [&](const QString& name) {
        if (!name.isEmpty()) dump.ignoredTables << database + '.' + name;
    };
    QMap<QString, QString> views;
    QHash<QString, QString> containers;
    QSet<QString> materialized;
    const auto inventory = read(db, "SELECT MVIEW_NAME,CONTAINER_NAME FROM oceanbase.DBA_MVIEWS "
                                    "WHERE BINARY OWNER=BINARY DATABASE()", cancel);
    for (const auto& row : inventory.rows) {
        const auto name = row.value(0).toString();
        if (name.isEmpty()) fail("OceanBase 返回了空的物化视图名称。");
        const auto key = normalized(name);
        materialized.insert(key);
        views.insert(key, name);
        const auto container = row.value(1).toString();
        if (!container.isEmpty()) containers.insert(normalized(container), key);
        ignore(container);
    }

    // Default logs can be recreated without exporting server-managed rows.
    // A custom filtered/purge configuration cannot be recovered from this
    // catalog alone, so do not silently produce an incomplete dump.
    QHash<QString, QString> viewLogs;
    const auto logs = read(db, "SELECT MASTER,LOG_TABLE,ROWIDS,PRIMARY_KEY,OBJECT_ID,FILTER_COLUMNS,"
        "SEQUENCE,INCLUDE_NEW_VALUES,PURGE_ASYNCHRONOUS,PURGE_DEFERRED,COMMIT_SCN_BASED,STAGING_LOG,PURGE_DOP "
        "FROM oceanbase.DBA_MVIEW_LOGS WHERE BINARY LOG_OWNER=BINARY DATABASE()", cancel);
    for (const auto& row : logs.rows) {
        const auto master = row.value(0).toString();
        const auto log = row.value(1).toString();
        const auto flag = [&](int i) { return row.value(i).toString() == "YES"; };
        if (master.isEmpty() || log.isEmpty() || flag(2) || !flag(3) || flag(4) || flag(5) ||
            !flag(6) || !flag(7) || flag(8) || flag(9) || !flag(10) || flag(11) || row.value(12).toInt() != 1)
            fail(quesail::trText(QStringLiteral("无法完整转储自定义物化视图日志：%1")).arg(master));
        ignore(log);
        viewLogs.insert(normalized(master), "CREATE MATERIALIZED VIEW LOG ON " + qualified(master) + ";\n");
    }
    if (materialized.isEmpty() && viewLogs.isEmpty()) return dump;

    for (const auto& row : read(db, "SELECT TABLE_NAME FROM information_schema.VIEWS "
                                    "WHERE BINARY TABLE_SCHEMA=BINARY DATABASE()", cancel).rows) {
        const auto name = row.value(0).toString();
        if (!name.isEmpty()) views.insert(normalized(name), name);
    }
    for (const auto& name : views) ignore(name);
    dump.ignoredTables.removeDuplicates();

    // A dependency may be represented by the logical view, the physical
    // container, or both. Restore each logical object exactly once.
    QHash<QString, QSet<QString>> prerequisites;
    QHash<QString, QStringList> dependents;
    if (views.size() > 1) {
        const auto links = read(db, "SELECT VIEW_NAME,TABLE_NAME FROM information_schema.VIEW_TABLE_USAGE "
            "WHERE BINARY VIEW_SCHEMA=BINARY DATABASE() AND BINARY TABLE_SCHEMA=BINARY DATABASE()", cancel);
        for (const auto& row : links.rows) {
            const auto from = normalized(row.value(0).toString());
            const auto object = normalized(row.value(1).toString());
            const auto to = containers.value(object, object);
            if (!views.contains(from) || !views.contains(to) || (from == to && containers.contains(object)))
                continue;
            if (!prerequisites[from].contains(to)) {
                prerequisites[from].insert(to);
                dependents[to] << from;
            }
        }
    }
    QStringList ready;
    for (auto view = views.cbegin(); view != views.cend(); ++view)
        if (prerequisites.value(view.key()).isEmpty()) ready << view.key();
    QStringList definitionOrder;
    for (qsizetype index = 0; index < ready.size(); ++index) {
        const auto key = ready.at(index);
        definitionOrder << key;
        for (const auto& dependent : dependents.value(key)) {
            auto& required = prerequisites[dependent];
            required.remove(key);
            if (required.isEmpty()) ready << dependent;
        }
    }
    if (definitionOrder.size() != views.size()) fail("OceanBase 视图存在循环依赖，无法完整转储。");

    dump.definitions += "\n-- Restore in a database with the original name for qualified view references.\n"
                        "-- OceanBase rebuilds materialized view rows and internal logs from the restored data.\n"
                        "SET @quesail_saved_view_charset=@@character_set_client, "
                        "@quesail_saved_view_collation=@@collation_connection;\n"
                        "SET character_set_client=utf8mb4, collation_connection=utf8mb4_bin;\n";
    for (const auto& master : viewLogs.keys())
        if (!views.contains(master)) dump.definitions += viewLogs.take(master).toUtf8();
    for (const auto& key : definitionOrder) {
        dump.definitions += (viewDefinition(db, qualified(views.value(key)), materialized.contains(key), cancel) + '\n').toUtf8();
        if (viewLogs.contains(key)) dump.definitions += viewLogs.take(key).toUtf8();
        if (dump.definitions.size() > 32*1024*1024) fail("OceanBase 视图定义超出完整转储上限。");
    }
    dump.definitions += "SET character_set_client=@quesail_saved_view_charset, "
                        "collation_connection=@quesail_saved_view_collation;\n";
    return dump;
}

QString oceanBaseOracleSourceSql(const QString& owner, const QString& objectName,
                                 const QString& objectType) {
    static const QSet<QString> kAllowedTypes{
        QStringLiteral("PROCEDURE"), QStringLiteral("FUNCTION"),
        QStringLiteral("PACKAGE"), QStringLiteral("PACKAGE BODY"),
        QStringLiteral("TRIGGER"), QStringLiteral("TYPE"), QStringLiteral("TYPE BODY")
    };
    QString typeUpper = objectType.simplified().toUpper();
    if (!kAllowedTypes.contains(typeUpper))
        typeUpper = QStringLiteral("PROCEDURE");

    QString cleanOwner = owner.trimmed().toUpper();
    QString cleanName = objectName.trimmed().toUpper();
    cleanOwner.replace(QLatin1Char('\''), QStringLiteral("''"));
    cleanName.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("SELECT TEXT FROM ALL_SOURCE WHERE OWNER = '%1' AND NAME = '%2' AND TYPE = '%3' ORDER BY LINE")
        .arg(cleanOwner, cleanName, typeUpper);
}

QString oceanBaseSafeClobSelectExpr(const QString& columnName, DatabaseKind kind, int maxChars) {
    const QString quoted = quoteIdentifier(columnName, kind);
    const int clamped = qBound(64, maxChars, 32767);
    if (kind == DatabaseKind::OceanBaseOracle)
        return QStringLiteral("DBMS_LOB.SUBSTR(%1, %2, 1) AS %1").arg(quoted).arg(clamped);
    if (kind == DatabaseKind::OceanBase)
        return QStringLiteral("LEFT(%1, %2) AS %1").arg(quoted).arg(clamped);
    return quoted;
}

std::optional<ConnectionProfile> parseObClientCommand(const QString& commandLine, QString* error) {
    if (error)
        error->clear();
    const QString trimmed = commandLine.trimmed();
    if (trimmed.isEmpty()) {
        if (error)
            *error = QStringLiteral("obclient 连接命令不能为空");
        return std::nullopt;
    }

    QStringList tokens;
    QString cur;
    QChar quote;
    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed.at(i);
        if (!quote.isNull()) {
            if (ch == quote)
                quote = QChar();
            else
                cur.append(ch);
            continue;
        }
        if (ch == QLatin1Char('\'') || ch == QLatin1Char('"')) {
            quote = ch;
            continue;
        }
        if (ch.isSpace()) {
            if (!cur.isEmpty()) {
                tokens.append(cur);
                cur.clear();
            }
            continue;
        }
        cur.append(ch);
    }
    if (!cur.isEmpty())
        tokens.append(cur);

    if (tokens.isEmpty()) {
        if (error)
            *error = QStringLiteral("未识别到有效连接参数");
        return std::nullopt;
    }

    int startIdx = 0;
    const QString firstLower = tokens.first().toLower();
    if (firstLower.endsWith(QStringLiteral("obclient")) ||
        firstLower.endsWith(QStringLiteral("obclient.exe")) ||
        firstLower.endsWith(QStringLiteral("mysql")) ||
        firstLower.endsWith(QStringLiteral("mysql.exe"))) {
        startIdx = 1;
    }

    ConnectionProfile profile;
    profile.driver = DatabaseKind::OceanBase;
    profile.host.clear();
    profile.port = 2881;
    profile.tls = false;

    for (int i = startIdx; i < tokens.size(); ++i) {
        const QString& tok = tokens.at(i);
        auto takeVal = [&](const QString& inlineVal) -> QString {
            if (!inlineVal.isEmpty())
                return inlineVal;
            if (i + 1 < tokens.size())
                return tokens.at(++i);
            return {};
        };
        if (tok.startsWith(QStringLiteral("--host="))) {
            profile.host = tok.mid(7).trimmed();
        } else if (tok == QLatin1String("--host") && i + 1 < tokens.size()) {
            profile.host = tokens.at(++i).trimmed();
        } else if (tok.startsWith(QStringLiteral("-h"))) {
            profile.host = takeVal(tok.mid(2)).trimmed();
        } else if (tok.startsWith(QStringLiteral("--port=")) || tok == QLatin1String("--port") ||
                   tok.startsWith(QStringLiteral("-P"))) {
            const QString pStr = tok.startsWith(QStringLiteral("--port="))
                ? tok.mid(7)
                : (tok == QLatin1String("--port") ? takeVal({}) : takeVal(tok.mid(2)));
            bool ok = false;
            const int port = pStr.trimmed().toInt(&ok);
            if (!ok || port < 1 || port > 65535) {
                if (error)
                    *error = quesail::trText(QStringLiteral("obclient 端口号无效：%1")).arg(pStr);
                return std::nullopt;
            }
            profile.port = port;
        } else if (tok.startsWith(QStringLiteral("--user="))) {
            profile.user = tok.mid(7).trimmed();
        } else if (tok == QLatin1String("--user") && i + 1 < tokens.size()) {
            profile.user = tokens.at(++i).trimmed();
        } else if (tok.startsWith(QStringLiteral("-u"))) {
            profile.user = takeVal(tok.mid(2)).trimmed();
        } else if (tok.startsWith(QStringLiteral("--database="))) {
            profile.database = tok.mid(11).trimmed();
        } else if (tok == QLatin1String("--database") && i + 1 < tokens.size()) {
            profile.database = tokens.at(++i).trimmed();
        } else if (tok.startsWith(QStringLiteral("-D"))) {
            profile.database = takeVal(tok.mid(2)).trimmed();
        } else if (tok.startsWith(QStringLiteral("--ssl-mode="), Qt::CaseInsensitive)) {
            const QString mode = tok.mid(11).trimmed().toUpper();
            if (mode == QLatin1String("REQUIRED") || mode == QLatin1String("VERIFY_CA") ||
                mode == QLatin1String("VERIFY_IDENTITY")) {
                profile.tls = true;
            }
        } else if (tok == QLatin1String("--ssl")) {
            profile.tls = true;
        }
    }

    if (profile.host.isEmpty()) {
        if (error)
            *error = QStringLiteral("obclient 命令缺少 -h 主机地址参数");
        return std::nullopt;
    }
    if (profile.user.contains(QStringLiteral("@oracle"), Qt::CaseInsensitive))
        profile.driver = DatabaseKind::OceanBaseOracle;
    return profile;
}

QString buildOceanBaseOracleRoutineSearchSql(const QString& ownerSchema,
                                             const QString& nameFilter) {
    QString own = ownerSchema.trimmed().toUpper();
    QString pat = nameFilter.trimmed().toUpper();
    own.replace(QLatin1Char('\''), QStringLiteral("''"));
    pat.replace(QLatin1Char('\''), QStringLiteral("''"));
    pat.replace(QLatin1Char('%'), QStringLiteral("\\%"));
    pat.replace(QLatin1Char('_'), QStringLiteral("\\_"));
    QString sql = QStringLiteral(
        "SELECT OWNER, OBJECT_NAME, OBJECT_TYPE, STATUS "
        "FROM ALL_OBJECTS "
        "WHERE OBJECT_TYPE IN ('PROCEDURE', 'FUNCTION', 'PACKAGE') ");
    if (!own.isEmpty())
        sql += QStringLiteral("AND OWNER = '%1' ").arg(own);
    if (!pat.isEmpty())
        sql += QStringLiteral("AND UPPER(OBJECT_NAME) LIKE '%%1%' ESCAPE '\\' ").arg(pat);
    sql += QStringLiteral("ORDER BY OWNER, OBJECT_NAME");
    return sql;
}

QString formatOceanBaseDiagnosticSummary(const OceanBaseQueryDiagnosticRecord& rec) {
    const QString trace = rec.traceId.trimmed().isEmpty() ? QStringLiteral("-") : rec.traceId.trimmed();
    const QString summary = rec.statusSummary.trimmed().isEmpty() ? QStringLiteral("OK") : rec.statusSummary.trimmed();
    return QStringLiteral("[%1] trace=%2 | rows=%3 | time=%4 ms")
        .arg(summary, trace)
        .arg(qMax<qint64>(0, rec.rowCount))
        .arg(qMax<qint64>(0, rec.elapsedMs));
}

bool oceanBaseSupportsDbmsOutput(const QString& serverErrorText) {
    const QString lower = serverErrorText.trimmed().toLower();
    if (lower.isEmpty())
        return true;
    if (lower.contains(QLatin1String("dbms_output")) &&
        (lower.contains(QLatin1String("not supported")) ||
         lower.contains(QLatin1String("does not exist")) ||
         lower.contains(QLatin1String("ora-00904")) ||
         lower.contains(QLatin1String("ora-06550"))))
        return false;
    return true;
}

QString buildOceanBaseDatabaseSizeFallbackSql(const QString& databaseName) {
    QString db = databaseName.trimmed();
    db.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (db.isEmpty()) {
        return QStringLiteral(
            "SELECT DATABASE_NAME, SUM(DATA_SIZE) AS TOTAL_BYTES "
            "FROM oceanbase.CDB_OB_TABLET_REPLICAS GROUP BY DATABASE_NAME;");
    }
    return QStringLiteral(
        "SELECT DATABASE_NAME, SUM(DATA_SIZE) AS TOTAL_BYTES "
        "FROM oceanbase.CDB_OB_TABLET_REPLICAS "
        "WHERE DATABASE_NAME = '%1' GROUP BY DATABASE_NAME;")
        .arg(db);
}

QString formatOceanBaseDecimalPreservingScale(const QString& rawDecimalText) {
    const QString s = rawDecimalText.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    return s;
}

QString buildOceanBaseOraclePartitionsSql(const QString& owner,
                                          const QString& tableName,
                                          bool fallbackToUserViews) {
    QString tbl = tableName.trimmed().toUpper();
    if (tbl.isEmpty() || tbl.contains(QChar::Null))
        return {};
    tbl.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (fallbackToUserViews || owner.trimmed().isEmpty()) {
        return QStringLiteral(
            "SELECT PARTITION_NAME, PARTITION_POSITION, HIGH_VALUE, TABLESPACE_NAME "
            "FROM USER_TAB_PARTITIONS "
            "WHERE TABLE_NAME = '%1' "
            "ORDER BY PARTITION_POSITION;")
            .arg(tbl);
    }
    QString own = owner.trimmed().toUpper();
    own.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT PARTITION_NAME, PARTITION_POSITION, HIGH_VALUE, TABLESPACE_NAME "
        "FROM ALL_TAB_PARTITIONS "
        "WHERE TABLE_OWNER = '%1' AND TABLE_NAME = '%2' "
        "ORDER BY PARTITION_POSITION;")
        .arg(own, tbl);
}
}
