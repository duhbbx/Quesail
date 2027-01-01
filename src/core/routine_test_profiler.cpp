// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/routine_test_profiler.hpp"

#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>

namespace quesail {
namespace {

bool isOracleFamily(DatabaseKind driver) {
    return usesOracleSql(driver) || driver == DatabaseKind::Dameng ||
           driver == DatabaseKind::YashanDb;
}

bool isPostgresFamily(DatabaseKind driver) {
    return usesPostgresCompatibleSql(driver) || driver == DatabaseKind::CustomPostgres;
}

QString escapeSqlLiteral(const QString &s) {
    QString out = s;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

QString quoteOracleIdentIfNeeded(const QString &ident) {
    if (ident.isEmpty())
        return ident;
    static const QRegularExpression simple(QStringLiteral(R"(^[A-Za-z_][A-Za-z0-9_$#]*$)"));
    if (simple.match(ident).hasMatch())
        return ident;
    QString escaped = ident;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quotePgIdentIfNeeded(const QString &ident) {
    if (ident.isEmpty())
        return ident;
    static const QRegularExpression simple(QStringLiteral(R"(^[a-z_][a-z0-9_$]*$)"));
    if (simple.match(ident).hasMatch())
        return ident;
    QString escaped = ident;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString directionToKey(RoutineParamDirection dir) {
    switch (dir) {
    case RoutineParamDirection::In: return QStringLiteral("IN");
    case RoutineParamDirection::Out: return QStringLiteral("OUT");
    case RoutineParamDirection::InOut: return QStringLiteral("IN_OUT");
    case RoutineParamDirection::Return: return QStringLiteral("RETURN");
    }
    return QStringLiteral("IN");
}

RoutineParamDirection directionFromKey(const QString &key) {
    const QString upper = key.trimmed().toUpper();
    if (upper == QLatin1String("OUT"))
        return RoutineParamDirection::Out;
    if (upper == QLatin1String("IN_OUT") || upper == QLatin1String("INOUT") ||
        upper == QLatin1String("IN OUT"))
        return RoutineParamDirection::InOut;
    if (upper == QLatin1String("RETURN") || upper == QLatin1String("RETURNS"))
        return RoutineParamDirection::Return;
    return RoutineParamDirection::In;
}

bool isRefCursorType(const QString &typeStr) {
    const QString upper = typeStr.toUpper();
    return upper.contains(QStringLiteral("REFCURSOR")) ||
           upper.contains(QStringLiteral("REF CURSOR")) ||
           upper.contains(QStringLiteral("SYS_REFCURSOR"));
}

bool isNumericType(const QString &typeStr) {
    const QString u = typeStr.toUpper();
    return u.contains(QStringLiteral("NUMBER")) || u.contains(QStringLiteral("INT")) ||
           u.contains(QStringLiteral("DEC")) || u.contains(QStringLiteral("NUMERIC")) ||
           u.contains(QStringLiteral("FLOAT")) || u.contains(QStringLiteral("DOUBLE")) ||
           u.contains(QStringLiteral("REAL")) || u.contains(QStringLiteral("BIGINT")) ||
           u.contains(QStringLiteral("SMALLINT")) || u.contains(QStringLiteral("SERIAL"));
}

bool isBoolType(const QString &typeStr) {
    const QString u = typeStr.toUpper();
    return u.contains(QStringLiteral("BOOL"));
}

QString formatParamLiteral(const RoutineParamSpec &p, DatabaseKind driver) {
    if (p.isNull || (p.value.isEmpty() && p.defaultValue.isEmpty()))
        return QStringLiteral("NULL");
    const QString val = p.value.isEmpty() ? p.defaultValue : p.value;
    if (val.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("NULL");
    if (isNumericType(p.dataType)) {
        bool ok = false;
        val.toDouble(&ok);
        if (ok)
            return val;
    }
    if (isBoolType(p.dataType)) {
        const QString lower = val.toLower();
        if (lower == QLatin1String("true") || lower == QLatin1String("false"))
            return lower.toUpper();
    }
    if (val.startsWith(QLatin1Char('\'')) && val.endsWith(QLatin1Char('\'')) && val.size() >= 2)
        return val;
    Q_UNUSED(driver);
    return escapeSqlLiteral(val);
}

QString sanitizeLocalVarName(const QString &name, int index) {
    QString out = name.trimmed();
    if (out.startsWith(QLatin1Char('\"')) && out.endsWith(QLatin1Char('\"')) && out.size() >= 2)
        out = out.mid(1, int(out.size()) - 2);
    out.replace(QRegularExpression(QStringLiteral(R"([^A-Za-z0-9_])")), QStringLiteral("_"));
    if (out.isEmpty())
        out = QStringLiteral("p_%1").arg(index + 1);
    return QStringLiteral("v_%1").arg(out);
}

QStringList splitTopLevelCommas(const QString &text) {
    QStringList parts;
    QString cur;
    int depth = 0;
    bool inSingle = false;
    bool inDouble = false;
    const int n = int(text.size());
    for (int i = 0; i < n; ++i) {
        const QChar ch = text.at(i);
        const QChar next = (i + 1 < n) ? text.at(i + 1) : QChar();
        if (inSingle) {
            cur.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\'')) {
                    cur.append(next);
                    ++i;
                } else {
                    inSingle = false;
                }
            }
            continue;
        }
        if (inDouble) {
            cur.append(ch);
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"')) {
                    cur.append(next);
                    ++i;
                } else {
                    inDouble = false;
                }
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inSingle = true;
            cur.append(ch);
        } else if (ch == QLatin1Char('"')) {
            inDouble = true;
            cur.append(ch);
        } else if (ch == QLatin1Char('(')) {
            ++depth;
            cur.append(ch);
        } else if (ch == QLatin1Char(')')) {
            if (depth > 0)
                --depth;
            cur.append(ch);
        } else if (ch == QLatin1Char(',') && depth == 0) {
            const QString t = cur.trimmed();
            if (!t.isEmpty())
                parts.append(t);
            cur.clear();
        } else {
            cur.append(ch);
        }
    }
    const QString t = cur.trimmed();
    if (!t.isEmpty())
        parts.append(t);
    return parts;
}

QString stripSqlComments(const QString &sql) {
    QString out;
    out.reserve(int(sql.size()));
    const int n = int(sql.size());
    bool inSingle = false;
    bool inLine = false;
    bool inBlock = false;
    for (int i = 0; i < n; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();
        if (inLine) {
            if (ch == QLatin1Char('\n')) {
                inLine = false;
                out.append(ch);
            }
            continue;
        }
        if (inBlock) {
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                ++i;
                inBlock = false;
                out.append(QLatin1Char(' '));
            }
            continue;
        }
        if (inSingle) {
            out.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\'')) {
                    out.append(next);
                    ++i;
                } else {
                    inSingle = false;
                }
            }
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            ++i;
            inLine = true;
            continue;
        }
        if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            ++i;
            inBlock = true;
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inSingle = true;
        }
        out.append(ch);
    }
    return out;
}

QString findMatchingParenContent(const QString &text, int openPos, int *closePosOut) {
    if (openPos < 0 || openPos >= int(text.size()) || text.at(openPos) != QLatin1Char('('))
        return {};
    int depth = 1;
    bool inSingle = false;
    const int n = int(text.size());
    for (int i = openPos + 1; i < n; ++i) {
        const QChar ch = text.at(i);
        if (inSingle) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < n && text.at(i + 1) == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('(')) {
            ++depth;
        } else if (ch == QLatin1Char(')')) {
            --depth;
            if (depth == 0) {
                if (closePosOut)
                    *closePosOut = i;
                return text.mid(openPos + 1, i - openPos - 1);
            }
        }
    }
    return {};
}

QString defaultOracleVarType(const RoutineParamSpec &p) {
    const QString t = p.dataType.trimmed();
    if (t.isEmpty())
        return QStringLiteral("VARCHAR2(4000)");
    const QString upper = t.toUpper();
    if (upper == QLatin1String("VARCHAR2") || upper == QLatin1String("NVARCHAR2") ||
        upper == QLatin1String("CHAR") || upper == QLatin1String("NCHAR")) {
        return upper + QStringLiteral("(4000)");
    }
    if (upper == QLatin1String("VARCHAR"))
        return QStringLiteral("VARCHAR2(4000)");
    return t;
}

QString qualifiedName(const SourceDefinition &def, DatabaseKind driver) {
    const QString schema = def.node.schema.trimmed();
    const QString name = def.node.object.trimmed().isEmpty() ? def.node.name.trimmed()
                                                             : def.node.object.trimmed();
    auto quoteSegments = [&](const QString &raw) {
        const QStringList parts = raw.split(QLatin1Char('.'), Qt::SkipEmptyParts);
        QStringList quoted;
        for (int i = 0; i < int(parts.size()); ++i) {
            quoted.append(isPostgresFamily(driver)
                              ? quotePgIdentIfNeeded(parts.at(i).trimmed())
                              : quoteOracleIdentIfNeeded(parts.at(i).trimmed()));
        }
        return quoted.join(QLatin1Char('.'));
    };
    const QString qObj = quoteSegments(name);
    if (schema.isEmpty())
        return qObj;
    const QString qSchema = isPostgresFamily(driver)
                                ? quotePgIdentIfNeeded(schema)
                                : quoteOracleIdentIfNeeded(schema);
    return qSchema + QLatin1Char('.') + qObj;
}

QString linePreviewAt(const QStringList &srcLines, int oneBasedLine) {
    if (oneBasedLine < 1 || oneBasedLine > int(srcLines.size()))
        return {};
    QString s = srcLines.at(oneBasedLine - 1).trimmed();
    if (s.size() > 140)
        s = s.left(137) + QStringLiteral("...");
    return s;
}

QStringList splitSourceLines(const QString &sourceText) {
    QString norm = sourceText;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    norm.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return norm.split(QLatin1Char('\n'));
}

QString csvEscape(const QString &v) {
    bool q = v.contains(QLatin1Char(',')) || v.contains(QLatin1Char('"')) ||
             v.contains(QLatin1Char('\n')) || v.contains(QLatin1Char('\r'));
    if (!q)
        return v;
    QString e = v;
    e.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + e + QLatin1Char('"');
}

QString markdownEscape(const QString &v) {
    QString e = v;
    e.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    e.replace(QLatin1Char('\n'), QStringLiteral(" "));
    e.replace(QLatin1Char('\r'), QString());
    return e;
}

void computeHotspots(RoutineProfileReport &report) {
    qint64 total = 0;
    qint64 linesExecuted = 0;
    for (const auto &l : report.lines) {
        total += qMax<qint64>(0, l.totalTimeUs);
        if (l.executions > 0)
            ++linesExecuted;
    }
    report.totalTimeUs = total;
    report.totalLinesExecuted = linesExecuted;
    qint64 hotspots = 0;
    for (auto &l : report.lines) {
        l.percentOfTotal = (total > 0) ? (double(l.totalTimeUs) * 100.0 / double(total)) : 0.0;
        l.isHotspot = (l.percentOfTotal >= 20.0 && l.totalTimeUs > 0);
        if (l.isHotspot)
            ++hotspots;
    }
    report.hotspotLineCount = hotspots;
    std::sort(report.lines.begin(), report.lines.end(),
              [](const RoutineProfileLineStat &a, const RoutineProfileLineStat &b) {
                  if (a.totalTimeUs != b.totalTimeUs)
                      return a.totalTimeUs > b.totalTimeUs;
                  return a.lineNumber < b.lineNumber;
              });
}

} // namespace

bool supportsRoutineTestWindow(DatabaseKind driver) {
    static constexpr DatabaseKind kSupported[] = {
        DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle, DatabaseKind::Dameng,
        DatabaseKind::YashanDb, DatabaseKind::PostgreSQL, DatabaseKind::CustomPostgres,
        DatabaseKind::Kingbase, DatabaseKind::UxDb, DatabaseKind::OpenGauss,
        DatabaseKind::GaussDb, DatabaseKind::MogDb, DatabaseKind::HighGo,
        DatabaseKind::Vastbase,
    };
    for (int i = 0; i < int(sizeof(kSupported) / sizeof(kSupported[0])); ++i) {
        if (kSupported[i] == driver)
            return true;
    }
    return false;
}

QString routineParamDirectionName(RoutineParamDirection direction) {
    switch (direction) {
    case RoutineParamDirection::In: return QStringLiteral("IN");
    case RoutineParamDirection::Out: return QStringLiteral("OUT");
    case RoutineParamDirection::InOut: return QStringLiteral("IN OUT");
    case RoutineParamDirection::Return: return QStringLiteral("RETURN");
    }
    return QStringLiteral("IN");
}

QVector<RoutineParamSpec> extractRoutineParameters(const SourceDefinition &def,
                                                   DatabaseKind driver) {
    QVector<RoutineParamSpec> result;

    // 1. Prefer structured metadata from SourceDefinition::parameters when present
    if (!def.parameters.isEmpty()) {
        for (const CatalogNode &cn : def.parameters) {
            RoutineParamSpec p;
            p.name = cn.name.trimmed();
            const QString detail = cn.detail.trimmed();
            if (p.name.isEmpty() || p.name.compare(QStringLiteral("<return>"), Qt::CaseInsensitive) == 0) {
                p.name = QStringLiteral("result");
                p.direction = RoutineParamDirection::Return;
                p.dataType = detail;
            } else {
                static const QRegularExpression modeRe(
                    QStringLiteral(R"(^(IN\s+OUT|INOUT|OUT|IN|RETURN|RETURNS)\b\s*(.*)$)"),
                    QRegularExpression::CaseInsensitiveOption);
                const QRegularExpressionMatch m = modeRe.match(detail);
                if (m.hasMatch()) {
                    p.direction = directionFromKey(m.captured(1));
                    p.dataType = m.captured(2).trimmed();
                } else {
                    const QString modeProp = cn.tableProperties.value(QStringLiteral("mode")).toString();
                    p.direction = modeProp.isEmpty() ? RoutineParamDirection::In
                                                     : directionFromKey(modeProp);
                    p.dataType = detail;
                }
            }
            p.isRefCursor = isRefCursorType(p.dataType);
            result.append(p);
        }
        return result;
    }

    // 2. Parse signature header from SQL source
    const QString cleaned = stripSqlComments(def.sql);
    if (cleaned.trimmed().isEmpty())
        return result;

    static const QRegularExpression headerRe(
        QStringLiteral(R"(\b(PROCEDURE|FUNCTION)\s+(?:"[^"]+"|[A-Za-z0-9_$#.]+)\s*)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch hm = headerRe.match(cleaned);
    if (!hm.hasMatch())
        return result;

    const bool isFunc = (hm.captured(1).compare(QStringLiteral("FUNCTION"), Qt::CaseInsensitive) == 0);
    int afterName = hm.capturedEnd();
    while (afterName < int(cleaned.size()) && cleaned.at(afterName).isSpace())
        ++afterName;

    int afterParams = afterName;
    if (afterName < int(cleaned.size()) && cleaned.at(afterName) == QLatin1Char('(')) {
        int closePos = -1;
        const QString paramList = findMatchingParenContent(cleaned, afterName, &closePos);
        if (closePos >= 0) {
            afterParams = closePos + 1;
            const QStringList entries = splitTopLevelCommas(paramList);
            for (int i = 0; i < int(entries.size()); ++i) {
                QString entry = entries.at(i).trimmed();
                if (entry.isEmpty())
                    continue;
                RoutineParamSpec p;

                // Extract DEFAULT / := value
                static const QRegularExpression defRe(
                    QStringLiteral(R"(\s+(?:DEFAULT|:=)\s+(.+)$)"),
                    QRegularExpression::CaseInsensitiveOption);
                const QRegularExpressionMatch dm = defRe.match(entry);
                if (dm.hasMatch()) {
                    p.defaultValue = dm.captured(1).trimmed();
                    entry = entry.left(dm.capturedStart()).trimmed();
                }

                // PostgreSQL can put direction FIRST: IN p_id int, OUT p_name text, INOUT p_x int
                // Oracle/Dameng puts name FIRST: p_id IN NUMBER, p_out OUT NOCOPY SYS_REFCURSOR
                static const QRegularExpression pgDirFirstRe(
                    QStringLiteral(R"(^(IN\s+OUT|INOUT|OUT|IN|VARIADIC)\s+("[^"]+"|[A-Za-z_][A-Za-z0-9_$#]*)\s+(.+)$)"),
                    QRegularExpression::CaseInsensitiveOption);
                static const QRegularExpression oracleNameFirstRe(
                    QStringLiteral(R"(^("[^"]+"|[A-Za-z_][A-Za-z0-9_$#]*)\s+(IN\s+OUT|INOUT|OUT|IN)\s+(?:NOCOPY\s+)?(.+)$)"),
                    QRegularExpression::CaseInsensitiveOption);
                static const QRegularExpression plainRe(
                    QStringLiteral(R"(^("[^"]+"|[A-Za-z_][A-Za-z0-9_$#]*)\s+(.+)$)"));

                const QRegularExpressionMatch om = oracleNameFirstRe.match(entry);
                const QRegularExpressionMatch pm = pgDirFirstRe.match(entry);
                if (isPostgresFamily(driver) && pm.hasMatch()) {
                    p.direction = directionFromKey(pm.captured(1));
                    p.name = pm.captured(2).trimmed();
                    p.dataType = pm.captured(3).trimmed();
                } else if (om.hasMatch()) {
                    p.name = om.captured(1).trimmed();
                    p.direction = directionFromKey(om.captured(2));
                    p.dataType = om.captured(3).trimmed();
                } else if (pm.hasMatch()) {
                    p.direction = directionFromKey(pm.captured(1));
                    p.name = pm.captured(2).trimmed();
                    p.dataType = pm.captured(3).trimmed();
                } else {
                    const QRegularExpressionMatch pl = plainRe.match(entry);
                    if (pl.hasMatch()) {
                        p.name = pl.captured(1).trimmed();
                        p.direction = RoutineParamDirection::In;
                        p.dataType = pl.captured(2).trimmed();
                    } else {
                        p.name = QStringLiteral("arg_%1").arg(i + 1);
                        p.direction = RoutineParamDirection::In;
                        p.dataType = entry;
                    }
                }
                p.isRefCursor = isRefCursorType(p.dataType);
                result.append(p);
            }
        }
    }

    // Parse RETURN / RETURNS clause for functions
    if (isFunc) {
        const QString tail = cleaned.mid(afterParams);
        static const QRegularExpression retRe(
            QStringLiteral(R"(^\s*RETURNS?\s+(TABLE\s*\([^)]*\)|SETOF\s+[^\s;]+|[^\s;]+(?:\s+CURSOR)?)(?=\s+(?:IS|AS|LANGUAGE|IMMUTABLE|STABLE|VOLATILE|DETERMINISTIC|PARALLEL|PIPELINED|RESULT_CACHE|BEGIN|\$\$|RETURN\b)|[\s;]|$))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        const QRegularExpressionMatch rm = retRe.match(tail);
        if (rm.hasMatch()) {
            const QString retType = rm.captured(1).trimmed().simplified();
            if (!retType.isEmpty() && retType.compare(QStringLiteral("VOID"), Qt::CaseInsensitive) != 0) {
                RoutineParamSpec ret;
                ret.name = QStringLiteral("result");
                ret.direction = RoutineParamDirection::Return;
                ret.dataType = retType;
                ret.isRefCursor = isRefCursorType(retType);
                result.append(ret);
            }
        }
    }

    return result;
}

QString generateRoutineTestBlock(const SourceDefinition &def,
                                 DatabaseKind driver,
                                 const QVector<RoutineParamSpec> &params,
                                 bool enableDbmsOutput) {
    const QString target = qualifiedName(def, driver);
    const bool isFunction = (def.node.kind.compare(QStringLiteral("function"), Qt::CaseInsensitive) == 0) ||
                            std::any_of(params.constBegin(), params.constEnd(),
                                        [](const RoutineParamSpec &p) {
                                            return p.direction == RoutineParamDirection::Return;
                                        });

    if (isOracleFamily(driver)) {
        QStringList declLines;
        QStringList initLines;
        QStringList callArgs;
        QStringList outLines;
        QString retVar;
        QString retType;
        bool hasRefCursor = false;

        for (int i = 0; i < int(params.size()); ++i) {
            const RoutineParamSpec &p = params.at(i);
            const QString vName = sanitizeLocalVarName(p.name, i);
            const QString vType = defaultOracleVarType(p);
            if (p.direction == RoutineParamDirection::Return) {
                retVar = vName;
                retType = vType;
                declLines.append(QStringLiteral("  %1 %2;").arg(vName, vType));
                if (p.isRefCursor) {
                    hasRefCursor = true;
                    if (driver == DatabaseKind::Oracle || driver == DatabaseKind::OceanBaseOracle) {
                        outLines.append(QStringLiteral("  IF %1 IS NOT NULL AND %1%ISOPEN THEN DBMS_SQL.RETURN_RESULT(%1); END IF;").arg(vName));
                    } else {
                        outLines.append(quesail::trText(QStringLiteral("  -- REF CURSOR: %1 (请在结果页签查看)")).arg(vName));
                    }
                } else if (enableDbmsOutput) {
                    outLines.append(QStringLiteral("  DBMS_OUTPUT.PUT_LINE('%1 = ' || TO_CHAR(%2));")
                                        .arg(p.name, vName));
                }
                continue;
            }
            declLines.append(QStringLiteral("  %1 %2;").arg(vName, vType));
            if (p.direction == RoutineParamDirection::In ||
                p.direction == RoutineParamDirection::InOut) {
                if (!p.isRefCursor)
                    initLines.append(QStringLiteral("  %1 := %2;").arg(vName, formatParamLiteral(p, driver)));
            }
            callArgs.append(QStringLiteral("%1 => %2").arg(quoteOracleIdentIfNeeded(p.name), vName));
            if (p.direction == RoutineParamDirection::Out ||
                p.direction == RoutineParamDirection::InOut) {
                if (p.isRefCursor) {
                    hasRefCursor = true;
                    if (driver == DatabaseKind::Oracle || driver == DatabaseKind::OceanBaseOracle) {
                        outLines.append(QStringLiteral("  IF %1 IS NOT NULL AND %1%ISOPEN THEN DBMS_SQL.RETURN_RESULT(%1); END IF;").arg(vName));
                    } else {
                        outLines.append(quesail::trText(QStringLiteral("  -- REF CURSOR: %1 (可在结果页签查看)")).arg(p.name));
                    }
                } else if (enableDbmsOutput) {
                    outLines.append(QStringLiteral("  DBMS_OUTPUT.PUT_LINE('%1 = ' || TO_CHAR(%2));")
                                        .arg(p.name, vName));
                }
            }
        }

        QString out;
        out += QStringLiteral("DECLARE\n");
        if (!declLines.isEmpty())
            out += declLines.join(QLatin1Char('\n')) + QLatin1Char('\n');
        out += QStringLiteral("BEGIN\n");
        if (enableDbmsOutput)
            out += QStringLiteral("  DBMS_OUTPUT.ENABLE(NULL);\n");
        if (!initLines.isEmpty())
            out += initLines.join(QLatin1Char('\n')) + QLatin1Char('\n');

        const QString argsJoined = callArgs.join(QStringLiteral(", "));
        if (isFunction && !retVar.isEmpty()) {
            out += QStringLiteral("  %1 := %2(%3);\n").arg(retVar, target, argsJoined);
        } else {
            out += QStringLiteral("  %1(%2);\n").arg(target, argsJoined);
        }
        if (hasRefCursor) {
            out += QStringLiteral("  -- 提示: 若需直接读取游标行，可在客户端将游标绑定为 OUT SYS_REFCURSOR\n");
        }
        if (!outLines.isEmpty())
            out += outLines.join(QLatin1Char('\n')) + QLatin1Char('\n');
        out += QStringLiteral("END;\n");
        return out;
    }

    // PostgreSQL / Kingbase / OpenGauss family
    QString returnType;
    bool returnsRefCursor = false;
    bool returnsTableOrSet = false;
    QStringList callArgs;
    QVector<RoutineParamSpec> outParams;

    for (const RoutineParamSpec &p : params) {
        if (p.direction == RoutineParamDirection::Return) {
            returnType = p.dataType.trimmed();
            returnsRefCursor = p.isRefCursor;
            const QString u = returnType.toUpper();
            returnsTableOrSet = u.startsWith(QStringLiteral("TABLE")) ||
                                u.startsWith(QStringLiteral("SETOF"));
            continue;
        }
        if (p.direction == RoutineParamDirection::Out) {
            outParams.append(p);
            continue;
        }
        callArgs.append(formatParamLiteral(p, driver));
        if (p.direction == RoutineParamDirection::InOut)
            outParams.append(p);
    }

    const QString argsJoined = callArgs.join(QStringLiteral(", "));
    if (!isFunction) {
        return QStringLiteral("CALL %1(%2);\n").arg(target, argsJoined);
    }
    if (returnsRefCursor) {
        return QStringLiteral(
                   "BEGIN;\n"
                   "SELECT %1(%2) AS cur;\n"
                   "-- FETCH ALL IN \"<cursor_name>\";\n"
                   "COMMIT;\n")
            .arg(target, argsJoined);
    }
    if (returnsTableOrSet) {
        return QStringLiteral("SELECT * FROM %1(%2);\n").arg(target, argsJoined);
    }
    if (!outParams.isEmpty()) {
        QString out;
        out += QStringLiteral("DO $$\nDECLARE\n");
        for (int i = 0; i < int(outParams.size()); ++i) {
            const auto &p = outParams.at(i);
            const QString t = p.dataType.isEmpty() ? QStringLiteral("text") : p.dataType;
            out += QStringLiteral("  %1 %2;\n").arg(sanitizeLocalVarName(p.name, i), t);
        }
        out += QStringLiteral("BEGIN\n");
        QStringList intoVars;
        for (int i = 0; i < int(outParams.size()); ++i)
            intoVars.append(sanitizeLocalVarName(outParams.at(i).name, i));
        out += QStringLiteral("  SELECT * INTO %1 FROM %2(%3);\n")
                   .arg(intoVars.join(QStringLiteral(", ")), target, argsJoined);
        for (int i = 0; i < int(outParams.size()); ++i) {
            out += QStringLiteral("  RAISE NOTICE '%1 = %', %2;\n")
                       .arg(outParams.at(i).name, sanitizeLocalVarName(outParams.at(i).name, i));
        }
        out += QStringLiteral("END $$;\n");
        return out;
    }
    return QStringLiteral("SELECT %1(%2);\n").arg(target, argsJoined);
}

QByteArray serializeRoutineTestPreset(const QString &routineName,
                                      const QString &schema,
                                      DatabaseKind driver,
                                      const QVector<RoutineParamSpec> &params,
                                      const QString &customSql,
                                      bool enableDbmsOutput) {
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("routine"), routineName);
    root.insert(QStringLiteral("schema"), schema);
    root.insert(QStringLiteral("driver"), databaseKindKey(driver));
    root.insert(QStringLiteral("enableDbmsOutput"), enableDbmsOutput);
    if (!customSql.isEmpty())
        root.insert(QStringLiteral("customSql"), customSql);

    QJsonArray arr;
    for (const RoutineParamSpec &p : params) {
        QJsonObject obj;
        obj.insert(QStringLiteral("name"), p.name);
        obj.insert(QStringLiteral("direction"), directionToKey(p.direction));
        obj.insert(QStringLiteral("dataType"), p.dataType);
        obj.insert(QStringLiteral("isRefCursor"), p.isRefCursor);
        obj.insert(QStringLiteral("defaultValue"), p.defaultValue);
        obj.insert(QStringLiteral("value"), p.value);
        obj.insert(QStringLiteral("isNull"), p.isNull);
        arr.append(obj);
    }
    root.insert(QStringLiteral("parameters"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool parseRoutineTestPreset(const QByteArray &json,
                            QVector<RoutineParamSpec> *paramsOut,
                            QString *customSqlOut,
                            bool *enableDbmsOutputOut,
                            QString *errorOut) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("无法解析测试预设 JSON：%1")).arg(err.errorString());
        return false;
    }
    const QJsonObject root = doc.object();
    if (paramsOut) {
        paramsOut->clear();
        const QJsonArray arr = root.value(QStringLiteral("parameters")).toArray();
        for (const QJsonValue &v : arr) {
            if (!v.isObject())
                continue;
            const QJsonObject o = v.toObject();
            RoutineParamSpec p;
            p.name = o.value(QStringLiteral("name")).toString();
            p.direction = directionFromKey(o.value(QStringLiteral("direction")).toString());
            p.dataType = o.value(QStringLiteral("dataType")).toString();
            p.isRefCursor = o.value(QStringLiteral("isRefCursor")).toBool();
            p.defaultValue = o.value(QStringLiteral("defaultValue")).toString();
            p.value = o.value(QStringLiteral("value")).toString();
            p.isNull = o.value(QStringLiteral("isNull")).toBool();
            paramsOut->append(p);
        }
    }
    if (customSqlOut)
        *customSqlOut = root.value(QStringLiteral("customSql")).toString();
    if (enableDbmsOutputOut && root.contains(QStringLiteral("enableDbmsOutput")))
        *enableDbmsOutputOut = root.value(QStringLiteral("enableDbmsOutput")).toBool(true);
    return true;
}

QString checkOracleProfilerAvailabilitySql() {
    return QStringLiteral(
        "SELECT table_name FROM all_tables "
        "WHERE table_name IN ('PLSQL_PROFILER_RUNS','PLSQL_PROFILER_UNITS','PLSQL_PROFILER_DATA')");
}

QString buildOracleDamengProfilerScript(const QString &testBlockSql,
                                        const QString &runComment,
                                        DatabaseKind driver) {
    Q_UNUSED(driver);
    const QString commentLit = escapeSqlLiteral(
        runComment.isEmpty() ? QStringLiteral("quesail_profile") : runComment);
    QString inner = testBlockSql.trimmed();
    return QStringLiteral(
               "DECLARE\n"
               "  v_prof_rc BINARY_INTEGER;\n"
               "BEGIN\n"
               "  v_prof_rc := DBMS_PROFILER.START_PROFILER(%1);\n"
               "  BEGIN\n"
               "    EXECUTE IMMEDIATE %2;\n"
               "  EXCEPTION WHEN OTHERS THEN\n"
               "    v_prof_rc := DBMS_PROFILER.STOP_PROFILER;\n"
               "    RAISE;\n"
               "  END;\n"
               "  v_prof_rc := DBMS_PROFILER.STOP_PROFILER;\n"
               "END;\n")
        .arg(commentLit, escapeSqlLiteral(inner));
}

QString buildOracleDamengProfilerQuerySql(const QString &runComment,
                                          const QString &unitName) {
    QString sql = QStringLiteral(
        "SELECT u.unit_name, d.line#, d.total_occur, "
        "ROUND(d.total_time / 1000) AS total_time_us, "
        "ROUND(d.min_time / 1000) AS min_time_us, "
        "ROUND(d.max_time / 1000) AS max_time_us "
        "FROM plsql_profiler_runs r "
        "JOIN plsql_profiler_units u ON u.runid = r.runid "
        "JOIN plsql_profiler_data d ON d.runid = u.runid AND d.unit_number = u.unit_number "
        "WHERE r.run_comment = %1 AND d.total_occur > 0")
                      .arg(escapeSqlLiteral(runComment));
    if (!unitName.trimmed().isEmpty()) {
        QString targetUnit = unitName.trimmed();
        const int dot = targetUnit.indexOf(QLatin1Char('.'));
        if (dot > 0)
            targetUnit = targetUnit.left(dot).trimmed();
        sql += QStringLiteral(" AND UPPER(u.unit_name) = UPPER(%1)")
                   .arg(escapeSqlLiteral(targetUnit));
    }
    sql += QStringLiteral(" ORDER BY d.total_time DESC, d.line# ASC");
    return sql;
}

RoutineProfileReport parseOracleDamengProfilerResult(const QueryResult &res,
                                                     const QString &sourceText,
                                                     const QString &unitName,
                                                     DatabaseKind driver) {
    RoutineProfileReport report;
    report.unitName = unitName;
    report.driver = driver;
    if (!res.error.isEmpty()) {
        report.available = false;
        report.guidance = trText(QStringLiteral(
            "无法读取 DBMS_PROFILER 数据（%1）。请确认已安装 plsql_profiler_* 表（执行 $ORACLE_HOME/rdbms/admin/proftab.sql）并授予 EXECUTE ON DBMS_PROFILER。"))
                              .arg(res.error);
        return report;
    }

    const QStringList srcLines = splitSourceLines(sourceText);
    // Expected columns: unit_name, line#, total_occur, total_time_us, min_time_us, max_time_us
    // Or tolerate 5-column variant starting at line#
    int colOffset = 0;
    for (int c = 0; c < int(res.columns.size()); ++c) {
        const QString h = res.columns.at(c).toLower();
        if (h == QLatin1String("line#") || h == QLatin1String("line") || h == QLatin1String("line_number")) {
            colOffset = c;
            break;
        }
    }

    for (const auto &row : res.rows) {
        if (int(row.size()) <= colOffset + 2)
            continue;
        RoutineProfileLineStat st;
        st.lineNumber = row.at(colOffset).toInt();
        st.executions = row.at(colOffset + 1).toLongLong();
        st.totalTimeUs = row.at(colOffset + 2).toLongLong();
        if (int(row.size()) > colOffset + 3)
            st.minTimeUs = row.at(colOffset + 3).toLongLong();
        if (int(row.size()) > colOffset + 4)
            st.maxTimeUs = row.at(colOffset + 4).toLongLong();
        st.sourcePreview = linePreviewAt(srcLines, st.lineNumber);
        report.lines.append(st);
    }

    report.available = true;
    computeHotspots(report);
    if (report.lines.isEmpty()) {
        report.guidance = trText(QStringLiteral("DBMS_PROFILER 未采集到目标单元的逐行数据，请确认过程名称与运行权限。"));
    }
    return report;
}

QString buildPostgresFuncStatQuerySql(const QString &schema,
                                      const QString &funcName) {
    QString sql = QStringLiteral(
        "SELECT schemaname, funcname, calls, total_time, self_time "
        "FROM pg_stat_user_functions "
        "WHERE funcname = %1")
                      .arg(escapeSqlLiteral(funcName.trimmed()));
    if (!schema.trimmed().isEmpty()) {
        sql += QStringLiteral(" AND schemaname = %1").arg(escapeSqlLiteral(schema.trimmed()));
    }
    return sql;
}

RoutineProfileReport parsePostgresProfilerDelta(const QueryResult &before,
                                                const QueryResult &after,
                                                const QString &sourceText,
                                                const QString &unitName,
                                                DatabaseKind driver) {
    RoutineProfileReport report;
    report.unitName = unitName;
    report.driver = driver;
    if (!after.error.isEmpty()) {
        report.available = false;
        report.guidance = trText(QStringLiteral(
            "无法查询 pg_stat_user_functions（%1）。请确保已启用 track_functions = 'all' 并具备读取权限。"))
                              .arg(after.error);
        return report;
    }

    auto readRow = [](const QueryResult &qr) -> std::tuple<bool, qint64, double, double> {
        if (qr.rows.isEmpty())
            return {false, 0, 0.0, 0.0};
        const auto &row = qr.rows.first();
        if (int(row.size()) < 5)
            return {false, 0, 0.0, 0.0};
        return {true, row.at(2).toLongLong(), row.at(3).toDouble(), row.at(4).toDouble()};
    };

    const auto b = readRow(before);
    const auto a = readRow(after);
    const bool afterHas = std::get<0>(a);
    const qint64 deltaCalls = afterHas ? (std::get<1>(a) - (std::get<0>(b) ? std::get<1>(b) : 0)) : 0;
    const double deltaTotalMs = afterHas ? (std::get<2>(a) - (std::get<0>(b) ? std::get<2>(b) : 0.0)) : 0.0;
    const double deltaSelfMs = afterHas ? (std::get<3>(a) - (std::get<0>(b) ? std::get<3>(b) : 0.0)) : 0.0;

    if (!afterHas || deltaCalls <= 0) {
        report.available = false;
        report.guidance = trText(QStringLiteral(
            "未检测到函数调用增量。PostgreSQL 需设置 track_functions = 'all'（或 'pl'）并在执行后等待统计刷写。"));
        return report;
    }

    report.available = true;
    const qint64 totalUs = qMax<qint64>(0, qRound64(deltaTotalMs * 1000.0));
    const qint64 selfUs = qMax<qint64>(0, qRound64(deltaSelfMs * 1000.0));
    const QStringList srcLines = splitSourceLines(sourceText);

    RoutineProfileLineStat totalRow;
    totalRow.lineNumber = 1;
    totalRow.executions = deltaCalls;
    totalRow.totalTimeUs = selfUs > 0 ? selfUs : totalUs;
    totalRow.minTimeUs = totalRow.totalTimeUs / qMax<qint64>(1, deltaCalls);
    totalRow.maxTimeUs = totalRow.totalTimeUs;
    totalRow.sourcePreview = srcLines.isEmpty()
                                 ? trText(QStringLiteral("%1 (self_time)")).arg(unitName)
                                 : linePreviewAt(srcLines, 1);
    report.lines.append(totalRow);

    if (totalUs > selfUs && selfUs > 0) {
        RoutineProfileLineStat childRow;
        childRow.lineNumber = 0;
        childRow.executions = deltaCalls;
        childRow.totalTimeUs = totalUs - selfUs;
        childRow.minTimeUs = childRow.totalTimeUs / qMax<qint64>(1, deltaCalls);
        childRow.maxTimeUs = childRow.totalTimeUs;
        childRow.sourcePreview = trText(QStringLiteral("子调用耗时 (total_time - self_time)"));
        report.lines.append(childRow);
    }

    computeHotspots(report);
    report.guidance = trText(QStringLiteral(
        "已通过 pg_stat_user_functions 捕获函数级增量（调用 %1 次，总耗时 %2 ms，自身耗时 %3 ms）。如需逐行级分析，可使用 plprofiler 扩展。"))
                          .arg(deltaCalls)
                          .arg(deltaTotalMs, 0, 'f', 3)
                          .arg(deltaSelfMs, 0, 'f', 3);
    return report;
}

QString exportRoutineProfileMarkdown(const RoutineProfileReport &report) {
    QString out;
    out += trText(QStringLiteral("# 性能剖析报告：%1\n\n")).arg(report.unitName);
    out += trText(QStringLiteral("- 数据库类型：%1\n")).arg(databaseKindName(report.driver));
    out += trText(QStringLiteral("- 总耗时：%1 ms\n")).arg(double(report.totalTimeUs) / 1000.0, 0, 'f', 3);
    out += trText(QStringLiteral("- 执行行数：%1\n")).arg(report.totalLinesExecuted);
    out += trText(QStringLiteral("- 热点行数：%1\n")).arg(report.hotspotLineCount);
    if (!report.guidance.isEmpty())
        out += trText(QStringLiteral("- 说明：%1\n")).arg(report.guidance);
    out += QStringLiteral("\n| 行号 | 执行次数 | 总耗时 (ms) | 均耗时 (μs) | 占比 (%) | 热点 | 源码预览 |\n");
    out += QStringLiteral("| ---: | ---: | ---: | ---: | ---: | :---: | :--- |\n");
    for (const auto &l : report.lines) {
        const double avgUs = l.executions > 0 ? double(l.totalTimeUs) / double(l.executions) : 0.0;
        out += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | `%7` |\n")
                   .arg(l.lineNumber)
                   .arg(l.executions)
                   .arg(double(l.totalTimeUs) / 1000.0, 0, 'f', 3)
                   .arg(avgUs, 0, 'f', 1)
                   .arg(l.percentOfTotal, 0, 'f', 1)
                   .arg(l.isHotspot ? QStringLiteral("🔥") : QStringLiteral("-"))
                   .arg(markdownEscape(l.sourcePreview));
    }
    return out;
}

QString exportRoutineProfileCsv(const RoutineProfileReport &report) {
    QString out = QStringLiteral("line_number,executions,total_time_us,avg_time_us,percent_of_total,is_hotspot,source_preview\n");
    for (const auto &l : report.lines) {
        const double avgUs = l.executions > 0 ? double(l.totalTimeUs) / double(l.executions) : 0.0;
        out += QStringLiteral("%1,%2,%3,%4,%5,%6,%7\n")
                   .arg(l.lineNumber)
                   .arg(l.executions)
                   .arg(l.totalTimeUs)
                   .arg(avgUs, 0, 'f', 2)
                   .arg(l.percentOfTotal, 0, 'f', 2)
                   .arg(l.isHotspot ? QStringLiteral("true") : QStringLiteral("false"))
                   .arg(csvEscape(l.sourcePreview));
    }
    return out;
}

RoutineTestRunResult executeRoutineTestRun(Database &db,
                                           const ConnectionProfile &profile,
                                           const RoutineTestRunRequest &req,
                                           const Cancellation &cancel) {
    RoutineTestRunResult res;
    res.outParams = req.params;
    const QString unitName = req.definition.node.object.isEmpty()
                                 ? req.definition.node.name
                                 : req.definition.node.object;
    const QString schema = req.definition.node.schema;
    const QString sqlToRun = req.testBlockSql.trimmed().isEmpty()
                                 ? generateRoutineTestBlock(req.definition, profile.driver,
                                                            req.params, req.enableDbmsOutput)
                                 : req.testBlockSql;

    QueryLimits limits = req.limits;
    limits.collectServerOutput = req.enableDbmsOutput;

    QElapsedTimer timer;
    timer.start();

    if (cancel && cancel->load()) {
        res.cancelled = true;
        return res;
    }

    if (isPostgresFamily(profile.driver) && req.enableProfiler) {
        const QString statSql = buildPostgresFuncStatQuerySql(schema, unitName);
        const QueryResult before = db.execute(statSql, {10, 256 * 1024, 64 * 1024}, cancel);
        res.executedSql = sqlToRun;
        const QueryResult run = db.executeDefinition(sqlToRun, limits, cancel);
        res.elapsedMs = timer.elapsed();
        if (run.cancelled || (cancel && cancel->load())) {
            res.cancelled = true;
            return res;
        }
        res.dbmsOutputLines = run.serverMessages;
        if (!run.error.isEmpty()) {
            res.error = run.error;
            return res;
        }
        res.succeeded = true;
        if (!run.columns.isEmpty()) {
            res.refCursorTables.append({trText(QStringLiteral("结果 1")), run});
        }
        for (int i = 0; i < int(run.moreResults.size()); ++i) {
            if (!run.moreResults.at(i).columns.isEmpty()) {
                res.refCursorTables.append(
                    {trText(QStringLiteral("结果 %1")).arg(i + 2), run.moreResults.at(i)});
            }
        }
        const QueryResult after = db.execute(statSql, {10, 256 * 1024, 64 * 1024}, cancel);
        auto rep = parsePostgresProfilerDelta(before, after, req.definition.sql, unitName, profile.driver);
        rep.rawProfilerSql = statSql;
        res.profile = rep;
        return res;
    }

    auto parseOutParamsFromOutput = [](RoutineTestRunResult &out) {
        for (int i = 0; i < int(out.dbmsOutputLines.size()); ++i) {
            const QString line = out.dbmsOutputLines.at(i).trimmed();
            const int eq = line.indexOf(QStringLiteral(" = "));
            if (eq <= 0) continue;
            const QString key = line.left(eq).trimmed();
            const QString val = line.mid(eq + 3);
            for (int p = 0; p < int(out.outParams.size()); ++p) {
                auto &ps = out.outParams[p];
                if (ps.isRefCursor || ps.direction == RoutineParamDirection::In) continue;
                if (ps.name.compare(key, Qt::CaseInsensitive) == 0) {
                    ps.value = val;
                    ps.isNull = val.isEmpty();
                }
            }
        }
    };

    if (isOracleFamily(profile.driver) && req.enableProfiler) {
        const QString runComment = req.runComment.trimmed().isEmpty()
                                       ? QStringLiteral("quesail_%1_%2")
                                             .arg(unitName, QString::number(QDateTime::currentMSecsSinceEpoch()))
                                       : req.runComment.trimmed();
        const QueryResult avail = db.execute(checkOracleProfilerAvailabilitySql(),
                                             {10, 64 * 1024, 16 * 1024}, cancel);
        const bool hasTables = avail.error.isEmpty() && int(avail.rows.size()) >= 3;
        if (hasTables) {
            const QString wrapped = buildOracleDamengProfilerScript(sqlToRun, runComment, profile.driver);
            res.executedSql = wrapped;
            const QueryResult run = db.executeDefinition(wrapped, limits, cancel);
            res.elapsedMs = timer.elapsed();
            if (run.cancelled || (cancel && cancel->load())) {
                res.cancelled = true;
                return res;
            }
            res.dbmsOutputLines = run.serverMessages;
            if (!run.error.isEmpty()) {
                res.error = run.error;
                return res;
            }
            res.succeeded = true;
            if (!run.columns.isEmpty())
                res.refCursorTables.append({trText(QStringLiteral("游标 1")), run});
            for (int i = 0; i < int(run.moreResults.size()); ++i) {
                if (!run.moreResults.at(i).columns.isEmpty())
                    res.refCursorTables.append(
                        {trText(QStringLiteral("游标 %1")).arg(i + 2), run.moreResults.at(i)});
            }
            const QString profSql = buildOracleDamengProfilerQuerySql(runComment, unitName);
            const QueryResult profRes = db.execute(profSql, {5000, 4 * 1024 * 1024, 64 * 1024}, cancel);
            auto rep = parseOracleDamengProfilerResult(profRes, req.definition.sql, unitName, profile.driver);
            rep.rawProfilerSql = profSql;
            res.profile = rep;
            parseOutParamsFromOutput(res);
            return res;
        }
        // Fallback: run without profiler wrapping and attach helpful guidance
        res.executedSql = sqlToRun;
        const QueryResult run = db.executeDefinition(sqlToRun, limits, cancel);
        res.elapsedMs = timer.elapsed();
        if (run.cancelled || (cancel && cancel->load())) {
            res.cancelled = true;
            return res;
        }
        res.dbmsOutputLines = run.serverMessages;
        if (!run.error.isEmpty()) {
            res.error = run.error;
            return res;
        }
        res.succeeded = true;
        if (!run.columns.isEmpty())
            res.refCursorTables.append({trText(QStringLiteral("游标 1")), run});
        parseOutParamsFromOutput(res);
        RoutineProfileReport rep;
        rep.unitName = unitName;
        rep.driver = profile.driver;
        rep.available = false;
        rep.guidance = trText(QStringLiteral(
            "未检测到 PLSQL_PROFILER_* 表，已按普通模式运行测试。请执行 proftab.sql 创建 Profiler 表并授予 DBMS_PROFILER 执行权限。"));
        res.profile = rep;
        return res;
    }

    // Standard non-profiled execution
    res.executedSql = sqlToRun;
    const QueryResult run = db.executeDefinition(sqlToRun, limits, cancel);
    res.elapsedMs = timer.elapsed();
    if (run.cancelled || (cancel && cancel->load())) {
        res.cancelled = true;
        return res;
    }
    res.dbmsOutputLines = run.serverMessages;
    if (!run.error.isEmpty()) {
        res.error = run.error;
        return res;
    }
    res.succeeded = true;
    if (!run.columns.isEmpty())
        res.refCursorTables.append({trText(QStringLiteral("结果 1")), run});
    for (int i = 0; i < int(run.moreResults.size()); ++i) {
        if (!run.moreResults.at(i).columns.isEmpty())
            res.refCursorTables.append(
                {trText(QStringLiteral("结果 %1")).arg(i + 2), run.moreResults.at(i)});
    }
    parseOutParamsFromOutput(res);
    return res;
}

} // namespace quesail
