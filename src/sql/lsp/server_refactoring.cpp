#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/refactoring_migration.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/sql/lsp/server.hpp"
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::lsp {
namespace {

void appendJsonEscaped(std::string &out, std::string_view s) {
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\b': out += "\\b"; break;
    case '\f': out += "\\f"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (c < 0x20) {
        static const char kHex[] = "0123456789abcdef";
        out += "\\u00";
        out.push_back(kHex[(c >> 4) & 0xf]);
        out.push_back(kHex[c & 0xf]);
      } else {
        out.push_back(static_cast<char>(c));
      }
      break;
    }
  }
  out.push_back('"');
}

struct LspLineIndex {
  std::string_view text;
  std::vector<std::size_t> lineStarts{0};

  explicit LspLineIndex(std::string_view src) : text(src) {
    for (std::size_t i = 0; i < src.size(); ++i) {
      if (src[i] == '\n') lineStarts.push_back(i + 1);
    }
  }

  std::pair<std::size_t, std::size_t> byteToLsp(std::size_t byteOffset) const {
    const std::size_t clamped = std::min(byteOffset, text.size());
    const auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), clamped);
    const std::size_t line = (it == lineStarts.begin())
                                 ? 0
                                 : static_cast<std::size_t>(it - lineStarts.begin() - 1);
    std::size_t col = 0;
    for (std::size_t i = lineStarts[line]; i < clamped; ) {
      const unsigned char b = static_cast<unsigned char>(text[i]);
      if (b < 0x80) { ++i; ++col; }
      else if ((b & 0xe0) == 0xc0) { i += 2; ++col; }
      else if ((b & 0xf0) == 0xe0) { i += 3; ++col; }
      else { i += 4; col += 2; }
    }
    return {line, col};
  }
};

std::string makeTextEditJson(const LspLineIndex &idx,
                             const compiler::TextEdit &ed) {
  const auto [sl, sc] = idx.byteToLsp(ed.range.begin);
  const auto [el, ec] = idx.byteToLsp(std::max(ed.range.begin, ed.range.end));
  std::string out = "{\"range\":{\"start\":{\"line\":";
  out += std::to_string(sl) + ",\"character\":" + std::to_string(sc);
  out += "},\"end\":{\"line\":";
  out += std::to_string(el) + ",\"character\":" + std::to_string(ec);
  out += "}},\"newText\":";
  appendJsonEscaped(out, ed.replacement);
  out += "}";
  return out;
}

std::string docKindToString(compiler::WorkspaceDocKind kind) {
  switch (kind) {
  case compiler::WorkspaceDocKind::ScriptFile: return "script_file";
  case compiler::WorkspaceDocKind::QueryTab: return "query_tab";
  case compiler::WorkspaceDocKind::DatabaseView: return "view";
  case compiler::WorkspaceDocKind::DatabaseRoutine: return "routine";
  case compiler::WorkspaceDocKind::DatabaseTrigger: return "trigger";
  }
  return "query_tab";
}

std::string migSeverityToString(compiler::MigrationConflictSeverity sev) {
  switch (sev) {
  case compiler::MigrationConflictSeverity::Safe: return "safe";
  case compiler::MigrationConflictSeverity::Warning: return "warning";
  case compiler::MigrationConflictSeverity::Blocking: return "blocking";
  }
  return "safe";
}

std::string refSeverityToString(compiler::RefactoringConflictSeverity sev) {
  return sev == compiler::RefactoringConflictSeverity::Blocking ? "blocking" : "warning";
}

std::string codeActionKindFor(compiler::RefactoringKind k) {
  switch (k) {
  case compiler::RefactoringKind::SubqueryToCte: return "refactor.extract";
  case compiler::RefactoringKind::CteToSubquery: return "refactor.inline";
  case compiler::RefactoringKind::ExpandSelectStar:
  case compiler::RefactoringKind::ExtractCommonPredicate:
  default: return "refactor.rewrite";
  }
}

std::string commandNameFor(compiler::RefactoringKind k) {
  switch (k) {
  case compiler::RefactoringKind::SubqueryToCte: return "quesail.refactor.subqueryToCte";
  case compiler::RefactoringKind::CteToSubquery: return "quesail.refactor.cteToSubquery";
  case compiler::RefactoringKind::ExpandSelectStar: return "quesail.refactor.expandSelectStar";
  case compiler::RefactoringKind::ExtractCommonPredicate:
    return "quesail.refactor.extractCommonPredicate";
  case compiler::RefactoringKind::SafeRenameSymbol:
    return "quesail.refactor.safeRenamePreview";
  default: return "quesail.refactor.migrationPreview";
  }
}

// Lightweight JSON string/number extractor for executeCommand argument objects.
std::optional<std::string> extractJsonStringField(std::string_view json, std::string_view key) {
  const std::string needle = "\"" + std::string(key) + "\"";
  std::size_t pos = json.find(needle);
  while (pos != std::string_view::npos) {
    std::size_t p = pos + needle.size();
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p < json.size() && json[p] == ':') {
      ++p;
      while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
      if (p < json.size() && json[p] == '"') {
        ++p;
        std::string val;
        while (p < json.size() && json[p] != '"') {
          if (json[p] == '\\' && p + 1 < json.size()) {
            ++p;
            switch (json[p]) {
            case '"': val.push_back('"'); break;
            case '\\': val.push_back('\\'); break;
            case 'n': val.push_back('\n'); break;
            case 'r': val.push_back('\r'); break;
            case 't': val.push_back('\t'); break;
            default: val.push_back(json[p]); break;
            }
          } else {
            val.push_back(json[p]);
          }
          ++p;
        }
        return val;
      }
      return std::nullopt;
    }
    pos = json.find(needle, pos + needle.size());
  }
  return std::nullopt;
}

std::optional<std::size_t> extractJsonSizeField(std::string_view json, std::string_view key) {
  const std::string needle = "\"" + std::string(key) + "\"";
  std::size_t pos = json.find(needle);
  while (pos != std::string_view::npos) {
    std::size_t p = pos + needle.size();
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p < json.size() && json[p] == ':') {
      ++p;
      while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
      std::size_t val = 0;
      bool any = false;
      while (p < json.size() && std::isdigit(static_cast<unsigned char>(json[p]))) {
        any = true;
        val = val * 10 + static_cast<std::size_t>(json[p] - '0');
        ++p;
      }
      if (any) return val;
      return std::nullopt;
    }
    pos = json.find(needle, pos + needle.size());
  }
  return std::nullopt;
}

std::string serializeImpactSummary(const compiler::MigrationImpactSummary &s) {
  std::string out = "{\"scriptFileCount\":";
  out += std::to_string(s.scriptFileCount);
  out += ",\"queryTabCount\":" + std::to_string(s.queryTabCount);
  out += ",\"viewCount\":" + std::to_string(s.viewCount);
  out += ",\"routineCount\":" + std::to_string(s.routineCount);
  out += ",\"triggerCount\":" + std::to_string(s.triggerCount);
  out += "}";
  return out;
}

std::string serializeOrderedSteps(const std::vector<compiler::MigrationStep> &steps) {
  std::string out = "[";
  for (std::size_t i = 0; i < steps.size(); ++i) {
    if (i) out.push_back(',');
    const auto &st = steps[i];
    out += "{\"order\":" + std::to_string(st.order);
    out += ",\"objectKind\":"; appendJsonEscaped(out, st.objectKind);
    out += ",\"uri\":"; appendJsonEscaped(out, st.uri);
    out += ",\"objectName\":"; appendJsonEscaped(out, st.objectName);
    out += ",\"statement\":"; appendJsonEscaped(out, st.statement);
    out += ",\"severity\":"; appendJsonEscaped(out, migSeverityToString(st.severity));
    out += ",\"note\":"; appendJsonEscaped(out, st.note);
    out += "}";
  }
  out.push_back(']');
  return out;
}

std::string serializeRefactoringPlanJson(const compiler::RefactoringPlan &plan,
                                         const std::string &docUri,
                                         const std::string &source) {
  const LspLineIndex idx(source);
  std::string out = "{\"id\":";
  appendJsonEscaped(out, plan.id);
  out += ",\"title\":"; appendJsonEscaped(out, plan.title);
  out += ",\"applicable\":"; out += (plan.applicable ? "true" : "false");
  out += ",\"safeToApply\":"; out += (plan.safeToApply ? "true" : "false");
  out += ",\"impactSummary\":" + serializeImpactSummary(plan.impactSummary);

  out += ",\"affectedTargets\":[";
  for (std::size_t i = 0; i < plan.affectedTargets.size(); ++i) {
    if (i) out.push_back(',');
    const auto &t = plan.affectedTargets[i];
    out += "{\"uri\":"; appendJsonEscaped(out, t.uri);
    out += ",\"docKind\":"; appendJsonEscaped(out, docKindToString(t.docKind));
    out += ",\"schemaName\":"; appendJsonEscaped(out, t.schemaName);
    out += ",\"objectName\":"; appendJsonEscaped(out, t.objectName);
    out += ",\"objectKind\":"; appendJsonEscaped(out, t.objectKind);
    out += ",\"editCount\":" + std::to_string(t.editCount);
    out += ",\"hasBlockingConflict\":"; out += (t.hasBlockingConflict ? "true" : "false");
    out += ",\"hasWarning\":"; out += (t.hasWarning ? "true" : "false");
    out += "}";
  }
  out += "]";

  out += ",\"conflicts\":[";
  for (std::size_t i = 0; i < plan.conflicts.size(); ++i) {
    if (i) out.push_back(',');
    const auto &c = plan.conflicts[i];
    out += "{\"severity\":"; appendJsonEscaped(out, refSeverityToString(c.severity));
    out += ",\"code\":"; appendJsonEscaped(out, c.code);
    out += ",\"message\":"; appendJsonEscaped(out, c.message);
    out += ",\"uri\":"; appendJsonEscaped(out, c.uri);
    out += "}";
  }
  out += "]";

  out += ",\"ddlStatements\":[";
  for (std::size_t i = 0; i < plan.ddlStatements.size(); ++i) {
    if (i) out.push_back(',');
    appendJsonEscaped(out, plan.ddlStatements[i]);
  }
  out += "]";

  out += ",\"orderedSteps\":" + serializeOrderedSteps(plan.orderedMigrationSteps);
  out += ",\"migrationSql\":";
  appendJsonEscaped(out, plan.ddlStatements.empty() ? std::string_view{} : std::string_view(plan.ddlStatements.front()));

  out += ",\"workspaceEdit\":{\"changes\":{";
  bool firstUri = true;
  for (const auto &fe : plan.fileEdits) {
    if (fe.edits.empty()) continue;
    if (!firstUri) out.push_back(',');
    firstUri = false;
    appendJsonEscaped(out, fe.uri);
    out += ":[";
    const LspLineIndex *editIdx = (fe.uri == docUri) ? &idx : nullptr;
    LspLineIndex fallbackIdx(fe.previewBefore);
    if (!editIdx) editIdx = &fallbackIdx;
    for (std::size_t ei = 0; ei < fe.edits.size(); ++ei) {
      if (ei) out.push_back(',');
      if (fe.uri == docUri || !fe.previewBefore.empty()) {
        out += makeTextEditJson(*editIdx, fe.edits[ei]);
      } else {
        out += "{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":0}},\"newText\":";
        appendJsonEscaped(out, fe.edits[ei].replacement);
        out += "}";
      }
    }
    out += "]";
  }
  out += "}}}";
  return out;
}

bool isNewQueryRefactoring(compiler::RefactoringKind k) {
  return k == compiler::RefactoringKind::SubqueryToCte ||
         k == compiler::RefactoringKind::CteToSubquery ||
         k == compiler::RefactoringKind::ExpandSelectStar ||
         k == compiler::RefactoringKind::ExtractCommonPredicate;
}

compiler::RenameTargetKind parseRenameTarget(const std::string &s) {
  std::string up = s;
  for (char &c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  if (up == "TABLE") return compiler::RenameTargetKind::Table;
  if (up == "COLUMN") return compiler::RenameTargetKind::Column;
  if (up == "VIEW") return compiler::RenameTargetKind::View;
  if (up == "ROUTINE") return compiler::RenameTargetKind::Routine;
  if (up == "CTE") return compiler::RenameTargetKind::Cte;
  if (up == "ALIAS") return compiler::RenameTargetKind::Alias;
  if (up == "PARAMETER") return compiler::RenameTargetKind::Parameter;
  return compiler::RenameTargetKind::Auto;
}

} // namespace

std::vector<std::string> buildRefactoringCodeActionJsons(
    const std::string &uri,
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    compiler::SourceRange reqRange,
    const compiler::LanguageOptions &langOptions,
    const compiler::CatalogSnapshot *catalog,
    const compiler::SqlWorkspaceStubIndex *workspaceIndex,
    const compiler::NameResolutionContext &names) {
  std::vector<std::string> out;
  const LspLineIndex idx(source);

  compiler::RefactoringRequest rreq;
  rreq.dialect = dialect;
  rreq.extension = langOptions.extension;
  rreq.uri = uri;
  rreq.source = source;
  rreq.selection = reqRange;

  const auto plans = compiler::discoverRefactorings(rreq, catalog, workspaceIndex, names);
  for (const auto &plan : plans) {
    if (!plan.applicable || !isNewQueryRefactoring(plan.kind)) continue;
    std::string act = "{\"title\":";
    appendJsonEscaped(act, plan.title);
    act += ",\"kind\":";
    appendJsonEscaped(act, codeActionKindFor(plan.kind));
    if (plan.safeToApply && !plan.fileEdits.empty()) {
      act += ",\"edit\":{\"changes\":{";
      appendJsonEscaped(act, uri);
      act += ":[";
      const auto &eds = plan.fileEdits.front().edits;
      for (std::size_t ei = 0; ei < eds.size(); ++ei) {
        if (ei) act.push_back(',');
        act += makeTextEditJson(idx, eds[ei]);
      }
      act += "]}}";
    }
    act += ",\"command\":{\"title\":";
    appendJsonEscaped(act, plan.title);
    act += ",\"command\":";
    appendJsonEscaped(act, commandNameFor(plan.kind));
    act += ",\"arguments\":[{\"uri\":";
    appendJsonEscaped(act, uri);
    act += ",\"startOffset\":" + std::to_string(reqRange.begin);
    act += ",\"endOffset\":" + std::to_string(reqRange.end);
    act += "}]}}";
    out.push_back(std::move(act));
  }

  // Migration DDL preview code action on Table / Column symbols (unified live+local index)
  const auto symInfo = compiler::inspectSqlSymbol(
      dialect, source, compilation, catalog, names, reqRange.begin);
  if ((symInfo.kind == compiler::SqlSymbolKind::Table ||
       symInfo.kind == compiler::SqlSymbolKind::Column) &&
      !symInfo.name.empty()) {
    compiler::SchemaMigrationRequest migReq;
    migReq.dialect = dialect;
    migReq.extension = langOptions.extension;
    if (symInfo.kind == compiler::SqlSymbolKind::Table) {
      migReq.kind = compiler::SchemaMigrationKind::RenameTable;
      migReq.tableName = symInfo.name;
      migReq.newName = symInfo.name + "_v2";
    } else {
      const auto dotPos = symInfo.qualifiedName.rfind('.');
      if (dotPos != std::string::npos && dotPos > 0) {
        const std::string qualifier = symInfo.qualifiedName.substr(0, dotPos);
        const auto prevDot = qualifier.rfind('.');
        if (prevDot != std::string::npos) {
          migReq.schemaName = qualifier.substr(0, prevDot);
          migReq.tableName = qualifier.substr(prevDot + 1);
        } else {
          migReq.tableName = qualifier;
        }
      }
      migReq.kind = compiler::SchemaMigrationKind::RenameColumn;
      migReq.columnName = symInfo.name;
      migReq.newName = symInfo.name + "_v2";
    }
    if (!migReq.tableName.empty()) {
      const auto migPlan =
          compiler::planSchemaMigration(migReq, catalog, workspaceIndex, names);
      if (!migPlan.migrationSql.empty()) {
        const std::string title = "Generate Migration DDL Preview (" + symInfo.name + ")";
        const std::string prefix = source.empty() || source.back() == '\n' ? "\n" : "\n\n";
        compiler::TextEdit te{{source.size(), source.size()}, prefix + migPlan.migrationSql};
        std::string act = "{\"title\":";
        appendJsonEscaped(act, title);
        act += ",\"kind\":\"refactor.rewrite\",\"edit\":{\"changes\":{";
        appendJsonEscaped(act, uri);
        act += ":[" + makeTextEditJson(idx, te) + "]}}";
        act += ",\"command\":{\"title\":";
        appendJsonEscaped(act, title);
        act += ",\"command\":\"quesail.refactor.migrationPreview\",\"arguments\":[{\"uri\":";
        appendJsonEscaped(act, uri);
        act += ",\"tableName\":"; appendJsonEscaped(act, migReq.tableName);
        act += ",\"columnName\":"; appendJsonEscaped(act, migReq.columnName);
        act += ",\"newName\":"; appendJsonEscaped(act, migReq.newName);
        act += "}]}}";
        out.push_back(std::move(act));
      }
    }
  }

  return out;
}

std::string buildExecuteRefactoringCommandJson(
    std::string_view command,
    std::string_view argsJson,
    const std::string &docUri,
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::LanguageOptions &langOptions,
    const compiler::CatalogSnapshot *catalog,
    const compiler::SqlWorkspaceStubIndex *workspaceIndex,
    const compiler::NameResolutionContext &names) {
  const std::size_t startOff = extractJsonSizeField(argsJson, "startOffset").value_or(0);
  const std::size_t endOff = extractJsonSizeField(argsJson, "endOffset").value_or(startOff);
  const std::string newName = extractJsonStringField(argsJson, "newName").value_or("");
  const std::string schemaName = extractJsonStringField(argsJson, "schemaName").value_or(names.schema);
  const std::string objectName = extractJsonStringField(argsJson, "objectName")
                                     .value_or(extractJsonStringField(argsJson, "tableName").value_or(""));
  const std::string columnName = extractJsonStringField(argsJson, "columnName").value_or("");
  const std::string targetStr = extractJsonStringField(argsJson, "renameTarget").value_or("");

  if (command == "quesail.refactor.migrationPreview") {
    compiler::SchemaMigrationRequest migReq;
    migReq.dialect = dialect;
    migReq.extension = langOptions.extension;
    migReq.schemaName = schemaName;
    migReq.tableName = objectName;
    migReq.columnName = columnName;
    migReq.newName = newName.empty() ? (columnName.empty() ? objectName + "_v2" : columnName + "_v2") : newName;
    migReq.kind = columnName.empty() ? compiler::SchemaMigrationKind::RenameTable
                                     : compiler::SchemaMigrationKind::RenameColumn;
    const auto migPlan = compiler::planSchemaMigration(migReq, catalog, workspaceIndex, names);
    std::string out = "{\"safeToApply\":";
    out += (migPlan.safeToApply ? "true" : "false");
    out += ",\"migrationSql\":"; appendJsonEscaped(out, migPlan.migrationSql);
    out += ",\"impactSummary\":" + serializeImpactSummary(migPlan.impactSummary);
    out += ",\"orderedSteps\":" + serializeOrderedSteps(migPlan.orderedSteps);
    out += ",\"warnings\":[";
    for (std::size_t i = 0; i < migPlan.warnings.size(); ++i) {
      if (i) out.push_back(',');
      appendJsonEscaped(out, migPlan.warnings[i]);
    }
    out += "],\"blockingErrors\":[";
    for (std::size_t i = 0; i < migPlan.blockingErrors.size(); ++i) {
      if (i) out.push_back(',');
      appendJsonEscaped(out, migPlan.blockingErrors[i]);
    }
    out += "],\"dependentViews\":[";
    for (std::size_t i = 0; i < migPlan.dependentViews.size(); ++i) {
      if (i) out.push_back(',');
      appendJsonEscaped(out, migPlan.dependentViews[i]);
    }
    out += "],\"dependentRoutines\":[";
    for (std::size_t i = 0; i < migPlan.dependentRoutines.size(); ++i) {
      if (i) out.push_back(',');
      appendJsonEscaped(out, migPlan.dependentRoutines[i]);
    }
    out += "],\"dependentTriggers\":[";
    for (std::size_t i = 0; i < migPlan.dependentTriggers.size(); ++i) {
      if (i) out.push_back(',');
      appendJsonEscaped(out, migPlan.dependentTriggers[i]);
    }
    out += "]}";
    return out;
  }

  compiler::RefactoringRequest rreq;
  rreq.dialect = dialect;
  rreq.extension = langOptions.extension;
  rreq.uri = docUri;
  rreq.source = source;
  rreq.selection = {startOff, endOff};
  rreq.schemaName = schemaName;
  rreq.objectName = objectName;
  rreq.columnName = columnName;
  rreq.newName = newName;
  rreq.renameTarget = parseRenameTarget(targetStr);

  if (command == "quesail.refactor.subqueryToCte") {
    rreq.kind = compiler::RefactoringKind::SubqueryToCte;
  } else if (command == "quesail.refactor.cteToSubquery") {
    rreq.kind = compiler::RefactoringKind::CteToSubquery;
  } else if (command == "quesail.refactor.expandSelectStar") {
    rreq.kind = compiler::RefactoringKind::ExpandSelectStar;
  } else if (command == "quesail.refactor.extractCommonPredicate") {
    rreq.kind = compiler::RefactoringKind::ExtractCommonPredicate;
  } else if (command == "quesail.refactor.safeRenamePreview") {
    rreq.kind = compiler::RefactoringKind::SafeRenameSymbol;
  } else {
    return "null";
  }

  const auto plan = compiler::planRefactoring(rreq, catalog, workspaceIndex, names);
  return serializeRefactoringPlanJson(plan, docUri, source);
}

} // namespace quesail::sql::lsp
