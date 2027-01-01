// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "migration_dialect_caps.hpp"
#include "migration_procedural_control.hpp"
#include "migration_procedural_lower.hpp"

#include "quesail/data_transfer.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quesail/package_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql.hpp"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <vector>

namespace quesail {
namespace migration_caps {
namespace {

using K = DatabaseKind;

bool isPostgresFamily(DatabaseKind kind) {
    return usesPostgresCompatibleSql(kind) || usesPostgresCatalogDdl(kind) || isDistributedPostgres(kind) ||
           kind == K::GaussDb || kind == K::OpenGauss || kind == K::MogDb ||
           kind == K::Vastbase || kind == K::GBase8c || kind == K::Kingbase || kind == K::UxDb;
}

bool isSqliteFamily(DatabaseKind kind) {
    return kind == K::SQLite || usesRemoteSqliteDialect(kind);
}

bool usesOracleStyleDdl(DatabaseKind kind) {
    return usesOracleSql(kind) || kind == K::Dameng || kind == K::YashanDb || kind == K::Db2;
}

bool usesPostgresStyleDdl(DatabaseKind kind) {
    return isPostgresFamily(kind) || kind == K::DuckDb;
}

void addUniqueNote(QStringList &notes, const QString &note) {
    const QString t = note.trimmed();
    if (!t.isEmpty() && !notes.contains(t))
        notes.append(t);
}

void escalateStatus(DdlConversionStatus &status, DdlConversionStatus next) {
    if (static_cast<int>(next) > static_cast<int>(status))
        status = next;
}

struct TokView {
    QByteArray bytes;
    std::vector<sql::Token> sig;

    TokView(const QString &sql, DatabaseKind kind) : bytes(sql.toUtf8()) {
        const auto lexed = sql::lex({bytes.constData(), static_cast<size_t>(bytes.size())}, scriptDialect(kind));
        sig.reserve(lexed.tokens.size());
        for (const auto &tok : lexed.tokens) {
            if (tok.kind != sql::TokenKind::Comment)
                sig.push_back(tok);
        }
    }

    size_t size() const { return sig.size(); }
    bool empty() const { return sig.empty(); }

    QString raw(size_t i) const {
        if (i >= sig.size())
            return {};
        const auto &t = sig[i];
        return QString::fromUtf8(bytes.constData() + t.begin, static_cast<int>(t.end - t.begin));
    }

    QString upper(size_t i) const { return raw(i).toUpper(); }

    bool isWord(size_t i, const char *kw) const {
        return i < sig.size() && sig[i].kind == sql::TokenKind::Word &&
               upper(i) == QLatin1String(kw);
    }

    bool isSymbol(size_t i, const char *sym) const {
        return i < sig.size() && sig[i].kind == sql::TokenKind::Symbol &&
               raw(i) == QLatin1String(sym);
    }

    bool isIdentLike(size_t i) const {
        return i < sig.size() &&
               (sig[i].kind == sql::TokenKind::Word || sig[i].kind == sql::TokenKind::Identifier);
    }

    QString identText(size_t i) const {
        QString t = raw(i).trimmed();
        if (t.size() >= 2) {
            if (t.startsWith(QLatin1Char('[')) && t.endsWith(QLatin1Char(']'))) {
                t = t.mid(1, t.size() - 2);
                t.replace(QStringLiteral("]]"), QStringLiteral("]"));
                return t;
            }
            if (t.startsWith(QLatin1Char('"')) && t.endsWith(QLatin1Char('"'))) {
                t = t.mid(1, t.size() - 2);
                t.replace(QStringLiteral("\"\""), QStringLiteral("\""));
                return t;
            }
            if (t.startsWith(QLatin1Char('`')) && t.endsWith(QLatin1Char('`'))) {
                t = t.mid(1, t.size() - 2);
                t.replace(QStringLiteral("``"), QStringLiteral("`"));
                return t;
            }
        }
        return t;
    }

    QString unquoteString(size_t i) const {
        if (i >= sig.size() || sig[i].kind != sql::TokenKind::String)
            return {};
        QString s = raw(i);
        if (s.size() >= 2 && s.startsWith(QLatin1Char('\'')) && s.endsWith(QLatin1Char('\''))) {
            s = s.mid(1, s.size() - 2);
            s.replace(QStringLiteral("''"), QStringLiteral("'"));
        }
        return s;
    }

    size_t skipParen(size_t openIdx) const {
        if (openIdx >= sig.size() || !isSymbol(openIdx, "("))
            return sig.size();
        int depth = 1;
        for (size_t i = openIdx + 1; i < sig.size(); ++i) {
            if (isSymbol(i, "("))
                ++depth;
            else if (isSymbol(i, ")")) {
                --depth;
                if (depth == 0)
                    return i;
            }
        }
        return sig.size();
    }

    QString sliceBytes(size_t beginByte, size_t endByte) const {
        if (beginByte >= static_cast<size_t>(bytes.size()) || endByte <= beginByte)
            return {};
        const size_t clampedEnd = std::min(endByte, static_cast<size_t>(bytes.size()));
        return QString::fromUtf8(bytes.constData() + beginByte, static_cast<int>(clampedEnd - beginByte));
    }
};

struct ByteEdit {
    size_t begin = 0;
    size_t end = 0;
    QString replacement;
};

QString applyEdits(const QByteArray &bytes, std::vector<ByteEdit> edits) {
    if (edits.empty())
        return QString::fromUtf8(bytes);
    std::sort(edits.begin(), edits.end(), [](const ByteEdit &a, const ByteEdit &b) {
        return a.begin < b.begin;
    });
    QByteArray out;
    out.reserve(bytes.size() + 64);
    size_t cursor = 0;
    for (const auto &e : edits) {
        if (e.begin < cursor || e.end > static_cast<size_t>(bytes.size()))
            continue;
        out.append(bytes.constData() + cursor, static_cast<int>(e.begin - cursor));
        out.append(e.replacement.toUtf8());
        cursor = e.end;
    }
    out.append(bytes.constData() + cursor, bytes.size() - static_cast<int>(cursor));
    return QString::fromUtf8(out);
}

QString formatQualified(const QString &schema, const QString &name, DatabaseKind kind) {
    const QString qName = quoteIdentifier(name.trimmed(), kind);
    if (schema.trimmed().isEmpty())
        return qName;
    return quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') + qName;
}

bool hasBalancedOuterParens(const QString &s) {
    const QString t = s.trimmed();
    if (t.size() < 2 || !t.startsWith(QLatin1Char('(')) || !t.endsWith(QLatin1Char(')')))
        return false;
    bool inStr = false;
    int depth = 0;
    for (int i = 0; i < t.size(); ++i) {
        const QChar ch = t[i];
        if (inStr) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < t.size() && t[i + 1] == QLatin1Char('\''))
                    ++i;
                else
                    inStr = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\''))
            inStr = true;
        else if (ch == QLatin1Char('('))
            ++depth;
        else if (ch == QLatin1Char(')')) {
            --depth;
            if (depth == 0)
                return i == t.size() - 1;
            if (depth < 0)
                return false;
        }
    }
    return false;
}

QString baseTypeName(const QString &typeSql) {
    QString t = typeSql.trimmed();
    const int paren = t.indexOf(QLatin1Char('('));
    if (paren >= 0)
        t = t.left(paren).trimmed();
    const int sp = t.indexOf(QLatin1Char(' '));
    if (sp >= 0)
        t = t.left(sp).trimmed();
    return t.toUpper();
}

bool isBinaryColumnType(const QString &base) {
    return base == QLatin1String("BYTEA") || base == QLatin1String("BLOB") ||
           base == QLatin1String("LONGBLOB") || base == QLatin1String("MEDIUMBLOB") ||
           base == QLatin1String("TINYBLOB") || base == QLatin1String("BINARY") ||
           base == QLatin1String("VARBINARY") || base == QLatin1String("RAW") ||
           base == QLatin1String("IMAGE");
}

bool isBooleanColumnType(const QString &base) {
    return base == QLatin1String("BOOLEAN") || base == QLatin1String("BOOL");
}

bool isNumericBooleanStandInType(const QString &base) {
    return base == QLatin1String("BIT") || base == QLatin1String("TINYINT") ||
           base == QLatin1String("SMALLINT") || base == QLatin1String("MEDIUMINT") ||
           base == QLatin1String("INT") || base == QLatin1String("INTEGER") ||
           base == QLatin1String("INT2") || base == QLatin1String("INT4") ||
           base == QLatin1String("BIGINT") || base == QLatin1String("INT8") ||
           base == QLatin1String("NUMBER") || base == QLatin1String("NUMERIC") ||
           base == QLatin1String("DECIMAL") || base == QLatin1String("BYTEINT");
}

QString formatDefaultStringLiteral(QString value, DatabaseKind targetKind) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (targetKind == K::SQLServer) {
        for (int i = 0; i < int(value.size()); ++i) {
            if (value[i].unicode() >= 0x80)
                return QStringLiteral("N'%1'").arg(value);
        }
    }
    return QStringLiteral("'%1'").arg(value);
}

bool tryDecodeMySqlHexDefault(const QString &raw, const QString &targetBase,
                              DatabaseKind targetKind, QString &outSql) {
    static const QRegularExpression hexRx(QStringLiteral("^0[xX]([0-9a-fA-F]+)$"));
    const auto m = hexRx.match(raw.trimmed());
    if (!m.hasMatch())
        return false;
    const QString hex = m.captured(1);
    if (hex.size() < 2 || (hex.size() % 2) != 0)
        return false;
    const QByteArray bytes = QByteArray::fromHex(hex.toLatin1());
    if (isBinaryColumnType(targetBase)) {
        if (isPostgresFamily(targetKind))
            outSql = QStringLiteral("'\\x%1'::bytea").arg(hex.toLower());
        else if (usesOracleStyleDdl(targetKind))
            outSql = QStringLiteral("HEXTORAW('%1')").arg(hex.toUpper());
        else if (targetKind == K::SQLServer)
            outSql = QStringLiteral("0x%1").arg(hex.toUpper());
        else
            outSql = QStringLiteral("X'%1'").arg(hex.toUpper());
        return true;
    }
    if (isBooleanColumnType(targetBase)) {
        if (bytes.size() == 1 && (bytes.at(0) == 0 || bytes.at(0) == 1)) {
            outSql = (bytes.at(0) == 0) ? QStringLiteral("FALSE") : QStringLiteral("TRUE");
            return true;
        }
        if (!bytes.contains('\0')) {
            const QString s = QString::fromUtf8(bytes);
            if (s.toUtf8() == bytes) {
                const QString norm = s.trimmed().toLower();
                if (norm == QLatin1String("0") || norm == QLatin1String("false")) {
                    outSql = QStringLiteral("FALSE");
                    return true;
                }
                if (norm == QLatin1String("1") || norm == QLatin1String("true")) {
                    outSql = QStringLiteral("TRUE");
                    return true;
                }
            }
        }
        return false;
    }
    if (!bytes.contains('\0')) {
        const QString decoded = QString::fromUtf8(bytes);
        if (decoded.toUtf8() == bytes) {
            outSql = formatDefaultStringLiteral(decoded, targetKind);
            return true;
        }
    }
    return false;
}

bool isTimestampLikeArg(const TokView &tv, size_t start, size_t end) {
    while (start + 1 < end && tv.isSymbol(start, "(") && tv.skipParen(start) == end - 1) {
        ++start;
        --end;
    }
    if (start >= end)
        return false;
    const QString w = tv.upper(start);
    const bool knownHead = (w == QLatin1String("SYSTIMESTAMP") ||
                            w == QLatin1String("CURRENT_TIMESTAMP") ||
                            w == QLatin1String("SYSDATE") ||
                            w == QLatin1String("NOW") ||
                            w == QLatin1String("LOCALTIMESTAMP"));
    if (!knownHead || tv.sig[start].kind != sql::TokenKind::Word)
        return false;
    if (start + 1 == end)
        return true;
    if (start + 3 == end && tv.isSymbol(start + 1, "(") && tv.isSymbol(start + 2, ")"))
        return true;
    if (start + 4 == end && tv.isSymbol(start + 1, "(") &&
        tv.sig[start + 2].kind == sql::TokenKind::Number && tv.isSymbol(start + 3, ")"))
        return true;
    return false;
}

bool startsWithBeginOrDeclare(const QString &sql, DatabaseKind kind) {
    const TokView tv(sql, kind);
    return !tv.empty() && (tv.isWord(0, "BEGIN") || tv.isWord(0, "DECLARE"));
}

bool hasExecutableTokens(const QString &sql, DatabaseKind kind) {
    const TokView tv(sql, kind);
    return !tv.empty();
}

QString terminateDmsqlBlock(QString body) {
    const TokView tv(body, K::Dameng);
    if (!tv.empty()) {
        size_t endIdx = tv.size();
        if (tv.isSymbol(tv.size() - 1, ";") && tv.size() >= 2 && tv.isWord(tv.size() - 2, "END"))
            endIdx = tv.size() - 2;
        else if (tv.isWord(tv.size() - 1, "END"))
            endIdx = tv.size() - 1;
        if (endIdx < tv.size()) {
            QString beforeEnd = tv.sliceBytes(0, tv.sig[endIdx].begin).trimmed();
            if (endIdx > 0 && tv.isWord(endIdx - 1, "BEGIN"))
                beforeEnd += QStringLiteral("\n  NULL;");
            else if (!beforeEnd.endsWith(QLatin1Char(';')))
                beforeEnd += QLatin1Char(';');
            return beforeEnd + QStringLiteral("\nEND;");
        }
    }
    return body.endsWith(QLatin1Char(';')) ? body : (body + QLatin1Char(';'));
}

QString rewriteColonNewOldToBare(const QString &sql, DatabaseKind kind) {
    const TokView tv(sql, kind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 1 < tv.size(); ++i) {
        if (tv.isSymbol(i, ":") && (tv.isWord(i + 1, "NEW") || tv.isWord(i + 1, "OLD"))) {
            edits.push_back({tv.sig[i].begin, tv.sig[i + 1].end, tv.upper(i + 1)});
            ++i;
        }
    }
    return applyEdits(tv.bytes, std::move(edits));
}

QString convertPlSqlDeclLineToSqlPsm(const QString &rawDecl, DatabaseKind sourceKind, DatabaseKind targetKind) {
    const QString t = rawDecl.trimmed();
    if (t.isEmpty())
        return {};
    const TokView tv(t, sourceKind);
    if (tv.empty())
        return t;
    if (tv.isWord(0, "DECLARE") || tv.isWord(0, "PRAGMA") || tv.isWord(0, "CURSOR") ||
        tv.isWord(0, "TYPE") || tv.isWord(0, "SUBTYPE")) {
        return t;
    }
    if (tv.size() < 2 || !tv.isIdentLike(0))
        return t;
    if (t.contains(QLatin1String("%TYPE"), Qt::CaseInsensitive) ||
        t.contains(QLatin1String("%ROWTYPE"), Qt::CaseInsensitive)) {
        return t;
    }
    const QString varName = tv.raw(0);
    size_t k = 1;
    if (tv.isWord(k, "CONSTANT"))
        ++k;
    if (k >= tv.size() || !tv.isIdentLike(k))
        return t;
    if (tv.isWord(k, "EXCEPTION"))
        return t;
    const size_t typeStart = k++;
    if (k < tv.size() && tv.isSymbol(k, "(")) {
        const size_t closeIdx = tv.skipParen(k);
        if (closeIdx < tv.size())
            k = closeIdx + 1;
    }
    const QString srcType = tv.sliceBytes(tv.sig[typeStart].begin, tv.sig[k - 1].end).trimmed();
    const QString mappedType = mapColumnTypeBetweenDialects(srcType, sourceKind, targetKind);
    QString defClause;
    if (k + 1 < tv.size() && (tv.isWord(k, "DEFAULT") || tv.isSymbol(k, ":=") ||
                              (tv.isSymbol(k, ":") && tv.isSymbol(k + 1, "=")))) {
        const size_t exprTok = (tv.isSymbol(k, ":") && k + 1 < tv.size() && tv.isSymbol(k + 1, "="))
                                   ? (k + 2)
                                   : (k + 1);
        if (exprTok < tv.size()) {
            size_t exprEnd = tv.size();
            if (exprEnd > exprTok && tv.isSymbol(exprEnd - 1, ";"))
                --exprEnd;
            if (exprEnd > exprTok) {
                const QString expr = tv.sliceBytes(tv.sig[exprTok].begin, tv.sig[exprEnd - 1].end).trimmed();
                if (!expr.isEmpty())
                    defClause = QStringLiteral(" DEFAULT ") + expr;
            }
        }
    }
    return QStringLiteral("DECLARE %1 %2%3;").arg(varName, mappedType, defClause);
}

QString hoistDeclarationsInsideBegin(const QString &body, DatabaseKind sourceKind, DatabaseKind targetKind) {
    const QString trimmed = body.trimmed();
    const TokView tv(trimmed, sourceKind);
    if (tv.empty())
        return trimmed;

    size_t declStartIdx = 0;
    bool hasLeadingDeclare = false;
    if (tv.isWord(0, "DECLARE")) {
        hasLeadingDeclare = true;
        declStartIdx = 1;
    }

    // Find the first top-level BEGIN keyword (not preceded by HANDLER ... etc.)
    size_t beginIdx = tv.size();
    for (size_t i = declStartIdx; i < tv.size(); ++i) {
        if (tv.isWord(i, "BEGIN")) {
            beginIdx = i;
            break;
        }
    }

    if (beginIdx == 0) {
        // Already starts with BEGIN; check if double-wrapped declarations appear right after BEGIN.
        return trimmed;
    }
    if (beginIdx >= tv.size())
        return trimmed;

    // Only treat the prefix before BEGIN as declarations when it either had DECLARE
    // or looks like a PL/SQL declaration section (does not start with executable DML/control words).
    if (!hasLeadingDeclare) {
        static const QSet<QString> execStarters = {
            QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"),
            QStringLiteral("DELETE"), QStringLiteral("IF"), QStringLiteral("LOOP"),
            QStringLiteral("WHILE"), QStringLiteral("FOR"), QStringLiteral("CASE"),
            QStringLiteral("SET"), QStringLiteral("RETURN"), QStringLiteral("CALL"),
            QStringLiteral("RAISE"), QStringLiteral("OPEN"), QStringLiteral("FETCH"),
            QStringLiteral("CLOSE"), QStringLiteral("WITH"), QStringLiteral("MERGE")
        };
        if (tv.sig[0].kind == sql::TokenKind::Word && execStarters.contains(tv.upper(0)))
            return trimmed;
    }

    const QString declSection = tv.sliceBytes(tv.sig[declStartIdx].begin, tv.sig[beginIdx].begin).trimmed();
    const QString restFromBegin = tv.sliceBytes(tv.sig[beginIdx].begin, static_cast<size_t>(tv.bytes.size())).trimmed();
    if (declSection.isEmpty())
        return restFromBegin;

    QStringList hoistedLines;
    QString current;
    bool inStr = false;
    int depth = 0;
    for (int i = 0; i < declSection.size(); ++i) {
        const QChar ch = declSection[i];
        if (inStr) {
            current.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < declSection.size() && declSection[i + 1] == QLatin1Char('\''))
                    current.append(declSection[++i]);
                else
                    inStr = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
            current.append(ch);
        } else if (ch == QLatin1Char('(')) {
            ++depth;
            current.append(ch);
        } else if (ch == QLatin1Char(')')) {
            if (depth > 0)
                --depth;
            current.append(ch);
        } else if (ch == QLatin1Char(';') && depth == 0) {
            QString converted = convertPlSqlDeclLineToSqlPsm(current, sourceKind, targetKind);
            if (!converted.isEmpty()) {
                if (!converted.endsWith(QLatin1Char(';')))
                    converted += QLatin1Char(';');
                hoistedLines.append(QStringLiteral("  ") + converted);
            }
            current.clear();
        } else {
            current.append(ch);
        }
    }
    const QString tail = convertPlSqlDeclLineToSqlPsm(current, sourceKind, targetKind);
    if (!tail.isEmpty())
        hoistedLines.append(QStringLiteral("  ") + tail);

    if (hoistedLines.isEmpty())
        return restFromBegin;

    // Insert hoisted DECLARE statements right after the opening BEGIN keyword.
    const TokView restTv(restFromBegin, targetKind);
    if (restTv.empty() || !restTv.isWord(0, "BEGIN"))
        return restFromBegin;
    const QString afterBegin = restTv.sliceBytes(restTv.sig[0].end, static_cast<size_t>(restTv.bytes.size()));
    return QStringLiteral("BEGIN\n%1\n%2").arg(hoistedLines.join(QLatin1Char('\n')), afterBegin.trimmed());
}

QStringList detectUntranslatedPlSqlConstructs(const QString &sql, DatabaseKind targetKind, MigrationObjectKind kind) {
    QStringList found;
    if (!capabilitiesFor(targetKind).usesSqlPsmProceduralFamily)
        return found;

    const bool forbidTxControl = (kind == MigrationObjectKind::Trigger || kind == MigrationObjectKind::Function);

    const TokView tv(sql, K::Oracle);
    auto add = [&](const QString &label) {
        if (!found.contains(label))
            found.append(label);
    };
    for (size_t i = 0; i < tv.size(); ++i) {
        if (tv.isSymbol(i, ":=") || (tv.isSymbol(i, ":") && tv.isSymbol(i + 1, "=")))
            add(QStringLiteral(":="));
        else if (tv.isSymbol(i, "||") || (tv.isSymbol(i, "|") && tv.isSymbol(i + 1, "|")))
            add(QStringLiteral("||"));
        else if (tv.isSymbol(i, "%") && (tv.isWord(i + 1, "TYPE") || tv.isWord(i + 1, "ROWTYPE")))
            add(QStringLiteral("%") + tv.upper(i + 1));
        else if (tv.isWord(i, "RAISE_APPLICATION_ERROR"))
            add(QStringLiteral("RAISE_APPLICATION_ERROR"));
        else if (tv.isWord(i, "PRAGMA"))
            add(QStringLiteral("PRAGMA"));
        else if (tv.isWord(i, "EXCEPTION"))
            add(QStringLiteral("EXCEPTION"));
        else if (tv.isWord(i, "BULK") && tv.isWord(i + 1, "COLLECT"))
            add(QStringLiteral("BULK COLLECT"));
        else if (tv.isWord(i, "FORALL"))
            add(QStringLiteral("FORALL"));
        else if (tv.isWord(i, "PIPE") && tv.isWord(i + 1, "ROW"))
            add(QStringLiteral("PIPE ROW"));
        else if (tv.isWord(i, "SELECT") && tv.isWord(i + 1, "TOP"))
            add(QStringLiteral("SELECT TOP"));
        else if (tv.isWord(i, "SYS_CONTEXT"))
            add(QStringLiteral("SYS_CONTEXT"));
        else if (tv.isWord(i, "INSERTING") || tv.isWord(i, "UPDATING") || tv.isWord(i, "DELETING"))
            add(tv.upper(i));
        else if (tv.isWord(i, "NEXTVAL") || tv.isWord(i, "CURRVAL"))
            add(tv.upper(i));
        else if (tv.isWord(i, "VARCHAR2") || tv.isWord(i, "NVARCHAR2") ||
                 tv.isWord(i, "CLOB") || tv.isWord(i, "NCLOB") || tv.isWord(i, "NUMBER"))
            add(tv.upper(i));
        else if (tv.isWord(i, "EXECUTE") && tv.isWord(i + 1, "IMMEDIATE"))
            add(QStringLiteral("EXECUTE IMMEDIATE"));
        else if (forbidTxControl && (tv.isWord(i, "COMMIT") || tv.isWord(i, "ROLLBACK")))
            add(tv.upper(i));
        else if (tv.isWord(i, "DUAL") && i > 0 && tv.isWord(i - 1, "FROM"))
            add(QStringLiteral("FROM DUAL"));
        else if (tv.isWord(i, "FOR") && i + 2 < tv.size() && tv.isIdentLike(i + 1) && tv.isWord(i + 2, "IN"))
            add(QStringLiteral("FOR ... IN ... LOOP"));
    }
    return found;
}

QString wrapTriggerExecBodyWithGuard(const QString &body, const QString &guard, DatabaseKind targetKind) {
    if (guard.trimmed().isEmpty())
        return body;
    const QString trimmed = body.trimmed();
    const TokView tv(trimmed, targetKind);
    if (tv.empty() || !tv.isWord(0, "BEGIN")) {
        QString inner = trimmed;
        if (!inner.endsWith(QLatin1Char(';')))
            inner += QLatin1Char(';');
        return QStringLiteral("BEGIN\n  IF (%1) THEN\n    %2\n  END IF;\nEND;").arg(guard, inner);
    }

    // Find matching END for the outermost BEGIN (tracking BEGIN/CASE/IF/LOOP nesting).
    int blockDepth = 1;
    size_t endIdx = tv.size();
    for (size_t i = 1; i < tv.size(); ++i) {
        if (tv.isWord(i, "BEGIN") || tv.isWord(i, "CASE")) {
            ++blockDepth;
        } else if (tv.isWord(i, "IF")) {
            if (!(i > 0 && tv.isWord(i - 1, "END")))
                ++blockDepth;
        } else if (tv.isWord(i, "LOOP")) {
            if (!(i > 0 && tv.isWord(i - 1, "END")))
                ++blockDepth;
        } else if (tv.isWord(i, "END")) {
            if (i + 1 < tv.size() && (tv.isWord(i + 1, "IF") || tv.isWord(i + 1, "LOOP"))) {
                --blockDepth;
                ++i;
            } else {
                --blockDepth;
            }
            if (blockDepth == 0) {
                endIdx = i;
                break;
            }
        }
    }
    if (endIdx >= tv.size())
        return trimmed;

    // Advance strictly past all leading DECLARE statements (including DECLARE ... HANDLER ... BEGIN ... END;).
    size_t execStartIdx = 1;
    size_t cursor = 1;
    while (cursor < endIdx && tv.isWord(cursor, "DECLARE")) {
        int nestedDepth = 0;
        bool foundSemi = false;
        ++cursor;
        while (cursor < endIdx) {
            if (tv.isWord(cursor, "BEGIN") || tv.isWord(cursor, "CASE")) {
                ++nestedDepth;
            } else if (tv.isWord(cursor, "IF") && !(cursor > 0 && tv.isWord(cursor - 1, "END"))) {
                ++nestedDepth;
            } else if (tv.isWord(cursor, "LOOP") && !(cursor > 0 && tv.isWord(cursor - 1, "END"))) {
                ++nestedDepth;
            } else if (tv.isWord(cursor, "END")) {
                if (cursor + 1 < endIdx && (tv.isWord(cursor + 1, "IF") || tv.isWord(cursor + 1, "LOOP"))) {
                    if (nestedDepth > 0)
                        --nestedDepth;
                    ++cursor;
                } else if (nestedDepth > 0) {
                    --nestedDepth;
                }
            } else if (tv.isSymbol(cursor, ";") && nestedDepth == 0) {
                ++cursor;
                foundSemi = true;
                break;
            }
            ++cursor;
        }
        if (!foundSemi)
            break;
        execStartIdx = cursor;
    }

    if (execStartIdx >= endIdx)
        return trimmed;

    const size_t declEndByte = tv.sig[execStartIdx].begin;
    const size_t endByte = tv.sig[endIdx].begin;
    const QString headPart = tv.sliceBytes(0, declEndByte).trimmed();
    const QString execPart = tv.sliceBytes(declEndByte, endByte).trimmed();
    if (execPart.isEmpty())
        return trimmed;
    const QString tailPart = tv.sliceBytes(endByte, static_cast<size_t>(tv.bytes.size())).trimmed();
    const QString finalTail = tailPart.endsWith(QLatin1Char(';')) ? tailPart : (tailPart + QLatin1Char(';'));
    return QStringLiteral("%1\n  IF (%2) THEN\n%3\n  END IF;\n%4")
        .arg(headPart, guard, execPart, finalTail);
}

QString appendTriggerSuffixToHeaderName(const QString &header, const QString &suffix, DatabaseKind targetKind) {
    const TokView tv(header, targetKind);
    for (size_t i = 0; i + 1 < tv.size(); ++i) {
        if (!tv.isWord(i, "TRIGGER"))
            continue;
        size_t nameIdx = i + 1;
        if (tv.isWord(nameIdx, "IF") && tv.isWord(nameIdx + 1, "NOT") && tv.isWord(nameIdx + 2, "EXISTS"))
            nameIdx += 3;
        if (nameIdx + 2 < tv.size() && tv.isSymbol(nameIdx + 1, ".") && tv.isIdentLike(nameIdx + 2))
            nameIdx += 2;
        if (!tv.isIdentLike(nameIdx))
            break;
        const QString baseName = tv.identText(nameIdx);
        const QString replaced = quoteIdentifier(baseName + suffix, targetKind);
        return applyEdits(tv.bytes, {{tv.sig[nameIdx].begin, tv.sig[nameIdx].end, replaced}});
    }
    return header;
}

} // namespace

MigrationDialectCapabilities capabilitiesFor(DatabaseKind kind) {
    MigrationDialectCapabilities caps;
    caps.supportsNativeSequences = supportsSequences(kind) && kind != K::OceanBase;
    caps.usesSerialForAutoIncrement = usesSerialAutoIncrement(kind);
    caps.requiresInlineKeyForAutoIncrement = isMySqlFamily(kind) || isSqliteFamily(kind);
    caps.inlineConstraintsOnly = isSqliteFamily(kind) || kind == K::DuckDb || kind == K::ClickHouse || isAnalyticalMySql(kind);
    caps.dateTypeCarriesTimeComponent = usesOracleSql(kind) || kind == K::Dameng || kind == K::YashanDb;
    caps.dateAllowsCurrentTimestampDefault = !isMySqlFamily(kind);
    caps.requiresParensForFunctionDefaults = isMySqlFamily(kind);

    if (usesOracleStyleDdl(kind))
        caps.paramModeStyle = ParamModeStyle::AfterName;
    else if (kind == K::SQLServer)
        caps.paramModeStyle = ParamModeStyle::TsqlSuffixOutput;
    else
        caps.paramModeStyle = ParamModeStyle::BeforeName;

    caps.functionAllowsParamModes = !isMySqlFamily(kind);
    caps.functionAllowsParamDefaults = !isMySqlFamily(kind);
    caps.procedureAllowsParamDefaults = !isMySqlFamily(kind);
    caps.functionRequiresReturnsClause = true;
    caps.functionUsesReturnNotReturns = usesOracleStyleDdl(kind);

    caps.triggerSupportsUpdateOfColumns = !isMySqlFamily(kind);
    caps.triggerSupportsMultiEvent = !isMySqlFamily(kind) && !isSqliteFamily(kind);
    caps.triggerSupportsWhenClause = !isMySqlFamily(kind);
    caps.triggerDeclareInsideBegin = isMySqlFamily(kind);

    caps.usesSqlPsmProceduralFamily = isMySqlFamily(kind);
    caps.usesPlSqlProceduralFamily = usesOracleSql(kind) || kind == K::Dameng || kind == K::YashanDb;
    caps.supportsPackages = supportsPackages(kind);
    caps.usesPlPgSqlProceduralFamily = usesPostgresStyleDdl(kind);
    caps.usesTsqlProceduralFamily = (kind == K::SQLServer);
    caps.constraintNamesCaseSensitive = !isMySqlFamily(kind);
    caps.schemaScopedIndexNames = usesPostgresStyleDdl(kind) || usesOracleStyleDdl(kind) ||
                                  isSqliteFamily(kind) || isH2Family(kind) ||
                                  kind == K::HsqlDb || kind == K::Derby ||
                                  kind == K::Firebird || kind == K::SapHana;
    return caps;
}

bool isCanonicalUtcTimestampExpr(const QString &expr, DatabaseKind sourceKind) {
    const QString trimmed = expr.trimmed();
    if (trimmed.isEmpty())
        return false;
    const TokView tv(trimmed, sourceKind);
    if (tv.size() < 4)
        return false;

    // SYS_EXTRACT_UTC(<timestamp expr>)
    if (tv.isWord(0, "SYS_EXTRACT_UTC") && tv.isSymbol(1, "(") && tv.skipParen(1) == tv.size() - 1)
        return isTimestampLikeArg(tv, 2, tv.size() - 1);

    // TIMEZONE('UTC', <timestamp expr>)
    if (tv.isWord(0, "TIMEZONE") && tv.isSymbol(1, "(") && tv.skipParen(1) == tv.size() - 1 &&
        tv.size() >= 6 && tv.sig[2].kind == sql::TokenKind::String &&
        tv.unquoteString(2).compare(QLatin1String("UTC"), Qt::CaseInsensitive) == 0 &&
        tv.isSymbol(3, ",")) {
        return isTimestampLikeArg(tv, 4, tv.size() - 1);
    }

    // <timestamp expr> AT TIME ZONE 'UTC'
    if (tv.size() >= 5 &&
        tv.sig[tv.size() - 1].kind == sql::TokenKind::String &&
        tv.unquoteString(tv.size() - 1).compare(QLatin1String("UTC"), Qt::CaseInsensitive) == 0 &&
        tv.isWord(tv.size() - 2, "ZONE") &&
        tv.isWord(tv.size() - 3, "TIME") &&
        tv.isWord(tv.size() - 4, "AT")) {
        return isTimestampLikeArg(tv, 0, tv.size() - 4);
    }

    return false;
}

void reconcileColumnTypeAndDefaultForTarget(TableColumn &col,
                                            DatabaseKind sourceKind,
                                            DatabaseKind targetKind,
                                            const QString &qualifiedColName,
                                            QStringList &warnings) {
    const QString rawDef = col.defaultExpression.trimmed();
    if (rawDef.isEmpty() || col.autoIncrement)
        return;

    if (sourceKind != targetKind && isMySqlFamily(sourceKind) && !isMySqlFamily(targetKind)) {
        QString decodedSql;
        if (tryDecodeMySqlHexDefault(rawDef, baseTypeName(col.type), targetKind, decodedSql)) {
            col.defaultExpression = decodedSql;
            return;
        }
    }

    const auto srcCaps = capabilitiesFor(sourceKind);
    const auto dstCaps = capabilitiesFor(targetKind);

    DefaultExprIR defIr = parseDefaultExprToIr(rawDef, sourceKind);
    if (defIr.kind == DefaultExprKind::RawExpression && sourceKind != targetKind) {
        const DefaultExprIR retryIr = parseDefaultExprToIr(rawDef, targetKind);
        if (retryIr.kind != DefaultExprKind::RawExpression)
            defIr = retryIr;
    }

    if (sourceKind != targetKind) {
        const bool targetIsPlainDate = (baseTypeName(col.type) == QLatin1String("DATE"));
        const bool isTimestampDefault = (defIr.kind == DefaultExprKind::CurrentTimestamp ||
                                         defIr.kind == DefaultExprKind::CurrentUtcTimestamp);
        if (targetIsPlainDate && isTimestampDefault && !dstCaps.dateAllowsCurrentTimestampDefault) {
            if (srcCaps.dateTypeCarriesTimeComponent) {
                col.type = QStringLiteral("DATETIME");
                addUniqueNote(warnings, quesail::trText(
                    QStringLiteral("字段 %1 源库 DATE 类型包含时间分量且含时间戳默认值，已升级为 DATETIME 以避免目标库默认值不兼容"))
                    .arg(qualifiedColName));
            } else {
                defIr.kind = DefaultExprKind::CurrentDate;
                addUniqueNote(warnings, quesail::trText(
                    QStringLiteral("字段 %1 目标库 DATE 列不支持 CURRENT_TIMESTAMP 默认值，已降级为当前日期默认值"))
                    .arg(qualifiedColName));
            }
        }
    }

    QString rendered = (defIr.kind != DefaultExprKind::RawExpression)
                           ? renderDefaultExprFromIr(defIr, targetKind, qualifiedColName, &warnings)
                           : rawDef;
    if (rendered.isEmpty()) {
        col.defaultExpression.clear();
        return;
    }

    if (sourceKind != targetKind) {
        const QString targetBase = baseTypeName(col.type);
        const QString upper = rendered.trimmed().toUpper();
        if (isBooleanColumnType(targetBase)) {
            if (upper == QLatin1String("0") || upper == QLatin1String("'0'") ||
                upper == QLatin1String("B'0'") || upper == QLatin1String("FALSE") ||
                upper == QLatin1String("'FALSE'")) {
                rendered = QStringLiteral("FALSE");
            } else if (upper == QLatin1String("1") || upper == QLatin1String("'1'") ||
                       upper == QLatin1String("B'1'") || upper == QLatin1String("TRUE") ||
                       upper == QLatin1String("'TRUE'")) {
                rendered = QStringLiteral("TRUE");
            }
        } else if (isNumericBooleanStandInType(targetBase)) {
            if (upper == QLatin1String("FALSE"))
                rendered = QStringLiteral("0");
            else if (upper == QLatin1String("TRUE"))
                rendered = QStringLiteral("1");
        }
    }

    const bool needsParens = dstCaps.requiresParensForFunctionDefaults &&
                             (defIr.kind == DefaultExprKind::CurrentUtcTimestamp ||
                              defIr.kind == DefaultExprKind::CurrentDate ||
                              defIr.kind == DefaultExprKind::CurrentTime ||
                              defIr.kind == DefaultExprKind::Uuid);
    if (needsParens && !hasBalancedOuterParens(rendered))
        rendered = QLatin1Char('(') + rendered + QLatin1Char(')');

    col.defaultExpression = rendered;
}

bool splitTableShouldKeepPrimaryKeyInline(const TableDefinition &workDef, DatabaseKind targetKind) {
    const auto caps = capabilitiesFor(targetKind);
    if (!caps.requiresInlineKeyForAutoIncrement)
        return false;

    QString leadingPkCol;
    int minPkOrder = 0;
    for (const auto &col : workDef.columns) {
        if (col.primaryKey > 0 && (minPkOrder == 0 || col.primaryKey < minPkOrder)) {
            minPkOrder = col.primaryKey;
            leadingPkCol = col.name;
        }
    }
    if (leadingPkCol.isEmpty())
        return false;
    for (const auto &col : workDef.columns) {
        if (col.autoIncrement && col.name.compare(leadingPkCol, Qt::CaseSensitive) == 0)
            return true;
    }
    return false;
}

void ensureInlineAutoIncrementKeySql(QString &baseTableSql,
                                     const TableDefinition &workDef,
                                     DatabaseKind targetKind) {
    const auto caps = capabilitiesFor(targetKind);
    if (!caps.requiresInlineKeyForAutoIncrement || baseTableSql.trimmed().isEmpty())
        return;

    QString autoCol;
    for (const auto &col : workDef.columns) {
        if (col.autoIncrement) {
            autoCol = col.name;
            break;
        }
    }
    if (autoCol.isEmpty())
        return;

    if (splitTableShouldKeepPrimaryKeyInline(workDef, targetKind))
        return;

    const QString qCol = quoteIdentifier(autoCol, targetKind);
    const QString keyClause = QStringLiteral(",\n    KEY %1 (%1)").arg(qCol);
    const int closeIdx = baseTableSql.lastIndexOf(QStringLiteral("\n)"));
    if (closeIdx >= 0) {
        baseTableSql.insert(closeIdx, keyClause);
        return;
    }
    const int parenIdx = baseTableSql.lastIndexOf(QLatin1Char(')'));
    if (parenIdx >= 0)
        baseTableSql.insert(parenIdx, keyClause);
}

QString renderSequenceUnsupportedNote(DatabaseKind targetKind) {
    if (targetKind == K::OceanBase) {
        return QStringLiteral("OceanBase (MySQL 模式) 不支持独立 CREATE SEQUENCE 对象，建议改用 AUTO_INCREMENT 自增列或切换 OceanBase Oracle 模式");
    }
    return quesail::trText(QStringLiteral("%1 不支持独立 CREATE SEQUENCE 对象，建议改用目标库自增列（AUTO_INCREMENT / IDENTITY）或序列表方案"))
        .arg(databaseKindName(targetKind));
}

QString renderRoutineFromIrWithCapabilities(const RoutineHeaderIR &ir,
                                            DatabaseKind targetKind,
                                            QStringList &notes,
                                            DdlConversionStatus &status,
                                            const QString &preRenderedBody,
                                            const migration_proc::ProceduralConversionContext *procCtx) {
    if (!ir.parsed || ir.name.trimmed().isEmpty())
        return {};

    const auto caps = capabilitiesFor(targetKind);
    const QString qName = formatQualified(ir.schema, ir.name, targetKind);
    const QString kindWord = ir.isFunction ? QStringLiteral("FUNCTION") : QStringLiteral("PROCEDURE");

    // Render body from IR temporal spans and normalize identifier quotes (e.g. "ident" -> `ident`)
    QString body = preRenderedBody.isEmpty() ? renderRoutineBody(ir.body, targetKind) : preRenderedBody;

    QSet<QString> paramNames;
    for (const auto &p : ir.params)
        paramNames.insert(p.name.toLower());

    if (ir.sourceKind == K::SQLServer && targetKind != K::SQLServer) {
        {
            const TokView tv(body, K::SQLServer);
            std::vector<ByteEdit> edits;
            for (size_t i = 0; i < tv.size(); ++i) {
                const QString tok = tv.raw(i);
                if (tok.size() >= 2 && tok.startsWith(QLatin1Char('@')) && tok[1] != QLatin1Char('@') &&
                    (tok[1].isLetter() || tok[1] == QLatin1Char('_'))) {
                    const QString n = tok.mid(1);
                    const QString rep = (paramNames.contains(n.toLower()) ? QStringLiteral("p_") : QStringLiteral("v_")) + n;
                    edits.push_back({tv.sig[i].begin, tv.sig[i].end, rep});
                }
            }
            body = applyEdits(tv.bytes, std::move(edits));
        }
        {
            const TokView tv(body, targetKind);
            std::vector<ByteEdit> edits;
            for (size_t i = 0; i + 2 < tv.size(); ++i) {
                if (tv.isWord(i, "SET") && tv.sig[i + 1].kind == sql::TokenKind::Word &&
                    tv.isSymbol(i + 2, "=")) {
                    const QString varName = tv.raw(i + 1);
                    if (varName.startsWith(QStringLiteral("v_"), Qt::CaseInsensitive) ||
                        varName.startsWith(QStringLiteral("p_"), Qt::CaseInsensitive)) {
                        edits.push_back({tv.sig[i].begin, tv.sig[i + 2].end,
                                         varName + QStringLiteral(" :=")});
                        i += 2;
                    }
                }
            }
            body = applyEdits(tv.bytes, std::move(edits));
        }
    }

    QStringList renderedParams;
    for (const auto &p : ir.params) {
        const QString mappedType = mapColumnTypeBetweenDialects(p.sourceType, ir.sourceKind, targetKind);
        const QString paramIdent = (targetKind == K::SQLServer)
                                       ? (QStringLiteral("@") + p.name)
                                       : ((ir.sourceKind == K::SQLServer)
                                              ? (QStringLiteral("p_") + p.name)
                                              : quoteIdentifier(p.name, targetKind));
        const bool allowsDef = ir.isFunction ? caps.functionAllowsParamDefaults : caps.procedureAllowsParamDefaults;
        QString defClause;
        if (!p.defaultValue.isEmpty()) {
            if (allowsDef) {
                const QString renderedDef = renderDefaultExprFromIr(
                    parseDefaultExprToIr(p.defaultValue, ir.sourceKind), targetKind);
                if (!renderedDef.isEmpty())
                    defClause = (targetKind == K::SQLServer ? QStringLiteral(" = ") : QStringLiteral(" DEFAULT ")) + renderedDef;
            } else {
                addUniqueNote(notes, quesail::trText(
                    QStringLiteral("目标方言不支持例程参数默认值，已省略参数 %1 的 DEFAULT 子句，请由调用方显式传参"))
                    .arg(p.name));
                escalateStatus(status, DdlConversionStatus::Warning);
            }
        }

        if (caps.paramModeStyle == ParamModeStyle::TsqlSuffixOutput) {
            const QString mod = (p.mode == QLatin1String("IN")) ? QString{} : QStringLiteral(" OUTPUT");
            renderedParams.append(QStringLiteral("  %1 %2%3%4").arg(paramIdent, mappedType, defClause, mod));
        } else if (caps.paramModeStyle == ParamModeStyle::AfterName) {
            renderedParams.append(QStringLiteral("  %1 %2 %3%4").arg(paramIdent, p.mode, mappedType, defClause));
        } else {
            // BeforeName (MySQL / SQL-PSM / PostgreSQL family)
            if (ir.isFunction && !caps.functionAllowsParamModes) {
                if (p.mode != QLatin1String("IN")) {
                    addUniqueNote(notes, quesail::trText(
                        QStringLiteral("目标方言函数不支持 %1 参数模式（参数 %2），请改写为存储过程或返回值"))
                        .arg(p.mode, p.name));
                    escalateStatus(status, DdlConversionStatus::ManualRequired);
                }
                renderedParams.append(QStringLiteral("  %1 %2%3").arg(paramIdent, mappedType, defClause));
            } else {
                const QString mod = isMySqlFamily(targetKind)
                                        ? (p.mode == QLatin1String("IN OUT") ? QStringLiteral("INOUT") : p.mode)
                                        : p.mode;
                renderedParams.append(QStringLiteral("  %1 %2 %3%4").arg(mod, paramIdent, mappedType, defClause));
            }
        }
    }

    if (caps.usesSqlPsmProceduralFamily && ir.sourceKind != targetKind && procCtx) {
        int preTypeExpanded = 0;
        body = migration_proc::expandAnchoredTypesForTarget(body, ir.sourceKind, targetKind, procCtx, preTypeExpanded);
        if (preTypeExpanded > 0) {
            addUniqueNote(notes, quesail::trText(
                QStringLiteral("已依据源库表元数据静态展开 %1 处 %TYPE 类型引用（后续改表结构不会自动联动）"))
                .arg(preTypeExpanded));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }
    if (caps.triggerDeclareInsideBegin)
        body = hoistDeclarationsInsideBegin(body, ir.sourceKind, targetKind);

    const MigrationObjectKind objKind = ir.isFunction ? MigrationObjectKind::Function : MigrationObjectKind::Procedure;
    if (caps.usesSqlPsmProceduralFamily && ir.sourceKind != targetKind) {
        if (!startsWithBeginOrDeclare(body, targetKind))
            body = QStringLiteral("BEGIN\n  %1\nEND;").arg(body);
        body = migration_proc::lowerProceduralBodyForTarget(
            body, objKind, ir.sourceKind, targetKind, procCtx, {}, notes, status);
    } else if (caps.usesPlPgSqlProceduralFamily && ir.sourceKind != targetKind) {
        body = migration_proc_ctrl::lowerProceduralBodyForPlPgSql(
            body, objKind, ir.sourceKind, targetKind, procCtx, notes, status);
    }

    const QStringList untranslated = (ir.sourceKind != targetKind)
                                         ? detectUntranslatedPlSqlConstructs(body, targetKind, objKind)
                                         : QStringList{};
    const QStringList hardLimits = (ir.sourceKind != targetKind)
                                       ? migration_proc::detectTargetKernelHardLimits(body, objKind, targetKind)
                                       : QStringList{};

    if (!hardLimits.isEmpty()) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("命中目标库内核硬限制或暂未等价建模特性（%1），需人工重构"))
            .arg(hardLimits.join(QStringLiteral(", "))));
        escalateStatus(status, DdlConversionStatus::ManualRequired);
    }

    if (ir.sourceKind != targetKind && ir.hasComplexControlFlow) {
        const bool pgNativeExceptionOnly = caps.usesPlPgSqlProceduralFamily &&
                                           ir.body.usesExceptionHandling &&
                                           !ir.body.usesTransactionControl &&
                                           !ir.body.readsGeneratedIdentity &&
                                           !ir.body.usesJsonRowSerialization;
        if (std::any_of(ir.params.cbegin(), ir.params.cend(), [](const auto &param) { return param.readOnly; }))
            addUniqueNote(notes, QStringLiteral("表值参数 TVP READONLY 需要目标端行集输入及调用接口映射"));
        if (!caps.usesSqlPsmProceduralFamily && !pgNativeExceptionOnly && (ir.body.usesExceptionHandling || ir.body.usesTransactionControl))
            addUniqueNote(notes, QStringLiteral("例程的异常传播和事务回滚边界需要目标库映射"));
        if (ir.body.readsGeneratedIdentity)
            addUniqueNote(notes, QStringLiteral("生成主键必须绑定到当前 INSERT，需保留作用域及并发语义"));
        if (ir.body.usesJsonRowSerialization)
            addUniqueNote(notes, QStringLiteral("FOR JSON 的序列化语义需要目标库映射"));
        if (notes.isEmpty())
            addUniqueNote(notes, QStringLiteral("例程包含需要目标库映射的控制流或参数声明"));
        escalateStatus(status, pgNativeExceptionOnly ? DdlConversionStatus::Warning : DdlConversionStatus::ManualRequired);
        if ((!caps.usesSqlPsmProceduralFamily && !pgNativeExceptionOnly && (ir.body.usesExceptionHandling || ir.body.usesTransactionControl)) ||
            ir.body.readsGeneratedIdentity || ir.body.usesJsonRowSerialization) {
            return {};
        }
    } else if (!untranslated.isEmpty()) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("例程体仍包含未转换的源方言过程化语法（%1），需人工改写后在目标库编译"))
            .arg(untranslated.join(QStringLiteral(", "))));
        escalateStatus(status, DdlConversionStatus::ManualRequired);
    } else if (ir.sourceKind != targetKind && hardLimits.isEmpty()) {
        addUniqueNote(notes, QStringLiteral("已通过例程 IR 转换参数签名与基础表达式，请在目标库编译验证"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    if (!startsWithBeginOrDeclare(body, targetKind))
        body = QStringLiteral("BEGIN\n  %1\nEND;").arg(body);

    const QString paramBlock = renderedParams.isEmpty()
                                   ? QString{}
                                   : QStringLiteral(" (\n%1\n)").arg(renderedParams.join(QStringLiteral(",\n")));

    if (usesOracleStyleDdl(targetKind)) {
        const QString retClause = (ir.isFunction && !ir.returnType.isEmpty())
                                      ? QStringLiteral(" RETURN %1").arg(mapColumnTypeBetweenDialects(ir.returnType, ir.sourceKind, targetKind))
                                      : QString{};
        if (targetKind == K::Dameng) {
            const TokView tv(body, targetKind);
            std::vector<ByteEdit> edits;
            for (size_t i = 0; i + 3 < tv.size(); ++i) {
                if (tv.isWord(i, "TOP") && tv.isSymbol(i + 1, "(") &&
                    tv.sig[i + 2].kind == sql::TokenKind::Word && tv.isSymbol(i + 3, ")")) {
                    edits.push_back({tv.sig[i].begin, tv.sig[i + 3].end,
                                     QStringLiteral("TOP ") + tv.raw(i + 2)});
                    i += 3;
                }
            }
            body = applyEdits(tv.bytes, std::move(edits));
            body = terminateDmsqlBlock(body);
        }
        return QStringLiteral("CREATE OR REPLACE %1 %2%3%4\nAS\n%5").arg(kindWord, qName, paramBlock, retClause, body);
    }
    if (usesPostgresStyleDdl(targetKind)) {
        const QString retClause = (ir.isFunction && !ir.returnType.isEmpty())
                                      ? QStringLiteral(" RETURNS %1").arg(mapColumnTypeBetweenDialects(ir.returnType, ir.sourceKind, targetKind))
                                      : QString{};
        return QStringLiteral("CREATE OR REPLACE %1 %2%3%4\nLANGUAGE plpgsql\nAS $$\n%5\n$$;").arg(kindWord, qName, paramBlock, retClause, body);
    }
    if (targetKind == K::SQLServer) {
        const QString retClause = (ir.isFunction && !ir.returnType.isEmpty())
                                      ? QStringLiteral(" RETURNS %1").arg(mapColumnTypeBetweenDialects(ir.returnType, ir.sourceKind, targetKind))
                                      : QString{};
        return QStringLiteral("CREATE OR ALTER %1 %2%3%4\nAS\n%5").arg(kindWord, qName, paramBlock, retClause, body);
    }

    // MySQL / SQL-PSM family
    QString retClause;
    if (ir.isFunction && caps.functionRequiresReturnsClause && !ir.returnType.isEmpty()) {
        const QString mappedRet = mapColumnTypeBetweenDialects(ir.returnType, ir.sourceKind, targetKind);
        retClause = QStringLiteral("\nRETURNS %1\nREADS SQL DATA").arg(mappedRet);
    }
    const QString result = QStringLiteral("CREATE %1 %2%3%4\n%5").arg(kindWord, qName, paramBlock, retClause, body);
    if (ir.sourceKind != targetKind && caps.usesSqlPsmProceduralFamily) {
        QString valErr;
        if (!migration_proc::validateTargetRoutineDdl(result, targetKind, &valErr)) {
            if (!valErr.isEmpty()) {
                addUniqueNote(notes, quesail::trText(
                    QStringLiteral("目标方言语法回检未通过：%1"))
                    .arg(valErr));
            }
            escalateStatus(status, DdlConversionStatus::ManualRequired);
        }
    }
    return result;
}

QString sanitizeTriggerForTargetCapabilities(const QString &ddl,
                                             const TriggerHeaderIR *irOpt,
                                             DatabaseKind sourceKind,
                                             DatabaseKind targetKind,
                                             QStringList &notes,
                                             DdlConversionStatus &status,
                                             const migration_proc::ProceduralConversionContext *procCtx) {
    QString work = ddl.trimmed();
    if (work.isEmpty())
        return work;

    const auto caps = capabilitiesFor(targetKind);
    if (!caps.usesSqlPsmProceduralFamily)
        return work;

    // 1. Parse header vs body boundary and extract/strip UPDATE OF <cols> if unsupported.
    QStringList updateOfCols;
    if (irOpt && !irOpt->updateOfColumns.isEmpty())
        updateOfCols = irOpt->updateOfColumns;

    QString headerPart = work;
    QString bodyPart;
    QStringList headerEvents;
    QString headerTiming;
    QString headerTablePart;
    bool hasHeaderBoundary = false;

    {
        const TokView tv(work, targetKind);
        size_t onIdx = tv.size();
        for (size_t i = 0; i < tv.size(); ++i) {
            if (tv.isWord(i, "ON")) {
                onIdx = i;
                break;
            }
        }
        if (onIdx < tv.size()) {
            // Find FOR EACH ROW|STATEMENT, WHEN, DECLARE, or BEGIN after ON <table>
            size_t bodyStartIdx = tv.size();
            for (size_t i = onIdx + 1; i < tv.size(); ++i) {
                if (tv.isWord(i, "FOR") && tv.isWord(i + 1, "EACH") &&
                    (tv.isWord(i + 2, "ROW") || tv.isWord(i + 2, "STATEMENT"))) {
                    bodyStartIdx = i + 3;
                    break;
                }
                if (tv.isWord(i, "DECLARE") || tv.isWord(i, "BEGIN")) {
                    bodyStartIdx = i;
                    break;
                }
            }
            if (bodyStartIdx < tv.size()) {
                // Capture UPDATE OF <cols> and multi-event list before ON
                std::vector<ByteEdit> hdrEdits;
                for (size_t i = 0; i < onIdx; ++i) {
                    if (tv.isWord(i, "BEFORE") || tv.isWord(i, "AFTER")) {
                        headerTiming = tv.upper(i);
                    } else if (tv.isWord(i, "INSTEAD") && tv.isWord(i + 1, "OF")) {
                        headerTiming = QStringLiteral("INSTEAD OF");
                    } else if (tv.isWord(i, "INSERT") || tv.isWord(i, "DELETE")) {
                        headerEvents.append(tv.upper(i));
                    } else if (tv.isWord(i, "UPDATE")) {
                        headerEvents.append(QStringLiteral("UPDATE"));
                        if (!caps.triggerSupportsUpdateOfColumns && i + 1 < onIdx && tv.isWord(i + 1, "OF")) {
                            size_t c = i + 2;
                            while (c < onIdx && tv.isIdentLike(c)) {
                                const QString colName = tv.identText(c);
                                if (!colName.isEmpty() && !updateOfCols.contains(colName))
                                    updateOfCols.append(colName);
                                ++c;
                                if (c < onIdx && tv.isSymbol(c, ",")) {
                                    ++c;
                                    continue;
                                }
                                break;
                            }
                            hdrEdits.push_back({tv.sig[i].end, tv.sig[c - 1].end, {}});
                            i = c - 1;
                        }
                    }
                }
                // Strip trailing WHEN (...) clause between FOR EACH ROW and DECLARE/BEGIN if unsupported
                size_t actualBodyStart = bodyStartIdx;
                if (!caps.triggerSupportsWhenClause && actualBodyStart < tv.size() && tv.isWord(actualBodyStart, "WHEN")) {
                    if (actualBodyStart + 1 < tv.size() && tv.isSymbol(actualBodyStart + 1, "(")) {
                        const size_t closeIdx = tv.skipParen(actualBodyStart + 1);
                        if (closeIdx < tv.size())
                            actualBodyStart = closeIdx + 1;
                    }
                }
                if (actualBodyStart < tv.size()) {
                    const size_t headerEndByte = tv.sig[bodyStartIdx - 1].end;
                    headerPart = applyEdits(tv.bytes.left(static_cast<int>(headerEndByte)), std::move(hdrEdits)).trimmed();
                    bodyPart = tv.sliceBytes(tv.sig[actualBodyStart].begin, static_cast<size_t>(tv.bytes.size())).trimmed();
                    headerTablePart = tv.sliceBytes(tv.sig[onIdx].begin, headerEndByte).trimmed();
                    hasHeaderBoundary = true;
                }
            }
        }
    }

    if (!hasHeaderBoundary)
        return work;

    // 2. Expand %TYPE before hoisting DECLARE inside BEGIN ... END; when target requires SQL-PSM block order.
    if (caps.usesSqlPsmProceduralFamily && sourceKind != targetKind && procCtx) {
        int preTypeExpanded = 0;
        bodyPart = migration_proc::expandAnchoredTypesForTarget(bodyPart, sourceKind, targetKind, procCtx, preTypeExpanded);
        if (preTypeExpanded > 0) {
            addUniqueNote(notes, quesail::trText(
                QStringLiteral("已依据源库表元数据静态展开 %1 处 %TYPE 类型引用（后续改表结构不会自动联动）"))
                .arg(preTypeExpanded));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }
    if (caps.triggerDeclareInsideBegin)
        bodyPart = hoistDeclarationsInsideBegin(bodyPart, sourceKind, targetKind);

    // 3. Build combined IF guard for stripped UPDATE OF <cols> and/or WHEN (<cond>).
    QStringList guardTerms;
    if (!caps.triggerSupportsUpdateOfColumns && !updateOfCols.isEmpty()) {
        QStringList colDiffs;
        for (const QString &c : updateOfCols) {
            const QString qc = quoteIdentifier(c, targetKind);
            colDiffs.append(QStringLiteral("NOT (OLD.%1 <=> NEW.%1)").arg(qc));
        }
        guardTerms.append(colDiffs.size() == 1
                              ? colDiffs.first()
                              : (QLatin1Char('(') + colDiffs.join(QStringLiteral(" OR ")) + QLatin1Char(')')));
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("目标方言触发器不支持 UPDATE OF 列清单（%1），已降级为表级 UPDATE 并注入 OLD/NEW 变更判断"))
            .arg(updateOfCols.join(QStringLiteral(", "))));
        escalateStatus(status, DdlConversionStatus::Warning);
    }
    if (!caps.triggerSupportsWhenClause && irOpt && !irOpt->whenCondition.trimmed().isEmpty()) {
        const QString normWhen = rewriteColonNewOldToBare(irOpt->whenCondition.trimmed(), targetKind);
        guardTerms.append(QLatin1Char('(') + normWhen + QLatin1Char(')'));
        addUniqueNote(notes, QStringLiteral("目标方言触发器不支持 WHEN 条件子句，已下沉至触发器体 IF 判断中"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }
    if (!guardTerms.isEmpty()) {
        bodyPart = wrapTriggerExecBodyWithGuard(bodyPart, guardTerms.join(QStringLiteral(" AND ")), targetKind);
    }

    // 4. Split multi-event triggers (with per-event constant folding) or lower single-event trigger body.
    const QStringList events = (irOpt && irOpt->events.size() > 1) ? irOpt->events : headerEvents;
    if (!caps.triggerSupportsMultiEvent && events.size() > 1 && !headerTiming.isEmpty() && !headerTablePart.isEmpty()) {
        QStringList splitTriggers;
        bool anyResidual = false;
        for (const QString &ev : events) {
            const QString evUpper = ev.trimmed().toUpper();
            const QString evSuffix = QLatin1Char('_') + evUpper.toLower();
            QString singleHdr = QStringLiteral("%1 %2 %3")
                                    .arg(headerPart.left(headerPart.indexOf(headerTiming, 0, Qt::CaseInsensitive)).trimmed(),
                                         headerTiming,
                                         evUpper);
            singleHdr = appendTriggerSuffixToHeaderName(singleHdr, evSuffix, targetKind);
            QString evBody = (sourceKind != targetKind)
                                 ? migration_proc::lowerProceduralBodyForTarget(
                                       bodyPart, MigrationObjectKind::Trigger, sourceKind, targetKind, procCtx, evUpper, notes, status)
                                 : bodyPart;
            const QStringList evHard = migration_proc::detectTargetKernelHardLimits(evBody, MigrationObjectKind::Trigger, targetKind);
            const QStringList evUntrans = (sourceKind != targetKind) ? detectUntranslatedPlSqlConstructs(evBody, targetKind, MigrationObjectKind::Trigger) : QStringList{};
            if (!evHard.isEmpty()) {
                addUniqueNote(notes, quesail::trText(
                    QStringLiteral("命中目标库内核硬限制或暂未等价建模特性（%1），需人工重构"))
                    .arg(evHard.join(QStringLiteral(", "))));
                anyResidual = true;
            }
            if (!evUntrans.isEmpty()) {
                addUniqueNote(notes, quesail::trText(
                    QStringLiteral("触发器体仍包含未转换的源方言过程化语法（%1），需人工改写后在目标库编译"))
                    .arg(evUntrans.join(QStringLiteral(", "))));
                anyResidual = true;
            }
            splitTriggers.append(QStringLiteral("%1 %2\n%3").arg(singleHdr, headerTablePart, evBody));
        }
        const QString joined = splitTriggers.join(QStringLiteral("\n\n"));
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("目标方言单条 CREATE TRIGGER 仅支持单一 DML 事件（%1），已拆分为 %2 个独立触发器"))
            .arg(events.join(QStringLiteral(", ")))
            .arg(splitTriggers.size()));
        QString valErr;
        const bool targetValid = (sourceKind == targetKind) ||
                                 migration_proc::validateTargetRoutineDdl(joined, targetKind, &valErr);
        if (!targetValid && !valErr.isEmpty()) {
            addUniqueNote(notes, quesail::trText(QStringLiteral("目标方言语法回检未通过：%1")).arg(valErr));
        }
        escalateStatus(status, (anyResidual || !targetValid) ? DdlConversionStatus::ManualRequired : DdlConversionStatus::Warning);
        return joined;
    }

    if (sourceKind != targetKind) {
        const QString singleEvent = events.isEmpty() ? QString{} : events.first().trimmed().toUpper();
        bodyPart = migration_proc::lowerProceduralBodyForTarget(
            bodyPart, MigrationObjectKind::Trigger, sourceKind, targetKind, procCtx, singleEvent, notes, status);
        const QStringList hardLimits = migration_proc::detectTargetKernelHardLimits(bodyPart, MigrationObjectKind::Trigger, targetKind);
        if (!hardLimits.isEmpty()) {
            addUniqueNote(notes, quesail::trText(
                QStringLiteral("命中目标库内核硬限制或暂未等价建模特性（%1），需人工重构"))
                .arg(hardLimits.join(QStringLiteral(", "))));
            escalateStatus(status, DdlConversionStatus::ManualRequired);
        }
        const QStringList untranslated = detectUntranslatedPlSqlConstructs(bodyPart, targetKind, MigrationObjectKind::Trigger);
        if (!untranslated.isEmpty()) {
            addUniqueNote(notes, quesail::trText(
                QStringLiteral("触发器体仍包含未转换的源方言过程化语法（%1），需人工改写后在目标库编译"))
                .arg(untranslated.join(QStringLiteral(", "))));
            escalateStatus(status, DdlConversionStatus::ManualRequired);
        }
    }

    const QString finalTrg = QStringLiteral("%1\n%2").arg(headerPart, bodyPart);
    if (sourceKind != targetKind) {
        QString valErr;
        if (!migration_proc::validateTargetRoutineDdl(finalTrg, targetKind, &valErr)) {
            if (!valErr.isEmpty()) {
                addUniqueNote(notes, quesail::trText(QStringLiteral("目标方言语法回检未通过：%1")).arg(valErr));
            }
            escalateStatus(status, DdlConversionStatus::ManualRequired);
        }
    }
    return finalTrg;
}

QString renderTriggerSqlPsmWithContext(const TriggerHeaderIR &ir,
                                       DatabaseKind targetKind,
                                       const migration_proc::ProceduralConversionContext *procCtx,
                                       QStringList &notes,
                                       DdlConversionStatus &status) {
    if (!ir.parsed)
        return {};
    const QString qTrg = formatQualified(ir.schema, ir.name, targetKind);
    const QString qTbl = formatQualified(ir.tableSchema, ir.tableName, targetKind);
    QString body = renderRoutineBody(ir.body, targetKind);
    if (ir.usesOracleNewOld)
        body = rewriteColonNewOldToBare(body, targetKind);
    if (!ir.rowLevel || ir.usesRowSetPseudoTables) {
        addUniqueNote(notes, QStringLiteral("MySQL / OceanBase (MySQL 模式) 仅支持行级触发器 (FOR EACH ROW) 与 NEW/OLD 行变量，不支持语句级 INSERTED / DELETED 过渡表"));
        escalateStatus(status, DdlConversionStatus::ManualRequired);
    }
    if (ir.timing == QLatin1String("INSTEAD OF")) {
        addUniqueNote(notes, QStringLiteral("目标方言不支持 INSTEAD OF 触发器，请改写为 BEFORE/AFTER 行级触发器"));
        escalateStatus(status, DdlConversionStatus::ManualRequired);
    }
    const QString rawTrig = QStringLiteral("CREATE TRIGGER %1\n%2 %3 ON %4\nFOR EACH ROW\n%5")
                                .arg(qTrg, ir.timing, ir.events.join(QStringLiteral(" OR ")), qTbl, body);
    return sanitizeTriggerForTargetCapabilities(rawTrig, &ir, ir.sourceKind, targetKind, notes, status, procCtx);
}

bool tryConvertProceduralViaCompiler(const QString &sourceDdl,
                                     MigrationObjectKind kind,
                                     DatabaseKind sourceKind,
                                     DatabaseKind targetKind,
                                     QString &outSql,
                                     QStringList &notes,
                                     DdlConversionStatus &status) {
    outSql.clear();
    const auto srcD = compilerDialectFor(sourceKind);
    const auto dstD = compilerDialectFor(targetKind);
    if (!srcD || !dstD || sourceKind == targetKind)
        return false;
    try {
        sql::compiler::ConversionOptions pOpts;
        if (const auto sp = compilerProfileFor(sourceKind))
            pOpts.language.extension = sp->extension;
        sql::compiler::LanguageOptions pTl;
        pTl.extension = compilerExtensionFor(targetKind);
        pOpts.targetLanguage = pTl;
        pOpts.mode = sql::compiler::ConversionMode::Portable;
        pOpts.enableCanonicalFunctionMatrix = true;
        pOpts.allowDdlTransactionChange = true;
        pOpts.maxModelBytes = 0;
        const auto pConv = sql::compiler::convertSql(*srcD, *dstD, sourceDdl.toStdString(), pOpts);
        if (!pConv.ok() || pConv.sql.empty())
            return false;
        QString converted = QString::fromStdString(pConv.sql).trimmed();
        if (!hasExecutableTokens(converted, targetKind))
            return false;
        for (const auto &n : pConv.notes) {
            if (notes.size() < 20 && !n.empty())
                addUniqueNote(notes, QString::fromStdString(n));
        }
        if (!pConv.notes.empty() ||
            pConv.fidelity.approximateCount > 0 ||
            pConv.fidelity.manualReviewCount > 0 ||
            pConv.fidelity.unsupportedCount > 0) {
            escalateStatus(status, DdlConversionStatus::Warning);
        }
        for (const auto &entry : pConv.fidelity.entries) {
            if (notes.size() >= 20)
                break;
            if (entry.level == sql::compiler::FidelityLevel::Approximate ||
                entry.level == sql::compiler::FidelityLevel::ManualReviewRequired ||
                entry.level == sql::compiler::FidelityLevel::Unsupported) {
                addUniqueNote(notes, quesail::trText(QStringLiteral("%1 -> %2：%3"))
                    .arg(QString::fromStdString(entry.sourceConstruct),
                         QString::fromStdString(entry.targetConstruct),
                         QString::fromStdString(entry.detail)));
            }
        }
        if (kind == MigrationObjectKind::Trigger) {
            const TriggerHeaderIR trigIr = parseTriggerHeaderToIr(sourceDdl, sourceKind);
            converted = sanitizeTriggerForTargetCapabilities(
                converted, trigIr.parsed ? &trigIr : nullptr, sourceKind, targetKind, notes, status);
        } else if (kind == MigrationObjectKind::Procedure || kind == MigrationObjectKind::Function) {
            const QStringList untranslated = detectUntranslatedPlSqlConstructs(converted, targetKind, kind);
            if (!untranslated.isEmpty()) {
                addUniqueNote(notes, quesail::trText(
                    QStringLiteral("例程体仍包含未转换的源方言过程化语法（%1），需人工改写后在目标库编译"))
                    .arg(untranslated.join(QStringLiteral(", "))));
                escalateStatus(status, DdlConversionStatus::ManualRequired);
            }
        }
        outSql = converted;
        return !outSql.trimmed().isEmpty();
    } catch (const std::exception &) {
        return false;
    }
}

} // namespace migration_caps
} // namespace quesail
