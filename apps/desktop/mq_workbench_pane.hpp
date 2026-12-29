#pragma once

#include "workspace_pane.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QPointer>
#include <QQueue>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QMenu;
class QSplitter;
class QTabWidget;
class QTableWidget;
class SqlEditor;

namespace quesail {
class QueryService;
struct QueryOutcome;
}

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class SchemaPayloadPreviewWidget;
class Select;
class TextInput;
}

/**
 * Dedicated multi-tab Message Queue workbench pane covering Kafka, RabbitMQ,
 * RocketMQ, and NATS JetStream across cluster/topic overview, safe bounded
 * message inspection, consumer group lag diagnostics, and message publishing.
 */
class MqWorkbenchPane final : public WorkspacePane {
    Q_OBJECT

public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;

    MqWorkbenchPane(const quesail::ConnectionProfile &profile,
                    quesail::QueryService &service,
                    ResolveProfile resolveProfile,
                    std::function<void(const QString &)> openQueryDraft,
                    std::function<void()> onCatalogMutated,
                    QWidget *parent = nullptr);
    ~MqWorkbenchPane() override;

    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &state);
    void openSection(const QString &section, const QString &target = QString());
    void disconnect();

    quesail::DatabaseKind driverKind() const { return driverKind_; }
    QString currentTarget() const;

signals:
    void generateDataRequested(const QString &target);

private:
    enum class TaskKind {
        ClusterStatus,
        ListVhosts,
        ListTopicsOrQueues,
        ListTopicPartitions,
        CreateTopic,
        ListConsumerGroups,
        LoadGroupLag,
        PreviewMessages,
        PublishMessage
    };

    struct QueuedTask {
        TaskKind kind = TaskKind::ClusterStatus;
        QJsonObject command;
        QString commandText;
        QString targetName;
        QString secondaryName;
        bool writes = false;
        bool refreshesCatalog = false;
        quint64 generation = 0;
        int batchIndex = 0;
        int batchTotal = 1;
    };

    void setupUi();
    QWidget *buildOverviewTab();
    QWidget *buildMessagesTab();
    QWidget *buildGroupsTab();
    QWidget *buildPublishTab();

    void enqueueTask(TaskKind kind,
                     const QJsonObject &command,
                     const QString &commandText,
                     const QString &targetName = QString(),
                     const QString &secondaryName = QString(),
                     bool writes = false,
                     bool refreshesCatalog = false,
                     int batchIndex = 0,
                     int batchTotal = 1);
    void enqueueValidated(TaskKind kind,
                          const quesail::MqValidatedCommand &cmd,
                          const QString &targetName = QString(),
                          const QString &secondaryName = QString(),
                          bool refreshesCatalog = false,
                          int batchIndex = 0,
                          int batchTotal = 1);
    void pumpQueue();
    void handleOutcome(const quesail::QueryOutcome &outcome);
    void refreshThemeStyles();
    void updateControls();
    void updateProtocolVisibility();

    void loadOverview();
    void loadVhosts();
    void loadTopicsOrQueues();
    void renderTopicsTable();
    void renderNodesTable();
    std::optional<quesail::MqTopicQueueEntry> selectedTopicEntry() const;
    void selectTargetEverywhere(const QString &target);
    void openCreateTopicDialog();
    void showTopicsContextMenu(const QPoint &pos);

    void fetchMessages();
    void renderFilteredMessages();
    void showSelectedMessageInspector();
    void exportMessagesJson();

    void loadGroupsSection();
    void loadSelectedGroupLag();
    void renderGroupsTable();
    void renderLagTable();
    void updateLagSummaryBadge();
    void copySelectedGroupDetails();

    void publishMessages();
    void insertPublishTemplate(int index);
    void formatPublishJsonEditors();
    void openCurrentDraftInQueryTab();

    quesail::DatabaseKind driverKind_ = quesail::DatabaseKind::Kafka;
    QPointer<quesail::QueryService> service_;
    ResolveProfile resolveProfile_;
    std::function<void(const QString &)> openQueryDraft_;
    std::function<void()> onCatalogMutated_;
    const QString sessionId_;
    bool readOnly_ = false;
    QString connectionName_;
    QString activeVhost_ = QStringLiteral("/");
    QString pendingTarget_;
    quint64 requestGeneration_ = 1;
    int pumpRetryCount_ = 0;

    QQueue<QueuedTask> queue_;
    std::optional<QueuedTask> activeTask_;
    int tabLoadedMask_ = 0;

    // Header
    QLabel *titleLabel_ = nullptr;
    QLabel *protocolBadge_ = nullptr;
    QLabel *readOnlyBadge_ = nullptr;
    QLabel *vhostLabel_ = nullptr;
    quesail::ui::Select *vhostSelect_ = nullptr;
    quesail::ui::Button *openQueryBtn_ = nullptr;
    quesail::ui::Button *refreshTabBtn_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    // Tab 1: Overview & Topics/Queues
    QLabel *cardNodesValue_ = nullptr;
    QLabel *cardTopicsValue_ = nullptr;
    QLabel *cardGroupsValue_ = nullptr;
    QLabel *cardLagValue_ = nullptr;
    quesail::ui::TextInput *overviewFilterInput_ = nullptr;
    quesail::ui::Button *createTopicBtn_ = nullptr;
    quesail::ui::Button *overviewBrowseBtn_ = nullptr;
    quesail::ui::Button *overviewGroupsBtn_ = nullptr;
    quesail::ui::Button *overviewPublishBtn_ = nullptr;
    quesail::ui::Button *overviewRefreshBtn_ = nullptr;
    QTableWidget *topicsTable_ = nullptr;
    QTableWidget *nodesTable_ = nullptr;
    QVector<quesail::MqNodeEntry> nodes_;
    QVector<quesail::MqTopicQueueEntry> topics_;
    QVector<int> visibleTopicRows_;

    // Tab 2: Message Browser
    quesail::ui::Select *msgTargetSelect_ = nullptr;
    QWidget *kafkaMsgBar_ = nullptr;
    quesail::ui::NumberInput *kafkaPartitionInput_ = nullptr;
    quesail::ui::Select *kafkaOffsetModeSelect_ = nullptr;
    quesail::ui::TextInput *kafkaOffsetInput_ = nullptr;
    quesail::ui::NumberInput *kafkaSecondsInput_ = nullptr;
    quesail::ui::TextInput *kafkaKeyInput_ = nullptr;
    quesail::ui::TextInput *kafkaStartTsInput_ = nullptr;
    quesail::ui::TextInput *kafkaEndTsInput_ = nullptr;
    QLabel *kafkaPreviewHintLabel_ = nullptr;

    QWidget *rabbitMsgBar_ = nullptr;
    quesail::ui::Select *rabbitAckModeSelect_ = nullptr;
    quesail::ui::TextInput *rabbitKeyInput_ = nullptr;

    QWidget *rocketMsgBar_ = nullptr;
    quesail::ui::TextInput *rocketBrokerInput_ = nullptr;
    quesail::ui::NumberInput *rocketQueueInput_ = nullptr;
    quesail::ui::Select *rocketQueryModeSelect_ = nullptr;
    quesail::ui::TextInput *rocketQueryInput_ = nullptr;

    QWidget *natsMsgBar_ = nullptr;
    quesail::ui::TextInput *natsSubjectInput_ = nullptr;
    quesail::ui::TextInput *natsSeqInput_ = nullptr;

    quesail::ui::NumberInput *msgCountInput_ = nullptr;
    quesail::ui::Button *msgFetchBtn_ = nullptr;
    quesail::ui::Button *msgExportBtn_ = nullptr;
    quesail::ui::TextInput *msgFilterInput_ = nullptr;
    quesail::ui::CheckBox *msgFilterCaseCheck_ = nullptr;
    QLabel *msgMatchLabel_ = nullptr;
    QTableWidget *messagesTable_ = nullptr;
    QLabel *msgMetaLabel_ = nullptr;
    QTabWidget *msgInspectorTabs_ = nullptr;
    SqlEditor *msgBodyEditor_ = nullptr;
    SqlEditor *msgHeadersEditor_ = nullptr;
    SqlEditor *msgKeyEditor_ = nullptr;
    quesail::ui::SchemaPayloadPreviewWidget *msgSchemaPreview_ = nullptr;
    QVector<quesail::MqMessageRecord> fetchedMessages_;
    QVector<quesail::MqMessageRecord> visibleMessages_;
    std::optional<quesail::MqKafkaPreviewSpec> lastKafkaPreviewSpec_;
    QString lastRocketMsgIdFilter_;

    // Tab 3: Consumer Groups & Lag
    quesail::ui::Select *groupSelect_ = nullptr;
    quesail::ui::TextInput *groupFilterInput_ = nullptr;
    quesail::ui::NumberInput *lagThresholdInput_ = nullptr;
    QLabel *lagWarningBadge_ = nullptr;
    quesail::ui::Button *groupsRefreshBtn_ = nullptr;
    quesail::ui::Button *groupsCopyBtn_ = nullptr;
    QTableWidget *groupsTable_ = nullptr;
    QTableWidget *lagTable_ = nullptr;
    QVector<quesail::MqConsumerGroupEntry> groups_;
    QVector<quesail::MqConsumerLagRow> lagRows_;
    bool currentLagHighWarning_ = false;

    // Tab 4: Publish & Test Producer
    quesail::ui::Select *pubTargetSelect_ = nullptr;
    QLabel *pubPartitionLabel_ = nullptr;
    quesail::ui::NumberInput *pubPartitionInput_ = nullptr;
    QLabel *pubBrokerLabel_ = nullptr;
    quesail::ui::TextInput *pubBrokerInput_ = nullptr;
    QLabel *pubTagLabel_ = nullptr;
    quesail::ui::TextInput *pubTagInput_ = nullptr;
    QLabel *pubRoutingKeyLabel_ = nullptr;
    quesail::ui::TextInput *pubRoutingKeyInput_ = nullptr;
    quesail::ui::CheckBox *pubPersistentCheck_ = nullptr;
    QLabel *pubSubjectLabel_ = nullptr;
    quesail::ui::TextInput *pubSubjectInput_ = nullptr;
    QLabel *pubMsgIdLabel_ = nullptr;
    quesail::ui::TextInput *pubMsgIdInput_ = nullptr;
    quesail::ui::TextInput *pubKeyInput_ = nullptr;
    quesail::ui::NumberInput *pubBatchCountInput_ = nullptr;
    quesail::ui::Button *pubTemplateBtn_ = nullptr;
    QMenu *pubTemplateMenu_ = nullptr;
    quesail::ui::Button *pubFormatBtn_ = nullptr;
    quesail::ui::Button *pubSendBtn_ = nullptr;
    quesail::ui::Button *pubGenerateDataBtn_ = nullptr;
    SqlEditor *pubHeadersEditor_ = nullptr;
    SqlEditor *pubPayloadEditor_ = nullptr;
    QLabel *pubResultStatusLabel_ = nullptr;
    SqlEditor *pubResultEditor_ = nullptr;
    QVector<quesail::MqPayloadTemplate> publishTemplates_;
    int batchSucceeded_ = 0;
    int batchFailed_ = 0;
};
