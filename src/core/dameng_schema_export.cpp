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

bool isDamengInternalMviewObject(const QString& name) {
    const QString upper = name.trimmed().toUpper();
    return upper.startsWith(QLatin1String("MTAB$_")) ||
           upper.startsWith(QLatin1String("MLOG$_")) ||
           upper.startsWith(QLatin1String("RUPD$_")) ||
           upper.startsWith(QLatin1String("MTRG_REFRESH_MVIEW_")) ||
           upper.startsWith(QLatin1String("MTRG$_"));
}

QVector<QByteArray> splitDamengMetadataEntries(const QString& definition) {
    const QByteArray bytes = definition.trimmed().toUtf8();
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    if (source.empty())
        fail("达梦 DBMS_METADATA 返回了无法导出的定义。");
    const auto lexed = sql::lex(source, dialect);
    if (lexed.tokens.empty() || !lexed.diagnostics.empty() || bytes.startsWith('<'))
        fail("达梦 DBMS_METADATA 返回了无法导出的定义。");

    struct TokRef {
        std::size_t begin = 0;
        std::size_t end = 0;
        QString upper;
    };
    QVector<TokRef> nonComment;
    for (const auto& t : lexed.tokens) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        nonComment.push_back({t.begin, t.end,
            QString::fromUtf8(bytes.constData() + t.begin, qsizetype(t.end - t.begin)).toUpper()});
    }

    QVector<std::size_t> splitOffsets;
    for (int i = 1; i < nonComment.size(); ++i) {
        if (nonComment[i].upper != QLatin1String("CREATE"))
            continue;
        int j = i + 1;
        if (j + 1 < nonComment.size() && nonComment[j].upper == QLatin1String("OR") &&
            nonComment[j + 1].upper == QLatin1String("REPLACE"))
            j += 2;
        if (j < nonComment.size() &&
            (nonComment[j].upper == QLatin1String("EDITIONABLE") ||
             nonComment[j].upper == QLatin1String("NONEDITIONABLE")))
            ++j;
        const bool isPkgOrTypeBody = j + 1 < nonComment.size() &&
            (nonComment[j].upper == QLatin1String("PACKAGE") || nonComment[j].upper == QLatin1String("TYPE")) &&
            nonComment[j + 1].upper == QLatin1String("BODY");
        if (!isPkgOrTypeBody)
            continue;

        // Walk backward over whitespace and directly attached -- comment lines so comments stay with the body.
        std::size_t pos = nonComment[i].begin;
        for (;;) {
            std::size_t lineStart = pos;
            while (lineStart > 0 && bytes[qsizetype(lineStart - 1)] != '\n')
                --lineStart;
            const QByteArray prefix = bytes.mid(qsizetype(lineStart), qsizetype(pos - lineStart));
            if (prefix.trimmed().isEmpty()) {
                if (lineStart == 0) break;
                const std::size_t prevLineEnd = lineStart - 1;
                std::size_t prevLineStart = prevLineEnd;
                while (prevLineStart > 0 && bytes[qsizetype(prevLineStart - 1)] != '\n')
                    --prevLineStart;
                const QByteArray prevTrim = bytes.mid(qsizetype(prevLineStart), qsizetype(prevLineEnd - prevLineStart)).trimmed();
                if (prevTrim.startsWith("--")) {
                    pos = prevLineStart;
                    continue;
                }
                break;
            }
            break;
        }
        if (pos > 0 && (splitOffsets.isEmpty() || pos > splitOffsets.last()))
            splitOffsets.append(pos);
    }

    if (splitOffsets.isEmpty())
        return {scriptEntry(definition)};

    QVector<QByteArray> out;
    std::size_t start = 0;
    for (const std::size_t cut : splitOffsets) {
        const QByteArray part = bytes.mid(qsizetype(start), qsizetype(cut - start)).trimmed();
        if (!part.isEmpty())
            out.append(scriptEntry(QString::fromUtf8(part)));
        start = cut;
    }
    const QByteArray tail = bytes.mid(qsizetype(start)).trimmed();
    if (!tail.isEmpty())
        out.append(scriptEntry(QString::fromUtf8(tail)));
    return out;
}

QByteArray stripDamengSchemaQualifierInternal(const QByteArray& sqlBytes, const QString& schema) {
    const QString target = schema.trimmed();
    if (sqlBytes.isEmpty() || target.isEmpty())
        return sqlBytes;
    const std::string_view source(sqlBytes.constData(), std::size_t(sqlBytes.size()));
    const auto lexed = sql::lex(source, dialect);
    QVector<int> nonCommentIdx;
    for (int i = 0; i < int(lexed.tokens.size()); ++i) {
        if (lexed.tokens[i].kind != sql::TokenKind::Comment)
            nonCommentIdx.append(i);
    }
    auto tokText = [&](int rawIdx) {
        const auto& t = lexed.tokens[rawIdx];
        return QString::fromUtf8(sqlBytes.constData() + t.begin, qsizetype(t.end - t.begin));
    };
    auto isIdentLike = [](sql::TokenKind k) {
        return k == sql::TokenKind::Word || k == sql::TokenKind::Identifier;
    };

    QVector<QPair<std::size_t, std::size_t>> removals;
    for (int pos = 0; pos + 2 < nonCommentIdx.size(); ++pos) {
        const int curIdx = nonCommentIdx[pos];
        const int dotIdx = nonCommentIdx[pos + 1];
        const int nextIdx = nonCommentIdx[pos + 2];
        const auto& cur = lexed.tokens[curIdx];
        const auto& dot = lexed.tokens[dotIdx];
        const auto& next = lexed.tokens[nextIdx];
        if (!isIdentLike(cur.kind)) continue;
        if (dot.kind != sql::TokenKind::Symbol || tokText(dotIdx) != QLatin1String(".")) continue;
        if (!isIdentLike(next.kind)) continue;
        if (pos > 0) {
            const int prevIdx = nonCommentIdx[pos - 1];
            if (lexed.tokens[prevIdx].kind == sql::TokenKind::Symbol && tokText(prevIdx) == QLatin1String("."))
                continue;
        }
        if (unquoteIdent(tokText(curIdx)).compare(target, Qt::CaseInsensitive) != 0)
            continue;
        std::size_t removeEnd = dot.end;
        if (nextIdx == dotIdx + 1) {
            while (removeEnd < next.begin && (sqlBytes[qsizetype(removeEnd)] == ' ' || sqlBytes[qsizetype(removeEnd)] == '\t'))
                ++removeEnd;
        }
        removals.append({cur.begin, removeEnd});
    }
    if (removals.isEmpty())
        return sqlBytes;

    QByteArray result;
    result.reserve(sqlBytes.size());
    std::size_t cursor = 0;
    for (const auto& r : removals) {
        if (r.first > cursor)
            result.append(sqlBytes.constData() + cursor, qsizetype(r.first - cursor));
        cursor = r.second;
    }
    if (cursor < std::size_t(sqlBytes.size()))
        result.append(sqlBytes.constData() + cursor, qsizetype(sqlBytes.size() - cursor));
    return result;
}

QString extractDdlTriggerName(const QByteArray& sqlBytes) {
    const auto toks = lexNonComment(sqlBytes);
    if (toks.size() < 3 || toks[0].upper != QLatin1String("CREATE"))
        return {};
    for (int i = 1; i < std::min<int>(int(toks.size()), 6); ++i) {
        if (toks[i].upper == QLatin1String("TRIGGER")) {
            const int nameIdx = i + 1;
            if (nameIdx >= toks.size()) return {};
            if (nameIdx + 2 < toks.size() && toks[nameIdx + 1].kind == sql::TokenKind::Symbol &&
                toks[nameIdx + 1].text == QLatin1String("."))
                return unquoteIdent(toks[nameIdx + 2].text);
            return unquoteIdent(toks[nameIdx].text);
        }
    }
    return {};
}

QString extractIndexTargetTableName(const QByteArray& sqlBytes) {
    const auto toks = lexNonComment(sqlBytes);
    if (toks.size() < 5 || toks[0].upper != QLatin1String("CREATE"))
        return {};
    bool sawIndex = false;
    for (int i = 1; i < toks.size(); ++i) {
        if (!sawIndex && toks[i].upper == QLatin1String("INDEX")) {
            sawIndex = true;
            continue;
        }
        if (sawIndex && toks[i].upper == QLatin1String("ON")) {
            const int tblIdx = i + 1;
            if (tblIdx >= toks.size()) return {};
            if (tblIdx + 2 < toks.size() && toks[tblIdx + 1].kind == sql::TokenKind::Symbol &&
                toks[tblIdx + 1].text == QLatin1String("."))
                return unquoteIdent(toks[tblIdx + 2].text);
            return unquoteIdent(toks[tblIdx].text);
        }
    }
    return {};
}

QStringList extractInlineFkParentTables(const QByteArray& sqlBytes) {
    const auto toks = lexNonComment(sqlBytes);
    QStringList parents;
    for (int i = 0; i + 1 < toks.size(); ++i) {
        if (toks[i].upper != QLatin1String("REFERENCES"))
            continue;
        const int idx = i + 1;
        QString tbl = unquoteIdent(toks[idx].text);
        if (idx + 2 < toks.size() && toks[idx + 1].kind == sql::TokenKind::Symbol &&
            toks[idx + 1].text == QLatin1String("."))
            tbl = unquoteIdent(toks[idx + 2].text);
        if (!tbl.isEmpty() && !parents.contains(tbl))
            parents << tbl;
    }
    return parents;
}

enum class DamengDdlPhase {
    Sequence = 0,
    TypeBase = 1,
    TypeCollection = 2,
    Table = 3,
    IndexOrConstraint = 4,
    View = 5,
    Synonym = 6,
    TypeBody = 7,
    Routine = 8,
    PackageSpec = 9,
    PackageBody = 10,
    Other = 11,
    MaterializedView = 12,
    DeferredPostData = 13,
    Grant = 14,
};

DamengDdlPhase classifyDamengDdlPhase(const QByteArray& sqlBytes) {
    const auto toks = lexNonComment(sqlBytes);
    if (toks.isEmpty()) return DamengDdlPhase::Other;
    const QString& t0 = toks[0].upper;
    if (t0 == QLatin1String("GRANT") || t0 == QLatin1String("REVOKE"))
        return DamengDdlPhase::Grant;
    if (t0 == QLatin1String("COMMENT"))
        return DamengDdlPhase::Table;
    if (t0 == QLatin1String("ALTER") && toks.size() >= 2 && toks[1].upper == QLatin1String("TABLE"))
        return isDeferredPostDataDdl(sqlBytes) ? DamengDdlPhase::DeferredPostData : DamengDdlPhase::IndexOrConstraint;
    if (t0 == QLatin1String("CREATE")) {
        int i = 1;
        if (i + 1 < toks.size() && toks[i].upper == QLatin1String("OR") && toks[i + 1].upper == QLatin1String("REPLACE"))
            i += 2;
        if (i < toks.size() && (toks[i].upper == QLatin1String("EDITIONABLE") || toks[i].upper == QLatin1String("NONEDITIONABLE")))
            ++i;
        if (i >= toks.size()) return DamengDdlPhase::Other;
        const QString& kw = toks[i].upper;
        if (kw == QLatin1String("SEQUENCE")) return DamengDdlPhase::Sequence;
        if (kw == QLatin1String("MATERIALIZED") && i + 1 < toks.size() && toks[i + 1].upper == QLatin1String("VIEW"))
            return DamengDdlPhase::MaterializedView;
        if (kw == QLatin1String("VIEW")) return DamengDdlPhase::View;
        if (kw == QLatin1String("SYNONYM") || (kw == QLatin1String("PUBLIC") && i + 1 < toks.size() && toks[i + 1].upper == QLatin1String("SYNONYM")))
            return DamengDdlPhase::Synonym;
        if (kw == QLatin1String("TRIGGER")) return DamengDdlPhase::DeferredPostData;
        if (kw == QLatin1String("FUNCTION") || kw == QLatin1String("PROCEDURE")) return DamengDdlPhase::Routine;
        if (kw == QLatin1String("PACKAGE"))
            return (i + 1 < toks.size() && toks[i + 1].upper == QLatin1String("BODY"))
                ? DamengDdlPhase::PackageBody
                : DamengDdlPhase::PackageSpec;
        if (kw == QLatin1String("TYPE")) {
            if (i + 1 < toks.size() && toks[i + 1].upper == QLatin1String("BODY"))
                return DamengDdlPhase::TypeBody;
            for (int j = i + 1; j + 1 < toks.size(); ++j) {
                if ((toks[j].upper == QLatin1String("AS") || toks[j].upper == QLatin1String("IS")) &&
                    (toks[j + 1].upper == QLatin1String("TABLE") || toks[j + 1].upper == QLatin1String("VARRAY")))
                    return DamengDdlPhase::TypeCollection;
            }
            return DamengDdlPhase::TypeBase;
        }
        if (kw == QLatin1String("INDEX") || ((kw == QLatin1String("UNIQUE") || kw == QLatin1String("BITMAP") || kw == QLatin1String("CLUSTER")) &&
            i + 1 < toks.size() && toks[i + 1].upper == QLatin1String("INDEX")))
            return DamengDdlPhase::IndexOrConstraint;
        for (int j = i; j < std::min<int>(int(toks.size()), i + 4); ++j) {
            if (toks[j].upper == QLatin1String("TABLE")) return DamengDdlPhase::Table;
        }
    }
    return DamengDdlPhase::Other;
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
        if (!name.isEmpty() && !isDamengInternalMviewObject(name) && !seen.contains(name)) {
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
                            bool omitSchemaQualifier,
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

    const QString sourceTarget = qualifiedDameng(schema, tableName);
    const QString emitTarget = omitSchemaQualifier ? quoteDamengId(tableName) : sourceTarget;
    const QString emitSchema = omitSchemaQualifier ? QString{} : schema;
    const bool hasIdentity = damengTableHasIdentityColumn(
        db, schema, tableName, names, ddlIdentityTables, task.cancel);
    const QString projection = quoted.join(QStringLiteral(", "));
    const QString whereSql = whereClause.isEmpty()
        ? QString()
        : (QStringLiteral(" WHERE (") + whereClause + QLatin1Char(')'));
    QString orderByExpr = QStringLiteral("ROWID");
    bool triedFallbackOrder = false;

    int pageSize = 500;
    qint64 offset = 0;
    for (;;) {
        if (task.cancel->load()) fail("操作已停止");
        const QString sql = QStringLiteral("SELECT %1 FROM %2%3 ORDER BY %4 OFFSET %5 ROWS FETCH NEXT %6 ROWS ONLY")
            .arg(projection, sourceTarget, whereSql, orderByExpr)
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
            fail(quesail::trText(QStringLiteral("表 %1 的字段超过完整导出上限。")).arg(sourceTarget));
        if (result.truncated && pageSize > 1) {
            pageSize /= 2;
            continue;
        }
        if (result.truncated || result.columns.size() != names.size())
            fail(quesail::trText(QStringLiteral("无法完整读取表 %1 的数据。")).arg(sourceTarget));
        if (result.rows.isEmpty())
            break;

        if (result.columnTypes.size() != result.columns.size())
            result.columnTypes = types;
        if (offset == 0) {
            write(QStringLiteral("-- Table data: %1\n").arg(emitTarget).toUtf8());
            if (hasIdentity)
                write(QStringLiteral("SET IDENTITY_INSERT %1 ON;\n").arg(emitTarget).toUtf8());
        }
        write(compactDamengInsertRows(exportInsertRows(result, driver, emitSchema, tableName, task.cancel)));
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
            write(QStringLiteral("SET IDENTITY_INSERT %1 OFF;\n").arg(emitTarget).toUtf8());
        write("COMMIT;\n\n");
    }
    return offset;
}
}

QByteArray stripDamengSchemaQualifier(const QByteArray& sqlBytes, const QString& schema) {
    return stripDamengSchemaQualifierInternal(sqlBytes, schema);
}

QByteArray compactDamengInsertRows(const QByteArray& singleRowInserts, int maxRowsPerStmt, int maxBytesPerStmt) {
    if (singleRowInserts.isEmpty() || maxRowsPerStmt <= 1)
        return singleRowInserts;
    const int rowCap = qMax(1, maxRowsPerStmt);
    const int byteCap = qMax(256, maxBytesPerStmt);
    QByteArray out;
    out.reserve(singleRowInserts.size());

    QByteArray groupPrefix;
    QVector<QByteArray> groupTuples;
    int groupBytes = 0;

    const auto flushGroup = [&] {
        if (groupTuples.isEmpty())
            return;
        if (groupTuples.size() == 1) {
            out += groupPrefix;
            out += groupTuples.front();
            out += ");\n";
        } else {
            out += groupPrefix.left(groupPrefix.size() - 1).trimmed(); // drop trailing " ("
            out += '\n';
            for (int i = 0; i < groupTuples.size(); ++i) {
                out += '(';
                out += groupTuples.at(i);
                out += (i + 1 < groupTuples.size()) ? "),\n" : ");\n";
            }
        }
        groupPrefix.clear();
        groupTuples.clear();
        groupBytes = 0;
    };

    const char* data = singleRowInserts.constData();
    const int len = singleRowInserts.size();
    int pos = 0;
    while (pos < len) {
        if (len - pos >= 7 &&
            QByteArray::fromRawData(data + pos, 7).compare("DECLARE", Qt::CaseInsensitive) == 0 &&
            (pos + 7 >= len || data[pos + 7] == '\n' || data[pos + 7] == '\r' || data[pos + 7] == ' ')) {
            flushGroup();
            const int endMarker = singleRowInserts.indexOf("\nEND;\n/\n", pos);
            const int blockEnd = (endMarker >= 0) ? (endMarker + 8) : len;
            out.append(data + pos, blockEnd - pos);
            pos = blockEnd;
            continue;
        }
        // Quote-aware scan to end of statement (';' outside single-quoted literals).
        bool inQuote = false;
        int stmtEnd = -1;
        for (int i = pos; i < len; ++i) {
            const char ch = data[i];
            if (inQuote) {
                if (ch == '\'') {
                    if (i + 1 < len && data[i + 1] == '\'') ++i;
                    else inQuote = false;
                }
            } else if (ch == '\'') {
                inQuote = true;
            } else if (ch == ';') {
                stmtEnd = i;
                break;
            }
        }
        if (stmtEnd < 0) {
            flushGroup();
            out.append(data + pos, len - pos);
            break;
        }
        int nextPos = stmtEnd + 1;
        while (nextPos < len && (data[nextPos] == '\r' || data[nextPos] == '\n'))
            ++nextPos;

        const QByteArray stmt = QByteArray::fromRawData(data + pos, stmtEnd - pos).trimmed();
        const int valuesIdx = stmt.indexOf(" VALUES (");
        if (stmt.startsWith("INSERT INTO ") && valuesIdx > 0 && stmt.endsWith(')')) {
            const QByteArray prefix = stmt.left(valuesIdx + 9); // includes " VALUES ("
            const QByteArray tuple = stmt.mid(valuesIdx + 9, stmt.size() - (valuesIdx + 9) - 1);
            if (!groupTuples.isEmpty() &&
                (prefix != groupPrefix || groupTuples.size() >= rowCap ||
                 groupBytes + tuple.size() + 4 > byteCap)) {
                flushGroup();
            }
            if (groupTuples.isEmpty()) {
                groupPrefix = prefix;
                groupBytes = prefix.size();
            }
            groupTuples.append(tuple);
            groupBytes += tuple.size() + 4;
        } else {
            flushGroup();
            out.append(data + pos, nextPos - pos);
        }
        pos = nextPos;
    }
    flushGroup();
    return out;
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

    struct DdlEntry {
        DamengDdlPhase phase = DamengDdlPhase::Other;
        QByteArray sql;
        QString tableName;
        bool isCreateTable = false;
    };
    qint64 total = 0;
    qint64 bufferedBytes = 0;
    QVector<DdlEntry> collectedDdl;
    QVector<QByteArray> deferredDdl;
    QVector<QByteArray> mviewDdl;
    QVector<QByteArray> grantDdl;
    QSet<QString> ddlIdentityTables;
    QVector<QPair<QString, QString>> inlineFkEdges;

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
            const auto splitEntries = splitDamengMetadataEntries(item.toString());
            for (const auto& rawBytes : splitEntries) {
                if (++total > maxItems || bufferedBytes + rawBytes.size() > maxBytes)
                    fail("达梦 Schema 超过当前导出上限。");

                const DamengDdlPhase phase = classifyDamengDdlPhase(rawBytes);
                const DamengDdlKind ddlKind = classifyDamengDdl(rawBytes);
                if (ddlKind == DamengDdlKind::Index && !options.includeIndexes) continue;
                if (ddlKind == DamengDdlKind::Constraint && !options.includeConstraints) continue;
                if (ddlKind == DamengDdlKind::Trigger && !options.includeTriggers) continue;
                if ((phase == DamengDdlPhase::View || phase == DamengDdlPhase::MaterializedView) && !options.includeViews) continue;
                if ((phase == DamengDdlPhase::TypeBase || phase == DamengDdlPhase::TypeCollection ||
                     phase == DamengDdlPhase::TypeBody || phase == DamengDdlPhase::Routine ||
                     phase == DamengDdlPhase::PackageSpec || phase == DamengDdlPhase::PackageBody) &&
                    !options.includeRoutines) continue;
                if (phase == DamengDdlPhase::Grant && !options.includeGrants) continue;

                // Filter DM8 internal materialized view backing tables/indexes/triggers.
                if (phase == DamengDdlPhase::Table) {
                    const QString tbl = extractDdlTableName(rawBytes);
                    if (!tbl.isEmpty() && isDamengInternalMviewObject(tbl)) continue;
                } else if (phase == DamengDdlPhase::IndexOrConstraint && ddlKind == DamengDdlKind::Index) {
                    const QString idxTbl = extractIndexTargetTableName(rawBytes);
                    if (!idxTbl.isEmpty() && isDamengInternalMviewObject(idxTbl)) continue;
                } else if (ddlKind == DamengDdlKind::Trigger) {
                    const QString trg = extractDdlTriggerName(rawBytes);
                    if (!trg.isEmpty() && isDamengInternalMviewObject(trg)) continue;
                }

                QString tableName;
                if (ddlKind == DamengDdlKind::Table || ddlKind == DamengDdlKind::Constraint) {
                    tableName = extractDdlTableName(rawBytes);
                    if (!tableName.isEmpty()) {
                        if (!options.excludeTablePatterns.isEmpty() && matchesPatternList(options.excludeTablePatterns, tableName))
                            continue;
                        if (!options.includeTablePatterns.isEmpty() && !matchesPatternList(options.includeTablePatterns, tableName))
                            continue;
                    }
                }

                const bool isCreateTable = (phase == DamengDdlPhase::Table) &&
                                           rawBytes.trimmed().toUpper().startsWith("CREATE ");
                if (isCreateTable && !tableName.isEmpty()) {
                    for (const QString& parentTbl : extractInlineFkParentTables(rawBytes))
                        inlineFkEdges.push_back({tableName, parentTbl});
                }

                QByteArray bytes = options.omitSchemaQualifier
                    ? stripDamengSchemaQualifierInternal(rawBytes, schema)
                    : rawBytes;
                if (isCreateTable && options.addDropStatements && !tableName.isEmpty()) {
                    const QString dropTarget = options.omitSchemaQualifier
                        ? quoteDamengId(tableName)
                        : qualifiedDameng(schema, tableName);
                    bytes.prepend(QStringLiteral("DROP TABLE IF EXISTS %1;\n").arg(dropTarget).toUtf8());
                }

                if (withData) {
                    const QString idTable = detectIdentityTableFromDdl(rawBytes);
                    if (!idTable.isEmpty()) {
                        ddlIdentityTables.insert(idTable);
                        ddlIdentityTables.insert(idTable.toUpper());
                    }
                }

                bufferedBytes += bytes.size();
                if (phase == DamengDdlPhase::MaterializedView) {
                    mviewDdl.append(std::move(bytes));
                } else if (phase == DamengDdlPhase::Grant) {
                    grantDdl.append(std::move(bytes));
                } else if (phase == DamengDdlPhase::DeferredPostData && (withData ? options.cycleFreeOrder : true)) {
                    deferredDdl.append(std::move(bytes));
                } else {
                    collectedDdl.append({phase, std::move(bytes), tableName, isCreateTable});
                }
            }
            if (task.report) task.report({total, 0, TaskUnit::Items, "正在导出达梦 Schema"});
        }
        close(task.cancel);
        opened = false;
    }

    QVector<QPair<QString, QString>> fkEdges;
    if (withData || !inlineFkEdges.isEmpty()) {
        fkEdges = inlineFkEdges;
        if (withData) {
            const auto dbEdges = readDamengFkEdges(db, schema, task.cancel);
            for (const auto& e : dbEdges)
                fkEdges.append(e);
        }
    }

    // Emit pre-data DDL in strict dependency phase order, topologically sorting CREATE TABLE entries by FK edges.
    const QVector<DamengDdlPhase> emitOrder = {
        DamengDdlPhase::Sequence,
        DamengDdlPhase::TypeBase,
        DamengDdlPhase::TypeCollection,
        DamengDdlPhase::Table,
        DamengDdlPhase::IndexOrConstraint,
        DamengDdlPhase::View,
        DamengDdlPhase::Synonym,
        DamengDdlPhase::TypeBody,
        DamengDdlPhase::Routine,
        DamengDdlPhase::PackageSpec,
        DamengDdlPhase::PackageBody,
        DamengDdlPhase::Other,
        DamengDdlPhase::DeferredPostData,
    };
    for (const auto phase : emitOrder) {
        if (phase == DamengDdlPhase::Table) {
            QStringList createTableNames;
            QVector<int> createIndices;
            QVector<int> otherTableIndices;
            for (int i = 0; i < collectedDdl.size(); ++i) {
                if (collectedDdl[i].phase != phase) continue;
                if (collectedDdl[i].isCreateTable && !collectedDdl[i].tableName.isEmpty()) {
                    createTableNames << collectedDdl[i].tableName;
                    createIndices.append(i);
                } else {
                    otherTableIndices.append(i);
                }
            }
            if (!createTableNames.isEmpty()) {
                QHash<QString, QVector<int>> idxByTable;
                for (const int ci : createIndices)
                    idxByTable[collectedDdl[ci].tableName].append(ci);
                QStringList sortedUnique = idxByTable.keys();
                sortedUnique.sort(Qt::CaseSensitive);
                const QStringList orderedTableNames = orderTablesByForeignKeys(sortedUnique, fkEdges);
                for (const QString& tName : orderedTableNames) {
                    for (const int ci : idxByTable.value(tName))
                        write(collectedDdl[ci].sql);
                }
            }
            for (const int oi : otherTableIndices)
                write(collectedDdl[oi].sql);
        } else {
            for (const auto& entry : std::as_const(collectedDdl)) {
                if (entry.phase == phase)
                    write(entry.sql);
            }
        }
    }

    if (withData) {
        const QStringList baseTables = readDamengBaseTables(db, schema, task.cancel);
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
            writeDamengTableData(db, schema, tableName, ddlIdentityTables, tableWhere, options.omitSchemaQualifier, task, write);
        }
    }

    for (const auto& bytes : std::as_const(mviewDdl))
        write(bytes);
    if (!deferredDdl.isEmpty()) {
        if (withData)
            write("-- Deferred foreign keys and triggers\n");
        for (const auto& bytes : std::as_const(deferredDdl))
            write(bytes);
    }
    for (const auto& bytes : std::as_const(grantDdl))
        write(bytes);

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
