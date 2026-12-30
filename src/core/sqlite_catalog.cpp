// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlite_catalog.hpp"

#include "quesail/catalog_filter.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/sql.hpp"
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

QString quoteSqliteIdent(QString name) {
    name.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + name + QLatin1Char('"');
}

QString quoteSqliteText(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString unquoteSqliteIdent(const QString &raw) {
    const QString s = raw.trimmed();
    if (s.size() >= 2) {
        const QChar first = s.front();
        const QChar last = s.back();
        if (first == QLatin1Char('"') && last == QLatin1Char('"')) {
            QString inner = s.mid(1, int(s.size()) - 2);
            inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return inner;
        }
        if (first == QLatin1Char('`') && last == QLatin1Char('`')) {
            QString inner = s.mid(1, int(s.size()) - 2);
            inner.replace(QStringLiteral("``"), QStringLiteral("`"));
            return inner;
        }
        if (first == QLatin1Char('[') && last == QLatin1Char(']'))
            return s.mid(1, int(s.size()) - 2);
    }
    return s;
}

QString sqlitePragmaTableXinfo(const QString &tableExpr, const QString &schema) {
    if (schema.compare(QLatin1String("main"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("pragma_table_xinfo(%1)").arg(tableExpr);
    return QStringLiteral("pragma_table_xinfo(%1,%2)").arg(tableExpr, quoteSqliteText(schema));
}

struct ParsedTriggerDdl {
    QString event; // INSERT / UPDATE / DELETE
    QStringList updateOfColumns;
    QByteArray whenClause;
    QVector<QByteArray> bodyStatements;
};

ParsedTriggerDdl parseSqliteTriggerDdl(const QString &ddl) {
    ParsedTriggerDdl out;
    const QByteArray bytes = ddl.toUtf8();
    const std::string_view view(bytes.constData(), std::size_t(bytes.size()));
    const auto lex = quesail::sql::lex(view, quesail::sql::Dialect::SQLite);
    QVector<quesail::sql::Token> toks;
    toks.reserve(int(lex.tokens.size()));
    for (std::size_t i = 0; i < lex.tokens.size(); ++i) {
        if (lex.tokens[i].kind != quesail::sql::TokenKind::Comment)
            toks.push_back(lex.tokens[i]);
    }
    auto tokText = [&](const quesail::sql::Token &t) {
        return QString::fromUtf8(bytes.constData() + int(t.begin), int(t.end - t.begin));
    };
    auto tokUpper = [&](const quesail::sql::Token &t) {
        return t.kind == quesail::sql::TokenKind::Word ? tokText(t).toUpper() : QString{};
    };

    int onIdx = -1;
    int beginIdx = -1;
    int whenIdx = -1;
    int depth = 0;
    for (int i = 0; i < int(toks.size()); ++i) {
        const auto &t = toks.at(i);
        const QString u = tokUpper(t);
        if (t.kind == quesail::sql::TokenKind::Symbol && t.end - t.begin == 1) {
            const char ch = bytes.at(int(t.begin));
            if (ch == '(') ++depth;
            else if (ch == ')' && depth > 0) --depth;
        }
        if (depth != 0) continue;
        if (out.event.isEmpty() && (u == QLatin1String("INSERT") || u == QLatin1String("UPDATE") || u == QLatin1String("DELETE"))) {
            out.event = u;
            if (u == QLatin1String("UPDATE") && i + 1 < int(toks.size()) && tokUpper(toks.at(i + 1)) == QLatin1String("OF")) {
                int j = i + 2;
                while (j < int(toks.size()) && tokUpper(toks.at(j)) != QLatin1String("ON")) {
                    const auto &colTok = toks.at(j);
                    if (colTok.kind == quesail::sql::TokenKind::Word || colTok.kind == quesail::sql::TokenKind::Identifier)
                        out.updateOfColumns.push_back(unquoteSqliteIdent(tokText(colTok)));
                    ++j;
                }
            }
        } else if (onIdx < 0 && u == QLatin1String("ON")) {
            onIdx = i;
        } else if (beginIdx < 0 && u == QLatin1String("WHEN")) {
            whenIdx = i;
        } else if (beginIdx < 0 && u == QLatin1String("BEGIN")) {
            beginIdx = i;
            break;
        }
    }

    if (whenIdx >= 0 && beginIdx > whenIdx + 1) {
        const std::size_t wb = toks.at(whenIdx + 1).begin;
        const std::size_t we = toks.at(beginIdx - 1).end;
        if (we > wb)
            out.whenClause = bytes.mid(int(wb), int(we - wb));
    }

    if (beginIdx >= 0) {
        int endIdx = -1;
        for (int i = int(toks.size()) - 1; i > beginIdx; --i) {
            if (tokUpper(toks.at(i)) == QLatin1String("END")) {
                endIdx = i;
                break;
            }
        }
        if (endIdx > beginIdx + 1) {
            int stmtStartIdx = beginIdx + 1;
            int paren = 0;
            for (int i = beginIdx + 1; i < endIdx; ++i) {
                const auto &t = toks.at(i);
                const bool isSym = (t.kind == quesail::sql::TokenKind::Symbol && t.end - t.begin == 1);
                const char ch = isSym ? bytes.at(int(t.begin)) : '\0';
                if (ch == '(') { ++paren; continue; }
                if (ch == ')' && paren > 0) { --paren; continue; }
                if (paren == 0 && ch == ';') {
                    if (i > stmtStartIdx) {
                        const std::size_t sb = toks.at(stmtStartIdx).begin;
                        const std::size_t se = toks.at(i - 1).end;
                        if (se > sb)
                            out.bodyStatements.push_back(bytes.mid(int(sb), int(se - sb)));
                    }
                    stmtStartIdx = i + 1;
                }
            }
            if (stmtStartIdx < endIdx) {
                const std::size_t sb = toks.at(stmtStartIdx).begin;
                const std::size_t se = toks.at(endIdx - 1).end;
                if (se > sb)
                    out.bodyStatements.push_back(bytes.mid(int(sb), int(se - sb)));
            }
        }
    }
    return out;
}

QString checkTriggerRowRefs(const QByteArray &fragment,
                            const QSet<QString> &colSet,
                            bool isBaseTable,
                            const QString &event) {
    if (fragment.isEmpty() || colSet.isEmpty())
        return {};
    const std::string_view view(fragment.constData(), std::size_t(fragment.size()));
    const auto lex = quesail::sql::lex(view, quesail::sql::Dialect::SQLite);
    QVector<quesail::sql::Token> toks;
    toks.reserve(int(lex.tokens.size()));
    for (std::size_t i = 0; i < lex.tokens.size(); ++i) {
        if (lex.tokens[i].kind != quesail::sql::TokenKind::Comment)
            toks.push_back(lex.tokens[i]);
    }
    auto tokText = [&](const quesail::sql::Token &t) {
        return QString::fromUtf8(fragment.constData() + int(t.begin), int(t.end - t.begin));
    };
    auto isDot = [&](const quesail::sql::Token &t) {
        return t.kind == quesail::sql::TokenKind::Symbol && t.end - t.begin == 1 &&
               fragment.at(int(t.begin)) == '.';
    };
    for (int i = 0; i + 2 < int(toks.size()); ++i) {
        if (i > 0 && isDot(toks.at(i - 1))) continue;
        const auto &q = toks.at(i);
        if (q.kind != quesail::sql::TokenKind::Word) continue;
        const QString qu = tokText(q).toUpper();
        if (qu != QLatin1String("NEW") && qu != QLatin1String("OLD")) continue;
        if (!isDot(toks.at(i + 1))) continue;
        const auto &colTok = toks.at(i + 2);
        if (colTok.kind != quesail::sql::TokenKind::Word && colTok.kind != quesail::sql::TokenKind::Identifier) continue;
        if (qu == QLatin1String("NEW") && event == QLatin1String("DELETE"))
            return QStringLiteral("no such column: NEW.%1").arg(unquoteSqliteIdent(tokText(colTok)));
        if (qu == QLatin1String("OLD") && event == QLatin1String("INSERT"))
            return QStringLiteral("no such column: OLD.%1").arg(unquoteSqliteIdent(tokText(colTok)));
        const QString colName = unquoteSqliteIdent(tokText(colTok));
        const QString colLower = colName.toLower();
        if (isBaseTable && (colLower == QLatin1String("rowid") || colLower == QLatin1String("_rowid_") || colLower == QLatin1String("oid")))
            continue;
        if (!colSet.contains(colLower))
            return QStringLiteral("no such column: %1.%2").arg(qu, colName);
    }
    return {};
}

QByteArray sanitizeTriggerStatementForExplain(const QByteArray &stmt) {
    const std::string_view view(stmt.constData(), std::size_t(stmt.size()));
    const auto lex = quesail::sql::lex(view, quesail::sql::Dialect::SQLite);
    QVector<quesail::sql::Token> toks;
    toks.reserve(int(lex.tokens.size()));
    for (std::size_t i = 0; i < lex.tokens.size(); ++i) {
        if (lex.tokens[i].kind != quesail::sql::TokenKind::Comment)
            toks.push_back(lex.tokens[i]);
    }
    auto tokText = [&](const quesail::sql::Token &t) {
        return QString::fromUtf8(stmt.constData() + int(t.begin), int(t.end - t.begin));
    };
    auto isDot = [&](const quesail::sql::Token &t) {
        return t.kind == quesail::sql::TokenKind::Symbol && t.end - t.begin == 1 &&
               stmt.at(int(t.begin)) == '.';
    };
    auto isParen = [&](const quesail::sql::Token &t, char ch) {
        return t.kind == quesail::sql::TokenKind::Symbol && t.end - t.begin == 1 &&
               stmt.at(int(t.begin)) == ch;
    };

    struct Span { int begin; int end; };
    QVector<Span> replacements;
    for (int i = 0; i < int(toks.size()); ++i) {
        const auto &t = toks.at(i);
        if (t.kind != quesail::sql::TokenKind::Word) continue;
        const QString u = tokText(t).toUpper();
        if (u == QLatin1String("RAISE") && i + 1 < int(toks.size()) && isParen(toks.at(i + 1), '(')) {
            int depth = 0;
            int closeIdx = -1;
            for (int j = i + 1; j < int(toks.size()); ++j) {
                if (isParen(toks.at(j), '(')) ++depth;
                else if (isParen(toks.at(j), ')')) {
                    if (--depth == 0) { closeIdx = j; break; }
                }
            }
            if (closeIdx > i) {
                replacements.push_back(Span{int(t.begin), int(toks.at(closeIdx).end)});
                i = closeIdx;
                continue;
            }
        }
        if ((u == QLatin1String("NEW") || u == QLatin1String("OLD")) &&
            !(i > 0 && isDot(toks.at(i - 1))) &&
            i + 2 < int(toks.size()) && isDot(toks.at(i + 1)) &&
            (toks.at(i + 2).kind == quesail::sql::TokenKind::Word ||
             toks.at(i + 2).kind == quesail::sql::TokenKind::Identifier)) {
            replacements.push_back(Span{int(t.begin), int(toks.at(i + 2).end)});
            i += 2;
        }
    }
    if (replacements.isEmpty())
        return stmt;
    QByteArray out;
    int pos = 0;
    for (int i = 0; i < int(replacements.size()); ++i) {
        const Span sp = replacements.at(i);
        out.append(stmt.constData() + pos, sp.begin - pos);
        out.append("NULL");
        pos = sp.end;
    }
    out.append(stmt.constData() + pos, int(stmt.size()) - pos);
    return out;
}

void markTriggerInvalid(CatalogNode &node, const QString &err) {
    node.tableProperties[QStringLiteral("objectStatus")] = QStringLiteral("INVALID");
    node.tableProperties[QStringLiteral("invalidReason")] = err;
    node.tableProperties[QStringLiteral("triggerStatus")] = QStringLiteral("无效");
    node.detail = node.key + QStringLiteral(" · ") + quesail::trText(QStringLiteral("无效")) + QStringLiteral(" · ") + err;
}

void markTriggerValid(CatalogNode &node) {
    node.tableProperties[QStringLiteral("objectStatus")] = QStringLiteral("VALID");
}

QueryResult executeSoft(Database &db,
                        const QString &sql,
                        const QueryLimits &limits,
                        const Cancellation &cancel) {
    try {
        return db.execute(sql, limits, cancel);
    } catch (const std::exception &e) {
        QueryResult r;
        r.cancelled = cancel && cancel->load();
        if (!r.cancelled)
            r.error = QString::fromUtf8(e.what());
        return r;
    }
}

QString effectiveSqliteSchema(const CatalogNode &parent) {
    const QString s = parent.schema.trimmed();
    return s.isEmpty() ? QStringLiteral("main") : s;
}

CatalogNode makeSqliteChild(const CatalogNode &parent,
                            const QString &kind,
                            const QString &name,
                            bool hasChildren,
                            const QString &detail = {}) {
    CatalogNode node;
    node.kind = kind;
    node.name = name;
    if (kind == QLatin1String("database")) {
        node.database = name;
        node.schema = name;
        node.object.clear();
    } else {
        node.object = name;
        node.database = parent.database;
        node.schema = parent.schema;
    }
    node.expandable = hasChildren;
    node.detail = detail;
    return node;
}

} // namespace

bool isSqliteVirtualShadowTable(const QString &tableName, const QSet<QString> &virtualBases) {
    static const QStringList kSuffixes = {
        QStringLiteral("_data"), QStringLiteral("_idx"), QStringLiteral("_content"),
        QStringLiteral("_docsize"), QStringLiteral("_config"), QStringLiteral("_segments"),
        QStringLiteral("_segdir"), QStringLiteral("_stat"),
        QStringLiteral("_node"), QStringLiteral("_parent"), QStringLiteral("_rowid")
    };
    const QString lower = tableName.toLower();
    for (auto it = virtualBases.cbegin(); it != virtualBases.cend(); ++it) {
        const QString base = it->toLower();
        for (int s = 0; s < int(kSuffixes.size()); ++s) {
            if (lower == base + kSuffixes.at(s))
                return true;
        }
    }
    return false;
}

QString detectSqliteVirtualModule(const QString &createSql) {
    static const QRegularExpression kVtabRe(
        QStringLiteral("^\\s*CREATE\\s+VIRTUAL\\s+TABLE\\b.*?\\bUSING\\s+([A-Za-z_][A-Za-z0-9_]*)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const auto m = kVtabRe.match(createSql);
    return m.hasMatch() ? m.captured(1).toUpper() : QString{};
}

void loadSqliteConnectionDatabases(Database &db,
                                   const CatalogNode &parent,
                                   CatalogResult &out,
                                   const Cancellation &cancel) {
    auto addDb = [&](const QString &alias, const QString &detail) {
        auto node = makeSqliteChild(parent, QStringLiteral("database"), alias, true, detail);
        node.schema = alias;
        out.nodes << std::move(node);
    };

    const auto res = db.execute(QStringLiteral("PRAGMA database_list"), {64, 1024 * 1024, 65536}, cancel);
    if (res.cancelled || (cancel && cancel->load())) {
        out.cancelled = true;
        return;
    }
    if (!res.error.isEmpty() || res.rows.isEmpty()) {
        addDb(QStringLiteral("main"), QString{});
        return;
    }

    QVector<QStringList> rows;
    rows.reserve(int(res.rows.size()));
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto &row = res.rows.at(i);
        rows.push_back(QStringList{
            row.value(0).toString(), row.value(1).toString(), row.value(2).toString()
        });
    }
    const auto attached = parseSqliteDatabaseListRows(rows);
    bool addedMain = false;
    for (int i = 0; i < int(attached.size()); ++i) {
        const auto &entry = attached.at(i);
        if (entry.alias.compare(QLatin1String("main"), Qt::CaseInsensitive) == 0) {
            addDb(QStringLiteral("main"), QString{});
            addedMain = true;
            break;
        }
    }
    if (!addedMain)
        addDb(QStringLiteral("main"), QString{});

    for (int i = 0; i < int(attached.size()); ++i) {
        const auto &entry = attached.at(i);
        if (entry.alias.compare(QLatin1String("main"), Qt::CaseInsensitive) == 0)
            continue;
        if (entry.alias.compare(QLatin1String("temp"), Qt::CaseInsensitive) == 0 && entry.filePath.trimmed().isEmpty())
            continue;
        const QString detail = entry.filePath.trimmed().isEmpty()
                                   ? QString{}
                                   : QFileInfo(entry.filePath).fileName();
        addDb(entry.alias, detail);
    }
}

void loadSqliteSchemaTables(Database &db,
                            const CatalogNode &parent,
                            int objectLimit,
                            CatalogResult &out,
                            const Cancellation &cancel) {
    const QString schema = effectiveSqliteSchema(parent);
    const QString sql =
        QStringLiteral("SELECT name, sql FROM %1.sqlite_schema WHERE type='table' "
                       "AND name NOT LIKE 'sqlite_%'%2 ORDER BY name")
            .arg(quoteSqliteIdent(schema),
                 catalogFilterSqlClause(DatabaseKind::SQLite, QStringLiteral("name"), parent));
    const auto rows = db.execute(sql, {objectLimit, 16 * 1024 * 1024, 256 * 1024}, cancel);
    if (!rows.error.isEmpty())
        throw std::runtime_error(rows.error.toStdString());
    out.cancelled = rows.cancelled || (cancel && cancel->load());
    out.truncated = rows.truncated || rows.cellTruncated;
    if (out.cancelled)
        return;

    struct TableEntry { QString name; QString virtualModule; };
    QVector<TableEntry> entries;
    entries.reserve(int(rows.rows.size()));
    QSet<QString> virtualBases;
    for (int i = 0; i < int(rows.rows.size()); ++i) {
        const auto &row = rows.rows.at(i);
        const QString name = row.value(0).toString();
        const QString module = detectSqliteVirtualModule(row.value(1).toString());
        if (!module.isEmpty())
            virtualBases.insert(name);
        entries.push_back(TableEntry{name, module});
    }

    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &entry = entries.at(i);
        if (isSqliteVirtualShadowTable(entry.name, virtualBases))
            continue;
        auto node = makeSqliteChild(parent, QStringLiteral("table"), entry.name, true, entry.virtualModule);
        if (node.database.isEmpty())
            node.database = schema;
        node.schema = schema;
        if (!entry.virtualModule.isEmpty()) {
            node.tableProperties.insert(QStringLiteral("sqliteVirtualTable"), true);
            node.tableProperties.insert(QStringLiteral("sqliteVirtualModule"), entry.virtualModule);
        }
        out.nodes << std::move(node);
    }
}

void loadSqliteSchemaViews(Database &db,
                           const CatalogNode &parent,
                           int objectLimit,
                           CatalogResult &out,
                           const Cancellation &cancel) {
    const QString schema = effectiveSqliteSchema(parent);
    const QString qSchema = quoteSqliteIdent(schema);
    const QString sql =
        QStringLiteral("SELECT name, sql, rowid FROM %1.sqlite_schema WHERE type='view' "
                       "AND name NOT LIKE 'sqlite_%'%2 ORDER BY name")
            .arg(qSchema,
                 catalogFilterSqlClause(DatabaseKind::SQLite, QStringLiteral("name"), parent));
    const auto definitions = db.execute(sql, {objectLimit, 16 * 1024 * 1024, 256 * 1024}, cancel);
    if (!definitions.error.isEmpty())
        throw std::runtime_error(definitions.error.toStdString());
    out.cancelled = definitions.cancelled || (cancel && cancel->load());
    out.truncated = definitions.truncated || definitions.cellTruncated;
    if (out.cancelled)
        return;

    const auto version = db.execute(
        QStringLiteral("PRAGMA %1.schema_version").arg(qSchema), {2, 4096, 256}, cancel);
    const bool verified = version.error.isEmpty() && !version.cancelled &&
                          !version.truncated && version.rows.size() == 1 &&
                          !version.rows.front().value(0).isNull();
    QElapsedTimer validateTimer;
    validateTimer.start();
    constexpr int kMaxValidatedViews = 256;
    for (int i = 0; i < int(definitions.rows.size()); ++i) {
        const auto &row = definitions.rows.at(i);
        auto view = makeSqliteChild(parent, QStringLiteral("view"), row.value(0).toString(), true);
        if (view.database.isEmpty())
            view.database = schema;
        view.schema = schema;
        if (verified && !definitions.cellTruncated && !row.value(1).toString().isEmpty()) {
            view.key = row.value(2).toString();
            view.tableProperties.insert(QStringLiteral("sqliteViewDefinition"), row.value(1));
            view.tableProperties.insert(QStringLiteral("sqliteViewSchemaVersion"), version.rows.front().value(0));
        }
        if (i < kMaxValidatedViews && validateTimer.elapsed() < 2000 && !(cancel && cancel->load())) {
            const QString err = validateSqliteView(db, schema, view.name, cancel);
            if (cancel && cancel->load()) {
                out.cancelled = true;
                return;
            }
            if (!err.isEmpty()) {
                view.tableProperties.insert(QStringLiteral("objectStatus"), QStringLiteral("INVALID"));
                view.tableProperties.insert(QStringLiteral("invalidReason"), err);
                view.detail = quesail::trText(QStringLiteral("无效")) + QStringLiteral(" · ") + err;
            } else {
                view.tableProperties.insert(QStringLiteral("objectStatus"), QStringLiteral("VALID"));
            }
        }
        out.nodes << std::move(view);
    }
}

void collectSqliteMetadataColumns(Database &db,
                                  const QString &schema,
                                  bool includeSystemObjects,
                                  const QMap<QPair<QString, QString>, int> &relations,
                                  QVector<MetadataObject> &objects,
                                  QHash<int, QVector<QPair<int, QString>>> &sqlitePks,
                                  bool &columnsComplete,
                                  const Cancellation &cancel) {
    const QString effective = schema.trimmed().isEmpty() ? QStringLiteral("main") : schema.trimmed();
    const QString qSchema = quoteSqliteIdent(effective);
    const QString litSchema = quoteSqliteText(effective);
    const QString userTables = includeSystemObjects ? QString{} : QStringLiteral(" AND substr(lower(m.name),1,7)<>'sqlite_'");
    const QString tableSql =
        QStringLiteral("SELECT %1,m.name,c.cid+1,c.name,c.type,"
                       "CASE WHEN c.\"notnull\"=1 AND c.hidden=0 THEN 1 ELSE 0 END,c.pk "
                       "FROM %2.sqlite_schema m JOIN %3 c WHERE m.type='table'%4 ORDER BY m.name,c.cid")
            .arg(litSchema, qSchema, sqlitePragmaTableXinfo(QStringLiteral("m.name"), effective), userTables);
    const auto tblRes = db.execute(tableSql, {50000, 8 * 1024 * 1024, 4096}, cancel);
    if (tblRes.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("metadata refresh cancelled");
    if (!tblRes.error.isEmpty())
        throw std::runtime_error(tblRes.error.toStdString());
    columnsComplete = !tblRes.truncated && !tblRes.cellTruncated;
    for (int i = 0; i < int(tblRes.rows.size()); ++i) {
        const auto &row = tblRes.rows.at(i);
        const auto found = relations.constFind({row.value(0).toString(), row.value(1).toString()});
        if (found == relations.cend()) continue;
        MetadataColumn col{row.value(3).toString(), row.value(4).toString(), {}, row.value(2).toInt()};
        if (row.size() > 5 && !row.value(5).isNull())
            setMetadataColumnNullability(col, row.value(5).toInt() == 1, objects[*found].kind == QLatin1String("table"));
        if (row.size() > 6 && objects[*found].kind == QLatin1String("table")) {
            const int pkPos = row.value(6).toInt();
            if (pkPos > 0) sqlitePks[*found].push_back({pkPos, col.name});
        }
        objects[*found].columns << std::move(col);
    }

    const bool hasViews = std::any_of(objects.cbegin(), objects.cend(), [](const MetadataObject &obj) {
        return obj.kind == QLatin1String("view");
    });
    if (!hasViews)
        return;

    const QString viewBulkSql =
        QStringLiteral("SELECT %1,m.name,c.cid+1,c.name,c.type "
                       "FROM %2.sqlite_schema m JOIN %3 c WHERE m.type='view'%4 ORDER BY m.name,c.cid")
            .arg(litSchema, qSchema, sqlitePragmaTableXinfo(QStringLiteral("m.name"), effective), userTables);
    const auto viewRes = executeSoft(db, viewBulkSql, {50000, 8 * 1024 * 1024, 4096}, cancel);
    if (viewRes.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("metadata refresh cancelled");
    if (viewRes.error.isEmpty()) {
        columnsComplete = columnsComplete && !viewRes.truncated && !viewRes.cellTruncated;
        for (int i = 0; i < int(viewRes.rows.size()); ++i) {
            const auto &row = viewRes.rows.at(i);
            const auto found = relations.constFind({row.value(0).toString(), row.value(1).toString()});
            if (found == relations.cend()) continue;
            MetadataColumn col{row.value(3).toString(), row.value(4).toString(), {}, row.value(2).toInt()};
            objects[*found].columns << std::move(col);
        }
        return;
    }

    // One or more views are broken (e.g. a base table was dropped). Query each view
    // individually so valid tables and valid views still expose full column metadata.
    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < int(objects.size()); ++i) {
        if (objects.at(i).kind != QLatin1String("view")) continue;
        if ((cancel && cancel->load()) || timer.elapsed() >= 5000) break;
        const QString perViewSql =
            QStringLiteral("SELECT c.cid+1,c.name,c.type FROM %1 c ORDER BY c.cid")
                .arg(sqlitePragmaTableXinfo(quoteSqliteText(objects.at(i).name), effective));
        const auto perRes = executeSoft(db, perViewSql, {4096, 1024 * 1024, 4096}, cancel);
        if (perRes.cancelled || (cancel && cancel->load()))
            throw std::runtime_error("metadata refresh cancelled");
        if (!perRes.error.isEmpty()) continue;
        if (perRes.truncated || perRes.cellTruncated) columnsComplete = false;
        for (int r = 0; r < int(perRes.rows.size()); ++r) {
            const auto &row = perRes.rows.at(r);
            MetadataColumn col{row.value(1).toString(), row.value(2).toString(), {}, row.value(0).toInt()};
            objects[i].columns << std::move(col);
        }
    }
}

QString validateSqliteView(Database &db,
                           const QString &schema,
                           const QString &viewName,
                           const Cancellation &cancel) {
    const QString effective = schema.trimmed().isEmpty() ? QStringLiteral("main") : schema.trimmed();
    const QString sql = QStringLiteral("EXPLAIN SELECT * FROM %1.%2 LIMIT 0")
                            .arg(quoteSqliteIdent(effective), quoteSqliteIdent(viewName));
    const auto res = executeSoft(db, sql, {64, 65536, 4096}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        return {};
    return res.error.trimmed();
}

void validateSqliteTriggerNodes(Database &db,
                                const QString &schema,
                                QVector<CatalogNode> &nodes,
                                const QStringList &ddls,
                                const Cancellation &cancel) {
    if (nodes.isEmpty() || (cancel && cancel->load()))
        return;
    const QString effective = schema.trimmed().isEmpty() ? QStringLiteral("main") : schema.trimmed();
    const QString qSchema = quoteSqliteIdent(effective);
    QElapsedTimer timer;
    timer.start();
    constexpr int kMaxValidatedTriggers = 256;

    const auto relRes = db.execute(
        QStringLiteral("SELECT name, type FROM %1.sqlite_schema WHERE type IN ('table','view')").arg(qSchema),
        {10000, 2 * 1024 * 1024, 4096}, cancel);
    if (relRes.cancelled || (cancel && cancel->load()) || !relRes.error.isEmpty())
        return;
    QHash<QString, QString> relTypeByLower;
    QHash<QString, QString> relActualNameByLower;
    for (int i = 0; i < int(relRes.rows.size()); ++i) {
        const QString name = relRes.rows.at(i).value(0).toString();
        const QString type = relRes.rows.at(i).value(1).toString().toLower();
        const QString lower = name.toLower();
        relTypeByLower.insert(lower, type);
        relActualNameByLower.insert(lower, name);
    }

    struct TargetInfo {
        bool loaded = false;
        QSet<QString> colsLower;
        QString firstUpdatableCol;
    };
    QHash<QString, TargetInfo> colCache;
    auto getTargetCols = [&](const QString &tblName) -> const TargetInfo & {
        const QString lower = tblName.toLower();
        auto it = colCache.find(lower);
        if (it != colCache.end()) return it.value();
        TargetInfo info;
        info.loaded = true;
        const auto cr = executeSoft(db,
            QStringLiteral("SELECT name, hidden FROM %1").arg(sqlitePragmaTableXinfo(quoteSqliteText(tblName), effective)),
            {4096, 1024 * 1024, 4096}, cancel);
        if (cr.error.isEmpty() && !cr.cancelled) {
            for (int r = 0; r < int(cr.rows.size()); ++r) {
                const QString col = cr.rows.at(r).value(0).toString();
                const int hidden = cr.rows.at(r).value(1).toInt();
                info.colsLower.insert(col.toLower());
                if (hidden == 0 && info.firstUpdatableCol.isEmpty())
                    info.firstUpdatableCol = col;
            }
        }
        return colCache.insert(lower, std::move(info)).value();
    };

    QHash<QString, QString> viewErrCache;
    auto getViewErr = [&](const QString &viewName) -> QString {
        const QString lower = viewName.toLower();
        auto it = viewErrCache.constFind(lower);
        if (it != viewErrCache.cend()) return it.value();
        const QString err = validateSqliteView(db, effective, viewName, cancel);
        viewErrCache.insert(lower, err);
        return err;
    };

    const int count = qMin(int(nodes.size()), kMaxValidatedTriggers);
    QVector<ParsedTriggerDdl> parsed(count);
    QHash<QString, QVector<int>> groups;
    for (int i = 0; i < count; ++i) {
        if ((cancel && cancel->load()) || timer.elapsed() >= 2000) return;
        const QString ddl = i < int(ddls.size()) ? ddls.at(i) : QString{};
        parsed[i] = parseSqliteTriggerDdl(ddl);
        const QString target = nodes.at(i).key;
        const QString targetLower = target.toLower();
        const auto relIt = relTypeByLower.constFind(targetLower);
        if (relIt == relTypeByLower.cend()) {
            markTriggerInvalid(nodes[i], quesail::trText(QStringLiteral("目标对象不存在")));
            continue;
        }
        if (relIt.value() == QLatin1String("view")) {
            const QString viewErr = getViewErr(relActualNameByLower.value(targetLower, target));
            if (cancel && cancel->load()) return;
            if (!viewErr.isEmpty()) {
                markTriggerInvalid(nodes[i], viewErr);
                continue;
            }
        }
        const QString event = parsed.at(i).event;
        if (event.isEmpty()) {
            markTriggerValid(nodes[i]);
            continue;
        }
        groups[targetLower + QLatin1Char('\n') + event].push_back(i);
    }

    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        if ((cancel && cancel->load()) || timer.elapsed() >= 2000) return;
        const auto &idxs = it.value();
        if (idxs.isEmpty()) continue;
        const int sep = it.key().indexOf(QLatin1Char('\n'));
        const QString targetLower = it.key().left(sep);
        const QString event = it.key().mid(sep + 1);
        const QString targetName = relActualNameByLower.value(targetLower, nodes.at(idxs.front()).key);
        const bool isBaseTable = relTypeByLower.value(targetLower) == QLatin1String("table");
        const QString qTarget = qSchema + QLatin1Char('.') + quoteSqliteIdent(targetName);

        const TargetInfo &tInfo = getTargetCols(targetName);
        if (cancel && cancel->load()) return;

        // Check UPDATE OF columns before running the group probe.
        QString probeSql;
        if (event == QLatin1String("INSERT")) {
            probeSql = QStringLiteral("EXPLAIN INSERT INTO %1 DEFAULT VALUES").arg(qTarget);
        } else if (event == QLatin1String("DELETE")) {
            probeSql = QStringLiteral("EXPLAIN DELETE FROM %1 WHERE 0").arg(qTarget);
        } else if (event == QLatin1String("UPDATE")) {
            const QString col = tInfo.firstUpdatableCol;
            if (!col.isEmpty()) {
                const QString qCol = quoteSqliteIdent(col);
                probeSql = QStringLiteral("EXPLAIN UPDATE %1 SET %2 = %2 WHERE 0").arg(qTarget, qCol);
            }
        }

        QString groupErr;
        if (!probeSql.isEmpty()) {
            const auto gr = executeSoft(db, probeSql, {64, 65536, 4096}, cancel);
            if (gr.cancelled || (cancel && cancel->load())) return;
            groupErr = gr.error.trimmed();
        }

        auto checkSingleTrigger = [&](int idx) -> QString {
            const auto &p = parsed.at(idx);
            for (int c = 0; c < int(p.updateOfColumns.size()); ++c) {
                const QString col = p.updateOfColumns.at(c);
                if (!tInfo.colsLower.isEmpty() && !tInfo.colsLower.contains(col.toLower()))
                    return QStringLiteral("no such column: %1").arg(col);
            }
            QString refErr = checkTriggerRowRefs(p.whenClause, tInfo.colsLower, isBaseTable, event);
            if (!refErr.isEmpty()) return refErr;
            for (int s = 0; s < int(p.bodyStatements.size()); ++s) {
                if ((cancel && cancel->load()) || timer.elapsed() >= 2000) return {};
                const QByteArray &rawStmt = p.bodyStatements.at(s);
                refErr = checkTriggerRowRefs(rawStmt, tInfo.colsLower, isBaseTable, event);
                if (!refErr.isEmpty()) return refErr;
                const QByteArray sanitized = sanitizeTriggerStatementForExplain(rawStmt);
                const QString sql = QStringLiteral("EXPLAIN ") + QString::fromUtf8(sanitized);
                const auto sr = executeSoft(db, sql, {64, 65536, 4096}, cancel);
                if (sr.cancelled || (cancel && cancel->load())) return {};
                if (!sr.error.trimmed().isEmpty()) return sr.error.trimmed();
            }
            return {};
        };

        if (groupErr.isEmpty()) {
            for (int k = 0; k < int(idxs.size()); ++k) {
                const int idx = idxs.at(k);
                const auto &p = parsed.at(idx);
                QString colErr;
                for (int c = 0; c < int(p.updateOfColumns.size()); ++c) {
                    const QString col = p.updateOfColumns.at(c);
                    if (!tInfo.colsLower.isEmpty() && !tInfo.colsLower.contains(col.toLower())) {
                        colErr = QStringLiteral("no such column: %1").arg(col);
                        break;
                    }
                }
                if (!colErr.isEmpty()) markTriggerInvalid(nodes[idx], colErr);
                else markTriggerValid(nodes[idx]);
            }
        } else if (idxs.size() == 1) {
            markTriggerInvalid(nodes[idxs.front()], groupErr);
        } else {
            for (int k = 0; k < int(idxs.size()); ++k) {
                if ((cancel && cancel->load()) || timer.elapsed() >= 2000) return;
                const int idx = idxs.at(k);
                const QString err = checkSingleTrigger(idx);
                if (cancel && cancel->load()) return;
                if (!err.isEmpty()) markTriggerInvalid(nodes[idx], err);
                else markTriggerValid(nodes[idx]);
            }
        }
    }
}

QVector<SqliteInvalidObject> collectSqliteInvalidObjects(Database &db,
                                                         const QString &schema,
                                                         const Cancellation &cancel) {
    QVector<SqliteInvalidObject> out;
    QStringList schemas;
    if (!schema.trimmed().isEmpty()) {
        schemas.push_back(schema.trimmed());
    } else {
        const auto res = db.execute(QStringLiteral("PRAGMA database_list"), {64, 1024 * 1024, 65536}, cancel);
        if (res.cancelled || (cancel && cancel->load())) return out;
        if (res.error.isEmpty() && !res.rows.isEmpty()) {
            QVector<QStringList> rows;
            for (int i = 0; i < int(res.rows.size()); ++i) {
                const auto &row = res.rows.at(i);
                rows.push_back(QStringList{row.value(0).toString(), row.value(1).toString(), row.value(2).toString()});
            }
            const auto attached = parseSqliteDatabaseListRows(rows);
            for (int i = 0; i < int(attached.size()); ++i) {
                const auto &entry = attached.at(i);
                if (entry.alias.compare(QLatin1String("temp"), Qt::CaseInsensitive) == 0 && entry.filePath.trimmed().isEmpty())
                    continue;
                schemas.push_back(entry.alias);
            }
        }
        if (schemas.isEmpty())
            schemas.push_back(QStringLiteral("main"));
    }

    for (int s = 0; s < int(schemas.size()); ++s) {
        if (cancel && cancel->load()) return out;
        const QString sch = schemas.at(s);
        CatalogNode scope;
        scope.kind = QStringLiteral("views");
        scope.schema = sch;
        CatalogResult viewOut;
        loadSqliteSchemaViews(db, scope, 1000, viewOut, cancel);
        if (viewOut.cancelled || (cancel && cancel->load())) return out;
        for (int i = 0; i < int(viewOut.nodes.size()); ++i) {
            const auto &v = viewOut.nodes.at(i);
            if (catalogObjectHealth(v) != CatalogObjectHealth::Normal) {
                SqliteInvalidObject item;
                item.kind = QStringLiteral("view");
                item.schema = sch;
                item.name = v.name;
                item.error = v.tableProperties.value(QStringLiteral("invalidReason")).toString();
                out.push_back(std::move(item));
            }
        }

        const QString qSchema = quoteSqliteIdent(sch);
        const auto trRes = db.execute(
            QStringLiteral("SELECT name, tbl_name, COALESCE(sql, '') FROM %1.sqlite_schema "
                           "WHERE type='trigger' ORDER BY tbl_name, name").arg(qSchema),
            {1000, 8 * 1024 * 1024, 256 * 1024}, cancel);
        if (trRes.cancelled || (cancel && cancel->load())) return out;
        if (!trRes.error.isEmpty()) continue;
        QVector<CatalogNode> trigNodes;
        QStringList ddls;
        trigNodes.reserve(int(trRes.rows.size()));
        ddls.reserve(int(trRes.rows.size()));
        for (int i = 0; i < int(trRes.rows.size()); ++i) {
            const auto &row = trRes.rows.at(i);
            CatalogNode t;
            t.kind = QStringLiteral("trigger");
            t.schema = sch;
            t.name = t.object = row.value(0).toString();
            t.key = row.value(1).toString();
            t.expandable = false;
            trigNodes.push_back(std::move(t));
            ddls.push_back(row.value(2).toString());
        }
        validateSqliteTriggerNodes(db, sch, trigNodes, ddls, cancel);
        if (cancel && cancel->load()) return out;
        for (int i = 0; i < int(trigNodes.size()); ++i) {
            const auto &t = trigNodes.at(i);
            if (catalogObjectHealth(t) != CatalogObjectHealth::Normal) {
                SqliteInvalidObject item;
                item.kind = QStringLiteral("trigger");
                item.schema = sch;
                item.name = t.name;
                item.targetTable = t.key;
                item.error = t.tableProperties.value(QStringLiteral("invalidReason")).toString();
                out.push_back(std::move(item));
            }
        }
    }
    return out;
}

} // namespace quesail
