// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "migration_procedural_lower.hpp"

#include "migration_dialect_caps.hpp"
#include "migration_procedural_control.hpp"
#include "migration_sequence_emulation.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/types.hpp"

#include <QSet>
#include <algorithm>
#include <vector>

namespace quesail {
namespace migration_proc {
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
        return i < sig.size() && sig[i].kind == sql::TokenKind::Word && upper(i) == QLatin1String(kw);
    }

    bool isSymbol(size_t i, const char *sym) const {
        return i < sig.size() && sig[i].kind == sql::TokenKind::Symbol && raw(i) == QLatin1String(sym);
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
        const size_t clamped = std::min(endByte, static_cast<size_t>(bytes.size()));
        return QString::fromUtf8(bytes.constData() + beginByte, static_cast<int>(clamped - beginByte));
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

QString lookupSourceColumnType(const ProceduralConversionContext *ctx,
                               const QString &schema,
                               const QString &table,
                               const QString &col) {
    if (!ctx || table.trimmed().isEmpty() || col.trimmed().isEmpty())
        return {};
    const QString colKey = col.trimmed().toCaseFolded();
    if (!schema.trimmed().isEmpty()) {
        const QString qualKey = schema.trimmed().toCaseFolded() + QLatin1Char('.') + table.trimmed().toCaseFolded();
        const auto it = ctx->sourceColumnTypes.constFind(qualKey);
        if (it != ctx->sourceColumnTypes.cend()) {
            const auto cit = it.value().constFind(colKey);
            if (cit != it.value().cend())
                return cit.value();
        }
    }
    const auto it = ctx->sourceColumnTypes.constFind(table.trimmed().toCaseFolded());
    if (it != ctx->sourceColumnTypes.cend()) {
        const auto cit = it.value().constFind(colKey);
        if (cit != it.value().cend())
            return cit.value();
    }
    return {};
}

// Rebuilds the outermost BEGIN ... END; keeping MySQL/SQL-PSM declaration order:
//   1) variable DECLAREs
//   2) CURSOR DECLAREs
//   3) HANDLER DECLAREs
//   4) executable body
QString insertOrderedDeclarationsIntoBegin(const QString &body,
                                           const QStringList &extraVars,
                                           const QStringList &extraCursors,
                                           const QStringList &extraHandlers,
                                           DatabaseKind targetKind) {
    if (extraVars.isEmpty() && extraCursors.isEmpty() && extraHandlers.isEmpty())
        return body;
    const QString trimmed = body.trimmed();
    const TokView tv(trimmed, targetKind);
    if (tv.empty() || !tv.isWord(0, "BEGIN"))
        return trimmed;

    int blockDepth = 1;
    size_t endIdx = tv.size();
    for (size_t i = 1; i < tv.size(); ++i) {
        if (tv.isWord(i, "BEGIN") || tv.isWord(i, "CASE"))
            ++blockDepth;
        else if (tv.isWord(i, "IF") && !(i > 0 && tv.isWord(i - 1, "END")))
            ++blockDepth;
        else if (tv.isWord(i, "LOOP") && !(i > 0 && tv.isWord(i - 1, "END")))
            ++blockDepth;
        else if (tv.isWord(i, "END")) {
            if (i + 1 < tv.size() && (tv.isWord(i + 1, "IF") || tv.isWord(i + 1, "LOOP")))
                ++i;
            if (--blockDepth == 0) {
                endIdx = i;
                break;
            }
        }
    }
    if (endIdx >= tv.size())
        return trimmed;

    QStringList vars;
    QStringList cursors;
    QStringList handlers;
    size_t cursor = 1;
    size_t execStartIdx = 1;
    while (cursor < endIdx && tv.isWord(cursor, "DECLARE")) {
        const size_t declStartByte = tv.sig[cursor].begin;
        int nestedDepth = 0;
        bool isHandler = false;
        bool isCursor = false;
        bool foundSemi = false;
        ++cursor;
        while (cursor < endIdx) {
            if (nestedDepth == 0) {
                if (tv.isWord(cursor, "HANDLER"))
                    isHandler = true;
                else if (tv.isWord(cursor, "CURSOR"))
                    isCursor = true;
            }
            if (tv.isWord(cursor, "BEGIN") || tv.isWord(cursor, "CASE"))
                ++nestedDepth;
            else if (tv.isWord(cursor, "IF") && !(cursor > 0 && tv.isWord(cursor - 1, "END")))
                ++nestedDepth;
            else if (tv.isWord(cursor, "LOOP") && !(cursor > 0 && tv.isWord(cursor - 1, "END")))
                ++nestedDepth;
            else if (tv.isWord(cursor, "END")) {
                if (cursor + 1 < endIdx && (tv.isWord(cursor + 1, "IF") || tv.isWord(cursor + 1, "LOOP"))) {
                    if (nestedDepth > 0)
                        --nestedDepth;
                    ++cursor;
                } else if (nestedDepth > 0) {
                    --nestedDepth;
                }
            } else if (tv.isSymbol(cursor, ";") && nestedDepth == 0) {
                const QString declText = tv.sliceBytes(declStartByte, tv.sig[cursor].end).trimmed();
                if (isHandler)
                    handlers.append(declText);
                else if (isCursor)
                    cursors.append(declText);
                else
                    vars.append(declText);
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

    for (const QString &v : extraVars) {
        if (!vars.contains(v))
            vars.append(v);
    }
    for (const QString &c : extraCursors) {
        if (!cursors.contains(c))
            cursors.append(c);
    }
    for (const QString &h : extraHandlers) {
        if (!handlers.contains(h))
            handlers.append(h);
    }

    QStringList sections;
    for (const QString &v : vars)
        sections.append(QStringLiteral("  ") + v);
    for (const QString &c : cursors)
        sections.append(QStringLiteral("  ") + c);
    for (const QString &h : handlers)
        sections.append(QStringLiteral("  ") + h);

    const QString execBody = (execStartIdx < endIdx)
                                 ? tv.sliceBytes(tv.sig[execStartIdx].begin, tv.sig[endIdx].begin).trimmed()
                                 : QString{};
    const QString tail = tv.sliceBytes(tv.sig[endIdx].begin, static_cast<size_t>(tv.bytes.size())).trimmed();
    const QString finalTail = tail.endsWith(QLatin1Char(';')) ? tail : (tail + QLatin1Char(';'));

    QString out = QStringLiteral("BEGIN\n") + sections.join(QLatin1Char('\n'));
    if (!execBody.isEmpty())
        out += QLatin1Char('\n') + QStringLiteral("  ") + execBody;
    out += QLatin1Char('\n') + finalTail;
    return out;
}

// Pass 1: Constant-fold INSERTING / UPDATING / DELETING branches inside IF ... END IF;
QString foldTriggerEventPredicates(const QString &body,
                                   const QString &activeEvent,
                                   DatabaseKind sourceKind,
                                   bool &changed) {
    changed = false;
    const QString ev = activeEvent.trimmed().toUpper();
    if (ev != QLatin1String("INSERT") && ev != QLatin1String("UPDATE") && ev != QLatin1String("DELETE"))
        return body;

    auto evalPred = [&](const TokView &tv, size_t start, size_t end, bool &valOut) -> bool {
        while (start + 1 < end && tv.isSymbol(start, "(") && tv.skipParen(start) == end - 1) {
            ++start;
            --end;
        }
        bool negate = false;
        while (start < end && tv.isWord(start, "NOT")) {
            negate = !negate;
            ++start;
        }
        if (start + 1 != end || tv.sig[start].kind != sql::TokenKind::Word)
            return false;
        const QString w = tv.upper(start);
        bool rawVal = false;
        if (w == QLatin1String("INSERTING"))
            rawVal = (ev == QLatin1String("INSERT"));
        else if (w == QLatin1String("UPDATING"))
            rawVal = (ev == QLatin1String("UPDATE"));
        else if (w == QLatin1String("DELETING"))
            rawVal = (ev == QLatin1String("DELETE"));
        else
            return false;
        valOut = negate ? !rawVal : rawVal;
        return true;
    };

    QString work = body;
    for (int iter = 0; iter < 16; ++iter) {
        const TokView tv(work, sourceKind);
        bool didFold = false;
        for (size_t i = 0; i < tv.size(); ++i) {
            if (!tv.isWord(i, "IF") || (i > 0 && tv.isWord(i - 1, "END")))
                continue;
            // Find matching THEN for this IF
            size_t thenIdx = tv.size();
            int pDepth = 0;
            for (size_t k = i + 1; k < tv.size(); ++k) {
                if (tv.isSymbol(k, "(")) ++pDepth;
                else if (tv.isSymbol(k, ")") && pDepth > 0) --pDepth;
                else if (pDepth == 0 && tv.isWord(k, "THEN")) { thenIdx = k; break; }
                else if (pDepth == 0 && tv.isSymbol(k, ";")) break;
            }
            if (thenIdx >= tv.size())
                continue;

            bool condVal = false;
            if (!evalPred(tv, i + 1, thenIdx, condVal))
                continue;

            struct Branch {
                bool hasCond = false;
                bool condVal = false;
                size_t bodyStart = 0;
                size_t bodyEnd = 0;
            };
            QVector<Branch> branches;
            Branch first{true, condVal, thenIdx + 1, tv.size()};
            bool allCondsKnown = true;
            int depth = 1;
            size_t k = thenIdx + 1;
            size_t endIfEndByte = 0;
            bool foundEndIf = false;
            Branch *cur = nullptr;
            branches.push_back(first);
            cur = &branches.back();

            while (k < tv.size()) {
                if (tv.isWord(k, "BEGIN") || tv.isWord(k, "CASE")) {
                    ++depth;
                } else if (tv.isWord(k, "IF")) {
                    if (!(k > 0 && tv.isWord(k - 1, "END")))
                        ++depth;
                } else if (tv.isWord(k, "LOOP")) {
                    if (!(k > 0 && tv.isWord(k - 1, "END")))
                        ++depth;
                } else if (tv.isWord(k, "END")) {
                    if (k + 1 < tv.size() && tv.isWord(k + 1, "IF")) {
                        if (depth == 1) {
                            cur->bodyEnd = tv.sig[k].begin;
                            endIfEndByte = tv.sig[k + 1].end;
                            if (k + 2 < tv.size() && tv.isSymbol(k + 2, ";"))
                                endIfEndByte = tv.sig[k + 2].end;
                            foundEndIf = true;
                            break;
                        }
                        --depth;
                        ++k;
                    } else if (k + 1 < tv.size() && tv.isWord(k + 1, "LOOP")) {
                        --depth;
                        ++k;
                    } else {
                        --depth;
                    }
                } else if (depth == 1 && (tv.isWord(k, "ELSIF") || tv.isWord(k, "ELSEIF"))) {
                    cur->bodyEnd = tv.sig[k].begin;
                    size_t nextThen = tv.size();
                    int epDepth = 0;
                    for (size_t e = k + 1; e < tv.size(); ++e) {
                        if (tv.isSymbol(e, "(")) ++epDepth;
                        else if (tv.isSymbol(e, ")") && epDepth > 0) --epDepth;
                        else if (epDepth == 0 && tv.isWord(e, "THEN")) { nextThen = e; break; }
                    }
                    bool bVal = false;
                    if (nextThen >= tv.size() || !evalPred(tv, k + 1, nextThen, bVal)) {
                        allCondsKnown = false;
                        break;
                    }
                    branches.push_back({true, bVal, nextThen + 1, tv.size()});
                    cur = &branches.back();
                    k = nextThen;
                } else if (depth == 1 && tv.isWord(k, "ELSE")) {
                    cur->bodyEnd = tv.sig[k].begin;
                    branches.push_back({false, true, k + 1, tv.size()});
                    cur = &branches.back();
                }
                ++k;
            }

            if (!foundEndIf || !allCondsKnown)
                continue;

            QString replacement;
            for (const auto &b : branches) {
                if (!b.hasCond || b.condVal) {
                    const size_t bStartByte = (b.bodyStart < tv.size()) ? tv.sig[b.bodyStart].begin : b.bodyEnd;
                    replacement = tv.sliceBytes(bStartByte, b.bodyEnd).trimmed();
                    break;
                }
            }
            work = applyEdits(tv.bytes, {{tv.sig[i].begin, endIfEndByte, replacement}});
            changed = true;
            didFold = true;
            break;
        }
        if (!didFold)
            break;
    }
    return work;
}

// Pass 2: Expand [schema.]<table>.<col>%TYPE using sourceColumnTypes metadata
QString expandAnchoredTypes(const QString &body,
                            DatabaseKind sourceKind,
                            DatabaseKind targetKind,
                            const ProceduralConversionContext *ctx,
                            int &expandedCount) {
    expandedCount = 0;
    if (!ctx || ctx->sourceColumnTypes.isEmpty())
        return body;
    const TokView tv(body, sourceKind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 4 < tv.size(); ++i) {
        if (!tv.isIdentLike(i))
            continue;
        size_t startIdx = i;
        QString schemaName, tableName, colName;
        size_t pctIdx = tv.size();
        if (i + 6 < tv.size() && tv.isSymbol(i + 1, ".") && tv.isIdentLike(i + 2) &&
            tv.isSymbol(i + 3, ".") && tv.isIdentLike(i + 4) &&
            tv.isSymbol(i + 5, "%") && tv.isWord(i + 6, "TYPE")) {
            schemaName = tv.identText(i);
            tableName = tv.identText(i + 2);
            colName = tv.identText(i + 4);
            pctIdx = i + 6;
        } else if (tv.isSymbol(i + 1, ".") && tv.isIdentLike(i + 2) &&
                   tv.isSymbol(i + 3, "%") && tv.isWord(i + 4, "TYPE")) {
            tableName = tv.identText(i);
            colName = tv.identText(i + 2);
            pctIdx = i + 4;
        } else {
            continue;
        }
        const QString srcType = lookupSourceColumnType(ctx, schemaName, tableName, colName);
        if (!srcType.isEmpty()) {
            const QString mapped = mapColumnTypeBetweenDialects(srcType, sourceKind, targetKind);
            if (!mapped.isEmpty()) {
                edits.push_back({tv.sig[startIdx].begin, tv.sig[pctIdx].end, mapped});
                ++expandedCount;
            }
        }
        i = pctIdx;
    }
    return applyEdits(tv.bytes, std::move(edits));
}

// Helper: extract simple output column names from top-level SELECT list
QStringList extractSelectProjectionNames(const QString &selectSql, DatabaseKind kind) {
    QStringList cols;
    const TokView tv(selectSql, kind);
    size_t i = 0;
    if (!tv.isWord(i, "SELECT"))
        return cols;
    ++i;
    if (tv.isWord(i, "DISTINCT") || tv.isWord(i, "ALL"))
        ++i;
    size_t itemStart = i;
    int depth = 0;
    auto pushItem = [&](size_t s, size_t e) {
        if (s >= e)
            return;
        // Look for trailing AS <alias> or trailing bare identifier alias
        for (size_t k = s; k + 1 < e; ++k) {
            if (tv.isWord(k, "AS") && tv.isIdentLike(k + 1) && k + 2 == e) {
                cols.append(tv.identText(k + 1));
                return;
            }
        }
        if (tv.isIdentLike(e - 1))
            cols.append(tv.identText(e - 1));
    };
    for (; i < tv.size(); ++i) {
        if (tv.isSymbol(i, "(")) {
            ++depth;
        } else if (tv.isSymbol(i, ")") && depth > 0) {
            --depth;
        } else if (depth == 0 && tv.isSymbol(i, ",")) {
            pushItem(itemStart, i);
            itemStart = i + 1;
        } else if (depth == 0 && tv.isWord(i, "FROM")) {
            pushItem(itemStart, i);
            break;
        }
    }
    return cols;
}

QString extractFirstFromTable(const QString &selectSql, DatabaseKind kind, QString &schemaOut) {
    schemaOut.clear();
    const TokView tv(selectSql, kind);
    int depth = 0;
    for (size_t i = 0; i + 1 < tv.size(); ++i) {
        if (tv.isSymbol(i, "(")) ++depth;
        else if (tv.isSymbol(i, ")") && depth > 0) --depth;
        else if (depth == 0 && tv.isWord(i, "FROM") && tv.isIdentLike(i + 1)) {
            if (i + 3 < tv.size() && tv.isSymbol(i + 2, ".") && tv.isIdentLike(i + 3)) {
                schemaOut = tv.identText(i + 1);
                return tv.identText(i + 3);
            }
            return tv.identText(i + 1);
        }
    }
    return {};
}

// Pass 3: Expand implicit cursor loops FOR <rec> IN (SELECT ...) LOOP ... END LOOP;
QString expandImplicitCursorLoops(const QString &body,
                                  DatabaseKind sourceKind,
                                  DatabaseKind targetKind,
                                  const ProceduralConversionContext *ctx,
                                  QStringList &extraVars,
                                  QStringList &extraCursors,
                                  QStringList &extraHandlers,
                                  int &expandedCount) {
    expandedCount = 0;
    QString work = body;
    for (int seq = 1; seq <= 8; ++seq) {
        const TokView tv(work, sourceKind);
        bool didExpand = false;
        for (size_t i = 0; i + 5 < tv.size(); ++i) {
            if (!tv.isWord(i, "FOR") || !tv.isIdentLike(i + 1) || !tv.isWord(i + 2, "IN") || !tv.isSymbol(i + 3, "("))
                continue;
            const size_t openParen = i + 3;
            const size_t closeParen = tv.skipParen(openParen);
            if (closeParen >= tv.size() || !tv.isWord(openParen + 1, "SELECT"))
                continue;
            if (closeParen + 1 >= tv.size() || !tv.isWord(closeParen + 1, "LOOP"))
                continue;

            const QString recName = tv.identText(i + 1);
            const QString selectSql = tv.sliceBytes(tv.sig[openParen + 1].begin, tv.sig[closeParen].begin).trimmed();
            const QStringList projCols = extractSelectProjectionNames(selectSql, sourceKind);
            if (projCols.isEmpty())
                continue;

            // Find matching END LOOP;
            const size_t loopBodyStartIdx = closeParen + 2;
            int loopDepth = 1;
            size_t endLoopIdx = tv.size();
            size_t endLoopByteEnd = 0;
            for (size_t k = loopBodyStartIdx; k < tv.size(); ++k) {
                if (tv.isWord(k, "LOOP") && !(k > 0 && tv.isWord(k - 1, "END"))) {
                    ++loopDepth;
                } else if (tv.isWord(k, "END") && k + 1 < tv.size() && tv.isWord(k + 1, "LOOP")) {
                    if (--loopDepth == 0) {
                        endLoopIdx = k;
                        endLoopByteEnd = tv.sig[k + 1].end;
                        if (k + 2 < tv.size() && tv.isSymbol(k + 2, ";"))
                            endLoopByteEnd = tv.sig[k + 2].end;
                        break;
                    }
                    ++k;
                }
            }
            if (endLoopIdx >= tv.size())
                continue;

            QString loopBody = tv.sliceBytes(tv.sig[loopBodyStartIdx].begin, tv.sig[endLoopIdx].begin).trimmed();
            QString fromSchema;
            const QString fromTable = extractFirstFromTable(selectSql, sourceKind, fromSchema);

            const QString doneVar = QStringLiteral("__q_done_%1").arg(seq);
            const QString curName = QStringLiteral("__q_cur_%1").arg(seq);
            const QString loopLbl = QStringLiteral("__q_loop_%1").arg(seq);

            QStringList fetchVars;
            QSet<QString> colFoldedSet;
            extraVars.append(QStringLiteral("DECLARE %1 INT DEFAULT 0;").arg(doneVar));
            for (const QString &col : projCols) {
                const QString fVar = QStringLiteral("__q_r_%1_%2").arg(recName, col);
                fetchVars.append(fVar);
                colFoldedSet.insert(col.toCaseFolded());
                QString srcType = lookupSourceColumnType(ctx, fromSchema, fromTable, col);
                QString mappedType = !srcType.isEmpty()
                                         ? mapColumnTypeBetweenDialects(srcType, sourceKind, targetKind)
                                         : QStringLiteral("VARCHAR(255)");
                if (srcType.isEmpty() && (col.contains(QLatin1String("cnt"), Qt::CaseInsensitive) ||
                                          col.contains(QLatin1String("count"), Qt::CaseInsensitive) ||
                                          col.contains(QLatin1String("sal"), Qt::CaseInsensitive) ||
                                          col.contains(QLatin1String("amt"), Qt::CaseInsensitive) ||
                                          col.contains(QLatin1String("total"), Qt::CaseInsensitive))) {
                    mappedType = QStringLiteral("DECIMAL(18,2)");
                }
                extraVars.append(QStringLiteral("DECLARE %1 %2;").arg(fVar, mappedType));
            }
            extraCursors.append(QStringLiteral("DECLARE %1 CURSOR FOR %2;").arg(curName, selectSql));
            const QString handlerDecl = QStringLiteral("DECLARE CONTINUE HANDLER FOR NOT FOUND SET %1 = 1;").arg(doneVar);
            if (!extraHandlers.contains(handlerDecl))
                extraHandlers.append(handlerDecl);

            // Rewrite <rec>.<col> inside loopBody outside strings/comments
            {
                const TokView lbv(loopBody, sourceKind);
                std::vector<ByteEdit> rEdits;
                for (size_t t = 0; t + 2 < lbv.size(); ++t) {
                    if (lbv.isIdentLike(t) && lbv.identText(t).compare(recName, Qt::CaseInsensitive) == 0 &&
                        lbv.isSymbol(t + 1, ".") && lbv.isIdentLike(t + 2)) {
                        const QString member = lbv.identText(t + 2);
                        if (colFoldedSet.contains(member.toCaseFolded())) {
                            rEdits.push_back({lbv.sig[t].begin, lbv.sig[t + 2].end,
                                              QStringLiteral("__q_r_%1_%2").arg(recName, member)});
                            t += 2;
                        }
                    }
                }
                loopBody = applyEdits(lbv.bytes, std::move(rEdits));
            }

            const QString replacement = QStringLiteral(
                "SET %1 = 0;\n"
                "  OPEN %2;\n"
                "  %3: LOOP\n"
                "    FETCH %2 INTO %4;\n"
                "    IF %1 = 1 THEN LEAVE %3; END IF;\n"
                "    %5\n"
                "  END LOOP %3;\n"
                "  CLOSE %2;")
                .arg(doneVar, curName, loopLbl, fetchVars.join(QStringLiteral(", ")), loopBody);

            work = applyEdits(tv.bytes, {{tv.sig[i].begin, endLoopByteEnd, replacement}});
            ++expandedCount;
            didExpand = true;
            break;
        }
        if (!didExpand)
            break;
    }
    return work;
}

// Pass 4: Embedded SQL query semantic lowering (WITH RECURSIVE, SELECT TOP, LISTAGG, FROM DUAL, NVL, SYSDATE, SYS_CONTEXT)
QString lowerEmbeddedQueriesForSqlPsm(const QString &body,
                                      DatabaseKind sourceKind,
                                      QStringList &notes,
                                      DdlConversionStatus &status) {
    QString work = body;

    // 4a. Insert RECURSIVE for self-referential WITH CTEs
    {
        const TokView tv(work, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i + 4 < tv.size(); ++i) {
            if (!tv.isWord(i, "WITH") || tv.isWord(i + 1, "RECURSIVE"))
                continue;
            if (!tv.isIdentLike(i + 1))
                continue;
            const QString cteName = tv.identText(i + 1);
            size_t k = i + 2;
            if (k < tv.size() && tv.isSymbol(k, "(")) {
                const size_t c = tv.skipParen(k);
                if (c < tv.size())
                    k = c + 1;
            }
            if (k >= tv.size() || !tv.isWord(k, "AS") || k + 1 >= tv.size() || !tv.isSymbol(k + 1, "("))
                continue;
            const size_t openDef = k + 1;
            const size_t closeDef = tv.skipParen(openDef);
            if (closeDef >= tv.size())
                continue;
            bool selfRef = false;
            for (size_t t = openDef + 1; t < closeDef; ++t) {
                if ((tv.isWord(t - 1, "FROM") || tv.isWord(t - 1, "JOIN")) &&
                    tv.isIdentLike(t) && tv.identText(t).compare(cteName, Qt::CaseInsensitive) == 0) {
                    selfRef = true;
                    break;
                }
            }
            if (selfRef)
                edits.push_back({tv.sig[i].end, tv.sig[i].end, QStringLiteral(" RECURSIVE")});
        }
        work = applyEdits(tv.bytes, std::move(edits));
    }

    // 4b. Rewrite SELECT [DISTINCT] TOP (<n>|<ident>) ... ;  ->  SELECT [DISTINCT] ... LIMIT <n|ident>;
    {
        const TokView tv(work, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i + 2 < tv.size(); ++i) {
            if (!tv.isWord(i, "SELECT"))
                continue;
            size_t topIdx = i + 1;
            if (tv.isWord(topIdx, "DISTINCT") || tv.isWord(topIdx, "ALL"))
                ++topIdx;
            if (topIdx + 1 >= tv.size() || !tv.isWord(topIdx, "TOP"))
                continue;
            QString limitExpr;
            size_t afterTop = topIdx + 1;
            if (tv.isSymbol(afterTop, "(")) {
                const size_t closeP = tv.skipParen(afterTop);
                if (closeP >= tv.size())
                    continue;
                limitExpr = tv.sliceBytes(tv.sig[afterTop + 1].begin, tv.sig[closeP].begin).trimmed();
                afterTop = closeP + 1;
            } else if (tv.sig[afterTop].kind == sql::TokenKind::Number || tv.isIdentLike(afterTop)) {
                limitExpr = tv.raw(afterTop);
                ++afterTop;
            } else {
                continue;
            }
            size_t stmtEnd = tv.size();
            int pDepth = 0;
            for (size_t k = afterTop; k < tv.size(); ++k) {
                if (tv.isSymbol(k, "(")) ++pDepth;
                else if (tv.isSymbol(k, ")") && pDepth > 0) --pDepth;
                else if (pDepth == 0 && (tv.isSymbol(k, ";") || tv.isWord(k, "END"))) {
                    stmtEnd = k;
                    break;
                }
            }
            if (stmtEnd >= tv.size() || limitExpr.isEmpty())
                continue;
            edits.push_back({tv.sig[topIdx].begin, tv.sig[afterTop].begin, {}});
            edits.push_back({tv.sig[stmtEnd].begin, tv.sig[stmtEnd].begin,
                             QStringLiteral(" LIMIT ") + limitExpr});
            i = stmtEnd;
        }
        work = applyEdits(tv.bytes, std::move(edits));
    }

    // 4c. Rewrite LISTAGG(expr, sep) WITHIN GROUP (ORDER BY ord) -> GROUP_CONCAT(expr ORDER BY ord SEPARATOR sep)
    {
        const TokView tv(work, sourceKind);
        std::vector<ByteEdit> edits;
        bool rewroteListagg = false;
        for (size_t i = 0; i + 6 < tv.size(); ++i) {
            if (!tv.isWord(i, "LISTAGG") || !tv.isSymbol(i + 1, "("))
                continue;
            const size_t closeArgs = tv.skipParen(i + 1);
            if (closeArgs >= tv.size())
                continue;
            // Split top-level comma inside LISTAGG(expr, sep)
            size_t commaIdx = tv.size();
            int d = 0;
            for (size_t k = i + 2; k < closeArgs; ++k) {
                if (tv.isSymbol(k, "(")) ++d;
                else if (tv.isSymbol(k, ")") && d > 0) --d;
                else if (d == 0 && tv.isSymbol(k, ",")) { commaIdx = k; break; }
            }
            const QString exprSql = (commaIdx < closeArgs)
                                        ? tv.sliceBytes(tv.sig[i + 2].begin, tv.sig[commaIdx].begin).trimmed()
                                        : tv.sliceBytes(tv.sig[i + 2].begin, tv.sig[closeArgs].begin).trimmed();
            const QString sepSql = (commaIdx < closeArgs)
                                       ? tv.sliceBytes(tv.sig[commaIdx + 1].begin, tv.sig[closeArgs].begin).trimmed()
                                       : QStringLiteral("','");
            size_t endIdx = closeArgs;
            QString orderClause;
            if (closeArgs + 4 < tv.size() && tv.isWord(closeArgs + 1, "WITHIN") &&
                tv.isWord(closeArgs + 2, "GROUP") && tv.isSymbol(closeArgs + 3, "(")) {
                const size_t closeWithin = tv.skipParen(closeArgs + 3);
                if (closeWithin < tv.size()) {
                    orderClause = tv.sliceBytes(tv.sig[closeArgs + 4].begin, tv.sig[closeWithin].begin).trimmed();
                    endIdx = closeWithin;
                }
            }
            const QString repl = orderClause.isEmpty()
                                     ? QStringLiteral("GROUP_CONCAT(%1 SEPARATOR %2)").arg(exprSql, sepSql)
                                     : QStringLiteral("GROUP_CONCAT(%1 %2 SEPARATOR %3)").arg(exprSql, orderClause, sepSql);
            edits.push_back({tv.sig[i].begin, tv.sig[endIdx].end, repl});
            rewroteListagg = true;
            i = endIdx;
        }
        if (rewroteListagg) {
            work = applyEdits(tv.bytes, std::move(edits));
            addUniqueNote(notes, QStringLiteral("LISTAGG 已语义改写为 GROUP_CONCAT，请注意目标库 group_concat_max_len 截断上限"));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }

    // 4d. FROM DUAL, NVL, SYSDATE, SYSTIMESTAMP, SYS_CONTEXT('USERENV','SESSION_USER')
    {
        const TokView tv(work, sourceKind);
        std::vector<ByteEdit> edits;
        bool rewroteSysCtx = false;
        for (size_t i = 0; i < tv.size(); ++i) {
            if (tv.isWord(i, "FROM") && i + 1 < tv.size() && tv.isWord(i + 1, "DUAL")) {
                edits.push_back({tv.sig[i].begin, tv.sig[i + 1].end, {}});
                ++i;
            } else if (tv.isWord(i, "NVL") && i + 1 < tv.size() && tv.isSymbol(i + 1, "(")) {
                edits.push_back({tv.sig[i].begin, tv.sig[i + 1].end, QStringLiteral("COALESCE(")});
                ++i;
            } else if (tv.isWord(i, "SYSDATE") || tv.isWord(i, "SYSTIMESTAMP")) {
                edits.push_back({tv.sig[i].begin, tv.sig[i].end, QStringLiteral("CURRENT_TIMESTAMP")});
            } else if (tv.isWord(i, "SYS_CONTEXT") && i + 5 < tv.size() && tv.isSymbol(i + 1, "(")) {
                const size_t closeP = tv.skipParen(i + 1);
                if (closeP == i + 5 && tv.sig[i + 2].kind == sql::TokenKind::String &&
                    tv.isSymbol(i + 3, ",") && tv.sig[i + 4].kind == sql::TokenKind::String &&
                    tv.unquoteString(i + 2).compare(QLatin1String("USERENV"), Qt::CaseInsensitive) == 0 &&
                    tv.unquoteString(i + 4).compare(QLatin1String("SESSION_USER"), Qt::CaseInsensitive) == 0) {
                    edits.push_back({tv.sig[i].begin, tv.sig[closeP].end,
                                     QStringLiteral("SUBSTRING_INDEX(SESSION_USER(), '@', 1)")});
                    rewroteSysCtx = true;
                    i = closeP;
                }
            }
        }
        work = applyEdits(tv.bytes, std::move(edits));
        if (rewroteSysCtx) {
            addUniqueNote(notes, QStringLiteral("SYS_CONTEXT('USERENV','SESSION_USER') 已近似映射为 SUBSTRING_INDEX(SESSION_USER(), '@', 1)，请核验会话身份格式差异"));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }

    return work;
}

// Pass 5a: Convert chained `a || b || c` into `CONCAT(COALESCE(a, ''), COALESCE(b, ''), ...)`
QString lowerConcatPipes(const QString &body,
                         DatabaseKind sourceKind,
                         bool &changed) {
    changed = false;
    auto isPipeAt = [](const TokView &tv, size_t i, size_t &lenOut) -> bool {
        if (tv.isSymbol(i, "||")) { lenOut = 1; return true; }
        if (tv.isSymbol(i, "|") && i + 1 < tv.size() && tv.isSymbol(i + 1, "|")) { lenOut = 2; return true; }
        return false;
    };
    auto isBoundaryLeft = [](const TokView &tv, size_t i) -> bool {
        if (tv.isSymbol(i, ",") || tv.isSymbol(i, ";") || tv.isSymbol(i, "=") ||
            tv.isSymbol(i, ":=") || tv.isSymbol(i, "(") || tv.isSymbol(i, "<>") ||
            tv.isSymbol(i, "!=")) {
            return true;
        }
        return tv.isWord(i, "SET") || tv.isWord(i, "RETURN") || tv.isWord(i, "VALUES") ||
               tv.isWord(i, "SELECT") || tv.isWord(i, "THEN") || tv.isWord(i, "ELSE") ||
               tv.isWord(i, "AND") || tv.isWord(i, "OR") || tv.isWord(i, "WHERE") ||
               tv.isWord(i, "ON") || tv.isWord(i, "DEFAULT") || tv.isWord(i, "INTO") ||
               tv.isWord(i, "WHEN") || tv.isWord(i, "MESSAGE_TEXT");
    };
    auto isBoundaryRight = [](const TokView &tv, size_t i) -> bool {
        if (tv.isSymbol(i, ",") || tv.isSymbol(i, ";") || tv.isSymbol(i, ")"))
            return true;
        return tv.isWord(i, "THEN") || tv.isWord(i, "ELSE") || tv.isWord(i, "ELSIF") ||
               tv.isWord(i, "ELSEIF") || tv.isWord(i, "END") || tv.isWord(i, "AND") ||
               tv.isWord(i, "OR") || tv.isWord(i, "FROM") || tv.isWord(i, "WHERE") ||
               tv.isWord(i, "INTO") || tv.isWord(i, "AS") || tv.isWord(i, "ORDER") ||
               tv.isWord(i, "GROUP") || tv.isWord(i, "SEPARATOR") || tv.isWord(i, "WHEN");
    };

    QString work = body;
    for (int iter = 0; iter < 32; ++iter) {
        const TokView tv(work, sourceKind);
        bool didOne = false;
        for (size_t i = 1; i < tv.size(); ++i) {
            size_t pipeLen = 0;
            if (!isPipeAt(tv, i, pipeLen))
                continue;
            // Expand left to find start of first operand
            int depth = 0;
            size_t startTok = i;
            while (startTok > 0) {
                const size_t prev = startTok - 1;
                if (tv.isSymbol(prev, ")")) {
                    ++depth;
                    startTok = prev;
                } else if (tv.isSymbol(prev, "(")) {
                    if (depth == 0)
                        break;
                    --depth;
                    startTok = prev;
                } else if (depth == 0 && isBoundaryLeft(tv, prev)) {
                    break;
                } else {
                    startTok = prev;
                }
            }
            // Collect all operands separated by top-level ||
            QStringList operands;
            size_t opStart = startTok;
            size_t k = i;
            depth = 0;
            int caseDepth = 0;
            while (k < tv.size()) {
                size_t pLen = 0;
                if (depth == 0 && caseDepth == 0 && isPipeAt(tv, k, pLen)) {
                    operands.append(tv.sliceBytes(tv.sig[opStart].begin, tv.sig[k].begin).trimmed());
                    k += pLen;
                    opStart = k;
                    continue;
                }
                if (tv.isWord(k, "CASE")) {
                    ++caseDepth;
                } else if (tv.isWord(k, "END") && caseDepth > 0) {
                    --caseDepth;
                } else if (tv.isSymbol(k, "(")) {
                    ++depth;
                } else if (tv.isSymbol(k, ")")) {
                    if (depth == 0 && caseDepth == 0)
                        break;
                    if (depth > 0) --depth;
                } else if (depth == 0 && caseDepth == 0 && isBoundaryRight(tv, k)) {
                    break;
                }
                ++k;
            }
            if (k <= opStart || operands.isEmpty())
                break;
            operands.append(tv.sliceBytes(tv.sig[opStart].begin, tv.sig[k].begin).trimmed());
            QStringList safeArgs;
            for (const QString &op : operands) {
                if (op.size() >= 2 && op.startsWith(QLatin1Char('\'')) && op.endsWith(QLatin1Char('\'')))
                    safeArgs.append(op);
                else
                    safeArgs.append(QStringLiteral("COALESCE(%1, '')").arg(op));
            }
            const QString repl = QStringLiteral("CONCAT(") + safeArgs.join(QStringLiteral(", ")) + QLatin1Char(')');
            work = applyEdits(tv.bytes, {{tv.sig[startTok].begin, tv.sig[k - 1].end, repl}});
            changed = true;
            didOne = true;
            break;
        }
        if (!didOne)
            break;
    }
    return work;
}

// Pass 5b: Lower ELSIF, RAISE_APPLICATION_ERROR, statement-level := -> SET, and EXCEPTION WHEN OTHERS
QString lowerProceduralStatements(const QString &body,
                                  DatabaseKind sourceKind,
                                  DatabaseKind targetKind,
                                  QStringList &extraVars,
                                  QStringList &extraHandlers,
                                  QStringList &notes,
                                  DdlConversionStatus &status) {
    QString work = body;

    // ELSIF -> ELSEIF and RAISE_APPLICATION_ERROR(code, msg) -> SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = msg
    {
        const TokView tv(work, sourceKind);
        std::vector<ByteEdit> edits;
        bool rewroteRaise = false;
        for (size_t i = 0; i < tv.size(); ++i) {
            if (tv.isWord(i, "ELSIF")) {
                edits.push_back({tv.sig[i].begin, tv.sig[i].end, QStringLiteral("ELSEIF")});
            } else if (tv.isWord(i, "RAISE_APPLICATION_ERROR") && i + 1 < tv.size() && tv.isSymbol(i + 1, "(")) {
                const size_t closeP = tv.skipParen(i + 1);
                if (closeP >= tv.size())
                    continue;
                size_t commaIdx = tv.size();
                int d = 0;
                for (size_t k = i + 2; k < closeP; ++k) {
                    if (tv.isSymbol(k, "(")) ++d;
                    else if (tv.isSymbol(k, ")") && d > 0) --d;
                    else if (d == 0 && tv.isSymbol(k, ",")) { commaIdx = k; break; }
                }
                if (commaIdx < closeP) {
                    const QString msgExpr = tv.sliceBytes(tv.sig[commaIdx + 1].begin, tv.sig[closeP].begin).trimmed();
                    edits.push_back({tv.sig[i].begin, tv.sig[closeP].end,
                                     QStringLiteral("SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = ") + msgExpr});
                    rewroteRaise = true;
                    i = closeP;
                }
            }
        }
        work = applyEdits(tv.bytes, std::move(edits));
        if (rewroteRaise) {
            addUniqueNote(notes, QStringLiteral("RAISE_APPLICATION_ERROR 已语义改写为 SIGNAL SQLSTATE '45000'，自定义错误码已统一映射为通用异常状态"));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }

    // Statement-level `<lhs> := <rhs>;` -> `SET <lhs> = <rhs>;` (never inside DECLARE statements)
    {
        const TokView tv(work, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i + 2 < tv.size(); ++i) {
            const bool atStmtStart = (i == 0) || tv.isWord(i - 1, "BEGIN") || tv.isSymbol(i - 1, ";") ||
                                     tv.isWord(i - 1, "THEN") || tv.isWord(i - 1, "ELSE") ||
                                     tv.isWord(i - 1, "LOOP") || tv.isWord(i - 1, "DO");
            if (!atStmtStart || tv.isWord(i, "DECLARE") || !tv.isIdentLike(i))
                continue;
            size_t assignIdx = i + 1;
            if (assignIdx + 2 < tv.size() && tv.isSymbol(assignIdx, ".") && tv.isIdentLike(assignIdx + 1))
                assignIdx += 2;
            const bool isColonEq = tv.isSymbol(assignIdx, ":=");
            const bool isSplitColonEq = tv.isSymbol(assignIdx, ":") && assignIdx + 1 < tv.size() &&
                                        tv.isSymbol(assignIdx + 1, "=");
            if (!isColonEq && !isSplitColonEq)
                continue;
            const size_t opEndByte = isColonEq ? tv.sig[assignIdx].end : tv.sig[assignIdx + 1].end;
            edits.push_back({tv.sig[i].begin, tv.sig[i].begin, QStringLiteral("SET ")});
            edits.push_back({tv.sig[assignIdx].begin, opEndByte, QStringLiteral("=")});
            i = assignIdx;
        }
        work = applyEdits(tv.bytes, std::move(edits));
    }

    // DBMS_LOB.GETLENGTH(x) -> CHAR_LENGTH(x) and standalone USER -> CURRENT_USER()
    {
        const TokView tv(work, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i < tv.size(); ++i) {
            if (i + 3 < tv.size() && tv.isWord(i, "DBMS_LOB") && tv.isSymbol(i + 1, ".") &&
                tv.isWord(i + 2, "GETLENGTH") && tv.isSymbol(i + 3, "(")) {
                edits.push_back({tv.sig[i].begin, tv.sig[i + 3].end, QStringLiteral("CHAR_LENGTH(")});
                i += 3;
            } else if (tv.isWord(i, "USER") && (i == 0 || (!tv.isSymbol(i - 1, ".") && !tv.isWord(i - 1, "AS"))) &&
                       (i + 1 >= tv.size() || !tv.isSymbol(i + 1, "("))) {
                edits.push_back({tv.sig[i].begin, tv.sig[i].end, QStringLiteral("CURRENT_USER()")});
            }
        }
        work = applyEdits(tv.bytes, std::move(edits));
    }

    // String concat || -> CONCAT(COALESCE(...))
    bool concatChanged = false;
    work = lowerConcatPipes(work, sourceKind, concatChanged);
    if (concatChanged) {
        addUniqueNote(notes, QStringLiteral("字符串拼接运算符 || 已改写为带空值保护的 CONCAT(COALESCE(..., ''))，请核验非字符串类型的隐式转换规则"));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    // EXCEPTION WHEN OTHERS THEN <handlerStmts> END; -> DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ... END;
    {
        const TokView tv(work, targetKind);
        size_t excIdx = tv.size();
        for (size_t i = 0; i < tv.size(); ++i) {
            if (tv.isWord(i, "EXCEPTION") && i + 3 < tv.size() &&
                tv.isWord(i + 1, "WHEN") && tv.isWord(i + 2, "OTHERS") && tv.isWord(i + 3, "THEN")) {
                excIdx = i;
                break;
            }
        }
        if (excIdx < tv.size()) {
            // Find matching closing END at the tail of the block
            size_t endIdx = tv.size();
            for (size_t i = tv.size(); i > excIdx + 4; --i) {
                if (tv.isWord(i - 1, "END")) {
                    endIdx = i - 1;
                    break;
                }
            }
            if (endIdx < tv.size()) {
                QString handlerBody = tv.sliceBytes(tv.sig[excIdx + 4].begin, tv.sig[endIdx].begin).trimmed();
                const bool usesSqlCode = handlerBody.contains(QLatin1String("SQLCODE"), Qt::CaseInsensitive);
                const bool usesSqlErrm = handlerBody.contains(QLatin1String("SQLERRM"), Qt::CaseInsensitive);
                if (usesSqlCode || usesSqlErrm) {
                    const TokView htv(handlerBody, targetKind);
                    std::vector<ByteEdit> hEdits;
                    for (size_t h = 0; h < htv.size(); ++h) {
                        if (htv.isWord(h, "SQLCODE"))
                            hEdits.push_back({htv.sig[h].begin, htv.sig[h].end, QStringLiteral("__q_sqlcode")});
                        else if (htv.isWord(h, "SQLERRM"))
                            hEdits.push_back({htv.sig[h].begin, htv.sig[h].end, QStringLiteral("__q_sqlerrm")});
                    }
                    handlerBody = applyEdits(htv.bytes, std::move(hEdits));
                    extraVars.append(QStringLiteral("DECLARE __q_sqlcode INT DEFAULT 0;"));
                    extraVars.append(QStringLiteral("DECLARE __q_sqlerrm TEXT DEFAULT '';"));
                    handlerBody = QStringLiteral(
                        "GET DIAGNOSTICS CONDITION 1 __q_sqlcode = MYSQL_ERRNO, __q_sqlerrm = MESSAGE_TEXT;\n    ") + handlerBody;
                }
                // Bare RAISE; inside SQL-PSM handler -> RESIGNAL;
                {
                    const TokView rtv(handlerBody, targetKind);
                    std::vector<ByteEdit> rEdits;
                    for (size_t r = 0; r + 1 < rtv.size(); ++r) {
                        if (rtv.isWord(r, "RAISE") && rtv.isSymbol(r + 1, ";"))
                            rEdits.push_back({rtv.sig[r].begin, rtv.sig[r].end, QStringLiteral("RESIGNAL")});
                    }
                    handlerBody = applyEdits(rtv.bytes, std::move(rEdits));
                }
                if (!handlerBody.endsWith(QLatin1Char(';')))
                    handlerBody += QLatin1Char(';');
                extraHandlers.append(QStringLiteral("DECLARE EXIT HANDLER FOR SQLEXCEPTION\n  BEGIN\n    %1\n  END;").arg(handlerBody));
                work = applyEdits(tv.bytes, {{tv.sig[excIdx].begin, tv.sig[endIdx].begin, {}}});
                addUniqueNote(notes, QStringLiteral("EXCEPTION WHEN OTHERS 已改写为 DECLARE EXIT HANDLER FOR SQLEXCEPTION，请核验异常传播与事务边界语义"));
                escalateStatus(status, DdlConversionStatus::Warning);
            }
        }
    }

    return work;
}

} // namespace

ProceduralConversionContext buildProceduralConversionContext(const QVector<MigrationObjectPlan> &objects,
                                                             const QString &defaultSchema,
                                                             DatabaseKind sourceKind) {
    ProceduralConversionContext ctx;
    ctx.defaultSourceSchema = defaultSchema.trimmed();
    const auto srcDialect = compilerDialectFor(sourceKind);

    for (const auto &obj : objects) {
        if (obj.kind != MigrationObjectKind::Table)
            continue;
        const QString tblName = obj.name.trimmed();
        if (tblName.isEmpty())
            continue;
        const QString tblSchema = obj.schema.trimmed().isEmpty() ? ctx.defaultSourceSchema : obj.schema.trimmed();
        const QString foldedTbl = tblName.toCaseFolded();
        const QString foldedQual = tblSchema.isEmpty() ? QString{} : (tblSchema.toCaseFolded() + QLatin1Char('.') + foldedTbl);

        QVector<QPair<QString, QString>> cols;
        const auto &mappings = obj.tablePlan.columnMappings;
        if (!mappings.isEmpty()) {
            for (const auto &cm : mappings) {
                const QString cName = cm.columnName.trimmed();
                const QString cType = !cm.sourceType.trimmed().isEmpty() ? cm.sourceType.trimmed() : cm.targetType.trimmed();
                if (!cName.isEmpty() && !cType.isEmpty())
                    cols.append({cName, cType});
            }
        }
        if (cols.isEmpty()) {
            for (const auto &c : obj.tablePlan.targetDefinition.columns) {
                const QString cName = !c.originalName.trimmed().isEmpty() ? c.originalName.trimmed() : c.name.trimmed();
                const QString cType = c.type.trimmed();
                if (!cName.isEmpty() && !cType.isEmpty())
                    cols.append({cName, cType});
            }
        }
        if (cols.isEmpty())
            continue;

        QHash<QString, QString> typeMap;
        for (const auto &pair : cols)
            typeMap.insert(pair.first.toCaseFolded(), pair.second);
        ctx.sourceColumnTypes.insert(foldedTbl, typeMap);
        ctx.sourceTableColumns.insert(foldedTbl, cols);
        if (!foldedQual.isEmpty()) {
            ctx.sourceColumnTypes.insert(foldedQual, typeMap);
            ctx.sourceTableColumns.insert(foldedQual, cols);
        }

        if (srcDialect) {
            sql::compiler::TableDefinition td;
            td.database = tblSchema.toStdString();
            td.schema = tblSchema.toStdString();
            td.name = tblName.toStdString();
            for (const auto &pair : cols) {
                sql::compiler::ColumnDefinition cd;
                cd.name = pair.first.toStdString();
                if (const auto parsedType = sql::compiler::catalogTypeFromText(*srcDialect, pair.second.toStdString())) {
                    cd.type = sql::compiler::valueCategory(*parsedType);
                    cd.sqlType = std::make_shared<const sql::compiler::SqlType>(*parsedType);
                }
                td.columns.push_back(std::move(cd));
            }
            ctx.sourceCatalog.tables.push_back(std::move(td));
        }
    }
    return ctx;
}

ProceduralConversionContext buildProceduralConversionContext(const MigrationTaskPlan &plan,
                                                             DatabaseKind sourceKind) {
    const QString defSchema = !plan.sourceSchemas.isEmpty() ? plan.sourceSchemas.first() : plan.sourceDatabase;
    ProceduralConversionContext ctx = buildProceduralConversionContext(plan.objects, defSchema, sourceKind);
    ctx.emulateSequencesWithTable = plan.emulateSequencesWithTable;
    ctx.caseSensitiveMatching = plan.caseSensitiveMatching;
    ctx.targetSchema = !plan.targetSchema.trimmed().isEmpty() ? plan.targetSchema.trimmed() : plan.targetDatabase.trimmed();
    for (const auto &obj : plan.objects) {
        if (obj.kind != MigrationObjectKind::Sequence)
            continue;
        const QString srcName = obj.name.trimmed();
        const QString tgtName = obj.targetName.trimmed().isEmpty() ? srcName : obj.targetName.trimmed();
        if (srcName.isEmpty())
            continue;
        ctx.exactSequenceTargetNames.insert(srcName, tgtName);
        ctx.exactSequenceTargetNames.insert(tgtName, tgtName);
        ctx.foldedSequenceTargetNames.insert(srcName.toCaseFolded(), tgtName);
        ctx.foldedSequenceTargetNames.insert(tgtName.toCaseFolded(), tgtName);
    }
    return ctx;
}

QString expandAnchoredTypesForTarget(const QString &body,
                                     DatabaseKind sourceKind,
                                     DatabaseKind targetKind,
                                     const ProceduralConversionContext *ctx,
                                     int &expandedCount) {
    return expandAnchoredTypes(body, sourceKind, targetKind, ctx, expandedCount);
}

bool validateTargetRoutineDdl(const QString &ddl,
                              DatabaseKind targetKind,
                              QString *firstErrorOut) {
    if (firstErrorOut)
        firstErrorOut->clear();
    const auto dstD = compilerDialectFor(targetKind);
    if (!dstD || ddl.trimmed().isEmpty())
        return false;
    try {
        sql::compiler::LanguageOptions opts;
        opts.extension = compilerExtensionFor(targetKind);
        QStringList stmts;
        if (isMySqlFamily(targetKind)) {
            // Split compound MySQL routines/triggers on top-level CREATE PROCEDURE/FUNCTION/TRIGGER headers
            // because bare SQL scripts without DELIMITER would split at inner semicolons inside BEGIN...END.
            const TokView tv(ddl, targetKind);
            std::vector<size_t> starts;
            for (size_t i = 0; i + 1 < tv.size(); ++i) {
                if (!tv.isWord(i, "CREATE"))
                    continue;
                size_t k = i + 1;
                if (tv.isWord(k, "OR") && tv.isWord(k + 1, "REPLACE"))
                    k += 2;
                if (tv.isWord(k, "DEFINER") && k + 1 < tv.size() && tv.isSymbol(k + 1, "="))
                    continue;
                if (tv.isWord(k, "PROCEDURE") || tv.isWord(k, "FUNCTION") || tv.isWord(k, "TRIGGER"))
                    starts.push_back(tv.sig[i].begin);
            }
            if (starts.empty()) {
                stmts.append(ddl.trimmed());
            } else {
                for (size_t s = 0; s < starts.size(); ++s) {
                    const size_t endB = (s + 1 < starts.size()) ? starts[s + 1] : static_cast<size_t>(tv.bytes.size());
                    const QString chunk = tv.sliceBytes(starts[s], endB).trimmed();
                    if (!chunk.isEmpty())
                        stmts.append(chunk);
                }
            }
        } else {
            const std::string utf8 = ddl.toStdString();
            const auto dialect = scriptDialect(targetKind);
            for (const auto &st : sql::splitStatements(utf8, dialect)) {
                const std::string_view sv = sql::statementSource(utf8, st, dialect);
                const QString q = QString::fromUtf8(sv.data(), static_cast<int>(sv.size())).trimmed();
                if (!q.isEmpty())
                    stmts.append(q);
            }
        }
        int checked = 0;
        for (const QString &q : stmts) {
            const auto compiled = sql::compiler::compileRoutine(*dstD, q.toStdString(), opts);
            if (!compiled.ok()) {
                if (firstErrorOut && !compiled.diagnostics.empty())
                    *firstErrorOut = QString::fromStdString(compiled.diagnostics.front().message);
                return false;
            }
            ++checked;
        }
        return checked > 0;
    } catch (const std::exception &e) {
        if (firstErrorOut)
            *firstErrorOut = QString::fromUtf8(e.what());
        return false;
    }
}

bool tryConvertProceduralStrictViaCompiler(const QString &sourceDdl,
                                           MigrationObjectKind kind,
                                           DatabaseKind sourceKind,
                                           DatabaseKind targetKind,
                                           const ProceduralConversionContext *ctx,
                                           QString &outSql,
                                           QStringList &notes,
                                           DdlConversionStatus &status) {
    outSql.clear();
    const auto srcD = compilerDialectFor(sourceKind);
    const auto dstD = compilerDialectFor(targetKind);
    if (!srcD || !dstD || sourceKind == targetKind || sourceDdl.trimmed().isEmpty())
        return false;
    try {
        sql::compiler::ConversionOptions opts;
        if (const auto sp = compilerProfileFor(sourceKind))
            opts.language.extension = sp->extension;
        sql::compiler::LanguageOptions tl;
        tl.extension = compilerExtensionFor(targetKind);
        opts.targetLanguage = tl;
        opts.mode = sql::compiler::ConversionMode::Strict;
        opts.enableCanonicalFunctionMatrix = true;
        opts.allowDdlTransactionChange = true;
        opts.maxModelBytes = 0;
        if (ctx && !ctx->sourceCatalog.tables.empty()) {
            opts.catalog = &ctx->sourceCatalog;
            if (!ctx->defaultSourceSchema.isEmpty())
                opts.names.schema = ctx->defaultSourceSchema.toStdString();
        }
        const auto conv = sql::compiler::convertSql(*srcD, *dstD, sourceDdl.toStdString(), opts);
        if (!conv.ok() || conv.sql.empty())
            return false;
        QString converted = QString::fromStdString(conv.sql).trimmed();
        if (converted.isEmpty())
            return false;
        if (kind == MigrationObjectKind::Trigger) {
            const TriggerHeaderIR trigIr = parseTriggerHeaderToIr(sourceDdl, sourceKind);
            converted = migration_caps::sanitizeTriggerForTargetCapabilities(
                converted, trigIr.parsed ? &trigIr : nullptr, sourceKind, targetKind, notes, status, ctx);
        }
        if (!validateTargetRoutineDdl(converted, targetKind))
            return false;
        for (const auto &n : conv.notes) {
            if (notes.size() < 20 && !n.empty())
                addUniqueNote(notes, QString::fromStdString(n));
        }
        if (!conv.notes.empty() || conv.fidelity.approximateCount > 0 || conv.fidelity.manualReviewCount > 0)
            escalateStatus(status, DdlConversionStatus::Warning);
        outSql = converted;
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

QString lowerProceduralBodyForTarget(const QString &body,
                                     MigrationObjectKind kind,
                                     DatabaseKind sourceKind,
                                     DatabaseKind targetKind,
                                     const ProceduralConversionContext *ctx,
                                     const QString &activeTriggerEvent,
                                     QStringList &notes,
                                     DdlConversionStatus &status) {
    if (body.trimmed().isEmpty() || sourceKind == targetKind)
        return body;
    const auto caps = migration_caps::capabilitiesFor(targetKind);
    if (!caps.usesSqlPsmProceduralFamily)
        return body;

    QString work = body;
    QStringList extraVars;
    QStringList extraCursors;
    QStringList extraHandlers;

    // Pass 1: Constant-fold trigger event predicates when splitting multi-event triggers.
    if (kind == MigrationObjectKind::Trigger && !activeTriggerEvent.trimmed().isEmpty()) {
        bool folded = false;
        work = foldTriggerEventPredicates(work, activeTriggerEvent, sourceKind, folded);
        if (folded) {
            addUniqueNote(notes, quesail::trText(
                QStringLiteral("已按拆分的触发事件 %1 对 INSERTING/UPDATING/DELETING 条件完成常量折叠与死分支裁剪"))
                .arg(activeTriggerEvent.trimmed().toUpper()));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }

    // Pass 2: Expand table.col%TYPE using source metadata.
    int typeExpanded = 0;
    work = expandAnchoredTypes(work, sourceKind, targetKind, ctx, typeExpanded);
    if (typeExpanded > 0) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("已依据源库表元数据静态展开 %1 处 %TYPE 类型引用（后续改表结构不会自动联动）"))
            .arg(typeExpanded));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    // Pass 3: Expand implicit FOR rec IN (SELECT ...) LOOP ... END LOOP; into explicit CURSOR loops.
    int loopExpanded = 0;
    work = expandImplicitCursorLoops(work, sourceKind, targetKind, ctx, extraVars, extraCursors, extraHandlers, loopExpanded);
    if (loopExpanded > 0) {
        addUniqueNote(notes, quesail::trText(
            QStringLiteral("已将 %1 处隐式 FOR 游标循环语义展开为标准 SQL-PSM CURSOR / OPEN / FETCH / CLOSE 结构"))
            .arg(loopExpanded));
        escalateStatus(status, DdlConversionStatus::Warning);
    }

    // Pass 3b: Control-flow, explicit/parameterized cursors, numeric FOR, EXIT/CONTINUE, NO_DATA_FOUND, ROWNUM, DBMS_OUTPUT, T-SQL pre-lowering.
    work = migration_proc_ctrl::lowerControlFlowAndCursorsForSqlPsm(
        work, kind, sourceKind, targetKind, ctx, extraVars, extraCursors, extraHandlers, notes, status);

    // Pass 4: Embedded SQL query semantic lowering (WITH RECURSIVE, SELECT TOP, LISTAGG, FROM DUAL, NVL, SYSDATE, SYS_CONTEXT).
    work = lowerEmbeddedQueriesForSqlPsm(work, sourceKind, notes, status);

    // Pass 5: Procedural statement & expression lowering (ELSIF, RAISE_APPLICATION_ERROR, :=, ||, EXCEPTION WHEN OTHERS).
    work = lowerProceduralStatements(work, sourceKind, targetKind, extraVars, extraHandlers, notes, status);
    work = migration_proc_ctrl::hoistComplexSignalExpressionsForSqlPsm(work, targetKind, extraVars);
    for (QString &h : extraHandlers)
        h = migration_proc_ctrl::hoistComplexSignalExpressionsForSqlPsm(h, targetKind, extraVars);

    // Pass 6 (opt-in): Rewrite sequence invocations when table-backed sequence emulation is enabled.
    if (ctx && ctx->emulateSequencesWithTable && migration_seq::supportsEmulatedSequenceFunctions(targetKind)) {
        int seqRewritten = 0;
        work = migration_seq::rewriteSequenceCallsInProceduralBody(work, sourceKind, targetKind, ctx, seqRewritten);
        if (seqRewritten > 0) {
            addUniqueNote(notes, quesail::trText(
                QStringLiteral("已按序列表模拟策略将 %1 处序列 NEXTVAL/CURRVAL 引用改写为 _quesail_nextval/_quesail_currval 调用"))
                .arg(seqRewritten));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }

    // Insert hoisted declarations in strict SQL-PSM order (vars -> cursors -> handlers).
    work = insertOrderedDeclarationsIntoBegin(work, extraVars, extraCursors, extraHandlers, targetKind);

    // Lower bare `RETURN;` in SQL-PSM PROCEDURE to `_q_proc: BEGIN ... LEAVE _q_proc; ... END _q_proc;`
    if (kind == MigrationObjectKind::Procedure && work.contains(QRegularExpression(QStringLiteral("(?i)\\bRETURN\\s*;")))) {
        const TokView tv(work, targetKind);
        std::vector<ByteEdit> rEdits;
        bool hasBareReturn = false;
        size_t beginIdx = tv.size();
        size_t endIdx = tv.size();
        for (size_t i = 0; i < tv.size(); ++i) {
            if (beginIdx == tv.size() && tv.isWord(i, "BEGIN"))
                beginIdx = i;
            if (tv.isWord(i, "RETURN") && i + 1 < tv.size() && tv.isSymbol(i + 1, ";")) {
                rEdits.push_back({tv.sig[i].begin, tv.sig[i].end, QStringLiteral("LEAVE _q_proc")});
                hasBareReturn = true;
            }
        }
        for (size_t i = tv.size(); i > 0; --i) {
            if (tv.isWord(i - 1, "END")) {
                endIdx = i - 1;
                break;
            }
        }
        if (hasBareReturn && beginIdx < endIdx && (beginIdx == 0 || !tv.isSymbol(beginIdx - 1, ":"))) {
            rEdits.push_back({tv.sig[beginIdx].begin, tv.sig[beginIdx].begin, QStringLiteral("_q_proc: ")});
            rEdits.push_back({tv.sig[endIdx].end, tv.sig[endIdx].end, QStringLiteral(" _q_proc")});
            work = applyEdits(tv.bytes, std::move(rEdits));
            addUniqueNote(notes, QStringLiteral("已将存储过程内的早期 RETURN; 改写为 _q_proc: BEGIN ... LEAVE _q_proc;"));
            escalateStatus(status, DdlConversionStatus::Warning);
        }
    }
    return work;
}

QStringList detectTargetKernelHardLimits(const QString &ddl,
                                         MigrationObjectKind kind,
                                         DatabaseKind targetKind) {
    QStringList limits;
    if (!migration_caps::capabilitiesFor(targetKind).usesSqlPsmProceduralFamily)
        return limits;

    const TokView tv(ddl, K::Oracle);
    auto add = [&](const QString &item) {
        if (!limits.contains(item))
            limits.append(item);
    };
    for (size_t i = 0; i < tv.size(); ++i) {
        if (tv.isWord(i, "PRAGMA") && i + 1 < tv.size() && tv.isWord(i + 1, "AUTONOMOUS_TRANSACTION"))
            add(QStringLiteral("PRAGMA AUTONOMOUS_TRANSACTION"));
        else if ((kind == MigrationObjectKind::Trigger || kind == MigrationObjectKind::Function) &&
                 (tv.isWord(i, "COMMIT") || tv.isWord(i, "ROLLBACK")))
            add(quesail::trText(QStringLiteral("%1（目标内核禁止在触发器/函数内控制事务）")).arg(tv.upper(i)));
        else if (kind == MigrationObjectKind::Function &&
                 tv.isWord(i, "EXECUTE") && i + 1 < tv.size() && tv.isWord(i + 1, "IMMEDIATE"))
            add(QStringLiteral("EXECUTE IMMEDIATE（目标内核禁止在函数内执行动态 SQL）"));
        else if (tv.isWord(i, "BULK") && i + 1 < tv.size() && tv.isWord(i + 1, "COLLECT"))
            add(QStringLiteral("BULK COLLECT"));
        else if (tv.isWord(i, "INDEX") && i + 1 < tv.size() && tv.isWord(i + 1, "BY"))
            add(QStringLiteral("INDEX BY 关联数组"));
        else if (tv.isSymbol(i, "%") && i + 1 < tv.size() && tv.isWord(i + 1, "ROWTYPE"))
            add(QStringLiteral("%ROWTYPE"));
        else if (tv.isSymbol(i, "%") && i + 1 < tv.size() && tv.isWord(i + 1, "TYPE"))
            add(QStringLiteral("%TYPE（未找到源列元数据）"));
        else if (tv.isWord(i, "PERCENTILE_CONT") || tv.isWord(i, "PERCENTILE_DISC"))
            add(tv.upper(i));
        else if (tv.isWord(i, "NEXTVAL") || tv.isWord(i, "CURRVAL"))
            add(tv.upper(i));
    }
    return limits;
}

} // namespace migration_proc
} // namespace quesail
