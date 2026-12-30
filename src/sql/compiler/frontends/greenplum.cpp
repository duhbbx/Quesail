#include "frontends_mysql.hpp"
#include "frontends_other.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"

#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace quesail::sql::compiler {
std::optional<ModelStatement> GreenplumFamilyParser::dialectStatement() {
  const auto adminDdl = [&]() {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
    return DialectAstParser::parseAdminDdl(*this);
  };
  const auto sessionStmt = [&]() {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  };
  if (at("ANALYZE") || at("ANALYSE")) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectMaintenanceStatement, current().range.begin);
    return DialectAstParser::parseMaintenance(*this);
  }
  if (at("COMMENT") && at("ON", 1)) return adminDdl();
  if (at("SET") && (at("TRANSACTION", 1) || at("CONSTRAINTS", 1))) return sessionStmt();
  if (at("COPY")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("CSV", i) || at("HEADER", i) || (at("FORCE", i) && at("QUOTE", i + 1)) ||
          ((at("FROM", i) || at("TO", i)) && cursor_ + i + 1 < tokens_.size() &&
           (tokens_[cursor_ + i + 1].kind == TokenKind::String || at("PROGRAM", i + 1)))) {
        CstSpanGuard g(*this, cst::SyntaxKind::DialectDataTransferStatement, current().range.begin);
        return DialectAstParser::parseDataTransfer(*this);
      }
    }
  }
  if (at("UPDATE")) {
    bool inSet = false;
    int pd = 0;
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++pd;
      else if (at(")", i) && pd > 0) --pd;
      else if (pd == 0 && at("SET", i)) inSet = true;
      else if (pd == 0 && inSet && (at("=", i) || at("WHERE", i) || at("FROM", i))) {
        if (at("=", i)) { inSet = true; continue; }
        break;
      } else if (pd == 0 && inSet && at("]", i) && at(".", i + 1)) {
        CstSpanGuard g(*this, cst::SyntaxKind::DialectDmlStatement, current().range.begin);
        return DialectAstParser::parseExtendedUpdate(*this);
      }
    }
  }
  if (at("SELECT") || at("WITH")) {
    int pd = 0, gpDistRandomCount = 0;
    bool beforeFrom = true;
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++pd;
      else if (at(")", i) && pd > 0) --pd;
      if (pd == 0 && beforeFrom && at("INTO", i)) return sessionStmt();
      if (pd == 0 && at("FROM", i)) beforeFrom = false;
      if (at("WHEN", i) && at("IS", i + 1)) return sessionStmt();
      if (at("GP_DIST_RANDOM", i) && at("(", i + 1) && ++gpDistRandomCount >= 2) return sessionStmt();
      if (at("DECODE", i) && at("(", i + 1)) {
        int dd = 1, commas = 0;
        for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j) && dd > 0; ++j) {
          if (at("(", j)) ++dd;
          else if (at(")", j)) --dd;
          else if (dd == 1 && at(",", j)) ++commas;
        }
        if (commas >= 2) return sessionStmt();
      }
    }
  }
  if (at("DECLARE")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("PARALLEL", i) && at("RETRIEVE", i + 1) && at("CURSOR", i + 2)) return sessionStmt();
    }
  }
  if (at("CREATE") || at("DROP") || at("ALTER")) {
    std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("READABLE", off) || at("WRITABLE", off)) ++off;
    if (at("EXTERNAL", off)) {
      std::size_t e = off + 1;
      if (at("WEB", e)) ++e;
      if (at("TEMP", e) || at("TEMPORARY", e)) ++e;
      if (at("TABLE", e)) return adminDdl();
    }
    if (at("DOMAIN", off) || at("OPERATOR", off) || at("AGGREGATE", off) ||
        at("FUNCTION", off) || at("PROCEDURE", off) || at("LANGUAGE", off) ||
        at("TRIGGER", off) || (at("EVENT", off) && at("TRIGGER", off + 1)) ||
        at("ROLE", off) || at("USER", off) || at("GROUP", off) || at("POLICY", off) ||
        at("PUBLICATION", off) || at("SUBSCRIPTION", off) ||
        ((at("FOREIGN", off) || at("DIRECTORY", off)) && at("TABLE", off + 1)) ||
        (at("STORAGE", off) && (at("SERVER", off + 1) || (at("USER", off + 1) && at("MAPPING", off + 2)))) ||
        at("TRANSFORM", off) || at("STATISTICS", off) ||
        (at("RESOURCE", off) && (at("GROUP", off + 1) || at("QUEUE", off + 1))) ||
        at("PROTOCOL", off) ||
        (at("FOREIGN", off) && at("DATA", off + 1) && at("WRAPPER", off + 2)) ||
        at("SERVER", off) || (at("USER", off) && at("MAPPING", off + 1)) ||
        at("TABLESPACE", off) || at("CONVERSION", off) || at("COLLATION", off) ||
        (at("TEXT", off) && at("SEARCH", off + 1)) ||
        at("EXTENSION", off) || (at("ACCESS", off) && at("METHOD", off + 1)) ||
        at("CAST", off) || at("RULE", off) || at("TYPE", off))
      return adminDdl();
    if (at("ALTER") && at("TABLE", off)) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (((at("ADD", i) || at("DROP", i) || at("SPLIT", i) ||
              at("EXCHANGE", i) || at("TRUNCATE", i) || at("RENAME", i)) &&
             (at("PARTITION", i + 1) || (at("DEFAULT", i + 1) && at("PARTITION", i + 2)))) ||
            (at("SET", i) && (at("COMPRESSION", i + 1) || at("STORAGE", i + 1) || at("SCHEMA", i + 1) ||
                              at("UNLOGGED", i + 1) || at("LOGGED", i + 1) ||
                              (at("WITH", i + 1) && at("(", i + 2)) ||
                              (at("WITHOUT", i + 1) && at("CLUSTER", i + 2)))) ||
            (at("OWNER", i) && at("TO", i + 1)) ||
            (at("VALIDATE", i) && at("CONSTRAINT", i + 1)) ||
            (at("CLUSTER", i) && at("ON", i + 1)) ||
            at("INHERIT", i))
          return adminDdl();
      }
    }
    if (at("CREATE")) {
      for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
        if (at("SUBPARTITION", i) ||
            ((at("(", i) || at(",", i)) && at("LIKE", i + 1)) ||
            (at("INHERITS", i) && at("(", i + 1)) ||
            (at("PARTITION", i) && at("BY", i + 1)))
          return adminDdl();
      }
    }
  }
  return PostgreSQLParser::dialectStatement();
}

ExprId GreenplumFamilyParser::specializedValue() {
  if (at("COMPLEX") && current().kind == TokenKind::Word &&
      cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String) {
    const auto kw = take();
    const auto lit = take();
    if (cstRecorder_ && lit.range.end > kw.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::LiteralExpression, {kw.range.begin, lit.range.end});
    return node(ExprKind::String, {kw.range.begin, lit.range.end}, std::move(lit.value), {}, {});
  }
  return PostgreSQLParser::specializedValue();
}

std::pair<std::string, int> GreenplumFamilyParser::binaryOperator() const {
  if (at("^")) return {"^", 95};
  if (at("<->") || at("<@") || at("@>") || at("~=")) return {current().value, 70};
  return PostgreSQLParser::binaryOperator();
}

bool GreenplumFamilyParser::customAliasBoundary() const {
  return at("DISTRIBUTED") && (at("BY", 1) || at("RANDOMLY", 1) || at("REPLICATED", 1));
}

bool GreenplumFamilyParser::distribution(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table || !eat("DISTRIBUTED")) return false;
  if (ddl.mppLayout) fail("duplicate MPP table distribution policy", DiagnosticCode::InvalidQueryShape);
  auto &layout = ddl.mppLayout.emplace();
  layout.origin.begin = previous().range.begin;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, layout.origin.begin);
  if (eat("RANDOMLY")) {
    layout.placement = MppPlacement::Random;
  } else if (eat("REPLICATED")) {
    layout.placement = MppPlacement::Replicated;
    layout.replicated = true;
  } else {
    expect("BY");
    expect("(");
    layout.placement = MppPlacement::Hash;
    do {
      if (layout.distributionColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("MPP table distribution key exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto part = namePart();
      layout.distributionColumns.push_back(canon(part));
      layout.distributionOrigins.push_back(part.range);
      auto &operatorClass = layout.distributionOperatorClasses.emplace_back();
      if (!at(",") && !at(")")) operatorClass = canon(qualifiedName());
    } while (eat(","));
    expect(")");
  }
  layout.origin.end = previous().range.end;
  return true;
}

bool GreenplumFamilyParser::alterDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table || !at("SET") || !at("DISTRIBUTED", 1)) return false;
  take();
  return distribution(ddl);
}

void GreenplumFamilyParser::createTableQueryTail(ModelDdl &ddl) {
  if (eat("WITH")) {
    ddl.withNoData = eat("NO");
    expect("DATA");
  }
  distribution(ddl);
}

namespace {
std::string optionName(const Compilation &c, const NamePart &name) {
  return asciiUpper(name.text);
}
} // namespace

bool GreenplumFamilyParser::ctasColumnListAhead() const {
  if (!at("(")) return false;
  for (std::size_t ahead = 1; cursor_ + ahead < tokens_.size(); ahead += 2) {
    if ((ahead & 255u) == 1) checkStop(context_);
    const auto kind = tokens_[cursor_ + ahead].kind;
    if (kind != TokenKind::Word && kind != TokenKind::Identifier) return false;
    if (at(",", ahead + 1)) continue;
    const auto after = ahead + 2;
    return at(")", ahead + 1) &&
        (at("AS", after) || at("USING", after) || at("WITH", after) ||
         at("ON", after) || at("TABLESPACE", after));
  }
  return false;
}

bool GreenplumFamilyParser::createDialectDdl(ModelStatement &statement, ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table || !ctasColumnListAhead()) return false;
  if (ddl.orReplace) fail("CREATE OR REPLACE is unavailable for tables");
  std::vector<NamePart> cols;
  columnList(cols);
  ddl.columns = canon(cols);
  auto &origins = ddl.parseOrigins.ensure().columns;
  origins.clear();
  for (const auto &col : cols) origins.push_back(col.range);
  tableOptions(ddl);
  if (ddl.mppLayout) fail("CTAS distribution follows its query");
  expect("AS");
  statement.source = storeQuery(select(false, true));
  Parser::createTableQueryTail(ddl);
  return true;
}

bool GreenplumFamilyParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (distribution(ddl)) return true;
  if (!at("USING") && !(at("WITH") && at("(", 1))) return false;
  const bool accessMethod = at("USING");
  const auto begin = take().range.begin;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::StorageClause, begin);
  if (!ddl.mppStorage) ddl.mppStorage.emplace();
  auto &storage = *ddl.mppStorage;
  if (storage.origin.begin == storage.origin.end) storage.origin.begin = begin;
  if (accessMethod) {
    if (!storage.accessMethod.empty()) fail("duplicate table access method");
    storage.accessMethod = canon(qualifiedName());
  } else {
    if (!storage.relOptions.empty()) fail("duplicate table storage options");
    storageOptions(storage);
  }
  storage.origin.end = previous().range.end;
  return true;
}

bool GreenplumFamilyParser::customTableElement(ModelDdl &ddl) {
  if (at("DEFAULT") && at("COLUMN", 1) && at("ENCODING", 2)) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
    take(); take(); take();
    (void)columnEncoding();
    return true;
  }
  if (!at("COLUMN") || !at("ENCODING", 2)) return false;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  take();
  if (!ddl.mppStorage) ddl.mppStorage.emplace();
  auto &entry = ddl.mppStorage->columnEncodings.emplace_back();
  entry.column = canon(namePart());
  expect("ENCODING");
  entry.encoding = columnEncoding();
  return true;
}

bool GreenplumFamilyParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  if (eat("COMPRESSION")) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    (void)namePart(true);
    return true;
  }
  if (!eat("ENCODING")) return false;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
  if (column.mppEncoding) fail("duplicate column ENCODING");
  column.mppEncoding = columnEncoding();
  return true;
}

void GreenplumFamilyParser::customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  if (constraint.kind == ConstraintKind::ForeignKey) constraint.notEnforced = true;
}

MppColumnEncoding GreenplumFamilyParser::columnEncoding() {
  MppColumnEncoding encoding;
  encoding.origin.begin = previous().range.begin;
  std::unordered_set<std::string> seen;
  for (const auto &option : postgresIndexOptions(true)) {
    const auto optionKey = optionName(context_, option.name.front());
    if (option.name.size() != 1 || !seen.insert(optionKey).second ||
        !encodingOption(encoding, optionKey, option.argument))
      fail("invalid or duplicate column ENCODING option", DiagnosticCode::InvalidQueryShape);
  }
  encoding.origin.end = previous().range.end;
  return encoding;
}

bool GreenplumFamilyParser::encodingOption(MppColumnEncoding &encoding, std::string_view key, const Token &value) {
  if (key == "COMPRESSTYPE") {
    const auto method = asciiUpper(value.value);
    if (method == "NONE") encoding.compression = MppCompressionMethod::None;
    else if (method == "ZLIB") encoding.compression = MppCompressionMethod::Zlib;
    else if (method == "ZSTD") encoding.compression = MppCompressionMethod::Zstd;
    else if (method == "RLE_TYPE") encoding.compression = MppCompressionMethod::RunLength;
    else fail("unknown table compression method", DiagnosticCode::InvalidQueryShape);
    return true;
  }
  if (key != "BLOCKSIZE" && key != "COMPRESSLEVEL") return false;
  const auto *begin = value.value.data();
  const auto *end = begin + value.value.size();
  if (begin != end && *begin == '+') ++begin;
  std::uint32_t number = 0;
  const auto parsed = std::from_chars(begin, end, number);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    fail("storage option requires a nonnegative integer", DiagnosticCode::InvalidQueryShape);
  if (key == "BLOCKSIZE") encoding.blockSize = number;
  else encoding.compressionLevel = number;
  return true;
}

void GreenplumFamilyParser::storageOptions(Storage &storage) {
  const auto begin = previous().range.begin;
  for (auto &option : postgresIndexOptions(true))
    storage.relOptions.push_back({canon(option.name), std::move(option.argument)});
  std::unordered_set<std::string> seen;
  MppColumnEncoding encoding;
  const auto boolean = [&](const Token &argument) {
    const auto value = asciiUpper(argument.value);
    if (argument.kind == TokenKind::End || value == "TRUE" || value == "ON" || value == "YES" || value == "1") return true;
    if (value == "FALSE" || value == "OFF" || value == "NO" || value == "0") return false;
    fail("storage option requires a Boolean", DiagnosticCode::InvalidQueryShape);
  };
  for (const auto &option : storage.relOptions) {
    std::string key;
    for (const auto &part : option.name) {
      if (!key.empty()) key += '.';
      key += asciiUpper(part);
    }
    if (key == "APPENDONLY") key = "APPENDOPTIMIZED";
    if (!seen.insert(key).second) fail("duplicate table storage option", DiagnosticCode::InvalidQueryShape);
    const auto &argument = option.argument;
    if (key == "APPENDOPTIMIZED") storage.appendOptimized = boolean(argument);
    else if (key == "CHECKSUM") storage.checksum = boolean(argument);
    else if (key == "ORIENTATION") {
      const auto value = asciiUpper(argument.value);
      if (value == "ROW") storage.orientation = MppStorageOrientation::Row;
      else if (value == "COLUMN") storage.orientation = MppStorageOrientation::Column;
      else fail("table ORIENTATION must be ROW or COLUMN", DiagnosticCode::InvalidQueryShape);
    } else if (encodingOption(encoding, key, argument)) {
      storage.encoding = encoding;
    }
  }
  if (storage.encoding) storage.encoding->origin = {begin, previous().range.end};
}

void validateGreenplumTable(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  if (ddl.object != ObjectKind::Table || query.kind != StatementKind::Create) return;
  using Method = MppCompressionMethod;
  enum class StorageKind { Unknown, Heap, AppendRow, AppendColumn };
  StorageKind kind = StorageKind::Unknown;
  std::optional<Method> defaultCompression;
  const auto error = [&](SourceRange where, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, where, std::move(message));
  };
  const auto checkEncoding = [&](const MppColumnEncoding &encoding, bool isColumn) {
    if (isColumn && (kind == StorageKind::Heap || kind == StorageKind::AppendRow))
      error(encoding.origin, "column ENCODING requires append-optimized column storage");
    if (encoding.blockSize &&
        (*encoding.blockSize < 8192 || *encoding.blockSize > 2097152 || *encoding.blockSize % 8192))
      error(encoding.origin, "BLOCKSIZE must be a multiple of 8192 from 8192 to 2097152");
    const auto method = encoding.compression ? encoding.compression : defaultCompression;
    if (method == Method::RunLength && (kind == StorageKind::Heap || kind == StorageKind::AppendRow))
      error(encoding.origin, "RLE_TYPE requires append-optimized column storage");
    if (encoding.compressionLevel) {
      const auto max = method == Method::Zlib ? 9u : method == Method::RunLength ? 4u :
                       method == Method::None ? 0u : 19u;
      if (*encoding.compressionLevel > max)
        error(encoding.origin, "COMPRESSLEVEL is outside the range for the selected compression method");
    }
  };
  if (ddl.mppStorage) {
    const auto &storage = *ddl.mppStorage;
    if (storage.accessMethod.size() == 1) {
      const auto &method = storage.accessMethod.front();
      if (method == "heap") kind = StorageKind::Heap;
      else if (method == "ao_row") kind = StorageKind::AppendRow;
      else if (method == "ao_column") kind = StorageKind::AppendColumn;
    }
    const auto explicitKind = kind;
    if (storage.appendOptimized)
      kind = *storage.appendOptimized
          ? (storage.orientation == MppStorageOrientation::Column || explicitKind == StorageKind::AppendColumn)
              ? StorageKind::AppendColumn : StorageKind::AppendRow
          : StorageKind::Heap;
    if ((explicitKind != StorageKind::Unknown && kind != explicitKind) ||
        (storage.orientation == MppStorageOrientation::Column && (kind == StorageKind::Heap || kind == StorageKind::AppendRow)) ||
        (storage.orientation == MppStorageOrientation::Row && kind == StorageKind::AppendColumn))
      error(storage.origin, "table access method conflicts with append-optimized storage options");
    if (kind == StorageKind::Heap && (storage.encoding || storage.checksum))
      error(storage.origin, "compression, block size and CHECKSUM require append-optimized storage");
    if (storage.encoding) {
      defaultCompression = storage.encoding->compression;
      checkEncoding(*storage.encoding, false);
    }
    std::unordered_set<std::string_view> known, encoded;
    for (const auto &column : ddl.definitions) {
      known.insert(column.name);
      if (column.mppEncoding) encoded.insert(column.name);
    }
    for (const auto &entry : storage.columnEncodings) {
      if (!known.count(entry.column))
        c.report(DiagnosticCode::UnknownColumn, entry.encoding.origin, "unknown column in ENCODING: " + entry.column);
      if (!encoded.insert(entry.column).second)
        error(entry.encoding.origin, "duplicate ENCODING for column: " + entry.column);
      checkEncoding(entry.encoding, true);
    }
  }
  for (const auto &column : ddl.definitions)
    if (column.mppEncoding) checkEncoding(*column.mppEncoding, true);
  if (!ddl.mppLayout) return;
  const auto &layout = *ddl.mppLayout;
  const auto checkConstraint = [&](const auto &constraint) {
    if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique) return;
    if (layout.placement == MppPlacement::Random)
      error(constraint.origin, "random distribution cannot enforce a PRIMARY KEY or UNIQUE constraint");
    if (std::any_of(layout.distributionColumns.begin(), layout.distributionColumns.end(), [&](const auto &column) {
          return std::find(constraint.columns.begin(), constraint.columns.end(), column) == constraint.columns.end();
        }))
      error(constraint.origin, "PRIMARY KEY or UNIQUE constraint must include all distribution columns");
  };
  for (const auto &constraint : ddl.constraints) checkConstraint(constraint);
  for (const auto &column : ddl.definitions)
    for (const auto &constraint : column.constraints) checkConstraint(constraint);
}
} // namespace quesail::sql::compiler
