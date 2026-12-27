#include "parser.hpp"

#include <charconv>
#include <limits>

namespace quesail::sql::compiler {

std::uint64_t Parser::mySqlStorageParameter(bool size) {
  if (current().kind != TokenKind::Number && current().kind != TokenKind::Word)
    fail("expected an unsigned MySQL storage parameter");
  const auto token = take();
  const std::string_view spelling = token.value;
  auto digits = spelling.find_first_not_of("0123456789");
  if (digits == std::string_view::npos) digits = spelling.size();
  if (!digits) fail("expected an unsigned MySQL storage parameter");
  auto unit = std::string(spelling.substr(digits));
  if (unit.empty() && size && current().range.begin == token.range.end && current().kind == TokenKind::Word)
    unit = take().value;
  std::uint64_t multiplier = 1;
  if (!unit.empty()) {
    const auto suffix = asciiUpper(unit);
    if (!size || (suffix != "K" && suffix != "M" && suffix != "G"))
      fail("storage sizes accept K, M or G suffixes");
    multiplier = suffix == "K" ? 1024 : suffix == "M" ? 1024 * 1024 : 1024ull * 1024 * 1024;
  }
  std::uint64_t value = 0;
  const auto end = spelling.data() + digits;
  const auto parsed = std::from_chars(spelling.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end ||
      value > std::numeric_limits<std::uint64_t>::max() / multiplier)
    fail("MySQL storage parameter is out of range");
  return value * multiplier;
}

ModelStatement Parser::mySqlInnoDbTablespace() {
  const auto tblKind = at("CREATE") ? cst::SyntaxKind::CreateClause
                     : at("ALTER")  ? cst::SyntaxKind::AlterClause
                                    : cst::SyntaxKind::DropClause;
  CstSpanGuard stmtGuard(*this, tblKind, current().range.begin);
  const auto begin = current().range.begin;
  const bool create = eat("CREATE");
  const bool alter = !create && eat("ALTER");
  if (!create && !alter) expect("DROP");
  const bool undo = eat("UNDO");
  if (undo && !context_.options.mySqlAtLeast(8, 0, 14))
    fail("undo tablespace DDL requires MySQL 8.0.14 or later", DiagnosticCode::UnsupportedVersion);
  if (!undo && !context_.options.mySqlAtLeast(5, 7, 6))
    fail("InnoDB general tablespaces require MySQL 5.7.6 or later", DiagnosticCode::UnsupportedVersion);
  expect("TABLESPACE");
  if (at("IF") && (at("EXISTS", 1) || at("NOT", 1)))
    fail("InnoDB tablespace DDL does not support IF EXISTS or IF NOT EXISTS");

  ModelStatement result;
  result.kind = create ? StatementKind::Create : alter ? StatementKind::Alter : StatementKind::Drop;
  result.ddl.emplace();
  auto &ddl = *result.ddl;
  ddl.object = ObjectKind::Tablespace;
  if (!create && completionNameAhead()) nameCompletionProbe_->mySqlTablespace = true;
  ddl.name.push_back(canon(namePart()));
  if (at(".")) fail("tablespace names are not qualified");
  auto space = std::make_shared<BasicMySqlInnoDbTablespace<std::string>>();
  space->undo = undo;

  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto stringValue = [&] {
    if (current().kind != TokenKind::String) fail("expected a quoted MySQL tablespace option value");
    return take();
  };
  const auto engine = [&] {
    expect("ENGINE");
    eat("=");
    suggest({"InnoDB"});
    const auto tok = current();
    const auto eng = tok.kind == TokenKind::String ? take().value : namePart().text;
    if (asciiUpper(eng) != "INNODB") {
      context_.report(DiagnosticCode::InvalidQueryShape, tok.range, "this tablespace DDL requires the InnoDB engine");
      throw ParseFailure{};
    }
    space->engineWritten = true;
  };
  const auto datafile = [&] {
    expect("ADD");
    expect("DATAFILE");
    const auto file = stringValue();
    const auto suffix = undo ? ".ibu" : ".ibd";
    const auto extension = file.value.rfind('.');
    if (extension == std::string::npos || file.value.substr(extension) != suffix) {
      context_.report(DiagnosticCode::InvalidQueryShape, file.range,
                      "InnoDB data file names must end with " + std::string(suffix));
      throw ParseFailure{};
    }
    const bool relativeUndo = undo && file.value.find('/') != std::string::npos &&
        file.value.front() != '/' && !(file.value.size() > 2 && file.value[1] == ':');
    if (relativeUndo) {
      context_.report(DiagnosticCode::InvalidQueryShape, file.range,
                      "an InnoDB undo datafile requires an absolute path or an unqualified file name");
      throw ParseFailure{};
    }
    space->file = file.value;
  };

  if (undo && create) {
    suggest({"ADD DATAFILE"});
    datafile();
    suggest({"ENGINE"});
    if (at("ENGINE")) engine();
  } else if (undo && alter) {
    suggest({"SET ACTIVE", "SET INACTIVE"});
    expect("SET");
    suggest({"ACTIVE", "INACTIVE"});
    if (eat("ACTIVE")) space->active = true;
    else {
      expect("INACTIVE");
      space->active = false;
    }
    suggest({"ENGINE"});
    if (at("ENGINE")) engine();
  } else if (alter && eat("RENAME")) {
    if (!context_.options.mySqlAtLeast(8, 0))
      fail("InnoDB tablespace rename requires MySQL 8.0 or later", DiagnosticCode::UnsupportedVersion);
    expect("TO");
    space->renamed = canon(namePart());
    if (at(".")) fail("tablespace names are not qualified");
  } else if (create || alter) {
    if (create) suggest({"ADD DATAFILE", "AUTOEXTEND_SIZE", "FILE_BLOCK_SIZE", "ENCRYPTION", "ENGINE"});
    else suggest({"RENAME TO", "ADD DATAFILE", "DROP DATAFILE", "AUTOEXTEND_SIZE", "ENCRYPTION", "ENGINE_ATTRIBUTE"});
    if (at("ADD")) datafile();
    else if (alter && eat("DROP")) {
      expect("DATAFILE");
      space->file = stringValue().value;
    }
    if (create && !context_.options.mySqlAtLeast(8, 0, 14) && !space->file)
      fail("this version requires ADD DATAFILE for a general tablespace");
    bool hasAlterOption = false;

    while (true) {
      if (eat("AUTOEXTEND_SIZE")) {
        if (space->autoextend) fail("duplicate tablespace AUTOEXTEND_SIZE option");
        if (alter && !context_.options.mySqlAtLeast(8, 0, 23))
          fail("ALTER TABLESPACE AUTOEXTEND_SIZE requires MySQL 8.0.23 or later", DiagnosticCode::UnsupportedVersion);
        eat("=");
        space->autoextend = mySqlStorageParameter(true);
        if (context_.options.mySqlAtLeast(8, 0, 23) && *space->autoextend % (4 * 1024 * 1024))
          fail("InnoDB AUTOEXTEND_SIZE must be a multiple of 4 MiB", DiagnosticCode::InvalidQueryShape);
      } else if (create && eat("FILE_BLOCK_SIZE")) {
        if (space->blockSize) fail("duplicate tablespace FILE_BLOCK_SIZE option");
        eat("=");
        space->blockSize = mySqlStorageParameter(true);
      } else if (eat("INITIAL_SIZE")) {
        eat("=");
        (void)mySqlStorageParameter(true);
        hasAlterOption = true;
      } else if (eat("ENCRYPTION")) {
        if (!context_.options.mySqlAtLeast(8, 0, 13))
          fail("general tablespace encryption requires MySQL 8.0.13 or later", DiagnosticCode::UnsupportedVersion);
        if (space->encrypted) fail("duplicate tablespace ENCRYPTION option");
        eat("=");
        const auto flag = asciiUpper(stringValue().value);
        if (flag != "Y" && flag != "N") fail("ENCRYPTION accepts 'Y' or 'N'");
        space->encrypted = flag == "Y";
      } else if (at("ENGINE")) {
        if (space->engineWritten) fail("duplicate tablespace ENGINE option");
        engine();
      } else if (create && eat("COMMENT")) {
        if (space->comment) fail("duplicate tablespace COMMENT option");
        eat("=");
        space->comment = stringValue().value;
      } else if (eat("ENGINE_ATTRIBUTE")) {
        if (space->engineAttribute) fail("duplicate tablespace ENGINE_ATTRIBUTE option");
        eat("=");
        space->engineAttribute = stringValue().value;
      } else if (eat("WAIT")) {
        if (space->waitWritten) fail("duplicate tablespace WAIT option");
        space->waitWritten = true;
      } else if (alter && eat("SET")) {
        if (eat("ACTIVE")) space->active = true;
        else { expect("INACTIVE"); space->active = false; }
      } else break;
    }
    if (alter && !space->autoextend && !space->encrypted && !space->engineAttribute &&
        !space->file && !space->waitWritten && !space->active && !hasAlterOption)
      fail("expected RENAME, AUTOEXTEND_SIZE, ENCRYPTION or ENGINE_ATTRIBUTE for the tablespace");
  }
  space->origin = {begin, previous().range.end};
  ddl.mySqlTablespace = std::move(space);
  return result;
}

} // namespace quesail::sql::compiler
