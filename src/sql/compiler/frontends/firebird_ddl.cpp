#include "frontends_mysql.hpp"
#include "frontends_embedded.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
namespace {

bool isFirebirdRoutineWord(std::string_view word) {
  return word == "PROCEDURE" || word == "FUNCTION" || word == "TRIGGER" || word == "PACKAGE";
}

} // namespace

std::optional<ModelStatement> FirebirdParser::dialectStatement() {
  const auto indexDir = [&](std::size_t off) {
    return at("ASC", off) || at("ASCENDING", off) || at("DESC", off) || at("DESCENDING", off);
  };
  const auto skipSimple = [&] {
    while (current().kind != TokenKind::End && !at(";")) take();
  };
  const auto skipCompoundOrSimple = [&] {
    int depth = 0;
    bool seenBegin = false;
    while (current().kind != TokenKind::End) {
      if (!seenBegin && at(";")) break;
      if (at("BEGIN") || at("CASE")) {
        if (at("BEGIN")) seenBegin = true;
        ++depth;
        take();
        continue;
      }
      if (at("END") && depth > 0) {
        --depth;
        take();
        if (seenBegin && depth == 0) break;
        continue;
      }
      take();
    }
  };
  const auto adminDdl = [&](std::size_t begin, DialectDdlVerb verb, DialectObjectKind kind, std::string keyword) {
    ModelStatement stmt;
    stmt.kind = StatementKind::DialectAdminDdl;
    ModelDialectAdminDdl ast;
    ast.verb = verb;
    ast.objectKind = kind;
    ast.objectKeyword = std::move(keyword);
    ast.origin = {begin, previous().range.end};
    stmt.origin = ast.origin;
    if (cstRecorder_ && ast.origin.end > ast.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::DialectAdminDdlStatement, ast.origin);
    stmt.setExt<ModelDialectAdminDdl>(std::move(ast));
    return stmt;
  };

  if (at("SET") && at("TERM", 1)) {
    const auto begin = take().range.begin;
    take(); // TERM
    if (current().kind == TokenKind::End) fail("SET TERM requires a delimiter token");
    skipSimple();
    return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Unknown, "TERM");
  }

  if (at("SET") && at("GENERATOR", 1)) {
    const auto begin = take().range.begin;
    take(); // GENERATOR
    (void)referencedName(NameCompletionKind::Sequence);
    expect("TO");
    (void)expression();
    return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Unknown, "GENERATOR");
  }

  if (at("SET") && at("STATISTICS", 1) && at("INDEX", 2)) {
    const auto begin = take().range.begin;
    take(); // STATISTICS
    take(); // INDEX
    (void)referencedName(NameCompletionKind::None);
    return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Index, "STATISTICS INDEX");
  }

  if (at("GRANT") || at("REVOKE")) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectGrantStatement, current().range.begin);
    return DialectAstParser::parseGrantRevoke(*this);
  }

  if (at("COMMENT") && at("ON", 1)) {
    const auto begin = take().range.begin;
    take(); // ON
    std::string obj = current().kind == TokenKind::Word ? asciiUpper(current().value) : "OBJECT";
    if (current().kind != TokenKind::End) take();
    if (obj == "CHARACTER" && at("SET")) take();
    (void)referencedName(NameCompletionKind::None);
    expect("IS");
    if (current().kind != TokenKind::String && !at("NULL"))
      fail("COMMENT requires a literal string or NULL");
    take();
    return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Unknown, "COMMENT " + obj);
  }

  if (at("EXECUTE") && at("BLOCK", 1)) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::RoutineBlockStatement, current().range.begin);
    return DialectAstParser::parseRoutineBlock(*this, false);
  }

  if (at("CREATE")) {
    const bool orAlter = at("OR", 1) && at("ALTER", 2);
    const std::size_t off = orAlter ? 3 : 1;
    if (at("DOMAIN", off)) {
      const auto begin = take().range.begin;
      if (orAlter) { take(); take(); }
      take(); // DOMAIN
      (void)referencedName(NameCompletionKind::None);
      eat("AS");
      (void)typeSpec();
      while (current().kind != TokenKind::End && !at(";")) {
        if (eat("SUB_TYPE")) {
          if (eat("-")) {
            if (current().kind != TokenKind::Number) fail("expected Firebird BLOB SUB_TYPE number");
          } else if (current().kind != TokenKind::Word && current().kind != TokenKind::Number) {
            fail("expected Firebird BLOB SUB_TYPE value");
          }
          take();
        } else if (eat("SEGMENT")) {
          expect("SIZE");
          if (current().kind != TokenKind::Number) fail("Firebird SEGMENT SIZE expects an integer");
          take();
        } else if (eat("CHARACTER")) {
          expect("SET");
          take();
        } else if (eat("CHARSET")) {
          take();
        } else if (eat("DEFAULT")) {
          (void)expression();
        } else if (eat("NOT")) {
          expect("NULL");
        } else if (eat("CHECK")) {
          expect("(");
          int depth = 1;
          while (current().kind != TokenKind::End && depth > 0) {
            if (at("(")) ++depth;
            else if (at(")")) --depth;
            if (depth > 0) take();
          }
          expect(")");
        } else if (eat("COLLATE")) {
          (void)referencedName(NameCompletionKind::None);
        } else {
          break;
        }
      }
      return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Domain, "DOMAIN");
    }
    if (at("EXCEPTION", off)) {
      const auto begin = take().range.begin;
      if (orAlter) { take(); take(); }
      take(); // EXCEPTION
      (void)referencedName(NameCompletionKind::None);
      if (current().kind != TokenKind::String) fail("Firebird EXCEPTION requires a message literal");
      take();
      return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Unknown, "EXCEPTION");
    }
    if (at("GENERATOR", off)) {
      const auto begin = take().range.begin;
      if (orAlter) { take(); take(); }
      take(); // GENERATOR
      (void)referencedName(NameCompletionKind::Sequence);
      return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Unknown, "GENERATOR");
    }
    if (at("ROLE", off)) {
      const auto begin = take().range.begin;
      take(); // ROLE
      (void)referencedName(NameCompletionKind::None);
      skipSimple();
      return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Role, "ROLE");
    }
    if ((at("UNIQUE", off) && indexDir(off + 1) && at("INDEX", off + 2)) ||
        (indexDir(off) && at("INDEX", off + 1))) {
      const auto begin = take().range.begin;
      skipSimple();
      return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Index, "INDEX");
    }
    const std::size_t idxOff = at("UNIQUE", off) ? off + 1 : off;
    if (at("INDEX", idxOff)) {
      for (std::size_t scan = idxOff + 1; cursor_ + scan < tokens_.size(); ++scan) {
        if (at(";", scan) || at("(", scan)) break;
        if (at("COMPUTED", scan)) {
          const auto begin = take().range.begin;
          skipSimple();
          return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Index, "INDEX");
        }
      }
    }
    if (at("PACKAGE", off)) {
      const auto begin = take().range.begin;
      skipCompoundOrSimple();
      return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Unknown, "PACKAGE");
    }
    if (orAlter && cursor_ + off < tokens_.size()) {
      const auto word = asciiUpper(tokens_[cursor_ + off].value);
      if (word == "VIEW" || isFirebirdRoutineWord(word)) {
        const auto begin = take().range.begin;
        if (word == "VIEW") skipSimple();
        else skipCompoundOrSimple();
        return adminDdl(begin, DialectDdlVerb::Create,
                        word == "VIEW" ? DialectObjectKind::View : DialectObjectKind::Unknown, word);
      }
    }
    if (at("PROCEDURE", off) || at("FUNCTION", off) || at("TRIGGER", off)) {
      const auto word = asciiUpper(tokens_[cursor_ + off].value);
      const auto begin = take().range.begin;
      skipCompoundOrSimple();
      return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Unknown, word);
    }
  }

  if (at("RECREATE")) {
    const auto begin = take().range.begin;
    const auto obj = current().kind == TokenKind::Word ? asciiUpper(current().value) : "OBJECT";
    if (isFirebirdRoutineWord(obj)) skipCompoundOrSimple();
    else skipSimple();
    return adminDdl(begin, DialectDdlVerb::Create, DialectObjectKind::Unknown, "RECREATE " + obj);
  }

  if (at("ALTER")) {
    if (at("DOMAIN", 1)) {
      const auto begin = take().range.begin;
      take(); // DOMAIN
      (void)referencedName(NameCompletionKind::None);
      skipSimple();
      return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Domain, "DOMAIN");
    }
    if (at("EXCEPTION", 1)) {
      const auto begin = take().range.begin;
      take(); // EXCEPTION
      (void)referencedName(NameCompletionKind::None);
      if (current().kind != TokenKind::String) fail("ALTER EXCEPTION requires a message literal");
      take();
      return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Unknown, "EXCEPTION");
    }
    if (at("ROLE", 1)) {
      const auto begin = take().range.begin;
      take(); // ROLE
      skipSimple();
      return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Role, "ROLE");
    }
    if (at("INDEX", 1)) {
      const auto begin = take().range.begin;
      take(); // INDEX
      (void)referencedName(NameCompletionKind::None);
      if (!eat("ACTIVE") && !eat("INACTIVE"))
        fail("ALTER INDEX expects ACTIVE or INACTIVE");
      return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Index, "INDEX");
    }
    if (at("PROCEDURE", 1) || at("FUNCTION", 1) || at("TRIGGER", 1) || at("PACKAGE", 1)) {
      const auto begin = take().range.begin;
      const auto obj = asciiUpper(tokens_[cursor_ + 1].value);
      skipCompoundOrSimple();
      return adminDdl(begin, DialectDdlVerb::Alter, DialectObjectKind::Unknown, obj);
    }
  }

  if (at("DROP")) {
    if (at("DOMAIN", 1) || at("EXCEPTION", 1) || at("GENERATOR", 1) || at("ROLE", 1) || at("PACKAGE", 1)) {
      const auto begin = take().range.begin;
      const auto obj = asciiUpper(take().value);
      if (obj == "PACKAGE") eat("BODY");
      (void)referencedName(obj == "GENERATOR" ? NameCompletionKind::Sequence : NameCompletionKind::None);
      return adminDdl(begin, DialectDdlVerb::Drop,
                      obj == "DOMAIN" ? DialectObjectKind::Domain
                      : obj == "ROLE" ? DialectObjectKind::Role
                      : DialectObjectKind::Unknown,
                      obj);
    }
  }

  return std::nullopt;
}

bool FirebirdParser::customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> &col) {
  if (!at("COMPUTED") && !(at("GENERATED") && at("ALWAYS", 1) && at("AS", 2))) return false;
  setTypeName(col.type, context_.dialect, {{"COMPUTED", false, current().range}});
  col.type.origin = current().range;
  return true;
}

void FirebirdParser::columnTypeOptions(BasicColumnSpec<std::string, std::vector<std::string>> &col) {
  const auto cstBegin = current().range.begin;
  bool anyOpt = false;
  if (col.type.name.size() == 1 && !col.type.isQuoted(0) &&
      asciiUpper(col.type.name.front()) == "BLOB") {
    if (eat("SUB_TYPE")) {
      anyOpt = true;
      if (eat("-")) {
        if (current().kind != TokenKind::Number) fail("expected Firebird BLOB SUB_TYPE number");
        col.type.modifiers.push_back("SUB_TYPE -" + take().value);
      } else if (current().kind == TokenKind::Word || current().kind == TokenKind::Number) {
        col.type.modifiers.push_back("SUB_TYPE " + take().value);
      } else {
        fail("expected Firebird BLOB SUB_TYPE value");
      }
    }
    if (eat("SEGMENT")) {
      anyOpt = true;
      expect("SIZE");
      if (current().kind != TokenKind::Number) fail("Firebird SEGMENT SIZE expects an integer");
      col.type.modifiers.push_back("SEGMENT SIZE " + take().value);
    }
  }
  if (eat("CHARACTER")) {
    anyOpt = true;
    expect("SET");
    if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
      fail("expected Firebird CHARACTER SET name");
    col.type.modifiers.push_back("CHARACTER SET " + take().value);
  }
  if (anyOpt && cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, {cstBegin, previous().range.end});
}

bool FirebirdParser::customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> &col) {
  if (!eat("COMPUTED")) return false;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, previous().range.begin);
  eat("BY");
  expect("(");
  col.generated = expression();
  expect(")");
  return true;
}

void FirebirdParser::sequenceOptions(ModelDdl &d, bool alter) {
  const auto cstBegin = current().range.begin;
  const auto initialCount = d.sequenceOptions.size();
  while (true) {
    if (eat("START")) {
      eat("WITH");
      d.sequenceOptions.push_back({SequenceOptionKind::Start, sequenceIntegerLiteral(true)});
    } else if (eat("INCREMENT")) {
      eat("BY");
      d.sequenceOptions.push_back({SequenceOptionKind::Increment, sequenceIntegerLiteral(true)});
    } else if (alter && eat("RESTART")) {
      ExprId value = 0;
      if (eat("WITH")) value = sequenceIntegerLiteral(true);
      d.sequenceOptions.push_back({SequenceOptionKind::Restart, value});
    } else {
      break;
    }
  }
  if (cstRecorder_ && d.sequenceOptions.size() > initialCount && previous().range.end > cstBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
}

bool FirebirdParser::alterDialectTableAction(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &action) {
  const auto cstBegin = current().range.begin;
  if (eat("SET") && at("SQL") && at("SECURITY", 1)) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::AlterAction, cstBegin);
    take(); take(); // SQL SECURITY
    if (!eat("DEFINER") && !eat("INVOKER"))
      fail("ALTER TABLE SET SQL SECURITY expects DEFINER or INVOKER");
    action.kind = AlterKind::SetDefault;
    return true;
  }
  if (eat("DROP") && at("SQL") && at("SECURITY", 1)) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::AlterAction, cstBegin);
    take(); take(); // SQL SECURITY
    action.kind = AlterKind::DropDefault;
    return true;
  }
  if (!at("ALTER") || at("CONSTRAINT", 1)) return false;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::AlterAction, cstBegin);
  take(); // ALTER
  eat("COLUMN");
  action.name = canon(namePart());
  if (eat("TYPE")) {
    action.kind = AlterKind::AlterType;
    action.type = typeSpec();
    if (eat("SUB_TYPE")) { if (eat("-")) take(); take(); }
    if (eat("SEGMENT")) { expect("SIZE"); take(); }
    if (eat("CHARACTER")) { expect("SET"); take(); }
    return true;
  }
  if (eat("TO")) {
    action.kind = AlterKind::RenameColumn;
    action.newName = canon(namePart());
    return true;
  }
  if (eat("POSITION")) {
    action.kind = AlterKind::SetDefault;
    action.value = expression();
    return true;
  }
  if (eat("SET")) {
    if (eat("DEFAULT")) {
      action.kind = AlterKind::SetDefault;
      action.value = expression();
      return true;
    }
    if (eat("NOT")) {
      expect("NULL");
      action.kind = AlterKind::SetNotNull;
      return true;
    }
  }
  if (eat("DROP")) {
    if (eat("DEFAULT")) { action.kind = AlterKind::DropDefault; return true; }
    if (eat("NOT")) { expect("NULL"); action.kind = AlterKind::DropNotNull; return true; }
  }
  if (eat("RESTART")) {
    action.kind = AlterKind::SetDefault;
    if (eat("WITH")) action.value = expression();
    return true;
  }
  if (eat("COMPUTED")) {
    eat("BY");
    expect("(");
    action.kind = AlterKind::SetDefault;
    action.value = expression();
    expect(")");
    return true;
  }
  fail("unsupported Firebird ALTER COLUMN action");
}

} // namespace quesail::sql::compiler
