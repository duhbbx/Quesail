// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/smt_arithmetic_solver.hpp"
#include "quesail/sql/compiler/number_parse.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

constexpr std::size_t kMaxDnfBranches = 128;
constexpr double kEpsCmp = 1e-9;

std::string lowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string upperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

bool isWholeNumber(double v) noexcept {
  return std::isfinite(v) && std::fabs(v - std::round(v)) < kEpsCmp;
}

enum class TokKind { Word, Number, String, Symbol, End };

struct Tok {
  TokKind kind = TokKind::End;
  std::string text;
  std::string up;
  double num = 0.0;
};

std::vector<Tok> lexPredicate(std::string_view src) {
  std::vector<Tok> out;
  const std::size_t n = src.size();
  std::size_t i = 0;
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(src[i]);
    if (std::isspace(c)) { ++i; continue; }
    if (c == '\'') {
      std::string val;
      ++i;
      while (i < n) {
        if (src[i] == '\'') {
          if (i + 1 < n && src[i + 1] == '\'') { val.push_back('\''); i += 2; continue; }
          ++i;
          break;
        }
        val.push_back(src[i++]);
      }
      out.push_back(Tok{TokKind::String, val, val, 0.0});
      continue;
    }
    if (c == '"' || c == '`') {
      const char q = src[i++];
      std::string val;
      while (i < n && src[i] != q) val.push_back(src[i++]);
      if (i < n) ++i;
      out.push_back(Tok{TokKind::Word, val, upperAscii(val), 0.0});
      continue;
    }
    if (std::isdigit(c)) {
      const std::size_t start = i;
      while (i < n && (std::isdigit(static_cast<unsigned char>(src[i])) || src[i] == '.')) ++i;
      const std::string txt(src.substr(start, i - start));
      const double v = compiler::parseStrictDouble(txt).value_or(0.0);
      out.push_back(Tok{TokKind::Number, txt, txt, v});
      continue;
    }
    if (std::isalpha(c) || c == '_') {
      const std::size_t start = i;
      while (i < n && (std::isalnum(static_cast<unsigned char>(src[i])) || src[i] == '_' || src[i] == '.')) ++i;
      std::string txt(src.substr(start, i - start));
      const std::size_t dot = txt.rfind('.');
      if (dot != std::string::npos) txt = txt.substr(dot + 1);
      out.push_back(Tok{TokKind::Word, txt, upperAscii(txt), 0.0});
      continue;
    }
    if (i + 1 < n) {
      const std::string_view two = src.substr(i, 2);
      if (two == "<=" || two == ">=" || two == "<>" || two == "!=") {
        out.push_back(Tok{TokKind::Symbol, std::string(two), std::string(two), 0.0});
        i += 2;
        continue;
      }
    }
    const std::string one(1, src[i++]);
    out.push_back(Tok{TokKind::Symbol, one, one, 0.0});
  }
  out.push_back(Tok{TokKind::End, "", "", 0.0});
  return out;
}

// --- AST ---
enum class TriBool : std::uint8_t { False = 0, True = 1, Unknown = 2 };

struct Term;
struct Pred;
using TermPtr = std::shared_ptr<Term>;
using PredPtr = std::shared_ptr<Pred>;

enum class TermKind { ConstNum, ConstStr, ConstNull, Var, Add, Sub, Neg, Case };
struct Term {
  TermKind kind = TermKind::ConstNull;
  double num = 0.0;
  std::string str; // var name or string literal
  TermPtr left, right;
  PredPtr cond;
};

enum class CmpOp { Eq, Ne, Lt, Le, Gt, Ge };
enum class PredKind { BoolConst, And, Or, Not, IsNull, IsNotNull, Cmp };
struct Pred {
  PredKind kind = PredKind::BoolConst;
  TriBool boolVal = TriBool::Unknown;
  CmpOp cmp = CmpOp::Eq;
  TermPtr left, right;
  PredPtr p1, p2;
};

PredPtr makeConst(TriBool v) {
  auto p = std::make_shared<Pred>();
  p->kind = PredKind::BoolConst;
  p->boolVal = v;
  return p;
}
PredPtr makeBin(PredKind k, PredPtr a, PredPtr b) {
  auto p = std::make_shared<Pred>();
  p->kind = k; p->p1 = std::move(a); p->p2 = std::move(b);
  return p;
}
PredPtr makeNot(PredPtr a) {
  auto p = std::make_shared<Pred>();
  p->kind = PredKind::Not; p->p1 = std::move(a);
  return p;
}
PredPtr makeCmp(CmpOp op, TermPtr a, TermPtr b) {
  auto p = std::make_shared<Pred>();
  p->kind = PredKind::Cmp; p->cmp = op; p->left = std::move(a); p->right = std::move(b);
  return p;
}

class PredParser {
public:
  explicit PredParser(const std::vector<Tok> &toks) : toks_(toks) {}

  PredPtr parse() {
    PredPtr p = parseOr();
    if (!p || cur().kind != TokKind::End) { ok_ = false; return nullptr; }
    return p;
  }
  bool ok() const noexcept { return ok_; }

private:
  const Tok &cur() const { return toks_[std::min(pos_, toks_.size() - 1)]; }
  bool atWord(std::string_view up) const { return cur().kind == TokKind::Word && cur().up == up; }
  bool atSym(std::string_view s) const { return cur().kind == TokKind::Symbol && cur().text == s; }
  bool eatWord(std::string_view up) { if (atWord(up)) { ++pos_; return true; } return false; }
  bool eatSym(std::string_view s) { if (atSym(s)) { ++pos_; return true; } return false; }

  PredPtr parseOr() {
    PredPtr left = parseAnd();
    while (ok_ && left && eatWord("OR")) {
      PredPtr right = parseAnd();
      if (!right) { ok_ = false; return nullptr; }
      left = makeBin(PredKind::Or, left, right);
    }
    return left;
  }

  PredPtr parseAnd() {
    PredPtr left = parseNot();
    while (ok_ && left && eatWord("AND")) {
      PredPtr right = parseNot();
      if (!right) { ok_ = false; return nullptr; }
      left = makeBin(PredKind::And, left, right);
    }
    return left;
  }

  PredPtr parseNot() {
    if (eatWord("NOT")) {
      PredPtr inner = parseNot();
      return inner ? makeNot(inner) : nullptr;
    }
    return parseAtom();
  }

  PredPtr parseAtom() {
    if (atSym("(")) {
      const std::size_t saved = pos_;
      ++pos_;
      PredPtr sub = parseOr();
      if (ok_ && sub && eatSym(")")) return sub;
      ok_ = true;
      pos_ = saved;
    }
    if (eatWord("TRUE")) return makeConst(TriBool::True);
    if (eatWord("FALSE")) return makeConst(TriBool::False);

    TermPtr lhs = parseTerm();
    if (!lhs) { ok_ = false; return nullptr; }

    if (eatWord("IS")) {
      const bool neg = eatWord("NOT");
      if (!eatWord("NULL")) { ok_ = false; return nullptr; }
      auto p = std::make_shared<Pred>();
      p->kind = neg ? PredKind::IsNotNull : PredKind::IsNull;
      p->left = lhs;
      return p;
    }

    const bool negated = eatWord("NOT");
    if (eatWord("BETWEEN")) {
      TermPtr lo = parseTerm();
      if (!lo || !eatWord("AND")) { ok_ = false; return nullptr; }
      TermPtr hi = parseTerm();
      if (!hi) { ok_ = false; return nullptr; }
      PredPtr between = makeBin(PredKind::And, makeCmp(CmpOp::Ge, lhs, lo), makeCmp(CmpOp::Le, lhs, hi));
      return negated ? makeNot(between) : between;
    }
    if (eatWord("IN")) {
      if (!eatSym("(")) { ok_ = false; return nullptr; }
      PredPtr acc = nullptr;
      do {
        TermPtr item = parseTerm();
        if (!item) { ok_ = false; return nullptr; }
        PredPtr eq = makeCmp(CmpOp::Eq, lhs, item);
        acc = acc ? makeBin(PredKind::Or, acc, eq) : eq;
      } while (eatSym(","));
      if (!eatSym(")") || !acc) { ok_ = false; return nullptr; }
      return negated ? makeNot(acc) : acc;
    }
    if (negated) { ok_ = false; return nullptr; }

    CmpOp op = CmpOp::Eq;
    if (eatSym("=")) op = CmpOp::Eq;
    else if (eatSym("<>") || eatSym("!=")) op = CmpOp::Ne;
    else if (eatSym("<=")) op = CmpOp::Le;
    else if (eatSym(">=")) op = CmpOp::Ge;
    else if (eatSym("<")) op = CmpOp::Lt;
    else if (eatSym(">")) op = CmpOp::Gt;
    else { ok_ = false; return nullptr; }

    TermPtr rhs = parseTerm();
    if (!rhs) { ok_ = false; return nullptr; }
    return makeCmp(op, lhs, rhs);
  }

  TermPtr parseTerm() {
    TermPtr t = parsePrimaryTerm();
    while (ok_ && t) {
      if (eatSym("+")) {
        TermPtr r = parsePrimaryTerm();
        if (!r) { ok_ = false; return nullptr; }
        auto add = std::make_shared<Term>();
        add->kind = TermKind::Add; add->left = t; add->right = r;
        t = add;
      } else if (eatSym("-")) {
        TermPtr r = parsePrimaryTerm();
        if (!r) { ok_ = false; return nullptr; }
        auto sub = std::make_shared<Term>();
        sub->kind = TermKind::Sub; sub->left = t; sub->right = r;
        t = sub;
      } else {
        break;
      }
    }
    return t;
  }

  TermPtr parsePrimaryTerm() {
    if (eatSym("(")) {
      TermPtr t = parseTerm();
      if (!t || !eatSym(")")) { ok_ = false; return nullptr; }
      return t;
    }
    if (eatSym("-")) {
      TermPtr inner = parsePrimaryTerm();
      if (!inner) { ok_ = false; return nullptr; }
      auto neg = std::make_shared<Term>();
      neg->kind = TermKind::Neg; neg->left = inner;
      return neg;
    }
    if (eatWord("NULL")) {
      auto t = std::make_shared<Term>(); t->kind = TermKind::ConstNull; return t;
    }
    if (eatWord("CASE")) {
      if (!eatWord("WHEN")) { ok_ = false; return nullptr; }
      PredPtr c = parseOr();
      if (!c || !eatWord("THEN")) { ok_ = false; return nullptr; }
      TermPtr thenVal = parseTerm();
      if (!thenVal || !eatWord("ELSE")) { ok_ = false; return nullptr; }
      TermPtr elseVal = parseTerm();
      if (!elseVal || !eatWord("END")) { ok_ = false; return nullptr; }
      auto t = std::make_shared<Term>();
      t->kind = TermKind::Case; t->cond = c; t->left = thenVal; t->right = elseVal;
      return t;
    }
    if (cur().kind == TokKind::Number) {
      auto t = std::make_shared<Term>(); t->kind = TermKind::ConstNum; t->num = cur().num; ++pos_; return t;
    }
    if (cur().kind == TokKind::String) {
      auto t = std::make_shared<Term>(); t->kind = TermKind::ConstStr; t->str = cur().text; ++pos_; return t;
    }
    if (cur().kind == TokKind::Word && cur().up != "AND" && cur().up != "OR" &&
        cur().up != "THEN" && cur().up != "ELSE" && cur().up != "END") {
      auto t = std::make_shared<Term>(); t->kind = TermKind::Var; t->str = lowerAscii(cur().text); ++pos_; return t;
    }
    ok_ = false;
    return nullptr;
  }

  const std::vector<Tok> &toks_;
  std::size_t pos_ = 0;
  bool ok_ = true;
};

// --- Exact 3VL evaluator ---
struct EvalVal {
  bool isNull = false;
  bool isString = false;
  double num = 0.0;
  std::string str;
};

EvalVal evalTerm(const Term &t, const std::map<std::string, SmtModelValue> &env);
TriBool evalPred(const Pred &p, const std::map<std::string, SmtModelValue> &env);

EvalVal evalTerm(const Term &t, const std::map<std::string, SmtModelValue> &env) {
  switch (t.kind) {
  case TermKind::ConstNull: return EvalVal{true, false, 0.0, ""};
  case TermKind::ConstNum: return EvalVal{false, false, t.num, ""};
  case TermKind::ConstStr: return EvalVal{false, true, 0.0, t.str};
  case TermKind::Var: {
    const auto it = env.find(t.str);
    if (it == env.end() || it->second.isNull) return EvalVal{true, false, 0.0, ""};
    if (!it->second.stringValue.empty()) return EvalVal{false, true, 0.0, it->second.stringValue};
    return EvalVal{false, false, it->second.numericValue, ""};
  }
  case TermKind::Neg: {
    const EvalVal v = evalTerm(*t.left, env);
    if (v.isNull) return v;
    return EvalVal{false, false, -v.num, ""};
  }
  case TermKind::Add: {
    const EvalVal a = evalTerm(*t.left, env), b = evalTerm(*t.right, env);
    if (a.isNull || b.isNull) return EvalVal{true, false, 0.0, ""};
    return EvalVal{false, false, a.num + b.num, ""};
  }
  case TermKind::Sub: {
    const EvalVal a = evalTerm(*t.left, env), b = evalTerm(*t.right, env);
    if (a.isNull || b.isNull) return EvalVal{true, false, 0.0, ""};
    return EvalVal{false, false, a.num - b.num, ""};
  }
  case TermKind::Case:
    return evalPred(*t.cond, env) == TriBool::True ? evalTerm(*t.left, env) : evalTerm(*t.right, env);
  }
  return EvalVal{true, false, 0.0, ""};
}

TriBool evalPred(const Pred &p, const std::map<std::string, SmtModelValue> &env) {
  switch (p.kind) {
  case PredKind::BoolConst: return p.boolVal;
  case PredKind::Not: {
    const TriBool v = evalPred(*p.p1, env);
    return v == TriBool::True ? TriBool::False : (v == TriBool::False ? TriBool::True : TriBool::Unknown);
  }
  case PredKind::And: {
    const TriBool a = evalPred(*p.p1, env), b = evalPred(*p.p2, env);
    if (a == TriBool::False || b == TriBool::False) return TriBool::False;
    if (a == TriBool::True && b == TriBool::True) return TriBool::True;
    return TriBool::Unknown;
  }
  case PredKind::Or: {
    const TriBool a = evalPred(*p.p1, env), b = evalPred(*p.p2, env);
    if (a == TriBool::True || b == TriBool::True) return TriBool::True;
    if (a == TriBool::False && b == TriBool::False) return TriBool::False;
    return TriBool::Unknown;
  }
  case PredKind::IsNull:
    return evalTerm(*p.left, env).isNull ? TriBool::True : TriBool::False;
  case PredKind::IsNotNull:
    return evalTerm(*p.left, env).isNull ? TriBool::False : TriBool::True;
  case PredKind::Cmp: {
    const EvalVal a = evalTerm(*p.left, env), b = evalTerm(*p.right, env);
    if (a.isNull || b.isNull) return TriBool::Unknown;
    int cmp = 0;
    if (a.isString || b.isString) {
      cmp = (a.str < b.str) ? -1 : (a.str > b.str ? 1 : 0);
    } else {
      const double d = a.num - b.num;
      cmp = (d < -kEpsCmp) ? -1 : (d > kEpsCmp ? 1 : 0);
    }
    switch (p.cmp) {
    case CmpOp::Eq: return cmp == 0 ? TriBool::True : TriBool::False;
    case CmpOp::Ne: return cmp != 0 ? TriBool::True : TriBool::False;
    case CmpOp::Lt: return cmp < 0 ? TriBool::True : TriBool::False;
    case CmpOp::Le: return cmp <= 0 ? TriBool::True : TriBool::False;
    case CmpOp::Gt: return cmp > 0 ? TriBool::True : TriBool::False;
    case CmpOp::Ge: return cmp >= 0 ? TriBool::True : TriBool::False;
    }
  }
  }
  return TriBool::Unknown;
}

// --- Flatten CASE WHEN into pure boolean guards over comparisons ---
void collectVarsTerm(const Term &t, std::set<std::string> &vars) {
  if (t.kind == TermKind::Var) vars.insert(t.str);
  if (t.left) collectVarsTerm(*t.left, vars);
  if (t.right) collectVarsTerm(*t.right, vars);
  if (t.cond) {
    // Walk predicate below via mutual recursion.
  }
}

void collectVarsPred(const Pred &p, std::set<std::string> &vars) {
  if (p.left) {
    collectVarsTerm(*p.left, vars);
    if (p.left->cond) collectVarsPred(*p.left->cond, vars);
  }
  if (p.right) {
    collectVarsTerm(*p.right, vars);
    if (p.right->cond) collectVarsPred(*p.right->cond, vars);
  }
  if (p.p1) collectVarsPred(*p.p1, vars);
  if (p.p2) collectVarsPred(*p.p2, vars);
}

PredPtr liftCase(const Pred &p) {
  if (p.kind == PredKind::Cmp && p.left && p.left->kind == TermKind::Case) {
    const PredPtr c = liftCase(*p.left->cond);
    const PredPtr tBranch = liftCase(*makeCmp(p.cmp, p.left->left, p.right));
    const PredPtr eBranch = liftCase(*makeCmp(p.cmp, p.left->right, p.right));
    return makeBin(PredKind::Or, makeBin(PredKind::And, c, tBranch), makeBin(PredKind::And, makeNot(c), eBranch));
  }
  if (p.kind == PredKind::Cmp && p.right && p.right->kind == TermKind::Case) {
    const PredPtr c = liftCase(*p.right->cond);
    const PredPtr tBranch = liftCase(*makeCmp(p.cmp, p.left, p.right->left));
    const PredPtr eBranch = liftCase(*makeCmp(p.cmp, p.left, p.right->right));
    return makeBin(PredKind::Or, makeBin(PredKind::And, c, tBranch), makeBin(PredKind::And, makeNot(c), eBranch));
  }
  if (p.kind == PredKind::Not) return makeNot(liftCase(*p.p1));
  if (p.kind == PredKind::And || p.kind == PredKind::Or) return makeBin(p.kind, liftCase(*p.p1), liftCase(*p.p2));
  return std::make_shared<Pred>(p);
}

// --- Linear term extraction: x - y <= c ---
struct LinearForm {
  std::map<std::string, double> coeffs;
  double constant = 0.0;
};

bool extractLinear(const Term &t, LinearForm &out, double sign = 1.0) {
  switch (t.kind) {
  case TermKind::ConstNum: out.constant += sign * t.num; return true;
  case TermKind::Var: out.coeffs[t.str] += sign; return true;
  case TermKind::Neg: return extractLinear(*t.left, out, -sign);
  case TermKind::Add: return extractLinear(*t.left, out, sign) && extractLinear(*t.right, out, sign);
  case TermKind::Sub: return extractLinear(*t.left, out, sign) && extractLinear(*t.right, out, -sign);
  default: return false;
  }
}

struct DiffConstraint {
  std::string x; // empty represents zero node v0
  std::string y; // empty represents zero node v0
  double c = 0.0;
  bool strict = false; // x - y < c if true, else <= c
};

struct Conjunction {
  std::set<std::string> mustNull;
  std::set<std::string> mustNotNull;
  std::vector<DiffConstraint> diffs;
  bool possible = true;
};

struct InfDist {
  double val = 0.0;
  int eps = 0; // infinitesimal coefficient for strict '<'
  bool inf = true;

  bool operator<(const InfDist &o) const noexcept {
    if (inf != o.inf) return !inf;
    if (inf) return false;
    if (std::fabs(val - o.val) > kEpsCmp) return val < o.val;
    return eps < o.eps;
  }
  InfDist add(double c, int e) const noexcept {
    if (inf) return *this;
    return InfDist{val + c, eps + e, false};
  }
};

// Encodes (LHS == True) && (RHS != True) via exact 2-valued truth target.
std::vector<Conjunction> mergeDnfAnd(const std::vector<Conjunction> &a,
                                     const std::vector<Conjunction> &b,
                                     bool &fullyExact) {
  std::vector<Conjunction> res;
  for (const auto &ca : a) {
    for (const auto &cb : b) {
      if (res.size() >= kMaxDnfBranches) { fullyExact = false; return res; }
      Conjunction m = ca;
      for (const auto &v : cb.mustNull) m.mustNull.insert(v);
      for (const auto &v : cb.mustNotNull) m.mustNotNull.insert(v);
      m.diffs.insert(m.diffs.end(), cb.diffs.begin(), cb.diffs.end());
      bool conflict = false;
      for (const auto &v : m.mustNull) {
        if (m.mustNotNull.count(v)) { conflict = true; break; }
      }
      if (!conflict) res.push_back(std::move(m));
    }
  }
  return res;
}

std::vector<Conjunction> branchForDiff(const LinearForm &lf,
                                       bool strict,
                                       const std::set<std::string> &varsInAtom,
                                       const std::map<std::string, SmtVarDecl> &decls,
                                       bool &fullyExact) {
  // Normalize: lhs - rhs <= c (so sum(coeffs * var) <= -constant).
  std::vector<std::pair<std::string, double>> nz;
  for (const auto &kv : lf.coeffs) {
    if (std::fabs(kv.second) > kEpsCmp) nz.push_back(kv);
  }
  Conjunction c;
  for (const auto &v : varsInAtom) c.mustNotNull.insert(v);

  if (nz.empty()) {
    // 0 <= -constant (or <)
    const double rhs = -lf.constant;
    const bool holds = strict ? (0.0 < rhs - kEpsCmp) : (0.0 <= rhs + kEpsCmp);
    return holds ? std::vector<Conjunction>{c} : std::vector<Conjunction>{};
  }
  if (nz.size() == 1) {
    const std::string &v = nz[0].first;
    const double coeff = nz[0].second;
    const double bound = -lf.constant / coeff;
    const bool isInt = decls.count(v) && decls.at(v).domain == SmtDomainKind::Integer;
    if (coeff > 0.0) {
      double cVal = bound;
      bool s = strict;
      if (isInt) {
        if (strict) { cVal = isWholeNumber(bound) ? bound - 1.0 : std::floor(bound); s = false; }
        else { cVal = std::floor(bound + kEpsCmp); }
      }
      c.diffs.push_back(DiffConstraint{v, "", cVal, s});
    } else {
      double cVal = bound;
      bool s = strict;
      if (isInt) {
        if (strict) { cVal = isWholeNumber(bound) ? bound + 1.0 : std::ceil(bound); s = false; }
        else { cVal = std::ceil(bound - kEpsCmp); }
      }
      c.diffs.push_back(DiffConstraint{"", v, -cVal, s});
    }
    return {c};
  }
  if (nz.size() == 2 && std::fabs(std::fabs(nz[0].second) - std::fabs(nz[1].second)) < kEpsCmp &&
      nz[0].second * nz[1].second < 0.0) {
    const double scale = std::fabs(nz[0].second);
    const std::string &x = nz[0].second > 0.0 ? nz[0].first : nz[1].first;
    const std::string &y = nz[0].second > 0.0 ? nz[1].first : nz[0].first;
    double rhs = -lf.constant / scale;
    bool s = strict;
    const bool bothInt = (decls.count(x) && decls.at(x).domain == SmtDomainKind::Integer) &&
                         (decls.count(y) && decls.at(y).domain == SmtDomainKind::Integer);
    if (bothInt) {
      if (strict) { rhs = isWholeNumber(rhs) ? rhs - 1.0 : std::floor(rhs); s = false; }
      else { rhs = std::floor(rhs + kEpsCmp); }
    }
    c.diffs.push_back(DiffConstraint{x, y, rhs, s});
    return {c};
  }
  fullyExact = false;
  return {c};
}

// Builds DNF of conjunctions where eval(p) == target.
std::vector<Conjunction> dnfForTarget(const Pred &p,
                                      TriBool target,
                                      const std::map<std::string, SmtVarDecl> &decls,
                                      bool &fullyExact) {
  auto allTrue = [] { return std::vector<Conjunction>{Conjunction{}}; };
  auto empty = [] { return std::vector<Conjunction>{}; };

  switch (p.kind) {
  case PredKind::BoolConst:
    return p.boolVal == target ? allTrue() : empty();
  case PredKind::Not: {
    const TriBool subTarget =
        target == TriBool::True ? TriBool::False : (target == TriBool::False ? TriBool::True : TriBool::Unknown);
    return dnfForTarget(*p.p1, subTarget, decls, fullyExact);
  }
  case PredKind::And: {
    if (target == TriBool::True) {
      return mergeDnfAnd(dnfForTarget(*p.p1, TriBool::True, decls, fullyExact),
                         dnfForTarget(*p.p2, TriBool::True, decls, fullyExact), fullyExact);
    }
    if (target == TriBool::False) {
      auto a = dnfForTarget(*p.p1, TriBool::False, decls, fullyExact);
      auto b = dnfForTarget(*p.p2, TriBool::False, decls, fullyExact);
      a.insert(a.end(), b.begin(), b.end());
      return a;
    }
    // Unknown: (U & !F) | (!F & U)
    auto a1 = mergeDnfAnd(dnfForTarget(*p.p1, TriBool::Unknown, decls, fullyExact),
                          dnfForTarget(*p.p2, TriBool::True, decls, fullyExact), fullyExact);
    auto a2 = mergeDnfAnd(dnfForTarget(*p.p1, TriBool::True, decls, fullyExact),
                          dnfForTarget(*p.p2, TriBool::Unknown, decls, fullyExact), fullyExact);
    auto a3 = mergeDnfAnd(dnfForTarget(*p.p1, TriBool::Unknown, decls, fullyExact),
                          dnfForTarget(*p.p2, TriBool::Unknown, decls, fullyExact), fullyExact);
    a1.insert(a1.end(), a2.begin(), a2.end());
    a1.insert(a1.end(), a3.begin(), a3.end());
    return a1;
  }
  case PredKind::Or: {
    if (target == TriBool::False) {
      return mergeDnfAnd(dnfForTarget(*p.p1, TriBool::False, decls, fullyExact),
                         dnfForTarget(*p.p2, TriBool::False, decls, fullyExact), fullyExact);
    }
    if (target == TriBool::True) {
      auto a = dnfForTarget(*p.p1, TriBool::True, decls, fullyExact);
      auto b = dnfForTarget(*p.p2, TriBool::True, decls, fullyExact);
      a.insert(a.end(), b.begin(), b.end());
      return a;
    }
    auto a1 = mergeDnfAnd(dnfForTarget(*p.p1, TriBool::Unknown, decls, fullyExact),
                          dnfForTarget(*p.p2, TriBool::False, decls, fullyExact), fullyExact);
    auto a2 = mergeDnfAnd(dnfForTarget(*p.p1, TriBool::False, decls, fullyExact),
                          dnfForTarget(*p.p2, TriBool::Unknown, decls, fullyExact), fullyExact);
    auto a3 = mergeDnfAnd(dnfForTarget(*p.p1, TriBool::Unknown, decls, fullyExact),
                          dnfForTarget(*p.p2, TriBool::Unknown, decls, fullyExact), fullyExact);
    a1.insert(a1.end(), a2.begin(), a2.end());
    a1.insert(a1.end(), a3.begin(), a3.end());
    return a1;
  }
  case PredKind::IsNull:
  case PredKind::IsNotNull: {
    if (target == TriBool::Unknown) return empty();
    if (!p.left || p.left->kind != TermKind::Var) { fullyExact = false; return allTrue(); }
    const std::string &v = p.left->str;
    const bool wantNull = (p.kind == PredKind::IsNull) == (target == TriBool::True);
    if (wantNull && decls.count(v) && !decls.at(v).nullable) return empty();
    Conjunction c;
    if (wantNull) c.mustNull.insert(v);
    else c.mustNotNull.insert(v);
    return {c};
  }
  case PredKind::Cmp: {
    std::set<std::string> vars;
    if (p.left) collectVarsTerm(*p.left, vars);
    if (p.right) collectVarsTerm(*p.right, vars);
    const bool hasNullConst = (p.left && p.left->kind == TermKind::ConstNull) ||
                              (p.right && p.right->kind == TermKind::ConstNull);
    if (target == TriBool::Unknown) {
      if (hasNullConst) return allTrue();
      std::vector<Conjunction> res;
      for (const auto &v : vars) {
        if (decls.count(v) && !decls.at(v).nullable) continue;
        Conjunction c; c.mustNull.insert(v);
        res.push_back(std::move(c));
      }
      return res;
    }
    if (hasNullConst) return empty();

    LinearForm l, r;
    if (!p.left || !p.right || !extractLinear(*p.left, l, 1.0) || !extractLinear(*p.right, r, 1.0)) {
      fullyExact = false;
      return allTrue();
    }
    // diff = l - r
    LinearForm diff = l;
    for (const auto &kv : r.coeffs) diff.coeffs[kv.first] -= kv.second;
    diff.constant -= r.constant;

    LinearForm negDiff;
    for (const auto &kv : diff.coeffs) negDiff.coeffs[kv.first] = -kv.second;
    negDiff.constant = -diff.constant;

    CmpOp eff = p.cmp;
    if (target == TriBool::False) {
      switch (p.cmp) {
      case CmpOp::Eq: eff = CmpOp::Ne; break;
      case CmpOp::Ne: eff = CmpOp::Eq; break;
      case CmpOp::Lt: eff = CmpOp::Ge; break;
      case CmpOp::Le: eff = CmpOp::Gt; break;
      case CmpOp::Gt: eff = CmpOp::Le; break;
      case CmpOp::Ge: eff = CmpOp::Lt; break;
      }
    }
    switch (eff) {
    case CmpOp::Le: return branchForDiff(diff, false, vars, decls, fullyExact);
    case CmpOp::Lt: return branchForDiff(diff, true, vars, decls, fullyExact);
    case CmpOp::Ge: return branchForDiff(negDiff, false, vars, decls, fullyExact);
    case CmpOp::Gt: return branchForDiff(negDiff, true, vars, decls, fullyExact);
    case CmpOp::Eq:
      return mergeDnfAnd(branchForDiff(diff, false, vars, decls, fullyExact),
                         branchForDiff(negDiff, false, vars, decls, fullyExact), fullyExact);
    case CmpOp::Ne: {
      auto lt = branchForDiff(diff, true, vars, decls, fullyExact);
      auto gt = branchForDiff(negDiff, true, vars, decls, fullyExact);
      lt.insert(lt.end(), gt.begin(), gt.end());
      return lt;
    }
    }
  }
  }
  fullyExact = false;
  return allTrue();
}

bool solveConjunction(const Conjunction &conj,
                      const std::map<std::string, SmtVarDecl> &decls,
                      std::map<std::string, SmtModelValue> &modelOut) {
  for (const auto &v : conj.mustNull) {
    if (conj.mustNotNull.count(v)) return false;
    if (decls.count(v) && !decls.at(v).nullable) return false;
  }

  std::vector<std::string> nodes{""}; // index 0 = v0 (zero node)
  std::map<std::string, int> nodeId{{"", 0}};
  auto getId = [&](const std::string &name) {
    auto it = nodeId.find(name);
    if (it != nodeId.end()) return it->second;
    const int id = static_cast<int>(nodes.size());
    nodes.push_back(name);
    nodeId.emplace(name, id);
    return id;
  };
  for (const auto &v : conj.mustNotNull) (void)getId(v);
  for (const auto &d : conj.diffs) { (void)getId(d.x); (void)getId(d.y); }

  struct Edge { int from; int to; double w; int eps; };
  std::vector<Edge> edges;
  // Constraint x - y <= c  ==>  dist[x] <= dist[y] + c  ==>  edge y -> x weight c
  for (const auto &d : conj.diffs) {
    edges.push_back(Edge{getId(d.y), getId(d.x), d.c, d.strict ? -1 : 0});
  }
  // Ensure reachability from v0 with zero-weight guard edges to detect all cycles.
  const int n = static_cast<int>(nodes.size());
  for (int i = 1; i < n; ++i) edges.push_back(Edge{0, i, 1e9, 0});

  std::vector<InfDist> dist(n);
  dist[0] = InfDist{0.0, 0, false};
  for (int iter = 0; iter < n - 1; ++iter) {
    bool changed = false;
    for (const auto &e : edges) {
      if (dist[e.from].inf) continue;
      const InfDist cand = dist[e.from].add(e.w, e.eps);
      if (cand < dist[e.to]) { dist[e.to] = cand; changed = true; }
    }
    if (!changed) break;
  }
  for (const auto &e : edges) {
    if (!dist[e.from].inf && dist[e.from].add(e.w, e.eps) < dist[e.to]) {
      return false; // negative cycle => UNSAT
    }
  }

  // Extract concrete numeric model. Choose small delta for strict Real bounds.
  double delta = 0.5;
  for (int pass = 0; pass < 8; ++pass) {
    bool ok = true;
    for (const auto &d : conj.diffs) {
      const int ix = getId(d.x), iy = getId(d.y);
      const double xv = (ix == 0) ? 0.0 : dist[ix].val + dist[ix].eps * delta;
      const double yv = (iy == 0) ? 0.0 : dist[iy].val + dist[iy].eps * delta;
      if (d.strict ? !(xv - yv < d.c - 1e-12) : !(xv - yv <= d.c + 1e-9)) {
        ok = false; break;
      }
    }
    if (ok) break;
    delta *= 0.25;
  }

  modelOut.clear();
  for (const auto &kv : decls) {
    SmtModelValue mv;
    if (conj.mustNull.count(kv.first)) {
      mv.isNull = true;
    } else if (nodeId.count(kv.first)) {
      const int id = nodeId[kv.first];
      double val = (id == 0) ? 0.0 : dist[id].val + dist[id].eps * delta;
      if (kv.second.domain == SmtDomainKind::Integer) {
        val = std::round(val);
        mv.isInteger = true;
      }
      mv.numericValue = val;
    } else {
      mv.numericValue = 0.0;
      mv.isInteger = (kv.second.domain == SmtDomainKind::Integer);
    }
    modelOut.emplace(kv.first, mv);
  }
  for (const auto &v : conj.mustNull) {
    SmtModelValue mv; mv.isNull = true;
    modelOut[v] = mv;
  }
  return true;
}

bool findCounterexample(const Pred &lhs,
                        const Pred &rhs,
                        const std::vector<Conjunction> &branches,
                        const std::map<std::string, SmtVarDecl> &decls,
                        SmtEquivalenceResult &out) {
  for (const auto &c : branches) {
    std::map<std::string, SmtModelValue> model;
    if (!solveConjunction(c, decls, model)) continue;
    const bool lTrue = (evalPred(lhs, model) == TriBool::True);
    const bool rTrue = (evalPred(rhs, model) == TriBool::True);
    if (lTrue != rTrue) {
      out.status = SmtStatus::ProvenNotEquivalent;
      out.lhsEvalTrue = lTrue;
      out.rhsEvalTrue = rTrue;
      for (const auto &kv : model) out.witnessAssignment.push_back(kv);
      std::ostringstream os;
      os << "Verified separating assignment: ";
      for (std::size_t i = 0; i < out.witnessAssignment.size(); ++i) {
        if (i > 0) os << ", ";
        os << out.witnessAssignment[i].first << "=";
        const auto &mv = out.witnessAssignment[i].second;
        if (mv.isNull) os << "NULL";
        else if (mv.isInteger) os << static_cast<std::int64_t>(std::llround(mv.numericValue));
        else os << mv.numericValue;
      }
      os << " (LHS=" << (lTrue ? "TRUE" : "FALSE/UNKNOWN")
         << ", RHS=" << (rTrue ? "TRUE" : "FALSE/UNKNOWN") << ").";
      out.explanation = os.str();
      return true;
    }
  }
  return false;
}

} // namespace

SmtEquivalenceResult checkPredicateEquivalenceSmt(
    std::string_view lhsWhereSql,
    std::string_view rhsWhereSql,
    const std::vector<SmtVarDecl> &vars) {
  SmtEquivalenceResult res;
  const auto lToks = lexPredicate(lhsWhereSql);
  const auto rToks = lexPredicate(rhsWhereSql);
  PredParser lp(lToks), rp(rToks);
  PredPtr lhsRaw = lp.parse();
  PredPtr rhsRaw = rp.parse();
  if (!lp.ok() || !rp.ok() || !lhsRaw || !rhsRaw) {
    res.status = SmtStatus::Unknown;
    res.explanation = "Predicate syntax outside supported LIA/LRA/3VL SMT fragment.";
    return res;
  }
  PredPtr lhs = liftCase(*lhsRaw);
  PredPtr rhs = liftCase(*rhsRaw);

  std::map<std::string, SmtVarDecl> decls;
  for (const auto &vd : vars) decls[lowerAscii(vd.name)] = vd;
  std::set<std::string> seenVars;
  collectVarsPred(*lhs, seenVars);
  collectVarsPred(*rhs, seenVars);
  for (const auto &vn : seenVars) {
    if (!decls.count(vn)) decls[vn] = SmtVarDecl{vn, SmtDomainKind::Real, true};
  }

  bool exact1 = true, exact2 = true;
  // Direction 1: LHS == True && (RHS == False || RHS == Unknown)
  auto lTrue = dnfForTarget(*lhs, TriBool::True, decls, exact1);
  auto rFalse = dnfForTarget(*rhs, TriBool::False, decls, exact1);
  auto rUnk = dnfForTarget(*rhs, TriBool::Unknown, decls, exact1);
  rFalse.insert(rFalse.end(), rUnk.begin(), rUnk.end());
  auto d1 = mergeDnfAnd(lTrue, rFalse, exact1);
  if (findCounterexample(*lhs, *rhs, d1, decls, res)) return res;

  // Direction 2: RHS == True && (LHS == False || LHS == Unknown)
  auto rTrue = dnfForTarget(*rhs, TriBool::True, decls, exact2);
  auto lFalse = dnfForTarget(*lhs, TriBool::False, decls, exact2);
  auto lUnk = dnfForTarget(*lhs, TriBool::Unknown, decls, exact2);
  lFalse.insert(lFalse.end(), lUnk.begin(), lUnk.end());
  auto d2 = mergeDnfAnd(rTrue, lFalse, exact2);
  if (findCounterexample(*lhs, *rhs, d2, decls, res)) return res;

  if (exact1 && exact2) {
    res.status = SmtStatus::ProvenEquivalent;
    res.explanation = "All separating LIA/LRA/3VL branches are UNSAT (negative cycle or null conflict).";
  } else {
    res.status = SmtStatus::Unknown;
    res.explanation = "DNF budget or unsupported non-difference predicate prevented complete proof.";
  }
  return res;
}

bool isPredicateUnsatisfiableSmt(
    std::string_view whereSql,
    const std::vector<SmtVarDecl> &vars) {
  const auto res = checkPredicateEquivalenceSmt(whereSql, "1 = 0", vars);
  return res.status == SmtStatus::ProvenEquivalent;
}

} // namespace quesail::sql::optimizer
