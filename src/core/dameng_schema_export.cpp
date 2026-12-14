#include "quesail/dameng_schema_export.hpp"
#include "quesail/query_context.hpp"
#include "quesail/sql.hpp"

#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryFile>

namespace quesail {
namespace {
constexpr auto driver = DatabaseKind::Dameng;
constexpr auto dialect = sql::Dialect::Oracle;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult read(Database& db, const QString& statement, const QVector<QVariant>& args,
                 const Cancellation& cancel) {
    if (cancel->load()) fail("操作已停止");
    const QueryLimits limits{1, 4 * 1024 * 1024, 1024 * 1024};
    const auto result = args.isEmpty() ? db.execute(statement, limits, cancel)
                                       : db.executeBound(statement, args, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("达梦定义超过当前导出上限。");
    return result;
}

QVariant scalar(const QueryResult& result) {
    if (result.rows.size() != 1 || result.rows.front().size() != 1)
        fail("达梦 DBMS_METADATA 返回了意外结果。");
    return result.rows.front().front();
}

QByteArray scriptEntry(const QString& definition) {
    const auto bytes = definition.trimmed().toUtf8();
    const std::string_view source(bytes.constData(), bytes.size());
    const auto tokens = sql::lex(source, dialect);
    if (source.empty() || tokens.tokens.empty() || !tokens.diagnostics.empty() || bytes.startsWith('<'))
        fail("达梦 DBMS_METADATA 返回了无法导出的定义。");
    // FETCH_CLOB returns one metadata item. Disql needs a separate slash
    // line for procedural source. Preserve existing separators when present.
    if (bytes.endsWith("\n/")) return bytes + "\n\n";
    if (sql::isCompoundDefinition(source, dialect))
        return bytes + (bytes.endsWith(';') ? "\n/\n\n" : ";\n/\n\n");
    return bytes + (bytes.endsWith(';') ? "\n\n" : ";\n\n");
}
}

void writeDamengSchemaSql(Database& db, const QString& schema, QIODevice& output, const TaskContext& task) {
    if (schema.isEmpty() || schema.contains(QChar::Null) || schema.contains('\n') || schema.contains('\r'))
        fail("请选择有效的达梦 Schema。");
    ConnectionProfile connection;
    connection.driver = driver;
    applyQuerySchema(db, connection, schema, task.cancel);
    const auto value = scalar(read(db, "SELECT SYS.DBMS_METADATA.\"OPEN\"('SCHEMA_EXPORT') FROM SYS.SYSDUAL",
                                  {}, task.cancel));
    bool isHandle = false;
    const auto handle = value.toInt(&isHandle);
    if (!isHandle || handle < 0) fail("达梦 DBMS_METADATA 未返回有效句柄。");
    const auto close = [&](const Cancellation& cancel) {
        read(db, "CALL SYS.DBMS_METADATA.\"CLOSE\"(?)", {handle}, cancel);
    };
    bool opened = true;
    const auto cleanup = qScopeGuard([&] {
        if (opened) {
            try { close(cancellation()); }
            catch (const std::exception&) {} // Disconnect also releases session handles.
        }
    });
    read(db, "CALL SYS.DBMS_METADATA.SET_FILTER(?, 'SCHEMA', ?)", {handle,schema}, task.cancel);
    read(db, "SELECT SYS.DBMS_METADATA.ADD_TRANSFORM(?, 'DDL') FROM SYS.SYSDUAL", {handle}, task.cancel);
    read(db, "CALL SYS.DBMS_METADATA.SET_COUNT(?, 1)", {handle}, task.cancel);
    const auto write = [&](const QByteArray& bytes) {
        if (task.cancel->load()) fail("操作已停止");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
    };
    write("-- Quesail DM8 schema export\n-- Prepare referenced schemas and storage before restoring.\n\n");
    constexpr qint64 maxItems = 10000;
    constexpr qint64 maxBytes = 256 * 1024 * 1024;
    qint64 total = 0;
    qint64 bytesWritten = 0;
    for (;;) {
        const auto item = scalar(read(db, "SELECT SYS.DBMS_METADATA.FETCH_CLOB(?) FROM SYS.SYSDUAL", {handle}, task.cancel));
        if (!item.isValid() || item.isNull()) break;
        const auto bytes = scriptEntry(item.toString());
        bytesWritten += bytes.size();
        if (++total > maxItems || bytesWritten > maxBytes) fail("达梦 Schema 超过当前导出上限。");
        write(bytes);
        if (task.report) task.report({total,0,TaskUnit::Items,"正在导出达梦 Schema"});
    }
    close(task.cancel);
    opened = false;
    if (task.report) task.report({total,total,TaskUnit::Items,"达梦 Schema 已导出"});
}

QString exportDamengSchemaSql(const ConnectionProfile& profile, const CatalogNode& scope,
                              const QString& destination, const TaskContext& task) {
    try {
        if (profile.driver != driver || scope.kind != "schema" || scope.schema.isEmpty() ||
            isSystemCatalogNode(driver, scope) || profile.http.enabled)
            fail("请选择可通过原生目录读取的达梦用户 Schema。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.quesail-schema-XXXXXX");
        if (!staging.open() || !staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            fail(staging.errorString());
        auto connection = profile;
        connection.advanced.initialSql.clear();
        const auto db = connectDatabase(connection);
        writeDamengSchemaSql(*db, scope.schema, staging, task);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

DamengCliUserIdResult formatDamengDexpUserIdArg(const DamengCliUserIdSpec& spec) {
    DamengCliUserIdResult res;
    const QString user = spec.username.trimmed();
    const QString host = spec.host.trimmed();
    if (user.isEmpty() || user.contains(QLatin1Char('/')) || user.contains(QLatin1Char('@')) ||
        user.contains(QLatin1Char('\n')) || user.contains(QLatin1Char('\r')) || user.contains(QChar(0))) {
        res.error = QStringLiteral("达梦 dexp 用户名无效。");
        return res;
    }
    if (host.isEmpty() || host.contains(QLatin1Char('@')) || host.contains(QLatin1Char('/')) ||
        host.contains(QLatin1Char('\n')) || host.contains(QLatin1Char('\r')) || host.contains(QChar(0))) {
        res.error = QStringLiteral("达梦 dexp 主机地址无效。");
        return res;
    }
    if (spec.port < 1 || spec.port > 65535) {
        res.error = QStringLiteral("达梦 dexp 端口号无效。");
        return res;
    }
    if (spec.password.contains(QLatin1Char('\n')) || spec.password.contains(QLatin1Char('\r')) ||
        spec.password.contains(QChar(0))) {
        res.error = QStringLiteral("密码包含不允许的控制字符。");
        return res;
    }

    auto needsQuote = [](const QString& s) {
        for (const QChar ch : s) {
            if (ch == QLatin1Char('@') || ch == QLatin1Char('/') || ch == QLatin1Char(':') ||
                ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch.isSpace()) {
                return true;
            }
        }
        return false;
    };

    QString pwdArg = spec.password;
    if (needsQuote(pwdArg)) {
        pwdArg.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        pwdArg = QStringLiteral("\"\"\"%1\"\"\"").arg(pwdArg);
    }

    res.valid = true;
    res.cliArgument = QStringLiteral("USERID=%1/%2@%3:%4").arg(user, pwdArg, host).arg(spec.port);
    res.redactedPreview = QStringLiteral("USERID=%1/******@%2:%3").arg(user, host).arg(spec.port);
    return res;
}
}
