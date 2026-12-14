#pragma once
#include <QString>
#include <QByteArray>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>
#include <optional>
namespace quesail {
// One short-lived SQLite handle per caller/thread; no database drivers or network.
class LocalStore {
public:
 explicit LocalStore(const QString& path);
 ~LocalStore();
 // Compare values obtained from the same handle to detect commits by other callers.
 int dataVersion() const;
 std::optional<QByteArray> document(const QString& key)const;
 void putDocument(const QString& key,const QByteArray& value);
 std::optional<QByteArray> secret(const QString& profile)const;
 void putSecret(const QString& profile,const QByteArray& cipher);
 void removeSecret(const QString& profile);
 void retainSecrets(const QStringList& profiles);
 void transaction(const std::function<void()>&);
 bool checkpointWal(qint64* walBytesAfter = nullptr);
private:struct Impl;std::unique_ptr<Impl> d;
};
struct SqliteWalHealth {
    qint64 dbBytes = 0;
    qint64 walBytes = 0;
    bool exceedsThreshold = false;
};
SqliteWalHealth checkSqliteWalHealth(const QString& dbPath,
                                     qint64 warnThresholdBytes = 64LL * 1024 * 1024);

struct LocalStoreIntegrityReport {
    bool healthy = false;
    bool exists = false;
    QString detail;
};
LocalStoreIntegrityReport checkLocalStoreIntegrity(const QString& dbPath);
QString quarantineCorruptLocalStore(const QString& dbPath, const QString& stamp = {});

struct SqliteMissingModuleHint {
    bool detected = false;
    QString moduleName;
    QString suggestedExtension;
    QString remediation;
};
SqliteMissingModuleHint diagnoseSqliteMissingModuleError(const QString& errorText);
bool validateSqliteExtensionPath(const QString& path, QString* reason = nullptr);
QString inferSqliteColumnTypeFromSamples(const QStringList& sampleValues);
QString buildSqliteCsvCreateTableSql(const QString& tableName,
                                     const QStringList& headers,
                                     const QVector<QStringList>& sampleRows);

QString localStorePath(const QString& directory);
bool hasLocalWorkspace(const QString& directory);
// Run under the shared workspace lock before opening the current store.
void migrateLocalWorkspace(const QString& directory);
// Read/import a legacy document once. The old file is kept; SQLite then wins.
std::optional<QByteArray> localDocument(const QString& database,const QString& key,const QString& legacy={});
}
