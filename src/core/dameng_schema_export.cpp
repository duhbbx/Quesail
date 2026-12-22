#include "quesail/dameng_schema_export.hpp"
#include "quesail/dump_config.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_context.hpp"
#include "quesail/result_export.hpp"
#include "quesail/sql.hpp"
#include "quesail/table_design.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryFile>
#include <algorithm>
#include <set>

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

struct LexToken {
    sql::TokenKind kind;
    QString text;
    QString upper;
};

QVector<LexToken> lexNonComment(const QByteArray& bytes) {
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    const auto lexed = sql::lex(source, dialect);
    QVector<LexToken> out;
    out.reserve(int(lexed.tokens.size()));
    for (const auto& t : lexed.tokens) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        const QString text = QString::fromUtf8(bytes.constData() + t.begin, qsizetype(t.end - t.begin));
        out.push_back({t.kind, text, text.toUpper()});
    }
    return out;
}

QString unquoteIdent(const QString& raw) {
    if (raw.size() >= 2 && raw.startsWith(QLatin1Char('"')) && raw.endsWith(QLatin1Char('"'))) {
        QString inner = raw.mid(1, raw.size() - 2);
        inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
        return inner;
    }
    return raw;
}

bool isDeferredPostDataDdl(const QByteArray& sqlBytes) {
    const auto toks = lexNonComment(sqlBytes);
    if (toks.size() < 2)
        return false;
    if (toks[0].upper == QLatin1String("CREATE")) {
        int idx = 1;
        if (idx + 1 < toks.size() && toks[idx].upper == QLatin1String("OR") &&
            toks[idx + 1].upper == QLatin1String("REPLACE")) {
            idx += 2;
        }
        if (idx < toks.size() && toks[idx].upper == QLatin1String("TRIGGER"))
            return true;
    }
    if (toks[0].upper == QLatin1String("ALTER") && toks[1].upper == QLatin1String("TABLE")) {
        bool sawAdd = false;
        int depth = 0;
        for (int i = 2; i < toks.size(); ++i) {
            if (toks[i].kind == sql::TokenKind::Symbol && toks[i].text == QLatin1String("(")) {
                ++depth;
                continue;
            }
            if (toks[i].kind == sql::TokenKind::Symbol && toks[i].text == QLatin1String(")")) {
                if (depth > 0) --depth;
                continue;
            }
            if (depth != 0)
                continue;
            if (toks[i].upper == QLatin1String("ADD")) {
                sawAdd = true;
            } else if (sawAdd && i + 1 < toks.size() &&
                       toks[i].upper == QLatin1String("FOREIGN") &&
                       toks[i + 1].upper == QLatin1String("KEY")) {
                return true;
            }
        }
    }
    return false;
}

QString detectIdentityTableFromDdl(const QByteArray& sqlBytes) {
    const auto toks = lexNonComment(sqlBytes);
    if (toks.size() < 4 || toks[0].upper != QLatin1String("CREATE"))
        return {};
    int idx = 1;
    if (idx + 1 < toks.size() && toks[idx].upper == QLatin1String("GLOBAL") &&
        toks[idx + 1].upper == QLatin1String("TEMPORARY")) {
        idx += 2;
    } else if (idx < toks.size() && (toks[idx].upper == QLatin1String("TEMPORARY") ||
                                     toks[idx].upper == QLatin1String("TEMP"))) {
        ++idx;
    }
    if (idx >= toks.size() || toks[idx].upper != QLatin1String("TABLE"))
        return {};
    ++idx;
    if (idx >= toks.size())
        return {};
    QString tableName = unquoteIdent(toks[idx].text);
    ++idx;
    if (idx + 1 < toks.size() && toks[idx].kind == sql::TokenKind::Symbol &&
        toks[idx].text == QLatin1String(".")) {
        tableName = unquoteIdent(toks[idx + 1].text);
        idx += 2;
    }
    if (tableName.isEmpty() || idx >= toks.size() ||
        toks[idx].kind != sql::TokenKind::Symbol || toks[idx].text != QLatin1String("(")) {
        return {};
    }
    int depth = 1;
    bool atItemStart = true;
    for (int i = idx + 1; i < toks.size() && depth > 0; ++i) {
        const auto& tok = toks[i];
        if (tok.kind == sql::TokenKind::Symbol && tok.text == QLatin1String("(")) {
            ++depth;
            atItemStart = false;
            continue;
        }
        if (tok.kind == sql::TokenKind::Symbol && tok.text == QLatin1String(")")) {
            --depth;
            atItemStart = false;
            continue;
        }
        if (depth == 1 && tok.kind == sql::TokenKind::Symbol && tok.text == QLatin1String(",")) {
            atItemStart = true;
            continue;
        }
        if (depth == 1 && !atItemStart &&
            tok.kind != sql::TokenKind::String &&
            tok.upper == QLatin1String("IDENTITY")) {
            return tableName;
        }
        if (depth == 1)
            atItemStart = false;
    }
    return {};
}

QString quoteDamengId(const QString& name) {
    if (name.isEmpty() || name.contains(QChar::Null) || name.contains(QLatin1Char('\r')) ||
        name.contains(QLatin1Char('\n'))) {
        fail("达梦对象名称包含无法导出的字符。");
    }
    return quoteIdentifier(name, driver);
}

QString qualifiedDameng(const QString& schema, const QString& table) {
    return quoteDamengId(schema) + QLatin1Char('.') + quoteDamengId(table);
}

QueryResult readCatalog(Database& db, const QString& statement, const QVector<QVariant>& args,
                        const Cancellation& cancel, int maxRows = 10000) {
    if (cancel->load()) fail("操作已停止");
    const QueryLimits limits{std::clamp(maxRows, 1, 100000), 16 * 1024 * 1024, 1024 * 1024};
    const auto result = args.isEmpty() ? db.execute(statement, limits, cancel)
                                       : db.executeBound(statement, args, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("达梦目录或定义超过当前导出上限。");
    return result;
}

QStringList orderTablesByForeignKeys(const QStringList& sortedTables,
                                     const QVector<QPair<QString, QString>>& childParentEdges) {
    const int n = int(sortedTables.size());
    QHash<QString, int> idxByName;
    for (int i = 0; i < n; ++i)
        idxByName.insert(sortedTables[i], i);

    QVector<QSet<int>> prereqs(n);
    QVector<QVector<int>> dependents(n);
    for (const auto& edge : childParentEdges) {
        const int child = idxByName.value(edge.first, -1);
        const int parent = idxByName.value(edge.second, -1);
        if (child < 0 || parent < 0 || child == parent || prereqs[child].contains(parent))
            continue;
        prereqs[child].insert(parent);
        dependents[parent].append(child);
    }

    std::set<int> ready;
    for (int i = 0; i < n; ++i) {
        if (prereqs[i].isEmpty())
            ready.insert(i);
    }
    QStringList ordered;
    ordered.reserve(n);
    QVector<bool> emitted(n, false);
    while (!ready.empty()) {
        const int next = *ready.begin();
        ready.erase(ready.begin());
        ordered << sortedTables[next];
        emitted[next] = true;
        for (const int dep : dependents[next]) {
            prereqs[dep].remove(next);
            if (prereqs[dep].isEmpty())
                ready.insert(dep);
        }
    }
    // Standalone foreign keys are deferred, so cycles simply follow sorted order.
    for (int i = 0; i < n; ++i) {
        if (!emitted[i])
            ordered << sortedTables[i];
    }
    return ordered;
}

QStringList readDamengBaseTables(Database& db, const QString& schema, const Cancellation& cancel) {
    QueryResult res;
    try {
        res = readCatalog(
            db,
            QStringLiteral(
                "SELECT t.TABLE_NAME FROM SYS.ALL_TABLES t "
                "WHERE t.OWNER = ? AND COALESCE(t.TEMPORARY, 'N') <> 'Y' "
                "AND NOT EXISTS (SELECT 1 FROM SYS.ALL_MVIEWS m WHERE m.OWNER = t.OWNER AND m.MVIEW_NAME = t.TABLE_NAME) "
                "ORDER BY t.TABLE_NAME"),
            {schema}, cancel);
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        res = readCatalog(
            db,
            QStringLiteral(
                "SELECT TABLE_NAME FROM SYS.ALL_TABLES "
                "WHERE OWNER = ? AND COALESCE(TEMPORARY, 'N') <> 'Y' "
                "ORDER BY TABLE_NAME"),
            {schema}, cancel);
    }
    QStringList tables;
    QSet<QString> seen;
    for (const auto& row : res.rows) {
        const QString name = row.value(0).toString();
        if (!name.isEmpty() && !seen.contains(name)) {
            seen.insert(name);
            tables << name;
        }
    }
    tables.sort(Qt::CaseSensitive);
    return tables;
}

QVector<QPair<QString, QString>> readDamengFkEdges(Database& db, const QString& schema, const Cancellation& cancel) {
    QVector<QPair<QString, QString>> edges;
    try {
        const auto res = readCatalog(
            db,
            QStringLiteral(
                "SELECT c.TABLE_NAME, r.TABLE_NAME "
                "FROM SYS.ALL_CONSTRAINTS c "
                "JOIN SYS.ALL_CONSTRAINTS r "
                "ON r.OWNER = c.R_OWNER AND r.CONSTRAINT_NAME = c.R_CONSTRAINT_NAME "
                "WHERE c.OWNER = ? AND c.R_OWNER = ? AND c.CONSTRAINT_TYPE = 'R'"),
            {schema, schema}, cancel, 25000);
        for (const auto& row : res.rows) {
            const QString child = row.value(0).toString();
            const QString parent = row.value(1).toString();
            if (!child.isEmpty() && !parent.isEmpty())
                edges.push_back({child, parent});
        }
    } catch (const std::exception&) {
        if (cancel->load()) throw;
    }
    return edges;
}

struct TableColumnInfo {
    QString name;
    QString type;
};

QVector<TableColumnInfo> readDamengInsertableColumns(Database& db, const QString& schema,
                                                     const QString& tableName, const Cancellation& cancel) {
    QVector<TableColumnInfo> cols;
    bool loadedFromTabCols = false;
    try {
        const auto res = readCatalog(
            db,
            QStringLiteral(
                "SELECT COLUMN_NAME, DATA_TYPE, VIRTUAL_COLUMN, HIDDEN_COLUMN "
                "FROM SYS.ALL_TAB_COLS "
                "WHERE OWNER = ? AND TABLE_NAME = ? "
                "ORDER BY COLUMN_ID"),
            {schema, tableName}, cancel, 2048);
        loadedFromTabCols = true;
        for (const auto& row : res.rows) {
            const QString name = row.value(0).toString();
            if (name.isEmpty()) continue;
            const QString virt = row.value(2).toString().trimmed().toUpper();
            const QString hidden = row.value(3).toString().trimmed().toUpper();
            if (virt == QLatin1String("YES") || hidden == QLatin1String("YES"))
                continue;
            cols.push_back({name, row.value(1).toString()});
        }
    } catch (const std::exception&) {
        if (cancel->load()) throw;
    }
    if (loadedFromTabCols)
        return cols;

    const auto res = readCatalog(
        db,
        QStringLiteral(
            "SELECT COLUMN_NAME, DATA_TYPE "
            "FROM SYS.ALL_TAB_COLUMNS "
            "WHERE OWNER = ? AND TABLE_NAME = ? "
            "ORDER BY COLUMN_ID"),
        {schema, tableName}, cancel, 2048);
    for (const auto& row : res.rows) {
        const QString name = row.value(0).toString();
        if (!name.isEmpty())
            cols.push_back({name, row.value(1).toString()});
    }
    return cols;
}

bool damengTableHasIdentityColumn(Database& db, const QString& schema, const QString& tableName,
                                  const QStringList& insertableNames, const QSet<QString>& ddlIdentityTables,
                                  const Cancellation& cancel) {
    if (ddlIdentityTables.contains(tableName) || ddlIdentityTables.contains(tableName.toUpper()))
        return true;
    try {
        const auto res = readCatalog(
            db,
            QStringLiteral(
                "SELECT c.NAME "
                "FROM SYS.SYSCOLUMNS c "
                "JOIN SYS.SYSOBJECTS t ON t.ID = c.ID "
                "JOIN SYS.SYSOBJECTS s ON s.ID = t.SCHID "
                "WHERE s.TYPE$ = 'SCH' AND s.NAME = ? "
                "AND t.TYPE$ = 'SCHOBJ' AND t.SUBTYPE$ = 'UTAB' AND t.NAME = ? "
                "AND BITAND(c.INFO2, 1) = 1"),
            {schema, tableName}, cancel, 128);
        for (const auto& row : res.rows) {
            const QString idCol = row.value(0).toString();
            if (insertableNames.contains(idCol))
                return true;
        }
    } catch (const std::exception&) {
        if (cancel->load()) throw;
    }
    return false;
}

bool matchesPatternList(const QStringList& patterns, const QString& candidate) {
    if (candidate.isEmpty())
        return false;
    for (const QString& p : patterns) {
        if (matchDumpWildcard(p, candidate))
            return true;
    }
    return false;
}

QString sanitizeWhereClause(QString clause) {
    clause = clause.trimmed();
    static const QRegularExpression kLeadingWhere(QStringLiteral("^WHERE\\s+"),
                                                  QRegularExpression::CaseInsensitiveOption);
    clause.remove(kLeadingWhere);
    return clause.trimmed();
}

enum class DamengDdlKind {
    Other,
    Table,
    Index,
    Constraint,
    Trigger,
    View,
    Routine,
    Grant,
};

DamengDdlKind classifyDamengDdl(const QByteArray& sqlBytes) {
    const auto toks = lexNonComment(sqlBytes);
    if (toks.isEmpty())
        return DamengDdlKind::Other;
    const QString& t0 = toks[0].upper;
    if (t0 == QLatin1String("GRANT") || t0 == QLatin1String("REVOKE"))
        return DamengDdlKind::Grant;
    if (t0 == QLatin1String("ALTER") && toks.size() >= 2 && toks[1].upper == QLatin1String("TABLE")) {
        for (int i = 2; i < toks.size(); ++i) {
            if (toks[i].upper == QLatin1String("CONSTRAINT") ||
                toks[i].upper == QLatin1String("FOREIGN") ||
                toks[i].upper == QLatin1String("PRIMARY") ||
                toks[i].upper == QLatin1String("UNIQUE") ||
                toks[i].upper == QLatin1String("CHECK")) {
                return DamengDdlKind::Constraint;
            }
        }
        return DamengDdlKind::Table;
    }
    if (t0 == QLatin1String("CREATE")) {
        for (int i = 1; i < std::min<int>(int(toks.size()), 6); ++i) {
            const QString& tk = toks[i].upper;
            if (tk == QLatin1String("TRIGGER")) return DamengDdlKind::Trigger;
            if (tk == QLatin1String("INDEX")) return DamengDdlKind::Index;
            if (tk == QLatin1String("VIEW")) return DamengDdlKind::View;
            if (tk == QLatin1String("PROCEDURE") || tk == QLatin1String("FUNCTION") ||
                tk == QLatin1String("PACKAGE") || tk == QLatin1String("TYPE")) {
                return DamengDdlKind::Routine;
            }
            if (tk == QLatin1String("TABLE")) return DamengDdlKind::Table;
        }
    }
    return DamengDdlKind::Other;
}

QString extractDdlTableName(const QByteArray& sqlBytes) {
    const auto toks = lexNonComment(sqlBytes);
    if (toks.size() < 3)
        return {};
    int idx = -1;
    if (toks[0].upper == QLatin1String("CREATE")) {
        for (int i = 1; i < std::min<int>(int(toks.size()), 5); ++i) {
            if (toks[i].upper == QLatin1String("TABLE")) {
                idx = i + 1;
                break;
            }
        }
    } else if (toks[0].upper == QLatin1String("ALTER") && toks[1].upper == QLatin1String("TABLE")) {
        idx = 2;
    }
    if (idx < 0 || idx >= toks.size())
        return {};
    QString name = unquoteIdent(toks[idx].text);
    if (idx + 2 < toks.size() && toks[idx + 1].kind == sql::TokenKind::Symbol &&
        toks[idx + 1].text == QLatin1String(".")) {
        name = unquoteIdent(toks[idx + 2].text);
    }
    return name;
}

qint64 writeDamengTableData(Database& db, const QString& schema, const QString& tableName,
                            const QSet<QString>& ddlIdentityTables, const QString& whereClause,
                            const TaskContext& task,
                            const std::function<void(const QByteArray&)>& write) {
    const auto cols = readDamengInsertableColumns(db, schema, tableName, task.cancel);
    if (cols.isEmpty())
        return 0;

    QStringList names, types, quoted;
    names.reserve(cols.size());
    types.reserve(cols.size());
    quoted.reserve(cols.size());
    for (const auto& col : cols) {
        names << col.name;
        types << col.type;
        quoted << quoteDamengId(col.name);
    }

    const QString target = qualifiedDameng(schema, tableName);
    const bool hasIdentity = damengTableHasIdentityColumn(
        db, schema, tableName, names, ddlIdentityTables, task.cancel);
    const QString projection = quoted.join(QStringLiteral(", "));
    const QString whereSql = whereClause.isEmpty()
        ? QString()
        : (QStringLiteral(" WHERE (") + whereClause + QLatin1Char(')'));
    QString orderByExpr = QStringLiteral("ROWID");
    bool triedFallbackOrder = false;

    int pageSize = 128;
    qint64 offset = 0;
    for (;;) {
        if (task.cancel->load()) fail("操作已停止");
        const QString sql = QStringLiteral("SELECT %1 FROM %2%3 ORDER BY %4 OFFSET %5 ROWS FETCH NEXT %6 ROWS ONLY")
            .arg(projection, target, whereSql, orderByExpr)
            .arg(offset)
            .arg(pageSize);
        QueryResult result;
        try {
            result = db.execute(sql, {pageSize, 16 * 1024 * 1024, 1024 * 1024}, task.cancel);
        } catch (const std::exception&) {
            if (task.cancel->load()) throw;
            if (offset == 0 && !triedFallbackOrder) {
                triedFallbackOrder = true;
                orderByExpr = quoted.first();
                continue;
            }
            throw;
        }
        if (result.cancelled || task.cancel->load()) fail("操作已停止");
        if (!result.error.isEmpty()) {
            if (offset == 0 && !triedFallbackOrder) {
                triedFallbackOrder = true;
                orderByExpr = quoted.first();
                continue;
            }
            fail(result.error);
        }
        if (result.cellTruncated)
            fail(quesail::trText(QStringLiteral("表 %1 的字段超过完整导出上限。")).arg(target));
        if (result.truncated && pageSize > 1) {
            pageSize /= 2;
            continue;
        }
        if (result.truncated || result.columns.size() != names.size())
            fail(quesail::trText(QStringLiteral("无法完整读取表 %1 的数据。")).arg(target));
        if (result.rows.isEmpty())
            break;

        if (result.columnTypes.size() != result.columns.size())
            result.columnTypes = types;
        if (offset == 0) {
            write(QStringLiteral("-- Table data: %1\n").arg(target).toUtf8());
            if (hasIdentity)
                write(QStringLiteral("SET IDENTITY_INSERT %1 ON;\n").arg(target).toUtf8());
        }
        write(exportInsertRows(result, driver, schema, tableName, task.cancel));
        offset += result.rows.size();
        if (task.report) {
            task.report({offset, 0, TaskUnit::Rows,
                         quesail::trText(QStringLiteral("正在导出 %1 的数据")).arg(tableName)});
        }
        if (result.rows.size() < pageSize)
            break;
    }
    if (offset > 0) {
        if (hasIdentity)
            write(QStringLiteral("SET IDENTITY_INSERT %1 OFF;\n").arg(target).toUtf8());
        write("COMMIT;\n\n");
    }
    return offset;
}
}

void writeDamengSchemaSql(Database& db, const QString& schema, QIODevice& output, const TaskContext& task,
                          const DamengSchemaExportOptions& options) {
    if (schema.isEmpty() || schema.contains(QChar::Null) || schema.contains('\n') || schema.contains('\r'))
        fail("请选择有效的达梦 Schema。");
    ConnectionProfile connection;
    connection.driver = driver;
    applyQuerySchema(db, connection, schema, task.cancel);

    constexpr qint64 maxItems = 10000;
    constexpr qint64 maxBytes = 256 * 1024 * 1024;
    qint64 bytesWritten = 0;
    const auto write = [&](const QByteArray& bytes) {
        if (task.cancel->load()) fail("操作已停止");
        if (bytesWritten + bytes.size() > maxBytes) fail("达梦 Schema 超过当前导出上限。");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
        bytesWritten += bytes.size();
    };

    const bool withData = options.includeData;
    write(withData
              ? "-- Quesail DM8 schema structure and data export\n-- Prepare referenced schemas and storage before restoring.\n\n"
              : "-- Quesail DM8 schema export\n-- Prepare referenced schemas and storage before restoring.\n\n");

    qint64 total = 0;
    QVector<QByteArray> deferredDdl;
    qint64 deferredBytes = 0;
    QSet<QString> ddlIdentityTables;

    if (options.includeStructure) {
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
        read(db, "CALL SYS.DBMS_METADATA.SET_FILTER(?, 'SCHEMA', ?)", {handle, schema}, task.cancel);
        read(db, "SELECT SYS.DBMS_METADATA.ADD_TRANSFORM(?, 'DDL') FROM SYS.SYSDUAL", {handle}, task.cancel);
        read(db, "CALL SYS.DBMS_METADATA.SET_COUNT(?, 1)", {handle}, task.cancel);

        for (;;) {
            const auto item = scalar(read(db, "SELECT SYS.DBMS_METADATA.FETCH_CLOB(?) FROM SYS.SYSDUAL", {handle}, task.cancel));
            if (!item.isValid() || item.isNull()) break;
            const auto bytes = scriptEntry(item.toString());
            if (++total > maxItems || bytesWritten + deferredBytes + bytes.size() > maxBytes)
                fail("达梦 Schema 超过当前导出上限。");

            const DamengDdlKind ddlKind = classifyDamengDdl(bytes);
            if (ddlKind == DamengDdlKind::Index && !options.includeIndexes) continue;
            if (ddlKind == DamengDdlKind::Constraint && !options.includeConstraints) continue;
            if (ddlKind == DamengDdlKind::Trigger && !options.includeTriggers) continue;
            if (ddlKind == DamengDdlKind::View && !options.includeViews) continue;
            if (ddlKind == DamengDdlKind::Routine && !options.includeRoutines) continue;
            if (ddlKind == DamengDdlKind::Grant && !options.includeGrants) continue;

            if (ddlKind == DamengDdlKind::Table || ddlKind == DamengDdlKind::Constraint) {
                const QString tbl = extractDdlTableName(bytes);
                if (!tbl.isEmpty()) {
                    if (!options.excludeTablePatterns.isEmpty() && matchesPatternList(options.excludeTablePatterns, tbl))
                        continue;
                    if (!options.includeTablePatterns.isEmpty() && !matchesPatternList(options.includeTablePatterns, tbl))
                        continue;
                    if (options.addDropStatements && ddlKind == DamengDdlKind::Table &&
                        bytes.trimmed().toUpper().startsWith("CREATE ")) {
                        write(QStringLiteral("DROP TABLE IF EXISTS %1;\n").arg(qualifiedDameng(schema, tbl)).toUtf8());
                    }
                }
            }

            if (withData) {
                const QString idTable = detectIdentityTableFromDdl(bytes);
                if (!idTable.isEmpty()) {
                    ddlIdentityTables.insert(idTable);
                    ddlIdentityTables.insert(idTable.toUpper());
                }
                if (options.cycleFreeOrder && isDeferredPostDataDdl(bytes)) {
                    deferredBytes += bytes.size();
                    deferredDdl.append(bytes);
                } else {
                    write(bytes);
                }
            } else {
                write(bytes);
            }
            if (task.report) task.report({total, 0, TaskUnit::Items, "正在导出达梦 Schema"});
        }
        close(task.cancel);
        opened = false;
    }

    if (withData) {
        const QStringList baseTables = readDamengBaseTables(db, schema, task.cancel);
        const auto fkEdges = readDamengFkEdges(db, schema, task.cancel);
        const QStringList orderedTables = orderTablesByForeignKeys(baseTables, fkEdges);
        const QString globalWhere = sanitizeWhereClause(options.globalWhereClause);
        for (const QString& tableName : orderedTables) {
            if (task.cancel->load()) fail("操作已停止");
            if (!options.excludeTablePatterns.isEmpty() && matchesPatternList(options.excludeTablePatterns, tableName))
                continue;
            if (!options.includeTablePatterns.isEmpty() && !matchesPatternList(options.includeTablePatterns, tableName))
                continue;
            const QString tableWhere = options.tableWhereClauses.contains(tableName)
                ? sanitizeWhereClause(options.tableWhereClauses.value(tableName))
                : globalWhere;
            writeDamengTableData(db, schema, tableName, ddlIdentityTables, tableWhere, task, write);
        }
        if (!deferredDdl.isEmpty()) {
            write("-- Deferred foreign keys and triggers\n");
            for (const auto& bytes : std::as_const(deferredDdl))
                write(bytes);
        }
    }
    if (task.report) task.report({total, total, TaskUnit::Items, "达梦 Schema 已导出"});
}

void writeDamengSchemaSql(Database& db, const QString& schema, QIODevice& output, const TaskContext& task,
                          bool withData) {
    DamengSchemaExportOptions opts;
    opts.includeStructure = true;
    opts.includeData = withData;
    opts.includeIndexes = true;
    opts.includeConstraints = true;
    opts.includeTriggers = true;
    opts.includeViews = true;
    opts.includeRoutines = true;
    opts.includeGrants = true;
    opts.cycleFreeOrder = true;
    writeDamengSchemaSql(db, schema, output, task, opts);
}

QString exportDamengSchemaSql(const ConnectionProfile& profile, const CatalogNode& scope,
                              const QString& destination, const TaskContext& task, bool withData, bool overwrite) {
    try {
        if (profile.driver != driver || scope.kind != "schema" || scope.schema.isEmpty() ||
            isSystemCatalogNode(driver, scope) || profile.http.enabled)
            fail("请选择可通过原生目录读取的达梦用户 Schema。");
        if (destination.isEmpty())
            fail("请选择有效的 SQL 文件路径。");
        const QFileInfo destInfo(destination);
        if (!QDir().mkpath(destInfo.absolutePath()))
            fail(quesail::trText(QStringLiteral("无法创建输出目录：%1")).arg(destInfo.absolutePath()));
        if (destInfo.exists() && !overwrite)
            fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(destInfo.absolutePath() + "/.quesail-schema-XXXXXX");
        if (!staging.open() || !staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            fail(staging.errorString());
        auto connection = profile;
        connection.advanced.initialSql.clear();
        const auto db = connectDatabase(connection);
        writeDamengSchemaSql(*db, scope.schema, staging, task, withData);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止");
        if (destInfo.exists() && overwrite && !QFile::remove(destInfo.absoluteFilePath()))
            fail(quesail::trText(QStringLiteral("无法覆盖已有文件：%1")).arg(destInfo.absoluteFilePath()));
        if (!staging.rename(destInfo.absoluteFilePath())) fail(staging.errorString());
        staging.setAutoRemove(false);
        const QFileInfo verified(destInfo.absoluteFilePath());
        if (!verified.exists() || !verified.isFile() || verified.size() <= 0)
            fail("未能生成有效的导出 SQL 文件，请检查目标目录写入权限。");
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

bool isDamengSystemInternalIndex(const QString& indexName, const QString& indexType) {
    const QString name = indexName.trimmed().toUpper();
    const QString type = indexType.trimmed().toUpper();
    if (name.startsWith(QLatin1String("INDEX3355")) || name.startsWith(QLatin1String("SYS_")))
        return true;
    return type.contains(QLatin1String("CLUSTER")) ||
           type.contains(QLatin1String("VIRTUAL")) ||
           type.contains(QLatin1String("INTERNAL"));
}

QString buildDamengUserIndexesCatalogSql(const QString& schema, const QString& tableName) {
    QString s = schema.trimmed();
    QString t = tableName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT INDEX_NAME, INDEX_TYPE, UNIQUENESS, STATUS "
               "FROM ALL_INDEXES "
               "WHERE OWNER = '%1' AND TABLE_NAME = '%2' "
               "AND INDEX_NAME NOT LIKE 'INDEX3355%' "
               "AND INDEX_NAME NOT LIKE 'SYS_%' "
               "AND UPPER(COALESCE(INDEX_TYPE, '')) <> 'CLUSTER' "
               "ORDER BY INDEX_NAME")
        .arg(s, t);
}

bool isDamengDbmsMetadataPermissionError(const QString& errorText) {
    const QString u = errorText.trimmed().toUpper();
    return u.contains(QStringLiteral("权限不足")) ||
           u.contains(QStringLiteral("-5504")) ||
           u.contains(QStringLiteral("INSUFFICIENT PRIVILEGE")) ||
           u.contains(QStringLiteral("NO PRIVILEGE")) ||
           (u.contains(QStringLiteral("DBMS_METADATA")) && u.contains(QStringLiteral("DENIED")));
}

QString buildDamengTriggerDictionaryFallbackSql(const QString& schema, const QString& triggerName) {
    QString sc = schema.trimmed();
    QString tn = triggerName.trimmed();
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    tn.replace(QLatin1Char('\''), QStringLiteral("''"));
    const bool useUser = sc.isEmpty();
    const QString viewName = useUser ? QStringLiteral("USER_TRIGGERS") : QStringLiteral("ALL_TRIGGERS");
    QStringList where;
    if (!useUser)
        where << QStringLiteral("OWNER = '%1'").arg(sc);
    if (!tn.isEmpty())
        where << QStringLiteral("TRIGGER_NAME = '%1'").arg(tn);
    const QString whereSql = where.isEmpty() ? QString() : (QStringLiteral(" WHERE ") + where.join(QStringLiteral(" AND ")));
    return QStringLiteral(
        "SELECT TRIGGER_NAME, TABLE_OWNER, TABLE_NAME, STATUS, DESCRIPTION, TRIGGER_BODY "
        "FROM %1%2 ORDER BY TRIGGER_NAME;")
        .arg(viewName, whereSql);
}

QString buildDamengFastTableDdlFromColumns(const QString& schema,
                                         const QString& tableName,
                                         const QVector<QPair<QString, QString>>& columnsWithTypes,
                                         const QStringList& primaryKeyColumns) {
    QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || columnsWithTypes.isEmpty())
        return {};
    auto qDouble = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(id);
    };
    const QString sc = schema.trimmed();
    const QString target = sc.isEmpty() ? qDouble(tbl) : QStringLiteral("%1.%2").arg(qDouble(sc), qDouble(tbl));
    QStringList defs;
    for (const auto& col : columnsWithTypes) {
        if (!col.first.trimmed().isEmpty() && !col.second.trimmed().isEmpty())
            defs << QStringLiteral("  %1 %2").arg(qDouble(col.first), col.second.trimmed());
    }
    if (defs.isEmpty())
        return {};
    if (!primaryKeyColumns.isEmpty()) {
        QStringList pkQuoted;
        for (const QString& pk : primaryKeyColumns) {
            if (!pk.trimmed().isEmpty())
                pkQuoted << qDouble(pk);
        }
        if (!pkQuoted.isEmpty())
            defs << QStringLiteral("  PRIMARY KEY (%1)").arg(pkQuoted.join(QStringLiteral(", ")));
    }
    return QStringLiteral("CREATE TABLE %1 (\n%2\n);").arg(target, defs.join(QStringLiteral(",\n")));
}

QString buildDamengAccessibleSchemasSql() {
    return QStringLiteral(
        "SELECT DISTINCT NAME AS SCHEMA_NAME "
        "FROM SYSOBJECTS "
        "WHERE TYPE$ = 'SCH' "
        "UNION "
        "SELECT USERNAME AS SCHEMA_NAME FROM ALL_USERS "
        "ORDER BY SCHEMA_NAME;");
}

QString buildDamengTableAndColumnCommentsFallbackSql(const QString& schema,
                                                   const QString& tableName,
                                                   bool useUserViews) {
    QString tbl = tableName.trimmed();
    if (tbl.isEmpty())
        return {};
    tbl.replace(QLatin1Char('\''), QStringLiteral("''"));
    QString sc = schema.trimmed();
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (useUserViews || sc.isEmpty()) {
        return QStringLiteral(
            "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.DATA_TYPE, c.DATA_LENGTH, c.NULLABLE, "
            "tc.COMMENTS AS TABLE_COMMENT, cc.COMMENTS AS COLUMN_COMMENT "
            "FROM USER_TAB_COLUMNS c "
            "LEFT JOIN USER_TAB_COMMENTS tc ON tc.TABLE_NAME = c.TABLE_NAME "
            "LEFT JOIN USER_COL_COMMENTS cc ON cc.TABLE_NAME = c.TABLE_NAME AND cc.COLUMN_NAME = c.COLUMN_NAME "
            "WHERE c.TABLE_NAME = '%1' "
            "ORDER BY c.COLUMN_ID;")
            .arg(tbl);
    }
    return QStringLiteral(
        "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.DATA_TYPE, c.DATA_LENGTH, c.NULLABLE, "
        "tc.COMMENTS AS TABLE_COMMENT, cc.COMMENTS AS COLUMN_COMMENT "
        "FROM ALL_TAB_COLUMNS c "
        "LEFT JOIN ALL_TAB_COMMENTS tc ON tc.OWNER = c.OWNER AND tc.TABLE_NAME = c.TABLE_NAME "
        "LEFT JOIN ALL_COL_COMMENTS cc ON cc.OWNER = c.OWNER AND cc.TABLE_NAME = c.TABLE_NAME AND cc.COLUMN_NAME = c.COLUMN_NAME "
        "WHERE c.OWNER = '%1' AND c.TABLE_NAME = '%2' "
        "ORDER BY c.COLUMN_ID;")
        .arg(sc, tbl);
}

bool isDamengLegacyV6Version(const QString& serverVersion) {
    const QString v = serverVersion.trimmed().toUpper();
    if (v.isEmpty())
        return false;
    if (v.contains(QLatin1String("DM6")))
        return true;
    if (v.contains(QLatin1String("DM7")) || v.contains(QLatin1String("DM8")) ||
        v.contains(QLatin1String("V7.")) || v.contains(QLatin1String("V8.")))
        return false;
    static const QRegularExpression kV6Re(QStringLiteral("(?:^|[\\sV_-])6\\.\\d+"));
    return kV6Re.match(v).hasMatch();
}

QString buildDamengVersionAwareTablesSql(const QString& schema, const QString& serverVersion) {
    QString sc = schema.trimmed();
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (isDamengLegacyV6Version(serverVersion)) {
        if (sc.isEmpty()) {
            return QStringLiteral(
                "SELECT NAME AS TABLE_NAME FROM SYSTABLES WHERE TYPE$ IN ('UTAB', 'SCHOBJ') ORDER BY NAME;");
        }
        return QStringLiteral(
            "SELECT t.NAME AS TABLE_NAME "
            "FROM SYSOBJECTS t "
            "JOIN SYSOBJECTS s ON s.ID = t.SCHID "
            "WHERE t.TYPE$ = 'SCHOBJ' AND t.SUBTYPE$ = 'UTAB' AND s.TYPE$ = 'SCH' AND s.NAME = '%1' "
            "ORDER BY t.NAME;")
            .arg(sc);
    }
    if (sc.isEmpty())
        return QStringLiteral("SELECT TABLE_NAME FROM USER_TABLES ORDER BY TABLE_NAME;");
    return QStringLiteral("SELECT TABLE_NAME FROM ALL_TABLES WHERE OWNER = '%1' ORDER BY TABLE_NAME;").arg(sc);
}
}
