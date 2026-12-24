// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/doris_ingest_wizard.hpp"

#include "quesail/doris_dba.hpp"
#include "quesail/doris_stream_load.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QSet>
#include <QVector>

#include <algorithm>
#include <initializer_list>
#include <stdexcept>

namespace quesail {
namespace {

bool hasControlChars(const QString &text, bool allowNewlines = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

void ensureSingleLine(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty())
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    if (hasControlChars(value, false))
        throw std::runtime_error(trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
}

void ensureMultiLineSafe(const QString &value, const QString &label) {
    if (hasControlChars(value, true))
        throw std::runtime_error(trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
}

QString quoteDouble(const QString &value, const QString &label) {
    ensureSingleLine(value, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString propLine(const QString &key, const QString &value, const QString &label) {
    return QStringLiteral("    \"%1\" = %2").arg(key, quoteDouble(value, label));
}

QString separatorPropLine(const QString &value, const QString &label) {
    QString normalized = value;
    normalized.remove(QLatin1Char('\t'));
    ensureSingleLine(normalized, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    escaped.replace(QLatin1Char('\t'), QStringLiteral("\\t"));
    return QStringLiteral("    \"column_separator\" = \"%1\"").arg(escaped);
}

bool isValidS3Uri(const QString &uri) {
    const QString lower = uri.trimmed().toLower();
    if (lower.startsWith(QLatin1String("s3://")))
        return int(lower.size()) > 5;
    if (lower.startsWith(QLatin1String("s3a://")) || lower.startsWith(QLatin1String("s3n://")))
        return int(lower.size()) > 6;
    return false;
}

bool isSupportedS3Format(const QString &fmt) {
    return fmt == QLatin1String("parquet") || fmt == QLatin1String("orc") ||
           fmt == QLatin1String("csv") || fmt == QLatin1String("csv_with_names") ||
           fmt == QLatin1String("csv_with_names_and_types") || fmt == QLatin1String("json");
}

bool isCsvFamilyFormat(const QString &fmt) {
    return fmt == QLatin1String("csv") || fmt == QLatin1String("csv_with_names") ||
           fmt == QLatin1String("csv_with_names_and_types");
}

QString unquoteAnyIdentifier(QString raw) {
    raw = raw.trimmed();
    int dotPos = -1;
    bool inTick = false, inDouble = false, inBracket = false;
    for (int i = 0; i < int(raw.size()); ++i) {
        const QChar c = raw.at(i);
        if (c == QLatin1Char('`') && !inDouble && !inBracket) inTick = !inTick;
        else if (c == QLatin1Char('"') && !inTick && !inBracket) inDouble = !inDouble;
        else if (c == QLatin1Char('[') && !inTick && !inDouble) inBracket = true;
        else if (c == QLatin1Char(']') && inBracket) inBracket = false;
        else if (c == QLatin1Char('.') && !inTick && !inDouble && !inBracket) dotPos = i;
    }
    if (dotPos >= 0)
        raw = raw.mid(dotPos + 1).trimmed();
    if (int(raw.size()) >= 2) {
        const QChar a = raw.at(0), b = raw.at(int(raw.size()) - 1);
        if (a == QLatin1Char('`') && b == QLatin1Char('`'))
            raw = raw.mid(1, int(raw.size()) - 2).replace(QStringLiteral("``"), QStringLiteral("`"));
        else if (a == QLatin1Char('"') && b == QLatin1Char('"'))
            raw = raw.mid(1, int(raw.size()) - 2).replace(QStringLiteral("\"\""), QStringLiteral("\""));
        else if (a == QLatin1Char('[') && b == QLatin1Char(']'))
            raw = raw.mid(1, int(raw.size()) - 2);
    }
    return raw.trimmed();
}

// ---------------------------------------------------------------------------
// Lightweight Lexical CREATE TABLE Column Extractor
// ---------------------------------------------------------------------------

struct ParsedColumn {
    QString name;
    QString rawType;
    QString dorisType;
    bool nullable = true;
    bool primaryKey = false;
    QString comment;
};

struct ParsedTableDdl {
    QString tableName;
    QVector<ParsedColumn> columns;
    QStringList primaryKeyColumns;
    bool foundCreateTable = false;
};

int skipCommentOrString(const QString &s, int i) {
    const int n = int(s.size());
    const QChar c = s.at(i);
    if ((c == QLatin1Char('-') && i + 1 < n && s.at(i + 1) == QLatin1Char('-')) || c == QLatin1Char('#')) {
        while (i < n && s.at(i) != QLatin1Char('\n')) ++i;
        return i;
    }
    if (c == QLatin1Char('/') && i + 1 < n && s.at(i + 1) == QLatin1Char('*')) {
        i += 2;
        while (i + 1 < n && !(s.at(i) == QLatin1Char('*') && s.at(i + 1) == QLatin1Char('/'))) ++i;
        return std::min(n, i + 2);
    }
    if (c == QLatin1Char('\'') || c == QLatin1Char('`') || c == QLatin1Char('"')) {
        const QChar q = c;
        ++i;
        while (i < n) {
            if (q == QLatin1Char('\'') && s.at(i) == QLatin1Char('\\') && i + 1 < n) { i += 2; continue; }
            if (s.at(i) == q) {
                if (i + 1 < n && s.at(i + 1) == q) { i += 2; continue; }
                return i + 1;
            }
            ++i;
        }
        return n;
    }
    if (c == QLatin1Char('[')) {
        while (i < n && s.at(i) != QLatin1Char(']')) ++i;
        return std::min(n, i + 1);
    }
    return i;
}

QStringList splitTopLevelCommas(const QString &body) {
    QStringList parts;
    int depth = 0, start = 0;
    const int n = int(body.size());
    for (int i = 0; i < n;) {
        const int next = skipCommentOrString(body, i);
        if (next > i) { i = next; continue; }
        const QChar c = body.at(i);
        if (c == QLatin1Char('(')) ++depth;
        else if (c == QLatin1Char(')') && depth > 0) --depth;
        else if (c == QLatin1Char(',') && depth == 0) {
            const QString seg = body.mid(start, i - start).trimmed();
            if (!seg.isEmpty()) parts.append(seg);
            start = i + 1;
        }
        ++i;
    }
    const QString tail = body.mid(start).trimmed();
    if (!tail.isEmpty()) parts.append(tail);
    return parts;
}

QString stripLeadingComments(const QString &s) {
    int i = 0;
    const int n = int(s.size());
    while (i < n) {
        while (i < n && s.at(i).isSpace()) ++i;
        if (i < n) {
            const QChar c = s.at(i);
            if (c == QLatin1Char('#') ||
                (c == QLatin1Char('-') && i + 1 < n && s.at(i + 1) == QLatin1Char('-')) ||
                (c == QLatin1Char('/') && i + 1 < n && s.at(i + 1) == QLatin1Char('*'))) {
                i = skipCommentOrString(s, i);
                continue;
            }
        }
        break;
    }
    return s.mid(i).trimmed();
}

QString readFirstIdentifier(const QString &text, int &posOut) {
    const int n = int(text.size());
    int i = 0;
    while (i < n && text.at(i).isSpace()) ++i;
    const int start = i;
    if (i < n && (text.at(i) == QLatin1Char('`') || text.at(i) == QLatin1Char('"') || text.at(i) == QLatin1Char('['))) {
        i = skipCommentOrString(text, i);
    } else {
        while (i < n && !text.at(i).isSpace() && text.at(i) != QLatin1Char('(') && text.at(i) != QLatin1Char(',')) ++i;
    }
    posOut = i;
    return unquoteAnyIdentifier(text.mid(start, i - start));
}

void extractPrimaryKeyColumns(const QString &clause, QStringList &outCols) {
    const int open = clause.indexOf(QLatin1Char('('));
    const int close = clause.lastIndexOf(QLatin1Char(')'));
    if (open < 0 || close <= open) return;
    const QStringList items = splitTopLevelCommas(clause.mid(open + 1, close - open - 1));
    for (int i = 0; i < int(items.size()); ++i) {
        QString item = items.at(i).trimmed();
        const int paren = item.indexOf(QLatin1Char('('));
        if (paren > 0) item = item.left(paren).trimmed();
        int endPos = 0;
        const QString col = readFirstIdentifier(item, endPos);
        if (!col.isEmpty()) outCols.append(col);
    }
}

bool isTableConstraintClause(const QString &upper) {
    static const char *const kPrefixes[] = {
        "PRIMARY ", "PRIMARY(", "UNIQUE ", "UNIQUE(", "KEY ", "KEY(",
        "INDEX ", "INDEX(", "FULLTEXT ", "SPATIAL ", "CONSTRAINT ",
        "FOREIGN ", "CHECK ", "CHECK(", "EXCLUDE ", "PERIOD "
    };
    for (const char *prefix : kPrefixes) {
        if (upper.startsWith(QLatin1String(prefix)))
            return true;
    }
    return false;
}

QString extractTypeExpression(const QString &rest, int &afterTypePos) {
    const int n = int(rest.size());
    int i = 0;
    while (i < n && rest.at(i).isSpace()) ++i;
    const int start = i;
    int depth = 0;
    while (i < n) {
        const QChar c = rest.at(i);
        if (c == QLatin1Char('(')) { ++depth; ++i; continue; }
        if (c == QLatin1Char(')')) {
            if (depth > 0) { --depth; ++i; if (depth == 0) break; continue; }
            break;
        }
        if (depth == 0 && c.isSpace()) break;
        ++i;
    }
    int endPos = i;
    auto peekWord = [&](int from, int &wordEnd) -> QString {
        int p = from;
        while (p < n && rest.at(p).isSpace()) ++p;
        const int ws = p;
        while (p < n && (rest.at(p).isLetterOrNumber() || rest.at(p) == QLatin1Char('_'))) ++p;
        wordEnd = p;
        return rest.mid(ws, p - ws).toUpper();
    };
    const QString firstWord = rest.mid(start, endPos - start).toUpper();
    int nextEnd = endPos;
    const QString next = peekWord(endPos, nextEnd);
    if ((firstWord == QLatin1String("CHARACTER") && next == QLatin1String("VARYING")) ||
        (firstWord == QLatin1String("DOUBLE") && next == QLatin1String("PRECISION")) ||
        (firstWord == QLatin1String("NATIONAL") && (next == QLatin1String("CHAR") || next == QLatin1String("VARCHAR")))) {
        endPos = nextEnd;
        int p = endPos;
        while (p < n && rest.at(p).isSpace()) ++p;
        if (p < n && rest.at(p) == QLatin1Char('(')) {
            int d = 0;
            while (p < n) {
                if (rest.at(p) == QLatin1Char('(')) ++d;
                else if (rest.at(p) == QLatin1Char(')') && --d == 0) { endPos = p + 1; break; }
                ++p;
            }
        }
    } else if (firstWord.startsWith(QLatin1String("TIMESTAMP")) &&
               (next == QLatin1String("WITH") || next == QLatin1String("WITHOUT"))) {
        int p = nextEnd, wEnd = p;
        QString w = peekWord(p, wEnd);
        if (w == QLatin1String("LOCAL")) { p = wEnd; w = peekWord(p, wEnd); }
        if (w == QLatin1String("TIME")) {
            int zEnd = wEnd;
            if (peekWord(wEnd, zEnd) == QLatin1String("ZONE")) endPos = zEnd;
        }
    }
    afterTypePos = endPos;
    return rest.mid(start, endPos - start).trimmed();
}

QString extractCommentLiteral(const QString &tail) {
    static const QRegularExpression kCommentRe(
        QStringLiteral("\\bCOMMENT\\s+'((?:''|\\\\.|[^'])*)'"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kCommentRe.match(tail);
    if (!m.hasMatch()) return {};
    return m.captured(1).replace(QStringLiteral("''"), QStringLiteral("'"))
                        .replace(QStringLiteral("\\'"), QStringLiteral("'"));
}

ParsedTableDdl parseSourceCreateTable(const QString &ddl, DatabaseKind sourceKind) {
    ParsedTableDdl out;
    static const QRegularExpression kCreateRe(
        QStringLiteral("\\bCREATE\\s+(?:(?:OR\\s+REPLACE|GLOBAL|LOCAL|TEMP|TEMPORARY|UNLOGGED|EXTERNAL)\\s+)*TABLE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([^\\s(]+)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kCreateRe.match(ddl);
    if (!m.hasMatch()) return out;

    out.foundCreateTable = true;
    out.tableName = unquoteAnyIdentifier(m.captured(1));
    const int openParen = ddl.indexOf(QLatin1Char('('), int(m.capturedEnd()));
    if (openParen < 0) return out;

    int depth = 0, closeParen = -1;
    for (int i = openParen; i < int(ddl.size());) {
        const int next = skipCommentOrString(ddl, i);
        if (next > i) { i = next; continue; }
        if (ddl.at(i) == QLatin1Char('(')) ++depth;
        else if (ddl.at(i) == QLatin1Char(')') && --depth == 0) { closeParen = i; break; }
        ++i;
    }
    if (closeParen <= openParen) return out;

    static const QRegularExpression kNullRe(QStringLiteral("\\bNULL\\b"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kPkRe(QStringLiteral("\\bPRIMARY\\s+KEY\\b"), QRegularExpression::CaseInsensitiveOption);
    const QStringList entries = splitTopLevelCommas(ddl.mid(openParen + 1, closeParen - openParen - 1));
    for (int i = 0; i < int(entries.size()); ++i) {
        const QString entry = stripLeadingComments(entries.at(i));
        if (entry.isEmpty()) continue;
        const QString upper = entry.toUpper();
        if (isTableConstraintClause(upper)) {
            if (upper.startsWith(QLatin1String("PRIMARY ")) || upper.startsWith(QLatin1String("PRIMARY("))) {
                extractPrimaryKeyColumns(entry, out.primaryKeyColumns);
            } else if (upper.startsWith(QLatin1String("CONSTRAINT "))) {
                const int pkPos = upper.indexOf(QLatin1String("PRIMARY KEY"));
                if (pkPos >= 0) extractPrimaryKeyColumns(entry.mid(pkPos), out.primaryKeyColumns);
            }
            continue;
        }
        int afterName = 0, afterType = 0;
        const QString colName = readFirstIdentifier(entry, afterName);
        if (colName.isEmpty()) continue;
        const QString afterNameText = entry.mid(afterName);
        const QString rawType = extractTypeExpression(afterNameText, afterType);
        if (rawType.isEmpty()) continue;

        const QString tail = afterNameText.mid(afterType);
        const QString tailUpper = tail.toUpper();
        ParsedColumn col;
        col.name = colName;
        col.rawType = rawType;
        col.comment = extractCommentLiteral(tail);
        if (tailUpper.contains(QLatin1String("NOT NULL"))) col.nullable = false;
        else if (kNullRe.match(tail).hasMatch()) col.nullable = true;
        else if (sourceKind == DatabaseKind::ClickHouse) col.nullable = false;
        if (kPkRe.match(tail).hasMatch()) {
            col.primaryKey = true;
            col.nullable = false;
            out.primaryKeyColumns.append(col.name);
        }
        out.columns.append(col);
    }
    return out;
}

bool inTypeSet(const QString &base, std::initializer_list<const char *> names) {
    for (const char *name : names) {
        if (base == QLatin1String(name))
            return true;
    }
    return false;
}

#define TYPE_IN(base, ...) inTypeSet((base), {__VA_ARGS__})

QString mapTypeToDoris(const QString &rawType,
                       DatabaseKind sourceKind,
                       bool &isNullableOut,
                       QStringList &notes,
                       QStringList &warnings) {
    const QString trimmed = rawType.trimmed();
    const int open = trimmed.indexOf(QLatin1Char('('));
    const int close = trimmed.lastIndexOf(QLatin1Char(')'));
    const QString base = (open < 0 ? trimmed : trimmed.left(open).trimmed()).toUpper();
    const QString args = (open >= 0 && close > open) ? trimmed.mid(open + 1, close - open - 1).trimmed() : QString();

    // Generic/ClickHouse wrappers
    if (base == QLatin1String("NULLABLE") && !args.isEmpty()) {
        isNullableOut = true;
        return mapTypeToDoris(args, sourceKind, isNullableOut, notes, warnings);
    }
    if (base == QLatin1String("LOWCARDINALITY") && !args.isEmpty())
        return mapTypeToDoris(args, sourceKind, isNullableOut, notes, warnings);
    if (base == QLatin1String("ARRAY") && !args.isEmpty()) {
        bool n = true;
        return QStringLiteral("ARRAY<%1>").arg(mapTypeToDoris(args, sourceKind, n, notes, warnings));
    }
    if (base == QLatin1String("MAP") && !args.isEmpty()) {
        const QStringList kv = splitTopLevelCommas(args);
        if (int(kv.size()) == 2) {
            bool kn = true, vn = true;
            return QStringLiteral("MAP<%1, %2>").arg(
                mapTypeToDoris(kv.at(0), sourceKind, kn, notes, warnings),
                mapTypeToDoris(kv.at(1), sourceKind, vn, notes, warnings));
        }
    }

    // ClickHouse explicit bit-width types
    if (sourceKind == DatabaseKind::ClickHouse) {
        if (base == QLatin1String("INT8")) return QStringLiteral("TINYINT");
        if (base == QLatin1String("INT16") || base == QLatin1String("UINT8")) {
            if (base == QLatin1String("UINT8"))
                notes.append(trText(QStringLiteral("ClickHouse UInt8 已拓宽映射为 SMALLINT 以避免符号溢出。")));
            return QStringLiteral("SMALLINT");
        }
        if (base == QLatin1String("INT32") || base == QLatin1String("UINT16")) return QStringLiteral("INT");
        if (base == QLatin1String("INT64") || base == QLatin1String("UINT32")) return QStringLiteral("BIGINT");
        if (base == QLatin1String("UINT64") || base == QLatin1String("INT128")) {
            if (base == QLatin1String("UINT64"))
                notes.append(trText(QStringLiteral("ClickHouse UInt64 已映射为 LARGEINT 以避免符号溢出。")));
            return QStringLiteral("LARGEINT");
        }
        if (base == QLatin1String("FLOAT32")) return QStringLiteral("FLOAT");
        if (base == QLatin1String("FLOAT64")) return QStringLiteral("DOUBLE");
        if (base == QLatin1String("STRING") || base == QLatin1String("FIXEDSTRING")) return QStringLiteral("STRING");
        if (base == QLatin1String("DATE") || base == QLatin1String("DATE32")) return QStringLiteral("DATE");
        if (base == QLatin1String("DATETIME") || base == QLatin1String("DATETIME64")) {
            bool ok = false;
            const int p = args.split(QLatin1Char(',')).first().trimmed().toInt(&ok);
            return (base == QLatin1String("DATETIME64") && ok && p > 0)
                       ? QStringLiteral("DATETIME(%1)").arg(std::min(p, 6))
                       : QStringLiteral("DATETIME");
        }
        if (base == QLatin1String("ENUM8") || base == QLatin1String("ENUM16")) {
            notes.append(trText(QStringLiteral("ClickHouse Enum 类型已映射为 STRING。")));
            return QStringLiteral("STRING");
        }
    }

    if (TYPE_IN(base, "BOOL", "BOOLEAN")) return QStringLiteral("BOOLEAN");
    if (base == QLatin1String("BIT")) return (args.isEmpty() || args == QLatin1String("1")) ? QStringLiteral("BOOLEAN") : QStringLiteral("BIGINT");
    if (TYPE_IN(base, "TINYINT", "INT1")) return QStringLiteral("TINYINT");
    if (TYPE_IN(base, "SMALLINT", "INT2", "SMALLSERIAL")) return QStringLiteral("SMALLINT");
    if (TYPE_IN(base, "MEDIUMINT", "INT", "INTEGER", "INT4", "SERIAL", "BINARY_INTEGER", "PLS_INTEGER")) return QStringLiteral("INT");
    if (TYPE_IN(base, "BIGINT", "INT8", "BIGSERIAL", "INT64")) return QStringLiteral("BIGINT");
    if (TYPE_IN(base, "LARGEINT", "INT128", "UINT64")) return QStringLiteral("LARGEINT");
    if (TYPE_IN(base, "FLOAT", "REAL", "FLOAT4", "BINARY_FLOAT")) return QStringLiteral("FLOAT");
    if (TYPE_IN(base, "DOUBLE", "DOUBLE PRECISION", "FLOAT8", "BINARY_DOUBLE")) return QStringLiteral("DOUBLE");
    if (base == QLatin1String("MONEY")) return QStringLiteral("DECIMAL(19, 4)");
    if (base == QLatin1String("SMALLMONEY")) return QStringLiteral("DECIMAL(10, 4)");

    if (TYPE_IN(base, "DECIMAL", "NUMERIC", "DEC", "FIXED", "NUMBER")) {
        if (args.isEmpty()) return QStringLiteral("DECIMAL(18, 4)");
        const QStringList ps = args.split(QLatin1Char(','));
        bool okP = false, okS = false;
        int p = ps.at(0).trimmed().toInt(&okP);
        int s = int(ps.size()) >= 2 ? ps.at(1).trimmed().toInt(&okS) : 0;
        if (!okP || p <= 0) return QStringLiteral("DECIMAL(18, 4)");
        if (base == QLatin1String("NUMBER") && s == 0) {
            if (p <= 2) return QStringLiteral("TINYINT");
            if (p <= 4) return QStringLiteral("SMALLINT");
            if (p <= 9) return QStringLiteral("INT");
            if (p <= 18) return QStringLiteral("BIGINT");
            if (p <= 38) return QStringLiteral("LARGEINT");
        }
        if (p > 38) {
            warnings.append(trText(QStringLiteral("类型 %1 精度超过 Doris DECIMAL 上限 38，已截断为 DECIMAL(38, %2)。"))
                                .arg(rawType).arg(std::min(s, 38)));
            p = 38;
        }
        return QStringLiteral("DECIMAL(%1, %2)").arg(p).arg(std::max(0, std::min(s, p)));
    }

    if (TYPE_IN(base, "CHAR", "NCHAR", "NATIONAL CHAR")) {
        bool ok = false;
        const int len = args.toInt(&ok);
        if (!ok || len <= 0) return QStringLiteral("CHAR(1)");
        return len > 255 ? QStringLiteral("VARCHAR(%1)").arg(std::min(len, 65533)) : QStringLiteral("CHAR(%1)").arg(len);
    }
    if (TYPE_IN(base, "VARCHAR", "NVARCHAR", "VARCHAR2", "NVARCHAR2", "CHARACTER VARYING", "NATIONAL VARCHAR")) {
        if (args.isEmpty() || args.compare(QLatin1String("MAX"), Qt::CaseInsensitive) == 0)
            return QStringLiteral("STRING");
        bool ok = false;
        const int len = args.split(QRegularExpression(QStringLiteral("\\s+"))).first().toInt(&ok);
        return (!ok || len <= 0 || len > 65533) ? QStringLiteral("STRING") : QStringLiteral("VARCHAR(%1)").arg(len);
    }
    if (TYPE_IN(base, "TEXT", "TINYTEXT", "MEDIUMTEXT", "LONGTEXT", "CLOB", "NCLOB", "NTEXT", "LONG", "STRING", "XML", "XMLTYPE", "CITEXT"))
        return QStringLiteral("STRING");
    if (TYPE_IN(base, "UUID", "UNIQUEIDENTIFIER")) return QStringLiteral("VARCHAR(36)");
    if (TYPE_IN(base, "BLOB", "TINYBLOB", "MEDIUMBLOB", "LONGBLOB", "BYTEA", "RAW", "VARBINARY", "BINARY", "IMAGE")) {
        warnings.append(trText(QStringLiteral("二进制类型 %1 已映射为 STRING，导入前建议转为 Base64 或十六进制文本。")).arg(rawType));
        return QStringLiteral("STRING");
    }
    if (base == QLatin1String("DATE")) return QStringLiteral("DATE");
    if (TYPE_IN(base, "DATETIME", "DATETIME2", "SMALLDATETIME") || base.startsWith(QLatin1String("TIMESTAMP"))) {
        bool ok = false;
        const int p = args.toInt(&ok);
        return (ok && p > 0) ? QStringLiteral("DATETIME(%1)").arg(std::min(p, 6)) : QStringLiteral("DATETIME");
    }
    if (base == QLatin1String("TIME")) {
        warnings.append(trText(QStringLiteral("Doris 无独立 TIME 类型，已将 %1 映射为 VARCHAR(16)。")).arg(rawType));
        return QStringLiteral("VARCHAR(16)");
    }
    if (base == QLatin1String("YEAR")) return QStringLiteral("SMALLINT");
    if (TYPE_IN(base, "JSON", "JSONB")) return QStringLiteral("JSON");
    if (base == QLatin1String("VARIANT")) return QStringLiteral("VARIANT");

    warnings.append(trText(QStringLiteral("未能精确识别源类型 %1，已保守映射为 STRING，请按需人工调整。")).arg(rawType));
    return QStringLiteral("STRING");
}

#undef TYPE_IN

QString quoteDorisComment(QString comment) {
    comment.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    comment.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + comment + QLatin1Char('\'');
}

QString sourceKindLabel(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::MySQL: return QStringLiteral("MySQL");
    case DatabaseKind::PostgreSQL: return QStringLiteral("PostgreSQL");
    case DatabaseKind::Oracle: return QStringLiteral("Oracle");
    case DatabaseKind::ClickHouse: return QStringLiteral("ClickHouse");
    case DatabaseKind::SQLServer: return QStringLiteral("SQL Server");
    default: return QStringLiteral("Source DB");
    }
}

void appendS3CommonProperties(const DorisS3TvfSpec &spec, bool redactSecrets, QStringList &props) {
    if (!spec.endpoint.trimmed().isEmpty())
        props.append(propLine(QStringLiteral("s3.endpoint"), spec.endpoint.trimmed(), trText(QStringLiteral("S3 Endpoint"))));
    if (!spec.region.trimmed().isEmpty())
        props.append(propLine(QStringLiteral("s3.region"), spec.region.trimmed(), trText(QStringLiteral("S3 Region"))));
    if (!spec.accessKey.trimmed().isEmpty())
        props.append(propLine(QStringLiteral("s3.access_key"), spec.accessKey.trimmed(), trText(QStringLiteral("S3 Access Key"))));
    if (!spec.secretKey.isEmpty())
        props.append(propLine(QStringLiteral("s3.secret_key"), redactSecrets ? QStringLiteral("***") : spec.secretKey, trText(QStringLiteral("S3 Secret Key"))));
}

void validateS3Common(const DorisS3TvfSpec &spec, QString &fmtOut) {
    ensureSingleLine(spec.uri, trText(QStringLiteral("S3 URI")), true);
    if (!isValidS3Uri(spec.uri))
        throw std::runtime_error(trText(QStringLiteral("S3 URI 必须以 s3://、s3a:// 或 s3n:// 开头且包含路径")).toStdString());
    fmtOut = spec.format.trimmed().toLower();
    if (!isSupportedS3Format(fmtOut))
        throw std::runtime_error(trText(QStringLiteral("不支持的 S3 文件格式：%1")).arg(spec.format).toStdString());
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Kafka Routine Load SQL Builder
// ---------------------------------------------------------------------------

QString buildDorisCreateRoutineLoadSql(const DorisRoutineLoadCreateSpec &spec, bool redactSecrets) {
    const QString qualifiedJob = formatDorisQualifiedName(spec.dbName, spec.jobName, trText(QStringLiteral("Routine Load 作业名")));
    const QString tableIdent = quoteDorisIdentifier(spec.tableName, trText(QStringLiteral("目标表名")));
    ensureSingleLine(spec.kafkaBrokers, trText(QStringLiteral("Kafka Brokers")), true);
    ensureSingleLine(spec.kafkaTopic, trText(QStringLiteral("Kafka Topic")), true);

    const QString fmt = spec.format.trimmed().toLower();
    if (fmt != QLatin1String("json") && fmt != QLatin1String("csv"))
        throw std::runtime_error(trText(QStringLiteral("Routine Load 数据格式仅支持 json 或 csv")).toStdString());
    if (spec.desiredConcurrentNumber < 1)
        throw std::runtime_error(trText(QStringLiteral("desired_concurrent_number 必须大于等于 1")).toStdString());
    if (spec.maxBatchIntervalSec < 1)
        throw std::runtime_error(trText(QStringLiteral("max_batch_interval 必须大于等于 1")).toStdString());
    if (spec.maxBatchRows < 1)
        throw std::runtime_error(trText(QStringLiteral("max_batch_rows 必须大于等于 1")).toStdString());
    if (spec.maxErrorNumber < 0)
        throw std::runtime_error(trText(QStringLiteral("max_error_number 不能为负数")).toStdString());

    ensureMultiLineSafe(spec.columns, trText(QStringLiteral("列映射")));
    ensureMultiLineSafe(spec.whereClause, trText(QStringLiteral("WHERE 过滤条件")));

    QStringList lines;
    lines.append(QStringLiteral("CREATE ROUTINE LOAD %1 ON %2").arg(qualifiedJob, tableIdent));
    if (!spec.columns.trimmed().isEmpty())
        lines.append(QStringLiteral("COLUMNS(%1)").arg(spec.columns.trimmed()));
    if (!spec.whereClause.trimmed().isEmpty())
        lines.append(QStringLiteral("WHERE %1").arg(spec.whereClause.trimmed()));

    QStringList props;
    props.append(propLine(QStringLiteral("desired_concurrent_number"), QString::number(spec.desiredConcurrentNumber), trText(QStringLiteral("并发度"))));
    props.append(propLine(QStringLiteral("max_batch_interval"), QString::number(spec.maxBatchIntervalSec), trText(QStringLiteral("批间隔"))));
    props.append(propLine(QStringLiteral("max_batch_rows"), QString::number(spec.maxBatchRows), trText(QStringLiteral("批行数"))));
    props.append(propLine(QStringLiteral("max_error_number"), QString::number(spec.maxErrorNumber), trText(QStringLiteral("最大容错行数"))));
    props.append(propLine(QStringLiteral("format"), fmt, trText(QStringLiteral("数据格式"))));
    if (fmt == QLatin1String("csv") && !spec.columnSeparator.isEmpty())
        props.append(separatorPropLine(spec.columnSeparator, trText(QStringLiteral("列分隔符"))));
    if (fmt == QLatin1String("json")) {
        if (spec.stripOuterArray)
            props.append(propLine(QStringLiteral("strip_outer_array"), QStringLiteral("true"), QStringLiteral("strip_outer_array")));
        if (!spec.jsonPaths.trimmed().isEmpty())
            props.append(propLine(QStringLiteral("jsonpaths"), spec.jsonPaths.trimmed(), trText(QStringLiteral("JSON Paths"))));
    }
    lines.append(QStringLiteral("PROPERTIES\n(\n%1\n)").arg(props.join(QStringLiteral(",\n"))));

    QStringList kafkaProps;
    kafkaProps.append(propLine(QStringLiteral("kafka_broker_list"), spec.kafkaBrokers.trimmed(), trText(QStringLiteral("Kafka Brokers"))));
    kafkaProps.append(propLine(QStringLiteral("kafka_topic"), spec.kafkaTopic.trimmed(), trText(QStringLiteral("Kafka Topic"))));
    if (!spec.kafkaPartitions.trimmed().isEmpty())
        kafkaProps.append(propLine(QStringLiteral("kafka_partitions"), spec.kafkaPartitions.trimmed(), trText(QStringLiteral("Kafka 分区"))));
    if (!spec.kafkaOffsets.trimmed().isEmpty())
        kafkaProps.append(propLine(QStringLiteral("property.kafka_default_offsets"), spec.kafkaOffsets.trimmed(), trText(QStringLiteral("Kafka 初始位点"))));
    if (!spec.securityProtocol.trimmed().isEmpty())
        kafkaProps.append(propLine(QStringLiteral("property.security.protocol"), spec.securityProtocol.trimmed(), trText(QStringLiteral("安全协议"))));
    if (!spec.saslUsername.trimmed().isEmpty())
        kafkaProps.append(propLine(QStringLiteral("property.sasl.username"), spec.saslUsername.trimmed(), trText(QStringLiteral("SASL 用户名"))));
    if (!spec.saslPassword.isEmpty())
        kafkaProps.append(propLine(QStringLiteral("property.sasl.password"), redactSecrets ? QStringLiteral("***") : spec.saslPassword, trText(QStringLiteral("SASL 密码"))));

    lines.append(QStringLiteral("FROM KAFKA\n(\n%1\n);").arg(kafkaProps.join(QStringLiteral(",\n"))));
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 2. S3 TVF Import / Outfile Export SQL Builders
// ---------------------------------------------------------------------------

QString buildDorisS3TvfInsertSql(const DorisS3TvfSpec &spec, bool redactSecrets) {
    QString fmt;
    validateS3Common(spec, fmt);
    const QString targetTable = formatDorisQualifiedName(spec.targetDb, spec.targetTable, trText(QStringLiteral("目标表名")));
    ensureMultiLineSafe(spec.columns, trText(QStringLiteral("列列表")));

    QStringList props;
    props.append(propLine(QStringLiteral("uri"), spec.uri.trimmed(), trText(QStringLiteral("S3 URI"))));
    props.append(propLine(QStringLiteral("format"), fmt, trText(QStringLiteral("文件格式"))));
    if (isCsvFamilyFormat(fmt) && !spec.columnSeparator.isEmpty())
        props.append(separatorPropLine(spec.columnSeparator, trText(QStringLiteral("列分隔符"))));
    appendS3CommonProperties(spec, redactSecrets, props);

    const QString cols = spec.columns.trimmed();
    const QString header = cols.isEmpty()
                               ? QStringLiteral("INSERT INTO %1\nSELECT *").arg(targetTable)
                               : QStringLiteral("INSERT INTO %1 (%2)\nSELECT %2").arg(targetTable, cols);
    return QStringLiteral("%1\nFROM S3(\n%2\n);").arg(header, props.join(QStringLiteral(",\n")));
}

QString buildDorisS3OutfileSql(const DorisS3TvfSpec &spec, bool redactSecrets) {
    QString fmt;
    validateS3Common(spec, fmt);
    if (spec.maxFileSizeMb < 0)
        throw std::runtime_error(trText(QStringLiteral("单文件大小上限不能为负数")).toStdString());

    QString selectSql = spec.sourceSelectSql.trimmed();
    if (!selectSql.isEmpty()) {
        ensureMultiLineSafe(selectSql, trText(QStringLiteral("导出查询 SQL")));
        while (selectSql.endsWith(QLatin1Char(';'))) selectSql.chop(1);
        selectSql = selectSql.trimmed();
        const QString upper = selectSql.toUpper();
        if (!upper.startsWith(QLatin1String("SELECT ")) && !upper.startsWith(QLatin1String("SELECT\n")) &&
            !upper.startsWith(QLatin1String("SELECT\t")) && !upper.startsWith(QLatin1String("WITH ")) &&
            !upper.startsWith(QLatin1String("WITH\n"))) {
            throw std::runtime_error(trText(QStringLiteral("导出查询 SQL 必须以 SELECT 或 WITH 开头")).toStdString());
        }
    } else if (!spec.targetTable.trimmed().isEmpty()) {
        const QString targetTable = formatDorisQualifiedName(spec.targetDb, spec.targetTable, trText(QStringLiteral("目标表名")));
        ensureMultiLineSafe(spec.columns, trText(QStringLiteral("列列表")));
        selectSql = QStringLiteral("SELECT %1 FROM %2").arg(spec.columns.trimmed().isEmpty() ? QStringLiteral("*") : spec.columns.trimmed(), targetTable);
    } else {
        throw std::runtime_error(trText(QStringLiteral("请填写导出查询 SQL 或源表名")).toStdString());
    }

    QStringList props;
    appendS3CommonProperties(spec, redactSecrets, props);
    if (isCsvFamilyFormat(fmt) && !spec.columnSeparator.isEmpty())
        props.append(separatorPropLine(spec.columnSeparator, trText(QStringLiteral("列分隔符"))));
    if (spec.deleteExistingFiles)
        props.append(propLine(QStringLiteral("delete_existing_files"), QStringLiteral("true"), QStringLiteral("delete_existing_files")));
    if (spec.maxFileSizeMb > 0)
        props.append(propLine(QStringLiteral("max_file_size"), QStringLiteral("%1MB").arg(spec.maxFileSizeMb), trText(QStringLiteral("单文件大小上限"))));

    const QString uriLit = quoteDouble(spec.uri.trimmed(), trText(QStringLiteral("S3 URI")));
    if (props.isEmpty())
        return QStringLiteral("%1\nINTO OUTFILE %2\nFORMAT AS %3;").arg(selectSql, uriLit, fmt);
    return QStringLiteral("%1\nINTO OUTFILE %2\nFORMAT AS %3\nPROPERTIES(\n%4\n);").arg(selectSql, uriLit, fmt, props.join(QStringLiteral(",\n")));
}

// ---------------------------------------------------------------------------
// 3. Cross-DB -> Doris Migration Planner
// ---------------------------------------------------------------------------

DorisMigrationPlanResult buildDorisMigrationPlan(const DorisMigrationPlanInput &input) {
    DorisMigrationPlanResult result;
    const QString ddl = input.sourceDdl.trimmed();
    if (ddl.isEmpty()) {
        result.warnings.append(trText(QStringLiteral("源表 DDL 不能为空。")));
        return result;
    }

    const QString model = input.keyModel.trimmed().isEmpty() ? QStringLiteral("DUPLICATE") : input.keyModel.trimmed().toUpper();
    if (model != QLatin1String("DUPLICATE") && model != QLatin1String("UNIQUE") && model != QLatin1String("AGGREGATE")) {
        result.warnings.append(trText(QStringLiteral("不支持的数据模型：%1（仅支持 DUPLICATE、UNIQUE、AGGREGATE）。")).arg(input.keyModel));
        return result;
    }

    ParsedTableDdl parsed = parseSourceCreateTable(ddl, input.sourceKind);
    if (!parsed.foundCreateTable || parsed.columns.isEmpty()) {
        result.warnings.append(trText(QStringLiteral("未能从源 DDL 中解析出有效的 CREATE TABLE 列定义。")));
        return result;
    }

    const QString targetTableRaw = input.targetTable.trimmed().isEmpty() ? parsed.tableName : input.targetTable.trimmed();
    if (targetTableRaw.isEmpty()) {
        result.warnings.append(trText(QStringLiteral("未能确定目标表名，请手动填写。")));
        return result;
    }

    QString qualifiedTarget;
    try {
        qualifiedTarget = formatDorisQualifiedName(input.targetDb, targetTableRaw, trText(QStringLiteral("目标表名")));
    } catch (const std::exception &ex) {
        result.warnings.append(QString::fromUtf8(ex.what()));
        return result;
    }

    for (int i = 0; i < int(parsed.columns.size()); ++i)
        parsed.columns[i].dorisType = mapTypeToDoris(parsed.columns.at(i).rawType, input.sourceKind, parsed.columns[i].nullable, result.notes, result.warnings);

    QStringList requestedKeys;
    for (int i = 0; i < int(input.keyColumns.size()); ++i) {
        if (!input.keyColumns.at(i).trimmed().isEmpty())
            requestedKeys.append(input.keyColumns.at(i).trimmed());
    }
    if (requestedKeys.isEmpty())
        requestedKeys = parsed.primaryKeyColumns;

    QVector<int> keyIndices;
    QSet<int> keyIndexSet;
    for (int k = 0; k < int(requestedKeys.size()); ++k) {
        int found = -1;
        for (int i = 0; i < int(parsed.columns.size()); ++i) {
            if (parsed.columns.at(i).name.compare(requestedKeys.at(k), Qt::CaseInsensitive) == 0) { found = i; break; }
        }
        if (found < 0) {
            result.warnings.append(trText(QStringLiteral("指定的 Key 列 %1 在源表中未找到，已忽略。")).arg(requestedKeys.at(k)));
            continue;
        }
        if (!keyIndexSet.contains(found)) { keyIndexSet.insert(found); keyIndices.append(found); }
    }
    if (keyIndices.isEmpty()) {
        keyIndices.append(0);
        keyIndexSet.insert(0);
        result.notes.append(trText(QStringLiteral("未指定 Key 列或源表无主键，已默认使用首列 %1 作为 %2 KEY。"))
                                .arg(parsed.columns.at(0).name, model));
    }

    QVector<ParsedColumn> orderedCols;
    bool reordered = false;
    for (int k = 0; k < int(keyIndices.size()); ++k) {
        if (keyIndices.at(k) != k) reordered = true;
        orderedCols.append(parsed.columns.at(keyIndices.at(k)));
    }
    for (int i = 0; i < int(parsed.columns.size()); ++i) {
        if (!keyIndexSet.contains(i)) orderedCols.append(parsed.columns.at(i));
    }
    if (reordered)
        result.notes.append(trText(QStringLiteral("已按 Doris 规范将 Key 列前置排序。")));

    QStringList uniqueNotes;
    for (int i = 0; i < int(result.notes.size()); ++i) {
        if (!uniqueNotes.contains(result.notes.at(i))) uniqueNotes.append(result.notes.at(i));
    }
    result.notes = uniqueNotes;

    QString bucketColName = input.bucketColumn.trimmed();
    if (!bucketColName.isEmpty()) {
        int found = -1;
        for (int i = 0; i < int(orderedCols.size()); ++i) {
            if (orderedCols.at(i).name.compare(bucketColName, Qt::CaseInsensitive) == 0) { found = i; break; }
        }
        if (found < 0) {
            result.warnings.append(trText(QStringLiteral("指定的分桶列 %1 未找到，已回退为首个 Key 列 %2。"))
                                       .arg(bucketColName, orderedCols.at(0).name));
            bucketColName = orderedCols.at(0).name;
        } else {
            bucketColName = orderedCols.at(found).name;
        }
    } else {
        bucketColName = orderedCols.at(0).name;
    }

    int buckets = input.buckets;
    if (buckets < 1) {
        result.warnings.append(trText(QStringLiteral("分桶数必须大于等于 1，已调整为 8。")));
        buckets = 8;
    }
    int replicationNum = input.replicationNum;
    if (replicationNum < 1) {
        result.warnings.append(trText(QStringLiteral("副本数必须大于等于 1，已调整为 1。")));
        replicationNum = 1;
    }

    QStringList colLines, keyQuoted, allColNames;
    for (int i = 0; i < int(orderedCols.size()); ++i) {
        const ParsedColumn &col = orderedCols.at(i);
        const bool isKey = i < int(keyIndices.size());
        const QString colIdent = quoteDorisIdentifier(col.name, trText(QStringLiteral("列名")));
        allColNames.append(col.name);
        if (isKey) keyQuoted.append(colIdent);
        QString line = QStringLiteral("    %1 %2").arg(colIdent, col.dorisType);
        if (model == QLatin1String("AGGREGATE") && !isKey) line += QStringLiteral(" REPLACE");
        line += (col.nullable && !isKey) ? QStringLiteral(" NULL") : QStringLiteral(" NOT NULL");
        if (!col.comment.isEmpty()) line += QStringLiteral(" COMMENT %1").arg(quoteDorisComment(col.comment));
        colLines.append(line);
    }

    if (model == QLatin1String("AGGREGATE") && int(orderedCols.size()) > int(keyIndices.size()))
        result.notes.append(trText(QStringLiteral("AGGREGATE 模型非 Key 列已默认使用 REPLACE 聚合方式，请按业务改为 SUM/MAX/MIN。")));
    result.notes.append(trText(QStringLiteral("已从 %1 DDL 解析 %2 列并生成 %3 模型 Doris 表结构。"))
                            .arg(sourceKindLabel(input.sourceKind)).arg(int(orderedCols.size())).arg(model));

    result.dorisDdl = QStringLiteral(
                          "CREATE TABLE %1 (\n%2\n) ENGINE=OLAP\n%3 KEY(%4)\nDISTRIBUTED BY HASH(%5) BUCKETS %6\nPROPERTIES (\n    \"replication_num\" = \"%7\"\n);")
                          .arg(qualifiedTarget, colLines.join(QStringLiteral(",\n")), model,
                               keyQuoted.join(QStringLiteral(", ")),
                               quoteDorisIdentifier(bucketColName, trText(QStringLiteral("分桶列"))))
                          .arg(buckets)
                          .arg(replicationNum);

    DorisStreamLoadRequest slReq;
    slReq.host = input.feHost.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : input.feHost.trimmed();
    slReq.httpPort = (input.feHttpPort >= 1 && input.feHttpPort <= 65535) ? input.feHttpPort : 8030;
    slReq.database = input.targetDb.trimmed().isEmpty() ? QStringLiteral("default") : input.targetDb.trimmed();
    slReq.table = targetTableRaw;
    slReq.filePath = input.sampleFilePath.trimmed();
    slReq.columnsMapping = allColNames.join(QStringLiteral(", "));
    const QString lowerSample = slReq.filePath.toLower();
    if (lowerSample.endsWith(QLatin1String(".jsonl")) || lowerSample.endsWith(QLatin1String(".ndjson")))
        slReq.format = DorisStreamLoadFormat::JsonLines;
    else if (lowerSample.endsWith(QLatin1String(".json")))
        slReq.format = DorisStreamLoadFormat::Json;
    else
        slReq.format = DorisStreamLoadFormat::Csv;
    result.streamLoadCurl = buildDorisStreamLoadCurlPreview(slReq, input.user);
    result.valid = true;
    return result;
}

} // namespace quesail
