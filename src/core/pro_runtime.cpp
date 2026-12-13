#include "quesail/pro_runtime.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace quesail {
namespace {

constexpr char kHostSalt[] = "QuesailProHostHandshake::V1::app.quesail.database";

QString platformSharedLibFileName(const QString &stem) {
#if defined(Q_OS_WIN)
    return stem + QStringLiteral(".dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("lib") + stem + QStringLiteral(".dylib");
#else
    return QStringLiteral("lib") + stem + QStringLiteral(".so");
#endif
}

QString effectiveStorageDir(const QString &overrideDir) {
    if (!overrideDir.trimmed().isEmpty())
        return overrideDir;
    return ProRuntime::defaultLicenseStorageDir();
}

ProLicenseStatus parseLicenseStatusJson(const QByteArray &jsonBytes, bool loaded) {
    ProLicenseStatus st;
    st.loaded = loaded;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isObject())
        return st;
    const QJsonObject obj = doc.object();
    st.active = obj.value(QStringLiteral("active")).toBool(false);
    st.errorStatus = obj.value(QStringLiteral("error_status")).toInt(0);
    st.errorMessage = obj.value(QStringLiteral("error_message")).toString();
    st.licenseId = obj.value(QStringLiteral("license_id")).toString();
    st.plan = obj.value(QStringLiteral("plan")).toString(QStringLiteral("community"));
    st.customer = obj.value(QStringLiteral("customer")).toString();
    st.mode = obj.value(QStringLiteral("mode")).toString(QStringLiteral("community"));
    const QJsonArray feats = obj.value(QStringLiteral("features")).toArray();
    for (const auto &v : feats)
        st.features.append(v.toString());
    const QJsonObject lim = obj.value(QStringLiteral("limits")).toObject();
    if (!lim.isEmpty()) {
        st.maxSeats = lim.value(QStringLiteral("max_seats")).toInteger(1);
        st.pdfMaxPages = lim.value(QStringLiteral("pdf_max_pages")).toInteger(100);
        st.assessmentMaxPages = lim.value(QStringLiteral("assessment_max_pages")).toInteger(50);
        st.migrationMaxTables = lim.value(QStringLiteral("migration_max_tables")).toInteger(100);
        st.migrationMaxBytes = lim.value(QStringLiteral("migration_max_bytes")).toInteger(500LL * 1024LL * 1024LL);
    }
    st.issuedAt = obj.value(QStringLiteral("issued_at")).toInteger(0);
    st.expiresAt = obj.value(QStringLiteral("expires_at")).toInteger(0);
    st.remainingDays = obj.value(QStringLiteral("remaining_days")).toInteger(0);
    st.clockRollbackDetected = obj.value(QStringLiteral("clock_rollback_detected")).toBool(false);
    st.machineFingerprint = obj.value(QStringLiteral("machine_fp")).toString();
    st.docExportUnlimited = obj.value(QStringLiteral("doc_export_unlimited")).toBool(false);
    st.migrationUnlimited = obj.value(QStringLiteral("migration_unlimited")).toBool(false);
    st.collabEnabled = obj.value(QStringLiteral("collab_enabled")).toBool(false);
    return st;
}

template <typename Fn, typename Api>
bool loadLibraryAndBootstrap(QLibrary &lib,
                             const QString &libPath,
                             const char *symbolName,
                             const QByteArray &hostContextJson,
                             QuesailProSession *&outSession,
                             const Api *&outApi,
                             QString *errorOut) {
    if (outApi)
        return true;
    if (libPath.isEmpty() || !QFileInfo::exists(libPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("未找到动态组件：%1").arg(libPath);
        return false;
    }
    lib.setFileName(libPath);
    lib.setLoadHints(QLibrary::ResolveAllSymbolsHint);
    if (!lib.load()) {
        if (errorOut)
            *errorOut = QStringLiteral("加载动态组件失败（%1）：%2").arg(libPath, lib.errorString());
        return false;
    }
    auto fn = reinterpret_cast<Fn>(lib.resolve(symbolName));
    if (!fn) {
        if (errorOut)
            *errorOut = QStringLiteral("动态组件缺少入口符号 %1").arg(QString::fromLatin1(symbolName));
        lib.unload();
        return false;
    }
    QuesailProSession *sess = nullptr;
    const Api *api = nullptr;
    const QuesailProStatus st = fn(QUESAIL_PRO_ABI_VERSION, hostContextJson.constData(), &sess, &api);
    if (st != QS_PRO_OK || !sess || !api || api->abi_version != QUESAIL_PRO_ABI_VERSION) {
        if (errorOut)
            *errorOut = QStringLiteral("动态组件宿主校验失败（错误码 %1）").arg(static_cast<int>(st));
        lib.unload();
        return false;
    }
    outSession = sess;
    outApi = api;
    return true;
}

} // namespace

ProRuntime &ProRuntime::instance() {
    static ProRuntime rt;
    return rt;
}

ProRuntime::~ProRuntime() = default;

QString ProRuntime::defaultLicenseStorageDir(const QString &dataDirOverride) {
    if (!dataDirOverride.trimmed().isEmpty())
        return QDir(dataDirOverride).filePath(QStringLiteral("license"));
    const QString configured = instance().defaultDataDirectory();
    if (!configured.isEmpty())
        return QDir(configured).filePath(QStringLiteral("license"));
    QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (appData.trimmed().isEmpty())
        appData = QDir::homePath() + QStringLiteral("/.quesail");
    return QDir(appData).filePath(QStringLiteral("license"));
}

void ProRuntime::setDefaultDataDirectory(const QString &dataDir) {
    QMutexLocker lock(&mutex_);
    defaultDataDir_ = dataDir.trimmed();
}

QString ProRuntime::defaultDataDirectory() const {
    QMutexLocker lock(&mutex_);
    return defaultDataDir_;
}

void ProRuntime::resetForTesting() {
    QMutexLocker lock(&mutex_);
    docApi_ = nullptr;
    docSession_ = nullptr;
    if (docExportLib_.isLoaded())
        docExportLib_.unload();

    sqlApi_ = nullptr;
    sqlSession_ = nullptr;
    if (sqlEngineLib_.isLoaded())
        sqlEngineLib_.unload();

    migApi_ = nullptr;
    migSession_ = nullptr;
    if (migrationProLib_.isLoaded())
        migrationProLib_.unload();

    defaultDataDir_.clear();
    testPubKeyHex_.clear();
}

void ProRuntime::setTestPublicKeyHexForTesting(const QString &pubKeyHex) {
    QMutexLocker lock(&mutex_);
    testPubKeyHex_ = pubKeyHex.trimmed();
}

QString ProRuntime::locateLibraryPath(const QString &stem) const {
    const QString fileName = platformSharedLibFileName(stem);
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList candidates;
    if (!appDir.isEmpty()) {
#if defined(Q_OS_MACOS)
        candidates << QDir(appDir).filePath(QStringLiteral("../Frameworks/") + fileName);
        candidates << QDir(appDir).filePath(QStringLiteral("../../../pro_libs/") + fileName);
        candidates << QDir(appDir).filePath(QStringLiteral("pro_libs/") + fileName);
#elif defined(Q_OS_WIN)
        candidates << QDir(appDir).filePath(fileName);
        candidates << QDir(appDir).filePath(QStringLiteral("pro_libs/") + fileName);
#else
        candidates << QDir(appDir).filePath(QStringLiteral("../lib/") + fileName);
        candidates << QDir(appDir).filePath(QStringLiteral("pro_libs/") + fileName);
        candidates << QDir(appDir).filePath(fileName);
#endif
    }
#ifdef QUESAIL_PRO_BUILD_OUTPUT_DIR
    candidates << QDir(QString::fromUtf8(QUESAIL_PRO_BUILD_OUTPUT_DIR)).filePath(fileName);
#endif
    for (const QString &p : candidates) {
        const QFileInfo fi(p);
        if (fi.exists() && fi.isFile())
            return fi.absoluteFilePath();
    }
    return candidates.isEmpty() ? fileName : candidates.first();
}

QByteArray ProRuntime::buildHostContextJson(const QString &testPubKeyHexOverride) const {
    const qint64 pid = QCoreApplication::applicationPid();
    const QString ver = QCoreApplication::applicationVersion().trimmed().isEmpty()
                            ? QStringLiteral("0.59.52")
                            : QCoreApplication::applicationVersion().trimmed();
    const QByteArray raw = (QString::fromLatin1(kHostSalt) + QLatin1Char('|') +
                            QString::number(pid) + QLatin1Char('|') + ver).toUtf8();
    const QString tag = QString::fromLatin1(QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex());

    QJsonObject obj;
    obj.insert(QStringLiteral("app"), QStringLiteral("Quesail"));
    obj.insert(QStringLiteral("pid"), pid);
    obj.insert(QStringLiteral("version"), ver);
    obj.insert(QStringLiteral("nonce_tag"), tag);
    const QString effectiveTestKey = !testPubKeyHexOverride.trimmed().isEmpty()
                                         ? testPubKeyHexOverride.trimmed()
                                         : testPubKeyHex_;
    if (!effectiveTestKey.isEmpty())
        obj.insert(QStringLiteral("test_pubkey_hex"), effectiveTestKey);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

bool ProRuntime::ensureDocExportLoaded(QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (docApi_)
        return true;
    return loadLibraryAndBootstrap<QuesailDocExportBootstrapFn>(
        docExportLib_,
        locateLibraryPath(QStringLiteral("quesail_doc_export")),
        "quesail_doc_export_bootstrap",
        buildHostContextJson(),
        docSession_,
        docApi_,
        errorOut);
}

bool ProRuntime::ensureSqlEngineLoaded(QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (sqlApi_)
        return true;
    return loadLibraryAndBootstrap<QuesailSqlEngineBootstrapFn>(
        sqlEngineLib_,
        locateLibraryPath(QStringLiteral("quesail_sql_engine")),
        "quesail_sql_engine_bootstrap",
        buildHostContextJson(),
        sqlSession_,
        sqlApi_,
        errorOut);
}

bool ProRuntime::ensureMigrationProLoaded(QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (migApi_)
        return true;
    return loadLibraryAndBootstrap<QuesailMigrationProBootstrapFn>(
        migrationProLib_,
        locateLibraryPath(QStringLiteral("quesail_migration_pro")),
        "quesail_migration_pro_bootstrap",
        buildHostContextJson(),
        migSession_,
        migApi_,
        errorOut);
}

QString ProRuntime::machineRequestCode(QString *errorOut) {
    if (!ensureMigrationProLoaded(errorOut))
        return {};
    char *raw = nullptr;
    const QuesailProStatus st = migApi_->license_machine_request(migSession_, &raw);
    QString out;
    if (raw) {
        out = QString::fromUtf8(raw);
        migApi_->free_string(raw);
    }
    if (st != QS_PRO_OK && errorOut && errorOut->isEmpty())
        *errorOut = QStringLiteral("生成机器请求码失败（%1）").arg(static_cast<int>(st));
    return out;
}

ProLicenseStatus ProRuntime::licenseStatus(const QString &storageDir) {
    QString loadErr;
    if (!ensureMigrationProLoaded(&loadErr)) {
        ProLicenseStatus st;
        st.loaded = false;
        st.errorMessage = loadErr;
        return st;
    }
    char *rawJson = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QuesailProStatus st = migApi_->license_status_json(migSession_, dirUtf8.constData(), &rawJson);
    QByteArray jsonBytes;
    if (rawJson) {
        jsonBytes = QByteArray(rawJson);
        migApi_->free_string(rawJson);
    }
    if (st != QS_PRO_OK)
        return {};
    return parseLicenseStatusJson(jsonBytes, true);
}

ProLicenseStatus ProRuntime::inspectLicense(const QString &tokenOrFilePath,
                                            const QString &storageDir,
                                            QString *errorOut) {
    if (!ensureMigrationProLoaded(errorOut)) {
        ProLicenseStatus st;
        st.loaded = false;
        return st;
    }
    if (!migApi_->license_inspect) {
        ProLicenseStatus st;
        st.loaded = true;
        st.errorStatus = QS_PRO_ERR_NOT_LOADED;
        st.errorMessage = QStringLiteral("当前授权动态库版本不支持离线凭据预检。");
        if (errorOut)
            *errorOut = st.errorMessage;
        return st;
    }
    char *rawJson = nullptr;
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QByteArray tokUtf8 = tokenOrFilePath.toUtf8();
    migApi_->license_inspect(migSession_, dirUtf8.constData(), tokUtf8.constData(), &rawJson, &rawErr);
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        migApi_->free_string(rawErr);
    }
    QByteArray jsonBytes;
    if (rawJson) {
        jsonBytes = QByteArray(rawJson);
        migApi_->free_string(rawJson);
    }
    return parseLicenseStatusJson(jsonBytes, true);
}

ProLicenseStatus ProRuntime::activateLicense(const QString &tokenOrFilePath,
                                             const QString &storageDir,
                                             QString *errorOut) {
    if (!ensureMigrationProLoaded(errorOut)) {
        ProLicenseStatus st;
        st.loaded = false;
        return st;
    }
    char *rawJson = nullptr;
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QByteArray tokUtf8 = tokenOrFilePath.toUtf8();
    migApi_->license_activate(migSession_, dirUtf8.constData(), tokUtf8.constData(), &rawJson, &rawErr);
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        migApi_->free_string(rawErr);
    }
    QByteArray jsonBytes;
    if (rawJson) {
        jsonBytes = QByteArray(rawJson);
        migApi_->free_string(rawJson);
    }
    return parseLicenseStatusJson(jsonBytes, true);
}

bool ProRuntime::deactivateLicense(QString *receiptOut,
                                   const QString &storageDir,
                                   QString *errorOut) {
    if (receiptOut)
        receiptOut->clear();
    if (!ensureMigrationProLoaded(errorOut))
        return false;
    char *rawRec = nullptr;
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QuesailProStatus st = migApi_->license_deactivate(migSession_, dirUtf8.constData(), &rawRec, &rawErr);
    if (rawRec) {
        if (receiptOut)
            *receiptOut = QString::fromUtf8(rawRec);
        migApi_->free_string(rawRec);
    }
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        migApi_->free_string(rawErr);
    }
    return st == QS_PRO_OK;
}

bool ProRuntime::exportPdf(const QString &html,
                           const QString &filePath,
                           const QString &title,
                           int maxFreePages,
                           const QString &watermarkText,
                           int *pageCountOut,
                           bool *watermarkedOut,
                           QString *errorOut,
                           const QString &storageDir) {
    if (!ensureDocExportLoaded(errorOut))
        return false;
    int32_t pages = 0;
    int32_t wm = 0;
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QByteArray htmlUtf8 = html.toUtf8();
    const QByteArray titleUtf8 = title.toUtf8();
    const QByteArray pathUtf8 = filePath.toUtf8();
    const QByteArray wmUtf8 = watermarkText.toUtf8();
    const QuesailProStatus st = docApi_->export_pdf(
        docSession_, dirUtf8.constData(), htmlUtf8.constData(), titleUtf8.constData(),
        pathUtf8.constData(), maxFreePages, wmUtf8.constData(), &pages, &wm, &rawErr);
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        docApi_->free_string(rawErr);
    }
    if (pageCountOut)
        *pageCountOut = pages;
    if (watermarkedOut)
        *watermarkedOut = (wm != 0);
    return st == QS_PRO_OK;
}

bool ProRuntime::exportDocx(const QString &html,
                            const QString &filePath,
                            const QString &title,
                            int maxFreePages,
                            const QString &watermarkText,
                            int *pageCountOut,
                            bool *watermarkedOut,
                            QString *errorOut,
                            const QString &storageDir) {
    if (!ensureDocExportLoaded(errorOut))
        return false;
    int32_t pages = 0;
    int32_t wm = 0;
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QByteArray htmlUtf8 = html.toUtf8();
    const QByteArray titleUtf8 = title.toUtf8();
    const QByteArray pathUtf8 = filePath.toUtf8();
    const QByteArray wmUtf8 = watermarkText.toUtf8();
    const QuesailProStatus st = docApi_->export_docx(
        docSession_, dirUtf8.constData(), htmlUtf8.constData(), titleUtf8.constData(),
        pathUtf8.constData(), maxFreePages, wmUtf8.constData(), &pages, &wm, &rawErr);
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        docApi_->free_string(rawErr);
    }
    if (pageCountOut)
        *pageCountOut = pages;
    if (watermarkedOut)
        *watermarkedOut = (wm != 0);
    return st == QS_PRO_OK;
}

QuesailProStatus ProRuntime::checkMigrationPlanLimits(qint64 tableCount,
                                                      qint64 estimatedBytes,
                                                      QString *errorOut,
                                                      const QString &storageDir) {
    QString loadErr;
    if (!ensureMigrationProLoaded(&loadErr)) {
        if (errorOut)
            *errorOut = loadErr;
        return QS_PRO_ERR_NOT_LOADED;
    }
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QuesailProStatus st = migApi_->migration_check_plan_limits(
        migSession_, dirUtf8.constData(), tableCount, estimatedBytes, &rawErr);
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        migApi_->free_string(rawErr);
    }
    return st;
}

QuesailProStatus ProRuntime::beginMigrationMeter(qint64 tableCount,
                                                 quint64 *meterIdOut,
                                                 QString *errorOut,
                                                 const QString &storageDir) {
    if (meterIdOut)
        *meterIdOut = 0;
    QString loadErr;
    if (!ensureMigrationProLoaded(&loadErr)) {
        if (errorOut)
            *errorOut = loadErr;
        return QS_PRO_ERR_NOT_LOADED;
    }
    uint64_t meterId = 0;
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QuesailProStatus st = migApi_->migration_meter_begin(
        migSession_, dirUtf8.constData(), tableCount, &meterId, &rawErr);
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        migApi_->free_string(rawErr);
    }
    if (meterIdOut)
        *meterIdOut = meterId;
    return st;
}

QuesailProStatus ProRuntime::recordMigrationBytes(quint64 meterId,
                                                  qint64 deltaBytes,
                                                  QString *errorOut,
                                                  const QString &storageDir) {
    if (meterId == 0)
        return QS_PRO_OK;
    if (!ensureMigrationProLoaded(errorOut))
        return QS_PRO_ERR_NOT_LOADED;
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QuesailProStatus st = migApi_->migration_meter_record_bytes(
        migSession_, dirUtf8.constData(), meterId, deltaBytes, &rawErr);
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        migApi_->free_string(rawErr);
    }
    return st;
}

void ProRuntime::endMigrationMeter(quint64 meterId) {
    if (meterId == 0 || !migApi_)
        return;
    migApi_->migration_meter_end(migSession_, meterId);
}

QuesailProStatus ProRuntime::checkCollaborationAccess(QString *errorOut, const QString &storageDir) {
    QString loadErr;
    if (!ensureMigrationProLoaded(&loadErr)) {
        if (errorOut)
            *errorOut = loadErr;
        return QS_PRO_ERR_NOT_LOADED;
    }
    char *rawErr = nullptr;
    const QByteArray dirUtf8 = effectiveStorageDir(storageDir).toUtf8();
    const QuesailProStatus st = migApi_->collab_check_access(migSession_, dirUtf8.constData(), &rawErr);
    if (rawErr) {
        if (errorOut)
            *errorOut = QString::fromUtf8(rawErr);
        migApi_->free_string(rawErr);
    }
    return st;
}

bool ProRuntime::sqlDiagnoseJson(const QString &dialectKey, const QString &sql, QString *jsonOut) {
    if (!ensureSqlEngineLoaded(nullptr))
        return false;
    char *raw = nullptr;
    const QByteArray dUtf8 = dialectKey.toUtf8();
    const QByteArray sUtf8 = sql.toUtf8();
    const QuesailProStatus st = sqlApi_->diagnose_json(sqlSession_, dUtf8.constData(), sUtf8.constData(), &raw);
    if (raw) {
        if (jsonOut)
            *jsonOut = QString::fromUtf8(raw);
        sqlApi_->free_string(raw);
    }
    return st == QS_PRO_OK;
}

bool ProRuntime::sqlCompleteJson(const QString &dialectKey, const QString &sql, int cursorOffset, QString *jsonOut) {
    if (!ensureSqlEngineLoaded(nullptr))
        return false;
    char *raw = nullptr;
    const QByteArray dUtf8 = dialectKey.toUtf8();
    const QByteArray sUtf8 = sql.toUtf8();
    const QuesailProStatus st = sqlApi_->complete_json(
        sqlSession_, dUtf8.constData(), sUtf8.constData(), cursorOffset, &raw);
    if (raw) {
        if (jsonOut)
            *jsonOut = QString::fromUtf8(raw);
        sqlApi_->free_string(raw);
    }
    return st == QS_PRO_OK;
}

bool ProRuntime::sqlOutlineJson(const QString &dialectKey, const QString &sql, QString *jsonOut) {
    if (!ensureSqlEngineLoaded(nullptr))
        return false;
    char *raw = nullptr;
    const QByteArray dUtf8 = dialectKey.toUtf8();
    const QByteArray sUtf8 = sql.toUtf8();
    const QuesailProStatus st = sqlApi_->outline_json(sqlSession_, dUtf8.constData(), sUtf8.constData(), &raw);
    if (raw) {
        if (jsonOut)
            *jsonOut = QString::fromUtf8(raw);
        sqlApi_->free_string(raw);
    }
    return st == QS_PRO_OK;
}

bool ProRuntime::sqlFormatSql(const QString &dialectKey, const QString &sql, QString *sqlOut) {
    if (!ensureSqlEngineLoaded(nullptr))
        return false;
    char *raw = nullptr;
    const QByteArray dUtf8 = dialectKey.toUtf8();
    const QByteArray sUtf8 = sql.toUtf8();
    const QuesailProStatus st = sqlApi_->format_sql(sqlSession_, dUtf8.constData(), sUtf8.constData(), &raw);
    if (raw) {
        if (sqlOut)
            *sqlOut = QString::fromUtf8(raw);
        sqlApi_->free_string(raw);
    }
    return st == QS_PRO_OK;
}

bool ProRuntime::sqlConvertJson(const QString &sourceDialectKey,
                                const QString &targetDialectKey,
                                const QString &sql,
                                QString *jsonOut) {
    if (!ensureSqlEngineLoaded(nullptr))
        return false;
    char *raw = nullptr;
    const QByteArray srcUtf8 = sourceDialectKey.toUtf8();
    const QByteArray dstUtf8 = targetDialectKey.toUtf8();
    const QByteArray sqlUtf8 = sql.toUtf8();
    const QuesailProStatus st = sqlApi_->convert_sql_json(
        sqlSession_, srcUtf8.constData(), dstUtf8.constData(), sqlUtf8.constData(), &raw);
    if (raw) {
        if (jsonOut)
            *jsonOut = QString::fromUtf8(raw);
        sqlApi_->free_string(raw);
    }
    return st == QS_PRO_OK;
}

} // namespace quesail
