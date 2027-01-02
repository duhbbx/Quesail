#pragma once
#include "quesail/debugger.hpp"
#include <QJsonObject>
#include <QWidget>
class SqlEditor;
class DebugController;
class DebugTimelineBar;
class DebugDiagnosticsPanel;
class QTabWidget;
class QTreeView;
class QStandardItemModel;
class QToolButton;
class QPlainTextEdit;
class QLabel;
class QSplitter;
class QComboBox;
class QEvent;
class QShowEvent;
class DebugPane final : public QWidget {
    Q_OBJECT
  public:
    explicit DebugPane(SqlEditor *source, QWidget *parent = nullptr);
    void setContext(const quesail::ConnectionProfile &,
                    const quesail::SourceDefinition &);
    void activate(const quesail::ConnectionProfile &,
                  const quesail::SourceDefinition &);
    bool active() const;
    void stop();
    void activateMySqlTestCopy(quesail::ConnectionProfile);
    QJsonObject sessionState() const;
    void restoreState(const QJsonObject &);

  protected:
    void showEvent(QShowEvent *) override;
    void changeEvent(QEvent *) override;

  public:
  signals:
    void queryRequested(const QString &);
    void sourceInsertionRequested(const QString &);
    void changed();
    void activityChanged();
    void notice(const QString &);
    void activated();
    void mysqlTestCopyRequested();
    void traceCallRequested();

  private:
    SqlEditor *source_, *code_;
    DebugController *controller_;
    quesail::ConnectionProfile profile_;
    std::optional<quesail::ConnectionProfile> mysqlTestProfile_;
    quesail::SourceDefinition definition_;
    quesail::DebugCapabilities capabilities_;
    quesail::DebugStart start_;
    quesail::DebugSnapshot snapshot_;
    QVector<quesail::DebugBreakpoint> breakpoints_;
    QStringList watches_;
    QString runId_;
    bool updating_ = false, autoStartOnReady_ = false, bannerIsError_ = false,
         recordTraceOnNextStart_ = false;
    int frame_ = 0;
    QSplitter *splitter_;
    QTabWidget *panels_;
    QWidget *inlineBanner_ = nullptr;
    DebugTimelineBar *timelineBar_ = nullptr;
    DebugDiagnosticsPanel *diagnosticsPanel_ = nullptr;
    QToolButton *startButton_, *into_, *over_, *out_, *stop_, *check_,
        *collapse_, *mysqlCopyButton_, *recordButton_ = nullptr;
    QToolButton *runAssistButton_, *outputButton_, *selectionButton_;
    QToolButton *splStartButton_, *splStopButton_, *splCallButton_,
        *splOpenButton_;
    QToolButton *bannerRetryButton_ = nullptr, *bannerSwitchDbButton_ = nullptr,
                *bannerCopyButton_ = nullptr;
    QLabel *status_, *bannerLabel_;
    QStandardItemModel *variables_, *parameters_, *watchModel_, *stack_,
        *bpModel_;
    QTreeView *variablesView_ = nullptr, *parametersView_ = nullptr,
              *watchView_, *stackView_, *bpView_;
    QPlainTextEdit *output_;
    QPlainTextEdit *splTraceOutput_;
    QComboBox *keymap_;
    void inspect();
    void start();
    void startMySqlTestCopy(bool recordTrace = false);
    bool supportsMySqlTestCopy() const;
    void applySnapshot(const quesail::DebugSnapshot &);
    void renderSnapshotState(const quesail::DebugSnapshot &, bool replayMode);
    void updateControls();
    void renderBreakpoints();
    void toggleBreakpoint(int, bool disable = false);
    void editBreakpoint(int);
    void sync();
    void insertOutput();
    void insertSplTraceStart();
    void insertSplTraceSql(const QString &);
    void openSplTrace();
    void openCallQuery();
    void executePreview(const QString &, const QString &);
    void addWatch();
    void showBanner(const QString &text, bool isError, bool showRetry,
                    bool showSwitchDb, bool showCopy);
    void hideBanner();
    void applyThemeColors();
    int sourceToCodeLineOffset() const;
    bool viewingActiveRoutine() const;
    QString sourceKey() const;
    QString sourceRoutine() const;
    QString sourceSchema() const;
    void updateKeymap();
    void appendOutput(const QString &);
};
