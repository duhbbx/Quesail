#include "quesail/clickhouse_database_export.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/sql.hpp"

#include <algorithm>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <stdexcept>
#include <QSet>
#include <QTemporaryFile>

namespace quesail {
namespace {
constexpr auto kind = DatabaseKind::ClickHouse;
constexpr qint64 exportBytes = 64 * 1024 * 1024;
const QString catalogSettings =
    " SETTINGS format_display_secrets_in_show_and_select=0, show_table_uuid_in_table_create_query_if_not_nil=0";

[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QString identifier(const QString& name) {
    if (name.isEmpty() || name.contains(QChar(0))) fail("ClickHouse 对象名称无效。");
    return quoteIdentifier(name, kind);
}

QString commentName(const QString& name) {
    auto escaped = identifier(name);
    return escaped.replace('\r', ' ').replace('\n', ' ');
}

QVector<QVector<QVariant>> query(Database& db, const QString& sql, const Cancellation& cancel,
                                const QVector<QVariant>& values = {}, int maxRows = 8000) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{maxRows, exportBytes, 1024 * 1024};
    const auto result = values.isEmpty() ? db.execute(sql, limits, cancel) : db.executeBound(sql, values, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("ClickHouse 结构超过完整导出上限。");
    return result.rows;
}

QVector<QVector<QVariant>> inventory(Database& db, const QString& database, const Cancellation& cancel) {
    return query(db, "SELECT name,engine,toString(uuid),create_table_query FROM system.tables "
                     "WHERE database={ndg_b1:String} AND NOT is_temporary "
                     "AND NOT startsWith(name,'.inner.') AND NOT startsWith(name,'.inner_id.') "
                     "ORDER BY name" + catalogSettings, cancel, {database});
}

bool localTable(const QString& engine) {
    static const QSet<QString> engines{"MergeTree", "ReplacingMergeTree", "SummingMergeTree",
        "AggregatingMergeTree", "CollapsingMergeTree", "VersionedCollapsingMergeTree", "GraphiteMergeTree",
        "Memory", "Log", "TinyLog", "StripeLog", "Null", "Set", "Join"};
    return engines.contains(engine);
}

struct Definition {
    QString name;
    QString engine;
    QString ddl;
    QSet<int> requiresBefore;
    bool view() const { return engine == "View" || engine == "MaterializedView"; }
};

// EXPLAIN AST parses the stored DDL and lists table identifiers without running the view query.
QString astName(QString name) {
    return name.replace("\\", "\\\\").replace("'", "\\'").replace("\r", "\\r").replace("\n", "\\n")
        .replace("\t", "\\t").replace(QChar(0), "\\0");
}

QSet<int> viewDependencies(Database& db, const QString& ddl, const QHash<QString, int>& names,
                           const Cancellation& cancel) {
    static const QRegularExpression reference("^TableIdentifier (.+?)(?: \\(alias .*\\))?$");
    QSet<int> dependencies;
    for (const auto& row : query(db, "EXPLAIN AST " + ddl, cancel, {}, 24000)) {
        const auto ref = reference.match(row.value(0).toString().trimmed());
        if (!ref.hasMatch()) continue;
        const auto source = names.constFind(ref.captured(1));
        if (source != names.constEnd()) dependencies.insert(source.value());
    }
    return dependencies;
}

// Recreating a refresh schedule must not immediately populate the destination.
QString schemaOnlyMaterializedView(const QString& ddl) {
    const auto bytes = ddl.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), bytes.size()), sql::Dialect::ClickHouse);
    int depth = 0, securityStart = -1;
    bool refresh = false, empty = false;
    for (int i = 0; i + 1 < int(lexed.tokens.size()); ++i) {
        const auto& token = lexed.tokens[i];
        const auto value = bytes.mid(token.begin, token.end - token.begin);
        if (value == "(") ++depth;
        if (value == ")") --depth;
        if (depth || token.kind != sql::TokenKind::Word) continue;
        const auto upper = value.toUpper();
        const auto& next = lexed.tokens[i + 1];
        const auto following = bytes.mid(next.begin, next.end - next.begin).toUpper();
        if (upper == "REFRESH" && (following == "EVERY" || following == "AFTER" || following == "DEPENDS"))
            refresh = true;
        if (upper == "EMPTY" && (following == "AS" || following == "DEFINER" || following == "SQL")) empty = true;
        if (securityStart < 0 && ((upper == "DEFINER" && following == "=") ||
                                 (upper == "SQL" && following == "SECURITY")))
            securityStart = static_cast<int>(token.begin);
        if (upper == "POPULATE" && following == "AS")
            return QString::fromUtf8(bytes.left(token.begin) + bytes.mid(next.begin));
        if (upper == "AS" && (following == "SELECT" || following == "WITH")) {
            if (!refresh || empty) return ddl;
            const auto insertion = securityStart < 0 ? static_cast<int>(token.begin) : securityStart;
            return QString::fromUtf8(bytes.left(insertion) + "EMPTY " + bytes.mid(insertion));
        }
    }
    if (refresh) fail("无法确认刷新型物化视图的定义和初始刷新方式。");
    return ddl;
}

QVector<int> restoreOrder(const QVector<Definition>& objects) {
    QVector<int> emitted;
    QSet<int> ready;
    for (int i = 0; i < objects.size(); ++i)
        if (!objects[i].view()) {
            emitted << i;
            ready.insert(i);
        }
    while (emitted.size() < objects.size()) {
        const auto previous = emitted.size();
        for (int i = 0; i < objects.size(); ++i) {
            if (ready.contains(i)) continue;
            if (!std::all_of(objects[i].requiresBefore.cbegin(), objects[i].requiresBefore.cend(),
                             [&](int dependency) { return ready.contains(dependency); })) continue;
            emitted << i;
            ready.insert(i);
        }
        if (emitted.size() == previous) fail("目录中存在无法按依赖顺序导出的 ClickHouse 视图。");
    }
    return emitted;
}

void writeDatabase(Database& db, const QString& database, QTemporaryFile& output, const TaskContext& task) {
    const auto engine = query(db, "SELECT engine FROM system.databases WHERE name={ndg_b1:String}",
                              task.cancel, {database}, 2).value(0).value(0).toString();
    if (engine != "Atomic" && engine != "Ordinary")
        fail("仅可导出可访问的 Atomic 或 Ordinary 本地数据库结构。");
    const auto databaseName = identifier(database);
    const auto ddl = query(db, "SHOW CREATE DATABASE " + databaseName + catalogSettings,
                            task.cancel, {}, 2).value(0).value(0).toString().trimmed();
    if (ddl.isEmpty()) fail("ClickHouse 未返回数据库定义。");
    const auto catalog = inventory(db, database, task.cancel);
    QVector<Definition> objects;
    QHash<QString, int> views;
    QStringList omissions;
    for (const auto& row : catalog) {
        Definition object{row.value(0).toString(), row.value(1).toString(), row.value(3).toString().trimmed(), {}};
        if ((!object.view() && !localTable(object.engine)) || object.ddl.contains("'[HIDDEN]'")) {
            omissions << commentName(object.name) + " (" + object.engine + ")";
            continue;
        }
        if (object.ddl.isEmpty()) fail(quesail::trText(QStringLiteral("未能读取对象 %1 的定义。")).arg(commentName(object.name)));
        if (object.ddl.endsWith(';')) object.ddl.chop(1);
        if (object.view()) {
            views.insert(astName(object.name), objects.size());
            views.insert(astName(database + '.' + object.name), objects.size());
        }
        objects << std::move(object);
    }
    for (int i = 0; i < objects.size(); ++i) {
        auto& object = objects[i];
        if (!object.view()) continue;
        object.requiresBefore = viewDependencies(db, object.ddl, views, task.cancel);
        object.requiresBefore.remove(i);
        if (object.engine == "MaterializedView") object.ddl = schemaOnlyMaterializedView(object.ddl);
    }
    const auto order = restoreOrder(objects);
    if (catalog != inventory(db, database, task.cancel)) fail("导出期间 ClickHouse 目录发生变化，请重试。");

    qint64 bytesWritten = 0;
    const auto write = [&](const QString& text) {
        if (task.cancel->load()) fail("操作已停止。");
        const auto bytes = text.toUtf8();
        if (bytesWritten + bytes.size() > exportBytes) fail("ClickHouse 结构 SQL 超过 64 MiB。");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
        bytesWritten += bytes.size();
    };
    write("-- Quesail ClickHouse 数据库结构导出\n-- 请在独立目标服务器执行。"
          "跨库依赖、自定义函数、权限与数据需分别迁移。\n"
          "-- 刷新型物化视图延后首次刷新，保留调度配置。\n");
    for (const auto& omission : omissions)
        write(quesail::trText(QStringLiteral("-- 需单独迁移 %1\n")).arg(omission));
    write("\n" + ddl + (ddl.endsWith(';') ? "\n" : ";\n") + "USE " + databaseName + ";\n\n");
    for (int i = 0; i < order.size(); ++i) {
        const auto& object = objects[order[i]];
        if (task.report) task.report({i, order.size(), TaskUnit::Items, quesail::trText(QStringLiteral("正在导出 %1")).arg(object.name)});
        write(object.ddl + ";\n\n");
    }
}
}

QString exportClickHouseDatabaseSql(const ConnectionProfile& profile, const CatalogNode& node,
                                    const QString& destination, const TaskContext& task) {
    try {
        if (profile.driver != kind || node.kind != "database" || node.database.isEmpty() ||
            profile.http.enabled || isSystemCatalogNode(kind, node))
            fail("请选择 ClickHouse 用户数据库。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.quesail-clickhouse-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        if (!staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) fail(staging.errorString());
        auto target = scopeDatabase(profile, node);
        target.advanced.initialSql.clear();
        // Only fixed metadata reads and server-side syntax inspection use this dedicated connection.
        target.readOnly = false;
        writeDatabase(*connectDatabase(target), node.database, staging, task);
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

QString buildClickHouseKillQuerySql(const QString& queryId, bool sync) {
    const QString qid = queryId.trimmed();
    if (qid.isEmpty() || qid.contains(QChar::Null) ||
        qid.contains(QLatin1Char('\r')) || qid.contains(QLatin1Char('\n'))) {
        throw std::invalid_argument("ClickHouse query_id must be a single non-empty line.");
    }
    QString escaped = qid;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("KILL QUERY WHERE query_id = '%1' %2")
        .arg(escaped, sync ? QStringLiteral("SYNC") : QStringLiteral("ASYNC"));
}

QString buildClickHouseScopedTablesSql(const QString& databaseName) {
    const QString db = databaseName.trimmed();
    if (db.isEmpty() || db.contains(QChar::Null) ||
        db.contains(QLatin1Char('\r')) || db.contains(QLatin1Char('\n'))) {
        throw std::invalid_argument("ClickHouse database name must be non-empty.");
    }
    QString escaped = db;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT name, engine, total_rows, total_bytes "
               "FROM system.tables "
               "WHERE database = '%1' "
               "ORDER BY name")
        .arg(escaped);
}

bool isClickHouseGeoTypeName(const QString& typeName) {
    QString t = typeName.trimmed().toLower();
    if (t.startsWith(QLatin1String("nullable(")) && t.endsWith(QLatin1Char(')')))
        t = t.mid(9, t.size() - 10).trimmed();
    return t == QLatin1String("point") || t == QLatin1String("ring") ||
           t == QLatin1String("polygon") || t == QLatin1String("multipolygon");
}

QString formatClickHousePointValueAsWkt(const QString& rawTupleValue) {
    const QString raw = rawTupleValue.trimmed();
    static const QRegularExpression kPointRe(
        QStringLiteral("^\\(\\s*([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][+-]?\\d+)?)\\s*,\\s*"
                       "([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][+-]?\\d+)?)\\s*\\)$"));
    const QRegularExpressionMatch m = kPointRe.match(raw);
    if (!m.hasMatch())
        return raw;
    return QStringLiteral("POINT(%1 %2)").arg(m.captured(1), m.captured(2));
}

QString mapCsvInferredTypeToClickHouse(const QString& inferredKind, bool nullable) {
    const QString k = inferredKind.trimmed().toLower();
    QString base = QStringLiteral("String");
    if (k == QLatin1String("int") || k == QLatin1String("integer") ||
        k == QLatin1String("bigint") || k == QLatin1String("int64")) {
        base = QStringLiteral("Int64");
    } else if (k == QLatin1String("float") || k == QLatin1String("double") ||
               k == QLatin1String("decimal") || k == QLatin1String("number") ||
               k == QLatin1String("float64")) {
        base = QStringLiteral("Float64");
    } else if (k == QLatin1String("bool") || k == QLatin1String("boolean")) {
        base = QStringLiteral("Bool");
    } else if (k == QLatin1String("date")) {
        base = QStringLiteral("Date32");
    } else if (k == QLatin1String("datetime") || k == QLatin1String("timestamp")) {
        base = QStringLiteral("DateTime64(3)");
    }
    return nullable ? QStringLiteral("Nullable(%1)").arg(base) : base;
}

QString unwrapClickHouseWrapperType(const QString& rawType) {
    QString t = rawType.trimmed();
    while (true) {
        const QString lower = t.toLower();
        if (lower.startsWith(QLatin1String("lowcardinality(")) && t.endsWith(QLatin1Char(')'))) {
            t = t.mid(15, t.size() - 16).trimmed();
        } else if (lower.startsWith(QLatin1String("nullable(")) && t.endsWith(QLatin1Char(')'))) {
            t = t.mid(9, t.size() - 10).trimmed();
        } else {
            break;
        }
    }
    return t;
}

QString buildClickHouseUseDatabaseSql(const QString& databaseName) {
    const QString db = databaseName.trimmed();
    if (db.isEmpty() || db.contains(QChar::Null) ||
        db.contains(QLatin1Char('\r')) || db.contains(QLatin1Char('\n'))) {
        throw std::invalid_argument("ClickHouse database name must be non-empty.");
    }
    QString escaped = db;
    escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QStringLiteral("USE `%1`;").arg(escaped);
}

ClickHouseMtlsValidation validateClickHouseClientCertAuth(const QString& clientCertPath,
                                                          const QString& clientKeyPath,
                                                          const QString& caCertPath) {
    ClickHouseMtlsValidation out;
    const QString cert = clientCertPath.trimmed();
    const QString key = clientKeyPath.trimmed();
    const QString ca = caCertPath.trimmed();

    auto hasUnsafeChars = [](const QString& p) {
        return p.contains(QChar::Null) || p.contains(QLatin1Char('\r')) ||
               p.contains(QLatin1Char('\n')) || p.contains(QStringLiteral(".."));
    };

    if (hasUnsafeChars(cert) || hasUnsafeChars(key) || hasUnsafeChars(ca)) {
        out.error = QStringLiteral("证书文件路径包含非法字符或路径穿越。");
        return out;
    }
    if (cert.isEmpty() != key.isEmpty()) {
        out.error = QStringLiteral("启用 ClickHouse 双向 TLS 认证时必须同时提供客户端证书与私钥文件。");
        return out;
    }
    out.valid = true;
    out.mutualTlsEnabled = (!cert.isEmpty() && !key.isEmpty());
    return out;
}

QString appendClickHouseTableSettingsClause(const QString& createTableSql,
                                            const QVector<QPair<QString, QString>>& settings) {
    QString base = createTableSql.trimmed();
    if (base.isEmpty() || settings.isEmpty())
        return base;
    bool hadSemi = false;
    while (base.endsWith(QLatin1Char(';'))) {
        base.chop(1);
        hadSemi = true;
    }
    base = base.trimmed();

    QStringList kvParts;
    for (const auto& pair : settings) {
        const QString k = pair.first.trimmed();
        const QString v = pair.second.trimmed();
        if (k.isEmpty() || v.isEmpty())
            continue;
        kvParts.append(QStringLiteral("%1 = %2").arg(k, v));
    }
    if (kvParts.isEmpty())
        return createTableSql;

    QString out = base;
    if (!out.contains(QRegularExpression(QStringLiteral("\\bSETTINGS\\b"), QRegularExpression::CaseInsensitiveOption))) {
        out += QStringLiteral(" SETTINGS ") + kvParts.join(QStringLiteral(", "));
    } else {
        out += QStringLiteral(", ") + kvParts.join(QStringLiteral(", "));
    }
    if (hadSemi)
        out += QLatin1Char(';');
    return out;
}

bool isClickHouseAggregateFunctionType(const QString& typeName) {
    const QString t = typeName.trimmed().toLower();
    return t.startsWith(QLatin1String("aggregatefunction(")) ||
           t.startsWith(QLatin1String("simpleaggregatefunction("));
}

QString wrapClickHouseLowCardinalityType(const QString& innerType, bool nullable) {
    const QString base = unwrapClickHouseNullableType(innerType);
    if (base.isEmpty())
        return {};
    if (nullable)
        return QStringLiteral("LowCardinality(Nullable(%1))").arg(base);
    return QStringLiteral("LowCardinality(%1)").arg(base);
}

bool clickHouseLowCardinalityNeedsSuspiciousSetting(const QString& innerType) {
    const QString t = unwrapClickHouseNullableType(innerType).toLower();
    return t.startsWith(QLatin1String("int")) ||
           t.startsWith(QLatin1String("uint")) ||
           t.startsWith(QLatin1String("float")) ||
           t.startsWith(QLatin1String("decimal")) ||
           t.startsWith(QLatin1String("date")) ||
           t.startsWith(QLatin1String("datetime"));
}

QString formatClickHouseMapValueDisplay(const QVector<QPair<QString, QString>>& entries) {
    if (entries.isEmpty())
        return QStringLiteral("{}");
    QStringList parts;
    parts.reserve(entries.size());
    for (const auto& entry : entries) {
        QString k = entry.first;
        QString v = entry.second;
        k.replace(QLatin1Char('\''), QStringLiteral("\\'"));
        v.replace(QLatin1Char('\''), QStringLiteral("\\'"));
        parts << QStringLiteral("'%1': '%2'").arg(k, v);
    }
    return QLatin1Char('{') + parts.join(QStringLiteral(", ")) + QLatin1Char('}');
}

bool isClickHouseArrayColumnType(const QString& typeName) {
    return unwrapClickHouseNullableType(typeName).startsWith(QLatin1String("Array("), Qt::CaseInsensitive);
}

QString extractClickHouseArrayElementType(const QString& typeName) {
    QString unwrapped = unwrapClickHouseNullableType(typeName).trimmed();
    if (!unwrapped.startsWith(QLatin1String("Array("), Qt::CaseInsensitive) || !unwrapped.endsWith(QLatin1Char(')')))
        return {};
    return unwrapped.mid(6, unwrapped.size() - 7).trimmed();
}

QString unwrapClickHouseNullableType(const QString& typeName) {
    QString current = typeName.trimmed();
    for (int depth = 0; depth < 8; ++depth) {
        if (current.startsWith(QLatin1String("LowCardinality("), Qt::CaseInsensitive) &&
            current.endsWith(QLatin1Char(')'))) {
            current = current.mid(15, current.size() - 16).trimmed();
            continue;
        }
        if (current.startsWith(QLatin1String("Nullable("), Qt::CaseInsensitive) &&
            current.endsWith(QLatin1Char(')'))) {
            current = current.mid(9, current.size() - 10).trimmed();
            continue;
        }
        break;
    }
    return current;
}

bool clickHouseColumnSupportsValueFilterOperators(const QString& typeName) {
    const QString base = unwrapClickHouseNullableType(typeName).toLower();
    if (base.isEmpty())
        return false;
    if (isClickHouseAggregateFunctionType(base))
        return false;
    return true;
}

bool isClickHouseJsonColumnType(const QString& typeName) {
    const QString t = unwrapClickHouseNullableType(typeName).trimmed().toLower();
    return t == QLatin1String("json") || t.startsWith(QLatin1String("json(")) ||
           t == QLatin1String("object('json')");
}

QString formatClickHouseNumericArrayLiteral(const QStringList& numericValues) {
    QStringList elems;
    static const QRegularExpression numRe(QStringLiteral("^[+-]?(?:\\d+(?:\\.\\d+)?|\\.\\d+)$"));
    for (const QString& raw : numericValues) {
        const QString v = raw.trimmed();
        if (v.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0) {
            elems.append(QStringLiteral("NULL"));
        } else if (numRe.match(v).hasMatch()) {
            elems.append(v);
        } else {
            QString esc = v;
            esc.replace(QLatin1Char('\''), QStringLiteral("\\'"));
            elems.append(QLatin1Char('\'') + esc + QLatin1Char('\''));
        }
    }
    return QLatin1Char('[') + elems.join(QStringLiteral(", ")) + QLatin1Char(']');
}

QString stripClickHouseIpLeadingSlash(const QString& rawIpText) {
    QString s = rawIpText.trimmed();
    if (s.startsWith(QLatin1Char('/')))
        s.remove(0, 1);
    return s;
}

QString formatClickHouseNestedStringArrayDisplay(const QVector<QStringList>& groups) {
    QStringList outer;
    outer.reserve(groups.size());
    for (const QStringList& group : groups) {
        QStringList inner;
        inner.reserve(group.size());
        for (const QString& elem : group) {
            QString esc = elem;
            esc.replace(QLatin1Char('\''), QStringLiteral("\\'"));
            inner.append(QLatin1Char('\'') + esc + QLatin1Char('\''));
        }
        outer.append(QLatin1Char('[') + inner.join(QStringLiteral(", ")) + QLatin1Char(']'));
    }
    return QLatin1Char('[') + outer.join(QStringLiteral(", ")) + QLatin1Char(']');
}

bool clickHouseLowCardinalitySupportsFilterMenu(const QString& typeName) {
    return clickHouseColumnSupportsValueFilterOperators(typeName);
}

QString formatClickHouseDateTimeNormalized(const QString& rawValue, const QString& columnType) {
    Q_UNUSED(columnType);
    QString s = rawValue.trimmed();
    if (s.isEmpty() || s.compare(QStringLiteral("\\N"), Qt::CaseSensitive) == 0)
        return {};
    if (s.size() >= 19 && s.at(10) == QLatin1Char('T'))
        s[10] = QLatin1Char(' ');
    if (s.endsWith(QLatin1Char('Z'), Qt::CaseInsensitive) && s.size() > 11)
        s.chop(1);
    const int dotIdx = s.indexOf(QLatin1Char('.'));
    if (dotIdx == 19)
        s = s.left(19);
    return s;
}

QString formatClickHouseUnsignedIntNormalized(const QVariant& value, const QString& columnType) {
    Q_UNUSED(columnType);
    if (!value.isValid() || value.isNull())
        return {};
    if (value.userType() == QMetaType::ULongLong || value.userType() == QMetaType::UInt)
        return QString::number(value.toULongLong());
    if (value.userType() == QMetaType::LongLong || value.userType() == QMetaType::Int)
        return QString::number(value.toLongLong());
    if (value.userType() == QMetaType::Double)
        return QString::number(value.toDouble(), 'f', 0);
    return value.toString().trimmed();
}

QString formatClickHouseComplexValueForDisplay(const QVariant& value, const QString& columnType) {
    Q_UNUSED(columnType);
    if (!value.isValid() || value.isNull())
        return {};
    if (value.userType() == QMetaType::QVariantMap || value.userType() == QMetaType::QJsonObject) {
        const QJsonDocument doc(value.toJsonObject());
        if (!doc.isNull())
            return QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
    }
    if (value.userType() == QMetaType::QVariantList || value.userType() == QMetaType::QJsonArray) {
        const QJsonDocument doc(value.toJsonArray());
        if (!doc.isNull())
            return QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
    }
    const QString text = value.toString().trimmed();
    if (text.startsWith(QLatin1String("[Ljava.lang.Object;@")))
        return QStringLiteral("[Array]");
    return text;
}

QString formatClickHouseSpecialColumnPlaceholder(const QString& columnType, const QVariant& rawValue) {
    const QString t = columnType.trimmed();
    const QString lower = t.toLower();
    if (lower.startsWith(QLatin1String("aggregatefunction(")) ||
        lower.startsWith(QLatin1String("simpleaggregatefunction(")) ||
        lower.startsWith(QLatin1String("nested("))) {
        if (rawValue.userType() == QMetaType::QByteArray) {
            const QByteArray bytes = rawValue.toByteArray();
            return bytes.isEmpty() ? QStringLiteral("<empty %1>").arg(t)
                                   : QStringLiteral("<%1: %2 bytes>").arg(t).arg(bytes.size());
        }
        const QString s = rawValue.toString().trimmed();
        return s.isEmpty() ? QStringLiteral("<%1>").arg(t) : s;
    }
    return rawValue.toString();
}

QString formatClickHouseDateTime64Exact(const QString& rawValue, int scale) {
    QString s = rawValue.trimmed();
    if (s.isEmpty())
        return {};
    if (s.size() >= 19 && s.at(10) == QLatin1Char('T'))
        s[10] = QLatin1Char(' ');
    if (s.endsWith(QLatin1Char('Z'), Qt::CaseInsensitive) && s.size() > 11)
        s.chop(1);
    const int cappedScale = qBound(0, scale, 9);
    const int dotIdx = s.indexOf(QLatin1Char('.'));
    if (dotIdx < 0)
        return (cappedScale > 0) ? (s + QLatin1Char('.') + QString(cappedScale, QLatin1Char('0'))) : s;
    QString frac = s.mid(dotIdx + 1);
    if (cappedScale == 0)
        return s.left(dotIdx);
    if (frac.size() > cappedScale)
        frac = frac.left(cappedScale);
    else if (frac.size() < cappedScale)
        frac += QString(cappedScale - frac.size(), QLatin1Char('0'));
    return s.left(dotIdx + 1) + frac;
}

bool isClickHouseBFloat16Type(const QString& columnType) {
    const QString u = unwrapClickHouseNullableType(columnType).trimmed().toLower();
    return u == QLatin1String("bfloat16") ||
           u.contains(QLatin1String("(bfloat16)")) ||
           u.startsWith(QLatin1String("array(bfloat16"));
}

QString buildClickHouseDeleteWhereDateTimeExpr(const QString& columnName, const QString& isoDateTime) {
    QString col = columnName.trimmed();
    QString dt = formatClickHouseDateTimeNormalized(isoDateTime, {});
    if (col.isEmpty() || dt.isEmpty() || col.contains(QChar::Null) || dt.contains(QChar::Null))
        return {};
    col.replace(QLatin1Char('`'), QStringLiteral("``"));
    dt.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("`%1` = parseDateTimeBestEffort('%2')").arg(col, dt);
}

ClickHouseNormalizedConnection normalizeClickHouseConnectionConfig(const QString& host,
                                                                 int port,
                                                                 bool isCloudOrTls,
                                                                 bool viaSshTunnel) {
    ClickHouseNormalizedConnection cfg;
    QString h = host.trimmed();
    if (h.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        cfg.useTls = true;
        h = h.mid(8);
    } else if (h.startsWith(QLatin1String("http://"), Qt::CaseInsensitive)) {
        h = h.mid(7);
    }
    const int slashIdx = h.indexOf(QLatin1Char('/'));
    if (slashIdx >= 0)
        h = h.left(slashIdx);
    cfg.host = h;
    if (port >= 1 && port <= 65535)
        cfg.port = port;
    else
        cfg.port = (isCloudOrTls || cfg.useTls) ? 8443 : 8123;
    cfg.useTls = cfg.useTls || isCloudOrTls || cfg.port == 8443 || cfg.port == 9440;
    cfg.disableLz4Compression = viaSshTunnel || cfg.port == 8123 || cfg.port == 8443;
    if (cfg.host.isEmpty())
        cfg.warning = QStringLiteral("ClickHouse 主机地址不能为空。");
    return cfg;
}

QString parseClickHouseServerVersionLoose(const QString& rawVersion) {
    const QString trimmed = rawVersion.trimmed();
    static const QRegularExpression verRe(QStringLiteral("(\\d+\\.\\d+(?:\\.\\d+)?(?:\\.\\d+)?)"));
    const auto m = verRe.match(trimmed);
    return m.hasMatch() ? m.captured(1) : trimmed;
}

QString buildClickHouseSafeTablesCatalogSql(const QString& database) {
    QString db = database.trimmed();
    db.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (db.isEmpty()) {
        return QStringLiteral(
            "SELECT database, name, engine "
            "FROM system.tables "
            "WHERE is_temporary = 0 "
            "ORDER BY database, name;");
    }
    return QStringLiteral(
        "SELECT database, name, engine "
        "FROM system.tables "
        "WHERE database = '%1' AND is_temporary = 0 "
        "ORDER BY name;")
        .arg(db);
}
}
