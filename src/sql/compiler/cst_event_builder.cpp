// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/event_builder.hpp"
#include <algorithm>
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
  if (target.kind != CstEventKind::StartNode) {
    // Allow wrapping even if caller captured a checkpoint right before a node
    // was started; chain only onto StartNode entries.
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

void CstEventStream::finishNode() {
  CstEvent ev;
  ev.kind = CstEventKind::FinishNode;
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
};

std::shared_ptr<const GreenNode> finalizeFrame(BuildFrame frame, GreenNodeCache *cache) {
  bool endsWithSemi = false;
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
  if (cache && !frame.hasErrors && frame.diagnostics.empty()) {
    return cache->internNode(frame.kind, std::move(frame.children), {}, false, endsWithSemi, true);
  }
  return GreenNode::make(frame.kind, std::move(frame.children), std::move(frame.diagnostics),
                         frame.hasErrors, endsWithSemi, !frame.hasErrors);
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

  auto openParentsFor = [&](std::size_t index) {
    std::vector<SyntaxKind> chain;
    std::size_t cur = index;
    chain.push_back(events[cur].syntaxKind);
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
      stack.push_back(std::move(f));
    }
  };

  for (std::size_t i = 0; i < events.size(); ++i) {
    if (consumed[i]) continue;
    const auto &ev = events[i];
    switch (ev.kind) {
    case CstEventKind::Tombstone:
      break;
    case CstEventKind::StartNode:
      openParentsFor(i);
      break;
    case CstEventKind::Token:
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
      auto missingNode = GreenNode::make(SyntaxKind::Missing, {}, {d}, true, false, false);
      attachChild(std::move(missingNode), true, {});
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
        stack.back().diagnostics.push_back(std::move(d));
      }
      break;
    }
    case CstEventKind::FinishNode:
      if (stack.size() > 1) {
        BuildFrame done = std::move(stack.back());
        stack.pop_back();
        const bool hadErr = done.hasErrors;
        auto node = finalizeFrame(std::move(done), cache);
        attachChild(std::move(node), hadErr, {});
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
    attachChild(std::move(node), hadErr, {});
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

} // namespace quesail::sql::cst
