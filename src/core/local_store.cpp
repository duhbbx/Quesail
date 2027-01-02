#include "quesail/local_store.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/fault_injection.hpp"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <chrono>
#include <sqlite3.h>
#include <stdexcept>
#include <thread>
namespace quesail {
namespace {
struct BusyError final : std::runtime_error {
  using std::runtime_error::runtime_error;
};
void check(int rc, sqlite3 *db) {
  if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED)
    throw BusyError(sqlite3_errmsg(db));
  if (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE)
    throw std::runtime_error(sqlite3_errmsg(db));
}
template <typename Fn>
auto retryBusy(Fn &&fn) {
  for (int attempt = 0;; ++attempt) {
    try {
      return fn();
    } catch (const BusyError &) {
      if (attempt >= 8)
        throw;
      std::this_thread::sleep_for(std::chrono::milliseconds(15 * (attempt + 1)));
    }
  }
}
struct Statement {
  sqlite3 *db;
  sqlite3_stmt *s = nullptr;
  Statement(sqlite3 *db, const char *sql) : db(db) {
    check(sqlite3_prepare_v2(db, sql, -1, &s, nullptr), db);
  }
  ~Statement() { sqlite3_finalize(s); }
  void text(int n, const QString &value) {
    auto b = value.toUtf8();
    check(sqlite3_bind_text(s, n, b.constData(), b.size(), SQLITE_TRANSIENT),
          db);
  }
  void blob(int n, const QByteArray &value) {
    check(sqlite3_bind_blob(s, n, value.constData(), value.size(),
                            SQLITE_TRANSIENT),
          db);
  }
  bool row() {
    auto rc = sqlite3_step(s);
    check(rc, db);
    return rc == SQLITE_ROW;
  }
  QByteArray bytes(int n) {
    int len = sqlite3_column_bytes(s, n);
    if (len > 8 * 1024 * 1024)
      throw std::runtime_error("本地配置超过 8 MiB");
    return QByteArray(static_cast<const char *>(sqlite3_column_blob(s, n)),
                      len);
  }
};
} // namespace
struct LocalStore::Impl {
  QString path;
  sqlite3 *db = nullptr;
  ~Impl() {
    if (db)
      sqlite3_close(db);
  }
  void exec(const char *sql) {
    char *error = nullptr;
    auto rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    sqlite3_free(error);
    check(rc, db);
  }
};
namespace {
QMutex &verifiedStoresMutex() {
  static QMutex mutex;
  return mutex;
}

QSet<QString> &verifiedStoresSet() {
  static QSet<QString> paths;
  return paths;
}

QString normalizedStoreKey(const QString &path) {
  const QString canonical = QFileInfo(path).canonicalFilePath();
  return canonical.isEmpty() ? QFileInfo(path).absoluteFilePath() : canonical;
}

QString previousStorePath(const QString &directory) {
  return QDir(directory).filePath(previousProductName().toLower() + ".sqlite");
}

using SqliteHandle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

SqliteHandle openStoreForMigration(const QString &path, int flags) {
  sqlite3 *db = nullptr;
  const auto encoded = QFile::encodeName(path);
  const auto status = sqlite3_open_v2(encoded.constData(), &db, flags, nullptr);
  SqliteHandle handle(db, &sqlite3_close);
  check(status, db);
  sqlite3_busy_timeout(db, 1500);
  return handle;
}

void copyWorkspaceKey(const QString &source, const QString &destination) {
  const QFileInfo info(source);
  if (!info.exists() && !info.isSymLink()) return;
  QFile old(source);
  const auto privatePermissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
  const auto otherPermissions = QFileDevice::ReadGroup | QFileDevice::WriteGroup |
      QFileDevice::ReadOther | QFileDevice::WriteOther;
  if (info.isSymLink() || !info.isFile() || !old.open(QIODevice::ReadOnly) ||
      old.size() != 64 || (old.permissions() & otherPermissions))
    throw std::runtime_error("旧工作区的加密密钥无法安全迁移");
  const auto key = old.readAll();
  if (QFileInfo::exists(destination)) {
    QFile existing(destination);
    if (!QFileInfo(existing).isSymLink() && existing.open(QIODevice::ReadOnly) &&
        existing.size() == key.size() && !(existing.permissions() & otherPermissions) &&
        existing.readAll() == key)
      return; // A previous attempt completed the key before the database.
    throw std::runtime_error("目标工作区已有不同的加密密钥");
  }
  if (QFileInfo(destination).isSymLink())
    throw std::runtime_error("目标加密密钥不能是符号链接");
  QSaveFile out(destination);
  if (!out.open(QIODevice::WriteOnly) || !out.setPermissions(privatePermissions) ||
      out.write(key) != key.size() || !out.commit())
    throw std::runtime_error("无法保存迁移后的加密密钥");
}
} // namespace

QString localStorePath(const QString &directory) {
  return QDir(directory).filePath("quesail.sqlite");
}

bool hasLocalWorkspace(const QString &directory) {
  return QFileInfo::exists(localStorePath(directory)) ||
      QFileInfo::exists(previousStorePath(directory)) ||
      QFileInfo::exists(QDir(directory).filePath("connections.json"));
}

void migrateLocalWorkspace(const QString &directory) {
  const auto current = localStorePath(directory);
  const auto previous = previousStorePath(directory);
  if (QFileInfo::exists(current) || !QFileInfo::exists(previous)) return;
  if (QFileInfo(previous).isSymLink() || QFileInfo(current).isSymLink())
    throw std::runtime_error("本地配置数据库不能是符号链接");

  QTemporaryFile copy(QDir(directory).filePath(".workspace-migration-XXXXXX"));
  if (!copy.open() || !copy.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
    throw std::runtime_error("无法创建临时工作区数据库");
  copy.close();
  {
    auto old = openStoreForMigration(previous, SQLITE_OPEN_READONLY);
    auto next = openStoreForMigration(copy.fileName(), SQLITE_OPEN_READWRITE);
    auto *backup = sqlite3_backup_init(next.get(), "main", old.get(), "main");
    if (!backup) throw std::runtime_error(sqlite3_errmsg(next.get()));
    const auto copied = sqlite3_backup_step(backup, -1);
    const auto finished = sqlite3_backup_finish(backup);
    if (copied != SQLITE_DONE || finished != SQLITE_OK)
      throw std::runtime_error("无法复制旧工作区数据库");
  }
  copyWorkspaceKey(previous + ".key", current + ".key");
  if (!copy.rename(current))
    throw std::runtime_error("无法启用迁移后的工作区数据库");
  copy.setAutoRemove(false);
}
LocalStore::LocalStore(const QString &path) : d(std::make_unique<Impl>()) {
  d->path = path;
  if (QFileInfo(path).isSymLink())
    throw std::runtime_error("本地配置数据库不能是符号链接");
  if (!QDir().mkpath(QFileInfo(path).absolutePath()))
    throw std::runtime_error("无法创建本地配置目录");
  auto bytes = QFile::encodeName(path);
  check(sqlite3_open_v2(bytes.constData(), &d->db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_NOMUTEX,
                        nullptr),
        d->db);
  sqlite3_busy_timeout(d->db, 10000);
  const QString storeKey = normalizedStoreKey(path);
  bool alreadyVerified = false;
  {
    QMutexLocker locker(&verifiedStoresMutex());
    alreadyVerified = verifiedStoresSet().contains(storeKey);
  }
  d->exec("PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON; PRAGMA "
          "secure_delete=ON; PRAGMA journal_size_limit=8388608; PRAGMA "
          "max_page_count=16384;");
  if (!alreadyVerified) {
    int userVersion = 0;
    {
      Statement s(d->db, "PRAGMA user_version");
      if (s.row())
        userVersion = sqlite3_column_int(s.s, 0);
      if (userVersion > 1)
        throw std::runtime_error("本地数据库版本较新，未覆盖");
    }
    QString journalMode;
    {
      Statement s(d->db, "PRAGMA journal_mode");
      if (s.row())
        journalMode = QString::fromUtf8(
            reinterpret_cast<const char *>(sqlite3_column_text(s.s, 0))).toLower();
    }
    bool schemaMissing = false;
    if (userVersion >= 1) {
      Statement s(d->db,
                  "SELECT count(*) FROM sqlite_master WHERE type='table' AND "
                  "name IN ('app_documents','connection_secrets')");
      if (s.row())
        schemaMissing = sqlite3_column_int(s.s, 0) < 2;
    }
    if (userVersion < 1 || journalMode != "wal" || schemaMissing) {
      if (!QFile::setPermissions(path,
                                 QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        throw std::runtime_error("无法设置本地配置文件权限");
      retryBusy([&] {
        if (journalMode != "wal") {
          d->exec("PRAGMA journal_mode=WAL;");
          journalMode = QStringLiteral("wal");
        }
        if (userVersion < 1 || schemaMissing) {
          d->exec("BEGIN IMMEDIATE");
          try {
            d->exec("CREATE TABLE IF NOT EXISTS app_documents(key TEXT PRIMARY "
                    "KEY,value BLOB NOT NULL CHECK(length(value)<=8388608));"
                    "CREATE TABLE IF NOT EXISTS connection_secrets(profile_id "
                    "TEXT PRIMARY KEY,cipher BLOB NOT NULL "
                    "CHECK(length(cipher)<=65536));PRAGMA user_version=1;");
            d->exec("COMMIT");
            userVersion = 1;
            schemaMissing = false;
          } catch (...) {
            try {
              if (!sqlite3_get_autocommit(d->db))
                d->exec("ROLLBACK");
            } catch (...) {
            }
            throw;
          }
        }
      });
    }
    QMutexLocker locker(&verifiedStoresMutex());
    verifiedStoresSet().insert(normalizedStoreKey(path));
  }
}
LocalStore::~LocalStore() = default;
int LocalStore::dataVersion() const {
  Statement version(d->db, "PRAGMA data_version");
  return version.row() ? sqlite3_column_int(version.s, 0) : 0;
}

std::optional<QByteArray> LocalStore::document(const QString &key) const {
  Statement s(d->db, "SELECT value FROM app_documents WHERE key=?");
  s.text(1, key);
  if (!s.row())
    return {};
  return s.bytes(0);
}
void LocalStore::putDocument(const QString &key, const QByteArray &bytes) {
  if (bytes.size() > 8 * 1024 * 1024)
    throw std::runtime_error("本地配置超过 8 MiB");
  if (const FaultHit hit = evaluateFaultPoint("local_store.before_write"); hit.triggered()) {
    if (hit.action == FaultAction::ReturnBusy)
      throw BusyError(hit.errorMessage.isEmpty() ? std::string("SQLITE_BUSY (injected)") : hit.errorMessage.toStdString());
    if (hit.action == FaultAction::FailWithError)
      throw std::runtime_error(hit.errorMessage.isEmpty() ? std::string("Injected fault at local_store.before_write") : hit.errorMessage.toStdString());
  }
  retryBusy([&] {
    Statement s(d->db, "INSERT INTO app_documents(key,value) VALUES(?,?) ON "
                       "CONFLICT(key) DO UPDATE SET value=excluded.value");
    s.text(1, key);
    s.blob(2, bytes);
    s.row();
  });
}
std::optional<QByteArray> LocalStore::secret(const QString &key) const {
  Statement s(d->db,
              "SELECT cipher FROM connection_secrets WHERE profile_id=?");
  s.text(1, key);
  if (!s.row())
    return {};
  return s.bytes(0);
}
void LocalStore::putSecret(const QString &key, const QByteArray &bytes) {
  if (bytes.size() > 65536)
    throw std::runtime_error("加密凭据超过上限");
  retryBusy([&] {
    Statement s(d->db,
                "INSERT INTO connection_secrets(profile_id,cipher) VALUES(?,?) "
                "ON CONFLICT(profile_id) DO UPDATE SET cipher=excluded.cipher");
    s.text(1, key);
    s.blob(2, bytes);
    s.row();
  });
}
void LocalStore::removeSecret(const QString &key) {
  retryBusy([&] {
    Statement s(d->db, "DELETE FROM connection_secrets WHERE profile_id=?");
    s.text(1, key);
    s.row();
  });
}
void LocalStore::retainSecrets(const QStringList &profiles) {
  Statement s(d->db, "SELECT profile_id FROM connection_secrets");
  const QSet<QString> retained(profiles.begin(),profiles.end());
  QStringList remove;
  while (s.row()) {
    auto id = QString::fromUtf8(
        reinterpret_cast<const char *>(sqlite3_column_text(s.s, 0)));
    if (!retained.contains(id))
      remove << id;
  }
  for (const auto &id : remove)
    removeSecret(id);
}
void LocalStore::transaction(const std::function<void()> &fn) {
  retryBusy([&] {
    d->exec("BEGIN IMMEDIATE");
    try {
      fn();
      d->exec("COMMIT");
    } catch (...) {
      try {
        if (!sqlite3_get_autocommit(d->db))
          d->exec("ROLLBACK");
      } catch (...) {
      }
      throw;
    }
  });
}
std::optional<QByteArray> localDocument(const QString &database,
                                        const QString &key,
                                        const QString &legacy) {
  LocalStore store(database);
  if (auto bytes = store.document(key))
    return bytes;
  if (legacy.isEmpty() || !QFileInfo::exists(legacy))
    return {};
  QFile file(legacy);
  if (!file.open(QIODevice::ReadOnly) || file.size() > 8 * 1024 * 1024)
    throw std::runtime_error("无法读取旧配置");
  auto bytes = file.read(8 * 1024 * 1024 + 1);
  QJsonParseError error;
  auto json = QJsonDocument::fromJson(bytes, &error);
  if (bytes.size() > 8 * 1024 * 1024 ||
      error.error != QJsonParseError::NoError ||
      (!json.isObject() && !json.isArray()))
    throw std::runtime_error("旧配置损坏，未导入或覆盖");
  store.transaction([&] {
    if (!store.document(key))
      store.putDocument(key, bytes);
  });
  return store.document(key);
}

bool LocalStore::checkpointWal(qint64 *walBytesAfter) {
  if (!d || !d->db)
    return false;
  char *err = nullptr;
  sqlite3_exec(d->db, "PRAGMA journal_size_limit = 16777216;", nullptr, nullptr, &err);
  sqlite3_free(err);
  int logFrames = 0;
  int ckptFrames = 0;
  const int rc = sqlite3_wal_checkpoint_v2(
      d->db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, &logFrames, &ckptFrames);
  if (walBytesAfter) {
    const QFileInfo walInfo(d->path + QStringLiteral("-wal"));
    *walBytesAfter = (walInfo.exists() && walInfo.isFile()) ? walInfo.size() : 0;
  }
  return rc == SQLITE_OK;
}

SqliteWalHealth checkSqliteWalHealth(const QString &dbPath, qint64 warnThresholdBytes) {
  SqliteWalHealth health;
  const QFileInfo dbInfo(dbPath);
  if (dbInfo.exists() && dbInfo.isFile())
    health.dbBytes = dbInfo.size();
  const QFileInfo walInfo(dbPath + QStringLiteral("-wal"));
  if (walInfo.exists() && walInfo.isFile())
    health.walBytes = walInfo.size();
  health.exceedsThreshold = (warnThresholdBytes > 0 && health.walBytes >= warnThresholdBytes);
  return health;
}

LocalStoreIntegrityReport checkLocalStoreIntegrity(const QString &dbPath) {
  LocalStoreIntegrityReport report;
  const QFileInfo info(dbPath);
  if (!info.exists()) {
    report.healthy = true;
    report.exists = false;
    report.detail = QStringLiteral("数据库尚未创建");
    return report;
  }
  report.exists = true;
  if (!info.isFile() || info.size() == 0) {
    report.healthy = false;
    report.detail = QStringLiteral("本地库文件无效或为空");
    return report;
  }
  sqlite3 *raw = nullptr;
  const QByteArray encoded = QFile::encodeName(dbPath);
  const int openRc = sqlite3_open_v2(
      encoded.constData(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
  SqliteHandle handle(raw, &sqlite3_close);
  if (openRc != SQLITE_OK || !handle) {
    report.healthy = false;
    report.detail = handle ? QString::fromUtf8(sqlite3_errmsg(handle.get()))
                           : QStringLiteral("无法打开 SQLite 文件");
    return report;
  }
  sqlite3_stmt *stmt = nullptr;
  const int prepRc = sqlite3_prepare_v2(handle.get(), "PRAGMA quick_check(1);", -1, &stmt, nullptr);
  if (prepRc != SQLITE_OK || !stmt) {
    report.healthy = false;
    report.detail = QString::fromUtf8(sqlite3_errmsg(handle.get()));
    return report;
  }
  const int stepRc = sqlite3_step(stmt);
  if (stepRc == SQLITE_ROW) {
    const QString result = QString::fromUtf8(
        reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0))).trimmed();
    report.healthy = (result.compare(QLatin1String("ok"), Qt::CaseInsensitive) == 0);
    report.detail = result;
  } else {
    report.healthy = false;
    report.detail = QString::fromUtf8(sqlite3_errmsg(handle.get()));
  }
  sqlite3_finalize(stmt);
  return report;
}

QString quarantineCorruptLocalStore(const QString &dbPath, const QString &stamp) {
  {
    QMutexLocker locker(&verifiedStoresMutex());
    verifiedStoresSet().remove(normalizedStoreKey(dbPath));
  }
  if (!QFileInfo::exists(dbPath))
    return {};
  const QString suffix = QStringLiteral(".corrupt.") +
      (stamp.trimmed().isEmpty()
           ? QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMddHHmmss"))
           : stamp.trimmed());
  const QString movedMain = dbPath + suffix;
  if (!QFile::rename(dbPath, movedMain))
    return {};
  for (const QString &side : {QStringLiteral("-wal"), QStringLiteral("-shm")}) {
    const QString sidePath = dbPath + side;
    if (QFileInfo::exists(sidePath))
      QFile::rename(sidePath, sidePath + suffix);
  }
  return movedMain;
}

SqliteMissingModuleHint diagnoseSqliteMissingModuleError(const QString &errorText) {
  SqliteMissingModuleHint hint;
  static const QRegularExpression moduleRe(
      QStringLiteral("no\\s+such\\s+module\\s*:\\s*([A-Za-z0-9_.-]+)"),
      QRegularExpression::CaseInsensitiveOption);
  const auto match = moduleRe.match(errorText);
  if (!match.hasMatch())
    return hint;

  hint.detected = true;
  hint.moduleName = match.captured(1);
  const QString lower = hint.moduleName.toLower();
  if (lower == QLatin1String("vec0")) {
    hint.suggestedExtension = QStringLiteral("sqlite-vec");
  } else if (lower == QLatin1String("spatialite") ||
             lower == QLatin1String("virtualspatialindex")) {
    hint.suggestedExtension = QStringLiteral("mod_spatialite");
  } else if (lower == QLatin1String("fts5")) {
    hint.suggestedExtension = QStringLiteral("sqlite3-fts5");
  } else if (lower == QLatin1String("rtree")) {
    hint.suggestedExtension = QStringLiteral("sqlite3-rtree");
  } else if (lower == QLatin1String("spellfix1")) {
    hint.suggestedExtension = QStringLiteral("spellfix");
  } else {
    hint.suggestedExtension = hint.moduleName;
  }
  hint.remediation = QStringLiteral(
      "SQLite virtual table module '%1' requires loading the '%2' extension before querying.")
      .arg(hint.moduleName, hint.suggestedExtension);
  return hint;
}

bool validateSqliteExtensionPath(const QString &path, QString *reason) {
  const QString trimmed = path.trimmed();
  if (trimmed.isEmpty()) {
    if (reason) *reason = QStringLiteral("Extension path is empty.");
    return false;
  }
  for (const QChar ch : trimmed) {
    if (ch.unicode() < 32) {
      if (reason) *reason = QStringLiteral("Extension path contains control characters.");
      return false;
    }
  }
  const QString slashed = QString(trimmed).replace(QLatin1Char('\\'), QLatin1Char('/'));
  if (slashed.split(QLatin1Char('/'), Qt::SkipEmptyParts).contains(QStringLiteral(".."))) {
    if (reason) *reason = QStringLiteral("Extension path must not contain '..' traversal segments.");
    return false;
  }
  const QString normalized = QDir::cleanPath(slashed);
  const QString lower = normalized.toLower();
  if (!lower.endsWith(QLatin1String(".dylib")) &&
      !lower.endsWith(QLatin1String(".so")) &&
      !lower.endsWith(QLatin1String(".dll"))) {
    if (reason) *reason = QStringLiteral("SQLite extension must use .dylib, .so, or .dll.");
    return false;
  }
  return true;
}

QString buildSqliteLoadExtensionSql(const SqliteExtensionLoadSpec &spec, QString *error) {
  if (!validateSqliteExtensionPath(spec.libraryPath, error))
    return {};
  const QString entry = spec.entryPoint.trimmed();
  if (!entry.isEmpty()) {
    static const QRegularExpression entryRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,127}$"));
    if (!entryRe.match(entry).hasMatch()) {
      if (error) *error = QStringLiteral("SQLite extension entry point must be a valid C identifier.");
      return {};
    }
  }
  QString escapedPath = spec.libraryPath.trimmed();
  escapedPath.replace(QLatin1Char('\''), QStringLiteral("''"));
  if (entry.isEmpty())
    return QStringLiteral("SELECT load_extension('%1');").arg(escapedPath);
  return QStringLiteral("SELECT load_extension('%1', '%2');").arg(escapedPath, entry);
}

QString buildSqliteAttachDatabaseSql(const QString &filePath,
                                     const QString &alias,
                                     QString *error) {
  const QString path = filePath.trimmed();
  if (path.isEmpty()) {
    if (error) *error = QStringLiteral("附加 SQLite 数据库文件路径不能为空。");
    return {};
  }
  for (const QChar ch : path) {
    if (ch.unicode() < 32) {
      if (error) *error = QStringLiteral("SQLite 数据库路径包含无效控制字符。");
      return {};
    }
  }
  const QString slashed = QString(path).replace(QLatin1Char('\\'), QLatin1Char('/'));
  if (slashed.split(QLatin1Char('/'), Qt::SkipEmptyParts).contains(QStringLiteral(".."))) {
    if (error) *error = QStringLiteral("SQLite 数据库路径禁止包含 '..' 目录穿越片段。");
    return {};
  }

  const QString cleanAlias = alias.trimmed();
  static const QRegularExpression aliasRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
  if (!aliasRe.match(cleanAlias).hasMatch() ||
      cleanAlias.compare(QLatin1String("main"), Qt::CaseInsensitive) == 0 ||
      cleanAlias.compare(QLatin1String("temp"), Qt::CaseInsensitive) == 0) {
    if (error) *error = QStringLiteral("附加库别名必须是合法标识符且不能为 main 或 temp。");
    return {};
  }

  QString escapedPath = path;
  escapedPath.replace(QLatin1Char('\''), QStringLiteral("''"));
  QString escapedAlias = cleanAlias;
  escapedAlias.replace(QLatin1Char('"'), QStringLiteral("\"\""));
  return QStringLiteral("ATTACH DATABASE '%1' AS \"%2\";").arg(escapedPath, escapedAlias);
}

QString buildSqliteDetachDatabaseSql(const QString &alias, QString *error) {
  const QString cleanAlias = alias.trimmed();
  static const QRegularExpression aliasRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
  if (!aliasRe.match(cleanAlias).hasMatch() ||
      cleanAlias.compare(QLatin1String("main"), Qt::CaseInsensitive) == 0 ||
      cleanAlias.compare(QLatin1String("temp"), Qt::CaseInsensitive) == 0) {
    if (error) *error = QStringLiteral("不能分离 main/temp 主临时库或无效别名。");
    return {};
  }
  QString escapedAlias = cleanAlias;
  escapedAlias.replace(QLatin1Char('"'), QStringLiteral("\"\""));
  return QStringLiteral("DETACH DATABASE \"%1\";").arg(escapedAlias);
}

QVector<SqliteAttachedDatabase> parseSqliteDatabaseListRows(const QVector<QStringList> &rows) {
  QVector<SqliteAttachedDatabase> out;
  out.reserve(rows.size());
  for (const QStringList &row : rows) {
    if (row.size() < 2)
      continue;
    SqliteAttachedDatabase item;
    item.seq = row.at(0).trimmed().toInt();
    item.alias = row.at(1).trimmed();
    if (item.alias.isEmpty())
      continue;
    item.filePath = row.size() >= 3 ? row.at(2).trimmed() : QString{};
    item.isMainOrTemp =
        (item.alias.compare(QLatin1String("main"), Qt::CaseInsensitive) == 0 ||
         item.alias.compare(QLatin1String("temp"), Qt::CaseInsensitive) == 0);
    out.append(std::move(item));
  }
  return out;
}

bool looksLikeEncryptedSqliteHeader(const QByteArray &headerBytes, qint64 fileSizeBytes) {
  if (fileSizeBytes < 1024 || (fileSizeBytes % 1024) != 0)
    return false;
  if (headerBytes.size() < 16)
    return false;
  static const QByteArray kPlainMagic("SQLite format 3\0", 16);
  if (headerBytes.startsWith(kPlainMagic))
    return false;
  int nonAsciiCount = 0;
  const int inspectLen = qMin(headerBytes.size(), 64);
  for (int i = 0; i < inspectLen; ++i) {
    const unsigned char b = static_cast<unsigned char>(headerBytes.at(i));
    if (b < 9 || (b > 13 && b < 32) || b >= 127)
      ++nonAsciiCount;
  }
  return nonAsciiCount >= 4;
}

QStringList buildSqlCipherSessionPragmas(const SqlCipherSessionOptions &options,
                                         QString *error) {
  if (options.cipherCompatibility != 3 && options.cipherCompatibility != 4) {
    if (error) *error = QStringLiteral("SQLCipher 兼容版本仅支持 3 或 4。");
    return {};
  }
  if (options.kdfIter != 0 && (options.kdfIter < 1000 || options.kdfIter > 10000000)) {
    if (error) *error = QStringLiteral("SQLCipher kdf_iter 必须在 1000..10000000 之间。");
    return {};
  }
  if (options.cipherPageSize != 0) {
    const int p = options.cipherPageSize;
    const bool powerOfTwo = (p >= 512 && p <= 65536 && (p & (p - 1)) == 0);
    if (!powerOfTwo) {
      if (error) *error = QStringLiteral("SQLCipher cipher_page_size 必须是 512..65536 之间的 2 的幂。");
      return {};
    }
  }

  QStringList out;
  out << QStringLiteral("PRAGMA cipher_compatibility = %1;").arg(options.cipherCompatibility);
  if (options.kdfIter > 0)
    out << QStringLiteral("PRAGMA kdf_iter = %1;").arg(options.kdfIter);
  if (options.cipherPageSize > 0)
    out << QStringLiteral("PRAGMA cipher_page_size = %1;").arg(options.cipherPageSize);
  out << QStringLiteral("SELECT count(*) FROM sqlite_master;");
  return out;
}

QString inferSqliteColumnTypeFromSamples(const QStringList &sampleValues) {
  static const QRegularExpression strictIntRe(
      QStringLiteral("\\A[+-]?(?:0|[1-9]\\d*)\\z"));
  static const QRegularExpression strictRealRe(
      QStringLiteral("\\A[+-]?(?:(?:0|[1-9]\\d*)(?:\\.\\d*)?|\\.\\d+)(?:[eE][+-]?\\d+)?\\z"));
  bool sawValue = false;
  bool allInt = true;
  bool allReal = true;

  for (const QString &raw : sampleValues) {
    const QString s = raw.trimmed();
    if (s.isEmpty())
      continue;
    sawValue = true;
    if (allInt && !strictIntRe.match(s).hasMatch())
      allInt = false;
    if (allReal && !strictRealRe.match(s).hasMatch())
      allReal = false;
    if (!allInt && !allReal)
      return QStringLiteral("TEXT");
  }
  if (!sawValue)
    return QStringLiteral("TEXT");
  if (allInt)
    return QStringLiteral("INTEGER");
  if (allReal)
    return QStringLiteral("REAL");
  return QStringLiteral("TEXT");
}

QString buildSqliteCsvCreateTableSql(const QString &tableName,
                                     const QStringList &headers,
                                     const QVector<QStringList> &sampleRows) {
  const QString tbl = tableName.trimmed();
  if (tbl.isEmpty() || headers.isEmpty())
    return {};
  auto qIdent = [](const QString &id) {
    return QLatin1Char('"') + QString(id).replace(QLatin1Char('"'), QStringLiteral("\"\"")) + QLatin1Char('"');
  };

  QSet<QString> usedCols;
  QStringList colDefs;
  colDefs.reserve(headers.size());
  for (int c = 0; c < headers.size(); ++c) {
    QString colName = headers.at(c).trimmed();
    if (colName.isEmpty())
      colName = QStringLiteral("column_%1").arg(c + 1);
    QString candidate = colName;
    int suffix = 2;
    while (usedCols.contains(candidate.toCaseFolded())) {
      candidate = QStringLiteral("%1_%2").arg(colName).arg(suffix++);
    }
    usedCols.insert(candidate.toCaseFolded());

    QStringList samples;
    samples.reserve(sampleRows.size());
    for (const QStringList &row : sampleRows) {
      if (c < row.size())
        samples.append(row.at(c));
    }
    colDefs.append(QStringLiteral("%1 %2").arg(qIdent(candidate), inferSqliteColumnTypeFromSamples(samples)));
  }
  return QStringLiteral("CREATE TABLE IF NOT EXISTS %1 (%2);")
      .arg(qIdent(tbl), colDefs.join(QStringLiteral(", ")));
}
} // namespace quesail
