#include "quesail/duckdb_schema_export.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <algorithm>
#include <set>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryFile>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto driver = DatabaseKind::DuckDb;

[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QueryResult read(Database& db, const QString& statement, const Cancellation& cancel,
                 const QVector<QVariant>& args = {}, int rows = 6000) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{rows, 24 * 1024 * 1024, 1048576};
    const auto result = args.isEmpty() ? db.execute(statement, limits, cancel) : db.executeBound(statement, args, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("DuckDB 目录超过完整导出上限。");
    return result;
}

QString ident(const QString& name) {
    if (name.isEmpty() || name.contains(QChar(0)) || name.contains('\r') || name.contains('\n'))
        fail("DuckDB 对象名称包含无法导出的字符。");
    return quoteIdentifier(name, driver);
}
QString literal(QString value) {
    if (value.contains(QChar(0))) fail("DuckDB 注释包含空字符。");
    return "'" + value.replace("'", "''") + "'";
}
QString qualified(const QString& schema, const QString& name) { return ident(schema) + '.' + ident(name); }

struct Object {
    qint64 id = 0;
    QString name, type, ddl, description;
};

QString viewQuery(const QString& ddl) {
    const auto bytes = ddl.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), bytes.size()), sql::Dialect::PostgreSQL);
    int parentheses = 0;
    for (const auto& token : lexed.tokens) {
        const auto value = bytes.mid(token.begin, token.end - token.begin);
        if (token.kind == sql::TokenKind::Symbol && value == "(") ++parentheses;
        if (token.kind == sql::TokenKind::Symbol && value == ")") --parentheses;
        if (!parentheses && token.kind == sql::TokenKind::Word && value.toUpper() == "AS")
            return QString::fromUtf8(bytes.mid(token.end)).trimmed();
    }
    fail("未能识别 DuckDB 视图查询。");
}

void addViewReferences(QJsonValue value, const QString& database, const QString& schema,
                       QSet<QString> ctes, QSet<QString>& references, int levels = 0) {
    if (levels > 128) fail("DuckDB 视图查询嵌套过深。");
    if (value.isArray()) {
        for (const auto& entry : value.toArray())
            addViewReferences(entry, database, schema, ctes, references, levels + 1);
    }
    if (!value.isObject()) return;
    const auto object = value.toObject();
    for (const auto& entry : object.value("cte_map").toObject().value("map").toArray())
        ctes.insert(entry.toObject().value("key").toString().toLower());
    if (object.value("type").toString() == "BASE_TABLE") {
        const auto catalog = object.value("catalog_name").toString();
        const auto owner = object.value("schema_name").toString();
        const auto name = object.value("table_name").toString().toLower();
        if (!name.isEmpty() && (catalog.isEmpty() || catalog.compare(database, Qt::CaseInsensitive) == 0) &&
            (owner.isEmpty() || owner.compare(schema, Qt::CaseInsensitive) == 0) &&
            (!owner.isEmpty() || !catalog.isEmpty() || !ctes.contains(name)))
            references.insert(name);
    }
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
        addViewReferences(it.value(), database, schema, ctes, references, levels + 1);
}

QVector<int> orderedObjects(Database& db, const QVector<Object>& objects, const QString& database,
                            const QString& schema, const Cancellation& cancel) {
    QHash<qint64, int> ids;
    QHash<QString, int> names;
    QVector<QSet<int>> prereqs(objects.size());
    QVector<QVector<int>> dependents(objects.size());
    for (int i = 0; i < objects.size(); ++i) {
        ids.insert(objects[i].id, i);
        if (objects[i].type == "TABLE" || objects[i].type == "VIEW") names.insert(objects[i].name.toLower(), i);
    }
    const auto require = [&](int dependent, int parent) {
        if (dependent < 0 || parent < 0 || dependent == parent || prereqs[dependent].contains(parent)) return;
        prereqs[dependent].insert(parent);
        dependents[parent] << dependent;
    };
    for (const auto& row : read(db, "SELECT objid,refobjid FROM duckdb_dependencies()", cancel, {}, 35000).rows)
        require(ids.value(row[1].toLongLong(), -1), ids.value(row[0].toLongLong(), -1));

    for (int i = 0; i < objects.size(); ++i) {
        const auto& object = objects[i];
        if (object.type != "VIEW") continue;
        const auto ast = read(db, "SELECT json_serialize_sql(CAST(? AS VARCHAR))::VARCHAR", cancel, {viewQuery(object.ddl)}, 1);
        const auto tree = QJsonDocument::fromJson(ast.rows.value(0).value(0).toString().toUtf8()).object();
        if (tree.value("error").toBool(true) || !tree.value("statements").isArray())
            fail(quesail::trText(QStringLiteral("无法解析视图 %1 的依赖。")).arg(qualified(schema, object.name)));
        QSet<QString> references;
        addViewReferences(tree, database, schema, {}, references);
        for (const auto& name : references) require(i, names.value(name, -1));
    }

    std::set<int> ready;
    for (int i = 0; i < prereqs.size(); ++i)
        if (prereqs[i].isEmpty()) ready.insert(i);
    QVector<int> ordered;
    while (!ready.empty()) {
        const auto next = *ready.begin();
        ready.erase(ready.begin());
        ordered << next;
        for (const auto dep : dependents[next]) {
            prereqs[dep].remove(next);
            if (prereqs[dep].isEmpty()) ready.insert(dep);
        }
    }
    if (ordered.size() != objects.size()) fail("DuckDB 源 Schema 存在循环依赖，请先整理对象定义。");
    return ordered;
}

void writeSchema(Database& db, const CatalogNode& node, QIODevice& output, const TaskContext& task, bool withData) {
    const auto current = read(db, "SELECT current_database()", task.cancel, {}, 1).rows.value(0).value(0).toString();
    if (current.isEmpty() || (!node.database.isEmpty() && node.database != current))
        fail("当前连接的 DuckDB 文件与选定 Schema 不一致。");
    read(db, "BEGIN TRANSACTION", task.cancel);
    const auto schema = read(db, "SELECT comment FROM duckdb_schemas() "
        "WHERE database_name=current_database() AND schema_name=? AND (NOT internal OR schema_name='main')", task.cancel, {node.schema}, 1);
    if (schema.rows.size() != 1) fail("请刷新目录并选择 DuckDB 用户 Schema。");
    const auto objects = read(db,
        "WITH objects AS ("
        "SELECT sequence_oid AS oid,sequence_name AS name,'SEQUENCE' AS kind,sql,comment FROM duckdb_sequences() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT temporary "
        "UNION ALL SELECT table_oid,table_name,'TABLE',sql,comment FROM duckdb_tables() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal AND NOT temporary "
        "UNION ALL SELECT view_oid,view_name,'VIEW',sql,comment FROM duckdb_views() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal AND NOT temporary "
        "UNION ALL SELECT index_oid,index_name,'INDEX',sql,comment FROM duckdb_indexes() "
        "WHERE database_name=current_database() AND schema_name=?) "
        "SELECT * FROM objects ORDER BY CASE kind WHEN 'SEQUENCE' THEN 1 WHEN 'TABLE' THEN 2 WHEN 'VIEW' THEN 3 ELSE 4 END,oid",
        task.cancel, {node.schema,node.schema,node.schema,node.schema});
    QVector<Object> entries;
    for (const auto& row : objects.rows) {
        if (row.value(0).toLongLong() <= 0 || row.value(3).toString().trimmed().isEmpty())
            fail(quesail::trText(QStringLiteral("未能读取对象 %1 的定义。")).arg(qualified(node.schema, row.value(1).toString())));
        entries << Object{row[0].toLongLong(), row[1].toString(), row[2].toString(), row[3].toString(), row[4].toString()};
    }
    const auto order = orderedObjects(db, entries, current, node.schema, task.cancel);
    const auto types = read(db,
        "SELECT type_name,logical_type,to_json(labels)::VARCHAR,comment FROM duckdb_types() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal ORDER BY type_oid",
        task.cancel, {node.schema});
    const auto macros = read(db,
        "SELECT DISTINCT function_name FROM duckdb_functions() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal ORDER BY 1", task.cancel, {node.schema});
    const auto comments = read(db,
        "SELECT table_name,column_name,comment FROM duckdb_columns() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal AND comment IS NOT NULL "
        "ORDER BY table_name,column_index", task.cancel, {node.schema}, 24000);
    read(db, "COMMIT", task.cancel);

    qint64 bytesWritten = 0;
    const auto write = [&](const QString& sql) {
        if (task.cancel->load()) fail("操作已停止。");
        const auto bytes = sql.toUtf8();
        if (bytesWritten + bytes.size() > 64 * 1024 * 1024) fail("DuckDB 结构 SQL 超过 64 MiB。");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
        bytesWritten += bytes.size();
    };
    const auto schemaName = ident(node.schema);
    write(quesail::trText(QStringLiteral("-- Quesail DuckDB Schema 结构导出\n-- 源 Schema %1\n-- 请在目标 DuckDB 文件中执行。跨 Schema 的依赖、宏、自定义复合类型和数据需单独迁移。\n\n")).arg(schemaName));
    write("CREATE SCHEMA IF NOT EXISTS " + schemaName + ";\nSET schema = " + literal(node.schema) + ";\n\n");
    const auto schemaComment = schema.rows.front().value(0).toString();
    if (!schemaComment.isEmpty()) write("COMMENT ON SCHEMA " + schemaName + " IS " + literal(schemaComment) + ";\n");
    for (const auto& row : macros.rows) write(quesail::trText(QStringLiteral("-- 需预先提供函数或宏 %1\n")).arg(qualified(node.schema, row[0].toString())));
    for (const auto& row : types.rows) {
        const auto name = qualified(node.schema, row[0].toString());
        if (row[1].toString() != "ENUM") {
            write(quesail::trText(QStringLiteral("-- 需单独迁移类型 %1\n")).arg(name));
            continue;
        }
        QStringList labels;
        for (const auto& label : QJsonDocument::fromJson(row[2].toString().toUtf8()).array())
            labels << literal(label.toString());
        if (labels.isEmpty()) fail(quesail::trText(QStringLiteral("未能读取枚举类型 %1 的标签。")).arg(name));
        write("CREATE TYPE " + name + " AS ENUM (" + labels.join(", ") + ");\n");
        if (!row[3].toString().isEmpty()) write("COMMENT ON TYPE " + name + " IS " + literal(row[3].toString()) + ";\n");
    }
    write("\n");
    for (int i = 0; i < order.size(); ++i) {
        const auto& object = entries[order[i]];
        if (task.report) task.report({i, order.size(), TaskUnit::Items, quesail::trText(QStringLiteral("正在导出 %1")).arg(object.name)});
        write(object.ddl.trimmed() + (object.ddl.trimmed().endsWith(';') ? "\n" : ";\n"));
        if (!object.description.isEmpty())
            write("COMMENT ON " + object.type + " " + qualified(node.schema, object.name) + " IS " +
                  literal(object.description) + ";\n");
        write("\n");
    }
    for (const auto& row : comments.rows)
        write("COMMENT ON COLUMN " + qualified(node.schema, row[0].toString()) + '.' +
              ident(row[1].toString()) + " IS " + literal(row[2].toString()) + ";\n");
    if (withData) {
        auto formatInsertVal = [](const QVariant& val) -> QString {
            if (!val.isValid() || val.isNull())
                return QStringLiteral("NULL");
            const int ut = val.userType();
            if (ut == QMetaType::Bool)
                return val.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
            if (ut == QMetaType::Int || ut == QMetaType::LongLong || ut == QMetaType::UInt || ut == QMetaType::ULongLong)
                return val.toString();
            if (ut == QMetaType::QByteArray)
                return QStringLiteral("'\\x") + QString::fromLatin1(val.toByteArray().toHex()) + QStringLiteral("'::BLOB");
            QString text = val.toString();
            text.replace(QLatin1Char('\''), QStringLiteral("''"));
            return QLatin1Char('\'') + text + QLatin1Char('\'');
        };
        write(QStringLiteral("\n-- 表数据\n"));
        for (int i = 0; i < int(order.size()); ++i) {
            const auto& object = entries[order[i]];
            if (object.type != QLatin1String("TABLE"))
                continue;
            const QString qTable = qualified(node.schema, object.name);
            const auto data = read(db, QStringLiteral("SELECT * FROM ") + qTable, task.cancel, {}, 50000);
            if (data.rows.isEmpty() || data.columns.isEmpty())
                continue;
            QStringList colList;
            for (int c = 0; c < int(data.columns.size()); ++c)
                colList << ident(data.columns.at(c));
            const QString prefix = QStringLiteral("INSERT INTO %1 (%2) VALUES (")
                                       .arg(qTable, colList.join(QStringLiteral(", ")));
            for (int r = 0; r < int(data.rows.size()); ++r) {
                QStringList vals;
                for (int c = 0; c < int(data.columns.size()); ++c)
                    vals << formatInsertVal(data.rows.at(r).value(c));
                write(prefix + vals.join(QStringLiteral(", ")) + QStringLiteral(");\n"));
            }
            write(QStringLiteral("\n"));
        }
    }
    write("RESET schema;\n");
}
}

QString exportDuckDbSchemaSql(const ConnectionProfile& profile, const CatalogNode& node, const QString& destination,
                              const TaskContext& task, bool withData) {
    try {
        if (profile.driver != driver || node.kind != "schema" || node.schema.isEmpty() || profile.http.enabled ||
            isSystemCatalogNode(driver, node))
            fail("请选择 DuckDB 文件中的用户 Schema。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.quesail-schema-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        auto connection = profile;
        connection.advanced.initialSql.clear();
        const auto database = connectDatabase(connection);
        writeSchema(*database, node, staging, task, withData);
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

QString buildDuckDbS3SecretSql(const DuckDbS3EndpointSpec& spec) {
    QString name = spec.secretName.trimmed();
    static const QRegularExpression kSecretNameRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    if (!kSecretNameRe.match(name).hasMatch())
        throw std::invalid_argument("Invalid DuckDB secret identifier.");

    QString endpoint = spec.endpoint.trimmed();
    if (endpoint.startsWith(QLatin1String("https://"), Qt::CaseInsensitive))
        endpoint = endpoint.mid(8);
    else if (endpoint.startsWith(QLatin1String("http://"), Qt::CaseInsensitive))
        endpoint = endpoint.mid(7);
    while (endpoint.endsWith(QLatin1Char('/')))
        endpoint.chop(1);

    if (endpoint.isEmpty() || endpoint.contains(QChar::Null) ||
        endpoint.contains(QLatin1Char('\'')) || endpoint.contains(QLatin1Char('@')) ||
        endpoint.contains(QLatin1Char('\r')) || endpoint.contains(QLatin1Char('\n'))) {
        throw std::invalid_argument("Invalid DuckDB S3 endpoint host.");
    }

    QString parts;
    parts += QStringLiteral("TYPE S3");
    if (spec.useCredentialChain)
        parts += QStringLiteral(", PROVIDER CREDENTIAL_CHAIN");
    parts += QStringLiteral(", ENDPOINT '%1'").arg(endpoint);
    parts += QStringLiteral(", URL_STYLE '%1'")
                 .arg(spec.pathStyle ? QStringLiteral("path") : QStringLiteral("vhost"));
    parts += QStringLiteral(", USE_SSL %1")
                 .arg(spec.useSsl ? QStringLiteral("true") : QStringLiteral("false"));

    QString region = spec.region.trimmed();
    if (!region.isEmpty()) {
        if (region.contains(QLatin1Char('\'')) || region.contains(QChar::Null))
            throw std::invalid_argument("Invalid DuckDB S3 region.");
        parts += QStringLiteral(", REGION '%1'").arg(region);
    }

    return QStringLiteral("CREATE OR REPLACE SECRET \"%1\" (%2);").arg(name, parts);
}

bool isDuckDbSpatialGeometryType(const QString& columnTypeName) {
    const QString t = columnTypeName.trimmed().toUpper();
    return t == QLatin1String("GEOMETRY") || t == QLatin1String("WKB_BLOB") ||
           t == QLatin1String("POINT_2D") || t == QLatin1String("LINESTRING_2D") ||
           t == QLatin1String("POLYGON_2D") || t == QLatin1String("BOX_2D");
}

QString buildDuckDbGeometryWktProjectionExpr(const QString& columnName,
                                             const QString& columnTypeName) {
    QString quoted = columnName.trimmed();
    quoted.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    quoted = QLatin1Char('"') + quoted + QLatin1Char('"');
    if (isDuckDbSpatialGeometryType(columnTypeName))
        return QStringLiteral("ST_AsText(%1)").arg(quoted);
    return quoted;
}

bool isDuckDbNestedDisplayType(const QString& columnType) {
    const QString t = columnType.trimmed().toUpper();
    return t.startsWith(QLatin1String("STRUCT(")) ||
           t.startsWith(QLatin1String("LIST(")) ||
           t.startsWith(QLatin1String("MAP(")) ||
           t.startsWith(QLatin1String("UNION(")) ||
           t.contains(QStringLiteral("[]")) ||
           t == QLatin1String("UUID");
}

QString buildDuckDbBlobHexProjectionExpr(const QString& columnName,
                                         const QString& columnType) {
    QString quoted = columnName.trimmed();
    quoted.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    quoted = QLatin1Char('"') + quoted + QLatin1Char('"');
    const QString t = columnType.trimmed().toUpper();
    if (t == QLatin1String("BLOB") || t == QLatin1String("BYTEA") ||
        t == QLatin1String("BINARY") || t == QLatin1String("VARBINARY")) {
        return QStringLiteral("hex(%1)").arg(quoted);
    }
    return quoted;
}

QString buildDuckDbBulkCopyFromSql(const QString& tableName,
                                   const QString& filePath,
                                   const QString& format) {
    const QString tbl = tableName.trimmed();
    const QString fp = filePath.trimmed();
    if (tbl.isEmpty() || tbl.contains(QChar::Null) ||
        fp.isEmpty() || fp.contains(QChar::Null) ||
        fp.contains(QLatin1Char('\r')) || fp.contains(QLatin1Char('\n'))) {
        throw std::invalid_argument("Invalid table name or file path for DuckDB COPY.");
    }

    QString quotedTbl = tbl;
    quotedTbl.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    QString escapedPath = fp;
    escapedPath.replace(QLatin1Char('\''), QStringLiteral("''"));

    const QString fmt = format.trimmed().toLower();
    const QString lowerPath = fp.toLower();
    if (fmt == QLatin1String("parquet") ||
        (fmt == QLatin1String("auto") && lowerPath.endsWith(QLatin1String(".parquet")))) {
        return QStringLiteral("COPY \"%1\" FROM '%2' (FORMAT PARQUET);").arg(quotedTbl, escapedPath);
    }
    if (fmt == QLatin1String("csv") ||
        (fmt == QLatin1String("auto") && lowerPath.endsWith(QLatin1String(".csv")))) {
        return QStringLiteral("COPY \"%1\" FROM '%2' (FORMAT CSV, HEADER TRUE);").arg(quotedTbl, escapedPath);
    }
    return QStringLiteral("COPY \"%1\" FROM '%2' (AUTO_DETECT TRUE);").arg(quotedTbl, escapedPath);
}

QString formatDuckDbTimestamptzWithUtcOffset(const QString& rawTimestamp) {
    const QString s = rawTimestamp.trimmed();
    if (s.isEmpty())
        return {};
    static const QRegularExpression kNaiveTsRe(
        QStringLiteral("^\\d{4}-\\d{2}-\\d{2}[T ]\\d{2}:\\d{2}:\\d{2}(?:\\.\\d+)?$"));
    if (kNaiveTsRe.match(s).hasMatch())
        return s + QStringLiteral("+00:00");
    return s;
}

bool shouldCloseDuckDbHandleOnDisconnect(const QString& filePath) {
    const QString p = filePath.trimmed();
    if (p.isEmpty())
        return false;
    return p.compare(QLatin1String(":memory:"), Qt::CaseInsensitive) != 0;
}

QString buildDuckDbAllSchemasCatalogSql(bool includeInternal) {
    if (includeInternal) {
        return QStringLiteral(
            "SELECT schema_name FROM information_schema.schemata ORDER BY schema_name;");
    }
    return QStringLiteral(
        "SELECT schema_name FROM information_schema.schemata "
        "WHERE schema_name NOT IN ('information_schema', 'pg_catalog') "
        "ORDER BY schema_name;");
}

QString buildDuckDbGeometryWktAliasedProjectionExpr(const QString& columnName,
                                                  const QString& columnType) {
    QString col = columnName.trimmed();
    if (col.isEmpty() || col.contains(QChar::Null))
        return {};
    col.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    const QString quoted = QLatin1Char('"') + col + QLatin1Char('"');
    const QString t = columnType.trimmed().toUpper();
    if (t == QLatin1String("GEOMETRY") || t == QLatin1String("WKB_BLOB"))
        return QStringLiteral("ST_AsText(%1) AS %1").arg(quoted);
    return quoted;
}

QString buildDuckDbImportParquetSql(const QString& targetTable,
                                    const QString& parquetFilePath,
                                    bool createNewTable) {
    QString tbl = targetTable.trimmed();
    QString path = parquetFilePath.trimmed();
    if (tbl.isEmpty() || path.isEmpty() || tbl.contains(QChar::Null) || path.contains(QChar::Null))
        return {};
    tbl.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    path.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (createNewTable)
        return QStringLiteral("CREATE TABLE \"%1\" AS SELECT * FROM read_parquet('%2');").arg(tbl, path);
    return QStringLiteral("COPY \"%1\" FROM '%2' (FORMAT PARQUET);").arg(tbl, path);
}

bool shouldResetDuckDbConnectionAfterCancel(const QString& errorText) {
    const QString lower = errorText.trimmed().toLower();
    return lower.contains(QLatin1String("interrupted")) ||
           lower.contains(QLatin1String("transactioncontext error")) ||
           lower.contains(QLatin1String("cannot be re-used")) ||
           lower.contains(QLatin1String("aborted transaction"));
}

QString applyDuckDbDefaultDataViewLimit(const QString& selectSql, int defaultLimit) {
    QString trimmed = selectSql.trimmed();
    if (trimmed.isEmpty())
        return selectSql;
    const bool hasSemi = trimmed.endsWith(QLatin1Char(';'));
    if (hasSemi) {
        trimmed.chop(1);
        trimmed = trimmed.trimmed();
    }
    static const QRegularExpression hasLimitRe(
        QStringLiteral("\\bLIMIT\\s+\\d+(?:\\s+OFFSET\\s+\\d+|\\s*,\\s*\\d+)?\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    if (hasLimitRe.match(trimmed).hasMatch())
        return selectSql;
    const int capped = qBound(1, defaultLimit, 100000);
    return QStringLiteral("%1 LIMIT %2%3").arg(trimmed).arg(capped).arg(hasSemi ? QStringLiteral(";") : QString());
}

DuckDbVersionCapabilities detectDuckDbVersionCapabilities(const QString& versionString) {
    DuckDbVersionCapabilities caps;
    static const QRegularExpression re(QStringLiteral("v?(\\d+)\\.(\\d+)"));
    const auto m = re.match(versionString.trimmed());
    if (m.hasMatch()) {
        caps.majorVersion = m.captured(1).toInt();
        caps.minorVersion = m.captured(2).toInt();
    }
    caps.isV2OrNewer = (caps.majorVersion >= 2);
    caps.supportsVariantType = (caps.majorVersion > 1) || (caps.majorVersion == 1 && caps.minorVersion >= 4);
    caps.supportsDuckLake = (caps.majorVersion > 1) || (caps.majorVersion == 1 && caps.minorVersion >= 3);
    return caps;
}

bool isDuckDbVariantType(const QString& columnType) {
    const QString t = columnType.trimmed().toLower();
    return t == QLatin1String("variant") || t.contains(QLatin1String("variant[]"));
}

QString buildDuckDbTableCreationFallbackSql(const QString& schema, const QString& tableName) {
    QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || tbl.contains(QChar::Null))
        return {};
    tbl.replace(QLatin1Char('\''), QStringLiteral("''"));
    QString sc = schema.trimmed().isEmpty() ? QStringLiteral("main") : schema.trimmed();
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT sql FROM duckdb_tables() WHERE schema_name = '%1' AND table_name = '%2';")
        .arg(sc, tbl);
}

bool shouldIssueDuckDbInterrupt(bool cancelRequested, qint64 elapsedMs, qint64 timeoutMs) {
    if (cancelRequested)
        return true;
    return timeoutMs > 0 && elapsedMs >= timeoutMs;
}
}
