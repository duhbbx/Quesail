#include "quesail/cassandra_dba.hpp"
#include "quesail/cql_schema_export.hpp"
#include "quesail/dump_config.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"

#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryFile>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult read(Database& database, const QString& sql, QueryLimits limits, const Cancellation& cancel) {
    if (cancel->load()) fail("操作已停止。");
    const auto result = database.execute(sql, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("键空间定义超出导出上限。");
    return result;
}

QUuid schemaVersion(Database& database, const Cancellation& cancel) {
    const auto version = QUuid(read(database, "SELECT schema_version FROM system.local",
                                  {2,4096,256}, cancel).rows.value(0).value(0).toString());
    if (version.isNull()) fail("未能确认 CQL 目录版本。");
    return version;
}
}

QString cqlCopyDefinition(const ConnectionProfile& profile, const CatalogNode& node, const QString& ddl,
                          const QString& target) {
    if (!isCqlFamily(profile.driver) || target.toUtf8().size()>48 ||
        target.contains(QChar(0)) || node.schema.isEmpty() || isSystemKeyspace(node.schema))
        fail("请选择有效的 CQL 复制目标。");
    const auto bytes=ddl.toUtf8();
    auto parsed=sql::lex(bytes.toStdString(),scriptDialect(profile.driver));
    if (!parsed.diagnostics.empty()) fail("原建表定义无法解析。");
    auto& tokens=parsed.tokens;
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token) {
        return token.kind==sql::TokenKind::Comment;
    }),tokens.end());
    const auto value=[&](size_t index) {
        return index<tokens.size() ? QString::fromUtf8(bytes.mid(tokens[index].begin,tokens[index].end-tokens[index].begin)) : QString{};
    };
    const auto identifierText=[](QString word) {
        return word.startsWith('"') ? word.mid(1,word.size()-2).replace("\"\"","\"") : word.toLower();
    };
    if (value(0).toUpper()!="CREATE" || value(1).toUpper()!="TABLE") fail("源对象没有可复制的 CREATE TABLE 定义。");
    size_t index=2;
    if (value(index).toUpper()=="IF" && value(index+1).toUpper()=="NOT" && value(index+2).toUpper()=="EXISTS")
        index+=3;
    auto source=identifierText(value(index++));
    if (value(index)==".") {
        if (source!=node.schema) fail("CQL 建表定义的键空间已改变。");
        ++index;
        source=identifierText(value(index++));
    }
    if (source!=node.object || value(index)!="(") fail("CQL 建表定义与源表不符。");
    for (size_t i=index; i+1<tokens.size(); ++i)
        if (value(i)==";") fail("CQL 建表定义包含额外语句。");
    return "CREATE TABLE "+quoteIdentifier(node.schema,profile.driver)+"."+
        quoteIdentifier(target.isEmpty() ? node.object : target,profile.driver)+
        " "+QString::fromUtf8(bytes.mid(tokens[index].begin)).trimmed();
}

QString exportCqlSchema(const ConnectionProfile& profile, const CatalogNode& node, const QString& destination,
                        const TaskContext& task) {
    try {
        if (!isCqlFamily(profile.driver) || profile.http.enabled || node.kind != "schema" ||
            node.schema.isEmpty() || node.schema.contains(QChar(0)) || isSystemKeyspace(node.schema))
            return "请选择用户键空间。";
        if (destination.isEmpty() || QFileInfo::exists(destination)) return "请选择尚不存在的 CQL 文件。";
        if (task.cancel->load()) return "操作已停止。";

        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        // The generic CQL driver delegates access control to the server. This path submits only fixed metadata reads.
        target.readOnly = false;
        const auto database = connectDatabase(target);
        if (task.report) task.report({0, 0, TaskUnit::Items, "正在读取键空间结构"});
        const auto before = schemaVersion(*database, task.cancel);
        const auto quoted = quoteIdentifier(node.schema, profile.driver);
        const auto ddl = read(*database, "DESCRIBE KEYSPACE " + quoted, {10000,32 * 1024 * 1024,1048576}, task.cancel);
        const auto keyspace = ddl.columns.indexOf("keyspace_name"), type = ddl.columns.indexOf("type");
        const auto name = ddl.columns.indexOf("name"), create = ddl.columns.indexOf("create_statement");
        if (ddl.rows.isEmpty() || keyspace < 0 || type < 0 || name < 0 || create < 0)
            fail("服务器未返回可恢复的键空间结构。");
        const auto isSelected = [&](const QVariant& value) {
            return value.toString() == node.schema || value.toString() == quoted;
        };
        if (ddl.rows.front().value(type).toString() != "keyspace" || !isSelected(ddl.rows.front().value(name)))
            fail("服务器没有返回所选键空间的定义。");
        if (schemaVersion(*database, task.cancel) != before)
            fail("读取期间目录发生变化，请重新导出。");

        QTemporaryFile file(QFileInfo(destination).absolutePath() + "/.quesail-cql-schema-XXXXXX");
        if (!file.open() || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            return file.errorString();
        const auto write = [&](const QByteArray& bytes) {
            if (file.write(bytes) != bytes.size()) fail(file.errorString());
        };
        QVector<QPair<QString, QString>> orderedEntries;
        QSet<QString> exportedTypes;
        for (const auto& row : ddl.rows) {
            if (task.cancel->load()) return "操作已停止。";
            if (!isSelected(row.value(keyspace))) fail("服务器返回了键空间范围外的定义。");
            auto statement = row.value(create).toString().trimmed();
            if (statement.isEmpty() || statement.contains(QChar(0)))
                fail("服务器返回了不完整的 CQL 定义。");
            if (!statement.endsWith(';')) statement += ';';
            const QString objType = row.value(type).toString().trimmed().toLower();
            const QString objName = row.value(name).toString().trimmed();
            if (objType == QLatin1String("type"))
                exportedTypes.insert(objName.toLower());
            orderedEntries.append({objType, statement});
        }
        // Supplement any UDTs missing from DESCRIBE KEYSPACE output (older servers)
        QStringList udtWarnings;
        const auto udts = readCassandraUdts(*database, node.schema, task.cancel, udtWarnings);
        for (const auto& udt : udts) {
            if (!exportedTypes.contains(udt.name.toLower()) && !udt.fields.isEmpty()) {
                try {
                    orderedEntries.append({QStringLiteral("type"), buildCassandraCreateTypeSql(node.schema, udt.name, udt.fields)});
                } catch (const std::exception&) {
                }
            }
        }
        orderedEntries = orderCqlExportEntries(orderedEntries);
        write("-- Run against a cluster where the target keyspace is absent. Review replication settings before replay.\n\n");
        for (const auto& entry : orderedEntries) {
            if (task.cancel->load()) return "操作已停止。";
            write(entry.second.toUtf8());
            write("\n\n");
        }
        if (!file.flush()) return file.errorString();
        file.close();
        if (task.cancel->load()) return "操作已停止。";
        if (!file.rename(destination)) return file.errorString();
        file.setAutoRemove(false);
        if (task.report) task.report({ddl.rows.size(), ddl.rows.size(), TaskUnit::Items, "键空间结构已导出"});
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

namespace {
bool matchesAnyCqlPattern(const QStringList& patterns, const QString& tableName) {
    for (const QString& pat : patterns) {
        if (matchDumpWildcard(pat, tableName))
            return true;
    }
    return false;
}

QString cleanCqlWhereClause(QString raw) {
    raw = raw.trimmed();
    static const QRegularExpression kLeadingWhere(QStringLiteral("^WHERE\\s+"),
                                                  QRegularExpression::CaseInsensitiveOption);
    raw.remove(kLeadingWhere);
    raw = raw.trimmed();
    if (raw.contains(QChar(0)) || raw.contains(QLatin1Char(';')))
        fail(quesail::trText(QStringLiteral("CQL WHERE 过滤条件包含非法字符。")));
    return raw;
}

QString resolveCqlTableWhere(const QString& keyspace, const QString& table, const CqlDumpOptions& options) {
    const QString qualified = keyspace + QLatin1Char('.') + table;
    if (options.tableWhereClauses.contains(qualified)) {
        const QString w = cleanCqlWhereClause(options.tableWhereClauses.value(qualified));
        if (!w.isEmpty())
            return w;
    }
    if (options.tableWhereClauses.contains(table)) {
        const QString w = cleanCqlWhereClause(options.tableWhereClauses.value(table));
        if (!w.isEmpty())
            return w;
    }
    return cleanCqlWhereClause(options.globalWhereClause);
}

QString unquoteCqlIdentSimple(QString value) {
    value = value.trimmed();
    if (value.size() >= 2 && value.startsWith(QLatin1Char('"')) && value.endsWith(QLatin1Char('"')))
        return value.mid(1, value.size() - 2).replace(QStringLiteral("\"\""), QStringLiteral("\""));
    return value;
}

QString describeObjectTableName(const QString& objType, const QString& statement) {
    if (objType != QLatin1String("index") && objType != QLatin1String("trigger"))
        return {};
    static const QRegularExpression kOnTableRe(
        QStringLiteral(R"(\bON\s+(?:"(?:[^"]|"")*"|[A-Za-z0-9_]+)(?:\s*\.\s*("(?:[^"]|"")*"|[A-Za-z0-9_]+))?)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = kOnTableRe.match(statement);
    if (!m.hasMatch())
        return {};
    const QString tbl = m.captured(1).isEmpty() ? m.captured(0) : m.captured(1);
    return m.captured(1).isEmpty() ? QString{} : unquoteCqlIdentSimple(tbl);
}
} // namespace

QString buildCqlInsertJsonStatement(DatabaseKind driver, const QString& keyspace,
                                    const QString& table, const QString& rowJson) {
    QString escaped = rowJson;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("INSERT INTO %1.%2 JSON '%3';")
        .arg(quoteIdentifier(keyspace, driver),
             quoteIdentifier(table, driver),
             escaped);
}

QString exportCqlDumpSql(const ConnectionProfile& profile, const CatalogNode& node,
                         const QString& destination, const TaskContext& task,
                         const CqlDumpOptions& options) {
    try {
        if (!isCqlFamily(profile.driver) || profile.http.enabled)
            return quesail::trText(QStringLiteral("当前连接不支持 CQL 转储。"));
        if (destination.isEmpty() || QFileInfo::exists(destination))
            return quesail::trText(QStringLiteral("请选择尚不存在的 CQL 输出文件。"));
        if (task.cancel && task.cancel->load())
            return quesail::trText(QStringLiteral("操作已停止。"));

        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        target.readOnly = false;
        const auto database = connectDatabase(target);

        const bool singleTable = (node.kind == QLatin1String("table") && !node.object.trimmed().isEmpty());
        QStringList keyspaces;
        if (!node.schema.trimmed().isEmpty()) {
            const QString ks = node.schema.trimmed();
            if (ks.contains(QChar(0)) || isSystemKeyspace(ks))
                return quesail::trText(QStringLiteral("请选择用户键空间。"));
            keyspaces << ks;
        } else if (!node.database.trimmed().isEmpty() && !isSystemKeyspace(node.database.trimmed())) {
            keyspaces << node.database.trimmed();
        } else {
            const auto ksRows = read(*database, QStringLiteral("SELECT keyspace_name FROM system_schema.keyspaces"),
                                     {5000, 4 * 1024 * 1024, 1024}, task.cancel);
            for (const auto& row : ksRows.rows) {
                const QString ks = row.value(0).toString().trimmed();
                if (!ks.isEmpty() && !isSystemKeyspace(ks))
                    keyspaces << ks;
            }
            keyspaces.sort();
            if (keyspaces.isEmpty())
                fail(quesail::trText(QStringLiteral("未找到可导出的用户键空间。")));
        }

        QTemporaryFile file(QFileInfo(destination).absolutePath() + QStringLiteral("/.quesail-cql-dump-XXXXXX"));
        if (!file.open() || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            return file.errorString();
        const auto write = [&](const QByteArray& bytes) {
            if (file.write(bytes) != bytes.size())
                fail(file.errorString());
        };

        write("-- Quesail CQL dump (Apache Cassandra / ScyllaDB)\n"
              "-- Review keyspace replication settings before replaying into another cluster.\n\n");

        const int rowLimit = std::clamp(options.maxRowsPerTable, 1, 500000);
        qint64 exportedItems = 0;

        for (const QString& ks : keyspaces) {
            if (task.cancel && task.cancel->load())
                return quesail::trText(QStringLiteral("操作已停止。"));
            if (task.report)
                task.report({exportedItems, 0, TaskUnit::Items,
                             quesail::trText(QStringLiteral("正在导出键空间：%1")).arg(ks)});

            const QString quotedKs = quoteIdentifier(ks, profile.driver);
            if (options.includeStructure) {
                const auto before = schemaVersion(*database, task.cancel);
                const auto ddl = read(*database, QStringLiteral("DESCRIBE KEYSPACE ") + quotedKs,
                                      {10000, 32 * 1024 * 1024, 1048576}, task.cancel);
                const auto ksCol = ddl.columns.indexOf(QStringLiteral("keyspace_name"));
                const auto typeCol = ddl.columns.indexOf(QStringLiteral("type"));
                const auto nameCol = ddl.columns.indexOf(QStringLiteral("name"));
                const auto createCol = ddl.columns.indexOf(QStringLiteral("create_statement"));
                if (ddl.rows.isEmpty() || ksCol < 0 || typeCol < 0 || nameCol < 0 || createCol < 0)
                    fail(quesail::trText(QStringLiteral("服务器未返回可恢复的键空间结构。")));
                if (schemaVersion(*database, task.cancel) != before)
                    fail(quesail::trText(QStringLiteral("读取期间目录发生变化，请重新导出。")));

                QVector<QPair<QString, QString>> orderedEntries;
                QSet<QString> exportedTypes;
                const QString targetTable = node.object.trimmed();
                for (const auto& row : ddl.rows) {
                    if (task.cancel && task.cancel->load())
                        return quesail::trText(QStringLiteral("操作已停止。"));
                    const QString rowKs = row.value(ksCol).toString();
                    if (rowKs != ks && rowKs != quotedKs)
                        continue;
                    QString statement = row.value(createCol).toString().trimmed();
                    if (statement.isEmpty() || statement.contains(QChar(0)))
                        continue;
                    if (!statement.endsWith(QLatin1Char(';')))
                        statement += QLatin1Char(';');
                    const QString objType = row.value(typeCol).toString().trimmed().toLower();
                    const QString objName = unquoteCqlIdentSimple(row.value(nameCol).toString());
                    if (objType == QLatin1String("type"))
                        exportedTypes.insert(objName.toLower());
                    if (singleTable) {
                        const bool keep =
                            objType == QLatin1String("keyspace") ||
                            objType == QLatin1String("type") ||
                            (objType == QLatin1String("table") &&
                             objName.compare(targetTable, Qt::CaseInsensitive) == 0) ||
                            ((objType == QLatin1String("index") || objType == QLatin1String("trigger")) &&
                             describeObjectTableName(objType, statement).compare(targetTable, Qt::CaseInsensitive) == 0);
                        if (!keep)
                            continue;
                    }
                    orderedEntries.append({objType, statement});
                }
                QStringList udtWarnings;
                const auto udts = readCassandraUdts(*database, ks, task.cancel, udtWarnings);
                for (const auto& udt : udts) {
                    if (!exportedTypes.contains(udt.name.toLower()) && !udt.fields.isEmpty()) {
                        try {
                            orderedEntries.append({QStringLiteral("type"),
                                                   buildCassandraCreateTypeSql(ks, udt.name, udt.fields)});
                        } catch (const std::exception&) {
                        }
                    }
                }
                orderedEntries = orderCqlExportEntries(orderedEntries);
                for (const auto& entry : orderedEntries) {
                    if (task.cancel && task.cancel->load())
                        return quesail::trText(QStringLiteral("操作已停止。"));
                    write(entry.second.toUtf8());
                    write("\n\n");
                    ++exportedItems;
                }
            }

            if (options.includeData) {
                const auto tblRes = database->executeBound(
                    QStringLiteral("SELECT table_name FROM system_schema.tables WHERE keyspace_name = ?"),
                    {ks}, {5000, 8 * 1024 * 1024, 65536}, task.cancel);
                if (tblRes.cancelled || (task.cancel && task.cancel->load()))
                    return quesail::trText(QStringLiteral("操作已停止。"));
                if (!tblRes.error.isEmpty())
                    fail(tblRes.error);

                QStringList tables;
                for (const auto& row : tblRes.rows) {
                    const QString tbl = row.value(0).toString().trimmed();
                    if (tbl.isEmpty())
                        continue;
                    if (singleTable && tbl.compare(node.object.trimmed(), Qt::CaseInsensitive) != 0)
                        continue;
                    if (!options.includeTablePatterns.isEmpty() && !matchesAnyCqlPattern(options.includeTablePatterns, tbl))
                        continue;
                    if (!options.excludeTablePatterns.isEmpty() && matchesAnyCqlPattern(options.excludeTablePatterns, tbl))
                        continue;
                    tables << tbl;
                }
                tables.sort();

                QSet<QString> counterTables;
                const auto colRes = database->executeBound(
                    QStringLiteral("SELECT table_name, type FROM system_schema.columns WHERE keyspace_name = ?"),
                    {ks}, {50000, 16 * 1024 * 1024, 65536}, task.cancel);
                if (colRes.cancelled || (task.cancel && task.cancel->load()))
                    return quesail::trText(QStringLiteral("操作已停止。"));
                if (colRes.error.isEmpty()) {
                    for (const auto& row : colRes.rows) {
                        if (row.value(1).toString().trimmed().compare(QLatin1String("counter"), Qt::CaseInsensitive) == 0)
                            counterTables.insert(row.value(0).toString().trimmed().toLower());
                    }
                }

                for (const QString& tbl : tables) {
                    if (task.cancel && task.cancel->load())
                        return quesail::trText(QStringLiteral("操作已停止。"));
                    const QString qTbl = quoteIdentifier(tbl, profile.driver);
                    if (counterTables.contains(tbl.toLower())) {
                        write(QStringLiteral("-- Skipped data for counter table %1.%2 (CQL counter tables do not support INSERT).\n\n")
                                  .arg(quotedKs, qTbl).toUtf8());
                        continue;
                    }
                    const QString where = resolveCqlTableWhere(ks, tbl, options);
                    QString selectSql = QStringLiteral("SELECT JSON * FROM %1.%2").arg(quotedKs, qTbl);
                    if (!where.isEmpty()) {
                        selectSql += QStringLiteral(" WHERE ") + where;
                        if (!where.contains(QStringLiteral("ALLOW FILTERING"), Qt::CaseInsensitive))
                            selectSql += QStringLiteral(" ALLOW FILTERING");
                    }
                    const auto data = database->execute(
                        selectSql, {rowLimit, 64 * 1024 * 1024, 4 * 1024 * 1024}, task.cancel);
                    if (data.cancelled || (task.cancel && task.cancel->load()))
                        return quesail::trText(QStringLiteral("操作已停止。"));
                    if (!data.error.isEmpty())
                        fail(data.error);
                    if (data.truncated || data.cellTruncated)
                        fail(quesail::trText(QStringLiteral("表 %1.%2 数据超出单表导出上限（%3 行）。"))
                                 .arg(ks, tbl).arg(rowLimit));
                    for (int i = 0; i < int(data.rows.size()); ++i) {
                        if ((i & 63) == 0 && task.cancel && task.cancel->load())
                            return quesail::trText(QStringLiteral("操作已停止。"));
                        const QString json = data.rows[i].value(0).toString();
                        write(buildCqlInsertJsonStatement(profile.driver, ks, tbl, json).toUtf8());
                        write("\n");
                        ++exportedItems;
                    }
                    if (!data.rows.isEmpty())
                        write("\n");
                }
            }
        }

        if (!file.flush())
            return file.errorString();
        file.close();
        if (task.cancel && task.cancel->load())
            return quesail::trText(QStringLiteral("操作已停止。"));
        if (!file.rename(destination))
            return file.errorString();
        file.setAutoRemove(false);
        if (task.report)
            task.report({exportedItems, exportedItems, TaskUnit::Items,
                         quesail::trText(QStringLiteral("CQL 转储已完成"))});
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
