#include "quesail/workspace_index_store.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <chrono>
#include <memory>
#include <sqlite3.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>

namespace quesail {
namespace {

constexpr int kBusyTimeoutMs = 5000;
constexpr const char *kSchemaVersion = "2";

bool hasTable(sqlite3 *db, const char *tableName) {
  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT 1 FROM sqlite_master WHERE type='table' AND name=? LIMIT 1;",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    return false;
  }
  sqlite3_bind_text(stmt, 1, tableName, -1, SQLITE_STATIC);
  const bool exists = (sqlite3_step(stmt) == SQLITE_ROW);
  sqlite3_finalize(stmt);
  return exists;
}

struct BusyError final : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void checkSqlite(int rc, sqlite3 *db) {
  if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED)
    throw BusyError(db ? sqlite3_errmsg(db) : "SQLite busy");
  if (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE)
    throw std::runtime_error(db ? sqlite3_errmsg(db) : "SQLite error");
}

template <typename Fn>
auto retryBusy(Fn &&fn) {
  for (int attempt = 0;; ++attempt) {
    try {
      return fn();
    } catch (const BusyError &) {
      if (attempt >= 8) throw;
      std::this_thread::sleep_for(std::chrono::milliseconds(15 * (attempt + 1)));
    }
  }
}

using SqliteHandle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

void execSql(sqlite3 *db, const char *sql) {
  char *error = nullptr;
  const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
  std::string message = error ? error : "";
  sqlite3_free(error);
  if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED)
    throw BusyError(message.empty() ? sqlite3_errmsg(db) : message);
  if (rc != SQLITE_OK)
    throw std::runtime_error(message.empty() ? sqlite3_errmsg(db) : message);
}

struct Statement {
  sqlite3 *db = nullptr;
  sqlite3_stmt *stmt = nullptr;

  Statement(sqlite3 *database, const char *sql) : db(database) {
    checkSqlite(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr), db);
  }
  ~Statement() { sqlite3_finalize(stmt); }
  Statement(const Statement &) = delete;
  Statement &operator=(const Statement &) = delete;

  void bindStdString(int index, const std::string &value) {
    checkSqlite(sqlite3_bind_text(stmt, index, value.data(),
                                  static_cast<int>(value.size()), SQLITE_TRANSIENT), db);
  }
  void bindInt(int index, int value) {
    checkSqlite(sqlite3_bind_int(stmt, index, value), db);
  }
  void bindInt64(int index, std::int64_t value) {
    checkSqlite(sqlite3_bind_int64(stmt, index, static_cast<sqlite3_int64>(value)), db);
  }
  void reset() {
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
  }
  bool stepRow() {
    const int rc = sqlite3_step(stmt);
    checkSqlite(rc, db);
    return rc == SQLITE_ROW;
  }
  void stepDone() {
    const int rc = sqlite3_step(stmt);
    checkSqlite(rc, db);
  }
  std::string columnString(int col) const {
    const unsigned char *p = sqlite3_column_text(stmt, col);
    const int n = sqlite3_column_bytes(stmt, col);
    if (!p || n <= 0) return {};
    return std::string(reinterpret_cast<const char *>(p), static_cast<std::size_t>(n));
  }
};

std::string lowerAsciiStd(std::string_view s) {
  std::string out(s);
  for (char &c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

std::string stripQuotesStd(std::string_view s) {
  if (s.size() >= 2 &&
      ((s.front() == '"' && s.back() == '"') ||
       (s.front() == '`' && s.back() == '`') ||
       (s.front() == '[' && s.back() == ']'))) {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

SqliteHandle openStore(const QString &dbPath, bool createIfMissing) {
  const QFileInfo info(dbPath);
  if (createIfMissing) {
    QDir dir = info.dir();
    if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
      throw std::runtime_error("Cannot create workspace index directory");
  } else if (!info.exists()) {
    return SqliteHandle(nullptr, &sqlite3_close);
  }

  sqlite3 *raw = nullptr;
  const int flags = createIfMissing
      ? (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE)
      : SQLITE_OPEN_READONLY;
  const QByteArray utf8 = dbPath.toUtf8();
  const int rc = sqlite3_open_v2(utf8.constData(), &raw, flags, nullptr);
  SqliteHandle handle(raw, &sqlite3_close);
  if (rc != SQLITE_OK) {
    throw std::runtime_error(raw ? sqlite3_errmsg(raw) : "Failed to open SQLite index");
  }
  sqlite3_busy_timeout(handle.get(), kBusyTimeoutMs);
  if (createIfMissing) {
    execSql(handle.get(), "PRAGMA journal_mode=WAL;");
    execSql(handle.get(), "PRAGMA synchronous=NORMAL;");
    execSql(handle.get(),
            "CREATE TABLE IF NOT EXISTS workspace_meta ("
            "  key TEXT PRIMARY KEY,"
            "  value TEXT NOT NULL"
            ");"
            "CREATE TABLE IF NOT EXISTS workspace_documents ("
            "  uri TEXT PRIMARY KEY,"
            "  doc_kind INTEGER NOT NULL,"
            "  dialect INTEGER NOT NULL,"
            "  extension INTEGER NOT NULL,"
            "  content_hash INTEGER NOT NULL,"
            "  mtime_ns INTEGER NOT NULL,"
            "  byte_size INTEGER NOT NULL,"
            "  updated_ms INTEGER NOT NULL"
            ");"
            "CREATE TABLE IF NOT EXISTS workspace_references ("
            "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  uri TEXT NOT NULL,"
            "  role INTEGER NOT NULL,"
            "  range_begin INTEGER NOT NULL,"
            "  range_end INTEGER NOT NULL,"
            "  object_name TEXT NOT NULL,"
            "  object_name_lower TEXT NOT NULL,"
            "  column_name TEXT NOT NULL,"
            "  column_name_lower TEXT NOT NULL,"
            "  preview_line TEXT NOT NULL,"
            "  quoted INTEGER NOT NULL"
            ");"
            "CREATE INDEX IF NOT EXISTS idx_ws_refs_obj_col "
            "  ON workspace_references(object_name_lower, column_name_lower);"
            "CREATE INDEX IF NOT EXISTS idx_ws_refs_uri "
            "  ON workspace_references(uri);"
            "CREATE TABLE IF NOT EXISTS workspace_object_metadata ("
            "  uri TEXT PRIMARY KEY,"
            "  schema_name TEXT NOT NULL,"
            "  object_name TEXT NOT NULL,"
            "  object_kind TEXT NOT NULL,"
            "  signature TEXT NOT NULL,"
            "  definition TEXT NOT NULL"
            ");");
    Statement metaStmt(handle.get(),
                       "INSERT OR REPLACE INTO workspace_meta(key, value) VALUES('schema_version', ?);");
    metaStmt.bindStdString(1, kSchemaVersion);
    metaStmt.stepDone();
  }
  return handle;
}

} // namespace

WorkspaceIndexSqliteStore::WorkspaceIndexSqliteStore(QString dbPath)
    : dbPath_(std::move(dbPath)) {}

QString WorkspaceIndexSqliteStore::defaultPath(const QString &baseDir, const QString &scopeKey) {
  if (baseDir.isEmpty()) return {};
  const QByteArray digest =
      QCryptographicHash::hash(scopeKey.toUtf8(), QCryptographicHash::Sha256)
          .toHex()
          .left(16);
  return QDir(baseDir).filePath(
      QStringLiteral("workspace-index-%1.sqlite").arg(QString::fromLatin1(digest)));
}

bool WorkspaceIndexSqliteStore::save(const sql::compiler::SqlWorkspaceStubIndex &index,
                                     QString *errorOut) const {
  if (dbPath_.isEmpty()) {
    if (errorOut) *errorOut = QStringLiteral("工作区索引路径为空");
    return false;
  }
  try {
    const auto records = index.exportRecords();
    const std::int64_t nowMs = QDateTime::currentMSecsSinceEpoch();
    retryBusy([&] {
      auto db = openStore(dbPath_, true);
      execSql(db.get(), "BEGIN IMMEDIATE;");
      try {
        struct ExistingSig {
          std::uint64_t hash = 0;
          std::int64_t mtime = 0;
          std::uint64_t size = 0;
          int docKind = 0;
          int dialect = 0;
          int extension = 0;
        };
        std::unordered_map<std::string, ExistingSig> existing;
        {
          Statement sel(db.get(),
                        "SELECT uri, content_hash, mtime_ns, byte_size, doc_kind, dialect, extension "
                        "FROM workspace_documents;");
          while (sel.stepRow()) {
            ExistingSig sig;
            const std::string uri = sel.columnString(0);
            sig.hash = static_cast<std::uint64_t>(sqlite3_column_int64(sel.stmt, 1));
            sig.mtime = static_cast<std::int64_t>(sqlite3_column_int64(sel.stmt, 2));
            sig.size = static_cast<std::uint64_t>(sqlite3_column_int64(sel.stmt, 3));
            sig.docKind = sqlite3_column_int(sel.stmt, 4);
            sig.dialect = sqlite3_column_int(sel.stmt, 5);
            sig.extension = sqlite3_column_int(sel.stmt, 6);
            existing.emplace(uri, sig);
          }
        }

        Statement delDoc(db.get(), "DELETE FROM workspace_documents WHERE uri = ?;");
        Statement delRefs(db.get(), "DELETE FROM workspace_references WHERE uri = ?;");
        Statement delMeta(db.get(), "DELETE FROM workspace_object_metadata WHERE uri = ?;");
        Statement upsertDoc(db.get(),
                            "INSERT OR REPLACE INTO workspace_documents("
                            "uri, doc_kind, dialect, extension, content_hash, mtime_ns, byte_size, updated_ms) "
                            "VALUES(?, ?, ?, ?, ?, ?, ?, ?);");
        Statement upsertMeta(db.get(),
                             "INSERT OR REPLACE INTO workspace_object_metadata("
                             "uri, schema_name, object_name, object_kind, signature, definition) "
                             "VALUES(?, ?, ?, ?, ?, ?);");
        Statement insRef(db.get(),
                         "INSERT INTO workspace_references("
                         "uri, role, range_begin, range_end, object_name, object_name_lower, "
                         "column_name, column_name_lower, preview_line, quoted) "
                         "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?);");

        std::unordered_map<std::string, bool> keep;
        keep.reserve(records.size());
        for (const auto &rec : records) {
          keep[rec.uri] = true;
          const auto exIt = existing.find(rec.uri);
          if (exIt != existing.end() &&
              exIt->second.hash == rec.contentHash &&
              exIt->second.mtime == rec.mtimeNs &&
              exIt->second.size == rec.byteSize &&
              exIt->second.docKind == static_cast<int>(rec.docKind) &&
              exIt->second.dialect == static_cast<int>(rec.dialect) &&
              exIt->second.extension == static_cast<int>(rec.extension)) {
            continue;
          }
          upsertDoc.reset();
          upsertDoc.bindStdString(1, rec.uri);
          upsertDoc.bindInt(2, static_cast<int>(rec.docKind));
          upsertDoc.bindInt(3, static_cast<int>(rec.dialect));
          upsertDoc.bindInt(4, static_cast<int>(rec.extension));
          upsertDoc.bindInt64(5, static_cast<std::int64_t>(rec.contentHash));
          upsertDoc.bindInt64(6, rec.mtimeNs);
          upsertDoc.bindInt64(7, static_cast<std::int64_t>(rec.byteSize));
          upsertDoc.bindInt64(8, nowMs);
          upsertDoc.stepDone();

          delRefs.reset();
          delRefs.bindStdString(1, rec.uri);
          delRefs.stepDone();

          const bool hasMeta = !rec.metadata.schemaName.empty() ||
                               !rec.metadata.objectName.empty() ||
                               !rec.metadata.objectKind.empty() ||
                               !rec.metadata.signature.empty() ||
                               !rec.metadata.definition.empty();
          if (hasMeta) {
            upsertMeta.reset();
            upsertMeta.bindStdString(1, rec.uri);
            upsertMeta.bindStdString(2, rec.metadata.schemaName);
            upsertMeta.bindStdString(3, rec.metadata.objectName);
            upsertMeta.bindStdString(4, rec.metadata.objectKind);
            upsertMeta.bindStdString(5, rec.metadata.signature);
            upsertMeta.bindStdString(6, rec.metadata.definition);
            upsertMeta.stepDone();
          } else {
            delMeta.reset();
            delMeta.bindStdString(1, rec.uri);
            delMeta.stepDone();
          }

          for (const auto &h : rec.hits) {
            insRef.reset();
            insRef.bindStdString(1, rec.uri);
            insRef.bindInt(2, static_cast<int>(h.role));
            insRef.bindInt64(3, static_cast<std::int64_t>(h.range.begin));
            insRef.bindInt64(4, static_cast<std::int64_t>(h.range.end));
            insRef.bindStdString(5, h.objectName);
            insRef.bindStdString(6, lowerAsciiStd(stripQuotesStd(h.objectName)));
            insRef.bindStdString(7, h.columnName);
            insRef.bindStdString(8, lowerAsciiStd(stripQuotesStd(h.columnName)));
            insRef.bindStdString(9, h.previewLine);
            insRef.bindInt(10, h.quoted ? 1 : 0);
            insRef.stepDone();
          }
        }

        for (const auto &kv : existing) {
          if (keep.count(kv.first) != 0) continue;
          delRefs.reset();
          delRefs.bindStdString(1, kv.first);
          delRefs.stepDone();
          delMeta.reset();
          delMeta.bindStdString(1, kv.first);
          delMeta.stepDone();
          delDoc.reset();
          delDoc.bindStdString(1, kv.first);
          delDoc.stepDone();
        }
        execSql(db.get(), "COMMIT;");
      } catch (...) {
        try { execSql(db.get(), "ROLLBACK;"); } catch (...) {}
        throw;
      }
    });
    return true;
  } catch (const std::exception &e) {
    if (errorOut) *errorOut = QString::fromUtf8(e.what());
    return false;
  }
}

bool WorkspaceIndexSqliteStore::load(sql::compiler::SqlWorkspaceStubIndex &index,
                                     QString *errorOut) const {
  if (dbPath_.isEmpty()) return false;
  try {
    auto db = openStore(dbPath_, false);
    if (!db) return false;
    std::vector<sql::compiler::WorkspaceStubRecord> records;
    std::unordered_map<std::string, std::size_t> posByUri;
    {
      Statement selDoc(db.get(),
                       "SELECT uri, doc_kind, dialect, extension, content_hash, mtime_ns, byte_size "
                       "FROM workspace_documents;");
      while (selDoc.stepRow()) {
        sql::compiler::WorkspaceStubRecord rec;
        rec.uri = selDoc.columnString(0);
        const int dk = sqlite3_column_int(selDoc.stmt, 1);
        if (dk < 0 || dk > 4) continue;
        rec.docKind = static_cast<sql::compiler::WorkspaceDocKind>(dk);
        rec.dialect = static_cast<sql::compiler::Dialect>(sqlite3_column_int(selDoc.stmt, 2));
        rec.extension = static_cast<sql::compiler::SqlExtension>(sqlite3_column_int(selDoc.stmt, 3));
        rec.contentHash = static_cast<std::uint64_t>(sqlite3_column_int64(selDoc.stmt, 4));
        rec.mtimeNs = static_cast<std::int64_t>(sqlite3_column_int64(selDoc.stmt, 5));
        rec.byteSize = static_cast<std::uint64_t>(sqlite3_column_int64(selDoc.stmt, 6));
        posByUri[rec.uri] = records.size();
        records.push_back(std::move(rec));
      }
    }
    {
      Statement selRef(db.get(),
                       "SELECT uri, role, range_begin, range_end, object_name, column_name, preview_line, quoted "
                       "FROM workspace_references ORDER BY uri, range_begin;");
      while (selRef.stepRow()) {
        const std::string uri = selRef.columnString(0);
        const auto it = posByUri.find(uri);
        if (it == posByUri.end()) continue;
        auto &rec = records[it->second];
        sql::compiler::WorkspaceReferenceHit hit;
        hit.uri = uri;
        hit.docKind = rec.docKind;
        const int role = sqlite3_column_int(selRef.stmt, 1);
        hit.role = (role >= 0 && role <= 3)
            ? static_cast<sql::compiler::WorkspaceRefRole>(role)
            : sql::compiler::WorkspaceRefRole::Read;
        hit.range = {static_cast<std::size_t>(sqlite3_column_int64(selRef.stmt, 2)),
                     static_cast<std::size_t>(sqlite3_column_int64(selRef.stmt, 3))};
        hit.objectName = selRef.columnString(4);
        hit.columnName = selRef.columnString(5);
        hit.previewLine = selRef.columnString(6);
        hit.quoted = sqlite3_column_int(selRef.stmt, 7) != 0;
        rec.hits.push_back(std::move(hit));
      }
    }
    if (hasTable(db.get(), "workspace_object_metadata")) {
      Statement selMeta(db.get(),
                        "SELECT uri, schema_name, object_name, object_kind, signature, definition "
                        "FROM workspace_object_metadata;");
      while (selMeta.stepRow()) {
        const std::string uri = selMeta.columnString(0);
        const auto it = posByUri.find(uri);
        if (it == posByUri.end()) continue;
        auto &meta = records[it->second].metadata;
        meta.schemaName = selMeta.columnString(1);
        meta.objectName = selMeta.columnString(2);
        meta.objectKind = selMeta.columnString(3);
        meta.signature = selMeta.columnString(4);
        meta.definition = selMeta.columnString(5);
      }
    }
    index.importRecords(std::move(records));
    return true;
  } catch (const std::exception &e) {
    if (errorOut) *errorOut = QString::fromUtf8(e.what());
    return false;
  }
}

std::vector<sql::compiler::WorkspaceReferenceHit> WorkspaceIndexSqliteStore::queryReferences(
    const QString &objectName,
    const QString &columnName) const {
  std::vector<sql::compiler::WorkspaceReferenceHit> out;
  if (dbPath_.isEmpty() || objectName.trimmed().isEmpty()) return out;
  try {
    auto db = openStore(dbPath_, false);
    if (!db) return out;
    const std::string objKey = lowerAsciiStd(stripQuotesStd(objectName.trimmed().toStdString()));
    const std::string colKey = lowerAsciiStd(stripQuotesStd(columnName.trimmed().toStdString()));
    const char *sql = colKey.empty()
        ? "SELECT r.uri, d.doc_kind, r.role, r.range_begin, r.range_end, "
          "       r.object_name, r.column_name, r.preview_line, r.quoted "
          "FROM workspace_references r JOIN workspace_documents d ON d.uri = r.uri "
          "WHERE r.object_name_lower = ? AND r.column_name_lower = '' "
          "ORDER BY r.uri, r.range_begin;"
        : "SELECT r.uri, d.doc_kind, r.role, r.range_begin, r.range_end, "
          "       r.object_name, r.column_name, r.preview_line, r.quoted "
          "FROM workspace_references r JOIN workspace_documents d ON d.uri = r.uri "
          "WHERE r.object_name_lower = ? AND r.column_name_lower = ? "
          "ORDER BY r.uri, r.range_begin;";
    Statement sel(db.get(), sql);
    sel.bindStdString(1, objKey);
    if (!colKey.empty()) sel.bindStdString(2, colKey);
    while (sel.stepRow()) {
      sql::compiler::WorkspaceReferenceHit hit;
      hit.uri = sel.columnString(0);
      const int dk = sqlite3_column_int(sel.stmt, 1);
      hit.docKind = (dk >= 0 && dk <= 4)
          ? static_cast<sql::compiler::WorkspaceDocKind>(dk)
          : sql::compiler::WorkspaceDocKind::QueryTab;
      const int role = sqlite3_column_int(sel.stmt, 2);
      hit.role = (role >= 0 && role <= 3)
          ? static_cast<sql::compiler::WorkspaceRefRole>(role)
          : sql::compiler::WorkspaceRefRole::Read;
      hit.range = {static_cast<std::size_t>(sqlite3_column_int64(sel.stmt, 3)),
                   static_cast<std::size_t>(sqlite3_column_int64(sel.stmt, 4))};
      hit.objectName = sel.columnString(5);
      hit.columnName = sel.columnString(6);
      hit.previewLine = sel.columnString(7);
      hit.quoted = sqlite3_column_int(sel.stmt, 8) != 0;
      out.push_back(std::move(hit));
    }
  } catch (...) {
  }
  return out;
}

int ingestMetadataObjectsIntoWorkspaceIndex(
    sql::compiler::SqlWorkspaceStubIndex &index,
    const MetadataSnapshotPtr &metadata,
    sql::compiler::Dialect dialect,
    const QString &profileId,
    const sql::compiler::LanguageOptions &lang) {
  if (!metadata) return 0;
  int count = 0;
  for (const auto &obj : metadata->objects) {
    if (obj.definition.trimmed().isEmpty()) continue;
    const QString kindLower = obj.kind.trimmed().toLower();
    sql::compiler::WorkspaceDocKind docKind;
    if (kindLower == QLatin1String("view") || kindLower == QLatin1String("materializedview")) {
      docKind = sql::compiler::WorkspaceDocKind::DatabaseView;
    } else if (kindLower == QLatin1String("procedure") ||
               kindLower == QLatin1String("function") ||
               kindLower == QLatin1String("package")) {
      docKind = sql::compiler::WorkspaceDocKind::DatabaseRoutine;
    } else if (kindLower == QLatin1String("trigger")) {
      docKind = sql::compiler::WorkspaceDocKind::DatabaseTrigger;
    } else {
      continue;
    }
    const QString effectiveSchema = obj.schema.isEmpty() ? metadata->schema : obj.schema;
    const QString uri = QStringLiteral("db://%1/%2/%3/%4/%5")
                            .arg(profileId,
                                 obj.database.isEmpty() ? metadata->database : obj.database,
                                 effectiveSchema,
                                 kindLower,
                                 obj.name);
    sql::compiler::WorkspaceObjectMetadata meta;
    meta.schemaName = effectiveSchema.toStdString();
    meta.objectName = obj.name.toStdString();
    meta.objectKind = kindLower.toStdString();
    if (docKind == sql::compiler::WorkspaceDocKind::DatabaseRoutine) {
      QStringList args;
      for (const auto &col : obj.columns) {
        if (!col.input) continue;
        const QString part = col.type.isEmpty() ? col.name : (col.name + QLatin1Char(' ') + col.type);
        args.push_back(part);
      }
      if (!args.isEmpty()) {
        meta.signature = (obj.name + QLatin1Char('(') + args.join(QStringLiteral(", ")) + QLatin1Char(')')).toStdString();
      } else if (obj.maxArgs > 0 || obj.minArgs > 0) {
        meta.signature = QStringLiteral("%1(%2..%3)").arg(obj.name).arg(obj.minArgs).arg(obj.maxArgs).toStdString();
      } else {
        meta.signature = (obj.name + QStringLiteral("()")).toStdString();
      }
    } else if (!obj.type.isEmpty()) {
      meta.signature = obj.type.toStdString();
    }
    const QByteArray bytes = obj.definition.toUtf8();
    meta.definition.assign(bytes.constData(), std::size_t(bytes.size()));
    index.upsertDatabaseObject(uri.toStdString(), docKind, dialect,
                               std::string_view(bytes.constData(), std::size_t(bytes.size())),
                               std::move(meta), lang);
    ++count;
  }
  return count;
}

} // namespace quesail
