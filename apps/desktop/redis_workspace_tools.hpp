#pragma once

#include "quesail/query_service.hpp"
#include "quesail/redis_ops_tools.hpp"
#include "workspace_pane.hpp"

#include <QColor>
#include <QHash>
#include <QPointer>
#include <QTabWidget>
#include <QTimer>
#include <array>
#include <functional>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QSortFilterProxyModel;
class QTableView;
class ResultModel;
class RedisConsoleInput;
namespace quesail::ui { class Button; class NumberInput; class Select; class TextInput; }

enum class RedisWorkspaceToolsPage {
    Details,
    Console,
    PubSub,
    SlowLog,
    BigKeys,
    BatchTtl,
    Streams,
    ClusterMonitor
};

class RedisClusterSlotsBar final : public QWidget {
    Q_OBJECT
public:
    explicit RedisClusterSlotsBar(QWidget *parent = nullptr);

    void setSummary(const quesail::RedisClusterSlotSummary &summary);
    const quesail::RedisClusterSlotSummary &summary() const { return summary_; }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    quesail::RedisClusterSlotSummary summary_;
};

class RedisWorkspaceTools final : public QTabWidget {
    Q_OBJECT
public:
    using Resolve = std::function<std::optional<quesail::ConnectionProfile>()>;
    RedisWorkspaceTools(QWidget *details, const quesail::ConnectionProfile &, quesail::QueryService &,
                        Resolve, std::function<void(QVector<QByteArray>)> openConsole, QWidget *parent);
    ~RedisWorkspaceTools() override;

    void openConsole();
    void runConsole();
    void setCommandDraft(const QString &);
    QString commandDraft() const;
    void setKeys(QVector<QByteArray>);
    void disconnectSessions();

    void openPage(RedisWorkspaceToolsPage page);
    RedisWorkspaceToolsPage currentPage() const;
    void openPageByKey(const QString &key);
    QString currentPageKey() const;

signals:
    void openKeyRequested(const QByteArray &key);

protected:
    void changeEvent(QEvent *event) override;

private:
    using Operation = quesail::RedisOperation;
    using Request = quesail::RedisOperationRequest;
    enum Lane { Console, PubSub, SlowLog, BigKeys, BatchTtl, Streams, ClusterMonitor, LaneCount };

    enum class BigKeyPhase { Idle, Scanning, Measuring, AnalyzeFallback, SizeFallback };
    enum class BatchTtlPhase { Idle, Scanning, Applying };
    enum class StreamPhase { Idle, LoadingGroups, LoadingGroupDetails, CreatingGroup, AckingPending };
    enum class ClusterPhase { Idle, LoadingTopology, PollingClients, MonitoringStream };

    bool submit(Lane, const QString & = {}, std::optional<Request> = {});
    bool submitResolved(Lane, quesail::ConnectionProfile, const QString &, std::optional<Request>, bool confirmedFlush = false);
    bool submitScan(Lane, const quesail::RedisScanRequest &scan, int maxRows = 100);
    void completed(const quesail::QueryOutcome &);
    void previewUpdated(const QString &sessionId, const quesail::QueryResult &batch);

    void createConsole(const quesail::ConnectionProfile &, std::function<void(QVector<QByteArray>)>);
    void sendConsole();
    void executeCommands(const QString &);
    void appendConsole(const QString &, const QColor & = {});

    void createPubSub();
    void requestPubSub(Operation, QByteArray channel = {}, QByteArray payload = {}, bool pattern = false);
    void disconnectPubSub();
    void updatePubSubControls();

    void createSlowLog();

    void createBigKeys();
    void startBigKeyScan();
    void stopBigKeyScan();
    void requestNextBigKeyBatch();
    void finishBigKeyReport(bool stopped = false);
    void updateBigKeyKpis(const quesail::RedisBigKeyReport &report);
    void updateBigKeyControls();

    void createBatchTtl();
    void startBatchTtlPreview();
    void rebuildBatchTtlPlan();
    void executeBatchTtlPlan();
    void submitNextBatchTtlChunk();
    void updateBatchTtlControls();

    void createStreams();
    void loadStreamGroups();
    void loadSelectedStreamGroupDetails();
    void openCreateStreamGroupDialog();
    void ackSelectedStreamPending();
    void updateStreamControls();

    void createClusterMonitor();
    void refreshClusterTopology();
    void startCommandInspector();
    void stopCommandInspector();
    void refreshMonitorTable();
    void updateClusterMonitorControls();

    void applyThemeRefresh();
    int pageTabIndex(RedisWorkspaceToolsPage page) const;

    QPointer<quesail::QueryService> service_;
    const Resolve resolve_;
    const QString profileId_, database_;
    const bool readOnly_;
    const bool standalone_;
    const bool isCluster_;
    std::array<QString, LaneCount> sessions_;
    std::array<bool, LaneCount> busy_{};
    std::array<int, int(RedisWorkspaceToolsPage::ClusterMonitor) + 1> pageIndices_{};
    QVector<QByteArray> keys_;

    // Console widgets
    RedisConsoleInput *input_ = nullptr;
    QPlainTextEdit *console_ = nullptr;
    QTabWidget *outputTabs_ = nullptr;
    quesail::ui::Select *consoleResults_ = nullptr;
    ResultModel *consoleResultModel_ = nullptr;
    QLabel *consoleResultStatus_ = nullptr;
    quesail::ui::NumberInput *consoleLimit_ = nullptr;
    quesail::ui::Button *consoleReplay_ = nullptr;
    quesail::ui::Button *consoleRun_ = nullptr;
    quesail::ui::Button *consoleStop_ = nullptr;
    QVector<quesail::QueryResult> resultPages_;
    QString replayCommand_;

    // PubSub / SlowLog widgets
    QLabel *pubStatus_ = nullptr;
    QLabel *slowStatus_ = nullptr;
    quesail::ui::Button *pubConnect_ = nullptr;
    quesail::ui::Button *subscribe_ = nullptr;
    quesail::ui::Button *subscribePattern_ = nullptr;
    quesail::ui::Button *publish_ = nullptr;
    quesail::ui::Button *slowRun_ = nullptr;
    quesail::ui::TextInput *channel_ = nullptr;
    quesail::ui::TextInput *pattern_ = nullptr;
    quesail::ui::TextInput *publishChannel_ = nullptr;
    quesail::ui::TextInput *message_ = nullptr;
    quesail::ui::NumberInput *slowCount_ = nullptr;
    ResultModel *messages_ = nullptr;
    ResultModel *slowLog_ = nullptr;
    quesail::QueryResult messageBuffer_;
    QTimer pubTimer_;
    std::optional<Request> queuedPubSub_;
    Operation currentPubOp_ = Operation::PubSubRead;
    bool pubConnected_ = false;

    // BigKeys widgets & state
    quesail::ui::TextInput *bigKeyPrefix_ = nullptr;
    quesail::ui::Select *bigKeySampleCap_ = nullptr;
    quesail::ui::Button *bigKeyStart_ = nullptr;
    quesail::ui::Button *bigKeyStop_ = nullptr;
    QLabel *bigKeyStatus_ = nullptr;
    QVector<QFrame *> bigKeyKpiTiles_;
    QLabel *bigKeyKpiCount_ = nullptr;
    QLabel *bigKeyKpiMemory_ = nullptr;
    QLabel *bigKeyKpiString_ = nullptr;
    QLabel *bigKeyKpiHash_ = nullptr;
    QLabel *bigKeyKpiOther_ = nullptr;
    QTableView *bigKeyTable_ = nullptr;
    ResultModel *bigKeyModel_ = nullptr;
    QSortFilterProxyModel *bigKeyProxy_ = nullptr;
    BigKeyPhase bigKeyPhase_ = BigKeyPhase::Idle;
    QByteArray bigKeyScanCursor_ = QByteArrayLiteral("0");
    QString bigKeyScanPattern_;
    int bigKeyTargetCap_ = 500;
    int bigKeyScanPages_ = 0;
    int bigKeyMeasureOffset_ = 0;
    bool bigKeyStopRequested_ = false;
    bool bigKeyTriedAnalyzeFallback_ = false;
    QVector<quesail::RedisBigKeyEntry> bigKeySampled_;
    QVector<quesail::RedisBigKeyEntry> bigKeyDisplayed_;

    // BatchTtl widgets & state
    quesail::ui::TextInput *ttlPrefix_ = nullptr;
    quesail::ui::Select *ttlAction_ = nullptr;
    quesail::ui::NumberInput *ttlSeconds_ = nullptr;
    quesail::ui::Button *ttlPreview_ = nullptr;
    quesail::ui::Button *ttlApply_ = nullptr;
    quesail::ui::Button *ttlStop_ = nullptr;
    QLabel *ttlStatus_ = nullptr;
    QTableView *ttlTable_ = nullptr;
    ResultModel *ttlModel_ = nullptr;
    BatchTtlPhase ttlPhase_ = BatchTtlPhase::Idle;
    QByteArray ttlScanCursor_ = QByteArrayLiteral("0");
    QString ttlScanPattern_;
    int ttlScanPages_ = 0;
    bool ttlStopRequested_ = false;
    QVector<QByteArray> ttlMatchedKeys_;
    QHash<QByteArray, QPair<QString, qint64>> ttlMatchedMeta_;
    quesail::RedisBatchTtlPlan ttlPlan_;
    QStringList ttlPendingChunks_;
    int ttlChunkIndex_ = 0;
    int ttlAppliedCount_ = 0;
    int ttlFailedCount_ = 0;
    QVector<QString> ttlRowStatuses_;

    // Streams widgets & state
    quesail::ui::Select *streamKey_ = nullptr;
    quesail::ui::Button *streamRefresh_ = nullptr;
    quesail::ui::Button *streamCreateGroup_ = nullptr;
    quesail::ui::Button *streamAck_ = nullptr;
    QLabel *streamStatus_ = nullptr;
    QTableView *streamGroupsTable_ = nullptr;
    QTableView *streamConsumersTable_ = nullptr;
    QTableView *streamPendingTable_ = nullptr;
    ResultModel *streamGroupsModel_ = nullptr;
    ResultModel *streamConsumersModel_ = nullptr;
    ResultModel *streamPendingModel_ = nullptr;
    StreamPhase streamPhase_ = StreamPhase::Idle;
    QByteArray activeStreamKey_;
    QString activeStreamGroup_;
    QVector<quesail::RedisStreamGroupInfo> streamGroups_;
    QVector<quesail::RedisStreamPendingEntry> streamPendingEntries_;

    // ClusterMonitor widgets & state
    quesail::ui::Button *clusterRefresh_ = nullptr;
    QLabel *clusterSummary_ = nullptr;
    RedisClusterSlotsBar *slotsBar_ = nullptr;
    QTableView *clusterNodesTable_ = nullptr;
    ResultModel *clusterNodesModel_ = nullptr;
    quesail::ui::Select *monitorMode_ = nullptr;
    quesail::ui::TextInput *monitorFilter_ = nullptr;
    quesail::ui::Select *monitorCap_ = nullptr;
    quesail::ui::Button *monitorStart_ = nullptr;
    quesail::ui::Button *monitorStop_ = nullptr;
    quesail::ui::Button *monitorClear_ = nullptr;
    QLabel *monitorStatus_ = nullptr;
    QTableView *monitorTable_ = nullptr;
    ResultModel *monitorModel_ = nullptr;
    ClusterPhase clusterPhase_ = ClusterPhase::Idle;
    quesail::RedisMonitorRingBuffer monitorBuffer_{quesail::kRedisMonitorMaxEntries};
    QTimer monitorPollTimer_;
    bool monitorActive_ = false;
    int monitorCollectedSinceStart_ = 0;
};

class RedisConsolePane final : public WorkspacePane {
public:
    RedisConsolePane(const quesail::ConnectionProfile &, quesail::QueryService &,
                     RedisWorkspaceTools::Resolve, QWidget *parent);
    QJsonObject sessionState() const override;
    void focusCommand();
    void runCommand();
    void setDraft(const QString &);
    void setKeys(QVector<QByteArray>);
    void disconnect();
private:
    RedisWorkspaceTools *tools_;
};
