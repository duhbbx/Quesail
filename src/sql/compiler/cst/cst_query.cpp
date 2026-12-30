// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/cst_query.hpp"

#include <cctype>

namespace quesail::sql::cst {
namespace {

std::string_view trimView(std::string_view s) noexcept {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  return s;
}

bool eqIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(a[i])) !=
        std::toupper(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

struct KindEntry {
  SyntaxKind kind;
  std::string_view name;
};

#define Q_KIND(Name, Priority, Label) KindEntry{SyntaxKind::Name, #Name},
inline constexpr KindEntry kSyntaxKindTable[] = {
    QUESAIL_SYNTAX_KINDS(Q_KIND)
};
#undef Q_KIND

class QueryParser {
public:
  explicit QueryParser(std::string_view src) : src_(src) {}

  bool parse(CstQuery &out, std::string *err) {
    skipWsAndComments();
    while (pos_ < src_.size()) {
      if (src_[pos_] == '(' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '#') {
        CstQueryPredicate pred;
        if (!parsePredicate(pred, err)) return false;
        out.predicates.push_back(std::move(pred));
      } else {
        CstQueryPattern pat;
        if (!parsePattern(pat, err)) return false;
        out.patterns.push_back(std::move(pat));
      }
      skipWsAndComments();
    }
    if (out.patterns.empty()) {
      if (err) *err = "CST query contains no patterns";
      return false;
    }
    return true;
  }

private:
  void skipWsAndComments() {
    while (pos_ < src_.size()) {
      const char c = src_[pos_];
      if (std::isspace(static_cast<unsigned char>(c))) { ++pos_; continue; }
      if (c == ';') {
        while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
        continue;
      }
      break;
    }
  }

  std::string_view readIdent() {
    const std::size_t start = pos_;
    while (pos_ < src_.size()) {
      const unsigned char c = static_cast<unsigned char>(src_[pos_]);
      if (std::isalnum(c) || c == '_' || c == '-' || c == '?' || c == '#') ++pos_;
      else break;
    }
    return src_.substr(start, pos_ - start);
  }

  bool readString(std::string &out, std::string *err) {
    if (pos_ >= src_.size() || src_[pos_] != '"') {
      if (err) *err = "expected quoted string literal in CST query";
      return false;
    }
    ++pos_;
    out.clear();
    while (pos_ < src_.size()) {
      const char c = src_[pos_++];
      if (c == '\\' && pos_ < src_.size()) { out.push_back(src_[pos_++]); continue; }
      if (c == '"') return true;
      out.push_back(c);
    }
    if (err) *err = "unterminated string literal in CST query";
    return false;
  }

  bool parseCaptureOpt(std::string &cap, std::string *err) {
    skipWsAndComments();
    if (pos_ < src_.size() && src_[pos_] == '@') {
      ++pos_;
      const std::string_view name = readIdent();
      if (name.empty()) {
        if (err) *err = "empty capture name after '@'";
        return false;
      }
      cap = std::string(name);
    }
    return true;
  }

  bool parsePredicate(CstQueryPredicate &pred, std::string *err) {
    ++pos_; // '('
    const std::string_view op = readIdent();
    if (op == "#eq?") pred.kind = CstPredicateKind::Equals;
    else if (op == "#match-ci?") pred.kind = CstPredicateKind::EqualsCaseInsensitive;
    else if (op == "#is-missing?") pred.kind = CstPredicateKind::IsMissing;
    else {
      if (err) *err = "unknown CST query predicate: " + std::string(op);
      return false;
    }
    skipWsAndComments();
    if (pos_ >= src_.size() || src_[pos_] != '@') {
      if (err) *err = "expected @capture in predicate";
      return false;
    }
    ++pos_;
    pred.captureName = std::string(readIdent());
    skipWsAndComments();
    if (pred.kind != CstPredicateKind::IsMissing) {
      if (!readString(pred.literal, err)) return false;
      skipWsAndComments();
    }
    if (pos_ >= src_.size() || src_[pos_] != ')') {
      if (err) *err = "expected ')' closing predicate";
      return false;
    }
    ++pos_;
    return true;
  }

  bool parsePattern(CstQueryPattern &pat, std::string *err) {
    skipWsAndComments();
    if (pos_ >= src_.size()) {
      if (err) *err = "unexpected end of CST query";
      return false;
    }
    if (src_[pos_] == '[') {
      ++pos_;
      pat.isAlternation = true;
      skipWsAndComments();
      while (pos_ < src_.size() && src_[pos_] != ']') {
        CstQueryPattern alt;
        if (!parsePattern(alt, err)) return false;
        pat.alternatives.push_back(std::move(alt));
        skipWsAndComments();
      }
      if (pos_ >= src_.size() || src_[pos_] != ']') {
        if (err) *err = "expected ']' closing alternation";
        return false;
      }
      ++pos_;
      return parseCaptureOpt(pat.captureName, err);
    }
    if (src_[pos_] != '(') {
      if (err) *err = "expected '(' or '[' starting CST query pattern";
      return false;
    }
    ++pos_;
    skipWsAndComments();
    const std::string_view head = readIdent();
    if (head == "_") {
      pat.isWildcard = true;
    } else {
      const auto kind = parseSyntaxKindName(head);
      if (!kind) {
        if (err) *err = "unknown SyntaxKind in CST query: " + std::string(head);
        return false;
      }
      pat.nodeKind = *kind;
    }
    skipWsAndComments();
    while (pos_ < src_.size() && src_[pos_] != ')') {
      CstQueryPattern child;
      if (!parsePattern(child, err)) return false;
      pat.children.push_back(std::move(child));
      skipWsAndComments();
    }
    if (pos_ >= src_.size() || src_[pos_] != ')') {
      if (err) *err = "expected ')' closing CST query pattern";
      return false;
    }
    ++pos_;
    return parseCaptureOpt(pat.captureName, err);
  }

  std::string_view src_;
  std::size_t pos_ = 0;
};

bool matchChildrenSequence(const std::vector<CstQueryPattern> &childPatterns,
                           std::size_t pIdx,
                           const std::vector<SyntaxRef> &nodeChildren,
                           std::size_t cIdx,
                           std::vector<CstQueryCapture> &caps);

bool matchPatternAt(const CstQueryPattern &pat,
                    SyntaxRef node,
                    std::vector<CstQueryCapture> &caps) {
  if (!node) return false;
  if (pat.isAlternation) {
    for (const auto &alt : pat.alternatives) {
      const std::size_t saved = caps.size();
      if (matchPatternAt(alt, node, caps)) {
        if (!pat.captureName.empty()) caps.push_back(CstQueryCapture{pat.captureName, node});
        return true;
      }
      caps.resize(saved);
    }
    return false;
  }
  if (!pat.isWildcard && node.kind() != pat.nodeKind) return false;
  const std::size_t saved = caps.size();
  if (!pat.children.empty()) {
    std::vector<SyntaxRef> kids;
    for (const auto ch : node.children()) kids.push_back(ch);
    if (!matchChildrenSequence(pat.children, 0, kids, 0, caps)) {
      caps.resize(saved);
      return false;
    }
  }
  if (!pat.captureName.empty()) caps.push_back(CstQueryCapture{pat.captureName, node});
  return true;
}

bool matchChildrenSequence(const std::vector<CstQueryPattern> &childPatterns,
                           std::size_t pIdx,
                           const std::vector<SyntaxRef> &nodeChildren,
                           std::size_t cIdx,
                           std::vector<CstQueryCapture> &caps) {
  if (pIdx >= childPatterns.size()) return true;
  for (std::size_t i = cIdx; i < nodeChildren.size(); ++i) {
    const std::size_t saved = caps.size();
    if (matchPatternAt(childPatterns[pIdx], nodeChildren[i], caps) &&
        matchChildrenSequence(childPatterns, pIdx + 1, nodeChildren, i + 1, caps)) {
      return true;
    }
    caps.resize(saved);
  }
  return false;
}

bool predicatesPass(const std::vector<CstQueryPredicate> &preds,
                    const std::vector<CstQueryCapture> &caps) {
  for (const auto &p : preds) {
    const SyntaxRef *capNode = nullptr;
    for (const auto &c : caps) {
      if (c.name == p.captureName) { capNode = &c.node; break; }
    }
    if (!capNode) return false;
    const std::string_view txt = trimView(capNode->text());
    if (p.kind == CstPredicateKind::Equals) {
      if (txt != p.literal) return false;
    } else if (p.kind == CstPredicateKind::EqualsCaseInsensitive) {
      if (!eqIgnoreCase(txt, p.literal)) return false;
    } else if (p.kind == CstPredicateKind::IsMissing) {
      if (capNode->kind() != SyntaxKind::Missing) return false;
    }
  }
  return true;
}

void walkAndMatch(const CstQuery &query,
                  SyntaxRef node,
                  std::size_t maxMatches,
                  std::vector<CstQueryMatch> &out) {
  if (!node || out.size() >= maxMatches) return;
  for (std::size_t pi = 0; pi < query.patterns.size() && out.size() < maxMatches; ++pi) {
    std::vector<CstQueryCapture> caps;
    if (matchPatternAt(query.patterns[pi], node, caps) && predicatesPass(query.predicates, caps)) {
      out.push_back(CstQueryMatch{pi, node.offset(), node.offset() + node.widthBytes(), std::move(caps)});
    }
  }
  for (const auto child : node.children()) {
    walkAndMatch(query, child, maxMatches, out);
  }
}

} // namespace

std::optional<SyntaxKind> parseSyntaxKindName(std::string_view name) noexcept {
  for (const auto &e : kSyntaxKindTable) {
    if (e.name == name) return e.kind;
  }
  return std::nullopt;
}

std::string_view querySyntaxKindName(SyntaxKind kind) noexcept {
  for (const auto &e : kSyntaxKindTable) {
    if (e.kind == kind) return e.name;
  }
  return "Unknown";
}

bool compileCstQuery(std::string_view source,
                     CstQuery &out,
                     std::string *errorOut) {
  out = CstQuery{};
  QueryParser parser(source);
  return parser.parse(out, errorOut);
}

std::vector<CstQueryMatch> runCstQuery(const CstQuery &query,
                                       SyntaxRef root,
                                       std::size_t maxMatches) {
  std::vector<CstQueryMatch> matches;
  if (!root || query.patterns.empty() || maxMatches == 0) return matches;
  walkAndMatch(query, root, maxMatches, matches);
  return matches;
}

} // namespace quesail::sql::cst
