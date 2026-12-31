// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/trigger_metadata.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"
#include "quesail/trigger_design.hpp"
#include <QRegularExpression>
#include <QVector>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;

int parseMajorVersion(const QString &serverVersion) {
    static const QRegularExpression re(QStringLiteral("(?:V|^)([0-9]+)\\."));
    const auto match = re.match(serverVersion.trimmed());
    return match.hasMatch() ? match.captured(1).toInt() : 0;
}

bool isMySqlTriggerHeaderFamily(K k) {
    switch (k) {
    case K::MySQL:
    case K::MariaDB:
    case K::GreatSql:
    case K::OceanBase:
    case K::PolarDbMySql:
    case K::PolarDbXStandard:
    case K::Dolt:
        return true;
    default:
        return false;
    }
}

QString qIdent(const QString &name, K k) {
    return quoteIdentifier(name, k);
}

QString qualifiedIdent(const QString &schema, const QString &name, K k) {
    if (schema.isEmpty())
        return qIdent(name, k);
    return qIdent(schema, k) + QLatin1Char('.') + qIdent(name, k);
}

QString escapeSqlLiteral(QString value, K k) {
    if (usesPostgresTriggers(k))
        value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (usesPostgresTriggers(k))
        return QStringLiteral("E'") + value + QLatin1Char('\'');
    if (k == K::SQLServer)
        return QStringLiteral("N'") + value + QLatin1Char('\'');
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString escapeSqlServerNString(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("N'") + value + QLatin1Char('\'');
}

QString decodeFirebirdDdlEventName(int rawType) {
    const int base = rawType & ~1;
    const QString timing = (rawType & 1) ? QStringLiteral("AFTER") : QStringLiteral("BEFORE");
    struct DdlCode {
        int code;
        const char *label;
    };
    static const DdlCode kDdlCodes[] = {
        {16384, "ANY DDL STATEMENT"},
        {16386, "CREATE TABLE"},
        {16388, "ALTER TABLE"},
        {16390, "DROP TABLE"},
        {16392, "CREATE PROCEDURE"},
        {16394, "ALTER PROCEDURE"},
        {16396, "DROP PROCEDURE"},
        {16398, "CREATE FUNCTION"},
        {16400, "ALTER FUNCTION"},
        {16402, "DROP FUNCTION"},
        {16404, "CREATE TRIGGER"},
        {16406, "ALTER TRIGGER"},
        {16408, "DROP TRIGGER"},
        {16410, "CREATE EXCEPTION"},
        {16412, "ALTER EXCEPTION"},
        {16414, "DROP EXCEPTION"},
        {16416, "CREATE VIEW"},
        {16418, "ALTER VIEW"},
        {16420, "DROP VIEW"},
        {16422, "CREATE DOMAIN"},
        {16424, "ALTER DOMAIN"},
        {16426, "DROP DOMAIN"},
        {16428, "CREATE ROLE"},
        {16430, "ALTER ROLE"},
        {16432, "DROP ROLE"},
        {16434, "CREATE INDEX"},
        {16436, "ALTER INDEX"},
        {16438, "DROP INDEX"},
        {16440, "CREATE SEQUENCE"},
        {16442, "ALTER SEQUENCE"},
        {16444, "DROP SEQUENCE"},
        {16446, "CREATE USER"},
        {16448, "ALTER USER"},
        {16450, "DROP USER"},
        {16452, "CREATE COLLATION"},
        {16454, "DROP COLLATION"},
        {16456, "ALTER CHARACTER SET"},
        {16458, "CREATE PACKAGE"},
        {16460, "ALTER PACKAGE"},
        {16462, "DROP PACKAGE"},
        {16464, "CREATE PACKAGE BODY"},
        {16466, "DROP PACKAGE BODY"},
        {16468, "CREATE MAPPING"},
        {16470, "ALTER MAPPING"},
        {16472, "DROP MAPPING"},
    };
    for (const auto &entry : kDdlCodes) {
        if (entry.code == base)
            return timing + QLatin1Char(' ') + QString::fromLatin1(entry.label);
    }
    return timing + QStringLiteral(" DDL");
}

sql::Dialect headerLexDialect(K k) {
    if (usesOracleTriggers(k) || k == K::SapHana)
        return sql::Dialect::Oracle;
    if (usesPostgresTriggers(k))
        return sql::Dialect::PostgreSQL;
    if (isMySqlTriggerHeaderFamily(k))
        return sql::Dialect::MySQL;
    return scriptDialect(k);
}

struct HeaderTokens {
    QByteArray bytes;
    QVector<sql::Token> values;

    HeaderTokens(const QString &text, K k) : bytes(text.toUtf8()) {
        const auto lexed = sql::lex(bytes.toStdString(), headerLexDialect(k));
        for (const auto &tok : lexed.tokens) {
            if (tok.kind != sql::TokenKind::Comment)
                values.append(tok);
        }
    }

    QString text(int i) const {
        if (i < 0 || i >= int(values.size()))
            return {};
        const auto &t = values.at(i);
        return QString::fromUtf8(bytes.mid(int(t.begin), int(t.end - t.begin)));
    }

    bool word(int i, const char *expected) const {
        if (i < 0 || i >= int(values.size()))
            return false;
        return values.at(i).kind == sql::TokenKind::Word &&
               text(i).compare(QLatin1String(expected), Qt::CaseInsensitive) == 0;
    }

    QString unquote(int i, K k) const {
        if (i < 0 || i >= int(values.size()))
            return {};
        QString s = text(i);
        if (values.at(i).kind == sql::TokenKind::Identifier && s.size() >= 2) {
            const QChar q = s.at(0);
            s = s.mid(1, s.size() - 2);
            if (q == QLatin1Char('['))
                s.replace(QStringLiteral("]]"), QStringLiteral("]"));
            else
                s.replace(QString(q) + q, QString(q));
            return s;
        }
        if (usesOracleTriggers(k) || k == K::Db2 || k == K::Firebird || k == K::SapHana)
            return s.toUpper();
        if (usesPostgresTriggers(k))
            return s.toLower();
        return s;
    }

    int parsePart(int i, K k, QString &schemaOut, QString &nameOut) const {
        schemaOut.clear();
        nameOut.clear();
        if (i < 0 || i >= int(values.size()))
            return i;
        nameOut = unquote(i, k);
        int next = i + 1;
        if (next + 1 < int(values.size()) && text(next) == QStringLiteral(".")) {
            schemaOut = nameOut;
            nameOut = unquote(next + 1, k);
            next += 2;
        }
        return next;
    }
};

QString stripLeadingAs(const QString &body) {
    QString trimmed = body.trimmed();
    static const QRegularExpression kLeadingAs(QStringLiteral("^AS\\b\\s*"),
                                               QRegularExpression::CaseInsensitiveOption);
    trimmed.remove(kLeadingAs);
    return trimmed;
}

bool containsComplexHeaderKeyword(const QString &headerSlice) {
    static const QRegularExpression kComplex(
        QStringLiteral("\\b(WHEN|REFERENCING|FOLLOWS|PRECEDES|CONSTRAINT|DEFERRABLE|ENCRYPTION|WITH\\s+EXECUTE)\\b|"
                       "\\bUPDATE\\s+OF\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return kComplex.match(headerSlice).hasMatch();
}

QString normalizeEventsList(const QStringList &raw) {
    QStringList out;
    for (const QString &e : raw) {
        const QString u = e.trimmed().toUpper();
        if (!u.isEmpty() && !out.contains(u))
            out.append(u);
    }
    return out.join(QStringLiteral(" OR "));
}

} // namespace

TriggerCapabilities triggerCapabilities(DatabaseKind kind, const QString &serverVersion) {
    TriggerCapabilities caps;
    if (kind == K::Firebird) {
        caps.structuredHeader = true;
        caps.supportsDatabaseScope = true;
        caps.supportsMultiEvents = true;
        caps.supportsPosition = true;
        caps.supportsActiveToggleInHeader = true;
        caps.supportsSqlSecurity = parseMajorVersion(serverVersion) >= 4;
        caps.supportsComment = true;
        caps.defaultBodyMode = true;
        return caps;
    }
    if (usesPostgresTriggers(kind)) {
        caps.structuredHeader = true;
        caps.supportsMultiEvents = true;
        caps.supportsOrientation = true;
        caps.supportsInsteadOf = true;
        caps.supportsTruncateEvent = true;
        caps.supportsActivationMode = true;
        caps.supportsComment = true;
        return caps;
    }
    if (usesOracleTriggers(kind)) {
        caps.structuredHeader = true;
        caps.supportsMultiEvents = true;
        caps.supportsOrientation = true;
        caps.supportsInsteadOf = true;
        return caps;
    }
    if (kind == K::SQLServer) {
        caps.structuredHeader = true;
        caps.supportsMultiEvents = true;
        caps.supportsInsteadOf = true;
        caps.supportsComment = true;
        return caps;
    }
    if (isMySqlTriggerHeaderFamily(kind)) {
        caps.structuredHeader = true;
        return caps;
    }
    if (kind == K::Db2) {
        caps.structuredHeader = true;
        caps.supportsOrientation = true;
        caps.supportsInsteadOf = true;
        caps.supportsComment = true;
        return caps;
    }
    if (kind == K::SQLite) {
        caps.structuredHeader = true;
        caps.supportsOrientation = true;
        caps.supportsInsteadOf = true;
        return caps;
    }
    return caps;
}

FirebirdTriggerTypeInfo decodeFirebirdTriggerType(int rawType) {
    FirebirdTriggerTypeInfo info;
    if (rawType == 8192) {
        info.scope = TriggerScopeKind::Database;
        info.timing = QStringLiteral("DATABASE");
        info.eventLabel = QStringLiteral("ON CONNECT");
        info.events = QStringList{info.eventLabel};
        return info;
    }
    if (rawType == 8193) {
        info.scope = TriggerScopeKind::Database;
        info.timing = QStringLiteral("DATABASE");
        info.eventLabel = QStringLiteral("ON DISCONNECT");
        info.events = QStringList{info.eventLabel};
        return info;
    }
    if (rawType == 8194) {
        info.scope = TriggerScopeKind::Database;
        info.timing = QStringLiteral("DATABASE");
        info.eventLabel = QStringLiteral("ON TRANSACTION START");
        info.events = QStringList{info.eventLabel};
        return info;
    }
    if (rawType == 8195) {
        info.scope = TriggerScopeKind::Database;
        info.timing = QStringLiteral("DATABASE");
        info.eventLabel = QStringLiteral("ON TRANSACTION COMMIT");
        info.events = QStringList{info.eventLabel};
        return info;
    }
    if (rawType == 8196) {
        info.scope = TriggerScopeKind::Database;
        info.timing = QStringLiteral("DATABASE");
        info.eventLabel = QStringLiteral("ON TRANSACTION ROLLBACK");
        info.events = QStringList{info.eventLabel};
        return info;
    }
    if (rawType >= 16384) {
        info.scope = TriggerScopeKind::Ddl;
        info.timing = (rawType & 1) ? QStringLiteral("AFTER") : QStringLiteral("BEFORE");
        info.eventLabel = decodeFirebirdDdlEventName(rawType);
        info.events = QStringList{info.eventLabel};
        info.readOnly = true;
        info.readOnlyReason = quesail::trText(
            QStringLiteral("Firebird DDL 触发器当前以只读模式显示，以避免破坏系统事件元数据。"));
        return info;
    }
    if (rawType > 0 && rawType < 8192) {
        const int encoded = rawType + 1;
        if (encoded < 128) {
            const QString timing = (encoded & 1) ? QStringLiteral("AFTER") : QStringLiteral("BEFORE");
            QStringList events;
            bool valid = true;
            for (int shift : {1, 3, 5}) {
                const int slot = (encoded >> shift) & 3;
                if (slot == 1) {
                    if (!events.contains(QStringLiteral("INSERT")))
                        events.append(QStringLiteral("INSERT"));
                } else if (slot == 2) {
                    if (!events.contains(QStringLiteral("UPDATE")))
                        events.append(QStringLiteral("UPDATE"));
                } else if (slot == 3) {
                    if (!events.contains(QStringLiteral("DELETE")))
                        events.append(QStringLiteral("DELETE"));
                } else if (slot != 0) {
                    valid = false;
                }
            }
            if (valid && !events.isEmpty()) {
                info.scope = TriggerScopeKind::Table;
                info.timing = timing;
                info.events = events;
                info.eventLabel = timing + QLatin1Char(' ') + events.join(QStringLiteral(" OR "));
                return info;
            }
        }
    }
    info.scope = TriggerScopeKind::Unknown;
    info.eventLabel = quesail::trText(QStringLiteral("未知类型 (%1)")).arg(rawType);
    info.readOnly = true;
    info.readOnlyReason = quesail::trText(
        QStringLiteral("此 Firebird 触发器类型暂不支持直接编辑，已以只读方式保护。"));
    return info;
}

QString triggerScopeKey(TriggerScopeKind scope) {
    switch (scope) {
    case TriggerScopeKind::Table: return QStringLiteral("table");
    case TriggerScopeKind::Database: return QStringLiteral("database");
    case TriggerScopeKind::Schema: return QStringLiteral("schema");
    case TriggerScopeKind::Ddl: return QStringLiteral("ddl");
    case TriggerScopeKind::Unknown: return QStringLiteral("unknown");
    }
    return QStringLiteral("unknown");
}

TriggerScopeKind triggerScopeFromKey(const QString &key) {
    const QString low = key.trimmed().toLower();
    if (low == QStringLiteral("table")) return TriggerScopeKind::Table;
    if (low == QStringLiteral("database")) return TriggerScopeKind::Database;
    if (low == QStringLiteral("schema")) return TriggerScopeKind::Schema;
    if (low == QStringLiteral("ddl")) return TriggerScopeKind::Ddl;
    return TriggerScopeKind::Unknown;
}

QString triggerSqlSecurityKey(TriggerSqlSecurity security) {
    switch (security) {
    case TriggerSqlSecurity::Definer: return QStringLiteral("DEFINER");
    case TriggerSqlSecurity::Invoker: return QStringLiteral("INVOKER");
    case TriggerSqlSecurity::Unspecified: return {};
    }
    return {};
}

TriggerSqlSecurity triggerSqlSecurityFromKey(const QString &key) {
    const QString up = key.trimmed().toUpper();
    if (up == QStringLiteral("DEFINER")) return TriggerSqlSecurity::Definer;
    if (up == QStringLiteral("INVOKER")) return TriggerSqlSecurity::Invoker;
    return TriggerSqlSecurity::Unspecified;
}

QString composeFirebirdTriggerDdl(const TriggerHeaderSpec &spec, bool orAlter) {
    const QString prefix = orAlter ? QStringLiteral("CREATE OR ALTER TRIGGER ")
                                   : QStringLiteral("CREATE TRIGGER ");
    const QString trigName = qIdent(spec.name.isEmpty() ? QStringLiteral("new_trigger") : spec.name,
                                    K::Firebird);
    const QString state = spec.active ? QStringLiteral("ACTIVE") : QStringLiteral("INACTIVE");
    const QString pos = QString::number(spec.position);
    QString securityClause;
    if (spec.sqlSecurity == TriggerSqlSecurity::Definer)
        securityClause = QStringLiteral("\nSQL SECURITY DEFINER");
    else if (spec.sqlSecurity == TriggerSqlSecurity::Invoker)
        securityClause = QStringLiteral("\nSQL SECURITY INVOKER");
    const QString cleanBody = stripLeadingAs(spec.body);
    const QString finalBody = cleanBody.isEmpty() ? QStringLiteral("BEGIN\nEND") : cleanBody;

    if (spec.scope == TriggerScopeKind::Database) {
        const QString dbEvent = spec.events.isEmpty()
            ? QStringLiteral("ON CONNECT")
            : spec.events.first().trimmed().toUpper();
        return prefix + trigName + QLatin1Char('\n') +
               state + QLatin1Char(' ') + dbEvent + QStringLiteral(" POSITION ") + pos +
               securityClause + QStringLiteral("\nAS\n") + finalBody;
    }

    const QString table = qIdent(spec.tableName.isEmpty() ? QStringLiteral("table_name") : spec.tableName,
                                 K::Firebird);
    const QString timing = spec.timing.trimmed().toUpper() == QStringLiteral("AFTER")
        ? QStringLiteral("AFTER")
        : QStringLiteral("BEFORE");
    const QString eventsText = spec.events.isEmpty()
        ? QStringLiteral("INSERT")
        : normalizeEventsList(spec.events);
    return prefix + trigName + QStringLiteral(" FOR ") + table + QLatin1Char('\n') +
           state + QLatin1Char(' ') + timing + QLatin1Char(' ') + eventsText +
           QStringLiteral(" POSITION ") + pos + securityClause +
           QStringLiteral("\nAS\n") + finalBody;
}

bool parseFirebirdTriggerDdl(const QString &sql, TriggerHeaderSpec &out, QString *errorOut) {
    out = TriggerHeaderSpec{};
    HeaderTokens ts(sql, K::Firebird);
    if (ts.values.isEmpty()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("触发器定义为空"));
        return false;
    }
    if (!ts.word(0, "CREATE")) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("需要完整的 CREATE 触发器定义"));
        return false;
    }
    int idx = 1;
    if (ts.word(idx, "OR") && (ts.word(idx + 1, "ALTER") || ts.word(idx + 1, "REPLACE")))
        idx += 2;
    if (!ts.word(idx, "TRIGGER")) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("对象定义类型不匹配"));
        return false;
    }
    idx += 1;
    if (idx >= int(ts.values.size())) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("触发器名称不完整"));
        return false;
    }
    idx = ts.parsePart(idx, K::Firebird, out.schema, out.name);

    int asIndex = -1;
    for (int i = idx; i < int(ts.values.size()); ++i) {
        if (ts.word(i, "AS")) {
            asIndex = i;
            break;
        }
    }
    if (asIndex < 0) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("Firebird 触发器定义缺少 AS 正文起始关键字"));
        return false;
    }

    bool sawDbEvent = false;
    bool sawActive = false;
    for (int i = idx; i < asIndex; ++i) {
        if (ts.word(i, "FOR")) {
            i = ts.parsePart(i + 1, K::Firebird, out.tableSchema, out.tableName) - 1;
            continue;
        }
        if (ts.word(i, "ACTIVE")) {
            out.active = true;
            sawActive = true;
            continue;
        }
        if (ts.word(i, "INACTIVE")) {
            out.active = false;
            sawActive = true;
            continue;
        }
        if (ts.word(i, "BEFORE") || ts.word(i, "AFTER")) {
            out.timing = ts.text(i).toUpper();
            continue;
        }
        if (ts.word(i, "INSERT") || ts.word(i, "UPDATE") || ts.word(i, "DELETE")) {
            const QString ev = ts.text(i).toUpper();
            if (!out.events.contains(ev))
                out.events.append(ev);
            continue;
        }
        if (ts.word(i, "OR")) {
            continue;
        }
        if (ts.word(i, "POSITION")) {
            bool ok = false;
            const int pos = ts.text(i + 1).toInt(&ok);
            if (!ok || pos < 0 || pos > 32767) {
                if (errorOut) *errorOut = quesail::trText(QStringLiteral("Firebird 触发器 POSITION 必须为 0 到 32767 的整数"));
                return false;
            }
            out.position = pos;
            ++i;
            continue;
        }
        if (ts.word(i, "SQL") && ts.word(i + 1, "SECURITY")) {
            if (ts.word(i + 2, "DEFINER")) {
                out.sqlSecurity = TriggerSqlSecurity::Definer;
                i += 2;
                continue;
            }
            if (ts.word(i + 2, "INVOKER")) {
                out.sqlSecurity = TriggerSqlSecurity::Invoker;
                i += 2;
                continue;
            }
            if (errorOut) *errorOut = quesail::trText(QStringLiteral("SQL SECURITY 仅支持 DEFINER 或 INVOKER"));
            return false;
        }
        if (ts.word(i, "ON")) {
            if (ts.word(i + 1, "CONNECT")) {
                out.scope = TriggerScopeKind::Database;
                out.timing = QStringLiteral("DATABASE");
                out.events = QStringList{QStringLiteral("ON CONNECT")};
                sawDbEvent = true;
                ++i;
                continue;
            }
            if (ts.word(i + 1, "DISCONNECT")) {
                out.scope = TriggerScopeKind::Database;
                out.timing = QStringLiteral("DATABASE");
                out.events = QStringList{QStringLiteral("ON DISCONNECT")};
                sawDbEvent = true;
                ++i;
                continue;
            }
            if (ts.word(i + 1, "TRANSACTION")) {
                const QString txEv = ts.text(i + 2).toUpper();
                if (txEv == QStringLiteral("START") || txEv == QStringLiteral("COMMIT") ||
                    txEv == QStringLiteral("ROLLBACK")) {
                    out.scope = TriggerScopeKind::Database;
                    out.timing = QStringLiteral("DATABASE");
                    out.events = QStringList{QStringLiteral("ON TRANSACTION ") + txEv};
                    sawDbEvent = true;
                    i += 2;
                    continue;
                }
                if (errorOut) *errorOut = quesail::trText(QStringLiteral("未知的 Firebird 事务触发器事件"));
                return false;
            }
            if (ts.word(i + 1, "DATABASE") || ts.word(i + 1, "SCHEMA")) {
                if (errorOut) *errorOut = quesail::trText(QStringLiteral("Firebird 数据库触发器请使用 ON CONNECT / ON DISCONNECT / ON TRANSACTION START|COMMIT|ROLLBACK"));
                return false;
            }
            i = ts.parsePart(i + 1, K::Firebird, out.tableSchema, out.tableName) - 1;
            continue;
        }
        if (ts.word(i, "CREATE") || ts.word(i, "ALTER") || ts.word(i, "DROP") ||
            ts.word(i, "ANY") || ts.word(i, "DDL")) {
            out.scope = TriggerScopeKind::Ddl;
            out.readOnly = true;
            out.readOnlyReason = quesail::trText(
                QStringLiteral("Firebird DDL 触发器当前以只读模式显示，以避免破坏系统事件元数据。"));
            break;
        }
    }

    if (!sawActive)
        out.active = true;

    const int bodyStart = int(ts.values.at(asIndex).end);
    out.body = QString::fromUtf8(ts.bytes.mid(bodyStart)).trimmed();

    if (out.scope == TriggerScopeKind::Ddl)
        return true;

    if (sawDbEvent) {
        out.scope = TriggerScopeKind::Database;
        out.tableName.clear();
        out.tableSchema.clear();
        return true;
    }

    out.scope = TriggerScopeKind::Table;
    if (out.tableName.isEmpty()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("Firebird 表触发器缺少 FOR/ON 目标表"));
        return false;
    }
    if (out.timing.isEmpty() || out.events.isEmpty()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("Firebird 表触发器缺少触发时机或 DML 事件"));
        return false;
    }
    return true;
}

QString firebirdTriggerTemplate(const CatalogNode &node, bool databaseTrigger) {
    TriggerHeaderSpec spec;
    spec.name = node.object.isEmpty() ? QStringLiteral("new_trigger") : node.object;
    spec.active = true;
    spec.position = 0;
    if (databaseTrigger) {
        spec.scope = TriggerScopeKind::Database;
        spec.timing = QStringLiteral("DATABASE");
        spec.events = QStringList{QStringLiteral("ON CONNECT")};
        spec.body = QStringLiteral("BEGIN\n    ") +
                    quesail::trText(QStringLiteral("-- 在这里编写数据库连接/事务触发逻辑")) +
                    QStringLiteral("\nEND");
    } else {
        spec.scope = TriggerScopeKind::Table;
        spec.tableName = node.key.isEmpty() ? QStringLiteral("table_name") : node.key;
        spec.timing = QStringLiteral("BEFORE");
        spec.events = QStringList{QStringLiteral("INSERT")};
        spec.body = QStringLiteral("BEGIN\n    ") +
                    quesail::trText(QStringLiteral("-- 在这里编写 NEW / OLD 触发逻辑")) +
                    QStringLiteral("\nEND");
    }
    return composeFirebirdTriggerDdl(spec, false);
}

bool parseTriggerHeader(DatabaseKind kind, const QString &sql, const QJsonObject &creationContext,
                        TriggerHeaderSpec &out) {
    out = TriggerHeaderSpec{};
    out.comment = creationContext.value(QStringLiteral("comment")).toString();
    out.activationMode = creationContext.value(QStringLiteral("state")).toString();
    out.readOnly = creationContext.value(QStringLiteral("readOnlyDefinition")).toBool();
    out.readOnlyReason = creationContext.value(QStringLiteral("readOnlyReason")).toString();

    if (kind == K::Firebird) {
        const QString ctxScope = creationContext.value(QStringLiteral("scope")).toString();
        if (ctxScope == QStringLiteral("ddl") || ctxScope == QStringLiteral("unknown")) {
            out.scope = triggerScopeFromKey(ctxScope);
            out.timing = creationContext.value(QStringLiteral("timing")).toString();
            const QString ev = creationContext.value(QStringLiteral("event")).toString();
            if (!ev.isEmpty())
                out.events = QStringList{ev};
            out.position = creationContext.value(QStringLiteral("position")).toString().toInt();
            out.active = creationContext.value(QStringLiteral("enabled")).toBool(true);
            out.sqlSecurity = triggerSqlSecurityFromKey(
                creationContext.value(QStringLiteral("sqlSecurity")).toString());
            out.readOnly = true;
            out.bodyEditable = false;
            out.body = creationContext.value(QStringLiteral("body")).toString();
            return true;
        }
        QString err;
        if (!parseFirebirdTriggerDdl(sql, out, &err)) {
            out.bodyEditable = false;
            return false;
        }
        out.comment = creationContext.value(QStringLiteral("comment")).toString();
        if (out.sqlSecurity == TriggerSqlSecurity::Unspecified) {
            out.sqlSecurity = triggerSqlSecurityFromKey(
                creationContext.value(QStringLiteral("sqlSecurity")).toString());
        }
        if (creationContext.contains(QStringLiteral("readOnlyDefinition"))) {
            out.readOnly = creationContext.value(QStringLiteral("readOnlyDefinition")).toBool();
            out.readOnlyReason = creationContext.value(QStringLiteral("readOnlyReason")).toString();
        }
        out.bodyEditable = !out.readOnly;
        return true;
    }

    const TriggerCapabilities caps = triggerCapabilities(kind);
    if (!caps.structuredHeader)
        return false;

    HeaderTokens ts(sql, kind);
    if (ts.values.isEmpty())
        return false;

    int idx = 0;
    if (!ts.word(idx, "CREATE") && !(kind == K::SQLServer && ts.word(idx, "ALTER")))
        return false;
    ++idx;
    if (ts.word(idx, "OR") && (ts.word(idx + 1, "REPLACE") || ts.word(idx + 1, "ALTER")))
        idx += 2;
    while (ts.word(idx, "TEMP") || ts.word(idx, "TEMPORARY") || ts.word(idx, "EDITIONABLE") ||
           ts.word(idx, "NONEDITIONABLE") || ts.word(idx, "CONSTRAINT")) {
        ++idx;
    }
    if (!ts.word(idx, "TRIGGER"))
        return false;
    ++idx;
    if (ts.word(idx, "IF") && ts.word(idx + 1, "NOT") && ts.word(idx + 2, "EXISTS"))
        idx += 3;
    idx = ts.parsePart(idx, kind, out.schema, out.name);

    int onIndex = -1;
    for (int i = idx; i < int(ts.values.size()); ++i) {
        if (ts.word(i, "ON")) {
            onIndex = i;
            break;
        }
    }
    if (onIndex < 0)
        return false;

    if (ts.word(onIndex + 1, "DATABASE") || ts.word(onIndex + 1, "SCHEMA")) {
        out.scope = ts.word(onIndex + 1, "DATABASE") ? TriggerScopeKind::Database
                                                     : TriggerScopeKind::Schema;
        out.bodyEditable = false;
        return true;
    }

    out.scope = TriggerScopeKind::Table;
    const int afterTable = ts.parsePart(onIndex + 1, kind, out.tableSchema, out.tableName);
    if (out.tableSchema.isEmpty())
        out.tableSchema = creationContext.value(QStringLiteral("tableSchema")).toString();
    if (out.tableName.isEmpty())
        out.tableName = creationContext.value(QStringLiteral("table")).toString();

    int headerEnd = afterTable;
    auto parseTimingAndEvents = [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            if (ts.word(i, "INSTEAD") && ts.word(i + 1, "OF")) {
                out.timing = QStringLiteral("INSTEAD OF");
                ++i;
            } else if (ts.word(i, "BEFORE") || ts.word(i, "AFTER")) {
                out.timing = ts.text(i).toUpper();
            } else if (ts.word(i, "INSERT") || ts.word(i, "UPDATE") ||
                       ts.word(i, "DELETE") || ts.word(i, "TRUNCATE")) {
                const QString ev = ts.text(i).toUpper();
                if (!out.events.contains(ev))
                    out.events.append(ev);
            }
        }
    };

    if (kind == K::SQLServer) {
        int asIdx = -1;
        for (int i = afterTable; i < int(ts.values.size()); ++i) {
            if (ts.word(i, "AS")) {
                asIdx = i;
                break;
            }
        }
        if (asIdx > afterTable) {
            parseTimingAndEvents(afterTable, asIdx);
            headerEnd = int(ts.values.at(asIdx).end);
            out.body = QString::fromUtf8(ts.bytes.mid(headerEnd)).trimmed();
            const QString headerSlice = QString::fromUtf8(
                ts.bytes.mid(int(ts.values.at(idx).begin),
                             int(ts.values.at(asIdx).begin - ts.values.at(idx).begin)));
            out.bodyEditable = !out.readOnly && !containsComplexHeaderKeyword(headerSlice);
        } else {
            out.bodyEditable = false;
        }
        out.active = creationContext.value(QStringLiteral("enabled")).toBool(true);
    } else {
        parseTimingAndEvents(idx, onIndex);
        int bodyBoundary = -1;
        for (int i = afterTable; i < int(ts.values.size()); ++i) {
            if (ts.word(i, "FOR") && ts.word(i + 1, "EACH")) {
                if (ts.word(i + 2, "ROW")) {
                    out.orientation = QStringLiteral("ROW");
                    bodyBoundary = i + 3;
                    break;
                }
                if (ts.word(i + 2, "STATEMENT")) {
                    out.orientation = QStringLiteral("STATEMENT");
                    bodyBoundary = i + 3;
                    break;
                }
            }
            if (ts.word(i, "BEGIN") || ts.word(i, "DECLARE") || ts.word(i, "EXECUTE")) {
                bodyBoundary = i;
                break;
            }
        }
        if (bodyBoundary > 0 && bodyBoundary <= int(ts.values.size())) {
            const int sliceEnd = (bodyBoundary < int(ts.values.size()))
                ? int(ts.values.at(bodyBoundary).begin)
                : int(ts.bytes.size());
            const QString headerSlice = QString::fromUtf8(
                ts.bytes.mid(int(ts.values.at(idx).begin),
                             sliceEnd - int(ts.values.at(idx).begin)));
            const bool complexNext = bodyBoundary < int(ts.values.size()) &&
                (ts.word(bodyBoundary, "WHEN") || ts.word(bodyBoundary, "FOLLOWS") ||
                 ts.word(bodyBoundary, "PRECEDES") || ts.word(bodyBoundary, "REFERENCING"));
            out.body = QString::fromUtf8(ts.bytes.mid(sliceEnd)).trimmed();
            if (usesPostgresTriggers(kind)) {
                out.bodyEditable = !out.readOnly && !complexNext && !containsComplexHeaderKeyword(headerSlice) &&
                                   out.body.contains(QStringLiteral("EXECUTE"), Qt::CaseInsensitive);
            } else {
                out.bodyEditable = !out.readOnly && !complexNext && !containsComplexHeaderKeyword(headerSlice) &&
                                   !out.body.isEmpty();
            }
        } else {
            out.bodyEditable = false;
        }
        out.active = creationContext.value(QStringLiteral("enabled")).toBool(true);
    }

    if (out.activationMode.isEmpty() && usesPostgresTriggers(kind))
        out.activationMode = out.active ? QStringLiteral("O") : QStringLiteral("D");
    return true;
}

QString composeTriggerDdl(DatabaseKind kind, const TriggerHeaderSpec &spec, bool existing,
                          const QString &fallbackFullSql) {
    if (kind == K::Firebird)
        return composeFirebirdTriggerDdl(spec, existing);
    if (!spec.bodyEditable && !fallbackFullSql.isEmpty())
        return fallbackFullSql;

    const QString timing = spec.timing.isEmpty() ? QStringLiteral("BEFORE") : spec.timing.trimmed().toUpper();
    const QString eventsText = spec.events.isEmpty()
        ? QStringLiteral("INSERT")
        : normalizeEventsList(spec.events);
    const QString body = spec.body.trimmed();
    const QString table = qualifiedIdent(spec.tableSchema, spec.tableName, kind);

    if (usesPostgresTriggers(kind)) {
        const QString orient = spec.orientation == QStringLiteral("STATEMENT")
            ? QStringLiteral("FOR EACH STATEMENT")
            : QStringLiteral("FOR EACH ROW");
        return QStringLiteral("CREATE TRIGGER ") + qIdent(spec.name, kind) + QLatin1Char('\n') +
               timing + QLatin1Char(' ') + eventsText + QStringLiteral(" ON ") + table + QLatin1Char('\n') +
               orient + QLatin1Char(' ') + body;
    }
    if (kind == K::SQLServer) {
        const QString verb = existing ? QStringLiteral("ALTER TRIGGER ") : QStringLiteral("CREATE TRIGGER ");
        return verb + qualifiedIdent(spec.schema, spec.name, kind) + QLatin1Char('\n') +
               QStringLiteral("ON ") + table + QLatin1Char('\n') +
               timing + QLatin1Char(' ') + eventsText + QStringLiteral("\nAS\n") + body;
    }
    if (usesOracleTriggers(kind)) {
        const QString orient = spec.orientation == QStringLiteral("STATEMENT")
            ? QString{}
            : QStringLiteral("\nFOR EACH ROW");
        return QStringLiteral("CREATE OR REPLACE TRIGGER ") +
               qualifiedIdent(spec.schema, spec.name, kind) + QLatin1Char('\n') +
               timing + QLatin1Char(' ') + eventsText + QStringLiteral(" ON ") + table +
               orient + QLatin1Char('\n') + body;
    }
    if (isMySqlTriggerHeaderFamily(kind)) {
        const QString ev = spec.events.isEmpty() ? QStringLiteral("INSERT") : spec.events.first().toUpper();
        return QStringLiteral("CREATE TRIGGER ") + qualifiedIdent(spec.schema, spec.name, kind) + QLatin1Char('\n') +
               timing + QLatin1Char(' ') + ev + QStringLiteral(" ON ") + table +
               QStringLiteral("\nFOR EACH ROW\n") + body;
    }
    if (kind == K::Db2) {
        const QString verb = existing ? QStringLiteral("CREATE OR REPLACE TRIGGER ")
                                      : QStringLiteral("CREATE TRIGGER ");
        const QString orient = spec.orientation == QStringLiteral("STATEMENT")
            ? QStringLiteral("\nFOR EACH STATEMENT\n")
            : QStringLiteral("\nFOR EACH ROW\n");
        return verb + qualifiedIdent(spec.schema, spec.name, kind) + QLatin1Char('\n') +
               timing + QLatin1Char(' ') + eventsText + QStringLiteral(" ON ") + table +
               orient + body;
    }
    if (kind == K::SQLite) {
        const QString orient = spec.orientation == QStringLiteral("STATEMENT")
            ? QStringLiteral("\nFOR EACH STATEMENT\n")
            : QStringLiteral("\nFOR EACH ROW\n");
        return QStringLiteral("CREATE TRIGGER ") + qualifiedIdent(spec.schema, spec.name, kind) + QLatin1Char('\n') +
               timing + QLatin1Char(' ') + eventsText + QStringLiteral(" ON ") +
               qIdent(spec.tableName, kind) + orient + body;
    }
    return fallbackFullSql;
}

QString triggerCommentSql(DatabaseKind kind, const CatalogNode &node, const QString &tableSchema,
                          const QString &tableName, const QString &comment,
                          bool hadExistingComment) {
    const QString triggerName = node.object.trimmed();
    if (triggerName.isEmpty())
        return {};
    const QString trimmed = comment;
    if (kind == K::Firebird) {
        if (trimmed.isEmpty())
            return QStringLiteral("COMMENT ON TRIGGER ") + qIdent(triggerName, kind) +
                   QStringLiteral(" IS NULL");
        return QStringLiteral("COMMENT ON TRIGGER ") + qIdent(triggerName, kind) +
               QStringLiteral(" IS ") + escapeSqlLiteral(trimmed, kind);
    }
    if (usesPostgresTriggers(kind)) {
        if (tableName.trimmed().isEmpty())
            return {};
        const QString target = qualifiedIdent(tableSchema.isEmpty() ? node.schema : tableSchema,
                                              tableName, kind);
        if (trimmed.isEmpty())
            return QStringLiteral("COMMENT ON TRIGGER ") + qIdent(triggerName, kind) +
                   QStringLiteral(" ON ") + target + QStringLiteral(" IS NULL");
        return QStringLiteral("COMMENT ON TRIGGER ") + qIdent(triggerName, kind) +
               QStringLiteral(" ON ") + target + QStringLiteral(" IS ") +
               escapeSqlLiteral(trimmed, kind);
    }
    if (kind == K::Db2) {
        const QString target = qualifiedIdent(node.schema, triggerName, kind);
        return QStringLiteral("COMMENT ON TRIGGER ") + target + QStringLiteral(" IS ") +
               escapeSqlLiteral(trimmed, kind);
    }
    if (kind == K::SQLServer) {
        if (tableName.trimmed().isEmpty())
            return {};
        const QString owner = tableSchema.isEmpty()
            ? (node.schema.isEmpty() ? QStringLiteral("dbo") : node.schema)
            : tableSchema;
        const QString commonArgs =
            QStringLiteral(" @name=N'MS_Description', @level0type=N'SCHEMA', @level0name=") +
            escapeSqlServerNString(owner) +
            QStringLiteral(", @level1type=N'TABLE', @level1name=") + escapeSqlServerNString(tableName) +
            QStringLiteral(", @level2type=N'TRIGGER', @level2name=") + escapeSqlServerNString(triggerName);
        if (trimmed.isEmpty()) {
            if (!hadExistingComment)
                return {};
            return QStringLiteral("EXEC sys.sp_dropextendedproperty") + commonArgs;
        }
        const QString proc = hadExistingComment
            ? QStringLiteral("EXEC sys.sp_updateextendedproperty")
            : QStringLiteral("EXEC sys.sp_addextendedproperty");
        return proc + QStringLiteral(" @value=") + escapeSqlServerNString(trimmed) +
               QStringLiteral(",") + commonArgs;
    }
    return {};
}

CatalogNode triggerFunctionNode(const SourceDefinition &triggerDefinition,
                                const CatalogNode &fallbackNode) {
    const QString oid = triggerDefinition.creationContext.value(QStringLiteral("functionOid")).toString();
    static const QRegularExpression oidRe(QStringLiteral("^[1-9][0-9]{0,9}$"));
    if (!oidRe.match(oid).hasMatch())
        throw std::runtime_error("无法定位触发函数");
    const QString fnName = triggerDefinition.creationContext.value(QStringLiteral("functionName")).toString();
    if (fnName.isEmpty())
        throw std::runtime_error("无法定位触发函数");
    CatalogNode function = triggerDefinition.node;
    function.kind = QStringLiteral("function");
    if (function.database.isEmpty())
        function.database = fallbackNode.database;
    const QString fnSchema = triggerDefinition.creationContext.value(QStringLiteral("functionSchema")).toString();
    function.schema = fnSchema.isEmpty() ? fallbackNode.schema : fnSchema;
    function.object = function.name = fnName;
    function.key = oid;
    function.detail.clear();
    function.comment.clear();
    function.expandable = true;
    return function;
}

} // namespace quesail
