#pragma once
#include "components.hpp"
#include "quesail/query_service.hpp"
#include <QSet>
class QLabel;
class QFormLayout;
class SqlReadOnlyView;
class QTableView;
class QProgressBar;
class ResultModel;
class GenerationRuleModel;
namespace quesail { struct GenerationConfiguration; }
namespace quesail::ui { class DropImpactPanel; }
class TableTaskDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    TableTaskDialog(const quesail::ConnectionProfile&,quesail::TableTask,quesail::QueryService&,
                    QWidget* parent=nullptr, QString configurationStorePath={},
                    bool requireNameConfirm=true);
    ~TableTaskDialog() override;
    quesail::TableTask task() const;
    bool succeeded() const {return succeeded_;}
    const quesail::TableTaskResult& outcome() const{return outcome_;}
    void accept() override;
    void reject() override;
signals:
    void backgroundStarted(const QString& id);
    void backgroundCompleted(const quesail::TableTask& request, const quesail::TableTaskResult& outcome);
private:
    quesail::ConnectionProfile profile_;
    quesail::TableTask original_;
    quesail::QueryService& service_;
    quesail::BackgroundTasks* tasks_ = nullptr;
    std::optional<quesail::TableTask> backgroundRequest_;
    quesail::ui::PushButton* stop_ = nullptr;
    QProgressBar* taskProgress_ = nullptr;
    quesail::TableTaskResult outcome_;
    QString requestId_,catalogId_,metadataId_,metadataTable_;
    bool running_=false,loading_=false,succeeded_=false,metadataReady_=true,estimating_=false;
    bool requireNameConfirm_=true;
    bool dropCascadeSupported_=false;
    quesail::ui::DropImpactPanel* dropImpact_=nullptr;
    QLabel* dropNoteLabel_=nullptr;
    quesail::ui::CheckBox* dropCascade_=nullptr;
    QLabel* dropCascadeHint_=nullptr;
    QWidget* dropCascadePrompt_=nullptr;
    quesail::ui::Button* switchToCascadeBtn_=nullptr;
    QWidget* fields_;
    quesail::ui::Select *table_,*dimension_,*grantee_;
    quesail::ui::TextInput *granteeHost_;
    quesail::ui::CheckBox* revoke_;
    QVector<quesail::ui::CheckBox*> privileges_;
    quesail::Cancellation accountCancel_;
    QSet<QString> granteeKeys_;
    GenerationRuleModel* rules_=nullptr;
    quesail::ui::Select* generationMode_=nullptr;
    quesail::ui::TextInput *generationSize_=nullptr, *generationSeed_=nullptr;
    quesail::ui::PushButton* estimate_=nullptr;
    QString configurationStorePath_;
    QWidget* configurationRow_=nullptr;
    quesail::ui::PushButton *saveConfiguration_=nullptr, *exportConfiguration_=nullptr;
    QLabel* ruleHelp_=nullptr;
    quesail::ui::TextInput *target_,*file_,*confirmation_;
    quesail::ui::NumberInput* rowLimit_;
    quesail::ui::CheckBox* data_;
    QDialogButtonBox* buttons_;
    SqlReadOnlyView* preview_;
    QLabel* resultTitle_=nullptr;
    QLabel* message_;
    QTableView* result_;
    ResultModel* model_;
    void updatePreview();
    void loadGrantees();
    void addGranteeOption(const QString& name, const QString& host, bool isRole, bool isCurrent);
    void applyGranteeChoice(int index);
    void seedGranteesFromResult(const quesail::QueryResult& result);
    void fitResultColumns();
    void setMessage(const QString& text);
    void loadTableMetadata();
    void startTask(bool preview);
    void updateRuleHelp();
    void addGenerationConfigurationControls(QFormLayout&);
    quesail::GenerationConfiguration generationConfiguration() const;
    void applyGenerationConfiguration(const quesail::GenerationConfiguration&);
    void saveGenerationConfiguration();
    void selectGenerationConfiguration();
    void importGenerationConfiguration();
    void exportGenerationConfiguration();
    void applyDropCascadeMode(bool cascade);
    Q_INVOKABLE void finishRequest(const quesail::TableTaskResult&);
    void showProgress(const quesail::TaskInfo&);
};
