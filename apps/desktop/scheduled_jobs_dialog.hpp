#pragma once

#include "components.hpp"
#include "event_workspace.hpp"
#include "quesail/query_service.hpp"

class QFrame;
class QSortFilterProxyModel;
class QStackedWidget;
class QStandardItemModel;
class SqlEditor;
class SqlReadOnlyView;

class ScheduledJobsPane final : public WorkspacePane {
public:
    ScheduledJobsPane(quesail::ConnectionProfile, quesail::QueryService &, EventProfileProvider,
                      QWidget *parent = nullptr);
    void refresh();
    void applyLoadResult(const quesail::ScheduledJobResult &result);
    QJsonObject sessionState() const override;
    std::function<void(const quesail::ScheduledJob &)> editRequested;

private:
    quesail::ConnectionProfile profile_;
    quesail::QueryService &service_;
    EventProfileProvider authenticate_;
    QVector<quesail::ScheduledJob> jobs_;
    quesail::ScheduledJobAction pending_ = quesail::ScheduledJobAction::List;
    QString requestId_;
    QString initSql_;
    QString lastError_;
    bool busy_ = false, loaded_ = false, uninitialized_ = false;
    int statusColumn_ = 2;

    QFrame *header_ = nullptr;
    QLabel *dbIcon_ = nullptr;
    QLabel *connNameLabel_ = nullptr;
    QLabel *dbBadge_ = nullptr;
    QLabel *engineBadge_ = nullptr;
    QLabel *countBadge_ = nullptr;
    quesail::ui::TextInput *filter_ = nullptr;
    quesail::ui::Select *stateFilter_ = nullptr;

    QFrame *toolbar_ = nullptr;
    quesail::ui::Button *create_ = nullptr, *edit_ = nullptr, *toggle_ = nullptr, *remove_ = nullptr, *reload_ = nullptr;

    QFrame *banner_ = nullptr;
    QLabel *bannerIcon_ = nullptr;
    QLabel *feedback_ = nullptr;

    QStackedWidget *stack_ = nullptr;
    QTableView *table_ = nullptr;
    QStandardItemModel *model_ = nullptr;
    QSortFilterProxyModel *proxy_ = nullptr;

    QWidget *statePage_ = nullptr;
    QFrame *stateCard_ = nullptr;
    QLabel *stateIcon_ = nullptr;
    QLabel *stateTitle_ = nullptr;
    QLabel *stateDetail_ = nullptr;
    QFrame *initSqlCard_ = nullptr;
    QLabel *initSqlLabel_ = nullptr;
    quesail::ui::Button *initBtn_ = nullptr;
    quesail::ui::Button *copyInitSqlBtn_ = nullptr;
    quesail::ui::Button *stateRetryBtn_ = nullptr;
    quesail::ui::Button *stateCreateBtn_ = nullptr;

    void setJobs(QVector<quesail::ScheduledJob>, bool truncated);
    void submit(quesail::ScheduledJobRequest);
    void completed(const quesail::ScheduledJobResult &);
    void updateButtons();
    void updateCountBadge();
    void updateStateView();
    void setBanner(const QString &text, bool isError = false, bool isWarning = false);
    void applyStatusColors();
    void refreshThemeStyles();
    void requestControl(quesail::ScheduledJobAction);
    void requestInitialize();
    quesail::ScheduledJob currentJob() const;
};

class ScheduledJobEditor final : public EventEditorPane {
public:
    ScheduledJobEditor(quesail::ConnectionProfile, quesail::ScheduledJob, quesail::QueryService &,
                       EventProfileProvider, QWidget *parent = nullptr);
    bool hasDraftChanges() const override;
    bool isSaving() const override { return saving_; }
    QJsonObject sessionState() const override;
    void restoreDraft(const QJsonObject &);
    static quesail::ScheduledJob restoredJob(const QJsonObject &);

private:
    quesail::ConnectionProfile profile_;
    quesail::QueryService &service_;
    EventProfileProvider authenticate_;
    quesail::ScheduledJob original_;
    QString requestId_;
    QJsonObject initialFields_;
    bool saving_ = false, saved_ = false;
    QFrame *header_ = nullptr;
    QLabel *dbIcon_ = nullptr;
    QFrame *feedbackBar_ = nullptr;
    QLabel *feedbackIcon_ = nullptr;
    QTabWidget *editor_ = nullptr;
    QLabel *feedback_ = nullptr;
    quesail::ui::Button *copy_ = nullptr;
    quesail::ui::PushButton *save_ = nullptr, *back_ = nullptr;
    quesail::ui::TextInput *name_ = nullptr, *database_ = nullptr, *schedule_ = nullptr, *start_ = nullptr, *end_ = nullptr, *comment_ = nullptr;
    quesail::ui::TextInput *program_ = nullptr, *programSchema_ = nullptr;
    quesail::ui::CheckBox *enabled_ = nullptr, *preserve_ = nullptr;
    quesail::ui::Select *frequency_ = nullptr;
    quesail::ui::NumberInput *days_ = nullptr, *runs_ = nullptr;
    SqlEditor *body_ = nullptr;
    SqlReadOnlyView *preview_ = nullptr;

    QWidget *createEditor();
    void loadFields(const quesail::ScheduledJob &);
    void updatePreview();
    void setFeedback(const QString &text, bool isError = false);
    void refreshThemeStyles();
    void save();
    quesail::ScheduledJobRequest editRequest() const;
};
