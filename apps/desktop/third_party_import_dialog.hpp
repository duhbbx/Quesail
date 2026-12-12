#pragma once

#include "components.hpp"
#include "quesail/third_party_import.hpp"

#include <QByteArray>
#include <QString>

class QLabel;
class QTableView;

namespace quesail::ui {

class ThirdPartyImportDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ThirdPartyImportDialog(const quesail::WorkspaceProfiles &existing, QWidget *parent = nullptr);
    ~ThirdPartyImportDialog() override;

    quesail::ThirdPartyImportPlan selectedPlan() const;
    quesail::ImportConflictPolicy conflictPolicy() const;

private:
    class PreviewModel;
    struct LoadResult {
        QByteArray bytes;
        QString error;
        quesail::ThirdPartyImportPlan plan;
    };

    void chooseConfigFile();
    void startLoadFile(const QString &filePath, bool useCachedBytes);
    void applyLoadResult(const QString &filePath, const LoadResult &result, bool updatedBytes);
    void setAllSelected(bool checked);
    void updateSummaryAndControls();
    void updateDetectedBadge();
    void updateWarningsBanner();

    quesail::WorkspaceProfiles existing_;
    quesail::ThirdPartyImportPlan plan_;
    QString currentFilePath_;
    QByteArray cachedBytes_;
    quint64 loadGeneration_ = 0;
    bool loading_ = false;

    PushButton *chooseButton_ = nullptr;
    QLabel *filePathLabel_ = nullptr;
    Select *formatSelect_ = nullptr;
    QLabel *detectedBadge_ = nullptr;
    Select *conflictSelect_ = nullptr;
    PushButton *selectAllButton_ = nullptr;
    PushButton *clearAllButton_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QTableView *previewTable_ = nullptr;
    PreviewModel *previewModel_ = nullptr;
    QLabel *warningsBanner_ = nullptr;
    PushButton *importButton_ = nullptr;
    PushButton *cancelButton_ = nullptr;
};

} // namespace quesail::ui
