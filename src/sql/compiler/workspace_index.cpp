#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#if defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9
#define QUESAIL_SQL_NO_STD_FILESYSTEM 1
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstdio>
#include <cwchar>
#include <windows.h>
#else
#include <filesystem>
#endif
#include <fstream>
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

std::uint64_t hashMetadata(std::uint64_t h, const WorkspaceObjectMetadata &m) {
  auto mixStr = [&](std::string_view s) {
    for (unsigned char b : s) {
      h ^= b;
      h *= 1099511628211ULL;
    }
    h ^= 0xffu;
    h *= 1099511628211ULL;
  };
  mixStr(m.schemaName);
  mixStr(m.objectName);
  mixStr(m.objectKind);
  mixStr(m.signature);
  mixStr(m.definition);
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

#ifndef QUESAIL_SQL_NO_STD_FILESYSTEM
std::string pathToFileUri(const std::filesystem::path &path) {
  std::error_code ec;
  std::filesystem::path norm = std::filesystem::weakly_canonical(path, ec);
  if (ec) norm = path.lexically_normal();
  std::string generic = norm.generic_string();
  if (generic.empty()) return {};
  if (generic.front() == '/') return "file://" + generic;
  return "file:///" + generic;
}

bool isSqlFileExtension(const std::filesystem::path &p) {
  const std::string ext = lowerAscii(p.extension().string());
  return ext == ".sql";
}

bool isSkippedDirectoryName(const std::string &name) {
  if (name.empty() || name == "." || name == "..") return false;
  if (name.front() == '.') return true;
  const std::string low = lowerAscii(name);
  return low == "node_modules" || low == "build" || low == "target" || low == "dist" ||
         low == "__pycache__";
}

std::int64_t fileMtimeNs(const std::filesystem::path &p, std::error_code &ec) {
  const auto ftime = std::filesystem::last_write_time(p, ec);
  if (ec) return 0;
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(ftime.time_since_epoch());
  return static_cast<std::int64_t>(ns.count());
}
#else
std::wstring utf8ToWide(const std::string &utf8) {
  if (utf8.empty()) return {};
  const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                         nullptr, 0);
  if (needed <= 0) return {};
  std::wstring wide(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &wide[0], needed);
  return wide;
}

std::string wideToUtf8(const std::wstring &wide) {
  if (wide.empty()) return {};
  const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return {};
  std::string utf8(static_cast<std::size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), &utf8[0], needed,
                      nullptr, nullptr);
  return utf8;
}

std::string pathToFileUri(const std::string &path) {
  const std::wstring wpath = utf8ToWide(path);
  std::string generic = path;
  if (!wpath.empty()) {
    const DWORD needed = GetFullPathNameW(wpath.c_str(), 0, nullptr, nullptr);
    if (needed > 1) {
      std::wstring full(static_cast<std::size_t>(needed), L'\0');
      const DWORD written = GetFullPathNameW(wpath.c_str(), needed, &full[0], nullptr);
      if (written > 0 && written < needed) {
        full.resize(written);
        generic = wideToUtf8(full);
      }
    }
  }
  std::replace(generic.begin(), generic.end(), '\\', '/');
  if (generic.empty()) return {};
  if (generic.front() == '/') return "file://" + generic;
  return "file:///" + generic;
}

bool isSqlFileExtension(const std::string &path) {
  const std::size_t sep = path.find_last_of("/\\");
  const std::size_t dot = path.find_last_of('.');
  if (dot == std::string::npos || (sep != std::string::npos && dot < sep)) return false;
  return lowerAscii(path.substr(dot)) == ".sql";
}

bool isSkippedDirectoryName(const std::string &name) {
  if (name.empty() || name == "." || name == "..") return false;
  if (name.front() == '.') return true;
  const std::string low = lowerAscii(name);
  return low == "node_modules" || low == "build" || low == "target" || low == "dist" ||
         low == "__pycache__";
}

bool ensureParentDirectoriesWin(const std::string &filePath) {
  const std::size_t sep = filePath.find_last_of("/\\");
  if (sep == std::string::npos || sep == 0) return true;
  const std::string parent = filePath.substr(0, sep);
  std::string cur;
  cur.reserve(parent.size());
  for (std::size_t i = 0; i < parent.size(); ++i) {
    const char ch = parent[i];
    cur.push_back(ch);
    const bool atSep = (ch == '/' || ch == '\\');
    const bool atEnd = (i + 1 == parent.size());
    if (!atSep && !atEnd) continue;
    std::string dir = atSep ? cur.substr(0, cur.size() - 1) : cur;
    if (dir.empty() || (dir.size() == 2 && dir[1] == ':')) continue;
    const std::wstring wdir = utf8ToWide(dir);
    if (!wdir.empty() && !CreateDirectoryW(wdir.c_str(), nullptr)) {
      if (GetLastError() != ERROR_ALREADY_EXISTS) return false;
    }
  }
  return true;
}

bool writeBinaryFileWin(const std::string &path, const std::string &payload) {
  const std::wstring wpath = utf8ToWide(path);
  if (wpath.empty()) return false;
  FILE *fp = _wfopen(wpath.c_str(), L"wb");
  if (!fp) return false;
  const std::size_t written =
      payload.empty() ? 0 : std::fwrite(payload.data(), 1, payload.size(), fp);
  const bool flushOk = std::fflush(fp) == 0;
  const bool closeOk = std::fclose(fp) == 0;
  return written == payload.size() && flushOk && closeOk;
}

bool readBinaryFileWin(const std::string &path, std::uint64_t expectedSize, std::string &out) {
  const std::wstring wpath = utf8ToWide(path);
  if (wpath.empty()) return false;
  FILE *fp = _wfopen(wpath.c_str(), L"rb");
  if (!fp) return false;
  out.assign(static_cast<std::size_t>(expectedSize), '\0');
  const std::size_t got =
      expectedSize == 0 ? 0 : std::fread(&out[0], 1, static_cast<std::size_t>(expectedSize), fp);
  std::fclose(fp);
  return got == static_cast<std::size_t>(expectedSize);
}
#endif

void appendU32(std::string &buf, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) buf.push_back(static_cast<char>((v >> (i * 8)) & 0xffU));
}

void appendU64(std::string &buf, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) buf.push_back(static_cast<char>((v >> (i * 8)) & 0xffU));
}

void appendString(std::string &buf, std::string_view s) {
  const std::uint32_t len = static_cast<std::uint32_t>(
      std::min<std::size_t>(s.size(), 16 * 1024 * 1024));
  appendU32(buf, len);
  buf.append(s.data(), len);
}

bool readU32(const std::string &buf, std::size_t &pos, std::uint32_t &out) {
  if (pos + 4 > buf.size()) return false;
  std::uint32_t v = 0;
  for (int i = 0; i < 4; ++i) {
    v |= static_cast<std::uint32_t>(static_cast<unsigned char>(buf[pos + i])) << (i * 8);
  }
  pos += 4;
  out = v;
  return true;
}

bool readU64(const std::string &buf, std::size_t &pos, std::uint64_t &out) {
  if (pos + 8 > buf.size()) return false;
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) {
    v |= static_cast<std::uint64_t>(static_cast<unsigned char>(buf[pos + i])) << (i * 8);
  }
  pos += 8;
  out = v;
  return true;
}

bool readString(const std::string &buf, std::size_t &pos, std::string &out,
                std::size_t maxLen = 1024 * 1024) {
  std::uint32_t len = 0;
  if (!readU32(buf, pos, len) || len > maxLen || pos + len > buf.size()) return false;
  out.assign(buf, pos, len);
  pos += len;
  return true;
}

std::uint64_t fnv1aPayloadHash(std::string_view data) {
  std::uint64_t h = 14695981039346656037ULL;
  for (unsigned char b : data) {
    h ^= b;
    h *= 1099511628211ULL;
  }
  return h;
}

bool extractDollarQuotedBody(std::string_view tokText,
                             std::string_view &delimOut,
                             std::string_view &bodyOut) {
  if (tokText.size() < 4 || tokText.front() != '$') return false;
  const std::size_t second = tokText.find('$', 1);
  if (second == std::string_view::npos) return false;
  for (std::size_t i = 1; i < second; ++i) {
    const unsigned char c = static_cast<unsigned char>(tokText[i]);
    if (std::isspace(c) || c == '$') return false;
  }
  const std::string_view delim = tokText.substr(0, second + 1);
  if (tokText.size() < delim.size() * 2) return false;
  if (tokText.substr(tokText.size() - delim.size()) != delim) return false;
  delimOut = delim;
  bodyOut = tokText.substr(delim.size(), tokText.size() - delim.size() * 2);
  return true;
}

bool locateBeginEndInnerSlice(std::string_view body,
                              std::size_t &innerOffset,
                              std::size_t &innerLen) {
  auto isIdentChar = [](unsigned char c) {
    return std::isalnum(c) || c == '_';
  };
  std::size_t beginEnd = std::string_view::npos;
  std::size_t lastEndPos = std::string_view::npos;
  std::size_t pos = 0;
  while (pos < body.size()) {
    while (pos < body.size() && !isIdentChar(static_cast<unsigned char>(body[pos]))) ++pos;
    const std::size_t start = pos;
    while (pos < body.size() && isIdentChar(static_cast<unsigned char>(body[pos]))) ++pos;
    const std::string_view word = body.substr(start, pos - start);
    if (beginEnd == std::string_view::npos && sameObjectName(word, "BEGIN")) {
      beginEnd = pos;
    } else if (sameObjectName(word, "END")) {
      lastEndPos = start;
    }
  }
  if (beginEnd == std::string_view::npos || lastEndPos == std::string_view::npos ||
      lastEndPos <= beginEnd) {
    return false;
  }
  innerOffset = beginEnd;
  innerLen = lastEndPos - beginEnd;
  return true;
}

std::vector<WorkspaceReferenceHit> indexCompiledDocument(const std::string &uri,
                                                       WorkspaceDocKind docKind,
                                                       Dialect dialect,
                                                       const LanguageOptions &options,
                                                       std::string_view sql,
                                                       const Compilation &comp,
                                                       int depth = 0) {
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
      if (!isModelNameExpr(e) || e.name.empty() ||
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
      if (ownerObj.empty() && stmt.tables.empty() && stmt.target && !stmt.target->name.empty()) {
        ownerObj = stmt.target->name.back();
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

  // Fallback DDL token detection for procedural/trigger DDL or partially captured ModelProgram
  {
    auto skipComments = [&](std::size_t &idx) {
      while (idx < comp.tokens.size() && comp.tokens[idx].kind == TokenKind::Comment) ++idx;
    };
    auto readQualifiedLastToken = [&](std::size_t &idx) -> const Token * {
      skipComments(idx);
      if (idx >= comp.tokens.size() ||
          (comp.tokens[idx].kind != TokenKind::Word &&
           comp.tokens[idx].kind != TokenKind::Identifier)) {
        return nullptr;
      }
      while (idx + 2 < comp.tokens.size() &&
             comp.tokens[idx + 1].kind == TokenKind::Symbol &&
             comp.tokens[idx + 1].value == ".") {
        idx += 2;
      }
      return &comp.tokens[idx];
    };
    for (std::size_t ti = 0; ti + 2 < comp.tokens.size(); ++ti) {
      const auto &tk0 = comp.tokens[ti];
      if (tk0.kind != TokenKind::Word) continue;
      if (!sameObjectName(tk0.value, "CREATE") && !sameObjectName(tk0.value, "ALTER") &&
          !sameObjectName(tk0.value, "DROP")) {
        continue;
      }
      std::size_t kindIdx = ti + 1;
      skipComments(kindIdx);
      while (kindIdx < comp.tokens.size() && comp.tokens[kindIdx].kind == TokenKind::Word) {
        const auto &kw = comp.tokens[kindIdx].value;
        if (sameObjectName(kw, "OR") && kindIdx + 1 < comp.tokens.size() &&
            sameObjectName(comp.tokens[kindIdx + 1].value, "REPLACE")) {
          kindIdx += 2;
        } else if (sameObjectName(kw, "CONSTRAINT") || sameObjectName(kw, "MATERIALIZED") ||
                   sameObjectName(kw, "TEMPORARY") || sameObjectName(kw, "TEMP")) {
          ++kindIdx;
        } else {
          break;
        }
        skipComments(kindIdx);
      }
      if (kindIdx >= comp.tokens.size() || comp.tokens[kindIdx].kind != TokenKind::Word) continue;
      const auto &tk1 = comp.tokens[kindIdx];
      const bool isTrigger = sameObjectName(tk1.value, "TRIGGER");
      if (!sameObjectName(tk1.value, "TABLE") && !sameObjectName(tk1.value, "VIEW") &&
          !sameObjectName(tk1.value, "FUNCTION") && !sameObjectName(tk1.value, "PROCEDURE") &&
          !isTrigger && !sameObjectName(tk1.value, "PACKAGE")) {
        continue;
      }
      std::size_t nameIdx = kindIdx + 1;
      skipComments(nameIdx);
      if (nameIdx + 1 < comp.tokens.size() && sameObjectName(comp.tokens[nameIdx].value, "IF")) {
        if (sameObjectName(comp.tokens[nameIdx + 1].value, "NOT")) nameIdx += 3;
        else nameIdx += 2;
      }
      if (const Token *objTk = readQualifiedLastToken(nameIdx)) {
        pushHit(WorkspaceRefRole::DdlDefinition, objTk->range, stripQuotesIdent(objTk->value), {},
                objTk->kind == TokenKind::Identifier);
      }
      if (isTrigger) {
        for (std::size_t scan = nameIdx + 1; scan < comp.tokens.size(); ++scan) {
          const auto &sk = comp.tokens[scan];
          if (sk.kind == TokenKind::Symbol && sk.value == ";") break;
          if (sk.kind != TokenKind::Word) continue;
          if (sameObjectName(sk.value, "FOR") || sameObjectName(sk.value, "BEGIN") ||
              sameObjectName(sk.value, "AS") || sameObjectName(sk.value, "EXECUTE") ||
              sameObjectName(sk.value, "WHEN") || sameObjectName(sk.value, "REFERENCING")) {
            break;
          }
          if (sameObjectName(sk.value, "ON")) {
            std::size_t tblIdx = scan + 1;
            if (const Token *tblTk = readQualifiedLastToken(tblIdx)) {
              pushHit(WorkspaceRefRole::DdlDefinition, tblTk->range, stripQuotesIdent(tblTk->value),
                      {}, tblTk->kind == TokenKind::Identifier);
            }
            break;
          }
        }
      }
    }
  }

  // Recurse into dollar-quoted routine/trigger bodies (e.g. PL/pgSQL $$ ... $$).
  if (depth < 2) {
    for (const auto &tok : comp.tokens) {
      if (tok.kind != TokenKind::String || tok.range.end <= tok.range.begin ||
          tok.range.end > sql.size()) {
        continue;
      }
      const std::string_view raw = sql.substr(tok.range.begin, tok.range.end - tok.range.begin);
      std::string_view delim, body;
      if (!extractDollarQuotedBody(raw, delim, body) || body.empty()) continue;
      const std::size_t bodyOffset = tok.range.begin + delim.size();
      auto emitInner = [&](std::string_view slice, std::size_t sliceOffset) {
        if (slice.empty()) return false;
        const auto subComp = compile(dialect, std::string(slice), options, nullptr, {}, uri);
        if (!subComp) return false;
        const bool hadQueries = !subComp->model.queries.empty();
        const auto subHits =
            indexCompiledDocument(uri, docKind, dialect, options, slice, *subComp, depth + 1);
        for (const auto &sh : subHits) {
          pushHit(sh.role, {sh.range.begin + sliceOffset, sh.range.end + sliceOffset},
                  sh.objectName, sh.columnName, sh.quoted);
        }
        if (!hadQueries && subHits.empty()) {
          // Lexical table-reference fallback for procedural statements (e.g. PL/pgSQL PERFORM ... FROM tbl).
          for (std::size_t ti = 0; ti + 1 < subComp->tokens.size(); ++ti) {
            const auto &kw = subComp->tokens[ti];
            if (kw.kind != TokenKind::Word) continue;
            const bool isFromJoin = sameObjectName(kw.value, "FROM") ||
                                    sameObjectName(kw.value, "JOIN") ||
                                    sameObjectName(kw.value, "UPDATE") ||
                                    sameObjectName(kw.value, "INTO");
            if (!isFromJoin) continue;
            std::size_t ni = ti + 1;
            while (ni < subComp->tokens.size() && subComp->tokens[ni].kind == TokenKind::Comment) ++ni;
            if (ni < subComp->tokens.size() && subComp->tokens[ni].kind == TokenKind::Word &&
                sameObjectName(subComp->tokens[ni].value, "ONLY")) {
              ++ni;
              while (ni < subComp->tokens.size() && subComp->tokens[ni].kind == TokenKind::Comment) ++ni;
            }
            if (ni >= subComp->tokens.size() ||
                (subComp->tokens[ni].kind != TokenKind::Word &&
                 subComp->tokens[ni].kind != TokenKind::Identifier)) continue;
            while (ni + 2 < subComp->tokens.size() &&
                   subComp->tokens[ni + 1].kind == TokenKind::Symbol &&
                   subComp->tokens[ni + 1].value == ".") {
              ni += 2;
            }
            const auto &tblTk = subComp->tokens[ni];
            if (sameObjectName(tblTk.value, "SELECT") || sameObjectName(tblTk.value, "VALUES") ||
                sameObjectName(tblTk.value, "LATERAL") || sameObjectName(tblTk.value, "UNNEST")) continue;
            pushHit(WorkspaceRefRole::Read,
                    {tblTk.range.begin + sliceOffset, tblTk.range.end + sliceOffset},
                    stripQuotesIdent(tblTk.value), {}, tblTk.kind == TokenKind::Identifier);
          }
        }
        return hadQueries || !subHits.empty();
      };
      if (!emitInner(body, bodyOffset)) {
        std::size_t innerOff = 0, innerLen = 0;
        if (locateBeginEndInnerSlice(body, innerOff, innerLen)) {
          emitInner(body.substr(innerOff, innerLen), bodyOffset + innerOff);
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

std::uint64_t SqlWorkspaceStubIndex::computeDocumentHash(
    std::string_view clampedSql,
    WorkspaceDocKind docKind,
    Dialect dialect,
    SqlExtension ext,
    const WorkspaceObjectMetadata &metadata) {
  return hashMetadata(hashDocument(clampedSql, docKind, dialect, ext), metadata);
}

std::vector<WorkspaceReferenceHit> SqlWorkspaceStubIndex::parseDocumentHits(
    const std::string &uri,
    WorkspaceDocKind docKind,
    Dialect dialect,
    const LanguageOptions &options,
    std::string_view clampedSql) {
  const auto comp = compile(dialect, std::string(clampedSql), options, nullptr, {}, uri);
  if (!comp) return {};
  return indexCompiledDocument(uri, docKind, dialect, options, clampedSql, *comp);
}

bool SqlWorkspaceStubIndex::upsertDocument(std::string uri,
                                           WorkspaceDocKind docKind,
                                           Dialect dialect,
                                           std::string_view sql,
                                           LanguageOptions options) {
  return upsertDatabaseObject(std::move(uri), docKind, dialect, sql, {}, options);
}

bool SqlWorkspaceStubIndex::upsertDatabaseObject(std::string uri,
                                                 WorkspaceDocKind docKind,
                                                 Dialect dialect,
                                                 std::string_view sql,
                                                 WorkspaceObjectMetadata metadata,
                                                 LanguageOptions options) {
  if (uri.empty()) return false;
  const std::string_view clamped =
      sql.size() > maxDocBytes_ ? sql.substr(0, maxDocBytes_) : sql;
  const std::uint64_t newHash =
      hashMetadata(hashDocument(clamped, docKind, dialect, options.extension), metadata);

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
    extracted = indexCompiledDocument(uri, docKind, dialect, options, clamped, *comp);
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
  if (metadata.definition.empty() &&
      (docKind == WorkspaceDocKind::DatabaseView ||
       docKind == WorkspaceDocKind::DatabaseRoutine ||
       docKind == WorkspaceDocKind::DatabaseTrigger)) {
    metadata.definition = std::string(clamped);
  }
  entry.metadata = std::move(metadata);
  entry.hits = std::move(extracted);
  docs_[std::move(uri)] = std::move(entry);
  return true;
}

bool SqlWorkspaceStubIndex::getRecord(std::string_view uri, WorkspaceStubRecord &out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = docs_.find(std::string(uri));
  if (it == docs_.end()) return false;
  const auto &e = it->second;
  out = WorkspaceStubRecord{
      e.uri, e.docKind, e.dialect, e.extension, e.contentHash,
      e.mtimeNs, e.byteSize, e.metadata, e.hits};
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

std::vector<std::string> SqlWorkspaceStubIndex::declaredObjectNames(std::string_view uri) const {
  std::vector<std::string> out;
  std::unordered_set<std::string> seen;
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = docs_.find(std::string(uri));
  if (it == docs_.end()) return out;
  for (const auto &hit : it->second.hits) {
    if (hit.role != WorkspaceRefRole::DdlDefinition || hit.objectName.empty()) continue;
    const std::string norm = lowerAscii(stripQuotesIdent(hit.objectName));
    if (seen.insert(norm).second) out.push_back(norm);
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::vector<std::string> SqlWorkspaceStubIndex::affectedDocumentsForDeclarationChange(
    std::string_view changedUri,
    const std::vector<std::string> &previousDeclaredNames,
    const std::vector<std::string> &currentDeclaredNames) const {
  std::unordered_set<std::string> targetNames;
  for (const auto &n : previousDeclaredNames) {
    if (!n.empty()) targetNames.insert(lowerAscii(stripQuotesIdent(n)));
  }
  for (const auto &n : currentDeclaredNames) {
    if (!n.empty()) targetNames.insert(lowerAscii(stripQuotesIdent(n)));
  }
  if (targetNames.empty()) return {};

  std::vector<std::string> affected;
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto &kv : docs_) {
    if (kv.first == changedUri) continue;
    bool matches = false;
    for (const auto &hit : kv.second.hits) {
      if (hit.objectName.empty()) continue;
      if (targetNames.count(lowerAscii(stripQuotesIdent(hit.objectName))) != 0) {
        matches = true;
        break;
      }
    }
    if (matches) affected.push_back(kv.first);
  }
  std::sort(affected.begin(), affected.end());
  return affected;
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
    if (seenUris.insert(h.uri).second) {
      report.affectedUris.push_back(h.uri);
      switch (h.docKind) {
      case WorkspaceDocKind::QueryTab: ++report.queryTabCount; break;
      case WorkspaceDocKind::ScriptFile: ++report.scriptFileCount; break;
      case WorkspaceDocKind::DatabaseView: ++report.viewCount; break;
      case WorkspaceDocKind::DatabaseRoutine: ++report.routineCount; break;
      case WorkspaceDocKind::DatabaseTrigger: ++report.triggerCount; break;
      }
    }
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
  if (!sameObjectName(plan.oldName, plan.newName)) {
    for (const auto &uri : uris) {
      const auto &entry = docs_.at(uri);
      for (const auto &hit : entry.hits) {
        if (hit.columnName.empty() && sameObjectName(hit.objectName, plan.newName)) {
          plan.conflicts.push_back(uri);
          break;
        }
      }
    }
  }
  plan.ok = true;
  return plan;
}

WorkspaceRenamePlan SqlWorkspaceStubIndex::computeWorkspaceColumnRename(
    std::string_view objectName,
    std::string_view oldColumnName,
    std::string_view newColumnName) const {
  WorkspaceRenamePlan plan;
  const std::string targetObj = stripQuotesIdent(objectName);
  plan.oldName = stripQuotesIdent(oldColumnName);
  const std::string trimmedNew = [&] {
    std::size_t b = 0, e = newColumnName.size();
    while (b < e && std::isspace(static_cast<unsigned char>(newColumnName[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(newColumnName[e - 1]))) --e;
    return std::string(newColumnName.substr(b, e - b));
  }();
  if (targetObj.empty() || plan.oldName.empty() || trimmedNew.empty()) {
    plan.error = "Object name, column name, and replacement name must not be empty";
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
      if (hit.columnName.empty()) continue;
      if (!sameObjectName(hit.objectName, targetObj) || !sameObjectName(hit.columnName, plan.oldName))
        continue;
      if (!edits.empty() && hit.range.begin < edits.back().range.end) continue;
      edits.push_back({hit.range, formatted});
    }
    if (!edits.empty()) {
      plan.totalReplacements += edits.size();
      plan.fileEdits.push_back({uri, entry.dialect, std::move(edits)});
    }
  }

  if (plan.fileEdits.empty()) {
    plan.error = "No workspace references found for '" + targetObj + "." + plan.oldName + "'";
    return plan;
  }
  if (!sameObjectName(plan.oldName, plan.newName)) {
    for (const auto &uri : uris) {
      const auto &entry = docs_.at(uri);
      for (const auto &hit : entry.hits) {
        if (!hit.columnName.empty() && sameObjectName(hit.objectName, targetObj) &&
            sameObjectName(hit.columnName, plan.newName)) {
          plan.conflicts.push_back(uri);
          break;
        }
      }
    }
  }
  plan.ok = true;
  return plan;
}

std::vector<WorkspaceStubRecord> SqlWorkspaceStubIndex::exportRecords() const {
  std::vector<WorkspaceStubRecord> out;
  std::lock_guard<std::mutex> lock(mutex_);
  out.reserve(docs_.size());
  for (const auto &kv : docs_) {
    const auto &e = kv.second;
    out.push_back(WorkspaceStubRecord{
        e.uri, e.docKind, e.dialect, e.extension, e.contentHash,
        e.mtimeNs, e.byteSize, e.metadata, e.hits});
  }
  std::sort(out.begin(), out.end(), [](const WorkspaceStubRecord &a, const WorkspaceStubRecord &b) {
    return a.uri < b.uri;
  });
  return out;
}

void SqlWorkspaceStubIndex::importRecords(std::vector<WorkspaceStubRecord> records) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::unordered_map<std::string, StubEntry> loaded;
  loaded.reserve(std::min<std::size_t>(records.size(), maxDocuments_));
  std::uint64_t stampCounter = nextStamp_;
  for (auto &rec : records) {
    if (rec.uri.empty() || loaded.size() >= maxDocuments_) continue;
    StubEntry entry;
    entry.uri = std::move(rec.uri);
    entry.docKind = rec.docKind;
    entry.dialect = rec.dialect;
    entry.extension = rec.extension;
    entry.contentHash = rec.contentHash;
    entry.mtimeNs = rec.mtimeNs;
    entry.byteSize = rec.byteSize;
    entry.stamp = stampCounter++;
    entry.metadata = std::move(rec.metadata);
    entry.hits = std::move(rec.hits);
    loaded[entry.uri] = std::move(entry);
  }
  docs_ = std::move(loaded);
  nextStamp_ = stampCounter;
}

bool SqlWorkspaceStubIndex::saveToFile(const std::string &filePath) const {
  if (filePath.empty()) return false;
  std::string payload;
  payload.reserve(4096);
  payload.append("QSTB", 4);
  appendU32(payload, 2u); // format version 2 (includes object metadata)

  {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> uris;
    uris.reserve(docs_.size());
    for (const auto &kv : docs_) uris.push_back(kv.first);
    std::sort(uris.begin(), uris.end());

    appendU32(payload, static_cast<std::uint32_t>(uris.size()));
    for (const auto &uri : uris) {
      const StubEntry &e = docs_.at(uri);
      appendString(payload, e.uri);
      appendU32(payload, static_cast<std::uint32_t>(e.docKind));
      appendU32(payload, static_cast<std::uint32_t>(e.dialect));
      appendU32(payload, static_cast<std::uint32_t>(e.extension));
      appendU64(payload, e.contentHash);
      appendU64(payload, static_cast<std::uint64_t>(e.mtimeNs));
      appendU64(payload, e.byteSize);
      appendString(payload, e.metadata.schemaName);
      appendString(payload, e.metadata.objectName);
      appendString(payload, e.metadata.objectKind);
      appendString(payload, e.metadata.signature);
      appendString(payload, e.metadata.definition);
      appendU32(payload, static_cast<std::uint32_t>(e.hits.size()));
      for (const auto &h : e.hits) {
        appendU32(payload, static_cast<std::uint32_t>(h.role));
        appendU64(payload, static_cast<std::uint64_t>(h.range.begin));
        appendU64(payload, static_cast<std::uint64_t>(h.range.end));
        appendString(payload, h.objectName);
        appendString(payload, h.columnName);
        appendString(payload, h.previewLine);
        payload.push_back(h.quoted ? 1 : 0);
      }
    }
  }

  const std::uint64_t checksum = fnv1aPayloadHash(payload);
  appendU64(payload, checksum);

#ifndef QUESAIL_SQL_NO_STD_FILESYSTEM
  std::error_code ec;
  const std::filesystem::path target(filePath);
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) return false;
  }
  const std::filesystem::path tmp(filePath + ".tmp");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(tmp, ec);
      return false;
    }
  }
  std::filesystem::rename(tmp, target, ec);
  if (ec) {
    std::filesystem::remove(target, ec);
    ec.clear();
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
      std::filesystem::remove(tmp, ec);
      return false;
    }
  }
  return true;
#else
  if (!ensureParentDirectoriesWin(filePath)) return false;
  const std::string tmpPath = filePath + ".tmp";
  if (!writeBinaryFileWin(tmpPath, payload)) {
    DeleteFileW(utf8ToWide(tmpPath).c_str());
    return false;
  }
  if (!MoveFileExW(utf8ToWide(tmpPath).c_str(), utf8ToWide(filePath).c_str(),
                   MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(utf8ToWide(tmpPath).c_str());
    return false;
  }
  return true;
#endif
}

bool SqlWorkspaceStubIndex::loadFromFile(const std::string &filePath) {
  if (filePath.empty()) return false;
  std::ifstream in(filePath, std::ios::binary | std::ios::ate);
  if (!in) return false;
  const std::ifstream::pos_type endPos = in.tellg();
  if (endPos < 20 || endPos > static_cast<std::ifstream::pos_type>(64 * 1024 * 1024)) {
    return false;
  }
  std::string raw(static_cast<std::size_t>(endPos), '\0');
  in.seekg(0);
  if (!in.read(&raw[0], static_cast<std::streamsize>(raw.size()))) return false;

  if (raw.size() < 20 || raw.compare(0, 4, "QSTB") != 0) return false;
  const std::size_t payloadLen = raw.size() - 8;
  std::size_t chkPos = payloadLen;
  std::uint64_t expectedChk = 0;
  if (!readU64(raw, chkPos, expectedChk)) return false;
  if (fnv1aPayloadHash(std::string_view(raw.data(), payloadLen)) != expectedChk) {
    return false;
  }

  std::size_t pos = 4;
  std::uint32_t version = 0;
  std::uint32_t docCount = 0;
  if (!readU32(raw, pos, version) || (version != 1u && version != 2u)) return false;
  if (!readU32(raw, pos, docCount) || docCount > maxDocuments_ * 4) return false;

  std::unordered_map<std::string, StubEntry> loaded;
  loaded.reserve(std::min<std::size_t>(docCount, maxDocuments_));
  std::uint64_t stampCounter = 1;

  for (std::uint32_t di = 0; di < docCount; ++di) {
    StubEntry entry;
    std::uint32_t docKindU = 0, dialectU = 0, extU = 0, hitCount = 0;
    std::uint64_t mtimeU = 0;
    if (!readString(raw, pos, entry.uri, 4096) || entry.uri.empty()) return false;
    if (!readU32(raw, pos, docKindU) || docKindU > 4u) return false;
    if (!readU32(raw, pos, dialectU) || dialectU > 256u) return false;
    if (!readU32(raw, pos, extU) || extU > 256u) return false;
    if (!readU64(raw, pos, entry.contentHash) ||
        !readU64(raw, pos, mtimeU) ||
        !readU64(raw, pos, entry.byteSize)) {
      return false;
    }
    if (version >= 2u) {
      if (!readString(raw, pos, entry.metadata.schemaName, 1024) ||
          !readString(raw, pos, entry.metadata.objectName, 1024) ||
          !readString(raw, pos, entry.metadata.objectKind, 256) ||
          !readString(raw, pos, entry.metadata.signature, 4096) ||
          !readString(raw, pos, entry.metadata.definition, 1024 * 1024)) {
        return false;
      }
    }
    if (!readU32(raw, pos, hitCount) || hitCount > 100000u) {
      return false;
    }
    entry.docKind = static_cast<WorkspaceDocKind>(docKindU);
    entry.dialect = static_cast<Dialect>(dialectU);
    entry.extension = static_cast<SqlExtension>(extU);
    entry.mtimeNs = static_cast<std::int64_t>(mtimeU);
    entry.stamp = stampCounter++;
    entry.hits.reserve(hitCount);

    for (std::uint32_t hi = 0; hi < hitCount; ++hi) {
      std::uint32_t roleU = 0;
      std::uint64_t rb = 0, re = 0;
      WorkspaceReferenceHit hit;
      if (!readU32(raw, pos, roleU) || roleU > 3u ||
          !readU64(raw, pos, rb) || !readU64(raw, pos, re) || re < rb ||
          !readString(raw, pos, hit.objectName, 1024) ||
          !readString(raw, pos, hit.columnName, 1024) ||
          !readString(raw, pos, hit.previewLine, 1024) ||
          pos >= payloadLen) {
        return false;
      }
      const unsigned char qFlag = static_cast<unsigned char>(raw[pos++]);
      if (qFlag > 1u) return false;
      hit.uri = entry.uri;
      hit.docKind = entry.docKind;
      hit.role = static_cast<WorkspaceRefRole>(roleU);
      hit.range = {static_cast<std::size_t>(rb), static_cast<std::size_t>(re)};
      hit.quoted = (qFlag != 0);
      entry.hits.push_back(std::move(hit));
    }

    if (loaded.size() < maxDocuments_) {
      loaded[entry.uri] = std::move(entry);
    }
  }
  if (pos != payloadLen) return false;

  std::lock_guard<std::mutex> lock(mutex_);
  docs_ = std::move(loaded);
  nextStamp_ = std::max<std::uint64_t>(nextStamp_, stampCounter);
  return true;
}

WorkspaceScanStats SqlWorkspaceStubIndex::scanDirectory(const std::string &rootDir,
                                                        Dialect defaultDialect,
                                                        WorkspaceScanOptions scanOpts,
                                                        LanguageOptions langOpts) {
  WorkspaceScanStats stats;
  if (rootDir.empty()) return stats;

#ifndef QUESAIL_SQL_NO_STD_FILESYSTEM
  std::error_code ec;
  const std::filesystem::path rootPath(rootDir);
  if (!std::filesystem::exists(rootPath, ec) || !std::filesystem::is_directory(rootPath, ec)) {
    return stats;
  }

  std::string rootUriPrefix = pathToFileUri(rootPath);
  if (!rootUriPrefix.empty() && rootUriPrefix.back() != '/') rootUriPrefix.push_back('/');

  std::unordered_set<std::string> seenUris;
  std::filesystem::recursive_directory_iterator it(
      rootPath, std::filesystem::directory_options::skip_permission_denied, ec);
  std::filesystem::recursive_directory_iterator end;

  while (it != end && !ec) {
    const std::filesystem::directory_entry &de = *it;
    const std::string fname = de.path().filename().string();
    if (de.is_directory(ec)) {
      if (static_cast<std::size_t>(it.depth()) >= scanOpts.maxDepth ||
          isSkippedDirectoryName(fname)) {
        it.disable_recursion_pending();
      }
      it.increment(ec);
      continue;
    }

    if (!de.is_regular_file(ec) || !isSqlFileExtension(de.path())) {
      it.increment(ec);
      continue;
    }

    if (stats.scannedFiles >= scanOpts.maxFiles) {
      ++stats.skippedFiles;
      it.increment(ec);
      continue;
    }
    ++stats.scannedFiles;

    const std::uint64_t fsize = static_cast<std::uint64_t>(de.file_size(ec));
    if (ec || fsize > scanOpts.maxFileBytes) {
      ec.clear();
      ++stats.skippedFiles;
      it.increment(ec);
      continue;
    }

    const std::int64_t mtime = fileMtimeNs(de.path(), ec);
    ec.clear();
    const std::string uri = pathToFileUri(de.path());
    seenUris.insert(uri);

    bool fastHit = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto found = docs_.find(uri);
      if (found != docs_.end() &&
          found->second.docKind == WorkspaceDocKind::ScriptFile &&
          found->second.dialect == defaultDialect &&
          found->second.extension == langOpts.extension &&
          found->second.mtimeNs != 0 &&
          found->second.mtimeNs == mtime &&
          found->second.byteSize == fsize) {
        found->second.stamp = nextStamp_++;
        fastHit = true;
      }
    }
    if (fastHit) {
      ++stats.cacheHitFiles;
      it.increment(ec);
      continue;
    }

    std::ifstream fileIn(de.path(), std::ios::binary);
    if (!fileIn) {
      ++stats.skippedFiles;
      it.increment(ec);
      continue;
    }
    std::string content(static_cast<std::size_t>(fsize), '\0');
    if (fsize > 0 && !fileIn.read(&content[0], static_cast<std::streamsize>(fsize))) {
      ++stats.skippedFiles;
      it.increment(ec);
      continue;
    }

    const bool updated = upsertDocument(uri, WorkspaceDocKind::ScriptFile, defaultDialect,
                                        content, langOpts);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (const auto found = docs_.find(uri); found != docs_.end()) {
        found->second.mtimeNs = mtime;
        found->second.byteSize = fsize;
      }
    }
    if (updated) ++stats.reparsedFiles;
    else ++stats.cacheHitFiles;

    it.increment(ec);
  }
#else
  const DWORD rootAttr = GetFileAttributesW(utf8ToWide(rootDir).c_str());
  if (rootAttr == INVALID_FILE_ATTRIBUTES || (rootAttr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    return stats;
  }

  std::string rootUriPrefix = pathToFileUri(rootDir);
  if (!rootUriPrefix.empty() && rootUriPrefix.back() != '/') rootUriPrefix.push_back('/');

  std::unordered_set<std::string> seenUris;
  std::vector<std::pair<std::string, std::size_t>> stack;
  stack.push_back({rootDir, 0});
  while (!stack.empty()) {
    const auto cur = std::move(stack.back());
    stack.pop_back();
    const std::string pattern = cur.first + "\\*";
    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW(utf8ToWide(pattern).c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) continue;
    do {
      if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
      const std::string fname = wideToUtf8(ffd.cFileName);
      const std::string fullPath = cur.first + "\\" + fname;
      if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        if (cur.second < scanOpts.maxDepth && !isSkippedDirectoryName(fname)) {
          stack.push_back({fullPath, cur.second + 1});
        }
        continue;
      }
      if ((ffd.dwFileAttributes & (FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
          !isSqlFileExtension(fullPath)) {
        continue;
      }
      if (stats.scannedFiles >= scanOpts.maxFiles) {
        ++stats.skippedFiles;
        continue;
      }
      ++stats.scannedFiles;

      const std::uint64_t fsize = (static_cast<std::uint64_t>(ffd.nFileSizeHigh) << 32) |
                                  static_cast<std::uint64_t>(ffd.nFileSizeLow);
      if (fsize > scanOpts.maxFileBytes) {
        ++stats.skippedFiles;
        continue;
      }
      const std::uint64_t ticks = (static_cast<std::uint64_t>(ffd.ftLastWriteTime.dwHighDateTime) << 32) |
                                  static_cast<std::uint64_t>(ffd.ftLastWriteTime.dwLowDateTime);
      const std::int64_t mtime = static_cast<std::int64_t>(ticks * 100ULL);
      const std::string uri = pathToFileUri(fullPath);
      seenUris.insert(uri);

      bool fastHit = false;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = docs_.find(uri);
        if (found != docs_.end() &&
            found->second.docKind == WorkspaceDocKind::ScriptFile &&
            found->second.dialect == defaultDialect &&
            found->second.extension == langOpts.extension &&
            found->second.mtimeNs != 0 &&
            found->second.mtimeNs == mtime &&
            found->second.byteSize == fsize) {
          found->second.stamp = nextStamp_++;
          fastHit = true;
        }
      }
      if (fastHit) {
        ++stats.cacheHitFiles;
        continue;
      }

      std::string content;
      if (!readBinaryFileWin(fullPath, fsize, content)) {
        ++stats.skippedFiles;
        continue;
      }
      const bool updated = upsertDocument(uri, WorkspaceDocKind::ScriptFile, defaultDialect,
                                          content, langOpts);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (const auto found = docs_.find(uri); found != docs_.end()) {
          found->second.mtimeNs = mtime;
          found->second.byteSize = fsize;
        }
      }
      if (updated) ++stats.reparsedFiles;
      else ++stats.cacheHitFiles;
    } while (FindNextFileW(hFind, &ffd) != 0);
    FindClose(hFind);
  }
#endif

  // Prune deleted ScriptFile entries rooted under rootDir
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto mapIt = docs_.begin(); mapIt != docs_.end();) {
      if (mapIt->second.docKind == WorkspaceDocKind::ScriptFile &&
          !rootUriPrefix.empty() &&
          mapIt->first.compare(0, rootUriPrefix.size(), rootUriPrefix) == 0 &&
          seenUris.count(mapIt->first) == 0) {
        mapIt = docs_.erase(mapIt);
        ++stats.removedFiles;
      } else {
        ++mapIt;
      }
    }
  }

  return stats;
}

} // namespace quesail::sql::compiler
