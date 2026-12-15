#include "quesail/sql.hpp"
#include "script_lines.hpp"
#include "quesail/sql/client_line.hpp"
#include "source_prefix.hpp"
#include "quesail/sql/clickhouse_lexical.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/warehouse_quoted_token.hpp"
#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <unordered_set>

namespace quesail::sql {
static bool wordStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 128; }
static bool wordPart(unsigned char c) { return wordStart(c) || std::isdigit(c) || c == '$'; }
static LexResult scan(std::string_view s, Dialect dialect, const detail::ClientLineHandler *lines) {
    LexResult out;
    const auto first = detail::sqlTextStart(s);
    std::size_t i = first;
    const bool h2 = isH2LexicalDialect(dialect);
    const bool tdengine = dialect == Dialect::Tdengine;
    bool h2BracketIdentifiers = dialect == Dialect::H2MsSqlServer;
    std::size_t h2Words = 0;
    std::string_view h2Mode;
    bool h2ModePrefix = true, h2ModeAssignment = false;
    const auto equalWord = [](std::string_view word, std::string_view expected) {
        return word.size() == expected.size() && std::equal(word.begin(), word.end(), expected.begin(),
            [](unsigned char a, char b) { return std::toupper(a) == b; });
    };
    detail::ClickHouseNumberContext clickHouseNumbers;
    auto emit = [&](TokenKind kind, std::size_t start) {
        if (dialect == Dialect::ClickHouse && kind != TokenKind::Comment)
            clickHouseNumbers.observe(kind == TokenKind::Word || kind == TokenKind::Identifier ||
                                     kind == TokenKind::Number, kind == TokenKind::Symbol
                                         ? s.substr(start, i - start) : std::string_view{});
        if (!lines) out.tokens.push_back({kind, start, i, h2BracketIdentifiers});
        if (!h2 || kind == TokenKind::Comment) return;
        auto token = s.substr(start, i - start);
        if (kind == TokenKind::Symbol && token == ";") {
            if (h2ModePrefix && !h2Mode.empty()) {
                if (const auto mode = compiler::h2ModeExtension(h2Mode))
                    h2BracketIdentifiers = *mode == compiler::SqlExtension::H2MsSqlServer;
            }
            h2Words = 0;
            h2Mode = {};
            h2ModePrefix = true;
            h2ModeAssignment = false;
            return;
        }
        if (!h2ModePrefix) return;
        ++h2Words;
        if (h2Words == 1) h2ModePrefix = kind == TokenKind::Word && equalWord(token, "SET");
        else if (h2Words == 2) h2ModePrefix = kind == TokenKind::Word && equalWord(token, "MODE");
        else if (h2Words == 3 && ((kind == TokenKind::Symbol && token == "=") ||
                 (kind == TokenKind::Word && equalWord(token, "TO")))) h2ModeAssignment = true;
        else if (h2Words == (h2ModeAssignment ? 4u : 3u) &&
                 (kind == TokenKind::Word || kind == TokenKind::Identifier)) {
            if (kind == TokenKind::Identifier) {
                token.remove_prefix(1);
                if (!token.empty()) token.remove_suffix(1);
            }
            h2Mode = token;
        } else h2ModePrefix = false;
    };
    const bool google = dialect == Dialect::GoogleSql;
    const bool snowflake = dialect == Dialect::Snowflake;
    const bool databend = dialect == Dialect::Databend;
    const bool nestedComments = isPostgresLexicalDialect(dialect) || dialect == Dialect::SQLServer ||
        dialect == Dialect::SparkSql || h2;
    const bool impala = dialect == Dialect::Impala;
    const bool warehouse = google || dialect == Dialect::SparkSql || impala;
    while (i < s.size()) {
        if (lines && (i == first || s[i - 1] == '\n')) {
            const auto newline = s.find('\n', i);
            auto end = newline == std::string_view::npos ? s.size() : newline;
            if (end > i && s[end - 1] == '\r') --end;
            if (end > i && (*lines)(i, end)) {
                i = newline == std::string_view::npos ? s.size() : newline + 1;
                continue;
            }
        }
        if (std::isspace(static_cast<unsigned char>(s[i]))) { ++i; continue; }
        const auto start = i;
        if (dialect == Dialect::ClickHouse) {
            if (static_cast<unsigned char>(s[i]) >= 128) {
                if (const auto width = detail::clickHouseSpaceWidth(s.substr(i))) {
                    i += width;
                    continue;
                }
            }
            if (const auto number = detail::clickHouseNumber(s, start, clickHouseNumbers)) {
                i = number->end;
                emit(TokenKind::Number, start);
                continue;
            }
            using Kind = detail::ClickHouseRegionKind;
            if (const auto region = detail::clickHouseRegion(s, start)) {
                i = region->end;
                if (!region->closed)
                    out.diagnostics.push_back({start, region->kind == Kind::BlockComment ? "注释缺少结束符 */" : "引号未闭合"});
                if (region->kind == Kind::InvalidHash) {
                    out.diagnostics.push_back({start, "ClickHouse 的 # 注释需要后接空格或 !"});
                    emit(TokenKind::Symbol, start);
                } else if (region->kind == Kind::Identifier) emit(TokenKind::Identifier, start);
                else if (region->kind == Kind::String) emit(TokenKind::String, start);
                else emit(TokenKind::Comment, start);
                continue;
            }
            if (s[i] == '$') {
                ++i;
                while (i < s.size() && (detail::clickHouseWordByte(s[i]) || s[i] == '$')) ++i;
                emit(i == start + 1 ? TokenKind::Symbol : TokenKind::Word, start);
                continue;
            }
        }
        if (warehouse) {
            if (const auto quoted = detail::warehouseQuotedToken(s, i, google, !impala)) {
                i = quoted->end;
                if (!quoted->closed) out.diagnostics.push_back({start, "引号未闭合"});
                emit(quoted->identifier ? TokenKind::Identifier : TokenKind::String, start);
                continue;
            }
        }
        if ((s[i] == '-' && (dialect == Dialect::MySQL ? detail::mySqlDashComment(s, i)
                                                        : s.substr(i, 2) == "--")) ||
            ((dialect == Dialect::MySQL || google) && s[i] == '#') || (h2 && s.substr(i, 2) == "//")) {
            const bool crEndsComment = google || h2 || dialect == Dialect::SQLServer || isPostgresLexicalDialect(dialect);
            while (i < s.size() && s[i] != '\n' && (!crEndsComment || s[i] != '\r')) ++i;
            emit(TokenKind::Comment, start);
        } else if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '*') {
            i += 2; int depth = 1;
            while (i < s.size() && depth) {
                if (nestedComments && s.substr(i, 2) == "/*") { ++depth; i += 2; }
                else if (s.substr(i, 2) == "*/") { --depth; i += 2; }
                else ++i;
            }
            if (depth) out.diagnostics.push_back({start, "注释缺少结束符 */"});
            emit(TokenKind::Comment, start);
        } else if (s[i] == '$' && (isPostgresLexicalDialect(dialect) || dialect == Dialect::Trino ||
                   ((snowflake || databend || h2 || dialect == Dialect::SparkSql || dialect == Dialect::Vertica) && s.substr(i, 2) == "$$"))) {
            auto end = i + 1;
            while (end < s.size() && (wordStart(s[end]) || (end > i + 1 && std::isdigit(static_cast<unsigned char>(s[end]))))) ++end;
            if (end < s.size() && s[end] == '$') {
                const auto tag = s.substr(i, end - i + 1);
                auto close = s.find(tag, end + 1);
                if (close == std::string_view::npos) { i = s.size(); out.diagnostics.push_back({start, "美元引号字符串未结束"}); }
                else i = close + tag.size();
                emit(TokenKind::String, start);
            } else { ++i; emit(TokenKind::Symbol, start); }
        } else if (((isPostgresLexicalDialect(dialect) || h2) && (s.substr(i, 3) == "U&\"" || s.substr(i, 3) == "u&\"")) ||
                   (isPostgresLexicalDialect(dialect) && i + 1 < s.size() && s[i + 1] == '\'' &&
                    (s[i] == 'B' || s[i] == 'b' || s[i] == 'X' || s[i] == 'x')) ||
                   s[i] == '\'' || s[i] == '"' ||
                   ((dialect == Dialect::SQLite || dialect == Dialect::MySQL || databend || h2 || tdengine || dialect == Dialect::IoTDbTree) && s[i] == '`') ||
                   ((dialect == Dialect::SQLite || dialect == Dialect::SQLServer || dialect == Dialect::Access || h2BracketIdentifiers) && s[i] == '[') ||
                   (dialect == Dialect::Access && s[i] == '#')) {
            if (s[i] == 'U' || s[i] == 'u') i += 2;
            else if (isPostgresLexicalDialect(dialect) &&
                     (s[i] == 'B' || s[i] == 'b' || s[i] == 'X' || s[i] == 'x')) ++i;
            const char opening = s[i++], closing = opening == '[' ? ']' : opening;
            bool closed = false;
            const bool pgEscape = isPostgresLexicalDialect(dialect) && opening == '\'' && start > 0 &&
                (s[start - 1] == 'e' || s[start - 1] == 'E') &&
                (start == 1 || !wordPart(s[start - 2]));
            // MySQL backticks delimit identifiers (including @-variables).
            // Only a doubled backtick escapes the delimiter, as in the compiler.
            // Only a lower-case b introduces CockroachDB byte escapes. An
            // escaped quote must not expose a semicolon or a parameter.
            const bool byteEscape = dialect == Dialect::CockroachDb && s[start] == 'b' && opening == '\'';
            const bool backslashEscapes = pgEscape || byteEscape ||
                ((dialect == Dialect::MySQL || tdengine) && opening != '`') ||
                ((snowflake || databend) && opening == '\'');
            while (i < s.size()) {
                if (s[i] == '\\' && backslashEscapes && i + 1 < s.size()) { i += 2; continue; }
                if (s[i++] == closing) {
                    if (opening != '#' && (opening != '[' || dialect == Dialect::SQLServer || dialect == Dialect::Access) && i < s.size() && s[i] == closing) { ++i; continue; }
                    closed = true; break;
                }
            }
            if (!closed) out.diagnostics.push_back({start, "引号未闭合"});
            const bool string = opening == '\'' || opening == '#' ||
                (opening == '"' && (dialect == Dialect::MySQL || dialect == Dialect::Access || tdengine));
            emit(string ? TokenKind::String : TokenKind::Identifier, start);
        } else if (const auto delimiter = (dialect == Dialect::Oracle || dialect == Dialect::Firebird)
                       ? detail::alternativeQuoteOffset(s.substr(i), dialect == Dialect::Oracle) : 0) {
            const auto quote = detail::alternativeQuote(s.substr(i), delimiter);
            const auto end = s.find(quote.terminator, i + quote.payloadOffset);
            if (end == std::string_view::npos) {
                i = s.size();
                out.diagnostics.push_back({start, "替代引号字符串未闭合"});
            } else {
                i = end + quote.terminator.size();
            }
            emit(TokenKind::String, start);
        } else if (dialect == Dialect::SQLServer && s[i] == '@') {
            // A T-SQL local variable or system register is a single token.
            // Its suffix must not open a control block or end a transaction.
            ++i;
            while (i < s.size() && (wordPart(s[i]) || s[i] == '@' || s[i] == '#')) ++i;
            emit(i == start + 1 ? TokenKind::Symbol : TokenKind::Word, start);
        } else if (dialect == Dialect::SQLServer && s[i] == '#') {
            // Keep temp table names intact. The suffix may itself be a keyword
            // (e.g. #end) or begin with digits.
            ++i;
            if (i < s.size() && s[i] == '#') ++i;
            const auto name = i;
            while (i < s.size() && wordPart(s[i])) ++i;
            emit(i == name ? TokenKind::Symbol : TokenKind::Word, start);
        } else if (dialect == Dialect::ClickHouse && static_cast<unsigned char>(s[i]) >= 128) {
            // Do not absorb a following UTF-8 quotation mark into a word.
            ++i;
            while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xc0) == 0x80) ++i;
            emit(TokenKind::Symbol, start);
        } else if (wordStart(s[i]) || (dialect == Dialect::InterSystems && s[i] == '%' &&
                                      i + 1 < s.size() && wordStart(s[i + 1]))) {
            // Native identifiers and operators such as %STARTSWITH form one word.
            ++i;
            while (i < s.size() && (wordPart(s[i]) || (dialect == Dialect::Oracle && s[i] == '#')) &&
                   (dialect != Dialect::ClickHouse || static_cast<unsigned char>(s[i]) < 128)) ++i;
            emit(TokenKind::Word, start);
        } else if (dialect == Dialect::CockroachDb && s.substr(i, 3) == ":::") {
            i += 3;
            emit(TokenKind::Symbol, start);
        } else if ((dialect == Dialect::PostgreSQL || dialect == Dialect::CockroachDb) && s[i] == '<' &&
                   compiler::postgresDistanceOperator({compiler::Dialect::PostgreSQL,
                       dialect == Dialect::CockroachDb ? compiler::SqlExtension::CockroachDb : compiler::SqlExtension::None},
                       s.substr(i, 3)) != compiler::PostgresDistance::None) {
            i += 3;
            emit(TokenKind::Symbol, start);
        } else if (std::isdigit(static_cast<unsigned char>(s[i]))) {
            while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '.')) ++i;
            emit(TokenKind::Number, start);
        } else {
            ++i;
            if (i < s.size() && (s.substr(start, 2) == "<=" || s.substr(start, 2) == ">=" ||
                s.substr(start, 2) == "<>" || s.substr(start, 2) == "!=" || s.substr(start, 2) == "||" ||
                s.substr(start, 2) == "::" || s.substr(start, 2) == "->")) {
                ++i;
                if (s.substr(start, 2) == "->" && i < s.size() && s[i] == '>') ++i;
            }
            emit(TokenKind::Symbol, start);
        }
    }
    return out;
}
LexResult lex(std::string_view s, Dialect dialect) {
    return scan(s, dialect, nullptr);
}

void detail::visitScriptLines(std::string_view source, Dialect dialect, const ClientLineHandler &lines) {
    scan(source, dialect, &lines);
}

bool isCreateTrigger(std::string_view source,Dialect dialect) {
    const auto parsed=lex(source,dialect);if(!parsed.diagnostics.empty())return false;
    if (isPostgresLexicalDialect(dialect)) {
        auto token = parsed.tokens.begin();
        const auto eat = [&](std::string_view keyword) {
            while (token != parsed.tokens.end() && token->kind == TokenKind::Comment) ++token;
            if (token == parsed.tokens.end() || token->kind != TokenKind::Word) return false;
            const auto word = source.substr(token->begin, token->end - token->begin);
            if (word.size() != keyword.size() || !std::equal(word.begin(), word.end(), keyword.begin(),
                    [](unsigned char a, char b) { return std::toupper(a) == b; }))
                return false;
            ++token;
            return true;
        };
        if (!eat("CREATE") || (eat("OR") && !eat("REPLACE"))) return false;
        if (!eat("CONSTRAINT")) eat("EVENT");
        return eat("TRIGGER");
    }
    bool first=true;int count=0;
    for(auto t:parsed.tokens){if(t.kind==TokenKind::Comment)continue;auto text=std::string(source.substr(t.begin,t.end-t.begin));std::transform(text.begin(),text.end(),text.begin(),[](unsigned char c){return std::toupper(c);});
        if(first){if(text!="CREATE")return false;first=false;continue;}
        if(text==";" || ++count>40)return false;
        if(t.kind==TokenKind::Word && text=="TRIGGER")return true;
    }return false;
}
bool isSingleStatement(std::string_view s, Dialect d, std::string& error) {
    if (d==Dialect::SparkSql && isCompoundDefinition(s,d)) {
        try {
            if (splitStatements(s,d).size()==1) return true;
            error="每次运行一个 SQL 脚本块。";
        } catch (const std::exception& e) {
            error=e.what();
        }
        return false;
    }
    auto result = lex(s, d);
    if (!result.diagnostics.empty()) { error = result.diagnostics.front().message; return false; }
    bool content = false, ended = false;
    for (auto t : result.tokens) {
        if (t.kind == TokenKind::Comment) {
            // Executable MySQL comments need semantic parsing before statement counting.
            if (d == Dialect::MySQL && s.substr(t.begin, 3) == "/*!") { error = "当前版本不执行 MySQL 可执行注释，请展开后运行"; return false; }
            continue;
        }
        if (t.kind == TokenKind::Symbol && s[t.begin] == ';') { ended = true; continue; }
        if (ended) { error = "每次运行一条 SQL；可选中需要运行的语句"; return false; }
        content = true;
    }
    if (!content) error = "请先输入 SQL";
    return content;
}
std::string format(std::string_view source, Dialect dialect) {
    const auto parsed = lex(source, dialect);
    if (!parsed.diagnostics.empty()) throw std::runtime_error(parsed.diagnostics.front().message);
    // Keep non-whitespace token bytes AND their boundaries unchanged. In particular,
    // do not turn '--' into a comment, separate E'...', or merge '-' tokens.
    std::unordered_set<std::string> clauses = {"SELECT", "FROM", "WHERE", "GROUP", "HAVING", "ORDER", "LIMIT", "OFFSET", "JOIN", "LEFT", "RIGHT", "INNER", "UNION", "VALUES", "SET"};
    std::string out; std::size_t previousEnd = 0; bool first = true;
    for (auto token : parsed.tokens) {
        auto text = source.substr(token.begin, token.end - token.begin);
        auto gap = source.substr(previousEnd, token.begin - previousEnd);
        std::string upper(text); std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return std::toupper(c); });
        if (!first && !gap.empty()) {
            if (gap.find('\n') != std::string_view::npos || (token.kind == TokenKind::Word && clauses.find(upper)!=clauses.end())) out += '\n';
            else out += ' ';
        }
        out.append(text); previousEnd = token.end; first = false;
    }
    // Verify formatting did not alter tokenization (line comments are sensitive).
    auto after = lex(out, dialect);
    bool same = parsed.tokens.size() == after.tokens.size() && after.diagnostics.empty();
    for (std::size_t n = 0; same && n < parsed.tokens.size(); ++n) {
        auto a = parsed.tokens[n], b = after.tokens[n];
        same = a.kind == b.kind && source.substr(a.begin, a.end - a.begin) == std::string_view(out).substr(b.begin, b.end - b.begin);
    }
    return same ? out : std::string(source);
}
}
