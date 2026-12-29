// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/egglog_lattice.hpp"
#include <algorithm>
#include <cctype>
#include <limits>
#include <sstream>

namespace quesail::sql::optimizer {
namespace {

constexpr std::size_t kMaxColOrd = 1024;
constexpr std::size_t kMaxDepth = 48;

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return out;
}
std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}
std::string normTableKey(const std::string &schema, const std::string &name) {
  return schema.empty() ? lowerAscii(name) : lowerAscii(schema + "." + name);
}
std::vector<std::string> splitDot(const std::string &key) {
  std::vector<std::string> parts;
  for (std::size_t pos = 0; pos <= key.size();) {
    const std::size_t dot = key.find('.', pos);
    const std::size_t end = (dot == std::string::npos) ? key.size() : dot;
    if (end > pos) parts.push_back(key.substr(pos, end - pos));
    if (dot == std::string::npos) break;
    pos = dot + 1;
  }
  return parts;
}
std::string flipOp(std::string_view op) {
  if (op == "<") return ">"; if (op == "<=") return ">=";
  if (op == ">") return "<"; if (op == ">=") return "<=";
  return (op == "!=") ? "<>" : std::string(op);
}
std::string negateOp(std::string_view op) {
  if (op == "=") return "<>"; if (op == "<>" || op == "!=") return "=";
  if (op == "<") return ">="; if (op == "<=") return ">";
  if (op == ">") return "<="; if (op == ">=") return "<";
  return {};
}
bool isCmpOp(std::string_view op) {
  return op == "=" || op == "<>" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
}
bool isCoalesceName(std::string_view name) {
  const std::string u = upperAscii(name);
  return u == "COALESCE" || u == "IFNULL" || u == "NVL";
}
bool setNonNull(std::vector<bool> &v, std::size_t ord) {
  if (ord >= kMaxColOrd) return false;
  if (v.size() <= ord) v.resize(ord + 1, false);
  return v[ord] ? false : (v[ord] = true);
}
bool isNonNull(const std::vector<bool> &v, std::size_t ord) { return ord < v.size() && v[ord]; }
RexId mkBool(RexArena &a, bool v) { RexNode n; n.kind = RexKind::Boolean; n.boolValue = v; n.nullable = false; n.typeFamily = compiler::TypeFamily::Boolean; return a.intern(std::move(n)); }
RexId mkNull(RexArena &a) { RexNode n; n.kind = RexKind::Null; return a.intern(std::move(n)); }
RexId mkInt(RexArena &a, std::int64_t v) { RexNode n; n.kind = RexKind::Int64; n.intValue = v; n.nullable = false; n.typeFamily = compiler::TypeFamily::Integer; return a.intern(std::move(n)); }
RexId mkStr(RexArena &a, const std::string &v) { RexNode n; n.kind = RexKind::String; n.text = v; n.nullable = false; n.typeFamily = compiler::TypeFamily::String; return a.intern(std::move(n)); }
RexId mkRef(RexArena &a, std::size_t ord) { RexNode n; n.kind = RexKind::InputRef; n.inputOrdinal = ord; return a.intern(std::move(n)); }
RexId mkCmp(RexArena &a, const std::string &op, RexId l, RexId r) { RexNode n; n.kind = RexKind::Binary; n.text = (op == "!=") ? "<>" : op; n.typeFamily = compiler::TypeFamily::Boolean; n.args = {l, r}; return a.intern(std::move(n)); }

bool isAggRex(const RexArena &a, RexId id, std::size_t depth = 0) {
  if (id == 0 || id >= a.nodes.size() || depth > kMaxDepth) return false;
  const RexNode &n = a.get(id);
  if (n.isAggregateCall) return true;
  if (n.kind == RexKind::Call) {
    const std::string u = upperAscii(n.text);
    if (u == "COUNT" || u == "SUM" || u == "AVG" || u == "MIN" || u == "MAX") return true;
  }
  for (RexId arg : n.args) if (isAggRex(a, arg, depth + 1)) return true;
  return false;
}

void collectRefs(const RexArena &a, RexId id, std::unordered_set<std::size_t> &out, std::size_t depth = 0) {
  if (id == 0 || id >= a.nodes.size() || depth > kMaxDepth) return;
  const RexNode &n = a.get(id);
  if (n.kind == RexKind::InputRef) { out.insert(n.inputOrdinal); return; }
  for (RexId arg : n.args) collectRefs(a, arg, out, depth + 1);
}

RexId rewriteCoalesce(RexArena &a, RexId id, const std::vector<bool> &nn, bool &replaced, std::size_t depth = 0) {
  if (id == 0 || id >= a.nodes.size() || depth > kMaxDepth) return id;
  const RexNode src = a.get(id);
  if (src.kind == RexKind::Call && isCoalesceName(src.text) && src.args.size() >= 2) {
    const RexId first = rewriteCoalesce(a, src.args[0], nn, replaced, depth + 1);
    if (first > 0 && first < a.nodes.size()) {
      const RexNode &fn = a.get(first);
      if (fn.kind == RexKind::InputRef && isNonNull(nn, fn.inputOrdinal)) {
        replaced = true;
        return first;
      }
    }
  }
  if (src.args.empty()) return id;
  std::vector<RexId> args;
  args.reserve(src.args.size());
  bool changed = false;
  for (RexId arg : src.args) {
    const RexId na = rewriteCoalesce(a, arg, nn, replaced, depth + 1);
    if (na != arg) changed = true;
    args.push_back(na);
  }
  if (!changed) return id;
  RexNode copy = src;
  copy.args = std::move(args);
  return a.intern(std::move(copy));
}

std::string rangeSig(const IntervalBound &b) {
  if (b.empty) return "EMPTY";
  std::ostringstream os;
  if (b.minVal) os << (b.minInclusive ? "[" : "(") << *b.minVal; else os << "(-inf";
  os << ",";
  if (b.maxVal) os << *b.maxVal << (b.maxInclusive ? "]" : ")"); else os << "+inf)";
  return os.str();
}

IntervalBound exactIntBound(std::int64_t v) {
  IntervalBound b; b.minVal = v; b.maxVal = v; return b;
}

IntervalBound cmpBound(std::string_view op, std::int64_t v) {
  if (op == "=") return exactIntBound(v);
  IntervalBound b;
  if (op == ">") { b.minVal = v; b.minInclusive = false; }
  else if (op == ">=") { b.minVal = v; b.minInclusive = true; }
  else if (op == "<") { b.maxVal = v; b.maxInclusive = false; }
  else if (op == "<=") { b.maxVal = v; b.maxInclusive = true; }
  return b;
}

bool rangeSubsumes(const IntervalBound &existing, const IntervalBound &incoming) {
  IntervalBound copy = existing;
  return !copy.meet(incoming);
}

std::vector<std::size_t> normDet(std::vector<std::size_t> det) {
  std::sort(det.begin(), det.end());
  det.erase(std::unique(det.begin(), det.end()), det.end());
  return det;
}

std::optional<compiler::TableDefinition>
lookupTable(const compiler::CatalogSnapshot *catalog, const std::string &tableKey) {
  if (!catalog || tableKey.empty()) return std::nullopt;
  compiler::NameResolutionContext ctx;
  const auto parts = splitDot(tableKey);
  if (!parts.empty()) {
    if (auto exact = catalog->findTable(ctx, parts)) return exact;
  }
  for (const auto &t : catalog->listRelations(ctx, 256)) {
    if (normTableKey(t.schema, t.name) == tableKey || lowerAscii(t.name) == tableKey) return t;
  }
  return std::nullopt;
}

void emitRangePreds(RexArena &a, std::vector<RexId> &out, std::size_t ord, const IntervalBound &b) {
  std::int64_t exact = 0;
  if (b.isExactConstant(exact)) { out.push_back(mkCmp(a, "=", mkRef(a, ord), mkInt(a, exact))); return; }
  if (b.minVal) out.push_back(mkCmp(a, b.minInclusive ? ">=" : ">", mkRef(a, ord), mkInt(a, *b.minVal)));
  if (b.maxVal) out.push_back(mkCmp(a, b.maxInclusive ? "<=" : "<", mkRef(a, ord), mkInt(a, *b.maxVal)));
}

void mergeConstsOffset(ColumnEquivalenceFacts &dst, const ColumnEquivalenceFacts &src, std::size_t off, bool &changed, std::size_t &factsDerived) {
  for (std::size_t c : src.knownColumns()) {
    if (auto ic = src.findIntConst(c); ic && dst.bindIntConst(off + c, *ic)) { changed = true; ++factsDerived; }
    if (auto sc = src.findStrConst(c); sc && dst.bindStrConst(off + c, *sc)) { changed = true; ++factsDerived; }
  }
}

void mergeRangesOffset(std::unordered_map<std::size_t, IntervalBound> &dst,
                       const std::unordered_map<std::size_t, IntervalBound> &src,
                       std::size_t off, bool &changed, std::size_t &factsDerived) {
  for (const auto &kv : src) if (dst[off + kv.first].meet(kv.second)) { changed = true; ++factsDerived; }
}

template <typename MapT, typename ValT>
void mergeConstSlot(MapT &m, std::size_t ra, std::size_t rb, bool &contradiction) {
  if (auto ib = m.find(rb); ib != m.end()) {
    auto [ia, ins] = m.emplace(ra, ib->second);
    if (!ins && ia->second != ib->second) contradiction = true;
    m.erase(ib);
  }
}

template <typename MapT, typename ValT>
bool bindConstSlot(MapT &m, std::size_t root, const ValT &val, bool &contradiction) {
  auto [it, ins] = m.emplace(root, val);
  if (ins) return true;
  if (it->second != val) { const bool was = contradiction; contradiction = true; return !was; }
  return false;
}

} // namespace

// --- IntervalBound ---

bool IntervalBound::operator==(const IntervalBound &o) const noexcept {
  return (empty && o.empty) || (empty == o.empty && minVal == o.minVal && maxVal == o.maxVal && minInclusive == o.minInclusive && maxInclusive == o.maxInclusive);
}
bool IntervalBound::isContradiction() const noexcept {
  if (empty) return true;
  if (!minVal || !maxVal) return false;
  return *minVal > *maxVal || (*minVal == *maxVal && (!minInclusive || !maxInclusive)) ||
         (!minInclusive && !maxInclusive && *minVal < (std::numeric_limits<std::int64_t>::max)() && *minVal + 1 == *maxVal);
}
bool IntervalBound::meet(const IntervalBound &other) {
  if (empty) return false;
  const IntervalBound before = *this;
  if (other.isContradiction()) { *this = IntervalBound{}; empty = true; return true; }
  if (other.minVal && (!minVal || *other.minVal > *minVal)) { minVal = other.minVal; minInclusive = other.minInclusive; }
  else if (other.minVal && *other.minVal == *minVal) minInclusive = minInclusive && other.minInclusive;
  if (other.maxVal && (!maxVal || *other.maxVal < *maxVal)) { maxVal = other.maxVal; maxInclusive = other.maxInclusive; }
  else if (other.maxVal && *other.maxVal == *maxVal) maxInclusive = maxInclusive && other.maxInclusive;
  if (isContradiction()) { *this = IntervalBound{}; empty = true; return true; }
  return !(before == *this);
}
bool IntervalBound::join(const IntervalBound &other) {
  const IntervalBound before = *this;
  if (other.isContradiction()) return false;
  if (isContradiction()) { *this = other; return !(before == *this); }
  if (!minVal || !other.minVal) { minVal.reset(); minInclusive = true; }
  else if (*other.minVal < *minVal) { minVal = other.minVal; minInclusive = other.minInclusive; }
  else if (*other.minVal == *minVal) minInclusive = minInclusive || other.minInclusive;
  if (!maxVal || !other.maxVal) { maxVal.reset(); maxInclusive = true; }
  else if (*other.maxVal > *maxVal) { maxVal = other.maxVal; maxInclusive = other.maxInclusive; }
  else if (*other.maxVal == *maxVal) maxInclusive = maxInclusive || other.maxInclusive;
  return !(before == *this);
}
bool IntervalBound::isExactConstant(std::int64_t &out) const noexcept {
  if (isContradiction() || !minVal || !maxVal) return false;
  const std::int64_t lo = *minVal, hi = *maxVal;
  const std::int64_t maxI = (std::numeric_limits<std::int64_t>::max)(), minI = (std::numeric_limits<std::int64_t>::min)();
  if (minInclusive && maxInclusive && lo == hi) { out = lo; return true; }
  if (!minInclusive && maxInclusive && lo < maxI && lo + 1 == hi) { out = hi; return true; }
  if (minInclusive && !maxInclusive && hi > minI && lo == hi - 1) { out = lo; return true; }
  if (!minInclusive && !maxInclusive && lo < maxI - 1 && lo + 2 == hi) { out = lo + 1; return true; }
  return false;
}
bool IntervalBound::excludeValue(std::int64_t val) {
  if (empty) return false;
  const IntervalBound before = *this;
  std::int64_t exact = 0;
  if (isExactConstant(exact) && exact == val) { *this = IntervalBound{}; empty = true; return true; }
  if (minVal && *minVal == val && minInclusive) minInclusive = false;
  if (maxVal && *maxVal == val && maxInclusive) maxInclusive = false;
  if (isContradiction()) { *this = IntervalBound{}; empty = true; return true; }
  return !(before == *this);
}

// --- FunctionalDependency / ColumnEquivalenceFacts / EgglogClassFacts ---

bool FunctionalDependency::operator==(const FunctionalDependency &o) const noexcept { return dependent == o.dependent && determinant == o.determinant; }
void ColumnEquivalenceFacts::ensureNode(std::size_t x) { if (parent_.find(x) == parent_.end()) parent_.emplace(x, x); }
std::size_t ColumnEquivalenceFacts::findRootMutable(std::size_t x) {
  if (parent_.find(x) == parent_.end()) return x;
  std::size_t root = x; while (parent_[root] != root) root = parent_[root];
  for (std::size_t cur = x; parent_[cur] != root;) { const std::size_t nxt = parent_[cur]; parent_[cur] = root; cur = nxt; }
  return root;
}
std::size_t ColumnEquivalenceFacts::findRootConst(std::size_t x) const {
  for (std::size_t cur = x;;) { auto it = parent_.find(cur); if (it == parent_.end() || it->second == cur) return cur; cur = it->second; }
}
bool ColumnEquivalenceFacts::bindEqual(std::size_t a, std::size_t b) {
  if (a == b) return false;
  ensureNode(a); ensureNode(b);
  std::size_t ra = findRootMutable(a), rb = findRootMutable(b);
  if (ra == rb) return false;
  if (rb < ra) std::swap(ra, rb);
  parent_[rb] = ra;
  mergeConstSlot<decltype(intConsts_), std::int64_t>(intConsts_, ra, rb, contradiction);
  mergeConstSlot<decltype(strConsts_), std::string>(strConsts_, ra, rb, contradiction);
  return true;
}
bool ColumnEquivalenceFacts::bindIntConst(std::size_t ord, std::int64_t val) { ensureNode(ord); return bindConstSlot(intConsts_, findRootMutable(ord), val, contradiction); }
bool ColumnEquivalenceFacts::bindStrConst(std::size_t ord, const std::string &val) { ensureNode(ord); return bindConstSlot(strConsts_, findRootMutable(ord), val, contradiction); }
bool ColumnEquivalenceFacts::areEqual(std::size_t a, std::size_t b) const { return a == b || findRootConst(a) == findRootConst(b); }
std::optional<std::int64_t> ColumnEquivalenceFacts::findIntConst(std::size_t ord) const { auto it = intConsts_.find(findRootConst(ord)); return (it == intConsts_.end()) ? std::nullopt : std::optional<std::int64_t>(it->second); }
std::optional<std::string> ColumnEquivalenceFacts::findStrConst(std::size_t ord) const { auto it = strConsts_.find(findRootConst(ord)); return (it == strConsts_.end()) ? std::nullopt : std::optional<std::string>(it->second); }
std::vector<std::size_t> ColumnEquivalenceFacts::knownColumns() const {
  std::vector<std::size_t> c; c.reserve(parent_.size());
  for (const auto &kv : parent_) c.push_back(kv.first);
  std::sort(c.begin(), c.end()); return c;
}
std::vector<std::size_t> ColumnEquivalenceFacts::equivalentGroup(std::size_t ord) const {
  const std::size_t root = findRootConst(ord); std::vector<std::size_t> out;
  for (const auto &kv : parent_) if (findRootConst(kv.first) == root) out.push_back(kv.first);
  if (out.empty()) out.push_back(ord);
  std::sort(out.begin(), out.end()); return out;
}
bool ColumnEquivalenceFacts::mergeFrom(const ColumnEquivalenceFacts &other) {
  bool ch = (other.contradiction && !contradiction) ? (contradiction = true) : false;
  for (std::size_t c : other.knownColumns()) if (const std::size_t r = other.findRootConst(c); c != r && bindEqual(c, r)) ch = true;
  for (const auto &kv : other.intConsts_) if (bindIntConst(kv.first, kv.second)) ch = true;
  for (const auto &kv : other.strConsts_) if (bindStrConst(kv.first, kv.second)) ch = true;
  return ch;
}
void EgglogClassFacts::addTrace(std::string trace) { if (derivedTraces.size() < kMaxTraces) derivedTraces.push_back(std::move(trace)); }
bool EgglogClassFacts::addFunctionalDep(const FunctionalDependency &fd) {
  FunctionalDependency norm{normDet(fd.determinant), fd.dependent};
  if (std::find(norm.determinant.begin(), norm.determinant.end(), norm.dependent) != norm.determinant.end()) return false;
  for (const auto &ex : functionalDeps) if (ex == norm) return false;
  functionalDeps.push_back(std::move(norm)); return true;
}

// --- EgglogEngine ---

EgglogEngine::EgglogEngine(RelEGraph &egraph, const compiler::CatalogSnapshot *catalog)
    : egraph_(egraph), catalog_(catalog) {}

std::unordered_set<std::size_t>
EgglogEngine::computeAttributeClosure(const std::vector<std::size_t> &seed,
                                      const std::vector<FunctionalDependency> &fds) {
  std::unordered_set<std::size_t> closure(seed.begin(), seed.end());
  for (bool changed = true; changed;) {
    changed = false;
    for (const auto &fd : fds) {
      if (closure.count(fd.dependent) > 0) continue;
      bool ok = true;
      for (std::size_t d : fd.determinant) if (closure.count(d) == 0) { ok = false; break; }
      if (ok) { closure.insert(fd.dependent); changed = true; }
    }
  }
  return closure;
}

const EgglogClassFacts &EgglogEngine::factsFor(EClassId id) const {
  static const EgglogClassFacts kEmpty{};
  auto it = facts_.find(egraph_.find(id));
  return (it == facts_.end()) ? kEmpty : it->second;
}

EgglogClassFacts &EgglogEngine::mutableFacts(EClassId id) { return facts_[egraph_.find(id)]; }

void EgglogEngine::recordClassTrace(EClassId cid, const std::string &msg, EgglogFixpointReport &report) {
  mutableFacts(cid).addTrace(msg);
  if (report.traces.size() < EgglogClassFacts::kMaxTraces) report.traces.push_back(msg);
}

EClassId EgglogEngine::getOrCreateEmptyValues(std::size_t arity, const RelENode &tmpl,
                                              std::size_t &derivedNodes, const EgglogLimits &limits) {
  if (auto it = emptyValuesByArity_.find(arity); it != emptyValuesByArity_.end()) {
    return egraph_.find(it->second);
  }
  if (derivedNodes >= limits.maxDerivedNodes) return kInvalidEClass;
  RexArena &a = egraph_.mutableRexArena();
  RelENode empty;
  empty.kind = RelKind::Values;
  empty.query = tmpl.query;
  empty.outputs = tmpl.outputs;
  empty.predicates.push_back(mkBool(a, false)); // Distinguishes canonical empty from VALUES(...)
  empty.keys.assign(arity, mkNull(a));          // Keeps differing arities distinct in memo_
  const EClassId id = egraph_.addNode(std::move(empty));
  ++derivedNodes;
  emptyValuesByArity_.emplace(arity, id);
  EgglogClassFacts &ef = mutableFacts(id);
  ef.isEmpty = true; ef.isDistinct = true; ef.nonNullOutputs.assign(arity, true);
  return id;
}

void EgglogEngine::mergeFactsInto(EClassId dst, EClassId src) {
  if (dst == src) return;
  auto sit = facts_.find(src);
  if (sit == facts_.end()) return;
  EgglogClassFacts &d = facts_[dst];
  const EgglogClassFacts &s = sit->second;
  for (std::size_t i = 0; i < s.nonNullOutputs.size(); ++i) if (s.nonNullOutputs[i]) setNonNull(d.nonNullOutputs, i);
  for (const auto &kv : s.columnRanges) d.columnRanges[kv.first].meet(kv.second);
  d.equivalences.mergeFrom(s.equivalences);
  for (const auto &fd : s.functionalDeps) d.addFunctionalDep(fd);
  if (s.isEmpty) d.isEmpty = true;
  if (s.isDistinct) d.isDistinct = true;
  d.redundantGroupByKeys.insert(s.redundantGroupByKeys.begin(), s.redundantGroupByKeys.end());
  for (const auto &tr : s.derivedTraces) d.addTrace(tr);
  facts_.erase(sit);
}

void EgglogEngine::syncFactsAfterRebuild() {
  std::vector<std::pair<EClassId, EClassId>> moves;
  for (const auto &kv : facts_) {
    const EClassId r = egraph_.find(kv.first);
    if (r != kv.first) moves.emplace_back(r, kv.first);
  }
  for (const auto &m : moves) mergeFactsInto(m.first, m.second);
  for (auto &kv : emptyValuesByArity_) kv.second = egraph_.find(kv.second);
}

void EgglogEngine::seedFromEGraphAndCatalog(EgglogFixpointReport &report) {
  const std::size_t rawCount = egraph_.rawClassCount();
  for (std::size_t cid = 0; cid < rawCount; ++cid) {
    const EClassId root = egraph_.find(static_cast<EClassId>(cid));
    if (root != cid) continue;
    EgglogClassFacts &f = mutableFacts(root);
    const RelClassData &cd = egraph_.classData(root);
    auto seedFds = [&](const std::vector<std::size_t> &key, std::size_t arity) {
      if (key.empty()) return;
      f.isDistinct = true;
      for (std::size_t col = 0; col < arity; ++col) if (f.addFunctionalDep({key, col})) ++report.factsDerived;
    };
    for (std::size_t i = 0; i < cd.nonNullOutputs.size(); ++i) if (cd.nonNullOutputs[i] && setNonNull(f.nonNullOutputs, i)) ++report.factsDerived;
    if (cd.isDistinct && !f.isDistinct) { f.isDistinct = true; ++report.factsDerived; }
    for (std::size_t o : cd.uniqueKeyOrdinals) if (setNonNull(f.nonNullOutputs, o)) ++report.factsDerived;
    seedFds(cd.uniqueKeyOrdinals, cd.outputArity);
    if (!catalog_) continue;
    for (const auto &n : egraph_.classNodes(root)) {
      if (n.kind != RelKind::Scan || n.tableKey.empty()) continue;
      const auto def = lookupTable(catalog_, n.tableKey);
      if (!def) continue;
      const std::size_t arity = n.outputs.size();
      for (std::size_t i = 0; i < arity; ++i) {
        const std::string outLow = lowerAscii(n.outputs[i].name);
        for (const auto &col : def->columns) if (lowerAscii(col.name) == outLow && col.nonNullKnown) { if (setNonNull(f.nonNullOutputs, i)) ++report.factsDerived; break; }
      }
      auto resolveOrds = [&](const std::vector<std::string> &cols) {
        std::vector<std::size_t> ords;
        for (const auto &kc : cols) {
          const std::string kl = lowerAscii(kc); bool found = false;
          for (std::size_t i = 0; i < arity; ++i) if (lowerAscii(n.outputs[i].name) == kl) { ords.push_back(i); found = true; break; }
          if (!found) return std::vector<std::size_t>{};
        }
        return ords;
      };
      if (def->primaryKeyKnown && !def->primaryKey.empty()) {
        const auto pk = resolveOrds(def->primaryKey);
        for (std::size_t o : pk) if (setNonNull(f.nonNullOutputs, o)) ++report.factsDerived;
        if (!pk.empty()) { seedFds(pk, arity); recordClassTrace(root, "class#" + std::to_string(root) + " PK FD: " + n.tableKey, report); }
      }
      for (const auto &uk : def->strictUniqueKeys) {
        const auto ords = resolveOrds(uk); bool allNN = !ords.empty();
        for (std::size_t o : ords) if (!isNonNull(f.nonNullOutputs, o)) { allNN = false; break; }
        if (allNN) { seedFds(ords, arity); recordClassTrace(root, "class#" + std::to_string(root) + " UK FD: " + n.tableKey, report); }
      }
    }
  }
}

bool EgglogEngine::extractPredicateFacts(EClassId classId, const RelENode &node,
                                         EgglogClassFacts &facts, EgglogFixpointReport &report,
                                         std::size_t &, const EgglogLimits &) {
  const bool isInner = (node.kind == RelKind::Join &&
                        (node.join == compiler::JoinKind::Inner || node.join == compiler::JoinKind::Cross));
  if ((node.kind != RelKind::Filter && !isInner) || node.predicates.empty()) return false;
  const RexArena &a = egraph_.rexArena();
  bool changed = false;
  auto markNN = [&](std::size_t o) { if (setNonNull(facts.nonNullOutputs, o)) { changed = true; ++report.factsDerived; } };
  auto markEmpty = [&](const char *why) {
    if (!facts.isEmpty) { facts.isEmpty = true; changed = true; recordClassTrace(classId, "class#" + std::to_string(classId) + " EMPTY: " + why, report); }
  };
  auto applyBound = [&](std::size_t ord, const IntervalBound &b) {
    if (ord >= kMaxColOrd) return;
    auto &cur = facts.columnRanges[ord];
    if (cur.meet(b)) { changed = true; ++report.factsDerived; recordClassTrace(classId, "class#" + std::to_string(classId) + " col[" + std::to_string(ord) + "] in " + rangeSig(cur), report); }
    if (cur.isContradiction()) markEmpty("interval contradiction");
    std::int64_t ex = 0;
    if (cur.isExactConstant(ex) && facts.equivalences.bindIntConst(ord, ex)) { changed = true; ++report.factsDerived; }
  };

  std::function<void(RexId, bool, std::size_t)> walk = [&](RexId id, bool neg, std::size_t depth) {
    if (id == 0 || id >= a.nodes.size() || depth > kMaxDepth) return;
    const RexNode &n = a.get(id);
    if (n.kind == RexKind::Not && n.args.size() == 1) { walk(n.args[0], !neg, depth + 1); return; }
    if (n.kind == RexKind::And && !neg) { for (RexId c : n.args) walk(c, false, depth + 1); return; }
    if (n.kind == RexKind::Boolean) { if (!(neg ? !n.boolValue : n.boolValue)) markEmpty("FALSE"); return; }
    if (n.kind == RexKind::Null) { markEmpty("NULL predicate"); return; }
    if ((n.kind == RexKind::IsNotNull && !neg) || (n.kind == RexKind::IsNull && neg)) {
      if (n.args.size() == 1 && a.get(n.args[0]).kind == RexKind::InputRef) markNN(a.get(n.args[0]).inputOrdinal);
      return;
    }
    if (n.kind == RexKind::IsNull && !neg) {
      if (n.args.size() == 1 && a.get(n.args[0]).kind == RexKind::InputRef && isNonNull(facts.nonNullOutputs, a.get(n.args[0]).inputOrdinal)) markEmpty("IS NULL on NOT NULL");
      return;
    }
    if (n.kind == RexKind::InList && n.args.size() >= 2 && !neg && a.get(n.args[0]).kind == RexKind::InputRef) {
      const std::size_t ord = a.get(n.args[0]).inputOrdinal;
      markNN(ord);
      std::int64_t lo = (std::numeric_limits<std::int64_t>::max)(), hi = (std::numeric_limits<std::int64_t>::min)();
      bool allInt = true;
      for (std::size_t i = 1; i < n.args.size(); ++i) {
        const RexNode &c = a.get(n.args[i]);
        if (c.kind != RexKind::Int64) { allInt = false; break; }
        lo = std::min(lo, c.intValue); hi = std::max(hi, c.intValue);
      }
      if (allInt && lo <= hi) { IntervalBound b; b.minVal = lo; b.maxVal = hi; applyBound(ord, b); }
      return;
    }
    if (n.kind != RexKind::Binary || n.args.size() != 2 || !isCmpOp(n.text)) return;
    const std::string op = neg ? negateOp(n.text) : ((n.text == "!=") ? "<>" : n.text);
    const RexNode &l = a.get(n.args[0]), &r = a.get(n.args[1]);
    if (l.kind == RexKind::InputRef && r.kind == RexKind::InputRef) {
      markNN(l.inputOrdinal); markNN(r.inputOrdinal);
      if (op == "=" && facts.equivalences.bindEqual(l.inputOrdinal, r.inputOrdinal)) { changed = true; ++report.factsDerived; }
      else if (l.inputOrdinal == r.inputOrdinal && (op == "<>" || op == "<" || op == ">")) markEmpty("irreflexive cmp");
      return;
    }
    const bool lCol = (l.kind == RexKind::InputRef), rCol = (r.kind == RexKind::InputRef);
    if (lCol == rCol) return;
    const RexNode &col = lCol ? l : r, &val = lCol ? r : l;
    const std::string nop = lCol ? op : flipOp(op);
    if (val.kind == RexKind::Null) { markEmpty("NULL cmp"); return; }
    markNN(col.inputOrdinal);
    if (val.kind == RexKind::Int64) {
      if (nop == "<>") {
        if (auto it = facts.columnRanges.find(col.inputOrdinal); it != facts.columnRanges.end() && it->second.excludeValue(val.intValue)) {
          changed = true; ++report.factsDerived;
          if (it->second.isContradiction()) markEmpty("<> contradiction");
        }
        if (auto k = facts.equivalences.findIntConst(col.inputOrdinal); k && *k == val.intValue) markEmpty("col <> const");
      } else {
        applyBound(col.inputOrdinal, cmpBound(nop, val.intValue));
        if (nop == "=" && facts.equivalences.bindIntConst(col.inputOrdinal, val.intValue)) { changed = true; ++report.factsDerived; }
      }
    } else if (val.kind == RexKind::String && nop == "=") {
      if (facts.equivalences.bindStrConst(col.inputOrdinal, val.text)) { changed = true; ++report.factsDerived; }
    } else if (val.kind == RexKind::String && nop == "<>") {
      if (auto k = facts.equivalences.findStrConst(col.inputOrdinal); k && *k == val.text) markEmpty("str <> const");
    }
  };
  for (RexId p : node.predicates) walk(p, false, 0);
  if (facts.equivalences.contradiction) markEmpty("const conflict");
  return changed;
}

bool EgglogEngine::propagateEquivalenceFacts(EgglogClassFacts &facts,
                                             EgglogFixpointReport &report, EClassId classId) {
  bool changed = false;
  std::unordered_set<std::size_t> seen;
  for (std::size_t col : facts.equivalences.knownColumns()) {
    if (seen.count(col) > 0) continue;
    const auto group = facts.equivalences.equivalentGroup(col);
    seen.insert(group.begin(), group.end());
    if (group.size() <= 1) continue;

    bool anyNN = false;
    IntervalBound combined;
    std::optional<std::int64_t> gInt;
    std::optional<std::string> gStr;
    for (std::size_t m : group) {
      if (isNonNull(facts.nonNullOutputs, m)) anyNN = true;
      if (auto rit = facts.columnRanges.find(m); rit != facts.columnRanges.end()) combined.meet(rit->second);
      if (auto ic = facts.equivalences.findIntConst(m)) {
        if (!gInt) gInt = ic; else if (*gInt != *ic) facts.equivalences.contradiction = true;
      }
      if (auto sc = facts.equivalences.findStrConst(m)) {
        if (!gStr) gStr = sc; else if (*gStr != *sc) facts.equivalences.contradiction = true;
      }
    }
    if (gInt) combined.meet(exactIntBound(*gInt));
    for (std::size_t m : group) {
      if (anyNN && setNonNull(facts.nonNullOutputs, m)) { changed = true; ++report.factsDerived; }
      if (combined.minVal || combined.maxVal || combined.empty) {
        auto &dst = facts.columnRanges[m];
        if (dst.meet(combined)) {
          changed = true; ++report.factsDerived;
          const std::string key = "eq:" + std::to_string(classId) + ":" + std::to_string(m) + ":" + rangeSig(dst);
          if (propagatedPredKeys_.insert(key).second) ++report.propagatedPredicates;
        }
      }
      if (gInt && facts.equivalences.bindIntConst(m, *gInt)) { changed = true; ++report.factsDerived; }
      if (gStr && facts.equivalences.bindStrConst(m, *gStr)) { changed = true; ++report.factsDerived; }
    }
    for (std::size_t i = 0; i < group.size(); ++i) {
      for (std::size_t j = 0; j < group.size(); ++j) {
        if (i != j && facts.addFunctionalDep({{group[i]}, group[j]})) { changed = true; ++report.factsDerived; }
      }
    }
    if ((combined.isContradiction() || facts.equivalences.contradiction) && !facts.isEmpty) {
      facts.isEmpty = true; changed = true;
      recordClassTrace(classId, "class#" + std::to_string(classId) + " EMPTY via transitive equivalence contradiction", report);
    }
  }
  return changed;
}

bool EgglogEngine::propagateNodeFacts(EClassId classId, const RelENode &node,
                                      EgglogFixpointReport &report, std::size_t &, const EgglogLimits &) {
  EgglogClassFacts &dst = mutableFacts(classId);
  bool changed = false;
  auto cEmpty = [&](std::size_t i) { return i < node.children.size() && factsFor(node.children[i]).isEmpty; };

  bool emptyNow = false;
  switch (node.kind) {
  case RelKind::Filter: case RelKind::Project: case RelKind::Sort:
  case RelKind::Limit: case RelKind::Window: case RelKind::Rename: case RelKind::Coerce:
    emptyNow = !node.children.empty() && cEmpty(0); break;
  case RelKind::Join:
    if (node.children.size() == 2) {
      if (node.join == compiler::JoinKind::Inner || node.join == compiler::JoinKind::Cross) emptyNow = cEmpty(0) || cEmpty(1);
      else if (node.join == compiler::JoinKind::Left) emptyNow = cEmpty(0);
      else if (node.join == compiler::JoinKind::Right) emptyNow = cEmpty(1);
      else if (node.join == compiler::JoinKind::Full) emptyNow = cEmpty(0) && cEmpty(1);
    }
    break;
  case RelKind::SemiJoin: emptyNow = node.children.size() == 2 && (cEmpty(0) || cEmpty(1)); break;
  case RelKind::AntiJoin: emptyNow = node.children.size() == 2 && cEmpty(0); break;
  case RelKind::SetOperation:
    if (!node.children.empty()) {
      if (node.setKind == compiler::SetKind::Intersect) {
        for (std::size_t i = 0; i < node.children.size(); ++i) if (cEmpty(i)) emptyNow = true;
      } else if (node.setKind == compiler::SetKind::Union) {
        emptyNow = true;
        for (std::size_t i = 0; i < node.children.size(); ++i) if (!cEmpty(i)) emptyNow = false;
      } else if (node.setKind == compiler::SetKind::Except) emptyNow = cEmpty(0);
    }
    break;
  case RelKind::Aggregate:
    if (!node.children.empty() && cEmpty(0)) {
      bool hasAgg = false;
      for (RexId k : node.keys) if (isAggRex(egraph_.rexArena(), k)) hasAgg = true;
      if (node.isDistinctAggregate || (!hasAgg && !node.keys.empty())) emptyNow = true;
    }
    break;
  default: break;
  }
  if (emptyNow && !dst.isEmpty) {
    dst.isEmpty = true; changed = true;
    recordClassTrace(classId, "class#" + std::to_string(classId) + " EMPTY propagated upward", report);
  }

  if ((node.kind == RelKind::Filter || node.kind == RelKind::Sort || node.kind == RelKind::Limit) && !node.children.empty()) {
    const EgglogClassFacts &cf = factsFor(node.children[0]);
    for (std::size_t i = 0; i < cf.nonNullOutputs.size(); ++i) if (cf.nonNullOutputs[i] && setNonNull(dst.nonNullOutputs, i)) { changed = true; ++report.factsDerived; }
    mergeRangesOffset(dst.columnRanges, cf.columnRanges, 0, changed, report.factsDerived);
    if (dst.equivalences.mergeFrom(cf.equivalences)) { changed = true; ++report.factsDerived; }
    for (const auto &fd : cf.functionalDeps) if (dst.addFunctionalDep(fd)) { changed = true; ++report.factsDerived; }
    if (cf.isDistinct && !dst.isDistinct) { dst.isDistinct = true; changed = true; ++report.factsDerived; }
  } else if (node.kind == RelKind::Project && node.children.size() == 1) {
    const EgglogClassFacts &cf = factsFor(node.children[0]);
    const RexArena &a = egraph_.rexArena();
    std::unordered_map<std::size_t, std::size_t> inToOut;
    for (std::size_t i = 0; i < node.keys.size(); ++i) {
      const RexNode &k = a.get(node.keys[i]);
      if (k.kind == RexKind::InputRef) {
        inToOut.emplace(k.inputOrdinal, i);
        if (isNonNull(cf.nonNullOutputs, k.inputOrdinal) && setNonNull(dst.nonNullOutputs, i)) { changed = true; ++report.factsDerived; }
        if (auto rit = cf.columnRanges.find(k.inputOrdinal); rit != cf.columnRanges.end() && dst.columnRanges[i].meet(rit->second)) { changed = true; ++report.factsDerived; }
      } else if (!k.nullable && setNonNull(dst.nonNullOutputs, i)) { changed = true; ++report.factsDerived; }
    }
    for (const auto &fd : cf.functionalDeps) {
      auto dit = inToOut.find(fd.dependent);
      if (dit == inToOut.end()) continue;
      FunctionalDependency mapped{{}, dit->second};
      bool ok = true;
      for (std::size_t d : fd.determinant) {
        if (auto mit = inToOut.find(d); mit != inToOut.end()) mapped.determinant.push_back(mit->second);
        else { ok = false; break; }
      }
      if (ok && dst.addFunctionalDep(mapped)) { changed = true; ++report.factsDerived; }
    }
  } else if (node.kind == RelKind::Join && node.children.size() == 2) {
    const EClassId lId = egraph_.find(node.children[0]), rId = egraph_.find(node.children[1]);
    const std::size_t la = egraph_.classData(lId).outputArity;
    const EgglogClassFacts &lf = factsFor(lId), &rf = factsFor(rId);
    const bool inner = node.join == compiler::JoinKind::Inner || node.join == compiler::JoinKind::Cross;
    if (inner || node.join == compiler::JoinKind::Left)
      for (std::size_t i = 0; i < lf.nonNullOutputs.size(); ++i) if (lf.nonNullOutputs[i] && setNonNull(dst.nonNullOutputs, i)) { changed = true; ++report.factsDerived; }
    if (inner || node.join == compiler::JoinKind::Right)
      for (std::size_t i = 0; i < rf.nonNullOutputs.size(); ++i) if (rf.nonNullOutputs[i] && setNonNull(dst.nonNullOutputs, la + i)) { changed = true; ++report.factsDerived; }
    if (inner) {
      mergeRangesOffset(dst.columnRanges, lf.columnRanges, 0, changed, report.factsDerived);
      mergeRangesOffset(dst.columnRanges, rf.columnRanges, la, changed, report.factsDerived);
      mergeConstsOffset(dst.equivalences, lf.equivalences, 0, changed, report.factsDerived);
      mergeConstsOffset(dst.equivalences, rf.equivalences, la, changed, report.factsDerived);
    }
  } else if (node.kind == RelKind::Aggregate && (node.isDistinctAggregate || node.distinct) && !dst.isDistinct) {
    dst.isDistinct = true; changed = true; ++report.factsDerived;
  }
  return changed;
}

bool EgglogEngine::trySimplifyCoalesceOnNode(EClassId classId, const RelENode &node,
                                             const std::vector<bool> &knownNonNull,
                                             EgglogFixpointReport &report,
                                             std::size_t &derivedNodes, const EgglogLimits &limits) {
  if (derivedNodes >= limits.maxDerivedNodes || knownNonNull.empty()) return false;
  if (node.kind != RelKind::Filter && node.kind != RelKind::Project && node.kind != RelKind::Join) return false;
  RexArena &a = egraph_.mutableRexArena();
  bool any = false;
  RelENode out = node;
  auto simplifyVec = [&](std::vector<RexId> &vec, const char *tag) {
    for (RexId &id : vec) {
      const std::string key = "coal:" + std::to_string(classId) + ":" + tag + ":" + std::to_string(id);
      if (coalesceKeys_.count(key) > 0) continue;
      bool rep = false;
      const RexId rw = rewriteCoalesce(a, id, knownNonNull, rep);
      if (rep && rw != id) {
        coalesceKeys_.insert(key);
        id = simplifyRexWithEGraph(a, rw);
        any = true;
      }
    }
  };
  simplifyVec(out.predicates, "p");
  simplifyVec(out.keys, "k");
  if (!any) return false;
  const EClassId newId = egraph_.addNode(std::move(out));
  ++derivedNodes;
  if (egraph_.find(newId) != egraph_.find(classId)) egraph_.merge(classId, newId);
  ++report.coalesceSimplifications;
  ++report.rewritesTriggered;
  recordClassTrace(classId, "class#" + std::to_string(classId) + " COALESCE/IFNULL/NVL simplified via NOT NULL", report);
  return true;
}

bool EgglogEngine::tryPropagateJoinPredicates(EClassId classId, const RelENode &node,
                                              EgglogFixpointReport &report,
                                              std::size_t &derivedNodes, const EgglogLimits &limits) {
  if (derivedNodes >= limits.maxDerivedNodes) return false;
  const bool isInnerJoin = (node.kind == RelKind::Join && node.join == compiler::JoinKind::Inner && node.children.size() == 2);
  const bool isFilter = (node.kind == RelKind::Filter && node.children.size() == 1);
  if (!isInnerJoin && !isFilter) return false;
  const EgglogClassFacts &srcFacts = factsFor(classId);
  RexArena &a = egraph_.mutableRexArena();
  auto pushAcrossJoin = [&](EClassId targetClass, const RelENode &jn, bool rebuildFilter) -> bool {
    const EClassId lId = egraph_.find(jn.children[0]), rId = egraph_.find(jn.children[1]);
    const std::size_t la = egraph_.classData(lId).outputArity;
    if (la == 0) return false;
    const EgglogClassFacts &lf = factsFor(lId), &rf = factsFor(rId);
    std::vector<RexId> pushL, pushR;
    for (std::size_t col : srcFacts.equivalences.knownColumns()) {
      const auto group = srcFacts.equivalences.equivalentGroup(col);
      bool hasL = false, hasR = false;
      for (std::size_t m : group) (m < la ? hasL : hasR) = true;
      if (!hasL || !hasR) continue;
      const auto eqI = srcFacts.equivalences.findIntConst(col);
      const auto eqS = srcFacts.equivalences.findStrConst(col);
      const auto rit = srcFacts.columnRanges.find(col);
      const bool hasR_b = (rit != srcFacts.columnRanges.end() && !rit->second.empty && (rit->second.minVal || rit->second.maxVal));
      if (!eqI && !eqS && !hasR_b) continue;
      for (std::size_t m : group) {
        const bool onR = (m >= la); const std::size_t loc = onR ? (m - la) : m;
        const EgglogClassFacts &sf = onR ? rf : lf;
        std::vector<RexId> &dst = onR ? pushR : pushL;
        const std::string pfx = "jp:" + std::to_string(targetClass) + ":" + (onR ? "R:" : "L:") + std::to_string(loc);
        if (eqI) {
          if (auto si = sf.equivalences.findIntConst(loc); (!si || *si != *eqI) && propagatedPredKeys_.insert(pfx + ":i=" + std::to_string(*eqI)).second) {
            dst.push_back(mkCmp(a, "=", mkRef(a, loc), mkInt(a, *eqI))); ++report.propagatedPredicates;
          }
        } else if (hasR_b) {
          if (auto sit = sf.columnRanges.find(loc); (sit == sf.columnRanges.end() || !rangeSubsumes(sit->second, rit->second)) && propagatedPredKeys_.insert(pfx + ":r=" + rangeSig(rit->second)).second) {
            emitRangePreds(a, dst, loc, rit->second); ++report.propagatedPredicates;
          }
        }
        if (eqS) {
          if (auto ss = sf.equivalences.findStrConst(loc); (!ss || *ss != *eqS) && propagatedPredKeys_.insert(pfx + ":s=" + *eqS).second) {
            dst.push_back(mkCmp(a, "=", mkRef(a, loc), mkStr(a, *eqS))); ++report.propagatedPredicates;
          }
        }
      }
    }
    if ((pushL.empty() && pushR.empty()) || derivedNodes >= limits.maxDerivedNodes) return false;
    auto wrapFilter = [&](EClassId ch, std::vector<RexId> &preds) {
      if (preds.empty() || derivedNodes >= limits.maxDerivedNodes) return ch;
      RelENode f; f.kind = RelKind::Filter; f.children = {ch}; f.predicates = std::move(preds); f.query = jn.query;
      ++derivedNodes; return egraph_.addNode(std::move(f));
    };
    const EClassId nl = wrapFilter(lId, pushL), nr = wrapFilter(rId, pushR);
    if ((nl == lId && nr == rId) || derivedNodes >= limits.maxDerivedNodes) return false;
    RelENode nj = jn; nj.children = {nl, nr};
    EClassId repl = egraph_.addNode(std::move(nj)); ++derivedNodes;
    if (rebuildFilter && derivedNodes < limits.maxDerivedNodes) {
      RelENode nf = node; nf.children = {repl}; repl = egraph_.addNode(std::move(nf)); ++derivedNodes;
    }
    if (egraph_.find(repl) != egraph_.find(targetClass)) egraph_.merge(targetClass, repl);
    ++report.rewritesTriggered;
    recordClassTrace(targetClass, "class#" + std::to_string(targetClass) + " transitive predicate pushed into join", report);
    return true;
  };
  if (isInnerJoin) return pushAcrossJoin(classId, node, false);
  bool any = false;
  for (const auto &cn : egraph_.classNodes(egraph_.find(node.children[0])))
    if (cn.kind == RelKind::Join && cn.join == compiler::JoinKind::Inner && cn.children.size() == 2)
      any |= pushAcrossJoin(classId, cn, true);
  return any;
}

void EgglogEngine::checkAggregateAndDistinct(EClassId classId, const RelENode &node,
                                             EgglogFixpointReport &report,
                                             std::size_t &derivedNodes, const EgglogLimits &limits) {
  if (node.kind != RelKind::Aggregate || node.children.size() != 1) return;
  const EClassId childId = egraph_.find(node.children[0]);
  const EgglogClassFacts &cf = factsFor(childId);
  const RelClassData &cd = egraph_.classData(childId);
  const RexArena &a = egraph_.rexArena();
  std::vector<FunctionalDependency> effFds = cf.functionalDeps;
  for (std::size_t c : cf.equivalences.knownColumns())
    if (cf.equivalences.findIntConst(c) || cf.equivalences.findStrConst(c)) effFds.push_back({{}, c});
  for (const auto &kv : cf.columnRanges) { std::int64_t ex = 0; if (kv.second.isExactConstant(ex)) effFds.push_back({{}, kv.first}); }

  if (node.isDistinctAggregate && distinctElimReported_.count(classId) == 0) {
    bool allNonAgg = true; std::vector<std::size_t> keyOrds;
    for (RexId k : node.keys) {
      if (isAggRex(a, k)) { allNonAgg = false; break; }
      if (const auto &kn = a.get(k); kn.kind == RexKind::InputRef) keyOrds.push_back(kn.inputOrdinal);
    }
    bool hasSuperkey = !keyOrds.empty() && !cd.uniqueKeyOrdinals.empty();
    if (hasSuperkey) {
      const auto cl = computeAttributeClosure(keyOrds, effFds);
      for (std::size_t uk : cd.uniqueKeyOrdinals) if (cl.count(uk) == 0) { hasSuperkey = false; break; }
    }
    if (allNonAgg && (cf.isDistinct || cd.isDistinct || hasSuperkey) && (node.outputs.empty() || node.outputs.size() == cd.outputArity)) {
      distinctElimReported_.insert(classId); mutableFacts(classId).isDistinct = true;
      if (derivedNodes < limits.maxDerivedNodes && egraph_.find(classId) != egraph_.find(childId)) egraph_.merge(classId, childId);
      ++report.redundantDistinctsEliminated; ++report.rewritesTriggered;
      recordClassTrace(classId, "class#" + std::to_string(classId) + " redundant DISTINCT eliminated", report);
    }
  }
  std::vector<std::size_t> groupOrds;
  for (RexId k : node.keys) if (!isAggRex(a, k) && a.get(k).kind == RexKind::InputRef) groupOrds.push_back(a.get(k).inputOrdinal);
  if (groupOrds.size() < 2 || effFds.empty()) return;
  std::vector<std::size_t> kept = groupOrds;
  EgglogClassFacts &dst = mutableFacts(classId);
  for (std::size_t idx = groupOrds.size(); idx-- > 0 && kept.size() > 1;) {
    const std::size_t cand = groupOrds[idx]; std::vector<std::size_t> others; bool dropped = false;
    for (std::size_t k : kept) { if (!dropped && k == cand) { dropped = true; continue; } others.push_back(k); }
    if (!others.empty() && computeAttributeClosure(others, effFds).count(cand) > 0) {
      kept = std::move(others);
      if (dst.redundantGroupByKeys.insert(cand).second) {
        ++report.redundantGroupByKeysDetected; ++report.factsDerived;
        recordClassTrace(classId, "class#" + std::to_string(classId) + " redundant GROUP BY key col[" + std::to_string(cand) + "]", report);
      }
    }
  }
}

void EgglogEngine::checkNullSafeMembershipJoin(EClassId classId, const RelENode &node,
                                               EgglogFixpointReport &report) {
  if (nullSafeJoinReported_.count(classId) > 0) return;
  if ((node.kind != RelKind::AntiJoin && node.kind != RelKind::SemiJoin) || node.children.size() != 2) return;
  if (node.predicates.empty() && node.keys.empty()) return;
  const EClassId lId = egraph_.find(node.children[0]), rId = egraph_.find(node.children[1]);
  const std::size_t la = egraph_.classData(lId).outputArity;
  const EgglogClassFacts &lf = factsFor(lId), &rf = factsFor(rId);
  std::unordered_set<std::size_t> refs;
  for (RexId p : node.predicates) collectRefs(egraph_.rexArena(), p, refs);
  for (RexId k : node.keys) collectRefs(egraph_.rexArena(), k, refs);
  if (refs.empty()) return;
  for (std::size_t ord : refs) {
    const bool ok = (la > 0 && ord >= la) ? isNonNull(rf.nonNullOutputs, ord - la) : isNonNull(lf.nonNullOutputs, ord);
    if (!ok) return;
  }
  nullSafeJoinReported_.insert(classId);
  ++report.nullSafeAntiJoinsUnlocked;
  ++report.factsDerived;
  recordClassTrace(classId, "class#" + std::to_string(classId) + " null-safe AntiJoin/SemiJoin unlocked", report);
}

EgglogFixpointReport EgglogEngine::runFixpoint(EClassId root, const EgglogLimits &limits) {
  EgglogFixpointReport report;
  std::size_t derivedNodes = 0;
  if (root == kInvalidEClass || egraph_.rawClassCount() == 0) { report.saturated = true; return report; }
  seedFromEGraphAndCatalog(report);

  for (std::size_t iter = 0; iter < limits.maxIterations; ++iter) {
    report.iterations = iter + 1;
    const std::size_t bFacts = report.factsDerived, bRew = report.rewritesTriggered;
    const std::size_t bEmpty = report.emptyClassesDetected, bProp = report.propagatedPredicates;
    const std::size_t bCls = egraph_.rawClassCount();
    bool factChanged = false;
    std::vector<std::pair<EClassId, EClassId>> emptyMerges;

    for (std::size_t cid = 0; cid < bCls; ++cid) {
      const EClassId cRoot = egraph_.find(static_cast<EClassId>(cid));
      if (cRoot != cid) continue;
      const auto nodes = egraph_.classNodes(cRoot);
      const std::size_t arity = egraph_.classData(cRoot).outputArity;

      for (const auto &n : nodes) {
        if (report.factsDerived < limits.maxFacts) {
          factChanged |= propagateNodeFacts(cRoot, n, report, derivedNodes, limits);
          EgglogClassFacts &f = mutableFacts(cRoot);
          factChanged |= extractPredicateFacts(cRoot, n, f, report, derivedNodes, limits);
          factChanged |= propagateEquivalenceFacts(f, report, cRoot);
        }
        std::vector<bool> coalNN;
        auto addNN = [&](const std::vector<bool> &src, std::size_t off = 0) {
          for (std::size_t i = 0; i < src.size(); ++i) if (src[i]) setNonNull(coalNN, off + i);
        };
        if (n.kind == RelKind::Project && n.children.size() == 1) {
          coalNN = factsFor(n.children[0]).nonNullOutputs;
        } else if (n.kind == RelKind::Filter && n.children.size() == 1) {
          coalNN = factsFor(cRoot).nonNullOutputs;
          addNN(factsFor(n.children[0]).nonNullOutputs);
        } else if (n.kind == RelKind::Join && n.children.size() == 2) {
          const EClassId lId = egraph_.find(n.children[0]), rId = egraph_.find(n.children[1]);
          addNN(factsFor(lId).nonNullOutputs);
          addNN(factsFor(rId).nonNullOutputs, egraph_.classData(lId).outputArity);
        }
        trySimplifyCoalesceOnNode(cRoot, n, coalNN, report, derivedNodes, limits);
        tryPropagateJoinPredicates(cRoot, n, report, derivedNodes, limits);
        checkAggregateAndDistinct(cRoot, n, report, derivedNodes, limits);
        checkNullSafeMembershipJoin(cRoot, n, report);
      }

      if (factsFor(cRoot).isEmpty && emptyReported_.count(cRoot) == 0) {
        emptyReported_.insert(cRoot);
        ++report.emptyClassesDetected;
        if (!nodes.empty()) {
          const EClassId eId = getOrCreateEmptyValues(arity, nodes.front(), derivedNodes, limits);
          if (eId != kInvalidEClass && egraph_.find(eId) != cRoot) {
            emptyMerges.emplace_back(cRoot, eId);
            ++report.rewritesTriggered;
          }
        }
      }
    }

    for (const auto &m : emptyMerges) egraph_.merge(m.first, m.second);
    egraph_.rebuild();
    syncFactsAfterRebuild();
    std::unordered_set<EClassId> remapped;
    for (EClassId id : emptyReported_) remapped.insert(egraph_.find(id));
    emptyReported_ = std::move(remapped);

    if (!factChanged && report.factsDerived == bFacts && report.rewritesTriggered == bRew &&
        report.emptyClassesDetected == bEmpty && report.propagatedPredicates == bProp &&
        egraph_.rawClassCount() == bCls) {
      report.saturated = true;
      break;
    }
  }
  return report;
}

} // namespace quesail::sql::optimizer
