#include "quesail/sql_folding.hpp"

#include <QByteArray>
#include <QStringList>
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace quesail {
namespace {

std::string toUpperAscii(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return out;
}

std::string_view tokenSlice(std::string_view src, const sql::Token &tok) {
    if (tok.begin >= tok.end || tok.end > src.size())
        return {};
    return src.substr(tok.begin, tok.end - tok.begin);
}

int kindPriority(SqlFoldKind kind) {
    switch (kind) {
    case SqlFoldKind::Cte: return 5;
    case SqlFoldKind::Subquery: return 4;
    case SqlFoldKind::Block: return 3;
    case SqlFoldKind::Comment: return 2;
    case SqlFoldKind::Statement: return 1;
    }
    return 0;
}

bool isBlockComment(std::string_view src, const sql::Token &tok) {
    const auto slice = tokenSlice(src, tok);
    return slice.size() >= 2 && slice[0] == '/' && slice[1] == '*';
}

QString makeStatementLabel(std::string_view src, const std::vector<sql::Token> &tokens,
                           std::size_t begin, std::size_t end) {
    QStringList words;
    auto it = std::lower_bound(tokens.begin(), tokens.end(), begin,
                               [](const sql::Token &tok, std::size_t off) { return tok.begin < off; });
    for (; it != tokens.end() && it->end <= end && words.size() < 4; ++it) {
        if (it->kind == sql::TokenKind::Comment)
            continue;
        const auto slice = tokenSlice(src, *it);
        if (!slice.empty())
            words.append(QString::fromUtf8(slice.data(), static_cast<int>(slice.size())));
    }
    if (words.isEmpty())
        return QStringLiteral("SQL");
    QString joined = words.join(QLatin1Char(' '));
    if (joined.size() > 40)
        joined = joined.left(40);
    return joined;
}

struct ParenEntry {
    int startLine = 0;
    bool isCte = false;
    QString cteName;
    bool checkedFirstInner = false;
    bool isQuery = false;
};

struct BlockEntry {
    int startLine = 0;
    bool isCase = false;
};

} // namespace

QVector<SqlFoldRegion> findSqlFoldRegions(const QString &sql, sql::Dialect dialect) {
    if (sql.isEmpty())
        return {};

    const QByteArray utf8 = sql.toUtf8();
    const std::string_view src(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    if (src.empty())
        return {};

    std::vector<std::size_t> lineStarts;
    lineStarts.push_back(0);
    for (std::size_t i = 0; i < src.size(); ++i) {
        if (src[i] == '\n')
            lineStarts.push_back(i + 1);
    }

    const auto lineAt = [&](std::size_t offset) -> int {
        const std::size_t clamped = std::min(offset, src.size());
        auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), clamped);
        return static_cast<int>(std::distance(lineStarts.begin(), it)) - 1;
    };

    const auto trimmedLastCharOffset = [&](std::size_t begin, std::size_t end) -> std::size_t {
        std::size_t pos = std::min(end, src.size());
        while (pos > begin && std::isspace(static_cast<unsigned char>(src[pos - 1])))
            --pos;
        return pos > begin ? pos - 1 : begin;
    };

    const auto lexed = sql::lex(src, dialect);
    const auto &tokens = lexed.tokens;

    QVector<SqlFoldRegion> regions;
    const auto addRegion = [&](int startLine, int endLine, SqlFoldKind kind, const QString &label) {
        if (endLine > startLine)
            regions.push_back(SqlFoldRegion{startLine, endLine, kind, label});
    };

    // 1. Top-level multi-line statements (best-effort; incomplete SQL during editing may throw).
    try {
        const auto statements = sql::splitStatements(src, dialect);
        for (const auto &span : statements) {
            auto first = std::lower_bound(tokens.begin(), tokens.end(), span.begin,
                                          [](const sql::Token &tok, std::size_t off) { return tok.begin < off; });
            while (first != tokens.end() && first->begin < span.end && first->kind == sql::TokenKind::Comment)
                ++first;
            if (first == tokens.end() || first->begin >= span.end)
                continue;
            const int startLine = lineAt(first->begin);
            const int endLine = lineAt(trimmedLastCharOffset(first->begin, span.end));
            addRegion(startLine, endLine, SqlFoldKind::Statement,
                      makeStatementLabel(src, tokens, first->begin, span.end));
        }
    } catch (...) {
        // Incomplete scripts fall back to lexical comment/block/parenthesis regions below.
    }

    // Build compact index of non-comment token indices for structural lookbehind/lookahead.
    std::vector<std::size_t> codeTokenIndices;
    codeTokenIndices.reserve(tokens.size());
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].kind != sql::TokenKind::Comment)
            codeTokenIndices.push_back(i);
    }

    // 2. Multi-line block comments (/* ... */) and consecutive standalone line comments (-- / # / //).
    int prevCodeLine = -1;
    bool inLineCommentRun = false;
    int commentRunStartLine = -1;
    int commentRunLastLine = -1;

    const auto flushLineCommentRun = [&] {
        if (inLineCommentRun && commentRunLastLine > commentRunStartLine)
            addRegion(commentRunStartLine, commentRunLastLine, SqlFoldKind::Comment, QStringLiteral("-- ..."));
        inLineCommentRun = false;
        commentRunStartLine = -1;
        commentRunLastLine = -1;
    };

    for (const auto &tok : tokens) {
        if (tok.kind != sql::TokenKind::Comment) {
            flushLineCommentRun();
            prevCodeLine = lineAt(trimmedLastCharOffset(tok.begin, tok.end));
            continue;
        }
        const int tokStartLine = lineAt(tok.begin);
        const int tokEndLine = lineAt(trimmedLastCharOffset(tok.begin, tok.end));
        if (isBlockComment(src, tok)) {
            flushLineCommentRun();
            addRegion(tokStartLine, tokEndLine, SqlFoldKind::Comment, QStringLiteral("/* ... */"));
        } else {
            if (inLineCommentRun && tokStartLine == commentRunLastLine + 1) {
                commentRunLastLine = tokEndLine;
            } else {
                flushLineCommentRun();
                // Only start a consecutive line comment fold on standalone comment lines.
                if (tokStartLine > prevCodeLine) {
                    inLineCommentRun = true;
                    commentRunStartLine = tokStartLine;
                    commentRunLastLine = tokEndLine;
                }
            }
        }
    }
    flushLineCommentRun();

    // Helper: inspect whether a '(' at codePos opens a CTE body:
    // WITH [RECURSIVE] name [(cols)] AS [NOT] [MATERIALIZED] (
    // or ..., name [(cols)] AS [NOT] [MATERIALIZED] (
    const auto detectCteHeader = [&](std::size_t openCodePos, QString &outName) -> bool {
        if (openCodePos < 2)
            return false;
        std::size_t pos = openCodePos;
        const auto wordAt = [&](std::size_t cp) -> std::string {
            const auto &t = tokens[codeTokenIndices[cp]];
            if (t.kind != sql::TokenKind::Word)
                return {};
            return toUpperAscii(tokenSlice(src, t));
        };
        const auto symAt = [&](std::size_t cp) -> std::string_view {
            const auto &t = tokens[codeTokenIndices[cp]];
            if (t.kind != sql::TokenKind::Symbol)
                return {};
            return tokenSlice(src, t);
        };

        // Optional [NOT] MATERIALIZED right before '('
        if (pos > 0 && wordAt(pos - 1) == "MATERIALIZED") {
            --pos;
            if (pos > 0 && wordAt(pos - 1) == "NOT")
                --pos;
        }
        if (pos == 0 || wordAt(pos - 1) != "AS")
            return false;
        --pos;

        // Optional CTE column list: name (col1, col2) AS (
        if (pos > 0 && symAt(pos - 1) == ")") {
            int depth = 1;
            --pos;
            while (pos > 0 && depth > 0) {
                --pos;
                if (symAt(pos) == ")")
                    ++depth;
                else if (symAt(pos) == "(")
                    --depth;
            }
            if (depth != 0)
                return false;
        }

        if (pos == 0)
            return false;
        const auto &nameTok = tokens[codeTokenIndices[pos - 1]];
        if (nameTok.kind != sql::TokenKind::Word && nameTok.kind != sql::TokenKind::Identifier)
            return false;
        const auto nameSlice = tokenSlice(src, nameTok);
        outName = QString::fromUtf8(nameSlice.data(), static_cast<int>(nameSlice.size()));
        --pos;

        if (pos == 0)
            return false;
        const std::string prevWord = wordAt(pos - 1);
        if (prevWord == "WITH")
            return true;
        if (prevWord == "RECURSIVE" && pos >= 2 && wordAt(pos - 2) == "WITH")
            return true;
        if (symAt(pos - 1) == "," && pos >= 2 && symAt(pos - 2) == ")")
            return true;
        return false;
    };

    // 3. Matched (...) CTE/Subquery/Block and BEGIN/CASE ... END blocks.
    std::vector<ParenEntry> parenStack;
    std::vector<BlockEntry> blockStack;
    bool insideWithClause = false;

    for (std::size_t cp = 0; cp < codeTokenIndices.size(); ++cp) {
        const auto &tok = tokens[codeTokenIndices[cp]];
        const auto slice = tokenSlice(src, tok);
        const std::string upper = tok.kind == sql::TokenKind::Word ? toUpperAscii(slice) : std::string{};

        if (!parenStack.empty() && !parenStack.back().checkedFirstInner) {
            auto &top = parenStack.back();
            top.checkedFirstInner = true;
            if (upper == "SELECT" || upper == "WITH" || upper == "VALUES" || upper == "TABLE" ||
                (tok.kind == sql::TokenKind::Symbol && slice == "(")) {
                top.isQuery = true;
            }
        }

        if (tok.kind == sql::TokenKind::Symbol && slice == "(") {
            ParenEntry entry;
            entry.startLine = lineAt(tok.begin);
            QString cteName;
            if (detectCteHeader(cp, cteName)) {
                entry.isCte = true;
                entry.cteName = cteName;
                insideWithClause = true;
            }
            parenStack.push_back(std::move(entry));
            continue;
        }

        if (tok.kind == sql::TokenKind::Symbol && slice == ")") {
            if (!parenStack.empty()) {
                const auto entry = std::move(parenStack.back());
                parenStack.pop_back();
                const int endLine = lineAt(tok.begin);
                if (endLine > entry.startLine) {
                    if (entry.isCte && (entry.isQuery || insideWithClause)) {
                        const QString label = entry.cteName.isEmpty()
                                                  ? QStringLiteral("CTE")
                                                  : QStringLiteral("CTE %1").arg(entry.cteName);
                        addRegion(entry.startLine, endLine, SqlFoldKind::Cte, label);
                    } else if (entry.isQuery) {
                        addRegion(entry.startLine, endLine, SqlFoldKind::Subquery, QStringLiteral("Subquery"));
                    } else {
                        addRegion(entry.startLine, endLine, SqlFoldKind::Block, QStringLiteral("(...)"));
                    }
                }
            }
            continue;
        }

        if (tok.kind != sql::TokenKind::Word) {
            if (tok.kind == sql::TokenKind::Symbol && slice == ";")
                insideWithClause = false;
            continue;
        }

        if (upper == "WITH" && parenStack.empty()) {
            insideWithClause = true;
            continue;
        }
        if (insideWithClause && parenStack.empty() &&
            (upper == "SELECT" || upper == "INSERT" || upper == "UPDATE" || upper == "DELETE" || upper == "MERGE")) {
            insideWithClause = false;
        }

        const auto nextCodeWord = [&](std::size_t lookPos) -> std::string {
            if (lookPos + 1 >= codeTokenIndices.size())
                return {};
            const auto &nt = tokens[codeTokenIndices[lookPos + 1]];
            return nt.kind == sql::TokenKind::Word ? toUpperAscii(tokenSlice(src, nt)) : std::string{};
        };
        const auto nextCodeSymbol = [&](std::size_t lookPos) -> std::string_view {
            if (lookPos + 1 >= codeTokenIndices.size())
                return {};
            const auto &nt = tokens[codeTokenIndices[lookPos + 1]];
            return nt.kind == sql::TokenKind::Symbol ? tokenSlice(src, nt) : std::string_view{};
        };

        if (upper == "BEGIN") {
            const std::string nextW = nextCodeWord(cp);
            const std::string_view nextS = nextCodeSymbol(cp);
            if (nextW == "TRANSACTION" || nextW == "TRAN" || nextW == "WORK" || nextS == ";")
                continue;
            blockStack.push_back(BlockEntry{lineAt(tok.begin), false});
        } else if (upper == "CASE") {
            blockStack.push_back(BlockEntry{lineAt(tok.begin), true});
        } else if (upper == "END") {
            const std::string nextW = nextCodeWord(cp);
            if (nextW == "IF" || nextW == "LOOP" || nextW == "WHILE" || nextW == "FOR" || nextW == "REPEAT") {
                ++cp; // Skip END <control> suffix without popping BEGIN/CASE.
                continue;
            }
            if (!blockStack.empty()) {
                const auto entry = blockStack.back();
                blockStack.pop_back();
                int endLine = lineAt(tok.end > 0 ? tok.end - 1 : tok.begin);
                if (nextW == "CASE" || nextW == "TRY" || nextW == "CATCH") {
                    const auto &suffixTok = tokens[codeTokenIndices[++cp]];
                    endLine = lineAt(suffixTok.end > 0 ? suffixTok.end - 1 : suffixTok.begin);
                }
                addRegion(entry.startLine, endLine, SqlFoldKind::Block,
                          entry.isCase ? QStringLiteral("CASE ... END") : QStringLiteral("BEGIN ... END"));
            }
        }
    }

    // 4. Sort by (startLine, -endLine, -priority) and deduplicate identical (startLine, endLine).
    std::sort(regions.begin(), regions.end(), [](const SqlFoldRegion &a, const SqlFoldRegion &b) {
        if (a.startLine != b.startLine)
            return a.startLine < b.startLine;
        if (a.endLine != b.endLine)
            return a.endLine > b.endLine;
        return kindPriority(a.kind) > kindPriority(b.kind);
    });

    QVector<SqlFoldRegion> deduped;
    deduped.reserve(regions.size());
    for (const auto &region : regions) {
        if (!deduped.isEmpty() && deduped.back().startLine == region.startLine &&
            deduped.back().endLine == region.endLine) {
            continue;
        }
        deduped.push_back(region);
    }
    return deduped;
}

} // namespace quesail
