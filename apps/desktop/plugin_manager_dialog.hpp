#pragma once

#include "quesail/plugin_sdk.hpp"

#include <QDialog>
#include <QVector>
#include <memory>

class QLabel;
class QPlainTextEdit;
class QTableView;

namespace quesail::ui {
class Button;
class PushButton;
} // namespace quesail::ui

class PluginManagerDialog final : public QDialog {
    Q_OBJECT

public:
    explicit PluginManagerDialog(const QString &registryPath, QWidget *parent = nullptr);
    ~PluginManagerDialog() override;

    const QVector<quesail::PluginManifest> &installedPlugins() const;
    struct CallbackBridge;

private:
    class PluginTableModel;

    void importPluginPackage();
    void toggleSelectedPlugin();
    void removeSelectedPlugin();
    void refreshPlugins();
    void copySdkSpec();
    void updateSelectionDetails();
    void updateSummaryBadge();
    void setBusy(bool busy, const QString &statusText = {});
    void persistPlugins(const QVector<quesail::PluginManifest> &nextPlugins, const QString &selectPluginId = {});
    int selectedRow() const;
    void selectPluginById(const QString &pluginId);

    QString registryPath_;
    QVector<quesail::PluginManifest> plugins_;
    std::shared_ptr<CallbackBridge> bridge_;
    bool busy_ = false;

    QLabel *summaryBadge_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::Button *importBtn_ = nullptr;
    quesail::ui::Button *toggleBtn_ = nullptr;
    quesail::ui::Button *removeBtn_ = nullptr;
    quesail::ui::Button *refreshBtn_ = nullptr;
    quesail::ui::Button *copySpecBtn_ = nullptr;
    quesail::ui::PushButton *closeBtn_ = nullptr;

    QTableView *pluginsTable_ = nullptr;
    PluginTableModel *pluginsModel_ = nullptr;
    QPlainTextEdit *detailViewer_ = nullptr;
    QPlainTextEdit *sdkSpecViewer_ = nullptr;
};
