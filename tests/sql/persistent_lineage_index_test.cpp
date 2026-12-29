// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/persistent_lineage_index.hpp"

#include <cassert>
#include <cstdlib>
#if defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9
#include <direct.h>
#include <windows.h>
#else
#include <filesystem>
#endif
#include <fstream>
#include <iostream>
#include <string>

#if defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9
namespace {
struct TestPath {
  std::string s;
  TestPath() = default;
  TestPath(const std::string &p) : s(p) {}
  TestPath(const char *p) : s(p) {}
  TestPath operator/(const std::string &sub) const { return TestPath(s + "/" + sub); }
  TestPath parent() const {
    const std::size_t pos = s.find_last_of("/\\");
    return pos == std::string::npos ? TestPath(".") : TestPath(s.substr(0, pos));
  }
  const std::string &string() const { return s; }
};
void makeDirs(const TestPath &p) {
  std::string cur;
  for (std::size_t i = 0; i < p.s.size(); ++i) {
    cur.push_back(p.s[i]);
    if (p.s[i] == '/' || p.s[i] == '\\') _mkdir(cur.c_str());
  }
  _mkdir(p.s.c_str());
}
void writeFile(const TestPath &p, const std::string &content) {
  makeDirs(p.parent());
  std::ofstream out(p.s, std::ios::binary | std::ios::trunc);
  assert(out.good());
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}
std::string readFile(const TestPath &p) {
  std::ifstream in(p.s, std::ios::binary);
  assert(in.good());
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
struct TempDirGuard {
  TestPath path;
  explicit TempDirGuard(const std::string &tag) {
    char buf[MAX_PATH] = {};
    GetTempPathA(MAX_PATH, buf);
    path = TestPath(std::string(buf) + "quesail_lineage_test_" + tag);
    makeDirs(path);
  }
};
using FsPath = TestPath;
} // namespace
#else
namespace fs = std::filesystem;
using FsPath = fs::path;
#endif
namespace sc = quesail::sql::compiler;

namespace {

void require(bool cond, const char *msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << '\n';
    std::exit(1);
  }
}

#if !(defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9)
void writeFile(const FsPath &p, const std::string &content) {
  fs::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  assert(out.good());
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.close();
}

std::string readFile(const FsPath &p) {
  std::ifstream in(p, std::ios::binary);
  assert(in.good());
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

struct TempDirGuard {
  FsPath path;
  explicit TempDirGuard(const std::string &tag) {
    path = fs::temp_directory_path() / ("quesail_lineage_test_" + tag);
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path, ec);
  }
  ~TempDirGuard() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};
#endif

void testXmlFragmentByteOffsetAlignment() {
  const std::string xml =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<mapper namespace=\"com.example.UserMapper\">\n"
      "  <select id=\"findByEmail\" resultType=\"User\">\n"
      "    SELECT u.id, u.email\n"
      "    FROM users u\n"
      "    <where>\n"
      "      <if test=\"email != null and email != ''\">\n"
      "        AND u.email = #{email}\n"
      "      </if>\n"
      "      <if test=\"tenant != null\">\n"
      "        AND u.tenant_id = ${tenant}\n"
      "      </if>\n"
      "    </where>\n"
      "  </select>\n"
      "</mapper>\n";

  const auto frags = sc::PersistentLineageIndex::extractSqlFragmentsFromMapperXml(xml);
  require(frags.size() == 1, "expected 1 SQL fragment from mapper XML");
  require(frags[0].id == "findByEmail", "expected fragment id findByEmail");
  require(frags[0].tag == "select", "expected fragment tag select");

  sc::PersistentLineageIndex index;
  require(index.upsertDocument("file:///UserMapper.xml",
                               sc::LineageSourceKind::MyBatisMapperXml,
                               sc::Dialect::PostgreSQL,
                               xml),
          "expected XML document upsert to succeed");

  const auto rec = index.getDocument("file:///UserMapper.xml");
  require(rec.has_value(), "expected stored XML record");
  int emailHitCount = 0;
  for (const auto &ref : rec->references) {
    if (ref.columnName == "email") {
      ++emailHitCount;
      require(ref.range.end <= xml.size(), "XML reference range out of bounds");
      const std::string slice = xml.substr(ref.range.begin, ref.range.end - ref.range.begin);
      require(slice == "email", "XML byte offset must align exactly to 'email'");
    }
  }
  require(emailHitCount >= 2, "expected email refs in SELECT and WHERE <if>");

  // Identical content must be skipped in O(1)
  require(!index.upsertDocument("file:///UserMapper.xml",
                                sc::LineageSourceKind::MyBatisMapperXml,
                                sc::Dialect::PostgreSQL,
                                xml),
          "expected identical upsert to be skipped via contentHash");
}

void testTransitiveLineageAndChangeKinds() {
  sc::PersistentLineageIndex index;
  index.upsertDocument("db://p/main/public/view/v_user_emails",
                       sc::LineageSourceKind::DatabaseView,
                       sc::Dialect::PostgreSQL,
                       "CREATE VIEW public.v_user_emails AS "
                       "SELECT u.id, u.email AS user_email FROM public.users u;");
  index.upsertDocument("db://p/main/public/matview/mv_user_emails",
                       sc::LineageSourceKind::MaterializedView,
                       sc::Dialect::PostgreSQL,
                       "CREATE MATERIALIZED VIEW public.mv_user_emails AS "
                       "SELECT v.user_email AS contact_email FROM public.v_user_emails v;");
  index.upsertDocument("db://p/main/public/function/get_contact",
                       sc::LineageSourceKind::DatabaseRoutine,
                       sc::Dialect::PostgreSQL,
                       "CREATE FUNCTION public.get_contact() RETURNS text AS $$ "
                       "SELECT contact_email FROM public.mv_user_emails; $$ LANGUAGE sql;");
  index.upsertDocument("db://p/main/public/trigger/trg_users_audit",
                       sc::LineageSourceKind::DatabaseTrigger,
                       sc::Dialect::PostgreSQL,
                       "CREATE TRIGGER trg_users_audit BEFORE UPDATE ON public.users "
                       "FOR EACH ROW BEGIN UPDATE audit_log SET old_val = NEW.email; END;");
  index.upsertDocument("file:///repo/queries/report.sql",
                       sc::LineageSourceKind::GitSqlFile,
                       sc::Dialect::PostgreSQL,
                       "SELECT m.contact_email FROM public.mv_user_emails m;");
  index.upsertDocument("file:///repo/mappers/UserMapper.xml",
                       sc::LineageSourceKind::MyBatisMapperXml,
                       sc::Dialect::PostgreSQL,
                       "<mapper><select id=\"list\">SELECT m.contact_email FROM mv_user_emails m</select></mapper>");
  index.upsertDocument("file:///repo/migrations/V12__email_idx.sql",
                       sc::LineageSourceKind::MigrationSql,
                       sc::Dialect::PostgreSQL,
                       "SELECT u.email FROM users u;");

  const auto dropRep = index.analyzeColumnImpact(
      "public", "users", "email", sc::ColumnSchemaChangeKind::Drop);
  require(dropRep.viewCount == 1, "expected 1 view impacted");
  require(dropRep.materializedViewCount == 1, "expected 1 materialized view impacted");
  require(dropRep.routineCount == 1, "expected 1 routine impacted");
  require(dropRep.triggerCount == 1, "expected 1 trigger impacted");
  require(dropRep.repoSqlFileCount == 1, "expected 1 repo SQL file impacted");
  require(dropRep.mapperXmlFileCount == 1, "expected 1 MyBatis XML file impacted");
  require(dropRep.migrationFileCount == 1, "expected 1 migration SQL file impacted");

  // Verify transitive chain reaches mv_user_emails.contact_email
  bool foundDeepChain = false;
  for (const auto &p : dropRep.impactPaths) {
    if (p.chain.size() >= 3) {
      foundDeepChain = true;
      break;
    }
  }
  require(foundDeepChain, "expected transitive chain of length >= 3");

  const auto narrowRep = index.analyzeColumnImpact(
      "public", "users", "email", sc::ColumnSchemaChangeKind::NarrowTypeOrLength);
  require(narrowRep.viewCount == 1 && narrowRep.materializedViewCount == 1,
          "expected narrow impact to match transitive closure");

  const auto renameRep = index.analyzeColumnImpact(
      "public", "users", "email", sc::ColumnSchemaChangeKind::Rename, "primary_email");
  require(renameRep.renamePlan.ok, "expected rename plan ok");
  require(!renameRep.renamePlan.hasConflicts(), "expected no rename conflicts");
  require(renameRep.renamePlan.totalReplacements >= 2, "expected multiple rename replacements");
}

void testSnapshotRoundTripAndCycleSafety() {
  TempDirGuard tmp("snapshot");
  const FsPath snapPath = tmp.path / "lineage.qlin";

  sc::PersistentLineageIndex idx;
  idx.upsertDocument("db://p/d/s/view/v_a",
                     sc::LineageSourceKind::DatabaseView,
                     sc::Dialect::PostgreSQL,
                     "CREATE VIEW v_a AS SELECT b.x FROM v_b b;");
  idx.upsertDocument("db://p/d/s/view/v_b",
                     sc::LineageSourceKind::DatabaseView,
                     sc::Dialect::PostgreSQL,
                     "CREATE VIEW v_b AS SELECT a.x FROM v_a a;");
  require(idx.saveSnapshot(snapPath.string()), "saveSnapshot must succeed");

  sc::PersistentLineageIndex loaded;
  require(loaded.loadSnapshot(snapPath.string()), "loadSnapshot must succeed");
  require(loaded.documentCount() == idx.documentCount(), "snapshot document count mismatch");
  require(loaded.edgeCount() == idx.edgeCount(), "snapshot edge count mismatch");

  // Cycle must terminate cleanly
  const auto rep = loaded.analyzeColumnImpact("s", "v_a", "x", sc::ColumnSchemaChangeKind::Drop);
  require(rep.viewCount == 2, "cycle BFS should visit both views exactly once");

  // Corrupt snapshot must fail without destroying existing loaded state
  const FsPath badPath = tmp.path / "bad.qlin";
  writeFile(badPath, "NOT_A_VALID_HEADER\n");
  require(!loaded.loadSnapshot(badPath.string()), "corrupt snapshot must return false");
  require(loaded.documentCount() == 2, "failed load must preserve existing state");
}

void testIncrementalScanAndSafeCrossFileRename() {
  TempDirGuard tmp("scan_apply");
  const FsPath sqlFile = tmp.path / "queries" / "users.sql";
  const FsPath migFile = tmp.path / "db" / "migrations" / "V2__users.sql";
  const FsPath xmlFile = tmp.path / "mappers" / "UserMapper.xml";
  const FsPath skippedFile = tmp.path / "node_modules" / "ignored.sql";
  const FsPath nonMapperXml = tmp.path / "config" / "pom.xml";

  writeFile(sqlFile, "SELECT u.id, u.email FROM users u WHERE u.email IS NOT NULL;\n");
  writeFile(migFile, "SELECT email FROM users;\n");
  writeFile(xmlFile,
            "<mapper namespace=\"User\">\n"
            "  <select id=\"q\">SELECT u.email FROM users u <if test=\"x\">AND u.email = #{email}</if></select>\n"
            "</mapper>\n");
  writeFile(skippedFile, "SELECT u.email FROM users u;\n");
  writeFile(nonMapperXml, "<project><modelVersion>4.0.0</modelVersion></project>\n");

  sc::PersistentLineageIndex index;
  const auto s1 = index.scanDirectoryIncremental(tmp.path.string(), sc::Dialect::PostgreSQL);
  require(s1.updatedFiles == 3, "expected 3 indexed files (sql, migration, mapper xml)");
  require(s1.xmlFragmentsExtracted == 1, "expected 1 XML fragment extracted");

  const auto s2 = index.scanDirectoryIncremental(tmp.path.string(), sc::Dialect::PostgreSQL);
  require(s2.updatedFiles == 0, "second scan should skip all unchanged files");
  require(s2.skippedUnchanged == 3, "expected 3 skippedUnchanged on second scan");

  const auto renRep = index.analyzeColumnImpact(
      "", "users", "email", sc::ColumnSchemaChangeKind::Rename, "primary_email");
  require(renRep.renamePlan.ok && !renRep.renamePlan.hasConflicts(),
          "expected conflict-free cross-file rename plan");

  std::vector<std::string> dryModified;
  std::string err;
  require(sc::PersistentLineageIndex::applyCrossFileRenamePlan(
              renRep.renamePlan, true, &dryModified, &err),
          "dry run rename apply should succeed");
  require(dryModified.size() == 3, "expected 3 files in dry run list");
  require(readFile(sqlFile).find("primary_email") == std::string::npos,
          "dry run must not modify disk");

  std::vector<std::string> realModified;
  require(sc::PersistentLineageIndex::applyCrossFileRenamePlan(
              renRep.renamePlan, false, &realModified, &err),
          "real cross-file rename apply should succeed");
  require(realModified.size() == 3, "expected 3 modified files on disk");

  const std::string sqlAfter = readFile(sqlFile);
  require(sqlAfter.find("u.primary_email") != std::string::npos, "SQL file should be renamed");
  require(sqlAfter.find("u.email") == std::string::npos, "SQL file should not retain old column");

  const std::string xmlAfter = readFile(xmlFile);
  require(xmlAfter.find("u.primary_email") != std::string::npos, "XML file should be renamed");
  require(xmlAfter.find("#{email}") != std::string::npos, "MyBatis parameter #{email} must remain untouched");
  require(readFile(skippedFile).find("u.email") != std::string::npos, "node_modules file must stay untouched");

  // Overlapping edits must be rejected cleanly
  sc::WorkspaceRenamePlan overlapPlan;
  overlapPlan.ok = true;
  sc::WorkspaceFileEdit fe;
  fe.uri = "file://" + sqlFile.string();
  fe.edits.push_back({{0, 10}, "aaa"});
  fe.edits.push_back({{5, 12}, "bbb"});
  overlapPlan.fileEdits.push_back(fe);
  require(!sc::PersistentLineageIndex::applyCrossFileRenamePlan(overlapPlan, false, nullptr, &err),
          "overlapping edits must be rejected");
}

void testConflictDetection() {
  sc::PersistentLineageIndex index;
  index.upsertDocument("file:///a.sql",
                       sc::LineageSourceKind::GitSqlFile,
                       sc::Dialect::PostgreSQL,
                       "SELECT u.email, u.primary_email FROM users u;");
  const auto rep = index.analyzeColumnImpact(
      "", "users", "email", sc::ColumnSchemaChangeKind::Rename, "primary_email");
  require(rep.renamePlan.hasConflicts(), "expected collision conflict when target column exists");
  std::string err;
  require(!sc::PersistentLineageIndex::applyCrossFileRenamePlan(rep.renamePlan, false, nullptr, &err),
          "applying a conflicted rename plan must fail");
}

} // namespace

int main() {
  testXmlFragmentByteOffsetAlignment();
  testTransitiveLineageAndChangeKinds();
  testSnapshotRoundTripAndCycleSafety();
  testIncrementalScanAndSafeCrossFileRename();
  testConflictDetection();
  std::cout << "All PersistentLineageIndex tests passed.\n";
  return 0;
}
