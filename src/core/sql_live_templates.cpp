// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_live_templates.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QSet>
#include <QSettings>

namespace quesail {
namespace {

constexpr const char *kCustomTemplatesKey = "editor/custom_sql_live_templates";
constexpr const char *kSettingsGroupKey = "editor/live_templates_settings";

struct GlobalState {
    QMutex mutex;
    QString storagePath;
    LiveTemplateKeywordCase keywordCase = LiveTemplateKeywordCase::Preserve;
};

GlobalState &globalState() {
    static GlobalState s;
    return s;
}

bool isIdentChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$') ||
           ch == QLatin1Char('`') || ch == QLatin1Char('"') || ch == QLatin1Char('[') || ch == QLatin1Char(']');
}

bool isWordChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

const QSet<QString> &sqlKeywordSet() {
    static const QSet<QString> kKeywords{
        QStringLiteral("ADD"), QStringLiteral("ALL"), QStringLiteral("ALTER"), QStringLiteral("ANALYZE"),
        QStringLiteral("AND"), QStringLiteral("APPLY"), QStringLiteral("AS"), QStringLiteral("ASC"),
        QStringLiteral("AUTO_INCREMENT"), QStringLiteral("AUTOINCREMENT"), QStringLiteral("BEGIN"),
        QStringLiteral("BIGINT"), QStringLiteral("BUFFERS"), QStringLiteral("BY"), QStringLiteral("CASE"),
        QStringLiteral("CHARSET"), QStringLiteral("COLLATE"), QStringLiteral("COLUMN"), QStringLiteral("CONFLICT"),
        QStringLiteral("CONSTRAINT"), QStringLiteral("COUNT"), QStringLiteral("CREATE"), QStringLiteral("CROSS"),
        QStringLiteral("DECLARE"), QStringLiteral("DEFAULT"), QStringLiteral("DELETE"), QStringLiteral("DESC"),
        QStringLiteral("DISTINCT"), QStringLiteral("DO"), QStringLiteral("DROP"), QStringLiteral("DUAL"),
        QStringLiteral("DUPLICATE"), QStringLiteral("ELSE"), QStringLiteral("END"), QStringLiteral("ENGINE"),
        QStringLiteral("EXCEPTION"), QStringLiteral("EXCLUDED"), QStringLiteral("EXPLAIN"), QStringLiteral("FETCH"),
        QStringLiteral("FIRST"), QStringLiteral("FROM"), QStringLiteral("FUNCTION"), QStringLiteral("GENERATED"),
        QStringLiteral("GROUP"), QStringLiteral("HAVING"), QStringLiteral("IDENTITY"), QStringLiteral("IN"),
        QStringLiteral("INDEX"), QStringLiteral("INNER"), QStringLiteral("INSERT"), QStringLiteral("INTEGER"),
        QStringLiteral("INTO"), QStringLiteral("IS"), QStringLiteral("JOIN"), QStringLiteral("KEY"),
        QStringLiteral("LANGUAGE"), QStringLiteral("LEFT"), QStringLiteral("LIMIT"), QStringLiteral("MATCHED"),
        QStringLiteral("MERGE"), QStringLiteral("NOCOUNT"), QStringLiteral("NOLOCK"), QStringLiteral("NOT"),
        QStringLiteral("NULL"), QStringLiteral("NUMBER"), QStringLiteral("NVARCHAR"), QStringLiteral("ON"),
        QStringLiteral("ONLY"), QStringLiteral("OPTIMIZE"), QStringLiteral("OR"), QStringLiteral("ORDER"),
        QStringLiteral("OTHERS"), QStringLiteral("OVER"), QStringLiteral("PACKAGE"), QStringLiteral("PARTITION"),
        QStringLiteral("PRAGMA"), QStringLiteral("PRIMARY"), QStringLiteral("PROCEDURE"), QStringLiteral("PROCESSLIST"),
        QStringLiteral("RAISE"), QStringLiteral("REPLACE"), QStringLiteral("RETURNING"), QStringLiteral("RETURNS"),
        QStringLiteral("RIGHT"), QStringLiteral("ROW_NUMBER"), QStringLiteral("ROWNUM"), QStringLiteral("ROWS"),
        QStringLiteral("SELECT"), QStringLiteral("SET"), QStringLiteral("SHOW"), QStringLiteral("STATE"),
        QStringLiteral("TABLE"), QStringLiteral("TABLES"), QStringLiteral("TEXT"), QStringLiteral("THEN"),
        QStringLiteral("TOP"), QStringLiteral("TRUNCATE"), QStringLiteral("UNION"), QStringLiteral("UPDATE"),
        QStringLiteral("USING"), QStringLiteral("VALUES"), QStringLiteral("VARCHAR"), QStringLiteral("VARCHAR2"),
        QStringLiteral("VOID"), QStringLiteral("WHEN"), QStringLiteral("WHERE"), QStringLiteral("WITH")
    };
    return kKeywords;
}

QByteArray readStorageFile(const QString &path) {
    if (path.isEmpty() || !QFileInfo::exists(path))
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

bool writeStorageFile(const QString &path, const QByteArray &data) {
    if (path.isEmpty())
        return false;
    const QDir dir = QFileInfo(path).dir();
    if (!dir.exists())
        dir.mkpath(QStringLiteral("."));
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (file.write(data) != data.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

QJsonObject settingsToJson(const SqlLiveTemplateSettings &s) {
    QJsonObject obj;
    obj.insert(QStringLiteral("liveTemplatesEnabled"), s.liveTemplatesEnabled);
    obj.insert(QStringLiteral("autoReplaceOnSpace"), s.autoReplaceOnSpace);
    obj.insert(QStringLiteral("followKeywordCase"), s.followKeywordCase);
    obj.insert(QStringLiteral("showInCompletion"), s.showInCompletion);
    return obj;
}

SqlLiveTemplateSettings settingsFromJson(const QJsonObject &obj) {
    SqlLiveTemplateSettings s;
    s.liveTemplatesEnabled = obj.value(QStringLiteral("liveTemplatesEnabled")).toBool(true);
    s.autoReplaceOnSpace = obj.value(QStringLiteral("autoReplaceOnSpace")).toBool(true);
    s.followKeywordCase = obj.value(QStringLiteral("followKeywordCase")).toBool(true);
    s.showInCompletion = obj.value(QStringLiteral("showInCompletion")).toBool(true);
    return s;
}

QVector<SqlLiveTemplate> parseLegacyTemplates(const QByteArray &raw) {
    if (raw.isEmpty())
        return {};
    return importLiveTemplatesJson(raw, nullptr);
}

bool isSameTemplateKey(const SqlLiveTemplate &a, const SqlLiveTemplate &b) {
    if (!a.id.isEmpty() && !b.id.isEmpty() && a.id == b.id)
        return true;
    return a.scopeKind == b.scopeKind &&
           a.scopeKey.compare(b.scopeKey, Qt::CaseInsensitive) == 0 &&
           a.trigger.compare(b.trigger, Qt::CaseInsensitive) == 0;
}

} // namespace

void setLiveTemplatesStoragePath(const QString &filePath) {
    GlobalState &st = globalState();
    QMutexLocker locker(&st.mutex);
    st.storagePath = filePath.trimmed();
}

QString liveTemplatesStoragePath() {
    GlobalState &st = globalState();
    QMutexLocker locker(&st.mutex);
    return st.storagePath;
}

void setLiveTemplateKeywordCase(LiveTemplateKeywordCase mode) {
    GlobalState &st = globalState();
    QMutexLocker locker(&st.mutex);
    st.keywordCase = mode;
}

LiveTemplateKeywordCase liveTemplateKeywordCase() {
    GlobalState &st = globalState();
    QMutexLocker locker(&st.mutex);
    return st.keywordCase;
}

SqlLiveTemplateSettings loadLiveTemplateSettings() {
    const QString path = liveTemplatesStoragePath();
    if (!path.isEmpty()) {
        const QByteArray raw = readStorageFile(path);
        if (!raw.isEmpty()) {
            const QJsonDocument doc = QJsonDocument::fromJson(raw);
            if (doc.isObject() && doc.object().contains(QStringLiteral("settings")))
                return settingsFromJson(doc.object().value(QStringLiteral("settings")).toObject());
        }
    }
    QSettings settings;
    const QByteArray raw = settings.value(QLatin1String(kSettingsGroupKey)).toByteArray();
    if (!raw.isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        if (doc.isObject())
            return settingsFromJson(doc.object());
    }
    return SqlLiveTemplateSettings{};
}

void saveLiveTemplateSettings(const SqlLiveTemplateSettings &s) {
    const QJsonObject settingsObj = settingsToJson(s);
    const QString path = liveTemplatesStoragePath();
    if (!path.isEmpty()) {
        QJsonObject root;
        const QByteArray existing = readStorageFile(path);
        if (!existing.isEmpty()) {
            const QJsonDocument doc = QJsonDocument::fromJson(existing);
            if (doc.isObject())
                root = doc.object();
        }
        root.insert(QStringLiteral("version"), 2);
        root.insert(QStringLiteral("settings"), settingsObj);
        if (!root.contains(QStringLiteral("templates")))
            root.insert(QStringLiteral("templates"), QJsonArray{});
        writeStorageFile(path, QJsonDocument(root).toJson(QJsonDocument::Indented));
        return;
    }
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsGroupKey), QJsonDocument(settingsObj).toJson(QJsonDocument::Compact));
}

QString liveTemplateDialectFamilyKey(DatabaseKind dialect) {
    if (isMySqlFamily(dialect) || isAnalyticalMySql(dialect) ||
        dialect == DatabaseKind::GoldenDb || dialect == DatabaseKind::TdSql ||
        dialect == DatabaseKind::Doris || dialect == DatabaseKind::StarRocks) {
        return QStringLiteral("mysql_family");
    }
    if (usesNativePostgres(dialect) || dialect == DatabaseKind::Kingbase ||
        dialect == DatabaseKind::GaussDb || dialect == DatabaseKind::OpenGauss ||
        dialect == DatabaseKind::UxDb || dialect == DatabaseKind::HighGo ||
        dialect == DatabaseKind::IvorySql || dialect == DatabaseKind::PolarDbPostgres ||
        dialect == DatabaseKind::CockroachDb || dialect == DatabaseKind::YugabyteDb ||
        dialect == DatabaseKind::Cloudberry || dialect == DatabaseKind::Vastbase ||
        dialect == DatabaseKind::DuckDb) {
        return QStringLiteral("pg_family");
    }
    if (usesOracleSql(dialect) || dialect == DatabaseKind::Dameng || dialect == DatabaseKind::YashanDb)
        return QStringLiteral("oracle_family");
    if (dialect == DatabaseKind::SQLServer)
        return QStringLiteral("sqlserver");
    if (dialect == DatabaseKind::SQLite)
        return QStringLiteral("sqlite");
    if (dialect == DatabaseKind::ClickHouse)
        return QStringLiteral("clickhouse");
    return {};
}

QString liveTemplateScopeDisplayName(TemplateScopeKind kind, const QString &scopeKey) {
    if (kind == TemplateScopeKind::Global || scopeKey.trimmed().isEmpty())
        return quesail::trText(QStringLiteral("通用 SQL"));
    if (kind == TemplateScopeKind::DialectFamily) {
        const QString k = scopeKey.trimmed().toLower();
        if (k == QLatin1String("mysql_family")) return quesail::trText(QStringLiteral("MySQL 族"));
        if (k == QLatin1String("pg_family")) return quesail::trText(QStringLiteral("PostgreSQL 族"));
        if (k == QLatin1String("oracle_family")) return quesail::trText(QStringLiteral("Oracle / 达梦 / 崖山"));
        if (k == QLatin1String("sqlserver")) return QStringLiteral("SQL Server");
        if (k == QLatin1String("sqlite")) return QStringLiteral("SQLite");
        if (k == QLatin1String("clickhouse")) return QStringLiteral("ClickHouse");
        return scopeKey;
    }
    const auto parsed = databaseKindFromKey(scopeKey.trimmed());
    return parsed != DatabaseKind::Unknown ? databaseKindName(parsed) : scopeKey;
}

bool templateMatchesDialect(const SqlLiveTemplate &tpl, DatabaseKind dialect) {
    if (tpl.scopeKind == TemplateScopeKind::Global)
        return true;
    if (tpl.scopeKind == TemplateScopeKind::DialectFamily)
        return tpl.scopeKey.compare(liveTemplateDialectFamilyKey(dialect), Qt::CaseInsensitive) == 0;
    return tpl.scopeKey.compare(databaseKindKey(dialect), Qt::CaseInsensitive) == 0;
}

int templateScopeSpecificity(const SqlLiveTemplate &tpl, DatabaseKind dialect) {
    if (!templateMatchesDialect(tpl, dialect))
        return -1;
    const int base = tpl.builtIn ? 0 : 10;
    if (tpl.scopeKind == TemplateScopeKind::DatabaseKind)
        return base + 3;
    if (tpl.scopeKind == TemplateScopeKind::DialectFamily)
        return base + 2;
    return base + 1;
}

QVector<SqlLiveTemplate> builtInSqlLiveTemplatesForDialect(DatabaseKind dialect) {
    const QVector<SqlLiveTemplate> all = builtInSqlLiveTemplates();
    QVector<SqlLiveTemplate> out;
    for (int i = 0; i < int(all.size()); ++i) {
        if (templateMatchesDialect(all.at(i), dialect))
            out.append(all.at(i));
    }
    return out;
}

QVector<SqlLiveTemplate> loadCustomSqlLiveTemplates() {
    const QString path = liveTemplatesStoragePath();
    if (!path.isEmpty()) {
        const QByteArray raw = readStorageFile(path);
        if (!raw.isEmpty())
            return importLiveTemplatesJson(raw, nullptr);
    }
    QSettings settings;
    const QByteArray legacyRaw = settings.value(QLatin1String(kCustomTemplatesKey)).toByteArray();
    if (legacyRaw.isEmpty())
        return {};
    return parseLegacyTemplates(legacyRaw);
}

void saveCustomSqlLiveTemplates(const QVector<SqlLiveTemplate> &items) {
    QVector<SqlLiveTemplate> toPersist;
    for (int i = 0; i < int(items.size()); ++i) {
        const auto &item = items.at(i);
        if (item.trigger.trimmed().isEmpty() || item.body.isEmpty())
            continue;
        const bool isBuiltinOverride = item.id.startsWith(QStringLiteral("builtin."));
        if (item.builtIn && !isBuiltinOverride)
            continue;
        toPersist.append(item);
    }

    const QString path = liveTemplatesStoragePath();
    if (!path.isEmpty()) {
        QJsonObject root;
        const QJsonDocument exported = QJsonDocument::fromJson(exportLiveTemplatesJson(toPersist));
        if (exported.isObject())
            root = exported.object();
        const QByteArray existing = readStorageFile(path);
        if (!existing.isEmpty()) {
            const QJsonDocument prevDoc = QJsonDocument::fromJson(existing);
            if (prevDoc.isObject() && prevDoc.object().contains(QStringLiteral("settings")))
                root.insert(QStringLiteral("settings"), prevDoc.object().value(QStringLiteral("settings")));
        }
        writeStorageFile(path, QJsonDocument(root).toJson(QJsonDocument::Indented));
        return;
    }

    QSettings settings;
    if (toPersist.isEmpty()) {
        settings.remove(QLatin1String(kCustomTemplatesKey));
        return;
    }
    const QJsonDocument exported = QJsonDocument::fromJson(exportLiveTemplatesJson(toPersist));
    const QJsonArray arr = exported.object().value(QStringLiteral("templates")).toArray();
    settings.setValue(QLatin1String(kCustomTemplatesKey), QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

void resetAllCustomSqlLiveTemplates() {
    saveCustomSqlLiveTemplates({});
    QSettings settings;
    settings.remove(QLatin1String(kCustomTemplatesKey));
}

QVector<SqlLiveTemplate> mergedSqlLiveTemplates() {
    QVector<SqlLiveTemplate> merged = builtInSqlLiveTemplates();
    const QVector<SqlLiveTemplate> custom = loadCustomSqlLiveTemplates();
    for (int i = 0; i < int(custom.size()); ++i) {
        SqlLiveTemplate item = custom.at(i);
        bool replaced = false;
        for (int j = 0; j < int(merged.size()); ++j) {
            if (isSameTemplateKey(merged.at(j), item)) {
                item.builtIn = merged.at(j).builtIn;
                if (item.id.isEmpty())
                    item.id = merged.at(j).id;
                merged[j] = item;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            item.builtIn = false;
            merged.append(item);
        }
    }
    return merged;
}

QVector<SqlLiveTemplate> activeSqlLiveTemplatesForDialect(DatabaseKind dialect) {
    const QVector<SqlLiveTemplate> allBuiltIn = builtInSqlLiveTemplates();
    const QVector<SqlLiveTemplate> custom = loadCustomSqlLiveTemplates();

    QVector<SqlLiveTemplate> candidates;
    for (int i = 0; i < int(allBuiltIn.size()); ++i) {
        SqlLiveTemplate item = allBuiltIn.at(i);
        for (int c = 0; c < int(custom.size()); ++c) {
            if (isSameTemplateKey(item, custom.at(c))) {
                item = custom.at(c);
                item.builtIn = false; // User override wins over built-in at same scope
                break;
            }
        }
        if (templateMatchesDialect(item, dialect))
            candidates.append(item);
    }
    for (int c = 0; c < int(custom.size()); ++c) {
        SqlLiveTemplate item = custom.at(c);
        item.builtIn = false;
        bool already = false;
        for (int b = 0; b < int(allBuiltIn.size()); ++b) {
            if (isSameTemplateKey(allBuiltIn.at(b), item)) {
                already = true;
                break;
            }
        }
        if (!already && templateMatchesDialect(item, dialect))
            candidates.append(item);
    }

    QMap<QString, SqlLiveTemplate> bestByTrigger;
    QMap<QString, int> bestScore;
    for (int i = 0; i < int(candidates.size()); ++i) {
        const auto &tpl = candidates.at(i);
        const QString key = tpl.trigger.trimmed().toLower();
        if (key.isEmpty())
            continue;
        const int score = templateScopeSpecificity(tpl, dialect);
        if (!bestScore.contains(key) || score >= bestScore.value(key)) {
            bestScore.insert(key, score);
            bestByTrigger.insert(key, tpl);
        }
    }

    QVector<SqlLiveTemplate> out;
    for (auto it = bestByTrigger.constBegin(); it != bestByTrigger.constEnd(); ++it) {
        if (it.value().enabled)
            out.append(it.value());
    }
    return out;
}

QVector<QPair<QString, QString>> builtInSqlPostfixRules() {
    return QVector<QPair<QString, QString>>{
        {QStringLiteral(".sel"), quesail::trText(QStringLiteral("展开为 SELECT * FROM <表名>"))},
        {QStringLiteral(".cnt"), quesail::trText(QStringLiteral("展开为 SELECT COUNT(*) FROM <表名>"))},
        {QStringLiteral(".top"), quesail::trText(QStringLiteral("按方言展开为前 100 行查询（TOP / LIMIT / FETCH FIRST）"))},
        {QStringLiteral(".grp"), quesail::trText(QStringLiteral("展开为 GROUP BY 分组统计"))},
        {QStringLiteral(".ord"), quesail::trText(QStringLiteral("展开为 ORDER BY 排序查询"))},
        {QStringLiteral(".del"), quesail::trText(QStringLiteral("展开为 DELETE FROM <表名> WHERE ..."))},
        {QStringLiteral(".upd"), quesail::trText(QStringLiteral("展开为 UPDATE <表名> SET ... WHERE ..."))},
        {QStringLiteral(".nn"), quesail::trText(QStringLiteral("展开为 <表达式> IS NOT NULL"))},
        {QStringLiteral(".null"), quesail::trText(QStringLiteral("展开为 <表达式> IS NULL"))},
        {QStringLiteral(".in"), quesail::trText(QStringLiteral("展开为 <表达式> IN (...)"))},
        {QStringLiteral(".cte"), quesail::trText(QStringLiteral("展开为 WITH CTE 包装查询"))},
    };
}

bool isSqlLiveTemplateCursorInCommentOrString(const QString &sql, int cursorOffset) {
    const int limit = qBound(0, cursorOffset, int(sql.size()));
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inLineComment = false;
    bool inBlockComment = false;

    for (int i = 0; i < limit; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < limit) ? sql.at(i + 1) : QChar();
        if (inLineComment) {
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            if (ch == QLatin1Char('\'') && next == QLatin1Char('\'')) {
                ++i;
                continue;
            }
            if (ch == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (inDouble) {
            if (ch == QLatin1Char('"'))
                inDouble = false;
            continue;
        }
        if (inBacktick) {
            if (ch == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
        } else if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('"')) {
            inDouble = true;
        } else if (ch == QLatin1Char('`')) {
            inBacktick = true;
        }
    }
    return inSingle || inDouble || inBacktick || inLineComment || inBlockComment;
}

bool isSqlLiveTemplateAtStatementStart(const QString &sql, int wordStart) {
    int i = qBound(0, wordStart, int(sql.size()));
    while (i > 0) {
        while (i > 0 && sql.at(i - 1).isSpace())
            --i;
        if (i == 0)
            return true;
        if (i >= 2 && sql.at(i - 2) == QLatin1Char('*') && sql.at(i - 1) == QLatin1Char('/')) {
            const int open = sql.lastIndexOf(QStringLiteral("/*"), i - 2);
            if (open >= 0) {
                i = open;
                continue;
            }
        }
        // Skip preceding single-line -- comment lines
        const int lineStart = sql.lastIndexOf(QLatin1Char('\n'), i - 1) + 1;
        const QString linePrefix = sql.mid(lineStart, i - lineStart).trimmed();
        if (linePrefix.startsWith(QStringLiteral("--"))) {
            i = lineStart > 0 ? lineStart - 1 : 0;
            continue;
        }
        const QChar prev = sql.at(i - 1);
        if (prev == QLatin1Char(';') || prev == QLatin1Char('('))
            return true;
        if (linePrefix.compare(QStringLiteral("GO"), Qt::CaseInsensitive) == 0 ||
            linePrefix == QLatin1String("/")) {
            return true;
        }
        return false;
    }
    return true;
}

bool isSqlLiveTemplateAfterAsKeyword(const QString &sql, int wordStart) {
    int end = qBound(0, wordStart, int(sql.size()));
    while (end > 0 && sql.at(end - 1).isSpace())
        --end;
    int start = end;
    while (start > 0 && isWordChar(sql.at(start - 1)))
        --start;
    if (start == end)
        return false;
    return sql.mid(start, end - start).compare(QStringLiteral("AS"), Qt::CaseInsensitive) == 0;
}

QString applyTemplateKeywordCase(const QString &body, LiveTemplateKeywordCase mode) {
    if (mode == LiveTemplateKeywordCase::Preserve || body.isEmpty())
        return body;
    const auto &keywords = sqlKeywordSet();
    QString out;
    out.reserve(body.size());
    const int n = int(body.size());
    int i = 0;
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inLineComment = false;
    bool inBlockComment = false;

    while (i < n) {
        const QChar ch = body.at(i);
        const QChar next = (i + 1 < n) ? body.at(i + 1) : QChar();

        if (inLineComment) {
            out.append(ch);
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            ++i;
            continue;
        }
        if (inBlockComment) {
            out.append(ch);
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                out.append(next);
                inBlockComment = false;
                i += 2;
                continue;
            }
            ++i;
            continue;
        }
        if (inSingle || inDouble || inBacktick) {
            out.append(ch);
            if (inSingle && ch == QLatin1Char('\'') && next == QLatin1Char('\'')) {
                out.append(next);
                i += 2;
                continue;
            }
            if (inSingle && ch == QLatin1Char('\'')) inSingle = false;
            else if (inDouble && ch == QLatin1Char('"')) inDouble = false;
            else if (inBacktick && ch == QLatin1Char('`')) inBacktick = false;
            ++i;
            continue;
        }
        // Preserve ${...} placeholders and $VAR$ tokens untouched
        if (ch == QLatin1Char('$')) {
            if (next == QLatin1Char('{')) {
                const int close = body.indexOf(QLatin1Char('}'), i + 2);
                if (close > i) {
                    out.append(body.mid(i, close - i + 1));
                    i = close + 1;
                    continue;
                }
            }
            if (next.isLetter()) {
                const int close = body.indexOf(QLatin1Char('$'), i + 1);
                if (close > i) {
                    out.append(body.mid(i, close - i + 1));
                    i = close + 1;
                    continue;
                }
            }
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            out.append(QStringLiteral("--"));
            i += 2;
            continue;
        }
        if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            out.append(QStringLiteral("/*"));
            i += 2;
            continue;
        }
        if (ch == QLatin1Char('\'')) { inSingle = true; out.append(ch); ++i; continue; }
        if (ch == QLatin1Char('"')) { inDouble = true; out.append(ch); ++i; continue; }
        if (ch == QLatin1Char('`')) { inBacktick = true; out.append(ch); ++i; continue; }

        if (isWordChar(ch)) {
            int j = i + 1;
            while (j < n && isWordChar(body.at(j)))
                ++j;
            const QString word = body.mid(i, j - i);
            const bool prevDot = (i > 0 && body.at(i - 1) == QLatin1Char('.'));
            if (!prevDot && keywords.contains(word.toUpper())) {
                out.append(mode == LiveTemplateKeywordCase::Upper ? word.toUpper() : word.toLower());
            } else {
                out.append(word);
            }
            i = j;
            continue;
        }
        out.append(ch);
        ++i;
    }
    return out;
}

TemplateExpansionResult parseLiveTemplateBody(const QString &body,
                                              int replaceStart,
                                              int replaceEnd,
                                              const QString &triggerLabel) {
    return parseLiveTemplateBody(body, replaceStart, replaceEnd, triggerLabel, LiveTemplateContext{});
}

TemplateExpansionResult parseLiveTemplateBody(const QString &body,
                                              int replaceStart,
                                              int replaceEnd,
                                              const QString &triggerLabel,
                                              const LiveTemplateContext &ctx) {
    const QString casedBody = applyTemplateKeywordCase(body, ctx.keywordCase);
    TemplateExpansionResult res;
    res.matched = true;
    res.replaceStart = replaceStart;
    res.replaceEnd = replaceEnd;
    res.triggerLabel = triggerLabel;

    QString out;
    out.reserve(casedBody.size());
    QMap<int, QVector<TemplateTabStopSpan>> groupMap;
    int endOffset = -1;

    const int n = int(casedBody.size());
    int i = 0;
    while (i < n) {
        if (casedBody.at(i) == QLatin1Char('$')) {
            if (casedBody.mid(i, 5) == QLatin1String("$END$")) {
                endOffset = int(out.size());
                i += 5;
                continue;
            }
            if (casedBody.mid(i, 6) == QLatin1String("$DATE$")) {
                out.append(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd")));
                i += 6;
                continue;
            }
            if (casedBody.mid(i, 10) == QLatin1String("$DATETIME$")) {
                out.append(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
                i += 10;
                continue;
            }
            if (casedBody.mid(i, 8) == QLatin1String("$SCHEMA$")) {
                out.append(ctx.schema);
                i += 8;
                continue;
            }
            if (casedBody.mid(i, 10) == QLatin1String("$DATABASE$")) {
                out.append(ctx.database);
                i += 10;
                continue;
            }
            if (casedBody.mid(i, 6) == QLatin1String("$USER$")) {
                out.append(ctx.user);
                i += 6;
                continue;
            }
            if (casedBody.mid(i, 11) == QLatin1String("$CLIPBOARD$")) {
                out.append(ctx.clipboard);
                i += 11;
                continue;
            }
            if (i + 1 < n && casedBody.at(i + 1) == QLatin1Char('$')) {
                out.append(QLatin1Char('$'));
                i += 2;
                continue;
            }
            if (i + 1 < n && casedBody.at(i + 1) == QLatin1Char('{')) {
                const int close = casedBody.indexOf(QLatin1Char('}'), i + 2);
                if (close > i + 2) {
                    const QString inner = casedBody.mid(i + 2, close - (i + 2));
                    const int colon = inner.indexOf(QLatin1Char(':'));
                    const QString numStr = colon >= 0 ? inner.left(colon) : inner;
                    const QString defText = colon >= 0 ? inner.mid(colon + 1) : QString{};
                    bool ok = false;
                    const int idx = numStr.toInt(&ok);
                    if (ok && idx > 0) {
                        const int spanStart = int(out.size());
                        out.append(defText);
                        groupMap[idx].append({spanStart, int(defText.size())});
                        i = close + 1;
                        continue;
                    }
                }
            }
            int j = i + 1;
            while (j < n && casedBody.at(j).isDigit())
                ++j;
            if (j > i + 1) {
                bool ok = false;
                const int idx = casedBody.mid(i + 1, j - (i + 1)).toInt(&ok);
                if (ok && idx > 0) {
                    groupMap[idx].append({int(out.size()), 0});
                    i = j;
                    continue;
                }
            }
        }
        out.append(casedBody.at(i));
        ++i;
    }

    res.expandedText = out;
    res.endCursorOffset = endOffset >= 0 ? endOffset : int(out.size());
    for (auto it = groupMap.constBegin(); it != groupMap.constEnd(); ++it)
        res.groups.append({it.key(), it.value()});
    return res;
}

TemplateExpansionResult tryExpandSqlPostfix(const QString &sql,
                                            int cursorOffset,
                                            DatabaseKind dialect) {
    TemplateExpansionResult none;
    const int pos = qBound(0, cursorOffset, int(sql.size()));
    if (pos == 0 || isSqlLiveTemplateCursorInCommentOrString(sql, pos))
        return none;

    int suffixStart = pos;
    while (suffixStart > 0 && isWordChar(sql.at(suffixStart - 1)))
        --suffixStart;
    if (suffixStart == pos || suffixStart == 0 || sql.at(suffixStart - 1) != QLatin1Char('.'))
        return none;

    const QString suffix = sql.mid(suffixStart, pos - suffixStart).toLower();
    const int exprEnd = suffixStart - 1;
    int exprStart = exprEnd;
    while (exprStart > 0 && (isIdentChar(sql.at(exprStart - 1)) || sql.at(exprStart - 1) == QLatin1Char('.')))
        --exprStart;
    const QString expr = sql.mid(exprStart, exprEnd - exprStart).trimmed();
    if (expr.isEmpty())
        return none;

    QString body;
    if (suffix == QLatin1String("sel")) {
        body = QStringLiteral("SELECT ${1:*} FROM %1$END$").arg(expr);
    } else if (suffix == QLatin1String("cnt")) {
        body = QStringLiteral("SELECT COUNT(*) FROM %1$END$").arg(expr);
    } else if (suffix == QLatin1String("top")) {
        if (dialect == DatabaseKind::SQLServer || dialect == DatabaseKind::Dameng)
            body = QStringLiteral("SELECT TOP ${1:100} * FROM %1$END$").arg(expr);
        else if (usesOracleSql(dialect) || dialect == DatabaseKind::Db2)
            body = QStringLiteral("SELECT * FROM %1 FETCH FIRST ${1:100} ROWS ONLY$END$").arg(expr);
        else
            body = QStringLiteral("SELECT * FROM %1 LIMIT ${1:100}$END$").arg(expr);
    } else if (suffix == QLatin1String("grp")) {
        body = QStringLiteral("SELECT ${1:col}, COUNT(*) AS cnt FROM %1 GROUP BY ${1:col} ORDER BY cnt DESC$END$").arg(expr);
    } else if (suffix == QLatin1String("ord")) {
        body = QStringLiteral("SELECT * FROM %1 ORDER BY ${1:id} ${2:DESC}$END$").arg(expr);
    } else if (suffix == QLatin1String("del")) {
        body = QStringLiteral("DELETE FROM %1 WHERE ${1:id = 1}$END$").arg(expr);
    } else if (suffix == QLatin1String("upd")) {
        body = QStringLiteral("UPDATE %1 SET ${1:col} = ${2:value} WHERE ${3:id = 1}$END$").arg(expr);
    } else if (suffix == QLatin1String("nn")) {
        body = QStringLiteral("%1 IS NOT NULL$END$").arg(expr);
    } else if (suffix == QLatin1String("null")) {
        body = QStringLiteral("%1 IS NULL$END$").arg(expr);
    } else if (suffix == QLatin1String("in")) {
        body = QStringLiteral("%1 IN (${1:'a', 'b'})$END$").arg(expr);
    } else if (suffix == QLatin1String("cte")) {
        body = QStringLiteral("WITH ${1:cte_name} AS (\n    SELECT ${2:*} FROM %1\n)\nSELECT * FROM ${1:cte_name}$END$").arg(expr);
    } else {
        return none;
    }

    return parseLiveTemplateBody(body, exprStart, pos, QLatin1Char('.') + suffix);
}

TemplateExpansionResult tryExpandSqlLiveTemplate(const QString &sql,
                                                 int cursorOffset,
                                                 const QVector<SqlLiveTemplate> &templates) {
    return tryExpandSqlLiveTemplate(sql, cursorOffset, templates, false, LiveTemplateContext{});
}

TemplateExpansionResult tryExpandSqlLiveTemplate(const QString &sql,
                                                 int cursorOffset,
                                                 const QVector<SqlLiveTemplate> &templates,
                                                 bool viaSpace,
                                                 const LiveTemplateContext &ctx) {
    TemplateExpansionResult none;
    const int pos = qBound(0, cursorOffset, int(sql.size()));
    if (pos == 0 || isSqlLiveTemplateCursorInCommentOrString(sql, pos))
        return none;

    int start = pos;
    while (start > 0 && isWordChar(sql.at(start - 1)))
        --start;
    if (start == pos)
        return none;
    // Do not treat ".sel" as a plain live template — postfix handles it.
    if (start > 0 && sql.at(start - 1) == QLatin1Char('.'))
        return none;
    if (start > 0 && isIdentChar(sql.at(start - 1)))
        return none;

    const QString word = sql.mid(start, pos - start);
    const bool atStmtStart = isSqlLiveTemplateAtStatementStart(sql, start);
    const bool afterAs = viaSpace && isSqlLiveTemplateAfterAsKeyword(sql, start);

    for (int i = 0; i < int(templates.size()); ++i) {
        const auto &tpl = templates.at(i);
        if (!tpl.enabled)
            continue;
        if (viaSpace && tpl.triggerKey != TemplateTriggerKey::SpaceOrTab)
            continue;
        if (tpl.trigger.compare(word, Qt::CaseInsensitive) != 0)
            continue;
        if (tpl.statementStartOnly && !atStmtStart)
            continue;
        if (!tpl.statementStartOnly && afterAs)
            continue;
        TemplateExpansionResult res = parseLiveTemplateBody(tpl.body, start, pos, tpl.trigger, ctx);
        res.triggerCompletionAfter = tpl.triggerCompletionAfter;
        res.templateId = tpl.id;
        return res;
    }
    return none;
}

} // namespace quesail
