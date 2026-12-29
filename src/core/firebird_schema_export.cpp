#include "quesail/firebird_schema_export.hpp"
#include "firebird_pure_sql_export.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "quesail/result_export.hpp"
#include "quesail/table_design.hpp"
#include "quesail/sql.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <algorithm>
#include <limits>

namespace quesail {
namespace {
constexpr qint64 maxScriptBytes = 64 * 1024 * 1024;

struct Client {
    QString executable, root;
};

Client firebirdClient() {
    const QDir application(QCoreApplication::applicationDirPath());
    for (const auto& directory : {application.filePath("../Frameworks/firebird"), application.filePath("firebird")}) {
        const QDir root(directory);
        const auto executable = root.absoluteFilePath("bin/isql");
        if (QFileInfo(executable).isExecutable() && QFileInfo::exists(root.filePath("firebird.msg")))
            return {executable, root.absolutePath()};
    }
#ifdef Q_OS_MACOS
    const QDir installed("/Library/Frameworks/Firebird.framework/Resources");
    const auto executable = installed.filePath("bin/isql");
    if (QFileInfo(executable).isExecutable()) return {executable, installed.absolutePath()};
#else
    const auto executable = QStandardPaths::findExecutable("isql-fb");
    if (!executable.isEmpty()) return {executable, {}};
#endif
    return {};
}

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString targetAddress(const ConnectionProfile& profile, const QString& database, int tunnelPort) {
    auto host = tunnelPort ? QString("127.0.0.1") : profile.host;
    if (host.contains(':') && !host.startsWith('[')) host = '[' + host + ']';
    if (host.isEmpty() || host.contains('/') || host.contains('@') || host.contains(QChar(0)) ||
        database.isEmpty() || database.contains(QChar(0)) || database.contains('\n') || database.contains('\r'))
        fail("请选择有效的 Firebird 服务和数据库。");
    return "inet://" + host + ':' + QString::number(tunnelPort ? tunnelPort : profile.port) + '/' + database;
}

QByteArray extractSql(const Client& client, const ConnectionProfile& profile, const QString& address,
                      const TaskContext& task) {
    QProcess child;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove("ISC_PATH");
    environment.insert("ISC_USER", profile.user);
    environment.insert("ISC_PASSWORD", profile.password);
    if (!client.root.isEmpty()) {
        environment.insert("FIREBIRD", client.root);
        environment.insert("FIREBIRD_MSG", client.root);
    }
    child.setProcessEnvironment(environment);
    child.setStandardInputFile(QProcess::nullDevice());
    child.start(client.executable, {"-b", "-x", "-nod", "-ch", "UTF8", address}, QIODevice::ReadOnly);
    if (!child.waitForStarted(5000)) fail("未能启动 Firebird isql。");

    QByteArray script, diagnostics;
    const auto collect = [&] {
        while (child.bytesAvailable() > 0) {
            const auto chunk = child.read(64 * 1024);
            if (script.size() + chunk.size() > maxScriptBytes) fail("Firebird 结构 SQL 超过 64 MiB。");
            script.append(chunk);
        }
        diagnostics = (diagnostics + child.readAllStandardError()).right(8192);
        if (task.report) task.report({script.size(), 0, TaskUnit::Bytes, "正在读取 Firebird 对象结构"});
    };
    try {
        while (child.state() != QProcess::NotRunning) {
            if (task.cancel->load()) fail("操作已停止。");
            child.waitForReadyRead(100);
            collect();
        }
        collect();
    } catch (const std::exception&) {
        child.kill();
        child.waitForFinished(3000);
        throw;
    }
    if (task.cancel->load()) fail("操作已停止。");
    if (child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0) {
        auto message = QString::fromUtf8(diagnostics).trimmed();
        if (!profile.password.isEmpty()) message.replace(profile.password, "[已隐藏]");
        fail(message.isEmpty() ? "Firebird isql 未能导出数据库目录。" : message);
    }
    return script;
}
}

qsizetype firebirdDataInsertOffset(const QByteArray& script) {
    const auto source=std::string_view(script.constData(),std::size_t(script.size()));
    const auto statements=sql::splitStatements(source,sql::Dialect::Firebird,{std::size_t(maxScriptBytes),50000});
    qsizetype afterTable=-1;
    bool seenDeferredObject=false;
    for (std::size_t i=0;i<statements.size();++i) {
        const auto& statement=statements[i];
        const auto text=source.substr(statement.begin,statement.end-statement.begin);
        const auto lexed=sql::lex(text,sql::Dialect::Firebird);
        QStringList words;
        for (const auto& token:lexed.tokens)
            if (token.kind==sql::TokenKind::Word)
                words<<QString::fromUtf8(text.data()+token.begin,token.end-token.begin).toUpper();
        const auto operation=words.value(0);
        const auto object=words.value(1);
        const bool startsTable=operation=="CREATE" && (object=="TABLE" ||
            (object=="GLOBAL" && words.value(2)=="TEMPORARY" && words.value(3)=="TABLE"));
        if (startsTable) {
            if (seenDeferredObject) fail("Firebird 结构中包含无法安全安排数据的对象创建顺序。");
            if (statement.end>=source.size() || source[statement.end]!=';')
                fail("Firebird 表定义的结束符与 SQL 数据导出不兼容。");
            afterTable=qsizetype(statement.end)+1;
        } else if ((operation=="ALTER" && object=="TABLE" && words.contains("FOREIGN")) ||
                   (operation=="CREATE" && (object=="TRIGGER" || words.value(3)=="TRIGGER"))) {
            seenDeferredObject=true;
        }
    }
    return afterTable;
}

namespace {
QueryResult checkedExport(Database& db,const QString& statement,const Cancellation& cancel,
                          QueryLimits limits={250,32*1024*1024,1024*1024}) {
    const auto result=db.execute(statement,limits,cancel);
    if (cancel->load() || result.cancelled) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated)
        fail("Firebird SQL 导出读取了截断的目录或数据。");
    return result;
}

void writeExport(QFile& output,const QByteArray& bytes) {
    if (output.write(bytes)!=bytes.size()) fail(output.errorString());
}

void exportFirebirdRows(QFile& output,const ConnectionProfile& profile,const TaskContext& task,bool tablesInScript) {
    auto target=profile;
    target.readOnly=true;
    target.firebirdSnapshotReads=true;
    target.advanced.initialSql.clear();
    auto db=connectDatabase(target);
    db->setAutoCommit(false);
    const auto begin=db->transaction(TransactionAction::Begin,task.cancel);
    if (begin.cancelled || !begin.error.isEmpty())
        fail(begin.error.isEmpty()?QString("无法建立 Firebird 只读快照。"):begin.error);
    const auto tables=checkedExport(*db,"SELECT TRIM(TRAILING FROM RDB$RELATION_NAME) FROM RDB$RELATIONS "
        "WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 AND RDB$RELATION_TYPE=0 AND RDB$VIEW_BLR IS NULL "
        "AND RDB$EXTERNAL_FILE IS NULL ORDER BY RDB$RELATION_NAME",task.cancel,{5000,4*1024*1024,4096});
    if (!tablesInScript && !tables.rows.isEmpty()) fail("Firebird isql 结构文件缺少数据表。");
    const auto engine=checkedExport(*db,"SELECT RDB$GET_CONTEXT('SYSTEM','ENGINE_VERSION') FROM RDB$DATABASE",task.cancel);
    const auto version=engine.rows.value(0).value(0).toString().section('.',0,0).toInt();
    if (version<3) fail("Firebird SQL 数据转储需要版本 3 或更高。");
    qint64 total=0;
    for (const auto& row:tables.rows) {
        CatalogNode node;
        node.kind="table";
        node.database=profile.database;
        node.object=node.name=row.value(0).toString();
        const auto table=readTableDefinition(*db,target,node,task.cancel,false);
        if (!table.exists || table.columns.isEmpty()) fail("Firebird 表结构在导出期间不可见。");
        QStringList projection;
        bool identity=false;
        for (const auto& column:table.columns) {
            if (!column.generatedExpression.isEmpty()) continue;
            if (!column.protectedReason.isEmpty() && !column.autoIncrement)
                fail(quesail::trText(QStringLiteral("Firebird SQL 数据转储无法保留字段 %1.%2 的类型。")).arg(node.object, column.name));
            projection<<quoteIdentifier(column.name,target.driver);
            identity |= column.autoIncrement && column.generation=="ALWAYS";
        }
        if (projection.isEmpty()) fail("Firebird 表没有可导出的数据字段。");
        const auto select="SELECT "+projection.join(", ")+" FROM "+tableQualifiedName(target,node)+
            " ORDER BY RDB$DB_KEY ROWS ";
        for (qint64 offset=1;;offset+=250) {
            auto page=checkedExport(*db,select+QString::number(offset)+" TO "+QString::number(offset+249),task.cancel);
            if (page.rows.isEmpty()) break;
            writeExport(output,exportInsertRows(page,target.driver,{},node.object,task.cancel,identity));
            total+=page.rows.size();
            if (task.report) task.report({total,0,TaskUnit::Rows,"正在导出 Firebird 表数据"});
            if (page.rows.size()<250) break;
        }
        if (std::any_of(table.columns.cbegin(),table.columns.cend(),[](const auto& column){return column.autoIncrement;})) {
            auto quotedName=node.object;
            quotedName.replace("'","''");
            const auto generators=checkedExport(*db,"SELECT TRIM(r.RDB$FIELD_NAME),TRIM(g.RDB$GENERATOR_NAME),"
                "g.RDB$GENERATOR_INCREMENT FROM RDB$RELATION_FIELDS r JOIN RDB$GENERATORS g "
                "ON g.RDB$GENERATOR_NAME=r.RDB$GENERATOR_NAME WHERE r.RDB$RELATION_NAME='"+quotedName+
                "' AND r.RDB$IDENTITY_TYPE IS NOT NULL ORDER BY r.RDB$FIELD_POSITION",task.cancel);
            for (const auto& row:generators.rows) {
                const auto generator=quoteIdentifier(row.value(1).toString(),target.driver);
                const auto current=checkedExport(*db,"SELECT GEN_ID("+generator+",0) FROM RDB$DATABASE",task.cancel);
                bool numeric=false;
                const auto value=current.rows.value(0).value(0).toLongLong(&numeric);
                const auto increment=version>=4?row.value(2).toLongLong():0;
                if (!numeric || (increment>0 && value>std::numeric_limits<qint64>::max()-increment) ||
                    (increment<0 && value<std::numeric_limits<qint64>::min()-increment))
                    fail("Firebird 标识列的下一值超出可导出的范围。");
                writeExport(output,("ALTER TABLE "+tableQualifiedName(target,node)+" ALTER COLUMN "+
                    quoteIdentifier(row.value(0).toString(),target.driver)+" RESTART WITH "+QString::number(value+increment)+";\n").toUtf8());
            }
        }
    }
    const auto sequences=checkedExport(*db,"SELECT TRIM(TRAILING FROM RDB$GENERATOR_NAME) FROM RDB$GENERATORS "
        "WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 ORDER BY RDB$GENERATOR_NAME",task.cancel,{5000,4*1024*1024,4096});
    for (const auto& sequence:sequences.rows) {
        const auto name=quoteIdentifier(sequence.value(0).toString(),target.driver);
        const auto current=checkedExport(*db,"SELECT GEN_ID("+name+",0) FROM RDB$DATABASE",task.cancel);
        bool numeric=false;
        const auto value=current.rows.value(0).value(0).toLongLong(&numeric);
        if (!numeric) fail("未能读取 Firebird 序列值。");
        writeExport(output,("SET GENERATOR "+name+" TO "+QString::number(value)+";\n").toUtf8());
    }
    writeExport(output,"COMMIT;\n\n");
    const auto end=db->transaction(TransactionAction::Rollback,cancellation());
    if (!end.error.isEmpty()) fail(end.error);
}
}

QString exportFirebirdSchemaSql(const ConnectionProfile& profile, const CatalogNode& scope, const QString& destination,
                                const TaskContext& task,bool withData) {
    try {
        if (profile.driver != DatabaseKind::Firebird || profile.http.enabled || scope.kind != "database")
            fail("请选择 Firebird 数据库。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        if (task.cancel->load()) fail("操作已停止。");
        const auto database = scope.database.isEmpty() ? profile.database : scope.database;
        const auto client = firebirdClient();
        QByteArray bytes;
        if (client.executable.isEmpty()) {
            // Pure-SQL / JDBC fallback when official Firebird isql is not installed.
            auto storage = profile;
            storage.database = database;
            storage.readOnly = true;
            storage.firebirdSnapshotReads = true;
            storage.advanced.initialSql.clear();
            auto db = connectDatabase(storage);
            bytes = extractFirebirdPureSqlSchema(*db, storage, task);
        } else {
            const auto tunnel = profile.ssh.enabled ? openSshTunnel(profile) : nullptr;
            const auto address = targetAddress(profile, database, tunnel ? tunnel->port() : 0);
            bytes = extractSql(client, profile, address, task);
        }
        if (bytes.isEmpty() || bytes.contains('\0')) fail("Firebird 结构导出未返回有效的 SQL 文本。");
        auto script = QString::fromUtf8(bytes);
        if (!client.executable.isEmpty()) {
            static const QRegularExpression createDatabase(
                R"(\A\s*(SET SQL DIALECT [123];)[\s\r\n]*/\*\s*CREATE DATABASE[^*]*\*/)",
                QRegularExpression::CaseInsensitiveOption);
            const auto header = createDatabase.match(script);
            if (!header.hasMatch()) fail("未能确认 Firebird isql 返回的转储格式。");
            script.replace(header.capturedStart(), header.capturedLength(), header.captured(1));
        }
        if (!profile.password.isEmpty() && script.contains(profile.password))
            fail("SQL 转储包含与连接密码相同的文字，文件未保存。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.quesail-schema-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const auto data=script.toUtf8();
        if (!withData) {
            writeExport(staging,"-- Quesail Firebird 结构导出\n-- 请使用 Firebird isql -ch UTF8 在准备好的目标数据库中执行。\n\n");
            writeExport(staging,data);
        } else {
            const auto offset=firebirdDataInsertOffset(data);
            writeExport(staging,"-- Quesail Firebird 结构与持久表数据\n-- 请使用 Firebird isql -ch UTF8 在空的目标数据库中执行。\n\n");
            writeExport(staging,offset<0?data:data.left(offset));
            writeExport(staging,"\n-- 持久表数据在外键和触发器生效前写入。\n");
            auto storage=profile;
            storage.database=database;
            exportFirebirdRows(staging,storage,task,offset>=0);
            if (offset>=0) writeExport(staging,data.mid(offset));
        }
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止。");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QString buildFirebirdDomainsCatalogSql(bool includeSystemDomains) {
    QString sql = QStringLiteral(
        "SELECT TRIM(RDB$FIELD_NAME) AS DOMAIN_NAME, "
        "RDB$FIELD_TYPE, RDB$FIELD_SUB_TYPE, RDB$FIELD_LENGTH, RDB$FIELD_PRECISION, RDB$FIELD_SCALE, "
        "RDB$NULL_FLAG, RDB$DEFAULT_SOURCE, RDB$VALIDATION_SOURCE "
        "FROM RDB$FIELDS ");
    if (!includeSystemDomains) {
        sql += QStringLiteral(
            "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 "
            "AND TRIM(RDB$FIELD_NAME) NOT STARTING WITH 'RDB$' ");
    }
    sql += QStringLiteral("ORDER BY TRIM(RDB$FIELD_NAME)");
    return sql;
}

QString buildFirebirdViewsCatalogSql(bool includeSystemViews) {
    QString sql = QStringLiteral(
        "SELECT TRIM(TRAILING FROM RDB$RELATION_NAME) AS VIEW_NAME, "
        "RDB$VIEW_SOURCE, TRIM(RDB$OWNER_NAME) AS OWNER_NAME "
        "FROM RDB$RELATIONS "
        "WHERE RDB$VIEW_BLR IS NOT NULL ");
    if (!includeSystemViews)
        sql += QStringLiteral("AND COALESCE(RDB$SYSTEM_FLAG, 0) = 0 ");
    sql += QStringLiteral("ORDER BY TRIM(TRAILING FROM RDB$RELATION_NAME)");
    return sql;
}

QString buildFirebirdTriggersCatalogSql(bool includeSystemTriggers) {
    QString sql = QStringLiteral(
        "SELECT TRIM(RDB$TRIGGER_NAME) AS TRIGGER_NAME, "
        "TRIM(TRAILING FROM RDB$RELATION_NAME) AS TABLE_NAME, "
        "RDB$TRIGGER_SEQUENCE, RDB$TRIGGER_TYPE, RDB$TRIGGER_INACTIVE "
        "FROM RDB$TRIGGERS ");
    if (!includeSystemTriggers)
        sql += QStringLiteral("WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 ");
    sql += QStringLiteral("ORDER BY TRIM(RDB$TRIGGER_NAME)");
    return sql;
}

QString formatFirebirdProcedureParamType(int rdbFieldType,
                                         int rdbFieldSubType,
                                         int rdbFieldScale,
                                         int rdbFieldPrecision) {
    const int scale = (rdbFieldScale < 0) ? -rdbFieldScale : rdbFieldScale;
    const int prec = (rdbFieldPrecision > 0) ? rdbFieldPrecision : 18;
    if (rdbFieldScale < 0 || rdbFieldSubType == 1 || rdbFieldSubType == 2) {
        const QString base = (rdbFieldSubType == 2) ? QStringLiteral("DECIMAL") : QStringLiteral("NUMERIC");
        return QStringLiteral("%1(%2, %3)").arg(base).arg(qBound(1, prec, 38)).arg(qBound(0, scale, 18));
    }
    switch (rdbFieldType) {
    case 7:  return QStringLiteral("SMALLINT");
    case 8:  return QStringLiteral("INTEGER");
    case 10: return QStringLiteral("FLOAT");
    case 12: return QStringLiteral("DATE");
    case 13: return QStringLiteral("TIME");
    case 14: return QStringLiteral("CHAR");
    case 16: return QStringLiteral("BIGINT");
    case 27: return QStringLiteral("DOUBLE PRECISION");
    case 35: return QStringLiteral("TIMESTAMP");
    case 37: return QStringLiteral("VARCHAR");
    case 261: return QStringLiteral("BLOB");
    default: return QStringLiteral("VARCHAR(255)");
    }
}

QString buildFirebirdExecuteBlockWithParamsSql(const QVector<QPair<QString, QString>>& paramTypes,
                                               const QString& bodySql) {
    const QString body = bodySql.trimmed();
    if (body.isEmpty())
        return {};
    static const QRegularExpression identRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$]*$"));
    QStringList decls;
    for (const auto& pair : paramTypes) {
        const QString pName = pair.first.trimmed();
        const QString pType = pair.second.trimmed();
        if (identRe.match(pName).hasMatch() && !pType.isEmpty() && !pType.contains(QLatin1Char(';'))) {
            decls << QStringLiteral("%1 %2 = ?").arg(pName, pType);
        }
    }
    const QString header = decls.isEmpty()
        ? QStringLiteral("EXECUTE BLOCK")
        : QStringLiteral("EXECUTE BLOCK (%1)").arg(decls.join(QStringLiteral(", ")));
    return QStringLiteral("%1\nAS\nBEGIN\n%2\nEND").arg(header, body);
}

QString buildFirebirdAlterColumnTypeDdl(const QString& tableName,
                                       const QString& columnName,
                                       const QString& newType) {
    QString tbl = tableName.trimmed();
    QString col = columnName.trimmed();
    const QString dt = newType.trimmed();
    if (tbl.isEmpty() || col.isEmpty() || dt.isEmpty() ||
        tbl.contains(QChar::Null) || col.contains(QChar::Null) || dt.contains(QLatin1Char(';')))
        return {};
    tbl.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    col.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("ALTER TABLE \"%1\" ALTER COLUMN \"%2\" TYPE %3;").arg(tbl, col, dt);
}

FirebirdConnectionDsn buildFirebirdConnectionDsn(bool embedded,
                                                 const QString& host,
                                                 int port,
                                                 const QString& databasePath) {
    FirebirdConnectionDsn out;
    out.embedded = embedded;
    out.host = host.trimmed();
    out.port = port > 0 ? port : 3050;
    out.databasePath = databasePath.trimmed();
    if (out.databasePath.isEmpty() || out.databasePath.contains(QChar::Null)) {
        out.warning = QStringLiteral("Firebird 数据库文件路径不能为空。");
        return out;
    }
    if (embedded) {
        out.host.clear();
        out.port = 0;
        out.formattedDsn = QDir::cleanPath(out.databasePath);
        return out;
    }
    const QString effectiveHost = out.host.isEmpty() ? QStringLiteral("localhost") : out.host;
    out.host = effectiveHost;
    // External Windows paths like C:\db\app.fdb must keep drive letters intact after host/port:.
    out.formattedDsn = QStringLiteral("%1/%2:%3").arg(effectiveHost).arg(out.port).arg(out.databasePath);
    return out;
}

QString applyFirebird25RowLimitGuard(const QString& selectSql,
                                    int maxRows,
                                    const QString& serverVersion) {
    const QString sql = selectSql.trimmed();
    if (sql.isEmpty() || maxRows <= 0)
        return sql;
    const QString v = serverVersion.trimmed();
    const bool legacy2x = v.startsWith(QLatin1String("2.")) || v.startsWith(QLatin1String("1."));
    if (!legacy2x)
        return sql;
    static const QRegularExpression hasLimitRe(
        QStringLiteral("\\b(?:FIRST|ROWS)\\s+\\d+\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (hasLimitRe.match(sql).hasMatch())
        return sql;
    if (sql.startsWith(QLatin1String("SELECT DISTINCT"), Qt::CaseInsensitive))
        return QStringLiteral("SELECT FIRST %1 DISTINCT %2").arg(maxRows).arg(sql.mid(15).trimmed());
    if (sql.startsWith(QLatin1String("SELECT"), Qt::CaseInsensitive))
        return QStringLiteral("SELECT FIRST %1 %2").arg(maxRows).arg(sql.mid(6).trimmed());
    return sql;
}
}
