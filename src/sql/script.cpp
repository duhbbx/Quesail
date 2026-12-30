#include "quesail/sql/statement_cursor.hpp"
#include "oracle_script.hpp"
#include "mysql_script.hpp"
#include "script_lines.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/simd_structural_index.hpp"
#include <algorithm>
#include <optional>
#include <stdexcept>

namespace quesail::sql {
namespace {
namespace lb = compiler::lexer_bridge;
using detail::toCompilerProfile;

const char *diagnosticMessage(lb::BridgeDiagKind kind) noexcept {
    switch (kind) {
    case lb::BridgeDiagKind::UnterminatedBlockComment: return "注释缺少结束符 */";
    case lb::BridgeDiagKind::UnterminatedDollarQuote: return "美元引号字符串未结束";
    case lb::BridgeDiagKind::UnterminatedQuote: return "引号未闭合";
    case lb::BridgeDiagKind::UnterminatedAlternativeQuote: return "替代引号字符串未闭合";
    case lb::BridgeDiagKind::InvalidClickHouseHash: return "ClickHouse 的 # 注释需要后接空格或 !";
    }
    return "引号未闭合";
}

const compiler::DialectProfile oracleProfile = compiler::referenceEngineProfile(compiler::CoreReferenceEngine::Oracle);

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
    if (source.size() > limits.bytes)
        throw std::runtime_error("SQL 脚本超过 " + std::to_string(limits.bytes / (1024 * 1024)) + " MB");
    const auto profile = toCompilerProfile(dialect);
    const auto lexT = compiler::lexerDialectTraits(profile);
    if (!cursor && lexical::supportsFastSimpleScriptSplit(profile)) {
        if (source.size() >= 16384) {
            const std::string up = lb::toAsciiUpper(source);
            const bool hasCompound =
                up.find("BEGIN") != std::string::npos ||
                up.find("DELIMITER") != std::string::npos ||
                up.find("PROCEDURE") != std::string::npos ||
                up.find("FUNCTION") != std::string::npos ||
                up.find("TRIGGER") != std::string::npos ||
                up.find("DO ") != std::string::npos ||
                up.find("DO$") != std::string::npos;
            if (!hasCompound) {
                const auto idx = simd::buildStructuralIndex(source, profile.dialect);
                if (idx.unmatchedOpens.empty() && idx.unmatchedCloses.empty()) {
                    if (idx.statements.size() > limits.statements)
                        throw std::runtime_error("每次最多运行 " + std::to_string(limits.statements) + " 条 SQL");
                    std::vector<StatementSpan> simdResult;
                    simdResult.reserve(idx.statements.size());
                    for (const auto &s : idx.statements) {
                        std::size_t end = s.end;
                        while (end > s.begin && lb::isAsciiSpace(static_cast<unsigned char>(source[end - 1]))) {
                            --end;
                        }
                        if (end > s.begin && source[end - 1] == ';') {
                            --end;
                        }
                        simdResult.push_back({s.begin, end, false, false});
                    }
                    return simdResult;
                }
            }
        }
        std::vector<lexical::FastStatementSpan> fastSpans;
        if (lexical::scanSimpleStatementBoundaries(source, lexical::flagsForProfile(profile), fastSpans)) {
            if (fastSpans.size() > limits.statements)
                throw std::runtime_error("每次最多运行 " + std::to_string(limits.statements) + " 条 SQL");
            std::vector<StatementSpan> fastResult;
            fastResult.reserve(fastSpans.size());
            for (const auto &s : fastSpans) {
                const std::size_t spanEnd = s.terminated && s.rawEnd > s.rawBegin ? s.rawEnd - 1 : s.rawEnd;
                fastResult.push_back({s.rawBegin, spanEnd, false, false});
            }
            return fastResult;
        }
    }
    auto parsed = lb::lexForClient(source, profile);
    if (!parsed.diagnostics.empty())
        throw std::runtime_error(diagnosticMessage(parsed.diagnostics.front().kind));

    std::vector<StatementSpan> result;
    std::size_t start = lb::skipUtf8Bom(source), index = 0;
    std::string delimiter = ";";
    bool leading = true;
    int triggerDepth = 0;
    bool triggerBody = false, sqliteTrigger = false;

    std::vector<std::size_t> controlBatches;
    if (lexT.isSqlServer) {
        auto batches = lb::findSqlServerControlBatches(source, parsed.tokens);
        if (batches.unsupportedGo)
            throw std::runtime_error("GO 后仅支持同行注释，不支持重复次数或其他参数");
        controlBatches = std::move(batches.batchStarts);
    }
    const auto controlBatch = [&] {
        return std::binary_search(controlBatches.begin(), controlBatches.end(), start);
    };

    std::size_t postgresAtomicDepth = 0;
    std::size_t sqlBlockDepth = 0;
    bool skipEndCaseSuffix = false;
    std::size_t sparkDepth = 0;
    const bool teradata = lexT.isTeradata;
    const bool exasol = lexT.isExasol;
    bool exasolFunction = false, exasolBodyStarted = false, exasolEnded = false;
    bool teradataActionGroup = false;
    std::size_t actionParentheses = 0;
    bool sparkProcedure = false, sparkCommandStart = true, sparkEndSuffix = false;
    std::string sparkPrevious;
    const auto sparkWord = [&](std::size_t next) {
        while (next < parsed.tokens.size() && parsed.tokens[next].kind == lb::BridgeTokenKind::Comment) ++next;
        if (next == parsed.tokens.size() || parsed.tokens[next].kind != lb::BridgeTokenKind::Word)
            return std::string{};
        const auto token = parsed.tokens[next];
        return lb::toAsciiUpper(source.substr(token.begin, token.end - token.begin));
    };

    bool plsqlUseSlash = false;
    // Once a slash/batch-delimited definition is identified, its header is
    // stable. Re-lexing the growing prefix at every internal ';' is quadratic.
    bool compoundHeader = false, oracleSpec = false, mysqlBlock = false;
    std::size_t checkedThrough = 0;
    const auto previousCode = [&](std::size_t pos) {
        while (pos && parsed.tokens[pos - 1].kind == lb::BridgeTokenKind::Comment) --pos;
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
            return pos < tokens.size() && tokens[pos].kind == lb::BridgeTokenKind::Word &&
                   lb::iequalsAscii(tokenText(pos), "END");
        };
        auto end = previousCode(separator);
        if (!isEnd(end) && end < tokens.size() &&
            (tokens[end].kind == lb::BridgeTokenKind::Identifier || tokens[end].kind == lb::BridgeTokenKind::Word))
            end = previousCode(end); // END label;
        if (!isEnd(end)) return {};
        if (oracleSpec) {
            // A CASE initializer can also end in END; avoid repeatedly parsing
            // a growing specification at the end of each such declaration.
            const auto before = tokenText(previousCode(end));
            if (before != ";" && !lb::iequalsAscii(before, "AS") && !lb::iequalsAscii(before, "IS")) return {};
        }
        auto next = separator + 1;
        while (next < tokens.size() && tokens[next].kind == lb::BridgeTokenKind::Comment) ++next;
        if (lexT.isOracle && (next == tokens.size() || tokenText(next) == "/")) return {};

        // A local subprogram or nested block may also have ended here.
        // Parse a growing window of whole tokens, so even many nested ENDs
        // do not trigger a full parse for every potential boundary.
        const auto at = tokens[separator].end;
        const auto limit = oracleSpec ? at : at + std::min(at - start, source.size() - at);
        const auto after = std::upper_bound(tokens.begin() + static_cast<std::ptrdiff_t>(separator), tokens.end(), limit,
            [](auto offset, const lb::BridgeToken &t) { return offset < t.end; });
        checkedThrough = (after - 1)->end;
        const auto window = source.substr(start, checkedThrough - start);
        const auto boundary = lexT.isExactMySql
            ? compiler::mysqlRoutineDefinitionEnd(window)
            : compiler::oraclePlSqlBlockEnd(window, oracleSpec);
        if (!boundary || *boundary < at - start || window[*boundary - 1] != ';') return {};
        return start + *boundary;
    };

    bool postgresDefinitionEnded = false, postgresPackageNeedsSlash = false;
    bool firebirdAtStatementStart = lexT.isFirebird;
    bool firebirdModule = false;
    bool cqlBatch = false, cqlBatchStatement = false;
    lb::FirebirdModuleTracker firebirdBoundary;
    const auto firstToken = [&](std::size_t begin) {
        auto token = std::lower_bound(parsed.tokens.begin(), parsed.tokens.end(), begin,
            [](const lb::BridgeToken &entry, std::size_t offset) { return entry.begin < offset; });
        while (token != parsed.tokens.end() && token->kind == lb::BridgeTokenKind::Comment) ++token;
        return token;
    };
    const auto prefixWords = [&](std::size_t endOffset) {
        std::vector<std::string> words;
        for (auto it = firstToken(start); it != parsed.tokens.end() && it->begin < endOffset; ++it) {
            if (it->kind == lb::BridgeTokenKind::Comment) continue;
            words.push_back(lb::toAsciiUpper(source.substr(it->begin, it->end - it->begin)));
            if (words.size() == 12) break;
        }
        return words;
    };
    const auto content = [&](std::size_t begin, std::size_t end) {
        if (lexT.isH2) {
            const auto token = firstToken(begin);
            return token != parsed.tokens.end() && token->begin < end;
        }
        auto part = lb::lexForClient(source.substr(begin, end - begin), profile);
        return std::any_of(part.tokens.begin(), part.tokens.end(),
                           [](const lb::BridgeToken &token) { return token.kind != lb::BridgeTokenKind::Comment; });
    };
    const auto append = [&](std::size_t end, std::size_t delimiterSize = 0, bool simpleDml = false) {
        if (simpleDml || content(start, end)) {
            if (result.size() >= limits.statements)
                throw std::runtime_error("每次最多运行 " + std::to_string(limits.statements) + " 条 SQL");
            const auto statement = source.substr(start, end - start);
            const bool compound = cqlBatchStatement || (!lexT.isCassandra && !simpleDml && (controlBatch() || lb::isCompoundDefinition(statement, profile) ||
                (plsqlUseSlash && lb::isCompoundDefinition(statement, oracleProfile))));
            const auto h2BracketIdentifiers = lexT.isH2 && firstToken(start)->h2BracketIdentifiers;
            result.push_back({start, end, compound, h2BracketIdentifiers});
            if (cursor && end < cursor->offset)
                cursor->terminatorEnd = delimiterSize ? end + delimiterSize : 0;
        }
        compoundHeader = oracleSpec = mysqlBlock = false;
        checkedThrough = 0;
        triggerDepth = 0;
        triggerBody = false;
        sqliteTrigger = false;
        cqlBatch = false;
        cqlBatchStatement = false;
    };
    const auto appendTerminatedBlock = [&](std::size_t end) {
        append(end);
        // END; belongs to the submitted block, so delimiterSize is zero.
        // A caret in a trailing comment still targets this block, never
        // the next SQL statement on the following line.
        if (cursor && end && end < cursor->offset && source[end - 1] == ';')
            cursor->terminatorEnd = end;
    };
    const bool clientLines = lexT.isSqlServer || lexT.isExactMySql ||
                             lexT.isPostgres || lexT.isOracle;
    for (std::size_t i = start; i < source.size();) {
        const bool atLine = leading;
        if (source[i] == '\n' || (clientLines && source[i] == '\r')) leading = true;
        else if (!lb::isAsciiSpace(static_cast<unsigned char>(source[i]))) leading = false;
        while (index < parsed.tokens.size() && parsed.tokens[index].end <= i) ++index;
        if (index < parsed.tokens.size() && parsed.tokens[index].begin == i) {
            auto token = parsed.tokens[index];
            if (token.kind == lb::BridgeTokenKind::Comment || token.kind == lb::BridgeTokenKind::String ||
                token.kind == lb::BridgeTokenKind::Identifier) {
                if (token.kind != lb::BridgeTokenKind::Comment) firebirdAtStatementStart = false;
                i = token.end;
                continue;
            }
        }
        if (firebirdAtStatementStart && index + 1 < parsed.tokens.size() && parsed.tokens[index].begin == i) {
            const auto &set = parsed.tokens[index];
            const auto &term = parsed.tokens[index + 1];
            if (set.kind == lb::BridgeTokenKind::Word && term.kind == lb::BridgeTokenKind::Word &&
                lb::iequalsAscii(source.substr(set.begin, set.end - set.begin), "SET") &&
                lb::iequalsAscii(source.substr(term.begin, term.end - term.begin), "TERM")) {
                const auto directive = lb::scanFirebirdSetTerm(source, term.end, delimiter);
                if (directive.status == lb::FirebirdTermStatus::MissingCurrent)
                    throw std::runtime_error("SET TERM 缺少当前结束符");
                if (directive.status == lb::FirebirdTermStatus::InvalidNext)
                    throw std::runtime_error("Firebird SET TERM 结束符无效");
                if (cursor) {
                    // SET TERM can occur mid-line, immediately before SQL.
                    const bool adjacent = directive.end < source.size() &&
                        !lb::isAsciiSpace(static_cast<unsigned char>(source[directive.end]));
                    cursor->clientCommand(i, adjacent ? directive.end - 1 : directive.end);
                }
                i = directive.end;
                start = i;
                delimiter = std::string(directive.next);
                continue;
            }
        }
        if (firebirdAtStatementStart && index < parsed.tokens.size() && parsed.tokens[index].begin == i) {
            std::vector<std::string> fbWords;
            for (auto next = index; next < parsed.tokens.size() && fbWords.size() < 4; ++next) {
                const auto &token = parsed.tokens[next];
                if (token.kind == lb::BridgeTokenKind::Comment) continue;
                fbWords.push_back(token.kind == lb::BridgeTokenKind::Word
                    ? lb::toAsciiUpper(source.substr(token.begin, token.end - token.begin)) : std::string{});
            }
            firebirdModule = lb::isFirebirdModulePrefix(fbWords);
        }
        if (atLine && (source[i] == '/' || source[i] == 'D' || source[i] == 'd' ||
                       source[i] == 'G' || source[i] == 'g' || source[i] == '!')) {
            auto lineEnd = clientLines ? lb::lineEnd(source, i) : source.find('\n', i);
            if (lineEnd == std::string_view::npos) lineEnd = source.size();
            const auto line = source.substr(i, lineEnd - i);
            if ((lexT.isExactMySql || lexT.isSparkSql) && !line.empty() && line[0] == '!') {
                if (const auto dir = lb::parsePlSqlUseSlashDirective(line); dir.matched) {
                    if (content(start, i)) throw std::runtime_error("plsqlUseSlash 前的 SQL 缺少结束符");
                    if (cursor) cursor->clientCommand(i, lineEnd);
                    plsqlUseSlash = dir.value;
                    start = lineEnd;
                    i = lineEnd;
                    continue;
                }
            }
            if (lexT.isExactMySql) {
                if (const auto dir = lb::scanMySqlDelimiterDirective(line, delimiter); dir.matched) {
                    if (content(start, i)) throw std::runtime_error("DELIMITER 前的 SQL 缺少结束符");
                    if (!dir.valid) throw std::runtime_error("DELIMITER 结束符无效");
                    if (cursor) {
                        cursor->clientCommand(i, lineEnd);
                        if (lineEnd < cursor->offset) cursor->mysqlDelimiter = dir.value;
                    }
                    delimiter = std::string(dir.value);
                    start = lineEnd;
                    i = lineEnd;
                    continue;
                }
            }
            const bool postgresSlash = lexT.isPostgres && !line.empty() && line[0] == '/' &&
                ((postgresDefinitionEnded && !content(start, i)) ||
                 lb::isPackageDefinition(source.substr(start, i - start), oracleProfile));
            const bool slash = (plsqlUseSlash || lexT.isOracle || postgresSlash ||
                (exasol && (exasolFunction || (exasolEnded && !content(start, i))))) &&
                !line.empty() && line[0] == '/' &&
                (lb::isAllAsciiSpace(line.substr(1)) ||
                 (lexT.isOracle && lb::isOracleSlashLine(line, tokenText(previousCode(index)) == ";")) ||
                 (postgresSlash && lb::isOracleSlashLine(line, true)));
            const bool go = lexT.isSqlServer && lb::isSqlServerGoLine(line);
            if (slash || go) {
                if (cursor) cursor->clientCommand(i, lineEnd);
                append(i);
                start = lineEnd;
                i = lineEnd;
                postgresDefinitionEnded = false;
                postgresPackageNeedsSlash = false;
                if (exasol) {
                    exasolFunction = exasolBodyStarted = exasolEnded = false;
                    sparkDepth = 0;
                    sparkCommandStart = true;
                    sparkEndSuffix = false;
                    sparkPrevious.clear();
                }
                continue;
            }
        }
        auto part = source.substr(start, i - start + 1);
        if (lexT.isSqlite && !sqliteTrigger && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == lb::BridgeTokenKind::Word) {
            auto token = parsed.tokens[index];
            if (lb::iequalsAscii(source.substr(token.begin, token.end - token.begin), "TRIGGER"))
                sqliteTrigger = lb::isCompoundDefinition(source.substr(start, token.end - start), profile);
        }
        if (sqliteTrigger && index < parsed.tokens.size() && parsed.tokens[index].begin == i &&
            parsed.tokens[index].kind == lb::BridgeTokenKind::Word) {
            auto token = parsed.tokens[index];
            auto word = lb::toAsciiUpper(source.substr(token.begin, token.end - token.begin));
            if (word == "BEGIN") { ++triggerDepth; triggerBody = true; }
            else if (word == "CASE" && triggerBody) ++triggerDepth;
            else if (word == "END" && triggerBody && triggerDepth > 0) --triggerDepth;
        }
        if (lexT.isPostgres && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == lb::BridgeTokenKind::Word) {
            const auto token = parsed.tokens[index];
            const auto word = source.substr(token.begin, token.end - token.begin);
            if (lb::iequalsAscii(word, "BEGIN") && lb::isPostgresAtomicStart(source, parsed.tokens, start, index)) {
                ++postgresAtomicDepth;
            } else if (postgresAtomicDepth && lb::iequalsAscii(word, "END")) {
                // Only a statement boundary closes an atomic body. END
                // can also close a CASE expression or name a SELECT alias.
                const auto before = tokenText(previousCode(index));
                if (before == ";" || lb::iequalsAscii(before, "ATOMIC"))
                    --postgresAtomicDepth;
            }
        }
        // SQLScript and SQL/PSM both use nested BEGIN ... END scopes.
        // END IF / FOR / WHILE close control flow, not the enclosing scope.
        if ((lexT.isHsqlDb || lexT.isSapHana) && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == lb::BridgeTokenKind::Word) {
            const auto word = sparkWord(index);
            if (skipEndCaseSuffix) {
                skipEndCaseSuffix = false;
            } else if (sqlBlockDepth) {
                if (word == "BEGIN" || word == "CASE") {
                    ++sqlBlockDepth;
                } else if (word == "END") {
                    const auto next = sparkWord(index + 1);
                    if (next != "IF" && next != "LOOP" && next != "WHILE" && next != "FOR" && next != "REPEAT") {
                        --sqlBlockDepth;
                        skipEndCaseSuffix = next == "CASE";
                    }
                }
            } else if (word == "BEGIN" && lb::isCompoundDefinition(source.substr(start, i - start), profile)) {
                sqlBlockDepth = 1;
            }
        }
        if (teradataActionGroup && index < parsed.tokens.size() && parsed.tokens[index].begin == i &&
            parsed.tokens[index].kind == lb::BridgeTokenKind::Symbol) {
            if (source[i] == '(') ++actionParentheses;
            else if (source[i] == ')' && actionParentheses) --actionParentheses;
        }
        if ((lexT.isSparkSql || teradata || exasol) && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == lb::BridgeTokenKind::Word) {
            const auto word = sparkWord(index);
            if (exasol && !exasolFunction && word == "FUNCTION") {
                const auto beginning = prefixWords(parsed.tokens[index].end);
                exasolFunction = !beginning.empty() && beginning.front() == "CREATE" && (beginning.size() == 2 ||
                    (beginning.size() == 4 && beginning[1] == "OR" && beginning[2] == "REPLACE"));
            }
            if (!exasol && !sparkDepth && word == "PROCEDURE") {
                const auto beginning = prefixWords(parsed.tokens[index].end);
                sparkProcedure = teradata
                    ? beginning.size() == 2 && (beginning.front() == "CREATE" || beginning.front() == "REPLACE")
                    : beginning.size() >= 2 && beginning.front() == "CREATE" &&
                        (beginning[1] == "PROCEDURE" ||
                         (beginning.size() == 4 && beginning[1] == "OR" && beginning[2] == "REPLACE"));
            }
            if (teradata && (word == "TRIGGER" || word == "MACRO") && !teradataActionGroup) {
                const auto beginning = prefixWords(parsed.tokens[index].end);
                teradataActionGroup = beginning.size() == 2 && (beginning.front() == "CREATE" || beginning.front() == "REPLACE");
            }
            if (word == "BEGIN" && (sparkDepth || (sparkProcedure && (teradata || sparkPrevious == "AS")) ||
                (teradataActionGroup && sparkWord(index + 1) == "ATOMIC") ||
                (exasolFunction && !exasolBodyStarted) ||
                (!teradata && !exasol && sparkPrevious.empty() && sparkWord(index + 1) != "TRANSACTION" && sparkWord(index + 1) != "WORK"))) {
                ++sparkDepth;
                if (exasolFunction) exasolBodyStarted = true;
                sparkCommandStart = true;
            } else if (sparkEndSuffix) {
                sparkEndSuffix = false;
            } else if (sparkDepth && word == "END") {
                --sparkDepth;
                const auto next = sparkWord(index + 1);
                sparkEndSuffix = next == "CASE" || next == "IF" || next == "LOOP" || next == "WHILE" ||
                    next == "REPEAT" || next == "FOR";
            } else if (sparkDepth) {
                if (word == "CASE" || (sparkCommandStart &&
                    (word == "IF" || word == "LOOP" || word == "WHILE" || word == "REPEAT" || word == "FOR")))
                    ++sparkDepth;
                sparkCommandStart = word == "THEN" || word == "ELSE" || word == "DO" || word == "ATOMIC";
            }
            sparkPrevious = word;
        }
        if (lexT.isCassandra && delimiter == ";" && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == lb::BridgeTokenKind::Word) {
            const auto word = sparkWord(index);
            if (!cqlBatch && word == "BEGIN" &&
                parsed.tokens.begin() + static_cast<std::ptrdiff_t>(index) == firstToken(start)) {
                auto next = firstToken(parsed.tokens[index].end);
                if (next != parsed.tokens.end() && next->kind == lb::BridgeTokenKind::Word) {
                    const auto w1 = lb::toAsciiUpper(source.substr(next->begin, next->end - next->begin));
                    bool isBatch = (w1 == "BATCH");
                    if (!isBatch && (w1 == "UNLOGGED" || w1 == "COUNTER")) {
                        auto next2 = firstToken(next->end);
                        isBatch = next2 != parsed.tokens.end() && next2->kind == lb::BridgeTokenKind::Word &&
                                  lb::iequalsAscii(source.substr(next2->begin, next2->end - next2->begin), "BATCH");
                    }
                    if (isBatch) {
                        cqlBatch = true;
                        cqlBatchStatement = true;
                    }
                }
            } else if (cqlBatch && word == "APPLY") {
                auto next = firstToken(parsed.tokens[index].end);
                if (next != parsed.tokens.end() && next->kind == lb::BridgeTokenKind::Word &&
                    lb::iequalsAscii(source.substr(next->begin, next->end - next->begin), "BATCH")) {
                    cqlBatch = false;
                }
            }
        }
        if (firebirdModule && delimiter == ";" && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == lb::BridgeTokenKind::Word) {
            const auto &token = parsed.tokens[index];
            const auto word = lb::toAsciiUpper(source.substr(token.begin, token.end - token.begin));
            bool localDeclaration = false;
            if (!firebirdBoundary.depth && word == "DECLARE") {
                const auto next = firstToken(token.end);
                if (next != parsed.tokens.end() && next->kind == lb::BridgeTokenKind::Word) {
                    const auto kind = source.substr(next->begin, next->end - next->begin);
                    localDeclaration = lb::iequalsAscii(kind, "PROCEDURE") || lb::iequalsAscii(kind, "FUNCTION");
                }
            }
            firebirdBoundary.word(word, localDeclaration);
        }
        if (lexT.isExactMySql && source[i] == '\\' && delimiter == ";" && !plsqlUseSlash) {
            const auto width = lb::mySqlGoWidth(source, i);
            if (width) {
                if (mysqlBlock || lb::isCompoundDefinition(source.substr(start, i - start), profile))
                    requireMySqlRoutineEnd(i, index);
                append(i, width);
                i += width;
                start = i;
                continue;
            }
        }
        if (source.substr(i, delimiter.size()) == delimiter) {
            if (lexT.isVertica && index < parsed.tokens.size() &&
                parsed.tokens[index].begin == i && lb::isVerticaFunctionReturnEnd(source, parsed.tokens, start, index)) {
                i += delimiter.size();
                continue;
            }
            if (postgresAtomicDepth || sqlBlockDepth) { i += delimiter.size(); continue; }
            if (actionParentheses || (exasolFunction && !exasolBodyStarted)) { i += delimiter.size(); continue; }
            if (sparkDepth) {
                sparkCommandStart = true;
                sparkEndSuffix = false;
                i += delimiter.size();
                continue;
            }
            if (controlBatch()) { i += delimiter.size(); continue; }
            if (lexT.isCassandra && cqlBatch) { i += delimiter.size(); continue; }
            if (firebirdModule && delimiter == ";" && firebirdBoundary.internalSemicolon()) {
                ++i;
                continue;
            }
            if (postgresPackageNeedsSlash) { i += delimiter.size(); continue; }
            // Bulk dumps often contain thousands of simple statements. The initial
            // lex already checked quotes and comments. A plain DML head proves both
            // content and non-compound status; keep custom delimiters on the full path.
            const bool simpleDml = !compoundHeader && delimiter == ";" && lb::isSimpleDmlPrefix(part);
            const bool compound = !simpleDml && (compoundHeader || lb::isCompoundDefinition(part, profile) ||
                (plsqlUseSlash && lb::isCompoundDefinition(part, oracleProfile)));
            if (lexT.isPostgres && compound) {
                const auto first = static_cast<std::size_t>(firstToken(start) - parsed.tokens.begin());
                const auto routine = lb::scanPostgresRoutineEnd(source, parsed.tokens, first, index);
                if (routine.status == lb::RoutineBoundaryStatus::Unterminated)
                    throw std::runtime_error("函数或存储过程缺少匹配的 BEGIN … END;，请检查例程体和结束符");
                if (routine.status == lb::RoutineBoundaryStatus::Found) {
                    appendTerminatedBlock(routine.endOffset);
                    i = start = routine.endOffset;
                    postgresDefinitionEnded = true;
                    continue;
                }
            }
            if (lexT.isPostgres && compound && lb::isPackageDefinition(part, oracleProfile)) {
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
            if ((plsqlUseSlash || lexT.isOracle || lexT.isSqlServer) && compound) {
                if (lexT.isOracle && !compoundHeader)
                    oracleSpec = lb::isPackageSpecification(part, profile);
                compoundHeader = true;
                if (lexT.isOracle && i >= checkedThrough) {
                    if (const auto end = blockBoundary(index)) {
                        appendTerminatedBlock(*end);
                        i = start = *end;
                        continue;
                    }
                }
                i += delimiter.size();
                continue;
            }
            if (sqliteTrigger && triggerDepth > 0) { i += delimiter.size(); continue; }
            if (lexT.isExactMySql && delimiter == ";" && compound) {
                if (!mysqlBlock) {
                    const auto first = firstToken(start);
                    const auto separator = parsed.tokens.begin() + static_cast<std::ptrdiff_t>(index);
                    mysqlBlock = first < separator && std::any_of(first, separator, [&](const lb::BridgeToken &token) {
                        return token.kind == lb::BridgeTokenKind::Word &&
                               lb::iequalsAscii(source.substr(token.begin, token.end - token.begin), "BEGIN");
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
            firebirdAtStatementStart = lexT.isFirebird;
            postgresDefinitionEnded = false;
            firebirdModule = false;
            firebirdBoundary = {};
            sparkPrevious.clear();
            exasolEnded = exasolFunction;
            sparkProcedure = sparkEndSuffix = teradataActionGroup = exasolFunction = exasolBodyStarted = false;
            actionParentheses = 0;
            sparkCommandStart = true;
            continue;
        }
        if (firebirdAtStatementStart && !lb::isAsciiSpace(static_cast<unsigned char>(source[i])))
            firebirdAtStatementStart = false;
        ++i;
    }
    if (sparkDepth) throw std::runtime_error(teradata ? "Teradata 存储过程缺少对应的 END" : "Databricks / Spark SQL 脚本缺少对应的 END");
    if (cqlBatch) throw std::runtime_error("CQL BATCH 缺少匹配的 APPLY BATCH");
    if (sqlBlockDepth) throw std::runtime_error(lexT.isSapHana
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
            [](std::size_t at, const lb::BridgeToken &entry) { return at < entry.end; });
        while (token != parsed.tokens.end() && token->kind == lb::BridgeTokenKind::Comment &&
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

bool isCompoundDefinition(std::string_view source, Dialect dialect) {
    return lb::isCompoundDefinition(source, toCompilerProfile(dialect));
}

std::string oracleRpcStatement(std::string_view source) {
    return lb::stripOracleClientDelimiters(source);
}

bool isPackageDefinition(std::string_view source, Dialect dialect) {
    return lb::isPackageDefinition(source, toCompilerProfile(dialect));
}

bool isPackageSpecification(std::string_view source, Dialect dialect) {
    return lb::isPackageSpecification(source, toCompilerProfile(dialect));
}

std::string_view statementSource(std::string_view source, StatementSpan span, Dialect dialect) {
    if (span.begin > span.end || span.end > source.size()) throw std::invalid_argument("invalid SQL statement span");
    auto end = span.end;
    if (compiler::lexerDialectTraits(toCompilerProfile(dialect)).isSqlServer && end < source.size() && source[end] == ';') ++end;
    return source.substr(span.begin, end - span.begin);
}

std::vector<StatementSpan> splitStatements(std::string_view source, Dialect dialect, ScriptLimits limits) {
    return splitScript(source, dialect, limits, nullptr);
}

StatementTarget statementAtOffset(std::string_view source, Dialect dialect,
                                  std::size_t offset, ScriptLimits limits) {
    if (offset > source.size()) return {};
    const auto lineBreak = source.substr(0, offset).find_last_of("\r\n");
    const auto lineStart = lineBreak == std::string_view::npos ? lb::skipUtf8Bom(source) : lineBreak + 1;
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
