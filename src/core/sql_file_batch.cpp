// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sql_file_batch_internal.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QScopeGuard>

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxBatchCount = kSqlFileMaxBatchCount;
constexpr std::size_t kMaxBatchBytes = kSqlFileMaxBatchBytes;
constexpr int kCoalesceMaxRows = kSqlFileCoalesceMaxRows;
constexpr int kCoalesceMaxBytes = kSqlFileCoalesceMaxBytes;
constexpr int kMaxPreparedColumns = 512;

bool asciiEqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

void checkOutcome(const QueryResult& result) {
    if (result.cancelled)
        throw std::runtime_error("操作已停止");
    if (!result.error.isEmpty())
        throw std::runtime_error(result.error.toStdString());
}

} // namespace

bool isBatchableSqlFileDml(std::string_view statement, sql::Dialect dialect) {
    if (statement.empty() || statement.size() > 65536)
        return false;
    const auto lexed = sql::lex(statement, dialect);
    bool seenFirst = false;
    for (const auto& tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        const std::string_view word = statement.substr(tok.begin, tok.end - tok.begin);
        if (!seenFirst) {
            if (tok.kind != sql::TokenKind::Word)
                return false;
            if (!asciiEqualsIgnoreCase(word, "INSERT") &&
                !asciiEqualsIgnoreCase(word, "UPDATE") &&
                !asciiEqualsIgnoreCase(word, "DELETE") &&
                !asciiEqualsIgnoreCase(word, "UPSERT") &&
                !asciiEqualsIgnoreCase(word, "MERGE")) {
                return false;
            }
            seenFirst = true;
            continue;
        }
        if (tok.kind == sql::TokenKind::Word &&
            (asciiEqualsIgnoreCase(word, "RETURNING") || asciiEqualsIgnoreCase(word, "OUTPUT"))) {
            return false;
        }
    }
    return seenFirst;
}

bool supportsSqlFileBatchCommit(const ConnectionProfile& profile) {
    if (profile.http.enabled || profile.readOnly)
        return false;
    const auto d = profile.driver;
    return d == DatabaseKind::Dameng || d == DatabaseKind::Oracle || d == DatabaseKind::OceanBaseOracle ||
           d == DatabaseKind::YashanDb || d == DatabaseKind::Db2 || d == DatabaseKind::SQLite ||
           d == DatabaseKind::DuckDb || isMySqlFamily(d) || usesPostgresCompatibleSql(d) ||
           d == DatabaseKind::SQLServer || usesGaussCatalog(d) || d == DatabaseKind::Informix ||
           d == DatabaseKind::SapHana || isH2Family(d) || d == DatabaseKind::HsqlDb ||
           d == DatabaseKind::Derby || d == DatabaseKind::Firebird || d == DatabaseKind::Oscar ||
           d == DatabaseKind::XuguDb || d == DatabaseKind::SunDb || d == DatabaseKind::GBase8s ||
           d == DatabaseKind::GBase8a || d == DatabaseKind::Teradata || d == DatabaseKind::Vertica ||
           d == DatabaseKind::Exasol || isGenericJdbc(d);
}

bool supportsMultiRowValuesInsert(DatabaseKind kind) {
    return isMySqlFamily(kind) || usesPostgresCompatibleSql(kind) ||
           kind == DatabaseKind::SQLServer || kind == DatabaseKind::SQLite ||
           kind == DatabaseKind::DuckDb || kind == DatabaseKind::ClickHouse;
}

bool prefersPreparedBatchInsert(DatabaseKind kind) {
    return kind == DatabaseKind::Dameng || kind == DatabaseKind::Oracle ||
           kind == DatabaseKind::OceanBaseOracle || kind == DatabaseKind::YashanDb ||
           kind == DatabaseKind::Db2 || kind == DatabaseKind::SQLServer ||
           kind == DatabaseKind::Kingbase || kind == DatabaseKind::UxDb ||
           usesGaussJdbc(kind) || kind == DatabaseKind::Informix ||
           kind == DatabaseKind::SapHana || isH2Family(kind) ||
           kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby ||
           kind == DatabaseKind::Firebird || kind == DatabaseKind::Oscar ||
           kind == DatabaseKind::XuguDb || kind == DatabaseKind::SunDb ||
           kind == DatabaseKind::GBase8s || kind == DatabaseKind::GBase8a ||
           kind == DatabaseKind::Teradata || kind == DatabaseKind::Vertica ||
           kind == DatabaseKind::Exasol || isGenericJdbc(kind);
}

namespace {
bool trySplitSimpleSingleRowInsert(const QByteArray& utf8Sql,
                                   sql::Dialect dialect,
                                   QByteArray* prefixOut,
                                   QByteArray* tupleOut) {
    const std::string_view src(utf8Sql.constData(), std::size_t(utf8Sql.size()));
    const auto lexed = sql::lex(src, dialect);
    std::vector<sql::Token> toks;
    toks.reserve(lexed.tokens.size());
    for (const auto& t : lexed.tokens) {
        if (t.kind != sql::TokenKind::Comment)
            toks.push_back(t);
    }
    if (toks.size() < 6)
        return false;
    auto tokText = [&](const sql::Token& t) {
        return src.substr(t.begin, t.end - t.begin);
    };
    if (toks[0].kind != sql::TokenKind::Word || !asciiEqualsIgnoreCase(tokText(toks[0]), "INSERT"))
        return false;
    if (toks[1].kind != sql::TokenKind::Word || !asciiEqualsIgnoreCase(tokText(toks[1]), "INTO"))
        return false;

    int parenDepth = 0;
    std::size_t valuesIdx = toks.size();
    for (std::size_t i = 2; i < toks.size(); ++i) {
        const auto& t = toks[i];
        if (t.kind == sql::TokenKind::Symbol) {
            const auto sym = tokText(t);
            if (sym == "(") ++parenDepth;
            else if (sym == ")" && parenDepth > 0) --parenDepth;
            continue;
        }
        if (parenDepth == 0 && t.kind == sql::TokenKind::Word &&
            asciiEqualsIgnoreCase(tokText(t), "VALUES")) {
            valuesIdx = i;
            break;
        }
    }
    if (valuesIdx + 2 >= toks.size())
        return false;
    const auto& openTok = toks[valuesIdx + 1];
    if (openTok.kind != sql::TokenKind::Symbol || tokText(openTok) != "(")
        return false;

    parenDepth = 1;
    std::size_t closeIdx = toks.size();
    for (std::size_t i = valuesIdx + 2; i < toks.size(); ++i) {
        const auto& t = toks[i];
        if (t.kind == sql::TokenKind::Symbol) {
            const auto sym = tokText(t);
            if (sym == "(") {
                ++parenDepth;
            } else if (sym == ")") {
                --parenDepth;
                if (parenDepth == 0) {
                    closeIdx = i;
                    break;
                }
            }
        }
    }
    if (closeIdx >= toks.size())
        return false;
    for (std::size_t i = closeIdx + 1; i < toks.size(); ++i) {
        if (i + 1 == toks.size() && toks[i].kind == sql::TokenKind::Symbol && tokText(toks[i]) == ";")
            continue;
        return false;
    }
    const auto& closeTok = toks[closeIdx];
    *prefixOut = utf8Sql.mid(int(toks[0].begin), int(openTok.begin - toks[0].begin)).trimmed();
    *tupleOut = utf8Sql.mid(int(openTok.begin), int(closeTok.end - openTok.begin));
    return !prefixOut->isEmpty() && !tupleOut->isEmpty();
}

enum class LiteralKind : quint8 { AllNull, Int, Decimal, String, Bool, Date, Time, Timestamp, RawExpr };

struct ParsedValue {
    LiteralKind kind = LiteralKind::RawExpr;
    qint64 intVal = 0;
    bool boolVal = false;
    QString text;
    QByteArray rawText;
};

struct ParsedInsertRow {
    QByteArray prefix;
    QVector<ParsedValue> values;
};

bool isAsciiDigits(std::string_view s, std::size_t pos, std::size_t count) {
    if (pos + count > s.size()) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[pos + i]);
        if (c < '0' || c > '9') return false;
    }
    return true;
}

int parseDigits(std::string_view s, std::size_t pos, std::size_t count) {
    int v = 0;
    for (std::size_t i = 0; i < count; ++i)
        v = v * 10 + (s[pos + i] - '0');
    return v;
}

bool validDatePart(std::string_view s, std::size_t pos) {
    if (pos + 10 > s.size()) return false;
    if (!isAsciiDigits(s, pos, 4) || s[pos + 4] != '-' ||
        !isAsciiDigits(s, pos + 5, 2) || s[pos + 7] != '-' ||
        !isAsciiDigits(s, pos + 8, 2))
        return false;
    const int month = parseDigits(s, pos + 5, 2);
    const int day = parseDigits(s, pos + 8, 2);
    return month >= 1 && month <= 12 && day >= 1 && day <= 31;
}

bool validTimePart(std::string_view s, std::size_t pos, bool allowFraction) {
    if (pos + 8 > s.size()) return false;
    if (!isAsciiDigits(s, pos, 2) || s[pos + 2] != ':' ||
        !isAsciiDigits(s, pos + 3, 2) || s[pos + 5] != ':' ||
        !isAsciiDigits(s, pos + 6, 2))
        return false;
    const int hh = parseDigits(s, pos, 2);
    const int mm = parseDigits(s, pos + 3, 2);
    const int ss = parseDigits(s, pos + 6, 2);
    if (hh > 23 || mm > 59 || ss > 59) return false;
    const std::size_t restPos = pos + 8;
    if (restPos == s.size()) return true;
    if (!allowFraction || s[restPos] != '.') return false;
    const std::size_t fracLen = s.size() - (restPos + 1);
    return fracLen >= 1 && fracLen <= 9 && isAsciiDigits(s, restPos + 1, fracLen);
}

bool decodeSingleQuotedLiteral(std::string_view raw, sql::Dialect dialect, QString* out) {
    if (raw.size() < 2 || raw.front() != '\'' || raw.back() != '\'')
        return false;
    const std::string_view inner = raw.substr(1, raw.size() - 2);
    if (dialect == sql::Dialect::MySQL && inner.find('\\') != std::string_view::npos)
        return false;
    std::string unescaped;
    unescaped.reserve(inner.size());
    for (std::size_t i = 0; i < inner.size(); ++i) {
        const char ch = inner[i];
        if (ch == '\'') {
            if (i + 1 < inner.size() && inner[i + 1] == '\'') {
                unescaped.push_back('\'');
                ++i;
            } else {
                return false;
            }
        } else {
            unescaped.push_back(ch);
        }
    }
    *out = QString::fromUtf8(unescaped.data(), int(unescaped.size()));
    return true;
}

bool isValidDecimalText(std::string_view num) {
    if (num.empty()) return false;
    std::size_t i = 0;
    bool seenDot = false;
    std::size_t beforeDot = 0, afterDot = 0;
    for (; i < num.size(); ++i) {
        const char c = num[i];
        if (c >= '0' && c <= '9') {
            if (seenDot) ++afterDot;
            else ++beforeDot;
        } else if (c == '.' && !seenDot) {
            seenDot = true;
        } else {
            return false;
        }
    }
    return beforeDot > 0 && (!seenDot || afterDot > 0);
}

ParsedValue classifyInsertValue(const QByteArray& utf8Sql,
                                const std::vector<sql::Token>& toks,
                                std::size_t begin,
                                std::size_t end,
                                sql::Dialect dialect) {
    const std::string_view src(utf8Sql.constData(), std::size_t(utf8Sql.size()));
    auto tokText = [&](const sql::Token& t) { return src.substr(t.begin, t.end - t.begin); };
    ParsedValue val;
    val.rawText = utf8Sql.mid(int(toks[begin].begin), int(toks[end - 1].end - toks[begin].begin)).trimmed();
    const std::size_t count = end - begin;
    if (count == 1) {
        const auto& t = toks[begin];
        const auto text = tokText(t);
        if (t.kind == sql::TokenKind::Word) {
            if (asciiEqualsIgnoreCase(text, "NULL")) {
                val.kind = LiteralKind::AllNull;
                return val;
            }
            if (asciiEqualsIgnoreCase(text, "TRUE") || asciiEqualsIgnoreCase(text, "FALSE")) {
                val.kind = LiteralKind::Bool;
                val.boolVal = asciiEqualsIgnoreCase(text, "TRUE");
                return val;
            }
        } else if (t.kind == sql::TokenKind::String) {
            QString decoded;
            if (decodeSingleQuotedLiteral(text, dialect, &decoded)) {
                val.kind = LiteralKind::String;
                val.text = decoded;
                return val;
            }
        } else if (t.kind == sql::TokenKind::Number && isValidDecimalText(text)) {
            if (text.find('.') == std::string_view::npos) {
                bool ok = false;
                const qint64 n = QByteArray::fromRawData(text.data(), int(text.size())).toLongLong(&ok, 10);
                if (ok) {
                    val.kind = LiteralKind::Int;
                    val.intVal = n;
                    val.rawText = QByteArray(text.data(), int(text.size()));
                    return val;
                }
            }
            val.kind = LiteralKind::Decimal;
            val.rawText = QByteArray(text.data(), int(text.size()));
            return val;
        }
    } else if (count == 2) {
        const auto& t0 = toks[begin];
        const auto& t1 = toks[begin + 1];
        const auto s0 = tokText(t0);
        const auto s1 = tokText(t1);
        if (t0.kind == sql::TokenKind::Symbol && (s0 == "+" || s0 == "-") &&
            t1.kind == sql::TokenKind::Number && isValidDecimalText(s1)) {
            QByteArray signedNum;
            if (s0 == "-") signedNum.append('-');
            signedNum.append(s1.data(), int(s1.size()));
            if (s1.find('.') == std::string_view::npos) {
                bool ok = false;
                const qint64 n = signedNum.toLongLong(&ok, 10);
                if (ok) {
                    val.kind = LiteralKind::Int;
                    val.intVal = n;
                    val.rawText = signedNum;
                    return val;
                }
            }
            val.kind = LiteralKind::Decimal;
            val.rawText = signedNum;
            return val;
        }
        if (t0.kind == sql::TokenKind::Word && t1.kind == sql::TokenKind::String) {
            QString decoded;
            if (decodeSingleQuotedLiteral(s1, dialect, &decoded)) {
                const QByteArray utf8Lit = decoded.toUtf8();
                const std::string_view lv(utf8Lit.constData(), std::size_t(utf8Lit.size()));
                if (asciiEqualsIgnoreCase(s0, "DATE") && lv.size() == 10 && validDatePart(lv, 0)) {
                    val.kind = LiteralKind::Date;
                    val.text = decoded;
                    return val;
                }
                if (asciiEqualsIgnoreCase(s0, "TIME") && validTimePart(lv, 0, true)) {
                    val.kind = LiteralKind::Time;
                    val.text = decoded;
                    return val;
                }
                if (asciiEqualsIgnoreCase(s0, "TIMESTAMP") && lv.size() >= 19 &&
                    validDatePart(lv, 0) && (lv[10] == ' ' || lv[10] == 'T') && validTimePart(lv, 11, true)) {
                    val.kind = LiteralKind::Timestamp;
                    val.text = decoded;
                    return val;
                }
            }
        }
    }
    val.kind = LiteralKind::RawExpr;
    return val;
}

bool tryParseSingleRowInsert(const QByteArray& utf8Sql, sql::Dialect dialect, ParsedInsertRow* out) {
    const std::string_view src(utf8Sql.constData(), std::size_t(utf8Sql.size()));
    const auto lexed = sql::lex(src, dialect);
    std::vector<sql::Token> toks;
    toks.reserve(lexed.tokens.size());
    for (const auto& t : lexed.tokens) {
        if (t.kind != sql::TokenKind::Comment)
            toks.push_back(t);
    }
    if (toks.size() < 6) return false;
    auto tokText = [&](const sql::Token& t) { return src.substr(t.begin, t.end - t.begin); };
    if (toks[0].kind != sql::TokenKind::Word || !asciiEqualsIgnoreCase(tokText(toks[0]), "INSERT"))
        return false;
    if (toks[1].kind != sql::TokenKind::Word || !asciiEqualsIgnoreCase(tokText(toks[1]), "INTO"))
        return false;

    int parenDepth = 0;
    std::size_t valuesIdx = toks.size();
    for (std::size_t i = 2; i < toks.size(); ++i) {
        const auto& t = toks[i];
        if (t.kind == sql::TokenKind::Symbol) {
            const auto sym = tokText(t);
            if (sym == "(") ++parenDepth;
            else if (sym == ")" && parenDepth > 0) --parenDepth;
            continue;
        }
        if (parenDepth == 0 && t.kind == sql::TokenKind::Word && asciiEqualsIgnoreCase(tokText(t), "VALUES")) {
            valuesIdx = i;
            break;
        }
    }
    if (valuesIdx + 2 >= toks.size()) return false;
    const auto& openTok = toks[valuesIdx + 1];
    if (openTok.kind != sql::TokenKind::Symbol || tokText(openTok) != "(") return false;

    parenDepth = 1;
    std::size_t closeIdx = toks.size();
    for (std::size_t i = valuesIdx + 2; i < toks.size(); ++i) {
        const auto& t = toks[i];
        if (t.kind == sql::TokenKind::Symbol) {
            const auto sym = tokText(t);
            if (sym == "(") ++parenDepth;
            else if (sym == ")") {
                --parenDepth;
                if (parenDepth == 0) {
                    closeIdx = i;
                    break;
                }
            }
        }
    }
    if (closeIdx >= toks.size()) return false;
    for (std::size_t i = closeIdx + 1; i < toks.size(); ++i) {
        if (i + 1 == toks.size() && toks[i].kind == sql::TokenKind::Symbol && tokText(toks[i]) == ";")
            continue;
        return false;
    }

    QVector<ParsedValue> values;
    parenDepth = 0;
    std::size_t itemStart = valuesIdx + 2;
    for (std::size_t i = valuesIdx + 2; i < closeIdx; ++i) {
        const auto& t = toks[i];
        if (t.kind == sql::TokenKind::Symbol) {
            const auto sym = tokText(t);
            if (sym == "(") ++parenDepth;
            else if (sym == ")" && parenDepth > 0) --parenDepth;
            else if (sym == "," && parenDepth == 0) {
                if (i == itemStart) return false;
                values.append(classifyInsertValue(utf8Sql, toks, itemStart, i, dialect));
                itemStart = i + 1;
            }
        }
    }
    if (itemStart >= closeIdx) return false;
    values.append(classifyInsertValue(utf8Sql, toks, itemStart, closeIdx, dialect));
    if (values.isEmpty() || values.size() > kMaxPreparedColumns) return false;

    out->prefix = utf8Sql.mid(int(toks[0].begin), int(openTok.begin - toks[0].begin)).trimmed();
    out->values = std::move(values);
    return !out->prefix.isEmpty();
}

bool mergeColumnKind(LiteralKind existing, const QByteArray& existingRaw,
                     const ParsedValue& incoming, LiteralKind* mergedOut) {
    if (existing == LiteralKind::RawExpr || incoming.kind == LiteralKind::RawExpr) {
        if (existing != LiteralKind::RawExpr || incoming.kind != LiteralKind::RawExpr)
            return false;
        if (existingRaw != incoming.rawText) return false;
        *mergedOut = LiteralKind::RawExpr;
        return true;
    }
    if (existing == LiteralKind::AllNull) {
        *mergedOut = incoming.kind;
        return true;
    }
    if (incoming.kind == LiteralKind::AllNull) {
        *mergedOut = existing;
        return true;
    }
    if ((existing == LiteralKind::Int && incoming.kind == LiteralKind::Decimal) ||
        (existing == LiteralKind::Decimal && incoming.kind == LiteralKind::Int)) {
        *mergedOut = LiteralKind::Decimal;
        return true;
    }
    if (existing == incoming.kind) {
        *mergedOut = existing;
        return true;
    }
    return false;
}

int jdbcTypeForLiteralKind(LiteralKind kind) {
    switch (kind) {
    case LiteralKind::Int: return -5;       // Types.BIGINT
    case LiteralKind::Decimal: return 3;    // Types.DECIMAL
    case LiteralKind::String: return 12;    // Types.VARCHAR
    case LiteralKind::Bool: return 16;      // Types.BOOLEAN
    case LiteralKind::Date: return 91;      // Types.DATE
    case LiteralKind::Time: return 92;      // Types.TIME
    case LiteralKind::Timestamp: return 93; // Types.TIMESTAMP
    default: return 0;
    }
}

QVariant encodePreparedParam(LiteralKind colKind, const ParsedValue& v) {
    const int jdbcType = jdbcTypeForLiteralKind(colKind);
    if (v.kind == LiteralKind::AllNull)
        return QVariant::fromValue(JdbcTypedParameter{jdbcType, QVariant{}});
    switch (colKind) {
    case LiteralKind::Int:
        return QVariant::fromValue<qint64>(v.intVal);
    case LiteralKind::Decimal:
        return QVariant::fromValue(JdbcTypedParameter{3, QString::fromUtf8(v.rawText)});
    case LiteralKind::String:
        return QVariant(v.text);
    case LiteralKind::Bool:
        return QVariant(v.boolVal);
    case LiteralKind::Date:
    case LiteralKind::Time:
    case LiteralKind::Timestamp:
        return QVariant::fromValue(JdbcTypedParameter{jdbcType, v.text});
    default:
        return {};
    }
}
} // namespace

QVector<PreparedInsertBatchGroup> buildPreparedInsertBatches(const QStringList& statements,
                                                             sql::Dialect dialect,
                                                             int maxRowsPerBatch,
                                                             int maxBytesPerBatch) {
    QVector<PreparedInsertBatchGroup> groups;
    if (statements.size() < 2 || maxRowsPerBatch <= 1)
        return groups;
    const int rowCap = qMax(2, maxRowsPerBatch);
    const int byteCap = qMax(256, maxBytesPerBatch);

    bool active = false;
    int groupStart = 0;
    QByteArray groupPrefix;
    QVector<LiteralKind> colKinds;
    QVector<QByteArray> colRaw;
    QVector<QVector<ParsedValue>> bufferedRows;
    int groupBytes = 0;

    const auto flush = [&] {
        if (!active) return;
        const int rowCount = bufferedRows.size();
        if (rowCount >= 2) {
            int paramColCount = 0;
            QByteArray tmpl = groupPrefix + " (";
            for (int c = 0; c < colKinds.size(); ++c) {
                if (c > 0) tmpl += ", ";
                if (colKinds[c] == LiteralKind::AllNull) {
                    tmpl += "NULL";
                } else if (colKinds[c] == LiteralKind::RawExpr) {
                    tmpl += colRaw[c];
                } else {
                    tmpl += '?';
                    ++paramColCount;
                }
            }
            tmpl += ')';
            if (paramColCount >= 1) {
                PreparedInsertBatchGroup group;
                group.sqlTemplate = QString::fromUtf8(tmpl);
                group.startIndex = groupStart;
                group.count = rowCount;
                group.paramRows.reserve(rowCount);
                for (const auto& row : bufferedRows) {
                    QVector<QVariant> params;
                    params.reserve(paramColCount);
                    for (int c = 0; c < colKinds.size(); ++c) {
                        if (colKinds[c] == LiteralKind::AllNull || colKinds[c] == LiteralKind::RawExpr)
                            continue;
                        params.append(encodePreparedParam(colKinds[c], row[c]));
                    }
                    group.paramRows.append(std::move(params));
                }
                groups.append(std::move(group));
            }
        }
        active = false;
        groupPrefix.clear();
        colKinds.clear();
        colRaw.clear();
        bufferedRows.clear();
        groupBytes = 0;
    };

    for (int i = 0; i < statements.size(); ++i) {
        const QByteArray utf8 = statements.at(i).toUtf8();
        ParsedInsertRow row;
        if (!tryParseSingleRowInsert(utf8, dialect, &row)) {
            flush();
            continue;
        }
        const int rowBytes = utf8.size();
        if (active) {
            bool compatible = (row.prefix == groupPrefix &&
                               row.values.size() == colKinds.size() &&
                               bufferedRows.size() < rowCap &&
                               groupBytes + rowBytes <= byteCap);
            QVector<LiteralKind> nextKinds;
            if (compatible) {
                nextKinds.resize(colKinds.size());
                for (int c = 0; c < colKinds.size(); ++c) {
                    if (!mergeColumnKind(colKinds[c], colRaw[c], row.values[c], &nextKinds[c])) {
                        compatible = false;
                        break;
                    }
                }
            }
            if (compatible) {
                colKinds = std::move(nextKinds);
                bufferedRows.append(std::move(row.values));
                groupBytes += rowBytes;
                continue;
            }
            flush();
        }
        active = true;
        groupStart = i;
        groupPrefix = std::move(row.prefix);
        colKinds.resize(row.values.size());
        colRaw.resize(row.values.size());
        for (int c = 0; c < row.values.size(); ++c) {
            colKinds[c] = row.values[c].kind;
            colRaw[c] = row.values[c].rawText;
        }
        bufferedRows.append(std::move(row.values));
        groupBytes = rowBytes;
    }
    flush();
    return groups;
}

QVector<SqlFileCoalescedChunk> coalesceSingleRowInsertsWithRanges(const QStringList& statements,
                                                                  sql::Dialect dialect,
                                                                  int maxRowsPerStmt,
                                                                  int maxBytesPerStmt) {
    QVector<SqlFileCoalescedChunk> out;
    if (statements.isEmpty())
        return out;
    out.reserve(statements.size());
    if (statements.size() < 2 || maxRowsPerStmt <= 1) {
        for (int i = 0; i < statements.size(); ++i)
            out.append(SqlFileCoalescedChunk{statements.at(i), i, 1});
        return out;
    }
    const int rowCap = qMax(1, maxRowsPerStmt);
    const int byteCap = qMax(256, maxBytesPerStmt);

    QByteArray groupPrefix;
    QStringList groupOriginals;
    QVector<QByteArray> groupTuples;
    int groupStart = 0;
    int groupBytes = 0;

    const auto flushGroup = [&] {
        if (groupTuples.isEmpty())
            return;
        if (groupTuples.size() == 1) {
            out.append(SqlFileCoalescedChunk{groupOriginals.front(), groupStart, 1});
        } else {
            QByteArray merged;
            merged.reserve(groupBytes + 16);
            merged += groupPrefix;
            merged += '\n';
            for (int i = 0; i < groupTuples.size(); ++i) {
                merged += groupTuples.at(i);
                if (i + 1 < groupTuples.size())
                    merged += ",\n";
            }
            out.append(SqlFileCoalescedChunk{QString::fromUtf8(merged), groupStart, int(groupTuples.size())});
        }
        groupPrefix.clear();
        groupOriginals.clear();
        groupTuples.clear();
        groupBytes = 0;
    };

    for (int i = 0; i < statements.size(); ++i) {
        const QString& stmt = statements.at(i);
        const QByteArray utf8 = stmt.toUtf8();
        QByteArray prefix, tuple;
        if (trySplitSimpleSingleRowInsert(utf8, dialect, &prefix, &tuple)) {
            if (!groupTuples.isEmpty() &&
                (prefix != groupPrefix || groupTuples.size() >= rowCap ||
                 groupBytes + tuple.size() + 2 > byteCap)) {
                flushGroup();
            }
            if (groupTuples.isEmpty()) {
                groupStart = i;
                groupPrefix = prefix;
                groupBytes = prefix.size() + 1;
            }
            groupOriginals.append(stmt);
            groupTuples.append(tuple);
            groupBytes += tuple.size() + 2;
        } else {
            flushGroup();
            out.append(SqlFileCoalescedChunk{stmt, i, 1});
        }
    }
    flushGroup();
    return out;
}

QStringList coalesceSingleRowInserts(const QStringList& statements,
                                     sql::Dialect dialect,
                                     int maxRowsPerStmt,
                                     int maxBytesPerStmt) {
    const auto chunks = coalesceSingleRowInsertsWithRanges(statements, dialect, maxRowsPerStmt, maxBytesPerStmt);
    QStringList out;
    out.reserve(chunks.size());
    for (const auto& chunk : chunks)
        out.append(chunk.sql);
    return out;
}

SqlFileBatchExecutor::SqlFileBatchExecutor(
    Database& db,
    const ConnectionProfile& profile,
    sql::Dialect dialect,
    const QueryLimits& resultLimits,
    bool inOuterTransaction,
    bool continueOnError,
    int totalStatements,
    const Cancellation& cancel,
    const SqlFileStatementFailureCallback& onFailure,
    const SqlFileStatementProgressCallback& onProgress)
    : db_(db),
      dialect_(dialect),
      resultLimits_(resultLimits),
      inOuterTransaction_(inOuterTransaction),
      continueOnError_(continueOnError),
      allowBatchCommit_(!inOuterTransaction && supportsSqlFileBatchCommit(profile)),
      useAutoCommitTx_(usesJdbcDriver(profile.driver) ||
                       profile.driver == DatabaseKind::Oracle ||
                       profile.driver == DatabaseKind::OceanBaseOracle),
      totalStatements_(totalStatements),
      cancel_(cancel),
      onFailure_(onFailure),
      onProgress_(onProgress),
      driverSupportsPreparedBatch_(prefersPreparedBatchInsert(profile.driver)),
      allowCoalesce_(supportsMultiRowValuesInsert(profile.driver)) {
    progressTimer_.start();
}

SqlFileBatchExecutor::~SqlFileBatchExecutor() {
    finish();
}

void SqlFileBatchExecutor::finish() {
    if (batchTxOpen_) {
        try { commitBatchTx(false, summary_.cancelled); } catch (...) {}
    }
}

void SqlFileBatchExecutor::reportProgress(std::size_t byteOffset, bool force) {
    if (!onProgress_)
        return;
    if (force || firstProgress_ || progressTimer_.elapsed() >= 80) {
        onProgress_(byteOffset, summary_.attempted, totalStatements_);
        progressTimer_.restart();
        firstProgress_ = false;
    }
}

void SqlFileBatchExecutor::beginBatchTxIfNeeded() {
    if (!allowBatchCommit_ || batchTxOpen_)
        return;
    if (useAutoCommitTx_) {
        db_.setAutoCommit(false);
        batchTxOpen_ = true;
    } else {
        try {
            const auto txRes = db_.transaction(TransactionAction::Begin, cancel_);
            if (txRes.cancelled)
                summary_.cancelled = true;
            else if (txRes.error.isEmpty())
                batchTxOpen_ = true;
        } catch (...) {
            batchTxOpen_ = false;
        }
    }
    uncommittedInBatchTx_ = 0;
}

void SqlFileBatchExecutor::commitBatchTx(bool keepOpen, bool rollback) {
    if (!batchTxOpen_)
        return;
    if (uncommittedInBatchTx_ > 0 || rollback) {
        const auto txRes = db_.transaction(
            rollback ? TransactionAction::Rollback : TransactionAction::Commit,
            rollback ? cancellation() : cancel_);
        if (!rollback && txRes.cancelled)
            summary_.cancelled = true;
        else if (!rollback && !txRes.error.isEmpty() && uncommittedInBatchTx_ > 0 && onFailure_)
            onFailure_(0, {}, 0, txRes.error);
    }
    uncommittedInBatchTx_ = 0;
    if (!useAutoCommitTx_) {
        batchTxOpen_ = false;
    } else if (!keepOpen) {
        try { db_.setAutoCommit(true); } catch (...) {}
        batchTxOpen_ = false;
    }
}

bool SqlFileBatchExecutor::runSingle(const SqlFilePendingDml& item, bool compound) {
    if (cancel_ && cancel_->load()) {
        summary_.cancelled = true;
        return false;
    }
    ++summary_.attempted;
    try {
        const auto outcome = compound
            ? db_.executeDefinition(item.sql, resultLimits_, cancel_)
            : db_.execute(item.sql, resultLimits_, cancel_);
        if (outcome.cancelled || (cancel_ && cancel_->load())) {
            summary_.cancelled = true;
            return false;
        }
        checkOutcome(outcome);
        ++summary_.succeeded;
        if (batchTxOpen_)
            ++uncommittedInBatchTx_;
        return true;
    } catch (const std::exception& error) {
        if (cancel_ && cancel_->load()) {
            summary_.cancelled = true;
            return false;
        }
        if (onFailure_)
            onFailure_(item.statementLine, item.sql, item.spanStartLine, QString::fromUtf8(error.what()));
        if (!continueOnError_ || !db_.healthy())
            summary_.stoppedOnError = true;
        return false;
    }
}

bool requiresNonTransactionalSqlFileDdl(std::string_view statement, sql::Dialect dialect) {
    if (statement.empty())
        return false;
    const auto lexed = sql::lex(statement, dialect);
    QStringList toks;
    toks.reserve(16);
    for (const auto& t : lexed.tokens) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        toks.append(QString::fromUtf8(statement.data() + t.begin, int(t.end - t.begin)).toUpper());
        if (int(toks.size()) >= 16)
            break;
    }
    if (toks.size() < 3)
        return false;
    const QString& t0 = toks.at(0);
    if (dialect == sql::Dialect::SQLServer) {
        if ((t0 == QLatin1String("CREATE") || t0 == QLatin1String("ALTER") || t0 == QLatin1String("DROP")) &&
            toks.at(1) == QLatin1String("PARTITION") &&
            (toks.at(2) == QLatin1String("FUNCTION") || toks.at(2) == QLatin1String("SCHEME"))) {
            return true;
        }
        if (t0 == QLatin1String("ALTER") && toks.at(1) == QLatin1String("DATABASE") &&
            toks.contains(QStringLiteral("ADD")) &&
            (toks.contains(QStringLiteral("FILEGROUP")) || toks.contains(QStringLiteral("FILE")))) {
            return true;
        }
    }
    if (dialect == sql::Dialect::PostgreSQL) {
        if (t0 == QLatin1String("ALTER") && toks.at(1) == QLatin1String("TABLE") &&
            toks.contains(QStringLiteral("DETACH")) &&
            toks.contains(QStringLiteral("PARTITION")) &&
            toks.contains(QStringLiteral("CONCURRENTLY"))) {
            return true;
        }
    }
    return false;
}

void SqlFileBatchExecutor::executeNonDmlStatement(const SqlFilePendingDml& item, bool compound) {
    if (stopped())
        return;
    const QByteArray utf8 = item.sql.toUtf8();
    if (batchTxOpen_ &&
        requiresNonTransactionalSqlFileDdl(std::string_view(utf8.constData(), std::size_t(utf8.size())), dialect_)) {
        commitBatchTx(false, false);
    }
    reportProgress(item.beginOffset, false);
    runSingle(item, compound);
}

void SqlFileBatchExecutor::executeDmlBatch(const std::vector<SqlFilePendingDml>& pending,
                                           const QVector<PreparedInsertBatchGroup>* prebuiltPrepared,
                                           const QVector<SqlFileCoalescedChunk>* prebuiltCoalesced,
                                           bool endOfDmlRun) {
    if (pending.empty()) {
        if (endOfDmlRun && batchTxOpen_)
            commitBatchTx(false, summary_.cancelled);
        return;
    }
    const std::size_t lastOffset = pending.back().beginOffset;
    if (pending.size() == 1 && !batchTxOpen_) {
        reportProgress(pending.front().beginOffset, false);
        runSingle(pending.front(), false);
        return;
    }

    beginBatchTxIfNeeded();
    const int savedAttempted = summary_.attempted;
    const int savedSucceeded = summary_.succeeded;
    bool handledByPrepared = false;

    if (driverSupportsPreparedBatch_ && pending.size() >= 2) {
        QVector<PreparedInsertBatchGroup> localGroups;
        const QVector<PreparedInsertBatchGroup>* groupsPtr = prebuiltPrepared;
        if (!groupsPtr) {
            QStringList batchSqls;
            batchSqls.reserve(int(pending.size()));
            for (const auto& item : pending)
                batchSqls.append(item.sql);
            localGroups = buildPreparedInsertBatches(batchSqls, dialect_, kMaxBatchCount, int(kMaxBatchBytes));
            groupsPtr = &localGroups;
        }
        const auto& groups = *groupsPtr;
        if (!groups.isEmpty()) {
            bool anyExecuted = false;
            bool preparedFailed = false;
            bool failedInPrepared = false;
            bool abortedUnsupported = false;
            int failIdx = 0;
            QString failErr;
            int idx = 0;
            int gIdx = 0;
            while (idx < int(pending.size())) {
                if (cancel_ && cancel_->load()) {
                    summary_.cancelled = true;
                    commitBatchTx(false, true);
                    return;
                }
                if (gIdx < groups.size() && groups[gIdx].startIndex == idx) {
                    const auto& group = groups[gIdx];
                    const auto res = db_.executePreparedBatch(group.sqlTemplate, group.paramRows, cancel_);
                    if (res.cancelled || (cancel_ && cancel_->load())) {
                        summary_.cancelled = true;
                        commitBatchTx(false, true);
                        return;
                    }
                    if (!res.supported) {
                        driverSupportsPreparedBatch_ = false;
                        if (!anyExecuted || batchTxOpen_) {
                            if (batchTxOpen_ && anyExecuted)
                                commitBatchTx(true, true);
                            summary_.attempted = savedAttempted;
                            summary_.succeeded = savedSucceeded;
                            abortedUnsupported = true;
                            break;
                        }
                        preparedFailed = true;
                        failIdx = idx;
                        failErr = QStringLiteral("驱动不支持预编译批量执行");
                        break;
                    }
                    if (res.failedIndex >= 0 || !res.error.isEmpty()) {
                        preparedFailed = true;
                        failedInPrepared = true;
                        failIdx = idx + qBound(0, res.failedIndex >= 0 ? res.failedIndex : 0, group.count - 1);
                        failErr = res.error;
                        break;
                    }
                    summary_.attempted += group.count;
                    summary_.succeeded += group.count;
                    uncommittedInBatchTx_ += group.count;
                    anyExecuted = true;
                    idx += group.count;
                    ++gIdx;
                } else {
                    const int gapEnd = (gIdx < groups.size()) ? groups[gIdx].startIndex : int(pending.size());
                    if (driverSupportsBatch_ && gapEnd - idx >= 2) {
                        QStringList gapSqls;
                        gapSqls.reserve(gapEnd - idx);
                        for (int k = idx; k < gapEnd; ++k)
                            gapSqls.append(pending[std::size_t(k)].sql);
                        const auto res = db_.executeBatch(gapSqls, cancel_);
                        if (res.cancelled || (cancel_ && cancel_->load())) {
                            summary_.cancelled = true;
                            commitBatchTx(false, true);
                            return;
                        }
                        if (!res.supported) {
                            driverSupportsBatch_ = false;
                        } else if (res.failedIndex >= 0 || !res.error.isEmpty()) {
                            preparedFailed = true;
                            failIdx = idx + qBound(0, res.failedIndex >= 0 ? res.failedIndex : 0, gapEnd - idx - 1);
                            failErr = res.error;
                            break;
                        } else {
                            const int n = gapEnd - idx;
                            summary_.attempted += n;
                            summary_.succeeded += n;
                            uncommittedInBatchTx_ += n;
                            anyExecuted = true;
                            idx = gapEnd;
                            continue;
                        }
                    }
                    bool gapOk = true;
                    for (int k = idx; k < gapEnd; ++k) {
                        if (stopped()) { gapOk = false; break; }
                        if (!runSingle(pending[std::size_t(k)], false)) {
                            gapOk = false;
                            if (!batchTxOpen_) break;
                        } else {
                            anyExecuted = true;
                        }
                    }
                    if (!gapOk && stopped()) {
                        if (batchTxOpen_)
                            commitBatchTx(!summary_.stoppedOnError && !summary_.cancelled, summary_.cancelled);
                        reportProgress(lastOffset, true);
                        return;
                    }
                    idx = gapEnd;
                }
            }
            if (!abortedUnsupported) {
                handledByPrepared = true;
                if (!preparedFailed) {
                    if (batchTxOpen_) commitBatchTx(!endOfDmlRun, false);
                } else if (batchTxOpen_) {
                    commitBatchTx(true, true);
                    beginBatchTxIfNeeded();
                    summary_.attempted = savedAttempted;
                    summary_.succeeded = savedSucceeded;
                    int replayFailures = 0;
                    for (const auto& item : pending) {
                        if (stopped()) break;
                        if (!runSingle(item, false) && !summary_.cancelled) ++replayFailures;
                    }
                    if (failedInPrepared && !summary_.cancelled && replayFailures == 0)
                        driverSupportsPreparedBatch_ = false;
                    commitBatchTx(!endOfDmlRun && !summary_.stoppedOnError, summary_.cancelled);
                } else {
                    const int safeIdx = qBound(0, failIdx, int(pending.size()) - 1);
                    summary_.attempted = savedAttempted + safeIdx + 1;
                    summary_.succeeded = savedSucceeded + safeIdx;
                    if (onFailure_) {
                        const QString err = failErr.isEmpty() ? QStringLiteral("批量 SQL 执行失败") : failErr;
                        onFailure_(pending[std::size_t(safeIdx)].statementLine,
                                   pending[std::size_t(safeIdx)].sql,
                                   pending[std::size_t(safeIdx)].spanStartLine, err);
                    }
                    summary_.stoppedOnError = true;
                }
            }
        }
    }

    auto resolveCoalesced = [&]() -> const QVector<SqlFileCoalescedChunk>& {
        static thread_local QVector<SqlFileCoalescedChunk> scratch;
        if (prebuiltCoalesced)
            return *prebuiltCoalesced;
        QStringList batchSqls;
        batchSqls.reserve(int(pending.size()));
        for (const auto& item : pending)
            batchSqls.append(item.sql);
        scratch = coalesceSingleRowInsertsWithRanges(batchSqls, dialect_, kCoalesceMaxRows, kCoalesceMaxBytes);
        return scratch;
    };

    bool handledByBatch = handledByPrepared;
    if (!handledByPrepared && driverSupportsBatch_) {
        QStringList batchSqls;
        bool usedCoalesce = false;
        if (allowCoalesce_ && pending.size() >= 2) {
            const auto& chunks = resolveCoalesced();
            usedCoalesce = chunks.size() < int(pending.size());
            batchSqls.reserve(chunks.size());
            for (const auto& c : chunks) batchSqls.append(c.sql);
        } else {
            batchSqls.reserve(int(pending.size()));
            for (const auto& item : pending) batchSqls.append(item.sql);
        }
        const auto res = db_.executeBatch(batchSqls, cancel_);
        if (res.cancelled || (cancel_ && cancel_->load())) {
            summary_.cancelled = true;
            commitBatchTx(false, true);
            return;
        }
        if (!res.supported) {
            driverSupportsBatch_ = false;
        } else {
            handledByBatch = true;
            if (res.failedIndex < 0 && res.error.isEmpty()) {
                const int n = int(pending.size());
                summary_.attempted += n;
                summary_.succeeded += n;
                uncommittedInBatchTx_ += n;
                if (batchTxOpen_) commitBatchTx(!endOfDmlRun, false);
            } else if (batchTxOpen_) {
                commitBatchTx(true, true);
                beginBatchTxIfNeeded();
                summary_.attempted = savedAttempted;
                summary_.succeeded = savedSucceeded;
                int replayFailures = 0;
                for (const auto& item : pending) {
                    if (stopped()) break;
                    if (!runSingle(item, false) && !summary_.cancelled) ++replayFailures;
                }
                if (usedCoalesce && !summary_.cancelled && replayFailures == 0)
                    allowCoalesce_ = false;
                commitBatchTx(!endOfDmlRun && !summary_.stoppedOnError, summary_.cancelled);
            } else {
                const int total = int(pending.size());
                const int idx = usedCoalesce ? 0 : qBound(0, res.failedIndex >= 0 ? res.failedIndex : 0, total - 1);
                const int okBefore = usedCoalesce ? 0 : qBound(0, res.succeeded, idx);
                summary_.attempted += okBefore + 1;
                summary_.succeeded += okBefore;
                if (onFailure_) {
                    const QString err = res.error.isEmpty() ? QStringLiteral("批量 SQL 执行失败") : res.error;
                    onFailure_(pending[std::size_t(idx)].statementLine,
                               pending[std::size_t(idx)].sql,
                               pending[std::size_t(idx)].spanStartLine, err);
                }
                if (inOuterTransaction_ || !continueOnError_ || !db_.healthy()) {
                    summary_.stoppedOnError = true;
                } else {
                    for (int i = idx + 1; i < total; ++i) {
                        if (stopped()) break;
                        runSingle(pending[std::size_t(i)], false);
                    }
                }
            }
        }
    }

    if (!handledByBatch) {
        bool handledByCoalesce = false;
        if (allowCoalesce_ && pending.size() >= 2) {
            const auto& chunks = resolveCoalesced();
            if (chunks.size() < int(pending.size())) {
                handledByCoalesce = true;
                bool failed = false;
                int failChunkIdx = 0;
                QString failErr;
                for (int ci = 0; ci < chunks.size(); ++ci) {
                    if (cancel_ && cancel_->load()) {
                        summary_.cancelled = true;
                        if (batchTxOpen_) commitBatchTx(false, true);
                        return;
                    }
                    try {
                        const auto outcome = db_.execute(chunks[ci].sql, resultLimits_, cancel_);
                        if (outcome.cancelled || (cancel_ && cancel_->load())) {
                            summary_.cancelled = true;
                            if (batchTxOpen_) commitBatchTx(false, true);
                            return;
                        }
                        checkOutcome(outcome);
                        summary_.attempted += chunks[ci].count;
                        summary_.succeeded += chunks[ci].count;
                        if (batchTxOpen_) uncommittedInBatchTx_ += chunks[ci].count;
                    } catch (const std::exception& err) {
                        if (cancel_ && cancel_->load()) {
                            summary_.cancelled = true;
                            if (batchTxOpen_) commitBatchTx(false, true);
                            return;
                        }
                        failed = true;
                        failChunkIdx = ci;
                        failErr = QString::fromUtf8(err.what());
                        break;
                    }
                }
                if (!failed) {
                    if (batchTxOpen_) commitBatchTx(!endOfDmlRun, false);
                } else if (batchTxOpen_) {
                    commitBatchTx(true, true);
                    beginBatchTxIfNeeded();
                    summary_.attempted = savedAttempted;
                    summary_.succeeded = savedSucceeded;
                    int replayFailures = 0;
                    for (const auto& item : pending) {
                        if (stopped()) break;
                        if (!runSingle(item, false) && !summary_.cancelled) ++replayFailures;
                    }
                    if (!summary_.cancelled && replayFailures == 0)
                        allowCoalesce_ = false;
                    commitBatchTx(!endOfDmlRun && !summary_.stoppedOnError, summary_.cancelled);
                } else {
                    const auto& fc = chunks[failChunkIdx];
                    const int safeIdx = qBound(0, fc.startIndex, int(pending.size()) - 1);
                    ++summary_.attempted;
                    if (onFailure_) {
                        onFailure_(pending[std::size_t(safeIdx)].statementLine,
                                   pending[std::size_t(safeIdx)].sql,
                                   pending[std::size_t(safeIdx)].spanStartLine, failErr);
                    }
                    if (inOuterTransaction_ || !continueOnError_ || !db_.healthy()) {
                        summary_.stoppedOnError = true;
                    } else {
                        allowCoalesce_ = false;
                        for (int i = fc.startIndex + fc.count; i < int(pending.size()); ++i) {
                            if (stopped()) break;
                            runSingle(pending[std::size_t(i)], false);
                        }
                    }
                }
            }
        }
        if (!handledByCoalesce) {
            for (const auto& item : pending) {
                if (stopped()) break;
                runSingle(item, false);
            }
            if (batchTxOpen_)
                commitBatchTx(!endOfDmlRun && !summary_.stoppedOnError, summary_.cancelled);
        }
    }
    reportProgress(lastOffset, true);
}

SqlFileBatchRunSummary executeSqlFileStatementsBatched(
    Database& db,
    const ConnectionProfile& profile,
    std::string_view source,
    const std::vector<sql::StatementSpan>& statements,
    sql::Dialect dialect,
    const QueryLimits& resultLimits,
    bool inOuterTransaction,
    bool continueOnError,
    const Cancellation& cancel,
    const SqlFileStatementFailureCallback& onFailure,
    const SqlFileStatementProgressCallback& onProgress) {
    SqlFileBatchExecutor executor(db, profile, dialect, resultLimits, inOuterTransaction,
                                  continueOnError, int(statements.size()), cancel, onFailure, onProgress);
    std::vector<SqlFilePendingDml> pending;
    pending.reserve(kMaxBatchCount);
    std::size_t pendingBytes = 0;

    int line = 1;
    std::size_t previous = 0;
    for (const auto& span : statements) {
        if (cancel && cancel->load()) {
            executor.finish();
            auto s = executor.summary();
            s.cancelled = true;
            return s;
        }
        if (executor.stopped())
            break;
        const auto sourceSql = sql::statementSource(source, span, dialect);
        line += int(std::count(source.data() + previous, source.data() + span.begin, '\n'));
        previous = span.begin;
        const auto leading = sourceSql.find_first_not_of(" \t\r\n");
        const auto statementLine = line + int(std::count(sourceSql.begin(), sourceSql.begin() + qMin(leading, sourceSql.size()), '\n'));
        const QString statement = QString::fromUtf8(sourceSql.data(), int(sourceSql.size()));
        if (!span.compound && isBatchableSqlFileDml(sourceSql, dialect)) {
            pending.push_back(SqlFilePendingDml{statement, statementLine, line, span.begin});
            pendingBytes += sourceSql.size();
            if (int(pending.size()) >= kMaxBatchCount || pendingBytes >= kMaxBatchBytes) {
                executor.executeDmlBatch(pending, nullptr, nullptr, false);
                pending.clear();
                pendingBytes = 0;
            }
        } else {
            executor.executeDmlBatch(pending, nullptr, nullptr, true);
            pending.clear();
            pendingBytes = 0;
            if (executor.stopped())
                break;
            executor.executeNonDmlStatement(SqlFilePendingDml{statement, statementLine, line, span.begin}, span.compound);
        }
    }
    executor.executeDmlBatch(pending, nullptr, nullptr, true);
    executor.finish();
    return executor.summary();
}

} // namespace quesail
