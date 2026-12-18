#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {

std::string lowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string stripQuotesIdent(std::string_view raw) {
  if (raw.size() >= 2) {
    const char f = raw.front();
    const char b = raw.back();
    if ((f == '"' && b == '"') || (f == '`' && b == '`') || (f == '[' && b == ']')) {
      return std::string(raw.substr(1, raw.size() - 2));
    }
  }
  return std::string(raw);
}

std::uint64_t hashDocument(std::string_view text,
                           WorkspaceDocKind kind,
                           Dialect dialect,
                           SqlExtension ext) {
  std::uint64_t h = 14695981039346656037ULL;
  auto mixU64 = [&](std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      h ^= static_cast<unsigned char>((v >> (i * 8)) & 0xffu);
      h *= 1099511628211ULL;
    }
  };
  mixU64(static_cast<std::uint64_t>(kind));
  mixU64(static_cast<std::uint64_t>(dialect));
  mixU64(static_cast<std::uint64_t>(ext));
  for (unsigned char b : text) {
    h ^= b;
    h *= 1099511628211ULL;
  }
  return h;
}

std::string linePreviewAt(std::string_view sql, std::size_t offset) {
  if (sql.empty()) return {};
  const std::size_t pos = std::min(offset, sql.size() - 1);
  std::size_t start = pos;
  while (start > 0 && sql[start - 1] != '\n' && sql[start - 1] != '\r') --start;
  std::size_t end = pos;
  while (end < sql.size() && sql[end] != '\n' && sql[end] != '\r') ++end;
  while (start < end && (sql[start] == ' ' || sql[start] == '\t')) ++start;
  return std::string(sql.substr(start, std::min<std::size_t>(end - start, 120)));
}

bool needsIdentifierQuoting(std::string_view name) {
  if (name.empty()) return false;
  const unsigned char c0 = static_cast<unsigned char>(name.front());
  if (!std::isalpha(c0) && c0 != '_') return true;
  for (std::size_t i = 1; i < name.size(); ++i) {
    const unsigned char ch = static_cast<unsigned char>(name[i]);
    if (!std::isalnum(ch) && ch != '_') return true;
  }
  return false;
}

std::string formatForDialect(Dialect d, SqlExtension ext, const std::string &newName) {
  const std::string unquoted = stripQuotesIdent(newName);
  const auto desc = dialectDescriptor(DialectProfile{d, ext});
  const bool explicitQuotes =
      newName.size() >= 2 &&
      ((newName.front() == '"' && newName.back() == '"') ||
       (newName.front() == '`' && newName.back() == '`') ||
       (newName.front() == '[' && newName.back() == ']'));
  if (!explicitQuotes && !needsIdentifierQuoting(unquoted)) return unquoted;
  if (desc.quoteStyle == IdentifierQuoteStyle::Backtick) return "`" + unquoted + "`";
  if (desc.quoteStyle == IdentifierQuoteStyle::Bracket) return "[" + unquoted + "]";
  return "\"" + unquoted + "\"";
}

bool sameObjectName(std::string_view a, std::string_view b) {
  return lowerAscii(stripQuotesIdent(a)) == lowerAscii(stripQuotesIdent(b));
}

bool tokenMatchesObjectLastSegment(const std::vector<Token> &tokens,
                                   SourceRange range,
                                   std::string_view expectedName,
                                   SourceRange &outSegment,
                                   bool &outQuoted) {
  SourceRange lastRange{};
  bool lastQuoted = false;
  for (const auto &tk : tokens) {
    if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
    if (tk.range.end <= range.begin) continue;
    if (tk.range.begin >= range.end) break;
    if (tk.kind == TokenKind::Word || tk.kind == TokenKind::Identifier) {
      lastRange = tk.range;
      lastQuoted = (tk.kind == TokenKind::Identifier);
    }
  }
  if (lastRange.end > lastRange.begin) {
    outSegment = lastRange;
    outQuoted = lastQuoted;
    return true;
  }
  if (range.end > range.begin) {
    outSegment = range;
    outQuoted = false;
    return !expectedName.empty();
  }
  return false;
}

std::vector<WorkspaceReferenceHit> indexCompiledDocument(const std::string &uri,
                                                       WorkspaceDocKind docKind,
                                                       std::string_view sql,
                                                       const Compilation &comp) {
  std::vector<WorkspaceReferenceHit> hits;
  std::unordered_set<std::string> dedup;
  auto pushHit = [&](WorkspaceRefRole role, SourceRange range, std::string objName,
                     std::string colName, bool quoted) {
    if (objName.empty() || range.end <= range.begin || range.end > sql.size()) return;
    const std::string key = std::to_string(static_cast<int>(role)) + "|" +
                            std::to_string(range.begin) + ":" + std::to_string(range.end) + "|" +
                            lowerAscii(objName) + "|" + lowerAscii(colName);
    if (!dedup.insert(key).second) return;
    hits.push_back({uri, docKind, role, range, std::move(objName), std::move(colName),
                    linePreviewAt(sql, range.begin), quoted});
  };

  for (const auto &stmt : comp.model.queries) {
    std::unordered_set<std::string> cteNames;
    for (const auto &cte : stmt.ctes) {
      cteNames.insert(lowerAscii(cte.name));
    }

    const bool isViewContext =
        (docKind == WorkspaceDocKind::DatabaseView || stmt.kind == StatementKind::Create);

    // 1. Target relation for DDL / DML writes
    if (stmt.target && !stmt.target->name.empty()) {
      const std::string targetObj = stmt.target->name.back();
      SourceRange seg{};
      bool quoted = false;
      if (tokenMatchesObjectLastSegment(comp.tokens, stmt.target->sourceNameOrigin, targetObj,
                                        seg, quoted)) {
        const WorkspaceRefRole role =
            (stmt.kind == StatementKind::Create || stmt.kind == StatementKind::Alter)
                ? WorkspaceRefRole::DdlDefinition
                : WorkspaceRefRole::Write;
        pushHit(role, seg, targetObj, {}, quoted);
      }
      // Target columns in INSERT (...)
      for (std::size_t ci = 0; ci < stmt.columns.size(); ++ci) {
        for (const auto &tk : comp.tokens) {
          if (tk.range.begin >= stmt.origin.begin && tk.range.end <= stmt.origin.end &&
              (tk.kind == TokenKind::Word || tk.kind == TokenKind::Identifier) &&
              sameObjectName(tk.value, stmt.columns[ci])) {
            if (tk.range.begin > stmt.target->sourceNameOrigin.end) {
              pushHit(WorkspaceRefRole::Write, tk.range, targetObj, stmt.columns[ci],
                      tk.kind == TokenKind::Identifier);
              break;
            }
          }
        }
      }
    }

    // 2. FROM / JOIN table reads and view dependencies
    for (const auto &tbl : stmt.tables) {
      if (tbl.pseudo || tbl.query != 0 || tbl.name.empty()) continue;
      if (stmt.target &&
          tbl.sourceNameOrigin.begin == stmt.target->sourceNameOrigin.begin &&
          tbl.sourceNameOrigin.end == stmt.target->sourceNameOrigin.end) {
        continue;
      }
      const std::string objName = tbl.name.back();
      if (cteNames.count(lowerAscii(objName))) continue;
      SourceRange seg{};
      bool quoted = false;
      if (tokenMatchesObjectLastSegment(comp.tokens, tbl.sourceNameOrigin, objName, seg, quoted)) {
        const WorkspaceRefRole role =
            isViewContext && docKind == WorkspaceDocKind::DatabaseView
                ? WorkspaceRefRole::ViewDependency
                : WorkspaceRefRole::Read;
        pushHit(role, seg, objName, {}, quoted);
      }
    }

    // 3. Column references bound or qualified to concrete relations
    for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
      const auto &e = stmt.expressions[ei];
      if (e.kind != ExprKind::Name || e.name.empty() ||
          e.origin.end <= e.origin.begin || e.origin.end > sql.size()) {
        continue;
      }
      std::string ownerObj;
      if (e.binding && e.binding->scope == stmt.id && e.binding->table < stmt.tables.size()) {
        const auto &tbl = stmt.tables[e.binding->table];
        if (!tbl.pseudo && !tbl.query && !tbl.name.empty() &&
            !cteNames.count(lowerAscii(tbl.name.back()))) {
          ownerObj = tbl.name.back();
        }
      } else if (e.name.size() >= 2) {
        const std::string &qual = e.name[e.name.size() - 2];
        for (const auto &tbl : stmt.tables) {
          if (tbl.pseudo || tbl.query || tbl.name.empty()) continue;
          if (cteNames.count(lowerAscii(tbl.name.back()))) continue;
          if ((!tbl.alias.empty() && sameObjectName(tbl.alias, qual)) ||
              sameObjectName(tbl.name.back(), qual)) {
            ownerObj = tbl.name.back();
            break;
          }
        }
      } else if (stmt.tables.size() == 1) {
        const auto &tbl = stmt.tables.front();
        if (!tbl.pseudo && !tbl.query && !tbl.name.empty() &&
            !cteNames.count(lowerAscii(tbl.name.back()))) {
          ownerObj = tbl.name.back();
        }
      }
      if (ownerObj.empty()) continue;

      SourceRange colSeg{};
      bool colQuoted = false;
      if (tokenMatchesObjectLastSegment(comp.tokens, e.origin, e.name.back(), colSeg, colQuoted)) {
        const WorkspaceRefRole colRole =
            docKind == WorkspaceDocKind::DatabaseView ? WorkspaceRefRole::ViewDependency
                                                      : WorkspaceRefRole::Read;
        pushHit(colRole, colSeg, ownerObj, e.name.back(), colQuoted);
      }
    }
  }

  // Fallback DDL token detection when DDL syntax is only partially captured in ModelProgram
  if (comp.syntaxValid) {
    for (std::size_t ti = 0; ti + 2 < comp.tokens.size(); ++ti) {
      const auto &tk0 = comp.tokens[ti];
      const auto &tk1 = comp.tokens[ti + 1];
      if (tk0.kind != TokenKind::Word) continue;
      if ((sameObjectName(tk0.value, "CREATE") || sameObjectName(tk0.value, "ALTER") ||
           sameObjectName(tk0.value, "DROP")) &&
          tk1.kind == TokenKind::Word &&
          (sameObjectName(tk1.value, "TABLE") || sameObjectName(tk1.value, "VIEW") ||
           sameObjectName(tk1.value, "FUNCTION") || sameObjectName(tk1.value, "PROCEDURE"))) {
        std::size_t nameIdx = ti + 2;
        if (nameIdx + 2 < comp.tokens.size() && sameObjectName(comp.tokens[nameIdx].value, "OR") &&
            sameObjectName(comp.tokens[nameIdx + 1].value, "REPLACE")) {
          nameIdx += 2;
        }
        while (nameIdx < comp.tokens.size() && comp.tokens[nameIdx].kind == TokenKind::Comment) {
          ++nameIdx;
        }
        if (nameIdx + 2 < comp.tokens.size() && sameObjectName(comp.tokens[nameIdx].value, "IF")) {
          if (sameObjectName(comp.tokens[nameIdx + 1].value, "NOT")) nameIdx += 3;
          else nameIdx += 2;
        }
        if (nameIdx < comp.tokens.size() &&
            (comp.tokens[nameIdx].kind == TokenKind::Word ||
             comp.tokens[nameIdx].kind == TokenKind::Identifier)) {
          // Handle schema.obj
          while (nameIdx + 2 < comp.tokens.size() &&
                 comp.tokens[nameIdx + 1].kind == TokenKind::Symbol &&
                 comp.tokens[nameIdx + 1].value == ".") {
            nameIdx += 2;
          }
          const auto &objTk = comp.tokens[nameIdx];
          pushHit(WorkspaceRefRole::DdlDefinition, objTk.range, stripQuotesIdent(objTk.value), {},
                  objTk.kind == TokenKind::Identifier);
        }
      }
    }
  }

  return hits;
}

} // namespace

SqlWorkspaceStubIndex::SqlWorkspaceStubIndex(std::size_t maxDocuments, std::size_t maxDocBytes)
    : maxDocuments_(std::max<std::size_t>(1, maxDocuments)),
      maxDocBytes_(std::max<std::size_t>(1024, maxDocBytes)) {}

bool SqlWorkspaceStubIndex::upsertDocument(std::string uri,
                                           WorkspaceDocKind docKind,
                                           Dialect dialect,
                                           std::string_view sql,
                                           LanguageOptions options) {
  if (uri.empty()) return false;
  const std::string_view clamped =
      sql.size() > maxDocBytes_ ? sql.substr(0, maxDocBytes_) : sql;
  const std::uint64_t newHash = hashDocument(clamped, docKind, dialect, options.extension);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (const auto it = docs_.find(uri); it != docs_.end() && it->second.contentHash == newHash) {
      it->second.stamp = nextStamp_++;
      return false;
    }
  }

  const auto comp = compile(dialect, std::string(clamped), options, nullptr, {}, uri);
  std::vector<WorkspaceReferenceHit> extracted;
  if (comp) {
    extracted = indexCompiledDocument(uri, docKind, clamped, *comp);
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (docs_.find(uri) == docs_.end() && docs_.size() >= maxDocuments_) {
    std::string evictUri;
    std::uint64_t oldest = std::uint64_t(-1);
    for (const auto &kv : docs_) {
      if (kv.second.stamp < oldest) {
        oldest = kv.second.stamp;
        evictUri = kv.first;
      }
    }
    if (!evictUri.empty()) docs_.erase(evictUri);
  }

  StubEntry entry;
  entry.uri = uri;
  entry.docKind = docKind;
  entry.dialect = dialect;
  entry.extension = options.extension;
  entry.contentHash = newHash;
  entry.stamp = nextStamp_++;
  entry.hits = std::move(extracted);
  docs_[std::move(uri)] = std::move(entry);
  return true;
}

void SqlWorkspaceStubIndex::removeDocument(std::string_view uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  docs_.erase(std::string(uri));
}

void SqlWorkspaceStubIndex::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  docs_.clear();
}

std::size_t SqlWorkspaceStubIndex::documentCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return docs_.size();
}

std::vector<WorkspaceReferenceHit> SqlWorkspaceStubIndex::findUsages(
    std::string_view objectName,
    std::string_view columnName) const {
  std::vector<WorkspaceReferenceHit> out;
  if (objectName.empty()) return out;
  const bool matchCol = !columnName.empty();

  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto &kv : docs_) {
    for (const auto &hit : kv.second.hits) {
      if (!sameObjectName(hit.objectName, objectName)) continue;
      if (matchCol) {
        if (!sameObjectName(hit.columnName, columnName)) continue;
      } else {
        if (!hit.columnName.empty()) continue;
      }
      out.push_back(hit);
    }
  }
  std::sort(out.begin(), out.end(), [](const WorkspaceReferenceHit &a, const WorkspaceReferenceHit &b) {
    if (a.uri != b.uri) return a.uri < b.uri;
    return a.range.begin < b.range.begin;
  });
  return out;
}

WorkspaceImpactReport SqlWorkspaceStubIndex::analyzeImpact(
    std::string_view objectName,
    std::string_view columnName) const {
  WorkspaceImpactReport report;
  report.targetObject = stripQuotesIdent(objectName);
  report.targetColumn = stripQuotesIdent(columnName);
  report.hits = findUsages(objectName, columnName);

  std::unordered_set<std::string> seenUris;
  for (const auto &h : report.hits) {
    if (seenUris.insert(h.uri).second) report.affectedUris.push_back(h.uri);
    switch (h.role) {
    case WorkspaceRefRole::Read: ++report.readCount; break;
    case WorkspaceRefRole::Write: ++report.writeCount; break;
    case WorkspaceRefRole::DdlDefinition: ++report.ddlCount; break;
    case WorkspaceRefRole::ViewDependency: ++report.viewDependencyCount; break;
    }
  }
  return report;
}

WorkspaceRenamePlan SqlWorkspaceStubIndex::computeWorkspaceRename(
    std::string_view oldObjectName,
    std::string_view newObjectName) const {
  WorkspaceRenamePlan plan;
  plan.oldName = stripQuotesIdent(oldObjectName);
  const std::string trimmedNew = [&] {
    std::size_t b = 0, e = newObjectName.size();
    while (b < e && std::isspace(static_cast<unsigned char>(newObjectName[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(newObjectName[e - 1]))) --e;
    return std::string(newObjectName.substr(b, e - b));
  }();
  if (plan.oldName.empty() || trimmedNew.empty()) {
    plan.error = "Object name and replacement name must not be empty";
    return plan;
  }
  plan.newName = stripQuotesIdent(trimmedNew);

  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<std::string> uris;
  uris.reserve(docs_.size());
  for (const auto &kv : docs_) uris.push_back(kv.first);
  std::sort(uris.begin(), uris.end());

  for (const auto &uri : uris) {
    const auto &entry = docs_.at(uri);
    std::vector<TextEdit> edits;
    const std::string formatted = formatForDialect(entry.dialect, entry.extension, trimmedNew);
    for (const auto &hit : entry.hits) {
      if (!hit.columnName.empty() || !sameObjectName(hit.objectName, plan.oldName)) continue;
      if (!edits.empty() && hit.range.begin < edits.back().range.end) continue;
      edits.push_back({hit.range, formatted});
    }
    if (!edits.empty()) {
      plan.totalReplacements += edits.size();
      plan.fileEdits.push_back({uri, entry.dialect, std::move(edits)});
    }
  }

  if (plan.fileEdits.empty()) {
    plan.error = "No workspace references found for '" + plan.oldName + "'";
    return plan;
  }
  plan.ok = true;
  return plan;
}

} // namespace quesail::sql::compiler
