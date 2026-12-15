#include "quesail/sql/statement_cursor.hpp"
#include "oracle_script.hpp"
#include "mysql_script.hpp"
#include "source_prefix.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/firebird_terminator.hpp"
#include "quesail/sql/client_line.hpp"
#include "quesail/sql/sqlserver_control.hpp"
#include <algorithm>
#include <cctype>
#include <optional>
#include <stdexcept>
#include <sstream>
namespace quesail::sql {
namespace {
std::string upper(std::string_view text){std::string out(text);std::transform(out.begin(),out.end(),out.begin(),[](unsigned char c){return std::toupper(c);});return out;}
bool postgresAtomicStart(std::string_view source, const std::vector<Token> &tokens,
                         std::size_t statement, std::size_t begin) {
    auto look = begin + 1;
    while (look < tokens.size() && tokens[look].kind == TokenKind::Comment) ++look;
    if (look == tokens.size() || tokens[look].kind != TokenKind::Word ||
        upper(source.substr(tokens[look].begin, tokens[look].end - tokens[look].begin)) != "ATOMIC")
        return false;
    auto first = std::lower_bound(tokens.begin(), tokens.end(), statement,
        [](const auto &token, auto offset) { return token.begin < offset; });
    const auto eat = [&](std::string_view word) {
        while (first != tokens.end() && first->kind == TokenKind::Comment) ++first;
        if (first == tokens.end() || first->kind != TokenKind::Word ||
            upper(source.substr(first->begin, first->end - first->begin)) != word)
            return false;
        ++first;
        return true;
    };
    if (!eat("CREATE")) return false;
    if (eat("OR") && !eat("REPLACE")) return false;
    return eat("FUNCTION") || eat("PROCEDURE");
}
// Gauss-family connections share the PostgreSQL client lexer. Their unquoted
// AS/IS bodies can contain declarations before the first BEGIN. Resolve the
// boundary once, before an internal statement can escape as a separate query.
std::optional<std::size_t> postgresRoutineEnd(std::string_view source, const std::vector<Token> &tokens,
                                                std::size_t first, std::size_t separator) {
    const auto next = [&](std::size_t i) {
        while (i < tokens.size() && tokens[i].kind == TokenKind::Comment) ++i;
        return i;
    };
    const auto text = [&](std::size_t i) {
        return source.substr(tokens[i].begin, tokens[i].end - tokens[i].begin);
    };
    const auto word = [&](std::size_t i, std::string_view value) {
        return i < tokens.size() && tokens[i].kind == TokenKind::Word &&
               tokens[i].end - tokens[i].begin == value.size() && upper(text(i)) == value;
    };
    if (!word(first, "CREATE")) return {};
    auto i = next(first + 1);
    if (word(i, "OR")) {
        i = next(i + 1);
        if (!word(i, "REPLACE")) return {};
        i = next(i + 1);
    }
    const bool function = word(i, "FUNCTION");
    if (!function && !word(i, "PROCEDURE")) return {};
    bool returnStartsExpression = false, singularReturn = false;
    std::size_t parentheses = 0;
    for (i = next(i + 1); i < separator; i = next(i + 1)) {
        if (text(i) == "(") ++parentheses;
        else if (text(i) == ")" && parentheses) --parentheses;
        else if (!parentheses && word(i, "BEGIN")) return {}; // SQL BEGIN ATOMIC
        else if (!parentheses && !function && word(i, "EXECUTE")) {
            // Snowflake uses this splitter too. EXECUTE AS names the role,
            // not the start of a procedural body; the real AS follows later.
            const auto as = next(i + 1);
            if (as < separator && word(as, "AS")) {
                const auto role = next(as + 1);
                if (word(role, "OWNER") || word(role, "CALLER")) i = role;
                else if (word(role, "RESTRICTED") && word(next(role + 1), "CALLER"))
                    i = next(role + 1);
            }
        }
        else if (!parentheses && function && (word(i, "RETURNS") || word(i, "LANGUAGE")))
            returnStartsExpression = true;
        // RETURN type IS ... declares a Gauss function. In PostgreSQL
        // RETURNS type RETURN expr, IS belongs to the expression instead.
        else if (!parentheses && function && word(i, "RETURN")) {
            if (returnStartsExpression) return {};
            singularReturn = true;
        }
        else if (!parentheses && word(i, "EXECUTE") && word(next(i + 1), "AS"))
            i = next(i + 1);
        else if (!parentheses && (word(i, "AS") || word(i, "IS"))) break;
    }
    if (i >= separator) return {};
    const bool isClause = word(i, "IS");
    i = next(i + 1);
    // OUT parameters can supply the result type without a RETURNS clause.
    if (singularReturn && isClause &&
        (word(i, "NOT") || word(i, "NULL") || word(i, "TRUE") || word(i, "FALSE") ||
         word(i, "DISTINCT") || word(i, "UNKNOWN"))) return {};
    // Native PostgreSQL bodies are strings (including $tags$ and E'...').
    if (i >= separator || tokens[i].kind == TokenKind::String ||
        ((word(i, "E") || word(i, "N")) && i + 1 < separator && tokens[i + 1].kind == TokenKind::String) ||
        (word(i, "U") && i + 2 < separator && text(i + 1) == "&" && tokens[i + 2].kind == TokenKind::String))
        return {};

    // A declared local routine has its own BEGIN/END before the outer
    // block. Forward declarations end at ';' without opening an AS/IS body.
    std::size_t blocks = 0, localBodies = 0, headerParens = 0;
    bool statementStart = true, localHeader = false, branchStart = false;
    for (; i < tokens.size(); i = next(i + 1)) {
        if (text(i) == ";") {
            statementStart = true;
            localHeader = false;
            continue;
        }
        if (statementStart && text(i) == "/") break;
        if (statementStart && (word(i, "FUNCTION") || word(i, "PROCEDURE"))) {
            localHeader = true;
            headerParens = 0;
        }
        // AS in CAST(...) and IS in a default predicate do not introduce
        // the local body. A forward declaration may have both and no body.
        if (localHeader && text(i) == "(") ++headerParens;
        if (localHeader && text(i) == ")" && headerParens) --headerParens;
        if (localHeader && !headerParens && (word(i, "IS") || word(i, "AS"))) {
            // Only a local body preceding the outermost BEGIN can return
            // the block depth to zero. Nested DECLARE blocks already have
            // an enclosing BEGIN, so their END must not delay the outer END.
            if (!blocks) ++localBodies;
            localHeader = false;
            statementStart = true;
            continue;
        }
        // Only a procedural boundary can introduce a block. In particular,
        // SELECT ... AS end must never release the remaining body as SQL.
        if ((statementStart || branchStart) && word(i, "BEGIN")) {
            ++blocks;
            statementStart = true;
            continue;
        }
        if (statementStart && word(i, "END")) {
            auto end = next(i + 1);
            // END in a CASE expression is not at the start of a statement.
            if (word(end, "IF") || word(end, "CASE") || word(end, "LOOP") || word(end, "WHILE")) {
                i = end;
            } else {
                if (!blocks) break;
                if (end < tokens.size() && (tokens[end].kind == TokenKind::Word ||
                                            tokens[end].kind == TokenKind::Identifier))
                    end = next(end + 1);
                if (end >= tokens.size() || text(end) != ";") break;
                if (--blocks == 0) {
                    if (!localBodies) return tokens[end].end;
                    --localBodies;
                }
            }
        }
        statementStart = (statementStart || branchStart) && word(i, "DECLARE");
        branchStart = word(i, "THEN") || word(i, "ELSE") || word(i, "LOOP") ||
                      (i && text(i) == ">" && text(i - 1) == ">");
    }
    throw std::runtime_error("函数或存储过程缺少匹配的 BEGIN … END;，请检查例程体和结束符");
}
// Vertica SQL functions contain one RETURN expression terminated before the final END.
bool verticaFunctionReturnEnd(std::string_view source,const std::vector<Token>& tokens,
                              std::size_t start,std::size_t separator) {
    auto first=std::lower_bound(tokens.begin(),tokens.end(),start,
        [](const Token& token,std::size_t offset){return token.begin<offset;});
    const auto word=[&](const Token& token) {
        return token.kind==TokenKind::Word ? upper(source.substr(token.begin,token.end-token.begin)) : std::string{};
    };
    const auto eat=[&](std::string_view keyword) {
        while (first!=tokens.end() && first->kind==TokenKind::Comment) ++first;
        if (first==tokens.end() || word(*first)!=keyword) return false;
        ++first;
        return true;
    };
    if (!eat("CREATE")) return false;
    if (eat("OR") && !eat("REPLACE")) return false;
    if (!eat("FUNCTION")) return false;
    for (;first!=tokens.end() && first->begin<tokens[separator].begin;++first) {
        if (word(*first)!="AS") continue;
        auto body=first+1;
        while (body!=tokens.end() && body->kind==TokenKind::Comment) ++body;
        if (body==tokens.end() || word(*body)!="BEGIN") continue;
        first=body+1;
        const auto terminator=tokens.begin()+separator;
        if (!eat("RETURN") || first>=terminator || std::any_of(first,terminator,[&](const Token& token) {
                return token.kind==TokenKind::Symbol && source[token.begin]==';';
            })) return false;
        auto end=terminator+1;
        while (end!=tokens.end() && end->kind==TokenKind::Comment) ++end;
        return end!=tokens.end() && word(*end)=="END";
    }
    return false;
}
bool white(std::string_view text){return std::all_of(text.begin(),text.end(),[](unsigned char c){return std::isspace(c);});}
std::vector<std::size_t> sqlServerControlBatches(std::string_view source, const std::vector<Token> &tokens) {
    std::vector<std::size_t> batches;
    std::size_t begin = detail::sqlTextStart(source), statement = begin;
    bool control = false, routine = false;
    std::optional<std::size_t> declaration;
    const auto finish = [&] {
        if (control) batches.push_back(begin);
        else if (declaration) batches.push_back(*declaration);
        declaration.reset();
    };
    std::string previous;
    const auto word = [&](std::size_t index) {
        while (index < tokens.size() && tokens[index].kind == TokenKind::Comment) ++index;
        return index < tokens.size() && tokens[index].kind == TokenKind::Word
            ? upper(source.substr(tokens[index].begin, tokens[index].end - tokens[index].begin))
            : std::string{};
    };
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const auto &token = tokens[i];
        if (token.kind == TokenKind::Comment) continue;
        const auto keyword = word(i);
        // The lexer skips only whitespace. Check the gap, including after
        // comments, before scanning the line tail. Repeated GO identifiers
        // on a long SELECT line must not rescan that line for every column.
        if (keyword == "GO" && (!i || source.substr(tokens[i - 1].end, token.begin - tokens[i - 1].end)
                                          .find_first_of("\r\n") != std::string_view::npos)) {
            const auto end = detail::sqlServerLineEnd(source, token.end);
            const auto action = detail::classifyGoLine(source.substr(token.begin, end - token.begin));
            if (action == detail::GoLine::Unsupported)
                throw std::runtime_error("GO 后仅支持同行注释，不支持重复次数或其他参数");
            if (action == detail::GoLine::Separator) {
                finish();
                begin = statement = end;
                control = routine = false;
                previous.clear();
                continue;
            }
        }
        if (!control && !routine && (keyword == "CREATE" || keyword == "ALTER")) {
            auto kind = word(i + 1);
            if (kind == "OR" && word(i + 2) == "ALTER") kind = word(i + 3);
            routine = kind == "PROC" || kind == "PROCEDURE" || kind == "FUNCTION" || kind == "TRIGGER";
        }
        if (!control && !routine && !keyword.empty())
            control = detail::sqlServerControlKeyword(keyword, previous,
                keyword == "IF" || keyword == "BEGIN" ? word(i + 1) : "");
        // Sending the declaration separately would destroy its variables
        // before the next execution. T-SQL also permits a declaration
        // after an unterminated SELECT/SET. Keep the whole current span
        // from its last explicit separator through GO, leaving earlier
        // semicolon-terminated statements (notably USE) independent.
        if (!control && !routine && !declaration && keyword == "DECLARE") {
            const auto variable = word(i + 1);
            if (variable.size() > 1 && variable.front() == '@') declaration = statement;
        }
        if (token.kind == TokenKind::Symbol && source[token.begin] == ';') statement = token.end;
        previous = keyword;
    }
    finish();
    return batches;
}
template<class Word> bool firebirdModulePrefix(Word word) {
    const auto verb = word(0);
    if (verb == "EXECUTE") return word(1) == "BLOCK";
    if (verb != "CREATE" && verb != "ALTER" && verb != "RECREATE") return false;
    std::size_t object = 1;
    if (verb == "CREATE" && word(object) == "OR") {
        if (word(++object) != "ALTER") return false;
        ++object;
    }
    const auto kind = word(object);
    return kind == "FUNCTION" || kind == "PROCEDURE" || kind == "TRIGGER" || kind == "PACKAGE";
}

// Without SET TERM the semicolon belongs to PSQL until the outer block
// ends. A local routine ends at END itself, not at the next semicolon.
// Its declaration section may have any number of semicolon-terminated
// variables. A forward declaration, in contrast, has no AS or block.
struct FirebirdModuleBoundary {
    enum class Local { None, Signature, Definition };
    Local local = Local::None;
    std::size_t depth = 0;
    bool body = false, ended = false;

    void word(std::string_view value, bool localDeclaration) {
        if (ended) return;
        if (!body) {
            body = value == "AS";
            return;
        }
        if (!depth && local == Local::None && localDeclaration) {
            local = Local::Signature;
        } else if (!depth && local == Local::Signature && value == "AS") {
            local = Local::Definition;
        } else if (value == "BEGIN" || (depth && value == "CASE")) {
            ++depth;
        } else if (value == "END" && depth && --depth == 0) {
            if (local == Local::Definition) local = Local::None;
            else ended = true;
        }
    }

    bool internalSemicolon() {
        if (!body || ended) return false;
        if (!depth && local == Local::Signature) local = Local::None;
        return true;
    }
};

std::vector<std::string> prefix(std::string_view source, const std::vector<Token> &tokens) {
    std::vector<std::string> words;
    for (const auto &token : tokens) {
        if (token.kind == TokenKind::Comment) continue;
        words.push_back(upper(source.substr(token.begin, token.end - token.begin)));
        if (words.size() == 12) break;
    }
    return words;
}
std::vector<std::string> prefix(std::string_view source, Dialect dialect) {
    return prefix(source, lex(source, dialect).tokens);
}
bool compoundPrefix(const std::vector<std::string> &words, Dialect dialect) {
    if (words.empty()) return false;
    const auto& operation = words.front();
    if (dialect == Dialect::SapHana) {
        if (operation == "DO") return true;
        if (operation != "CREATE" && operation != "ALTER") return false;
        const auto object = words.size() > 2 && words[1] == "OR" && words[2] == "REPLACE" ? 3u : 1u;
        return object < words.size() && (words[object] == "PROCEDURE" || words[object] == "FUNCTION" ||
                                         words[object] == "TRIGGER");
    }
    if (isPostgresLexicalDialect(dialect) && operation == "DO") return true;
    if (dialect==Dialect::SparkSql && operation=="BEGIN" &&
        (words.size()<2 || (words[1]!="TRANSACTION" && words[1]!="WORK"))) return true;
    if((isPostgresLexicalDialect(dialect) || dialect==Dialect::HsqlDb) && operation=="ALTER" && words.size()>2 && words[1]=="SPECIFIC" && words[2]=="ROUTINE")return true;
    if (dialect == Dialect::Firebird)
        return firebirdModulePrefix([&](std::size_t i) -> std::string_view { return i < words.size() ? words[i] : std::string_view{}; });
    if (dialect == Dialect::Oracle) {
        if (operation == "BEGIN" || operation == "DECLARE") return true;
        if (words.size() > 5 && words[0] == "<" && words[1] == "<" &&
            words[3] == ">" && words[4] == ">" &&
            (words[5] == "BEGIN" || words[5] == "DECLARE")) return true;
    }
    const bool alterMySqlEvent = dialect == Dialect::MySQL && operation == "ALTER";
    if (operation != "CREATE" && !(dialect == Dialect::SQLServer && operation == "ALTER") &&
        !(dialect==Dialect::Teradata && operation=="REPLACE") && !alterMySqlEvent)
        return false;
    for (std::size_t i = 1; i < words.size(); ++i) {
        const auto& kind = words[i];
        if (dialect == Dialect::MySQL && kind == "EVENT") return true;
        if (kind == "PROCEDURE" || (dialect == Dialect::SQLServer && kind == "PROC") ||
            kind == "FUNCTION" || kind == "TRIGGER" || (dialect==Dialect::Teradata && kind=="MACRO") ||
            ((dialect == Dialect::Oracle || dialect == Dialect::MySQL || isPostgresLexicalDialect(dialect)) && kind == "PACKAGE") ||
            (dialect == Dialect::Oracle && kind == "TYPE")) return !alterMySqlEvent;
        if (kind == "TABLE" || kind == "VIEW" || kind == "INDEX" || kind == "DATABASE" || kind == "SCHEMA")
            return false;
    }
    return false;
}
} // namespace

bool isCompoundDefinition(std::string_view source, Dialect dialect) {
    return !isH2LexicalDialect(dialect) && compoundPrefix(prefix(source, dialect), dialect);
}

std::string oracleRpcStatement(std::string_view source) {
    if (source.find(';') == std::string_view::npos) return std::string(source);
    const auto parsed = lex(source, Dialect::Oracle);
    const auto &tokens = parsed.tokens;
    if (!parsed.diagnostics.empty()) return std::string(source);
    auto cursor = tokens.size();
    const auto previous = [&]() -> const Token * {
        while (cursor) {
            const auto &token = tokens[--cursor];
            if (token.kind != TokenKind::Comment) return &token;
        }
        return nullptr;
    };
    const auto symbol = [&](const Token *token, char c) {
        return token && token->kind == TokenKind::Symbol && token->end == token->begin + 1 &&
               source[token->begin] == c;
    };
    auto *last = previous();
    const Token *slash = nullptr;
    if (symbol(last, '/') && last->begin) {
        const auto line = source.find_last_of("\r\n", last->begin - 1);
        const auto end = detail::clientLineEnd(source, last->begin);
        if (line == std::string_view::npos || source.find_first_not_of(" \t", line + 1) != last->begin ||
            !detail::oracleSlashLine(source.substr(last->begin, end - last->begin), true))
            return std::string(source);
        slash = last;
        last = previous();
    }
    // Never reach back into a body to delete an internal separator.
    if (!symbol(last, ';')) return std::string(source);
    if (compoundPrefix(prefix(source, tokens), Dialect::Oracle)) {
        std::string unit(source);
        if (slash) unit.erase(slash->begin, 1);
        return unit;
    }
    // Preserve comment and quoted text verbatim, even with repeated client
    // terminators. Compact once rather than erasing each token separately.
    auto first = cursor;
    while (symbol(previous(), ';')) first = cursor;
    std::string result;
    result.reserve(source.size());
    result.append(source.substr(0, tokens[first].begin));
    auto offset = result.size();
    for (std::size_t i = first; i < tokens.size(); ++i) {
        const auto &token = tokens[i];
        if (!symbol(&token, ';') && &token != slash) continue;
        result.append(source.substr(offset, token.begin - offset));
        offset = token.end;
    }
    result.append(source.substr(offset));
    return result;
}

bool isPackageDefinition(std::string_view source,Dialect dialect) {
    if(dialect!=Dialect::Oracle)return false;
    const auto words=prefix(source,dialect);
    if(words.size()<3 || words.front()!="CREATE")return false;
    std::size_t next=1;
    if(words.size()>3 && words[1]=="OR" && words[2]=="REPLACE")next+=2;
    if(next<words.size() && (words[next]=="EDITIONABLE" || words[next]=="NONEDITIONABLE"))++next;
    if(next<words.size() && words[next]=="FORCE")++next;
    return words.size()>next+1 && words[next]=="PACKAGE";
}
bool isPackageSpecification(std::string_view source,Dialect dialect) {
    if(dialect!=Dialect::Oracle)return false;
    const auto words=prefix(source,dialect);
    if(words.size()<3 || words.front()!="CREATE")return false;
    std::size_t next=1;
    if(words.size()>3 && words[1]=="OR" && words[2]=="REPLACE")next+=2;
    if(next<words.size() && (words[next]=="EDITIONABLE" || words[next]=="NONEDITIONABLE"))++next;
    if(next<words.size() && words[next]=="FORCE")++next;
    return words.size()>next+1 && words[next]=="PACKAGE" && words[next+1]!="BODY";
}
std::string_view statementSource(std::string_view source,StatementSpan span,Dialect dialect){
    if(span.begin>span.end || span.end>source.size())throw std::invalid_argument("invalid SQL statement span");
    auto end=span.end;
    if(dialect==Dialect::SQLServer && end<source.size() && source[end]==';')++end;
    return source.substr(span.begin,end-span.begin);
}
namespace {
// Only track the delimiter preceding the requested offset. Splitting for
// execution needs neither a second pass nor a list of client commands.
struct ScriptCursor {
    std::size_t offset, lineStart, firstNonSpace;
    std::size_t terminatorEnd = 0;
    std::size_t previousCommandEnd = 0, nextCommandBegin = std::string_view::npos;
    std::string_view mysqlDelimiter{};
    bool directive = false;
    bool onTail = false;

    void clientCommand(std::size_t begin, std::size_t end) {
        if (end < offset) previousCommandEnd = end;
        else if (begin <= offset || begin == firstNonSpace) directive = true;
        else nextCommandBegin = std::min(nextCommandBegin, begin);
    }
};

std::vector<StatementSpan> splitScript(std::string_view source, Dialect dialect, ScriptLimits limits,
                                       ScriptCursor *cursor) {
    if(source.size()>limits.bytes)throw std::runtime_error("SQL 脚本超过 " + std::to_string(limits.bytes / (1024 * 1024)) + " MB");auto parsed=lex(source,dialect);if(!parsed.diagnostics.empty())throw std::runtime_error(parsed.diagnostics.front().message);
    std::vector<StatementSpan> result;std::size_t start=detail::sqlTextStart(source),index=0;std::string delimiter=";";bool leading=true;int triggerDepth=0;bool triggerBody=false,sqliteTrigger=false;
    const auto controlBatches = dialect == Dialect::SQLServer ? sqlServerControlBatches(source, parsed.tokens)
                                                              : std::vector<std::size_t>{};
    const auto controlBatch = [&] { return std::binary_search(controlBatches.begin(), controlBatches.end(), start); };
    std::size_t postgresAtomicDepth = 0;
    std::size_t sqlBlockDepth = 0;
    bool skipEndCaseSuffix = false;
    std::size_t sparkDepth=0;
    const bool teradata=dialect==Dialect::Teradata;
    const bool exasol=dialect==Dialect::Exasol;
    bool exasolFunction=false,exasolBodyStarted=false,exasolEnded=false;
    bool teradataActionGroup=false;
    std::size_t actionParentheses=0;
    bool sparkProcedure=false, sparkCommandStart=true, sparkEndSuffix=false;
    std::string sparkPrevious;
    const auto sparkWord=[&](std::size_t next) {
        while (next<parsed.tokens.size() && parsed.tokens[next].kind==TokenKind::Comment) ++next;
        if (next==parsed.tokens.size() || parsed.tokens[next].kind!=TokenKind::Word) return std::string{};
        const auto token=parsed.tokens[next];
        return upper(source.substr(token.begin,token.end-token.begin));
    };
    bool plsqlUseSlash = false;
    // Once a slash/batch-delimited definition is identified, its header is
    // stable. Re-lexing the growing prefix at every internal ';' is quadratic.
    bool compoundHeader = false, oracleSpec = false, mysqlBlock = false;
    std::size_t checkedThrough = 0;
    const auto previousCode = [&](std::size_t pos) {
        while (pos && parsed.tokens[pos - 1].kind == TokenKind::Comment) --pos;
        return pos ? pos - 1 : parsed.tokens.size();
    };
    const auto tokenText = [&](std::size_t pos) {
        if (pos >= parsed.tokens.size()) return std::string_view{};
        const auto &token = parsed.tokens[pos];
        return source.substr(token.begin, token.end - token.begin);
    };
    // A client separator or EOF cannot prove a compound body is complete.
    // The routine must end exactly at the last non-comment token.
    const auto requireMySqlRoutineEnd = [&](std::size_t offset, std::size_t tokenIndex) {
        const auto end = compiler::mysqlRoutineDefinitionEnd(source.substr(start, offset - start));
        const auto last = previousCode(tokenIndex);
        if (!end || last >= parsed.tokens.size() || start + *end != parsed.tokens[last].end)
            throw std::runtime_error("MySQL 复合定义请使用 DELIMITER，例如 DELIMITER $$ … END$$ 再恢复 DELIMITER ;");
    };
    const auto blockBoundary = [&](std::size_t separator) -> std::optional<std::size_t> {
        const auto &tokens = parsed.tokens;
        if (separator >= tokens.size() || tokenText(separator) != ";") return {};
        const auto isEnd = [&](std::size_t pos) {
            return pos < tokens.size() && tokens[pos].kind == TokenKind::Word &&
                   tokenText(pos).size() == 3 && upper(tokenText(pos)) == "END";
        };
        auto end = previousCode(separator);
        if (!isEnd(end) && end < tokens.size() &&
            (tokens[end].kind == TokenKind::Identifier || tokens[end].kind == TokenKind::Word))
            end = previousCode(end); // END label;
        if (!isEnd(end)) return {};
        if (oracleSpec) {
            // A CASE initializer can also end in END; avoid repeatedly parsing
            // a growing specification at the end of each such declaration.
            const auto before = tokenText(previousCode(end));
            if (before != ";" && upper(before) != "AS" && upper(before) != "IS") return {};
        }
        auto next = separator + 1;
        while (next < tokens.size() && tokens[next].kind == TokenKind::Comment) ++next;
        if (dialect == Dialect::Oracle && (next == tokens.size() || tokenText(next) == "/")) return {};

        // A local subprogram or nested block may also have ended here.
        // Parse a growing window of whole tokens, so even many nested ENDs
        // do not trigger a full parse for every potential boundary.
        const auto at = tokens[separator].end;
        const auto limit = oracleSpec ? at : at + std::min(at - start, source.size() - at);
        const auto after = std::upper_bound(tokens.begin() + separator, tokens.end(), limit,
            [](auto offset, const Token &t) { return offset < t.end; });
        checkedThrough = (after - 1)->end;
        const auto window = source.substr(start, checkedThrough - start);
        const auto boundary = dialect == Dialect::MySQL
            ? compiler::mysqlRoutineDefinitionEnd(window)
            : compiler::oraclePlSqlBlockEnd(window, oracleSpec);
        if (!boundary || *boundary < at - start || window[*boundary - 1] != ';') return {};
        return start + *boundary;
    };
    bool postgresDefinitionEnded = false, postgresPackageNeedsSlash = false;
    bool firebirdAtStatementStart = dialect == Dialect::Firebird;
    bool firebirdModule = false;
    FirebirdModuleBoundary firebirdBoundary;
    const auto firstToken = [&](std::size_t begin) {
        auto token = std::lower_bound(parsed.tokens.begin(), parsed.tokens.end(), begin,
            [](const Token &entry, std::size_t offset) { return entry.begin < offset; });
        while (token != parsed.tokens.end() && token->kind == TokenKind::Comment) ++token;
        return token;
    };
    const auto content = [&](std::size_t begin, std::size_t end) {
        if (isH2LexicalDialect(dialect)) {
            const auto token = firstToken(begin);
            return token != parsed.tokens.end() && token->begin < end;
        }
        auto part = lex(source.substr(begin, end - begin), dialect);
        return std::any_of(part.tokens.begin(), part.tokens.end(),
                           [](auto token) { return token.kind != TokenKind::Comment; });
    };
    const auto append = [&](std::size_t end, std::size_t delimiterSize = 0, bool simpleDml = false) {
        if (simpleDml || content(start, end)) {
            if (result.size() >= limits.statements)
                throw std::runtime_error("每次最多运行 " + std::to_string(limits.statements) + " 条 SQL");
            const auto statement = source.substr(start, end - start);
            const bool compound = !simpleDml && (controlBatch() || isCompoundDefinition(statement, dialect) ||
                (plsqlUseSlash && isCompoundDefinition(statement, Dialect::Oracle)));
            const auto h2BracketIdentifiers = isH2LexicalDialect(dialect) && firstToken(start)->h2BracketIdentifiers;
            result.push_back({start, end, compound, h2BracketIdentifiers});
            if (cursor && end < cursor->offset)
                cursor->terminatorEnd = delimiterSize ? end + delimiterSize : 0;
        }
        compoundHeader = oracleSpec = mysqlBlock = false;
        checkedThrough = 0;
        triggerDepth = 0;
        triggerBody = false;
        sqliteTrigger = false;
    };
    const auto appendTerminatedBlock = [&](std::size_t end) {
        append(end);
        // END; belongs to the submitted block, so delimiterSize is zero.
        // A caret in a trailing comment still targets this block, never
        // the next SQL statement on the following line.
        if (cursor && end && end < cursor->offset && source[end - 1] == ';')
            cursor->terminatorEnd = end;
    };
    const bool clientLines = dialect == Dialect::SQLServer || dialect == Dialect::MySQL ||
                             isPostgresLexicalDialect(dialect) || dialect == Dialect::Oracle;
    for(std::size_t i=start;i<source.size();){
        const bool atLine = leading;
        if (source[i] == '\n' || (clientLines && source[i] == '\r')) leading = true;
        else if (!std::isspace(static_cast<unsigned char>(source[i]))) leading = false;
        while(index<parsed.tokens.size() && parsed.tokens[index].end<=i)++index;
        if(index<parsed.tokens.size() && parsed.tokens[index].begin==i){auto token=parsed.tokens[index];if(token.kind==TokenKind::Comment || token.kind==TokenKind::String || token.kind==TokenKind::Identifier){if(token.kind!=TokenKind::Comment)firebirdAtStatementStart=false;i=token.end;continue;}}
        if (firebirdAtStatementStart && index + 1 < parsed.tokens.size() && parsed.tokens[index].begin == i) {
            const auto &set = parsed.tokens[index];
            const auto &term = parsed.tokens[index + 1];
            if (set.kind == TokenKind::Word && term.kind == TokenKind::Word &&
                upper(source.substr(set.begin, set.end - set.begin)) == "SET" &&
                upper(source.substr(term.begin, term.end - term.begin)) == "TERM") {
                const auto directive = detail::readFirebirdTerminator(source, term.end, delimiter);
                if (directive.error == detail::FirebirdTerminatorError::MissingCurrent)
                    throw std::runtime_error("SET TERM 缺少当前结束符");
                if (directive.error == detail::FirebirdTerminatorError::InvalidNext)
                    throw std::runtime_error("Firebird SET TERM 结束符无效");
                if (cursor) {
                    // SET TERM can occur mid-line, immediately before SQL.
                    const bool adjacent = directive.end < source.size() &&
                        !std::isspace(static_cast<unsigned char>(source[directive.end]));
                    cursor->clientCommand(i, adjacent ? directive.end - 1 : directive.end);
                }
                i = directive.end;
                start = i;
                delimiter = std::string(directive.next);
                continue;
            }
        }
        if (firebirdAtStatementStart && index < parsed.tokens.size() && parsed.tokens[index].begin == i) {
            firebirdModule = firebirdModulePrefix([&](std::size_t count) {
                auto next = index;
                while (next < parsed.tokens.size()) {
                    const auto &token = parsed.tokens[next++];
                    if (token.kind == TokenKind::Comment) continue;
                    if (!count--) return token.kind == TokenKind::Word
                        ? upper(source.substr(token.begin, token.end - token.begin)) : std::string{};
                }
                return std::string{};
            });
        }
        if(atLine && (source[i]=='/' || source[i]=='D' || source[i]=='d' || source[i]=='G' || source[i]=='g' || source[i]=='!')){
            auto lineEnd = clientLines ? detail::clientLineEnd(source, i) : source.find('\n', i);
            if (lineEnd == std::string_view::npos) lineEnd = source.size();
            const auto line = source.substr(i, lineEnd - i);
            const auto word = upper(line);
            if((dialect==Dialect::MySQL || dialect==Dialect::SparkSql) && !line.empty() && line[0]=='!') {
                std::istringstream command(word);std::string operation,key,value,trailing;
                if((command>>operation>>key>>value) && !(command>>trailing) && operation=="!SET" && key=="PLSQLUSESLASH" && (value=="TRUE" || value=="FALSE")) {
                    if(content(start,i))throw std::runtime_error("plsqlUseSlash 前的 SQL 缺少结束符");
                    if (cursor) cursor->clientCommand(i, lineEnd);
                    plsqlUseSlash=value=="TRUE";start=lineEnd;i=lineEnd;continue;
                }
            }
            if (dialect == Dialect::MySQL && word.rfind("DELIMITER", 0) == 0 && line.size() > 9 &&
                (std::isspace(static_cast<unsigned char>(line[9])) ||
                 detail::compactMySqlReset(line, delimiter))) {
                if (content(start, i)) throw std::runtime_error("DELIMITER 前的 SQL 缺少结束符");
                auto value = line.substr(9);
                while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
                while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
                if (!detail::supportedMySqlDelimiter(value))
                    throw std::runtime_error("DELIMITER 结束符无效");
                if (cursor) {
                    cursor->clientCommand(i, lineEnd);
                    if (lineEnd < cursor->offset) cursor->mysqlDelimiter = value;
                }
                delimiter = std::string(value);
                start = lineEnd;
                i = lineEnd;
                continue;
            }
            const bool postgresSlash = isPostgresLexicalDialect(dialect) && !line.empty() && line[0] == '/' &&
                ((postgresDefinitionEnded && !content(start, i)) ||
                 isPackageDefinition(source.substr(start, i - start), Dialect::Oracle));
            const bool slash = (plsqlUseSlash || dialect == Dialect::Oracle || postgresSlash ||
                (exasol && (exasolFunction || (exasolEnded && !content(start,i))))) &&
                !line.empty() && line[0] == '/' &&
                (white(line.substr(1)) ||
                 (dialect == Dialect::Oracle && detail::oracleSlashLine(line, tokenText(previousCode(index)) == ";")) ||
                 (postgresSlash && detail::oracleSlashLine(line, true)));
            const bool go = dialect == Dialect::SQLServer && detail::sqlServerGoLine(line);
            if (slash || go) {
                if (cursor) cursor->clientCommand(i, lineEnd);
                append(i);
                start=lineEnd;
                i=lineEnd;
                postgresDefinitionEnded = false;
                postgresPackageNeedsSlash = false;
                if (exasol) {
                    exasolFunction=exasolBodyStarted=exasolEnded=false;
                    sparkDepth=0;
                    sparkCommandStart=true;
                    sparkEndSuffix=false;
                    sparkPrevious.clear();
                }
                continue;
            }
        }
        auto part=source.substr(start,i-start+1);
        if(dialect==Dialect::SQLite && !sqliteTrigger && index<parsed.tokens.size() && parsed.tokens[index].begin==i && parsed.tokens[index].kind==TokenKind::Word){auto token=parsed.tokens[index];if(upper(source.substr(token.begin,token.end-token.begin))=="TRIGGER")sqliteTrigger=isCompoundDefinition(source.substr(start,token.end-start),dialect);}
        if(sqliteTrigger && index<parsed.tokens.size() && parsed.tokens[index].begin==i && parsed.tokens[index].kind==TokenKind::Word){auto token=parsed.tokens[index];auto word=upper(source.substr(token.begin,token.end-token.begin));if(word=="BEGIN"){++triggerDepth;triggerBody=true;}else if(word=="CASE" && triggerBody)++triggerDepth;else if(word=="END" && triggerBody && triggerDepth>0)--triggerDepth;}
        if (isPostgresLexicalDialect(dialect) && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == TokenKind::Word) {
            const auto token = parsed.tokens[index];
            const auto word = upper(source.substr(token.begin, token.end - token.begin));
            if (word == "BEGIN" && postgresAtomicStart(source, parsed.tokens, start, index)) {
                ++postgresAtomicDepth;
            } else if (postgresAtomicDepth && word == "END") {
                // Only a statement boundary closes an atomic body. END
                // can also close a CASE expression or name a SELECT alias.
                const auto before = tokenText(previousCode(index));
                if (before == ";" || (before.size() == 6 && upper(before) == "ATOMIC"))
                    --postgresAtomicDepth;
            }
        }
        // SQLScript and SQL/PSM both use nested BEGIN ... END scopes.
        // END IF / FOR / WHILE close control flow, not the enclosing scope.
        if ((dialect == Dialect::HsqlDb || dialect == Dialect::SapHana) && index<parsed.tokens.size() &&
            parsed.tokens[index].begin==i && parsed.tokens[index].kind==TokenKind::Word) {
            const auto word=sparkWord(index);
            if (skipEndCaseSuffix) {
                skipEndCaseSuffix=false;
            } else if (sqlBlockDepth) {
                if (word=="BEGIN" || word=="CASE") {
                    ++sqlBlockDepth;
                } else if (word=="END") {
                    const auto next=sparkWord(index+1);
                    if (next!="IF" && next!="LOOP" && next!="WHILE" && next!="FOR" && next!="REPEAT") {
                        --sqlBlockDepth;
                        skipEndCaseSuffix=next=="CASE";
                    }
                }
            } else if (word=="BEGIN" && isCompoundDefinition(source.substr(start,i-start),dialect)) {
                sqlBlockDepth=1;
            }
        }
        if (teradataActionGroup && index<parsed.tokens.size() && parsed.tokens[index].begin==i &&
            parsed.tokens[index].kind==TokenKind::Symbol) {
            if (source[i]=='(') ++actionParentheses;
            else if (source[i]==')' && actionParentheses) --actionParentheses;
        }
        if ((dialect==Dialect::SparkSql || teradata || exasol) && index<parsed.tokens.size() &&
            parsed.tokens[index].begin==i && parsed.tokens[index].kind==TokenKind::Word) {
            const auto word=sparkWord(index);
            if (exasol && !exasolFunction && word=="FUNCTION") {
                const auto beginning=prefix(source.substr(start,parsed.tokens[index].end-start),dialect);
                exasolFunction=!beginning.empty() && beginning.front()=="CREATE" && (beginning.size()==2 ||
                    (beginning.size()==4 && beginning[1]=="OR" && beginning[2]=="REPLACE"));
            }
            if (!exasol && !sparkDepth && word=="PROCEDURE") {
                const auto beginning=prefix(source.substr(start,parsed.tokens[index].end-start),dialect);
                sparkProcedure=teradata ? beginning.size()==2 && (beginning.front()=="CREATE" || beginning.front()=="REPLACE") :
                    beginning.size()>=2 && beginning.front()=="CREATE" &&
                    (beginning[1]=="PROCEDURE" || (beginning.size()==4 && beginning[1]=="OR" && beginning[2]=="REPLACE"));
            }
            if (teradata && (word=="TRIGGER" || word=="MACRO") && !teradataActionGroup) {
                const auto beginning=prefix(source.substr(start,parsed.tokens[index].end-start),dialect);
                teradataActionGroup=beginning.size()==2 && (beginning.front()=="CREATE" || beginning.front()=="REPLACE");
            }
            if (word=="BEGIN" && (sparkDepth || (sparkProcedure && (teradata || sparkPrevious=="AS")) ||
                (teradataActionGroup && sparkWord(index+1)=="ATOMIC") ||
                (exasolFunction && !exasolBodyStarted) ||
                (!teradata && !exasol && sparkPrevious.empty() && sparkWord(index+1)!="TRANSACTION" && sparkWord(index+1)!="WORK"))) {
                ++sparkDepth;
                if (exasolFunction) exasolBodyStarted=true;
                sparkCommandStart=true;
            } else if (sparkEndSuffix) {
                sparkEndSuffix=false;
            } else if (sparkDepth && word=="END") {
                --sparkDepth;
                const auto next=sparkWord(index+1);
                sparkEndSuffix=next=="CASE" || next=="IF" || next=="LOOP" || next=="WHILE" ||
                    next=="REPEAT" || next=="FOR";
            } else if (sparkDepth) {
                if (word=="CASE" || (sparkCommandStart &&
                    (word=="IF" || word=="LOOP" || word=="WHILE" || word=="REPEAT" || word=="FOR")))
                    ++sparkDepth;
                sparkCommandStart=word=="THEN" || word=="ELSE" || word=="DO" || word=="ATOMIC";
            }
            sparkPrevious=word;
        }
        if (firebirdModule && delimiter == ";" && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == TokenKind::Word) {
            const auto &token = parsed.tokens[index];
            const auto word = upper(source.substr(token.begin, token.end - token.begin));
            bool localDeclaration = false;
            if (!firebirdBoundary.depth && word == "DECLARE") {
                const auto next = firstToken(token.end);
                if (next != parsed.tokens.end() && next->kind == TokenKind::Word) {
                    const auto kind = upper(source.substr(next->begin, next->end - next->begin));
                    localDeclaration = kind == "PROCEDURE" || kind == "FUNCTION";
                }
            }
            firebirdBoundary.word(word, localDeclaration);
        }
        if (dialect == Dialect::MySQL && source[i] == '\\' && delimiter == ";" && !plsqlUseSlash) {
            const auto width = detail::mySqlGoWidth(source, i);
            if (width) {
                if (mysqlBlock || isCompoundDefinition(source.substr(start, i - start), dialect))
                    requireMySqlRoutineEnd(i, index);
                append(i, width);
                i += width;
                start = i;
                continue;
            }
        }
        if(source.substr(i,delimiter.size())==delimiter){
            if (dialect==Dialect::Vertica && index<parsed.tokens.size() &&
                parsed.tokens[index].begin==i && verticaFunctionReturnEnd(source,parsed.tokens,start,index)) {
                i+=delimiter.size();
                continue;
            }
            if (postgresAtomicDepth || sqlBlockDepth) { i += delimiter.size(); continue; }
            if (actionParentheses || (exasolFunction && !exasolBodyStarted)) { i+=delimiter.size(); continue; }
            if (sparkDepth) {
                sparkCommandStart=true;
                sparkEndSuffix=false;
                i+=delimiter.size();
                continue;
            }
            if (controlBatch()) { i += delimiter.size(); continue; }
            if (firebirdModule && delimiter == ";" && firebirdBoundary.internalSemicolon()) {
                ++i;
                continue;
            }
            if (postgresPackageNeedsSlash) { i += delimiter.size(); continue; }
            // Bulk dumps often contain thousands of simple statements. The initial
            // lex already checked quotes and comments. A plain DML head proves both
            // content and non-compound status; keep custom delimiters on the full path.
            const auto simpleDml = [&] {
                if (compoundHeader || delimiter != ";") return false;
                const auto at = part.find_first_not_of(" \t\r\n");
                if (at == std::string_view::npos || part.size() - at <= 6 ||
                    !std::isspace(static_cast<unsigned char>(part[at + 6]))) return false;
                const auto head = upper(part.substr(at, 6));
                return head == "INSERT" || head == "SELECT" || head == "UPDATE" || head == "DELETE";
            }();
            const bool compound = !simpleDml && (compoundHeader || isCompoundDefinition(part, dialect) ||
                (plsqlUseSlash && isCompoundDefinition(part, Dialect::Oracle)));
            if (isPostgresLexicalDialect(dialect) && compound) {
                const auto first = static_cast<std::size_t>(firstToken(start) - parsed.tokens.begin());
                if (const auto end = postgresRoutineEnd(source, parsed.tokens, first, index)) {
                    appendTerminatedBlock(*end);
                    i = start = *end;
                    postgresDefinitionEnded = true;
                    continue;
                }
            }
            if (isPostgresLexicalDialect(dialect) && compound && isPackageDefinition(part, Dialect::Oracle)) {
                if (const auto end = compiler::highGoPackageDefinitionEnd(source.substr(start)); end && *end > i - start) {
                    appendTerminatedBlock(start + *end);
                    i = start = start + *end;
                    postgresDefinitionEnded = true;
                    continue;
                }
                postgresPackageNeedsSlash = true;
                i += delimiter.size();
                continue;
            }
            if ((plsqlUseSlash || dialect == Dialect::Oracle || dialect == Dialect::SQLServer) && compound) {
                if (dialect == Dialect::Oracle && !compoundHeader)
                    oracleSpec = isPackageSpecification(part, dialect);
                compoundHeader = true;
                if (dialect == Dialect::Oracle && i >= checkedThrough) {
                    if (const auto end = blockBoundary(index)) {
                        appendTerminatedBlock(*end);
                        i = start = *end;
                        continue;
                    }
                }
                i += delimiter.size();
                continue;
            }
            if(sqliteTrigger && triggerDepth>0){i+=delimiter.size();continue;}
            if (dialect == Dialect::MySQL && delimiter == ";" && compound) {
                if (!mysqlBlock) {
                    const auto first = firstToken(start);
                    const auto separator = parsed.tokens.begin() + index;
                    mysqlBlock = first < separator && std::any_of(first, separator, [&](const Token &token) {
                        return token.kind == TokenKind::Word && token.end - token.begin == 5 &&
                               upper(source.substr(token.begin, 5)) == "BEGIN";
                    });
                    compoundHeader = mysqlBlock;
                }
                if (mysqlBlock) {
                    // A handler, nested BEGIN or END IF is not a statement boundary.
                    // Include the body's semicolons but omit the outer client separator.
                    if (i >= checkedThrough) {
                        if (const auto end = blockBoundary(index)) {
                            append(*end - 1, 1);
                            i = start = *end;
                            continue;
                        }
                    }
                    ++i;
                    continue;
                }
            }
            append(i, delimiter.size(), simpleDml);
            i += delimiter.size();
            start = i;
            firebirdAtStatementStart = dialect == Dialect::Firebird;
            postgresDefinitionEnded = false;
            firebirdModule = false;
            firebirdBoundary = {};
            sparkPrevious.clear();
            exasolEnded=exasolFunction;
            sparkProcedure=sparkEndSuffix=teradataActionGroup=exasolFunction=exasolBodyStarted=false;
            actionParentheses=0;
            sparkCommandStart=true;
            continue;
        }
        if (firebirdAtStatementStart && !std::isspace(static_cast<unsigned char>(source[i])))
            firebirdAtStatementStart = false;
        ++i;
    }
    if (sparkDepth) throw std::runtime_error(teradata ? "Teradata 存储过程缺少对应的 END" : "Databricks / Spark SQL 脚本缺少对应的 END");
    if (sqlBlockDepth) throw std::runtime_error(dialect == Dialect::SapHana
        ? "SAP HANA SQLScript 缺少对应的 END" : "HyperSQL 复合 SQL 缺少对应的 END");
    if (actionParentheses) throw std::runtime_error("Teradata 触发器动作的括号未闭合");
    if (mysqlBlock) requireMySqlRoutineEnd(source.size(), parsed.tokens.size());
    append(source.size());
    if (!cursor && result.empty()) throw std::runtime_error("请先输入 SQL");
    if (cursor && cursor->terminatorEnd) {
        // An inline comment stays with the terminated statement even when
        // the caret moves to a continuation line inside /* ... */. Stop at a
        // newline outside trivia so a standalone leading comment still belongs
        // to the next statement. Never change the actual submitted SQL span.
        auto tail = cursor->terminatorEnd;
        auto token = std::upper_bound(parsed.tokens.begin(), parsed.tokens.end(), tail,
            [](std::size_t at, const Token &entry) { return at < entry.end; });
        while (token != parsed.tokens.end() && token->kind == TokenKind::Comment &&
               token->begin >= tail && token->begin <= cursor->offset) {
            if (source.substr(tail, token->begin - tail).find_first_of("\r\n") != std::string_view::npos) break;
            tail = token->end;
            ++token;
        }
        cursor->onTail = cursor->lineStart <= tail &&
            (cursor->offset < tail || token == parsed.tokens.end() || token->begin > cursor->offset);
    }
    return result;
}
} // namespace

std::vector<StatementSpan> splitStatements(std::string_view source, Dialect dialect, ScriptLimits limits) {
    return splitScript(source, dialect, limits, nullptr);
}

StatementTarget statementAtOffset(std::string_view source, Dialect dialect,
                                  std::size_t offset, ScriptLimits limits) {
    if (offset > source.size()) return {};
    const auto lineBreak = source.substr(0, offset).find_last_of("\r\n");
    const auto lineStart = lineBreak == std::string_view::npos ? detail::sqlTextStart(source) : lineBreak + 1;
    ScriptCursor cursor{offset, lineStart, source.find_first_not_of(" \t", lineStart)};
    const auto spans = splitScript(source, dialect, limits, &cursor);
    if (cursor.directive || spans.empty()) return {std::nullopt, cursor.directive, {}};
    auto span = std::find_if(spans.begin(), spans.end(), [offset](const auto &entry) {
        return offset <= entry.end;
    });
    if (span != spans.begin() && (span == spans.end() || cursor.onTail)) --span;
    // A blank line in an empty batch must never run a neighbour across GO,
    // DELIMITER or another client command.
    if (span->end <= cursor.previousCommandEnd || span->begin >= cursor.nextCommandBegin) return {};
    StatementTarget result{*span, false, {}};
    const auto delimiter = cursor.mysqlDelimiter;
    if (!delimiter.empty() && delimiter != ";") {
        const auto text = source.substr(span->begin, span->end - span->begin);
        if (text.find(';') != std::string_view::npos) {
            // The execution pipeline splits the submitted text again. Carry
            // only the active delimiter, never any intervening SQL. EOF ends
            // the statement without inventing a delimiter in the SQL body.
            result.scriptPrefix = "DELIMITER ";
            result.scriptPrefix.append(delimiter);
            if (text.front() != '\n' && text.front() != '\r') result.scriptPrefix += '\n';
        }
    }
    return result;
}
}
