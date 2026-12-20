// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ast_stmt_root.hpp"
#include "quesail/sql/compiler/cold_optional.hpp"

#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using quesail::sql::compiler::ColdOptional;
using quesail::sql::compiler::DdlSyntax;
using quesail::sql::compiler::Expr;
using quesail::sql::compiler::ModelDdl;
using quesail::sql::compiler::Statement;

static_assert(sizeof(ColdOptional<int>) == sizeof(void *),
              "ColdOptional<int> must be pointer-sized");
static_assert(sizeof(ColdOptional<std::string>) == sizeof(void *),
              "ColdOptional<std::string> must be pointer-sized");
#if defined(_LIBCPP_VERSION)
constexpr std::size_t kMaxDdlBytes = 2500;
constexpr std::size_t kMaxStatementBytes = 2850;
constexpr std::size_t kMaxExprBytes = 560;
#else
// libstdc++ and MSVC std::string are 32B (vs 24B on libc++), adding ~8B per inline string field.
constexpr std::size_t kMaxDdlBytes = 2700;
constexpr std::size_t kMaxStatementBytes = 3000;
constexpr std::size_t kMaxExprBytes = 600;
#endif
static_assert(sizeof(DdlSyntax) < kMaxDdlBytes, "DdlSyntax exceeded ABI size budget");
static_assert(sizeof(ModelDdl) < kMaxDdlBytes, "ModelDdl exceeded ABI size budget");
// Note: Statement holds 72 std::shared_ptr (1152B), 30 std::vector (720B), and
// 61 IndirectOptional (488B); reaching <1400B requires boxing those fields
// (breaking direct field access in unowned src/sql/compiler/*.cpp).
static_assert(sizeof(Statement) < kMaxStatementBytes, "Statement exceeded ABI size budget");
// Note: Expr holds 20 std::shared_ptr (320B) plus core inline fields; reaching
// <450B requires boxing those shared_ptr fields into a cold side struct.
static_assert(sizeof(Expr) < kMaxExprBytes, "Expr exceeded ABI size budget");

namespace {

void check(bool condition, const char *message, int line) {
  if (!condition) {
    std::cerr << "FAIL line " << line << ": " << message << '\n';
    std::exit(1);
  }
}

#define CHECK(cond) check((cond), #cond, __LINE__)

struct Payload {
  int id = 0;
  std::string text;
  std::vector<int> values;

  bool operator==(const Payload &other) const {
    return id == other.id && text == other.text && values == other.values;
  }
  bool operator!=(const Payload &other) const { return !(*this == other); }
};

void testDefaultAndNullopt() {
  ColdOptional<Payload> empty;
  CHECK(!empty);
  CHECK(!empty.has_value());
  CHECK(empty == std::nullopt);
  CHECK(std::nullopt == empty);
  CHECK(!(empty != std::nullopt));
  CHECK(!(std::nullopt != empty));

  ColdOptional<Payload> fromNullopt(std::nullopt);
  CHECK(!fromNullopt.has_value());
  CHECK(empty == fromNullopt);
  CHECK(!(empty != fromNullopt));

  bool threwConst = false;
  try {
    const auto &cEmpty = empty;
    (void)cEmpty.value();
  } catch (const std::bad_optional_access &) {
    threwConst = true;
  }
  CHECK(threwConst);

  bool threwMut = false;
  try {
    (void)empty.value();
  } catch (const std::bad_optional_access &) {
    threwMut = true;
  }
  CHECK(threwMut);

  bool threwRvalue = false;
  try {
    (void)std::move(empty).value();
  } catch (const std::bad_optional_access &) {
    threwRvalue = true;
  }
  CHECK(threwRvalue);

  bool threwConstRvalue = false;
  try {
    const ColdOptional<Payload> cEmpty2;
    (void)std::move(cEmpty2).value();
  } catch (const std::bad_optional_access &) {
    threwConstRvalue = true;
  }
  CHECK(threwConstRvalue);

  Payload fallback{99, "fallback", {1, 2}};
  CHECK(empty.value_or(fallback) == fallback);
  CHECK(std::move(empty).value_or(fallback) == fallback);
}

void testCopyMoveAndReuse() {
  Payload original{7, "alpha", {10, 20}};
  ColdOptional<Payload> a(original);
  CHECK(a.has_value());
  CHECK(static_cast<bool>(a));
  CHECK(a != std::nullopt);
  CHECK(a == original);
  CHECK(original == a);
  CHECK(!(a != original));
  CHECK(!(original != a));
  CHECK(a->id == 7);
  CHECK((*a).text == "alpha");
  CHECK(a.value().values.size() == 2);

  // Deep copy isolation via copy constructor.
  ColdOptional<Payload> b(a);
  CHECK(b == a);
  CHECK(&(*b) != &(*a));
  b->text = "beta";
  b->values.push_back(30);
  CHECK(a->text == "alpha");
  CHECK(a->values.size() == 2);
  CHECK(b != a);

  // Copy assignment reuses existing heap allocation when both are engaged.
  Payload *const bAddrBefore = b.operator->();
  b = a;
  CHECK(b.operator->() == bAddrBefore);
  CHECK(b == a);

  // Self-assignment (engaged and empty).
  auto &selfRef = b;
  b = selfRef;
  CHECK(b == a);
  CHECK(b.operator->() == bAddrBefore);

  ColdOptional<Payload> emptySelf;
  auto &emptyRef = emptySelf;
  emptySelf = emptyRef;
  CHECK(!emptySelf.has_value());

  // Copy assignment from empty resets destination.
  b = emptySelf;
  CHECK(!b.has_value());

  // Copy assignment into empty allocates a fresh copy.
  b = a;
  CHECK(b.has_value());
  CHECK(b == a);
  CHECK(&(*b) != &(*a));

  // Move constructor and move assignment.
  Payload *const aAddr = a.operator->();
  ColdOptional<Payload> moved(std::move(a));
  CHECK(!a.has_value());
  CHECK(moved.operator->() == aAddr);
  CHECK(moved->id == 7);

  ColdOptional<Payload> moveAssigned;
  moveAssigned = std::move(moved);
  CHECK(!moved.has_value());
  CHECK(moveAssigned.operator->() == aAddr);
  CHECK(moveAssigned.value_or(Payload{0, "", {}}) == original);
}

void testConversionsEmplaceResetAndSwap() {
  // Converting construction and assignment from U&&.
  ColdOptional<std::string> text("hello");
  CHECK(text.has_value());
  CHECK(*text == "hello");
  CHECK(text == std::string("hello"));

  std::string *const textAddr = text.operator->();
  text = "world";
  CHECK(text.operator->() == textAddr);
  CHECK(*text == "world");

  // in_place construction.
  ColdOptional<std::string> inPlace(std::in_place, 4, 'x');
  CHECK(*inPlace == "xxxx");

  // Interop with std::optional<T>.
  std::optional<std::string> stdOpt = text;
  CHECK(stdOpt.has_value() && *stdOpt == "world");
  CHECK(text == stdOpt);
  CHECK(stdOpt == text);
  CHECK(!(text != stdOpt));
  CHECK(!(stdOpt != text));

  stdOpt = "updated";
  CHECK(text != stdOpt);
  text = stdOpt;
  CHECK(*text == "updated");
  text = std::optional<std::string>{std::nullopt};
  CHECK(!text.has_value());

  // emplace and reset.
  std::string &emplaced = text.emplace("fresh");
  CHECK(&emplaced == text.operator->());
  CHECK(*text == "fresh");

  text.reset();
  CHECK(!text.has_value());
  text = "again";
  text = std::nullopt;
  CHECK(!text.has_value());

  // value() and operator* rvalue overloads.
  ColdOptional<std::string> rval("move-me");
  std::string extracted = std::move(rval).value();
  CHECK(extracted == "move-me");

  ColdOptional<std::string> rval2("star-move");
  std::string extracted2 = *std::move(rval2);
  CHECK(extracted2 == "star-move");

  // swap (member and ADL).
  ColdOptional<std::string> s1("one");
  ColdOptional<std::string> s2("two");
  std::string *const p1 = s1.operator->();
  std::string *const p2 = s2.operator->();
  s1.swap(s2);
  CHECK(s1.operator->() == p2 && *s1 == "two");
  CHECK(s2.operator->() == p1 && *s2 == "one");
  using std::swap;
  swap(s1, s2);
  CHECK(s1.operator->() == p1 && *s1 == "one");
  CHECK(s2.operator->() == p2 && *s2 == "two");

  // value_or rvalue overload.
  ColdOptional<std::string> vo("kept");
  CHECK(std::move(vo).value_or("fallback") == "kept");
}

} // namespace

int main() {
  std::cout << "sizeof(ColdOptional<int>) = " << sizeof(ColdOptional<int>) << '\n'
            << "sizeof(Expr) = " << sizeof(Expr) << '\n'
            << "sizeof(Statement) = " << sizeof(Statement) << '\n'
            << "sizeof(DdlSyntax) = " << sizeof(DdlSyntax) << '\n'
            << "sizeof(ModelDdl) = " << sizeof(ModelDdl) << '\n';

  testDefaultAndNullopt();
  testCopyMoveAndReuse();
  testConversionsEmplaceResetAndSwap();
  return 0;
}
