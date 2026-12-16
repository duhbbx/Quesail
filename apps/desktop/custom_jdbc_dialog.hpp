#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/custom_jdbc_registry.hpp"

#include <QDialog>
#include <QVector>

class QLabel;
class QListWidget;
class QTabWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class MultiLineInput;
class NumberInput;
class PushButton;
class TextInput;
} // namespace quesail::ui

/**
 * Dialog for managing multi-JAR isolated custom JDBC drivers, offline bundle SHA-256 verification,
 * and enterprise HTTPS mirror configuration.
 */
class CustomJdbcDialog final : public QDialog {
    Q_OBJECT

public:
    explicit CustomJdbcDialog(const QString &registryFilePath, QWidget *parent = nullptr);
    ~CustomJdbcDialog() override;

    const QVector<quesail::CustomJdbcDriverSpec> &driverSpecs() const { return specs_; }
    const quesail::DriverMirrorConfig &mirrorConfig() const { return mirrorConfig_; }

private:
    QWidget *buildDriversTab();
    QWidget *buildOfflineBundleTab();
    QWidget *buildMirrorsTab();

    void loadRegistryFromDisk();
    void refreshDriverList(int selectRow = -1);
    void populateEditorFromSpec(int row);
    void commitEditorToCurrentSpec();

    void addDriverSpec();
    void removeCurrentDriverSpec();
    void addJarFilesToCurrentSpec();
    void removeSelectedJarFromCurrentSpec();
    void refreshJarList(const quesail::CustomJdbcDriverSpec &spec);
    void updateUrlPreview();

    void browseBundleDirectory();
    void browseManifestFile();
    void startBundleVerification();
    void setVerifyBusy(bool busy, const QString &statusText = {});

    void updateMirrorPreview();
    bool saveAllSettings(bool closeAfterSave);

    QString registryFilePath_;
    QVector<quesail::CustomJdbcDriverSpec> specs_;
    quesail::DriverMirrorConfig mirrorConfig_;
    int currentDriverRow_ = -1;
    bool updatingForm_ = false;
    bool verifyBusy_ = false;
    quesail::Cancellation verifyCancel_;

    QTabWidget *tabs_ = nullptr;

    // Tab 1: Custom JDBC Drivers
    QListWidget *driverList_ = nullptr;
    quesail::ui::Button *addDriverBtn_ = nullptr;
    quesail::ui::Button *removeDriverBtn_ = nullptr;
    quesail::ui::TextInput *idEdit_ = nullptr;
    quesail::ui::TextInput *nameEdit_ = nullptr;
    quesail::ui::TextInput *driverClassEdit_ = nullptr;
    quesail::ui::TextInput *urlTemplateEdit_ = nullptr;
    quesail::ui::NumberInput *defaultPortSpin_ = nullptr;
    quesail::ui::TextInput *versionTagEdit_ = nullptr;
    quesail::ui::CheckBox *isolatedProcessCheck_ = nullptr;
    quesail::ui::TextInput *licenseNoteEdit_ = nullptr;
    quesail::ui::TextInput *sampleSqlEdit_ = nullptr;
    QListWidget *jarList_ = nullptr;
    quesail::ui::Button *addJarBtn_ = nullptr;
    quesail::ui::Button *removeJarBtn_ = nullptr;
    quesail::ui::TextInput *previewHostEdit_ = nullptr;
    quesail::ui::NumberInput *previewPortSpin_ = nullptr;
    quesail::ui::TextInput *previewDbEdit_ = nullptr;
    quesail::ui::TextInput *previewSchemaEdit_ = nullptr;
    quesail::ui::Button *previewUrlBtn_ = nullptr;
    quesail::ui::TextInput *urlPreviewOutput_ = nullptr;

    // Tab 2: Offline Bundle Verification
    quesail::ui::TextInput *bundleDirEdit_ = nullptr;
    quesail::ui::Button *browseBundleDirBtn_ = nullptr;
    quesail::ui::TextInput *manifestFileEdit_ = nullptr;
    quesail::ui::Button *browseManifestBtn_ = nullptr;
    quesail::ui::Button *verifyBundleBtn_ = nullptr;
    QLabel *verifySummaryLabel_ = nullptr;
    quesail::ui::MultiLineInput *verifyResultView_ = nullptr;

    // Tab 3: Enterprise Mirrors
    quesail::ui::CheckBox *allowCustomMirrorsCheck_ = nullptr;
    quesail::ui::TextInput *releaseMirrorEdit_ = nullptr;
    quesail::ui::TextInput *mavenMirrorEdit_ = nullptr;
    quesail::ui::CheckBox *verifyTlsCheck_ = nullptr;
    quesail::ui::Button *validateMirrorBtn_ = nullptr;
    quesail::ui::Button *saveMirrorBtn_ = nullptr;
    QLabel *mirrorStatusLabel_ = nullptr;
    quesail::ui::MultiLineInput *mirrorPreviewView_ = nullptr;

    // Footer
    QLabel *footerStatusLabel_ = nullptr;
    quesail::ui::PushButton *saveBtn_ = nullptr;
    quesail::ui::PushButton *closeBtn_ = nullptr;
};
