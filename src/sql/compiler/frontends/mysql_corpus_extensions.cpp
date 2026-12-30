// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mysql_corpus_extensions.hpp"
#include "frontends_mysql.hpp"
#include "../dialects/ext/mysql_variables.hpp"
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace quesail::sql::compiler {
bool MySQLParser::contextualIdentifier(std::string_view word) const {
  return context_.options.extension == SqlExtension::None && asciiUpper(word) == "QUALIFY";
}

namespace {

class CloneCursor {
public:
  CloneCursor(const std::vector<Token> &tokens, std::size_t cursor)
      : tokens_(tokens), pos_(cursor) {}

  std::size_t pos() const { return pos_; }

  const Token &current(std::size_t offset = 0) const {
    const std::size_t index = pos_ + offset;
    if (index >= tokens_.size()) return tokens_.back();
    return tokens_[index];
  }

  const Token &previous() const {
    return pos_ > 0 ? tokens_[pos_ - 1] : tokens_.front();
  }

  bool atKeyword(std::string_view word, std::size_t offset = 0) const {
    const auto &tok = current(offset);
    return tok.kind == TokenKind::Word && asciiUpper(tok.value) == word;
  }

  bool atSymbol(std::string_view sym, std::size_t offset = 0) const {
    const auto &tok = current(offset);
    return tok.kind == TokenKind::Symbol && tok.value == sym;
  }

  bool eatKeyword(std::string_view word) {
    if (!atKeyword(word)) return false;
    ++pos_;
    return true;
  }

  bool eatSymbol(std::string_view sym) {
    if (!atSymbol(sym)) return false;
    ++pos_;
    return true;
  }

  const Token &take() {
    const auto &tok = current();
    if (pos_ + 1 < tokens_.size()) ++pos_;
    return tok;
  }

  MySqlCloneParseResult fail(DiagnosticCode code, SourceRange range, std::string message) const {
    MySqlCloneParseResult out;
    out.error = Diagnostic{code, range, std::move(message)};
    out.next = pos_;
    return out;
  }

  MySqlCloneParseResult failHere(std::string message,
                                 DiagnosticCode code = DiagnosticCode::ExpectedToken) const {
    return fail(code, current().range, std::move(message));
  }

  bool parseDataDirectory(std::optional<MySqlCloneParseResult> &err) {
    if (!eatKeyword("DATA")) {
      err = failHere("expected DATA DIRECTORY in CLONE statement");
      return false;
    }
    if (!eatKeyword("DIRECTORY")) {
      err = failHere("expected DIRECTORY after DATA in CLONE statement");
      return false;
    }
    eatSymbol("=");
    if (current().kind != TokenKind::String || current().value.empty()) {
      err = failHere("CLONE DATA DIRECTORY requires a non-empty string literal",
                     DiagnosticCode::InvalidQueryShape);
      return false;
    }
    take();
    return true;
  }

  static bool parsePort(std::string_view text, std::uint32_t &portOut) {
    if (text.empty()) return false;
    std::uint64_t value = 0;
    for (unsigned char ch : text) {
      if (!std::isdigit(ch)) return false;
      value = value * 10u + static_cast<unsigned>(ch - '0');
      if (value > 65535u) return false;
    }
    if (value == 0u) return false;
    portOut = static_cast<std::uint32_t>(value);
    return true;
  }

private:
  const std::vector<Token> &tokens_;
  std::size_t pos_ = 0;
};

} // namespace

std::optional<MySqlCloneParseResult> parseMySqlCloneStatement(
    const Compilation &context,
    const std::vector<Token> &tokens,
    std::size_t cursor) {
  if (context.dialect != Dialect::MySQL ||
      context.options.extension != SqlExtension::None ||
      tokens.empty() || cursor >= tokens.size()) {
    return std::nullopt;
  }
  CloneCursor p(tokens, cursor);
  if (!p.atKeyword("CLONE")) return std::nullopt;

  const SourceRange cloneRange = p.take().range;
  if (!context.options.mySqlAtLeast(8, 0, 17)) {
    return p.fail(DiagnosticCode::UnsupportedVersion, cloneRange,
                  "CLONE requires MySQL 8.0.17 or later");
  }

  std::optional<MySqlCloneParseResult> err;
  if (p.eatKeyword("LOCAL")) {
    if (!p.parseDataDirectory(err)) return err;
  } else if (p.eatKeyword("INSTANCE")) {
    if (!p.eatKeyword("FROM")) {
      return p.failHere("expected FROM after CLONE INSTANCE");
    }
    if (p.current().kind != TokenKind::String) {
      return p.failHere("CLONE INSTANCE FROM requires a quoted user name");
    }
    p.take();

    // The MySQL lexer tokenizes 'user'@'host' as [String, Variable("@`host`")]
    // outside account-prefix mode, or [String, Symbol("@"), String|Word|Identifier].
    if (p.current().kind == TokenKind::Variable &&
        isCanonicalMySqlUserVariable(p.current().value)) {
      p.take();
    } else if (p.eatSymbol("@")) {
      const auto kind = p.current().kind;
      if (kind != TokenKind::String && kind != TokenKind::Word &&
          kind != TokenKind::Identifier) {
        return p.failHere("CLONE INSTANCE FROM requires a host name after '@'");
      }
      p.take();
    } else {
      return p.failHere("expected '@' and host name in CLONE INSTANCE FROM");
    }

    if (p.eatSymbol(":")) {
      std::uint32_t port = 0;
      if (p.current().kind != TokenKind::Number || !CloneCursor::parsePort(p.current().value, port)) {
        return p.failHere("CLONE INSTANCE port must be an integer between 1 and 65535",
                          DiagnosticCode::InvalidQueryShape);
      }
      p.take();
    }

    if (!p.eatKeyword("IDENTIFIED")) {
      return p.failHere("expected IDENTIFIED BY in CLONE INSTANCE");
    }
    if (!p.eatKeyword("BY")) {
      return p.failHere("expected BY after IDENTIFIED in CLONE INSTANCE");
    }
    if (p.current().kind != TokenKind::String) {
      return p.failHere("CLONE INSTANCE IDENTIFIED BY requires a quoted password literal");
    }
    // Consume without retaining or echoing the credential value.
    p.take();

    if (p.atKeyword("DATA")) {
      if (!p.parseDataDirectory(err)) return err;
    }
    if (p.eatKeyword("REQUIRE")) {
      p.eatKeyword("NO");
      if (!p.eatKeyword("SSL")) {
        return p.failHere("expected SSL after REQUIRE [NO] in CLONE INSTANCE");
      }
    }
  } else {
    return p.failHere("expected LOCAL or INSTANCE after CLONE");
  }

  ModelStatement statement;
  // TODO(stmt-kind): introduce a dedicated StatementKind::MySqlClone when AST
  // printing/conversion for CLONE is needed. MySqlReplication with a null payload
  // is safely handled as a no-op by model lowering and JSON dump.
  statement.kind = StatementKind::MySqlReplication;
  statement.origin = {cloneRange.begin, p.previous().range.end};
  MySqlCloneParseResult result;
  result.statement = std::move(statement);
  result.next = p.pos();
  return result;
}

struct MySqlCorpusExtensions {
  static bool constraintColumns(Parser &p, BasicConstraint<std::string, std::vector<std::string>> &constraint) {
    if (p.context_.dialect != Dialect::MySQL || p.context_.options.extension != SqlExtension::None ||
        (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique))
      return false;
    std::size_t off = 0;
    if (!p.at("(", off) && !p.at("USING", off) &&
        (p.tokens_.size() > p.cursor_ + off &&
         (p.tokens_[p.cursor_ + off].kind == TokenKind::Word ||
          p.tokens_[p.cursor_ + off].kind == TokenKind::Identifier ||
          p.tokens_[p.cursor_ + off].kind == TokenKind::String)))
      ++off;
    if (p.at("USING", off) && (p.at("BTREE", off + 1) || p.at("HASH", off + 1))) off += 2;
    if (!p.at("(", off) || !p.at("(", off + 1)) return false;
    Parser::CstSpanGuard cstGuard(p, cst::SyntaxKind::IndexDef, p.current().range.begin);
    // Consume optional index name and USING clause, then parse functional/multi-valued key parts.
    if (!p.at("(") && !p.at("USING")) p.take();
    if (p.at("USING") && (p.at("BTREE", 1) || p.at("HASH", 1))) { p.take(); p.take(); }
    p.expect("(");
    ModelDdl owner;
    owner.object = ObjectKind::Table;
    bool seenMultiValued = false;
    do {
      auto key = p.defaultMysqlIndexKey(owner, false, false, seenMultiValued);
      if (key.mysqlArray) seenMultiValued = true;
      const auto &expr = p.astExpr(key.expression);
      if (expr.kind == ExprKind::Name && !expr.name.empty()) {
        const std::size_t i = expr.name.size() - 1;
        constraint.columns.push_back(expr.name[i]);
        constraint.columnOrigins.push_back(expr.nameRange(i));
      } else {
        constraint.columns.push_back(std::string(p.context_.source.slice(expr.origin)));
        constraint.columnOrigins.push_back(expr.origin);
      }
    } while (p.eat(","));
    p.expect(")");
    return true;
  }
};

bool MySQLParser::customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  return MySqlCorpusExtensions::constraintColumns(*this, constraint);
}

} // namespace quesail::sql::compiler
