#pragma once

#include "workspace_pane.hpp"
#include "quesail/driver_packages.hpp"

#include <QPointer>
#include <QProcess>
#include <QString>
#include <QUrl>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QFrame;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QProgressBar;
class QSaveFile;
class QStackedWidget;
class QStandardItemModel;
class QTemporaryDir;
class QThreadPool;

namespace quesail {
struct ComponentManifest;
}

namespace quesail::ui {

class CategoryList;
class ObjectGrid;
class PushButton;
class Select;
class TextInput;

enum class DriverDownloadSource {
    OfficialGitHub = 0,
    ChinaMirror = 1,
    CustomMirror = 2,
};

struct DriverMirrorSettings {
    DriverDownloadSource source = DriverDownloadSource::OfficialGitHub;
    QString releaseMirrorPrefix;
    QString mavenMirrorUrl;
};

struct DriverActivationOutcome {
    bool ok = false;
    DriverPackage package = DriverPackage::Java;
    QString activatedPath;
    QString sha256Hex;
    QString message;
};

using DriverRuntimeActivationHook = std::function<void(const DriverActivationOutcome &)>;
using DriverPreparePackageReplaceHook = std::function<int(DriverPackage)>;

DriverMirrorSettings loadDriverMirrorSettings();
bool saveDriverMirrorSettings(const DriverMirrorSettings &settings, QString *errorOut = nullptr);
QString driverDownloadSourceLabel(DriverDownloadSource source);
QUrl resolveMirrorAssetUrl(const QUrl &officialUrl, const DriverMirrorSettings &settings);
QString formatWin7UcrtDiagnosticText(bool ucrtAvailable, bool legacyWinBuild, bool jdbcSupported);

} // namespace quesail::ui

class DriverManagerPane final : public WorkspacePane {
public:
    explicit DriverManagerPane(QWidget *parent = nullptr);
    ~DriverManagerPane() override;

    void openForConnection(quesail::DatabaseKind driver,
                           std::function<void(QString)> resume,
                           bool autoDownload = false);
    bool returnToConnection(QString jar = {});
    void setRuntimeActivatedHook(quesail::ui::DriverRuntimeActivationHook hook);
    void setPreparePackageReplaceHook(quesail::ui::DriverPreparePackageReplaceHook hook);

    QJsonObject sessionState() const override;
    void restoreSection(int section);

private:
    enum class Page { Catalog, Jdbc, Storage };
    struct DriverEntry;

    static QVector<DriverEntry> buildDriverEntries();

    QString assetPath() const;
    void reset(const QString &message, bool completedSuccess = false);
    void cancelActiveInstall();
    QNetworkReply *request(const QUrl &url);
    void readRelease();
    void startDownload();
    void verifyStagedDownloadInBackground(const QString &stagedFilePath,
                                          const QByteArray &expectedSha256,
                                          bool isArchive);
    void unpack();
    void activateExtractedArchiveInBackground();
    void install(quesail::DriverPackage package);
    void installLocalComponentArchive(quesail::DriverPackage package, const QString &sourcePath);
    void refreshRemoteManifestAsync(bool forceRefresh);
    void applyRemoteManifestToEntries();

    Page page() const;
    quesail::DatabaseKind currentKind() const;
    const DriverEntry *currentEntry() const;
    void updateDetails();
    void filterCatalog(quesail::DatabaseKind preferred);
    quesail::JavaRuntimePreference pendingJava() const;
    void updateJava();
    void updateUcrtDiagnostic();
    void updateChecksumReadout(const QString &text, const QString &stateToken = {});
    void updateMirrorControls();
    void refreshCatalog();
    void scanStorage();
    void changePage();
    void buildCatalog();
    void buildStorage();

    QNetworkAccessManager *network_ = nullptr;
    QNetworkReply *reply_ = nullptr;
    QPointer<QNetworkReply> manifestReply_;
    quint64 manifestGeneration_ = 0;
    QPointer<QProcess> extract_;
    std::unique_ptr<QTemporaryDir> stage_;
    std::unique_ptr<QSaveFile> downloadFile_;
    std::unique_ptr<QThreadPool> workerPool_;
    std::unique_ptr<QThreadPool> storageScan_;
    std::shared_ptr<std::atomic_bool> scanCancelled_;
    std::shared_ptr<std::atomic_bool> installCancelled_;
    quint64 installGeneration_ = 0;

    quesail::DriverPackage package_ = quesail::DriverPackage::Java;
    std::optional<quesail::DriverPackage> jdbcAfterJava_;
    quesail::DriverDownload download_;
    std::unique_ptr<quesail::ComponentManifest> remoteManifest_;
    quesail::ui::DriverRuntimeActivationHook runtimeActivatedHook_;
    quesail::ui::DriverPreparePackageReplaceHook preparePackageReplaceHook_;

    quesail::ui::CategoryList *navigation_ = nullptr;
    QStackedWidget *pages_ = nullptr;
    QWidget *catalog_ = nullptr;
    QWidget *storage_ = nullptr;
    QFrame *javaPanel_ = nullptr;
    QFrame *ucrtBanner_ = nullptr;
    QLabel *ucrtStatusLabel_ = nullptr;
    QLabel *heading_ = nullptr;
    quesail::ui::Select *mirrorSource_ = nullptr;
    quesail::ui::TextInput *releaseMirrorInput_ = nullptr;
    quesail::ui::TextInput *mavenMirrorInput_ = nullptr;
    quesail::ui::Select *javaSource_ = nullptr;
    QWidget *javaPathRow_ = nullptr;
    quesail::ui::TextInput *javaPath_ = nullptr;
    QLabel *javaStatus_ = nullptr;
    quesail::ui::PushButton *javaSave_ = nullptr;
    quesail::ui::PushButton *javaInstall_ = nullptr;
    quesail::ui::PushButton *javaLaunch_ = nullptr;
    QLabel *javaLaunchStatus_ = nullptr;
    quesail::ui::TextInput *search_ = nullptr;
    quesail::ui::Select *family_ = nullptr;
    quesail::ui::Select *filter_ = nullptr;
    QLabel *matchCount_ = nullptr;
    quesail::ui::ObjectGrid *grid_ = nullptr;
    QStandardItemModel *model_ = nullptr;
    QStackedWidget *results_ = nullptr;
    QFrame *details_ = nullptr;
    QLabel *detailName_ = nullptr;
    QLabel *detailText_ = nullptr;
    quesail::ui::PushButton *action_ = nullptr;
    quesail::ui::PushButton *importJar_ = nullptr;
    quesail::ui::PushButton *localJar_ = nullptr;
    quesail::ui::PushButton *refresh_ = nullptr;
    quesail::ui::PushButton *cancelDownload_ = nullptr;
    quesail::ui::PushButton *returnToConnection_ = nullptr;
    QLabel *status_ = nullptr;
    QLabel *checksumReadout_ = nullptr;
    QLabel *runtimePathReadout_ = nullptr;
    QProgressBar *progress_ = nullptr;
    std::array<QLabel *, 5> usage_{};
    bool scanning_ = false;
    bool installing_ = false;
    bool autoReturnAfterInstall_ = false;
    QVector<DriverEntry> entries_;
    std::function<void(QString)> resumeConnection_;
    qint64 downloaded_ = 0;
    quesail::DatabaseKind selected_ = quesail::DatabaseKind::Unknown;
};
