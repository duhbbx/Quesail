// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "migration_dialect_caps.hpp"
#include "table_design_internal.hpp"

#include "quesail/database_types.hpp"
#include "quesail/sql.hpp"

#include <QByteArray>
#include <QStringList>
#include <algorithm>
#include <vector>

namespace quesail::migration_caps {
namespace {

using K = DatabaseKind;

struct ByteEdit {
    size_t begin = 0;
    size_t end = 0;
    QString replacement;
};

struct TokSlice {
    QByteArray bytes;
    std::vector<sql::Token> sig;

    TokSlice(const QString &sql, DatabaseKind kind) : bytes(sql.toUtf8()) {
        const auto lexed = sql::lex({bytes.constData(), static_cast<size_t>(bytes.size())}, scriptDialect(kind));
        sig.reserve(lexed.tokens.size());
        for (const auto &tok : lexed.tokens) {
            if (tok.kind != sql::TokenKind::Comment)
                sig.push_back(tok);
        }
    }

    size_t size() const { return sig.size(); }

    QString raw(size_t i) const {
        if (i >= sig.size())
            return {};
        const auto &t = sig[i];
        return QString::fromUtf8(bytes.constData() + t.begin, static_cast<int>(t.end - t.begin));
    }

    QString slice(size_t beginByte, size_t endByte) const {
        if (beginByte >= static_cast<size_t>(bytes.size()) || endByte <= beginByte)
            return {};
        const size_t clamped = std::min(endByte, static_cast<size_t>(bytes.size()));
        return QString::fromUtf8(bytes.constData() + beginByte, static_cast<int>(clamped - beginByte));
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
};

bool isTableConstraintLead(const QString &upperWord) {
    return upperWord == QLatin1String("CONSTRAINT") ||
           upperWord == QLatin1String("PRIMARY") ||
           upperWord == QLatin1String("UNIQUE") ||
           upperWord == QLatin1String("FOREIGN") ||
           upperWord == QLatin1String("CHECK") ||
           upperWord == QLatin1String("INDEX") ||
           upperWord == QLatin1String("KEY");
}

bool rangesOverlap(const std::vector<ByteEdit> &edits, size_t begin, size_t end) {
    for (const auto &e : edits) {
        if (begin < e.end && e.begin < end)
            return true;
    }
    return false;
}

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
        out.append(bytes.constData() + static_cast<int>(cursor), static_cast<int>(e.begin - cursor));
        out.append(e.replacement.toUtf8());
        cursor = e.end;
    }
    out.append(bytes.constData() + static_cast<int>(cursor), bytes.size() - static_cast<int>(cursor));
    return QString::fromUtf8(out);
}

void collectDefaultEdits(const TokSlice &tv, DatabaseKind sourceKind, DatabaseKind targetKind,
                         bool hexStringDefaultsOnly, std::vector<ByteEdit> &edits) {
    size_t tableIdx = tv.size();
    for (size_t i = 0; i < tv.size(); ++i) {
        if (tv.isWord(i, "TABLE")) {
            tableIdx = i;
            break;
        }
    }
    if (tableIdx >= tv.size())
        return;

    size_t openIdx = tv.size();
    for (size_t i = tableIdx + 1; i < tv.size(); ++i) {
        if (tv.isSymbol(i, ";"))
            break;
        if (tv.isSymbol(i, "(")) {
            openIdx = i;
            break;
        }
    }
    const size_t closeIdx = (openIdx < tv.size()) ? tv.skipParen(openIdx) : tv.size();
    if (openIdx >= closeIdx || closeIdx >= tv.size())
        return;

    std::vector<std::pair<size_t, size_t>> items;
    size_t itemStart = openIdx + 1;
    int depth = 0;
    for (size_t i = openIdx + 1; i < closeIdx; ++i) {
        if (tv.isSymbol(i, "(")) {
            ++depth;
        } else if (tv.isSymbol(i, ")")) {
            if (depth > 0)
                --depth;
        } else if (tv.isSymbol(i, ",") && depth == 0) {
            if (i > itemStart)
                items.push_back({itemStart, i});
            itemStart = i + 1;
        }
    }
    if (closeIdx > itemStart)
        items.push_back({itemStart, closeIdx});

    QStringList warnings;
    for (const auto &range : items) {
        const size_t s = range.first;
        const size_t e = range.second;
        if (e - s < 3)
            continue;
        if (tv.sig[s].kind == sql::TokenKind::Word && isTableConstraintLead(tv.upper(s)))
            continue;

        const QString colName = tv.raw(s);
        size_t typeEnd = s + 1;
        if (typeEnd + 1 < e && tv.isSymbol(typeEnd + 1, "(")) {
            const size_t cp = tv.skipParen(typeEnd + 1);
            if (cp < e)
                typeEnd = cp;
        }
        const QString colType = tv.slice(tv.sig[s + 1].begin, tv.sig[typeEnd].end);

        int itemDepth = 0;
        for (size_t d = typeEnd + 1; d < e; ++d) {
            if (tv.isSymbol(d, "(")) {
                ++itemDepth;
            } else if (tv.isSymbol(d, ")")) {
                if (itemDepth > 0)
                    --itemDepth;
            } else if (itemDepth == 0 && tv.isWord(d, "DEFAULT") && d + 1 < e) {
                const size_t v = d + 1;
                size_t vEnd = v;
                const auto vk = tv.sig[v].kind;
                if (vk == sql::TokenKind::Number) {
                    // Handle lexers that split 0xABCD into '0' + 'xABCD'.
                    if (tv.raw(v) == QLatin1String("0") && v + 1 < e &&
                        tv.sig[v + 1].begin == tv.sig[v].end &&
                        (tv.sig[v + 1].kind == sql::TokenKind::Word ||
                         tv.sig[v + 1].kind == sql::TokenKind::Identifier)) {
                        const QString nextRaw = tv.raw(v + 1);
                        if (nextRaw.startsWith(QLatin1Char('x')) || nextRaw.startsWith(QLatin1Char('X')))
                            vEnd = v + 1;
                    }
                } else if (vk == sql::TokenKind::String) {
                    vEnd = v;
                } else if (vk == sql::TokenKind::Word) {
                    const QString w = tv.upper(v);
                    if (w == QLatin1String("B") && v + 1 < e &&
                        tv.sig[v + 1].kind == sql::TokenKind::String) {
                        vEnd = v + 1;
                    } else if (w != QLatin1String("TRUE") && w != QLatin1String("FALSE") &&
                               w != QLatin1String("NULL")) {
                        break;
                    }
                } else if (tv.isSymbol(v, "-") && v + 1 < e &&
                           tv.sig[v + 1].kind == sql::TokenKind::Number) {
                    vEnd = v + 1;
                } else {
                    break;
                }

                const size_t defBeginByte = tv.sig[v].begin;
                const size_t defEndByte = tv.sig[vEnd].end;
                if (!rangesOverlap(edits, defBeginByte, defEndByte)) {
                    const QString defSlice = tv.slice(defBeginByte, defEndByte);
                    if (hexStringDefaultsOnly &&
                        !defSlice.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
                        break;
                    }
                    TableColumn tmp;
                    tmp.name = colName;
                    tmp.type = colType;
                    tmp.defaultExpression = defSlice;
                    warnings.clear();
                    reconcileColumnTypeAndDefaultForTarget(tmp, sourceKind, targetKind, colName, warnings);
                    const bool safeForSourceCompiler =
                        !hexStringDefaultsOnly ||
                        ((tmp.defaultExpression.startsWith(QLatin1Char('\'')) ||
                          tmp.defaultExpression.startsWith(QStringLiteral("N'"))) &&
                         !tmp.defaultExpression.contains(QStringLiteral("::bytea"), Qt::CaseInsensitive));
                    if (safeForSourceCompiler && tmp.defaultExpression != defSlice &&
                        !tmp.defaultExpression.isEmpty()) {
                        edits.push_back({defBeginByte, defEndByte, tmp.defaultExpression});
                    }
                }
                break;
            }
        }
    }
}

} // namespace

QString normalizeSourceTableDdlDefaultsForTarget(const QString &ddl,
                                                  DatabaseKind sourceKind,
                                                  DatabaseKind targetKind) {
    if (ddl.trimmed().isEmpty() || sourceKind == targetKind ||
        !isMySqlFamily(sourceKind) || isMySqlFamily(targetKind)) {
        return ddl;
    }
    const TokSlice tv(ddl, sourceKind);
    if (tv.size() < 4)
        return ddl;
    std::vector<ByteEdit> edits;
    collectDefaultEdits(tv, sourceKind, targetKind, true, edits);
    return applyEdits(tv.bytes, std::move(edits));
}

QString normalizeConvertedTableDdlForTarget(const QString &ddl,
                                            DatabaseKind sourceKind,
                                            DatabaseKind targetKind) {
    if (ddl.trimmed().isEmpty() || sourceKind == targetKind)
        return ddl;

    const TokSlice tv(ddl, targetKind);
    if (tv.size() < 4)
        return ddl;

    std::vector<ByteEdit> edits;

    // Pass A: Rewrite GENERATED {ALWAYS|BY DEFAULT} AS IDENTITY [(...)] for engines
    // that require SERIAL/BIGSERIAL/SMALLSERIAL (Gauss family) or IDENTITY(1,1) (Redshift).
    const bool toSerial = usesSerialAutoIncrement(targetKind);
    const bool toRedshiftIdentity = (targetKind == K::Redshift);
    if (toSerial || toRedshiftIdentity) {
        for (size_t i = 0; i + 3 < tv.size(); ++i) {
            if (!tv.isWord(i, "GENERATED"))
                continue;
            size_t k = i + 1;
            if (tv.isWord(k, "ALWAYS")) {
                ++k;
            } else if (tv.isWord(k, "BY") && k + 1 < tv.size() && tv.isWord(k + 1, "DEFAULT")) {
                k += 2;
            } else {
                continue;
            }
            if (k + 1 >= tv.size() || !tv.isWord(k, "AS") || !tv.isWord(k + 1, "IDENTITY"))
                continue;
            size_t endIdx = k + 1;
            if (endIdx + 1 < tv.size() && tv.isSymbol(endIdx + 1, "(")) {
                const size_t closeIdx = tv.skipParen(endIdx + 1);
                if (closeIdx < tv.size())
                    endIdx = closeIdx;
            }
            const size_t idEndByte = tv.sig[endIdx].end;
            if (toRedshiftIdentity) {
                edits.push_back({tv.sig[i].begin, idEndByte, QStringLiteral("IDENTITY(1,1)")});
            } else if (i >= 1) {
                size_t typeStartIdx = i - 1;
                if (tv.isSymbol(typeStartIdx, ")")) {
                    int depth = 1;
                    while (typeStartIdx > 0 && depth > 0) {
                        --typeStartIdx;
                        if (tv.isSymbol(typeStartIdx, ")"))
                            ++depth;
                        else if (tv.isSymbol(typeStartIdx, "("))
                            --depth;
                    }
                    if (typeStartIdx > 0)
                        --typeStartIdx;
                }
                const QString typeSlice = tv.slice(tv.sig[typeStartIdx].begin, tv.sig[i - 1].end);
                const QString serialType = design::serialAutoIncrementType(typeSlice);
                edits.push_back({tv.sig[typeStartIdx].begin, idEndByte, serialType});
            }
            i = endIdx;
        }
    }

    // Pass B: Normalize column DEFAULT expressions inside CREATE ... TABLE ... (...).
    collectDefaultEdits(tv, sourceKind, targetKind, false, edits);
    return applyEdits(tv.bytes, std::move(edits));
}

UniqueNullSemantics uniqueNullSemanticsFor(DatabaseKind kind) {
    if (kind == K::Unknown)
        return UniqueNullSemantics::Unknown;
    if (kind == K::SQLServer || kind == K::Db2 || kind == K::Informix)
        return UniqueNullSemantics::SingleNullOnly;
    if (usesOracleSql(kind) || kind == K::Dameng || kind == K::YashanDb)
        return UniqueNullSemantics::CompositePartialNullCollides;
    if (isMySqlFamily(kind) || usesPostgresCompatibleSql(kind) || usesPostgresCatalogDdl(kind) ||
        isDistributedPostgres(kind) || usesGaussCatalog(kind) || kind == K::Kingbase ||
        kind == K::UxDb || kind == K::SQLite || usesRemoteSqliteDialect(kind) ||
        kind == K::DuckDb || kind == K::Firebird || isH2Family(kind) || kind == K::SapHana) {
        return UniqueNullSemantics::AllDistinct;
    }
    return UniqueNullSemantics::Unknown;
}

bool hasCompatibleUniqueNullSemantics(DatabaseKind sourceKind, DatabaseKind targetKind, int keyColumnCount) {
    if (sourceKind == K::Unknown || targetKind == K::Unknown)
        return false;
    if (sourceKind == targetKind)
        return true;
    const UniqueNullSemantics src = uniqueNullSemanticsFor(sourceKind);
    const UniqueNullSemantics dst = uniqueNullSemanticsFor(targetKind);
    if (src == UniqueNullSemantics::Unknown || dst == UniqueNullSemantics::Unknown)
        return false;
    if (src == dst)
        return true;
    if (keyColumnCount == 1) {
        const bool srcOk = (src == UniqueNullSemantics::AllDistinct ||
                            src == UniqueNullSemantics::CompositePartialNullCollides);
        const bool dstOk = (dst == UniqueNullSemantics::AllDistinct ||
                            dst == UniqueNullSemantics::CompositePartialNullCollides);
        return srcOk && dstOk;
    }
    return false;
}

} // namespace quesail::migration_caps
