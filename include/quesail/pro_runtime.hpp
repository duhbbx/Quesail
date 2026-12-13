#pragma once

#include "quesail/pro_abi/quesail_pro_abi.h"

#include <QLibrary>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <cstdint>

namespace quesail {

struct ProLicenseStatus {
    bool loaded = false;
    bool active = false;
    int errorStatus = 0;
    QString errorMessage;
    QString licenseId;
    QString plan = QStringLiteral("community");
    QString customer;
    QString mode = QStringLiteral("community");
    QStringList features;
    qint64 maxSeats = 1;
    qint64 pdfMaxPages = 100;
    qint64 assessmentMaxPages = 50;
    qint64 migrationMaxTables = 100;
    qint64 migrationMaxBytes = 500LL * 1024LL * 1024LL;
    qint64 issuedAt = 0;
    qint64 expiresAt = 0;
    qint64 remainingDays = 0;
    bool clockRollbackDetected = false;
    QString machineFingerprint;
    bool docExportUnlimited = false;
    bool migrationUnlimited = false;
    bool collabEnabled = false;
};

class ProRuntime {
public:
    static ProRuntime &instance();

    // Default license storage directory inside Quesail application data folder.
    static QString defaultLicenseStorageDir(const QString &dataDirOverride = {});
    void setDefaultDataDirectory(const QString &dataDir);
    QString defaultDataDirectory() const;

    // Reload libraries cleanly (primarily for testing key rotation / custom directories).
    void resetForTesting();
    void setTestPublicKeyHexForTesting(const QString &pubKeyHex);

    bool ensureDocExportLoaded(QString *errorOut = nullptr);
    bool ensureSqlEngineLoaded(QString *errorOut = nullptr);
    bool ensureMigrationProLoaded(QString *errorOut = nullptr);

    QString machineRequestCode(QString *errorOut = nullptr);
    ProLicenseStatus licenseStatus(const QString &storageDir = {});
    ProLicenseStatus inspectLicense(const QString &tokenOrFilePath,
                                    const QString &storageDir = {},
                                    QString *errorOut = nullptr);
    ProLicenseStatus activateLicense(const QString &tokenOrFilePath,
                                     const QString &storageDir = {},
                                     QString *errorOut = nullptr);
    bool deactivateLicense(QString *receiptOut,
                           const QString &storageDir = {},
                           QString *errorOut = nullptr);

    // Document Export shared library calls
    bool exportPdf(const QString &html,
                   const QString &filePath,
                   const QString &title,
                   int maxFreePages,
                   const QString &watermarkText,
                   int *pageCountOut,
                   bool *watermarkedOut,
                   QString *errorOut,
                   const QString &storageDir = {});

    bool exportDocx(const QString &html,
                    const QString &filePath,
                    const QString &title,
                    int maxFreePages,
                    const QString &watermarkText,
                    int *pageCountOut,
                    bool *watermarkedOut,
                    QString *errorOut,
                    const QString &storageDir = {});

    // Migration commercial limits & live S5 byte meter
    QuesailProStatus checkMigrationPlanLimits(qint64 tableCount,
                                              qint64 estimatedBytes,
                                              QString *errorOut,
                                              const QString &storageDir = {});
    QuesailProStatus beginMigrationMeter(qint64 tableCount,
                                         quint64 *meterIdOut,
                                         QString *errorOut,
                                         const QString &storageDir = {});
    QuesailProStatus recordMigrationBytes(quint64 meterId,
                                          qint64 deltaBytes,
                                          QString *errorOut,
                                          const QString &storageDir = {});
    void endMigrationMeter(quint64 meterId);

    // Collaboration entitlement check
    QuesailProStatus checkCollaborationAccess(QString *errorOut,
                                            const QString &storageDir = {});

    // SQL Engine C ABI calls
    bool sqlDiagnoseJson(const QString &dialectKey, const QString &sql, QString *jsonOut);
    bool sqlCompleteJson(const QString &dialectKey, const QString &sql, int cursorOffset, QString *jsonOut);
    bool sqlOutlineJson(const QString &dialectKey, const QString &sql, QString *jsonOut);
    bool sqlFormatSql(const QString &dialectKey, const QString &sql, QString *sqlOut);
    bool sqlConvertJson(const QString &sourceDialectKey,
                        const QString &targetDialectKey,
                        const QString &sql,
                        QString *jsonOut);

    // Build handshake JSON using Quesail host attestation protocol.
    QByteArray buildHostContextJson(const QString &testPubKeyHexOverride = {}) const;

private:
    ProRuntime() = default;
    ~ProRuntime();
    ProRuntime(const ProRuntime &) = delete;
    ProRuntime &operator=(const ProRuntime &) = delete;

    QString locateLibraryPath(const QString &baseName) const;

    mutable QMutex mutex_;
    QString defaultDataDir_;
    QString testPubKeyHex_;

    QLibrary docExportLib_;
    QuesailProSession *docSession_ = nullptr;
    const QuesailDocExportApiV1 *docApi_ = nullptr;

    QLibrary sqlEngineLib_;
    QuesailProSession *sqlSession_ = nullptr;
    const QuesailSqlEngineApiV1 *sqlApi_ = nullptr;

    QLibrary migrationProLib_;
    QuesailProSession *migSession_ = nullptr;
    const QuesailMigrationProApiV1 *migApi_ = nullptr;
};

} // namespace quesail
