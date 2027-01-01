#include "quesail/pgwire_export.hpp"
#include "postgres_catalog_version.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_export.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/timescale_design.hpp"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTemporaryFile>
#include <QUrlQuery>

namespace quesail {
namespace {
constexpr auto engine=DatabaseKind::TimescaleDb;
constexpr qint64 maxOutput=256*1024*1024;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString name(const CatalogNode& node) {
    if (node.schema.isEmpty() || node.object.isEmpty() ||
        node.schema.contains(QChar(0)) || node.object.contains(QChar(0)))
        fail("请选择具备完整名称的对象。");
    return quoteIdentifier(node.schema,engine) + '.' + quoteIdentifier(node.object,engine);
}
QString literal(QString value) {
    value.replace("\\","\\\\").replace("'","''");
    return "E'" + value + "'";
}

QueryResult read(Database& db,const QString& sql,const TaskContext& task,
                 const QVector<QVariant>& args={}, int limit=6000) {
    if (task.cancel->load()) fail("转储已停止。");
    const QueryLimits limits{limit,16*1024*1024,1048576};
    const auto result=args.isEmpty()?db.execute(sql,limits,task.cancel):db.executeBound(sql,args,limits,task.cancel);
    if (result.cancelled || task.cancel->load()) fail("转储已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("目录或数据超过完整转储上限。");
    return result;
}
struct DumpProgram {
    QString executable;
    QStringList arguments;
    QProcessEnvironment environment;
    std::shared_ptr<QTemporaryFile> passwordFile;
};

std::optional<DumpProgram> tryDumpProgram(Database& db,const ConnectionProfile& p,const TaskContext& task,QString* fallbackReasonOut) {
    QString envConfigured;
    const bool yugabyte=p.driver==DatabaseKind::YugabyteDb;
    const bool polar=p.driver==DatabaseKind::PolarDbPostgres;
    const bool ivory=p.driver==DatabaseKind::IvorySql;
    const bool gbase=p.driver==DatabaseKind::GBase8c;
    const bool gsDump=usesGaussJdbc(p.driver) || gbase;
    const bool mogDb=p.driver==DatabaseKind::MogDb;
    const bool kingbase=p.driver==DatabaseKind::Kingbase;
    const bool uxdb=p.driver==DatabaseKind::UxDb;
    const bool highgo=p.driver==DatabaseKind::HighGo;
    const bool vastbase=p.driver==DatabaseKind::Vastbase;
    const bool coordinator=usesPostgresCoordinator(p.driver);
    const auto tool=yugabyte ? QString("ysql_dump") : gsDump ? QString("gs_dump") :
        kingbase ? QString("sys_dump") : uxdb ? QString("ux_dump") : vastbase ? QString("vb_dump") : QString("pg_dump");
    auto executable=QStandardPaths::findExecutable(tool);
    if (gsDump) {
        const auto variable=mogDb ? "QUESAIL_MOGDB_GS_DUMP" :
            gbase ? "QUESAIL_GBASE8C_GS_DUMP" :
            p.driver==DatabaseKind::GaussDb ? "QUESAIL_GAUSSDB_GS_DUMP" : "QUESAIL_OPENGAUSS_GS_DUMP";
        envConfigured=qEnvironmentVariable(variable);
        if (!envConfigured.isEmpty()) {
            if (!QFileInfo(envConfigured).isAbsolute() || !QFileInfo(envConfigured).isFile() ||
                !QFileInfo(envConfigured).isExecutable())
                fail(quesail::trText(QStringLiteral("%1 必须指向可执行的 gs_dump 绝对路径。"))
                         .arg(QString::fromLatin1(variable)));
            executable=envConfigured;
        }
    }
    if (kingbase || uxdb) {
        const auto variable=kingbase ? "QUESAIL_KINGBASE_SYS_DUMP" : "QUESAIL_UXDB_UX_DUMP";
        envConfigured=qEnvironmentVariable(variable);
        if (!envConfigured.isEmpty()) {
            if (!QFileInfo(envConfigured).isAbsolute() || !QFileInfo(envConfigured).isFile() || !QFileInfo(envConfigured).isExecutable())
                fail(quesail::trText(QStringLiteral("%1 必须是厂商 %2 的可执行绝对路径。"))
                         .arg(QString::fromLatin1(variable), tool));
            executable=envConfigured;
        }
    }
    if (highgo || vastbase || coordinator) {
        const auto variable=highgo ? "QUESAIL_HIGHGO_PG_DUMP" :
            vastbase ? "QUESAIL_VASTBASE_VB_DUMP" :
            p.driver==DatabaseKind::Cloudberry ? "QUESAIL_CLOUDBERRY_PG_DUMP" : "QUESAIL_OPENTENBASE_PG_DUMP";
        envConfigured=qEnvironmentVariable(variable);
        if (!envConfigured.isEmpty()) {
            if (!QFileInfo(envConfigured).isAbsolute() || !QFileInfo(envConfigured).isFile() ||
                !QFileInfo(envConfigured).isExecutable())
                fail(quesail::trText(QStringLiteral("%1 必须指向匹配版本的厂商 %2 的可执行绝对路径。"))
                         .arg(QString::fromLatin1(variable), tool));
            executable=envConfigured;
        }
    }
    if (ivory) {
        envConfigured=qEnvironmentVariable("QUESAIL_IVORYSQL_PG_DUMP");
        if (!envConfigured.isEmpty()) {
            if (!QFileInfo(envConfigured).isAbsolute() ||
                !QFileInfo(envConfigured).isFile() || !QFileInfo(envConfigured).isExecutable())
                fail("请将 IvorySQL 自带 pg_dump 的绝对路径配置为 QUESAIL_IVORYSQL_PG_DUMP。");
            executable=envConfigured;
        }
    }
    if (polar) {
        envConfigured=qEnvironmentVariable("QUESAIL_POLARDB_PG_DUMP");
        if (!envConfigured.isEmpty()) {
            if (!QFileInfo(envConfigured).isAbsolute() || !QFileInfo(envConfigured).isFile() || !QFileInfo(envConfigured).isExecutable())
                fail("QUESAIL_POLARDB_PG_DUMP 必须指向可执行的 PolarTools pg_dump 绝对路径。");
            executable=envConfigured;
        } else {
            const auto packages=read(db,"SELECT CASE WHEN to_regclass('all_source') IS NULL THEN 0 ELSE 1 END",task,{},1);
            if (packages.rows.value(0).value(0).toInt()!=0 && shouldFallbackToPgwirePureSql(p, QString{}, QString{}, fallbackReasonOut))
                return std::nullopt;
        }
    }
    if (shouldFallbackToPgwirePureSql(p, QStringLiteral("defer"), envConfigured, fallbackReasonOut))
        return std::nullopt;
    const auto rawVersion=read(db,"SELECT current_setting('server_version_num')::int",task,{},1).rows.value(0).value(0).toInt();
    if (rawVersion<=0) fail("无法识别底层 PostgreSQL 版本。");
#ifdef Q_OS_MACOS
    const bool standardPgDump = !yugabyte && !polar && !ivory && !gsDump && !kingbase && !uxdb &&
                                !highgo && !vastbase && !coordinator;
    if (standardPgDump) {
        const int serverMajor = rawVersion / 10000;
        const QStringList exactCandidates = {
            QStringLiteral("/opt/homebrew/opt/postgresql@%1/bin/pg_dump").arg(serverMajor),
            QStringLiteral("/usr/local/opt/postgresql@%1/bin/pg_dump").arg(serverMajor),
        };
        for (const QString& candidate : exactCandidates) {
            if (QFileInfo(candidate).isExecutable()) {
                executable = candidate;
                break;
            }
        }
        if (executable.isEmpty()) {
            const auto pickBestVersioned = [&](const QStringList& baseDirs, const QString& prefix) -> QString {
                int bestAtLeastMajor = -1;
                QString bestAtLeastPath;
                int bestAnyMajor = -1;
                QString bestAnyPath;
                for (const QString& baseDir : baseDirs) {
                    const QDir dir(baseDir);
                    if (!dir.exists())
                        continue;
                    const QStringList entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
                    for (const QString& entry : entries) {
                        if (!prefix.isEmpty() && !entry.startsWith(prefix))
                            continue;
                        const QString verStr = prefix.isEmpty() ? entry : entry.mid(int(prefix.size()));
                        bool ok = false;
                        const int major = verStr.toInt(&ok);
                        if (!ok || major <= 0)
                            continue;
                        const QString binPath = dir.filePath(entry + QStringLiteral("/bin/pg_dump"));
                        if (!QFileInfo(binPath).isExecutable())
                            continue;
                        if (major >= serverMajor && (bestAtLeastMajor < 0 || major < bestAtLeastMajor)) {
                            bestAtLeastMajor = major;
                            bestAtLeastPath = binPath;
                        }
                        if (major > bestAnyMajor) {
                            bestAnyMajor = major;
                            bestAnyPath = binPath;
                        }
                    }
                }
                return !bestAtLeastPath.isEmpty() ? bestAtLeastPath : bestAnyPath;
            };
            executable = pickBestVersioned(
                QStringList{QStringLiteral("/opt/homebrew/opt"), QStringLiteral("/usr/local/opt")},
                QStringLiteral("postgresql@"));
            if (executable.isEmpty()) {
                const QStringList fixedCandidates = {
                    QStringLiteral("/opt/homebrew/bin/pg_dump"),
                    QStringLiteral("/usr/local/bin/pg_dump"),
                    QStringLiteral("/opt/homebrew/opt/libpq/bin/pg_dump"),
                    QStringLiteral("/usr/local/opt/libpq/bin/pg_dump"),
                    QStringLiteral("/Applications/Postgres.app/Contents/Versions/latest/bin/pg_dump"),
                };
                for (const QString& candidate : fixedCandidates) {
                    if (QFileInfo(candidate).isExecutable()) {
                        executable = candidate;
                        break;
                    }
                }
            }
            if (executable.isEmpty()) {
                executable = pickBestVersioned(QStringList{QStringLiteral("/Library/PostgreSQL")}, QString{});
            }
        }
    }
#endif
    if (executable.isEmpty() && shouldFallbackToPgwirePureSql(p, executable, envConfigured, fallbackReasonOut))
        return std::nullopt;
    if (executable.isEmpty()) fail(quesail::trText(QStringLiteral("请在 PATH 中提供与服务器版本兼容的 %1。")).arg(tool));
    auto environment=QProcessEnvironment::systemEnvironment();
    environment.remove("PGSERVICE");
    environment.remove("PGSERVICEFILE");
    environment.remove("PGOPTIONS");
    environment.remove("PGHOSTADDR");
    environment.insert("PGHOST",p.advanced.socketFile.isEmpty()?p.host:p.advanced.socketFile);
    environment.insert("PGPORT",QString::number(p.port));
    environment.insert("PGUSER",p.user);
    environment.insert("PGPASSWORD",p.password);
    environment.insert("PGDATABASE",p.database);
    environment.insert("PGCONNECT_TIMEOUT",QString::number(p.advanced.connectTimeout));
    environment.insert("PGAPPNAME","Quesail SQL export");
    environment.insert("PGSSLMODE",!p.tls?"disable":p.ssl.verification==SslVerification::Identity?
        "verify-full":p.ssl.verification==SslVerification::CertificateAuthority?"verify-ca":"require");
    for (const auto& [key,value] : QVector<QPair<QString,QString>>{{"PGSSLROOTCERT",p.ssl.caFile},
             {"PGSSLCERT",p.ssl.certificateFile},{"PGSSLKEY",p.ssl.keyFile}}) {
        if (value.isEmpty()) environment.remove(key);
        else environment.insert(key,value);
    }
    if (mogDb) {
        const auto url=mogDbJdbcAddress(p);
        if (QUrl::fromPercentEncoding(url.path(QUrl::FullyEncoded).mid(1).toUtf8())!=p.database)
            fail("MogDB JDBC URL 与待转储数据库不一致。");
        const auto options=QUrlQuery(url);
        if (options.hasQueryItem("options") || options.hasQueryItem("sslfactory") ||
            options.hasQueryItem("sslhostnameverifier") || options.hasQueryItem("socketFactory"))
            fail("原生转储无法复用此 JDBC URL 的连接初始化或自定义网络设置。");
        const auto ssl=options.queryItemValue("ssl",QUrl::FullyDecoded);
        const auto sslMode=options.queryItemValue("sslmode",QUrl::FullyDecoded);
        static const QStringList modes{"disable","allow","prefer","require","verify-ca","verify-full"};
        if (!sslMode.isEmpty() && !modes.contains(sslMode))
            fail("MogDB JDBC URL 的 SSL 模式无法用于原生转储。");
        environment.insert("PGHOST",url.host());
        environment.insert("PGPORT",QString::number(url.port(5432)));
        environment.insert("PGSSLMODE",sslMode.isEmpty() ? (ssl=="true" ? "verify-full" : "prefer") : sslMode);
        for (const auto& [option,key] : QVector<QPair<QString,QString>>{
                {"sslrootcert","PGSSLROOTCERT"},{"sslcert","PGSSLCERT"},{"sslkey","PGSSLKEY"}}) {
            const auto value=options.queryItemValue(option,QUrl::FullyDecoded);
            if (!value.isEmpty()) environment.insert(key,value);
        }
    }
    std::shared_ptr<QTemporaryFile> passwordFile;
    if (kingbase || uxdb) {
        const QString prefix=kingbase ? "KINGBASE_" : "UX";
        for (auto name:{"SERVICE","SERVICEFILE","OPTIONS","HOSTADDR","PASSWORD",
                        "SSLCERT","SSLKEY","SSLROOTCERT","SSLCRL"})
            environment.remove(prefix+name);
        environment.remove("KCIREQUIRESSL");
        environment.remove("PGPASSWORD");
        environment.insert(prefix+"HOST",p.host);
        environment.insert(prefix+"PORT",QString::number(p.port));
        environment.insert(prefix+"USER",p.user);
        environment.insert(prefix+"DATABASE",p.database);
        environment.insert(prefix+"SSLMODE",environment.value("PGSSLMODE"));
        if (uxdb) environment.insert("UXCONNECT_TIMEOUT",QString::number(p.advanced.connectTimeout));
        for (const auto& [key,value] : QVector<QPair<QString,QString>>{{"SSLROOTCERT",p.ssl.caFile},
             {"SSLCERT",p.ssl.certificateFile},{"SSLKEY",p.ssl.keyFile}})
            if (!value.isEmpty()) environment.insert(prefix+key,value);
        passwordFile=std::make_shared<QTemporaryFile>();
        if (!passwordFile->open() || !passwordFile->setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner))
            fail("无法创建临时口令文件。");
        if (!p.password.isEmpty()) {
            QStringList fields{p.host,QString::number(p.port),p.database,p.user,p.password};
            for (auto& field:fields) {
                if (field.contains('\n') || field.contains('\r') || field.contains(QChar(0)))
                    fail("连接名称或口令不能包含换行或空字符。");
                field.replace("\\","\\\\").replace(":","\\:");
            }
            const auto credential=(fields.join(':')+'\n').toUtf8();
            if (passwordFile->write(credential)!=credential.size() || !passwordFile->flush())
                fail("临时口令文件写入失败。");
        }
        passwordFile->close();
        environment.insert(prefix+"PASSFILE",passwordFile->fileName());
        environment.insert("PGPASSFILE",passwordFile->fileName());
    }
    const auto aclOption = p.driver==DatabaseKind::GaussDb ? "--no-acl" : "--no-privileges";
    return DumpProgram{executable,{"--format=plain","--no-password","--no-owner",aclOption,"--encoding=UTF8"},environment,passwordFile};
}

using Write=std::function<void(const QByteArray&)>;

QString exportSnapshot(Database& db,const TaskContext& task) {
    const auto snapshot=read(db,"SELECT pg_catalog.pg_export_snapshot()",task,{},1).rows.value(0).value(0).toString();
    if (!QRegularExpression(R"(\A[0-9A-Fa-f-]{8,64}\z)").match(snapshot).hasMatch())
        fail("无法固定 TimescaleDB 导出快照。");
    return snapshot;
}

void run(const DumpProgram& program,const QStringList& arguments,const TaskContext& task,const Write& write) {
    QProcess process;
    process.setProcessEnvironment(program.environment);
    process.start(program.executable,program.arguments+arguments);
    if (!process.waitForStarted(5000)) fail(process.errorString());
    const auto stop=qScopeGuard([&] {
        if (process.state()!=QProcess::NotRunning) { process.kill(); process.waitForFinished(3000); }
    });
    QByteArray diagnostic;
    const auto drain=[&] {
        while (process.bytesAvailable()>0) write(process.read(64*1024));
        diagnostic=(diagnostic+process.readAllStandardError()).right(64*1024);
    };
    while (process.state()!=QProcess::NotRunning) {
        if (task.cancel->load()) fail("转储已停止。");
        process.waitForReadyRead(100);
        drain();
    }
    drain();
    if (process.exitStatus()!=QProcess::NormalExit || process.exitCode()!=0)
        fail(quesail::trText(QStringLiteral("%1 执行失败。\n%2"))
                 .arg(QFileInfo(program.executable).fileName(), QString::fromUtf8(diagnostic)));
}

void writeHypertableData(Database& db,const CatalogNode& node,const TaskContext& task,const Write& write) {
    const auto fields=read(db,"SELECT a.attname, a.attidentity::text, "
        "COALESCE(pg_catalog.array_position(i.indkey::smallint[],a.attnum)-pg_catalog.array_lower(i.indkey::smallint[],1)+1,0) "
        "FROM pg_catalog.pg_attribute a LEFT JOIN pg_catalog.pg_index i ON i.indrelid=a.attrelid AND i.indisprimary AND i.indisvalid "
        "WHERE a.attrelid=pg_catalog.to_regclass($1) AND a.attnum>0 AND NOT a.attisdropped "
        "AND a.attgenerated='' ORDER BY a.attnum",task,{name(node)});
    QStringList columns, originals;
    QMap<int,QString> key;
    bool identity=false;
    for (const auto& row:fields.rows) {
        const auto column=row.value(0).toString();
        if (column.isEmpty()) fail("超表字段目录不完整。");
        const auto identifier=quoteIdentifier(column,engine);
        originals << column;
        columns << identifier;
        identity |= row.value(1).toString()=="a";
        if (row.value(2).toInt()>0) key.insert(row.value(2).toInt(),identifier);
    }
    if (columns.isEmpty()) fail("未能读取超表可写字段。");
    const auto select="SELECT "+columns.join(", ")+" FROM "+name(node);
    const auto emitRows=[&](const QueryResult& data) {
        if (data.columns!=originals) fail("超表字段在转储期间发生变化。");
        write(exportInsertRows(data,engine,node.schema,node.object,task.cancel,identity));
    };
    if (key.isEmpty()) {
        emitRows(read(db,select,task,{},50000));
        return;
    }
    const QStringList order=key.values();
    constexpr int pageSize=256;
    for (qint64 offset=0;;offset+=pageSize) {
        const auto data=read(db,select+" ORDER BY "+order.join(", ")+
            QString(" LIMIT %1 OFFSET %2").arg(pageSize).arg(offset),task,{},pageSize);
        emitRows(data);
        if (data.rows.size()<pageSize) break;
    }
}

void scopedDump(Database& db,const DumpProgram& program,const CatalogNode& scope,
                const TaskContext& task,const Write& write,bool withData) {
    const bool schema=scope.kind=="schema";
    if ((!schema && scope.kind!="table") || scope.schema.isEmpty()) fail("请选择 TimescaleDB 用户 Schema 或表。");
    bool active=true;
    const auto finish=qScopeGuard([&] {
        if (active) {
            try { db.execute("ROLLBACK",{},cancellation()); }
            catch (...) {}
        }
    });
    read(db,"BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY",task);
    read(db,"SET LOCAL DateStyle TO 'ISO, YMD'",task);
    read(db,"SET LOCAL IntervalStyle TO 'postgres'",task);
    // Match pg_dump's empty search path so view definitions qualify user objects.
    read(db,"SET LOCAL search_path TO ''",task);

    QStringList options{"--snapshot",exportSnapshot(db,task)};
    if (schema) options << "--schema" << quoteIdentifier(scope.schema,engine);
    else options << "--table" << name(scope);
    auto hyperQuery=QString("SELECT hypertable_schema,hypertable_name FROM timescaledb_information.hypertables WHERE hypertable_schema=$1");
    QVector<QVariant> args{scope.schema};
    if (!schema) { hyperQuery+=" AND hypertable_name=$2"; args << scope.object; }
    const auto names=read(db,hyperQuery+" ORDER BY hypertable_name",task,args,512);
    QVector<QPair<CatalogNode,TimescaleHypertable>> tables;
    QStringList dataExclusions;
    for (const auto& row:names.rows) {
        auto node=scope;
        node.schema=row.value(0).toString();
        node.name=node.object=row.value(1).toString();
        node.kind="table";
        auto info=readTimescaleHypertable(db,node,task.cancel);
        if (!info.exists) fail("超表目录在转储期间变化。");
        tables.append({node,std::move(info)});
        dataExclusions << "--exclude-table-data" << name(node);
    }
    QVector<SourceDefinition> aggregates;
    if (schema) {
        const auto chunks=read(db,"SELECT chunk_name FROM timescaledb_information.chunks WHERE chunk_schema=$1 "
            "ORDER BY chunk_name",task,{scope.schema},2048);
        for (const auto& row:chunks.rows)
            options << "--exclude-table" << (quoteIdentifier(scope.schema,engine)+'.'+quoteIdentifier(row.value(0).toString(),engine));
        // A scoped script recreates the aggregate definitions from source data.
        // Native full backups retain their historical materializations and jobs.
        const auto catalog=read(db,"SELECT view_name FROM timescaledb_information.continuous_aggregates "
            "WHERE view_schema=$1 ORDER BY view_name",task,{scope.schema},256);
        for (const auto& row:catalog.rows) {
            auto node=scope;
            node.kind="materializedView";
            node.name=node.object=row.value(0).toString();
            const auto aggregate=readTimescaleContinuousAggregate(db,node,task.cancel);
            if (!aggregate) fail("连续聚合目录在转储期间变化。");
            options << "--exclude-table" << name(node);
            aggregates << *aggregate;
        }
        // Objects outside the aggregate set must be prepared before its definition.
        // A dependent user view would break that order, so do not publish a broken script.
        if (!aggregates.isEmpty()) {
            const auto blocked=read(db,"SELECT DISTINCT v.relname FROM timescaledb_information.continuous_aggregates a "
                "JOIN pg_catalog.pg_namespace n ON n.nspname=a.view_schema "
                "JOIN pg_catalog.pg_class c ON c.relnamespace=n.oid AND c.relname=a.view_name "
                "JOIN pg_catalog.pg_depend d ON d.refobjid=c.oid AND d.refclassid='pg_catalog.pg_class'::regclass "
                "JOIN pg_catalog.pg_rewrite r ON r.oid=d.objid AND d.classid='pg_catalog.pg_rewrite'::regclass "
                "JOIN pg_catalog.pg_class v ON v.oid=r.ev_class JOIN pg_catalog.pg_namespace s ON s.oid=v.relnamespace "
                "WHERE a.view_schema=$1 AND v.oid<>c.oid AND s.nspname=$1 AND s.nspname NOT LIKE '_timescaledb_%'",
                task,{scope.schema},512);
            if (!blocked.rows.isEmpty()) fail("Schema 中包含依赖连续聚合的视图，请使用整库原生转储以保留依赖。");
        }
    }
    write("-- Quesail TimescaleDB scoped SQL export. Install the same extension in the target database.\n"
          "-- Restore with psql -X -v ON_ERROR_STOP=1. Prepare referenced schemas and tablespaces.\n"
          "-- Continuous aggregate definitions are recreated with no materialized data. Full database dumps retain history and jobs.\n\n");
    run(program,options+QStringList{"--section=pre-data"},task,write);
    for (const auto& [node,info]:tables) {
        auto commands=timescalePartitionSql(node,info.dimensions,info.extensionSchema);
        for (const auto& space:info.tablespaces)
            commands << "SELECT " + quoteIdentifier(info.extensionSchema,engine) + ".attach_tablespace(" +
                literal(space)+", "+literal(name(node))+"::regclass,true)";
        write((commands.join(";\n")+";\n\n").toUtf8());
    }
    if (withData) {
        run(program,options+dataExclusions+QStringList{"--section=data"},task,write);
        write("SET DateStyle TO 'ISO, YMD';\nSET IntervalStyle TO 'postgres';\n");
        for (const auto& table:tables) {
            if (task.report) task.report({0,0,TaskUnit::Rows,quesail::trText(QStringLiteral("正在转储超表 %1")).arg(table.first.object)});
            writeHypertableData(db,table.first,task,write);
        }
    }
    QSet<QString> remaining;
    for (const auto& aggregate:aggregates) remaining.insert(name(aggregate.node));
    while (!remaining.isEmpty()) {
        const auto before=remaining.size();
        for (const auto& aggregate:aggregates) {
            const auto own=name(aggregate.node);
            if (!remaining.contains(own)) continue;
            CatalogNode source;
            source.schema=aggregate.creationContext.value("timescaleSourceSchema").toString();
            source.object=aggregate.creationContext.value("timescaleSourceName").toString();
            if (!source.schema.isEmpty() && !source.object.isEmpty() && remaining.contains(name(source))) continue;
            write((aggregate.sql+"\n\n").toUtf8());
            remaining.remove(own);
        }
        if (remaining.size()==before) fail("无法确定连续聚合的依赖顺序。");
    }
    run(program,options+QStringList{"--section=post-data"},task,write);
    read(db,"ROLLBACK",task);
    active=false;
}
}

QStringList pgwireDumpArguments(DatabaseKind driver,const CatalogNode& scope,bool withData) {
    if (isSystemCatalogNode(driver,scope)) fail("请选择用户对象。");
    QStringList options;
    if (driver==DatabaseKind::Cloudberry) options << "--gp-syntax";
    if ((scope.kind=="schema" || scope.kind=="table") && !usesGaussCatalog(driver))
        options << "--strict-names";
    if (scope.kind=="schema" && !scope.schema.isEmpty())
        options << "--schema" << quoteIdentifier(scope.schema,DatabaseKind::PostgreSQL);
    else if (scope.kind=="table" && !scope.schema.isEmpty() && !scope.object.isEmpty())
        options << "--table" << name(scope);
    else if (scope.kind=="database") {
        if (driver!=DatabaseKind::GaussDb && driver!=DatabaseKind::Doltgres) options << "--create";
    } else fail("请选择数据库、Schema 或表。");
    if (!withData) options << "--schema-only";
    return options;
}

void appendPostgresDescendantPartitionArgs(Database& db, const CatalogNode& scope, const TaskContext& task, QStringList& args) {
    if (scope.kind != QLatin1String("table") || scope.schema.isEmpty() || scope.object.isEmpty()) return;
    try {
        const QString sql = QStringLiteral(
            "WITH RECURSIVE parts AS ("
            "SELECT c.oid, n.nspname, c.relname, 0 AS depth FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "WHERE n.nspname=%1 AND c.relname=%2 AND c.relkind='p' "
            "UNION ALL "
            "SELECT ch.oid, cn.nspname, ch.relname, p.depth+1 FROM parts p "
            "JOIN pg_catalog.pg_inherits inh ON inh.inhparent=p.oid "
            "JOIN pg_catalog.pg_class ch ON ch.oid=inh.inhrelid "
            "JOIN pg_catalog.pg_namespace cn ON cn.oid=ch.relnamespace) "
            "SELECT nspname, relname FROM parts WHERE depth>0 ORDER BY depth, nspname, relname")
            .arg(literal(scope.schema), literal(scope.object));
        const auto res = db.execute(sql, {4096, 4LL * 1024 * 1024, 65536}, task.cancel);
        if (res.cancelled || !res.error.isEmpty()) return;
        for (const auto& row : res.rows) {
            const QString s = row.value(0).toString(), t = row.value(1).toString();
            if (s.isEmpty() || t.isEmpty()) continue;
            const QString q = quoteIdentifier(s, DatabaseKind::PostgreSQL) + QLatin1Char('.') + quoteIdentifier(t, DatabaseKind::PostgreSQL);
            if (!args.contains(q)) args << QStringLiteral("--table") << q;
        }
    } catch (...) {
    }
}

QString exportPgwireSql(const ConnectionProfile& profile,const CatalogNode& scope,const QString& destination,
                        const TaskContext& task,bool withData) {
    try {
        const bool standardPg=profile.driver==DatabaseKind::PostgreSQL || profile.driver==DatabaseKind::CustomPostgres;
        const bool ysql=profile.driver==DatabaseKind::YugabyteDb;
        const bool ivory=profile.driver==DatabaseKind::IvorySql;
        const bool gsDump=usesGaussJdbc(profile.driver) || profile.driver==DatabaseKind::GBase8c;
        const bool renamedCatalog=usesRenamedPostgresCatalog(profile.driver);
        const bool vastbase=profile.driver==DatabaseKind::Vastbase;
        const bool doltgres=profile.driver==DatabaseKind::Doltgres;
        const bool coordinator=usesPostgresCoordinator(profile.driver);
        if ((!standardPg && !ysql && !ivory && !gsDump && !renamedCatalog && !vastbase && !doltgres && !coordinator && profile.driver!=DatabaseKind::HighGo && profile.driver!=DatabaseKind::PolarDbPostgres) ||
            destination.isEmpty() || QFileInfo::exists(destination))
            fail("请选择用户对象及尚未存在的输出文件。");
        auto args=pgwireDumpArguments(profile.driver,scope,withData);
        if (!ysql && profile.driver!=DatabaseKind::GaussDb) args << "--column-inserts";
        auto target=scopeDatabase(profile,scope);
        if (hasGaussDatabaseNode(target.driver) || renamedCatalog || usesGaussWireCatalog(target.driver) || coordinator || doltgres) target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        if (hasGaussDatabaseNode(target.driver) || renamedCatalog || usesGaussWireCatalog(target.driver) || coordinator)
            target.database=requirePostgresJdbcDatabase(*db,scope.database,task.cancel,target.driver);
        if (usesGaussCatalog(profile.driver) && scope.kind!="database") {
            const QString schemaFilter=usesPostgresJdbcBindings(profile.driver) ? "?" : "$1";
            const QString tableFilter=usesPostgresJdbcBindings(profile.driver) ? "?" : "$2";
            const auto found=scope.kind=="schema" ?
                read(*db,"SELECT nspname FROM pg_catalog.pg_namespace WHERE nspname="+schemaFilter,task,{scope.schema},2) :
                read(*db,"SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n "
                    "ON n.oid=c.relnamespace WHERE n.nspname="+schemaFilter+" AND c.relname="+tableFilter+" AND c.relkind IN ('r','p')",
                    task,{scope.schema,scope.object},2);
            if (found.rows.size()!=1) fail("转储对象已变化，请刷新目录。");
        }
        if (scope.kind=="table" && !usesGaussCatalog(profile.driver))
            appendPostgresDescendantPartitionArgs(*db,scope,task,args);
        QString fallbackReason;
        const auto programOpt=tryDumpProgram(*db,target,task,&fallbackReason);
        QTemporaryFile file(QFileInfo(destination).absolutePath()+"/.quesail-pgwire-export-XXXXXX");
        if (!file.open()) fail(file.errorString());
        file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
        if (!programOpt) {
            const QString pureErr=exportPgwirePureSql(*db,target,scope,file,task,withData,fallbackReason);
            if (!pureErr.isEmpty()) fail(pureErr);
            db.reset();
            if (!file.flush()) fail(file.errorString());
            file.close();
            if (task.cancel->load()) fail("转储已停止。");
            if (!file.rename(destination)) fail(file.errorString());
            file.setAutoRemove(false);
            return {};
        }
        const auto program=*programOpt;
        db.reset();
        const Write write=[&](const QByteArray& data) {
            if (task.cancel->load()) fail("转储已停止。");
            if (file.pos()+data.size()>maxOutput) fail("导出超过 256 MiB，请按 Schema 分批处理。");
            if (file.write(data)!=data.size()) fail(file.errorString());
            if (task.report) task.report({file.pos(),0,TaskUnit::Bytes,"正在读取原生 SQL 转储"});
        };
        if (doltgres) {
            write("-- Quesail DoltgreSQL logical export of the selected database revision. Create the target database before restoring with psql.\n\n");
        } else if (renamedCatalog || profile.driver==DatabaseKind::HighGo || vastbase || coordinator) {
            const auto client=profile.driver==DatabaseKind::Kingbase ? QString("ksql") :
                profile.driver==DatabaseKind::UxDb ? QString("uxsql") : vastbase ? QString("vsql") : QString("psql");
            write(("-- Quesail "+databaseKindName(profile.driver)+" logical export. Restore with the matching "+client+
                " client.\n-- Review cross-schema dependencies before restoring.\n\n").toUtf8());
        } else if (gsDump) {
            const auto header = "-- Quesail " + databaseKindName(profile.driver) +
                " logical export. Restore with the matching gsql client.\n"
                "-- Review cross-schema dependencies before restoring.\n\n";
            write(header.toUtf8());
        } else {
            write(ysql
                ? "-- Quesail YSQL logical export. Create referenced tablespaces before restoring.\n"
                  "-- Restore through the matching ysqlsh client with ON_ERROR_STOP enabled.\n\n"
                : ivory
                ? "-- Quesail IvorySQL logical export. Restore with the matching IvorySQL psql client.\n"
                  "-- Review cross-schema dependencies and enable ON_ERROR_STOP before restoring.\n\n"
                : standardPg
                ? "-- Quesail PostgreSQL logical export. Review cross-schema dependencies before restoring.\n"
                  "-- Restore using a compatible psql client with ON_ERROR_STOP enabled.\n\n"
                : "-- Quesail PolarDB logical export. Review cross-schema dependencies before restoring.\n"
                  "-- Restore using a compatible psql client with ON_ERROR_STOP enabled.\n\n");
        }
        run(program,args,task,write);
        if (!file.flush()) fail(file.errorString());
        file.close();
        if (task.cancel->load()) fail("转储已停止。");
        if (!file.rename(destination)) fail(file.errorString());
        file.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QString exportTimescaleSql(const ConnectionProfile& profile,const CatalogNode& scope,const QString& destination,
                            const TaskContext& task,bool withData) {
    try {
        if (profile.driver!=engine || isSystemCatalogNode(engine,scope) || destination.isEmpty() || QFileInfo::exists(destination))
            fail("请选择 TimescaleDB 用户对象，以及尚未存在的输出文件。");
        auto target=scopeDatabase(profile,scope);
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        QString fallbackReason;
        const auto programOpt=tryDumpProgram(*db,target,task,&fallbackReason);
        QTemporaryFile staging(QFileInfo(destination).absolutePath()+"/.quesail-timescale-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
        if (!programOpt) {
            const QString pureErr=exportPgwirePureSql(*db,target,scope,staging,task,withData,fallbackReason);
            if (!pureErr.isEmpty()) fail(pureErr);
            if (!staging.flush()) fail(staging.errorString());
            staging.close();
            if (task.cancel->load()) fail("转储已停止。");
            if (!staging.rename(destination)) fail(staging.errorString());
            staging.setAutoRemove(false);
            return {};
        }
        const auto program=*programOpt;
        const auto extension=timescaleExtensionSchema(*db,task.cancel);
        const Write write=[&](const QByteArray& bytes) {
            if (task.cancel->load()) fail("转储已停止。");
            if (staging.pos()+bytes.size()>maxOutput) fail("导出超过 256 MiB，请按 Schema 分批处理。");
            if (staging.write(bytes)!=bytes.size()) fail(staging.errorString());
        };
        if (scope.kind=="database") {
            write(QString("-- Quesail TimescaleDB database SQL export.\n"
                "-- Install the matching extension in a clean database before restoring.\n"
                "-- Execute SELECT %1.timescaledb_pre_restore() on the target, then run this file.\n"
                "-- After a successful restore execute SELECT %1.timescaledb_post_restore().\n\n")
                .arg(quoteIdentifier(extension,engine)).toUtf8());
            QStringList options;
            if (!withData) {
                read(*db,"BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY",task);
                options << "--snapshot" << exportSnapshot(*db,task);
                const auto tables=read(*db,"SELECT n.nspname,c.relname FROM pg_catalog.pg_class c "
                    "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind IN ('r','p','m','S') "
                    "AND n.nspname NOT IN ('pg_catalog','information_schema') AND left(n.nspname,3)<>'pg_' "
                    "AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_extension e WHERE c.oid=ANY(e.extconfig)) "
                    "ORDER BY n.nspname,c.relname",task,{},2048);
                for (const auto& row:tables.rows)
                    options << "--exclude-table-data" << (quoteIdentifier(row.value(0).toString(),engine)+'.'+
                                                           quoteIdentifier(row.value(1).toString(),engine));
            }
            run(program,options,task,write);
        } else scopedDump(*db,program,scope,task,write,withData);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("转储已停止。");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}

QString buildPostgresSequenceDdl(const QString& schema, const QString& name,
                                 qint64 startValue, qint64 incrementBy,
                                 std::optional<qint64> minValue, std::optional<qint64> maxValue,
                                 qint64 cacheSize, bool cycle) {
    const QString qualified = schema.trimmed().isEmpty()
        ? quoteIdentifier(name, DatabaseKind::PostgreSQL)
        : quoteIdentifier(schema, DatabaseKind::PostgreSQL) + QLatin1Char('.') +
              quoteIdentifier(name, DatabaseKind::PostgreSQL);
    QStringList parts{
        QStringLiteral("CREATE SEQUENCE IF NOT EXISTS ") + qualified,
        QStringLiteral("INCREMENT BY %1").arg(incrementBy == 0 ? 1 : incrementBy)
    };
    if (minValue)
        parts << QStringLiteral("MINVALUE %1").arg(*minValue);
    else
        parts << QStringLiteral("NO MINVALUE");
    if (maxValue)
        parts << QStringLiteral("MAXVALUE %1").arg(*maxValue);
    else
        parts << QStringLiteral("NO MAXVALUE");
    parts << QStringLiteral("START WITH %1").arg(startValue);
    parts << QStringLiteral("CACHE %1").arg(qMax<qint64>(1, cacheSize));
    parts << (cycle ? QStringLiteral("CYCLE") : QStringLiteral("NO CYCLE"));
    return parts.join(QLatin1Char(' ')) + QLatin1Char(';');
}

QString exportPostgresSchemaObjectsSql(Database& db, const QString& schema,
                                       const PostgresLogicalExportOptions& options,
                                       const Cancellation& cancel) {
    const QString trimmedSchema = schema.trimmed();
    if (trimmedSchema.isEmpty())
        return {};
    const TaskContext task{cancel, {}};
    QStringList blocks;
    if (!options.includeSequences && !options.includeViews && !options.includeFunctions) return {};
    const auto version = design::postgresCatalogVersion(db.serverVersion());
    const auto extensions = read(db,
        QStringLiteral("SELECT e.extname FROM pg_catalog.pg_extension e "
                       "JOIN pg_catalog.pg_namespace n ON n.oid=e.extnamespace "
                       "WHERE n.nspname=$1 AND e.extname<>'plpgsql' ORDER BY e.extname"),
        task, {trimmedSchema}, 4000);
    for (const auto &row : extensions.rows) {
        blocks << QStringLiteral("CREATE EXTENSION IF NOT EXISTS ") +
            quoteIdentifier(row.at(0).toString(),DatabaseKind::PostgreSQL) +
            QStringLiteral(" WITH SCHEMA ") + quoteIdentifier(trimmedSchema,DatabaseKind::PostgreSQL) + ';';
    }
    // OIDs can overlap between pg_class and pg_proc. Match the catalog as
    // well as the object and only skip dependencies owned by an extension.
    const auto userObject = [](bool routine) {
        return QStringLiteral(" AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_depend d "
                              "WHERE d.refclassid='pg_catalog.pg_extension'::regclass AND d.deptype='e' ") +
               (routine ? QStringLiteral("AND d.classid='pg_catalog.pg_proc'::regclass AND d.objid=p.oid)")
                        : QStringLiteral("AND d.classid='pg_catalog.pg_class'::regclass AND d.objid=c.oid)"));
    };
    if (options.includeSequences && (version.isNull() || version >= QVersionNumber(10))) {
        const auto seqs = read(db,
            QStringLiteral("SELECT s.sequencename,s.start_value,s.increment_by,s.min_value,s.max_value,s.cache_size,s.cycle::int "
                           "FROM pg_catalog.pg_sequences s JOIN pg_catalog.pg_namespace n ON n.nspname=s.schemaname "
                           "JOIN pg_catalog.pg_class c ON c.relnamespace=n.oid AND c.relname=s.sequencename "
                           "WHERE n.nspname=$1 AND c.relkind='S'") + userObject(false) + " ORDER BY s.sequencename",
            task, {trimmedSchema}, 4000);
        for (const auto& row : seqs.rows) {
            const QString seqName = row.value(0).toString();
            if (seqName.isEmpty()) continue;
            const auto minVal = row.value(3).isNull() ? std::optional<qint64>{} : std::optional<qint64>(row.value(3).toLongLong());
            const auto maxVal = row.value(4).isNull() ? std::optional<qint64>{} : std::optional<qint64>(row.value(4).toLongLong());
            blocks << buildPostgresSequenceDdl(
                trimmedSchema, seqName, row.value(1).toLongLong(), row.value(2).toLongLong(),
                minVal, maxVal, row.value(5).toLongLong(), row.value(6).toBool());
        }
    }
    if (options.includeViews) {
        const auto views = read(db,
            QStringLiteral("SELECT c.relname,pg_catalog.pg_get_viewdef(c.oid) FROM pg_catalog.pg_class c "
                           "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                           "WHERE n.nspname=$1 AND c.relkind='v'") + userObject(false) + " ORDER BY c.relname",
            task, {trimmedSchema}, 4000);
        for (const auto& row : views.rows) {
            const QString viewName = row.value(0).toString();
            const QString def = row.value(1).toString().trimmed();
            if (viewName.isEmpty() || def.isEmpty()) continue;
            const QString qView = quoteIdentifier(trimmedSchema, DatabaseKind::PostgreSQL) + QLatin1Char('.') +
                quoteIdentifier(viewName, DatabaseKind::PostgreSQL);
            QString stmt = QStringLiteral("CREATE OR REPLACE VIEW %1 AS\n%2").arg(qView, def);
            if (!stmt.endsWith(QLatin1Char(';')))
                stmt += QLatin1Char(';');
            blocks << stmt;
        }
    }
    if (options.includeFunctions) {
        const auto funcs = read(db,
            QStringLiteral("SELECT pg_catalog.pg_get_functiondef(p.oid) FROM pg_catalog.pg_proc p "
                           "JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
                           "WHERE n.nspname=$1 AND ") +
                (!version.isNull() && version < QVersionNumber(11)
                    ? QStringLiteral("NOT p.proisagg") : QStringLiteral("p.prokind IN ('f','p','w')")) +
                userObject(true) + " ORDER BY p.proname,p.oid",
            task, {trimmedSchema}, 4000);
        for (const auto& row : funcs.rows) {
            QString def = row.value(0).toString().trimmed();
            if (def.isEmpty()) continue;
            if (!def.endsWith(QLatin1Char(';')))
                def += QLatin1Char(';');
            blocks << def;
        }
    }
    return blocks.join(QStringLiteral("\n\n")) + (blocks.isEmpty() ? QString{} : QStringLiteral("\n"));
}

QString sanitizePgDumpForOpenGauss(const QString& pgDumpSql, QStringList* notes) {
    if (notes)
        notes->clear();
    QString normalized = pgDumpSql;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = normalized.split(QLatin1Char('\n'));

    static const QRegularExpression unsupportedSetRe(
        QStringLiteral("^\\s*SET\\s+(?:default_table_access_method|idle_in_transaction_session_timeout|row_security|transaction_timeout|default_toast_compression)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bigintIdentityRe(
        QStringLiteral("\\bBIGINT\\s+GENERATED\\s+(?:ALWAYS|BY\\s+DEFAULT)\\s+AS\\s+IDENTITY\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression intIdentityRe(
        QStringLiteral("\\b(?:INTEGER|INT)\\s+GENERATED\\s+(?:ALWAYS|BY\\s+DEFAULT)\\s+AS\\s+IDENTITY\\b"),
        QRegularExpression::CaseInsensitiveOption);

    auto addNote = [&](const QString& msg) {
        if (notes && !notes->contains(msg))
            notes->append(msg);
    };

    QStringList out;
    out.reserve(lines.size());
    for (QString line : lines) {
        if (unsupportedSetRe.match(line).hasMatch()) {
            line = QStringLiteral("-- [openGauss-compat] ") + line;
            addNote(QStringLiteral("已注释 openGauss 不支持的 PostgreSQL 会话参数 SET 语句"));
        } else {
            if (bigintIdentityRe.match(line).hasMatch()) {
                line.replace(bigintIdentityRe, QStringLiteral("BIGSERIAL"));
                addNote(QStringLiteral("已将 BIGINT GENERATED AS IDENTITY 转换为 BIGSERIAL"));
            }
            if (intIdentityRe.match(line).hasMatch()) {
                line.replace(intIdentityRe, QStringLiteral("SERIAL"));
                addNote(QStringLiteral("已将 INTEGER GENERATED AS IDENTITY 转换为 SERIAL"));
            }
        }
        out.append(line);
    }
    return out.join(QLatin1Char('\n'));
}

bool isTdsqlPgServerVersion(const QString& serverVersion) {
    const QString lower = serverVersion.trimmed().toLower();
    return lower.contains(QLatin1String("tbase")) ||
           lower.contains(QLatin1String("tdsql-pg")) ||
           lower.contains(QLatin1String("tdsql_pg")) ||
           lower.contains(QLatin1String("opentenbase"));
}

QString pgwirePrimaryKeyColumnsQuerySql(const QString& schema,
                                         const QString& table,
                                         bool) {
    const QString tbl = table.trimmed();
    if (tbl.isEmpty())
        return {};
    const QString sch = schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed();
    const auto escapeLit = [](const QString& s) {
        return QString(s).replace(QLatin1Char('\''), QStringLiteral("''"));
    };
    return QStringLiteral(
               "SELECT a.attname AS column_name "
               "FROM pg_index i "
               "JOIN pg_class c ON c.oid = i.indrelid "
               "JOIN pg_namespace n ON n.oid = c.relnamespace "
               "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = ANY(i.indkey) "
               "WHERE n.nspname = '%1' AND c.relname = '%2' AND i.indisprimary "
               "ORDER BY array_position(i.indkey, a.attnum)")
        .arg(escapeLit(sch), escapeLit(tbl));
}

DumpBinaryCheck validateDumpExecutablePath(const QString& binaryPath) {
    DumpBinaryCheck out;
    const QString trimmed = binaryPath.trimmed();
    if (trimmed.isEmpty()) {
        out.error = QStringLiteral("Dump executable path is empty.");
        return out;
    }
    for (const QChar ch : trimmed) {
        if (ch.unicode() < 32) {
            out.error = QStringLiteral("Dump executable path contains control characters.");
            return out;
        }
    }
    const QFileInfo info(trimmed);
    if (!info.exists()) {
        out.error = QStringLiteral("Dump executable does not exist: %1").arg(trimmed);
        return out;
    }
    if (info.isDir()) {
        out.error = QStringLiteral("Configured dump path is a directory, not an executable file: %1").arg(trimmed);
        return out;
    }
    if (!info.isExecutable()) {
        out.error = QStringLiteral("Dump binary lacks executable permission: %1").arg(trimmed);
        return out;
    }
    out.executable = true;
    const QString canonical = info.canonicalFilePath();
    out.resolvedPath = canonical.isEmpty() ? info.absoluteFilePath() : canonical;
    return out;
}

QString buildPostgresCopyFromStdinSql(const QString& schema,
                                    const QString& tableName,
                                    const QStringList& mappedColumns,
                                    bool csvFormat,
                                    bool header,
                                    QChar delimiter) {
    const QString trimmedTable = tableName.trimmed();
    if (trimmedTable.isEmpty())
        return {};

    const QString trimmedSchema = schema.trimmed();
    const QString qualifiedTable = trimmedSchema.isEmpty()
        ? quoteIdentifier(trimmedTable, DatabaseKind::PostgreSQL)
        : quoteIdentifier(trimmedSchema, DatabaseKind::PostgreSQL) + QLatin1Char('.') +
              quoteIdentifier(trimmedTable, DatabaseKind::PostgreSQL);

    QStringList quotedCols;
    quotedCols.reserve(mappedColumns.size());
    for (const QString& rawCol : mappedColumns) {
        const QString c = rawCol.trimmed();
        if (!c.isEmpty())
            quotedCols << quoteIdentifier(c, DatabaseKind::PostgreSQL);
    }

    QString colClause;
    if (!quotedCols.isEmpty())
        colClause = QStringLiteral(" (%1)").arg(quotedCols.join(QStringLiteral(", ")));

    QStringList opts;
    opts << (csvFormat ? QStringLiteral("FORMAT csv") : QStringLiteral("FORMAT text"));
    if (csvFormat && header)
        opts << QStringLiteral("HEADER true");

    QString delimLit;
    if (delimiter == QLatin1Char('\t')) {
        delimLit = QStringLiteral("E'\\t'");
    } else if (delimiter == QLatin1Char('\'')) {
        delimLit = QStringLiteral("''''");
    } else if (delimiter == QLatin1Char('\\')) {
        delimLit = QStringLiteral("E'\\\\'");
    } else {
        delimLit = QStringLiteral("'%1'").arg(delimiter);
    }
    opts << QStringLiteral("DELIMITER %1").arg(delimLit);

    return QStringLiteral("COPY %1%2 FROM STDIN WITH (%3);")
        .arg(qualifiedTable, colClause, opts.join(QStringLiteral(", ")));
}

PostgresCopyJsonPlan buildPostgresCopyToJsonSql(const QString& schema,
                                                const QString& tableName,
                                                int pgMajorVersion,
                                                bool forceArray,
                                                const QStringList& columns) {
    PostgresCopyJsonPlan plan;
    const QString trimmedTable = tableName.trimmed();
    if (trimmedTable.isEmpty()) {
        plan.error = QStringLiteral("目标表名不能为空。");
        return plan;
    }
    if (pgMajorVersion > 0 && pgMajorVersion < 19) {
        plan.error = QStringLiteral("原生 COPY ... FORMAT json 导出需要 PostgreSQL 19 及以上版本。");
        return plan;
    }

    const QString trimmedSchema = schema.trimmed();
    const QString qualified = trimmedSchema.isEmpty()
        ? quoteIdentifier(trimmedTable, DatabaseKind::PostgreSQL)
        : quoteIdentifier(trimmedSchema, DatabaseKind::PostgreSQL) + QLatin1Char('.') +
              quoteIdentifier(trimmedTable, DatabaseKind::PostgreSQL);

    QStringList quotedCols;
    for (const QString& raw : columns) {
        const QString c = raw.trimmed();
        if (!c.isEmpty())
            quotedCols << quoteIdentifier(c, DatabaseKind::PostgreSQL);
    }
    const QString colClause = quotedCols.isEmpty()
        ? QString()
        : QStringLiteral(" (%1)").arg(quotedCols.join(QStringLiteral(", ")));

    QStringList opts{QStringLiteral("FORMAT json")};
    if (forceArray)
        opts << QStringLiteral("FORCE_ARRAY true");

    plan.supported = true;
    plan.sql = QStringLiteral("COPY %1%2 TO STDOUT WITH (%3);")
                   .arg(qualified, colClause, opts.join(QStringLiteral(", ")));
    return plan;
}

QStringList buildPgDumpSelectedTableArgs(const QStringList& qualifiedTables,
                                         const QStringList& excludedTables) {
    auto safeTableArg = [](const QString& raw) -> QString {
        const QString t = raw.trimmed();
        if (t.isEmpty() || t.contains(QChar::Null) || t.contains(QLatin1Char(';')) ||
            t.contains(QLatin1Char('\n')) || t.contains(QLatin1Char('\r'))) {
            throw std::runtime_error("pg_dump 表过滤参数包含非法字符。");
        }
        return t;
    };

    QStringList args;
    for (const QString& t : qualifiedTables) {
        if (!t.trimmed().isEmpty())
            args << (QStringLiteral("--table=") + safeTableArg(t));
    }
    for (const QString& ex : excludedTables) {
        if (!ex.trimmed().isEmpty())
            args << (QStringLiteral("--exclude-table=") + safeTableArg(ex));
    }
    return args;
}

QVector<SeparateDumpFileEntry> planSeparateTableDumpFiles(const QString& outputDir,
                                                          const QStringList& tableNames,
                                                          const QString& extension) {
    QVector<SeparateDumpFileEntry> out;
    const QDir dir(outputDir.trimmed());
    QString ext = extension.trimmed().toLower();
    if (ext.isEmpty())
        ext = QStringLiteral("sql");
    if (ext.startsWith(QLatin1Char('.')))
        ext.remove(0, 1);

    QHash<QString, int> seenStems;
    for (const QString& rawName : tableNames) {
        const QString trimmed = rawName.trimmed();
        if (trimmed.isEmpty())
            continue;
        QString stem;
        stem.reserve(trimmed.size());
        for (const QChar ch : trimmed) {
            if (ch.isLetterOrNumber() || ch == QLatin1Char('_') ||
                ch == QLatin1Char('-') || ch == QLatin1Char('.')) {
                stem.append(ch);
            } else {
                stem.append(QLatin1Char('_'));
            }
        }
        if (stem.isEmpty())
            stem = QStringLiteral("table");

        const QString lowerStem = stem.toLower();
        const int dupCount = seenStems.value(lowerStem, 0) + 1;
        seenStems.insert(lowerStem, dupCount);
        if (dupCount > 1)
            stem += QStringLiteral("_%1").arg(dupCount);

        out.append({trimmed, dir.filePath(stem + QLatin1Char('.') + ext)});
    }
    return out;
}

PgDumpVersionCompatibility validatePgDumpVersionCompatibility(int clientMajor, int serverMajor) {
    PgDumpVersionCompatibility out;
    if (clientMajor <= 0 || serverMajor <= 0) {
        out.compatible = false;
        out.message = QStringLiteral("PostgreSQL 客户端或服务端主版本号无效。");
        return out;
    }
    if (clientMajor < serverMajor) {
        out.compatible = false;
        out.message = quesail::trText(QStringLiteral("pg_dump 客户端版本 (%1) 低于服务端主版本 (%2)，请升级客户端工具。"))
                          .arg(clientMajor)
                          .arg(serverMajor);
        return out;
    }
    if (clientMajor > serverMajor) {
        out.compatible = true;
        out.warningOnly = true;
        out.message = quesail::trText(QStringLiteral("pg_dump 客户端版本 (%1) 高于服务端版本 (%2)，兼容备份模式已启用。"))
                          .arg(clientMajor)
                          .arg(serverMajor);
        return out;
    }
    out.compatible = true;
    out.warningOnly = false;
    return out;
}

QStringList candidateLocalClientBinaryDirs(const QString& toolName,
                                         const QString& osFamily,
                                         const QString& cpuArch) {
    const QString tool = toolName.trimmed().toLower();
    QString os = osFamily.trimmed().toLower();
    if (os.isEmpty())
        os = QSysInfo::kernelType().toLower();
    QString arch = cpuArch.trimmed().toLower();
    if (arch.isEmpty())
        arch = QSysInfo::currentCpuArchitecture().toLower();

    const bool isMysqlTool = tool.contains(QLatin1String("mysql"));
    QStringList dirs;
    auto addUnique = [&dirs](const QString& dir) {
        if (!dir.isEmpty() && !dirs.contains(dir))
            dirs.append(dir);
    };

    if (os == QLatin1String("darwin") || os == QLatin1String("macos") || os == QLatin1String("osx")) {
        const bool isArm = (arch == QLatin1String("arm64") || arch == QLatin1String("aarch64"));
        if (isArm) {
            addUnique(QStringLiteral("/opt/homebrew/bin"));
            addUnique(isMysqlTool ? QStringLiteral("/opt/homebrew/opt/mysql-client/bin")
                                  : QStringLiteral("/opt/homebrew/opt/libpq/bin"));
            addUnique(QStringLiteral("/opt/homebrew/opt/libpq/bin"));
            addUnique(QStringLiteral("/opt/homebrew/opt/mysql-client/bin"));
            addUnique(QStringLiteral("/usr/local/bin"));
        } else {
            addUnique(QStringLiteral("/usr/local/bin"));
            addUnique(isMysqlTool ? QStringLiteral("/usr/local/opt/mysql-client/bin")
                                  : QStringLiteral("/usr/local/opt/libpq/bin"));
            addUnique(QStringLiteral("/opt/homebrew/bin"));
        }
        addUnique(QStringLiteral("/Applications/Postgres.app/Contents/Versions/latest/bin"));
        addUnique(QStringLiteral("/usr/bin"));
    } else if (os == QLatin1String("windows") || os == QLatin1String("winnt")) {
        if (isMysqlTool) {
            addUnique(QStringLiteral("C:/Program Files/MySQL/MySQL Server 8.4/bin"));
            addUnique(QStringLiteral("C:/Program Files/MySQL/MySQL Server 8.0/bin"));
            addUnique(QStringLiteral("C:/Program Files/MariaDB 11.4/bin"));
        } else {
            addUnique(QStringLiteral("C:/Program Files/PostgreSQL/18/bin"));
            addUnique(QStringLiteral("C:/Program Files/PostgreSQL/17/bin"));
            addUnique(QStringLiteral("C:/Program Files/PostgreSQL/16/bin"));
            addUnique(QStringLiteral("C:/Program Files/PostgreSQL/15/bin"));
        }
    } else {
        // Linux (including aarch64/arm64 & x86_64)
        addUnique(QStringLiteral("/usr/bin"));
        addUnique(QStringLiteral("/usr/local/bin"));
        if (!isMysqlTool) {
            addUnique(QStringLiteral("/usr/lib/postgresql/18/bin"));
            addUnique(QStringLiteral("/usr/lib/postgresql/17/bin"));
            addUnique(QStringLiteral("/usr/lib/postgresql/16/bin"));
            addUnique(QStringLiteral("/usr/lib/postgresql/15/bin"));
            addUnique(QStringLiteral("/opt/postgresql/bin"));
        } else {
            addUnique(QStringLiteral("/opt/mysql/bin"));
        }
        if (arch == QLatin1String("aarch64") || arch == QLatin1String("arm64")) {
            addUnique(QStringLiteral("/usr/lib/aarch64-linux-gnu"));
        }
    }
    return dirs;
}

QString buildPostgresUniqueConstraintDdl(const QString& schema,
                                         const QString& tableName,
                                         const QString& constraintName,
                                         const QStringList& columns) {
    const QString tbl = tableName.trimmed();
    const QString uq = constraintName.trimmed();
    if (tbl.isEmpty() || uq.isEmpty() || columns.isEmpty())
        return {};

    auto qPg = [](const QString& id) {
        QString s = id.trimmed();
        s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + s + QLatin1Char('"');
    };
    const QString s = schema.trimmed();
    const QString target = s.isEmpty() ? qPg(tbl) : (qPg(s) + QLatin1Char('.') + qPg(tbl));
    QStringList qCols;
    for (const QString& c : columns) {
        if (!c.trimmed().isEmpty())
            qCols.append(qPg(c));
    }
    if (qCols.isEmpty())
        return {};

    return QStringLiteral("ALTER TABLE ONLY %1 ADD CONSTRAINT %2 UNIQUE (%3);")
        .arg(target, qPg(uq), qCols.join(QStringLiteral(", ")));
}

QStringList buildPgDumpWholeDatabaseArgs(const QString& databaseName,
                                         const QString& formatFlag,
                                         bool cleanBeforeRestore) {
    const QString db = databaseName.trimmed();
    if (db.isEmpty() || db.contains(QChar::Null))
        return {};
    const QString fmt = formatFlag.trimmed().toLower();
    const QString safeFmt = (fmt == QLatin1String("p") || fmt == QLatin1String("d") || fmt == QLatin1String("t"))
                                ? fmt
                                : QStringLiteral("c");

    QStringList args{QStringLiteral("-F"), safeFmt};
    if (cleanBeforeRestore && safeFmt == QLatin1String("p"))
        args << QStringLiteral("--clean") << QStringLiteral("--if-exists");
    args << QStringLiteral("-d") << db;
    return args;
}

QString buildDeterministicPagedExportOrderBy(const QStringList& primaryKeyColumns,
                                             const QString& fallbackOrderColumn) {
    auto qCol = [](const QString& id) {
        QString s = id.trimmed();
        s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + s + QLatin1Char('"');
    };
    QStringList cols;
    for (const QString& pk : primaryKeyColumns) {
        if (!pk.trimmed().isEmpty())
            cols.append(qCol(pk));
    }
    if (cols.isEmpty() && !fallbackOrderColumn.trimmed().isEmpty())
        cols.append(qCol(fallbackOrderColumn));
    if (cols.isEmpty())
        return {};
    return QStringLiteral("ORDER BY ") + cols.join(QStringLiteral(", "));
}

QString buildPostgresTableConstraintsCatalogSql(const QString& schemaName, const QString& tableName) {
    QString sc = schemaName.trimmed().isEmpty() ? QStringLiteral("public") : schemaName.trimmed();
    QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || sc.contains(QChar::Null) || tbl.contains(QChar::Null))
        return {};
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    tbl.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT c.conname, c.contype::text AS contype, pg_catalog.pg_get_constraintdef(c.oid, true) AS definition "
        "FROM pg_catalog.pg_constraint c "
        "JOIN pg_catalog.pg_class rel ON rel.oid = c.conrelid "
        "JOIN pg_catalog.pg_namespace nsp ON nsp.oid = rel.relnamespace "
        "WHERE nsp.nspname = '%1' AND rel.relname = '%2' "
        "AND c.contype IN ('p', 'u', 'f', 'c', 'x') "
        "ORDER BY CASE c.contype WHEN 'p' THEN 0 WHEN 'u' THEN 1 WHEN 'f' THEN 2 WHEN 'c' THEN 3 ELSE 4 END, c.conname;")
        .arg(sc, tbl);
}

QString quoteKingbaseQualifiedObjectName(const QString& schemaName, const QString& objectName) {
    auto qId = [](const QString& raw) {
        QString s = raw.trimmed();
        if (s.isEmpty() || s.contains(QChar::Null))
            return QString{};
        s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + s + QLatin1Char('"');
    };
    const QString obj = qId(objectName);
    if (obj.isEmpty())
        return {};
    const QString sc = qId(schemaName);
    return sc.isEmpty() ? obj : (sc + QLatin1Char('.') + obj);
}

QString formatKingbaseExtendedTypeName(const QString& rawTypeName) {
    const QString trimmed = rawTypeName.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("UNKNOWN");
    const QString lower = trimmed.toLower();
    if (lower.contains(QLatin1String("kingbase8.util.kbobject")) || lower == QLatin1String("kbobject"))
        return QStringLiteral("KBOBJECT");
    if (lower == QLatin1String("vector"))
        return QStringLiteral("VECTOR");
    return trimmed.toUpper();
}

QString buildKingbaseV8R6SchemaObjectsUnionSql(const QString& schemaName) {
    QString sc = schemaName.trimmed().isEmpty() ? QStringLiteral("public") : schemaName.trimmed();
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT table_name::text AS object_name, 'TABLE'::text AS object_kind, "
               "(table_type = 'SYSTEM TABLE')::boolean AS is_system "
               "FROM information_schema.tables "
               "WHERE table_schema = '%1' "
               "UNION ALL "
               "SELECT routine_name::text AS object_name, routine_type::text AS object_kind, "
               "false::boolean AS is_system "
               "FROM information_schema.routines "
               "WHERE routine_schema = '%1' "
               "ORDER BY object_kind, object_name;")
        .arg(sc);
}

bool isPgVectorExtensionType(const QString& typeName) {
    const QString t = typeName.trimmed().toLower();
    static const QRegularExpression vecRe(
        QStringLiteral("^(?:pg_catalog\\.)?(?:public\\.)?(?:vector|halfvec|sparsevec|bit)(?:\\(\\s*\\d+\\s*\\))?$"));
    return vecRe.match(t).hasMatch();
}

namespace {
QString quotePgIdentLocal(const QString& ident) {
    QString s = ident.trimmed();
    s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(s);
}
QString escapePgSqlStrLocal(QString s) {
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return s;
}
} // namespace

QString formatPostgresTablePrivilegeGrantDdl(const QString& schema,
                                             const QString& table,
                                             const QString& grantee,
                                             const QStringList& privileges,
                                             int serverMajorVersion,
                                             bool withGrantOption) {
    const QString tbl = table.trimmed();
    const QString gr = grantee.trimmed();
    if (tbl.isEmpty() || gr.isEmpty() || tbl.contains(QChar::Null) || gr.contains(QChar::Null))
        return {};
    static const QStringList kAllowed = {
        QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"),
        QStringLiteral("DELETE"), QStringLiteral("TRUNCATE"), QStringLiteral("REFERENCES"),
        QStringLiteral("TRIGGER"), QStringLiteral("MAINTAIN"), QStringLiteral("ALL")
    };
    QStringList kept;
    for (const QString& raw : privileges) {
        const QString u = raw.trimmed().toUpper();
        if (!kAllowed.contains(u))
            continue;
        if (u == QLatin1String("MAINTAIN") && serverMajorVersion > 0 && serverMajorVersion < 17)
            continue;
        if (!kept.contains(u))
            kept << u;
    }
    if (kept.isEmpty())
        return {};
    const QString sc = schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed();
    const QString target = QStringLiteral("%1.%2").arg(quotePgIdentLocal(sc), quotePgIdentLocal(tbl));
    const QString granteeExpr = gr.compare(QLatin1String("PUBLIC"), Qt::CaseInsensitive) == 0
        ? QStringLiteral("PUBLIC")
        : quotePgIdentLocal(gr);
    return QStringLiteral("GRANT %1 ON TABLE %2 TO %3%4;")
        .arg(kept.join(QStringLiteral(", ")),
             target,
             granteeExpr,
             withGrantOption ? QStringLiteral(" WITH GRANT OPTION") : QString());
}

QString formatPostgresRoleConnectionLimitClause(int connectionLimit) {
    if (connectionLimit < 0)
        return QStringLiteral("CONNECTION LIMIT -1");
    return QStringLiteral("CONNECTION LIMIT %1").arg(connectionLimit);
}

QString formatPostgresDefaultPrivilegesDdl(const QString& forRole,
                                           const QString& schema,
                                           const QString& objectClass,
                                           const QStringList& privileges,
                                           const QString& grantee) {
    const QString sc = schema.trimmed();
    const QString gr = grantee.trimmed();
    const QString obj = objectClass.trimmed().toUpper();
    if (sc.isEmpty() || gr.isEmpty() || privileges.isEmpty() ||
        sc.contains(QChar::Null) || gr.contains(QChar::Null))
        return {};
    QStringList privs;
    for (const QString& p : privileges) {
        const QString u = p.trimmed().toUpper();
        if (!u.isEmpty() && !privs.contains(u))
            privs << u;
    }
    if (privs.isEmpty())
        return {};
    const QString normalizedClass =
        (obj == QLatin1String("SEQUENCES") || obj == QLatin1String("FUNCTIONS") ||
         obj == QLatin1String("ROUTINES") || obj == QLatin1String("TYPES") ||
         obj == QLatin1String("SCHEMAS"))
            ? obj
            : QStringLiteral("TABLES");
    const QString rolePart = forRole.trimmed().isEmpty()
        ? QString()
        : QStringLiteral("FOR ROLE %1 ").arg(quotePgIdentLocal(forRole));
    const QString granteeExpr = gr.compare(QLatin1String("PUBLIC"), Qt::CaseInsensitive) == 0
        ? QStringLiteral("PUBLIC")
        : quotePgIdentLocal(gr);
    return QStringLiteral("ALTER DEFAULT PRIVILEGES %1IN SCHEMA %2 GRANT %3 ON %4 TO %5;")
        .arg(rolePart,
             quotePgIdentLocal(sc),
             privs.join(QStringLiteral(", ")),
             normalizedClass,
             granteeExpr);
}

QString buildPostgresPartitionListRefreshSql(const QString& schema,
                                             const QString& parentTable,
                                             bool tolerantOfMissingParent) {
    const QString sc = escapePgSqlStrLocal(schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed());
    const QString pt = escapePgSqlStrLocal(parentTable.trimmed());
    if (pt.isEmpty())
        return {};
    const QString joinKind = tolerantOfMissingParent ? QStringLiteral("LEFT JOIN") : QStringLiteral("INNER JOIN");
    return QStringLiteral(
        "SELECT child.relname AS partition_name, ns_child.nspname AS partition_schema "
        "FROM pg_catalog.pg_class parent "
        "JOIN pg_catalog.pg_namespace ns_parent ON ns_parent.oid = parent.relnamespace "
        "%1 pg_catalog.pg_inherits inh ON inh.inhparent = parent.oid "
        "%1 pg_catalog.pg_class child ON child.oid = inh.inhrelid "
        "%1 pg_catalog.pg_namespace ns_child ON ns_child.oid = child.relnamespace "
        "WHERE ns_parent.nspname = '%2' AND parent.relname = '%3' AND child.oid IS NOT NULL "
        "ORDER BY child.relname;")
        .arg(joinKind, sc, pt);
}

QString buildGaussDbColumnMetadataFallbackSql(const QString& schema, const QString& tableName) {
    const QString sc = escapePgSqlStrLocal(schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed());
    const QString tbl = escapePgSqlStrLocal(tableName.trimmed());
    if (tbl.isEmpty())
        return {};
    return QStringLiteral(
        "SELECT a.attnum AS ordinal_position, "
        "a.attname AS column_name, "
        "pg_catalog.format_type(a.atttypid, a.atttypmod) AS data_type, "
        "(NOT a.attnotnull) AS is_nullable, "
        "pg_catalog.pg_get_expr(ad.adbin, ad.adrelid) AS column_default, "
        "pg_catalog.col_description(c.oid, a.attnum) AS column_comment "
        "FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
        "JOIN pg_catalog.pg_attribute a ON a.attrelid = c.oid "
        "LEFT JOIN pg_catalog.pg_attrdef ad ON ad.adrelid = a.attrelid AND ad.adnum = a.attnum "
        "WHERE n.nspname = '%1' AND c.relname = '%2' AND a.attnum > 0 AND NOT a.attisdropped "
        "ORDER BY a.attnum;")
        .arg(sc, tbl);
}

QString buildKingbaseTableAndColumnCommentsSql(const QString& schema,
                                             const QString& tableName,
                                             bool preferSysCatalog) {
    const QString sc = escapePgSqlStrLocal(schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed());
    const QString tbl = escapePgSqlStrLocal(tableName.trimmed());
    if (tbl.isEmpty())
        return {};
    const QString catNs = preferSysCatalog ? QStringLiteral("sys_catalog") : QStringLiteral("pg_catalog");
    return QStringLiteral(
        "SELECT c.relname AS table_name, "
        "%1.obj_description(c.oid, 'pg_class') AS table_comment, "
        "a.attname AS column_name, "
        "%1.col_description(c.oid, a.attnum) AS column_comment, "
        "%1.format_type(a.atttypid, a.atttypmod) AS data_type "
        "FROM %1.pg_class c "
        "JOIN %1.pg_namespace n ON n.oid = c.relnamespace "
        "JOIN %1.pg_attribute a ON a.attrelid = c.oid "
        "WHERE n.nspname = '%2' AND c.relname = '%3' AND a.attnum > 0 AND NOT a.attisdropped "
        "ORDER BY a.attnum;")
        .arg(catNs, sc, tbl);
}
}
