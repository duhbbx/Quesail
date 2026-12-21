// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "migration_procedural_control.hpp"

#include "migration_dialect_caps.hpp"
#include "migration_engine_internal.hpp"
#include "migration_procedural_lower.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QByteArray>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <vector>

namespace quesail {
namespace migration_proc_ctrl {
namespace {

using K = DatabaseKind;

void addUniqueNote(QStringList &notes, const QString &note) {
    const QString t = note.trimmed();
    if (!t.isEmpty() && !notes.contains(t))
        notes.append(t);
}

void escalateStatus(DdlConversionStatus &status, DdlConversionStatus next) {
    if (static_cast<int>(next) > static_cast<int>(status))
        status = next;
}

void addUniqueDecl(QStringList &list, const QString &decl) {
    const QString t = decl.trimmed();
    if (t.isEmpty())
        return;
    for (const QString &existing : list) {
        if (existing.compare(t, Qt::CaseInsensitive) == 0)
            return;
    }
    list.append(t);
}

QString ensureNotFoundHandler(QStringList &extraVars, QStringList &extraHandlers) {
    static const QRegularExpression existingRx(
        QStringLiteral("DECLARE\\s+CONTINUE\\s+HANDLER\\s+FOR\\s+NOT\\s+FOUND\\s+SET\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*="),
        QRegularExpression::CaseInsensitiveOption);
    for (const QString &h : extraHandlers) {
        const auto m = existingRx.match(h);
        if (m.hasMatch())
            return m.captured(1);
    }
    const QString doneVar = QStringLiteral("_q_done");
    addUniqueDecl(extraVars, QStringLiteral("DECLARE _q_done TINYINT DEFAULT 0;"));
    addUniqueDecl(extraHandlers, QStringLiteral("DECLARE CONTINUE HANDLER FOR NOT FOUND SET _q_done = 1;"));
    return doneVar;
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
        return QString::fromUtf8(bytes.constData() + sig[i].begin, static_cast<int>(sig[i].end - sig[i].begin));
    }

    QString upper(size_t i) const { return raw(i).toUpper(); }

    QString sliceBytes(size_t beginByte, size_t endByte) const {
        if (beginByte >= endByte || endByte > static_cast<size_t>(bytes.size()))
            return {};
        return QString::fromUtf8(bytes.constData() + beginByte, static_cast<int>(endByte - beginByte));
    }

    bool isWord(size_t i, const char *kw) const {
        return i < sig.size() && sig[i].kind == sql::TokenKind::Word && upper(i) == QLatin1String(kw);
    }

    bool isIdentLike(size_t i) const {
        return i < sig.size() && (sig[i].kind == sql::TokenKind::Word || sig[i].kind == sql::TokenKind::Identifier);
    }

    bool isSymbol(size_t i, const char *sym) const {
        return i < sig.size() && sig[i].kind == sql::TokenKind::Symbol && raw(i) == QLatin1String(sym);
    }

    size_t skipParen(size_t openIdx) const {
        if (openIdx >= sig.size() || !isSymbol(openIdx, "("))
            return sig.size();
        int depth = 1;
        for (size_t i = openIdx + 1; i < sig.size(); ++i) {
            if (isSymbol(i, "("))
                ++depth;
            else if (isSymbol(i, ")")) {
                if (--depth == 0)
                    return i;
            }
        }
        return sig.size();
    }
};

struct ByteEdit {
    size_t begin = 0;
    size_t end = 0;
    QByteArray replacement;
};

QString applyEdits(const QByteArray &bytes, std::vector<ByteEdit> edits) {
    if (edits.empty())
        return QString::fromUtf8(bytes);
    std::sort(edits.begin(), edits.end(), [](const ByteEdit &a, const ByteEdit &b) {
        return a.begin < b.begin;
    });
    QByteArray out;
    out.reserve(bytes.size() + 128);
    size_t cursor = 0;
    for (const auto &e : edits) {
        if (e.begin < cursor || e.end > static_cast<size_t>(bytes.size()))
            continue;
        out.append(bytes.constData() + cursor, static_cast<int>(e.begin - cursor));
        out.append(e.replacement);
        cursor = e.end;
    }
    out.append(bytes.constData() + cursor, static_cast<int>(bytes.size() - cursor));
    return QString::fromUtf8(out);
}

QString mapTypeForTarget(const QString &rawType, DatabaseKind sourceKind, DatabaseKind targetKind) {
    const QString t = rawType.trimmed();
    if (t.isEmpty())
        return migration_caps::capabilitiesFor(targetKind).usesPlPgSqlProceduralFamily
                   ? QStringLiteral("TEXT")
                   : QStringLiteral("VARCHAR(255)");
    const QString mapped = mapColumnTypeBetweenDialects(t, sourceKind, targetKind).trimmed();
    return mapped.isEmpty() ? t : mapped;
}

bool hasVarDecl(const QStringList &extraVars, const QString &varName) {
    const QString prefix = QStringLiteral("DECLARE %1 ").arg(varName);
    for (const QString &v : extraVars) {
        if (v.startsWith(prefix, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

QString replaceWordOutsideStrings(const QString &sql, DatabaseKind kind,
                                  const QHash<QString, QString> &foldedMap) {
    if (foldedMap.isEmpty() || sql.isEmpty())
        return sql;
    const TokView tv(sql, kind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i < tv.size(); ++i) {
        if (tv.sig[i].kind != sql::TokenKind::Word)
            continue;
        if (i > 0 && tv.isSymbol(i - 1, "."))
            continue;
        const QString key = tv.raw(i).toCaseFolded();
        const auto it = foldedMap.constFind(key);
        if (it != foldedMap.cend())
            edits.push_back({tv.sig[i].begin, tv.sig[i].end, it.value().toUtf8()});
    }
    return applyEdits(tv.bytes, std::move(edits));
}

QString rewriteCallNamesOutsideStrings(const QString &sql, DatabaseKind kind,
                                       const QHash<QString, QString> &fnMap) {
    const TokView tv(sql, kind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 1 < tv.size(); ++i) {
        if (tv.sig[i].kind != sql::TokenKind::Word || !tv.isSymbol(i + 1, "("))
            continue;
        if (i > 0 && tv.isSymbol(i - 1, "."))
            continue;
        const auto it = fnMap.constFind(tv.upper(i));
        if (it != fnMap.cend())
            edits.push_back({tv.sig[i].begin, tv.sig[i].end, it.value().toUtf8()});
    }
    return applyEdits(tv.bytes, std::move(edits));
}

QString rewriteIfBeginEndBlocks(const QString &sql, DatabaseKind kind, bool &changed) {
    changed = false;
    QString work = sql;
    const TokView tv(work, kind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i < tv.size(); ++i) {
        if (!tv.isWord(i, "IF"))
            continue;
        // Skip already-SQL-PSM/PL/pgSQL IF ... THEN
        size_t j = i + 1;
        while (j < tv.size() && !tv.isWord(j, "BEGIN") && !tv.isWord(j, "THEN") && !tv.isSymbol(j, ";"))
            ++j;
        if (j >= tv.size() || !tv.isWord(j, "BEGIN"))
            continue;
        if (j + 1 < tv.size() && (tv.isWord(j + 1, "TRY") || tv.isWord(j + 1, "CATCH")))
            continue;
        const QString cond = tv.sliceBytes(tv.sig[i + 1].begin, tv.sig[j].begin).trimmed();
        // Find matching END for this BEGIN
        int depth = 1;
        size_t k = j + 1;
        for (; k < tv.size(); ++k) {
            if (tv.isWord(k, "BEGIN"))
                ++depth;
            else if (tv.isWord(k, "END")) {
                if (--depth == 0)
                    break;
            }
        }
        if (k >= tv.size())
            continue;
        const QString thenBody = tv.sliceBytes(tv.sig[j].end, tv.sig[k].begin).trimmed();
        size_t endIdx = k;
        QString replacement = QStringLiteral("IF (%1) THEN\n%2").arg(cond, thenBody);
        if (k + 2 < tv.size() && tv.isWord(k + 1, "ELSE") && tv.isWord(k + 2, "BEGIN")) {
            int eDepth = 1;
            size_t ek = k + 3;
            for (; ek < tv.size(); ++ek) {
                if (tv.isWord(ek, "BEGIN"))
                    ++eDepth;
                else if (tv.isWord(ek, "END")) {
                    if (--eDepth == 0)
                        break;
                }
            }
            if (ek < tv.size()) {
                const QString elseBody = tv.sliceBytes(tv.sig[k + 2].end, tv.sig[ek].begin).trimmed();
                replacement += QStringLiteral("\nELSE\n%1").arg(elseBody);
                endIdx = ek;
            }
        }
        replacement += QStringLiteral("\nEND IF;");
        edits.push_back({tv.sig[i].begin, tv.sig[endIdx].end, replacement.toUtf8()});
        changed = true;
        i = endIdx;
    }
    return applyEdits(tv.bytes, std::move(edits));
}

QString rewriteTsqlTryCatch(const QString &sql, DatabaseKind targetKind,
                            QStringList *extraHandlersOut, bool &changed) {
    changed = false;
    const TokView tv(sql, K::SQLServer);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 1 < tv.size(); ++i) {
        if (!tv.isWord(i, "BEGIN") || !tv.isWord(i + 1, "TRY"))
            continue;
        size_t endTry = i + 2;
        int tryDepth = 1;
        for (; endTry + 1 < tv.size(); ++endTry) {
            if (tv.isWord(endTry, "BEGIN") && tv.isWord(endTry + 1, "TRY"))
                ++tryDepth;
            else if (tv.isWord(endTry, "END") && tv.isWord(endTry + 1, "TRY")) {
                if (--tryDepth == 0)
                    break;
            }
        }
        if (endTry + 3 >= tv.size() || !tv.isWord(endTry + 2, "BEGIN") || !tv.isWord(endTry + 3, "CATCH"))
            continue;
        size_t endCatch = endTry + 4;
        int catchDepth = 1;
        for (; endCatch + 1 < tv.size(); ++endCatch) {
            if (tv.isWord(endCatch, "BEGIN") && tv.isWord(endCatch + 1, "CATCH"))
                ++catchDepth;
            else if (tv.isWord(endCatch, "END") && tv.isWord(endCatch + 1, "CATCH")) {
                if (--catchDepth == 0)
                    break;
            }
        }
        if (endCatch + 1 >= tv.size())
            continue;
        const QString tryBody = tv.sliceBytes(tv.sig[i + 1].end, tv.sig[endTry].begin).trimmed();
        const QString catchBody = tv.sliceBytes(tv.sig[endTry + 3].end, tv.sig[endCatch].begin).trimmed();
        if (migration_caps::capabilitiesFor(targetKind).usesSqlPsmProceduralFamily && extraHandlersOut) {
            QString cb = catchBody;
            if (cb.isEmpty())
                cb = QStringLiteral("BEGIN END");
            if (!cb.endsWith(QLatin1Char(';')))
                cb += QLatin1Char(';');
            addUniqueDecl(*extraHandlersOut,
                          QStringLiteral("DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN %1 END;").arg(cb));
            edits.push_back({tv.sig[i].begin, tv.sig[endCatch + 1].end, tryBody.toUtf8()});
        } else {
            const QString repl = QStringLiteral("BEGIN\n%1\nEXCEPTION\n  WHEN OTHERS THEN\n    %2\nEND;")
                                     .arg(tryBody, catchBody);
            edits.push_back({tv.sig[i].begin, tv.sig[endCatch + 1].end, repl.toUtf8()});
        }
        changed = true;
        i = endCatch + 1;
    }
    return applyEdits(tv.bytes, std::move(edits));
}

QString rewriteTsqlDeclarationsAndVars(const QString &sql, DatabaseKind targetKind,
                                       QStringList &hoistedDecls, bool &changed) {
    changed = false;
    QString work = sql;
    // Strip SET NOCOUNT ON/OFF
    static const QRegularExpression nocountRx(
        QStringLiteral("(?mi)^\\s*SET\\s+NOCOUNT\\s+(?:ON|OFF)\\s*;?\\s*\\r?\\n?"));
    if (nocountRx.match(work).hasMatch()) {
        work.remove(nocountRx);
        changed = true;
    }

    QHash<QString, QString> varRename;
    const TokView tv(work, K::SQLServer);
    std::vector<ByteEdit> declEdits;
    const bool toPg = migration_caps::capabilitiesFor(targetKind).usesPlPgSqlProceduralFamily;

    for (size_t i = 0; i < tv.size(); ++i) {
        if (!tv.isWord(i, "DECLARE"))
            continue;
        // Look for DECLARE @name ...
        if (i + 1 >= tv.size() || !tv.raw(i + 1).startsWith(QLatin1Char('@')) ||
            tv.raw(i + 1).startsWith(QStringLiteral("@@"))) {
            continue;
        }
        size_t endIdx = i + 1;
        while (endIdx < tv.size() && !tv.isSymbol(endIdx, ";")) {
            if (tv.isWord(endIdx, "SELECT") || tv.isWord(endIdx, "SET") || tv.isWord(endIdx, "IF") ||
                tv.isWord(endIdx, "BEGIN") || tv.isWord(endIdx, "WHILE") || tv.isWord(endIdx, "RETURN")) {
                break;
            }
            ++endIdx;
        }
        const QString declText = tv.sliceBytes(tv.sig[i + 1].begin,
                                               endIdx < tv.size() ? tv.sig[endIdx].begin : static_cast<size_t>(tv.bytes.size())).trimmed();
        // Split top-level commas (outside parens)
        QStringList items;
        int pDepth = 0;
        int startPos = 0;
        for (int c = 0; c < declText.size(); ++c) {
            if (declText[c] == QLatin1Char('(')) ++pDepth;
            else if (declText[c] == QLatin1Char(')')) pDepth = qMax(0, pDepth - 1);
            else if (declText[c] == QLatin1Char(',') && pDepth == 0) {
                items.append(declText.mid(startPos, c - startPos).trimmed());
                startPos = c + 1;
            }
        }
        items.append(declText.mid(startPos).trimmed());

        static const QRegularExpression itemRx(
            QStringLiteral("^@([A-Za-z_][A-Za-z0-9_]*)\\s+([A-Za-z0-9_]+(?:\\s*\\([^)]*\\))?)(?:\\s*=\\s*(.+))?$"));
        bool parsedAny = false;
        for (const QString &item : items) {
            const auto m = itemRx.match(item);
            if (!m.hasMatch())
                continue;
            const QString bare = m.captured(1);
            const QString localName = QStringLiteral("v_") + bare;
            const QString mappedType = mapTypeForTarget(m.captured(2), K::SQLServer, targetKind);
            const QString initExpr = m.captured(3).trimmed();
            varRename.insert(QStringLiteral("@") + bare.toCaseFolded(), localName);
            if (toPg) {
                hoistedDecls.append(initExpr.isEmpty()
                                        ? QStringLiteral("%1 %2;").arg(localName, mappedType)
                                        : QStringLiteral("%1 %2 := %3;").arg(localName, mappedType, initExpr));
            } else {
                addUniqueDecl(hoistedDecls, initExpr.isEmpty()
                                                ? QStringLiteral("DECLARE %1 %2;").arg(localName, mappedType)
                                                : QStringLiteral("DECLARE %1 %2 DEFAULT %3;").arg(localName, mappedType, initExpr));
            }
            parsedAny = true;
        }
        if (parsedAny) {
            const size_t removeEnd = (endIdx < tv.size() && tv.isSymbol(endIdx, ";"))
                                         ? tv.sig[endIdx].end
                                         : (endIdx < tv.size() ? tv.sig[endIdx].begin : static_cast<size_t>(tv.bytes.size()));
            declEdits.push_back({tv.sig[i].begin, removeEnd, {}});
            changed = true;
            i = endIdx;
        }
    }
    work = applyEdits(tv.bytes, std::move(declEdits));

    // Rewrite @var references outside strings/comments (skip @@system vars).
    const TokView tv2(work, K::SQLServer);
    std::vector<ByteEdit> varEdits;
    for (size_t i = 0; i < tv2.size(); ++i) {
        const QString r = tv2.raw(i);
        if (r.size() >= 2 && r.startsWith(QLatin1Char('@')) && !r.startsWith(QStringLiteral("@@"))) {
            const QString key = QStringLiteral("@") + r.mid(1).toCaseFolded();
            const QString mapped = varRename.value(key, QStringLiteral("v_") + r.mid(1));
            varEdits.push_back({tv2.sig[i].begin, tv2.sig[i].end, mapped.toUtf8()});
            changed = true;
        }
    }
    return applyEdits(tv2.bytes, std::move(varEdits));
}

QString rewriteRownumToLimit(const QString &sql, DatabaseKind sourceKind, bool &changed) {
    changed = false;
    QString work = sql;
    static const QRegularExpression whereRownumRx(
        QStringLiteral("(?i)\\bWHERE\\s+ROWNUM\\s*(<=|<)\\s*([0-9]+|[A-Za-z_][A-Za-z0-9_]*)\\b"));
    {
        QString nextW;
        int lastW = 0;
        auto wit = whereRownumRx.globalMatch(work);
        while (wit.hasNext()) {
            const auto m = wit.next();
            nextW.append(work.mid(lastW, m.capturedStart() - lastW));
            const QString op = m.captured(1);
            const QString bound = m.captured(2);
            bool isInt = false;
            const qlonglong n = bound.toLongLong(&isInt);
            const QString limVal = (op == QLatin1String("<") && isInt && n > 0) ? QString::number(n - 1) : bound;
            nextW.append(QStringLiteral("LIMIT %1").arg(limVal));
            changed = true;
            lastW = m.capturedEnd();
        }
        if (lastW > 0) {
            nextW.append(work.mid(lastW));
            work = nextW;
        }
    }

    // AND ROWNUM <= N inside SELECT ... ;
    static const QRegularExpression andRownumRx(
        QStringLiteral("(?i)(\\bSELECT\\b[^;]*?)\\s+AND\\s+ROWNUM\\s*(<=|<)\\s*([0-9]+|[A-Za-z_][A-Za-z0-9_]*)\\b([^;]*?)(;)"));
    QString next;
    int last = 0;
    auto it = andRownumRx.globalMatch(work);
    while (it.hasNext()) {
        const auto m = it.next();
        next.append(work.mid(last, m.capturedStart() - last));
        const QString before = m.captured(1);
        const QString op = m.captured(2);
        const QString bound = m.captured(3);
        const QString after = m.captured(4);
        if (after.contains(QRegularExpression(QStringLiteral("(?i)\\bLIMIT\\b")))) {
            next.append(m.captured(0));
        } else {
            bool isInt = false;
            const qlonglong n = bound.toLongLong(&isInt);
            const QString limVal = (op == QLatin1String("<") && isInt && n > 0) ? QString::number(n - 1) : bound;
            next.append(before + after + QStringLiteral(" LIMIT %1;").arg(limVal));
            changed = true;
        }
        last = m.capturedEnd();
    }
    if (last > 0) {
        next.append(work.mid(last));
        work = next;
    }
    Q_UNUSED(sourceKind);
    return work;
}

QString rewriteDbmsOutput(const QString &sql, DatabaseKind sourceKind, bool toPlPgSql,
                          QStringList *extraVarsOut, bool &changed) {
    changed = false;
    const TokView tv(sql, sourceKind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 3 < tv.size(); ++i) {
        if (!tv.isWord(i, "DBMS_OUTPUT") || !tv.isSymbol(i + 1, ".") ||
            !tv.isWord(i + 2, "PUT_LINE") || !tv.isSymbol(i + 3, "(")) {
            continue;
        }
        const size_t closeIdx = tv.skipParen(i + 3);
        if (closeIdx >= tv.size())
            continue;
        const QString arg = tv.sliceBytes(tv.sig[i + 3].end, tv.sig[closeIdx].begin).trimmed();
        if (toPlPgSql) {
            edits.push_back({tv.sig[i].begin, tv.sig[closeIdx].end,
                             QStringLiteral("RAISE NOTICE '%', %1").arg(arg).toUtf8()});
        } else {
            if (extraVarsOut)
                addUniqueDecl(*extraVarsOut, QStringLiteral("DECLARE _q_dbg TEXT;"));
            edits.push_back({tv.sig[i].begin, tv.sig[closeIdx].end,
                             QStringLiteral("SET _q_dbg = %1").arg(arg).toUtf8()});
        }
        changed = true;
        i = closeIdx;
    }
    return applyEdits(tv.bytes, std::move(edits));
}

QString rewriteNumericForLoops(const QString &sql, DatabaseKind sourceKind,
                               QStringList &extraVars, int &rewrittenCount) {
    rewrittenCount = 0;
    QString work = sql;
    for (int iter = 0; iter < 32; ++iter) {
        const TokView tv(work, sourceKind);
        bool didOne = false;
        for (size_t i = 0; i + 5 < tv.size(); ++i) {
            if (!tv.isWord(i, "FOR") || !tv.isIdentLike(i + 1) || !tv.isWord(i + 2, "IN"))
                continue;
            const QString loopVar = tv.raw(i + 1);
            size_t k = i + 3;
            bool reverse = false;
            if (tv.isWord(k, "REVERSE")) {
                reverse = true;
                ++k;
            }
            // Must NOT be '(' (implicit cursor loop)
            if (k < tv.size() && tv.isSymbol(k, "("))
                continue;
            // Find LOOP keyword and split range expression on '..' (handles 1..10 where lexer may emit "1." and ".10").
            size_t loopKwIdx = tv.size();
            for (size_t j = k; j < tv.size(); ++j) {
                if (tv.isWord(j, "LOOP")) {
                    loopKwIdx = j;
                    break;
                }
            }
            if (loopKwIdx == tv.size() || loopKwIdx <= k)
                continue;
            const QString rangeExpr = tv.sliceBytes(tv.sig[k].begin, tv.sig[loopKwIdx].begin).trimmed();
            const int dotsPos = rangeExpr.indexOf(QStringLiteral(".."));
            if (dotsPos <= 0 || dotsPos + 2 >= rangeExpr.size())
                continue;
            const QString lowExpr = rangeExpr.left(dotsPos).trimmed();
            const QString highExpr = rangeExpr.mid(dotsPos + 2).trimmed();
            if (lowExpr.isEmpty() || highExpr.isEmpty())
                continue;

            // Match END LOOP
            int depth = 1;
            size_t endIdx = tv.size();
            for (size_t j = loopKwIdx + 1; j < tv.size(); ++j) {
                if (tv.isWord(j, "LOOP") && !(j > 0 && tv.isWord(j - 1, "END")))
                    ++depth;
                else if (j + 1 < tv.size() && tv.isWord(j, "END") && tv.isWord(j + 1, "LOOP")) {
                    if (--depth == 0) {
                        endIdx = j + 1;
                        break;
                    }
                    ++j;
                }
            }
            if (endIdx == tv.size())
                continue;
            size_t stmtEnd = endIdx;
            if (stmtEnd + 1 < tv.size() && tv.isIdentLike(stmtEnd + 1) && !tv.isSymbol(stmtEnd + 1, ";"))
                ++stmtEnd;
            if (stmtEnd + 1 < tv.size() && tv.isSymbol(stmtEnd + 1, ";"))
                ++stmtEnd;

            QString innerBody = tv.sliceBytes(tv.sig[loopKwIdx].end, tv.sig[endIdx - 1].begin).trimmed();
            if (!hasVarDecl(extraVars, loopVar))
                extraVars.append(QStringLiteral("DECLARE %1 BIGINT;").arg(loopVar));

            const QString stepStmt = reverse
                                         ? QStringLiteral("SET %1 = %1 - 1;").arg(loopVar)
                                         : QStringLiteral("SET %1 = %1 + 1;").arg(loopVar);
            const bool hasExitOrCont = innerBody.contains(QRegularExpression(QStringLiteral("(?i)\\b(?:EXIT|CONTINUE)\\b")));
            QString replacement;
            if (hasExitOrCont) {
                const QString lbl = QStringLiteral("_q_for_%1").arg(rewrittenCount + 1);
                innerBody.replace(QRegularExpression(QStringLiteral("(?i)\\bEXIT\\s+WHEN\\s+([^;]+);")),
                                  QStringLiteral("IF (\\1) THEN LEAVE %1; END IF;").arg(lbl));
                innerBody.replace(QRegularExpression(QStringLiteral("(?i)\\bEXIT\\s*;")),
                                  QStringLiteral("LEAVE %1;").arg(lbl));
                innerBody.replace(QRegularExpression(QStringLiteral("(?i)\\bCONTINUE\\s+WHEN\\s+([^;]+);")),
                                  QStringLiteral("IF (\\1) THEN %1 ITERATE %2; END IF;").arg(stepStmt, lbl));
                innerBody.replace(QRegularExpression(QStringLiteral("(?i)\\bCONTINUE\\s*;")),
                                  QStringLiteral("%1 ITERATE %2;").arg(stepStmt, lbl));
                replacement = reverse
                    ? QStringLiteral("SET %1 = %2;\n%5: WHILE %1 >= %3 DO\n%4\n%6\nEND WHILE %5;")
                          .arg(loopVar, highExpr, lowExpr, innerBody, lbl, stepStmt)
                    : QStringLiteral("SET %1 = %2;\n%5: WHILE %1 <= %3 DO\n%4\n%6\nEND WHILE %5;")
                          .arg(loopVar, lowExpr, highExpr, innerBody, lbl, stepStmt);
            } else {
                replacement = reverse
                    ? QStringLiteral("SET %1 = %2;\nWHILE %1 >= %3 DO\n%4\n%5\nEND WHILE;")
                          .arg(loopVar, highExpr, lowExpr, innerBody, stepStmt)
                    : QStringLiteral("SET %1 = %2;\nWHILE %1 <= %3 DO\n%4\n%5\nEND WHILE;")
                          .arg(loopVar, lowExpr, highExpr, innerBody, stepStmt);
            }

            work = applyEdits(tv.bytes, {{tv.sig[i].begin, tv.sig[stmtEnd].end, replacement.toUtf8()}});
            ++rewrittenCount;
            didOne = true;
            break;
        }
        if (!didOne)
            break;
    }
    return work;
}

struct CursorInfo {
    QString name;
    QStringList paramVars;
    QStringList selectCols;
    QString fromTable;
};

void extractCursorSelectMeta(const QString &selectSql, QStringList &outCols, QString &outTable) {
    outCols.clear();
    outTable.clear();
    static const QRegularExpression selFromRx(
        QStringLiteral("(?is)^\\s*SELECT\\s+(?:DISTINCT\\s+)?(.+?)\\s+FROM\\s+([A-Za-z0-9_.\"`\\[\\]]+)"));
    const auto m = selFromRx.match(selectSql);
    if (!m.hasMatch())
        return;
    outTable = m.captured(2).trimmed();
    outTable.remove(QLatin1Char('"'));
    outTable.remove(QLatin1Char('`'));
    const int tDot = outTable.lastIndexOf(QLatin1Char('.'));
    if (tDot >= 0) outTable = outTable.mid(tDot + 1);

    const QString colsRaw = m.captured(1);
    int d = 0;
    int start = 0;
    auto pushCol = [&](const QString &raw) {
        const QString t = raw.trimmed();
        if (t.isEmpty() || t == QLatin1String("*"))
            return;
        static const QRegularExpression aliasRx(QStringLiteral("(?i)(?:\\s+AS\\s+|\\s+)([A-Za-z_][A-Za-z0-9_]*)\\s*$"));
        const auto am = aliasRx.match(t);
        if (am.hasMatch()) {
            outCols.append(am.captured(1));
        } else {
            QString c = t;
            const int cDot = c.lastIndexOf(QLatin1Char('.'));
            if (cDot >= 0) c = c.mid(cDot + 1);
            c.remove(QLatin1Char('"'));
            c.remove(QLatin1Char('`'));
            if (QRegularExpression(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$")).match(c).hasMatch())
                outCols.append(c);
        }
    };
    for (int i = 0; i < colsRaw.size(); ++i) {
        if (colsRaw[i] == QLatin1Char('(')) ++d;
        else if (colsRaw[i] == QLatin1Char(')')) d = qMax(0, d - 1);
        else if (colsRaw[i] == QLatin1Char(',') && d == 0) {
            pushCol(colsRaw.mid(start, i - start));
            start = i + 1;
        }
    }
    pushCol(colsRaw.mid(start));
}

QString lookupColumnTypeForTarget(const QString &tableName, const QString &colName,
                                  DatabaseKind sourceKind, DatabaseKind targetKind,
                                  const migration_proc::ProceduralConversionContext *ctx) {
    if (ctx && !tableName.isEmpty()) {
        const QString tFold = tableName.toCaseFolded();
        const QString cFold = colName.toCaseFolded();
        const auto it = ctx->sourceColumnTypes.constFind(tFold);
        if (it != ctx->sourceColumnTypes.cend()) {
            const auto cit = it.value().constFind(cFold);
            if (cit != it.value().cend() && !cit.value().isEmpty())
                return mapTypeForTarget(cit.value(), sourceKind, targetKind);
        }
    }
    return QStringLiteral("VARCHAR(255)");
}

QString rewriteExplicitCursors(const QString &sql, DatabaseKind sourceKind, DatabaseKind targetKind,
                               const migration_proc::ProceduralConversionContext *ctx,
                               QStringList &extraVars, QStringList &extraCursors, QStringList &extraHandlers,
                               int &cursorCount, bool &strippedForUpdate, int &namedForCount) {
    cursorCount = 0;
    strippedForUpdate = false;
    namedForCount = 0;
    QHash<QString, CursorInfo> cursors;
    const TokView tv(sql, sourceKind);
    std::vector<ByteEdit> edits;

    for (size_t i = 0; i + 2 < tv.size(); ++i) {
        if (!tv.isWord(i, "CURSOR") || !tv.isIdentLike(i + 1))
            continue;
        const QString curName = tv.raw(i + 1);
        size_t k = i + 2;
        QHash<QString, QString> paramRename;
        QStringList paramVars;

        if (k < tv.size() && tv.isSymbol(k, "(")) {
            const size_t closeP = tv.skipParen(k);
            if (closeP >= tv.size())
                continue;
            const QString paramText = tv.sliceBytes(tv.sig[k].end, tv.sig[closeP].begin).trimmed();
            for (const QString &part : paramText.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                static const QRegularExpression pRx(
                    QStringLiteral("^\\s*([A-Za-z_][A-Za-z0-9_]*)\\s+(?:IN\\s+)?([A-Za-z0-9_.%]+(?:\\s*\\([^)]*\\))?)\\s*$"),
                    QRegularExpression::CaseInsensitiveOption);
                const auto pm = pRx.match(part.trimmed());
                if (!pm.hasMatch())
                    continue;
                const QString pName = pm.captured(1);
                const QString pVar = QStringLiteral("_q_cp_%1_%2").arg(curName, pName);
                const QString mappedType = mapTypeForTarget(pm.captured(2), sourceKind, targetKind);
                addUniqueDecl(extraVars, QStringLiteral("DECLARE %1 %2;").arg(pVar, mappedType));
                paramRename.insert(pName.toCaseFolded(), pVar);
                paramVars.append(pVar);
            }
            k = closeP + 1;
        }
        if (k >= tv.size() || !tv.isWord(k, "IS"))
            continue;
        size_t semi = k + 1;
        while (semi < tv.size() && !tv.isSymbol(semi, ";"))
            ++semi;
        if (semi >= tv.size())
            continue;
        QString selectSql = tv.sliceBytes(tv.sig[k].end, tv.sig[semi].begin).trimmed();
        if (selectSql.isEmpty())
            continue;
        static const QRegularExpression forUpdateRx(
            QStringLiteral("(?is)\\s+FOR\\s+UPDATE(?:\\s+OF\\s+[A-Za-z0-9_.,\"`\\s]+)?(?:\\s+NOWAIT|\\s+WAIT\\s+[0-9]+|\\s+SKIP\\s+LOCKED)?\\s*$"));
        if (forUpdateRx.match(selectSql).hasMatch()) {
            selectSql.remove(forUpdateRx);
            strippedForUpdate = true;
        }
        if (!paramRename.isEmpty())
            selectSql = replaceWordOutsideStrings(selectSql, sourceKind, paramRename);

        QStringList selCols;
        QString fromTbl;
        extractCursorSelectMeta(selectSql, selCols, fromTbl);

        extraCursors.append(QStringLiteral("DECLARE %1 CURSOR FOR %2;").arg(curName, selectSql));
        ensureNotFoundHandler(extraVars, extraHandlers);
        cursors.insert(curName.toCaseFolded(), {curName, paramVars, selCols, fromTbl});
        edits.push_back({tv.sig[i].begin, tv.sig[semi].end, {}});
        ++cursorCount;
        i = semi;
    }

    QString work = applyEdits(tv.bytes, std::move(edits));
    if (cursors.isEmpty())
        return work;

    // Rewrite OPEN cur[(args...)] to reset done var + bind param vars + OPEN cur
    const QString doneVar = ensureNotFoundHandler(extraVars, extraHandlers);
    const TokView tvOpen(work, sourceKind);
    std::vector<ByteEdit> openEdits;
    for (size_t i = 0; i + 1 < tvOpen.size(); ++i) {
        if (!tvOpen.isWord(i, "OPEN") || !tvOpen.isIdentLike(i + 1))
            continue;
        const auto it = cursors.constFind(tvOpen.raw(i + 1).toCaseFolded());
        if (it == cursors.cend())
            continue;
        QStringList stmts;
        stmts.append(QStringLiteral("SET %1 = 0;").arg(doneVar));
        size_t endIdx = i + 1;
        if (i + 2 < tvOpen.size() && tvOpen.isSymbol(i + 2, "(")) {
            const size_t closeP = tvOpen.skipParen(i + 2);
            if (closeP < tvOpen.size()) {
                const QString argText = tvOpen.sliceBytes(tvOpen.sig[i + 2].end, tvOpen.sig[closeP].begin).trimmed();
                QStringList args;
                int depth = 0;
                int start = 0;
                for (int c = 0; c < argText.size(); ++c) {
                    if (argText[c] == QLatin1Char('(')) ++depth;
                    else if (argText[c] == QLatin1Char(')')) depth = qMax(0, depth - 1);
                    else if (argText[c] == QLatin1Char(',') && depth == 0) {
                        args.append(argText.mid(start, c - start).trimmed());
                        start = c + 1;
                    }
                }
                if (!argText.mid(start).trimmed().isEmpty())
                    args.append(argText.mid(start).trimmed());
                for (int p = 0; p < it->paramVars.size() && p < args.size(); ++p)
                    stmts.append(QStringLiteral("SET %1 = %2;").arg(it->paramVars[p], args[p]));
                endIdx = closeP;
            }
        }
        stmts.append(QStringLiteral("OPEN %1;").arg(it->name));
        if (endIdx + 1 < tvOpen.size() && tvOpen.isSymbol(endIdx + 1, ";"))
            ++endIdx;
        openEdits.push_back({tvOpen.sig[i].begin, tvOpen.sig[endIdx].end, stmts.join(QLatin1Char(' ')).toUtf8()});
        i = endIdx;
    }
    work = applyEdits(tvOpen.bytes, std::move(openEdits));

    // Rewrite FOR rec IN named_cursor[(args)] LOOP ... END LOOP;
    for (int iter = 0; iter < 16; ++iter) {
        const TokView tvf(work, sourceKind);
        bool didOne = false;
        for (size_t i = 0; i + 4 < tvf.size(); ++i) {
            if (!tvf.isWord(i, "FOR") || !tvf.isIdentLike(i + 1) || !tvf.isWord(i + 2, "IN") || !tvf.isIdentLike(i + 3))
                continue;
            const auto cit = cursors.constFind(tvf.raw(i + 3).toCaseFolded());
            if (cit == cursors.cend() || cit->selectCols.isEmpty())
                continue;
            const QString recName = tvf.raw(i + 1);
            size_t loopKw = i + 4;
            QStringList bindArgs;
            if (loopKw < tvf.size() && tvf.isSymbol(loopKw, "(")) {
                const size_t cp = tvf.skipParen(loopKw);
                if (cp >= tvf.size())
                    continue;
                const QString argText = tvf.sliceBytes(tvf.sig[loopKw].end, tvf.sig[cp].begin).trimmed();
                for (const QString &a : argText.split(QLatin1Char(','), Qt::SkipEmptyParts))
                    bindArgs.append(a.trimmed());
                loopKw = cp + 1;
            }
            if (loopKw >= tvf.size() || !tvf.isWord(loopKw, "LOOP"))
                continue;
            int depth = 1;
            size_t endIdx = tvf.size();
            for (size_t j = loopKw + 1; j < tvf.size(); ++j) {
                if (tvf.isWord(j, "LOOP") && !(j > 0 && tvf.isWord(j - 1, "END"))) ++depth;
                else if (j + 1 < tvf.size() && tvf.isWord(j, "END") && tvf.isWord(j + 1, "LOOP")) {
                    if (--depth == 0) { endIdx = j + 1; break; }
                    ++j;
                }
            }
            if (endIdx == tvf.size())
                continue;
            size_t tailEnd = endIdx;
            if (tailEnd + 1 < tvf.size() && tvf.isSymbol(tailEnd + 1, ";")) ++tailEnd;

            QString inner = tvf.sliceBytes(tvf.sig[loopKw].end, tvf.sig[endIdx - 1].begin).trimmed();
            QStringList fetchVars;
            QHash<QString, QString> recFieldMap;
            for (const QString &col : cit->selectCols) {
                const QString fVar = QStringLiteral("_q_r_%1_%2").arg(recName, col);
                const QString fType = lookupColumnTypeForTarget(cit->fromTable, col, sourceKind, targetKind, ctx);
                addUniqueDecl(extraVars, QStringLiteral("DECLARE %1 %2;").arg(fVar, fType));
                fetchVars.append(fVar);
                recFieldMap.insert(col.toCaseFolded(), fVar);
            }
            // Replace rec.<col> outside strings/comments
            {
                const TokView itv(inner, sourceKind);
                std::vector<ByteEdit> rEdits;
                const QString recFold = recName.toCaseFolded();
                for (size_t r = 0; r + 2 < itv.size(); ++r) {
                    if (itv.isIdentLike(r) && itv.raw(r).toCaseFolded() == recFold &&
                        itv.isSymbol(r + 1, ".") && itv.isIdentLike(r + 2)) {
                        const auto fm = recFieldMap.constFind(itv.raw(r + 2).toCaseFolded());
                        if (fm != recFieldMap.cend()) {
                            rEdits.push_back({itv.sig[r].begin, itv.sig[r + 2].end, fm.value().toUtf8()});
                            r += 2;
                        }
                    }
                }
                inner = applyEdits(itv.bytes, std::move(rEdits));
            }
            const QString lbl = QStringLiteral("_q_cloop_%1").arg(++namedForCount);
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bEXIT\\s+WHEN\\s+([^;]+);")),
                          QStringLiteral("IF (\\1) THEN LEAVE %1; END IF;").arg(lbl));
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bEXIT\\s*;")), QStringLiteral("LEAVE %1;").arg(lbl));
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bCONTINUE\\s+WHEN\\s+([^;]+);")),
                          QStringLiteral("IF (\\1) THEN ITERATE %1; END IF;").arg(lbl));
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bCONTINUE\\s*;")), QStringLiteral("ITERATE %1;").arg(lbl));

            QStringList openStmts = {QStringLiteral("SET %1 = 0;").arg(doneVar)};
            for (int p = 0; p < cit->paramVars.size() && p < bindArgs.size(); ++p)
                openStmts.append(QStringLiteral("SET %1 = %2;").arg(cit->paramVars[p], bindArgs[p]));
            openStmts.append(QStringLiteral("OPEN %1;").arg(cit->name));
            const QString repl = QStringLiteral(
                "%1\n%2: LOOP\n  FETCH %3 INTO %4;\n  IF %5 = 1 THEN LEAVE %2; END IF;\n  %6\nEND LOOP %2;\nCLOSE %3;")
                .arg(openStmts.join(QLatin1Char(' ')), lbl, cit->name,
                     fetchVars.join(QStringLiteral(", ")), doneVar, inner);
            work = applyEdits(tvf.bytes, {{tvf.sig[i].begin, tvf.sig[tailEnd].end, repl.toUtf8()}});
            didOne = true;
            break;
        }
        if (!didOne)
            break;
    }
    return work;
}

QString rewriteLoopExitContinue(const QString &sql, DatabaseKind sourceKind,
                                QStringList &extraVars, QStringList &extraHandlers, int &loopCount) {
    loopCount = 0;
    QString work = sql;
    int seq = 0;
    for (int iter = 0; iter < 32; ++iter) {
        const TokView tv(work, sourceKind);
        bool didOne = false;
        for (size_t i = 0; i < tv.size(); ++i) {
            if (!tv.isWord(i, "LOOP"))
                continue;
            if (i > 0 && tv.isWord(i - 1, "END"))
                continue;
            // Skip already-labeled LOOP (preceded by ':')
            if (i > 0 && tv.isSymbol(i - 1, ":"))
                continue;
            // Skip FOR ... LOOP (already handled) or WHILE ... LOOP
            if (i > 0 && (tv.isWord(i - 1, "DO") || tv.isWord(i - 1, "WHILE")))
                continue;
            int depth = 1;
            size_t endIdx = tv.size();
            for (size_t j = i + 1; j < tv.size(); ++j) {
                if (tv.isWord(j, "LOOP") && !(j > 0 && tv.isWord(j - 1, "END")))
                    ++depth;
                else if (j + 1 < tv.size() && tv.isWord(j, "END") && tv.isWord(j + 1, "LOOP")) {
                    if (--depth == 0) {
                        endIdx = j + 1;
                        break;
                    }
                    ++j;
                }
            }
            if (endIdx == tv.size())
                continue;
            QString inner = tv.sliceBytes(tv.sig[i].end, tv.sig[endIdx - 1].begin).trimmed();
            const bool hasExitOrCont = inner.contains(QRegularExpression(QStringLiteral("(?i)\\b(?:EXIT|CONTINUE)\\b")));
            if (!hasExitOrCont)
                continue;
            const QString lbl = QStringLiteral("_q_loop_%1").arg(++seq);
            const QString doneVar = inner.contains(QRegularExpression(QStringLiteral("(?i)%\\s*(?:NOTFOUND|FOUND)\\b")))
                                        ? ensureNotFoundHandler(extraVars, extraHandlers)
                                        : QStringLiteral("_q_done");
            // Rewrite EXIT WHEN cur%NOTFOUND / cur%FOUND / EXIT WHEN cond / EXIT / CONTINUE WHEN cond / CONTINUE
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bEXIT\\s+WHEN\\s+[A-Za-z_][A-Za-z0-9_]*\\s*%\\s*NOTFOUND\\s*;")),
                          QStringLiteral("IF %1 = 1 THEN LEAVE %2; END IF;").arg(doneVar, lbl));
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bEXIT\\s+WHEN\\s+[A-Za-z_][A-Za-z0-9_]*\\s*%\\s*FOUND\\s*;")),
                          QStringLiteral("IF %1 = 0 THEN LEAVE %2; END IF;").arg(doneVar, lbl));
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bEXIT\\s+WHEN\\s+([^;]+);")),
                          QStringLiteral("IF (\\1) THEN LEAVE %1; END IF;").arg(lbl));
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bEXIT\\s*;")),
                          QStringLiteral("LEAVE %1;").arg(lbl));
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bCONTINUE\\s+WHEN\\s+([^;]+);")),
                          QStringLiteral("IF (\\1) THEN ITERATE %1; END IF;").arg(lbl));
            inner.replace(QRegularExpression(QStringLiteral("(?i)\\bCONTINUE\\s*;")),
                          QStringLiteral("ITERATE %1;").arg(lbl));

            size_t tailEnd = endIdx;
            if (tailEnd + 1 < tv.size() && tv.isSymbol(tailEnd + 1, ";"))
                ++tailEnd;
            const QString repl = QStringLiteral("%1: LOOP\n%2\nEND LOOP %1;").arg(lbl, inner);
            work = applyEdits(tv.bytes, {{tv.sig[i].begin, tv.sig[tailEnd].end, repl.toUtf8()}});
            ++loopCount;
            didOne = true;
            break;
        }
        if (!didOne)
            break;
    }
    return work;
}

QString rewriteNoDataFoundException(const QString &sql, QStringList &extraVars, QStringList &extraHandlers, bool &changed) {
    changed = false;
    // Scope tightly to the nearest EXCEPTION ... WHEN NO_DATA_FOUND THEN <stmt>; stopping at next WHEN or END;
    static const QRegularExpression ndfRx(
        QStringLiteral("(?is)\\bWHEN\\s+NO_DATA_FOUND\\s+THEN\\s+([^;]+;|NULL\\s*;)"));
    const auto m = ndfRx.match(sql);
    if (!m.hasMatch())
        return sql;
    const int ndfPos = m.capturedStart();
    // Locate enclosing BEGIN ... EXCEPTION before ndfPos so we ONLY wrap SELECT ... INTO in the SAME block.
    int excPos = sql.lastIndexOf(QRegularExpression(QStringLiteral("(?i)\\bEXCEPTION\\b")), ndfPos);
    int blockBegin = (excPos > 0) ? sql.lastIndexOf(QRegularExpression(QStringLiteral("(?i)\\bBEGIN\\b")), excPos) : -1;
    if (excPos < 0 || blockBegin < 0)
        return sql;

    QString handlerBody = m.captured(1).trimmed();
    if (!handlerBody.endsWith(QLatin1Char(';')))
        handlerBody += QLatin1Char(';');
    if (handlerBody.compare(QStringLiteral("NULL;"), Qt::CaseInsensitive) == 0)
        handlerBody = QStringLiteral("BEGIN END;");
    const QString doneVar = ensureNotFoundHandler(extraVars, extraHandlers);

    QString before = sql.left(excPos);
    const QString mid = sql.mid(excPos, ndfPos - excPos);
    QString after = sql.mid(m.capturedEnd());
    const QString prefix = before.left(blockBegin);
    QString blockBody = before.mid(blockBegin);

    static const QRegularExpression selIntoRx(QStringLiteral("(?is)(\\bSELECT\\b[^;]*?\\bINTO\\b[^;]*;)"));
    blockBody.replace(selIntoRx, QStringLiteral("SET %1 = 0; \\1 IF %1 = 1 THEN %2 END IF;").arg(doneVar, handlerBody));

    QString tail = mid + after;
    static const QRegularExpression emptyExcRx(QStringLiteral("(?is)\\bEXCEPTION\\s*(?=\\bEND\\b)"));
    tail.remove(emptyExcRx);
    changed = true;
    return prefix + blockBody + tail;
}

QString rewriteAddMonthsToDateAdd(const QString &sql, DatabaseKind sourceKind, bool &changed) {
    changed = false;
    const TokView tv(sql, sourceKind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 1 < tv.size(); ++i) {
        if (!tv.isWord(i, "ADD_MONTHS") || !tv.isSymbol(i + 1, "("))
            continue;
        const size_t cp = tv.skipParen(i + 1);
        if (cp >= tv.size())
            continue;
        int d = 0;
        size_t comma = tv.size();
        for (size_t k = i + 2; k < cp; ++k) {
            if (tv.isSymbol(k, "(")) ++d;
            else if (tv.isSymbol(k, ")") && d > 0) --d;
            else if (d == 0 && tv.isSymbol(k, ",")) { comma = k; break; }
        }
        if (comma >= cp)
            continue;
        const QString dtExpr = tv.sliceBytes(tv.sig[i + 1].end, tv.sig[comma].begin).trimmed();
        const QString moExpr = tv.sliceBytes(tv.sig[comma].end, tv.sig[cp].begin).trimmed();
        const QString repl = QStringLiteral("DATE_ADD(%1, INTERVAL (%2) MONTH)").arg(dtExpr, moExpr);
        edits.push_back({tv.sig[i].begin, tv.sig[cp].end, repl.toUtf8()});
        changed = true;
        i = cp;
    }
    return applyEdits(tv.bytes, std::move(edits));
}

QString hoistInnerDeclareIntoPlPgSql(const QString &body, bool &changed) {
    changed = false;
    static const QRegularExpression beginRx(QStringLiteral("(?i)\\bBEGIN\\b"));
    const auto bm = beginRx.match(body);
    if (!bm.hasMatch())
        return body;
    const QString beforeBegin = body.left(bm.capturedStart()).trimmed();
    QString afterBegin = body.mid(bm.capturedEnd());

    QStringList hoisted;
    static const QRegularExpression declLineRx(
        QStringLiteral("(?im)^[ \\t]*DECLARE\\s+([^;]+);[ \\t]*\\r?\\n?"));
    int lastOffset = 0;
    QString cleanedAfter;
    auto it = declLineRx.globalMatch(afterBegin);
    while (it.hasNext()) {
        const auto m = it.next();
        QString inner = m.captured(1).trimmed();
        if (inner.contains(QRegularExpression(QStringLiteral("(?i)\\b(?:CURSOR|HANDLER|CONDITION)\\b"))))
            continue;
        inner.replace(QRegularExpression(QStringLiteral("(?i)\\bDEFAULT\\b")), QStringLiteral(":="));
        hoisted.append(inner + QLatin1Char(';'));
        cleanedAfter.append(afterBegin.mid(lastOffset, m.capturedStart() - lastOffset));
        lastOffset = m.capturedEnd();
        changed = true;
    }
    if (!changed)
        return body;
    cleanedAfter.append(afterBegin.mid(lastOffset));
    QString header = beforeBegin;
    if (!header.contains(QRegularExpression(QStringLiteral("(?i)\\bDECLARE\\b"))))
        header = header.isEmpty() ? QStringLiteral("DECLARE") : (header + QStringLiteral("\nDECLARE"));
    return header + QStringLiteral("\n  ") + hoisted.join(QStringLiteral("\n  ")) +
           QStringLiteral("\nBEGIN") + cleanedAfter;
}

} // namespace

QString lowerControlFlowAndCursorsForSqlPsm(const QString &body,
                                            MigrationObjectKind kind,
                                            DatabaseKind sourceKind,
                                            DatabaseKind targetKind,
                                            const migration_proc::ProceduralConversionContext *ctx,
                                            QStringList &extraVars,
                                            QStringList &extraCursors,
                                            QStringList &extraHandlers,
                                            QStringList &notes,
                                            DdlConversionStatus &status) {
    Q_UNUSED(kind);
    Q_UNUSED(ctx);
    if (body.trimmed().isEmpty() || sourceKind == targetKind)
        return body;
    const auto srcCaps = migration_caps::capabilitiesFor(sourceKind);
    const auto dstCaps = migration_caps::capabilitiesFor(targetKind);
    if (!dstCaps.usesSqlPsmProceduralFamily)
        return body;

    QString work = body;

    // 1. T-SQL source pre-normalization
    if (srcCaps.usesTsqlProceduralFamily) {
        bool tsqlChanged = false;
        work = rewriteTsqlDeclarationsAndVars(work, targetKind, extraVars, tsqlChanged);
        bool tryChanged = false;
        work = rewriteTsqlTryCatch(work, targetKind, &extraHandlers, tryChanged);
        if (tryChanged) {
            addUniqueNote(notes, QStringLiteral("已将 T-SQL TRY/CATCH 映射为 SQL-PSM EXIT HANDLER FOR SQLEXCEPTION，请核验异常恢复边界"));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
        bool ifChanged = false;
        work = rewriteIfBeginEndBlocks(work, K::SQLServer, ifChanged);
        const QString beforeFns = work;
        work = rewriteCallNamesOutsideStrings(work, K::SQLServer, {
            {QStringLiteral("ISNULL"), QStringLiteral("IFNULL")},
            {QStringLiteral("GETDATE"), QStringLiteral("CURRENT_TIMESTAMP")},
            {QStringLiteral("LEN"), QStringLiteral("CHAR_LENGTH")},
        });
        if (tsqlChanged || ifChanged || work != beforeFns) {
            addUniqueNote(notes, QStringLiteral("已将 T-SQL 变量声明、条件块及常用标量函数降级为 SQL-PSM 语法"));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }

    // 2. ROWNUM pagination -> LIMIT
    bool rownumChanged = false;
    work = rewriteRownumToLimit(work, sourceKind, rownumChanged);
    if (rownumChanged) {
        addUniqueNote(notes, QStringLiteral("已将 ROWNUM 分页条件改写为目标库 LIMIT 语法，请核验排序稳定性"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    // 3. DBMS_OUTPUT.PUT_LINE -> local debug variable
    bool dbgChanged = false;
    work = rewriteDbmsOutput(work, sourceKind, false, &extraVars, dbgChanged);
    if (dbgChanged) {
        addUniqueNote(notes, QStringLiteral("已将 DBMS_OUTPUT.PUT_LINE 调试输出降级为局部变量赋值 _q_dbg"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    // 4. Numeric FOR i IN [REVERSE] a..b LOOP
    int numForCount = 0;
    work = rewriteNumericForLoops(work, sourceKind, extraVars, numForCount);
    if (numForCount > 0) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("已将 %1 处数值型 FOR ... IN ... LOOP 改写为 SQL-PSM WHILE 循环")).arg(numForCount));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    // 5. Explicit (including parameterized) CURSOR declarations, OPEN, and FOR rec IN cur LOOP
    int cursorCount = 0;
    bool strippedForUpdate = false;
    int namedForCount = 0;
    work = rewriteExplicitCursors(work, sourceKind, targetKind, ctx, extraVars, extraCursors, extraHandlers,
                                  cursorCount, strippedForUpdate, namedForCount);
    if (cursorCount > 0) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("已将 %1 处显式/带参 CURSOR 声明与 OPEN 调用降级为 SQL-PSM 游标结构")).arg(cursorCount));
        escalateStatus(status, DdlConversionStatus::Warning);
    }
    if (strippedForUpdate) {
        addUniqueNote(notes, QStringLiteral("目标库游标为只读，已移除 CURSOR 中的 FOR UPDATE/NOWAIT 子句，请核验并发锁语义"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }
    if (namedForCount > 0) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("已将 %1 处命名游标 FOR ... IN cur LOOP 展开为 SQL-PSM OPEN/FETCH/LOOP/CLOSE 结构")).arg(namedForCount));
        escalateStatus(status, DdlConversionStatus::Warning);
    }
    bool addMoChanged = false;
    work = rewriteAddMonthsToDateAdd(work, sourceKind, addMoChanged);
    if (addMoChanged) {
        addUniqueNote(notes, QStringLiteral("已将 ADD_MONTHS 改写为 SQL-PSM DATE_ADD(..., INTERVAL ... MONTH)"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    // 6. Plain LOOP / EXIT [WHEN] / CONTINUE [WHEN] (including c%NOTFOUND / c%FOUND)
    int loopCount = 0;
    work = rewriteLoopExitContinue(work, sourceKind, extraVars, extraHandlers, loopCount);
    if (loopCount > 0) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("已为 %1 处 LOOP 块补全标签并将 EXIT/CONTINUE 改写为 LEAVE/ITERATE")).arg(loopCount));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    // 7. EXCEPTION WHEN NO_DATA_FOUND
    bool ndfChanged = false;
    work = rewriteNoDataFoundException(work, extraVars, extraHandlers, ndfChanged);
    if (ndfChanged) {
        addUniqueNote(notes, QStringLiteral("已将 EXCEPTION WHEN NO_DATA_FOUND 降级为 SQL-PSM NOT FOUND 状态位检查"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    return work;
}

QString lowerProceduralBodyForPlPgSql(const QString &body,
                                      MigrationObjectKind kind,
                                      DatabaseKind sourceKind,
                                      DatabaseKind targetKind,
                                      const migration_proc::ProceduralConversionContext *ctx,
                                      QStringList &notes,
                                      DdlConversionStatus &status) {
    Q_UNUSED(ctx);
    if (body.trimmed().isEmpty() || sourceKind == targetKind)
        return body;
    const auto srcCaps = migration_caps::capabilitiesFor(sourceKind);
    const auto dstCaps = migration_caps::capabilitiesFor(targetKind);
    if (!dstCaps.usesPlPgSqlProceduralFamily)
        return body;

    QString work = body;
    bool lowered = false;

    if (srcCaps.usesPlSqlProceduralFamily) {
        const QString before = work;
        work = rewriteCallNamesOutsideStrings(work, sourceKind, {
            {QStringLiteral("NVL"), QStringLiteral("COALESCE")},
        });
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bSYSDATE\\b")), QStringLiteral("CURRENT_TIMESTAMP"));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bSYSTIMESTAMP\\b")), QStringLiteral("CURRENT_TIMESTAMP"));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bDBMS_LOB\\s*\\.\\s*GETLENGTH\\s*\\(")), QStringLiteral("LENGTH("));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\s+FROM\\s+DUAL\\b")), QString{});
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bSYS_CONTEXT\\s*\\(\\s*'USERENV'\\s*,\\s*'SESSION_USER'\\s*\\)")),
                     QStringLiteral("CURRENT_USER"));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\b(VARCHAR2|NVARCHAR2)\\b")), QStringLiteral("VARCHAR"));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\b(CLOB|NCLOB)\\b")), QStringLiteral("TEXT"));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bBLOB\\b")), QStringLiteral("BYTEA"));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\b(PLS_INTEGER|BINARY_INTEGER)\\b")), QStringLiteral("INTEGER"));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bNUMBER\\b")), QStringLiteral("NUMERIC"));
        static const QRegularExpression listaggRx(
            QStringLiteral("(?i)\\bLISTAGG\\s*\\(\\s*([^,()]+?)\\s*,\\s*('(?:''|[^'])*')\\s*\\)\\s*WITHIN\\s+GROUP\\s*\\(\\s*ORDER\\s+BY\\s+([^)]+)\\)"));
        work.replace(listaggRx, QStringLiteral("STRING_AGG(CAST(\\1 AS TEXT), \\2 ORDER BY \\3)"));
        bool dbg = false;
        work = rewriteDbmsOutput(work, sourceKind, true, nullptr, dbg);
        static const QRegularExpression raeRx(
            QStringLiteral("(?i)\\bRAISE_APPLICATION_ERROR\\s*\\(\\s*[^,]+\\s*,\\s*([^;]+?)\\s*\\)\\s*;"));
        if (raeRx.match(work).hasMatch()) {
            work.replace(raeRx, QStringLiteral("RAISE EXCEPTION '%', \\1;"));
            addUniqueNote(notes, QStringLiteral("已将 RAISE_APPLICATION_ERROR 改写为 PL/pgSQL RAISE EXCEPTION（自定义错误码未保留）"));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
        bool rn = false;
        work = rewriteRownumToLimit(work, sourceKind, rn);
        if (kind == MigrationObjectKind::Trigger) {
            work.replace(QRegularExpression(QStringLiteral("(?i)\\bINSERTING\\b")), QStringLiteral("(TG_OP = 'INSERT')"));
            work.replace(QRegularExpression(QStringLiteral("(?i)\\bUPDATING\\b")), QStringLiteral("(TG_OP = 'UPDATE')"));
            work.replace(QRegularExpression(QStringLiteral("(?i)\\bDELETING\\b")), QStringLiteral("(TG_OP = 'DELETE')"));
            work.replace(QRegularExpression(QStringLiteral("(?i):\\s*(NEW|OLD)\\s*\\.")), QStringLiteral("\\1."));
        }
        if (work.contains(QRegularExpression(QStringLiteral("(?i)\\bPRAGMA\\s+AUTONOMOUS_TRANSACTION\\b")))) {
            addUniqueNote(notes, QStringLiteral("目标库 PL/pgSQL 不支持 PRAGMA AUTONOMOUS_TRANSACTION，需改为 dblink 或独立事务服务"));
            escalateStatus(status, DdlConversionStatus::ManualRequired);
        }
        lowered = (work != before) || dbg || rn;
    } else if (srcCaps.usesSqlPsmProceduralFamily) {
        const QString before = work;
        bool hoisted = false;
        work = hoistInnerDeclareIntoPlPgSql(work, hoisted);
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bELSEIF\\b")), QStringLiteral("ELSIF"));
        work = rewriteCallNamesOutsideStrings(work, sourceKind, {
            {QStringLiteral("IFNULL"), QStringLiteral("COALESCE")},
        });
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bLEAVE\\b")), QStringLiteral("EXIT"));
        work.replace(QRegularExpression(QStringLiteral("(?i)\\bITERATE\\b")), QStringLiteral("CONTINUE"));
        work.replace(QRegularExpression(QStringLiteral("(?im)^([ \\t]*)SET\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*=\\s*([^;]+);")),
                     QStringLiteral("\\1\\2 := \\3;"));
        static const QRegularExpression sigRx(
            QStringLiteral("(?i)\\bSIGNAL\\s+SQLSTATE\\s+('[^']+')\\s+SET\\s+MESSAGE_TEXT\\s*=\\s*([^;]+);"));
        work.replace(sigRx, QStringLiteral("RAISE EXCEPTION '%', \\2 USING ERRCODE = \\1;"));
        lowered = hoisted || (work != before);
    } else if (srcCaps.usesTsqlProceduralFamily) {
        QStringList hoistedVars;
        bool tsqlChanged = false;
        work = rewriteTsqlDeclarationsAndVars(work, targetKind, hoistedVars, tsqlChanged);
        bool tryChanged = false;
        work = rewriteTsqlTryCatch(work, targetKind, nullptr, tryChanged);
        bool ifChanged = false;
        work = rewriteIfBeginEndBlocks(work, K::SQLServer, ifChanged);
        const QString before = work;
        work = rewriteCallNamesOutsideStrings(work, K::SQLServer, {
            {QStringLiteral("ISNULL"), QStringLiteral("COALESCE")},
            {QStringLiteral("GETDATE"), QStringLiteral("CURRENT_TIMESTAMP")},
            {QStringLiteral("LEN"), QStringLiteral("LENGTH")},
            {QStringLiteral("NEWID"), QStringLiteral("gen_random_uuid")},
        });
        static const QRegularExpression topRx(QStringLiteral("(?is)(\\bSELECT\\b)\\s+TOP\\s*(?:\\(\\s*([^)]+)\\s*\\)|([0-9]+))\\s+([^;]+?)(;)"));
        work.replace(topRx, QStringLiteral("\\1 \\4 LIMIT \\2\\3;"));
        static const QRegularExpression raiseRx(QStringLiteral("(?i)\\bRAISERROR\\s*\\(\\s*([^,)]+)[^;]*;"));
        work.replace(raiseRx, QStringLiteral("RAISE EXCEPTION '%', \\1;"));
        static const QRegularExpression throwRx(QStringLiteral("(?i)\\bTHROW\\s+[0-9]+\\s*,\\s*([^,]+)\\s*,\\s*[0-9]+\\s*;"));
        work.replace(throwRx, QStringLiteral("RAISE EXCEPTION '%', \\1;"));
        work.replace(QRegularExpression(QStringLiteral("(?im)^([ \\t]*)SET\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*=\\s*([^;]+);")),
                     QStringLiteral("\\1\\2 := \\3;"));
        if (!hoistedVars.isEmpty()) {
            const QString declBlock = QStringLiteral("DECLARE\n  ") + hoistedVars.join(QStringLiteral("\n  ")) + QLatin1Char('\n');
            if (!work.trimmed().startsWith(QStringLiteral("BEGIN"), Qt::CaseInsensitive))
                work = declBlock + QStringLiteral("BEGIN\n") + work + QStringLiteral("\nEND;");
            else
                work = declBlock + work;
        }
        lowered = tsqlChanged || tryChanged || ifChanged || (work != before);
    }

    if (lowered) {
        addUniqueNote(notes, QStringLiteral("已通过语义降级将过程体转换为目标 PL/pgSQL 语法，请在目标库编译验证"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }
    return work;
}

QString hoistComplexSignalExpressionsForSqlPsm(const QString &body,
                                               DatabaseKind targetKind,
                                               QStringList &extraVars) {
    if (!body.contains(QLatin1String("SIGNAL"), Qt::CaseInsensitive))
        return body;

    const TokView tv(body, targetKind);
    std::vector<ByteEdit> edits;

    for (size_t i = 0; i < tv.size(); ++i) {
        if (!tv.isWord(i, "SIGNAL"))
            continue;

        // Find SET and statement-ending ';' at paren depth 0.
        size_t setIdx = tv.size();
        size_t stmtEnd = tv.size();
        int depth = 0;
        for (size_t k = i + 1; k < tv.size(); ++k) {
            if (tv.isSymbol(k, "(")) {
                ++depth;
            } else if (tv.isSymbol(k, ")") && depth > 0) {
                --depth;
            } else if (depth == 0) {
                if (setIdx == tv.size() && tv.isWord(k, "SET"))
                    setIdx = k;
                if (tv.isSymbol(k, ";")) {
                    stmtEnd = k;
                    break;
                }
            }
        }
        if (stmtEnd >= tv.size())
            break;
        if (setIdx >= stmtEnd) {
            i = stmtEnd;
            continue;
        }

        // Scan SET items for MESSAGE_TEXT = <expr>
        size_t k = setIdx + 1;
        while (k < stmtEnd) {
            if (tv.isWord(k, "MESSAGE_TEXT") && k + 1 < stmtEnd && tv.isSymbol(k + 1, "=")) {
                const size_t valStart = k + 2;
                size_t valEnd = valStart;
                int vDepth = 0;
                while (valEnd < stmtEnd) {
                    if (tv.isSymbol(valEnd, "(")) {
                        ++vDepth;
                    } else if (tv.isSymbol(valEnd, ")") && vDepth > 0) {
                        --vDepth;
                    } else if (vDepth == 0 && tv.isSymbol(valEnd, ",")) {
                        break;
                    }
                    ++valEnd;
                }
                if (valStart < valEnd) {
                    const bool isSimpleSingle =
                        (valEnd == valStart + 1) &&
                        (tv.sig[valStart].kind == sql::TokenKind::String ||
                         tv.sig[valStart].kind == sql::TokenKind::Number ||
                         (tv.isIdentLike(valStart) && !tv.isWord(valStart, "NULL")));
                    const bool isSimpleUserVar =
                        (valEnd == valStart + 2) &&
                        tv.isSymbol(valStart, "@") &&
                        tv.isIdentLike(valStart + 1);
                    if (!isSimpleSingle && !isSimpleUserVar) {
                        const QString exprText =
                            tv.sliceBytes(tv.sig[valStart].begin, tv.sig[valEnd - 1].end).trimmed();
                        if (!exprText.isEmpty()) {
                            addUniqueDecl(extraVars, QStringLiteral("DECLARE _q_err_msg VARCHAR(128);"));
                            edits.push_back({
                                tv.sig[i].begin,
                                tv.sig[i].begin,
                                QStringLiteral("SET _q_err_msg = LEFT(COALESCE(%1, ''), 128); ")
                                    .arg(exprText)
                                    .toUtf8()});
                            edits.push_back({
                                tv.sig[valStart].begin,
                                tv.sig[valEnd - 1].end,
                                QByteArray("_q_err_msg")});
                        }
                    }
                }
                k = valEnd;
            }
            ++k;
        }
        i = stmtEnd;
    }

    return applyEdits(tv.bytes, std::move(edits));
}

} // namespace migration_proc_ctrl
} // namespace quesail
