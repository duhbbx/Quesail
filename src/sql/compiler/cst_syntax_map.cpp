#include "quesail/sql/cst/syntax_map.hpp"
#include <algorithm>

namespace quesail::sql::cst {
namespace {

using compiler::Compilation;
using compiler::ExprId;
using compiler::QueryId;
using compiler::SourceRange;
using compiler::SqlType;
using compiler::TypeFamily;
using compiler::ValueType;

struct FlatCstNode {
  SyntaxKind kind = SyntaxKind::Statement;
  SourceRange textRange{};
  bool isToken = false;
  std::size_t depth = 0;
};

bool covers(SourceRange outer, SourceRange inner) noexcept {
  return outer.begin <= inner.begin && inner.end <= outer.end;
}

std::uint64_t packKey(std::uint32_t hi, std::uint32_t lo) noexcept {
  return (static_cast<std::uint64_t>(hi) << 32) | static_cast<std::uint64_t>(lo);
}

std::shared_ptr<const RedNode> resolveRecursive(const std::shared_ptr<const RedNode> &cur,
                                                const SyntaxPtr &ptr,
                                                std::shared_ptr<const RedNode> fallback) {
  if (!cur) return fallback;
  if (!covers(cur->fullRange(), ptr.range)) return fallback;

  const SourceRange tr = cur->textRange();
  if (cur->kind() == ptr.kind && tr.begin == ptr.range.begin && tr.end == ptr.range.end) {
    return cur;
  }
  if (tr.begin < tr.end && covers(tr, ptr.range) && cur->kind() == ptr.kind) {
    fallback = cur;
  }
  for (const auto &child : cur->children()) {
    if (!child) continue;
    if (covers(child->fullRange(), ptr.range)) {
      auto exact = resolveRecursive(child, ptr, fallback);
      if (exact && exact->kind() == ptr.kind && exact->textRange().begin == ptr.range.begin &&
          exact->textRange().end == ptr.range.end) {
        return exact;
      }
      if (exact) fallback = std::move(exact);
    }
  }
  return fallback;
}

void flattenCst(const std::shared_ptr<const RedNode> &node,
                std::size_t depth,
                std::vector<FlatCstNode> &out) {
  if (!node || node->kind() == SyntaxKind::EndOfFile) return;
  const SourceRange tr = node->textRange();
  if (tr.end > tr.begin) {
    out.push_back({node->kind(), tr, node->isToken(), depth});
  }
  for (const auto &child : node->children()) {
    flattenCst(child, depth + 1, out);
  }
}

SyntaxPtr matchTightestCst(const std::vector<FlatCstNode> &nodes,
                           SourceRange range,
                           std::optional<SyntaxKind> preferredKind = std::nullopt) {
  if (range.end <= range.begin || nodes.empty()) return {};

  const FlatCstNode *bestExact = nullptr;
  const FlatCstNode *bestCovering = nullptr;
  for (const auto &n : nodes) {
    if (n.kind == SyntaxKind::Script) continue;
    if (n.textRange.begin > range.begin) break; // sorted by textRange.begin asc
    if (n.textRange.end < range.end) continue;

    if (n.textRange.begin == range.begin && n.textRange.end == range.end) {
      if (!bestExact ||
          (preferredKind && n.kind == *preferredKind && bestExact->kind != *preferredKind) ||
          (!n.isToken && bestExact->isToken) ||
          (n.depth > bestExact->depth && n.isToken == bestExact->isToken)) {
        bestExact = &n;
      }
    } else {
      const std::size_t span = n.textRange.end - n.textRange.begin;
      const std::size_t curSpan =
          bestCovering ? (bestCovering->textRange.end - bestCovering->textRange.begin)
                       : std::size_t(-1);
      if (!bestCovering || span < curSpan || (span == curSpan && n.depth > bestCovering->depth)) {
        bestCovering = &n;
      }
    }
  }
  const FlatCstNode *chosen = bestExact ? bestExact : bestCovering;
  if (!chosen) return {};
  return {chosen->kind, chosen->textRange};
}

std::string joinQualifiedName(const std::vector<std::string> &parts) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out.push_back('.');
    out += parts[i];
  }
  return out;
}

std::optional<SqlType> resolveSqlType(const Compilation &comp,
                                      ValueType vt,
                                      compiler::TypeId typeId) {
  if (typeId != 0) {
    const auto &st = comp.model.types.get(typeId);
    if (st.family != TypeFamily::Unknown) return st;
  }
  SqlType st;
  switch (vt) {
  case ValueType::Null: st.family = TypeFamily::Null; return st;
  case ValueType::Boolean: st.family = TypeFamily::Boolean; return st;
  case ValueType::Integer: st.family = TypeFamily::Integer; return st;
  case ValueType::Decimal: st.family = TypeFamily::Decimal; return st;
  case ValueType::String: st.family = TypeFamily::String; return st;
  case ValueType::Binary: st.family = TypeFamily::Binary; return st;
  case ValueType::Unknown:
  default:
    return std::nullopt;
  }
}

} // namespace

std::shared_ptr<const RedNode> SyntaxPtr::resolve(const RedNode &root) const {
  if (!valid()) return nullptr;
  auto rootPtr = root.shared_from_this();
  return resolveRecursive(rootPtr, *this, nullptr);
}

SyntaxMap SyntaxMap::build(const std::shared_ptr<const RedNode> &cstRoot,
                           const Compilation &compilation) {
  SyntaxMap map;
  std::vector<FlatCstNode> flat;
  if (cstRoot) {
    flattenCst(cstRoot, 0, flat);
    std::sort(flat.begin(), flat.end(), [](const FlatCstNode &a, const FlatCstNode &b) {
      if (a.textRange.begin != b.textRange.begin) return a.textRange.begin < b.textRange.begin;
      if (a.textRange.end != b.textRange.end) return a.textRange.end > b.textRange.end;
      return a.depth < b.depth;
    });
  }

  for (const auto &q : compilation.model.queries) {
    if (q.origin.end > q.origin.begin) {
      SemanticAnchor anchor;
      anchor.kind = SemanticAnchor::Kind::Statement;
      anchor.queryId = q.id;
      anchor.range = q.origin;
      anchor.syntax = matchTightestCst(flat, q.origin, SyntaxKind::Statement);
      const std::size_t idx = map.anchors_.size();
      map.anchors_.push_back(std::move(anchor));
      map.stmtAnchor_[q.id] = idx;
    }

    for (std::size_t ci = 0; ci < q.ctes.size(); ++ci) {
      const auto &cte = q.ctes[ci];
      SourceRange r{};
      if (cte.query >= 1 && cte.query <= compilation.model.queries.size()) {
        r = compilation.model.queries[cte.query - 1].origin;
      }
      if (r.end > r.begin) {
        SemanticAnchor anchor;
        anchor.kind = SemanticAnchor::Kind::Cte;
        anchor.queryId = q.id;
        anchor.index = ci;
        anchor.range = r;
        anchor.syntax = matchTightestCst(flat, r, SyntaxKind::CteDefinition);
        anchor.symbolName = cte.name;
        map.anchors_.push_back(std::move(anchor));
      }
    }

    for (std::size_t ti = 0; ti < q.tables.size(); ++ti) {
      const auto &tbl = q.tables[ti];
      SourceRange r = tbl.sourceNameOrigin;
      if (r.end <= r.begin) r = tbl.aliasOrigin;
      if (r.end > r.begin) {
        SemanticAnchor anchor;
        anchor.kind = SemanticAnchor::Kind::TableRef;
        anchor.queryId = q.id;
        anchor.index = ti;
        anchor.range = r;
        anchor.syntax = matchTightestCst(flat, r, SyntaxKind::QualifiedName);
        anchor.symbolName = !tbl.alias.empty() ? tbl.alias : joinQualifiedName(tbl.name);
        const std::size_t idx = map.anchors_.size();
        map.anchors_.push_back(std::move(anchor));
        map.tableAnchor_[packKey(q.id, static_cast<std::uint32_t>(ti))] = idx;
      }
    }

    for (ExprId eid = 0; eid < q.expressions.size(); ++eid) {
      const auto &expr = q.expressions[eid];
      if (expr.origin.end <= expr.origin.begin) continue;
      SemanticAnchor anchor;
      anchor.kind = SemanticAnchor::Kind::Expression;
      anchor.queryId = q.id;
      anchor.index = eid;
      anchor.range = expr.origin;
      std::optional<SyntaxKind> pref;
      if (expr.kind == compiler::ExprKind::Call) pref = SyntaxKind::FunctionCall;
      else if (expr.kind == compiler::ExprKind::Binary) pref = SyntaxKind::BinaryExpression;
      else if (expr.kind == compiler::ExprKind::Unary) pref = SyntaxKind::UnaryExpression;
      else if (expr.kind == compiler::ExprKind::Case) pref = SyntaxKind::CaseExpression;
      else if (expr.kind == compiler::ExprKind::Name && expr.name.size() > 1)
        pref = SyntaxKind::QualifiedName;
      anchor.syntax = matchTightestCst(flat, expr.origin, pref);
      anchor.inferredType = resolveSqlType(compilation, expr.type, expr.sqlType);
      if (!expr.name.empty()) anchor.symbolName = joinQualifiedName(expr.name);
      else anchor.symbolName = expr.value;
      const std::size_t idx = map.anchors_.size();
      map.anchors_.push_back(std::move(anchor));
      map.exprAnchor_[packKey(q.id, eid)] = idx;
    }
  }

  for (std::size_t di = 0; di < compilation.diagnostics.size(); ++di) {
    const auto &d = compilation.diagnostics[di];
    if (d.range.end <= d.range.begin) continue;
    SemanticAnchor anchor;
    anchor.kind = SemanticAnchor::Kind::Diagnostic;
    anchor.index = di;
    anchor.range = d.range;
    anchor.syntax = matchTightestCst(flat, d.range);
    anchor.symbolName = d.message;
    const std::size_t idx = map.anchors_.size();
    map.anchors_.push_back(std::move(anchor));
    map.diagAnchor_[di] = idx;
  }

  return map;
}

std::optional<SyntaxPtr> SyntaxMap::syntaxForStatement(QueryId queryId) const {
  const auto it = stmtAnchor_.find(queryId);
  if (it == stmtAnchor_.end() || !anchors_[it->second].syntax.valid()) return std::nullopt;
  return anchors_[it->second].syntax;
}

std::optional<SyntaxPtr> SyntaxMap::syntaxForExpression(QueryId queryId, ExprId exprId) const {
  const auto it = exprAnchor_.find(packKey(queryId, exprId));
  if (it == exprAnchor_.end() || !anchors_[it->second].syntax.valid()) return std::nullopt;
  return anchors_[it->second].syntax;
}

std::optional<SyntaxPtr> SyntaxMap::syntaxForTable(QueryId queryId, std::size_t tableIndex) const {
  const auto it = tableAnchor_.find(packKey(queryId, static_cast<std::uint32_t>(tableIndex)));
  if (it == tableAnchor_.end() || !anchors_[it->second].syntax.valid()) return std::nullopt;
  return anchors_[it->second].syntax;
}

std::optional<SyntaxPtr> SyntaxMap::syntaxForDiagnostic(std::size_t diagIndex) const {
  const auto it = diagAnchor_.find(diagIndex);
  if (it == diagAnchor_.end() || !anchors_[it->second].syntax.valid()) return std::nullopt;
  return anchors_[it->second].syntax;
}

std::shared_ptr<const RedNode> SyntaxMap::resolveStatement(const RedNode &root,
                                                           QueryId queryId) const {
  const auto ptr = syntaxForStatement(queryId);
  return ptr ? ptr->resolve(root) : nullptr;
}

std::shared_ptr<const RedNode> SyntaxMap::resolveExpression(const RedNode &root,
                                                            QueryId queryId,
                                                            ExprId exprId) const {
  const auto ptr = syntaxForExpression(queryId, exprId);
  return ptr ? ptr->resolve(root) : nullptr;
}

std::vector<SemanticAnchor> SyntaxMap::semanticsForNode(const RedNode &node) const {
  std::vector<SemanticAnchor> out;
  const SourceRange tr = node.textRange();
  if (tr.end <= tr.begin) return out;
  for (const auto &a : anchors_) {
    if (a.syntax.valid() && a.syntax.range.begin == tr.begin && a.syntax.range.end == tr.end) {
      out.push_back(a);
    } else if (covers(tr, a.range) && covers(a.range, tr)) {
      out.push_back(a);
    }
  }
  return out;
}

std::optional<SemanticAnchor> SyntaxMap::deepestSemanticAt(std::size_t byteOffset) const {
  const SemanticAnchor *best = nullptr;
  std::size_t bestLen = std::size_t(-1);
  for (const auto &a : anchors_) {
    if (a.range.end <= a.range.begin) continue;
    if (a.range.begin <= byteOffset && byteOffset <= a.range.end) {
      const std::size_t len = a.range.end - a.range.begin;
      if (!best || len < bestLen ||
          (len == bestLen && a.kind == SemanticAnchor::Kind::Expression &&
           best->kind != SemanticAnchor::Kind::Expression)) {
        best = &a;
        bestLen = len;
      }
    }
  }
  if (!best) return std::nullopt;
  return *best;
}

} // namespace quesail::sql::cst
