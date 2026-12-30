// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/migration_safety_prover.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include "quesail/sql/simd_structural_index.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

std::string lowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string unquote(std::string_view s) {
  if (s.size() >= 2 &&
      ((s.front() == '"' && s.back() == '"') ||
       (s.front() == '`' && s.back() == '`') ||
       (s.front() == '[' && s.back() == ']'))) {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

std::string baseTableName(std::string_view qualified) {
  const std::size_t dot = qualified.rfind('.');
  return unquote(dot == std::string_view::npos ? qualified : qualified.substr(dot + 1));
}

struct WordTok {
  std::string raw;
  std::string up;
};

std::vector<WordTok> tokenizeWords(compiler::DialectProfile profile, std::string_view stmt) {
  std::vector<WordTok> out;
  const auto lex = compiler::lexer_bridge::lexForClient(stmt, profile);
  for (const auto &t : lex.tokens) {
    if (t.kind == compiler::lexer_bridge::BridgeTokenKind::Comment) continue;
    const std::string_view sv = stmt.substr(t.begin, t.end - t.begin);
    out.push_back(WordTok{std::string(sv), upperAscii(sv)});
  }
  return out;
}

std::string readQualifiedAt(const std::vector<WordTok> &w, std::size_t &idx) {
  if (idx >= w.size()) return {};
  std::string name = w[idx++].raw;
  while (idx + 1 < w.size() && w[idx].raw == ".") {
    name += ".";
    name += w[idx + 1].raw;
    idx += 2;
  }
  return name;
}

bool containsWord(const std::vector<WordTok> &w, std::string_view upperWord) {
  for (const auto &t : w) {
    if (t.up == upperWord) return true;
  }
  return false;
}

bool mysqlSupportsInstantAdd(const std::optional<compiler::EngineVersion> &ver) {
  if (!ver) return false;
  return ver->major > 8 || (ver->major == 8 && (ver->minor > 0 || ver->patch >= 29));
}

std::map<std::string, std::set<std::string>> snapshotSchema(
    const compiler::CatalogSnapshot &cat,
    const compiler::NameResolutionContext &ctx) {
  std::map<std::string, std::set<std::string>> out;
  const auto rels = cat.listRelations(ctx, 1024);
  for (const auto &t : rels) {
    const std::string tk = lowerAscii(unquote(t.name));
    auto &cols = out[tk];
    for (const auto &c : t.columns) cols.insert(lowerAscii(unquote(c.name)));
  }
  return out;
}

bool viewReferencesTableOrCol(std::string_view viewSql,
                              std::string_view tableLower,
                              std::string_view colLower) {
  const std::string vLow = lowerAscii(viewSql);
  if (tableLower.empty() || vLow.find(tableLower) == std::string::npos) return false;
  if (colLower.empty()) return true;
  return vLow.find(colLower) != std::string::npos;
}

} // namespace

MigrationSafetyReport proveMigrationSafety(
    compiler::DialectProfile profile,
    std::string_view upMigrationSql,
    const compiler::CatalogSnapshot *baseCatalog,
    const MigrationSafetyOptions &options) {
  MigrationSafetyReport report;
  const auto &spec = compiler::dialectSpecFor(profile.dialect);
  const bool isPg = spec.isFamily(compiler::DialectFamily::Postgres);
  const bool isMySql = spec.isFamily(compiler::DialectFamily::MySql);

  compiler::MemoryCatalog emptyCat;
  const compiler::CatalogSnapshot &effectiveBase = baseCatalog ? *baseCatalog : emptyCat;
  compiler::NameResolutionContext ctx;
  ctx.dialect = profile.dialect;

  const auto initialSnapshot = snapshotSchema(effectiveBase, ctx);
  compiler::OverlayCatalog liveOverlay(&effectiveBase, profile);
  std::vector<MigrationViewDependency> activeViews = options.existingViews;

  const auto baseTables = effectiveBase.listRelations(ctx, 1024);
  auto checkDownstreamFk = [&](std::size_t stmtIdx, std::string_view targetTable, std::string_view targetCol) {
    const std::string tLow = lowerAscii(baseTableName(targetTable));
    const std::string cLow = lowerAscii(unquote(targetCol));
    for (const auto &tbl : baseTables) {
      for (const auto &fk : tbl.foreignKeys) {
        if (lowerAscii(baseTableName(fk.refTable)) != tLow) continue;
        bool colHit = cLow.empty();
        if (!colHit) {
          for (const auto &rc : fk.refColumns) {
            if (lowerAscii(unquote(rc)) == cLow) { colHit = true; break; }
          }
        }
        if (colHit) {
          report.hazards.push_back(MigrationSafetyHazard{
              "MIG_BROKEN_DOWNSTREAM_FK",
              MigrationHazardSeverity::Blocking,
              stmtIdx,
              std::string(targetTable),
              "Change breaks foreign key '" + fk.name + "' on table '" + tbl.name + "'.",
              "Drop or migrate the referencing foreign key before altering the referenced object."});
        }
      }
    }
  };

  auto checkDownstreamViews = [&](std::size_t stmtIdx, std::string_view targetTable, std::string_view targetCol) {
    const std::string tLow = lowerAscii(baseTableName(targetTable));
    const std::string cLow = lowerAscii(unquote(targetCol));
    for (const auto &v : activeViews) {
      if (viewReferencesTableOrCol(v.definitionSql, tLow, cLow)) {
        report.hazards.push_back(MigrationSafetyHazard{
            "MIG_BROKEN_DOWNSTREAM_VIEW",
            MigrationHazardSeverity::Blocking,
            stmtIdx,
            v.viewName,
            "Change may break downstream view '" + v.viewName + "' referencing '" + std::string(targetTable) + "'.",
            "Update or recreate dependent view '" + v.viewName + "' in the same migration."});
      }
    }
  };

  const auto spans = simd::splitStatementsFast(upMigrationSql, profile.dialect);
  report.statementsAnalyzed = spans.size();
  std::vector<std::string> reverseDown;

  for (std::size_t i = 0; i < spans.size(); ++i) {
    const std::string_view stmt = upMigrationSql.substr(spans[i].begin, spans[i].end - spans[i].begin);
    const auto w = tokenizeWords(profile, stmt);
    if (w.empty()) continue;

    // 1. CREATE TABLE
    if (w[0].up == "CREATE" && (containsWord(w, "TABLE"))) {
      std::size_t p = 1;
      while (p < w.size() && w[p].up != "TABLE") ++p;
      if (p + 1 < w.size()) {
        ++p;
        if (p + 2 < w.size() && w[p].up == "IF" && w[p + 1].up == "NOT" && w[p + 2].up == "EXISTS") p += 3;
        const std::string tblName = readQualifiedAt(w, p);
        if (!tblName.empty()) reverseDown.push_back("DROP TABLE IF EXISTS " + tblName + ";");
      }
    }
    // 2. CREATE [UNIQUE] INDEX [CONCURRENTLY]
    else if (w[0].up == "CREATE" && containsWord(w, "INDEX")) {
      std::size_t idxPos = 1;
      if (idxPos < w.size() && w[idxPos].up == "UNIQUE") ++idxPos;
      if (idxPos < w.size() && w[idxPos].up == "INDEX") {
        const bool hasConc = (idxPos + 1 < w.size() && w[idxPos + 1].up == "CONCURRENTLY");
        std::size_t namePos = idxPos + (hasConc ? 2 : 1);
        if (namePos + 2 < w.size() && w[namePos].up == "IF" && w[namePos + 1].up == "NOT" && w[namePos + 2].up == "EXISTS") {
          namePos += 3;
        }
        const std::string idxName = readQualifiedAt(w, namePos);
        if (isPg && options.requireOnlineDdl && !hasConc) {
          report.hazards.push_back(MigrationSafetyHazard{
              "MIG_INDEX_BLOCKING_LOCK",
              MigrationHazardSeverity::Warning,
              i,
              idxName,
              "PostgreSQL CREATE INDEX without CONCURRENTLY blocks concurrent writes.",
              "Use CREATE INDEX CONCURRENTLY for zero-downtime deployment."});
        }
        if (!idxName.empty()) reverseDown.push_back("DROP INDEX IF EXISTS " + idxName + ";");
      }
    }
    // 3. CREATE [OR REPLACE] VIEW
    else if (w[0].up == "CREATE" && containsWord(w, "VIEW")) {
      std::size_t p = 1;
      while (p < w.size() && w[p].up != "VIEW") ++p;
      if (p + 1 < w.size()) {
        ++p;
        const std::string vName = readQualifiedAt(w, p);
        if (!vName.empty()) {
          reverseDown.push_back("DROP VIEW IF EXISTS " + vName + ";");
          activeViews.push_back(MigrationViewDependency{vName, std::string(stmt)});
        }
      }
    }
    // 4. DROP TABLE / TRUNCATE TABLE
    else if ((w[0].up == "DROP" || w[0].up == "TRUNCATE") && w.size() >= 2 && w[1].up == "TABLE") {
      std::size_t p = 2;
      if (p + 1 < w.size() && w[p].up == "IF" && w[p + 1].up == "EXISTS") p += 2;
      const std::string tblName = readQualifiedAt(w, p);
      report.hazards.push_back(MigrationSafetyHazard{
          "MIG_DESTRUCTIVE_DROP",
          MigrationHazardSeverity::Blocking,
          i,
          tblName,
          w[0].up + " TABLE '" + tblName + "' irreversibly destroys table data.",
          "Archive or rename the table first and drop only in a later expand/contract phase."});
      report.irreversibleReasons.push_back("Destructive " + w[0].up + " TABLE on " + tblName);
      if (w[0].up == "DROP") {
        checkDownstreamFk(i, tblName, "");
        checkDownstreamViews(i, tblName, "");
      }
    }
    // 5. ALTER TABLE ...
    else if (w[0].up == "ALTER" && w.size() >= 3 && w[1].up == "TABLE") {
      std::size_t p = 2;
      if (p + 1 < w.size() && w[p].up == "IF" && w[p + 1].up == "EXISTS") p += 2;
      const std::string tblName = readQualifiedAt(w, p);
      if (p >= w.size()) {
        (void)liveOverlay.applyScript(stmt);
        continue;
      }

      if (w[p].up == "ADD") {
        std::size_t cp = p + 1;
        if (cp < w.size() && w[cp].up == "COLUMN") ++cp;
        if (cp + 2 < w.size() && w[cp].up == "IF" && w[cp + 1].up == "NOT" && w[cp + 2].up == "EXISTS") cp += 3;
        const std::string colName = (cp < w.size()) ? w[cp].raw : std::string{};
        const bool hasNotNull = containsWord(w, "NOT") && containsWord(w, "NULL");
        const bool hasDefault = containsWord(w, "DEFAULT");
        if (hasNotNull && !hasDefault) {
          report.hazards.push_back(MigrationSafetyHazard{
              "MIG_NOT_NULL_NO_DEFAULT",
              MigrationHazardSeverity::Blocking,
              i,
              tblName + "." + colName,
              "Adding NOT NULL column '" + colName + "' without a DEFAULT fails on non-empty tables or forces a rewrite.",
              "Add as nullable first, backfill rows, then enforce NOT NULL."});
        }
        if (isMySql && options.requireOnlineDdl && !containsWord(w, "ALGORITHM") && !mysqlSupportsInstantAdd(options.engineVersion)) {
          report.hazards.push_back(MigrationSafetyHazard{
              "MIG_LOCK_REWRITE_ALTER_TYPE",
              MigrationHazardSeverity::Warning,
              i,
              tblName,
              "MySQL ALTER TABLE ADD COLUMN without ALGORITHM=INSTANT/INPLACE may acquire a metadata/copy lock.",
              "Specify ALGORITHM=INSTANT (MySQL 8.0.29+) or ALGORITHM=INPLACE, LOCK=NONE."});
        }
        if (!colName.empty() && upperAscii(colName) != "CONSTRAINT" && upperAscii(colName) != "PRIMARY" &&
            upperAscii(colName) != "FOREIGN" && upperAscii(colName) != "UNIQUE") {
          reverseDown.push_back("ALTER TABLE " + tblName + " DROP COLUMN " + colName + ";");
        }
      } else if (w[p].up == "DROP") {
        std::size_t cp = p + 1;
        if (cp < w.size() && w[cp].up == "COLUMN") ++cp;
        if (cp + 1 < w.size() && w[cp].up == "IF" && w[cp + 1].up == "EXISTS") cp += 2;
        const std::string colName = (cp < w.size()) ? w[cp].raw : std::string{};
        report.hazards.push_back(MigrationSafetyHazard{
            "MIG_DESTRUCTIVE_DROP",
            MigrationHazardSeverity::Blocking,
            i,
            tblName + "." + colName,
            "DROP COLUMN '" + colName + "' on '" + tblName + "' irreversibly destroys column values.",
            "Stop reading/writing the column first, then drop it in a follow-up migration."});
        report.irreversibleReasons.push_back("Destructive DROP COLUMN " + tblName + "." + colName);
        checkDownstreamFk(i, tblName, colName);
        checkDownstreamViews(i, tblName, colName);
      } else if (w[p].up == "RENAME") {
        if (p + 3 < w.size() && w[p + 1].up == "COLUMN" && w[p + 3].up == "TO" && p + 4 < w.size()) {
          const std::string oldCol = w[p + 2].raw;
          const std::string newCol = w[p + 4].raw;
          checkDownstreamFk(i, tblName, oldCol);
          checkDownstreamViews(i, tblName, oldCol);
          reverseDown.push_back("ALTER TABLE " + tblName + " RENAME COLUMN " + newCol + " TO " + oldCol + ";");
        } else if (p + 2 < w.size() && w[p + 1].up == "TO") {
          const std::string newTbl = w[p + 2].raw;
          checkDownstreamFk(i, tblName, "");
          checkDownstreamViews(i, tblName, "");
          reverseDown.push_back("ALTER TABLE " + newTbl + " RENAME TO " + tblName + ";");
        }
      } else if ((w[p].up == "ALTER" && containsWord(w, "TYPE")) || w[p].up == "MODIFY") {
        if (isPg && containsWord(w, "TYPE")) {
          report.hazards.push_back(MigrationSafetyHazard{
              "MIG_LOCK_REWRITE_ALTER_TYPE",
              MigrationHazardSeverity::Blocking,
              i,
              tblName,
              "PostgreSQL ALTER COLUMN TYPE typically acquires ACCESS EXCLUSIVE lock and rewrites the table.",
              "Expand to a new column, dual-write/backfill, and swap atomically."});
        } else if (isMySql && !containsWord(w, "ALGORITHM")) {
          report.hazards.push_back(MigrationSafetyHazard{
              "MIG_LOCK_REWRITE_ALTER_TYPE",
              MigrationHazardSeverity::Warning,
              i,
              tblName,
              "MySQL MODIFY COLUMN without explicit ALGORITHM/LOCK may fall back to ALGORITHM=COPY.",
              "Test online DDL compatibility and specify ALGORITHM=INPLACE, LOCK=NONE if supported."});
        }
        report.irreversibleReasons.push_back("Column type change on " + tblName + " requires original type metadata to revert");
      } else if (containsWord(w, "SET") && containsWord(w, "NOT") && containsWord(w, "NULL")) {
        std::size_t cp = p + 1;
        if (cp < w.size() && w[cp].up == "COLUMN") ++cp;
        const std::string colName = (cp < w.size()) ? w[cp].raw : std::string{};
        if (!colName.empty()) {
          reverseDown.push_back("ALTER TABLE " + tblName + " ALTER COLUMN " + colName + " DROP NOT NULL;");
        }
      }
    }

    (void)liveOverlay.applyScript(stmt);
  }

  std::reverse(reverseDown.begin(), reverseDown.end());
  report.downMigrationStatements = std::move(reverseDown);

  report.reversible = report.irreversibleReasons.empty();
  for (const auto &h : report.hazards) {
    if (h.severity == MigrationHazardSeverity::Blocking ||
        (options.requireOnlineDdl && h.severity == MigrationHazardSeverity::Warning)) {
      report.zeroDowntimeSafe = false;
      break;
    }
  }

  // Round-trip proof: replay Up + synthesized Down on a fresh OverlayCatalog.
  compiler::OverlayCatalog roundTripOverlay(&effectiveBase, profile);
  (void)roundTripOverlay.applyScript(upMigrationSql);
  for (const auto &downStmt : report.downMigrationStatements) {
    (void)roundTripOverlay.applyScript(downStmt);
  }
  const auto afterSnapshot = snapshotSchema(roundTripOverlay, ctx);
  for (const auto &kv : initialSnapshot) {
    const auto it = afterSnapshot.find(kv.first);
    if (it == afterSnapshot.end()) {
      report.roundTripDiffs.push_back("Missing table after Up+Down: " + kv.first);
      continue;
    }
    for (const auto &c : kv.second) {
      if (it->second.count(c) == 0) {
        report.roundTripDiffs.push_back("Missing column after Up+Down: " + kv.first + "." + c);
      }
    }
    for (const auto &c : it->second) {
      if (kv.second.count(c) == 0) {
        report.roundTripDiffs.push_back("Extra column remaining after Up+Down: " + kv.first + "." + c);
      }
    }
  }
  for (const auto &kv : afterSnapshot) {
    if (initialSnapshot.count(kv.first) == 0) {
      report.roundTripDiffs.push_back("Extra table remaining after Up+Down: " + kv.first);
    }
  }
  report.roundTripEquivalent = report.reversible && report.roundTripDiffs.empty();
  return report;
}

} // namespace quesail::sql::optimizer
