// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_param_template.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <algorithm>
#include <memory>

namespace quesail {
namespace {

constexpr const char *kHistoryGroup = "SqlParamHistory";
constexpr const char *kHistoryKeysKey = "keys";

struct ParamOccurrence {
    int start = 0;
    int length = 0;
    QString name;
    SqlParamSyntax syntax = SqlParamSyntax::Colon;
    int line = 1;
    int column = 1;
};

bool isIdentStart(QChar ch) {
    return (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) ||
           (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) ||
           ch == QLatin1Char('_');
}

bool isIdentChar(QChar ch) {
    return isIdentStart(ch) || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'));
}

bool isParamNameChar(QChar ch) {
    return isIdentChar(ch) || ch == QLatin1Char('.') || ch == QLatin1Char('-');
}

bool isDollarTagChar(QChar ch) {
    return isIdentChar(ch);
}

QVector<ParamOccurrence> scanOccurrencesInternal(const QString &sql, const SqlTemplateScanOptions &options) {
    QVector<ParamOccurrence> hits;
    const int n = int(sql.size());
    int i = 0;
    int line = 1;
    int col = 1;

    auto advance = [&](int count) {
        for (int k = 0; k < count && i < n; ++k) {
            if (sql.at(i) == QLatin1Char('\n')) {
                ++line;
                col = 1;
            } else {
                ++col;
            }
            ++i;
        }
    };

    while (i < n) {
        const QChar ch = sql.at(i);

        // Single-line comment: -- ...
        if (ch == QLatin1Char('-') && i + 1 < n && sql.at(i + 1) == QLatin1Char('-')) {
            advance(2);
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                advance(1);
            continue;
        }

        // Block comment: /* ... */
        if (ch == QLatin1Char('/') && i + 1 < n && sql.at(i + 1) == QLatin1Char('*')) {
            advance(2);
            while (i < n) {
                if (sql.at(i) == QLatin1Char('*') && i + 1 < n && sql.at(i + 1) == QLatin1Char('/')) {
                    advance(2);
                    break;
                }
                advance(1);
            }
            continue;
        }

        // Single-quoted string literal: '...' (handles '' and \' escapes)
        if (ch == QLatin1Char('\'')) {
            advance(1);
            while (i < n) {
                if (sql.at(i) == QLatin1Char('\\') && i + 1 < n) {
                    advance(2);
                    continue;
                }
                if (sql.at(i) == QLatin1Char('\'')) {
                    if (i + 1 < n && sql.at(i + 1) == QLatin1Char('\'')) {
                        advance(2);
                        continue;
                    }
                    advance(1);
                    break;
                }
                advance(1);
            }
            continue;
        }

        // Double-quoted identifier: "..."
        if (ch == QLatin1Char('"')) {
            advance(1);
            while (i < n) {
                if (sql.at(i) == QLatin1Char('"')) {
                    if (i + 1 < n && sql.at(i + 1) == QLatin1Char('"')) {
                        advance(2);
                        continue;
                    }
                    advance(1);
                    break;
                }
                advance(1);
            }
            continue;
        }

        // Backtick-quoted identifier: `...`
        if (ch == QLatin1Char('`')) {
            advance(1);
            while (i < n) {
                if (sql.at(i) == QLatin1Char('`')) {
                    if (i + 1 < n && sql.at(i + 1) == QLatin1Char('`')) {
                        advance(2);
                        continue;
                    }
                    advance(1);
                    break;
                }
                advance(1);
            }
            continue;
        }

        // Mustache placeholder: {{name}} (skip {{snippet:...}} and {{query:...}})
        if (ch == QLatin1Char('{') && i + 1 < n && sql.at(i + 1) == QLatin1Char('{')) {
            const int startIdx = i;
            const int startLine = line;
            const int startCol = col;
            const int closeIdx = sql.indexOf(QLatin1String("}}"), i + 2);
            if (closeIdx > i + 2) {
                const QString inner = sql.mid(i + 2, closeIdx - (i + 2)).trimmed();
                const bool isDirective = inner.startsWith(QLatin1String("snippet:"), Qt::CaseInsensitive) ||
                                         inner.startsWith(QLatin1String("query:"), Qt::CaseInsensitive);
                bool validName = !inner.isEmpty() && !isDirective && isIdentStart(inner.at(0));
                if (validName) {
                    for (int k = 1; k < int(inner.size()); ++k) {
                        if (!isParamNameChar(inner.at(k))) {
                            validName = false;
                            break;
                        }
                    }
                }
                if (validName) {
                    if (options.allowMustache) {
                        hits.append(ParamOccurrence{startIdx, (closeIdx + 2) - startIdx, inner,
                                                    SqlParamSyntax::Mustache, startLine, startCol});
                    }
                    advance((closeIdx + 2) - startIdx);
                    continue;
                }
            }
            advance(2);
            continue;
        }

        // Dollar-brace placeholder: ${name} or PostgreSQL dollar-quoted string $tag$...$tag$
        if (ch == QLatin1Char('$')) {
            if (i + 1 < n && sql.at(i + 1) == QLatin1Char('{')) {
                const int startIdx = i;
                const int startLine = line;
                const int startCol = col;
                const int closeIdx = sql.indexOf(QLatin1Char('}'), i + 2);
                if (closeIdx > i + 2) {
                    const QString inner = sql.mid(i + 2, closeIdx - (i + 2)).trimmed();
                    bool validName = !inner.isEmpty() && isIdentStart(inner.at(0));
                    if (validName) {
                        for (int k = 1; k < int(inner.size()); ++k) {
                            if (!isParamNameChar(inner.at(k))) {
                                validName = false;
                                break;
                            }
                        }
                    }
                    if (validName) {
                        if (options.allowDollarBrace) {
                            hits.append(ParamOccurrence{startIdx, (closeIdx + 1) - startIdx, inner,
                                                        SqlParamSyntax::DollarBrace, startLine, startCol});
                        }
                        advance((closeIdx + 1) - startIdx);
                        continue;
                    }
                }
                advance(2);
                continue;
            }
            // Check PostgreSQL $tag$...$tag$
            int tagEnd = i + 1;
            if (tagEnd < n && (sql.at(tagEnd) == QLatin1Char('$') || isIdentStart(sql.at(tagEnd)))) {
                while (tagEnd < n && sql.at(tagEnd) != QLatin1Char('$') && isDollarTagChar(sql.at(tagEnd)))
                    ++tagEnd;
                if (tagEnd < n && sql.at(tagEnd) == QLatin1Char('$')) {
                    const QString tag = sql.mid(i, tagEnd - i + 1);
                    const int bodyEnd = sql.indexOf(tag, tagEnd + 1);
                    if (bodyEnd > tagEnd) {
                        advance((bodyEnd + int(tag.size())) - i);
                        continue;
                    }
                }
            }
            advance(1);
            continue;
        }

        // Colon placeholder: :name (skip PostgreSQL :: casts and ident:foo)
        if (ch == QLatin1Char(':')) {
            if (i + 1 < n && sql.at(i + 1) == QLatin1Char(':')) {
                advance(2);
                continue;
            }
            if (i + 1 < n && sql.at(i + 1) == QLatin1Char('=')) {
                advance(2);
                continue;
            }
            const bool prevBlocked = (i > 0) && (isIdentChar(sql.at(i - 1)) || sql.at(i - 1) == QLatin1Char(':'));
            if (!prevBlocked && i + 1 < n && isIdentStart(sql.at(i + 1))) {
                const int startIdx = i;
                const int startLine = line;
                const int startCol = col;
                int endIdx = i + 2;
                while (endIdx < n && isIdentChar(sql.at(endIdx)))
                    ++endIdx;
                // Avoid matching trailing ':' as in HH:MM or namespace::sym
                const bool followedByColon = (endIdx < n && sql.at(endIdx) == QLatin1Char(':'));
                if (!followedByColon) {
                    if (options.allowColon) {
                        const QString name = sql.mid(i + 1, endIdx - (i + 1));
                        hits.append(ParamOccurrence{startIdx, endIdx - startIdx, name,
                                                    SqlParamSyntax::Colon, startLine, startCol});
                    }
                    advance(endIdx - startIdx);
                    continue;
                }
            }
            advance(1);
            continue;
        }

        advance(1);
    }
    return hits;
}

std::unique_ptr<QSettings> openHistorySettings(const QString &overridePath) {
    if (!overridePath.isEmpty())
        return std::make_unique<QSettings>(overridePath, QSettings::IniFormat);
    return std::make_unique<QSettings>();
}

bool usesBackslashStringEscapes(DatabaseKind driver) {
    return isMySqlFamily(driver);
}

QString normalizeHistoryKey(const QString &paramName) {
    return paramName.trimmed().toLower();
}

} // namespace

QString sqlParamSyntaxBadge(const SqlTemplateParam &param) {
    switch (param.syntax) {
    case SqlParamSyntax::Colon:
        return QLatin1Char(':') + param.name;
    case SqlParamSyntax::Mustache:
        return QLatin1String("{{") + param.name + QLatin1String("}}");
    case SqlParamSyntax::DollarBrace:
        return QLatin1String("${") + param.name + QLatin1Char('}');
    }
    return param.name;
}

QueryParameterType inferSqlParamType(const QString &name) {
    const QString lower = name.trimmed().toLower();
    if (lower.isEmpty())
        return QueryParameterType::Text;
    if (lower.startsWith(QLatin1String("is_")) || lower.startsWith(QLatin1String("has_")) ||
        lower == QLatin1String("enabled") || lower == QLatin1String("active") ||
        lower == QLatin1String("deleted")) {
        return QueryParameterType::Boolean;
    }
    if (lower.endsWith(QLatin1String("_at")) || lower.contains(QLatin1String("time")) ||
        lower.endsWith(QLatin1String("_ts")) || lower == QLatin1String("ts")) {
        return QueryParameterType::Timestamp;
    }
    if (lower.contains(QLatin1String("date")) || lower.endsWith(QLatin1String("_day")) ||
        lower == QLatin1String("day") || lower == QLatin1String("dt")) {
        return QueryParameterType::Date;
    }
    if (lower.contains(QLatin1String("amount")) || lower.contains(QLatin1String("price")) ||
        lower.contains(QLatin1String("rate")) || lower.contains(QLatin1String("ratio")) ||
        lower.contains(QLatin1String("score")) || lower.contains(QLatin1String("total_usd"))) {
        return QueryParameterType::ExactNumber;
    }
    if (lower == QLatin1String("id") || lower.endsWith(QLatin1String("_id")) ||
        (lower.endsWith(QLatin1String("id")) && lower.size() > 2 && lower.at(lower.size() - 3) == QLatin1Char('_')) ||
        lower.contains(QLatin1String("count")) || lower.contains(QLatin1String("limit")) ||
        lower.contains(QLatin1String("offset")) || lower.contains(QLatin1String("page")) ||
        lower == QLatin1String("year") || lower == QLatin1String("month")) {
        return QueryParameterType::Integer;
    }
    return QueryParameterType::Text;
}

bool isSensitiveSqlParamName(const QString &name) {
    const QString lower = name.trimmed().toLower();
    if (lower.isEmpty())
        return false;
    static const QStringList kMarkers = {
        QStringLiteral("password"),
        QStringLiteral("passwd"),
        QStringLiteral("pwd"),
        QStringLiteral("secret"),
        QStringLiteral("token"),
        QStringLiteral("api_key"),
        QStringLiteral("apikey"),
        QStringLiteral("private_key"),
        QStringLiteral("privatekey"),
        QStringLiteral("credential"),
    };
    for (const QString &marker : kMarkers) {
        if (lower.contains(marker))
            return true;
    }
    return false;
}

bool hasTemplateSqlParameters(const QString &sql, const SqlTemplateScanOptions &options) {
    return (options.allowColon && sql.contains(QLatin1Char(':'))) ||
           (options.allowMustache && sql.contains(QLatin1String("{{"))) ||
           (options.allowDollarBrace && sql.contains(QLatin1String("${")));
}

QVector<SqlTemplateParam> scanTemplateSqlParameters(const QString &sql, const SqlTemplateScanOptions &options) {
    const auto occurrences = scanOccurrencesInternal(sql, options);
    QVector<SqlTemplateParam> result;
    QHash<QString, int> indexByName;
    for (const ParamOccurrence &occ : occurrences) {
        const auto it = indexByName.constFind(occ.name);
        if (it != indexByName.constEnd()) {
            result[it.value()].occurrenceCount += 1;
            continue;
        }
        SqlTemplateParam param;
        param.name = occ.name;
        param.syntax = occ.syntax;
        param.inferredType = inferSqlParamType(occ.name);
        param.occurrenceCount = 1;
        param.firstLine = occ.line;
        param.firstColumn = occ.column;
        indexByName.insert(occ.name, int(result.size()));
        result.append(param);
    }
    return result;
}

QString formatSqlParamLiteral(DatabaseKind driver,
                              QueryParameterType type,
                              const QVariant &value,
                              bool rawExpression) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (rawExpression)
        return value.toString();

    switch (type) {
    case QueryParameterType::Integer: {
        bool ok = false;
        const qlonglong iv = value.toLongLong(&ok);
        if (ok)
            return QString::number(iv);
        return value.toString().trimmed();
    }
    case QueryParameterType::ExactNumber:
    case QueryParameterType::Real: {
        const QString s = value.toString().trimmed();
        bool ok = false;
        s.toDouble(&ok);
        if (ok)
            return s;
        return value.toString().trimmed();
    }
    case QueryParameterType::Boolean: {
        const bool b = value.toBool();
        if (driver == DatabaseKind::SQLite || driver == DatabaseKind::SQLServer ||
            driver == DatabaseKind::Oracle || driver == DatabaseKind::Dameng) {
            return b ? QStringLiteral("1") : QStringLiteral("0");
        }
        return b ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    }
    case QueryParameterType::Binary: {
        QString hex = value.toString().trimmed();
        if (hex.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
            hex = hex.mid(2);
        return QStringLiteral("X'") + hex + QLatin1Char('\'');
    }
    case QueryParameterType::Date:
    case QueryParameterType::Time:
    case QueryParameterType::Timestamp:
    case QueryParameterType::Text:
    case QueryParameterType::Unknown:
        break;
    }

    QString escaped = value.toString();
    if (usesBackslashStringEscapes(driver))
        escaped.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
    escaped.replace(QLatin1Char('\''), QLatin1String("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString renderTemplateSqlParameters(DatabaseKind driver,
                                    const QString &sql,
                                    const QHash<QString, QVariant> &values,
                                    const QHash<QString, QueryParameterType> &types,
                                    const QSet<QString> &rawParams,
                                    const SqlTemplateScanOptions &options) {
    const auto occurrences = scanOccurrencesInternal(sql, options);
    if (occurrences.isEmpty())
        return sql;

    QString out = sql;
    for (int i = int(occurrences.size()) - 1; i >= 0; --i) {
        const ParamOccurrence &occ = occurrences.at(i);
        if (!values.contains(occ.name))
            continue;
        const QueryParameterType type = types.value(occ.name, inferSqlParamType(occ.name));
        const bool isRaw = rawParams.contains(occ.name);
        const QString replacement = formatSqlParamLiteral(driver, type, values.value(occ.name), isRaw);
        out.replace(occ.start, occ.length, replacement);
    }
    return out;
}

SqlParamHistoryStore::SqlParamHistoryStore(const QString &iniPathOverride)
    : iniPathOverride_(iniPathOverride) {}

QVector<SqlParamHistoryEntry> SqlParamHistoryStore::recentEntries(const QString &paramName) const {
    if (isSensitiveSqlParamName(paramName))
        return {};
    const QString key = normalizeHistoryKey(paramName);
    if (key.isEmpty())
        return {};
    auto settings = openHistorySettings(iniPathOverride_);
    settings->beginGroup(QLatin1String(kHistoryGroup));
    const QByteArray raw = settings->value(key).toByteArray();
    settings->endGroup();
    if (raw.isEmpty())
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (!doc.isArray())
        return {};
    QVector<SqlParamHistoryEntry> entries;
    const QJsonArray arr = doc.array();
    entries.reserve(arr.size());
    for (const QJsonValue &val : arr) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        SqlParamHistoryEntry entry;
        entry.value = obj.value(QLatin1String("v")).toString();
        entry.type = static_cast<QueryParameterType>(obj.value(QLatin1String("t")).toInt(int(QueryParameterType::Text)));
        entry.isNull = obj.value(QLatin1String("n")).toBool(false);
        entry.rawExpression = obj.value(QLatin1String("r")).toBool(false);
        entries.append(entry);
    }
    return entries;
}

std::optional<SqlParamHistoryEntry> SqlParamHistoryStore::lastEntry(const QString &paramName) const {
    const auto entries = recentEntries(paramName);
    if (entries.isEmpty())
        return std::nullopt;
    return entries.first();
}

void SqlParamHistoryStore::recordEntry(const QString &paramName, const SqlParamHistoryEntry &entry) {
    if (isSensitiveSqlParamName(paramName))
        return;
    const QString key = normalizeHistoryKey(paramName);
    if (key.isEmpty())
        return;

    QVector<SqlParamHistoryEntry> entries = recentEntries(paramName);
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const SqlParamHistoryEntry &existing) {
                      return existing.value == entry.value && existing.type == entry.type &&
                             existing.isNull == entry.isNull && existing.rawExpression == entry.rawExpression;
                  }),
                  entries.end());
    entries.prepend(entry);
    while (int(entries.size()) > kMaxEntriesPerKey)
        entries.removeLast();

    QJsonArray arr;
    for (const SqlParamHistoryEntry &item : entries) {
        QJsonObject obj;
        obj.insert(QLatin1String("v"), item.value);
        obj.insert(QLatin1String("t"), int(item.type));
        obj.insert(QLatin1String("n"), item.isNull);
        obj.insert(QLatin1String("r"), item.rawExpression);
        arr.append(obj);
    }

    auto settings = openHistorySettings(iniPathOverride_);
    settings->beginGroup(QLatin1String(kHistoryGroup));
    QStringList keys = settings->value(QLatin1String(kHistoryKeysKey)).toStringList();
    keys.removeAll(key);
    keys.prepend(key);
    while (int(keys.size()) > kMaxKeys) {
        const QString evicted = keys.takeLast();
        settings->remove(evicted);
    }
    settings->setValue(QLatin1String(kHistoryKeysKey), keys);
    settings->setValue(key, QJsonDocument(arr).toJson(QJsonDocument::Compact));
    settings->endGroup();
    settings->sync();
}

void SqlParamHistoryStore::clearAll() {
    auto settings = openHistorySettings(iniPathOverride_);
    settings->beginGroup(QLatin1String(kHistoryGroup));
    settings->remove(QString());
    settings->endGroup();
    settings->sync();
}

} // namespace quesail
