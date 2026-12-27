// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/compiler/recovery_set.hpp"
#include <algorithm>
#include <cctype>
#include <cstddef>

namespace quesail::sql::cst {

CstCheckpoint CstEventStream::checkpoint(std::size_t tokenCursor) const noexcept {
  return CstCheckpoint{events_.size(), tokenCursor};
}

std::size_t CstEventStream::startNode(SyntaxKind kind) {
  const std::size_t handle = events_.size();
  CstEvent ev;
  ev.kind = CstEventKind::StartNode;
  ev.syntaxKind = kind;
  events_.push_back(std::move(ev));
  return handle;
}

void CstEventStream::startNodeAt(CstCheckpoint cp, SyntaxKind kind) {
  const std::size_t handle = startNode(kind);
  if (cp.eventIndex >= handle) return;
  auto &target = events_[cp.eventIndex];
  if (target.kind != CstEventKind::StartNode && target.kind != CstEventKind::Token) {
    // Allow wrapping StartNode or bare Token events via forwardParent chains.
    return;
  }
  std::size_t walk = cp.eventIndex;
  while (events_[walk].forwardParent != 0) {
    const std::size_t next = walk + events_[walk].forwardParent;
    if (next >= handle || events_[next].kind != CstEventKind::StartNode) break;
    walk = next;
  }
  events_[walk].forwardParent = handle - walk;
}

void CstEventStream::token(std::size_t tokenIndex) {
  CstEvent ev;
  ev.kind = CstEventKind::Token;
  ev.tokenIndex = tokenIndex;
  events_.push_back(std::move(ev));
}

void CstEventStream::missingToken(std::string expectedLabel, compiler::SourceRange at) {
  CstEvent ev;
  ev.kind = CstEventKind::MissingToken;
  ev.syntaxKind = SyntaxKind::Missing;
  ev.text = std::move(expectedLabel);
  ev.range = compiler::SourceRange{at.begin, at.begin};
  events_.push_back(std::move(ev));
}

void CstEventStream::error(std::string message, compiler::SourceRange range) {
  CstEvent ev;
  ev.kind = CstEventKind::Error;
  ev.syntaxKind = SyntaxKind::ErrorNode;
  ev.text = std::move(message);
  ev.range = range;
  events_.push_back(std::move(ev));
}

void CstEventStream::attachDiagnostic(compiler::Diagnostic diag) {
  CstEvent ev;
  ev.kind = CstEventKind::AttachDiagnostic;
  ev.diagnostic = std::move(diag);
  events_.push_back(std::move(ev));
}

void CstEventStream::finishNode() {
  CstEvent ev;
  ev.kind = CstEventKind::FinishNode;
  events_.push_back(std::move(ev));
}

void CstEventStream::finishNodeWithMeta(bool cleanBoundary, bool endsWithSemicolon) {
  CstEvent ev;
  ev.kind = CstEventKind::FinishNode;
  ev.explicitMeta = true;
  ev.cleanBoundary = cleanBoundary;
  ev.endsWithSemicolon = endsWithSemicolon;
  events_.push_back(std::move(ev));
}

void CstEventStream::abandon(CstCheckpoint cp) {
  if (cp.eventIndex >= events_.size()) return;
  for (std::size_t i = cp.eventIndex; i < events_.size(); ++i) {
    events_[i].kind = CstEventKind::Tombstone;
    events_[i].forwardParent = 0;
  }
}

namespace {

struct BuildFrame {
  SyntaxKind kind = SyntaxKind::Script;
  std::size_t beginByte = 0;
  std::vector<GreenNode::Child> children;
  std::vector<compiler::Diagnostic> diagnostics;
  bool hasErrors = false;
  bool explicitMeta = false;
  bool cleanBoundary = true;
  bool endsWithSemicolon = false;
};

std::shared_ptr<const GreenNode> finalizeFrame(BuildFrame frame, GreenNodeCache *cache) {
  bool endsWithSemi = frame.explicitMeta ? frame.endsWithSemicolon : false;
  const bool cleanBoundary = frame.explicitMeta ? frame.cleanBoundary : !frame.hasErrors;
  if (!frame.explicitMeta) {
    for (auto it = frame.children.rbegin(); it != frame.children.rend(); ++it) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(*it)) {
        const auto &tk = std::get<std::shared_ptr<const GreenToken>>(*it);
        if (tk && tk->kind != SyntaxKind::EndOfFile) {
          endsWithSemi = (tk->kind == SyntaxKind::Semicolon);
          break;
        }
      } else if (const auto &nd = std::get<std::shared_ptr<const GreenNode>>(*it)) {
        endsWithSemi = nd->endsWithSemicolon;
        break;
      }
    }
  }
  if (cache && (frame.explicitMeta || (!frame.hasErrors && frame.diagnostics.empty()))) {
    return cache->internNode(frame.kind, std::move(frame.children), std::move(frame.diagnostics),
                             frame.hasErrors, endsWithSemi, cleanBoundary);
  }
  return GreenNode::make(frame.kind, std::move(frame.children), std::move(frame.diagnostics),
                         frame.hasErrors, endsWithSemi, cleanBoundary);
}

} // namespace

CstParseResult buildGreenTreeFromEvents(
    std::string_view /*source*/,
    const std::vector<std::shared_ptr<const GreenToken>> &tokens,
    const CstEventStream &stream,
    GreenNodeCache *cache) {
  const auto &events = stream.events();
  std::vector<std::uint8_t> consumed(events.size(), 0);
  std::vector<BuildFrame> stack;
  stack.reserve(32);
  std::vector<compiler::Diagnostic> topDiagnostics;
  std::size_t byteCursor = 0;

  auto attachChild = [&](GreenNode::Child child, bool isError,
                         std::vector<compiler::Diagnostic> childDiags) {
    if (stack.empty()) {
      BuildFrame root;
      root.kind = SyntaxKind::Script;
      root.beginByte = byteCursor;
      stack.push_back(std::move(root));
    }
    auto &top = stack.back();
    if (isError) top.hasErrors = true;
    for (auto &d : childDiags) top.diagnostics.push_back(std::move(d));
    top.children.push_back(std::move(child));
  };

  auto openParentsFor = [&](std::size_t index, bool includeSelf) {
    std::vector<SyntaxKind> chain;
    std::size_t cur = index;
    if (includeSelf) chain.push_back(events[cur].syntaxKind);
    while (events[cur].forwardParent != 0) {
      const std::size_t next = cur + events[cur].forwardParent;
      if (next >= events.size() || consumed[next] ||
          events[next].kind != CstEventKind::StartNode) {
        break;
      }
      consumed[next] = 1;
      chain.push_back(events[next].syntaxKind);
      cur = next;
    }
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      BuildFrame f;
      f.kind = *it;
      f.beginByte = byteCursor;
      f.hasErrors = (*it == SyntaxKind::ErrorNode);
      stack.push_back(std::move(f));
    }
  };

  auto currentStmtBase = [&]() -> std::size_t {
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
      if (it->kind == SyntaxKind::Statement) return it->beginByte;
    }
    return 0;
  };
  auto toStmtRel = [&](compiler::Diagnostic d) {
    const std::size_t base = currentStmtBase();
    d.range.begin = d.range.begin >= base ? (d.range.begin - base) : 0;
    d.range.end = d.range.end >= base ? (d.range.end - base) : 0;
    return d;
  };

  for (std::size_t i = 0; i < events.size(); ++i) {
    if (consumed[i]) continue;
    const auto &ev = events[i];
    switch (ev.kind) {
    case CstEventKind::Tombstone:
      break;
    case CstEventKind::StartNode:
      openParentsFor(i, true);
      break;
    case CstEventKind::Token:
      if (ev.forwardParent != 0) {
        openParentsFor(i, false);
      }
      if (ev.tokenIndex < tokens.size() && tokens[ev.tokenIndex]) {
        const auto &tok = tokens[ev.tokenIndex];
        const bool err = tok->hasError;
        byteCursor += tok->widthBytes();
        attachChild(tok, err, {});
      }
      break;
    case CstEventKind::MissingToken: {
      compiler::Diagnostic d;
      d.code = compiler::DiagnosticCode::ExpectedToken;
      d.severity = compiler::DiagnosticSeverity::Error;
      d.range = compiler::SourceRange{byteCursor, byteCursor};
      d.expected = ev.text;
      d.message = ev.text.empty() ? "missing expected token" : ("expected " + ev.text);
      topDiagnostics.push_back(d);
      compiler::Diagnostic rel = toStmtRel(d);
      auto missingTok = GreenToken::make(SyntaxKind::MissingToken, compiler::TokenKind::End,
                                         "", ev.text, {}, {}, /*hasError=*/true);
      auto missingNode = GreenNode::make(SyntaxKind::Missing, {std::move(missingTok)}, {rel},
                                         true, false, false);
      attachChild(std::move(missingNode), true, {rel});
      break;
    }
    case CstEventKind::Error: {
      compiler::Diagnostic d;
      d.code = compiler::DiagnosticCode::ExpectedToken;
      d.severity = compiler::DiagnosticSeverity::Error;
      d.range = ev.range.end >= ev.range.begin ? ev.range : compiler::SourceRange{byteCursor, byteCursor};
      d.message = ev.text.empty() ? "syntax error" : ev.text;
      topDiagnostics.push_back(d);
      if (!stack.empty()) {
        stack.back().hasErrors = true;
        stack.back().diagnostics.push_back(toStmtRel(std::move(d)));
      }
      break;
    }
    case CstEventKind::AttachDiagnostic:
      if (!stack.empty()) {
        if (ev.diagnostic.severity == compiler::DiagnosticSeverity::Error) {
          stack.back().hasErrors = true;
        }
        stack.back().diagnostics.push_back(toStmtRel(ev.diagnostic));
      }
      if (stack.size() <= 1) {
        topDiagnostics.push_back(ev.diagnostic);
      }
      break;
    case CstEventKind::FinishNode:
      if (!stack.empty() && ev.explicitMeta) {
        stack.back().explicitMeta = true;
        stack.back().cleanBoundary = ev.cleanBoundary;
        stack.back().endsWithSemicolon = ev.endsWithSemicolon;
      }
      if (stack.size() > 1) {
        BuildFrame done = std::move(stack.back());
        stack.pop_back();
        const bool hadErr = done.hasErrors;
        auto node = finalizeFrame(std::move(done), cache);
        std::vector<compiler::Diagnostic> diagsCopy;
        if (stack.size() > 1 && !node->diagnostics.empty()) {
          diagsCopy = node->diagnostics;
        }
        attachChild(std::move(node), hadErr, std::move(diagsCopy));
      } else if (stack.size() == 1 && i + 1 == events.size()) {
        // Leave single root frame to finalize below.
      }
      break;
    }
  }

  while (stack.size() > 1) {
    BuildFrame done = std::move(stack.back());
    stack.pop_back();
    const bool hadErr = done.hasErrors;
    auto node = finalizeFrame(std::move(done), cache);
    std::vector<compiler::Diagnostic> diagsCopy;
    if (stack.size() > 1 && !node->diagnostics.empty()) {
      diagsCopy = node->diagnostics;
    }
    attachChild(std::move(node), hadErr, std::move(diagsCopy));
  }

  CstParseResult res;
  if (stack.empty()) {
    res.green = GreenNode::make(SyntaxKind::Script, {}, {}, false, false, true);
  } else {
    res.green = finalizeFrame(std::move(stack.back()), cache);
  }
  res.diagnostics = std::move(topDiagnostics);
  return res;
}

namespace {

void flattenGreenTokens(const std::shared_ptr<const GreenNode> &node,
                        std::vector<std::shared_ptr<const GreenToken>> &out) {
  if (!node) return;
  for (const auto &ch : node->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
      if (tk && tk->kind != SyntaxKind::MissingToken) out.push_back(tk);
    } else {
      flattenGreenTokens(std::get<std::shared_ptr<const GreenNode>>(ch), out);
    }
  }
}

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

bool isClauseStarter(const GreenToken &tok, SyntaxKind &outKind, bool &needsBy) {
  needsBy = false;
  if (tok.tokenKind != compiler::TokenKind::Word) return false;
  const std::string u = upperAscii(tok.value.empty() ? std::string_view(tok.text) : std::string_view(tok.value));
  if (u == "WITH") { outKind = SyntaxKind::WithClause; return true; }
  if (u == "SELECT") { outKind = SyntaxKind::SelectClause; return true; }
  if (u == "FROM") { outKind = SyntaxKind::FromClause; return true; }
  if (u == "WHERE") { outKind = SyntaxKind::WhereClause; return true; }
  if (u == "GROUP") { outKind = SyntaxKind::GroupByClause; needsBy = true; return true; }
  if (u == "HAVING") { outKind = SyntaxKind::HavingClause; return true; }
  if (u == "ORDER") { outKind = SyntaxKind::OrderByClause; needsBy = true; return true; }
  if (u == "LIMIT" || u == "OFFSET" || u == "FETCH") { outKind = SyntaxKind::LimitClause; return true; }
  if (u == "WINDOW") { outKind = SyntaxKind::WindowClause; return true; }
  if (u == "RETURNING") { outKind = SyntaxKind::ReturningClause; return true; }
  return false;
}

bool isDanglingExprTail(const GreenToken &tok) {
  const std::string u = upperAscii(tok.value.empty() ? std::string_view(tok.text) : std::string_view(tok.value));
  if (tok.tokenKind == compiler::TokenKind::Symbol) {
    return u == "," || u == "=" || u == "!=" || u == "<>" || u == "<" || u == ">" ||
           u == "<=" || u == ">=" || u == "+" || u == "-" || u == "/";
  }
  if (tok.tokenKind == compiler::TokenKind::Word) {
    return u == "AND" || u == "OR" || u == "NOT";
  }
  return false;
}

} // namespace

CstParseResult parseSqlCstResilient(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::LanguageOptions &options,
    GreenNodeCache *cache) {
  const auto base = parseSqlCst(dialect, source, options, cache);
  std::vector<std::shared_ptr<const GreenToken>> tokens;
  flattenGreenTokens(base.green, tokens);

  CstEventStream stream;
  stream.reserve(tokens.size() * 2 + 8);
  stream.startNode(SyntaxKind::Script);

  const auto boundary = compiler::RecoverySet::queryClauseBoundary()
                            .with(compiler::RecoveryAnchor::Select);

  std::size_t i = 0;
  std::size_t bytePos = 0;
  while (i < tokens.size()) {
    if (tokens[i]->kind == SyntaxKind::EndOfFile) {
      stream.token(i++);
      continue;
    }

    stream.startNode(SyntaxKind::Statement);
    while (i < tokens.size() && tokens[i]->kind != SyntaxKind::EndOfFile) {
      if (tokens[i]->kind == SyntaxKind::Semicolon) {
        bytePos += tokens[i]->widthBytes();
        stream.token(i++);
        break;
      }

      SyntaxKind clauseKind = SyntaxKind::SelectClause;
      bool needsBy = false;
      if (!isClauseStarter(*tokens[i], clauseKind, needsBy)) {
        bytePos += tokens[i]->widthBytes();
        stream.token(i++);
        continue;
      }

      stream.startNode(clauseKind);
      // Consume clause starter keyword.
      bytePos += tokens[i]->widthBytes();
      stream.token(i++);
      // Consume optional BY keyword for GROUP BY / ORDER BY.
      if (needsBy && i < tokens.size() &&
          tokens[i]->tokenKind == compiler::TokenKind::Word &&
          upperAscii(tokens[i]->value.empty() ? std::string_view(tokens[i]->text)
                                              : std::string_view(tokens[i]->value)) == "BY") {
        bytePos += tokens[i]->widthBytes();
        stream.token(i++);
      }

      int parenDepth = 0;
      std::size_t bodyTokens = 0;
      const GreenToken *lastSig = nullptr;
      while (i < tokens.size() && tokens[i]->kind != SyntaxKind::EndOfFile) {
        const auto &tok = *tokens[i];
        if (tok.kind == SyntaxKind::Semicolon && parenDepth == 0) break;
        const std::string tokUpper =
            upperAscii(tok.value.empty() ? std::string_view(tok.text) : std::string_view(tok.value));
        if (parenDepth == 0 && tok.tokenKind == compiler::TokenKind::Word &&
            boundary.matches(tokUpper) &&
            !(clauseKind == SyntaxKind::LimitClause &&
              (tokUpper == "OFFSET" || tokUpper == "FETCH"))) {
          break;
        }
        if (tok.tokenKind == compiler::TokenKind::Symbol) {
          if (tok.text == "(") ++parenDepth;
          else if (tok.text == ")" && parenDepth > 0) --parenDepth;
        }
        bytePos += tok.widthBytes();
        stream.token(i++);
        ++bodyTokens;
        lastSig = &tok;
      }

      if (bodyTokens == 0 || (lastSig && isDanglingExprTail(*lastSig))) {
        stream.missingToken("expression", {bytePos, bytePos});
      }
      stream.finishNode();
    }
    stream.finishNode();
  }

  stream.finishNode();
  return buildGreenTreeFromEvents(source, tokens, stream, cache);
}

} // namespace quesail::sql::cst
