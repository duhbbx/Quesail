// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/ops_script_runner.hpp"

#include "quesail/i18n.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <QVariant>

namespace quesail {
namespace {

constexpr int kDefaultMaxIncludeDepth = 16;

bool isIdentStart(QChar ch) { return ch.isLetter() || ch == QLatin1Char('_'); }
bool isIdentChar(QChar ch) { return ch.isLetterOrNumber() || ch == QLatin1Char('_'); }

QString escapeSqlStringLiteral(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

QString escapeSqlIdentifier(const QString &ident) {
    QString out = ident;
    out.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + out + QLatin1Char('"');
}

QString stripOuterQuotes(const QString &raw) {
    const QString t = raw.trimmed();
    if (t.size() >= 2) {
        const QChar f = t.at(0), l = t.at(int(t.size()) - 1);
        if ((f == QLatin1Char('\'') && l == QLatin1Char('\'')) ||
            (f == QLatin1Char('"') && l == QLatin1Char('"'))) {
            QString inner = t.mid(1, int(t.size()) - 2);
            inner.replace(f == QLatin1Char('\'') ? QStringLiteral("''") : QStringLiteral("\"\""),
                          QString(f));
            return inner;
        }
    }
    return t;
}

QString normalizePath(const QString &rawPath, const QString &currentDir) {
    const QString cleaned = stripOuterQuotes(rawPath);
    if (cleaned.isEmpty()) return {};
    const QFileInfo fi(cleaned);
    if (fi.isAbsolute()) return fi.absoluteFilePath();
    return currentDir.isEmpty() ? fi.absoluteFilePath() : QDir(currentDir).absoluteFilePath(cleaned);
}

QString canonicalOrAbsolute(const QString &path) {
    const QFileInfo fi(path);
    const QString canon = fi.canonicalFilePath();
    return canon.isEmpty() ? QDir::cleanPath(fi.absoluteFilePath()) : canon;
}

QStringList splitLines(const QString &text) {
    QString norm = text;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return norm.split(QLatin1Char('\n'));
}

void addUnique(QStringList &list, const QString &item) {
    if (!item.isEmpty() && !list.contains(item)) list.append(item);
}

QString readUtf8File(const QString &path, qint64 maxBytes, QString *error) {
    QFile file(path);
    if (!file.exists()) {
        if (error) *error = trText(QStringLiteral("找不到脚本文件：%1")).arg(path);
        return {};
    }
    if (file.size() > maxBytes) {
        if (error) *error = trText(QStringLiteral("脚本文件超过大小上限：%1")).arg(path);
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = trText(QStringLiteral("无法打开脚本文件 %1：%2")).arg(path, file.errorString());
        return {};
    }
    QByteArray bytes = file.readAll();
    if (bytes.startsWith("\xEF\xBB\xBF")) bytes = bytes.mid(3);
    return QString::fromUtf8(bytes);
}

bool isPlSqlStart(const QString &sql) {
    static const QRegularExpression re(
        QStringLiteral(R"(^\s*(?:DECLARE\b|BEGIN\b|CREATE\s+(?:OR\s+REPLACE\s+)?(?:EDITIONABLE\s+|NONEDITIONABLE\s+)?(?:PROCEDURE|FUNCTION|TRIGGER|PACKAGE|TYPE)\b))"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(sql.trimmed()).hasMatch();
}

QString lookupVarCaseInsensitive(const QMap<QString, QString> &vars, const QString &name, bool *found) {
    if (vars.contains(name)) {
        *found = true;
        return vars.value(name);
    }
    for (auto it = vars.constBegin(); it != vars.constEnd(); ++it) {
        if (it.key().compare(name, Qt::CaseInsensitive) == 0) {
            *found = true;
            return it.value();
        }
    }
    *found = false;
    return {};
}

QString substituteOracleVars(const QString &text, const QMap<QString, QString> &vars,
                             QChar defineChar, bool defineEnabled) {
    if (!defineEnabled || defineChar.isNull()) return text;
    QString out;
    out.reserve(int(text.size()));
    const int n = int(text.size());
    bool inLineComment = false, inBlockComment = false;
    for (int i = 0; i < n; ++i) {
        const QChar ch = text.at(i), next = (i + 1 < n) ? text.at(i + 1) : QChar();
        if (inLineComment) { out.append(ch); if (ch == QLatin1Char('\n')) inLineComment = false; continue; }
        if (inBlockComment) {
            out.append(ch);
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) { out.append(next); ++i; inBlockComment = false; }
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) { out.append(ch).append(next); ++i; inLineComment = true; continue; }
        if (ch == QLatin1Char('/') && next == QLatin1Char('*')) { out.append(ch).append(next); ++i; inBlockComment = true; continue; }
        if (ch == defineChar) {
            int start = i + 1;
            if (start < n && text.at(start) == defineChar) ++start;
            if (start < n && isIdentStart(text.at(start))) {
                int end = start + 1;
                while (end < n && isIdentChar(text.at(end))) ++end;
                bool found = false;
                const QString val = lookupVarCaseInsensitive(vars, text.mid(start, end - start), &found);
                if (found) {
                    out.append(val);
                    if (end < n && text.at(end) == QLatin1Char('.')) ++end;
                    i = end - 1;
                    continue;
                }
            }
        }
        out.append(ch);
    }
    return out;
}

QString substitutePsqlVars(const QString &text, const QMap<QString, QString> &vars) {
    if (vars.isEmpty()) return text;
    QString out;
    out.reserve(int(text.size()));
    const int n = int(text.size());
    bool inSingle = false, inDouble = false, inLineComment = false, inBlockComment = false;
    for (int i = 0; i < n; ++i) {
        const QChar ch = text.at(i), next = (i + 1 < n) ? text.at(i + 1) : QChar();
        if (inLineComment) { out.append(ch); if (ch == QLatin1Char('\n')) inLineComment = false; continue; }
        if (inBlockComment) {
            out.append(ch);
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) { out.append(next); ++i; inBlockComment = false; }
            continue;
        }
        if (inSingle) {
            out.append(ch);
            if (ch == QLatin1Char('\'')) { if (next == QLatin1Char('\'')) { out.append(next); ++i; } else inSingle = false; }
            continue;
        }
        if (inDouble) {
            out.append(ch);
            if (ch == QLatin1Char('"')) { if (next == QLatin1Char('"')) { out.append(next); ++i; } else inDouble = false; }
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) { out.append(ch).append(next); ++i; inLineComment = true; continue; }
        if (ch == QLatin1Char('/') && next == QLatin1Char('*')) { out.append(ch).append(next); ++i; inBlockComment = true; continue; }
        if (ch == QLatin1Char('\'')) { inSingle = true; out.append(ch); continue; }
        if (ch == QLatin1Char('"')) { inDouble = true; out.append(ch); continue; }
        if (ch == QLatin1Char(':')) {
            if ((i > 0 && text.at(i - 1) == QLatin1Char(':')) || next == QLatin1Char(':')) { out.append(ch); continue; }
            if ((next == QLatin1Char('\'') || next == QLatin1Char('"')) && i + 2 < n && isIdentStart(text.at(i + 2))) {
                const QChar q = next;
                int end = i + 3;
                while (end < n && isIdentChar(text.at(end))) ++end;
                if (end < n && text.at(end) == q) {
                    const QString varName = text.mid(i + 2, end - (i + 2));
                    if (vars.contains(varName)) {
                        const QString val = vars.value(varName);
                        out.append(q == QLatin1Char('\'') ? escapeSqlStringLiteral(val) : escapeSqlIdentifier(val));
                        i = end;
                        continue;
                    }
                }
            } else if (isIdentStart(next)) {
                int end = i + 2;
                while (end < n && isIdentChar(text.at(end))) ++end;
                const QString varName = text.mid(i + 1, end - (i + 1));
                if (vars.contains(varName)) { out.append(vars.value(varName)); i = end - 1; continue; }
            }
        }
        out.append(ch);
    }
    return out;
}

QString applyVarSubstitutions(const QString &text, OpsScriptDialect dialect,
                              const QMap<QString, QString> &vars, QChar defineChar, bool defineEnabled) {
    if (dialect == OpsScriptDialect::PostgresPsql) return substitutePsqlVars(text, vars);
    if (dialect == OpsScriptDialect::OracleSqlPlus || dialect == OpsScriptDialect::Auto)
        return substituteOracleVars(text, vars, defineChar, defineEnabled);
    return text;
}

QString translatePsqlMetaCommand(const QString &cmd, const QString &argRaw, QString *noticeOut) {
    const QString arg = argRaw.trimmed();
    auto wildcardFilter = [](const QString &raw, const QString &schemaCol, const QString &objCol) -> QString {
        if (raw.isEmpty()) return {};
        const int dot = raw.indexOf(QLatin1Char('.'));
        if (dot > 0) {
            QString s = raw.left(dot), o = raw.mid(dot + 1);
            s.replace(QLatin1Char('*'), QLatin1Char('%'));
            o.replace(QLatin1Char('*'), QLatin1Char('%'));
            return QStringLiteral(" AND %1 LIKE %2 AND %3 LIKE %4")
                .arg(schemaCol, escapeSqlStringLiteral(s), objCol, escapeSqlStringLiteral(o));
        }
        QString o = raw;
        o.replace(QLatin1Char('*'), QLatin1Char('%'));
        return QStringLiteral(" AND %1 LIKE %2").arg(objCol, escapeSqlStringLiteral(o));
    };
    if (cmd == QLatin1String("\\dt") || cmd == QLatin1String("\\dt+")) {
        return QStringLiteral(
            "SELECT n.nspname AS schemaname, c.relname AS tablename, "
            "CASE c.relkind WHEN 'r' THEN 'table' WHEN 'p' THEN 'partitioned table' END AS type, "
            "pg_catalog.pg_get_userbyid(c.relowner) AS owner "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "WHERE c.relkind IN ('r','p') AND n.nspname NOT IN ('pg_catalog','information_schema') "
            "AND n.nspname !~ '^pg_toast'") + wildcardFilter(arg, QStringLiteral("n.nspname"), QStringLiteral("c.relname")) +
               QStringLiteral(" ORDER BY 1, 2");
    }
    if (cmd == QLatin1String("\\dn") || cmd == QLatin1String("\\dn+")) {
        QString sql = QStringLiteral(
            "SELECT n.nspname AS name, pg_catalog.pg_get_userbyid(n.nspowner) AS owner "
            "FROM pg_catalog.pg_namespace n WHERE n.nspname !~ '^pg_' AND n.nspname <> 'information_schema'");
        if (!arg.isEmpty()) {
            QString pat = arg;
            pat.replace(QLatin1Char('*'), QLatin1Char('%'));
            sql += QStringLiteral(" AND n.nspname LIKE %1").arg(escapeSqlStringLiteral(pat));
        }
        return sql + QStringLiteral(" ORDER BY 1");
    }
    if (cmd == QLatin1String("\\df") || cmd == QLatin1String("\\df+")) {
        return QStringLiteral(
            "SELECT n.nspname AS schema, p.proname AS name, "
            "pg_catalog.pg_get_function_result(p.oid) AS result_type, "
            "pg_catalog.pg_get_function_arguments(p.oid) AS arguments "
            "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
            "WHERE n.nspname NOT IN ('pg_catalog','information_schema')") +
               wildcardFilter(arg, QStringLiteral("n.nspname"), QStringLiteral("p.proname")) +
               QStringLiteral(" ORDER BY 1, 2");
    }
    if (cmd == QLatin1String("\\d") || cmd == QLatin1String("\\d+")) {
        if (arg.isEmpty()) {
            return QStringLiteral(
                "SELECT n.nspname AS schemaname, c.relname AS name, "
                "CASE c.relkind WHEN 'r' THEN 'table' WHEN 'v' THEN 'view' "
                "WHEN 'm' THEN 'materialized view' WHEN 'S' THEN 'sequence' "
                "WHEN 'p' THEN 'partitioned table' ELSE c.relkind::text END AS type "
                "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                "WHERE c.relkind IN ('r','v','m','S','p') AND n.nspname NOT IN ('pg_catalog','information_schema') "
                "ORDER BY 1, 2");
        }
        const int dot = arg.indexOf(QLatin1Char('.'));
        const QString schema = (dot > 0) ? stripOuterQuotes(arg.left(dot)) : QString{};
        const QString table = (dot > 0) ? stripOuterQuotes(arg.mid(dot + 1)) : stripOuterQuotes(arg);
        QString sql = QStringLiteral(
            "SELECT a.attname AS column_name, pg_catalog.format_type(a.atttypid, a.atttypmod) AS data_type, "
            "CASE WHEN a.attnotnull THEN 'NO' ELSE 'YES' END AS nullable, "
            "pg_catalog.pg_get_expr(ad.adbin, ad.adrelid) AS default_value "
            "FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class c ON c.oid = a.attrelid "
            "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "LEFT JOIN pg_catalog.pg_attrdef ad ON ad.adrelid = a.attrelid AND ad.adnum = a.attnum "
            "WHERE a.attnum > 0 AND NOT a.attisdropped AND c.relname = %1").arg(escapeSqlStringLiteral(table));
        if (!schema.isEmpty()) sql += QStringLiteral(" AND n.nspname = %1").arg(escapeSqlStringLiteral(schema));
        return sql + QStringLiteral(" ORDER BY a.attnum");
    }
    if (noticeOut) *noticeOut = trText(QStringLiteral("未支持的 psql 元命令：%1")).arg(cmd);
    return {};
}

QStringList splitCopyOptions(const QString &optsText) {
    QStringList parts;
    QString cur;
    bool inSingle = false;
    const int n = int(optsText.size());
    for (int i = 0; i < n; ++i) {
        const QChar ch = optsText.at(i);
        if (inSingle) {
            cur.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < n && optsText.at(i + 1) == QLatin1Char('\'')) { cur.append(optsText.at(i + 1)); ++i; }
                else inSingle = false;
            }
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true; cur.append(ch);
        } else if (ch == QLatin1Char(',')) {
            if (!cur.trimmed().isEmpty()) parts.append(cur.trimmed());
            cur.clear();
        } else {
            cur.append(ch);
        }
    }
    if (!cur.trimmed().isEmpty()) parts.append(cur.trimmed());
    return parts;
}

bool parseCopyDirective(const QString &args, const QString &currentDir, qint64 maxCopyRows,
                        qint64 maxCopyBytes, OpsCopyDirective *out, QString *errorOut) {
    static const QRegularExpression re(
        QStringLiteral(R"(^\s*([^\s(]+)(?:\s*\(([^)]*)\))?\s+(FROM|TO)\s+('(?:''|[^'])*'|\S+)(?:\s+(.*))?$)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch m = re.match(args.trimmed());
    if (!m.hasMatch()) {
        if (errorOut) *errorOut = trText(QStringLiteral("无法解析 \\copy 指令：%1")).arg(args.trimmed());
        return false;
    }
    OpsCopyDirective dir;
    dir.tableName = m.captured(1).trimmed();
    for (const QString &c : m.captured(2).split(QLatin1Char(',')))
        if (!c.trimmed().isEmpty()) dir.columns.append(c.trimmed());
    dir.isFrom = (m.captured(3).compare(QStringLiteral("FROM"), Qt::CaseInsensitive) == 0);
    dir.filePath = normalizePath(stripOuterQuotes(m.captured(4)), currentDir);
    dir.format = QStringLiteral("text");
    dir.delimiter = QLatin1Char('\t');
    dir.maxRows = maxCopyRows;
    dir.maxBytes = maxCopyBytes;

    const QString tail = m.captured(5).trimmed();
    if (!tail.isEmpty()) {
        static const QRegularExpression withParensRe(QStringLiteral(R"(\bWITH\s*\(([^)]*)\))"),
                                                     QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch wm = withParensRe.match(tail);
        if (wm.hasMatch()) {
            for (const QString &opt : splitCopyOptions(wm.captured(1))) {
                static const QRegularExpression kvRe(QStringLiteral(R"(^([A-Za-z_]+)(?:\s+(.+))?$)"));
                const QRegularExpressionMatch km = kvRe.match(opt.trimmed());
                if (!km.hasMatch()) continue;
                const QString k = km.captured(1).toLower(), v = km.captured(2).trimmed();
                if (k == QLatin1String("format")) {
                    dir.format = stripOuterQuotes(v).toLower();
                    if (dir.format == QLatin1String("csv")) dir.delimiter = QLatin1Char(',');
                    else if (dir.format == QLatin1String("tsv")) dir.delimiter = QLatin1Char('\t');
                } else if (k == QLatin1String("delimiter")) {
                    QString dv = v;
                    if (dv.startsWith(QLatin1Char('E'), Qt::CaseInsensitive) && dv.size() >= 2 && dv.at(1) == QLatin1Char('\''))
                        dv = dv.mid(1);
                    dv = stripOuterQuotes(dv);
                    dir.delimiter = (dv == QStringLiteral("\\t")) ? QLatin1Char('\t') : (dv.isEmpty() ? dir.delimiter : dv.at(0));
                } else if (k == QLatin1String("header")) {
                    const QString lv = stripOuterQuotes(v).toLower();
                    dir.header = v.isEmpty() || lv == QLatin1String("true") || lv == QLatin1String("on") ||
                                 lv == QLatin1String("1") || lv == QLatin1String("yes");
                } else if (k == QLatin1String("null")) {
                    dir.nullString = stripOuterQuotes(v);
                } else if (k == QLatin1String("quote")) {
                    const QString qv = stripOuterQuotes(v);
                    if (!qv.isEmpty()) dir.quoteChar = qv.at(0);
                } else if (k == QLatin1String("encoding")) {
                    dir.encoding = stripOuterQuotes(v);
                }
            }
        } else {
            static const QRegularExpression csvRe(QStringLiteral(R"(\bCSV\b)"), QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression hdrRe(QStringLiteral(R"(\bHEADER\b)"), QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression delimRe(QStringLiteral(R"(\bDELIMITER\s+(?:AS\s+)?(?:E)?('(?:''|[^'])*'|\S+))"),
                                                    QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression nullRe(QStringLiteral(R"(\bNULL\s+(?:AS\s+)?('(?:''|[^'])*'|\S+))"),
                                                   QRegularExpression::CaseInsensitiveOption);
            if (csvRe.match(tail).hasMatch()) { dir.format = QStringLiteral("csv"); dir.delimiter = QLatin1Char(','); }
            if (hdrRe.match(tail).hasMatch()) dir.header = true;
            const QRegularExpressionMatch dm = delimRe.match(tail);
            if (dm.hasMatch()) {
                const QString dv = stripOuterQuotes(dm.captured(1));
                if (dv == QStringLiteral("\\t")) dir.delimiter = QLatin1Char('\t');
                else if (!dv.isEmpty()) dir.delimiter = dv.at(0);
            }
            const QRegularExpressionMatch nm = nullRe.match(tail);
            if (nm.hasMatch()) dir.nullString = stripOuterQuotes(nm.captured(1));
        }
    }
    if (dir.format == QLatin1String("text") && dir.filePath.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive)) {
        dir.format = QStringLiteral("csv"); dir.delimiter = QLatin1Char(',');
    } else if (dir.format == QLatin1String("text") && dir.filePath.endsWith(QStringLiteral(".tsv"), Qt::CaseInsensitive)) {
        dir.format = QStringLiteral("tsv"); dir.delimiter = QLatin1Char('\t');
    }
    *out = dir;
    return true;
}

QString formatCsvCell(const QString &value, QChar delim, QChar quote) {
    if (!value.contains(delim) && !value.contains(quote) &&
        !value.contains(QLatin1Char('\n')) && !value.contains(QLatin1Char('\r')))
        return value;
    QString e = value;
    e.replace(QString(quote), QString(quote) + QString(quote));
    return QString(quote) + e + QString(quote);
}

QStringList parseCsvLine(const QString &line, QChar delim, QChar quote) {
    QStringList fields;
    QString field;
    bool inQuote = false;
    const int n = int(line.size());
    for (int i = 0; i < n; ++i) {
        const QChar ch = line.at(i);
        if (inQuote) {
            if (ch == quote) {
                if (i + 1 < n && line.at(i + 1) == quote) { field.append(quote); ++i; }
                else inQuote = false;
            } else field.append(ch);
        } else if (ch == quote && field.isEmpty()) {
            inQuote = true;
        } else if (ch == delim) {
            fields.append(field); field.clear();
        } else {
            field.append(ch);
        }
    }
    fields.append(field);
    return fields;
}

struct PlanState {
    OpsScriptDialect dialect = OpsScriptDialect::Auto;
    int maxIncludeDepth = kDefaultMaxIncludeDepth;
    QChar defineChar = QLatin1Char('&');
    bool defineEnabled = true;
    qint64 maxCopyRows = 100000;
    qint64 maxCopyBytes = 64LL * 1024LL * 1024LL;
    QMap<QString, QString> variables;
    QString delimiter = QStringLiteral(";");
    OpsScriptPlan plan;
    QSet<QString> activeIncludeStack;

    OpsScriptStep makeStep(OpsScriptStepKind kind, const QString &sourceFile,
                           int lineNo, int depth, const QString &raw) const {
        OpsScriptStep s;
        s.kind = kind; s.sourceFile = sourceFile; s.lineNumber = lineNo;
        s.includeDepth = depth; s.rawText = raw;
        return s;
    }
    void pushStep(OpsScriptStep step) {
        step.index = int(plan.steps.size());
        plan.steps.append(step);
    }
};

void parseScriptRecursive(PlanState &state, const QString &scriptText,
                          const QString &currentDir, const QString &sourceFile, int depth);

void handleIncludeDirective(PlanState &state, const QString &label, const QString &rawTarget,
                            const QString &currentDir, const QString &sourceFile, int lineNo,
                            int depth, bool trySqlExt) {
    const QString expanded = (state.dialect == OpsScriptDialect::OracleSqlPlus)
                                 ? substituteOracleVars(rawTarget, state.variables, state.defineChar, state.defineEnabled)
                                 : rawTarget;
    QString target = normalizePath(expanded, currentDir);
    if (trySqlExt && !QFileInfo::exists(target) && QFileInfo(target).suffix().isEmpty()) {
        if (QFileInfo::exists(target + QStringLiteral(".sql")))
            target += QStringLiteral(".sql");
    }
    const QString canon = canonicalOrAbsolute(target);
    OpsScriptStep inc = state.makeStep(OpsScriptStepKind::Include, sourceFile, lineNo, depth, label + rawTarget);
    inc.key = rawTarget;
    inc.value = target;
    state.pushStep(inc);
    state.plan.includeTree.append(QStringLiteral("%1%2%3").arg(QString(depth * 2, QLatin1Char(' ')), label, rawTarget));

    if (depth >= state.maxIncludeDepth) {
        state.plan.errors.append(trText(QStringLiteral("脚本嵌套包含超过最大深度 %1：%2")).arg(state.maxIncludeDepth).arg(rawTarget));
        state.plan.ok = false;
        return;
    }
    if (state.activeIncludeStack.contains(canon)) {
        state.plan.errors.append(trText(QStringLiteral("检测到脚本循环包含：%1")).arg(canon));
        state.plan.ok = false;
        return;
    }
    QString readErr;
    const QString childText = readUtf8File(target, 32LL * 1024LL * 1024LL, &readErr);
    if (!readErr.isEmpty()) {
        state.plan.errors.append(readErr);
        state.plan.ok = false;
        return;
    }
    addUnique(state.plan.includedFiles, canon);
    state.activeIncludeStack.insert(canon);
    parseScriptRecursive(state, childText, QFileInfo(target).absolutePath(), target, depth + 1);
    state.activeIncludeStack.remove(canon);
}

void flushBuffer(PlanState &state, QString &buffer, const QString &sourceFile,
                 int startLine, int depth, bool forcePlSql) {
    const QString trimmed = buffer.trimmed();
    buffer.clear();
    if (trimmed.isEmpty()) return;
    const QString expanded = applyVarSubstitutions(trimmed, state.dialect, state.variables,
                                                   state.defineChar, state.defineEnabled);
    OpsScriptStep step = state.makeStep(
        (forcePlSql || (state.dialect == OpsScriptDialect::OracleSqlPlus && isPlSqlStart(expanded)))
            ? OpsScriptStepKind::PlSqlBlock : OpsScriptStepKind::Sql,
        sourceFile, startLine, depth, trimmed);
    step.sql = expanded;
    step.executable = true;
    state.pushStep(step);
}

void parseScriptRecursive(PlanState &state, const QString &scriptText,
                          const QString &currentDir, const QString &sourceFile, int depth) {
    for (const QString &v : extractSubstitutionVariables(scriptText, state.dialect, state.defineChar))
        addUnique(state.plan.variablesFound, v);

    const QStringList lines = splitLines(scriptText);
    QString buffer;
    int bufferStartLine = 1;
    bool inBlockComment = false, inSingleQuote = false;

    for (int lineIdx = 0; lineIdx < int(lines.size()); ++lineIdx) {
        const QString &line = lines.at(lineIdx);
        const int lineNo = lineIdx + 1;
        const QString trimmed = line.trimmed();

        if (buffer.isEmpty() && !inBlockComment && !inSingleQuote) {
            if (trimmed.isEmpty()) continue;

            if (state.dialect == OpsScriptDialect::OracleSqlPlus) {
                static const QRegularExpression remRe(QStringLiteral(R"(^(?:REM|REMARK)(?:\s+|$))"), QRegularExpression::CaseInsensitiveOption);
                if (remRe.match(trimmed).hasMatch()) {
                    auto s = state.makeStep(OpsScriptStepKind::Comment, sourceFile, lineNo, depth, line);
                    s.message = trimmed;
                    state.pushStep(s);
                    continue;
                }
                if (trimmed.startsWith(QLatin1Char('@'))) {
                    const bool rel = trimmed.startsWith(QStringLiteral("@@"));
                    handleIncludeDirective(state, rel ? QStringLiteral("@@") : QStringLiteral("@"),
                                           trimmed.mid(rel ? 2 : 1).trimmed(), currentDir, sourceFile, lineNo, depth, true);
                    continue;
                }
                static const QRegularExpression setDefineRe(QStringLiteral(R"(^SET\s+DEFINE\s+(ON|OFF|.)\s*;?\s*$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto sdm = setDefineRe.match(trimmed); sdm.hasMatch()) {
                    const QString val = sdm.captured(1).trimmed();
                    auto s = state.makeStep(OpsScriptStepKind::SetDefine, sourceFile, lineNo, depth, trimmed);
                    if (val.compare(QStringLiteral("OFF"), Qt::CaseInsensitive) == 0) {
                        state.defineEnabled = false; s.enabled = false; s.value = QStringLiteral("OFF");
                    } else if (val.compare(QStringLiteral("ON"), Qt::CaseInsensitive) == 0) {
                        state.defineEnabled = true; s.enabled = true; s.value = QStringLiteral("ON");
                    } else if (!val.isEmpty()) {
                        state.defineEnabled = true; state.defineChar = val.at(0); s.enabled = true; s.value = QString(state.defineChar);
                    }
                    state.pushStep(s);
                    continue;
                }
                static const QRegularExpression defineRe(QStringLiteral(R"(^(?:DEF|DEFINE)\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto dm = defineRe.match(trimmed); dm.hasMatch()) {
                    auto s = state.makeStep(OpsScriptStepKind::Define, sourceFile, lineNo, depth, trimmed);
                    s.key = dm.captured(1).trimmed(); s.value = stripOuterQuotes(dm.captured(2).trimmed());
                    state.variables.insert(s.key, s.value);
                    state.pushStep(s);
                    continue;
                }
                static const QRegularExpression undefRe(QStringLiteral(R"(^(?:UNDEF|UNDEFINE)\s+([A-Za-z_][A-Za-z0-9_]*)\s*;?\s*$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto um = undefRe.match(trimmed); um.hasMatch()) {
                    const QString k = um.captured(1).trimmed();
                    for (auto it = state.variables.begin(); it != state.variables.end();)
                        it = (it.key().compare(k, Qt::CaseInsensitive) == 0) ? state.variables.erase(it) : ++it;
                    auto s = state.makeStep(OpsScriptStepKind::Undefine, sourceFile, lineNo, depth, trimmed);
                    s.key = k;
                    state.pushStep(s);
                    continue;
                }
                static const QRegularExpression spoolRe(QStringLiteral(R"(^(?:SPO|SPOOL)\s+(.+)$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto spm = spoolRe.match(trimmed); spm.hasMatch()) {
                    const QString rest = spm.captured(1).trimmed();
                    if (rest.compare(QStringLiteral("OFF"), Qt::CaseInsensitive) == 0 || rest.compare(QStringLiteral("OUT"), Qt::CaseInsensitive) == 0) {
                        state.pushStep(state.makeStep(OpsScriptStepKind::SpoolOff, sourceFile, lineNo, depth, trimmed));
                    } else {
                        bool append = false;
                        QString pathPart = rest;
                        static const QRegularExpression modeRe(QStringLiteral(R"(\s+(APPEND|APP|REPLACE|REP|CREATE|CRE)\s*$)"), QRegularExpression::CaseInsensitiveOption);
                        if (const auto am = modeRe.match(pathPart); am.hasMatch()) {
                            const QString mode = am.captured(1).toUpper();
                            append = (mode == QLatin1String("APPEND") || mode == QLatin1String("APP"));
                            pathPart = pathPart.left(am.capturedStart()).trimmed();
                        }
                        auto s = state.makeStep(OpsScriptStepKind::SpoolStart, sourceFile, lineNo, depth, trimmed);
                        s.value = normalizePath(substituteOracleVars(pathPart, state.variables, state.defineChar, state.defineEnabled), currentDir);
                        s.append = append;
                        s.key = append ? QStringLiteral("APPEND") : QStringLiteral("REPLACE");
                        state.pushStep(s);
                    }
                    continue;
                }
                static const QRegularExpression promptRe(QStringLiteral(R"(^(?:PRO|PROMPT)(?:\s+(.*))?$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto pm = promptRe.match(trimmed); pm.hasMatch()) {
                    auto s = state.makeStep(OpsScriptStepKind::Prompt, sourceFile, lineNo, depth, trimmed);
                    s.message = substituteOracleVars(pm.captured(1), state.variables, state.defineChar, state.defineEnabled);
                    state.pushStep(s);
                    continue;
                }
                static const QRegularExpression varRe(QStringLiteral(R"(^(?:VAR|VARIABLE)\s+([A-Za-z_][A-Za-z0-9_]*)\s+(.+?)\s*;?\s*$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto vm = varRe.match(trimmed); vm.hasMatch()) {
                    auto s = state.makeStep(OpsScriptStepKind::Variable, sourceFile, lineNo, depth, trimmed);
                    s.key = vm.captured(1).trimmed(); s.value = vm.captured(2).trimmed();
                    s.message = trText(QStringLiteral("绑定变量声明：%1 %2")).arg(s.key, s.value);
                    state.pushStep(s);
                    continue;
                }
                static const QRegularExpression execRe(QStringLiteral(R"(^(?:EXEC|EXECUTE)\s+(.+)$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto em = execRe.match(trimmed); em.hasMatch()) {
                    QString call = em.captured(1).trimmed();
                    while (call.endsWith(QLatin1Char(';'))) call.chop(1);
                    auto s = state.makeStep(OpsScriptStepKind::Exec, sourceFile, lineNo, depth, trimmed);
                    s.sql = QStringLiteral("BEGIN %1; END;").arg(substituteOracleVars(call.trimmed(), state.variables, state.defineChar, state.defineEnabled));
                    s.executable = true;
                    state.pushStep(s);
                    continue;
                }
            }

            if (state.dialect == OpsScriptDialect::PostgresPsql && trimmed.startsWith(QLatin1Char('\\'))) {
                const int sp = trimmed.indexOf(QRegularExpression(QStringLiteral(R"(\s)")));
                const QString cmd = (sp >= 0) ? trimmed.left(sp) : trimmed;
                const QString arg = (sp >= 0) ? trimmed.mid(sp + 1).trimmed() : QString{};
                if (cmd == QLatin1String("\\i") || cmd == QLatin1String("\\ir")) {
                    handleIncludeDirective(state, cmd + QLatin1Char(' '), arg, currentDir, sourceFile, lineNo, depth, false);
                    continue;
                }
                if (cmd == QLatin1String("\\set")) {
                    const int vsp = arg.indexOf(QRegularExpression(QStringLiteral(R"(\s)")));
                    auto s = state.makeStep(OpsScriptStepKind::Define, sourceFile, lineNo, depth, trimmed);
                    s.key = (vsp >= 0) ? arg.left(vsp).trimmed() : arg.trimmed();
                    s.value = (vsp >= 0) ? stripOuterQuotes(arg.mid(vsp + 1).trimmed()) : QString{};
                    if (!s.key.isEmpty()) state.variables.insert(s.key, s.value);
                    state.pushStep(s);
                    continue;
                }
                if (cmd == QLatin1String("\\unset")) {
                    auto s = state.makeStep(OpsScriptStepKind::Undefine, sourceFile, lineNo, depth, trimmed);
                    s.key = arg.trimmed();
                    state.variables.remove(s.key);
                    state.pushStep(s);
                    continue;
                }
                if (cmd == QLatin1String("\\timing")) {
                    const QString lv = arg.toLower();
                    auto s = state.makeStep(OpsScriptStepKind::Timing, sourceFile, lineNo, depth, trimmed);
                    s.enabled = (lv != QLatin1String("off") && lv != QLatin1String("false") && lv != QLatin1String("0"));
                    s.message = s.enabled ? trText(QStringLiteral("已开启执行计时")) : trText(QStringLiteral("已关闭执行计时"));
                    state.pushStep(s);
                    continue;
                }
                if (cmd == QLatin1String("\\copy")) {
                    OpsCopyDirective dir;
                    QString parseErr;
                    if (parseCopyDirective(substitutePsqlVars(arg, state.variables), currentDir,
                                           state.maxCopyRows, state.maxCopyBytes, &dir, &parseErr)) {
                        auto s = state.makeStep(OpsScriptStepKind::Copy, sourceFile, lineNo, depth, trimmed);
                        s.copy = dir; s.executable = true;
                        s.message = dir.isFrom ? trText(QStringLiteral("导入 %1 <- %2")).arg(dir.tableName, dir.filePath)
                                               : trText(QStringLiteral("导出 %1 -> %2")).arg(dir.tableName, dir.filePath);
                        state.pushStep(s);
                    } else {
                        state.plan.errors.append(parseErr);
                        state.plan.ok = false;
                    }
                    continue;
                }
                if (cmd == QLatin1String("\\echo")) {
                    auto s = state.makeStep(OpsScriptStepKind::Prompt, sourceFile, lineNo, depth, trimmed);
                    s.message = substitutePsqlVars(arg, state.variables);
                    state.pushStep(s);
                    continue;
                }
                QString metaNotice;
                const QString metaSql = translatePsqlMetaCommand(cmd, arg, &metaNotice);
                auto s = state.makeStep(metaSql.isEmpty() ? OpsScriptStepKind::Notice : OpsScriptStepKind::MetaCommand,
                                        sourceFile, lineNo, depth, trimmed);
                if (!metaSql.isEmpty()) { s.sql = metaSql; s.executable = true; }
                else { s.message = metaNotice; if (!metaNotice.isEmpty()) state.plan.warnings.append(metaNotice); }
                state.pushStep(s);
                continue;
            }

            if (state.dialect == OpsScriptDialect::MySqlCli) {
                static const QRegularExpression delimRe(QStringLiteral(R"(^DELIMITER\s+(\S+)\s*$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto dlm = delimRe.match(trimmed); dlm.hasMatch()) {
                    state.delimiter = dlm.captured(1);
                    auto s = state.makeStep(OpsScriptStepKind::DelimiterChange, sourceFile, lineNo, depth, trimmed);
                    s.key = state.delimiter;
                    state.pushStep(s);
                    continue;
                }
                static const QRegularExpression sourceRe(QStringLiteral(R"(^(?:SOURCE|\\.)\s+(.+?)\s*;?\s*$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto sm = sourceRe.match(trimmed); sm.hasMatch()) {
                    handleIncludeDirective(state, QStringLiteral("SOURCE "), sm.captured(1).trimmed(),
                                           currentDir, sourceFile, lineNo, depth, false);
                    continue;
                }
                static const QRegularExpression useRe(QStringLiteral(R"(^USE\s+(`[^`]+`|[A-Za-z0-9_$]+)\s*;?\s*$)"), QRegularExpression::CaseInsensitiveOption);
                if (const auto um = useRe.match(trimmed); um.hasMatch()) {
                    auto s = state.makeStep(OpsScriptStepKind::UseDatabase, sourceFile, lineNo, depth, trimmed);
                    s.key = um.captured(1).trimmed(); s.sql = QStringLiteral("USE %1").arg(s.key); s.executable = true;
                    state.pushStep(s);
                    continue;
                }
            }
        }

        if (state.dialect == OpsScriptDialect::OracleSqlPlus && !inBlockComment && !inSingleQuote && trimmed == QStringLiteral("/")) {
            flushBuffer(state, buffer, sourceFile, bufferStartLine, depth, true);
            continue;
        }

        if (buffer.isEmpty()) bufferStartLine = lineNo;
        const QString delim = state.delimiter.isEmpty() ? QStringLiteral(";") : state.delimiter;
        const bool isPlSql = (state.dialect == OpsScriptDialect::OracleSqlPlus) && isPlSqlStart(buffer + line);
        const int lineLen = int(line.size()), delimLen = int(delim.size());
        for (int i = 0; i < lineLen; ++i) {
            const QChar ch = line.at(i), next = (i + 1 < lineLen) ? line.at(i + 1) : QChar();
            if (inBlockComment) {
                buffer.append(ch);
                if (ch == QLatin1Char('*') && next == QLatin1Char('/')) { buffer.append(next); ++i; inBlockComment = false; }
                continue;
            }
            if (inSingleQuote) {
                buffer.append(ch);
                if (ch == QLatin1Char('\'')) { if (next == QLatin1Char('\'')) { buffer.append(next); ++i; } else inSingleQuote = false; }
                continue;
            }
            if (ch == QLatin1Char('-') && next == QLatin1Char('-')) { buffer.append(line.mid(i)); break; }
            if (ch == QLatin1Char('/') && next == QLatin1Char('*')) { buffer.append(ch).append(next); ++i; inBlockComment = true; continue; }
            if (ch == QLatin1Char('\'')) { inSingleQuote = true; buffer.append(ch); continue; }
            if (!isPlSql && i + delimLen <= lineLen && line.mid(i, delimLen) == delim) {
                flushBuffer(state, buffer, sourceFile, bufferStartLine, depth, false);
                i += delimLen - 1;
                bufferStartLine = lineNo;
                continue;
            }
            buffer.append(ch);
        }
        if (!buffer.isEmpty()) buffer.append(QLatin1Char('\n'));
    }
    flushBuffer(state, buffer, sourceFile, bufferStartLine, depth, false);
}

QString formatRowForSpool(const QueryResult &res, qint64 maxRows = 1000) {
    if (res.columns.isEmpty()) return {};
    QString out = res.columns.join(QLatin1Char('\t')) + QLatin1Char('\n');
    const int limit = int(qMin<qint64>(res.rows.size(), maxRows));
    for (int r = 0; r < limit; ++r) {
        QStringList cells;
        for (const QVariant &v : res.rows.at(r))
            cells.append(v.isNull() ? QStringLiteral("NULL") : v.toString());
        out += cells.join(QLatin1Char('\t')) + QLatin1Char('\n');
    }
    if (res.truncated || res.rows.size() > maxRows) out += trText(QStringLiteral("... (结果已截断)\n"));
    return out;
}

OpsScriptStepResult executeCopyDirective(Database &db, const OpsCopyDirective &dir,
                                         const OpsScriptRunOptions &runOpts, const Cancellation &cancel, int stepIndex) {
    OpsScriptStepResult r;
    r.stepIndex = stepIndex;
    r.kind = OpsScriptStepKind::Copy;
    QElapsedTimer timer;
    timer.start();
    const qint64 maxRows = qMin(dir.maxRows, runOpts.maxCopyRows);
    const qint64 maxBytes = qMin(dir.maxBytes, runOpts.maxCopyBytes);

    if (!dir.isFrom) {
        const QString colExpr = dir.columns.isEmpty() ? QStringLiteral("*") : dir.columns.join(QStringLiteral(", "));
        r.sql = QStringLiteral("SELECT %1 FROM %2").arg(colExpr, dir.tableName);
        QueryLimits limits;
        limits.maxRows = int(qMin<qint64>(maxRows, 1000000));
        limits.maxBytes = maxBytes;
        const QueryResult qr = db.execute(r.sql, limits, cancel);
        r.elapsedMs = timer.elapsed();
        if (qr.cancelled || (cancel && cancel->load())) { r.cancelled = true; r.succeeded = false; return r; }
        if (!qr.error.isEmpty()) { r.succeeded = false; r.error = qr.error; return r; }
        QSaveFile out(dir.filePath);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) {
            r.succeeded = false;
            r.error = trText(QStringLiteral("无法写入目标文件 %1：%2")).arg(dir.filePath, out.errorString());
            return r;
        }
        qint64 writtenBytes = 0;
        if (dir.header && !qr.columns.isEmpty()) {
            QStringList hdr;
            for (const QString &col : qr.columns) hdr.append(formatCsvCell(col, dir.delimiter, dir.quoteChar));
            const QByteArray line = (hdr.join(dir.delimiter) + QLatin1Char('\n')).toUtf8();
            out.write(line); writtenBytes += line.size();
        }
        for (int rowIdx = 0; rowIdx < int(qr.rows.size()); ++rowIdx) {
            if (cancel && cancel->load()) { out.cancelWriting(); r.cancelled = true; r.succeeded = false; return r; }
            QStringList cells;
            for (const QVariant &v : qr.rows.at(rowIdx))
                cells.append(v.isNull() ? dir.nullString : formatCsvCell(v.toString(), dir.delimiter, dir.quoteChar));
            const QByteArray line = (cells.join(dir.delimiter) + QLatin1Char('\n')).toUtf8();
            if (writtenBytes + line.size() > maxBytes) { r.outputText = trText(QStringLiteral("已达到字节上限，导出截断")); break; }
            out.write(line); writtenBytes += line.size(); ++r.rowsReturned;
        }
        if (!out.commit()) {
            r.succeeded = false;
            r.error = trText(QStringLiteral("提交导出文件失败：%1")).arg(out.errorString());
            return r;
        }
        r.outputText = trText(QStringLiteral("已导出 %1 行到 %2")).arg(r.rowsReturned).arg(dir.filePath);
        return r;
    }

    QFile in(dir.filePath);
    if (!in.exists()) { r.succeeded = false; r.error = trText(QStringLiteral("找不到导入文件：%1")).arg(dir.filePath); return r; }
    if (in.size() > maxBytes) {
        r.succeeded = false;
        r.error = trText(QStringLiteral("导入文件超过安全上限 (%1 字节)：%2")).arg(maxBytes).arg(dir.filePath);
        return r;
    }
    if (!in.open(QIODevice::ReadOnly | QIODevice::Text)) {
        r.succeeded = false;
        r.error = trText(QStringLiteral("无法打开导入文件 %1：%2")).arg(dir.filePath, in.errorString());
        return r;
    }
    QTextStream ts(&in);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    ts.setEncoding(QStringConverter::Utf8);
#else
    ts.setCodec("UTF-8");
#endif
    QStringList insertCols = dir.columns;
    if (dir.header && !ts.atEnd()) {
        const QString hdrLine = ts.readLine();
        if (insertCols.isEmpty()) insertCols = parseCsvLine(hdrLine, dir.delimiter, dir.quoteChar);
    }
    const QString colClause = insertCols.isEmpty() ? QString{} : QStringLiteral(" (%1)").arg(insertCols.join(QStringLiteral(", ")));
    qint64 imported = 0;
    while (!ts.atEnd() && imported < maxRows) {
        if (cancel && cancel->load()) { r.cancelled = true; r.succeeded = false; r.elapsedMs = timer.elapsed(); return r; }
        const QString line = ts.readLine();
        if (line.trimmed().isEmpty()) continue;
        QStringList literals;
        for (const QString &f : parseCsvLine(line, dir.delimiter, dir.quoteChar)) {
            const bool isNullVal = (!dir.nullString.isEmpty() && f == dir.nullString) ||
                                   (dir.nullString.isEmpty() && f.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0);
            literals.append(isNullVal ? QStringLiteral("NULL") : escapeSqlStringLiteral(f));
        }
        r.sql = QStringLiteral("INSERT INTO %1%2 VALUES (%3)").arg(dir.tableName, colClause, literals.join(QStringLiteral(", ")));
        const QueryResult qr = db.execute(r.sql, runOpts.limits, cancel);
        if (qr.cancelled || (cancel && cancel->load())) { r.cancelled = true; r.succeeded = false; r.elapsedMs = timer.elapsed(); return r; }
        if (!qr.error.isEmpty()) {
            r.succeeded = false;
            r.error = trText(QStringLiteral("第 %1 行导入失败：%2")).arg(imported + 1).arg(qr.error);
            r.elapsedMs = timer.elapsed();
            return r;
        }
        ++imported;
    }
    r.affectedRows = imported;
    r.elapsedMs = timer.elapsed();
    r.outputText = trText(QStringLiteral("已导入 %1 行自 %2")).arg(imported).arg(dir.filePath);
    return r;
}

} // namespace

QString opsScriptDialectName(OpsScriptDialect dialect) {
    switch (dialect) {
    case OpsScriptDialect::OracleSqlPlus: return trText(QStringLiteral("Oracle SQL*Plus"));
    case OpsScriptDialect::PostgresPsql: return trText(QStringLiteral("PostgreSQL psql"));
    case OpsScriptDialect::MySqlCli: return trText(QStringLiteral("MySQL CLI"));
    case OpsScriptDialect::Auto: break;
    }
    return trText(QStringLiteral("自动检测"));
}

QString opsScriptStepKindName(OpsScriptStepKind kind) {
    switch (kind) {
    case OpsScriptStepKind::Sql: return trText(QStringLiteral("SQL"));
    case OpsScriptStepKind::PlSqlBlock: return trText(QStringLiteral("PL/SQL 块"));
    case OpsScriptStepKind::Exec: return trText(QStringLiteral("EXEC 调用"));
    case OpsScriptStepKind::Prompt: return trText(QStringLiteral("PROMPT 输出"));
    case OpsScriptStepKind::SpoolStart: return trText(QStringLiteral("SPOOL 开始"));
    case OpsScriptStepKind::SpoolOff: return trText(QStringLiteral("SPOOL 结束"));
    case OpsScriptStepKind::Define: return trText(QStringLiteral("定义变量"));
    case OpsScriptStepKind::Undefine: return trText(QStringLiteral("取消变量"));
    case OpsScriptStepKind::SetDefine: return trText(QStringLiteral("SET DEFINE"));
    case OpsScriptStepKind::Variable: return trText(QStringLiteral("绑定变量"));
    case OpsScriptStepKind::Include: return trText(QStringLiteral("包含脚本"));
    case OpsScriptStepKind::Copy: return trText(QStringLiteral("\\copy 传输"));
    case OpsScriptStepKind::MetaCommand: return trText(QStringLiteral("元命令"));
    case OpsScriptStepKind::DelimiterChange: return trText(QStringLiteral("DELIMITER"));
    case OpsScriptStepKind::UseDatabase: return trText(QStringLiteral("USE 切换库"));
    case OpsScriptStepKind::Timing: return trText(QStringLiteral("计时设置"));
    case OpsScriptStepKind::Comment: return trText(QStringLiteral("注释"));
    case OpsScriptStepKind::Notice: return trText(QStringLiteral("提示"));
    }
    return trText(QStringLiteral("步骤"));
}

OpsScriptDialect detectOpsScriptDialect(const QString &scriptText, DatabaseKind driver) {
    if (usesOracleSql(driver) || driver == DatabaseKind::Dameng || driver == DatabaseKind::YashanDb)
        return OpsScriptDialect::OracleSqlPlus;
    if (usesPostgresCompatibleSql(driver) || driver == DatabaseKind::CustomPostgres)
        return OpsScriptDialect::PostgresPsql;
    if (isMySqlFamily(driver))
        return OpsScriptDialect::MySqlCli;
    static const QRegularExpression psqlRe(QStringLiteral(R"(^\s*\\(?:i|ir|set|unset|copy|dt|d|dn|df|timing|echo)\b)"),
                                           QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    if (psqlRe.match(scriptText).hasMatch()) return OpsScriptDialect::PostgresPsql;
    static const QRegularExpression mysqlRe(QStringLiteral(R"(^\s*(?:DELIMITER\s+\S+|SOURCE\s+\S+|\\\.\s+\S+))"),
                                            QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    if (mysqlRe.match(scriptText).hasMatch()) return OpsScriptDialect::MySqlCli;
    return OpsScriptDialect::OracleSqlPlus;
}

QStringList extractSubstitutionVariables(const QString &scriptText, OpsScriptDialect dialect, QChar defineChar) {
    QStringList vars;
    if (dialect == OpsScriptDialect::MySqlCli) return vars;
    const int n = int(scriptText.size());
    bool inLine = false, inBlock = false, inSingle = false, inDouble = false;
    for (int i = 0; i < n; ++i) {
        const QChar ch = scriptText.at(i), next = (i + 1 < n) ? scriptText.at(i + 1) : QChar();
        if (inLine) { if (ch == QLatin1Char('\n')) inLine = false; continue; }
        if (inBlock) { if (ch == QLatin1Char('*') && next == QLatin1Char('/')) { ++i; inBlock = false; } continue; }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-') && !inSingle && !inDouble) { ++i; inLine = true; continue; }
        if (ch == QLatin1Char('/') && next == QLatin1Char('*') && !inSingle && !inDouble) { ++i; inBlock = true; continue; }
        if (dialect == OpsScriptDialect::PostgresPsql) {
            if (inSingle) { if (ch == QLatin1Char('\'')) { if (next == QLatin1Char('\'')) ++i; else inSingle = false; } continue; }
            if (inDouble) { if (ch == QLatin1Char('"')) { if (next == QLatin1Char('"')) ++i; else inDouble = false; } continue; }
            if (ch == QLatin1Char('\'')) { inSingle = true; continue; }
            if (ch == QLatin1Char('"')) { inDouble = true; continue; }
            if (ch == QLatin1Char(':') && !(i > 0 && scriptText.at(i - 1) == QLatin1Char(':')) && next != QLatin1Char(':')) {
                if ((next == QLatin1Char('\'') || next == QLatin1Char('"')) && i + 2 < n && isIdentStart(scriptText.at(i + 2))) {
                    int end = i + 3;
                    while (end < n && isIdentChar(scriptText.at(end))) ++end;
                    if (end < n && scriptText.at(end) == next) { addUnique(vars, scriptText.mid(i + 2, end - (i + 2))); i = end; }
                } else if (isIdentStart(next)) {
                    int end = i + 2;
                    while (end < n && isIdentChar(scriptText.at(end))) ++end;
                    addUnique(vars, scriptText.mid(i + 1, end - (i + 1)));
                    i = end - 1;
                }
            }
        } else if (!defineChar.isNull() && ch == defineChar) {
            int start = i + 1;
            if (start < n && scriptText.at(start) == defineChar) ++start;
            if (start < n && isIdentStart(scriptText.at(start))) {
                int end = start + 1;
                while (end < n && isIdentChar(scriptText.at(end))) ++end;
                addUnique(vars, scriptText.mid(start, end - start));
                i = end - 1;
            }
        }
    }
    return vars;
}

OpsScriptPlan planOpsScript(const QString &scriptText, const OpsScriptOptions &options) {
    PlanState state;
    state.dialect = (options.dialect == OpsScriptDialect::Auto) ? detectOpsScriptDialect(scriptText, options.driver) : options.dialect;
    state.maxIncludeDepth = qBound(1, options.maxIncludeDepth, 64);
    state.defineChar = options.defineChar;
    state.defineEnabled = options.defineEnabled;
    state.maxCopyRows = qMax<qint64>(1, options.maxCopyRows);
    state.maxCopyBytes = qMax<qint64>(1024, options.maxCopyBytes);
    state.variables = options.variables;
    state.plan.dialect = state.dialect;

    const QString rootPath = options.rootFilePath.trimmed();
    QString currentDir = options.baseDir.trimmed();
    if (currentDir.isEmpty() && !rootPath.isEmpty()) currentDir = QFileInfo(rootPath).absolutePath();
    if (!rootPath.isEmpty()) {
        const QString canon = canonicalOrAbsolute(rootPath);
        state.activeIncludeStack.insert(canon);
        state.plan.includedFiles.append(canon);
    }
    parseScriptRecursive(state, scriptText, currentDir, rootPath, 0);
    state.plan.resolvedVariables = state.variables;
    return state.plan;
}

OpsScriptRunResult executeOpsScript(Database &db, const OpsScriptPlan &plan,
                                    const OpsScriptRunOptions &runOpts, const Cancellation &cancel,
                                    const std::function<void(int done, int total, const OpsScriptStepResult &)> &onStep) {
    OpsScriptRunResult result;
    result.totalSteps = int(plan.steps.size());
    QElapsedTimer totalTimer;
    totalTimer.start();
    bool timing = runOpts.timingEnabled, defineEnabled = runOpts.defineEnabled;
    QChar defineChar = runOpts.defineChar;
    QMap<QString, QString> vars = plan.resolvedVariables;
    for (auto it = runOpts.variables.constBegin(); it != runOpts.variables.constEnd(); ++it)
        vars.insert(it.key(), it.value());

    std::unique_ptr<QFile> spoolFile;
    QString currentSpoolPath;
    auto writeSpool = [&](const QString &text) {
        if (spoolFile && spoolFile->isOpen()) { spoolFile->write(text.toUtf8()); spoolFile->flush(); }
    };
    auto openSpool = [&](const QString &path, bool append) -> QString {
        if (spoolFile && spoolFile->isOpen()) spoolFile->close();
        spoolFile.reset(); currentSpoolPath.clear();
        if (path.trimmed().isEmpty()) return {};
        auto f = std::make_unique<QFile>(path);
        const QIODevice::OpenMode mode = QIODevice::WriteOnly | QIODevice::Text | (append ? QIODevice::Append : QIODevice::Truncate);
        if (!f->open(mode)) return trText(QStringLiteral("无法打开 SPOOL 文件 %1：%2")).arg(path, f->errorString());
        spoolFile = std::move(f); currentSpoolPath = path; addUnique(result.spoolFiles, path);
        return {};
    };
    if (!runOpts.spoolOverridePath.trimmed().isEmpty()) {
        const QString err = openSpool(runOpts.spoolOverridePath, false);
        if (!err.isEmpty()) result.warnings.append(err);
    }
    QueryLimits limits = runOpts.limits;
    if (runOpts.maxRowsPerStatement > 0) limits.maxRows = runOpts.maxRowsPerStatement;
    if (runOpts.maxBytesPerStatement > 0) limits.maxBytes = runOpts.maxBytesPerStatement;

    for (int i = 0; i < int(plan.steps.size()); ++i) {
        if (cancel && cancel->load()) { result.cancelled = true; result.succeeded = false; break; }
        const OpsScriptStep &step = plan.steps.at(i);
        OpsScriptStepResult sr;
        sr.stepIndex = step.index; sr.kind = step.kind; sr.spoolFile = currentSpoolPath;

        switch (step.kind) {
        case OpsScriptStepKind::Prompt:
            sr.outputText = applyVarSubstitutions(step.message, plan.dialect, vars, defineChar, defineEnabled);
            result.promptLog.append(sr.outputText); writeSpool(sr.outputText + QLatin1Char('\n'));
            break;
        case OpsScriptStepKind::SpoolStart: {
            const QString err = openSpool(step.value, step.append);
            if (!err.isEmpty()) { sr.succeeded = false; sr.error = err; ++result.failedSteps; }
            else {
                sr.spoolFile = currentSpoolPath;
                sr.outputText = trText(QStringLiteral("SPOOL -> %1 (%2)")).arg(currentSpoolPath, step.append ? QStringLiteral("APPEND") : QStringLiteral("REPLACE"));
            }
            break;
        }
        case OpsScriptStepKind::SpoolOff:
            if (spoolFile && spoolFile->isOpen()) { spoolFile->close(); spoolFile.reset(); }
            sr.outputText = trText(QStringLiteral("SPOOL 已关闭")); currentSpoolPath.clear();
            break;
        case OpsScriptStepKind::SetDefine:
            defineEnabled = step.enabled;
            if (step.enabled && step.value.size() == 1) defineChar = step.value.at(0);
            sr.skipped = true;
            break;
        case OpsScriptStepKind::Define: vars.insert(step.key, step.value); sr.skipped = true; break;
        case OpsScriptStepKind::Undefine: vars.remove(step.key); sr.skipped = true; break;
        case OpsScriptStepKind::Variable: result.variableNotices.append(step.message); sr.outputText = step.message; break;
        case OpsScriptStepKind::Timing: timing = step.enabled; sr.outputText = step.message; break;
        case OpsScriptStepKind::Comment:
        case OpsScriptStepKind::Include:
        case OpsScriptStepKind::DelimiterChange:
        case OpsScriptStepKind::Notice:
            sr.outputText = step.message; sr.skipped = true; break;
        case OpsScriptStepKind::Copy:
            if (!step.copy.has_value()) { sr.skipped = true; break; }
            sr = executeCopyDirective(db, *step.copy, runOpts, cancel, step.index);
            sr.spoolFile = currentSpoolPath; ++result.executedSteps;
            if (sr.cancelled) { result.cancelled = true; result.succeeded = false; }
            else if (sr.succeeded) {
                ++result.succeededSteps;
                if (!sr.outputText.isEmpty()) { result.promptLog.append(sr.outputText); writeSpool(sr.outputText + QLatin1Char('\n')); }
            } else { ++result.failedSteps; writeSpool(trText(QStringLiteral("错误: %1\n")).arg(sr.error)); }
            break;
        case OpsScriptStepKind::Sql:
        case OpsScriptStepKind::PlSqlBlock:
        case OpsScriptStepKind::Exec:
        case OpsScriptStepKind::MetaCommand:
        case OpsScriptStepKind::UseDatabase: {
            const QString finalSql = applyVarSubstitutions(step.sql, plan.dialect, vars, defineChar, defineEnabled);
            sr.sql = finalSql;
            QElapsedTimer stTimer;
            stTimer.start();
            const QueryResult qr = (step.kind == OpsScriptStepKind::PlSqlBlock || step.kind == OpsScriptStepKind::Exec)
                                       ? db.executeDefinition(finalSql, limits, cancel)
                                       : db.execute(finalSql, limits, cancel);
            sr.elapsedMs = stTimer.elapsed(); ++result.executedSteps;
            if (qr.cancelled || (cancel && cancel->load())) { sr.cancelled = true; sr.succeeded = false; result.cancelled = true; result.succeeded = false; }
            else if (!qr.error.isEmpty()) { sr.succeeded = false; sr.error = qr.error; ++result.failedSteps; writeSpool(trText(QStringLiteral("错误: %1\n")).arg(qr.error)); }
            else {
                ++result.succeededSteps; sr.affectedRows = qr.affectedRows; sr.rowsReturned = int(qr.rows.size());
                const QString spoolText = formatRowForSpool(qr, limits.maxRows);
                if (!spoolText.isEmpty()) writeSpool(spoolText);
                if (timing) {
                    sr.outputText = trText(QStringLiteral("耗时：%1 ms")).arg(sr.elapsedMs);
                    result.promptLog.append(sr.outputText); writeSpool(sr.outputText + QLatin1Char('\n'));
                }
            }
            break;
        }
        }
        result.stepResults.append(sr);
        if (onStep) onStep(i + 1, result.totalSteps, sr);
        if (result.cancelled) break;
        if (!sr.succeeded && !runOpts.continueOnError) { result.succeeded = false; result.error = sr.error; break; }
    }
    if (spoolFile && spoolFile->isOpen()) spoolFile->close();
    if (result.failedSteps > 0) result.succeeded = false;
    result.totalElapsedMs = totalTimer.elapsed();
    return result;
}

} // namespace quesail
