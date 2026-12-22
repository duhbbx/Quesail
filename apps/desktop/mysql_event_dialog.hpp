#pragma once

#include "components.hpp"
#include "event_workspace.hpp"
#include "quesail/mysql_event_design.hpp"

class QFormLayout;
class QFrame;
class SqlEditor;
class SqlReadOnlyView;
namespace quesail { class QueryService; }

class MysqlEventPane final : public EventEditorPane {
public:
    MysqlEventPane(quesail::ConnectionProfile, quesail::MysqlEventDefinition,
                   quesail::QueryService &, EventProfileProvider = {}, QWidget *parent = nullptr);
    MetadataEditor metadataEditor() const override;
    QJsonObject sessionState() const override;
    void restoreDraft(const QJsonObject &);
    static quesail::MysqlEventDefinition restoredDefinition(const QJsonObject &);
    bool hasDraftChanges() const override;
    bool isSaving() const override { return saving_; }
    void focusInitialField() override;
    bool canFormatSql() const override;
    void formatSql(const QString &globalConfig) override;

protected:
    void showEvent(QShowEvent *event) override;

private:
    enum class Feedback { Info, Warning, Error };

    quesail::ConnectionProfile profile_;
    quesail::MysqlEventDefinition original_;
    quesail::QueryService &service_;
    EventProfileProvider authenticate_;
    QString requestId_;
    quesail::ui::TextInput *name_ = nullptr;
    quesail::ui::MultiLineInput *comment_ = nullptr;
    quesail::ui::TextInput *interval_ = nullptr;
    quesail::ui::TextInput *executeAt_ = nullptr;
    quesail::ui::TextInput *starts_ = nullptr;
    quesail::ui::TextInput *ends_ = nullptr;
    quesail::ui::Select *schedule_ = nullptr;
    quesail::ui::Select *unit_ = nullptr;
    quesail::ui::Select *completion_ = nullptr;
    quesail::ui::Select *status_ = nullptr;
    QFormLayout *scheduleForm_ = nullptr;
    QWidget *intervalRow_ = nullptr;
    QWidget *startsRow_ = nullptr;
    QWidget *endsRow_ = nullptr;
    QWidget *executeAtRow_ = nullptr;
    SqlEditor *body_ = nullptr;
    SqlReadOnlyView *preview_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QFrame *feedbackBar_ = nullptr;
    QLabel *feedbackIcon_ = nullptr;
    QLabel *feedback_ = nullptr;
    quesail::ui::Button *saveBtn_ = nullptr;
    quesail::ui::Button *insertBlockBtn_ = nullptr;
    quesail::ui::Button *formatBtn_ = nullptr;
    quesail::ui::Button *copy_ = nullptr;
    quesail::ui::Button *closeBtn_ = nullptr;
    bool saving_ = false, saved_ = false, initialFocusPending_ = false;

    quesail::MysqlEventDraft draft() const;
    void setFeedback(const QString &text, Feedback level = Feedback::Info);
    void syncScheduleFields();
    void insertBlockTemplate();
    void copySql();
    void updateActionStates();
    void updatePreview();
    void save();
};
