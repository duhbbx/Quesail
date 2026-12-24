#include "quesail/sql.hpp"
#include "script_lines.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <stdexcept>
#include <unordered_set>

namespace quesail::sql {
namespace detail {
compiler::DialectProfile toCompilerProfile(Dialect dialect) noexcept {
    using D = compiler::Dialect;
    using E = compiler::SqlExtension;
    switch (dialect) {
    case Dialect::SQLite: return {D::SQLite, E::None};
    case Dialect::MySQL: return {D::MySQL, E::None};
    case Dialect::PostgreSQL: return {D::PostgreSQL, E::None};
    case Dialect::Oracle: return {D::Oracle, E::None};
    case Dialect::SQLServer: return {D::SQLServer, E::None};
    case Dialect::Firebird: return {D::Firebird, E::None};
    case Dialect::Trino: return {D::Trino, E::None};
    case Dialect::SparkSql: return {D::SparkSql, E::None};
    case Dialect::GoogleSql: return {D::GoogleSql, E::None};
    case Dialect::Databend: return {D::Databend, E::None};
    case Dialect::Snowflake: return {D::Snowflake, E::None};
    case Dialect::Impala: return {D::Impala, E::None};
    case Dialect::Dremio: return {D::Dremio, E::None};
    case Dialect::Kylin: return {D::Kylin, E::None};
    case Dialect::SapHana: return {D::SapHana, E::None};
    case Dialect::Phoenix: return {D::Phoenix, E::None};
    case Dialect::Informix: return {D::Informix, E::None};
    case Dialect::Vertica: return {D::Vertica, E::None};
    case Dialect::Teradata: return {D::Teradata, E::None};
    case Dialect::Exasol: return {D::Exasol, E::None};
    case Dialect::QuestDb: return {D::QuestDb, E::None};
    case Dialect::InfluxDb3: return {D::InfluxDb3, E::None};
    case Dialect::CnosDb: return {D::CnosDb, E::None};
    case Dialect::Tdengine: return {D::Tdengine, E::None};
    case Dialect::IoTDbTable: return {D::IoTDbTable, E::None};
    case Dialect::Access: return {D::Access, E::None};
    case Dialect::InterSystems: return {D::Iris, E::None};
    case Dialect::IoTDbTree: return {D::IoTDbTree, E::None};
    case Dialect::H2: return {D::H2, E::None};
    case Dialect::H2MsSqlServer: return {D::H2, E::H2MsSqlServer};
    case Dialect::HsqlDb: return {D::HsqlDb, E::None};
    case Dialect::CockroachDb: return {D::PostgreSQL, E::CockroachDb};
    case Dialect::ClickHouse: return {D::MySQL, E::ClickHouse};
    case Dialect::Cassandra: return {D::Cassandra, E::None};
    }
    return {D::PostgreSQL, E::None};
}
} // namespace detail
namespace {
namespace lb = compiler::lexer_bridge;
using detail::toCompilerProfile;

TokenKind toTokenKind(lb::BridgeTokenKind kind) noexcept {
    switch (kind) {
    case lb::BridgeTokenKind::Word: return TokenKind::Word;
    case lb::BridgeTokenKind::Number: return TokenKind::Number;
    case lb::BridgeTokenKind::String: return TokenKind::String;
    case lb::BridgeTokenKind::Identifier: return TokenKind::Identifier;
    case lb::BridgeTokenKind::Comment: return TokenKind::Comment;
    case lb::BridgeTokenKind::Symbol: return TokenKind::Symbol;
    }
    return TokenKind::Symbol;
}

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

bool lineSkipTrampoline(void *ctx, std::size_t begin, std::size_t end) {
    return (*static_cast<const detail::ClientLineHandler *>(ctx))(begin, end);
}
} // namespace

LexResult lex(std::string_view s, Dialect dialect) {
    const auto bridge = lb::lexForClient(s, toCompilerProfile(dialect));
    LexResult out;
    out.tokens.reserve(bridge.tokens.size());
    for (const auto &t : bridge.tokens)
        out.tokens.push_back({toTokenKind(t.kind), t.begin, t.end, t.h2BracketIdentifiers});
    out.diagnostics.reserve(bridge.diagnostics.size());
    for (const auto &d : bridge.diagnostics)
        out.diagnostics.push_back({d.offset, diagnosticMessage(d.kind)});
    return out;
}

void detail::visitScriptLines(std::string_view source, Dialect dialect, const ClientLineHandler &lines) {
    lb::lexForClient(source, toCompilerProfile(dialect), lineSkipTrampoline,
                     const_cast<void *>(static_cast<const void *>(&lines)));
}

bool isCreateTrigger(std::string_view source, Dialect dialect) {
    return lb::isCreateTrigger(source, toCompilerProfile(dialect));
}

bool isSingleStatement(std::string_view s, Dialect d, std::string &error) {
    if (((d == Dialect::SparkSql || d == Dialect::Firebird) && isCompoundDefinition(s, d)) ||
        d == Dialect::Cassandra) {
        try {
            if (splitStatements(s, d).size() == 1) return true;
            error = "每次运行一个 SQL 脚本块。";
        } catch (const std::exception &e) {
            error = e.what();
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
        const auto upper = lb::toAsciiUpper(text);
        if (!first && !gap.empty()) {
            if (gap.find('\n') != std::string_view::npos || (token.kind == TokenKind::Word && clauses.find(upper) != clauses.end())) out += '\n';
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
