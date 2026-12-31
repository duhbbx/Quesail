#include "quesail/sql_folding.hpp"
#include "quesail/sql/sqlserver_control.hpp"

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
    static constexpr struct { SqlFoldKind kind; int prio; } kTable[] = {
        {SqlFoldKind::NamedRegion, 6}, {SqlFoldKind::Cte, 5}, {SqlFoldKind::Join, 3},
        {SqlFoldKind::Subquery, 4}, {SqlFoldKind::Block, 3}, {SqlFoldKind::Comment, 2},
        {SqlFoldKind::Statement, 1},
    };
    for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
        if (kTable[i].kind == kind)
            return kTable[i].prio;
    }
    return 0;
}

bool startsLine(std::string_view src, std::size_t offset) {
    while (offset && (src[offset - 1] == ' ' || src[offset - 1] == '\t'))
        --offset;
    return !offset || src[offset - 1] == '\n' || src[offset - 1] == '\r';
}

enum class Marker { None, Open, Close };

Marker regionMarker(std::string_view src, const sql::Token &tok, QString *label = nullptr) {
    auto text = tokenSlice(src, tok);
    if (text.empty() || !startsLine(src, tok.begin))
        return Marker::None;
    if (text.substr(0, 2) == "--") {
        text.remove_prefix(2);
    } else if (text.size() >= 4 && text.substr(0, 2) == "/*" && text.substr(text.size() - 2) == "*/") {
        const auto next = src.find_first_not_of(" \t", tok.end);
        if (next != src.npos && src[next] != '\n' && src[next] != '\r')
            return Marker::None;
        text = text.substr(2, text.size() - 4);
    } else {
        return Marker::None;
    }
    if (text.find('\n') != text.npos)
        return Marker::None;
    text.remove_prefix(std::min(text.size(), text.find_first_not_of(" \t")));
    if (!text.empty() && text.front() == '#')
        text.remove_prefix(1);
    const auto name = text.substr(0, text.find_first_of(" \t\r"));
    if (name.size() == 9 && toUpperAscii(name) == "ENDREGION")
        return Marker::Close;
    if (name.size() != 6 || toUpperAscii(name) != "REGION")
        return Marker::None;
    text.remove_prefix(name.size());
    if (label)
        *label = QString::fromUtf8(text.data(), int(text.size())).trimmed();
    return Marker::Open;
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

// Only descend one level into an explicit PostgreSQL procedural body.
// Ordinary strings, comments and quoted identifiers stay opaque.
void collectBlocks(std::string_view src, sql::Dialect dialect, const std::vector<sql::Token> &tokens,
                   std::size_t base, std::vector<SqlBlockPair> &pairs) {
    using Kind = sql::TokenKind;
    using Dialect = sql::Dialect;
    struct Frame { sql::Token opening; std::string kind; };
    std::vector<Frame> stack;
    const bool mysql = dialect == Dialect::MySQL;
    const bool tsql = dialect == Dialect::SQLServer;
    const bool procedural = mysql || dialect == Dialect::Oracle || (base && sql::isPostgresLexicalDialect(dialect));
    const auto text = [&](std::size_t i) { return tokenSlice(src, tokens[i]); };
    const auto code = [&](std::size_t i) {
        while (i < tokens.size() && tokens[i].kind == Kind::Comment) ++i;
        return i;
    };
    const auto word = [&](std::size_t i) {
        if (i >= tokens.size() || tokens[i].kind != Kind::Word || text(i).size() > 16) return std::string{};
        return toUpperAscii(text(i));
    };
    const auto joined = [&](sql::Token first, std::size_t last) {
        if (src.substr(first.end, tokens[last].begin - first.end).find_first_not_of(" \t") == std::string_view::npos)
            first.end = tokens[last].end;
        return first;
    };
    std::string previous;
    bool dollarDelimiter = false;
    bool routine = false, plpgsql = false, doLanguage = false;
    for (auto i = code(0); i < tokens.size(); i = code(i + 1)) {
        auto tok = tokens[i];
        auto current = word(i);
        if (current == "DELIMITER" && mysql) {
            const auto pos = src.find_first_not_of(" \t", tok.end);
            dollarDelimiter = pos != std::string_view::npos && src.substr(pos, 2) == "$$";
        }
        if (dollarDelimiter && current == "END$$") {
            current = "END";
            tok.end -= 2;
        }
        if (tsql && current == "GO" && !stack.empty()) {
            auto pos = tok.begin;
            while (pos && (src[pos - 1] == ' ' || src[pos - 1] == '\t')) --pos;
            if (!pos || src[pos - 1] == '\n' || src[pos - 1] == '\r') {
                const auto end = src.find_first_of("\r\n", tok.end);
                if (sql::detail::sqlServerGoLine(src.substr(tok.begin, end - tok.begin))) stack.clear();
            }
        }
        if (!base && sql::isPostgresLexicalDialect(dialect)) {
            if (current == "FUNCTION" || current == "PROCEDURE") routine = true;
            if (tok.kind == Kind::Symbol && text(i) == ";") routine = plpgsql = false;
            if (current == "LANGUAGE") doLanguage = previous == "DO";
            if (previous == "LANGUAGE") plpgsql = current == "PLPGSQL";
            const auto next = tok.kind == Kind::String ? code(i + 1) : tokens.size();
            const bool hasLanguage = word(next) == "LANGUAGE";
            const bool proceduralBody = hasLanguage ? word(code(next + 1)) == "PLPGSQL" : plpgsql;
            if (tok.kind == Kind::String && ((previous == "DO" && (!hasLanguage || proceduralBody)) ||
                (doLanguage && previous == "PLPGSQL" && plpgsql) || (routine && previous == "AS" && proceduralBody)) &&
                !text(i).empty() && text(i).front() == '$') {
                const auto end = text(i).find('$', 1);
                if (end != std::string_view::npos && text(i).size() >= 2 * (end + 1) &&
                    text(i).substr(0, end + 1) == text(i).substr(text(i).size() - end - 1)) {
                    const auto body = text(i).substr(end + 1, text(i).size() - 2 * (end + 1));
                    collectBlocks(body, dialect, sql::lex(body, dialect).tokens, tok.begin + end + 1, pairs);
                }
                routine = false;
            }
        }
        if (current == "BEGIN") {
            const auto j = code(i + 1);
            const auto next = word(j);
            if (next != "TRANSACTION" && next != "TRAN" && next != "WORK" && next != "ISOLATION" &&
                !(dialect == Dialect::SQLite && (next == "IMMEDIATE" || next == "DEFERRED" || next == "EXCLUSIVE")) &&
                !(tsql && (next == "DISTRIBUTED" || next == "DIALOG" || next == "CONVERSATION")) &&
                !(j < tokens.size() && text(j) == ";")) {
                if (tsql && (next == "TRY" || next == "CATCH")) {
                    stack.push_back({joined(tok, j), next});
                    i = j;
                } else stack.push_back({tok, "BEGIN"});
            }
        } else if (current == "CASE") {
            stack.push_back({tok, current});
        } else if (current == "END") {
            const auto j = code(i + 1);
            const auto suffix = word(j);
            // A pasted END IF; must not consume an outer BEGIN even under a different
            // dialect. In T-SQL, a new IF condition can also follow a plain END.
            const bool control = suffix == "IF" || suffix == "LOOP" || suffix == "WHILE" ||
                                 suffix == "REPEAT" || suffix == "FOR";
            const auto after = control ? code(j + 1) : tokens.size();
            const bool named = suffix == "CASE" || (tsql && (suffix == "TRY" || suffix == "CATCH")) ||
                (control && (procedural || (after < tokens.size() && text(after) == ";")));
            if (named) {
                tok = joined(tok, j);
                i = j;
            }
            if (!stack.empty() && (named ? stack.back().kind == suffix :
                    stack.back().kind == "BEGIN" || stack.back().kind == "CASE")) {
                auto start = stack.back().opening;
                stack.pop_back();
                start.begin += base;
                start.end += base;
                tok.begin += base;
                tok.end += base;
                pairs.push_back({start, tok});
            }
        } else if (procedural && !stack.empty()) {
            // IF(...) in a SELECT is a scalar expression, not a block.
            const bool statement = previous == "BEGIN" || previous == ";" || previous == ":" ||
                previous == "THEN" || previous == "ELSE" || previous == "LOOP" || previous == "DO" ||
                previous == "REPEAT";
            if ((statement && (current == "IF" || (mysql && (current == "WHILE" || current == "REPEAT")))) ||
                (current == "LOOP" && (!mysql || statement)))
                stack.push_back({tok, current});
        }
        previous = tok.kind == Kind::Symbol ? std::string(text(i)) : current;
    }
}
} // namespace

std::vector<SqlBlockPair> sqlBlockPairs(std::string_view source, sql::Dialect dialect,
                                        const std::vector<sql::Token> &tokens) {
    std::vector<SqlBlockPair> pairs;
    collectBlocks(source, dialect, tokens, 0, pairs);
    return pairs;
}

std::vector<SqlFoldSpan> sqlNamedFolds(std::string_view source, const std::vector<sql::Token> &tokens) {
    std::vector<SqlFoldSpan> spans;
    std::vector<std::size_t> stack;
    for (const auto &tok : tokens) {
        if (tok.kind != sql::TokenKind::Comment)
            continue;
        QString label;
        const auto marker = regionMarker(source, tok, &label);
        if (marker == Marker::Open) {
            spans.push_back({tok.begin, 0, label, int(stack.size())});
            stack.push_back(spans.size() - 1);
        } else if (marker == Marker::Close && !stack.empty()) {
            spans[stack.back()].end = tok.end;
            stack.pop_back();
        }
    }
    spans.erase(std::remove_if(spans.begin(), spans.end(), [](const auto &s) { return !s.end; }), spans.end());
    return spans;
}

std::vector<SqlFoldSpan> sqlJoinFolds(std::string_view source, const std::vector<sql::Token> &tokens) {
    // A nested query owns its FROM list. Its WHERE and commas cannot terminate the outer JOIN.
    struct Frame {
        bool from = false;
        std::size_t start = std::string_view::npos;
    };
    std::vector<SqlFoldSpan> spans;
    std::vector<Frame> frames(1);
    const auto finish = [&](std::size_t boundary) {
        auto &start = frames.back().start;
        if (start == source.npos)
            return;
        auto end = boundary;
        if (boundary < source.size() && !startsLine(source, boundary) &&
            (!boundary || (source[boundary - 1] != ';' && source[boundary - 1] != ','))) {
            // Leave a shared line visible if the next clause starts on it.
            while (end > start && source[end - 1] != '\n')
                --end;
        }
        while (end > start && std::isspace(static_cast<unsigned char>(source[end - 1])))
            --end;
        if (end > start && source.substr(start, end - start).find('\n') != source.npos)
            spans.push_back({start, end, QStringLiteral("JOIN")});
        start = source.npos;
    };
    const auto wordAt = [&](std::size_t i) {
        return tokens[i].kind == sql::TokenKind::Word ? toUpperAscii(tokenSlice(source, tokens[i])) : std::string();
    };
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const auto &tok = tokens[i];
        const auto text = tokenSlice(source, tok);
        if (text.empty())
            continue;
        if (tok.kind == sql::TokenKind::Comment) {
            if (regionMarker(source, tok) != Marker::None)
                finish(tok.begin);
            continue;
        }
        auto &current = frames.back();
        if (tok.kind == sql::TokenKind::Symbol) {
            if (text == "(") {
                frames.emplace_back();
            } else if (text == ")") {
                finish(tok.begin);
                if (frames.size() > 1)
                    frames.pop_back();
            } else if (text == ";" || text == ",") {
                finish(tok.end);
                if (text == ";")
                    current.from = false;
            }
            continue;
        }
        const auto word = wordAt(i);
        if (word == "FROM") {
            current.from = true;
        } else if (current.from && word == "JOIN") {
            auto start = tok.begin;
            for (auto j = i; j > 0;) {
                if (tokens[--j].kind == sql::TokenKind::Comment)
                    continue;
                const auto prefix = wordAt(j);
                if (prefix != "LEFT" && prefix != "RIGHT" && prefix != "FULL" && prefix != "OUTER" &&
                    prefix != "INNER" && prefix != "CROSS" && prefix != "NATURAL")
                    break;
                start = tokens[j].begin;
            }
            finish(start);
            if (startsLine(source, start))
                current.start = start;
        } else if (current.from && (word == "WHERE" || word == "GROUP" || word == "HAVING" ||
                   word == "ORDER" || word == "WINDOW" || word == "QUALIFY" || word == "LIMIT" ||
                   word == "OFFSET" || word == "FETCH" || word == "UNION" || word == "EXCEPT" ||
                   word == "INTERSECT" || word == "RETURNING" || word == "FOR")) {
            finish(tok.begin);
            current.from = false;
        }
    }
    finish(source.size());
    return spans;
}

int sqlFoldDisplayEnd(std::string_view source, const std::vector<std::size_t> &lineStarts,
                      std::size_t end) {
    if (!end || end > source.size() || lineStarts.empty())
        return -1;
    const auto next = std::upper_bound(lineStarts.begin(), lineStarts.end(), end - 1);
    const int last = int(next - lineStarts.begin()) - 1;
    const auto stop = next == lineStarts.end() ? source.size() : *next;
    const auto suffix = source.substr(end, stop - end);
    return suffix.find_first_not_of(" \t\r\n;,") == std::string_view::npos ? last : last - 1;
}

static QVector<SqlFoldRegion> collectFoldRegions(const QString &sql, sql::Dialect dialect, bool forEditor) {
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

    const auto foldEnd = [&](std::size_t end) {
        return forEditor ? sqlFoldDisplayEnd(src, lineStarts, end) : lineAt(end - 1);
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

    for (const auto &span : sqlNamedFolds(src, tokens))
        addRegion(lineAt(span.begin), foldEnd(span.end), SqlFoldKind::NamedRegion, span.label);
    for (const auto &span : sqlJoinFolds(src, tokens))
        addRegion(lineAt(span.begin), foldEnd(span.end), SqlFoldKind::Join, span.label);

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
            const int endLine = foldEnd(trimmedLastCharOffset(first->begin, span.end) + 1);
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
        if (regionMarker(src, tok) != Marker::None) {
            flushLineCommentRun();
        } else if (isBlockComment(src, tok)) {
            flushLineCommentRun();
            addRegion(tokStartLine, foldEnd(tok.end), SqlFoldKind::Comment, QStringLiteral("/* ... */"));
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
                const int endLine = foldEnd(tok.end);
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

    }
    for (const auto &pair : sqlBlockPairs(src, dialect, tokens)) {
        const auto head = toUpperAscii(tokenSlice(src, pair.opening));
        auto end = pair.closing.end;
        if (forEditor && dialect == sql::Dialect::MySQL && src.substr(end, 2) == "$$")
            end += 2;
        addRegion(lineAt(pair.opening.begin), foldEnd(end), SqlFoldKind::Block,
                  QString::fromStdString(head + " ... " + toUpperAscii(tokenSlice(src, pair.closing))));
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

QVector<SqlFoldRegion> findSqlFoldRegions(const QString &sql, sql::Dialect dialect) {
    return collectFoldRegions(sql, dialect, false);
}

QVector<SqlFoldRegion> sqlEditorFoldRegions(const QString &sql, sql::Dialect dialect) {
    return collectFoldRegions(sql, dialect, true);
}

} // namespace quesail
