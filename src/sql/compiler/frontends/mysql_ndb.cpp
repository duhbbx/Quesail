#include "frontends_mysql.hpp"
#include "../dialects/ext/mysql_ndb.hpp"

#include <algorithm>
#include <array>

namespace quesail::sql::compiler {
std::optional<ModelStatement> MySqlNdbParser::dialectStatement() {
  using Object = MySqlNdbStorageObject;
  using Option = MySqlNdbStorageOption;
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  const bool group = at("LOGFILE", 1) && at("GROUP", 2);
  const bool space = at("TABLESPACE", 1);
  if ((!create && !alter && !drop) || (!group && !space)) return MySQLParser::dialectStatement();
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::MySqlNdbStorageStatement, current().range.begin);
  take();
  take();
  if (group) expect("GROUP");
  auto disk = std::make_shared<BasicMySqlNdbDiskCommand<std::string>>();
  disk->object = group ? Object::LogfileGroup : Object::Tablespace;
  disk->operation = create ? StatementKind::Create : alter ? StatementKind::Alter : StatementKind::Drop;
  const auto rawName = namePart();
  disk->nameOrigin = rawName.range;
  disk->name = canon(rawName);

  const auto string = [&] {
    if (current().kind != TokenKind::String) fail("an NDB storage file or comment requires a string literal");
    return take();
  };
  if (!drop) {
    disk->dropFile = alter && space && eat("DROP");
    if (!disk->dropFile) expect("ADD");
    expect(group ? "UNDOFILE" : "DATAFILE");
    const auto file = string();
    if (file.value.empty()) fail("an NDB storage file name must be nonempty");
    disk->file = file.value;
    disk->fileOrigin = file.range;
  }
  if (space && create) {
    expect("USE");
    expect("LOGFILE");
    expect("GROUP");
    const auto rawGroup = namePart();
    disk->logfileGroupOrigin = rawGroup.range;
    disk->logfileGroup = canon(rawGroup);
  }

  while (true) {
    const auto begin = current().range.begin;
    if (eat("ENGINE")) {
      if (disk->engine) fail("duplicate NDB storage ENGINE option");
      eat("=");
      const auto engine = namePart();
      disk->engine = engine.text;
      if (!mysqlNdbEngine(*disk->engine)) fail("NDB Disk Data requires ENGINE NDB or NDBCLUSTER");
      if (space && (drop || disk->dropFile) && context_.options.mySqlAtLeast(8, 4))
        fail("ENGINE is unavailable here on MySQL NDB 8.4", DiagnosticCode::UnsupportedVersion);
    } else if (!drop && eat("WAIT")) {
      if (disk->wait) fail("duplicate NDB storage WAIT option");
      disk->wait = true;
    } else if (create && eat("COMMENT")) {
      if (disk->comment) fail("duplicate NDB storage COMMENT option");
      eat("=");
      disk->comment = string().value;
    } else {
      constexpr std::array options{Option::InitialSize, Option::UndoBufferSize, Option::RedoBufferSize,
                                   Option::ExtentSize, Option::NodeGroup};
      const auto found = std::find_if(options.begin(), options.end(), [&](auto option) {
        return at(mySqlNdbStorageOptionName(option));
      });
      if (found == options.end()) break;
      const auto option = *found;
      const bool allowed = !drop && !disk->dropFile &&
          (option == Option::InitialSize ||
           (create && (option == Option::NodeGroup ||
               (group && (option == Option::UndoBufferSize || option == Option::RedoBufferSize)) ||
               (space && option == Option::ExtentSize))));
      if (!allowed) fail("this NDB Disk Data operation does not accept the given size option");
      if (std::any_of(disk->parameters.begin(), disk->parameters.end(),
                      [option](const auto &parameter) { return parameter.kind == option; }))
        fail("duplicate NDB storage size option");
      take();
      eat("=");
      const auto value = mySqlStorageParameter(option != Option::NodeGroup);
      disk->parameters.push_back({option, value, {begin, previous().range.end}});
    }
  }
  ModelStatement result;
  result.kind = StatementKind::MySqlNdbStorage;
  result.mutExt().mysqlNdbDisk = std::move(disk);
  return result;
}

MySqlNdbStorageSelection MySqlNdbParser::storageMedium(bool column) {
  const auto begin = current().range.begin;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::StorageClause, begin);
  expect("STORAGE");
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"DISK", "MEMORY"};
    if (column) nameCompletionProbe_->keywords.emplace_back("DEFAULT");
  }
  auto medium = MySqlNdbStorageMedium::Default;
  if (eat("DISK")) medium = MySqlNdbStorageMedium::Disk;
  else if (eat("MEMORY")) medium = MySqlNdbStorageMedium::Memory;
  else if (!column || !eat("DEFAULT")) fail("expected DISK or MEMORY after STORAGE");
  return {medium, {begin, previous().range.end}};
}

bool MySqlNdbParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  if (!at("STORAGE")) return false;
  if (column.mysqlNdbStorage) fail("duplicate NDB column STORAGE option");
  column.mysqlNdbStorage = storageMedium(true);
  return true;
}

bool MySqlNdbParser::customTableOption(ModelDdl &ddl) {
  if (!at("TABLESPACE") && !at("STORAGE")) return false;
  auto options = ddl.mysqlNdbStorage ? *ddl.mysqlNdbStorage : BasicMySqlNdbTableStorage<std::string>{};
  if (eat("TABLESPACE")) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
    if (options.tablespace) fail("duplicate NDB table TABLESPACE option");
    eat("=");
    const auto ts = namePart();
    options.tablespace = canon(ts);
    options.tablespaceOrigin = ts.range;
  } else {
    if (options.storage) fail("duplicate NDB table STORAGE option");
    options.storage = storageMedium(false);
  }
  ddl.mysqlNdbStorage = std::make_shared<const BasicMySqlNdbTableStorage<std::string>>(std::move(options));
  return true;
}

bool MySqlNdbParser::alterDialectTableOption(ModelDdl &ddl) {
  return customTableOption(ddl) || mysqlEngineOrCommentOption(ddl);
}

void MySqlNdbParser::finishDialectStatement(ModelStatement &statement) {
  if (!statement.ddl || statement.ddl->object != ObjectKind::Table ||
      !mysqlNdbEngine(statement.ddl->engine) ||
      (statement.kind != StatementKind::Create && statement.kind != StatementKind::Alter)) return;
  auto &ddl = *statement.ddl;
  const auto diagnose = [&](SourceRange origin, const char *message) {
    if (message && analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, origin, message});
  };
  auto [table, problem] = readMySqlNdbTableOptions(ddl.tableComment, ddl.tableCommentOrigin,
      ddl.partition && ddl.partition->method != PartitionMethod::Key);
  ddl.mysqlNdbTable = std::move(table);
  diagnose(ddl.tableCommentOrigin, problem);
  const auto readColumn = [&](auto &column) {
    checkStop(context_);
    if (!column.comment || column.type.name.empty()) return;
    const auto type = column.type.name.back();
    auto [blob, error] = readMySqlNdbBlobOptions(*column.comment, column.commentOrigin, type);
    column.mysqlNdbBlob = std::move(blob);
    diagnose(column.commentOrigin, error);
  };
  for (auto &column : ddl.definitions) readColumn(column);
  for (auto &action : ddl.actions)
    if (action.column) readColumn(*action.column);
}
} // namespace quesail::sql::compiler
