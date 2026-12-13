#include "common/host_guard.hpp"
#include "license_dialog.hpp"
#include "migration_report_pdf.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/pro_runtime.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLibrary>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <ctime>
#include <vector>

#ifdef QUESAIL_HAS_OPENSSL
#  include <openssl/evp.h>
#endif

namespace {

using namespace quesail::pro_internal;

struct EphemeralKeyPair {
    std::string privHex;
    std::string pubHex;
    std::vector<uint8_t> privRaw;
};

EphemeralKeyPair generateTestEd25519KeyPair() {
    EphemeralKeyPair kp;
#ifdef QUESAIL_HAS_OPENSSL
    EVP_PKEY *pkey = nullptr;
    EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    if (pctx && EVP_PKEY_keygen_init(pctx) > 0 && EVP_PKEY_keygen(pctx, &pkey) > 0 && pkey) {
        uint8_t priv[32] = {};
        uint8_t pub[32] = {};
        size_t privLen = sizeof(priv);
        size_t pubLen = sizeof(pub);
        EVP_PKEY_get_raw_private_key(pkey, priv, &privLen);
        EVP_PKEY_get_raw_public_key(pkey, pub, &pubLen);
        kp.privRaw.assign(priv, priv + privLen);
        kp.privHex = bytesToHex(priv, privLen);
        kp.pubHex = bytesToHex(pub, pubLen);
    }
    if (pkey) EVP_PKEY_free(pkey);
    if (pctx) EVP_PKEY_CTX_free(pctx);
#endif
    return kp;
}

QString signTestToken(const EphemeralKeyPair &kp,
                      const QString &licId,
                      const QString &machineFp,
                      qint64 issuedAt,
                      qint64 expiresAt,
                      const QString &mode = QStringLiteral("offline"),
                      const QStringList &features = {QStringLiteral("doc_export_unlimited"),
                                                     QStringLiteral("migration_unlimited"),
                                                     QStringLiteral("collab")},
                      qint64 maxSeats = 3) {
    QJsonObject lim;
    lim.insert(QStringLiteral("max_seats"), maxSeats);
    lim.insert(QStringLiteral("pdf_max_pages"), -1);
    lim.insert(QStringLiteral("assessment_max_pages"), -1);
    lim.insert(QStringLiteral("migration_max_tables"), -1);
    lim.insert(QStringLiteral("migration_max_bytes"), -1);

    QJsonArray featArr;
    for (const QString &f : features)
        featArr.append(f);

    QJsonObject payload;
    payload.insert(QStringLiteral("v"), 1);
    payload.insert(QStringLiteral("lic_id"), licId);
    payload.insert(QStringLiteral("plan"), QStringLiteral("team_pro"));
    payload.insert(QStringLiteral("customer"), QStringLiteral("Quesail Test Corp"));
    payload.insert(QStringLiteral("mode"), mode);
    payload.insert(QStringLiteral("machine_fp"), machineFp);
    payload.insert(QStringLiteral("issued_at"), issuedAt);
    payload.insert(QStringLiteral("not_before"), issuedAt - 60);
    payload.insert(QStringLiteral("expires_at"), expiresAt);
    payload.insert(QStringLiteral("features"), featArr);
    payload.insert(QStringLiteral("limits"), lim);

    const QByteArray payloadBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    const std::string payloadB64 = base64UrlEncode(std::vector<uint8_t>(payloadBytes.begin(), payloadBytes.end()));
    const std::string msg = "QSL1." + payloadB64;

#ifdef QUESAIL_HAS_OPENSSL
    EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, kp.privRaw.data(), kp.privRaw.size());
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    std::vector<uint8_t> sig(64);
    size_t sigLen = sig.size();
    const bool ok = pkey && ctx && EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey) == 1 &&
                    EVP_DigestSign(ctx, sig.data(), &sigLen,
                                   reinterpret_cast<const unsigned char *>(msg.data()), msg.size()) == 1;
    if (ctx) EVP_MD_CTX_free(ctx);
    if (pkey) EVP_PKEY_free(pkey);
    if (!ok)
        return {};
    sig.resize(sigLen);
    return QString::fromStdString(msg + "." + base64UrlEncode(sig));
#else
    return {};
#endif
}

QString buildPagedHtmlReport(int pageBreaks) {
    QString html = QStringLiteral("<html><body><h1>Large Report</h1>");
    for (int i = 0; i < pageBreaks; ++i) {
        const QString style = (i > 0) ? QStringLiteral(" style=\"page-break-before: always;\"") : QString{};
        html += QStringLiteral("<p%1>Page %2: Cross-database schema verification entry.</p>")
                    .arg(style)
                    .arg(i + 1);
    }
    html += QStringLiteral("</body></html>");
    return html;
}

} // namespace

class ProModulesTest : public QObject {
    Q_OBJECT

private slots:
    void sharedLibrariesLoadAndRejectForeignHost() {
        auto &rt = quesail::ProRuntime::instance();
        rt.resetForTesting();
        QString err;
        QVERIFY2(rt.ensureDocExportLoaded(&err), qPrintable(err));
        QVERIFY2(rt.ensureSqlEngineLoaded(&err), qPrintable(err));
        QVERIFY2(rt.ensureMigrationProLoaded(&err), qPrintable(err));

        // Direct bootstrap call from an unauthorized / spoofed host context must be denied cleanly.
        const QString migPath = []() {
            const QString appDir = QCoreApplication::applicationDirPath();
#if defined(Q_OS_MACOS)
            const QString name = QStringLiteral("libquesail_migration_pro.dylib");
#elif defined(Q_OS_WIN)
            const QString name = QStringLiteral("quesail_migration_pro.dll");
#else
            const QString name = QStringLiteral("libquesail_migration_pro.so");
#endif
            const QStringList candidates = {
                QDir(appDir).filePath(QStringLiteral("../Frameworks/") + name),
                QDir(appDir).filePath(QStringLiteral("pro_libs/") + name),
                QDir(appDir).filePath(name),
            };
            for (const QString &p : candidates) {
                if (QFile::exists(p))
                    return p;
            }
            return name;
        }();
        QLibrary directLib(migPath);
        QVERIFY2(directLib.load(), qPrintable(directLib.errorString()));
        auto bootFn = reinterpret_cast<QuesailMigrationProBootstrapFn>(
            directLib.resolve("quesail_migration_pro_bootstrap"));
        QVERIFY(bootFn != nullptr);
        // Unexported internal functions must NOT be visible in the shared library symbol table.
        QVERIFY(directLib.resolve("evaluateStoredLicense") == nullptr);

        QuesailProSession *badSession = nullptr;
        const QuesailMigrationProApiV1 *badApi = nullptr;
        const QuesailProStatus badSt = bootFn(
            QUESAIL_PRO_ABI_VERSION,
            R"({"app":"OtherApp","pid":12345,"version":"1.0","nonce_tag":"0000"})",
            &badSession,
            &badApi);
        QCOMPARE(badSt, QS_PRO_ERR_HOST_DENIED);
        QVERIFY(badSession == nullptr);
        QVERIFY(badApi == nullptr);
    }

    void offlineEd25519ActivationClockAntiRollbackAndRevocation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const EphemeralKeyPair kp = generateTestEd25519KeyPair();
        QVERIFY(!kp.pubHex.empty());

        auto &rt = quesail::ProRuntime::instance();
        rt.resetForTesting();
        rt.setTestPublicKeyHexForTesting(QString::fromStdString(kp.pubHex));

        QString reqErr;
        const QString reqCode = rt.machineRequestCode(&reqErr);
        QVERIFY2(reqCode.startsWith(QStringLiteral("QREQ-1-")), qPrintable(reqErr));

        // Extract fp from current status
        const auto freeSt = rt.licenseStatus(dir.path());
        QVERIFY(freeSt.loaded);
        QVERIFY(!freeSt.active);
        QVERIFY(!freeSt.machineFingerprint.isEmpty());

        const qint64 now = static_cast<qint64>(std::time(nullptr));

        // 1. Tampered signature must fail with QS_PRO_ERR_LICENSE_INVALID_SIGNATURE (4005).
        const QString goodToken = signTestToken(kp, QStringLiteral("LIC-TEST-001"), freeSt.machineFingerprint,
                                                now - 3600, now + 86400 * 30);
        QVERIFY(goodToken.startsWith(QStringLiteral("QSL1.")));
        QString tampered = goodToken;
        tampered[tampered.size() - 2] = (tampered[tampered.size() - 2] == QLatin1Char('A')) ? QLatin1Char('B') : QLatin1Char('A');
        QString actErr;
        const auto badSigSt = rt.activateLicense(tampered, dir.path(), &actErr);
        QVERIFY(!badSigSt.active);
        QCOMPARE(badSigSt.errorStatus, static_cast<int>(QS_PRO_ERR_LICENSE_INVALID_SIGNATURE));

        // 2. Wrong machine fingerprint fails with QS_PRO_ERR_LICENSE_MACHINE_MISMATCH (4004).
        const QString otherMachineToken = signTestToken(
            kp, QStringLiteral("LIC-TEST-OTHER"), QStringLiteral("deadbeef0000"),
            now - 3600, now + 86400 * 30);
        const auto wrongMacSt = rt.activateLicense(otherMachineToken, dir.path(), &actErr);
        QVERIFY(!wrongMacSt.active);
        QCOMPARE(wrongMacSt.errorStatus, static_cast<int>(QS_PRO_ERR_LICENSE_MACHINE_MISMATCH));

        // 3. Expired token fails with QS_PRO_ERR_LICENSE_EXPIRED (4003).
        const QString expiredToken = signTestToken(
            kp, QStringLiteral("LIC-TEST-EXP"), freeSt.machineFingerprint,
            now - 86400 * 10, now - 60);
        const auto expSt = rt.activateLicense(expiredToken, dir.path(), &actErr);
        QVERIFY(!expSt.active);
        QCOMPARE(expSt.errorStatus, static_cast<int>(QS_PRO_ERR_LICENSE_EXPIRED));

        // 4. Valid offline activation succeeds with seat count and features preserved.
        const auto okSt = rt.activateLicense(goodToken, dir.path(), &actErr);
        QVERIFY2(okSt.active, qPrintable(actErr));
        QCOMPARE(okSt.maxSeats, qint64(3));
        QVERIFY(okSt.docExportUnlimited);
        QVERIFY(okSt.migrationUnlimited);
        QVERIFY(okSt.collabEnabled);

        // 5. Monotonic clock rollback detection: back-dated issuedAt / future high-water triggers clockRollbackDetected.
        const QString backDated = signTestToken(
            kp, QStringLiteral("LIC-TEST-FUTURE"), freeSt.machineFingerprint,
            now + 86400 * 10, now + 86400 * 30);
        const auto rollbackSt = rt.activateLicense(backDated, dir.path(), &actErr);
        QVERIFY(!rollbackSt.active);
        QVERIFY(rollbackSt.clockRollbackDetected);
        QCOMPARE(rollbackSt.errorStatus, static_cast<int>(QS_PRO_ERR_LICENSE_EXPIRED));

        // 6. Deactivate generates QDEACT receipt and prevents re-activating revoked LIC-TEST-001 backup.
        QString receipt;
        QString deactErr;
        QVERIFY2(rt.deactivateLicense(&receipt, dir.path(), &deactErr), qPrintable(deactErr));
        QVERIFY(receipt.startsWith(QStringLiteral("QDEACT-1-")));
        const auto replaySt = rt.activateLicense(goodToken, dir.path(), &actErr);
        QVERIFY(!replaySt.active);
    }

    void pdfAndDocxWatermarkingBeyondFreePages() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const EphemeralKeyPair kp = generateTestEd25519KeyPair();

        auto &rt = quesail::ProRuntime::instance();
        rt.resetForTesting();
        rt.setTestPublicKeyHexForTesting(QString::fromStdString(kp.pubHex));

        // 60 pages: <= 100p general limit (unwatermarked), > 50p assessment limit (watermarked)!
        const QString midHtml = buildPagedHtmlReport(60);
        const QString pdf50Path = dir.filePath(QStringLiteral("assess_free.pdf"));
        const QString docx50Path = dir.filePath(QStringLiteral("assess_free.docx"));
        QString err;
        bool pdfWm = false;
        QVERIFY2(quesail::ui::exportHtmlReportToPdf(
                     midHtml, pdf50Path, QStringLiteral("Assessment"), &err, 50, &pdfWm, dir.path()),
                 qPrintable(err));
        QVERIFY(QFile::exists(pdf50Path));
        QVERIFY(pdfWm);

        bool docxWm = false;
        QVERIFY2(quesail::ui::exportHtmlReportToDocx(
                     midHtml, docx50Path, QStringLiteral("Assessment"), &err, 50, &docxWm, dir.path()),
                 qPrintable(err));
        QVERIFY(QFile::exists(docx50Path));
        QVERIFY(docxWm);

        QFile docxFile(docx50Path);
        QVERIFY(docxFile.open(QIODevice::ReadOnly));
        const QByteArray docxBytes = docxFile.readAll();
        QVERIFY(docxBytes.startsWith("PK"));
        QVERIFY(docxBytes.contains("word/document.xml"));
        QVERIFY(docxBytes.contains("word/header1.xml"));

        // Same 60-page report exported with 100-page general limit has NO watermark even unlicensed.
        const QString docx100FreePath = dir.filePath(QStringLiteral("report_free_under100.docx"));
        bool docx100Wm = true;
        QVERIFY2(quesail::ui::exportHtmlReportToDocx(
                     midHtml, docx100FreePath, QStringLiteral("Report"), &err, 100, &docx100Wm, dir.path()),
                 qPrintable(err));
        QVERIFY(!docx100Wm);
        QFile fUnder(docx100FreePath);
        QVERIFY(fUnder.open(QIODevice::ReadOnly));
        QVERIFY(!fUnder.readAll().contains("word/header1.xml"));

        // Activate Pro license -> assessment > 50 pages & >100 pages produce ZERO watermark!
        const auto freeSt = rt.licenseStatus(dir.path());
        const qint64 now = static_cast<qint64>(std::time(nullptr));
        const QString token = signTestToken(kp, QStringLiteral("LIC-DOC-PRO"), freeSt.machineFingerprint,
                                            now - 60, now + 86400 * 30);
        QVERIFY(rt.activateLicense(token, dir.path(), &err).active);

        const QString docxProPath = dir.filePath(QStringLiteral("assess_pro.docx"));
        bool proWm = true;
        QVERIFY2(quesail::ui::exportHtmlReportToDocx(
                     midHtml, docxProPath, QStringLiteral("Assessment Pro"), &err, 50, &proWm, dir.path()),
                 qPrintable(err));
        QVERIFY(!proWm);
        QFile fPro(docxProPath);
        QVERIFY(fPro.open(QIODevice::ReadOnly));
        QVERIFY(!fPro.readAll().contains("word/header1.xml"));
    }

    void migrationLimitsCollabGateAndSqlEngineCAbi() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const EphemeralKeyPair kp = generateTestEd25519KeyPair();

        auto &rt = quesail::ProRuntime::instance();
        rt.resetForTesting();
        rt.setTestPublicKeyHexForTesting(QString::fromStdString(kp.pubHex));

        // 1. Free tier blocks >100 tables (4001) and >500MB planned/live (4002).
        QString err;
        QCOMPARE(rt.checkMigrationPlanLimits(100, 500LL * 1024LL * 1024LL, &err, dir.path()), QS_PRO_OK);
        QCOMPARE(rt.checkMigrationPlanLimits(101, 1024, &err, dir.path()), QS_PRO_ERR_LICENSE_TABLE_LIMIT);
        QCOMPARE(rt.checkMigrationPlanLimits(10, 501LL * 1024LL * 1024LL, &err, dir.path()), QS_PRO_ERR_LICENSE_DATA_LIMIT);

        quint64 meterId = 0;
        QCOMPARE(rt.beginMigrationMeter(5, &meterId, &err, dir.path()), QS_PRO_OK);
        QVERIFY(meterId != 0);
        QCOMPARE(rt.recordMigrationBytes(meterId, 300LL * 1024LL * 1024LL, &err, dir.path()), QS_PRO_OK);
        QCOMPARE(rt.recordMigrationBytes(meterId, 201LL * 1024LL * 1024LL, &err, dir.path()), QS_PRO_ERR_LICENSE_DATA_LIMIT);
        rt.endMigrationMeter(meterId);

        // 2. Collaboration requires "collab" entitlement (4000).
        QCOMPARE(rt.checkCollaborationAccess(&err, dir.path()), QS_PRO_ERR_LICENSE_REQUIRED);

        // 3. Activate Pro -> all limits and collaboration unlock!
        const auto freeSt = rt.licenseStatus(dir.path());
        const qint64 now = static_cast<qint64>(std::time(nullptr));
        const QString token = signTestToken(kp, QStringLiteral("LIC-FULL-PRO"), freeSt.machineFingerprint,
                                            now - 60, now + 86400 * 30);
        QVERIFY2(rt.activateLicense(token, dir.path(), &err).active, qPrintable(err));
        QCOMPARE(rt.checkMigrationPlanLimits(500, 10LL * 1024LL * 1024LL * 1024LL, &err, dir.path()), QS_PRO_OK);
        QCOMPARE(rt.checkCollaborationAccess(&err, dir.path()), QS_PRO_OK);

        // 4. SQL Engine shared library C ABI round-trips cleanly.
        QString jsonOut;
        QVERIFY(rt.sqlDiagnoseJson(QStringLiteral("PostgreSQL"), QStringLiteral("SELECT 1 AS a;"), &jsonOut));
        QVERIFY(QJsonDocument::fromJson(jsonOut.toUtf8()).object().value(QStringLiteral("ok")).toBool());

        QString compJson;
        QVERIFY(rt.sqlCompleteJson(QStringLiteral("PostgreSQL"), QStringLiteral("SEL"), 3, &compJson));
        QVERIFY(!QJsonDocument::fromJson(compJson.toUtf8()).object().isEmpty());

        QString outJson;
        QVERIFY(rt.sqlOutlineJson(QStringLiteral("PostgreSQL"), QStringLiteral("SELECT id FROM t;"), &outJson));
        QVERIFY(!QJsonDocument::fromJson(outJson.toUtf8()).object().isEmpty());

        QString fmtSql;
        QVERIFY(rt.sqlFormatSql(QStringLiteral("PostgreSQL"), QStringLiteral("select 1"), &fmtSql));
        QVERIFY(!fmtSql.trimmed().isEmpty());

        QString convJson;
        QVERIFY(rt.sqlConvertJson(QStringLiteral("PostgreSQL"), QStringLiteral("MySQL"),
                                  QStringLiteral("SELECT 1 AS a, COALESCE(NULL, 2) AS b;"), &convJson));
        QVERIFY(QJsonDocument::fromJson(convJson.toUtf8()).object().value(QStringLiteral("ok")).toBool());
    }

    void licenseDialogSmoke() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LicenseDialog dlg(nullptr, dir.path());
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("licenseRequestCodeInput")) != nullptr);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("licenseExportRequestBtn")) != nullptr);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("licenseImportFileBtn")) != nullptr);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("licenseActivateOfflineBtn")) != nullptr);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("licenseActivateOnlineBtn")) != nullptr);
    }

    void activationFileSendAndImportEndToEnd() {
#ifndef QUESAIL_HAS_OPENSSL
        QSKIP("OpenSSL required for signer CLI roundtrip test");
#endif
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto &rt = quesail::ProRuntime::instance();
        rt.resetForTesting();

        // Unified storage directory obeys setDefaultDataDirectory unless overridden.
        const QString fakeDataDir = dir.filePath(QStringLiteral("workspace_data"));
        rt.setDefaultDataDirectory(fakeDataDir);
        QCOMPARE(quesail::ProRuntime::defaultLicenseStorageDir(),
                 QDir(fakeDataDir).filePath(QStringLiteral("license")));

        const QString storageDir = dir.filePath(QStringLiteral("lic_store"));
        const QString reqPath = dir.filePath(QStringLiteral("device_request.qreq"));
        LicenseDialog dlg(nullptr, storageDir);
        QString exportErr;
        QVERIFY2(dlg.exportRequestFileToPath(reqPath, &exportErr), qPrintable(exportErr));
        QVERIFY(QFile::exists(reqPath));

        QFile reqFile(reqPath);
        QVERIFY(reqFile.open(QIODevice::ReadOnly));
        const QJsonObject reqObj = QJsonDocument::fromJson(reqFile.readAll()).object();
        QCOMPARE(reqObj.value(QStringLiteral("format")).toString(),
                 QStringLiteral("quesail-activation-request"));
        QVERIFY(reqObj.value(QStringLiteral("request_code")).toString().startsWith(QStringLiteral("QREQ-1-")));

        const QString signerExe = []() {
            const QString appDir = QCoreApplication::applicationDirPath();
#if defined(Q_OS_WIN)
            const QString name = QStringLiteral("quesail-license-signer.exe");
#else
            const QString name = QStringLiteral("quesail-license-signer");
#endif
            const QStringList candidates = {
                QDir(appDir).filePath(QStringLiteral("pro_tools/") + name),
                QDir(appDir).filePath(QStringLiteral("../pro_tools/") + name),
                QDir(appDir).filePath(name),
            };
            for (const QString &p : candidates) {
                if (QFile::exists(p))
                    return p;
            }
            return QString{};
        }();
        QVERIFY2(!signerExe.isEmpty(), "quesail-license-signer binary not found next to build directory");

        auto runSigner = [&](const QStringList &args, QString *stdOutOut = nullptr) {
            QProcess proc;
            proc.start(signerExe, args);
            QVERIFY2(proc.waitForFinished(10000), qPrintable(proc.errorString()));
            if (stdOutOut)
                *stdOutOut = QString::fromUtf8(proc.readAllStandardOutput());
            QVERIFY2(proc.exitCode() == 0,
                     qPrintable(QString::fromUtf8(proc.readAllStandardError()) +
                                QString::fromUtf8(proc.readAllStandardOutput())));
        };

        const QString keyPrefix = dir.filePath(QStringLiteral("admin_key"));
        runSigner({QStringLiteral("--keygen"), keyPrefix});
        const QString privPath = keyPrefix + QStringLiteral(".priv.hex");
        const QString pubPath = keyPrefix + QStringLiteral(".pub.hex");

        QFile pubFile(pubPath);
        QVERIFY(pubFile.open(QIODevice::ReadOnly));
        const QString pubHex = QString::fromUtf8(pubFile.readAll()).trimmed();
        QCOMPARE(pubHex.size(), 64);
        // Reset loaded session so setTestPublicKeyHexForTesting takes effect after LicenseDialog's initial load.
        rt.resetForTesting();
        rt.setDefaultDataDirectory(fakeDataDir);
        rt.setTestPublicKeyHexForTesting(pubHex);

        // Inspect exported .qreq file via signer CLI
        QString reqInspectOut;
        runSigner({QStringLiteral("--inspect"), reqPath}, &reqInspectOut);
        QVERIFY(reqInspectOut.contains(QStringLiteral("Quesail Activation Request (.qreq)")));
        QVERIFY(reqInspectOut.contains(reqObj.value(QStringLiteral("machine_fingerprint")).toString()));

        // Issue commented .qlic file from .qreq file via signer CLI
        const QString qlicPath = dir.filePath(QStringLiteral("issued.qlic"));
        runSigner({QStringLiteral("--sign"),
                   QStringLiteral("--privkey"), privPath,
                   QStringLiteral("--request-file"), reqPath,
                   QStringLiteral("--lic-id"), QStringLiteral("LIC-FILE-E2E-1"),
                   QStringLiteral("--customer"), QStringLiteral("Acme Database Lab"),
                   QStringLiteral("--plan"), QStringLiteral("enterprise"),
                   QStringLiteral("--seats"), QStringLiteral("10"),
                   QStringLiteral("--days"), QStringLiteral("180"),
                   QStringLiteral("--out"), qlicPath});
        QVERIFY(QFile::exists(qlicPath));

        // Verify & inspect .qlic file via signer CLI
        QString verifyOut;
        runSigner({QStringLiteral("--verify"), qlicPath, QStringLiteral("--pubkey"), pubPath}, &verifyOut);
        QVERIFY(verifyOut.contains(QStringLiteral("VALID (Ed25519)")));
        QVERIFY(verifyOut.contains(QStringLiteral("LIC-FILE-E2E-1")));

        // Issue JSON envelope .qlic as well and verify non-mutating inspectLicense() handles it
        const QString qlicJsonPath = dir.filePath(QStringLiteral("issued_env.qlic"));
        runSigner({QStringLiteral("--sign"),
                   QStringLiteral("--privkey"), privPath,
                   QStringLiteral("--request-file"), reqPath,
                   QStringLiteral("--lic-id"), QStringLiteral("LIC-FILE-E2E-JSON"),
                   QStringLiteral("--customer"), QStringLiteral("Envelope Corp"),
                   QStringLiteral("--format"), QStringLiteral("json"),
                   QStringLiteral("--out"), qlicJsonPath});
        QString inspectErr;
        const auto envInspect = rt.inspectLicense(qlicJsonPath, storageDir, &inspectErr);
        QVERIFY2(envInspect.active, qPrintable(inspectErr));
        QCOMPARE(envInspect.licenseId, QStringLiteral("LIC-FILE-E2E-JSON"));
        // Pre-activation inspect MUST NOT persist license.qlic!
        QVERIFY(!QFile::exists(QDir(storageDir).filePath(QStringLiteral("license.qlic"))));
        QVERIFY(!rt.licenseStatus(storageDir).active);

        // Preload .qlic in LicenseDialog -> updates preview card without activating prematurely
        QVERIFY(dlg.loadLicenseFile(qlicPath));
        auto *previewCard = dlg.findChild<QWidget *>(QStringLiteral("licensePreviewCard"));
        auto *previewBadge = dlg.findChild<QLabel *>(QStringLiteral("licensePreviewBadge"));
        auto *previewDetails = dlg.findChild<QLabel *>(QStringLiteral("licensePreviewDetails"));
        QVERIFY(previewCard && previewBadge && previewDetails);
        QVERIFY(previewBadge->text().contains(QStringLiteral("校验通过")));
        QVERIFY(previewDetails->text().contains(QStringLiteral("Acme Database Lab")));
        QVERIFY(!rt.licenseStatus(storageDir).active);

        // Activate using .qlic path (also verify line-wrapped token resilience!)
        QString actErr;
        const auto actSt = rt.activateLicense(qlicPath, storageDir, &actErr);
        QVERIFY2(actSt.active, qPrintable(actErr));
        QCOMPARE(actSt.licenseId, QStringLiteral("LIC-FILE-E2E-1"));
        QCOMPARE(actSt.plan, QStringLiteral("enterprise"));
        QCOMPARE(actSt.maxSeats, qint64(10));
        dlg.refreshStatus();
        auto *edBadge = dlg.findChild<QLabel *>(QStringLiteral("licenseEditionBadge"));
        QVERIFY(edBadge && edBadge->text().contains(QStringLiteral("ENTERPRISE")));

        // Export active backup .qlic and re-inspect it
        const QString backupPath = dir.filePath(QStringLiteral("backup.qlic"));
        QString backupErr;
        QVERIFY2(dlg.exportActiveLicenseBackupToPath(backupPath, &backupErr), qPrintable(backupErr));
        const auto backupInspect = rt.inspectLicense(backupPath, storageDir, &inspectErr);
        QVERIFY2(backupInspect.active, qPrintable(inspectErr));
        QCOMPARE(backupInspect.licenseId, QStringLiteral("LIC-FILE-E2E-1"));

        // Deactivate and save .qdeact receipt file -> verify via signer --inspect + replay rejection
        QString receipt;
        QString deactErr;
        QVERIFY2(rt.deactivateLicense(&receipt, storageDir, &deactErr), qPrintable(deactErr));
        const QString deactPath = dir.filePath(QStringLiteral("deactivated.qdeact"));
        QVERIFY2(dlg.saveDeactivationReceiptToPath(deactPath, receipt, QStringLiteral("LIC-FILE-E2E-1"), &deactErr),
                 qPrintable(deactErr));
        QString deactInspectOut;
        runSigner({QStringLiteral("--inspect"), deactPath}, &deactInspectOut);
        QVERIFY(deactInspectOut.contains(QStringLiteral("Quesail Deactivation Receipt (.qdeact)")));
        QVERIFY(deactInspectOut.contains(QStringLiteral("LIC-FILE-E2E-1")));

        const auto replaySt = rt.activateLicense(qlicPath, storageDir, &actErr);
        QVERIFY(!replaySt.active);
    }
};

QTEST_MAIN(ProModulesTest)

#include "pro_modules_test.moc"
